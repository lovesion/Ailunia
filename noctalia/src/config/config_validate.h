#pragma once

#include "config/config_origins.h"
#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "config/toml.h"
#include "scripting/plugin_registry.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace noctalia::config {

  // A single override commit can validate several independently merged tables.
  // Keep its manifest view separate from the live registry and from later edits.
  class ValidationPlugins {
  public:
    scripting::PluginRegistry& forConfig(PluginsConfig plugins);

  private:
    std::optional<PluginsConfig> m_config;
    scripting::PluginRegistry m_registry;
  };

  // Validates an already merged and normalized effective config table. This is the
  // shared, side-effect-free semantic validation pass used by live reload and the CLI.
  schema::Diagnostics validateMergedConfig(
      const toml::table& merged, const ConfigOriginIndex& origins, ValidationPlugins* plugins = nullptr
  );

  // Loads and merges the config sources the same way ConfigService::loadAll does
  // (sorted *.toml in each system config dir, then configDir, then the optional
  // settings.toml overrides) and
  // validates the result against the declarative schema + the widget setting
  // schema. Returns every issue found: syntax errors, unknown sections/keys, and
  // type/enum/range/color problems. Errors mean the config is invalid; warnings
  // are advisory (e.g. clamped ranges). Does not construct a ConfigService.
  schema::Diagnostics validateConfigSources(
      std::string_view configDir, std::span<const std::string> systemConfigDirs, std::string_view settingsTomlPath
  );

  // Validates exactly one TOML file. No config directory is scanned and no
  // settings.toml override layer is read.
  schema::Diagnostics validateConfigFile(std::string_view path);

} // namespace noctalia::config
