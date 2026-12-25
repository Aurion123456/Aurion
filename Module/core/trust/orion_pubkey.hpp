#pragma once

namespace OrionTrust
{
// ECDSA P-256 release verification key. The matching private key lives only in
// the release CI secret (ORION_SIGNING_KEY); rotating the key requires shipping
// a new module build with this header updated.
inline constexpr const char* PublicKeyPem = "-----BEGIN PUBLIC KEY-----\n"
                                            "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE7OSzZUxrANJLPYidgstzS5HSQqFn\n"
                                            "SOHcDsJt5M1R6nBzWlND2EQEdcbV+lmjhs2VTu3M4rw7rxPdvlUA+3SfeA==\n"
                                            "-----END PUBLIC KEY-----\n";
} // namespace OrionTrust
