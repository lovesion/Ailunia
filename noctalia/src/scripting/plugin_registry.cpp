#include "scripting/plugin_registry.h"

#include "core/log.h"
#include "scripting/plugin_api.h"
#include "util/file_utils.h"

#include <algorithm>
#include <system_error>

namespace scripting {

  namespace {
    constexpr Logger kLog("plugins");
  } // namespace

  std::string ResolvedPluginEntry::fullId() const {
    if (manifest == nullptr || entry == nullptr) {
      return {};
    }
    return manifest->id + ":" + entry->id;
  }

  PluginRegistry& PluginRegistry::instance() {
    static PluginRegistry registry;
    return registry;
  }

  void PluginRegistry::ensureScanned() {
    if (!m_scanned) {
      scan();
    }
  }

  void PluginRegistry::setSources(std::vector<std::filesystem::path> sourceRoots) {
    m_sourceRoots = std::move(sourceRoots);
    m_scanned = false;
  }

  void PluginRegistry::setEnabledFilter(std::optional<std::unordered_set<std::string>> enabled) {
    m_enabledFilter = std::move(enabled);
    m_scanned = false;
  }

  void PluginRegistry::scan() {
    m_plugins.clear();
    std::vector<std::filesystem::path> roots = m_sourceRoots;
    if (roots.empty()) {
      // Implicit local source: the user data dir (honoring NOCTALIA_DATA_HOME). When
      // the plugin manager is wired it injects the resolved git/path source roots.
      if (const std::string data = FileUtils::dataDir(); !data.empty()) {
        roots.emplace_back(std::filesystem::path(data) / "plugins");
      }
    }
    for (const auto& root : roots) {
      scanDir(root);
    }
    m_scanned = true;
    if (this == &instance()) {
      logPublished();
    }
  }

  void PluginRegistry::logPublished() const {
    for (const auto& plugin : m_plugins) {
      kLog.info(
          "loaded plugin '{}' ({} entries) from {}", plugin->manifest.id, plugin->manifest.entries.size(),
          plugin->dir.string()
      );
    }
  }

  void PluginRegistry::scanDir(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
      return;
    }

    for (const auto& sub : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) {
        break;
      }
      if (!sub.is_directory(ec)) {
        ec.clear();
        continue;
      }
      const std::filesystem::path manifestPath = sub.path() / "plugin.toml";
      const auto status = std::filesystem::status(manifestPath, ec);
      if (!std::filesystem::is_regular_file(status)) {
        if (std::filesystem::exists(status)) {
          kLog.warn("ignoring plugin at {}: plugin.toml is not a regular file", sub.path().string());
        }
        ec.clear();
        continue;
      }

      std::string error;
      auto file = readPluginManifestFile(manifestPath, &error);
      if (!file) {
        kLog.warn("ignoring plugin at {}: {}", sub.path().string(), error);
        continue;
      }
      const auto& manifest = file->manifest;
      if (m_enabledFilter.has_value() && !m_enabledFilter->contains(manifest.id)) {
        continue; // discovered but not enabled
      }
      if (!supportsPluginApiVersion(manifest.pluginApiVersion)) {
        kLog.warn(
            "ignoring plugin '{}' at {}: targets plugin API {}; supported range is {}-{}", manifest.id,
            sub.path().string(), manifest.pluginApiVersion, kOldestSupportedPluginApiVersion, kCurrentPluginApiVersion
        );
        continue;
      }
      // Roots are scanned lowest-to-highest precedence, so a later copy of the same
      // canonical id overrides an earlier one (e.g. a sideloaded source shadowing a
      // built-in). One plugin runs per id — no duplicate providers/services/IPC.
      const auto existing =
          std::ranges::find_if(m_plugins, [&](const auto& p) { return p->manifest.id == manifest.id; });
      if (existing != m_plugins.end()) {
        kLog.info(
            "plugin '{}' at {} overrides earlier copy at {}", manifest.id, sub.path().string(),
            (*existing)->dir.string()
        );
        *existing = std::move(file);
        continue;
      }
      m_plugins.push_back(std::move(file));
    }
  }

  const PluginManifestFile* PluginRegistry::findPlugin(std::string_view pluginId) const {
    const auto it = std::ranges::find_if(m_plugins, [pluginId](const auto& p) { return p->manifest.id == pluginId; });
    return it != m_plugins.end() ? it->get() : nullptr;
  }

  std::optional<ResolvedPluginEntry> PluginRegistry::resolve(std::string_view fullEntryId) const {
    const auto colon = fullEntryId.find(':');
    if (colon == std::string_view::npos) {
      return std::nullopt;
    }
    const std::string_view pluginId = fullEntryId.substr(0, colon);
    const std::string_view entryId = fullEntryId.substr(colon + 1);

    const auto* plugin = findPlugin(pluginId);
    if (plugin == nullptr) {
      return std::nullopt;
    }
    const PluginEntry* entry = plugin->manifest.findEntry(entryId);
    if (entry == nullptr) {
      return std::nullopt;
    }
    return ResolvedPluginEntry{
        .manifest = &plugin->manifest,
        .entry = entry,
        .sourcePath = plugin->dir / entry->entry,
        .pluginDir = plugin->dir,
        .directoryId = plugin->directoryId,
    };
  }

  bool PluginRegistry::hasEntry(std::string_view fullEntryId) const { return resolve(fullEntryId).has_value(); }

  std::vector<ResolvedPluginEntry> PluginRegistry::entriesOfKind(PluginEntryKind kind) const {
    std::vector<ResolvedPluginEntry> out;
    for (const auto& plugin : m_plugins) {
      for (const PluginEntry& entry : plugin->manifest.entries) {
        if (entry.kind == kind) {
          out.push_back(
              ResolvedPluginEntry{
                  .manifest = &plugin->manifest,
                  .entry = &entry,
                  .sourcePath = plugin->dir / entry.entry,
                  .pluginDir = plugin->dir,
                  .directoryId = plugin->directoryId,
              }
          );
        }
      }
    }
    return out;
  }

  const PluginManifest* PluginRegistry::findManifest(std::string_view pluginId) const {
    const auto* plugin = findPlugin(pluginId);
    return plugin != nullptr ? &plugin->manifest : nullptr;
  }

  std::optional<std::filesystem::path> PluginRegistry::findPluginDir(std::string_view pluginId) const {
    const auto* plugin = findPlugin(pluginId);
    if (plugin == nullptr) {
      return std::nullopt;
    }
    return plugin->dir;
  }

} // namespace scripting
