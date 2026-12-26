#include "ReadingStatsActivity.h"

#include <ArduinoJson.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "fontIds.h"

namespace {

constexpr char kLogPath[] = "/.crosspoint/reading_sessions.jsonl";
constexpr size_t kReadChunkSize = 512;
constexpr size_t kMaxLineSize = 512;
constexpr int64_t kMinValidStart = 946684800;  // 2000-01-01 00:00:00 UTC
constexpr uint32_t kMaxValidSecs = 7 * 86400;
constexpr int kStreakWindowWords = 16;  // 16 * 64 = 1024 days (~2.8 years) in 128 bytes
constexpr int kStreakWindowDays = kStreakWindowWords * 64;
constexpr int kMaxTrackedBooks = 8;

// Exact Gregorian civil date -> days since 1970-01-01 (Howard Hinnant algorithm).
int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

void setBit(uint64_t (&bits)[kStreakWindowWords], int idx) {
  if (idx < 0 || idx >= kStreakWindowDays) return;
  bits[idx >> 6] |= (uint64_t{1} << (idx & 63));
}

bool getBit(const uint64_t (&bits)[kStreakWindowWords], int idx) {
  if (idx < 0 || idx >= kStreakWindowDays) return false;
  return (bits[idx >> 6] & (uint64_t{1} << (idx & 63))) != 0;
}

int secsToMinutes(uint32_t secs) {
  if (secs == 0) return 0;
  const uint32_t mins = secs / 60;
  return static_cast<int>(mins == 0 ? 1 : mins);
}

void formatDuration(char* buf, size_t bufSize, uint32_t secs) {
  const int mins = secsToMinutes(secs);
  if (mins >= 60) {
    const int h = mins / 60;
    const int m = mins % 60;
    if (m == 0) {
      snprintf(buf, bufSize, "%dh", h);
    } else {
      snprintf(buf, bufSize, "%dh %dm", h, m);
    }
  } else {
    snprintf(buf, bufSize, "%dm", mins);
  }
}

void copyUtf8Safe(char* dst, size_t dstSize, const char* src) {
  if (dstSize == 0) return;
  if (!src || src[0] == '\0') {
    dst[0] = '\0';
    return;
  }
  const int maxBytes = static_cast<int>(std::min<size_t>(strlen(src), dstSize - 1));
  const int safeLen = utf8SafeTruncateBuffer(src, maxBytes);
  memcpy(dst, src, static_cast<size_t>(safeLen));
  dst[safeLen] = '\0';
}

struct ParseContext {
  bool hasToday = false;
  int64_t todayEpochDay = 0;
  int64_t weekStartEpochDay = 0;
  int targetYear = 0;
  int targetMonth = 0;  // 1..12
  bool collectRecent = false;
  uint32_t todaySecs = 0;
  uint64_t recentBits[kStreakWindowWords] = {};
  ReadingStats::RecentBookStat tracked[kMaxTrackedBooks] = {};
  int trackedCount = 0;
  ReadingStats::Summary* out = nullptr;
};

void processLine(const char* line, size_t len, ParseContext& ctx) {
  if (len == 0) return;
  JsonDocument doc;
  if (deserializeJson(doc, line, len) != DeserializationError::Ok) return;

  const int64_t start = doc["start"] | static_cast<int64_t>(0);
  const uint32_t secs = doc["secs"] | static_cast<uint32_t>(0);
  if (start < kMinValidStart || secs == 0 || secs > kMaxValidSecs) return;

  const int tzMin = std::clamp(doc["tz"] | 0, -720, 840);
  const time_t localTs = static_cast<time_t>(start + static_cast<int64_t>(tzMin) * 60);
  struct tm lt {};
  gmtime_r(&localTs, &lt);
  const int sYear = lt.tm_year + 1900;
  const int sMonth = lt.tm_mon + 1;
  const int sDay = lt.tm_mday;
  const int64_t sEpochDay = daysFromCivil(sYear, static_cast<unsigned>(sMonth), static_cast<unsigned>(sDay));

  ctx.out->hasData = true;
  ctx.out->totalSessions++;

  if (ctx.targetYear > 0 && sYear == ctx.targetYear && sMonth == ctx.targetMonth && sDay >= 1 && sDay <= 31) {
    ctx.out->readDayMask |= (uint32_t{1} << (sDay - 1));
  }

  if (ctx.hasToday) {
    const int64_t diff = ctx.todayEpochDay - sEpochDay;
    if (diff == 0) {
      ctx.todaySecs += secs;
    }
    if (diff >= 0 && diff < kStreakWindowDays) {
      setBit(ctx.recentBits, static_cast<int>(diff));
    }
    const int64_t weekOffset = sEpochDay - ctx.weekStartEpochDay;
    if (weekOffset >= 0 && weekOffset < 7) {
      ctx.out->weekSecs[weekOffset] += secs;
    }
  }

  if (ctx.collectRecent) {
    const char* docId = doc["doc"] | "";
    const char* title = doc["title"] | "";
    int matchIdx = -1;
    if (docId[0] != '\0') {
      for (int i = 0; i < ctx.trackedCount; ++i) {
        if (strcmp(ctx.tracked[i].doc, docId) == 0) {
          matchIdx = i;
          break;
        }
      }
    }
    if (matchIdx >= 0) {
      ctx.tracked[matchIdx].totalSecs += secs;
      if (start >= ctx.tracked[matchIdx].lastStart) {
        ctx.tracked[matchIdx].lastStart = start;
        ctx.tracked[matchIdx].lastMonth = static_cast<uint8_t>(sMonth);
        ctx.tracked[matchIdx].lastDay = static_cast<uint8_t>(sDay);
        if (title[0] != '\0') {
          copyUtf8Safe(ctx.tracked[matchIdx].title, sizeof(ctx.tracked[matchIdx].title), title);
        }
      }
    } else {
      int targetIdx = -1;
      if (ctx.trackedCount < kMaxTrackedBooks) {
        targetIdx = ctx.trackedCount++;
      } else {
        int oldestIdx = 0;
        for (int i = 1; i < kMaxTrackedBooks; ++i) {
          if (ctx.tracked[i].lastStart < ctx.tracked[oldestIdx].lastStart) {
            oldestIdx = i;
          }
        }
        if (start > ctx.tracked[oldestIdx].lastStart) {
          targetIdx = oldestIdx;
        }
      }
      if (targetIdx >= 0) {
        ReadingStats::RecentBookStat& slot = ctx.tracked[targetIdx];
        memset(&slot, 0, sizeof(slot));
        strncpy(slot.doc, docId, sizeof(slot.doc) - 1);
        copyUtf8Safe(slot.title, sizeof(slot.title), title[0] != '\0' ? title : "Untitled Book");
        slot.totalSecs = secs;
        slot.lastStart = start;
        slot.lastMonth = static_cast<uint8_t>(sMonth);
        slot.lastDay = static_cast<uint8_t>(sDay);
      }
    }
  }
}

bool streamLog(int targetYear, int targetMonth, bool collectRecent, ReadingStats::Summary& out) {
  out = ReadingStats::Summary{};
  if (!Storage.exists(kLogPath)) return false;

  HalFile file = Storage.open(kLogPath);
  if (!file) return false;

  const auto readBuf = makeUniqueNoThrow<char[]>(kReadChunkSize);
  const auto lineBuf = makeUniqueNoThrow<char[]>(kMaxLineSize);
  if (!readBuf || !lineBuf) {
    file.close();
    return false;
  }

  ParseContext ctx;
  ctx.targetYear = targetYear;
  ctx.targetMonth = targetMonth;
  ctx.collectRecent = collectRecent;
  ctx.out = &out;

  struct tm now {};
  if (halClock.isAvailable() && halClock.localTime(now)) {
    const int nYear = now.tm_year + 1900;
    const int nMonth = now.tm_mon + 1;
    const int nDay = now.tm_mday;
    ctx.hasToday = true;
    ctx.todayEpochDay = daysFromCivil(nYear, static_cast<unsigned>(nMonth), static_cast<unsigned>(nDay));
    // Convert tm_wday (0=Sun..6=Sat) to Mon(0)..Sun(6)
    const int todayMonIdx = (now.tm_wday + 6) % 7;
    out.todayWeekIdx = todayMonIdx;
    ctx.weekStartEpochDay = ctx.todayEpochDay - todayMonIdx;
  }

  size_t lineLen = 0;
  bool overlong = false;
  while (true) {
    const int got = file.read(readBuf.get(), kReadChunkSize);
    if (got <= 0) break;
    for (int i = 0; i < got; ++i) {
      const char ch = readBuf[i];
      if (ch == '\n') {
        if (!overlong && lineLen > 0) {
          lineBuf[lineLen] = '\0';
          processLine(lineBuf.get(), lineLen, ctx);
        }
        lineLen = 0;
        overlong = false;
      } else if (ch == '\r') {
        continue;
      } else if (!overlong) {
        if (lineLen < kMaxLineSize - 1) {
          lineBuf[lineLen++] = ch;
        } else {
          overlong = true;
        }
      }
    }
  }
  if (!overlong && lineLen > 0) {
    lineBuf[lineLen] = '\0';
    processLine(lineBuf.get(), lineLen, ctx);
  }
  file.close();

  if (ctx.hasToday) {
    out.todayMinutes = secsToMinutes(ctx.todaySecs);
    // Streak counts consecutive reading days ending today, or yesterday if today is still empty.
    int startOffset = getBit(ctx.recentBits, 0) ? 0 : (getBit(ctx.recentBits, 1) ? 1 : -1);
    if (startOffset >= 0) {
      int streak = 0;
      for (int d = startOffset; d < kStreakWindowDays && getBit(ctx.recentBits, d); ++d) {
        ++streak;
      }
      out.streakDays = streak;
    }
  }

  if (collectRecent && ctx.trackedCount > 0) {
    std::sort(ctx.tracked, ctx.tracked + ctx.trackedCount,
              [](const ReadingStats::RecentBookStat& a, const ReadingStats::RecentBookStat& b) {
                return a.lastStart > b.lastStart;
              });
    const int count = std::min(ctx.trackedCount, ReadingStats::kMaxRecentBooks);
    out.recentCount = count;
    for (int i = 0; i < count; ++i) {
      out.recent[i] = ctx.tracked[i];
    }
  }

  return out.hasData;
}

// --- beender v3.2 Sticker Sheet Layout (Portrait 480x800, pure #000/#FFF, NO frontlight) ---
constexpr int kMarginX = 16;
constexpr int kHeaderY = 14;
constexpr int kHeaderH = 52;
constexpr int kHeaderRadius = 8;
constexpr int kDotSpacing = 12;

constexpr int kMetricsY = 80;
constexpr int kMetricsH = 104;
constexpr int kMetricW = 140;  // 3 * 140 + 2 * 14 = 448 exact
constexpr int kMetricGap = 14;
constexpr int kCardRadius = 10;

constexpr int kPaceY = 200;
constexpr int kPaceH = 280;

constexpr int kRecentY = 496;
constexpr int kRecentH = 290;  // 496 + 290 = 786 -> 14px bottom margin (matches 14px top)

constexpr const char* kWeekHdr[7] = {"M", "T", "W", "T", "F", "S", "S"};
constexpr const char* kMonthAbbr[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

void drawDotGridBackground(const GfxRenderer& renderer, int pageW, int pageH) {
  for (int y = 6; y < pageH; y += kDotSpacing) {
    for (int x = 6; x < pageW; x += kDotSpacing) {
      renderer.drawPixel(x, y, true);
    }
  }
}

void drawStickerCard(const GfxRenderer& renderer, int x, int y, int w, int h, int radius) {
  renderer.fillRoundedRect(x + 3, y + 3, w, h, radius, Color::Black);
  renderer.fillRoundedRect(x, y, w, h, radius, Color::White);
  renderer.drawRoundedRect(x, y, w, h, 2, radius, true);
}

void drawMetricCard(const GfxRenderer& renderer, int x, int y, int w, int h, const char* label, const char* value) {
  drawStickerCard(renderer, x, y, w, h, kCardRadius);
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int valH = renderer.getLineHeight(UI_12_FONT_ID);
  const int gap = 8;
  const int blockH = smallH + gap + valH;
  const int topY = y + (h - blockH) / 2;

  const int lw = renderer.getTextWidth(SMALL_FONT_ID, label, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, x + (w - lw) / 2, topY, label, true, EpdFontFamily::BOLD);

  const int vw = renderer.getTextWidth(UI_12_FONT_ID, value, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, x + (w - vw) / 2, topY + smallH + gap, value, true, EpdFontFamily::BOLD);
}

}  // namespace

namespace ReadingStats {

bool loadMonthSummary(int year, int month, uint32_t& readDayMask, int& streakDays, int& todayMinutes) {
  readDayMask = 0;
  streakDays = 0;
  todayMinutes = 0;
  Summary s;
  const bool ok = streamLog(year, month, false, s);
  readDayMask = s.readDayMask;
  streakDays = s.streakDays;
  todayMinutes = s.todayMinutes;
  return ok;
}

bool loadSummary(int targetYear, int targetMonth, Summary& out) { return streamLog(targetYear, targetMonth, true, out); }

}  // namespace ReadingStats

void ReadingStatsActivity::goBack() {
  if (onBackCallback) {
    onBackCallback();
  } else {
    onGoHome();
  }
}

void ReadingStatsActivity::onEnter() {
  Activity::onEnter();
  int targetYear = 0;
  int targetMonth = 0;
  struct tm now {};
  if (halClock.isAvailable() && halClock.localTime(now)) {
    targetYear = now.tm_year + 1900;
    targetMonth = now.tm_mon + 1;
  }
  ReadingStats::loadSummary(targetYear, targetMonth, stats);
  firstRenderDone = false;
  requestUpdate();
}

void ReadingStatsActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    goBack();
    return;
  }

  // Tappable "< Back" pill on left side of top header (generous 0..148 x 0..76 target).
  int backCol = -1;
  const auto backTouch = mappedInput.colTouch(backCol, 0, 148, 1, 0, kHeaderY + kHeaderH + 10, 148);
  if (backTouch != MappedInputManager::RowTouch::None) {
    if (backTouch != MappedInputManager::RowTouch::Down) {
      haptic_feedback::touchAction();
      goBack();
    }
    return;
  }
}

void ReadingStatsActivity::render(RenderLock&&) {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentW = pageWidth - 2 * kMarginX;

  renderer.clearScreen();

  // --- 0. Sparse 1-bit 12x12 Dot-Grid Wallpaper ---
  drawDotGridBackground(renderer, pageWidth, pageHeight);

  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int ui10H = renderer.getLineHeight(UI_10_FONT_ID);
  const int ui12H = renderer.getLineHeight(UI_12_FONT_ID);

  // --- 1. Solid BLACK Top Header (< Back left, centered bold stats, XX% right, NO frontlight) ---
  renderer.fillRoundedRect(kMarginX, kHeaderY, contentW, kHeaderH, kHeaderRadius, Color::Black);
  const int hdrStatusY = kHeaderY + (kHeaderH - ui10H) / 2;

  renderer.drawText(UI_10_FONT_ID, kMarginX + 16, hdrStatusY, "< Back", false, EpdFontFamily::BOLD);

  const int titleW = renderer.getTextWidth(UI_12_FONT_ID, "stats", EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (pageWidth - titleW) / 2, kHeaderY + (kHeaderH - ui12H) / 2, "stats", false,
                    EpdFontFamily::BOLD);

  const uint16_t battPct = powerManager.getBatteryPercentage();
  char battBuf[8];
  snprintf(battBuf, sizeof(battBuf), "%u%%", static_cast<unsigned>(std::min<uint16_t>(battPct, 100)));
  const int battW = renderer.getTextWidth(UI_10_FONT_ID, battBuf, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, kMarginX + contentW - 16 - battW, hdrStatusY, battBuf, false, EpdFontFamily::BOLD);

  // --- 2. 3 Crisp Sticker Metric Cards (Today · Streak · Sessions) ---
  char todayBuf[16];
  formatDuration(todayBuf, sizeof(todayBuf), static_cast<uint32_t>(std::max(0, stats.todayMinutes)) * 60);

  char streakBuf[16];
  snprintf(streakBuf, sizeof(streakBuf), "%dd", std::max(0, stats.streakDays));

  char sessBuf[16];
  snprintf(sessBuf, sizeof(sessBuf), "%d", std::max(0, stats.totalSessions));

  drawMetricCard(renderer, kMarginX, kMetricsY, kMetricW, kMetricsH, "TODAY", todayBuf);
  drawMetricCard(renderer, kMarginX + (kMetricW + kMetricGap), kMetricsY, kMetricW, kMetricsH, "STREAK", streakBuf);
  drawMetricCard(renderer, kMarginX + 2 * (kMetricW + kMetricGap), kMetricsY, kMetricW, kMetricsH, "SESSIONS", sessBuf);

  // --- Empty State (honest zero state, never fabricated data) ---
  if (!stats.hasData || stats.totalSessions == 0) {
    constexpr int emptyH = 220;
    drawStickerCard(renderer, kMarginX, kPaceY, contentW, emptyH, kCardRadius);

    const char* badge = "NO DATA YET";
    const int badgeTextW = renderer.getTextWidth(SMALL_FONT_ID, badge, EpdFontFamily::BOLD);
    const int badgePillW = badgeTextW + 20;
    const int badgePillH = 26;
    const int badgeX = kMarginX + (contentW - badgePillW) / 2;
    const int badgeY = kPaceY + 46;
    renderer.fillRoundedRect(badgeX, badgeY, badgePillW, badgePillH, 5, Color::Black);
    renderer.drawText(SMALL_FONT_ID, badgeX + 10, badgeY + (badgePillH - smallH) / 2, badge, false,
                      EpdFontFamily::BOLD);

    const char* line1 = "No reading sessions yet.";
    const char* line2 = "Open a book to start tracking.";
    const int l1W = renderer.getTextWidth(UI_10_FONT_ID, line1, EpdFontFamily::BOLD);
    const int l2W = renderer.getTextWidth(SMALL_FONT_ID, line2, EpdFontFamily::REGULAR);
    renderer.drawText(UI_10_FONT_ID, kMarginX + (contentW - l1W) / 2, badgeY + badgePillH + 28, line1, true,
                      EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, kMarginX + (contentW - l2W) / 2, badgeY + badgePillH + 28 + ui10H + 10, line2,
                      true, EpdFontFamily::REGULAR);

    renderer.displayBuffer(!firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
    firstRenderDone = true;
    return;
  }

  // --- 3. 7-Day Reading Pace Bar Chart Sticker Card ---
  drawStickerCard(renderer, kMarginX, kPaceY, contentW, kPaceH, kCardRadius);
  const int cardInnerX = kMarginX + 16;
  const int cardInnerW = contentW - 32;

  // Card header pills
  constexpr int pillH = 26;
  const int paceHdrY = kPaceY + 14;
  const char* paceTitle = "7-DAY PACE";
  const int paceTitleW = renderer.getTextWidth(SMALL_FONT_ID, paceTitle, EpdFontFamily::BOLD);
  renderer.fillRoundedRect(cardInnerX, paceHdrY, paceTitleW + 20, pillH, 5, Color::Black);
  renderer.drawText(SMALL_FONT_ID, cardInnerX + 10, paceHdrY + (pillH - smallH) / 2, paceTitle, false,
                    EpdFontFamily::BOLD);

  uint32_t weekTotalSecs = 0;
  uint32_t maxDaySecs = 0;
  for (int i = 0; i < 7; ++i) {
    weekTotalSecs += stats.weekSecs[i];
    if (stats.weekSecs[i] > maxDaySecs) maxDaySecs = stats.weekSecs[i];
  }
  char weekTotBuf[24];
  char weekDurBuf[12];
  formatDuration(weekDurBuf, sizeof(weekDurBuf), weekTotalSecs);
  snprintf(weekTotBuf, sizeof(weekTotBuf), "%s TOTAL", weekDurBuf);
  const int wtW = renderer.getTextWidth(SMALL_FONT_ID, weekTotBuf, EpdFontFamily::BOLD);
  const int wtPillW = wtW + 16;
  const int wtPillX = cardInnerX + cardInnerW - wtPillW;
  renderer.drawRoundedRect(wtPillX, paceHdrY, wtPillW, pillH, 1, 5, true);
  renderer.drawText(SMALL_FONT_ID, wtPillX + 8, paceHdrY + (pillH - smallH) / 2, weekTotBuf, true, EpdFontFamily::BOLD);

  // Bar chart plot area
  const int colW = cardInnerW / 7;
  const int gridLeftX = cardInnerX + (cardInnerW - colW * 7) / 2;
  const int baseRuleY = kPaceY + kPaceH - 46;
  const int plotTopY = paceHdrY + pillH + 30;  // Leaves room for tabular label above tallest bar
  const int maxBarH = std::max(24, baseRuleY - plotTopY - 8);
  constexpr int barW = 34;

  renderer.drawLine(cardInnerX, baseRuleY, cardInnerX + cardInnerW - 1, baseRuleY, 1, true);

  for (int i = 0; i < 7; ++i) {
    const int cx = gridLeftX + i * colW + colW / 2;
    const uint32_t secs = stats.weekSecs[i];
    const int mins = secsToMinutes(secs);

    int barH = 0;
    if (secs > 0 && maxDaySecs > 0) {
      barH = static_cast<int>((static_cast<uint64_t>(secs) * maxBarH) / maxDaySecs);
      if (barH < 6) barH = 6;
    }

    if (barH > 0) {
      renderer.fillRoundedRect(cx - barW / 2, baseRuleY - barH, barW, barH, 4, Color::Black);
    } else {
      renderer.fillRect(cx - barW / 2, baseRuleY - 2, barW, 2, true);
    }

    char mBuf[10];
    if (mins >= 60) {
      snprintf(mBuf, sizeof(mBuf), "%dh", mins / 60);
    } else {
      snprintf(mBuf, sizeof(mBuf), "%dm", mins);
    }
    const int mw = renderer.getTextWidth(SMALL_FONT_ID, mBuf, EpdFontFamily::BOLD);
    const int lblY = (barH > 0 ? baseRuleY - barH : baseRuleY - 2) - smallH - 6;
    renderer.drawText(SMALL_FONT_ID, cx - mw / 2, lblY, mBuf, true, EpdFontFamily::BOLD);

    // Weekday label (inverted pill on today's column)
    const char* wd = kWeekHdr[i];
    const int dw = renderer.getTextWidth(SMALL_FONT_ID, wd, EpdFontFamily::BOLD);
    const int wdY = baseRuleY + 10;
    if (i == stats.todayWeekIdx) {
      constexpr int wpW = 28;
      constexpr int wpH = 24;
      renderer.fillRoundedRect(cx - wpW / 2, wdY, wpW, wpH, 5, Color::Black);
      renderer.drawText(SMALL_FONT_ID, cx - dw / 2, wdY + (wpH - smallH) / 2, wd, false, EpdFontFamily::BOLD);
    } else {
      renderer.drawText(SMALL_FONT_ID, cx - dw / 2, wdY + (24 - smallH) / 2, wd, true, EpdFontFamily::BOLD);
    }
  }

  // --- 4. Recent Activity / Top Books Compact Sticker Card (up to 3 rows) ---
  drawStickerCard(renderer, kMarginX, kRecentY, contentW, kRecentH, kCardRadius);

  const int recHdrY = kRecentY + 14;
  const char* recTitle = "RECENT BOOKS";
  const int recTitleW = renderer.getTextWidth(SMALL_FONT_ID, recTitle, EpdFontFamily::BOLD);
  renderer.fillRoundedRect(cardInnerX, recHdrY, recTitleW + 20, pillH, 5, Color::Black);
  renderer.drawText(SMALL_FONT_ID, cardInnerX + 10, recHdrY + (pillH - smallH) / 2, recTitle, false,
                    EpdFontFamily::BOLD);

  char countBuf[16];
  snprintf(countBuf, sizeof(countBuf), "%d SHOWN", stats.recentCount);
  const int cntW = renderer.getTextWidth(SMALL_FONT_ID, countBuf, EpdFontFamily::BOLD);
  const int cntPillW = cntW + 16;
  const int cntPillX = cardInnerX + cardInnerW - cntPillW;
  renderer.drawRoundedRect(cntPillX, recHdrY, cntPillW, pillH, 1, 5, true);
  renderer.drawText(SMALL_FONT_ID, cntPillX + 8, recHdrY + (pillH - smallH) / 2, countBuf, true, EpdFontFamily::BOLD);

  const int recRuleY = recHdrY + pillH + 12;
  renderer.drawLine(cardInnerX, recRuleY, cardInnerX + cardInnerW - 1, recRuleY, 1, true);

  const int listTopY = recRuleY + 4;
  const int listAvailH = (kRecentY + kRecentH - 12) - listTopY;
  const int rowH = listAvailH / ReadingStats::kMaxRecentBooks;

  for (int i = 0; i < stats.recentCount; ++i) {
    const auto& book = stats.recent[i];
    const int rowY = listTopY + i * rowH;

    if (i > 0) {
      renderer.drawLine(cardInnerX, rowY, cardInnerX + cardInnerW - 1, rowY, 1, true);
    }

    // Rank badge pill
    constexpr int rankSize = 28;
    const int rankX = cardInnerX;
    const int rankY = rowY + (rowH - rankSize) / 2;
    renderer.fillRoundedRect(rankX, rankY, rankSize, rankSize, 6, Color::Black);
    char rBuf[4];
    snprintf(rBuf, sizeof(rBuf), "%d", i + 1);
    const int rw = renderer.getTextWidth(SMALL_FONT_ID, rBuf, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, rankX + (rankSize - rw) / 2, rankY + (rankSize - smallH) / 2, rBuf, false,
                      EpdFontFamily::BOLD);

    // Right duration pill
    char durBuf[16];
    formatDuration(durBuf, sizeof(durBuf), book.totalSecs);
    const int durTextW = renderer.getTextWidth(SMALL_FONT_ID, durBuf, EpdFontFamily::BOLD);
    const int durPillW = std::max(54, durTextW + 18);
    constexpr int durPillH = 26;
    const int durPillX = cardInnerX + cardInnerW - durPillW;
    const int durPillY = rowY + (rowH - durPillH) / 2;
    renderer.drawRoundedRect(durPillX, durPillY, durPillW, durPillH, 1, 6, true);
    renderer.drawText(SMALL_FONT_ID, durPillX + (durPillW - durTextW) / 2, durPillY + (durPillH - smallH) / 2, durBuf,
                      true, EpdFontFamily::BOLD);

    // Middle title + last read date
    const int textX = rankX + rankSize + 12;
    const int maxTextW = std::max(40, durPillX - textX - 10);
    const int blockH = ui10H + 4 + smallH;
    const int textTopY = rowY + (rowH - blockH) / 2;

    const std::string titleStr = renderer.truncatedText(UI_10_FONT_ID, book.title, maxTextW);
    renderer.drawText(UI_10_FONT_ID, textX, textTopY, titleStr.c_str(), true, EpdFontFamily::BOLD);

    char dateBuf[24];
    if (book.lastMonth >= 1 && book.lastMonth <= 12 && book.lastDay >= 1 && book.lastDay <= 31) {
      snprintf(dateBuf, sizeof(dateBuf), "Last read %s %d", kMonthAbbr[book.lastMonth - 1], book.lastDay);
    } else {
      snprintf(dateBuf, sizeof(dateBuf), "Tracked session");
    }
    renderer.drawText(SMALL_FONT_ID, textX, textTopY + ui10H + 4, dateBuf, true, EpdFontFamily::REGULAR);
  }

  renderer.displayBuffer(!firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  firstRenderDone = true;
}
