#include "NetworkModeSelectionActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#if defined(FREEINK_DEVICE_METALIO_EINK4)
#include <WiFi.h>
#endif

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "components/UiAppHelpers.h"
#if defined(FREEINK_DEVICE_METALIO_EINK4)
#include "fontIds.h"
#endif

namespace fui = freeink::ui;

namespace {
struct ModeRow {
  NetworkMode mode;
  StrId label;
  StrId desc;
  UIIcon icon;
};

constexpr ModeRow MODE_ROWS[] = {
    {NetworkMode::JOIN_NETWORK, StrId::STR_JOIN_NETWORK, StrId::STR_JOIN_DESC, UIIcon::Wifi},
    {NetworkMode::CONNECT_CALIBRE, StrId::STR_CALIBRE_WIRELESS, StrId::STR_CALIBRE_DESC, UIIcon::Library},
    {NetworkMode::CREATE_HOTSPOT, StrId::STR_CREATE_HOTSPOT, StrId::STR_HOTSPOT_DESC, UIIcon::Hotspot},
    {NetworkMode::OPDS_BROWSER, StrId::STR_OPDS_BROWSER, StrId::STR_OPDS_DESC, UIIcon::Book},
#if FREEINK_CAP_USB_MSC
    {NetworkMode::USB_DRIVE, StrId::STR_USB_DRIVE, StrId::STR_USB_DRIVE_DESC, UIIcon::Usb},
#endif
};
static_assert(sizeof(MODE_ROWS) / sizeof(MODE_ROWS[0]) == NetworkModeSelectionActivity::MAX_ITEM_COUNT);
}  // namespace

NetworkModeSelectionActivity::NetworkModeSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("NetworkModeSelection", renderer, mappedInput) {
  // Home shows OPDS in its Plugins slot while plugins are off and a server
  // exists, so the row is listed here only in the other cases.
  const bool opdsOnHome = !SETTINGS.pluginsEnabled && OPDS_STORE.hasServers();
  // Static for the screen's lifetime, so built once here rather than every
  // buildScreen() call.
  for (const ModeRow& row : MODE_ROWS) {
    if (row.mode == NetworkMode::OPDS_BROWSER && opdsOnHome) continue;
    fui::ListItem item;
    item.label = I18N.get(row.label);
    item.subtitle = I18N.get(row.desc);
    item.icon = listIconFor(row.icon, 32);  // subtitle rows carry the larger icon
    item.actionValue = static_cast<int16_t>(rowCount_);
    rowModes_[rowCount_] = row.mode;
    rowItems_[rowCount_++] = item;
  }
}

int NetworkModeSelectionActivity::listCount() const { return rowCount_; }

const char* NetworkModeSelectionActivity::headerTitle() const { return tr(STR_FILE_TRANSFER); }

void NetworkModeSelectionActivity::activateIndex(const int index) {
  // Selection leaves this screen; a lingering flash would gray an unrelated
  // element on the next render.
  app.clearTapFlash();
  nav.selected = index;

  onModeSelected(rowModes_[index]);
}

void NetworkModeSelectionActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  // rowItems_ was built once in the constructor and is reused here on every
  // repaint.
  fui::ListProps props = makeListProps();
  props.items = rowItems_;
  props.count = static_cast<uint16_t>(rowCount_);
  props.action = ACTION_ROW;
  props.subtitleText = screen.theme().smallText;
  props.subtitleText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void NetworkModeSelectionActivity::onModeSelected(NetworkMode mode) {
  setResult(NetworkModeResult{mode});
  finish();
}

void NetworkModeSelectionActivity::onCancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

#if defined(FREEINK_DEVICE_METALIO_EINK4)
namespace {
constexpr int kBeenderMarginX = 16;
constexpr int kBeenderHeaderY = 14;
constexpr int kBeenderHeaderH = 52;
constexpr int kBeenderStripY = 80;
constexpr int kBeenderStripH = 28;
constexpr int kBeenderListY = 124;
constexpr int kBeenderCardH = 102;
constexpr int kBeenderCardGap = 12;
constexpr int kBeenderFooterY = 740;
constexpr int kBeenderFooterH = 46;

const char* modeBadgeLabel(const NetworkMode mode) {
  switch (mode) {
    case NetworkMode::JOIN_NETWORK:
      return "WIFI";
    case NetworkMode::CONNECT_CALIBRE:
      return "CAL";
    case NetworkMode::CREATE_HOTSPOT:
      return "AP";
    case NetworkMode::OPDS_BROWSER:
      return "OPDS";
    case NetworkMode::USB_DRIVE:
      return "USB";
    default:
      return "MODE";
  }
}

void drawBeenderDotGrid(GfxRenderer& renderer, const int w, const int h) {
  for (int y = 6; y < h; y += 12) {
    for (int x = 6; x < w; x += 12) {
      renderer.drawPixel(x, y, true);
    }
  }
}
}  // namespace

void NetworkModeSelectionActivity::handleBeenderInput() {
  if (rowCount_ <= 0) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      onCancel();
    }
    return;
  }

  const int cur = std::clamp(nav.selected.load(), 0, rowCount_ - 1);
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onCancel();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    nav.selected = (cur - 1 + rowCount_) % rowCount_;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    nav.selected = (cur + 1) % rowCount_;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(cur);
    return;
  }

  int backCol = 0;
  if (mappedInput.colTouch(backCol, kBeenderMarginX, 116, 1, kBeenderHeaderY, kBeenderHeaderY + kBeenderHeaderH, 116) ==
      MappedInputManager::RowTouch::Tap) {
    onCancel();
    return;
  }

  const int cardW = renderer.getScreenWidth() - 2 * kBeenderMarginX;
  int touchedRow = 0;
  const auto rt = mappedInput.rowTouch(touchedRow, kBeenderListY, kBeenderCardH + kBeenderCardGap, rowCount_,
                                       kBeenderMarginX, kBeenderMarginX + cardW, kBeenderCardH);
  if (rt == MappedInputManager::RowTouch::Down) {
    if (nav.selected.load() != touchedRow) {
      nav.selected = touchedRow;
      requestUpdate();
    }
    return;
  }
  if (rt == MappedInputManager::RowTouch::Tap) {
    nav.selected = touchedRow;
    activateIndex(touchedRow);
    return;
  }
}

void NetworkModeSelectionActivity::loop() { handleBeenderInput(); }

void NetworkModeSelectionActivity::render(RenderLock&&) {
  const int pageW = renderer.getScreenWidth();
  const int pageH = renderer.getScreenHeight();
  const int contentW = pageW - 2 * kBeenderMarginX;

  renderer.clearScreen();
  drawBeenderDotGrid(renderer, pageW, pageH);

  // Solid #000 rounded header bar: < Back | transfer | Wi-Fi
  renderer.fillRoundedRect(kBeenderMarginX, kBeenderHeaderY, contentW, kBeenderHeaderH, 8, Color::Black);
  const int headerLineH = renderer.getLineHeight(UI_10_FONT_ID);
  const int headerTextY = kBeenderHeaderY + (kBeenderHeaderH - headerLineH) / 2;
  renderer.drawText(UI_10_FONT_ID, kBeenderMarginX + 16, headerTextY, "< Back", false, EpdFontFamily::BOLD);

  const char* title = "transfer";
  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, title, EpdFontFamily::BOLD);
  const int titleLineH = renderer.getLineHeight(UI_12_FONT_ID);
  renderer.drawText(UI_12_FONT_ID, (pageW - titleW) / 2, kBeenderHeaderY + (kBeenderHeaderH - titleLineH) / 2, title,
                    false, EpdFontFamily::BOLD);

  const char* rightStatus = (WiFi.status() == WL_CONNECTED) ? "Wi-Fi OK" : "Wi-Fi";
  const int statusW = renderer.getTextWidth(UI_10_FONT_ID, rightStatus, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kBeenderMarginX + contentW - 16 - statusW, headerTextY, rightStatus, false,
                    EpdFontFamily::BOLD);

  // Context strip: solid pill left, outlined count pill right.
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const char* modeTag = "CHOOSE MODE";
  const int modeTagW = renderer.getTextWidth(SMALL_FONT_ID, modeTag, EpdFontFamily::BOLD) + 20;
  renderer.fillRoundedRect(kBeenderMarginX, kBeenderStripY, modeTagW, kBeenderStripH, 6, Color::Black);
  renderer.drawText(SMALL_FONT_ID, kBeenderMarginX + 10, kBeenderStripY + (kBeenderStripH - smallH) / 2, modeTag,
                    false, EpdFontFamily::BOLD);

  char countBuf[24];
  snprintf(countBuf, sizeof(countBuf), "%d OPTIONS", rowCount_);
  const int countW = renderer.getTextWidth(SMALL_FONT_ID, countBuf, EpdFontFamily::BOLD) + 20;
  const int countX = kBeenderMarginX + contentW - countW;
  renderer.fillRoundedRect(countX, kBeenderStripY, countW, kBeenderStripH, 6, Color::White);
  renderer.drawRoundedRect(countX, kBeenderStripY, countW, kBeenderStripH, 2, 6, true);
  renderer.drawText(SMALL_FONT_ID, countX + 10, kBeenderStripY + (kBeenderStripH - smallH) / 2, countBuf, true,
                    EpdFontFamily::BOLD);

  // Sticker cards for each real transfer option.
  const int selectedIdx = rowCount_ > 0 ? std::clamp(nav.selected.load(), 0, rowCount_ - 1) : -1;
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  for (int i = 0; i < rowCount_; ++i) {
    const int cardY = kBeenderListY + i * (kBeenderCardH + kBeenderCardGap);
    if (cardY + kBeenderCardH > kBeenderFooterY - 10) break;
    const bool selected = (i == selectedIdx);
    const bool textBlack = !selected;

    if (selected) {
      renderer.fillRoundedRect(kBeenderMarginX, cardY, contentW, kBeenderCardH, 10, Color::Black);
    } else {
      renderer.fillRoundedRect(kBeenderMarginX + 3, cardY + 3, contentW, kBeenderCardH, 10, Color::Black);
      renderer.fillRoundedRect(kBeenderMarginX, cardY, contentW, kBeenderCardH, 10, Color::White);
      renderer.drawRoundedRect(kBeenderMarginX, cardY, contentW, kBeenderCardH, 2, 10, true);
    }

    // Left mode badge pill (fixed 64x46).
    const int badgeX = kBeenderMarginX + 14;
    const int badgeY = cardY + (kBeenderCardH - 46) / 2;
    const int badgeW = 64;
    const int badgeH = 46;
    if (selected) {
      renderer.fillRoundedRect(badgeX, badgeY, badgeW, badgeH, 8, Color::White);
    } else {
      renderer.drawRoundedRect(badgeX, badgeY, badgeW, badgeH, 2, 8, true);
    }
    const char* badge = modeBadgeLabel(rowModes_[i]);
    const int bw = renderer.getTextWidth(SMALL_FONT_ID, badge, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, badgeX + (badgeW - bw) / 2, badgeY + (badgeH - smallH) / 2, badge,
                      selected ? true : true, EpdFontFamily::BOLD);

    // Right OPEN pill.
    const int pillW = 66;
    const int pillH = 28;
    const int pillX = kBeenderMarginX + contentW - 14 - pillW;
    const int pillY = cardY + (kBeenderCardH - pillH) / 2;
    renderer.fillRoundedRect(pillX, pillY, pillW, pillH, 6, selected ? Color::White : Color::Black);
    const char* actionLabel = "OPEN";
    const int aw = renderer.getTextWidth(SMALL_FONT_ID, actionLabel, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, pillX + (pillW - aw) / 2, pillY + (pillH - smallH) / 2, actionLabel,
                      selected ? true : false, EpdFontFamily::BOLD);

    // Center title + subtitle.
    const int textX = badgeX + badgeW + 14;
    const int textMaxW = pillX - 12 - textX;
    const char* rawLabel = rowItems_[i].label ? rowItems_[i].label : "";
    const std::string label = renderer.truncatedText(UI_10_FONT_ID, rawLabel, textMaxW, EpdFontFamily::BOLD);
    const char* rawDesc = rowItems_[i].subtitle ? rowItems_[i].subtitle : "";
    const std::string desc = renderer.truncatedText(SMALL_FONT_ID, rawDesc, textMaxW);

    const int blockH = ui10H + 6 + smallH;
    const int textTopY = cardY + (kBeenderCardH - blockH) / 2;
    renderer.drawText(UI_10_FONT_ID, textX, textTopY, label.c_str(), textBlack, EpdFontFamily::BOLD);
    if (!desc.empty()) {
      renderer.drawText(SMALL_FONT_ID, textX, textTopY + ui10H + 6, desc.c_str(), textBlack);
    }
  }

  // Bottom hint bar (14px bottom margin matching top).
  renderer.fillRoundedRect(kBeenderMarginX, kBeenderFooterY, contentW, kBeenderFooterH, 8, Color::White);
  renderer.drawRoundedRect(kBeenderMarginX, kBeenderFooterY, contentW, kBeenderFooterH, 2, 8, true);
  const char* leftHint = "OK Open  /  Arrows Move";
  const char* rightHint = "Tap any card";
  const int rhW = renderer.getTextWidth(SMALL_FONT_ID, rightHint, EpdFontFamily::BOLD);
  const int fy = kBeenderFooterY + (kBeenderFooterH - smallH) / 2;
  renderer.drawText(SMALL_FONT_ID, kBeenderMarginX + 14, fy, leftHint, true, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, kBeenderMarginX + contentW - 14 - rhW, fy, rightHint, true, EpdFontFamily::BOLD);

  renderer.displayBuffer();
}
#endif
