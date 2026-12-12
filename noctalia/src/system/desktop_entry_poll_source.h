#pragma once

#include "core/poll_source.h"
#include "system/desktop_entry.h"

#include <functional>
#include <utility>

class DesktopEntryPollSource final : public PollSource {
public:
  // Prime the cache on the main thread and refresh it eagerly on change, so
  // worker-thread desktopEntriesSnapshot() readers see a populated, current
  // list even when no main-thread widget consumes desktopEntries().
  DesktopEntryPollSource() { desktopEntries(); }

  void setChangeCallback(std::function<void()> callback) { m_onChange = std::move(callback); }

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override {
    if (desktopEntryWatchFd() >= 0 && (fds[startIdx].revents & POLLIN) != 0) {
      const auto previous = desktopEntriesVersion();
      checkDesktopEntryReload();
      desktopEntries();
      if (m_onChange && desktopEntriesVersion() != previous) m_onChange();
    }
  }

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override {
    if (desktopEntryWatchFd() >= 0) {
      fds.push_back({.fd = desktopEntryWatchFd(), .events = POLLIN, .revents = 0});
    }
  }

private:
  std::function<void()> m_onChange;
};
