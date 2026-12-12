#include "core/files/file_watcher.h"

#include "core/log.h"

#include <algorithm>

namespace {
  constexpr Logger kLog("file-watcher");

  bool eventMatchesTrigger(FileWatcher::WatchTrigger trigger, std::uint32_t mask) {
    switch (trigger) {
    case FileWatcher::WatchTrigger::Modified:
      return (mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_MOVED_TO)) != 0;
    case FileWatcher::WatchTrigger::WriteCompleted:
      return (mask & (IN_CLOSE_WRITE | IN_MOVED_TO)) != 0;
    }
    return false;
  }
} // namespace

FileWatcher::WatchId
FileWatcher::watch(const std::filesystem::path& filePath, Callback callback, WatchTrigger trigger) {
  if (m_inotify.fd() < 0) {
    return 0;
  }

  // inotify coalesces aliases of the same directory. A rename can put a
  // different directory at a path still watched by another subscriber.
  const auto wd = m_inotify.watch(filePath.parent_path(), IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_MOVED_TO);
  if (!wd) {
    return 0;
  }
  ++m_dirWdRefCount[*wd];

  auto id = m_nextId++;
  m_watches[id] = {filePath.filename().string(), std::move(callback), *wd, trigger};
  kLog.debug("watching '{}' (id {})", filePath.string(), id);
  return id;
}

void FileWatcher::unwatch(WatchId id) {
  auto it = m_watches.find(id);
  if (it == m_watches.end()) {
    return;
  }

  int wd = it->second.dirWd;
  kLog.debug("unwatching id {}", id);
  m_watches.erase(it);

  auto refIt = m_dirWdRefCount.find(wd);
  if (refIt != m_dirWdRefCount.end() && --refIt->second <= 0) {
    m_inotify.unwatch(wd);
    m_dirWdRefCount.erase(refIt);
  }
}

void FileWatcher::dispatch() {
  std::vector<WatchId> triggered;

  m_inotify.drain([this, &triggered](const inotify_event* event) {
    if (event->len > 0) {
      std::string_view name(event->name);
      for (auto& [id, entry] : m_watches) {
        if (entry.dirWd == event->wd
            && entry.filename == name
            && eventMatchesTrigger(entry.trigger, event->mask)
            && !std::ranges::contains(triggered, id)) {
          triggered.push_back(id);
        }
      }
    }
  });

  auto now = std::chrono::steady_clock::now();
  for (auto id : triggered) {
    auto it = m_watches.find(id);
    if (it == m_watches.end()) {
      continue;
    }
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.lastFired);
    if (elapsed.count() < 100) {
      continue;
    }
    it->second.lastFired = now;
    it->second.callback();
  }
}
