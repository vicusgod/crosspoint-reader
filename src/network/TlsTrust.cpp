#include "TlsTrust.h"

#include <HalStorage.h>
#include <Logging.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#if defined(FREEINK_NET_WOLFSSL)
#include <SecureClient.h>
#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/coding.h>
#include <wolfssl/wolfcrypt/sha256.h>
#endif

namespace {

// Embedded minimal root CA bundle (Let's Encrypt, Google Trust Services, DigiCert).
// Covers Cloudflare, pages.dev, Google, GitHub, and common OPDS HTTPS endpoints.
const char kEmbeddedBundle[] =
R"PEM(
-----BEGIN CERTIFICATE-----
MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw
TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh
cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4
WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu
ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY
MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc
h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+
0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U
A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW
T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH
B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC
B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv
KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn
OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn
jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw
qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI
rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV
HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq
hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL
ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ
3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK
NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5
ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur
TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC
jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc
oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq
4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA
mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d
emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIFWjCCA0KgAwIBAgIQbkepxUtHDA3sM9CJuRz04TANBgkqhkiG9w0BAQwFADBH
MQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExM
QzEUMBIGA1UEAxMLR1RTIFJvb3QgUjEwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIy
MDAwMDAwWjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNl
cnZpY2VzIExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjEwggIiMA0GCSqGSIb3DQEB
AQUAA4ICDwAwggIKAoICAQC2EQKLHuOhd5s73L+UPreVp0A8of2C+X0yBoJx9vaM
f/vo27xqLpeXo4xL+Sv2sfnOhB2x+cWX3u+58qPpvBKJXqeqUqv4IyfLpLGcY9vX
mX7wCl7raKb0xlpHDU0QM+NOsROjyBhsS+z8CZDfnWQpJSMHobTSPS5g4M/SCYe7
zUjwTcLCeoiKu7rPWRnWr4+wB7CeMfGCwcDfLqZtbBkOtdh+JhpFAz2weaSUKK0P
fyblqAj+lug8aJRT7oM6iCsVlgmy4HqMLnXWnOunVmSPlk9orj2XwoSPwLxAwAtc
vfaHszVsrBhQf4TgTM2S0yDpM7xSma8ytSmzJSq0SPly4cpk9+aCEI3oncKKiPo4
Zor8Y/kB+Xj9e1x3+naH+uzfsQ55lVe0vSbv1gHR6xYKu44LtcXFilWr06zqkUsp
zBmkMiVOKvFlRNACzqrOSbTqn3yDsEB750Orp2yjj32JgfpMpf/VjsPOS+C12LOO
Rc92wO1AK/1TD7Cn1TsNsYqiA94xrcx36m97PtbfkSIS5r762DL8EGMUUXLeXdYW
k70paDPvOmbsB4om3xPXV2V4J95eSRQAogB/mqghtqmxlbCluQ0WEdrHbEg8QOB+
DVrNVjzRlwW5y0vtOUucxD/SVRNuJLDWcfr0wbrM7Rv1/oFB2ACYPTrIrnqYNxgF
lQIDAQABo0IwQDAOBgNVHQ8BAf8EBAMCAQYwDwYDVR0TAQH/BAUwAwEB/zAdBgNV
HQ4EFgQU5K8rJnEaK0gnhS9SZizv8IkTcT4wDQYJKoZIhvcNAQEMBQADggIBADiW
Cu49tJYeX++dnAsznyvgyv3SjgofQXSlfKqE1OXyHuY3UjKcC9FhHb8owbZEKTV1
d5iyfNm9dKyKaOOpMQkpAWBz40d8U6iQSifvS9efk+eCNs6aaAyC58/UEBZvXw6Z
XPYfcX3v73svfuo21pdwCxXu11xWajOl40k4DLh9+42FpLFZXvRq4d2h9mREruZR
gyFmxhE+885H7pwoHyXa/6xmld01D1zvICxi/ZG6qcz8WpyTgYMpl0p8WnK0OdC3
d8t5/Wk6kjftbjhlRn7pYL15iJdfOBL07q9bgsiG1eGZbYwE8na6SfZu6W0eX6Dv
J4J2QPim01hcDyxC2kLGe4g0x8HYRZvBPsVhHdljUEn2NIVq4BjFbkerQUIpm/Zg
DdIx02OYI5NaAIFItO/Nis3Jz5nu2Z6qNuFoS3FJFDYoOj0dzpqPJeaAcWErtXvM
+SUWgeExX6GjfhaknBZqlxi9dnKlC54dNuYvoS++cJEPqOba+MSSQGwlfnuzCdyy
F62ARPBopY+Udf90WuioAnwMCeKpSwughQtiue+hMZL77/ZRBIls6Kl0obsXs7X9
SQ98POyDGCBDTtWTurQ0sR8WNh8M5mQ5Fkzc4P4dyKliPUDqysU0ArSuiYgzNdws
E3PYJ/HQcu51OyLemGhmW/HGY0dVHLqlCFF1pkgl
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIICCjCCAZGgAwIBAgIQbkepyIuUtui7OyrYorLBmTAKBggqhkjOPQQDAzBHMQsw
CQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEU
MBIGA1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAw
MDAwWjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZp
Y2VzIExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQA
IgNiAATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzu
hXyiQHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/l
xKvRHYqjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8EBTADAQH/MB0GA1Ud
DgQWBBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNnADBkAjBqUFJ0
CMRw3J5QdCHojXohw0+WbhXRIjVhLfoIN+4Zba3bssx9BzT1YBkstTTZbyACMANx
sbqjYAuG7ZoIapVon+Kz4ZNkfF6Tpt95LY2F45TPI11xzPKwTdb+mciUqXWi4w==
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)PEM";

constexpr size_t kEmbeddedBundleLen = sizeof(kEmbeddedBundle) - 1;

// Documented SPKI SHA-256 allowlist for optional SD CA bundle override
// (/crosspoint/ca/ca-bundle.pem). Only certificates whose DER
// SubjectPublicKeyInfo SHA-256 digest appears here are accepted from SD.
constexpr uint8_t kAllowedSpkiSha256[][32] = {
    // ISRG Root X1 (expires 2035)
    {0x0b, 0x9f, 0xa5, 0xa5, 0x9e, 0xed, 0x71, 0x5c, 0x26, 0xc1, 0x02, 0x0c, 0x71, 0x1b, 0x4f, 0x6e, 0xc4, 0x2d, 0x58, 0xb0, 0x01, 0x5e, 0x14, 0x33, 0x7a, 0x39, 0xda, 0xd3, 0x01, 0xc5, 0xaf, 0xc3},
    // GTS Root R1 (expires 2036)
    {0x87, 0x1a, 0x91, 0x94, 0xf4, 0xee, 0xd5, 0xb3, 0x12, 0xff, 0x40, 0xc8, 0x4c, 0x1d, 0x52, 0x4a, 0xed, 0x2f, 0x77, 0x8b, 0xbf, 0xf2, 0x5f, 0x13, 0x8c, 0xf8, 0x1f, 0x68, 0x0a, 0x7a, 0xdc, 0x67},
    // GTS Root R4 (expires 2036)
    {0x98, 0x47, 0xe5, 0x65, 0x3e, 0x5e, 0x9e, 0x84, 0x75, 0x16, 0xe5, 0xcb, 0x81, 0x86, 0x06, 0xaa, 0x75, 0x44, 0xa1, 0x9b, 0xe6, 0x7f, 0xd7, 0x36, 0x6d, 0x50, 0x69, 0x88, 0xe8, 0xd8, 0x43, 0x47},
    // DigiCert Global Root G2 (expires 2038)
    {0x8b, 0xb5, 0x93, 0xa9, 0x3b, 0xe1, 0xd0, 0xe8, 0xa8, 0x22, 0xbb, 0x88, 0x7c, 0x54, 0x78, 0x90, 0xc3, 0xe7, 0x06, 0xaa, 0xd2, 0xda, 0xb7, 0x62, 0x54, 0xf9, 0x7f, 0xb3, 0x6b, 0x82, 0xfc, 0x26},
};

bool g_overrideChecked = false;
bool g_useOverride = false;
std::string g_overrideBundle;

#if defined(FREEINK_NET_WOLFSSL)
// Register the embedded CA bundle as SecureClient's default so SDK-internal
// HTTPS callers (e.g. OpdsImplicitAuth) verify peers without linking src/.
struct DefaultCaRegistrar {
  DefaultCaRegistrar() { freeink::SecureClient::setDefaultCACert(kEmbeddedBundle); }
} g_defaultCaRegistrar;

// Minimal bounds-checked ASN.1 DER TLV reader.
bool readDerTlv(const uint8_t* data, size_t len, size_t& pos, uint8_t& tag, size_t& valueStart, size_t& valueLen) {
  if (pos >= len) return false;
  tag = data[pos++];
  if (pos >= len) return false;
  const uint8_t first = data[pos++];
  if ((first & 0x80) == 0) {
    valueLen = first;
  } else {
    const uint8_t numBytes = first & 0x7F;
    if (numBytes == 0 || numBytes > 4 || pos + numBytes > len) return false;
    valueLen = 0;
    for (uint8_t i = 0; i < numBytes; ++i) {
      valueLen = (valueLen << 8) | data[pos++];
    }
  }
  if (valueLen > len - pos) return false;
  valueStart = pos;
  pos += valueLen;
  return true;
}

// Locates the exact DER-encoded SubjectPublicKeyInfo TLV inside an X.509 cert.
bool extractSpkiDer(const uint8_t* certDer, size_t certLen, const uint8_t*& spkiOut, size_t& spkiLenOut) {
  size_t pos = 0;
  uint8_t tag = 0;
  size_t start = 0;
  size_t len = 0;

  // Certificate ::= SEQUENCE
  if (!readDerTlv(certDer, certLen, pos, tag, start, len) || tag != 0x30) return false;
  size_t certPos = start;
  const size_t certEnd = start + len;

  // TBSCertificate ::= SEQUENCE
  if (!readDerTlv(certDer, certEnd, certPos, tag, start, len) || tag != 0x30) return false;
  size_t tbsPos = start;
  const size_t tbsEnd = start + len;

  // Optional [0] EXPLICIT version
  if (tbsPos < tbsEnd && certDer[tbsPos] == 0xA0) {
    if (!readDerTlv(certDer, tbsEnd, tbsPos, tag, start, len)) return false;
  }

  // Skip serialNumber, signature, issuer, validity, subject (5 elements)
  for (int i = 0; i < 5; ++i) {
    if (!readDerTlv(certDer, tbsEnd, tbsPos, tag, start, len)) return false;
  }

  // subjectPublicKeyInfo ::= SEQUENCE (keep tag + length + value for SPKI hash)
  const size_t spkiTlvStart = tbsPos;
  if (!readDerTlv(certDer, tbsEnd, tbsPos, tag, start, len) || tag != 0x30) return false;
  spkiOut = certDer + spkiTlvStart;
  spkiLenOut = tbsPos - spkiTlvStart;
  return true;
}

bool isSpkiAllowlisted(const uint8_t digest[32]) {
  for (const auto& allowed : kAllowedSpkiSha256) {
    if (memcmp(digest, allowed, 32) == 0) return true;
  }
  return false;
}

bool validateSdBundle(const std::string& pemBundle) {
  static constexpr const char* kBegin = "-----BEGIN CERTIFICATE-----";
  static constexpr const char* kEnd = "-----END CERTIFICATE-----";
  size_t searchPos = 0;
  size_t certCount = 0;

  while (true) {
    const size_t beginPos = pemBundle.find(kBegin, searchPos);
    if (beginPos == std::string::npos) break;
    const size_t endPos = pemBundle.find(kEnd, beginPos);
    if (endPos == std::string::npos) {
      LOG_ERR("TLS", "SD CA bundle has truncated PEM block");
      return false;
    }
    const size_t blockEnd = endPos + strlen(kEnd);
    const size_t bodyStart = beginPos + strlen(kBegin);
    const size_t bodyLen = endPos - bodyStart;

    std::vector<uint8_t> der(bodyLen + 16);
    word32 derLen = static_cast<word32>(der.size());
    if (Base64_Decode(reinterpret_cast<const byte*>(pemBundle.data() + bodyStart), static_cast<word32>(bodyLen),
                      der.data(), &derLen) != 0) {
      LOG_ERR("TLS", "SD CA bundle cert #%zu base64 decode failed", certCount + 1);
      return false;
    }

    const uint8_t* spki = nullptr;
    size_t spkiLen = 0;
    if (!extractSpkiDer(der.data(), derLen, spki, spkiLen)) {
      LOG_ERR("TLS", "SD CA bundle cert #%zu SPKI parse failed", certCount + 1);
      return false;
    }

    uint8_t digest[32];
    wc_Sha256 sha;
    if (wc_InitSha256(&sha) != 0 || wc_Sha256Update(&sha, spki, static_cast<word32>(spkiLen)) != 0 ||
        wc_Sha256Final(&sha, digest) != 0) {
      LOG_ERR("TLS", "SD CA bundle cert #%zu SHA-256 failed", certCount + 1);
      return false;
    }

    if (!isSpkiAllowlisted(digest)) {
      LOG_ERR("TLS", "SD CA bundle cert #%zu rejected: SPKI not in allowlist", certCount + 1);
      return false;
    }

    ++certCount;
    searchPos = blockEnd;
  }

  if (certCount == 0) {
    LOG_ERR("TLS", "SD CA bundle contains no PEM certificates");
    return false;
  }
  LOG_INF("TLS", "Accepted SD CA bundle override (%zu allowlisted certs)", certCount);
  return true;
}
#endif

}  // namespace

namespace TlsTrust {

const char* pem(size_t& len) {
  if (!g_overrideChecked) {
    g_overrideChecked = true;
    g_useOverride = false;
    g_overrideBundle.clear();
#if defined(FREEINK_NET_WOLFSSL)
    if (Storage.exists(SD_OVERRIDE_PATH)) {
      std::string candidate;
      if (Storage.readFileToString("TLS", SD_OVERRIDE_PATH, MAX_OVERRIDE_BYTES, candidate) &&
          validateSdBundle(candidate)) {
        g_overrideBundle = std::move(candidate);
        g_useOverride = true;
        freeink::SecureClient::setDefaultCACert(g_overrideBundle.c_str());
      } else {
        LOG_ERR("TLS", "Ignoring unverified SD CA bundle at %s; using embedded trust store", SD_OVERRIDE_PATH);
      }
    }
#else
    if (Storage.exists(SD_OVERRIDE_PATH)) {
      LOG_DBG("TLS", "Ignoring SD CA bundle on non-wolfSSL build; using embedded trust store");
    }
#endif
  }
  if (g_useOverride) {
    len = g_overrideBundle.size();
    return g_overrideBundle.c_str();
  }
  len = kEmbeddedBundleLen;
  return kEmbeddedBundle;
}

bool isClockValid() {
  const time_t now = time(nullptr);
  if (now <= 0) return false;
  struct tm utc{};
  if (!gmtime_r(&now, &utc)) return false;
  return (utc.tm_year + 1900) >= MIN_VALID_YEAR;
}

void invalidateCache() {
  g_overrideChecked = false;
  g_useOverride = false;
  g_overrideBundle.clear();
#if defined(FREEINK_NET_WOLFSSL)
  freeink::SecureClient::setDefaultCACert(kEmbeddedBundle);
#endif
}

}  // namespace TlsTrust
