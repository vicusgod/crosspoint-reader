#include "AiSheetActivity.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "fontIds.h"

#if defined(FREEINK_DEVICE_METALIO_EINK4)
namespace {
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kModeY = 80;
constexpr int kModeH = 40;
constexpr int kModeGap = 10;
constexpr int kPrivacyY = 132;
constexpr int kPrivacyH = 54;
constexpr int kRunBtnW = 80;
constexpr int kRunBtnH = 34;
constexpr int kCardY = 200;
constexpr int kCardH = 524;
constexpr int kCardRadius = 10;
constexpr int kCardPadX = 18;
constexpr int kCardPadTop = 16;
constexpr int kFooterY = 738;
constexpr int kFooterH = 48;
constexpr int kFooterBtnW = 96;
constexpr int kDotSpacing = 12;
constexpr int kModeCount = 3;

const char* modeLabel(AiProxyClient::Mode mode) {
  switch (mode) {
    case AiProxyClient::Mode::Translate:
      return "Translate";
    case AiProxyClient::Mode::Summarize:
      return "Summarize";
    case AiProxyClient::Mode::Explain:
      return "Explain";
  }
  return "Translate";
}

const char* modeUpper(AiProxyClient::Mode mode) {
  switch (mode) {
    case AiProxyClient::Mode::Translate:
      return "TRANSLATE";
    case AiProxyClient::Mode::Summarize:
      return "SUMMARIZE";
    case AiProxyClient::Mode::Explain:
      return "EXPLAIN";
  }
  return "TRANSLATE";
}

void drawDotGridBackground(const GfxRenderer& renderer, int pageW, int pageH) {
  for (int y = 6; y < pageH; y += kDotSpacing) {
    for (int x = 6; x < pageW; x += kDotSpacing) {
      renderer.drawPixel(x, y, true);
    }
  }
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

// Wraps text into plain lines respecting explicit '\n' newlines for strict non-scrolling pagination.
std::vector<std::string> wrapLines(const GfxRenderer& renderer, const char* text, int fontId, int maxWidth) {
  std::vector<std::string> out;
  if (!text || text[0] == '\0' || maxWidth <= 0) return out;

  const char* p = text;
  while (*p != '\0') {
    const char* nl = std::strchr(p, '\n');
    const size_t segLen = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
    if (segLen == 0) {
      out.emplace_back("");
    } else {
      std::string seg(p, segLen);
      auto wrapped = renderer.wrappedText(fontId, seg.c_str(), maxWidth, 256, EpdFontFamily::REGULAR);
      for (auto& line : wrapped) out.push_back(std::move(line));
    }
    if (!nl) break;
    p = nl + 1;
  }
  return out;
}

int linesPerPage(const GfxRenderer& renderer) {
  const int bodyTop = kCardY + kCardPadTop + 38;
  const int bodyBottom = kCardY + kCardH - 18;
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
  return std::max(1, (bodyBottom - bodyTop) / std::max(1, lineH));
}
}  // namespace
#endif

AiSheetActivity::AiSheetActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string sourceText,
                                 std::function<void()> onBack)
    : Activity("AiSheet", renderer, mappedInput),
      sourceText_(std::move(sourceText)),
      onBackCallback_(std::move(onBack)) {}

void AiSheetActivity::onEnter() {
  Activity::onEnter();
  state_ = ViewState::Idle;
  page_ = 0;
  totalPages_ = 1;
  pendingRun_ = false;
  firstRenderDone_ = false;
  requestUpdate();
}

void AiSheetActivity::goBack() {
  if (onBackCallback_) {
    onBackCallback_();
  } else {
    activityManager.popActivity();
  }
}

void AiSheetActivity::selectMode(const AiProxyClient::Mode mode) {
  if (mode_ == mode) return;
  mode_ = mode;
  // Never auto-send when switching mode: wait for explicit Run tap.
  state_ = ViewState::Idle;
  page_ = 0;
  totalPages_ = 1;
  result_ = {};
  requestUpdate();
}

void AiSheetActivity::startRequest() {
  if (state_ == ViewState::Running || pendingRun_) return;
  state_ = ViewState::Running;
  pendingRun_ = true;
  page_ = 0;
  totalPages_ = 1;
  requestUpdate();
}

void AiSheetActivity::executePendingRequest() {
  pendingRun_ = false;
  result_ = AiProxyClient::request(mode_, sourceText_.c_str(), "Indonesian");
  if (result_.status == AiProxyClient::Status::Ok) {
    state_ = ViewState::Done;
    paginateResult();
  } else {
    state_ = ViewState::Error;
    page_ = 0;
    totalPages_ = 1;
  }
  requestUpdate();
}

void AiSheetActivity::paginateResult() {
#if defined(FREEINK_DEVICE_METALIO_EINK4)
  const int contentW = renderer.getScreenWidth() - 2 * kMarginX;
  const int textW = contentW - 2 * kCardPadX;
  const auto lines = wrapLines(renderer, result_.text, UI_10_FONT_ID, textW);
  const int perPage = linesPerPage(renderer);
  totalPages_ = std::max(1, static_cast<int>((lines.size() + perPage - 1) / perPage));
  page_ = std::clamp(page_, 0, totalPages_ - 1);
#else
  page_ = 0;
  totalPages_ = 1;
#endif
}

void AiSheetActivity::stepPage(const int delta) {
  if (state_ != ViewState::Done || totalPages_ <= 1) return;
  const int next = std::clamp(page_ + delta, 0, totalPages_ - 1);
  if (next != page_) {
    page_ = next;
    requestUpdate();
  }
}

void AiSheetActivity::loop() {
  if (pendingRun_) {
    executePendingRequest();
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

  // Header left (< Back)
  auto hit = mappedInput.colTouch(col, kMarginX, 110, 1, kHeaderY, kHeaderY + kHeaderH, 110);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) goBack();
    return;
  }

  // 3 mode pills (Translate | Summarize | Explain)
  const int tabW = (contentW - (kModeCount - 1) * kModeGap) / kModeCount;
  const int tabStartX = kMarginX + (contentW - (kModeCount * tabW + (kModeCount - 1) * kModeGap)) / 2;
  hit = mappedInput.colTouch(col, tabStartX, tabW + kModeGap, kModeCount, kModeY, kModeY + kModeH, tabW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) {
      selectMode(static_cast<AiProxyClient::Mode>(col));
    }
    return;
  }

  // Explicit Run pill in privacy bar
  const int runX = kMarginX + contentW - 10 - kRunBtnW;
  const int runY = kPrivacyY + (kPrivacyH - kRunBtnH) / 2;
  hit = mappedInput.colTouch(col, runX, kRunBtnW, 1, runY, runY + kRunBtnH, kRunBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) startRequest();
    return;
  }

  // Pagination footer (< Prev | Next >)
  hit = mappedInput.colTouch(col, kMarginX, kFooterBtnW, 1, kFooterY, kFooterY + kFooterH, kFooterBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) stepPage(-1);
    return;
  }
  hit = mappedInput.colTouch(col, kMarginX + contentW - kFooterBtnW, kFooterBtnW, 1, kFooterY, kFooterY + kFooterH,
                             kFooterBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) stepPage(1);
    return;
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    stepPage(-1);
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    stepPage(1);
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
    if (state_ == ViewState::Done && totalPages_ > 1) {
      stepPage(-1);
    } else {
      const int idx = (static_cast<int>(mode_) + 2) % 3;
      selectMode(static_cast<AiProxyClient::Mode>(idx));
    }
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    if (state_ == ViewState::Done && totalPages_ > 1) {
      stepPage(1);
    } else {
      const int idx = (static_cast<int>(mode_) + 1) % 3;
      selectMode(static_cast<AiProxyClient::Mode>(idx));
    }
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (state_ == ViewState::Idle || state_ == ViewState::Error) {
      startRequest();
    } else if (state_ == ViewState::Done && page_ + 1 < totalPages_) {
      stepPage(1);
    }
  }
}

void AiSheetActivity::render(RenderLock&&) {
#if defined(FREEINK_DEVICE_METALIO_EINK4)
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  renderer.clearScreen();
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  // --- 1. Solid BLACK rounded top header (< Back | ai | XX%) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrY = kHeaderY + (kHeaderH - ui10H) / 2;
  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrY, "< Back", false, EpdFontFamily::BOLD);

  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, "ai", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "ai", false,
                    EpdFontFamily::BOLD);

  const uint16_t battPct = powerManager.getBatteryPercentage();
  char battBuf[8];
  snprintf(battBuf, sizeof(battBuf), "%u%%", static_cast<unsigned>(std::min<uint16_t>(battPct, 100)));
  const int battW = renderer.getTextWidth(UI_10_FONT_ID, battBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - battW, hdrY, battBuf, false, EpdFontFamily::BOLD);

  // --- 2. 3 Sticker Mode Pills (Translate | Summarize | Explain) ---
  const int tabW = (contentW - (kModeCount - 1) * kModeGap) / kModeCount;
  const int tabStartX = kMarginX + (contentW - (kModeCount * tabW + (kModeCount - 1) * kModeGap)) / 2;
  for (int i = 0; i < kModeCount; ++i) {
    const int tx = tabStartX + i * (tabW + kModeGap);
    const auto m = static_cast<AiProxyClient::Mode>(i);
    const bool active = (m == mode_);
    if (active) {
      renderer.fillRoundedRect(tx, kModeY, tabW, kModeH, 8, Color::Black);
    } else {
      renderer.fillRoundedRect(tx + 2, kModeY + 2, tabW, kModeH, 8, Color::Black);
      renderer.fillRoundedRect(tx, kModeY, tabW, kModeH, 8, Color::White);
      renderer.drawRoundedRect(tx, kModeY, tabW, kModeH, 2, 8, true);
    }
    const char* label = modeLabel(m);
    const int lw = renderer.getTextWidth(SMALL_FONT_ID, label, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, tx + (tabW - lw) / 2, kModeY + (kModeH - smallH) / 2, label, !active,
                      EpdFontFamily::BOLD);
  }

  // --- 3. Privacy Badge + Explicit Run Pill ---
  drawStickerCard(renderer, kMarginX, kPrivacyY, contentW, kPrivacyH, 8, false);
  const int runX = kMarginX + contentW - 10 - kRunBtnW;
  const int runY = kPrivacyY + (kPrivacyH - kRunBtnH) / 2;
  const int privMaxW = runX - (kMarginX + 14) - 10;
  const std::string privText =
      renderer.truncatedText(SMALL_FONT_ID, "Sends selected text to your proxy", privMaxW, EpdFontFamily::REGULAR);
  renderer.drawText(SMALL_FONT_ID, kMarginX + 14, kPrivacyY + (kPrivacyH - smallH) / 2, privText.c_str(), true,
                    EpdFontFamily::REGULAR);

  renderer.fillRoundedRect(runX, runY, kRunBtnW, kRunBtnH, 6, Color::Black);
  const char* runLabel = (state_ == ViewState::Running) ? "..." : "Run";
  const int runW = renderer.getTextWidth(SMALL_FONT_ID, runLabel, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, runX + (kRunBtnW - runW) / 2, runY + (kRunBtnH - smallH) / 2, runLabel, false,
                    EpdFontFamily::BOLD);

  // --- 4. Paginated Result Sticker Card (NO vertical scrolling) ---
  drawStickerCard(renderer, kMarginX, kCardY, contentW, kCardH, kCardRadius, false);
  const int cx = kMarginX + kCardPadX;
  const int cw = contentW - 2 * kCardPadX;
  const int topY = kCardY + kCardPadTop;

  if (state_ == ViewState::Idle) {
    renderer.fillRoundedRect(cx, topY, 82, 24, 5, Color::Black);
    const int rw = renderer.getTextWidth(SMALL_FONT_ID, "READY", EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, cx + (82 - rw) / 2, topY + (24 - smallH) / 2, "READY", false, EpdFontFamily::BOLD);

    const char* mUp = modeUpper(mode_);
    const int mw = renderer.getTextWidth(SMALL_FONT_ID, mUp, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, cx + cw - mw, topY + (24 - smallH) / 2, mUp, true, EpdFontFamily::BOLD);

    int y = topY + 42;
    renderer.drawText(SMALL_FONT_ID, cx, y, "SELECTED EXCERPT", true, EpdFontFamily::BOLD);
    y += smallH + 8;

    const int boxH = 148;
    renderer.drawRect(cx, y, cw, boxH, 1, true);
    const auto previewLines = renderer.wrappedText(
        UI_10_FONT_ID, sourceText_.empty() ? "(No text selected)" : sourceText_.c_str(), cw - 24, 4);
    int py = y + 14;
    for (const auto& line : previewLines) {
      renderer.drawText(UI_10_FONT_ID, cx + 12, py, line.c_str(), true, EpdFontFamily::REGULAR);
      py += ui10H;
    }

    y += boxH + 28;
    const auto hintLines =
        renderer.wrappedText(UI_10_FONT_ID, "Tap Run to send this excerpt to your configured AI proxy.", cw, 3);
    for (const auto& line : hintLines) {
      renderer.drawText(UI_10_FONT_ID, cx, y, line.c_str(), true, EpdFontFamily::BOLD);
      y += ui10H;
    }
  } else if (state_ == ViewState::Running) {
    renderer.fillRoundedRect(cx, topY, 96, 24, 5, Color::Black);
    const int ww = renderer.getTextWidth(SMALL_FONT_ID, "WORKING", EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, cx + (96 - ww) / 2, topY + (24 - smallH) / 2, "WORKING", false,
                      EpdFontFamily::BOLD);
    const int y = kCardY + kCardH / 2 - ui12H / 2;
    const char* msg = "Waiting for proxy response...";
    const int msgW = renderer.getTextWidth(UI_10_FONT_ID, msg, EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, (pageWidth - msgW) / 2, y, msg, true, EpdFontFamily::BOLD);
  } else if (state_ == ViewState::Error) {
    renderer.fillRoundedRect(cx, topY, 84, 24, 5, Color::Black);
    const int ew = renderer.getTextWidth(SMALL_FONT_ID, "STATUS", EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, cx + (84 - ew) / 2, topY + (24 - smallH) / 2, "STATUS", false,
                      EpdFontFamily::BOLD);

    int y = topY + 52;
    const char* statusMsg = AiProxyClient::statusMessage(result_.status);
    const auto statusLines = renderer.wrappedText(UI_12_FONT_ID, statusMsg, cw, 3, EpdFontFamily::BOLD);
    for (const auto& line : statusLines) {
      renderer.drawText(UI_12_FONT_ID, cx, y, line.c_str(), true, EpdFontFamily::BOLD);
      y += ui12H;
    }
    if (result_.error[0] != '\0') {
      y += 14;
      const auto errLines = renderer.wrappedText(UI_10_FONT_ID, result_.error, cw, 5);
      for (const auto& line : errLines) {
        renderer.drawText(UI_10_FONT_ID, cx, y, line.c_str(), true, EpdFontFamily::REGULAR);
        y += ui10H;
      }
    }
    if (result_.status == AiProxyClient::Status::Unconfigured) {
      y += 20;
      renderer.drawText(SMALL_FONT_ID, cx, y, "Config path: /.crosspoint/ai_proxy.json", true, EpdFontFamily::BOLD);
    }
  } else {
    // Done: paginated result text
    const char* mUp = modeUpper(mode_);
    const int mw = renderer.getTextWidth(SMALL_FONT_ID, mUp, EpdFontFamily::BOLD);
    renderer.fillRoundedRect(cx, topY, mw + 16, 24, 5, Color::Black);
    renderer.drawText(SMALL_FONT_ID, cx + 8, topY + (24 - smallH) / 2, mUp, false, EpdFontFamily::BOLD);

    if (result_.truncated) {
      const char* trLabel = "TRUNCATED";
      const int trW = renderer.getTextWidth(SMALL_FONT_ID, trLabel, EpdFontFamily::BOLD);
      renderer.drawRoundedRect(cx + cw - trW - 14, topY, trW + 14, 24, 1, 5, true);
      renderer.drawText(SMALL_FONT_ID, cx + cw - trW - 7, topY + (24 - smallH) / 2, trLabel, true, EpdFontFamily::BOLD);
    }

    const auto lines = wrapLines(renderer, result_.text, UI_10_FONT_ID, cw);
    const int perPage = linesPerPage(renderer);
    totalPages_ = std::max(1, static_cast<int>((lines.size() + perPage - 1) / perPage));
    page_ = std::clamp(page_, 0, totalPages_ - 1);

    const int startLine = page_ * perPage;
    const int endLine = std::min<int>(static_cast<int>(lines.size()), startLine + perPage);
    int y = topY + 38;
    for (int i = startLine; i < endLine; ++i) {
      renderer.drawText(UI_10_FONT_ID, cx, y, lines[static_cast<size_t>(i)].c_str(), true, EpdFontFamily::REGULAR);
      y += ui10H;
    }
  }

  // --- 5. Pagination Footer (< Prev | 1 / N | Next >) ---
  const bool hasPrev = (state_ == ViewState::Done && page_ > 0);
  const bool hasNext = (state_ == ViewState::Done && page_ + 1 < totalPages_);

  renderer.fillRoundedRect(kMarginX, kFooterY, kFooterBtnW, kFooterH, 8, Color::White);
  renderer.drawRoundedRect(kMarginX, kFooterY, kFooterBtnW, kFooterH, hasPrev ? 2 : 1, 8, true);
  const char* prevLabel = hasPrev ? "< Prev" : "- -";
  const int prevW = renderer.getTextWidth(SMALL_FONT_ID, prevLabel, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, kMarginX + (kFooterBtnW - prevW) / 2, kFooterY + (kFooterH - smallH) / 2, prevLabel,
                    true, EpdFontFamily::BOLD);

  const int nextX = kMarginX + contentW - kFooterBtnW;
  renderer.fillRoundedRect(nextX, kFooterY, kFooterBtnW, kFooterH, 8, Color::White);
  renderer.drawRoundedRect(nextX, kFooterY, kFooterBtnW, kFooterH, hasNext ? 2 : 1, 8, true);
  const char* nextLabel = hasNext ? "Next >" : "- -";
  const int nextW = renderer.getTextWidth(SMALL_FONT_ID, nextLabel, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, nextX + (kFooterBtnW - nextW) / 2, kFooterY + (kFooterH - smallH) / 2, nextLabel,
                    true, EpdFontFamily::BOLD);

  char pageBuf[24];
  if (state_ == ViewState::Done) {
    snprintf(pageBuf, sizeof(pageBuf), "%d / %d", page_ + 1, totalPages_);
  } else if (state_ == ViewState::Error) {
    snprintf(pageBuf, sizeof(pageBuf), "Error");
  } else if (state_ == ViewState::Running) {
    snprintf(pageBuf, sizeof(pageBuf), "Running");
  } else {
    snprintf(pageBuf, sizeof(pageBuf), "Ready");
  }
  const int pageW = renderer.getTextWidth(SMALL_FONT_ID, pageBuf, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, (pageWidth - pageW) / 2, kFooterY + (kFooterH - smallH) / 2, pageBuf, true,
                    EpdFontFamily::BOLD);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  firstRenderDone_ = true;
#else
  (void)renderer;
#endif
}
