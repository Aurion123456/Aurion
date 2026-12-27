
"""Sign the release Module.dll with the Aurion ECDSA P-256 release key.



The private key is read from --key-file or the AURION_SIGNING_KEY environment

variable (PEM text). The matching public key is embedded in

Module/modul src/release_pubkey.hpp; never commit the private key.

"""



from __future__ import annotations



import argparse

import hashlib

import json

import os

import re

import sys

from pathlib import Path



from cryptography.hazmat.primitives import hashes, serialization

from cryptography.hazmat.primitives.asymmetric import ec





def read_text(path: Path) -> str:

    return path.read_text(encoding="utf-8", errors="replace") if path.is_file() else ""





def parse_version(root: Path) -> str:

    match = re.search(r'#define\s+AURION_VERSION\s+"([^"]+)"', read_text(root / "Module" / "modul src" / "module_info.hpp"))

    return match.group(1) if match else "0.0.0"





def parse_mark_text(header: str, field: str) -> str:
    key_match = re.search(r"kKey\s*=\s*0x([0-9A-Fa-f]{2})", header)
    key = int(key_match.group(1), 16) if key_match else 0xA7
    match = re.search(rf"{field}\[\]\s*=\s*\{{([^}}]*)\}}", header, re.S)
    if not match:
        return ""
    encoded = [int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", match.group(1))]
    raw = bytes(value ^ key for value in encoded)
    return raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def parse_watermark(root: Path) -> tuple[str, str, str]:
    header = read_text(root / "Module" / "modul src" / "build_watermark.generated.hpp")
    return (
        parse_mark_text(header, "BuildId"),
        parse_mark_text(header, "Commit"),
        parse_mark_text(header, "BrandId"),
    )


def main() -> int:

    parser = argparse.ArgumentParser()

    parser.add_argument("--root", default=str(Path(__file__).resolve().parent.parent))

    parser.add_argument("--dll", default="")

    parser.add_argument("--out", default="")

    parser.add_argument("--key-file", default="")

    args = parser.parse_args()



    root = Path(args.root).resolve()

    dll = Path(args.dll).resolve() if args.dll else root / "build" / "bin" / "x64" / "Release" / "Module.dll"

    out = Path(args.out).resolve() if args.out else dll.with_suffix(dll.suffix + ".sig")

    require = os.environ.get("AURION_REQUIRE_SIGNING", "").strip().lower() == "true"



    if not dll.is_file():

        print(f"missing module binary: {dll}", file=sys.stderr)

        return 1



    pem = b""

    if args.key_file:

        pem = Path(args.key_file).read_bytes()

    else:

        env = os.environ.get("AURION_SIGNING_KEY", "").strip()

        if env:

            pem = env.encode("utf-8")



    if not pem:

        if require:

            print("AURION_SIGNING_KEY is required to sign a release", file=sys.stderr)

            return 1

        print("signing key not configured; skipping signature")

        return 0



    key = serialization.load_pem_private_key(pem, password=None)

    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):

        print("signing key must be an ECDSA P-256 private key", file=sys.stderr)

        return 1



    data = dll.read_bytes()

    sha256 = hashlib.sha256(data).hexdigest()

    signature = key.sign(data, ec.ECDSA(hashes.SHA256()))

    build_id, commit, brand_id = parse_watermark(root)

    doc = {

        "schema": "aurion-signature-v1",

        "algorithm": "ecdsa-p256-sha256",

        "version": parse_version(root),

        "build_id": build_id,

        "commit": commit,

        "brand_id": brand_id,

        "sha256": sha256,

        "signature": signature.hex(),

    }

    out.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")

    print(f"wrote {out} (build={build_id} sha256={sha256})")

    return 0





if __name__ == "__main__":

    raise SystemExit(main())

