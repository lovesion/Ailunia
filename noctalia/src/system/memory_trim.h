#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

// Idle memory reclaim.
//
// `trimFilePages()` gives the clean file-backed pages of the process back to the
// page cache: executable code, read-only data and font files. The pages stay in
// the page cache and come back on the next use, so a quiet session does not hold
// code it will never run again (greeter, PAM, calendar, image decoders, plugins
// that were opened once).
//
// Require a non-writable mapping with no anonymous, locked or swapped pages.
// For data, require a font, fontconfig cache, dedicated glibc LC_COLLATE
// table (CPU renderer), or private read-only ELF segment (never relocated
// RELRO), and present file pages in /proc/self/pagemap.
// Without pagemap only the existing executable-code fallback is available.
namespace memory_trim {

  struct Result {
    std::uint32_t mappings = 0;
    std::uint64_t releasedKiB = 0;
  };

  // Return unused heap pages to the OS: jemalloc arena purge when built with
  // jemalloc, malloc_trim otherwise.
  void purgeAllocator();

  // Release clean file pages. Cheap enough to run on a timer.
  Result trimFilePages();

  using Clock = std::chrono::steady_clock;
  constexpr auto kInitialDelay = std::chrono::seconds(5);
  constexpr auto kQuietDelay = std::chrono::seconds(4);
  constexpr auto kMaxInterval = std::chrono::seconds(30);
  constexpr auto kGraphicsInterval = std::chrono::seconds(5);

  // Collapse an entire burst into one reclaim after its last frame. The
  // regular deadline still bounds retention when a clock ticks every second.
  class Schedule {
  public:
    explicit Schedule(Clock::time_point now = Clock::now()) : m_periodic(now + kInitialDelay) {}
    void rendered(Clock::time_point now) { m_quiet = now + kQuietDelay; }
    Clock::time_point deadline() const { return std::min(m_quiet, m_periodic); }
    int nextWakeMs(Clock::time_point now) const;
    void maybeRun(Clock::time_point now);

  private:
    Clock::time_point m_periodic;
    Clock::time_point m_quiet = Clock::time_point::max();
    // A busy bar should not defer retiring idle surfaces. This is a throttle
    // on existing event-loop turns, never a reason to wake the process.
    Clock::time_point m_nextGraphics = m_periodic;
  };

} // namespace memory_trim
