#!/usr/bin/env python3
"""Aurion V1 release signing and verification (ECDSA P-256, pure stdlib).

Subcommands:
  keygen  [--out <pem>] [--write-header]
  sign    --dll <Module.dll> [--key-file <pem>] [--out <sig>]
  verify  --dll <Module.dll> [--sig <sidecar>] [--pubkey-header <hpp>]

Why pure stdlib: CI and Sam's bench both run plain Python 3 with no
`cryptography` wheel installed; only hashlib/hmac/base64 are needed for
RFC 6979 deterministic ECDSA over P-256. The signature format is DER
(SEQUENCE{INTEGER r, INTEGER s}) so mbedtls_pk_verify in Module.dll accepts it.

Private key: PKCS#8 PEM (or SEC1 "EC PRIVATE KEY" PEM). Never commit it; the
default output path is outside the source tree.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import json
import os
import re
import secrets
import sys
from datetime import datetime, timezone
from pathlib import Path

# NIST P-256 (secp256r1) curve parameters.
P_MOD = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
A_COEF = P_MOD - 3
B_COEF = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
G_POINT = (
    0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
    0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5,
)
N_ORDER = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
OID_EC_PUBLIC_KEY = bytes.fromhex("06072A8648CE3D0201")
OID_PRIME256V1 = bytes.fromhex("06082A8648CE3D030107")
PEM_LABEL = "AURION RELEASE P-256"

DEFAULT_KEY_PATH = Path(os.environ.get("LOCALAPPDATA", str(Path.home()))) / "Aurion" / "signing" / "aurion_release_p256.pem"


# --- ECDSA over P-256 (affine, one call per process so speed is irrelevant) ---


def _inv(value: int, modulus: int) -> int:
    return pow(value % modulus, -1, modulus)


def _point_add(p: tuple[int, int] | None, q: tuple[int, int] | None) -> tuple[int, int] | None:
    if p is None:
        return q
    if q is None:
        return p
    if p[0] == q[0]:
        if (p[1] + q[1]) % P_MOD == 0:
            return None
        slope = (3 * p[0] * p[0] + A_COEF) * _inv(2 * p[1], P_MOD) % P_MOD
    else:
        slope = (q[1] - p[1]) * _inv(q[0] - p[0], P_MOD) % P_MOD
    x = (slope * slope - p[0] - q[0]) % P_MOD
    y = (slope * (p[0] - x) - p[1]) % P_MOD
    return (x, y)


def _point_mul(scalar: int, point: tuple[int, int] = G_POINT) -> tuple[int, int] | None:
    result: tuple[int, int] | None = None
    addend: tuple[int, int] | None = point
    while scalar > 0:
        if scalar & 1:
            result = _point_add(result, addend)
        addend = _point_add(addend, addend)
        scalar >>= 1
    return result


def _is_on_curve(point: tuple[int, int]) -> bool:
    x, y = point
    if not (0 <= x < P_MOD and 0 <= y < P_MOD):
        return False
    return (y * y - (x * x * x + A_COEF * x + B_COEF)) % P_MOD == 0


def _rfc6979_k(secret: int, digest: bytes) -> int:
    """Deterministic nonce (RFC 6979 section 3.2, HMAC-SHA256) so the same
    Module.dll + key always yields the same sidecar signature."""
    x = secret.to_bytes(32, "big")
    h1 = (int.from_bytes(digest, "big") % N_ORDER).to_bytes(32, "big")
    v = b"\x01" * 32
    k = b"\x00" * 32
    k = hmac.new(k, v + b"\x00" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    k = hmac.new(k, v + b"\x01" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    while True:
        v = hmac.new(k, v, hashlib.sha256).digest()
        candidate = int.from_bytes(v, "big")
        if 1 <= candidate < N_ORDER:
            return candidate
        k = hmac.new(k, v + b"\x00", hashlib.sha256).digest()
        v = hmac.new(k, v, hashlib.sha256).digest()


# --- Minimal DER / PEM plumbing ---


def _pem_encode(label: str, der: bytes) -> str:
    body = base64.b64encode(der).decode("ascii")
    lines = [body[i : i + 64] for i in range(0, len(body), 64)]
    return f"-----BEGIN {label}-----\n" + "\n".join(lines) + f"\n-----END {label}-----\n"


def _pem_decode(text: str, labels: tuple[str, ...]) -> tuple[str, bytes]:
    for label in labels:
        marker = f"-----BEGIN {label}-----"
        start = text.find(marker)
        if start < 0:
            continue
        end = text.find(f"-----END {label}-----", start)
        if end < 0:
            raise ValueError(f"unterminated PEM block {label}")
        body = re.sub(r"\s+", "", text[start + len(marker) : end])
        return label, base64.b64decode(body, validate=True)
    raise ValueError("no PEM block found")


def _read_tlv(buf: bytes, pos: int) -> tuple[int, bytes, int]:
    if pos + 2 > len(buf):
        raise ValueError("truncated DER")
    tag = buf[pos]
    first = buf[pos + 1]
    pos += 2
    if first & 0x80:
        count = first & 0x7F
        if count == 0 or count > 4 or pos + count > len(buf):
            raise ValueError("bad DER length")
        length = int.from_bytes(buf[pos : pos + count], "big")
        pos += count
    else:
        length = first
    if pos + length > len(buf):
        raise ValueError("DER length past end of buffer")
    return tag, buf[pos : pos + length], pos + length


def _der_len(length: int) -> bytes:
    if length < 0x80:
        return bytes([length])
    encoded = length.to_bytes((length.bit_length() + 7) // 8, "big")
    return bytes([0x80 | len(encoded)]) + encoded


def _der_tlv(tag: int, body: bytes) -> bytes:
    return bytes([tag]) + _der_len(len(body)) + body


def _der_int(value: int) -> bytes:
    if value < 0:
        raise ValueError("negative INTEGER not supported")
    encoded = value.to_bytes(max(1, (value.bit_length() + 7) // 8), "big")
    if encoded[0] & 0x80:
        encoded = b"\x00" + encoded
    return _der_tlv(0x02, encoded)


def _der_uint(body: bytes) -> int:
    value = int.from_bytes(body, "big")
    if value < 0:
        raise ValueError("negative DER integer")
    return value


def _parse_ec_private_key(der: bytes) -> int:
    tag, body, _ = _read_tlv(der, 0)
    if tag != 0x30:
        raise ValueError("ECPrivateKey is not a SEQUENCE")
    pos = 0
    tag, integer, pos = _read_tlv(body, pos)
    if tag != 0x02 or _der_uint(integer) != 1:
        raise ValueError("unsupported ECPrivateKey version")
    tag, octets, pos = _read_tlv(body, pos)
    if tag != 0x04 or len(octets) != 32:
        raise ValueError("missing 32-byte EC private scalar")
    # Optional [0] parameters: must be prime256v1 when present.
    if pos < len(body):
        tag, params, pos = _read_tlv(body, pos)
        if tag != 0xA0 or params != OID_PRIME256V1:
            raise ValueError("private key is not on prime256v1")
    secret = int.from_bytes(octets, "big")
    if not 1 <= secret < N_ORDER:
        raise ValueError("private scalar out of range")
    return secret


def parse_private_pem(text: str) -> int:
    label, der = _pem_decode(text.strip(), ("PRIVATE KEY", "EC PRIVATE KEY"))
    if label == "EC PRIVATE KEY":
        return _parse_ec_private_key(der)
    tag, body, _ = _read_tlv(der, 0)
    if tag != 0x30:
        raise ValueError("PKCS#8 is not a SEQUENCE")
    pos = 0
    tag, _, pos = _read_tlv(body, pos)
    if tag != 0x02:
        raise ValueError("PKCS#8 missing version")
    tag, algorithm, pos = _read_tlv(body, pos)
    if tag != 0x30 or OID_EC_PUBLIC_KEY not in algorithm or OID_PRIME256V1 not in algorithm:
        raise ValueError("PKCS#8 key is not ECDSA prime256v1")
    tag, inner, pos = _read_tlv(body, pos)
    if tag != 0x04:
        raise ValueError("PKCS#8 missing private key OCTET STRING")
    return _parse_ec_private_key(inner)


def encode_private_pkcs8_pem(secret: int) -> str:
    public = _point_mul(secret, G_POINT)
    if public is None:
        raise ValueError("degenerate public key")
    pub_bytes = b"\x04" + public[0].to_bytes(32, "big") + public[1].to_bytes(32, "big")
    ec_key = _der_tlv(
        0x30,
        _der_int(1)
        + _der_tlv(0x04, secret.to_bytes(32, "big"))
        + _der_tlv(0xA0, OID_PRIME256V1)
        + _der_tlv(0xA1, _der_tlv(0x03, b"\x00" + pub_bytes)),
    )
    algorithm = _der_tlv(0x30, OID_EC_PUBLIC_KEY + OID_PRIME256V1)
    pkcs8 = _der_tlv(0x30, _der_int(0) + algorithm + _der_tlv(0x04, ec_key))
    return _pem_encode("PRIVATE KEY", pkcs8)


def encode_spki_pem(x: int, y: int) -> str:
    point = b"\x04" + x.to_bytes(32, "big") + y.to_bytes(32, "big")
    algorithm = _der_tlv(0x30, OID_EC_PUBLIC_KEY + OID_PRIME256V1)
    spki = _der_tlv(0x30, algorithm + _der_tlv(0x03, b"\x00" + point))
    return _pem_encode("PUBLIC KEY", spki)


def parse_public_pem(text: str) -> tuple[int, int]:
    _, der = _pem_decode(text, ("PUBLIC KEY",))
    tag, body, _ = _read_tlv(der, 0)
    if tag != 0x30:
        raise ValueError("SPKI is not a SEQUENCE")
    pos = 0
    tag, algorithm, pos = _read_tlv(body, pos)
    if tag != 0x30 or OID_EC_PUBLIC_KEY not in algorithm or OID_PRIME256V1 not in algorithm:
        raise ValueError("public key is not ECDSA prime256v1")
    tag, bitstring, pos = _read_tlv(body, pos)
    if tag != 0x03 or not bitstring or bitstring[0] != 0 or len(bitstring) != 66 or bitstring[1] != 0x04:
        raise ValueError("unexpected EC public point encoding")
    point = (int.from_bytes(bitstring[2:34], "big"), int.from_bytes(bitstring[34:66], "big"))
    if not _is_on_curve(point):
        raise ValueError("public key point is not on prime256v1")
    return point


def encode_der_signature(r: int, s: int) -> bytes:
    return _der_tlv(0x30, _der_int(r) + _der_int(s))


def decode_der_signature(der: bytes) -> tuple[int, int]:
    tag, body, end = _read_tlv(der, 0)
    if tag != 0x30 or end != len(der):
        raise ValueError("signature is not a single SEQUENCE")
    tag, r_body, pos = _read_tlv(body, 0)
    if tag != 0x02:
        raise ValueError("signature missing r")
    tag, s_body, pos = _read_tlv(body, pos)
    if tag != 0x02 or pos != len(body):
        raise ValueError("signature missing s")
    return _der_uint(r_body), _der_uint(s_body)


def sign_digest(secret: int, digest: bytes) -> tuple[int, int]:
    e = int.from_bytes(digest, "big")
    nonce = _rfc6979_k(secret, digest)
    point = _point_mul(nonce, G_POINT)
    if point is None:
        raise ValueError("nonce produced point at infinity")
    r = point[0] % N_ORDER
    if r == 0:
        raise ValueError("r is zero")
    s = _inv(nonce, N_ORDER) * (e + r * secret) % N_ORDER
    if s == 0:
        raise ValueError("s is zero")
    if s > N_ORDER // 2:
        s = N_ORDER - s
    return r, s


def verify_digest_der(public: tuple[int, int], digest: bytes, der_sig: bytes) -> bool:
    try:
        r, s = decode_der_signature(der_sig)
    except ValueError:
        return False
    if not (1 <= r < N_ORDER and 1 <= s < N_ORDER):
        return False
    e = int.from_bytes(digest, "big")
    w = _inv(s, N_ORDER)
    u1 = e * w % N_ORDER
    u2 = r * w % N_ORDER
    point = _point_add(_point_mul(u1, G_POINT), _point_mul(u2, public))
    if point is None:
        return False
    return point[0] % N_ORDER == r


# --- Repo metadata helpers ---


def repo_root_from(script: Path) -> Path:
    return script.resolve().parent.parent


def read_watermark_header(root: Path) -> tuple[str, str]:
    header = root / "src" / "core" / "build_watermark.generated.hpp"
    text = header.read_text(encoding="utf-8")
    build = re.search(r'BuildId\[\]\s*=\s*"([^"]+)"', text)
    brand = re.search(r'BrandId\[\]\s*=\s*"([^"]+)"', text)
    if not build or not brand:
        raise SystemExit(f"{header} is missing BuildId/BrandId; run tools/gen_build_watermark.py first")
    return build.group(1), brand.group(1)


def read_version(root: Path) -> str:
    text = (root / "src" / "core" / "module_info.hpp").read_text(encoding="utf-8")
    match = re.search(r'#define\s+AURION_VERSION\s+"([^"]+)"', text)
    return match.group(1) if match else "0.0.0"


def read_pubkey_header(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    if "BEGIN PUBLIC KEY" in text:
        start = text.find("-----BEGIN PUBLIC KEY-----")
        end = text.find("-----END PUBLIC KEY-----", start)
        if end < 0:
            raise SystemExit(f"{path}: unterminated PUBLIC KEY block")
        return text[start : end + len("-----END PUBLIC KEY-----")] + "\n"
    chunks = re.findall(r'"((?:[^"\\]|\\.)*)"', text)
    if not chunks:
        raise SystemExit(f"{path}: no PEM string literal found")
    return "".join(bytes(chunk, "utf-8").decode("unicode_escape") for chunk in chunks)


def write_pubkey_header(path: Path, pem: str) -> None:
    lines = pem.strip().splitlines()
    body = "\n".join(
        f'                                            "{line}\\n"' if i else f'inline constexpr const char* PublicKeyPem = "{line}\\n"'
        for i, line in enumerate(lines)
    )
    content = (
        "#pragma once\n\n"
        "namespace AurionTrust\n{\n"
        "// ECDSA P-256 release verification key. The matching private key lives only in\n"
        "// the release signing environment (AURION_SIGNING_KEY / --key-file); never\n"
        "// commit it. Rotating the key means regenerating this header with\n"
        "// `python tools/aurion_release.py keygen --write-header`.\n"
        f"{body};\n"
        "} // namespace AurionTrust\n"
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")


# --- Subcommands ---


def cmd_keygen(args: argparse.Namespace) -> int:
    out = Path(args.out) if args.out else DEFAULT_KEY_PATH
    if out.exists() and not args.force:
        print(f"refusing to overwrite existing key {out} (pass --force)", file=sys.stderr)
        return 1
    secret = secrets.randbelow(N_ORDER - 1) + 1
    pem = encode_private_pkcs8_pem(secret)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(pem, encoding="utf-8", newline="\n")
    public = _point_mul(secret, G_POINT)
    assert public is not None
    pub_pem = encode_spki_pem(*public)
    print(f"private key written: {out}")
    if args.write_header:
        root = Path(args.root).resolve() if args.root else repo_root_from(Path(__file__))
        header = root / "src" / "core" / "trust" / "aurion_pubkey.hpp"
        write_pubkey_header(header, pub_pem)
        print(f"public key header written: {header}")
    else:
        print(pub_pem, end="")
    return 0


def cmd_sign(args: argparse.Namespace) -> int:
    root = Path(args.root).resolve() if args.root else repo_root_from(Path(__file__))
    key_text = os.environ.get("AURION_SIGNING_KEY", "").strip()
    if args.key_file:
        key_text = Path(args.key_file).read_text(encoding="utf-8")
    if not key_text:
        default_key = DEFAULT_KEY_PATH
        if default_key.is_file():
            key_text = default_key.read_text(encoding="utf-8")
    if not key_text:
        print("no signing key: pass --key-file, set AURION_SIGNING_KEY, or run keygen", file=sys.stderr)
        return 1
    secret = parse_private_pem(key_text)

    dll = Path(args.dll)
    if not dll.is_file():
        print(f"missing dll: {dll}", file=sys.stderr)
        return 1
    data = dll.read_bytes()
    digest = hashlib.sha256(data).digest()
    r, s = sign_digest(secret, digest)
    sig_der = encode_der_signature(r, s)
    build_id, brand_id = read_watermark_header(root)
    public = _point_mul(secret, G_POINT)
    assert public is not None
    # Self-check before writing: a sidecar that cannot verify is worse than none.
    if not verify_digest_der(public, digest, sig_der):
        print("internal error: generated signature failed self-verification", file=sys.stderr)
        return 1

    sidecar = {
        "algorithm": "ecdsa-p256-sha256",
        "sha256": digest.hex(),
        "signature": sig_der.hex(),
        "build_id": build_id,
        "brand_id": brand_id,
        "version": read_version(root),
        "signed_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    out = Path(args.out) if args.out else Path(str(dll) + ".sig")
    out.write_text(json.dumps(sidecar, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"signed: {dll} size={len(data)} sha256={digest.hex()} build={build_id} brand={brand_id}")
    print(f"sidecar: {out}")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    root = Path(args.root).resolve() if args.root else repo_root_from(Path(__file__))
    header = Path(args.pubkey_header) if args.pubkey_header else root / "src" / "core" / "trust" / "aurion_pubkey.hpp"
    try:
        public = parse_public_pem(read_pubkey_header(header))
    except ValueError as exc:
        print(f"invalid public key header {header}: {exc}", file=sys.stderr)
        return 1

    dll = Path(args.dll)
    sig_path = Path(args.sig) if args.sig else Path(str(dll) + ".sig")
    if not dll.is_file():
        print(f"missing dll: {dll}", file=sys.stderr)
        return 1
    data = dll.read_bytes()
    actual_sha = hashlib.sha256(data).hexdigest()
    if not sig_path.is_file():
        print(f"missing sidecar: {sig_path}", file=sys.stderr)
        return 1
    try:
        doc = json.loads(sig_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"unreadable sidecar {sig_path}: {exc}", file=sys.stderr)
        return 1
    if not isinstance(doc, dict):
        print("sidecar is not a JSON object", file=sys.stderr)
        return 1
    if doc.get("algorithm") != "ecdsa-p256-sha256":
        print(f"unsupported algorithm: {doc.get('algorithm')}", file=sys.stderr)
        return 1
    if doc.get("sha256") != actual_sha:
        print(f"sha256 mismatch: sidecar={doc.get('sha256')} actual={actual_sha}", file=sys.stderr)
        return 1
    signature_hex = doc.get("signature", "")
    try:
        der_sig = bytes.fromhex(signature_hex)
    except ValueError:
        print("signature is not hex", file=sys.stderr)
        return 1
    if not verify_digest_der(public, hashlib.sha256(data).digest(), der_sig):
        print("signature invalid", file=sys.stderr)
        return 1

    build_id, brand_id = read_watermark_header(root)
    if doc.get("build_id") and doc["build_id"] != build_id:
        print(f"build_id mismatch: sidecar={doc['build_id']} local={build_id}", file=sys.stderr)
        return 1
    if doc.get("brand_id") and doc["brand_id"] != brand_id:
        print(f"brand_id mismatch: sidecar={doc['brand_id']} local={brand_id}", file=sys.stderr)
        return 1
    if args.expect_build and build_id != args.expect_build:
        print(f"expected build {args.expect_build}, got {build_id}", file=sys.stderr)
        return 1
    if args.expect_brand and brand_id != args.expect_brand:
        print(f"expected brand {args.expect_brand}, got {brand_id}", file=sys.stderr)
        return 1
    print(
        f"valid: version={doc.get('version')} build={build_id} brand={brand_id} "
        f"sha256={actual_sha} size={len(data)}"
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    keygen = sub.add_parser("keygen", help="generate a new P-256 release key")
    keygen.add_argument("--out", help=f"private key PEM output (default {DEFAULT_KEY_PATH})")
    keygen.add_argument("--force", action="store_true", help="overwrite an existing key file")
    keygen.add_argument("--write-header", action="store_true", help="rewrite src/core/trust/aurion_pubkey.hpp")
    keygen.add_argument("--root", help="repository root (default: derived from this script)")
    keygen.set_defaults(func=cmd_keygen)

    sign = sub.add_parser("sign", help="write <dll>.sig sidecar")
    sign.add_argument("--dll", required=True)
    sign.add_argument("--key-file", help="private key PEM (else AURION_SIGNING_KEY or default key path)")
    sign.add_argument("--out", help="sidecar path (default <dll>.sig)")
    sign.add_argument("--root", help="repository root (default: derived from this script)")
    sign.set_defaults(func=cmd_sign)

    verify = sub.add_parser("verify", help="verify <dll> against its sidecar")
    verify.add_argument("--dll", required=True)
    verify.add_argument("--sig", help="sidecar path (default <dll>.sig)")
    verify.add_argument("--pubkey-header", help="header containing the embedded public key")
    verify.add_argument("--expect-build", help="require this watermark build id")
    verify.add_argument("--expect-brand", help="require this watermark brand id")
    verify.add_argument("--root", help="repository root (default: derived from this script)")
    verify.set_defaults(func=cmd_verify)
    return parser


def main() -> int:
    args = build_parser().parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
