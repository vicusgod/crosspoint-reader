#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "activities/Activity.h"
#include "network/AiProxyClient.h"

class AiChatActivity final : public Activity {
 public:
  explicit AiChatActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                          std::function<void()> onBack = nullptr);

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static constexpr size_t kMaxTurns = 8;

  enum class VoiceState : uint8_t { Ready, Listening, Thinking, Speaking };

  std::function<void()> onBackCallback_;
  AiProxyClient::ChatTurn turns_[kMaxTurns]{};
  size_t turnCount_ = 0;
  bool voiceMode_ = false;
  VoiceState voiceState_ = VoiceState::Ready;
  bool pendingSend_ = false;
  char statusBanner_[160] = {};

  void goBack();
  void clearChat();
  void setStatus(const char* msg);
  void appendTurn(bool isUser, const char* text);
  void submitPrompt(const char* prompt);
  void executePendingChat();
  void openKeyboard();
  void renderChatMode();
  void renderVoiceMode();
};
