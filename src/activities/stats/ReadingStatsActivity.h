#pragma once

#include <cstdint>
#include <functional>

#include "activities/Activity.h"

namespace ReadingStats {

constexpr int kMaxRecentBooks = 3;

struct RecentBookStat {
  char doc[33] = {};
  char title[65] = {};
  uint32_t totalSecs = 0;
  int64_t lastStart = 0;
  uint8_t lastMonth = 0;  // 1..12, 0 if unknown
  uint8_t lastDay = 0;    // 1..31, 0 if unknown
};

struct Summary {
  bool hasData = false;
  int totalSessions = 0;
  int todayMinutes = 0;
  int streakDays = 0;
  uint32_t weekSecs[7] = {};  // Current week Mon(0)..Sun(6)
  int todayWeekIdx = -1;      // 0..6 (Mon..Sun) when RTC time is available
  uint32_t readDayMask = 0;   // Bit (day-1) set for target month's active days
  int recentCount = 0;
  RecentBookStat recent[kMaxRecentBooks] = {};
};

// Bounded streaming summary of /.crosspoint/reading_sessions.jsonl for a calendar month.
// month is 1-indexed (1..12). readDayMask sets bit (day - 1) for days 1..31 with sessions.
// Always zeroes outputs on missing/empty/unreadable log (never fabricates data).
bool loadMonthSummary(int year, int month, uint32_t& readDayMask, int& streakDays, int& todayMinutes);

// Full bounded streaming summary used by ReadingStatsActivity.
bool loadSummary(int targetYear, int targetMonth, Summary& out);

}  // namespace ReadingStats

class ReadingStatsActivity final : public Activity {
  ReadingStats::Summary stats;
  std::function<void()> onBackCallback;
  bool firstRenderDone = false;

  void goBack();

 public:
  explicit ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                std::function<void()> onBack = nullptr)
      : Activity("ReadingStats", renderer, mappedInput), onBackCallback(std::move(onBack)) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
};
