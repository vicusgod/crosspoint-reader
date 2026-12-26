#pragma once

#include <cstddef>
#include <cstdint>

namespace AiProxyClient {

enum class Mode : uint8_t { Translate, Summarize, Explain };
enum class Status : uint8_t { Ok, Unconfigured, Offline, LowMemory, Busy, ClockUnset, RequestFailed };

struct Result {
  Status status = Status::Unconfigured;
  bool truncated = false;
  char text[3584] = {};
  char error[128] = {};
};

struct ChatTurn {
  bool isUser = true;
  char text[512] = {};
};

constexpr const char* CONFIG_PATH = "/.crosspoint/ai_proxy.json";
constexpr size_t MAX_CONFIG_BYTES = 1024;
constexpr size_t MAX_URL_LEN = 256;
constexpr size_t MAX_TOKEN_LEN = 256;
constexpr size_t MAX_INPUT_BYTES = 3072;
constexpr size_t MAX_CHAT_TURNS = 8;
constexpr size_t MAX_REQUEST_BYTES = 4096;
constexpr size_t MAX_RESPONSE_BYTES = 4608;
constexpr size_t MIN_INTERNAL_HEAP_BYTES = 90 * 1024;

// Loads {"url":"https://...","token":"..."} from /.crosspoint/ai_proxy.json.
// Returns false if missing, malformed, or if url does not start with https://.
bool loadConfig(char* urlOut, size_t urlCap, char* tokenOut, size_t tokenCap);

// Sends a bounded HTTPS POST to the user's configured AI proxy (/v1/ai).
// Uses hardened SecureHttpClient + TlsTrust::pem() (never setInsecure()).
Result request(Mode mode, const char* inputText, const char* targetLang = "Indonesian");

// Sends up to the last MAX_CHAT_TURNS turns to the user's configured AI proxy (/v1/chat).
// Uses the exact same hardened TLS and preflight checks as request().
Result chat(const ChatTurn* turns, size_t turnCount, const char* systemPrompt = nullptr);

const char* statusMessage(Status status);

}  // namespace AiProxyClient
