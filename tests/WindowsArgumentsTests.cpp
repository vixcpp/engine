#include "../src/WindowsArguments.hpp"
#include "../src/MsvcNativeArguments.hpp"
#include <iostream>
#include <stdexcept>

namespace d = vix::engine::detail;
namespace n = vix::engine::native::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string utf8(std::u8string_view value) { return {value.begin(), value.end()}; }
}
int main()
{
  try
  {
    for (const auto &[input, expected] : std::vector<std::pair<std::string, std::vector<std::string>>>{
        {R"("a b c" d e)", {"a b c", "d", "e"}},
        {R"("ab\"c" "\\" d)", {"ab\"c", "\\", "d"}},
        {R"(a\\\b d"e f"g h)", {R"(a\\\b)", "de fg", "h"}},
        {R"(a\\\"b c d)", {R"(a\"b)", "c", "d"}},
        {R"(a\\\\"b c" d e)", {R"(a\\b c)", "d", "e"}},
        {R"(a"b"" c"d)", {"ab\" cd"}},
        {R"('literal' ^ & | %PATH% $HOME `literal`)", {"'literal'", "^", "&", "|", "%PATH%", "$HOME", "`literal`"}},
        {R"("" trailing\)", {"", "trailing\\"}},
        {" \t ", {}}, {"", {}}})
      require(d::parse_windows_arguments(input) == std::optional{expected}, "Windows argument boundaries or literal bytes changed");
    const auto unicode = utf8(u8"/I\"C:\\space \\path\\\u76ee\u5f55\" /DNAME=\"\u00e9 text\"");
    const auto parsed = d::parse_windows_arguments(unicode);
    require(parsed && *parsed == std::vector<std::string>{utf8(u8"/IC:\\space \\path\\\u76ee\u5f55"), utf8(u8"/DNAME=\u00e9 text")},
        "UTF-8 Windows arguments lost Unicode, spaces or native separators");
    for (const auto &invalid : std::vector<std::string>{"\"unfinished", "a\"b", "line\nnext", "line\rnext", std::string{"a\0b", 3},
        "\x7f", "\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xe2\x82", "\x80"})
      require(!d::parse_windows_arguments(invalid), "malformed quoting, UTF-8 or control characters became executable arguments");
    require(!d::parse_windows_arguments("a b", 10, 1) && !d::parse_windows_arguments("abc", 2) &&
        !d::parse_windows_arguments("", 0) && !d::parse_windows_arguments("", 32768), "Windows argument resource limits were ignored");
    const auto supplementary = utf8(u8"\U0001f642");
    require(d::parse_windows_arguments(supplementary, 2).has_value() && !d::parse_windows_arguments(supplementary, 1),
        "supplementary Unicode character was not counted as two UTF-16 units");
    std::string nonAscii;
    for (unsigned index = 0; index < 1024; ++index) nonAscii += utf8(u8"\u00e9");
    require(d::parse_windows_arguments(nonAscii, 1024).has_value() && !d::parse_windows_arguments(nonAscii + "x", 1024),
        "MSVC's character limit was incorrectly imposed on UTF-8 byte length");
    auto input = std::string{"/I\"space directory\" /DVALUE#1#2 /DNDEBUG#0"};
    const auto owner = std::filesystem::temp_directory_path();
    const auto environment = n::resolve_msvc_environment_arguments(input, owner);
    require(environment.issue.empty() && environment.includeDirectories == std::vector<std::filesystem::path>{owner / "space directory"} &&
        environment.definitions == std::vector<std::string>{"VALUE=1#2", "NDEBUG=0"} && environment.requirements.assertions == false,
        "MSVC environment options lost first-number-sign semantics, owner paths or compile requirements");
    input.assign(input.size(), 'x');
    require(environment.definitions.front() == "VALUE=1#2", "MSVC environment interpretation borrows caller text");
    // The production process encoder and the independent lexer must preserve
    // empty values, embedded quotes and all runs of trailing backslashes.
    for (unsigned length = 0; length <= 4; ++length)
    {
      unsigned combinations = 1;
      for (unsigned index = 0; index < length; ++index) combinations *= 5;
      for (unsigned combination = 0; combination < combinations; ++combination)
      {
        std::string value; auto remaining = combination;
        constexpr char alphabet[]{'a', ' ', '\t', '"', '\\'};
        for (unsigned index = 0; index < length; ++index)
        { value.push_back(alphabet[remaining % 5]); remaining /= 5; }
        const auto quoted = d::quote_windows_argument<char>(value);
        require(quoted && d::parse_windows_arguments(*quoted) == std::optional{std::vector<std::string>{value}},
            "Windows process quoting changed an argument's bytes or boundaries");
      }
    }
    require(d::quote_windows_argument<char16_t>(u"space \u00e9\\") == std::optional{std::u16string{u"\"space \u00e9\\\\\""}},
        "native UTF-16 process quoting changed Unicode or a trailing separator");
    require(!d::quote_windows_argument<char16_t>(std::u16string(32767, u'x')),
        "Windows process argument formatter exceeded its native resource limit");
    require(d::quote_windows_argument<char>("line\r\nnext") == std::optional{std::string{"\"line\r\nnext\""}},
        "ordinary program argument line breaks were discarded by compiler-environment restrictions");
    for (const auto *unsupported : {"/Foescape.obj", "/Fepayload.exe", "/FIunknown.h", "@opaque.rsp", "/link user.lib", "other.cpp", "\"\""})
      require(!n::resolve_msvc_environment_arguments(unsupported, owner).issue.empty(), "opaque source/output controls bypassed the MSVC environment admission contract");
#ifdef _WIN32
    require(!n::resolve_msvc_native_compiler_arguments({"/ID:relative"}, owner).issue.empty(),
        "drive-relative include path escaped its explicit owner context");
#endif
    std::cout << checks << " Windows/MSVC argument contracts passed; no shell or compiler executed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
