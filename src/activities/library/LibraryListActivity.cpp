#include "LibraryListActivity.h"

#include <BoardConfig.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryText.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/CatalogScreens.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/icons/listIcons.h"
#include "components/icons/search32.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"
#if FREEINK_DEVICE_METALIO_EINK4
#include <FsHelpers.h>

#include "util/BookProgress.h"
#endif

namespace fui = freeink::ui;

namespace {
constexpr int SIDE_PADDING = 12;

// Side clearance for the footer text in the panel's bottom corners.
int bottomCornerClearance() {
  const auto& board = BoardConfig::ACTIVE;
  return board.bottomCornerRadius != 0 ? board.bottomCornerRadius : board.cornerRadius;
}

constexpr unsigned long LONG_PRESS_MS = 1000;

constexpr int RECENT_TAB = 0;
constexpr int TITLE_TAB = 1;
constexpr int AUTHOR_TAB = 2;
constexpr int TAB_SLOTS = AUTHOR_TAB + 1;

constexpr bool isDescending(const library::SortOrder order) {
  return order == library::SortOrder::RecentDesc || order == library::SortOrder::TitleDesc ||
         order == library::SortOrder::AuthorDesc;
}

constexpr bool isRecentSort(const library::SortOrder order) {
  return order == library::SortOrder::RecentAsc || order == library::SortOrder::RecentDesc;
}

constexpr bool isAuthorSort(const library::SortOrder order) {
  return order == library::SortOrder::AuthorAsc || order == library::SortOrder::AuthorDesc;
}

constexpr library::SortOrder orderForTab(const int tab, const uint8_t descendingTabs) {
  const bool descending = (descendingTabs & (1u << tab)) != 0;
  if (tab == TITLE_TAB) return descending ? library::SortOrder::TitleDesc : library::SortOrder::TitleAsc;
  if (tab == AUTHOR_TAB) return descending ? library::SortOrder::AuthorDesc : library::SortOrder::AuthorAsc;
  return descending ? library::SortOrder::RecentDesc : library::SortOrder::RecentAsc;
}

const char* tabLabelFor(const int tab) {
  if (tab == TITLE_TAB) return tr(STR_LIBRARY_TAB_TITLE);
  if (tab == AUTHOR_TAB) return tr(STR_LIBRARY_TAB_AUTHOR);
  return tr(STR_LIBRARY_TAB_RECENT);
}

#if FREEINK_DEVICE_METALIO_EINK4
namespace beender_lib {
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kTabY = 80;
constexpr int kTabH = 40;
constexpr int kTabGap = 10;
constexpr int kListY = 134;
constexpr int kRowH = 108;
constexpr int kRowGap = 10;
constexpr int kRowsPerPage = 5;
constexpr int kFooterY = 738;
constexpr int kFooterH = 48;
constexpr int kFooterBtnW = 96;
constexpr int kDotSpacing = 12;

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

const char* formatBadgeForPath(const std::string& nameOrPath) {
  if (FsHelpers::hasEpubExtension(nameOrPath)) return "EPUB";
  if (FsHelpers::hasXtcExtension(nameOrPath)) return "XTC";
  if (FsHelpers::hasTxtExtension(nameOrPath)) return "TXT";
  return "BOOK";
}
}  // namespace beender_lib
#endif

}  // namespace

LibraryListActivity::LibraryListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiTabListActivity("Library", renderer, mappedInput, true) {
  // Three short tab labels: a full-slot pill would stretch across a third of
  // the screen, so cap it at the label plus padding (slots stay put).
  tabPillMaxPad = 16;
}

void LibraryListActivity::onEnter() {
  // One lock across the base lifecycle AND the data phase: the base onEnter
  // schedules a paint, and the render task must not read the index or the
  // filter before they are in place. The rebuild also needs the lock: the
  // render task's SD-loaded fonts read glyph data at draw time, and the walk
  // needs the card to itself.
  RenderLock lock(*this);
  UiTabListActivity::onEnter();
  app.on(ACTION_SEARCH, &LibraryListActivity::searchActionTrampoline, this);
  app.on(ACTION_REBUILD, &LibraryListActivity::rebuildActionTrampoline, this);
  app.on(ACTION_BACK, &LibraryListActivity::backActionTrampoline, this);

  // Recent is backed by the resident store. Prune before opening the index so
  // its persistence write never overlaps the long-lived index reader.
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();

  // Rebuild when the index is missing, invalid, or was built with the other
  // metadata mode. Otherwise entering the screen stays instant.
  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  const bool rebuildNeeded = library::isLibraryIndexDirty() || !index.open(library::libraryIndexPath()) ||
                             index.header().metadataEnabled != readMetadata;
  if (rebuildNeeded) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    rebuildIndex();
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  }
  degraded = index.isOpen() && index.ranksDegraded();
  if (index.isOpen() && index.dedupDegraded()) {
    LOG_ERR("LIB", "index was built without duplicate detection");
  }
  resolvePinned();

  // Entered while Confirm was still held (typical when launched from the home
  // menu): ignore its release, or we would open whatever sits at row 0.
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate(true);
}

void LibraryListActivity::onExit() {
  index.close();
  Activity::onExit();
}

bool LibraryListActivity::rebuildIndex() {
  library::BuildStats stats;
  const bool ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
  if (!ok) {
    LOG_ERR("LIB", "index build failed");
    return false;
  }
  LOG_INF("LIB", "reconciled: %u unchanged, %u added, %u renamed, %u removed, %u enriched (%u dup, %u unreadable)",
          static_cast<unsigned>(stats.unchanged), static_cast<unsigned>(stats.added),
          static_cast<unsigned>(stats.renamed), static_cast<unsigned>(stats.removed),
          static_cast<unsigned>(stats.enriched), static_cast<unsigned>(stats.duplicatesDropped),
          static_cast<unsigned>(stats.unreadableSkipped));
  if (stats.dedupDegraded) LOG_ERR("LIB", "rebuild completed without duplicate detection");
  return true;
}

void LibraryListActivity::swallowHeldReleases() {
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  lockNextBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
}

int LibraryListActivity::selectedEntry() const {
  const int entry = ringPos() - 1;
  return entry < 0 ? 0 : entry;
}

// The pinned overlay applies only to the shelf that reads as "what am I up
// to": the unfiltered Recent sort, newest first. A search result is a flat
// list the reader narrowed down on purpose, and the ascending toggle asks for
// oldest-first, which pinned fresh reads would contradict.
int LibraryListActivity::pinnedCount() const {
  if (openedOnly()) return pinnedTotal;
  if (activeTabIndex != RECENT_TAB || !query.empty() || !isDescending(sortOrder)) return 0;
  return pinnedTotal;
}

// With the setting on, the unfiltered Recent tab is the store alone, in either
// direction. Search still covers the whole index.
bool LibraryListActivity::openedOnly() const {
  return SETTINGS.libraryRecentOpenedOnly != 0 && activeTabIndex == RECENT_TAB && query.empty();
}

// Store book behind a visible pin; ascending reads the filtered pins backwards.
const RecentBook* LibraryListActivity::storeBook(const int entry) const {
  if (entry < 0 || entry >= pinnedTotal) return nullptr;
  const auto& books = RECENT_BOOKS.getBooks();
  const size_t pinIndex = static_cast<size_t>(isDescending(sortOrder) ? entry : pinnedTotal - 1 - entry);
  const size_t storeIndex = pinnedStoreIndices[pinIndex];
  return storeIndex < books.size() ? &books[storeIndex] : nullptr;
}

void LibraryListActivity::resolvePinned() {
  const auto& books = RECENT_BOOKS.getBooks();
  pinnedTotal = 0;
  const size_t count = std::min<size_t>(books.size(), RecentBooksStore::MAX_RECENT_BOOKS);
  for (size_t i = 0; i < count; i++) {
    if (!library::isLibraryBookFile(books[i].path)) continue;
    pinnedStoreIndices[pinnedTotal] = static_cast<uint8_t>(i);
    pinnedAscRows[pinnedTotal++] = 0xFFFF;
  }
  if (pinnedTotal > 0 && index.isOpen()) {
    library::BookIdentity identities[RecentBooksStore::MAX_RECENT_BOOKS];
    for (int i = 0; i < pinnedTotal; i++) {
      const std::string& path = books[pinnedStoreIndices[i]].path;
      identities[i].pathHash = library::clixPathHash(path.data(), path.size());
      // Size is only a lookup prefilter; 0 (stat failed, e.g. the index handle
      // is the card's one open reader) falls back to hash-only matching.
      identities[i].fileSize = 0;
      HalFile file;
      if (Storage.openFileForRead("LIB", path.c_str(), file)) {
        identities[i].fileSize = static_cast<uint32_t>(file.fileSize());
      }
    }
    if (!index.recentRowsFor(identities, pinnedTotal, pinnedAscRows)) {
      // Without the match the overlay would duplicate every pinned book that is
      // also in the index; better to drop the pins than to show doubles.
      LOG_ERR("LIB", "recent-book lookup failed; overlay disabled");
      pinnedTotal = 0;
    }
  }
  refreshOverlap();
}

void LibraryListActivity::refreshOverlap() {
  overlapCount = 0;
  const int total = static_cast<int>(index.bookCount());
  for (int i = 0; i < pinnedTotal; i++) {
    if (pinnedAscRows[i] == 0xFFFF || pinnedAscRows[i] >= total) continue;
    const uint16_t row =
        isDescending(sortOrder) ? static_cast<uint16_t>(total - 1 - pinnedAscRows[i]) : pinnedAscRows[i];
    overlapRows[overlapCount++] = row;
  }
  std::sort(overlapRows, overlapRows + overlapCount);
}

void LibraryListActivity::openSelectedBook() {
  std::string path;
  if (selectedEntry() < pinnedCount()) {
    const RecentBook* book = storeBook(selectedEntry());
    if (!book) return;
    path = book->path;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(selectedEntry())));
    if (ordinal == 0xFFFF) return;

    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
      LOG_ERR("LIB", "cannot resolve path for row %d", selectedEntry());
      return;
    }
  }
  openBookByPath(path);
}

// Shared by row activation and the options menu: the reader screen this opens
// has its own surfaces; a lingering tap flash would gray an unrelated element
// there. The index handle is released first — on hardware only one reader can
// hold a file open at a time, and the reader is about to open files of its own.
void LibraryListActivity::openBookByPath(const std::string& path) {
  app.clearTapFlash();
  index.close();
  onSelectBook(path);
}

void LibraryListActivity::activateIndex(const int index) {
  if (groupsCollapsed) {
    expandGroup(index);
  } else {
    openSelectedBook();
  }
}

// Row long-press prompts delete wherever grouping does not own the gesture:
// an active search is already a flat list the reader narrowed down on purpose
// ("find it, hold it, delete it"). Unfiltered Title/Author lists keep
// collapse-to-groups. The Recent shelf always opens the row options menu.
bool LibraryListActivity::deleteEligible() const { return !groupsCollapsed && (!query.empty() || !groupable()); }

void LibraryListActivity::onRowLongPress(const int index) {
  if (isRecentSort(sortOrder)) {
    showRecentBookOptions(index);
  } else if (deleteEligible()) {
    promptDeleteBook(index);
  } else if (!groupsCollapsed && groupable()) {
    collapseGroups(index);
  } else {
    activateIndex(index);
  }
}

// Recent-shelf long-press menu (button hold and touch long-press). The first
// rows may come from RecentBooksStore; the rest are index rows sorted by
// modification time. Only store rows can be removed from recents.
void LibraryListActivity::showRecentBookOptions(const int entry) {
  if (entry < 0 || entry >= listCount()) return;

  std::string path;
  std::string title;
  const bool isStoreRow = entry < pinnedCount();
  if (isStoreRow) {
    const RecentBook* book = storeBook(entry);
    if (!book) return;
    path = book->path;
    title = book->title;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    std::string author;
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path) ||
        !rowTextFor(entry, title, author)) {
      LOG_ERR("LIB", "cannot resolve Recent row %d", entry);
      return;
    }
  }

  const char* STORE_OPTIONS[] = {tr(STR_OPEN), tr(STR_REMOVE_FROM_RECENTS), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  const char* INDEX_OPTIONS[] = {tr(STR_OPEN), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  app.clearTapFlash();
  optionPopup.show(tr(STR_LIBRARY), title.c_str(), isStoreRow ? STORE_OPTIONS : INDEX_OPTIONS, isStoreRow ? 4 : 3, 0,
                   [this, path, title, isStoreRow](const int choice) {
                     swallowHeldReleases();
                     switch (choice) {
                       case 0:
                         openBookByPath(path);
                         break;
                       case 1:
                         if (isStoreRow) {
                           promptRemoveRecentBook(path, title);
                         } else {
                           promptDeleteBookByPath(path, title);
                         }
                         break;
                       case 2:
                         if (isStoreRow)
                           promptDeleteBookByPath(path, title);
                         else
                           promptRebuildIndex();
                         break;
                       case 3:
                         if (isStoreRow) promptRebuildIndex();
                         break;
                       default:
                         break;
                     }
                   });
  requestUpdate();
}

#if FREEINK_CAP_TOUCH
void LibraryListActivity::swipeDelete(const int entry) {
  activeNav().selected = entry + 1;
  if (isRecentSort(sortOrder) && entry < pinnedCount()) {
    const RecentBook* book = storeBook(entry);
    if (book) promptDeleteBookByPath(book->path, book->title);
  } else {
    promptDeleteBook(entry);
  }
}
#endif

// Manual index refresh, same card discipline as the onEnter rebuild: the walk
// wants the card to itself, and the render task must not read the index (or
// the filter) around it.
void LibraryListActivity::promptRebuildIndex() {
  RenderLock lock(*this);
  GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
  index.close();
  rebuildIndex();
  if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  resetAfterRebuild();
  requestUpdate(true);
}

void LibraryListActivity::resetAfterRebuild() {
  // Sort positions, group starts, and pinned rows all point into the old order.
  applyFilter();
  resolvePinned();
  auto& nav = activeNav();
  const int count = listCount();
  if (count == 0) {
    nav.selected = 0;
  } else if (nav.selected > count) {
    nav.selected = count;
  }
  nav.followOnBuild = true;
}

void LibraryListActivity::promptRemoveRecentBook(const std::string& path, const std::string& title) {
  const bool reopenIndex = index.isOpen();
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_REMOVE_FROM_RECENTS), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: recent removal confirmation");
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path, reopenIndex](const ActivityResult& result) {
    swallowHeldReleases();
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    if (!result.isCancelled && RECENT_BOOKS.removeByPath(path)) {
      resolvePinned();
      closeRouting();
      auto& nav = activeNav();
      const int count = listCount();
      if (count == 0) {
        nav.selected = 0;
      } else if (nav.selected > count) {
        nav.selected = count;
      }
      nav.followOnBuild = true;
    }
  });
}

void LibraryListActivity::promptDeleteBook(const int entry) {
  if (!index.isOpen() || entry < 0 || entry >= bookRowCount()) return;
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  if (ordinal == 0xFFFF) return;

  std::string path;
  library::ClixRecord record{};
  if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
    LOG_ERR("LIB", "cannot resolve path for row %d", entry);
    return;
  }
  std::string title;
  std::string author;
  rowTextFor(entry, title, author);
  promptDeleteBookByPath(path, title);
}

void LibraryListActivity::promptDeleteBookByPath(const std::string& path, const std::string& title) {
  // The dialog and the delete both want the card; reopen when we resume.
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_ITEM_CONFIRM), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: delete confirmation");
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    swallowHeldReleases();
    {
      // Same lock rationale as onEnter: the walk wants the card to itself, and
      // the render task must not read the index (or the filter) around the
      // rebuild.
      RenderLock lock(*this);
      if (!result.isCancelled) {
        LOG_DBG("LIB", "deleting %s", path.c_str());
        if (!removeBookFile(path)) LOG_ERR("LIB", "cannot delete %s", path.c_str());
        RECENT_BOOKS.removeByPath(path);  // saves on removal
        GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
        rebuildIndex();
      }
      if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
      if (!result.isCancelled) {
        resetAfterRebuild();
      }
    }
    if (!result.isCancelled) {
      closeRouting();
      requestUpdate(true);
    }
  });
}

void LibraryListActivity::openSearch() {
  app.clearTapFlash();
  // No key filtering here on purpose. Greying out the letters that lead nowhere
  // was built, tested on device and removed: a letter you can see but cannot
  // reach reads as a broken keyboard, and the eye keeps returning to it.
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_LIBRARY_SEARCH), query, 48,
                                                           InputType::Text);
  if (!keyboard) {
    LOG_ERR("LIB", "OOM: search keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    swallowHeldReleases();
    if (result.isCancelled) return;
    query = std::get<KeyboardResult>(result.data).text;
    applyFilter();
    auto& nav = activeNav();
    if (!query.empty() && filteredCount == 0 && !degraded) {
      // Up from the tab bar reopens Search even with no results.
      nav.selected = 0;
    } else {
      // A non-empty result belongs to the list: land on
      // its first surviving row, not on the strip.
      nav.selected = 1;
    }
    nav.top = 0;
    requestUpdate();
  });
}

void LibraryListActivity::stepTab(const int direction) {
  const int next = (activeTab() + (direction > 0 ? 1 : TAB_SLOTS - 1)) % TAB_SLOTS;
  selectTab(next, false);
}

void LibraryListActivity::onTabAction(const int index) {
  app.clearTapFlash();
  selectTab(index, true);
}

void LibraryListActivity::selectTab(const int index, const bool toggleIfActive) {
#if FREEINK_CAP_TOUCH
  closeSwipeDelete();
#endif
  if (index < 0 || index >= TAB_SLOTS) return;
  if (toggleIfActive && index == activeTab()) descendingTabs ^= static_cast<uint8_t>(1u << index);
  sortOrder = orderForTab(index, descendingTabs);
  // The filter and the overlap rows hold positions in the old order, so they
  // must be rebuilt.
  applyFilter();
  activeTabIndex = index;
  refreshOverlap();
  // Tab changes happen only while the bar owns focus. A tab's remembered row
  // must not pull focus back into the list after the switch.
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
  requestUpdate();
}

void LibraryListActivity::toggleSortDirection() { selectTab(activeTab(), true); }

int LibraryListActivity::tabCount() const { return TAB_SLOTS; }

int LibraryListActivity::activeTab() const { return activeTabIndex; }

const char* LibraryListActivity::tabLabel(const int index) const { return tabLabelFor(index); }

fui::TabIndicator LibraryListActivity::tabIndicator(const int index) const {
  if (index != activeTab()) return fui::TabIndicator::None;
  return isDescending(sortOrder) ? fui::TabIndicator::Down : fui::TabIndicator::Up;
}

int LibraryListActivity::bookRowCount() const {
  if (!query.empty()) return static_cast<int>(filteredCount);
  if (openedOnly()) return pinnedTotal;
  // Pinned books already in the index are skipped below the pins, not doubled;
  // pinned books the index missed still show, so the difference stays split.
  const int pinned = pinnedCount();
  return static_cast<int>(index.bookCount()) + (pinned > 0 ? pinned - overlapCount : 0);
}

int LibraryListActivity::listCount() const { return groupsCollapsed ? static_cast<int>(groupCount) : bookRowCount(); }

// Entry position on screen to row position in the sort order. Identity while
// unfiltered and unpinned, so the shelf costs nothing when nothing is typed.
// With pins active, entries below pinnedCount() belong to the store and must
// not reach this; the rest walk past the pinned books' own sort rows.
int LibraryListActivity::rowFor(const int entry) const {
  if (!query.empty()) {
    if (entry < 0 || entry >= static_cast<int>(filteredCount) || !filtered) return 0;
    return filtered[entry];
  }
  const int pinned = pinnedCount();
  if (pinned == 0) return entry;
  int row = entry - pinned;
  for (int i = 0; i < overlapCount; i++) {
    if (overlapRows[i] <= row) row++;
  }
  return row;
}

bool LibraryListActivity::groupable() const { return !degraded && !isRecentSort(sortOrder) && bookRowCount() > 0; }

uint32_t LibraryListActivity::titleInitialFor(const int entry) {
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) return 0;
  return library::foldedGroupInitial(std::string_view(record.fold, record.foldLen));
}

bool LibraryListActivity::buildGroupStarts() {
  const int count = bookRowCount();
  if (count <= 0) return false;
  if (groupCapacity < count) {
    auto starts = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(count));
    if (!starts) {
      LOG_ERR("LIB", "cannot allocate %u-byte group map", static_cast<unsigned>(count * sizeof(uint16_t)));
      return false;
    }
    groupStarts = std::move(starts);
    groupCapacity = static_cast<uint16_t>(count);
  }

  groupCount = 0;
  uint32_t previousInitial = 0;
  std::string previousAuthor;
  std::string title;
  std::string author;
  previousAuthor.reserve(128);
  title.reserve(128);
  author.reserve(128);
  for (int entry = 0; entry < count; entry++) {
    bool startsGroup = entry == 0;
    if (isAuthorSort(sortOrder)) {
      rowTextFor(entry, title, author);
      startsGroup = startsGroup || author != previousAuthor;
      previousAuthor = author;
    } else {
      const uint32_t initial = titleInitialFor(entry);
      startsGroup = startsGroup || initial != previousInitial;
      previousInitial = initial;
    }
    if (startsGroup) groupStarts[groupCount++] = static_cast<uint16_t>(entry);
  }
  LOG_DBG("LIB", "group map: %u groups, %u bytes", static_cast<unsigned>(groupCount),
          static_cast<unsigned>(groupCapacity * sizeof(uint16_t)));
  return groupCount > 0;
}

int LibraryListActivity::groupForBook(const int bookEntry) const {
  int group = 0;
  while (group + 1 < groupCount && groupStarts[group + 1] <= bookEntry) group++;
  return group;
}

bool LibraryListActivity::collapseGroups(const int bookEntry) {
  if (!groupable() || !buildGroupStarts()) return false;
  expandedNav = activeNav();
  groupsCollapsed = true;
  auto& nav = activeNav();
  nav.reset(groupForBook(bookEntry) + 1);
  requestUpdate();
  return true;
}

void LibraryListActivity::expandGroup(const int groupEntry) {
  if (!groupsCollapsed || groupEntry < 0 || groupEntry >= groupCount) return;
  const int bookEntry = groupStarts[groupEntry];
  groupsCollapsed = false;
  activeNav() = expandedNav;
  auto& nav = activeNav();
  nav.selected = bookEntry + 1;
  nav.top = bookEntry;
  nav.followOnBuild = true;
  requestUpdate();
}

void LibraryListActivity::restoreExpandedList() {
  if (!groupsCollapsed) return;
  groupsCollapsed = false;
  activeNav() = expandedNav;
  requestUpdate();
}

// One pass over the sort order, keeping what matches. No index, no cache: at the
// 4096-book format cap this is 4096 comparisons of at most 96 bytes. The result
// array is allocated once with the exact upper bound and fails back to an
// explicit message rather than letting vector growth abort the firmware.
void LibraryListActivity::applyFilter() {
  groupsCollapsed = false;
  groupCount = 0;
  filtered.reset();
  filteredCount = 0;
  filterFailed = false;
  // The header shows the active query in place of the screen title, so the
  // reader can see what narrowed the list without reopening the keyboard.
  headerSearchTitle = query.empty() ? std::string() : "“" + query + "”";
  if (query.empty()) return;

  const std::string needle = library::fold(query);
  const int total = static_cast<int>(index.bookCount());
  if (total <= 0) return;

  auto matches = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(total));
  if (!matches) {
    LOG_ERR("LIB", "cannot allocate %u-byte search result buffer", static_cast<unsigned>(total * sizeof(uint16_t)));
    filterFailed = true;
    return;
  }

  uint16_t matchCount = 0;
  std::string author;
  for (int row = 0; row < total; row++) {
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(row));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) continue;
    if (library::matchesQuery(std::string_view(record.fold, record.foldLen), needle)) {
      matches[matchCount++] = static_cast<uint16_t>(row);
      continue;
    }
    // The stored fold covers the title only, so the author has to be read and
    // folded here. That is the search most worth having: the reader who knows
    // the author usually also knows where the book is, while "emily" finding
    // Alice Hunter is the case the shelf exists to answer.
    author.clear();
    if (index.readAuthor(record, author) && library::matchesQuery(library::fold(author), needle)) {
      matches[matchCount++] = static_cast<uint16_t>(row);
    }
  }
  filtered = std::move(matches);
  filteredCount = matchCount;
}

// Staged back-out, shared by the Back button and the header's back arrow:
// clear the search, expand collapsed groups, return focus to the tabs, then
// leave for home.
void LibraryListActivity::handleBackAction() {
  auto& nav = activeNav();
  if (!query.empty()) {
    query.clear();
    applyFilter();
    nav.selected = 0;
    nav.top = 0;
    requestUpdate();
  } else if (groupsCollapsed) {
    restoreExpandedList();
  } else if (!tabsFocused() && !degraded) {
    // Keep the current list and viewport while returning focus to the tabs.
    nav.selected = 0;
    requestUpdate();
  } else {
    onGoHome();
  }
}

void LibraryListActivity::searchActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->openSearch();
}

void LibraryListActivity::backActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->handleBackAction();
}

void LibraryListActivity::rebuildActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->promptRebuildIndex();
}

// Title and author for one entry, read straight from the index. Only ever
// called for rows about to be drawn, so at most a screenful of strings exists
// at once.
bool LibraryListActivity::rowTextFor(const int entry, std::string& title, std::string& author, std::string* fileName) {
  title.clear();
  author.clear();
  if (fileName) fileName->clear();
  if (entry < pinnedCount()) {
    const RecentBook* book = storeBook(entry);
    if (!book) return false;
    title = book->title;
    author = book->author;
    if (fileName) *fileName = book->path;
    return true;
  }
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal != 0xFFFF && index.readRecord(ordinal, record)) {
    // The build already decided both fields — from the book's own metadata when
    // it has any, and with one spelling chosen per author across the library.
    // Re-parsing the name here would throw that away, and only works while the
    // name still looks like "Title - Author".
    if (!index.readAuthor(record, author)) author.clear();
    // The stored title when the book gave one, the filename otherwise.
    if (!index.readTitle(record, title) || title.empty()) index.readName(record, title);
    if (fileName) index.readName(record, *fileName);
  }
  if (title.empty()) title = tr(STR_LIBRARY_UNKNOWN_TITLE);
  return true;
}

bool LibraryListActivity::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  if (lockNextConfirmRelease && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    lockNextConfirmRelease = false;
    return true;
  }
  if (lockNextBackRelease && mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    lockNextBackRelease = false;
    return true;
  }

#if FREEINK_DEVICE_METALIO_EINK4
  if (handleBeenderTouch()) return true;
#endif

  return false;
}

bool LibraryListActivity::handleButtons() {
  const int count = listCount();

  // Every hold action fires at the threshold, mid-hold, including the ones
  // that open a dialog (remove-recent, delete). The release that follows is
  // armed as suppressed by wasLongPressed() and consumed globally by
  // ActivityManager::loop() before any activity runs, so it cannot land in
  // the freshly opened confirmation and select its default.
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, LONG_PRESS_MS)) {
    if (tabsFocused()) {
      if (!degraded) toggleSortDirection();
    } else if (isRecentSort(sortOrder)) {
      showRecentBookOptions(selectedEntry());
    } else if (deleteEligible()) {
      if (count > 0) promptDeleteBook(selectedEntry());
    } else if (!groupsCollapsed && groupable()) {
      collapseGroups(selectedEntry());
    } else {
      activateIndex(selectedEntry());
    }
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    handleBackAction();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (tabsFocused()) {
      stepTab(1);
      return true;
    }
    if (count > 0) activateIndex(selectedEntry());
    return true;
  }

  return false;
}

void LibraryListActivity::navigateButtons() {
  const int count = listCount();
  if (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    navigationStartedOnTabs = tabsFocused();
  }
  buttonNavigator.onNextPress([this, count] {
    if (count > 0) moveRingTo(ringPos() == count ? 1 : ringPos() + 1);
  });
  buttonNavigator.onPreviousPress([this, count] {
    if ((!navigationStartedOnTabs || degraded) && count > 0) {
      moveRingTo(ringPos() <= 1 ? count : ringPos() - 1);
    }
  });
  // Search is an activation: defer it so holding Previous can still step tabs.
  buttonNavigator.onPreviousRelease([this] {
    if (navigationStartedOnTabs && tabsFocused() && !degraded) openSearch();
  });
  // A held button steps tabs while the strip has focus (the base behaviour
  // Settings keeps) and page-jumps once the selection is down in the rows,
  // where fast travel through a long shelf is what a hold means.
  buttonNavigator.onNextContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::nextPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
  buttonNavigator.onPreviousContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(-1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::previousPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
}

void LibraryListActivity::buildRows(UiScreen& screen) {
  auto& nav = activeNav();
  const int count = listCount();
  const bool authorGrouped = isAuthorSort(sortOrder);
  const bool grouped = !isRecentSort(sortOrder);

  fui::ListProps props = makeListProps();
  props.count = static_cast<uint16_t>(count);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 2;
  // Breathing room between rows; the dense theme default packs the two-line
  // rows edge-to-edge.
  props.rowGap = std::max<int16_t>(screen.theme().listRowGap, 6);
  props.headerUnderline = false;
  syncTabListViewport(screen, props);

  // Keep one extra entry in the reusable window for a clipped trailing row.
  const size_t cap = static_cast<size_t>(nav.visibleRows > 0 ? nav.visibleRows : 1) + 1;
  if (winTitles.size() < cap) winTitles.resize(cap);
  if (winAuthors.size() < cap) winAuthors.resize(cap);
  if (!groupsCollapsed && winHeaders.size() < cap) winHeaders.resize(cap);
  winItems.clear();
  if (winItems.capacity() < cap) winItems.reserve(cap);

  int rows = 0;
  int headers = 0;
  uint32_t previousInitial = 0;
  std::string rowFile;
  rowFile.reserve(128);
  // Capture this after syncTabListViewport(), which may clamp nav.top.
  const int windowStart = static_cast<int>(props.topIndex);
  for (int entry = windowStart; entry < count && rows < static_cast<int>(cap); entry++) {
    std::string& title = winTitles[static_cast<size_t>(rows)];
    std::string& author = winAuthors[static_cast<size_t>(rows)];
    fui::ListItem item;
    if (groupsCollapsed) {
      const int bookEntry = groupStarts[entry];
      if (authorGrouped) {
        rowTextFor(bookEntry, title, author);
        formatAuthorHeading(author, title);
      } else {
        formatInitialHeading(titleInitialFor(bookEntry), title);
      }
    } else {
      if (!rowTextFor(entry, title, author, &rowFile)) continue;
      uint32_t initial = 0;
      bool startsGroup = false;
      if (authorGrouped) {
        startsGroup = rows == 0 || author != winAuthors[static_cast<size_t>(rows - 1)];
      } else if (grouped) {
        initial = titleInitialFor(entry);
        startsGroup = rows == 0 || initial != previousInitial;
        previousInitial = initial;
      }
      if (startsGroup) {
        std::string& heading = winHeaders[static_cast<size_t>(headers++)];
        if (authorGrouped)
          formatAuthorHeading(author, heading);
        else
          formatInitialHeading(initial, heading);
        item.sectionHeading = heading.c_str();
      }
      if (!authorGrouped && !author.empty()) item.subtitle = author.c_str();
    }

    item.label = title.c_str();
    // Group headings stay bare; every book row gets its file-type icon.
    if (!groupsCollapsed && !rowFile.empty()) item.icon = listIconFor(UITheme::getFileIcon(rowFile), 32);
    item.actionValue = static_cast<int16_t>(entry);
    winItems.push_back(item);
    rows++;
  }

  props.items = winItems.data();
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  props.itemsWindowCount = static_cast<uint16_t>(winItems.size());
#if FREEINK_CAP_TOUCH
  configureSwipeDelete(screen, props);
#endif
  screen.list(props);
#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  const int next = nav.drawnRows;
  const auto body = screen.body();
  LOG_DBG("LIB", "page tab=%d top=%d full=%d loaded=%d body=%d..%d next=%d title=%s", activeTabIndex, windowStart,
          nav.drawnRows, rows, body.y, body.bottom(),
          next < rows ? winItems[static_cast<size_t>(next)].actionValue : -1,
          next < rows ? winItems[static_cast<size_t>(next)].label : "<none>");
  LOG_DBG("LIB", "page first=%d title=%s", rows > 0 ? winItems[0].actionValue : -1,
          rows > 0 ? winItems[0].label : "<none>");
#endif
}

void LibraryListActivity::formatInitialHeading(uint32_t initial, std::string& out) {
  out.clear();
  if (initial == 0) {
    out.push_back('#');
    return;
  }
  if (initial >= 'a' && initial <= 'z') initial -= 'a' - 'A';
  utf8AppendCodepoint(initial, out);
}

void LibraryListActivity::formatAuthorHeading(const std::string& author, std::string& out) const {
  out = author.empty() ? std::string(tr(STR_LIBRARY_UNKNOWN_AUTHOR)) : author;
  if (author.empty()) return;
  const size_t lastSpace = out.find_last_of(' ');
  if (lastSpace != std::string::npos && lastSpace + 1 < out.size()) {
    out = out.substr(lastSpace + 1) + ", " + out.substr(0, lastSpace);
  }
}

void LibraryListActivity::buildHeader(UiScreen& screen) {
  CatalogHeaderButton search;
  CatalogHeaderButton rebuild;
  if (!degraded) {
    search = {fui::bitmapFromIcon(icon_search_32), ACTION_SEARCH};
    // Button boards reach rebuild through the row options menu.
    if (mappedInput.hasTouch()) rebuild = {fui::bitmapFromIcon(icon_refresh_cw_32), ACTION_REBUILD};
  }
  catalogScreenHeader(screen, renderer, headerTitle(), search, rebuild, ACTION_BACK);
}

void LibraryListActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // The position readout owns the line above the hints; rows must not overlap
  // it.
  constexpr int READOUT_GAP = 4;  // the list's fold sits just above the readout's line box
  const int16_t readoutReserved = static_cast<int16_t>(renderer.getLineHeight(SMALL_FONT_ID) + READOUT_GAP);
  const Rect area = UITheme::getContentArea(renderer);
  const auto bottomInset = static_cast<int16_t>(renderer.getScreenHeight() - area.y - area.height);
  buildHeader(screen);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                  static_cast<int16_t>(bottomInset + metrics.buttonHintsHeight + readoutReserved), 0});

  if (!degraded) buildTabBar(screen);
  if (bookRowCount() == 0) {
    const char* message = tr(STR_LIBRARY_NO_RESULTS);
    if (filterFailed) {
      message = tr(STR_LIBRARY_SEARCH_UNAVAILABLE);
    } else if (openedOnly() && index.bookCount() > 0) {
      message = tr(STR_LIBRARY_NO_OPENED);
    } else if (query.empty()) {
      message = tr(STR_LIBRARY_EMPTY);
    }
    screen.centeredText(message);
    return;
  }
  buildRows(screen);
}

// "12/69 books" at the bottom right: which book is selected, out of how many.
//
// NOT a page count. How many rows fit varies with the view (author headings
// consume band height), so a page total grows and shrinks as you scroll. The
// book position is stable by construction, and it answers the question the
// reader actually has: how far in am I, and how much is left.
void LibraryListActivity::drawPositionReadout() const {
  const int count = listCount();
  if (count <= 0) return;

  char buf[32];
  const char* positionFormat = groupsCollapsed ? tr(STR_LIBRARY_GROUP_POSITION) : tr(STR_LIBRARY_POSITION);
  snprintf(buf, sizeof(buf), positionFormat, selectedEntry() + 1, count);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getTextWidth(SMALL_FONT_ID, buf);
  // Bottom-right of the viewable area, clear of the bezel and rounded corner.
  const Rect area = UITheme::getContentArea(renderer);
  const int right = std::max(renderer.getScreenWidth() - area.x - area.width, bottomCornerClearance());
  const int x = renderer.getScreenWidth() - right - width - SIDE_PADDING;
  const int y = area.y + area.height - metrics.buttonHintsHeight - renderer.getLineHeight(SMALL_FONT_ID);
  renderer.drawText(SMALL_FONT_ID, x, y, buf, true);
}

const char* LibraryListActivity::headerTitle() const {
  if (!headerSearchTitle.empty()) return headerSearchTitle.c_str();
  return degraded ? tr(STR_LIBRARY_TITLE_UNSORTED) : tr(STR_LIBRARY);
}

void LibraryListActivity::drawHoldHelp() const {
  if (mappedInput.hasTouch() || groupsCollapsed) return;
  const char* help = nullptr;
  if (tabsFocused() && !degraded)
    help = tr(STR_LIBRARY_HOLD_SORT);
  else if (!tabsFocused() && isRecentSort(sortOrder) && listCount() > 0)
    help = tr(STR_LIBRARY_HOLD_OPTIONS);  // recent rows: hold opens the row menu
  else if (!tabsFocused() && deleteEligible() && listCount() > 0)
    help = tr(STR_HOLD_OPEN_TO_DELETE);
  else if (!tabsFocused() && groupable())
    help = tr(STR_LIBRARY_HOLD_GROUPS);
  if (!help) return;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const Rect area = UITheme::getContentArea(renderer);
  const int left = std::max(area.x, bottomCornerClearance());
  const int y = area.y + area.height - metrics.buttonHintsHeight - lineHeight;
  GUI.drawHelpText(renderer,
                   Rect{left + SIDE_PADDING, y, renderer.getScreenWidth() / 2 - left - SIDE_PADDING, lineHeight}, help);
}

// OptionPopup is a self-contained modal: it owns the whole frame (hints
// included) whenever it is up, mirroring the FileBrowser pattern.
void LibraryListActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
#if FREEINK_DEVICE_METALIO_EINK4
  renderBeenderLibrary();
  return;
#endif
  UiTabListActivity::render(std::move(lock));
}

#if FREEINK_DEVICE_METALIO_EINK4
bool LibraryListActivity::handleBeenderTouch() {
  using namespace beender_lib;
  const int pageWidth = renderer.getScreenWidth();
  const int contentW = pageWidth - 2 * kMarginX;
  auto& nav = activeNav();

  // Header left (< Back)
  int col = -1;
  auto hit = mappedInput.colTouch(col, kMarginX, 110, 1, kHeaderY, kHeaderY + kHeaderH, 110);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down) handleBackAction();
    return true;
  }

  // Header right (Search when not degraded)
  if (!degraded) {
    hit = mappedInput.colTouch(col, pageWidth - kMarginX - 110, 110, 1, kHeaderY, kHeaderY + kHeaderH, 110);
    if (hit != MappedInputManager::RowTouch::None) {
      if (hit != MappedInputManager::RowTouch::Down) openSearch();
      return true;
    }
  }

  // Tab strip (Recent | Title | Author)
  if (!degraded) {
    const int tabW = (contentW - (TAB_SLOTS - 1) * kTabGap) / TAB_SLOTS;
    const int tabStartX = kMarginX + (contentW - (TAB_SLOTS * tabW + (TAB_SLOTS - 1) * kTabGap)) / 2;
    hit = mappedInput.colTouch(col, tabStartX, tabW + kTabGap, TAB_SLOTS, kTabY, kTabY + kTabH, tabW);
    if (hit != MappedInputManager::RowTouch::None) {
      if (hit != MappedInputManager::RowTouch::Down) selectTab(col, true);
      return true;
    }
  }

  const int count = listCount();
  if (count == 0) {
    // Empty-state "Rebuild Index" pill
    hit = mappedInput.colTouch(col, kMarginX + 120, contentW - 240, 1, 326, 368, contentW - 240);
    if (hit != MappedInputManager::RowTouch::None) {
      if (hit != MappedInputManager::RowTouch::Down) promptRebuildIndex();
      return true;
    }
    return false;
  }

  // Book row cards
  const int top = std::max(0, std::min(nav.top, std::max(0, count - 1)));
  int row = -1;
  const auto rowHit = mappedInput.rowTouch(row, kListY, kRowH + kRowGap, kRowsPerPage, kMarginX, kMarginX + contentW,
                                           kRowH);
  if (rowHit != MappedInputManager::RowTouch::None) {
    const int entry = top + row;
    if (entry < count) {
      if (rowHit != MappedInputManager::RowTouch::Down) {
        nav.selected = entry + 1;
        activateIndex(entry);
      }
      return true;
    }
  }

  // Pagination footer (< Prev | Next >)
  hit = mappedInput.colTouch(col, kMarginX, kFooterBtnW, 1, kFooterY, kFooterY + kFooterH, kFooterBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down && top > 0) {
      nav.top = std::max(0, top - kRowsPerPage);
      nav.selected = nav.top + 1;
      requestUpdate();
    }
    return true;
  }
  hit = mappedInput.colTouch(col, kMarginX + contentW - kFooterBtnW, kFooterBtnW, 1, kFooterY, kFooterY + kFooterH,
                             kFooterBtnW);
  if (hit != MappedInputManager::RowTouch::None) {
    if (hit != MappedInputManager::RowTouch::Down && top + kRowsPerPage < count) {
      nav.top = top + kRowsPerPage;
      nav.selected = nav.top + 1;
      requestUpdate();
    }
    return true;
  }

  return false;
}

void LibraryListActivity::renderBeenderLibrary() {
  using namespace beender_lib;
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  renderer.clearScreen();
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  // --- 1. Solid BLACK rounded top header (< Back | library | count) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrStatusY = kHeaderY + (kHeaderH - ui10H) / 2;
  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrStatusY, "< Back", false, EpdFontFamily::BOLD);

  const std::string titleStr = renderer.truncatedText(UI_12_FONT_ID, query.empty() ? "library" : headerTitle(), 210);
  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, titleStr.c_str(), EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, titleStr.c_str(),
                    false, EpdFontFamily::BOLD);

  const int count = listCount();
  char countBuf[24];
  if (!degraded && query.empty()) {
    snprintf(countBuf, sizeof(countBuf), "Search");
  } else {
    snprintf(countBuf, sizeof(countBuf), "%d", count);
  }
  const int countW = renderer.getTextWidth(UI_10_FONT_ID, countBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - countW, hdrStatusY, countBuf, false, EpdFontFamily::BOLD);

  // --- 2. Tab / Filter Pills (Recent | Title | Author) ---
  if (!degraded) {
    const int tabW = (contentW - (TAB_SLOTS - 1) * kTabGap) / TAB_SLOTS;
    const int tabStartX = kMarginX + (contentW - (TAB_SLOTS * tabW + (TAB_SLOTS - 1) * kTabGap)) / 2;
    for (int t = 0; t < TAB_SLOTS; ++t) {
      const int tx = tabStartX + t * (tabW + kTabGap);
      const bool active = (t == activeTab());
      if (active) {
        renderer.fillRoundedRect(tx, kTabY, tabW, kTabH, 8, Color::Black);
      } else {
        renderer.fillRoundedRect(tx + 2, kTabY + 2, tabW, kTabH, 8, Color::Black);
        renderer.fillRoundedRect(tx, kTabY, tabW, kTabH, 8, Color::White);
        renderer.drawRoundedRect(tx, kTabY, tabW, kTabH, 2, 8, true);
      }
      char tabBuf[32];
      if (active) {
        snprintf(tabBuf, sizeof(tabBuf), "%s %s", tabLabel(t), isDescending(sortOrder) ? "v" : "^");
      } else {
        snprintf(tabBuf, sizeof(tabBuf), "%s", tabLabel(t));
      }
      const int lw = renderer.getTextWidth(SMALL_FONT_ID, tabBuf, EpdFontFamily::BOLD);
      renderer.drawText(SMALL_FONT_ID, tx + (tabW - lw) / 2, kTabY + (kTabH - smallH) / 2, tabBuf, !active,
                        EpdFontFamily::BOLD);
    }
  }

  // --- 3. Book Row Sticker Cards or Honest Empty State ---
  auto& nav = activeNav();
  if (count <= 0) {
    constexpr int emptyY = 180;
    constexpr int emptyH = 220;
    drawStickerCard(renderer, kMarginX, emptyY, contentW, emptyH, 10, false);

    // Hairline mini book icon
    const int bx = pageWidth / 2 - 14;
    const int by = emptyY + 34;
    renderer.drawRect(bx, by, 28, 38, 2, true);
    renderer.drawLine(bx + 7, by, bx + 7, by + 37, 1, true);
    renderer.drawLine(bx + 12, by + 12, bx + 22, by + 12, 1, true);
    renderer.drawLine(bx + 12, by + 18, bx + 20, by + 18, 1, true);

    const char* msg = filterFailed ? "Search unavailable."
                                   : (!query.empty() ? "No matching books." : "Library is empty.");
    const int msgW = renderer.getTextWidth(UI_12_FONT_ID, msg, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, (pageWidth - msgW) / 2, emptyY + 88, msg, true, EpdFontFamily::BOLD);

    const char* sub = !query.empty() ? "Tap < Back to clear your search." : "Add EPUB, TXT, or XTC books to SD.";
    const int subW = renderer.getTextWidth(SMALL_FONT_ID, sub, EpdFontFamily::REGULAR);
    renderer.drawText(SMALL_FONT_ID, (pageWidth - subW) / 2, emptyY + 120, sub, true, EpdFontFamily::REGULAR);

    // Tappable Rebuild Index pill
    const int pillW = 160;
    const int pillH = 38;
    const int pillX = (pageWidth - pillW) / 2;
    const int pillY = emptyY + 150;
    renderer.fillRoundedRect(pillX, pillY, pillW, pillH, 6, Color::Black);
    const char* btn = "Rebuild Index";
    const int btnW = renderer.getTextWidth(SMALL_FONT_ID, btn, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, pillX + (pillW - btnW) / 2, pillY + (pillH - smallH) / 2, btn, false,
                      EpdFontFamily::BOLD);
  } else {
    // Keep viewport synced with active selection when navigating by buttons.
    const int selEntry = tabsFocused() ? -1 : selectedEntry();
    if (selEntry >= 0) {
      if (selEntry < nav.top) nav.top = selEntry;
      if (selEntry >= nav.top + kRowsPerPage) nav.top = selEntry - kRowsPerPage + 1;
    }
    const int maxTop = std::max(0, ((count - 1) / kRowsPerPage) * kRowsPerPage);
    if (nav.top > maxTop) nav.top = maxTop;
    if (nav.top < 0) nav.top = 0;

    std::string title;
    std::string author;
    std::string fileName;
    for (int i = 0; i < kRowsPerPage; ++i) {
      const int entry = nav.top + i;
      if (entry >= count) break;
      const int ry = kListY + i * (kRowH + kRowGap);
      const bool selected = (!tabsFocused() && entry == selEntry);
      const bool fg = !selected;

      drawStickerCard(renderer, kMarginX, ry, contentW, kRowH, 8, selected);

      title.clear();
      author.clear();
      fileName.clear();
      int progress = -1;
      if (groupsCollapsed) {
        const int bookEntry = groupStarts[entry];
        if (isAuthorSort(sortOrder)) {
          rowTextFor(bookEntry, title, author, &fileName);
          formatAuthorHeading(author, title);
        } else {
          formatInitialHeading(titleInitialFor(bookEntry), title);
        }
        author.clear();
      } else {
        rowTextFor(entry, title, author, &fileName);
        // Resolve real book progress for visible rows only.
        std::string fullPath;
        if (entry < pinnedCount()) {
          const RecentBook* book = storeBook(entry);
          if (book) fullPath = book->path;
        } else if (index.isOpen()) {
          const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
          library::ClixRecord rec{};
          if (ordinal != 0xFFFF && index.readRecord(ordinal, rec)) index.readPath(rec, fullPath);
        }
        if (!fullPath.empty()) progress = loadBookProgress(fullPath);
      }

      // Left format badge (mini book silhouette with generous horizontal padding)
      const int badgeX = kMarginX + 14;
      const int badgeY = ry + (kRowH - 64) / 2;
      const int badgeW = 62;
      const int badgeH = 64;
      renderer.drawRect(badgeX, badgeY, badgeW, badgeH, 1, fg);
      renderer.drawLine(badgeX + 6, badgeY, badgeX + 6, badgeY + badgeH - 1, 1, fg);
      const char* fmt = groupsCollapsed ? "GRP" : formatBadgeForPath(fileName);
      const int fmtW = renderer.getTextWidth(SMALL_FONT_ID, fmt, EpdFontFamily::BOLD);
      renderer.drawText(SMALL_FONT_ID, badgeX + 6 + ((badgeW - 6) - fmtW) / 2, badgeY + (badgeH - smallH) / 2, fmt, fg,
                        EpdFontFamily::BOLD);

      // Text column
      const int textX = badgeX + badgeW + 14;
      const int textW = (kMarginX + contentW - 14) - textX;
      const auto titleLines = renderer.wrappedText(UI_10_FONT_ID, title.c_str(), textW, 2, EpdFontFamily::BOLD);
      int ty = ry + 14;
      for (const auto& line : titleLines) {
        renderer.drawText(UI_10_FONT_ID, textX, ty, line.c_str(), fg, EpdFontFamily::BOLD);
        ty += ui10H;
      }
      if (!author.empty()) {
        const auto authStr = renderer.truncatedText(SMALL_FONT_ID, author.c_str(), textW);
        renderer.drawText(SMALL_FONT_ID, textX, ty + 2, authStr.c_str(), fg, EpdFontFamily::REGULAR);
      }

      // Real progress bar when book has recorded reading progress
      if (progress >= 0) {
        const int pct = std::min(100, std::max(0, progress));
        char pBuf[10];
        snprintf(pBuf, sizeof(pBuf), "%d%%", pct);
        const int pW = renderer.getTextWidth(SMALL_FONT_ID, pBuf, EpdFontFamily::BOLD);
        const int barY = ry + kRowH - 18;
        const int barW = textW - pW - 10;
        renderer.drawRect(textX, barY, barW, 8, 1, fg);
        const int fillW = (barW - 2) * pct / 100;
        if (fillW > 0) renderer.fillRect(textX + 1, barY + 1, fillW, 6, fg);
        renderer.drawText(SMALL_FONT_ID, textX + barW + 10, barY + 4 - smallH / 2, pBuf, fg, EpdFontFamily::BOLD);
      }
    }
  }

  // --- 4. Pagination Footer (< Prev | page/total | Next >) ---
  const int curPage = count > 0 ? (nav.top / kRowsPerPage) + 1 : 0;
  const int totalPages = count > 0 ? (count + kRowsPerPage - 1) / kRowsPerPage : 0;
  const bool hasPrev = nav.top > 0;
  const bool hasNext = (nav.top + kRowsPerPage) < count;

  // Prev pill
  renderer.fillRoundedRect(kMarginX, kFooterY, kFooterBtnW, kFooterH, 8, Color::White);
  renderer.drawRoundedRect(kMarginX, kFooterY, kFooterBtnW, kFooterH, hasPrev ? 2 : 1, 8, true);
  const char* prevLabel = hasPrev ? "< Prev" : "- -";
  const int prevW = renderer.getTextWidth(SMALL_FONT_ID, prevLabel, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, kMarginX + (kFooterBtnW - prevW) / 2, kFooterY + (kFooterH - smallH) / 2, prevLabel,
                    true, EpdFontFamily::BOLD);

  // Next pill
  const int nextX = kMarginX + contentW - kFooterBtnW;
  renderer.fillRoundedRect(nextX, kFooterY, kFooterBtnW, kFooterH, 8, Color::White);
  renderer.drawRoundedRect(nextX, kFooterY, kFooterBtnW, kFooterH, hasNext ? 2 : 1, 8, true);
  const char* nextLabel = hasNext ? "Next >" : "- -";
  const int nextW = renderer.getTextWidth(SMALL_FONT_ID, nextLabel, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, nextX + (kFooterBtnW - nextW) / 2, kFooterY + (kFooterH - smallH) / 2, nextLabel,
                    true, EpdFontFamily::BOLD);

  // Center readout pill
  char pageBuf[32];
  if (count > 0) {
    snprintf(pageBuf, sizeof(pageBuf), "%d / %d  (%d)", curPage, totalPages, count);
  } else {
    snprintf(pageBuf, sizeof(pageBuf), "0 books");
  }
  const int pageW = renderer.getTextWidth(SMALL_FONT_ID, pageBuf, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, (pageWidth - pageW) / 2, kFooterY + (kFooterH - smallH) / 2, pageBuf, true,
                    EpdFontFamily::BOLD);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
#endif

void LibraryListActivity::drawFooter() {
  drawPositionReadout();
  drawHoldHelp();

  const bool backGoesHome = tabsFocused() && !groupsCollapsed && query.empty();
  const char* backLabel = backGoesHome ? tr(STR_HOME) : tr(STR_BACK);
  const char* confirmLabel = groupsCollapsed ? tr(STR_SELECT) : tr(STR_OPEN);
  const bool canSearch = tabsFocused() && !degraded;
  const auto labels = mappedInput.mapLabels(backLabel, tabsFocused() ? tr(STR_TOGGLE) : confirmLabel,
                                            canSearch ? tr(STR_SEARCH) : tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
