#include "i18n/i18n_service.h"

#include "core/files/resource_paths.h"
#include "core/log.h"
#include "i18n/language_tag.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace i18n {

  namespace {

    constexpr Logger kLog("i18n");

    void flatten(const nlohmann::json& node, std::string& path, Catalog& out, bool english) {
      const auto prefixSize = path.size();
      for (auto it = node.begin(); it != node.end(); ++it) {
        if (prefixSize != 0) {
          path.push_back('.');
        }
        path.append(it.key());
        if (it->is_object()) {
          flatten(*it, path, out, english);
        } else if (it->is_string()) {
          out.set(path, it->get_ref<const std::string&>(), english);
        }
        path.resize(prefixSize);
      }
    }

    // Reads $LC_ALL / $LC_MESSAGES / $LANG. Returns empty string if unset.
    std::string detectSystemLanguage() {
      for (const char* var : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* value = std::getenv(var);
        if (value != nullptr && value[0] != '\0') {
          return detail::normalizeLanguageTag(value);
        }
      }
      return {};
    }

    std::string resolveRequestedLanguage(std::string_view preferredLang) {
      return preferredLang.empty() ? detectSystemLanguage() : detail::normalizeLanguageTag(preferredLang);
    }

  } // namespace

  Service& Service::instance() {
    // Background workers can still translate errors during process teardown.
    static auto* s_instance = new Service;
    return *s_instance;
  }

  bool Service::loadCatalog(std::string_view lang, Catalog& out) const {
    const std::filesystem::path path = paths::assetPath("translations/" + std::string(lang) + ".json");
    std::ifstream file(path);
    if (!file.is_open()) {
      return false;
    }
    nlohmann::json json;
    try {
      json = nlohmann::json::parse(file);
    } catch (const std::exception& e) {
      kLog.error("failed to parse {}: {}", path.string(), e.what());
      return false;
    }
    if (!json.is_object()) {
      kLog.warn("catalog {} is not a JSON object", path.string());
      return false;
    }
    std::string key;
    flatten(json, key, out, lang == "en");
    return true;
  }

  void Service::init(std::string_view preferredLang) {
    auto next = std::make_shared<Catalog>();
    next->requestedLanguage = resolveRequestedLanguage(preferredLang);
    const auto& candidate = next->requestedLanguage;
    if (!loadCatalog("en", *next)) {
      kLog.warn("could not load English fallback catalog");
      // A failed reload must retain the last good English values, including
      // those that the previous language overrode. Never carry over its translations.
      next->copyEnglish(*catalog());
    }

    for (const std::string& lang : detail::catalogLanguageCandidates(candidate)) {
      if (lang == "en" || loadCatalog(lang, *next)) {
        next->language = lang;
        break;
      }
    }
    if (next->language.empty()) {
      if (!candidate.empty()) {
        kLog.warn("no catalog for '{}', falling back to English", candidate);
      }
      next->language = "en";
    }
    next->rtl = detail::isRtlLanguage(next->language);
    if (candidate.empty() || next->language == candidate) {
      kLog.info("language: {}", next->language);
    } else {
      kLog.info("language: {} (from {})", next->language, candidate);
    }
    m_catalog.store(std::move(next));
  }

  void Service::setLanguage(std::string_view lang) {
    // Compare the resolved request, not the loaded catalog: an empty (auto) or regional tag
    // resolves to a different catalog name and would otherwise reload on every config reload.
    if (resolveRequestedLanguage(lang) == catalog()->requestedLanguage) {
      return;
    }
    init(lang);
  }

  std::string_view Catalog::store(std::string_view value) {
    if (value.empty()) {
      return "";
    }
    auto* data = static_cast<char*>(m_strings.allocate(value.size(), alignof(char)));
    std::memcpy(data, value.data(), value.size());
    return {data, value.size()};
  }

  void Catalog::set(std::string_view key, std::string_view value, bool english) {
    auto it = m_entries.find(key);
    if (it == m_entries.end()) {
      it = m_entries.try_emplace(store(key)).first;
    }
    auto& entry = it->second;
    // An unset English view compares equal to an explicit empty string.
    entry.text = entry.english.data() != nullptr && value == entry.english ? entry.english : store(value);
    if (english) {
      entry.english = entry.text;
    }
  }

  void Catalog::copyEnglish(const Catalog& previous) {
    for (const auto& [key, entry] : previous.m_entries) {
      if (entry.english.data() != nullptr) {
        set(key, entry.english, true);
      }
    }
  }

  std::string_view Catalog::lookup(std::string_view dottedKey) const {
    const auto it = m_entries.find(dottedKey);
    return it == m_entries.end() ? std::string_view{} : it->second.text;
  }

} // namespace i18n
