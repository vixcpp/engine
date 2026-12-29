#include "../src/AppleTextStub.hpp"
#include <iostream>
#include <future>
#include <stdexcept>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

using vix::engine::native::detail::parse_apple_text_stub;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) throw std::runtime_error(message); }
  const std::string basic{R"(--- !tapi-tbd
tbd-version: 4
targets: [ x86_64-macos, arm64-macos, arm64-ios ]
install-name: '/usr/lib/libfixture.dylib'
current-version: 1.0
exports:
  - targets: [ x86_64-macos, arm64-macos ]
    symbols: [ _fixture ]
...
)"};
  void reject(std::string_view input, std::string_view reason = {})
  {
    const auto result = parse_apple_text_stub(input);
    require(!result.valid() && !result.issue.empty(), "malformed/unsupported text stub was accepted without a diagnostic");
    require(reason.empty() || result.issue.find(reason) != result.issue.npos, "text-stub rejection lost its specific diagnostic cause");
  }
}
int main()
{
  try
  {
    const auto result = parse_apple_text_stub(basic);
    require(result.valid() && result.documents.size() == 1 && result.documents[0].targets.size() == 3 &&
        result.documents[0].installName == "/usr/lib/libfixture.dylib" && result.documents[0].reexports.empty(),
        "ordinary TBD v4 lost its target/install-name metadata");
    const std::string root{R"(--- !tapi-tbd
tbd-version: 4
targets: [ x86_64-macos, arm64-macos ]
install-name: '/usr/lib/libroot.dylib'
reexported-libraries:
  - targets: [ x86_64-macos, arm64-macos ]
    libraries: [ '/usr/lib/libchild.dylib',
                 '/System/Library/Frameworks/Fixture.framework/Fixture' ]
  - targets: [ arm64-macos ]
    libraries: [ '/usr/lib/libarm.dylib' ]
)"};
    const auto multiple = parse_apple_text_stub(root + basic);
    require(multiple.valid() && multiple.documents.size() == 2 && multiple.documents[0].reexports.size() == 2 &&
        multiple.documents[0].reexports[0].libraries.size() == 2 && multiple.documents[0].reexports[1].targets.size() == 1,
        "embedded documents or architecture-specific reexports were lost");
    const auto json = nlohmann::json::parse(R"({
      "tapi_tbd_version":5,
      "main_library":{
        "target_info":[{"target":"x86_64-macos","min_deployment":"10.15"},{"target":"arm64-macos"}],
        "install_names":[{"name":"/usr/lib/libroot.dylib"}],
        "current_versions":[{"version":"1.2.3"}],"compatibility_versions":[{"version":"1"}],
        "swift_abi":[{"abi":7}],"flags":[{"attributes":["flat_namespace"]}],
        "parent_umbrellas":[{"umbrella":"System"}],"allowable_clients":[{"clients":["fixture"]}],
        "rpaths":[{"paths":["@loader_path/Frameworks"]}],
        "reexported_libraries":[{"names":["/usr/lib/libchild.dylib"]},
          {"targets":["arm64-macos"],"names":["/usr/lib/libarm.dylib"]}],
        "exported_symbols":[{"text":{"global":["_symbol"],"weak":[],"thread_local":[],"objc_class":[],"objc_eh_type":[],"objc_ivar":[]}}],
        "reexported_symbols":[{"targets":["arm64-macos"],"data":{"global":["_reexport"]}}],
        "undefined_symbols":[{"text":{"global":["_undefined"]}}]
      },
      "libraries":[{"target_info":[{"target":"x86_64-macos"},{"target":"arm64-macos"}],
        "install_names":[{"name":"/usr/lib/libchild.dylib"}],"exported_symbols":[{"text":{"global":["_child"]}}]}]
    })");
    const auto v5 = parse_apple_text_stub(json.dump());
    require(v5.valid() && v5.documents.size() == 2 && v5.documents.front().installName == "/usr/lib/libroot.dylib" &&
        v5.documents.front().targets == std::vector<std::string>{"x86_64-macos", "arm64-macos"} &&
        v5.documents.front().reexports.size() == 2 && v5.documents.front().reexports.front().targets == v5.documents.front().targets &&
        v5.documents.front().reexports.back().targets == std::vector<std::string>{"arm64-macos"} &&
        v5.documents.back().installName == "/usr/lib/libchild.dylib", "TBD v5 metadata lost default targets, selected reexports or embedded documents");
    require(parse_apple_text_stub("\xef\xbb\xbf\t\r\n" + json.dump(2)).valid(), "JSON BOM or whitespace was confused with YAML scalar controls");
    for (const auto version : {4, 6, -5})
    { auto bad = json; bad["tapi_tbd_version"] = version; reject(bad.dump(), "tapi_tbd_version"); }
    { auto bad = json; bad["tapi_tbd_version"] = 5.0; reject(bad.dump(), "integer"); }
    for (const auto &field : {std::string{"tapi_tbd_version"}, std::string{"main_library"}})
    { auto bad = json; bad.erase(field); reject(bad.dump(), field); }
    for (const auto &field : {std::string{"target_info"}, std::string{"install_names"}})
    { auto bad = json; bad["main_library"].erase(field); reject(bad.dump(), field); }
    { auto bad = json; bad["hidden_input"] = "/not-authorized"; reject(bad.dump(), "hidden_input"); }
    { auto bad = json; bad["main_library"]["hidden_input"] = "/not-authorized"; reject(bad.dump(), "hidden_input"); }
    { auto bad = json; bad["main_library"]["reexported_libraries"][0]["file"] = "/not-authorized"; reject(bad.dump(), "file"); }
    { auto bad = json; bad["main_library"]["exported_symbols"][0]["text"]["include"] = "/not-authorized"; reject(bad.dump(), "include"); }
    for (const auto control : {'\0', '\n', '\x1b', '\x7f'})
    { auto bad = json; bad["main_library"]["install_names"][0]["name"] = std::string{"/usr/lib/"} + control + "bad"; reject(bad.dump(), "control bytes"); }
    { auto bad = json; bad["main_library"]["install_names"].push_back({{"name", "/different"}}); reject(bad.dump(), "conflicting"); }
    { auto bad = json; bad["main_library"]["reexported_libraries"][0]["targets"] = {"arm64-ios"}; reject(bad.dump(), "metadata"); }
    { auto bad = json; bad["main_library"]["target_info"].push_back({{"target", "arm64-macos"}}); reject(bad.dump(), "duplicate"); }
    { auto bad = json; bad["main_library"]["target_info"] = nlohmann::json::array(); reject(bad.dump(), "target_info"); }
    { auto bad = json; bad["main_library"]["install_names"] = nlohmann::json::array(); reject(bad.dump(), "install_names"); }
    { auto bad = json; bad["libraries"] = nlohmann::json::array(); for (unsigned i = 0; i != 128; ++i) bad["libraries"].push_back(json["libraries"][0]); reject(bad.dump(), "document limit"); }
    reject("{\"tapi_tbd_version\":5,\"tapi_tbd_version\":5}", "duplicate");
    reject(json.dump() + " trailing", "malformed"); reject(json.dump().substr(0, json.dump().size() - 1), "truncated");
    reject("{\"too_deep\":" + std::string(17, '[') + "0" + std::string(17, ']') + "}", "depth");
    { auto bad = json; bad["main_library"]["install_names"][0]["name"] = std::string(16385, 'x'); reject(bad.dump(), "string"); }
    {
      std::string manyKeys{"{"};
      for (unsigned i = 0; i != 65537; ++i) { if (i) manyKeys += ','; manyKeys += '"' + std::to_string(i) + "\":0"; }
      reject(manyKeys + '}', "field limit");
    }
    {
      std::string nodes{"{\"many_nodes\":["};
      for (unsigned i = 0; i != 262145; ++i) nodes += "0,";
      reject(nodes + "0]}", "node limit");
    }
    reject("{\"invalid_unicode\":\"\\ud800\"}", "malformed");
    {
      auto unicode = json; const std::string name{"/usr/lib/lib\xc3\xa9.dylib"};
      unicode["main_library"]["install_names"][0]["name"] = name;
      const auto parsed = parse_apple_text_stub(unicode.dump());
      require(parsed.valid() && parsed.documents.front().installName == name, "JSON SDK names lost their UTF-8 bytes");
    }
    {
      auto owned = json.dump(); const auto parsed = parse_apple_text_stub(owned); owned.assign(owned.size(), 'x');
      require(parsed.valid() && parsed.documents.front().installName == "/usr/lib/libroot.dylib", "JSON metadata retained borrowed input strings");
    }
    const auto analyzeJson = [&] { for (unsigned i = 0; i != 100; ++i) if (!parse_apple_text_stub(json.dump()).valid()) return false; return true; };
    auto jsonLeft = std::async(std::launch::async, analyzeJson), jsonRight = std::async(std::launch::async, analyzeJson);
    require(jsonLeft.get() && jsonRight.get(), "independent JSON text-stub analyses shared mutable state");
    auto crlf = basic;
    for (auto at = crlf.find('\n'); at != crlf.npos; at = crlf.find('\n', at + 2)) crlf.insert(at, "\r");
    require(parse_apple_text_stub(crlf).valid(), "CRLF text-stub metadata was rejected");
    auto quoted = basic; const auto symbol = quoted.find("_fixture");
    quoted.replace(symbol, 8, "'a,b]#''x', \"quote\\\"and\\\\slash\"");
    require(parse_apple_text_stub(quoted).valid(), "quoted symbol data was confused with dependency syntax");
    reject(""); reject("--- !tapi-tbd-v3\narchs: [ arm64 ]\n"); reject("{}");
    auto unsupportedVersion = basic; unsupportedVersion.replace(unsupportedVersion.find("tbd-version: 4") + 13, 1, "5");
    reject(unsupportedVersion, "tbd-version");
    auto unknownField = basic; unknownField.insert(unknownField.find("exports:"), "hidden-input: /outside\n");
    reject(unknownField, "hidden-input");
    auto duplicateField = basic; duplicateField.insert(duplicateField.find("exports:"), "install-name: /other\n");
    reject(duplicateField, "duplicate SDK text-stub field: install-name");
    reject(std::string{"\x1b"} + basic, "control bytes");
    for (const auto replacement : {"5", "[4]", "&anchor 4", "*anchor", "!tag 4", "|", "{value: 4}"})
    {
      auto bad = basic; bad.replace(bad.find("tbd-version: 4") + 13, 1, replacement); reject(bad);
    }
    for (const auto addition : {"unknown: [ file ]\n", "targets: [ arm64-macos ]\n", "install-name: x\n",
        "\ttargets: [ arm64-macos ]\n", "reexported-libraries: [ '/hidden.dylib' ]\n",
        "exports:\n  - targets: [ arm64-macos ]\n    file: /hidden\n"})
    {
      auto bad = basic; bad.insert(bad.find("exports:"), addition); reject(bad);
    }
    for (const auto dependency : {"*alias", "!tag '/hidden.dylib'", "&alias '/hidden.dylib'", "{file: '/hidden'}"})
    {
      auto bad = root; const auto at = bad.find("'/usr/lib/libchild.dylib'");
      bad.replace(at, std::string_view{"'/usr/lib/libchild.dylib'"}.size(), dependency); reject(bad);
    }
    for (const auto suffix : {"[", "[ abc", "[ 'abc", "[ \"abc", "[a,,b]", "[a] hidden", "[a] #comment",
        "[ 'folded\npath' ]", "[ \"folded\npath\" ]", "[ plain\rpath ]"})
    {
      auto bad = basic; const auto at = bad.find("[ _fixture ]"); bad.replace(at, 12, suffix); reject(bad);
    }
    for (const auto control : {'\0', '\t', '\x01', '\x1b', '\x7f'})
    { auto bad = basic; bad.insert(bad.find("_fixture"), 1, control); reject(bad); }
    for (const auto replacement : {"targets: [ arm64-ios ]", "libraries: []", "libraries: [ x ]\n    libraries: [ y ]"})
    {
      auto bad = root; const auto at = bad.find("targets: [ x86_64-macos, arm64-macos ]", bad.find("reexported-libraries:"));
      if (std::string_view{replacement}.starts_with("targets:")) bad.replace(at, 36, replacement);
      else { const auto end = bad.find("\n  - targets:", at); bad.replace(bad.find("    libraries:", at), end - bad.find("    libraries:", at), std::string{"    "} + replacement); }
      reject(bad);
    }
    reject(std::string(4 * 1024 * 1024 + 1, ' '));
    std::string tooMany;
    for (unsigned index = 0; index != 129; ++index) tooMany += basic;
    reject(tooMany);
    auto manyLibraries = root;
    const auto librariesAt = manyLibraries.find("'/usr/lib/libchild.dylib'");
    std::string libraries;
    for (unsigned index = 0; index < 257; ++index)
    { if (index) libraries += ", "; libraries += "'/usr/lib/lib" + std::to_string(index) + ".dylib'"; }
    manyLibraries.replace(librariesAt, std::string_view{"'/usr/lib/libchild.dylib'"}.size(), libraries);
    reject(manyLibraries, "reexport group");
    auto large = basic; std::string symbols;
    for (unsigned index = 0; index < 20000; ++index) symbols += "_symbol" + std::to_string(index) + ",\n               ";
    large.replace(large.find("_fixture"), 8, symbols);
    require(parse_apple_text_stub(large).valid(), "ordinary large multiline SDK symbol table failed bounded parsing");
    const auto owned = [] { auto input = basic; return parse_apple_text_stub(input); }();
    require(owned.valid() && owned.documents[0].installName == "/usr/lib/libfixture.dylib", "returned text-stub metadata borrowed expired source bytes");
    const auto analyze = [&root] {
      for (unsigned index = 0; index < 100; ++index)
        if (!parse_apple_text_stub(root + basic).valid()) return false;
      return true;
    };
    auto first = std::async(std::launch::async, analyze);
    auto second = std::async(std::launch::async, analyze);
    require(first.get() && second.get(), "independent concurrent text-stub analyses shared mutable state");
    std::cout << checks << " bounded SDK text-stub checks passed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
