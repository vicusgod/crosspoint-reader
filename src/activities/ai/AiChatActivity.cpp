#include "AiChatActivity.h"

#include "components/BeenderDotGrid.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "MappedInputManager.h"
#include "SamTts.h"
#include "activities/ActivityManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "fontIds.h"

#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR_BUILD)
#include <AudioManager.h>
#include <esp_heap_caps.h>
#endif

#if defined(FREEINK_DEVICE_METALIO_EINK4)
namespace {
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kDotSpacing = 12;

// Chat mode layout
constexpr int kWelcomeY = 110;
constexpr int kWelcomeH = 420;
constexpr int kStarterCount = 3;
constexpr int kStarterStartY = 276;
constexpr int kStarterH = 50;
constexpr int kStarterGap = 12;
constexpr int kMsgTopY = 80;
constexpr int kMsgBottomY = 656;
constexpr int kDockY = 674;
constexpr int kDockH = 112;
constexpr int kDockBtnY = 716;
constexpr int kDockBtnH = 52;
constexpr int kDockBtnGap = 10;
constexpr int kTypeBtnW = 204;
constexpr int kMicBtnW = 98;
constexpr int kVoiceBtnW = 98;

// Voice mode layout
constexpr int kVoiceCardY = 92;
constexpr int kVoiceCardH = 576;
constexpr int kVoiceBackY = 728;
constexpr int kVoiceBackH = 58;

constexpr const char* kStarterPrompts[kStarterCount] = {
    "Summarize AI agents",
    "Explain like I'm 5",
    "Today's reading idea",
};

constexpr const char* kVoiceStages[4] = {"IDLE", "LISTEN", "THINK", "SPEAK"};

void drawDotGridBackground(const GfxRenderer& renderer, int pageW, int pageH) {
  beender::drawDotGrid(renderer, pageW, pageH, kDotSpacing, 6);
}

void drawStickerCard(const GfxRenderer& renderer, int x, int y, int w, int h, int radius, bool selected = false) {
  if (selected) {
    renderer.fillRoundedRect(x, y, w, h, radius, Color::Black);
    return;
  }
  renderer.fillRoundedRect(x + 3, y + 3, w, h, radius, Color::Black);
  renderer.fillRoundedRect(x, y, w, h, radius, Color::White);
  renderer.drawRoundedRect(x, y, w, h, 2, radius, true);
}

std::vector<std::string> wrapLines(const GfxRenderer& renderer, const char* text, int fontId, int maxWidth,
                                   int maxLines = 16) {
  std::vector<std::string> out;
  if (!text || text[0] == '\0' || maxWidth <= 0) return out;

  const char* p = text;
  while (*p != '\0' && static_cast<int>(out.size()) < maxLines) {
    const char* nl = std::strchr(p, '\n');
    const size_t segLen = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
    if (segLen == 0) {
      out.emplace_back("");
    } else {
      std::string seg(p, segLen);
      const int remain = maxLines - static_cast<int>(out.size());
      auto wrapped = renderer.wrappedText(fontId, seg.c_str(), maxWidth, remain, EpdFontFamily::REGULAR);
      for (auto& line : wrapped) out.push_back(std::move(line));
    }
    if (!nl) break;
    p = nl + 1;
  }
  return out;
}
}  // namespace
#endif

AiChatActivity::AiChatActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onBack)
    : Activity("AiChat", renderer, mappedInput), onBackCallback_(std::move(onBack)) {}

void AiChatActivity::onEnter() {
  Activity::onEnter();
  requestUpdate();
}

void AiChatActivity::goBack() {
  if (voiceMode_) {
    voiceMode_ = false;
    voiceState_ = VoiceState::Ready;
    requestUpdate();
    return;
  }
  if (onBackCallback_) {
    onBackCallback_();
  } else {
    activityManager.popActivity();
  }
}

void AiChatActivity::clearChat() {
  turnCount_ = 0;
  pendingSend_ = false;
  statusBanner_[0] = '\0';
  requestUpdate();
}

void AiChatActivity::setStatus(const char* msg) {
  if (!msg) {
    statusBanner_[0] = '\0';
    return;
  }
  std::strncpy(statusBanner_, msg, sizeof(statusBanner_) - 1);
  statusBanner_[sizeof(statusBanner_) - 1] = '\0';
  utf8SafeTruncateBuffer(statusBanner_, std::strlen(statusBanner_));
}

void AiChatActivity::appendTurn(const bool isUser, const char* text) {
  if (!text || text[0] == '\0') return;
  if (turnCount_ >= kMaxTurns) {
    for (size_t i = 1; i < kMaxTurns; ++i) turns_[i - 1] = turns_[i];
    turnCount_ = kMaxTurns - 1;
  }
  auto& slot = turns_[turnCount_++];
  slot.isUser = isUser;
  std::strncpy(slot.text, text, sizeof(slot.text) - 1);
  slot.text[sizeof(slot.text) - 1] = '\0';
  utf8SafeTruncateBuffer(slot.text, std::strlen(slot.text));
}

void AiChatActivity::submitPrompt(const char* prompt) {
  if (!prompt || prompt[0] == '\0' || pendingSend_) return;
  statusBanner_[0] = '\0';
  appendTurn(true, prompt);
  pendingSend_ = true;
  requestUpdate();
}

void AiChatActivity::executePendingChat() {
  pendingSend_ = false;
  const AiProxyClient::Result res =
      AiProxyClient::chat(turns_, turnCount_, "Be concise and clear for an e-ink reader screen.");
  if (res.status == AiProxyClient::Status::Ok) {
    appendTurn(false, res.text[0] != '\0' ? res.text : "(Empty reply)");
    statusBanner_[0] = '\0';
  } else {
    setStatus(AiProxyClient::statusMessage(res.status));
  }
  requestUpdate();
}

void AiChatActivity::openKeyboard() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, "Message AI", "", 240,
                                                           InputType::Text);
  if (!keyboard) {
    setStatus("Out of memory for keyboard.");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (result.isCancelled) return;
    const auto& entered = std::get<KeyboardResult>(result.data).text;
    if (!entered.empty()) {
      submitPrompt(entered.c_str());
    }
  });
}

void AiChatActivity::loop() {
  if (pendingSend_) {
    executePendingChat();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    goBack();
    return;
  }

#if defined(FREEINK_DEVICE_METALIO_EINK4)
  const int pageWidth = renderer.getScreenWidth();
  const int contentW = pageWidth - 2 * kMarginX;
  int col = -1;

  // Header left (< Back / < Chat)
  auto hit = mappedInput.colTouch(col, kMarginX, 110, 1, kHeaderY, kHeaderY + kHeaderH, 110);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) goBack();
    return;
  }

  if (voiceMode_) {
    // Tapping the voice card runs offline SamTts (16 kHz mono 16-bit PCM WAV).
    hit = mappedInput.colTouch(col, kMarginX, contentW, 1, kVoiceCardY, kVoiceCardY + kVoiceCardH, contentW);
    if (hit != MappedInputManager::RowTouch::None) {
      if (hit != MappedInputManager::RowTouch::Down) {
        const char* phrase = "Hello from beender offline text to speech.";
        for (int i = static_cast<int>(turnCount_) - 1; i >= 0; --i) {
          if (!turns_[i].isUser && turns_[i].text[0] != '\0') {
            phrase = turns_[i].text;
            break;
          }
        }
        voiceState_ = VoiceState::Speaking;
        size_t wavLen = 0;
#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR_BUILD)
        static uint8_t* sWavBuf = nullptr;
        static freeink::AudioManager sAudio;
        constexpr size_t kMaxWavBytes = 44 + 16000u * 10u * 2u;
        if (!sWavBuf) {
          sWavBuf = static_cast<uint8_t*>(heap_caps_malloc(kMaxWavBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (sWavBuf && SamTts::synthesizeToWav16k(phrase, sWavBuf, kMaxWavBytes, wavLen)) {
          sAudio.stop();
          if (sAudio.begin() && sAudio.playBuffer(sWavBuf, wavLen, false)) {
            char msg[64] = {};
            std::snprintf(msg, sizeof(msg), "Playing offline TTS (%.1fs WAV)",
                          wavLen > 44 ? static_cast<double>(wavLen - 44) / 32000.0 : 0.0);
            setStatus(msg);
          } else {
            setStatus("Offline WAV ready, speaker init failed.");
          }
        } else {
          setStatus("Offline TTS synthesis failed (PSRAM/input).");
        }
#else
        if (SamTts::synthesizeToWavFile16k(phrase, "/tmp/beender_sam_last.wav", wavLen)) {
          char msg[64] = {};
          std::snprintf(msg, sizeof(msg), "Offline WAV saved (%.1fs, 16 kHz)",
                        wavLen > 44 ? static_cast<double>(wavLen - 44) / 32000.0 : 0.0);
          setStatus(msg);
        } else {
          setStatus("Offline TTS synthesis failed.");
        }
#endif
        requestUpdate();
      }
      return;
    }
    // Bottom "Back to Chat" pill
    hit = mappedInput.colTouch(col, kMarginX, contentW, 1, kVoiceBackY, kVoiceBackY + kVoiceBackH, contentW);
    if (hit != MappedInputManager::RowTouch::None) {
      if (hit != MappedInputManager::RowTouch::Down) {
        voiceMode_ = false;
        voiceState_ = VoiceState::Ready;
        statusBanner_[0] = '\0';
        requestUpdate();
      }
      return;
    }
    return;
  }

  // Header right (New pill)
  hit = mappedInput.colTouch(col, pageWidth - kMarginX - 96, 96, 1, kHeaderY, kHeaderY + kHeaderH, 96);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) clearChat();
    return;
  }

  // Starter prompt pills when chat is empty
  if (turnCount_ == 0) {
    int row = -1;
    const auto sHit = mappedInput.rowTouch(row, kStarterStartY, kStarterH + kStarterGap, kStarterCount,
                                           kMarginX + 20, kMarginX + contentW - 20, kStarterH);
    if (sHit != MappedInputManager::RowTouch::None) {
      if (sHit != MappedInputManager::RowTouch::Down && row >= 0 && row < kStarterCount) {
        submitPrompt(kStarterPrompts[row]);
      }
      return;
    }
  }

  // Bottom composer dock buttons: [Type] [Mic] [Voice]
  const int dockStartX = kMarginX + (contentW - (kTypeBtnW + kMicBtnW + kVoiceBtnW + 2 * kDockBtnGap)) / 2;
  hit = mappedInput.colTouch(col, dockStartX, kTypeBtnW, 1, kDockBtnY, kDockBtnY + kDockBtnH, kTypeBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) openKeyboard();
    return;
  }
  const int micX = dockStartX + kTypeBtnW + kDockBtnGap;
  hit = mappedInput.colTouch(col, micX, kMicBtnW, 1, kDockBtnY, kDockBtnY + kDockBtnH, kMicBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) {
      setStatus("Voice input needs hardware mic.");
      requestUpdate();
    }
    return;
  }
  const int voiceX = micX + kMicBtnW + kDockBtnGap;
  hit = mappedInput.colTouch(col, voiceX, kVoiceBtnW, 1, kDockBtnY, kDockBtnY + kDockBtnH, kVoiceBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) {
      voiceMode_ = true;
      voiceState_ = VoiceState::Ready;
      setStatus("I2S mic + 16 kHz WAV TTS require metalio_eink4 hardware.");
      requestUpdate();
    }
    return;
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (voiceMode_) {
      voiceState_ = static_cast<VoiceState>((static_cast<int>(voiceState_) + 1) % 4);
      requestUpdate();
    } else {
      openKeyboard();
    }
  }
}

void AiChatActivity::render(RenderLock&&) {
#if defined(FREEINK_DEVICE_METALIO_EINK4)
  if (voiceMode_) {
    renderVoiceMode();
  } else {
    renderChatMode();
  }
#else
  (void)renderer;
#endif
}

void AiChatActivity::renderChatMode() {
#if defined(FREEINK_DEVICE_METALIO_EINK4)
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  renderer.clearScreen();
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  // --- 1. Solid BLACK rounded top header (< Back | ai | New) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrY = kHeaderY + (kHeaderH - ui10H) / 2;
  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrY, "< Back", false, EpdFontFamily::BOLD);

  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, "ai", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "ai", false,
                    EpdFontFamily::BOLD);

  const int newW = renderer.getTextWidth(UI_10_FONT_ID, "New", EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - newW, hdrY, "New", false, EpdFontFamily::BOLD);

  // --- 2. Message Area (welcome card with starter pills OR chat bubbles) ---
  if (turnCount_ == 0) {
    drawStickerCard(renderer, kMarginX, kWelcomeY, contentW, kWelcomeH, 10, false);

    constexpr int badgeW = 104;
    const int badgeX = (pageWidth - badgeW) / 2;
    renderer.fillRoundedRect(badgeX, kWelcomeY + 26, badgeW, 24, 5, Color::Black);
    const int bw = renderer.getTextWidth(SMALL_FONT_ID, "BEENDER AI", EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, badgeX + (badgeW - bw) / 2, kWelcomeY + 26 + (24 - smallH) / 2, "BEENDER AI",
                      false, EpdFontFamily::BOLD);

    const char* heading = "Ask anything";
    const int hw = renderer.getTextWidth(UI_12_FONT_ID, heading, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, (pageWidth - hw) / 2, kWelcomeY + 66, heading, true, EpdFontFamily::BOLD);

    const char* sub = "Private chat via your HTTPS proxy.";
    const int sw = renderer.getTextWidth(SMALL_FONT_ID, sub, EpdFontFamily::REGULAR);
    renderer.drawText(SMALL_FONT_ID, (pageWidth - sw) / 2, kWelcomeY + 102, sub, true, EpdFontFamily::REGULAR);

    for (int i = 0; i < kStarterCount; ++i) {
      const int sy = kStarterStartY + i * (kStarterH + kStarterGap);
      const int sx = kMarginX + 20;
      const int swPill = contentW - 40;
      renderer.fillRoundedRect(sx + 2, sy + 2, swPill, kStarterH, 8, Color::Black);
      renderer.fillRoundedRect(sx, sy, swPill, kStarterH, 8, Color::White);
      renderer.drawRoundedRect(sx, sy, swPill, kStarterH, 2, 8, true);
      const int pw = renderer.getTextWidth(UI_10_FONT_ID, kStarterPrompts[i], EpdFontFamily::BOLD);
      renderer.drawText(UI_10_FONT_ID, sx + (swPill - pw) / 2, sy + (kStarterH - ui10H) / 2, kStarterPrompts[i], true,
                        EpdFontFamily::BOLD);
    }
  } else {
    // Draw newest turns bottom-up so latest messages are always visible cleanly.
    int bottomY = kMsgBottomY;
    if (pendingSend_) {
      constexpr int thinkW = 136;
      constexpr int thinkH = 38;
      bottomY -= thinkH;
      drawStickerCard(renderer, kMarginX, bottomY, thinkW, thinkH, 8, false);
      renderer.drawText(SMALL_FONT_ID, kMarginX + 14, bottomY + (thinkH - smallH) / 2, "Thinking...", true,
                        EpdFontFamily::BOLD);
      bottomY -= 12;
    }

    for (int idx = static_cast<int>(turnCount_) - 1; idx >= 0; --idx) {
      const auto& turn = turns_[static_cast<size_t>(idx)];
      const int maxBubbleW = turn.isUser ? 344 : 368;
      const int innerW = maxBubbleW - 28;
      const auto lines = wrapLines(renderer, turn.text, SMALL_FONT_ID, innerW, 12);
      if (lines.empty()) continue;

      const int bubbleH = std::max(40, static_cast<int>(lines.size()) * smallH + 20);
      if (bottomY - bubbleH < kMsgTopY) break;
      const int by = bottomY - bubbleH;
      const int bx = turn.isUser ? (kMarginX + contentW - maxBubbleW) : kMarginX;

      if (turn.isUser) {
        renderer.fillRoundedRect(bx, by, maxBubbleW, bubbleH, 10, Color::Black);
      } else {
        drawStickerCard(renderer, bx, by, maxBubbleW, bubbleH, 10, false);
      }

      int ly = by + 10;
      for (const auto& line : lines) {
        renderer.drawText(SMALL_FONT_ID, bx + 14, ly, line.c_str(), !turn.isUser, EpdFontFamily::REGULAR);
        ly += smallH;
      }
      bottomY = by - 12;
    }
  }

  // --- 3. Bottom Composer Dock ([Type] [Mic] [Voice], exact 14px bottom margin) ---
  drawStickerCard(renderer, kMarginX, kDockY, contentW, kDockH, 10, false);

  const char* dockHint = statusBanner_[0] != '\0' ? statusBanner_ : "Private proxy  /  E-Ink chat";
  const std::string truncHint = renderer.truncatedText(SMALL_FONT_ID, dockHint, contentW - 28);
  renderer.drawText(SMALL_FONT_ID, kMarginX + 14, kDockY + 14, truncHint.c_str(), true,
                    statusBanner_[0] != '\0' ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);

  const int dockStartX = kMarginX + (contentW - (kTypeBtnW + kMicBtnW + kVoiceBtnW + 2 * kDockBtnGap)) / 2;
  // [Type] solid black primary pill
  renderer.fillRoundedRect(dockStartX, kDockBtnY, kTypeBtnW, kDockBtnH, 8, Color::Black);
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, "Type", EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, dockStartX + (kTypeBtnW - tw) / 2, kDockBtnY + (kDockBtnH - ui10H) / 2, "Type",
                    false, EpdFontFamily::BOLD);

  // [Mic] outlined pill
  const int micX = dockStartX + kTypeBtnW + kDockBtnGap;
  renderer.fillRoundedRect(micX, kDockBtnY, kMicBtnW, kDockBtnH, 8, Color::White);
  renderer.drawRoundedRect(micX, kDockBtnY, kMicBtnW, kDockBtnH, 2, 8, true);
  const int mw = renderer.getTextWidth(UI_10_FONT_ID, "Mic", EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, micX + (kMicBtnW - mw) / 2, kDockBtnY + (kDockBtnH - ui10H) / 2, "Mic", true,
                    EpdFontFamily::BOLD);

  // [Voice] outlined pill
  const int voiceX = micX + kMicBtnW + kDockBtnGap;
  renderer.fillRoundedRect(voiceX, kDockBtnY, kVoiceBtnW, kDockBtnH, 8, Color::White);
  renderer.drawRoundedRect(voiceX, kDockBtnY, kVoiceBtnW, kDockBtnH, 2, 8, true);
  const int vw = renderer.getTextWidth(UI_10_FONT_ID, "Voice", EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, voiceX + (kVoiceBtnW - vw) / 2, kDockBtnY + (kDockBtnH - ui10H) / 2, "Voice", true,
                    EpdFontFamily::BOLD);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
#endif
}

void AiChatActivity::renderVoiceMode() {
#if defined(FREEINK_DEVICE_METALIO_EINK4)
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  renderer.clearScreen();
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  // --- 1. Solid BLACK top header (< Chat | voice | XX%) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrY = kHeaderY + (kHeaderH - ui10H) / 2;
  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrY, "< Chat", false, EpdFontFamily::BOLD);

  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, "voice", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "voice", false,
                    EpdFontFamily::BOLD);

  const uint16_t battPct = powerManager.getBatteryPercentage();
  char battBuf[8];
  snprintf(battBuf, sizeof(battBuf), "%u%%", static_cast<unsigned>(std::min<uint16_t>(battPct, 100)));
  const int battW = renderer.getTextWidth(UI_10_FONT_ID, battBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - battW, hdrY, battBuf, false, EpdFontFamily::BOLD);

  // --- 2. Voice Conversation Sticker Card ---
  drawStickerCard(renderer, kMarginX, kVoiceCardY, contentW, kVoiceCardH, 12, false);

  // 4-stage pipeline pills: IDLE | LISTEN | THINK | SPEAK
  const int stageGap = 8;
  const int stageW = (contentW - 40 - 3 * stageGap) / 4;
  const int stageStartX = kMarginX + 20;
  const int stageY = kVoiceCardY + 26;
  const int activeIdx = static_cast<int>(voiceState_);
  for (int i = 0; i < 4; ++i) {
    const int sx = stageStartX + i * (stageW + stageGap);
    const bool act = (i == activeIdx);
    if (act) {
      renderer.fillRoundedRect(sx, stageY, stageW, 28, 6, Color::Black);
    } else {
      renderer.drawRoundedRect(sx, stageY, stageW, 28, 1, 6, true);
    }
    const int sw = renderer.getTextWidth(SMALL_FONT_ID, kVoiceStages[i], EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, sx + (stageW - sw) / 2, stageY + (28 - smallH) / 2, kVoiceStages[i], !act,
                      EpdFontFamily::BOLD);
  }

  // Big centered interactive orb (rounded square badge)
  constexpr int orbSize = 188;
  const int orbX = (pageWidth - orbSize) / 2;
  const int orbY = kVoiceCardY + 128;
  const bool orbInverted = (voiceState_ != VoiceState::Ready);
  if (orbInverted) {
    renderer.fillRoundedRect(orbX, orbY, orbSize, orbSize, orbSize / 2, Color::Black);
  } else {
    renderer.fillRoundedRect(orbX + 4, orbY + 4, orbSize, orbSize, orbSize / 2, Color::Black);
    renderer.fillRoundedRect(orbX, orbY, orbSize, orbSize, orbSize / 2, Color::White);
    renderer.drawRoundedRect(orbX, orbY, orbSize, orbSize, 3, orbSize / 2, true);
  }

  const char* orbTitle = "READY";
  const char* orbSub = "Tap to speak";
  if (voiceState_ == VoiceState::Listening) {
    orbTitle = "LISTENING";
    orbSub = "Hardware mic";
  } else if (voiceState_ == VoiceState::Thinking) {
    orbTitle = "THINKING";
    orbSub = "Proxy chat";
  } else if (voiceState_ == VoiceState::Speaking) {
    orbTitle = "SPEAKING";
    orbSub = "16 kHz WAV";
  }
  const int otW = renderer.getTextWidth(UI_12_FONT_ID, orbTitle, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - otW) / 2, orbY + orbSize / 2 - ui12H, orbTitle, !orbInverted,
                    EpdFontFamily::BOLD);
  const int osW = renderer.getTextWidth(SMALL_FONT_ID, orbSub, EpdFontFamily::REGULAR);
  renderer.drawText(SMALL_FONT_ID, (pageWidth - osW) / 2, orbY + orbSize / 2 + 8, orbSub, !orbInverted,
                    EpdFontFamily::REGULAR);

  // Honest hardware note inside card
  const char* noteText = statusBanner_[0] != '\0'
                             ? statusBanner_
                             : "Tap orb to speak offline via SamTts (16 kHz WAV).";
  const auto noteLines =
      renderer.wrappedText(SMALL_FONT_ID, noteText, contentW - 56, 3);
  int ny = kVoiceCardY + kVoiceCardH - 86;
  for (const auto& line : noteLines) {
    const int lw = renderer.getTextWidth(SMALL_FONT_ID, line.c_str(), EpdFontFamily::REGULAR);
    renderer.drawText(SMALL_FONT_ID, (pageWidth - lw) / 2, ny, line.c_str(), true, EpdFontFamily::REGULAR);
    ny += smallH;
  }

  // --- 3. Bottom "Back to Chat" solid black pill (14px bottom margin) ---
  renderer.fillRoundedRect(kMarginX, kVoiceBackY, contentW, kVoiceBackH, 8, Color::Black);
  const char* backLabel = "Back to Chat";
  const int blW = renderer.getTextWidth(UI_10_FONT_ID, backLabel, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, (pageWidth - blW) / 2, kVoiceBackY + (kVoiceBackH - ui10H) / 2, backLabel, false,
                    EpdFontFamily::BOLD);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
#endif
}
