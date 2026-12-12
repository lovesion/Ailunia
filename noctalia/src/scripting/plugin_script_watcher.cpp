#include "scripting/plugin_script_watcher.h"

#include "scripting/plugin_registry.h"
#include "scripting/script_runtime.h"
#include "ui/signal.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace scripting {

  namespace {
    Signal<>& registryPublished() {
      static Signal<> signal;
      return signal;
    }
  } // namespace

  struct PluginScriptWatcher::RetainedEntry {
    std::string id;
    PluginEntryKind kind;
    std::filesystem::path root;
    PluginDirectoryId directory;
    std::weak_ptr<ScriptRuntime> runtime;
    bool verifyModules = false;
    bool pendingReload = false;
    Signal<>::ScopedConnection publication;
  };

  PluginScriptWatcher::PluginScriptWatcher() = default;
  PluginScriptWatcher::~PluginScriptWatcher() { stop(); }

  void
  PluginScriptWatcher::start(FileWatcher* watcher, std::filesystem::path entryPath, FileWatcher::Callback callback) {
    stop();
    if (!m_entryPath.empty() && m_entryPath != entryPath) {
      m_retained.reset();
      m_modulePaths.clear();
      m_incomplete = false;
    }
    m_watcher = watcher;
    m_entryPath = std::move(entryPath);
    m_callback = std::move(callback);
    m_active = true;
    rebuild();
  }

  void PluginScriptWatcher::trackEntry(std::string_view entryId, const std::shared_ptr<ScriptRuntime>& runtime) {
    if (!m_active || !m_callback || !runtime) {
      return;
    }
    if (!m_retained || m_retained->id != entryId || m_retained->runtime.lock() != runtime) {
      m_retained.reset();
      const auto entry = PluginRegistry::instance().resolve(entryId);
      if (!entry || entry->sourcePath != m_entryPath) {
        return;
      }
      m_retained = std::make_unique<RetainedEntry>(RetainedEntry{
          .id = std::string(entryId), .kind = entry->entry->kind, .root = entry->pluginDir,
          .directory = entry->directoryId, .runtime = runtime,
      });
    }
    m_retained->publication = registryPublished().connect([this] {
      if (replacementNeedsReload()) {
        auto reload = m_callback;
        reload();
      }
    });
  }

  void PluginScriptWatcher::refreshRetainedEntries() { registryPublished().emit(); }

  bool PluginScriptWatcher::replacementNeedsReload() {
    if (!m_retained) {
      return false;
    }
    auto& tracked = *m_retained;
    const auto entry = PluginRegistry::instance().resolve(tracked.id);
    if (!entry || entry->entry->kind != tracked.kind || entry->pluginDir != tracked.root) {
      return false;
    }
    const bool renamed = entry->sourcePath != m_entryPath;
    if (!renamed && entry->directoryId == tracked.directory && !tracked.pendingReload) {
      return false;
    }
    if (renamed) {
      // The same entry can move within its published plugin. Do not keep
      // dependencies from the old script as recovery watches for a new one.
      m_entryPath = entry->sourcePath;
      m_modulePaths.clear();
      m_incomplete = false;
    }
    tracked.pendingReload = false;
    tracked.directory = entry->directoryId;
    // Even an unchanged VM needs fresh watches. A suspended shortcut re-arms
    // them on open, after checking this same identity against the registry.
    rebuild();
    const auto runtime = tracked.runtime.lock();
    if (!runtime) {
      return false;
    }
    if (renamed) {
      tracked.verifyModules = false;
      return true;
    }
    std::ifstream file(m_entryPath, std::ios::binary);
    std::ostringstream source;
    source << file.rdbuf();
    tracked.verifyModules = runtime->sourcesMatch(source.view());
    return !tracked.verifyModules;
  }

  bool PluginScriptWatcher::acceptDependencies(const ScriptResult& result) {
    if (!result.modulePathsKnown) {
      return true;
    }
    setModulePaths(result.modulePaths, result.callbackName == "load" ? !result.ok : m_incomplete);
    // A require can finish on the old directory and publish its dependency
    // after the switch. Do not apply that stale result to a live surface.
    if (m_retained && m_retained->verifyModules && !m_incomplete) {
      if (const auto runtime = m_retained->runtime.lock(); runtime && !runtime->modulesMatch()) {
        m_retained->verifyModules = false;
        if (!m_active) {
          m_retained->pendingReload = true;
          return false;
        }
        auto reload = m_callback;
        reload();
        return false;
      }
    }
    return true;
  }

  void PluginScriptWatcher::stop() {
    if (m_retained) {
      m_retained->publication.disconnect();
    }
    if (m_watcher != nullptr) {
      for (const auto id : m_watchIds) {
        m_watcher->unwatch(id);
      }
    }
    m_watchIds.clear();
    m_active = false;
  }

  void PluginScriptWatcher::setModulePaths(std::span<const std::filesystem::path> paths, bool incomplete) {
    if (incomplete) {
      // Only the latest partial set is needed. Re-arm even on identical paths
      // so a quick repair isn't debounced against the write that broke the load.
      m_incomplete = true;
      rebuild(paths);
      return;
    }
    std::vector<std::filesystem::path> next(paths.begin(), paths.end());
    std::ranges::sort(next);
    next.erase(std::ranges::unique(next).begin(), next.end());
    if (!m_incomplete && next == m_modulePaths) {
      return;
    }
    m_incomplete = false;
    m_modulePaths = std::move(next);
    rebuild();
  }

  void PluginScriptWatcher::rebuild(std::span<const std::filesystem::path> partial) {
    if (!m_active || m_watcher == nullptr || m_entryPath.empty() || !m_callback) {
      return;
    }
    for (const auto id : m_watchIds) {
      m_watcher->unwatch(id);
    }
    m_watchIds.clear();

    const auto addWatch = [this](const std::filesystem::path& path) {
      const auto id = m_watcher->watch(path, m_callback, FileWatcher::WatchTrigger::WriteCompleted);
      if (id != 0) {
        m_watchIds.push_back(id);
      }
    };
    addWatch(m_entryPath);
    for (const auto& path : m_modulePaths) {
      if (path != m_entryPath) {
        addWatch(path);
      }
    }
    for (const auto& path : partial) {
      if (path != m_entryPath && !std::ranges::binary_search(m_modulePaths, path)) {
        addWatch(path);
      }
    }
  }

} // namespace scripting
