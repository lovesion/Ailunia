#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <string>
#include <string_view>
#include <unordered_map>

namespace i18n {

  // One immutable snapshot owns both the keys and the translated bytes.
  // Views are only handed out while the reader holds this snapshot.
  class Catalog {
    struct Entry {
      std::string_view english;
      std::string_view text;
    };

    std::string_view store(std::string_view value);
    std::pmr::monotonic_buffer_resource m_strings;
    std::unordered_map<std::string_view, Entry> m_entries;

  public:
    std::string language;
    std::string requestedLanguage;
    bool rtl = false;

    void set(std::string_view key, std::string_view value, bool english);
    void copyEnglish(const Catalog& previous);
    std::size_t size() const noexcept { return m_entries.size(); }
    // Only a missing key has null data. An explicit empty value points to "".
    std::string_view lookup(std::string_view dottedKey) const;
  };

  // Publish the language and its translations together. Workers may be translating
  // a message while the main thread switches languages.
  class Service {
  public:
    static Service& instance();

    // Loads the active catalog. Pass an empty view to auto-detect from the
    // standard locale environment ($LC_ALL, $LC_MESSAGES, $LANG).
    void init(std::string_view preferredLang = {});

    void setLanguage(std::string_view lang);
    std::shared_ptr<const Catalog> catalog() const noexcept { return m_catalog.load(); }
    std::string language() const { return catalog()->language; }
    std::string requestedLanguage() const { return catalog()->requestedLanguage; }
    bool rtl() const noexcept { return catalog()->rtl; }
    std::string lookup(std::string_view dottedKey) const { return std::string(catalog()->lookup(dottedKey)); }

  private:
    bool loadCatalog(std::string_view lang, Catalog& out) const;

    std::atomic<std::shared_ptr<const Catalog>> m_catalog{std::make_shared<const Catalog>()};
  };

} // namespace i18n
