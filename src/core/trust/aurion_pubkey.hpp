#pragma once

namespace AurionTrust
{
// ECDSA P-256 release verification key. The matching private key lives only in
// the release signing environment (AURION_SIGNING_KEY / --key-file); never
// commit it. Rotating the key means regenerating this header with
// `python tools/aurion_release.py keygen --write-header`.
inline constexpr const char* PublicKeyPem = "-----BEGIN PUBLIC KEY-----\n"
                                            "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEJ4uoxDaAPQ1Bze5+wYf7nMmUJQj4\n"
                                            "jEBFvZiwcCik6ercySldVpJEL5XYfyza0n5IO0e9UAJRTuSTiFrqyYCl9w==\n"
                                            "-----END PUBLIC KEY-----\n";
} // namespace AurionTrust
