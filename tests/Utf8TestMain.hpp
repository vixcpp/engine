#ifndef VIX_ENGINE_UTF8_TEST_MAIN_HPP
#define VIX_ENGINE_UTF8_TEST_MAIN_HPP
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

inline std::filesystem::path engine_test_argument_path(std::string_view value)
{ return std::filesystem::path{std::u8string{value.begin(), value.end()}}; }

int engine_test_main(int argc, char **argv);
#ifdef _WIN32
// The child-process API supplies a Unicode Windows command line. Do not let
// the fixture's CRT narrow argv convert its deliberately non-ASCII paths
// through the current ANSI code page before the contract is tested.
int wmain(int argc, wchar_t **argv)
{
  try
  {
    std::vector<std::string> owned;
    for (int index = 0; index < argc; ++index)
    {
      const auto bytes = std::filesystem::path{argv[index]}.u8string();
      owned.emplace_back(bytes.begin(), bytes.end());
    }
    std::vector<char *> arguments;
    for (auto &argument : owned) arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    return engine_test_main(argc, arguments.data());
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
#else
int main(int argc, char **argv) { return engine_test_main(argc, argv); }
#endif
#endif
