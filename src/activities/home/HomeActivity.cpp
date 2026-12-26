#include "HomeActivity.h"

#include <Bitmap.h>
#include <CoverToBmpConverter.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Memory.h>
#include <Txt.h>
#include <Utf8.h>
#include <WiFi.h>
#include <Xtc.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "RecentBooksStore.h"
#if FREEINK_DEVICE_METALIO_EINK4
#include "activities/reader/AiSheetActivity.h"
#include "activities/stats/ReadingStatsActivity.h"
#endif
#include "clippings/ClippingsManager.h"
#include "components/UITheme.h"
#include "components/icons/blocks.h"
#include "components/icons/book.h"
#include "components/icons/bookmark.h"
#include "components/icons/folder.h"
#include "components/icons/library.h"
#include "components/icons/recent.h"
#include "components/icons/settings2.h"
#include "components/icons/transfer.h"
#include "components/icons/wifi.h"
#include "fontIds.h"
#include "util/BookProgress.h"

#if FREEINK_DEVICE_METALIO_EINK4
namespace beender_home {
// Option 09 (Sticker Sheet) + Option 03 solid BLACK inverted top header.
// Strictly Portrait 480x800, pure #000/#FFF daylight e-ink, NO frontlight.
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kCalY = 80;
constexpr int kCalH = 344;
constexpr int kCalRadius = 10;
constexpr int kStripY = 438;
constexpr int kStripH = 82;
constexpr int kStripRadius = 8;
constexpr int kGridY = 536;
constexpr int kGridCols = 4;
constexpr int kGridRows = 2;
constexpr int kGridPages = 2;
constexpr int kTileSize = 106;  // Strictly 1:1 square; 4*106 + 3*8 = 448 exact width
constexpr int kGridColGap = 8;
constexpr int kGridRowGap = 12;
constexpr int kTileRadius = 10;
constexpr int kTileIconSize = 32;
constexpr int kTilesPerPage = kGridCols * kGridRows;
constexpr int kPagerY = 774;
constexpr int kPagerH = 12;
constexpr int kPagerTouchTop = 762;
constexpr int kPagerTouchBottom = 799;
constexpr int kDotSpacing = 12;

struct TileSpec {
  const char* label;
  const uint8_t* icon;
};

constexpr TileSpec kTiles[kGridPages][kTilesPerPage] = {
    {
        {"Library", LibraryIcon},
        {"Files", FolderIcon},
        {"OPDS", BookIcon},
        {"Clips", BookmarkIcon},
        {"Transfer", TransferIcon},
        {"Sync", WifiIcon},
        {"Plugins", BlocksIcon},
        {"Settings", Settings2Icon},
    },
    {
        {"USB", TransferIcon},
        {"Network", WifiIcon},
        {"Display", RecentIcon},
        {"Reader", BookIcon},
        {"Controls", Settings2Icon},
        {"General", BlocksIcon},
        {"AI", BlocksIcon},
        {"Sleep", BookmarkIcon},
    },
};

constexpr const char* kMonthAbbr[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
constexpr const char* kDayAbbr[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
constexpr const char* kWeekHdr[7] = {"M", "T", "W", "T", "F", "S", "S"};

void drawDotGridBackground(const GfxRenderer& renderer, int pageW, int pageH) {
  for (int y = 6; y < pageH; y += kDotSpacing) {
    for (int x = 6; x < pageW; x += kDotSpacing) {
      renderer.drawPixel(x, y, true);
    }
  }
}

void drawIconColored(const GfxRenderer& renderer, const uint8_t bitmap[], int x, int y, int size, bool state) {
  // Matches GfxRenderer::drawIcon pixel layout/polarity (bit==0 = ink), allowing white icons on black tiles.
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

void drawStickerCard(const GfxRenderer& renderer, int x, int y, int w, int h, int radius, bool selected = false) {
  if (selected) {
    // Solid black inverted fill (no shadow clash).
    renderer.fillRoundedRect(x, y, w, h, radius, Color::Black);
    return;
  }
  renderer.fillRoundedRect(x + 3, y + 3, w, h, radius, Color::Black);
  renderer.fillRoundedRect(x, y, w, h, radius, Color::White);
  renderer.drawRoundedRect(x, y, w, h, 2, radius, true);
}

int daysInMonth(int year, int month0) {
  static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month0 == 1) {
    const bool leap = ((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0);
    return leap ? 29 : 28;
  }
  return kDays[std::max(0, std::min(11, month0))];
}

// Sakamoto's algorithm: returns 0=Sun..6=Sat for any Gregorian date.
int dayOfWeek(int y, int m1, int d) {
  static constexpr int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m1 < 3) y -= 1;
  return (y + y / 4 - y / 100 + y / 400 + t[m1 - 1] + d) % 7;
}
}  // namespace beender_home
#endif

int HomeActivity::getMenuItemCount() const {
#if FREEINK_DEVICE_METALIO_EINK4
  return 1 + beender_home::kTilesPerPage;  // Continue strip (0) + 8 visible tiles (1..8)
#else
  int count = 4;  // File Browser, Library, File transfer, Settings
  if (!recentBooks.empty()) {
    count += recentBooks.size();
  }
  if (slotItem() != HomeMenuItem::NONE) {
    count++;
  }
  return count;
#endif
}

void HomeActivity::loadRecentBooks(int maxBooks) {
  recentBooks.clear();
  const auto& books = RECENT_BOOKS.getBooks();
  recentBooks.reserve(coverGridUi ? maxBooks : std::min(static_cast<int>(books.size()), maxBooks));

  for (const RecentBook& book : books) {
    // Limit to maximum number of recent books
    if (recentBooks.size() >= maxBooks) {
      break;
    }

    // Skip if file no longer exists
    if (RecentBooksStore::isMissing(book)) {
      continue;
    }

    // Keep the current file on its card; other recents follow Library eligibility.
    if (!recentBooks.empty() && !library::isLibraryBookFile(book.path)) continue;

    recentBooks.push_back(book);
  }
}

void HomeActivity::fillCoverGridFromLibrary() {
  if (recentBooks.size() >= CoverGridHomeUi::MAX_BOOKS) return;
  // Keep the index and record together off the task stack; reuse for every row.
  struct LibraryReader {
    library::LibraryIndexFile index;
    library::ClixRecord record;
  };
  auto reader = makeUniqueNoThrow<LibraryReader>();
  if (!reader) {
    LOG_ERR("HOME", "OOM: library index");
    return;
  }
  auto& index = reader->index;
  auto& record = reader->record;
  if (!index.open(library::libraryIndexPath())) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    library::BuildStats stats;
    if (!library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0) ||
        !index.open(library::libraryIndexPath())) {
      LOG_ERR("HOME", "Cannot populate cover grid from library");
      return;
    }
  }
  for (uint16_t row = 0; row < index.bookCount() && recentBooks.size() < CoverGridHomeUi::MAX_BOOKS; ++row) {
    RecentBook book;
    if (!index.readRecord(index.ordinalForRow(library::SortOrder::RecentDesc, row), record) ||
        !index.readPath(record, book.path))
      continue;
    if (std::any_of(recentBooks.begin(), recentBooks.end(),
                    [&](const RecentBook& existing) { return existing.path == book.path; }) ||
        RecentBooksStore::isMissing(book))
      continue;
    if (!index.readTitle(record, book.title) && !index.readName(record, book.title)) continue;
    index.readAuthor(record, book.author);
    if (index.ioFailed()) break;
    recentBooks.push_back(std::move(book));
  }
}

// Books whose cover could not be made this boot; not tried again on every
// return to Home.
static std::vector<std::string> gridCoverFailures;

static bool gridCoverFailed(const std::string& path) {
  return std::find(gridCoverFailures.begin(), gridCoverFailures.end(), path) != gridCoverFailures.end();
}

void HomeActivity::resolveGridCoverPaths() {
  for (auto& book : recentBooks) {
    if (gridCoverFailed(book.path)) {
      book.coverBmpPath.clear();
      continue;
    }
    if (!book.coverBmpPath.empty()) continue;
    // Constructors only derive cache paths; no metadata parsing or image generation.
    // Keep these large objects off the task stack and release each before the next book.
    if (FsHelpers::hasReflowableBookExtension(book.path)) {
      auto epub = makeUniqueNoThrow<Epub>(book.path, "/.crosspoint");
      if (!epub) {
        LOG_ERR("HOME", "OOM: EPUB thumbnail path");
        continue;
      }
      book.coverBmpPath = epub->getThumbBmpPath();
    } else if (FsHelpers::hasXtcExtension(book.path)) {
      auto xtc = makeUniqueNoThrow<Xtc>(book.path, "/.crosspoint");
      if (!xtc) {
        LOG_ERR("HOME", "OOM: XTC thumbnail path");
        continue;
      }
      book.coverBmpPath = xtc->getThumbBmpPath();
    }
  }
}

void HomeActivity::loadGridCover(RecentBook& book, int height, bool& showingLoading, Rect& popupRect) {
  if (gridCoverFailed(book.path)) {
    book.coverBmpPath.clear();
    return;
  }
  if (!book.coverBmpPath.empty() && Storage.exists(UITheme::getCoverThumbPath(book.coverBmpPath, height).c_str()))
    return;

  const auto showLoadingOnce = [&] {
    if (showingLoading) return;
    showingLoading = true;
    popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
    GUI.fillPopupProgress(renderer, popupRect, 0);
  };

  // Only one parser lives at a time; EPUB/XTC objects exceed the stack budget.
  if (FsHelpers::hasReflowableBookExtension(book.path)) {
    auto epub = makeUniqueNoThrow<Epub>(book.path, "/.crosspoint");
    if (!epub) {
      LOG_ERR("HOME", "OOM: cover EPUB");
      return;
    }
    book.coverBmpPath = epub->getThumbBmpPath();
    const auto thumbPath = epub->getThumbBmpPath(height);
    if (Storage.exists(thumbPath.c_str())) return;

    const bool isTextBook = Txt::isTxtOrMd(book.path);
    const auto companionCover = isTextBook ? Txt::findCompanionCoverImage(book.path) : std::string();
    if (isTextBook && companionCover.empty()) {
      gridCoverFailures.push_back(book.path);
      book.coverBmpPath.clear();
      return;
    }

    showLoadingOnce();
    if (isTextBook) {
      epub->setupCacheDir();
      if (CoverToBmpConverter::coverFileToBmpFile(companionCover, thumbPath, height)) return;
    } else if (epub->generateThumbBmpFromSource(height)) {
      return;
    }
  } else if (FsHelpers::hasXtcExtension(book.path)) {
    auto xtc = makeUniqueNoThrow<Xtc>(book.path, "/.crosspoint");
    if (!xtc) {
      LOG_ERR("HOME", "OOM: cover XTC");
      return;
    }
    book.coverBmpPath = xtc->getThumbBmpPath();
    if (Storage.exists(xtc->getThumbBmpPath(height).c_str())) return;
    if (xtc->load()) {
      showLoadingOnce();
      if (xtc->generateThumbBmp(height)) return;
    }
  }
  gridCoverFailures.push_back(book.path);
  book.coverBmpPath.clear();
}

bool HomeActivity::loadRecentCovers(int coverHeight) {
  recentsLoading = true;
  bool gridChanged = false;
  bool showingLoading = false;
  Rect popupRect;

  int progress = 0;
  for (RecentBook& book : recentBooks) {
    // The cover grid shares one slot size; generating at any other height
    // would rescale the dithered thumb at draw time and alias badly.
    const int thumbHeight = coverGridUi ? coverGridUi->thumbHeightFor() : coverHeight;
    if (coverGridUi) {
      const bool hadPath = !book.coverBmpPath.empty();
      loadGridCover(book, thumbHeight, showingLoading, popupRect);
      gridChanged = gridChanged || showingLoading || hadPath != !book.coverBmpPath.empty();
      ++progress;
      if (showingLoading) GUI.fillPopupProgress(renderer, popupRect, progress * 100 / recentBooks.size());
      continue;
    }
    if (!book.coverBmpPath.empty()) {
      std::string coverPath = UITheme::getCoverThumbPath(book.coverBmpPath, thumbHeight);
      if (!Storage.exists(coverPath.c_str())) {
        // If epub/txt/md, try to load the metadata for title/author and cover
        if (FsHelpers::hasReflowableBookExtension(book.path)) {
          Epub epub(book.path, "/.crosspoint");
          // Skip loading css since we only need metadata here
          const bool cacheLoaded = epub.load(false, true);

          // Try to generate thumbnail image for Continue Reading card
          if (!showingLoading) {
            showingLoading = true;
            popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
          }
          GUI.fillPopupProgress(renderer, popupRect, 10 + progress * (90 / recentBooks.size()));
          // Without a book cache (e.g. after "Delete Book Cache") there is no cached metadata,
          // so read the cover location straight from the EPUB.
          bool success =
              cacheLoaded ? epub.generateThumbBmp(thumbHeight) : epub.generateThumbBmpFromSource(thumbHeight);
          // A cache moved from older firmware leaves the stored path stale.
          book.coverBmpPath = success ? epub.getThumbBmpPath() : "";
          RECENT_BOOKS.updateBook(book.path, book.title, book.author, book.coverBmpPath);
          coverRendered = false;
          requestUpdate();
        } else if (FsHelpers::hasXtcExtension(book.path)) {
          // Handle XTC file
          Xtc xtc(book.path, "/.crosspoint");
          if (xtc.load()) {
            // Try to generate thumbnail image for Continue Reading card
            if (!showingLoading) {
              showingLoading = true;
              popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
            }
            GUI.fillPopupProgress(renderer, popupRect, 10 + progress * (90 / recentBooks.size()));
            bool success = xtc.generateThumbBmp(thumbHeight);
            if (!success) {
              RECENT_BOOKS.updateBook(book.path, book.title, book.author, "");
              book.coverBmpPath = "";
            }
            coverRendered = false;
            requestUpdate();
          }
        }
      }
    }
    progress++;
  }

  recentsLoaded = true;
  recentsLoading = false;
  return gridChanged;
}

void HomeActivity::onEnter() {
  Activity::onEnter();

  hasOpdsServers = OPDS_STORE.hasServers();
  // Plugin System is the global opt-in. Once enabled, expose the Plugins entry
  // even when no SD plugins are installed yet so Plugin Hub can be installed
  // from inside the Plugins screen (or users can sideload plugins manually).
  hasPlugins = SETTINGS.pluginsEnabled != 0;

#if FREEINK_DEVICE_METALIO_EINK4
  // beender v3 Home: dot-grid sticker sheet + solid black header + month calendar + continue strip + 4x2 swipe grid.
  loadRecentBooks(1);
  hasContinueReading = !recentBooks.empty();
  if (hasContinueReading) {
    continueReadingProgress = loadBookProgress(recentBooks.front().path);
  }
  appPage = 0;
  selectorIndex = 1;  // Start focused on first app tile (Library).
  struct tm statsNow {};
  if (halClock.isAvailable() && halClock.localTime(statsNow)) {
    ReadingStats::loadMonthSummary(statsNow.tm_year + 1900, statsNow.tm_mon + 1, statsReadDayMask, statsStreakDays,
                                   statsTodayMinutes);
  } else {
    statsReadDayMask = 0;
    statsStreakDays = 0;
    statsTodayMinutes = 0;
  }
  requestUpdate();
  return;
#endif

  const auto& metrics = UITheme::getInstance().getMetrics();
  if (UITheme::getInstance().hasCoverGridHome()) {
    // Screen-lifetime interaction tables and component properties exceed the stack budget.
    coverGridUi = makeUniqueNoThrow<CoverGridHomeUi>(renderer);
    if (!coverGridUi) LOG_ERR("HOME", "OOM: cover grid UI; using standard home");
  }
  loadRecentBooks(coverGridUi ? CoverGridHomeUi::MAX_BOOKS : metrics.homeRecentBooksCount);
  hasContinueReading = !recentBooks.empty();
  if (coverGridUi) {
    fillCoverGridFromLibrary();
    resolveGridCoverPaths();
    const HomeMenuItem slot = slotItem();
    coverGridUi->begin(recentBooks,
                       slot == HomeMenuItem::PLUGINS        ? CoverGridHomeUi::SlotTab::PLUGINS
                       : slot == HomeMenuItem::OPDS_BROWSER ? CoverGridHomeUi::SlotTab::OPDS
                                                            : CoverGridHomeUi::SlotTab::NONE,
                       hasContinueReading);
  } else if (hasContinueReading &&
             (SETTINGS.uiTheme == CrossPointSettings::LYRA || SETTINGS.uiTheme == CrossPointSettings::COVER_GRID)) {
    continueReadingProgress = loadBookProgress(recentBooks.front().path);
  }

  const auto base = static_cast<int>(recentBooks.size());
  selectorIndex = initialMenuItem == HomeMenuItem::NONE ? 0 : base + menuItemToIndex(initialMenuItem, slotItem());

  // Trigger first update
  requestUpdate();
}

void HomeActivity::onExit() {
  Activity::onExit();

  coverGridUi.reset();

  // Free the stored cover buffer if any
  freeCoverBuffer();
}

bool HomeActivity::storeCoverBuffer() {
  // render() must have already set the cover rect; without it we'd be back to
  // cloning the whole framebuffer.
  if (coverRectW <= 0 || coverRectH <= 0) return false;
  freeCoverBuffer();
  const size_t needed = renderer.getRegionByteSize(coverRectX, coverRectY, coverRectW, coverRectH);
  if (needed == 0) return false;
  coverBuffer = static_cast<uint8_t*>(malloc(needed));
  if (!coverBuffer) {
    LOG_ERR("HOME", "OOM: cover buffer (%u bytes)", (unsigned)needed);
    return false;
  }
  coverBufferSize = needed;
  coverBufferInverted = display.isInverted();
  if (!renderer.copyRegionToBuffer(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize)) {
    free(coverBuffer);
    coverBuffer = nullptr;
    coverBufferSize = 0;
    return false;
  }
  return true;
}

bool HomeActivity::restoreCoverBuffer() {
  if (!coverBuffer || coverRectW <= 0 || coverRectH <= 0) return false;
  return renderer.copyBufferToRegion(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize);
}

void HomeActivity::freeCoverBuffer() {
  if (coverBuffer) {
    free(coverBuffer);
    coverBuffer = nullptr;
  }
  coverBufferSize = 0;
  coverBufferStored = false;
}

void HomeActivity::loop() {
#if FREEINK_DEVICE_METALIO_EINK4
  handleBeenderLoop();
  return;
#endif
  const int menuCount = getMenuItemCount();
  const auto& metrics = UITheme::getInstance().getMetrics();

  auto activateSelection = [this] {
    if (selectorIndex < recentBooks.size()) {
      onRecentBookSelected(recentBooks[selectorIndex].path);
      return;
    }
    const int menuIndex = selectorIndex - static_cast<int>(recentBooks.size());
    switch (indexToMenuItem(menuIndex, slotItem())) {
      case HomeMenuItem::FILE_BROWSER:
        onFileBrowserOpen();
        break;
      case HomeMenuItem::LIBRARY:
        onLibraryOpen();
        break;
      case HomeMenuItem::PLUGINS:
        onPluginsOpen();
        break;
      case HomeMenuItem::OPDS_BROWSER:
        onOpdsBrowserOpen();
        break;
      case HomeMenuItem::FILE_TRANSFER:
        onFileTransferOpen();
        break;
      case HomeMenuItem::SETTINGS_MENU:
        onSettingsOpen();
        break;
      default:
        break;
    }
  };

  // Cover grid home splits navigation by button group (see below); the flat
  // next/previous cycle is for the classic list home only.
  if (!coverGridUi) {
    buttonNavigator.onNext([this, menuCount] {
      selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    buttonNavigator.onPrevious([this, menuCount] {
      selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
      requestUpdate();
    });
  }

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up) {
    selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Down) {
    selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }

  // Back is otherwise unused on the home menu: open the most recently read
  // book directly (recentBooks is most-recent-first and already pruned of
  // files missing from the SD card).
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && hasContinueReading && !recentBooks.empty()) {
    onRecentBookSelected(recentBooks[0].path);
    return;
  }

  if (coverGridUi) {
    const int touched = coverGridUi->selectedAction(mappedInput);
    if (touched >= 0 && touched < menuCount) {
      selectorIndex = touched;
      activateSelection();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      activateSelection();
      return;
    }
    // Side page buttons walk the covers, front Left/Right walk the tabs
    // (selectorIndex is flat: books first, then the tab items). A press while
    // selection sits in the other band jumps into this band first.
    const int bookCount = static_cast<int>(recentBooks.size());
    const auto cycleBand = [this](const int base, const int count, const int dir) {
      if (count <= 0) return;
      int idx = selectorIndex - base;
      if (idx < 0 || idx >= count) {
        idx = dir > 0 ? 0 : count - 1;
      } else {
        idx = (idx + count + dir) % count;
      }
      selectorIndex = base + idx;
      requestUpdate();
    };
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Up},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, -1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Down},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, +1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, -1);
    });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, +1);
    });
    return;
  }

  // Match the rendered cover grid, which lays tiles inside getContentArea()
  // (origin content.x + contentSidePadding, span content.width). Using
  // screen-relative getScreenWidth()/contentSidePadding here offset the touch
  // targets from the drawn covers by content.x on bezel-inset panels (EEGO A4).
  const Rect content = UITheme::getInstance().getContentArea(renderer);
  const int coverColumnCount = std::max(1, metrics.homeRecentBooksCount);
  const int recentCount = std::min(static_cast<int>(recentBooks.size()), coverColumnCount);
  const int coverColumnWidth = (content.width - 2 * metrics.contentSidePadding) / coverColumnCount;
  int touchedBook = -1;
  const auto coverTouch = mappedInput.colTouch(touchedBook, content.x + metrics.contentSidePadding, coverColumnWidth,
                                               recentCount, metrics.homeTopPadding,
                                               metrics.homeTopPadding + metrics.homeCoverTileHeight, coverColumnWidth);
  if (coverTouch != MappedInputManager::RowTouch::None) {
    // No touch-down highlight: repainting it cost a full panel refresh before
    // the tap's own. The tap selects and activates in one refresh.
    if (coverTouch != MappedInputManager::RowTouch::Down) {
      selectorIndex = touchedBook;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  const int menuTop = metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset;
  const int renderedMenuCount =
      menuCount - (metrics.homeContinueReadingInMenu ? 0 : static_cast<int>(recentBooks.size()));
  int menuRow = -1;
  // Row height from the theme, not the metrics table: RoundedRaff draws
  // font-derived rows and the touch grid must match the visuals exactly.
  const int menuRowHeight = GUI.getMenuRowHeight(renderer);
  const auto menuTouch = mappedInput.rowTouch(menuRow, menuTop, menuRowHeight + metrics.menuSpacing, renderedMenuCount,
                                              0, INT32_MAX, menuRowHeight);
  if (menuTouch != MappedInputManager::RowTouch::None) {
    const int touchedIndex =
        metrics.homeContinueReadingInMenu ? menuRow : menuRow + static_cast<int>(recentBooks.size());
    if (menuTouch != MappedInputManager::RowTouch::Down) {  // no touch-down highlight, as above
      selectorIndex = touchedIndex;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelection();
  }
}

void HomeActivity::render(RenderLock&&) {
#if FREEINK_DEVICE_METALIO_EINK4
  renderBeenderHome();
  return;
#endif
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  // Content columns clear the bezel insets on rounded panels. The header
  // self-insets in drawHeader, so only the cover/menu need it here.
  const Rect content = UITheme::getInstance().getContentArea(renderer);

  renderer.clearScreen();
  if (coverGridUi) {
    const auto drawGrid = [&] {
      renderer.clearScreen();
      coverGridUi->setSelection(selectorIndex);
      UITheme::getInstance().drawCoverGridHome(*coverGridUi);
      // Front Left/Right walk the tabs, so their hints read Left/Right; the
      // side page buttons (unhinted) walk the covers.
      const auto labels = mappedInput.mapLabels(hasContinueReading ? tr(STR_RESUME) : "", tr(STR_SELECT),
                                                tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    };
    drawGrid();
    // Slot heights are recorded during the draw above; a change (first layout
    // pass, orientation switch) means the paths must point at those sizes and
    // any missing thumbs must be generated. Resolve the covers before the
    // panel is touched and redraw into the framebuffer, so Home paints once
    // instead of three e-ink refreshes (placeholder, placeholder, covers).
    const bool heightChanged = coverGridUi->takeThumbHeightChanged();
    if (heightChanged) {
      coverGridUi->refreshCoverPaths();
      recentsLoaded = false;
    }
    // Redraw only when the covers changed: the draw above already used them.
    if (!recentsLoaded && !recentsLoading && (loadRecentCovers(CoverGridHomeUi::THUMB_HEIGHT) || heightChanged)) {
      coverGridUi->refreshCoverPaths();
      drawGrid();
      if (coverGridUi->takeThumbHeightChanged()) {
        coverGridUi->refreshCoverPaths();
        recentsLoaded = false;
        requestUpdate();
      }
    }
    renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH
                                                                   : HalDisplay::FAST_REFRESH);
    firstRenderDone = true;
    return;
  }
  // A cover snapshot from the other output polarity holds the other byte form (night mode keeps images pre-inverted so
  // they stay positive): pasting it back after a theme switch showed the cover as a negative. Redraw it instead.
  if (coverBufferStored && coverBufferInverted != display.isInverted()) {
    freeCoverBuffer();
    coverRendered = false;
  }
  bool bufferRestored = coverRendered && coverBufferStored && restoreCoverBuffer();

  // Band spans topPadding..homeTopPadding: the cover tile starts at the fixed
  // homeTopPadding, so the height must shrink by topPadding or the band (and a
  // centered title, e.g. RoundedRaff's book title) sinks into the tile.
  // Home is the stack root: no back button in its header.
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.homeTopPadding - metrics.topPadding},
                 metrics.homeContinueReadingInMenu && !recentBooks.empty() ? recentBooks[0].title.c_str() : nullptr,
                 nullptr, false);

  // Record the tile rect so storeCoverBuffer (called from the theme) knows
  // which sub-region of the framebuffer to snapshot. ~16 KB in Portrait
  // instead of the 48 KB full framebuffer the previous bind captured.
  coverRectX = content.x;
  coverRectY = metrics.homeTopPadding;
  coverRectW = content.width;
  coverRectH = metrics.homeCoverTileHeight;

  GUI.drawRecentBookCover(renderer, Rect{content.x, metrics.homeTopPadding, content.width, metrics.homeCoverTileHeight},
                          recentBooks, selectorIndex, coverRendered, coverBufferStored, bufferRestored,
                          std::bind(&HomeActivity::storeCoverBuffer, this), continueReadingProgress);

  // Build menu items dynamically
  std::vector<const char*> menuItems = {tr(STR_BROWSE_FILES), tr(STR_LIBRARY), tr(STR_FILE_TRANSFER),
                                        tr(STR_SETTINGS_TITLE)};
  std::vector<UIIcon> menuIcons = {Folder, Library, Transfer, Settings};

  if (slotItem() != HomeMenuItem::NONE) {
    menuItems.insert(menuItems.begin() + 2, hasPlugins ? tr(STR_PLUGINS) : tr(STR_OPDS_BROWSER));
    menuIcons.insert(menuIcons.begin() + 2, hasPlugins ? Plugins : Book);
  }

  if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
    // Insert Continue Reading at the top if enabled in theme
    menuItems.insert(menuItems.begin(), tr(STR_CONTINUE_READING));
    menuIcons.insert(menuIcons.begin(), Book);
  }

  GUI.drawButtonMenu(
      renderer,
      Rect{content.x, metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset, content.width,
           pageHeight - (metrics.headerHeight + metrics.homeTopPadding + metrics.verticalSpacing +
                         metrics.homeMenuTopOffset + metrics.buttonHintsHeight)},
      static_cast<int>(menuItems.size()),
      metrics.homeContinueReadingInMenu ? selectorIndex : selectorIndex - recentBooks.size(),
      [&menuItems](int index) { return std::string(menuItems[index]); },
      [&menuIcons](int index) { return menuIcons[index]; });

  const auto labels = mappedInput.mapLabels(recentBooks.empty() ? "" : tr(STR_RESUME), tr(STR_SELECT), tr(STR_DIR_UP),
                                            tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);

  firstRenderDone = true;
  if (!recentsLoaded && !recentsLoading) {
    recentsLoading = true;
    const int themeThumbHeight = GUI.homeCoverThumbHeight(renderer);
    loadRecentCovers(themeThumbHeight > 0 ? themeThumbHeight : metrics.homeCoverHeight);
  }
}

void HomeActivity::onRecentBookSelected(const std::string& path) { activityManager.goToReader(path); }

void HomeActivity::onFileBrowserOpen() { activityManager.goToFileBrowser(); }

void HomeActivity::onLibraryOpen() { activityManager.goToLibrary(); }

void HomeActivity::onSettingsOpen() { activityManager.goToSettings(); }

void HomeActivity::onFileTransferOpen() { activityManager.goToFileTransfer(); }

void HomeActivity::onOpdsBrowserOpen() { activityManager.goToBrowser(); }

void HomeActivity::onPluginsOpen() { activityManager.goToPlugins(); }

void HomeActivity::onClippingsOpen() {
  if (Storage.exists(ClippingsManager::CLIPPINGS_PATH)) {
    activityManager.goToReader(ClippingsManager::CLIPPINGS_PATH);
  } else {
    onFileBrowserOpen();
  }
}

#if FREEINK_DEVICE_METALIO_EINK4
void HomeActivity::onStatsOpen() {
  auto activity =
      makeUniqueNoThrow<ReadingStatsActivity>(renderer, mappedInput, [] { activityManager.popActivity(); });
  if (!activity) {
    LOG_ERR("HOME", "OOM: ReadingStatsActivity");
    return;
  }
  activityManager.pushActivity(std::move(activity));
}

void HomeActivity::handleBeenderLoop() {
  using namespace beender_home;
  const int menuCount = getMenuItemCount();

  auto activateSelection = [this] {
    if (selectorIndex == 0) {
      if (hasContinueReading) {
        onRecentBookSelected(recentBooks[0].path);
      } else {
        onLibraryOpen();
      }
      return;
    }
    const int globalTile = appPage * kTilesPerPage + (selectorIndex - 1);
    switch (globalTile) {
      // Page 0: Core
      case 0:
        onLibraryOpen();
        break;
      case 1:
        onFileBrowserOpen();
        break;
      case 2:
        onOpdsBrowserOpen();
        break;
      case 3:
        onClippingsOpen();
        break;
      case 4:
        onFileTransferOpen();
        break;
      case 5:
        activityManager.goToSettings(SettingsSection::Network);
        break;
      case 6:
        onPluginsOpen();
        break;
      case 7:
        onSettingsOpen();
        break;
      // Page 1: More (real working destinations)
      case 8:
#if FREEINK_CAP_USB_MSC
        activityManager.goToUsbDrive();
#else
        onFileTransferOpen();
#endif
        break;
      case 9:
        activityManager.goToSettings(SettingsSection::Network);
        break;
      case 10:
        activityManager.goToSettings(SettingsSection::Display);
        break;
      case 11:
        activityManager.goToSettings(SettingsSection::Reader);
        break;
      case 12:
        activityManager.goToSettings(SettingsSection::Controls);
        break;
      case 13:
        activityManager.goToSettings(SettingsSection::General);
        break;
      case 14: {
        auto ai = makeUniqueNoThrow<AiSheetActivity>(renderer, mappedInput, "", [] { activityManager.popActivity(); });
        if (!ai) {
          LOG_ERR("HOME", "OOM: AiSheetActivity");
          break;
        }
        activityManager.pushActivity(std::move(ai));
        break;
      }
      case 15:
        activityManager.goToSleep(false);
        break;
      default:
        break;
    }
  };

  // Horizontal swipe flips between page 0 and page 1.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Left) {
    appPage = (appPage + 1) % kGridPages;
    requestUpdate();
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Right) {
    appPage = (appPage + kGridPages - 1) % kGridPages;
    requestUpdate();
    return;
  }

  buttonNavigator.onNext([this, menuCount] {
    selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
    requestUpdate();
  });
  buttonNavigator.onPrevious([this, menuCount] {
    selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
    requestUpdate();
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this] {
    if (selectorIndex >= 1 && (selectorIndex - 1) % kGridCols == kGridCols - 1) {
      appPage = (appPage + 1) % kGridPages;
      selectorIndex -= (kGridCols - 1);
    } else if (selectorIndex < kTilesPerPage) {
      selectorIndex++;
    } else {
      appPage = (appPage + 1) % kGridPages;
      selectorIndex = 1;
    }
    requestUpdate();
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this] {
    if (selectorIndex >= 1 && (selectorIndex - 1) % kGridCols == 0) {
      appPage = (appPage + kGridPages - 1) % kGridPages;
      selectorIndex += (kGridCols - 1);
    } else if (selectorIndex > 1) {
      selectorIndex--;
    } else {
      appPage = (appPage + kGridPages - 1) % kGridPages;
      selectorIndex = kTilesPerPage;
    }
    requestUpdate();
  });

  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && hasContinueReading && !recentBooks.empty()) {
    onRecentBookSelected(recentBooks[0].path);
    return;
  }

  const int pageWidth = renderer.getScreenWidth();
  const int contentW = pageWidth - 2 * kMarginX;

  // Calendar card tap target opens ReadingStatsActivity.
  int calCol = -1;
  const auto calTouch = mappedInput.colTouch(calCol, kMarginX, contentW, 1, kCalY, kCalY + kCalH, contentW);
  if (calTouch != MappedInputManager::RowTouch::None) {
    if (calTouch != MappedInputManager::RowTouch::Down) {
      haptic_feedback::touchAction();
      onStatsOpen();
    }
    return;
  }

  // Continue Reading strip tap target.
  int stripCol = -1;
  const auto stripTouch =
      mappedInput.colTouch(stripCol, kMarginX, contentW, 1, kStripY, kStripY + kStripH, contentW);
  if (stripTouch != MappedInputManager::RowTouch::None) {
    if (stripTouch != MappedInputManager::RowTouch::Down) {
      selectorIndex = 0;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  // Strict 1:1 4x2 swipeable app grid touch targets.
  const int gridTotalW = kGridCols * kTileSize + (kGridCols - 1) * kGridColGap;
  const int gridStartX = kMarginX + (contentW - gridTotalW) / 2;
  for (int row = 0; row < kGridRows; ++row) {
    const int rowY = kGridY + row * (kTileSize + kGridRowGap);
    int col = -1;
    const auto tileTouch = mappedInput.colTouch(col, gridStartX, kTileSize + kGridColGap, kGridCols, rowY,
                                                rowY + kTileSize, kTileSize);
    if (tileTouch != MappedInputManager::RowTouch::None) {
      if (tileTouch != MappedInputManager::RowTouch::Down) {
        selectorIndex = 1 + row * kGridCols + col;
        haptic_feedback::touchAction();
        activateSelection();
      }
      return;
    }
  }

  // Bottom pager bar tap toggles page.
  int pagerCol = -1;
  const auto pagerTouch =
      mappedInput.colTouch(pagerCol, kMarginX, contentW, 1, kPagerTouchTop, kPagerTouchBottom, contentW);
  if (pagerTouch != MappedInputManager::RowTouch::None) {
    if (pagerTouch != MappedInputManager::RowTouch::Down) {
      appPage = (appPage + 1) % kGridPages;
      haptic_feedback::touchAction();
      requestUpdate();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelection();
  }
}

void HomeActivity::renderBeenderHome() {
  using namespace beender_home;
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;

  renderer.clearScreen();

  // --- 0. Sparse 1-bit Dot-Grid Sticker Sheet Background ---
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  // --- 1. Solid BLACK Brutalist Top Header (HH:MM left, centered beender, XX% right) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrStatusY = kHeaderY + (kHeaderH - ui10H) / 2;

  char clockBuf[12] = "";
  if (halClock.isAvailable() && halClock.formatTime(clockBuf, sizeof(clockBuf), SETTINGS.clockFormat == 1)) {
    renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrStatusY, clockBuf, false, EpdFontFamily::BOLD);
  }

  const int brandW = renderer.getTextWidth(UI_12_FONT_ID, "beender", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - brandW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "beender", false,
                    EpdFontFamily::BOLD);

  const uint16_t battPct = powerManager.getBatteryPercentage();
  char battBuf[8];
  snprintf(battBuf, sizeof(battBuf), "%u%%", static_cast<unsigned>(std::min<uint16_t>(battPct, 100)));
  const int battW = renderer.getTextWidth(UI_10_FONT_ID, battBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - battW, hdrStatusY, battBuf, false, EpdFontFamily::BOLD);

  // --- 2. Cutout Sticker Month Calendar Card (real RTC date math) ---
  drawStickerCard(renderer, kMarginX, kCalY, contentW, kCalH, kCalRadius, false);

  struct tm now {};
  const bool hasTime = halClock.isAvailable() && halClock.localTime(now);
  const int year = hasTime ? (now.tm_year + 1900) : 2026;
  const int month0 = hasTime ? std::max(0, std::min(11, now.tm_mon)) : 11;
  const int today = hasTime ? now.tm_mday : -1;
  const int wday = hasTime ? std::max(0, std::min(6, now.tm_wday)) : -1;

  const int calInnerX = kMarginX + 16;
  const int calInnerW = contentW - 32;

  // Month/Year solid black pill (left).
  char monthBuf[16];
  snprintf(monthBuf, sizeof(monthBuf), "%s %d", kMonthAbbr[month0], year);
  const int monthTextW = renderer.getTextWidth(SMALL_FONT_ID, monthBuf, EpdFontFamily::BOLD);
  const int monthPillW = monthTextW + 20;
  const int monthPillH = 26;
  const int monthPillY = kCalY + 14;
  renderer.fillRoundedRect(calInnerX, monthPillY, monthPillW, monthPillH, 5, Color::Black);
  renderer.drawText(SMALL_FONT_ID, calInnerX + 10, monthPillY + (monthPillH - smallH) / 2, monthBuf, false,
                    EpdFontFamily::BOLD);

  // Right badge: real reading streak when > 0, else real day-of-week + day-of-month.
  char badgeBuf[20];
  if (statsStreakDays > 0) {
    snprintf(badgeBuf, sizeof(badgeBuf), "%dD STREAK", statsStreakDays);
  } else if (hasTime && wday >= 0) {
    snprintf(badgeBuf, sizeof(badgeBuf), "%s · DAY %d", kDayAbbr[wday], today);
  } else {
    snprintf(badgeBuf, sizeof(badgeBuf), "CALENDAR");
  }
  const int badgeTextW = renderer.getTextWidth(SMALL_FONT_ID, badgeBuf, EpdFontFamily::BOLD);
  const int badgePillW = badgeTextW + 16;
  const int badgePillX = calInnerX + calInnerW - badgePillW;
  renderer.drawRoundedRect(badgePillX, monthPillY, badgePillW, monthPillH, 1, 5, true);
  renderer.drawText(SMALL_FONT_ID, badgePillX + 8, monthPillY + (monthPillH - smallH) / 2, badgeBuf, true,
                    EpdFontFamily::BOLD);

  // Weekday header (Monday-first: M T W T F S S).
  const int colW = calInnerW / 7;
  const int gridLeftX = calInnerX + (calInnerW - colW * 7) / 2;
  const int weekHdrY = kCalY + 52;
  for (int c = 0; c < 7; ++c) {
    const int hw = renderer.getTextWidth(SMALL_FONT_ID, kWeekHdr[c], EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, gridLeftX + c * colW + (colW - hw) / 2, weekHdrY, kWeekHdr[c], true,
                      EpdFontFamily::BOLD);
  }
  const int ruleY = weekHdrY + smallH + 6;
  renderer.drawLine(calInnerX, ruleY, calInnerX + calInnerW - 1, ruleY, 1, true);

  // Dynamic 5- or 6-row proportional month grid (never renders an empty 6th row).
  const int firstDowSun0 = dayOfWeek(year, month0 + 1, 1);
  const int firstDowMon0 = (firstDowSun0 + 6) % 7;
  const int totalDays = daysInMonth(year, month0);
  const int numWeeks = (firstDowMon0 + totalDays + 6) / 7;
  const int totalSlots = numWeeks * 7;
  const int rowTopY = ruleY + 8;
  const int availH = (kCalY + kCalH - 14) - rowTopY;
  const int rowH = availH / numWeeks;
  const int gridStartY = rowTopY + (availH - rowH * numWeeks) / 2;

  for (int slot = 0; slot < totalSlots; ++slot) {
    const int row = slot / 7;
    const int col = slot % 7;
    const int cellX = gridLeftX + col * colW;
    const int cellY = gridStartY + row * rowH;
    const int dayNum = slot - firstDowMon0 + 1;

    if (dayNum < 1 || dayNum > totalDays) {
      // Minimal centered 2x2 dot for overflow slots in active weeks only.
      renderer.fillRect(cellX + colW / 2 - 1, cellY + rowH / 2 - 1, 2, 2, true);
      continue;
    }

    char dBuf[4];
    snprintf(dBuf, sizeof(dBuf), "%d", dayNum);
    const int dw = renderer.getTextWidth(SMALL_FONT_ID, dBuf, EpdFontFamily::BOLD);
    const bool hasRead = (dayNum >= 1 && dayNum <= 31) && ((statsReadDayMask & (1u << (dayNum - 1))) != 0);
    if (dayNum == today) {
      constexpr int pillW = 38;
      constexpr int pillH = 30;
      const int px = cellX + (colW - pillW) / 2;
      const int py = cellY + (rowH - pillH) / 2;
      renderer.fillRoundedRect(px, py, pillW, pillH, 6, Color::Black);
      const int ty = py + (pillH - smallH) / 2 - (hasRead ? 2 : 0);
      renderer.drawText(SMALL_FONT_ID, px + (pillW - dw) / 2, ty, dBuf, false, EpdFontFamily::BOLD);
      if (hasRead) {
        renderer.fillRect(px + pillW / 2 - 1, py + pillH - 6, 3, 3, false);
      }
    } else {
      const int ty = cellY + (rowH - smallH) / 2 - (hasRead ? 2 : 0);
      renderer.drawText(SMALL_FONT_ID, cellX + (colW - dw) / 2, ty, dBuf, true, EpdFontFamily::BOLD);
      if (hasRead) {
        renderer.fillRect(cellX + colW / 2 - 1, ty + smallH + 2, 3, 3, true);
      }
    }
  }

  // --- 3. Compact Continue Reading Sticker Strip ---
  const bool stripSelected = (selectorIndex == 0);
  drawStickerCard(renderer, kMarginX, kStripY, contentW, kStripH, kStripRadius, stripSelected);
  const bool stripFg = !stripSelected;

  const int pillH = 30;
  const int pillY = kStripY + (kStripH - pillH) / 2;
  char ctaBuf[16];
  if (hasContinueReading && continueReadingProgress >= 0) {
    snprintf(ctaBuf, sizeof(ctaBuf), "%d%%", std::min(100, std::max(0, continueReadingProgress)));
  } else if (hasContinueReading) {
    snprintf(ctaBuf, sizeof(ctaBuf), "Resume");
  } else {
    snprintf(ctaBuf, sizeof(ctaBuf), "Library");
  }
  const int ctaTextW = renderer.getTextWidth(SMALL_FONT_ID, ctaBuf, EpdFontFamily::BOLD);
  const int ctaPillW = std::max(64, ctaTextW + 24);
  const int ctaPillX = kMarginX + contentW - 14 - ctaPillW;
  renderer.fillRoundedRect(ctaPillX, pillY, ctaPillW, pillH, 6, stripFg ? Color::Black : Color::White);
  renderer.drawText(SMALL_FONT_ID, ctaPillX + (ctaPillW - ctaTextW) / 2, pillY + (pillH - smallH) / 2, ctaBuf, !stripFg,
                    EpdFontFamily::BOLD);

  const int stripTextX = kMarginX + 16;
  const int stripMaxW = ctaPillX - stripTextX - 12;
  const int stripTextBlockH = smallH + 4 + ui10H;
  const int stripTextTopY = kStripY + (kStripH - stripTextBlockH) / 2;
  renderer.drawText(SMALL_FONT_ID, stripTextX, stripTextTopY, "CONTINUE READING", stripFg, EpdFontFamily::BOLD);
  const std::string titleText =
      hasContinueReading ? renderer.truncatedText(UI_10_FONT_ID, recentBooks[0].title.c_str(), stripMaxW)
                         : std::string("No open book");
  renderer.drawText(UI_10_FONT_ID, stripTextX, stripTextTopY + smallH + 4, titleText.c_str(), stripFg,
                    EpdFontFamily::BOLD);

  // --- 4. Strict 1:1 4x2 Swipeable Sticker App Grid ---
  const int gridTotalW = kGridCols * kTileSize + (kGridCols - 1) * kGridColGap;
  const int gridStartX = kMarginX + (contentW - gridTotalW) / 2;

  for (int i = 0; i < kTilesPerPage; ++i) {
    const int row = i / kGridCols;
    const int col = i % kGridCols;
    const int tx = gridStartX + col * (kTileSize + kGridColGap);
    const int ty = kGridY + row * (kTileSize + kGridRowGap);
    const bool selected = (selectorIndex == 1 + i);

    drawStickerCard(renderer, tx, ty, kTileSize, kTileSize, kTileRadius, selected);

    const bool fg = !selected;
    const int blockH = kTileIconSize + 10 + smallH;
    const int iconX = tx + (kTileSize - kTileIconSize) / 2;
    const int iconY = ty + (kTileSize - blockH) / 2;
    drawIconColored(renderer, kTiles[appPage][i].icon, iconX, iconY, kTileIconSize, fg);

    const char* label = kTiles[appPage][i].label;
    const int labelW = renderer.getTextWidth(SMALL_FONT_ID, label, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, tx + (kTileSize - labelW) / 2, iconY + kTileIconSize + 10, label, fg,
                      EpdFontFamily::BOLD);
  }

  // --- 5. Centered Pager Pill (tappable y=748..792, NO text clutter) ---
  constexpr int activePillW = 24;
  constexpr int inactiveDotW = 10;
  constexpr int dotGap = 8;
  constexpr int pagerTotalW = activePillW + dotGap + inactiveDotW;
  const int dotsX = (pageWidth - pagerTotalW) / 2;
  const int dotsY = kPagerY + (kPagerH - 10) / 2;
  if (appPage == 0) {
    renderer.fillRoundedRect(dotsX, dotsY, activePillW, 10, 5, Color::Black);
    renderer.drawRoundedRect(dotsX + activePillW + dotGap, dotsY, inactiveDotW, 10, 2, 5, true);
  } else {
    renderer.drawRoundedRect(dotsX, dotsY, inactiveDotW, 10, 2, 5, true);
    renderer.fillRoundedRect(dotsX + inactiveDotW + dotGap, dotsY, activePillW, 10, 5, Color::Black);
  }

  renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  firstRenderDone = true;
}
#endif
