#include "AiProxyClient.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <Utf8.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "network/TlsTrust.h"

#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR_BUILD)
#include <WiFi.h>
#include <esp_heap_caps.h>
#endif

namespace {

void copyUtf8Safe(char* dst, size_t dstCap, const char* src) {
  if (!dst || dstCap == 0) return;
  if (!src || src[0] == '\0') {
    dst[0] = '\0';
    return;
  }
  const int maxBytes = static_cast<int>(std::min<size_t>(strlen(src), dstCap - 1));
  const int safeLen = utf8SafeTruncateBuffer(src, maxBytes);
  memcpy(dst, src, static_cast<size_t>(safeLen));
  dst[safeLen] = '\0';
}

bool startsWithHttps(const char* url) {
  if (!url) return false;
  static constexpr char kHttps[] = "https://";
  for (size_t i = 0; i < sizeof(kHttps) - 1; ++i) {
    if (url[i] == '\0' || static_cast<char>(tolower(static_cast<unsigned char>(url[i]))) != kHttps[i]) {
      return false;
    }
  }
  return url[sizeof(kHttps) - 1] != '\0';
}

const char* modeName(AiProxyClient::Mode mode) {
  switch (mode) {
    case AiProxyClient::Mode::Translate:
      return "translate";
    case AiProxyClient::Mode::Summarize:
      return "summarize";
    case AiProxyClient::Mode::Explain:
      return "explain";
  }
  return "explain";
}

void buildEndpointUrl(const char* baseUrl, const char* suffix, char* out, size_t outCap) {
  if (!out || outCap == 0) return;
  out[0] = '\0';
  if (!baseUrl || baseUrl[0] == '\0') return;
  const size_t baseLen = strlen(baseUrl);
  size_t trimLen = baseLen;
  while (trimLen > 0 && baseUrl[trimLen - 1] == '/') --trimLen;

  // Strip a trailing /v1/ai or /v1/chat if the user pasted a full endpoint URL.
  static constexpr const char* kKnownSuffixes[] = {"/v1/ai", "/v1/chat"};
  for (const char* known : kKnownSuffixes) {
    const size_t kLen = strlen(known);
    if (trimLen >= kLen && strncmp(baseUrl + trimLen - kLen, known, kLen) == 0) {
      trimLen -= kLen;
      while (trimLen > 0 && baseUrl[trimLen - 1] == '/') --trimLen;
      break;
    }
  }
  snprintf(out, outCap, "%.*s%s", static_cast<int>(trimLen), baseUrl, suffix ? suffix : "");
}

bool preflight(char* baseUrl, size_t baseUrlCap, char* token, size_t tokenCap, AiProxyClient::Result& res) {
  if (!AiProxyClient::loadConfig(baseUrl, baseUrlCap, token, tokenCap)) {
    res.status = AiProxyClient::Status::Unconfigured;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return false;
  }
  if (!TlsTrust::isClockValid()) {
    res.status = AiProxyClient::Status::ClockUnset;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return false;
  }
#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR_BUILD)
  if (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    res.status = AiProxyClient::Status::Offline;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return false;
  }
  if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < AiProxyClient::MIN_INTERNAL_HEAP_BYTES) {
    res.status = AiProxyClient::Status::LowMemory;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return false;
  }
#endif
  return true;
}

AiProxyClient::Result postJson(const char* endpointUrl, const char* token, const char* reqBuf, size_t reqLen,
                               const char* textField) {
  AiProxyClient::Result res;
  const auto respBuf = makeUniqueNoThrow<char[]>(AiProxyClient::MAX_RESPONSE_BYTES + 1);
  if (!respBuf) {
    res.status = AiProxyClient::Status::LowMemory;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return res;
  }
  size_t respLen = 0;
  bool respOverflow = false;

  freeink::SecureHttpClient http;
  size_t caLen = 0;
  http.setCACert(TlsTrust::pem(caLen));
  http.setTimeout(25000);
  http.setReuse(false);
  http.setUserAgent("beender/metalio_eink4");

  if (!http.begin(endpointUrl)) {
    res.status = AiProxyClient::Status::Unconfigured;
    copyUtf8Safe(res.error, sizeof(res.error), "Invalid proxy URL");
    return res;
  }

  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");
  if (token && token[0] != '\0') {
    char authHeader[AiProxyClient::MAX_TOKEN_LEN + 8] = {};
    snprintf(authHeader, sizeof(authHeader), "Bearer %s", token);
    http.addHeader("Authorization", authHeader);
  }

  const int httpCode = http.sendRequest("POST", reinterpret_cast<const uint8_t*>(reqBuf), reqLen,
                                        [&](const uint8_t* data, size_t len) -> bool {
                                          if (respLen + len > AiProxyClient::MAX_RESPONSE_BYTES) {
                                            respOverflow = true;
                                            return false;
                                          }
                                          memcpy(respBuf.get() + respLen, data, len);
                                          respLen += len;
                                          return true;
                                        });
  http.end();

#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR_BUILD)
  if (http.busy()) {
    res.status = AiProxyClient::Status::Busy;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return res;
  }
  if (http.lowMemory()) {
    res.status = AiProxyClient::Status::LowMemory;
    copyUtf8Safe(res.error, sizeof(res.error), AiProxyClient::statusMessage(res.status));
    return res;
  }
#endif
  if (httpCode < 0) {
    res.status = AiProxyClient::Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), respOverflow ? "Response too large" : "HTTPS connection failed");
    return res;
  }

  respBuf[respLen] = '\0';
  JsonDocument respDoc;
  const bool parsed = (respLen > 0) && (deserializeJson(respDoc, respBuf.get(), respLen) == DeserializationError::Ok);

  if (httpCode >= 200 && httpCode < 300 && parsed && (respDoc["ok"] | false)) {
    const char* text = respDoc[textField] | "";
    copyUtf8Safe(res.text, sizeof(res.text), text);
    res.truncated = (respDoc["truncated"] | false) || (strlen(text) > strlen(res.text));
    res.status = AiProxyClient::Status::Ok;
    return res;
  }

  res.status = AiProxyClient::Status::RequestFailed;
  const char* serverErr = parsed ? (respDoc["error"] | "") : "";
  if (serverErr[0] != '\0') {
    copyUtf8Safe(res.error, sizeof(res.error), serverErr);
  } else {
    char codeBuf[48];
    snprintf(codeBuf, sizeof(codeBuf), "Proxy returned HTTP %d", httpCode);
    copyUtf8Safe(res.error, sizeof(res.error), codeBuf);
  }
  return res;
}

}  // namespace

namespace AiProxyClient {

bool loadConfig(char* urlOut, size_t urlCap, char* tokenOut, size_t tokenCap) {
  if (urlOut && urlCap > 0) urlOut[0] = '\0';
  if (tokenOut && tokenCap > 0) tokenOut[0] = '\0';
  if (!urlOut || urlCap == 0) return false;
  if (!Storage.exists(CONFIG_PATH)) return false;

  HalFile file = Storage.open(CONFIG_PATH);
  if (!file) return false;

  const size_t fileSize = file.size();
  if (fileSize == 0 || fileSize > MAX_CONFIG_BYTES) {
    file.close();
    return false;
  }

  const auto buf = makeUniqueNoThrow<char[]>(fileSize + 1);
  if (!buf) {
    file.close();
    return false;
  }
  const int got = file.read(buf.get(), fileSize);
  file.close();
  if (got <= 0) return false;
  buf[got] = '\0';

  JsonDocument doc;
  if (deserializeJson(doc, buf.get(), static_cast<size_t>(got)) != DeserializationError::Ok) {
    return false;
  }

  const char* url = doc["url"] | "";
  if (!startsWithHttps(url) || strlen(url) >= urlCap) {
    return false;
  }
  strncpy(urlOut, url, urlCap - 1);
  urlOut[urlCap - 1] = '\0';

  if (tokenOut && tokenCap > 0) {
    const char* token = doc["token"] | "";
    if (token[0] != '\0') {
      strncpy(tokenOut, token, tokenCap - 1);
      tokenOut[tokenCap - 1] = '\0';
    }
  }
  return true;
}

const char* statusMessage(Status status) {
  switch (status) {
    case Status::Ok:
      return "OK";
    case Status::Unconfigured:
      return "Add /.crosspoint/ai_proxy.json with an https:// url";
    case Status::Offline:
      return "Connect to Wi-Fi first";
    case Status::LowMemory:
      return "Not enough memory for HTTPS right now";
    case Status::Busy:
      return "Network busy, please try again";
    case Status::ClockUnset:
      return "Set device clock before using HTTPS";
    case Status::RequestFailed:
      return "AI request failed";
  }
  return "AI request failed";
}

Result request(Mode mode, const char* inputText, const char* targetLang) {
  Result res;

#if !defined(FREEINK_DEVICE_METALIO_EINK4)
  (void)mode;
  (void)inputText;
  (void)targetLang;
  res.status = Status::Unconfigured;
  copyUtf8Safe(res.error, sizeof(res.error), statusMessage(res.status));
  return res;
#else
  char baseUrl[MAX_URL_LEN] = {};
  char token[MAX_TOKEN_LEN] = {};
  if (!preflight(baseUrl, sizeof(baseUrl), token, sizeof(token), res)) return res;

  if (!inputText || inputText[0] == '\0') {
    res.status = Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), "No text selected");
    return res;
  }

  char endpointUrl[MAX_URL_LEN + 16] = {};
  buildEndpointUrl(baseUrl, "/v1/ai", endpointUrl, sizeof(endpointUrl));

  const auto reqBuf = makeUniqueNoThrow<char[]>(MAX_REQUEST_BYTES);
  const auto trimmedInput = makeUniqueNoThrow<char[]>(MAX_INPUT_BYTES + 1);
  if (!reqBuf || !trimmedInput) {
    res.status = Status::LowMemory;
    copyUtf8Safe(res.error, sizeof(res.error), statusMessage(res.status));
    return res;
  }
  copyUtf8Safe(trimmedInput.get(), MAX_INPUT_BYTES + 1, inputText);

  JsonDocument reqDoc;
  reqDoc["mode"] = modeName(mode);
  reqDoc["text"] = trimmedInput.get();
  if (targetLang && targetLang[0] != '\0') {
    reqDoc["targetLang"] = targetLang;
  }
  const size_t reqLen = serializeJson(reqDoc, reqBuf.get(), MAX_REQUEST_BYTES);
  if (reqLen == 0 || reqLen >= MAX_REQUEST_BYTES) {
    res.status = Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), "Request too large");
    return res;
  }

  return postJson(endpointUrl, token, reqBuf.get(), reqLen, "text");
#endif
}

Result chat(const ChatTurn* turns, size_t turnCount, const char* systemPrompt) {
  Result res;

#if !defined(FREEINK_DEVICE_METALIO_EINK4)
  (void)turns;
  (void)turnCount;
  (void)systemPrompt;
  res.status = Status::Unconfigured;
  copyUtf8Safe(res.error, sizeof(res.error), statusMessage(res.status));
  return res;
#else
  char baseUrl[MAX_URL_LEN] = {};
  char token[MAX_TOKEN_LEN] = {};
  if (!preflight(baseUrl, sizeof(baseUrl), token, sizeof(token), res)) return res;

  if (!turns || turnCount == 0) {
    res.status = Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), "No message to send");
    return res;
  }

  char endpointUrl[MAX_URL_LEN + 16] = {};
  buildEndpointUrl(baseUrl, "/v1/chat", endpointUrl, sizeof(endpointUrl));

  const auto reqBuf = makeUniqueNoThrow<char[]>(MAX_REQUEST_BYTES);
  if (!reqBuf) {
    res.status = Status::LowMemory;
    copyUtf8Safe(res.error, sizeof(res.error), statusMessage(res.status));
    return res;
  }

  const size_t startIdx = (turnCount > MAX_CHAT_TURNS) ? (turnCount - MAX_CHAT_TURNS) : 0;
  JsonDocument reqDoc;
  if (systemPrompt && systemPrompt[0] != '\0') {
    reqDoc["system"] = systemPrompt;
  }
  JsonArray msgs = reqDoc["messages"].to<JsonArray>();
  for (size_t i = startIdx; i < turnCount; ++i) {
    if (turns[i].text[0] == '\0') continue;
    JsonObject m = msgs.add<JsonObject>();
    m["role"] = turns[i].isUser ? "user" : "assistant";
    m["content"] = turns[i].text;
  }
  if (msgs.size() == 0) {
    res.status = Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), "No message to send");
    return res;
  }

  const size_t reqLen = serializeJson(reqDoc, reqBuf.get(), MAX_REQUEST_BYTES);
  if (reqLen == 0 || reqLen >= MAX_REQUEST_BYTES) {
    res.status = Status::RequestFailed;
    copyUtf8Safe(res.error, sizeof(res.error), "Chat history too large");
    return res;
  }

  return postJson(endpointUrl, token, reqBuf.get(), reqLen, "reply");
#endif
}

}  // namespace AiProxyClient
