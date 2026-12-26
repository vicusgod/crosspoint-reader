#pragma once

#include <cstddef>

/**
 * Embedded root CA trust store and clock sanity check for TLS verification.
 *
 * Provides a minimal bundle of long-lived root CAs covering Cloudflare,
 * pages.dev, Google Trust Services, Let's Encrypt, and common OPDS HTTPS hosts:
 *   - ISRG Root X1 (expires 2035)
 *   - GTS Root R1 (expires 2036)
 *   - GTS Root R4 (expires 2036)
 *   - DigiCert Global Root G2 (expires 2038)
 *
 * Optional SD override: /crosspoint/ca/ca-bundle.pem is accepted ONLY if every
 * certificate in the file parses cleanly and its SubjectPublicKeyInfo SHA-256
 * digest matches kAllowedSpkiSha256[] in TlsTrust.cpp (no unverified arbitrary
 * root injection).
 *
 * Returned PEM pointers have static storage duration and outlive all callers.
 */
namespace TlsTrust {

constexpr const char* SD_OVERRIDE_PATH = "/crosspoint/ca/ca-bundle.pem";
constexpr size_t MAX_OVERRIDE_BYTES = 32 * 1024;
constexpr int MIN_VALID_YEAR = 2025;

// Returns the NUL-terminated PEM root CA bundle and sets `len` to its byte
// length (excluding the trailing NUL). Pointer has static lifetime.
const char* pem(size_t& len);

// Convenience overload when the caller does not need the byte length.
inline const char* pem() {
  size_t len = 0;
  return pem(len);
}

// Returns true when the system/RTC wall clock year is >= MIN_VALID_YEAR (2025).
// Callers should check this before reporting a TLS failure so users see an
// honest clock-unset message instead of an opaque certificate error.
bool isClockValid();

// Clears any cached SD override decision so the next pem() call re-reads SD.
void invalidateCache();

}  // namespace TlsTrust
