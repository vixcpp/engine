#include "../src/CompilerIncludeSearch.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message)
  {
    ++checks;
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
  }
}

int main()
{
  using vix::engine::native::detail::compiler_include_search;
  const auto gcc = compiler_include_search(
      "ignoring nonexistent directory \"/toolchain/include-fixed\"\n"
      "#include \"...\" search starts here:\n"
      "#include <...> search starts here:\n"
      " /toolchain/include\n /SDK roots/include\nEnd of search list.\n");
  require(gcc && gcc->directories.size() == 2 && gcc->ignoredDirectories.size() == 1,
      "GCC include and ignored search evidence was lost");
  require(gcc->directories[1].generic_u8string() == u8"/SDK roots/include", "spaces in a search root changed");
  const auto apple = compiler_include_search(
      "#include <...> search starts here:\n /System/Library/Frameworks (framework directory)\nEnd of search list.\n");
  require(apple && apple->directories.front().generic_u8string() == u8"/System/Library/Frameworks",
      "Apple framework evidence was not separated from its directory locator");
  const auto windows = compiler_include_search(
      "#include <...> search starts here:\r\n C:/Program Files/Clang/include\r\nEnd of search list.\r\n");
  require(windows && windows->directories.front().generic_u8string() == u8"C:/Program Files/Clang/include",
      "CRLF or Windows locator bytes changed");
  const auto unicode = compiler_include_search(
      "#include <...> search starts here:\n /source \xCE\xA9/include\nEnd of search list.\n");
  require(unicode && unicode->directories.front().generic_u8string() == u8"/source \u03a9/include",
      "Unicode search-root bytes changed");
  require(!compiler_include_search(""), "empty report was accepted");
  require(!compiler_include_search("unknown report"), "unknown report was accepted");
  require(!compiler_include_search("#include <...> search starts here:\n /include\n"), "truncated search evidence was accepted");
  require(!compiler_include_search("#include <...> search starts here:\n /include\nEnd of search list.\n#include <...> search starts here:\n"),
      "an incomplete subsequent search list was accepted");
  require(!compiler_include_search("ignoring nonexistent directory \"unterminated\n#include <...> search starts here:\nEnd of search list.\n"),
      "malformed ignored-root evidence was accepted");
  require(!compiler_include_search("#include <...> search starts here:\n /include\x1b[31m\nEnd of search list.\n"),
      "terminal control bytes in a search locator were accepted");
  require(!compiler_include_search("#include <...> search starts here:\n " + std::string(4097, 'x') + "\nEnd of search list.\n"),
      "excessive locator length was accepted");
  std::string many{"#include <...> search starts here:\n"};
  for (unsigned index = 0; index < 64; ++index) many += " /include/" + std::to_string(index) + '\n';
  many += "End of search list.\n";
  require(!compiler_include_search(many), "include-root count limit was ignored");
  many.clear();
  for (unsigned index = 0; index < 65; ++index) many += "ignoring nonexistent directory \"/include/" + std::to_string(index) + "\"\n";
  many += "#include <...> search starts here:\nEnd of search list.\n";
  require(!compiler_include_search(many), "ignored-root count limit was ignored");
  require(!compiler_include_search(std::string(1024 * 1024 + 1, 'x')), "report byte limit was ignored");
  std::cout << checks << " compiler include-search evidence checks passed\n";
}
