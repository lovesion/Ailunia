#pragma once

#include "core/files/file_watcher.h"

#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace scripting {

  class ScriptRuntime;
  struct ScriptResult;

  class PluginScriptWatcher {
  public:
    PluginScriptWatcher();
    ~PluginScriptWatcher();

    PluginScriptWatcher(const PluginScriptWatcher&) = delete;
    PluginScriptWatcher& operator=(const PluginScriptWatcher&) = delete;

    void start(FileWatcher* watcher, std::filesystem::path entryPath, FileWatcher::Callback callback);
    // Layers, desktop widgets and shortcuts can outlive a registry publication.
    // Bind their identity once, independently of file watch rebuilds.
    void trackEntry(std::string_view entryId, const std::shared_ptr<ScriptRuntime>& runtime);
    static void refreshRetainedEntries();
    bool replacementNeedsReload();
    const std::filesystem::path& entryPath() const { return m_entryPath; }
    bool loadIncomplete() const { return m_incomplete; }
    [[nodiscard]] bool acceptDependencies(const ScriptResult& result);
    void stop();
    // While a load is incomplete, keep the last working dependencies as
    // recovery watches in addition to this attempt's successful requires.
    void setModulePaths(std::span<const std::filesystem::path> paths, bool incomplete = false);

  private:
    struct RetainedEntry;
    std::unique_ptr<RetainedEntry> m_retained;
    void rebuild(std::span<const std::filesystem::path> partial = {});

    FileWatcher* m_watcher = nullptr;
    std::filesystem::path m_entryPath;
    FileWatcher::Callback m_callback;
    std::vector<std::filesystem::path> m_modulePaths;
    std::vector<FileWatcher::WatchId> m_watchIds;
    bool m_active = false;
    bool m_incomplete = false;
  };

} // namespace scripting
