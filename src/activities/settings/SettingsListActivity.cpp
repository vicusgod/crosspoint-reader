#include "SettingsListActivity.h"

#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>

#include "MappedInputManager.h"
#include "SettingsActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#if FREEINK_DEVICE_METALIO_EINK4
#include "components/icons/book.h"
#include "components/icons/bookmark.h"
#include "components/icons/library.h"
#include "components/icons/recent.h"
#include "components/icons/settings2.h"
#include "components/icons/wifi.h"
#include "fontIds.h"
#endif

namespace fui = freeink::ui;

namespace {
constexpr int16_t ICON_SIZE = 32;
// Row icons, indexed by SettingsSection.
constexpr const freeink::Icon* SECTION_ICONS[SETTINGS_SECTION_COUNT] = {
    &icon_settings_32, &icon_smartphone_32, &icon_book_open_32, &icon_pointer_32, &icon_library_32, &icon_wifi_32,
};
#if FREEINK_DEVICE_METALIO_EINK4
namespace beender_settings {
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kListY = 88;
constexpr int kRowH = 92;
constexpr int kRowGap = 14;
constexpr int kRowRadius = 10;
constexpr int kIconSize = 32;
constexpr int kFooterY = 738;
constexpr int kFooterH = 48;
constexpr int kDotSpacing = 12;

constexpr const uint8_t* kSectionIcons[SETTINGS_SECTION_COUNT] = {
    Settings2Icon, RecentIcon, BookIcon, BookmarkIcon, LibraryIcon, WifiIcon,
};

constexpr const char* kSectionSubtitles[SETTINGS_SECTION_COUNT] = {
    "Clock, sleep, language", "Refresh, orientation, theme", "Font, margins, spacing",
    "Buttons, taps, gestures", "Index, metadata, recents",    "Wi-Fi, OPDS, sync",
};

void drawDotGridBackground(const GfxRenderer& renderer, int pageW, int pageH) {
  for (int y = 6; y < pageH; y += kDotSpacing) {
    for (int x = 6; x < pageW; x += kDotSpacing) {
      renderer.drawPixel(x, y, true);
    }
  }
}

void drawIconColored(const GfxRenderer& renderer, const uint8_t bitmap[], int x, int y, int size, bool state) {
  const int rowBytes = (size + 7) / 8;
  for (int row = 0; row < size; ++row) {
    for (int col = 0; col < size; ++col) {
      const uint8_t byte = bitmap[row * rowBytes + (col >> 3)];
      if (((byte >> (7 - (col & 7))) & 1) == 0) {
        renderer.drawPixel(x + (size - 1 - row), y + col, state);
      }
    }
  }
}

void drawStickerCard(const GfxRenderer& renderer, int x, int y, int w, int h, int radius, bool selected) {
  if (selected) {
    renderer.fillRoundedRect(x, y, w, h, radius, Color::Black);
    return;
  }
  renderer.fillRoundedRect(x + 3, y + 3, w, h, radius, Color::Black);
  renderer.fillRoundedRect(x, y, w, h, radius, Color::White);
  renderer.drawRoundedRect(x, y, w, h, 2, radius, true);
}
}  // namespace beender_settings
#endif

}  // namespace

SettingsListActivity::SettingsListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                           const SettingsSection openSection)
    : UiListActivity("SettingsList", renderer, mappedInput), pendingSection(openSection) {}

void SettingsListActivity::onEnter() {
  UiListActivity::onEnter();
  rebuildRows();
}

void SettingsListActivity::onExit() {
  UiListActivity::onExit();
  UITheme::getInstance().reload();  // Re-apply theme in case it was changed
}

void SettingsListActivity::loop() {
  if (pendingSection != SettingsSection::End) {
    const SettingsSection section = pendingSection;
    pendingSection = SettingsSection::End;
    openSection(section);
    return;
  }
#if FREEINK_DEVICE_METALIO_EINK4
  using namespace beender_settings;
  const int pageWidth = renderer.getScreenWidth();
  const int contentW = pageWidth - 2 * kMarginX;
  int col = -1;
  // Header left (< Back)
  const auto backHit = mappedInput.colTouch(col, kMarginX, 110, 1, kHeaderY, kHeaderY + kHeaderH, 110);
  if (backHit != MappedInputManager::RowTouch::None) {
    if (backHit != MappedInputManager::RowTouch::Down) onBackButton();
    return;
  }
  // 6 section sticker cards
  int row = -1;
  const auto rowHit = mappedInput.rowTouch(row, kListY, kRowH + kRowGap, static_cast<int>(SETTINGS_SECTION_COUNT),
                                           kMarginX, kMarginX + contentW, kRowH);
  if (rowHit != MappedInputManager::RowTouch::None) {
    if (rowHit != MappedInputManager::RowTouch::Down && row >= 0 &&
        row < static_cast<int>(SETTINGS_SECTION_COUNT)) {
      activateIndex(row);
    }
    return;
  }
#endif
  UiListActivity::loop();
}

// Rebuilds row labels; call when entering and after a section returns (the
// UI language may have changed).
void SettingsListActivity::rebuildRows() {
  for (size_t i = 0; i < SETTINGS_SECTION_COUNT; ++i) {
    auto& item = rowItems_[i];
    item.label = I18N.get(SETTINGS_SECTION_TITLES[i]);
    item.icon = fui::bitmapFromIcon(*SECTION_ICONS[i]);
    item.actionValue = static_cast<int16_t>(i);
  }
}

void SettingsListActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  // Rows are as tall as a label plus a small second line, giving the icons air.
  const auto& theme = screen.theme();
  const int16_t textHeight = static_cast<int16_t>(screen.target().lineHeight(theme.bodyText.font) +
                                                  screen.target().lineHeight(theme.smallText.font));
  const int16_t paddingY = mappedInput.hasTouch() ? theme.listTouchRowPaddingY : theme.listRowPaddingY;
  props.rowHeight = static_cast<int16_t>(std::max<int16_t>(textHeight, ICON_SIZE) + 2 * paddingY);
  syncListViewport(screen, props);
  screen.list(props);
}

void SettingsListActivity::activateIndex(const int index) {
  // The section screen replaces this one; a lingering flash would gray an
  // unrelated element on return.
  app.clearTapFlash();
  openSection(static_cast<SettingsSection>(index));
}

void SettingsListActivity::openSection(const SettingsSection section) {
  nav.selected = static_cast<int>(section);
  auto activity = makeUniqueNoThrow<SettingsActivity>(renderer, mappedInput, section);
  if (!activity) {
    LOG_ERR("SETTINGS", "OOM: SettingsActivity");
    return;
  }
  startActivityForResult(std::move(activity), [this](const ActivityResult&) {
    rebuildRows();
    // A theme change inside the section must restyle this screen too.
    resetUi();
    requestUpdate();
  });
}

void SettingsListActivity::onBackButton() { onGoHome(); }

void SettingsListActivity::drawChrome() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Version rides in the header's trailing label slot: the footer position
  // conflicts with button hints on non-touch devices.
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_SETTINGS_TITLE), CROSSPOINT_VERSION);
}

#if FREEINK_DEVICE_METALIO_EINK4
void SettingsListActivity::render(RenderLock&& lock) {
  (void)lock;
  renderBeenderSettingsList();
}

void SettingsListActivity::renderBeenderSettingsList() {
  using namespace beender_settings;
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  renderer.clearScreen();
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  // --- 1. Solid BLACK rounded top header (< Back | settings | count) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrStatusY = kHeaderY + (kHeaderH - ui10H) / 2;
  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrStatusY, "< Back", false, EpdFontFamily::BOLD);

  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, "settings", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "settings", false,
                    EpdFontFamily::BOLD);

  char countBuf[8];
  snprintf(countBuf, sizeof(countBuf), "%u", static_cast<unsigned>(SETTINGS_SECTION_COUNT));
  const int countW = renderer.getTextWidth(UI_10_FONT_ID, countBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - countW, hdrStatusY, countBuf, false,
                    EpdFontFamily::BOLD);

  // --- 2. 6 Rounded Sticker Section Cards ---
  const int selectedIdx = nav.selected.load();
  for (size_t i = 0; i < SETTINGS_SECTION_COUNT; ++i) {
    const int ry = kListY + static_cast<int>(i) * (kRowH + kRowGap);
    const bool selected = (static_cast<int>(i) == selectedIdx);
    const bool fg = !selected;

    drawStickerCard(renderer, kMarginX, ry, contentW, kRowH, kRowRadius, selected);

    const int iconX = kMarginX + 18;
    const int iconY = ry + (kRowH - kIconSize) / 2;
    drawIconColored(renderer, kSectionIcons[i], iconX, iconY, kIconSize, fg);

    const int textX = iconX + kIconSize + 18;
    const int textBlockH = ui12H + 4 + smallH;
    const int textTopY = ry + (kRowH - textBlockH) / 2;
    const char* label = I18N.get(SETTINGS_SECTION_TITLES[i]);
    renderer.drawText(UI_12_FONT_ID, textX, textTopY, label, fg, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, textX, textTopY + ui12H + 4, kSectionSubtitles[i], fg, EpdFontFamily::REGULAR);

    // Right chevron pill
    constexpr int pillW = 34;
    constexpr int pillH = 28;
    const int pillX = kMarginX + contentW - 16 - pillW;
    const int pillY = ry + (kRowH - pillH) / 2;
    renderer.fillRoundedRect(pillX, pillY, pillW, pillH, 6, fg ? Color::Black : Color::White);
    const int chW = renderer.getTextWidth(SMALL_FONT_ID, ">", EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, pillX + (pillW - chW) / 2, pillY + (pillH - smallH) / 2, ">", !fg,
                      EpdFontFamily::BOLD);
  }

  // --- 3. Compact Version Footer Card (14px bottom margin matching top) ---
  renderer.fillRoundedRect(kMarginX, kFooterY, contentW, kFooterH, 8, Color::White);
  renderer.drawRoundedRect(kMarginX, kFooterY, contentW, kFooterH, 2, 8, true);
  const int fTextY = kFooterY + (kFooterH - smallH) / 2;
  renderer.drawText(SMALL_FONT_ID, kMarginX + 16, fTextY, "beender", true, EpdFontFamily::BOLD);
  const char* ver = CROSSPOINT_VERSION;
  const int verW = renderer.getTextWidth(SMALL_FONT_ID, ver, EpdFontFamily::REGULAR);
  renderer.drawText(SMALL_FONT_ID, kMarginX + contentW - 16 - verW, fTextY, ver, true, EpdFontFamily::REGULAR);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
#endif
