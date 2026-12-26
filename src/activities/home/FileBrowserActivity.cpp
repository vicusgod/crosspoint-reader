#include "FileBrowserActivity.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <functional>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"
#include "util/BookmarkUtil.h"
#if FREEINK_DEVICE_METALIO_EINK4
#include <HalDisplay.h>

#include "HapticFeedback.h"
#endif

namespace fui = freeink::ui;

namespace {
constexpr unsigned long GO_HOME_MS = 1000;
constexpr size_t NAME_BUFFER_SIZE = 500;

std::string getBookCachePath(const std::string& path) {
  const char* prefix = nullptr;
  if (FsHelpers::hasReflowableBookExtension(path)) {
    return Epub::findCachePath(path, "/.crosspoint");
  } else if (FsHelpers::hasXtcExtension(path)) {
    prefix = "xtc_";
  } else {
    return "";
  }
  return std::string("/.crosspoint/") + prefix + std::to_string(std::hash<std::string>{}(path));
}

bool moveStatePath(const std::string& oldPath, const std::string& newPath, bool& moved) {
  moved = false;
  if (oldPath.empty() || !Storage.exists(oldPath.c_str())) return true;
  if (Storage.exists(newPath.c_str())) {
    LOG_ERR("FileBrowser", "Rename state target already exists: %s", newPath.c_str());
    return false;
  }
  moved = Storage.rename(oldPath.c_str(), newPath.c_str());
  if (!moved) LOG_ERR("FileBrowser", "Failed to move rename state: %s -> %s", oldPath.c_str(), newPath.c_str());
  return moved;
}

void rollBackStatePath(const std::string& oldPath, const std::string& newPath, const bool moved) {
  if (moved && !Storage.rename(newPath.c_str(), oldPath.c_str())) {
    LOG_ERR("FileBrowser", "Failed to roll back rename state: %s -> %s", newPath.c_str(), oldPath.c_str());
  }
}
}  // namespace

std::string getFileExtension(const std::string& filename);

void formatFileName(const std::string& filename, char* buffer, const size_t bufferSize) {
  if (filename.empty()) {
    buffer[0] = '\0';
    return;
  }
  const bool isDirectory = filename.back() == '/';
  const size_t dot = isDirectory ? filename.size() - 1 : filename.rfind('.');
  const int length = static_cast<int>(dot == std::string::npos ? filename.size() : dot);
  const char* format = isDirectory && !UITheme::getInstance().getTheme().showsFileIcons() ? "[%.*s]" : "%.*s";
  snprintf(buffer, bufferSize, format, length, filename.c_str());
  // Compose only the display copy; filesystem lookup needs the raw entry bytes.
  utf8ComposeNfcInPlace(buffer);
}

void formatFileExtension(const std::string& filename, char* buffer, const size_t bufferSize) {
  buffer[0] = '\0';
  if (filename.empty() || filename.back() == '/') return;
  if (const char* extension = strrchr(filename.c_str(), '.')) snprintf(buffer, bufferSize, "%s", extension);
}

FileBrowserActivity::FileBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                         std::string initialPath, const Mode mode)
    : UiListActivity("FileBrowser", renderer, mappedInput, /*wantsTouchLongPress=*/true),
      mode(mode),
      basepath(initialPath.empty() ? "/" : std::move(initialPath)) {}

void FileBrowserActivity::loadFiles() {
  files.clear();
  prewarmedStart = -1;  // new folder contents: re-prewarm the visible window

  auto root = Storage.open(basepath.c_str());
  if (!root || !root.isDirectory()) {
    return;
  }

  root.rewindDirectory();

  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "fileNameBuffer not allocated");
    root.close();
    return;
  }

  // Size `files` once before the fill loop: doubling growth on a large folder
  // holds the old and new string blocks live across the final realloc. The
  // count-only pass reads no names, so filtered-out entries just over-reserve
  // by a few slots.
  size_t entryCount = 0;
  for (auto file = root.openNextFile(); file; file = root.openNextFile()) ++entryCount;
  root.rewindDirectory();
  files.reserve(entryCount);

  for (auto file = root.openNextFile(); file; file = root.openNextFile()) {
    file.getName(fileNameBuffer.get(), NAME_BUFFER_SIZE);
    const bool isDirectory = file.isDirectory();
    if ((!SETTINGS.showHiddenFiles && fileNameBuffer[0] == '.') ||
        strcmp(fileNameBuffer.get(), "System Volume Information") == 0) {
      continue;
    }

    if (isDirectory) {
      files.emplace_back(std::string(fileNameBuffer.get()) + "/");
    } else {
      std::string_view filename{fileNameBuffer.get()};
      if (mode == Mode::PickFirmware) {
        // Firmware picker: only show .bin files.
        if (FsHelpers::checkFileExtension(filename, ".bin")) {
          files.emplace_back(filename);
        }
      } else if (FsHelpers::hasReflowableBookExtension(filename) || FsHelpers::hasXtcExtension(filename) ||
                 FsHelpers::hasImageExtension(filename)) {
        files.emplace_back(filename);
      }
    }
  }
  root.close();
  FsHelpers::sortFileList(files);
}

// fui::ListProps::rowProvider — formats row `index` from files[index] into the
// activity's scratch buffers on demand. Runs on the render task only for the
// rows the list actually lays out, so nothing per-file is materialized beyond
// `files` itself. The label/value pointers stay valid until the next call,
// which is all the provider contract requires. The "[folder]" format is
// theme-dependent, but it's re-derived here on every
// repaint, so a theme change picked up while this activity was paused
// underneath another screen needs no cache invalidation.
void FileBrowserActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<FileBrowserActivity*>(ctx);
  if (index >= self->files.size()) return;
  const std::string& entry = self->files[index];
  formatFileName(entry, self->rowNameBuf, sizeof(self->rowNameBuf));
  item.label = self->rowNameBuf;
  // With extensions hidden the row has no value column, so the name gets the full width. A name that is only an
  // extension (".epub", " .epub") keeps it, or the row would have no visible text.
  if (SETTINGS.showFileExtensions || self->rowNameBuf[strspn(self->rowNameBuf, " ")] == '\0') {
    formatFileExtension(entry, self->rowExtBuf, sizeof(self->rowExtBuf));
    if (self->rowExtBuf[0] != '\0') {
      item.value = self->rowExtBuf;
    }
  }
  item.icon = listIconFor(UITheme::getFileIcon(entry));
  item.actionValue = static_cast<int16_t>(index);
}

// Batch-prewarm the CJK fallback glyphs for a bounded window of display names
// starting at the viewport top — one SD pass per list page (the reader TOC's
// refreshTocWindow pattern) instead of one unbounded pass over the whole
// folder. Getter form: no concatenated copy (a bare-new string append aborts
// under heap pressure). The last index covers the bottom path band: basepath
// (possibly a CJK folder name) draws in the same small font, so it must live
// in the same batch or it would evict the rows' glyphs when the heap gate
// disables union merging. (prewarmFallbackText appends the truncation
// ellipsis.)
void FileBrowserActivity::prewarmRowGlyphs(const int start) {
  const int total = static_cast<int>(files.size());
  int clamped = start;
  if (clamped > total - PREWARM_WINDOW) clamped = total - PREWARM_WINDOW;
  if (clamped < 0) clamped = 0;
  if (clamped == prewarmedStart) return;
  prewarmedStart = clamped;
  const int count = total - clamped < PREWARM_WINDOW ? total - clamped : PREWARM_WINDOW;

  struct PrewarmCtx {
    FileBrowserActivity* self;
    int first;
    int count;
  } prewarmCtx{this, clamped, count};
  renderer.prewarmFallbackText(
      uiScaleSpec().smallFontId,
      [](const void* ctx, uint32_t i) -> const char* {
        auto* c = const_cast<PrewarmCtx*>(static_cast<const PrewarmCtx*>(ctx));
        if (i < static_cast<uint32_t>(c->count)) {
          formatFileName(c->self->files[c->first + i], c->self->rowNameBuf, sizeof(c->self->rowNameBuf));
          return c->self->rowNameBuf;
        }
        return c->self->basepath.c_str();
      },
      &prewarmCtx, static_cast<uint32_t>(count) + 1);
}

void FileBrowserActivity::onEnter() {
  UiListActivity::onEnter();

  fileNameBuffer = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "malloc failed for name buffer");
    return;
  }

  auto root = Storage.open(basepath.c_str());
  if (!root) {
    basepath = "/";
    loadFiles();
  } else if (!root.isDirectory()) {
    const std::string oldPath = basepath;
    basepath = FsHelpers::extractFolderPath(basepath);
    loadFiles();

    const auto pos = oldPath.find_last_of('/');
    const std::string fileName = oldPath.substr(pos + 1);
    // The first screen build pulls the viewport to it (ListNav follow-on-build).
    nav.selected = static_cast<int>(findEntry(fileName));
  } else {
    loadFiles();
  }
}

void FileBrowserActivity::onExit() {
  Activity::onExit();
  files.clear();
  fileNameBuffer.reset();
}

// To avoid traversing directories twice (once for cache clearing, once for deletion),
// we do both in one pass here, instead of using Storage.removeDir
bool FileBrowserActivity::removeDirFile(const std::string& fullPath) {
  auto file = Storage.open(fullPath.c_str());
  if (!file) {
    LOG_ERR("FileBrowser", "Failed to open for metadata clearing: %s", fullPath.c_str());
    return false;
  }

  if (!file.isDirectory()) {
    file.close();
    return removeBookFile(fullPath);
  }
  file.close();

  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "fileNameBuffer not allocated");
    return false;
  }

  // Stack of (dirPath, postOrder): postOrder=true means rmdir this path after children are processed.
  std::vector<std::pair<std::string, bool>> stack;
  stack.reserve(16);
  stack.push_back({fullPath, false});

  while (!stack.empty()) {
    auto [currentPath, postOrder] = std::move(stack.back());
    stack.pop_back();

    if (postOrder) {
      if (!Storage.rmdir(currentPath.c_str())) {
        LOG_ERR("FileBrowser", "Failed to rmdir: %s", currentPath.c_str());
        return false;
      }
      continue;
    }

    auto dir = Storage.open(currentPath.c_str());
    if (!dir) {
      LOG_ERR("FileBrowser", "Failed to open dir: %s", currentPath.c_str());
      return false;
    }
    if (!dir.isDirectory()) {
      LOG_ERR("FileBrowser", "Not a directory: %s", currentPath.c_str());
      return false;
    }

    // Push this dir for post-order rmdir (after all children are processed).
    stack.push_back({currentPath, true});

    dir.rewindDirectory();
    for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      entry.getName(fileNameBuffer.get(), NAME_BUFFER_SIZE);
      if (strcmp(fileNameBuffer.get(), ".") == 0 || strcmp(fileNameBuffer.get(), "..") == 0) {
        continue;
      }
      std::string entryPath = currentPath;
      if (entryPath.back() != '/') {
        entryPath += "/";
      }
      entryPath += fileNameBuffer.get();

      const bool isDir = entry.isDirectory();
      entry.close();

      if (isDir) {
        stack.push_back({std::move(entryPath), false});
      } else {
        if (!removeBookFile(entryPath)) {
          LOG_ERR("FileBrowser", "Failed to remove file: %s", entryPath.c_str());
          return false;
        }
      }
    }
  }

  return true;
}

void FileBrowserActivity::activateIndex(const int index) {
  (void)index;  // base already synced nav.selected to the tapped row
  // Activation navigates or opens; a lingering flash would gray an unrelated
  // row on the next list.
  app.clearTapFlash();
  activateSelected();
}

void FileBrowserActivity::onRowLongPress(const int index) {
  (void)index;  // base already synced nav.selected to the pressed row
  app.clearTapFlash();
  if (mode == Mode::Books) {
    showEntryActions();
  } else {
    activateSelected();
  }
}

#if FREEINK_CAP_TOUCH
void FileBrowserActivity::swipeDelete(const int index) {
  nav.selected = index;
  deleteSelected();
}
#endif

void FileBrowserActivity::activateSelected() {
  if (files.empty()) return;
  // A touch activation can carry a row index captured before a delete/reload
  // shrank the list; the next render re-registers the rows.
  if (nav.selected < 0 || nav.selected >= listCount()) return;

  const std::string& entry = files[nav.selected];
  bool isDirectory = (entry.back() == '/');

  // Firmware picker: select file -> return path; navigate into directories normally.
  if (mode == Mode::PickFirmware && !isDirectory) {
    std::string cleanBasePath = basepath;
    if (cleanBasePath.back() != '/') cleanBasePath += "/";
    ActivityResult res{FilePathResult{cleanBasePath + entry}};
    res.isCancelled = false;
    setResult(std::move(res));
    finish();
    return;
  }

  // buildScreen() runs on the render task and reads basepath plus `files`
  // through the row provider; mutate only under the render lock.
  RenderLock lock(*this);
  // A file open can fail and leave this screen up, so only a directory change edits basepath.
  std::string dir = basepath;
  if (dir.back() != '/') dir += "/";

  if (isDirectory) {
    basepath = dir + entry.substr(0, entry.length() - 1);
    loadFiles();
    nav.selected = 0;
    nav.top = 0;
    lock.unlock();
    requestUpdate();
  } else {
    const std::string fullPath = dir + entry;
    lock.unlock();  // onSelectBook launches an activity; don't hold the lock across it
    onSelectBook(fullPath);
  }
}

void FileBrowserActivity::showEntryActions() {
  if (mode != Mode::Books || files.empty() || optionPopup.isActive() || nav.selected < 0 ||
      nav.selected >= listCount()) {
    return;
  }

  const std::string& entry = files[nav.selected];
  const bool isDirectory = entry.back() == '/';
  const int nameLength = static_cast<int>(isDirectory ? entry.size() - 1 : entry.size());
  snprintf(fileNameBuffer.get(), NAME_BUFFER_SIZE, "%.*s", nameLength, entry.c_str());
  utf8ComposeNfcInPlace(fileNameBuffer.get());

  const char* fileActionOptions[] = {tr(STR_OPEN), tr(STR_DELETE), tr(STR_RENAME)};
  RenderLock lock(*this);
  optionPopup.show("", fileNameBuffer.get(), fileActionOptions, isDirectory ? 2 : 3, /*currentIndex=*/0,
                   [this](const int index) {
                     if (index == 0) {
                       activateSelected();
                     } else if (index == 1) {
                       deleteSelected();
                     } else if (index == 2) {
                       startRename();
                     }
                   });
  lock.unlock();
  requestUpdate();
}

void FileBrowserActivity::deleteSelected() {
  if (files.empty() || nav.selected < 0 || nav.selected >= listCount()) return;

  std::string cleanBasePath = basepath;
  if (cleanBasePath.back() != '/') cleanBasePath += "/";
  const std::string entry = files[nav.selected];
  const std::string fullPath = cleanBasePath + entry;

  auto handler = [this, fullPath](const ActivityResult& res) {
    if (res.isCancelled) {
      LOG_DBG("FileBrowser", "Delete cancelled by user");
      return;
    }

    LOG_DBG("FileBrowser", "Attempting to delete: %s", fullPath.c_str());
    if (!removeDirFile(fullPath)) {
      LOG_ERR("FileBrowser", "Failed to delete: %s", fullPath.c_str());
      return;
    }

    LOG_DBG("FileBrowser", "Deleted successfully");
    {
      RenderLock lock(*this);
      loadFiles();
      if (files.empty()) {
        nav.selected = 0;
      } else if (nav.selected >= listCount()) {
        nav.selected = listCount() - 1;
      }
      nav.follow(listCount());
    }
    requestUpdate(true);
  };

  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_ITEM_CONFIRM),
                                                              utf8ComposeNfc(entry));
  if (!confirmation) {
    LOG_ERR("FileBrowser", "OOM: delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirmation), std::move(handler));
}

void FileBrowserActivity::startRename() {
  if (files.empty() || nav.selected < 0 || nav.selected >= listCount()) return;

  const std::string oldEntry = files[nav.selected];
  if (oldEntry.back() == '/') return;

  std::string cleanBasePath = basepath;
  if (cleanBasePath.back() != '/') cleanBasePath += "/";
  const std::string oldPath = cleanBasePath + oldEntry;
  const std::string extension = getFileExtension(oldEntry);
  const std::string initialStem = utf8ComposeNfc(oldEntry.substr(0, oldEntry.size() - extension.size()));
  const size_t maxStemLength = NAME_BUFFER_SIZE - extension.size() - 1;
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_RENAME), initialStem,
                                                           maxStemLength, InputType::Text);
  if (!keyboard) {
    LOG_ERR("FileBrowser", "OOM: rename keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this, oldPath, oldEntry, extension](const ActivityResult& result) {
    if (result.isCancelled) return;
    renameSelectedFile(oldPath, oldEntry, std::get<KeyboardResult>(result.data).text, extension);
  });
}

void FileBrowserActivity::renameSelectedFile(const std::string& oldPath, const std::string& oldEntry,
                                             const std::string& newStem, const std::string& extension) {
  const std::string newEntry = newStem + extension;
  if (newStem.empty() || newEntry.size() >= NAME_BUFFER_SIZE || !FsHelpers::isSafePathComponent(newEntry)) {
    LOG_ERR("FileBrowser", "Invalid rename target: %s", newEntry.c_str());
    return;
  }
  if (newEntry == utf8ComposeNfc(oldEntry)) return;

  const std::string parentPath = FsHelpers::extractFolderPath(oldPath);
  const std::string newPath = (parentPath == "/" ? parentPath : parentPath + "/") + newEntry;
  if (Storage.exists(newPath.c_str())) {
    LOG_ERR("FileBrowser", "Rename target already exists: %s", newPath.c_str());
    return;
  }

  const std::string oldCachePath = getBookCachePath(oldPath);
  // Key only: an old path-only cache for newPath belongs to a different book.
  const std::string newCachePath = FsHelpers::hasReflowableBookExtension(newPath)
                                       ? Epub::makeCachePath(newPath, "/.crosspoint", oldPath)
                                       : getBookCachePath(newPath);
  const bool hasBookmarks = FsHelpers::hasReflowableBookExtension(oldPath);
  const std::string oldBookmarkPath = hasBookmarks ? BookmarkUtil::getBookmarkPath(oldPath) : "";
  const std::string newBookmarkPath = hasBookmarks ? BookmarkUtil::getBookmarkPath(newPath) : "";
  bool cacheMoved = false;
  bool bookmarksMoved = false;
  if (!moveStatePath(oldCachePath, newCachePath, cacheMoved)) return;
  if (!moveStatePath(oldBookmarkPath, newBookmarkPath, bookmarksMoved)) {
    rollBackStatePath(oldCachePath, newCachePath, cacheMoved);
    return;
  }
  if (!ClippingStore::moveBook(oldPath, newPath)) {
    LOG_ERR("FileBrowser", "Failed to rename file: %s -> %s", oldPath.c_str(), newPath.c_str());
    rollBackStatePath(oldBookmarkPath, newBookmarkPath, bookmarksMoved);
    rollBackStatePath(oldCachePath, newCachePath, cacheMoved);
    return;
  }

  sleepImageChanged(newPath.c_str());
  RECENT_BOOKS.updatePath(oldPath, newPath, oldCachePath, newCachePath);
  if (APP_STATE.openEpubPath == oldPath) {
    APP_STATE.openEpubPath = newPath;
    if (!APP_STATE.saveToFile()) LOG_ERR("FileBrowser", "Failed to save renamed open-book path");
  }

  {
    RenderLock lock(*this);
    loadFiles();
    nav.selected = static_cast<int>(findEntry(newEntry));
    nav.follow(listCount());
  }
  requestUpdate(true);
}

bool FileBrowserActivity::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

#if FREEINK_DEVICE_METALIO_EINK4
  if (handleBeenderTouch()) return true;
#endif

  // Long press BACK (1s+) goes to root folder (Books mode only).
  // In firmware-pick mode we keep navigation simple: short Back = up dir / cancel.
  if (mode == Mode::Books && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() >= GO_HOME_MS && basepath != "/") {
    {
      // buildScreen() runs on the render task and reads basepath plus `files`
      // through the row provider; mutate only under the render lock.
      RenderLock lock(*this);
      basepath = "/";
      loadFiles();
      nav.selected = 0;
      nav.top = 0;
    }
    requestUpdate();
    return true;
  }

  return false;
}

bool FileBrowserActivity::handleButtons() {
  if (mode == Mode::Books && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, GO_HOME_MS)) {
    app.clearTapFlash();
    showEntryActions();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelected();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    // Short press: go up one directory, or go home if at root
    if (mappedInput.getHeldTime() < GO_HOME_MS) {
      if (basepath != "/") {
        const std::string oldPath = basepath;

        {
          // buildScreen() runs on the render task and reads basepath plus `files`
          // through the row provider; mutate only under the render lock.
          RenderLock lock(*this);
          basepath.replace(basepath.find_last_of('/'), std::string::npos, "");
          if (basepath.empty()) basepath = "/";
          loadFiles();

          const auto pos = oldPath.find_last_of('/');
          const std::string dirName = oldPath.substr(pos + 1) + "/";
          nav.selected = static_cast<int>(findEntry(dirName));
          nav.top = 0;
          nav.follow(listCount());
        }

        requestUpdate();
      } else if (mode == Mode::PickFirmware) {
        // Firmware picker at root: cancel back to caller instead of going home.
        ActivityResult res;
        res.isCancelled = true;
        setResult(std::move(res));
        finish();
      } else {
        onGoHome();
      }
    }
    return true;
  }

  return false;
}

void FileBrowserActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
#if FREEINK_DEVICE_METALIO_EINK4
  (void)lock;
  renderBeenderFileBrowser();
  return;
#endif
  UiListActivity::render(std::move(lock));
}

std::string getFileExtension(const std::string& filename) {
  if (filename.back() == '/') {
    return "";
  }
  const auto pos = filename.rfind('.');
  return filename.substr(pos);
}

void FileBrowserActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  // Full path band at the bottom: separator on top, left-truncated so the
  // deepest directory stays visible.
  {
    const int pathLineHeight = renderer.getLineHeight(SMALL_FONT_ID);
    const fui::Rect band = screen.takeBottom(static_cast<int16_t>(pathLineHeight + metrics.verticalSpacing));
    screen.target().fill(fui::Rect{band.x, band.y, band.width, 3}, fui::Paint::solid(fui::Color::Black));
    const int pathY =
        band.y + metrics.verticalSpacing / 2 + (band.height - metrics.verticalSpacing / 2 - pathLineHeight) / 2;
    const int pathMaxWidth = band.width - metrics.contentSidePadding * 2;
    const char* pathStr = basepath.c_str();
    const char* pathDisplay = pathStr;
    char leftTruncBuf[256];
    if (renderer.getTextWidth(SMALL_FONT_ID, pathStr) > pathMaxWidth) {
      const char ellipsis[] = "\xe2\x80\xa6";  // UTF-8 ellipsis (…)
      const int ellipsisWidth = renderer.getTextWidth(SMALL_FONT_ID, ellipsis);
      const int available = pathMaxWidth - ellipsisWidth;
      // Walk forward from the start until the suffix fits, skipping UTF-8 continuation bytes
      const char* p = pathStr;
      while (*p) {
        if (renderer.getTextWidth(SMALL_FONT_ID, p) <= available) break;
        ++p;
        while (*p && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) ++p;
      }
      snprintf(leftTruncBuf, sizeof(leftTruncBuf), "%s%s", ellipsis, p);
      pathDisplay = leftTruncBuf;
    }
    renderer.drawText(SMALL_FONT_ID, band.x + metrics.contentSidePadding, pathY, pathDisplay);
  }

  if (files.empty()) {
    screen.centeredText(mode == Mode::PickFirmware ? tr(STR_NO_BIN_FILES) : tr(STR_NO_FILES_FOUND),
                        screen.theme().bodyText);
    return;
  }

  fui::ListProps props = makeListProps();
  props.rowProvider = &FileBrowserActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(files.size());
  props.action = ACTION_ROW;
  // Tap opens/navigates; long-press shows entry actions (physical buttons stay in loop()).
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.valueInset = 8;  // air between the extension and the row edge
  // Names use up to two small-font lines; shared list layout sizes each row.
  fui::TextStyle label = screen.theme().smallText;
  label.maxLines = 2;
  props.labelText = label;

  // The trailing value here is just the short extension: skip the balanced
  // 60%-band wrap cap and let both name lines run the full width before it.
  props.balanceWrappedLabelWithValue = false;
  syncListViewport(screen, props);
  // Prewarm the window at the final viewport (syncListViewport just applied
  // follow/clamping to nav.top) before the list resolves rows through the
  // provider.
  prewarmRowGlyphs(nav.top);
#if FREEINK_CAP_TOUCH
  if (mode == Mode::Books) configureSwipeDelete(screen, props);
#endif
  screen.list(props);
}

void FileBrowserActivity::drawChrome() {
  const auto pageWidth = renderer.getScreenWidth();
  const auto& metrics = UITheme::getInstance().getMetrics();

  std::string folderName =
      (mode == Mode::PickFirmware)
          ? std::string(tr(STR_SELECT_FIRMWARE_FILE))
          : ((basepath == "/") ? std::string(tr(STR_SD_CARD)) : basepath.substr(basepath.rfind('/') + 1));
  // Header via GUI.drawHeader (already FreeInkUI-themed) for the battery
  // indicator; the rest of the screen renders through the app.
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, folderName.c_str());
}

void FileBrowserActivity::drawFooter() {
  const char* backLabel = (basepath == "/") ? (mode == Mode::PickFirmware ? tr(STR_BACK) : tr(STR_HOME)) : tr(STR_BACK);
  // In PickFirmware mode, Confirm on a .bin returns the path to the caller (not "open"); show
  // STR_SELECT instead. Directories in the same picker still descend, so keep STR_OPEN there.
  const bool selectingFirmwareFile = mode == Mode::PickFirmware && !files.empty() && nav.selected >= 0 &&
                                     nav.selected < listCount() && files[nav.selected].back() != '/';
  const char* confirmLabel = files.empty() ? "" : (selectingFirmwareFile ? tr(STR_SELECT) : tr(STR_OPEN));
  const auto labels = mappedInput.mapLabels(backLabel, confirmLabel, files.empty() ? "" : tr(STR_DIR_UP),
                                            files.empty() ? "" : tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

size_t FileBrowserActivity::findEntry(const std::string& name) const {
  const auto entry = std::find(files.begin(), files.end(), name);
  return entry != files.end() ? static_cast<size_t>(entry - files.begin()) : 0;
}

#if FREEINK_DEVICE_METALIO_EINK4
namespace {
constexpr int kFbMarginX = 16;
constexpr int kFbHeaderY = 14;
constexpr int kFbHeaderH = 52;
constexpr int kFbHeaderRadius = 8;
constexpr int kFbDotSpacing = 12;
constexpr int kFbCrumbY = 78;
constexpr int kFbCrumbH = 28;
constexpr int kFbListY = 122;
constexpr int kFbRowH = 86;
constexpr int kFbRowGap = 12;
constexpr int kFbRowsPerPage = 6;
constexpr int kFbCardRadius = 8;
constexpr int kFbFooterY = 740;
constexpr int kFbFooterH = 44;  // 740 + 44 = 784 -> 16px bottom margin

void fbDrawDotGrid(const GfxRenderer& renderer, int pageW, int pageH) {
  for (int y = 6; y < pageH; y += kFbDotSpacing) {
    for (int x = 6; x < pageW; x += kFbDotSpacing) {
      renderer.drawPixel(x, y, true);
    }
  }
}

void fbDrawStickerCard(const GfxRenderer& renderer, int x, int y, int w, int h, int radius, bool selected = false) {
  if (selected) {
    renderer.fillRoundedRect(x, y, w, h, radius, Color::Black);
    return;
  }
  renderer.fillRoundedRect(x + 3, y + 3, w, h, radius, Color::Black);
  renderer.fillRoundedRect(x, y, w, h, radius, Color::White);
  renderer.drawRoundedRect(x, y, w, h, 2, radius, true);
}

void fbDrawNavPill(const GfxRenderer& renderer, int x, int y, int w, int h, const char* label, bool enabled) {
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  if (enabled) {
    renderer.fillRoundedRect(x + 2, y + 2, w, h, 8, Color::Black);
    renderer.fillRoundedRect(x, y, w, h, 8, Color::White);
    renderer.drawRoundedRect(x, y, w, h, 2, 8, true);
  } else {
    renderer.fillRoundedRect(x, y, w, h, 8, Color::White);
    renderer.drawRoundedRect(x, y, w, h, 1, 8, true);
  }
  const int tw = renderer.getTextWidth(SMALL_FONT_ID, label, enabled ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
  renderer.drawText(SMALL_FONT_ID, x + (w - tw) / 2, y + (h - smallH) / 2, label, true,
                    enabled ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
}

const char* fbBadgeLabel(const std::string& entry) {
  if (entry.empty()) return "FILE";
  if (entry.back() == '/') return "DIR";
  if (FsHelpers::checkFileExtension(entry, ".epub")) return "EPUB";
  if (FsHelpers::checkFileExtension(entry, ".xtc") || FsHelpers::checkFileExtension(entry, ".xtch")) return "XTC";
  if (FsHelpers::checkFileExtension(entry, ".txt")) return "TXT";
  if (FsHelpers::checkFileExtension(entry, ".md")) return "MD";
  if (FsHelpers::checkFileExtension(entry, ".bin")) return "BIN";
  if (FsHelpers::hasImageExtension(entry)) return "IMG";
  return "FILE";
}
}  // namespace

void FileBrowserActivity::navigateUpDir() {
  if (basepath != "/") {
    const std::string oldPath = basepath;
    {
      RenderLock lock(*this);
      basepath.replace(basepath.find_last_of('/'), std::string::npos, "");
      if (basepath.empty()) basepath = "/";
      loadFiles();
      const auto pos = oldPath.find_last_of('/');
      const std::string dirName = oldPath.substr(pos + 1) + "/";
      nav.selected = static_cast<int>(findEntry(dirName));
      nav.top = 0;
      nav.follow(listCount());
    }
    requestUpdate();
  } else if (mode == Mode::PickFirmware) {
    ActivityResult res;
    res.isCancelled = true;
    setResult(std::move(res));
    finish();
  } else {
    onGoHome();
  }
}

bool FileBrowserActivity::handleBeenderTouch() {
  int tx = 0, ty = 0;
  if (!mappedInput.wasScreenTapped(tx, ty)) return false;

  // Header "< Back" pill.
  if (ty <= 74 && tx <= 148) {
    haptic_feedback::touchAction();
    navigateUpDir();
    return true;
  }

  // Breadcrumb "UP" pill when inside a subdirectory.
  if (basepath != "/" && ty >= 74 && ty <= 112 && tx >= 380) {
    haptic_feedback::touchAction();
    navigateUpDir();
    return true;
  }

  // Bottom pagination bar.
  if (ty >= 732 && files.size() > kFbRowsPerPage) {
    const int totalEntries = static_cast<int>(files.size());
    const int safeSel = std::clamp(nav.selected.load(), 0, totalEntries - 1);
    const int page = safeSel / kFbRowsPerPage;
    if (tx <= 160 && page > 0) {
      haptic_feedback::touchAction();
      nav.selected = (page - 1) * kFbRowsPerPage;
      requestUpdate();
      return true;
    }
    if (tx >= 320 && (page + 1) * kFbRowsPerPage < totalEntries) {
      haptic_feedback::touchAction();
      nav.selected = (page + 1) * kFbRowsPerPage;
      requestUpdate();
      return true;
    }
    return true;
  }

  // Sticker row card tap.
  if (ty >= kFbListY && !files.empty()) {
    const int relY = ty - kFbListY;
    const int pitch = kFbRowH + kFbRowGap;
    const int row = relY / pitch;
    const int inRowY = relY % pitch;
    if (row >= 0 && row < kFbRowsPerPage && inRowY <= kFbRowH) {
      const int totalEntries = static_cast<int>(files.size());
      const int safeSel = std::clamp(nav.selected.load(), 0, totalEntries - 1);
      const int startIdx = (safeSel / kFbRowsPerPage) * kFbRowsPerPage;
      const int idx = startIdx + row;
      if (idx < totalEntries) {
        nav.selected = idx;
        haptic_feedback::touchAction();
        activateSelected();
        return true;
      }
    }
  }
  return false;
}

void FileBrowserActivity::renderBeenderFileBrowser() {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kFbMarginX;

  renderer.clearScreen();
  fbDrawDotGrid(renderer, pageWidth, pageHeight);

  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  // --- 1. Solid BLACK Top Header (< Back left, centered bold files, count/SD right) ---
  renderer.fillRoundedRect(kFbMarginX, kFbHeaderY, contentW, kFbHeaderH, kFbHeaderRadius, Color::Black);
  const int hdrStatusY = kFbHeaderY + (kFbHeaderH - ui10H) / 2;

  renderer.drawText(UI_10_FONT_ID, kFbMarginX + 16, hdrStatusY, "< Back", false, EpdFontFamily::BOLD);

  const char* hdrTitle = (mode == Mode::PickFirmware) ? "firmware" : "files";
  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, hdrTitle, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kFbHeaderY + (kFbHeaderH - ui12H) / 2, hdrTitle, false,
                    EpdFontFamily::BOLD);

  char rightBuf[12];
  if (files.empty() && basepath == "/") {
    snprintf(rightBuf, sizeof(rightBuf), "SD");
  } else {
    snprintf(rightBuf, sizeof(rightBuf), "%u", static_cast<unsigned>(files.size()));
  }
  const int rightW = renderer.getTextWidth(UI_10_FONT_ID, rightBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kFbMarginX + contentW - 16 - rightW, hdrStatusY, rightBuf, false,
                    EpdFontFamily::BOLD);

  // --- 2. Compact Path Breadcrumb Sticker Pill (+ optional UP pill) ---
  const bool showUp = (basepath != "/");
  int upPillW = 0;
  if (showUp) {
    const int upW = renderer.getTextWidth(SMALL_FONT_ID, "UP", EpdFontFamily::BOLD);
    upPillW = upW + 24;
    const int upX = kFbMarginX + contentW - upPillW;
    renderer.fillRoundedRect(upX, kFbCrumbY, upPillW, kFbCrumbH, 5, Color::White);
    renderer.drawRoundedRect(upX, kFbCrumbY, upPillW, kFbCrumbH, 2, 5, true);
    renderer.drawText(SMALL_FONT_ID, upX + 12, kFbCrumbY + (kFbCrumbH - smallH) / 2, "UP", true, EpdFontFamily::BOLD);
  }

  const int maxCrumbTextW = contentW - (showUp ? upPillW + 12 : 0) - 20;
  const char* pathStr = basepath.c_str();
  const char* pathDisplay = pathStr;
  char leftTruncBuf[256];
  if (renderer.getTextWidth(SMALL_FONT_ID, pathStr, EpdFontFamily::BOLD) > maxCrumbTextW) {
    const char ellipsis[] = "\xe2\x80\xa6";
    const int ellipsisW = renderer.getTextWidth(SMALL_FONT_ID, ellipsis, EpdFontFamily::BOLD);
    const int avail = std::max(24, maxCrumbTextW - ellipsisW);
    const char* p = pathStr;
    while (*p) {
      if (renderer.getTextWidth(SMALL_FONT_ID, p, EpdFontFamily::BOLD) <= avail) break;
      ++p;
      while (*p && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) ++p;
    }
    snprintf(leftTruncBuf, sizeof(leftTruncBuf), "%s%s", ellipsis, p);
    pathDisplay = leftTruncBuf;
  }
  const int crumbTextW = renderer.getTextWidth(SMALL_FONT_ID, pathDisplay, EpdFontFamily::BOLD);
  const int crumbPillW = std::min(contentW - (showUp ? upPillW + 12 : 0), crumbTextW + 20);
  renderer.fillRoundedRect(kFbMarginX, kFbCrumbY, crumbPillW, kFbCrumbH, 5, Color::Black);
  renderer.drawText(SMALL_FONT_ID, kFbMarginX + 10, kFbCrumbY + (kFbCrumbH - smallH) / 2, pathDisplay, false,
                    EpdFontFamily::BOLD);

  // --- 3. Empty State ---
  if (files.empty()) {
    constexpr int emptyH = 190;
    fbDrawStickerCard(renderer, kFbMarginX, kFbListY + 20, contentW, emptyH, 10, false);

    const char* badge = "EMPTY FOLDER";
    const int bw = renderer.getTextWidth(SMALL_FONT_ID, badge, EpdFontFamily::BOLD);
    const int bx = kFbMarginX + (contentW - (bw + 20)) / 2;
    renderer.fillRoundedRect(bx, kFbListY + 62, bw + 20, 26, 5, Color::Black);
    renderer.drawText(SMALL_FONT_ID, bx + 10, kFbListY + 62 + (26 - smallH) / 2, badge, false, EpdFontFamily::BOLD);

    const char* msg = (mode == Mode::PickFirmware) ? tr(STR_NO_BIN_FILES) : tr(STR_NO_FILES_FOUND);
    const int mw = renderer.getTextWidth(UI_10_FONT_ID, msg, EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, kFbMarginX + (contentW - mw) / 2, kFbListY + 114, msg, true, EpdFontFamily::BOLD);

    const char* foot = "0 ITEMS";
    const int fw = renderer.getTextWidth(SMALL_FONT_ID, foot, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, (pageWidth - fw) / 2, kFbFooterY + (kFbFooterH - smallH) / 2, foot, true,
                      EpdFontFamily::BOLD);

    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }

  // --- 4. File & Folder Sticker Row Cards (6 per page) ---
  const int totalEntries = static_cast<int>(files.size());
  const int safeSel = std::clamp(nav.selected.load(), 0, totalEntries - 1);
  const int startIdx = (safeSel / kFbRowsPerPage) * kFbRowsPerPage;
  const int endIdx = std::min(totalEntries, startIdx + kFbRowsPerPage);

  prewarmRowGlyphs(startIdx);

  for (int idx = startIdx; idx < endIdx; ++idx) {
    const int row = idx - startIdx;
    const int y = kFbListY + row * (kFbRowH + kFbRowGap);
    const bool selected = (idx == safeSel);
    const bool fg = !selected;
    const std::string& entry = files[idx];
    const bool isDir = (!entry.empty() && entry.back() == '/');

    fbDrawStickerCard(renderer, kFbMarginX, y, contentW, kFbRowH, kFbCardRadius, selected);

    // Left type badge (generous 56x36 pill so "EPUB"/"DIR" always has clean padding).
    constexpr int badgeW = 58;
    constexpr int badgeH = 34;
    const int badgeX = kFbMarginX + 12;
    const int badgeY = y + (kFbRowH - badgeH) / 2;
    const char* typeLbl = fbBadgeLabel(entry);
    const int tlw = renderer.getTextWidth(SMALL_FONT_ID, typeLbl, EpdFontFamily::BOLD);
    if (isDir) {
      renderer.fillRoundedRect(badgeX, badgeY, badgeW, badgeH, 6, fg ? Color::Black : Color::White);
      renderer.drawText(SMALL_FONT_ID, badgeX + (badgeW - tlw) / 2, badgeY + (badgeH - smallH) / 2, typeLbl, !fg,
                        EpdFontFamily::BOLD);
    } else {
      renderer.drawRoundedRect(badgeX, badgeY, badgeW, badgeH, 2, 6, fg);
      renderer.drawText(SMALL_FONT_ID, badgeX + (badgeW - tlw) / 2, badgeY + (badgeH - smallH) / 2, typeLbl, fg,
                        EpdFontFamily::BOLD);
    }

    // Right action pill.
    const char* actionLbl = isDir ? "OPEN" : (mode == Mode::PickFirmware ? "PICK" : "READ");
    const int alw = renderer.getTextWidth(SMALL_FONT_ID, actionLbl, EpdFontFamily::BOLD);
    const int actPillW = std::max(58, alw + 18);
    constexpr int actPillH = 26;
    const int actPillX = kFbMarginX + contentW - 12 - actPillW;
    const int actPillY = y + (kFbRowH - actPillH) / 2;
    renderer.fillRoundedRect(actPillX, actPillY, actPillW, actPillH, 5, fg ? Color::Black : Color::White);
    renderer.drawText(SMALL_FONT_ID, actPillX + (actPillW - alw) / 2, actPillY + (actPillH - smallH) / 2, actionLbl,
                      !fg, EpdFontFamily::BOLD);

    // Middle display name (NFC composed, safely truncated).
    const size_t dot = isDir ? entry.size() - 1 : entry.rfind('.');
    const int rawLen = static_cast<int>(dot == std::string::npos ? entry.size() : dot);
    snprintf(rowNameBuf, sizeof(rowNameBuf), "%.*s", rawLen, entry.c_str());
    utf8ComposeNfcInPlace(rowNameBuf);
    const char* displayName = rowNameBuf[strspn(rowNameBuf, " ")] == '\0' ? entry.c_str() : rowNameBuf;

    const int textX = badgeX + badgeW + 12;
    const int maxTextW = std::max(80, actPillX - textX - 10);
    const std::string titleStr = renderer.truncatedText(UI_10_FONT_ID, displayName, maxTextW);
    renderer.drawText(UI_10_FONT_ID, textX, y + (kFbRowH - ui10H) / 2, titleStr.c_str(), fg, EpdFontFamily::BOLD);
  }

  // --- 5. Bottom Pagination Footer ---
  const int totalPages = (totalEntries + kFbRowsPerPage - 1) / kFbRowsPerPage;
  const int curPage = (safeSel / kFbRowsPerPage) + 1;

  if (totalPages > 1) {
    constexpr int btnW = 112;
    fbDrawNavPill(renderer, kFbMarginX, kFbFooterY, btnW, kFbFooterH, "< Prev", curPage > 1);
    fbDrawNavPill(renderer, kFbMarginX + contentW - btnW, kFbFooterY, btnW, kFbFooterH, "Next >", curPage < totalPages);
  }

  char pageBuf[28];
  if (totalPages > 1) {
    snprintf(pageBuf, sizeof(pageBuf), "%d / %d (%d)", curPage, totalPages, totalEntries);
  } else {
    snprintf(pageBuf, sizeof(pageBuf), "%d %s", totalEntries, totalEntries == 1 ? "ITEM" : "ITEMS");
  }
  const int pgW = renderer.getTextWidth(SMALL_FONT_ID, pageBuf, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, (pageWidth - pgW) / 2, kFbFooterY + (kFbFooterH - smallH) / 2, pageBuf, true,
                    EpdFontFamily::BOLD);

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
#endif
