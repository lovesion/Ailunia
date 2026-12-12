#include "i18n/i18n.h"
#include "i18n/language_tag.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

  void checkCatalogSwitching() {
    namespace fs = std::filesystem;
    std::string root = (fs::temp_directory_path() / "noctalia-i18n-XXXXXX").string();
    TEST_CHECK(::mkdtemp(root.data()) != nullptr);
    const auto dir = fs::path(root) / "translations";
    fs::create_directories(dir);
    auto write = [&dir](const char* file, std::string_view json) {
      std::ofstream out(dir / file);
      out << json;
      out.close();
      TEST_CHECK(out.good());
    };
    write("en.json", R"({"title":"Color","menu":{"open":"Open {name}"},"empty":"English","blank":""})");
    write("en-GB.json", R"({"title":"Colour"})");
    write("zh-Hans.json", R"({"title":"颜色","extra":"中文","empty":"","blank":"中文","local-blank":""})");
    write("ar.json", R"({"menu":{"open":"فتح {name}"}})");
    TEST_CHECK(::setenv("NOCTALIA_APP_ASSETS_DIR", root.c_str(), 1) == 0);

    auto& service = i18n::Service::instance();
    service.init("en");
    TEST_CHECK(i18n::tr("title") == "Color");
    TEST_CHECK(i18n::tr("blank").empty());
    TEST_CHECK(i18n::tr("missing") == "!!missing!!");
    service.setLanguage("en_US.UTF-8");
    TEST_CHECK(service.language() == "en" && service.requestedLanguage() == "en-US");
    TEST_CHECK(i18n::tr("title") == "Color");
    service.setLanguage("en-GB");
    TEST_CHECK(i18n::tr("title") == "Colour");
    TEST_CHECK(i18n::tr("blank").empty());
    TEST_CHECK(i18n::tr("menu.open", "name", "A") == "Open A");

    service.setLanguage("zh_CN");
    const auto chinese = service.catalog();
    const auto title = chinese->lookup("title");
    TEST_CHECK(chinese->language == "zh-Hans" && chinese->requestedLanguage == "zh-CN");
    TEST_CHECK(chinese->size() == 6);
    TEST_CHECK(title == "颜色" && i18n::tr("extra") == "中文");
    TEST_CHECK(i18n::tr("empty").empty() && i18n::tr("empty", "name", "B").empty());
    TEST_CHECK(i18n::tr("blank") == "中文" && i18n::tr("local-blank").empty());
    TEST_CHECK(chinese->lookup("local-blank").data() != nullptr && chinese->lookup("missing").data() == nullptr);
    TEST_CHECK(i18n::tr("menu.open", "name", "B") == "Open B");
    service.setLanguage("zh-CN");
    TEST_CHECK(service.catalog() == chinese);

    // Preserve the last good English text even for keys the previous language replaced.
    write("en.json", "{");
    service.setLanguage("ar");
    TEST_CHECK(service.rtl() && service.lookup("title") == "Color");
    TEST_CHECK(i18n::tr("menu.open", "name", "C") == "فتح C");
    TEST_CHECK(i18n::tr("extra") == "!!extra!!");
    TEST_CHECK(i18n::tr("empty") == "English" && i18n::tr("blank").empty());
    TEST_CHECK(i18n::tr("local-blank") == "!!local-blank!!");
    TEST_CHECK(title == "颜色" && chinese->lookup("extra") == "中文");
    fs::remove(dir / "en.json");
    service.setLanguage("en");
    TEST_CHECK(!service.rtl() && i18n::tr("menu.open", "name", "D") == "Open D");
    TEST_CHECK(i18n::tr("blank").empty());
    write("en.json", R"({"title":"New"})");
    service.init("en");
    TEST_CHECK(service.lookup("title") == "New" && service.lookup("menu.open").empty());
    TEST_CHECK(i18n::tr("blank") == "!!blank!!");
    fs::remove_all(root);
  }

} // namespace

int main() {
  {
    i18n::Catalog catalog;
    std::string scratch(128, 'x');
    catalog.set(scratch, "Color", true);
    const auto english = catalog.lookup(scratch);
    catalog.set(scratch, "颜色", false);
    const auto translated = catalog.lookup(scratch);
    for (int n = 0; n < 512; ++n) {
      scratch = std::string(125, 'y') + std::to_string(n);
      catalog.set(scratch, scratch, true);
    }
    TEST_CHECK(english == "Color" && translated == "颜色");
    TEST_CHECK(catalog.lookup(std::string(128, 'x')) == translated);
    TEST_CHECK(catalog.lookup(scratch) == scratch);
  }

  TEST_CHECK(i18n::detail::normalizeLanguageTag("zh_CN.UTF-8") == "zh-CN");
  TEST_CHECK(i18n::detail::normalizeLanguageTag("pt-br") == "pt-BR");
  TEST_CHECK(i18n::detail::normalizeLanguageTag("zh_hans_cn") == "zh-Hans-CN");
  TEST_CHECK(i18n::detail::normalizeLanguageTag("C.UTF-8").empty());
  TEST_CHECK(i18n::detail::isRtlLanguage("ar"));
  TEST_CHECK(i18n::detail::isRtlLanguage("AR-EG"));
  // Kurmanji stays LTR
  TEST_CHECK(!i18n::detail::isRtlLanguage("ku"));
  TEST_CHECK(!i18n::detail::isRtlLanguage("en"));

  TEST_CHECK(
      i18n::detail::catalogLanguageCandidates("zh_CN.UTF-8")
      == std::vector<std::string>{"zh-Hans-CN", "zh-CN", "zh-Hans", "zh"}
  );
  TEST_CHECK(
      i18n::detail::catalogLanguageCandidates("zh_TW")
      == std::vector<std::string>{"zh-Hant-TW", "zh-TW", "zh-Hant", "zh"}
  );
  TEST_CHECK(
      i18n::detail::catalogLanguageCandidates("zh-Hans-CN")
      == std::vector<std::string>{"zh-Hans-CN", "zh-CN", "zh-Hans", "zh"}
  );
  TEST_CHECK(i18n::detail::catalogLanguageCandidates("pt_BR.UTF-8") == std::vector<std::string>{"pt-BR", "pt"});
  TEST_CHECK(i18n::detail::catalogLanguageCandidates("en_US") == std::vector<std::string>{"en-US", "en"});
  TEST_CHECK(i18n::detail::catalogLanguageCandidates("C.UTF-8").empty());

  checkCatalogSwitching();
  return 0;
}
