#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "activities/Activity.h"
#include "network/AiProxyClient.h"

class AiSheetActivity final : public Activity {
 public:
  explicit AiSheetActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string sourceText,
                           std::function<void()> onBack = nullptr);

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum class ViewState : uint8_t { Idle, Running, Done, Error };

  std::string sourceText_;
  std::function<void()> onBackCallback_;
  AiProxyClient::Mode mode_ = AiProxyClient::Mode::Translate;
  ViewState state_ = ViewState::Idle;
  AiProxyClient::Result result_{};
  int page_ = 0;
  int totalPages_ = 1;
  bool pendingRun_ = false;
  bool firstRenderDone_ = false;

  void goBack();
  void selectMode(AiProxyClient::Mode mode);
  void startRequest();
  void executePendingRequest();
  void paginateResult();
  void stepPage(int delta);
};
