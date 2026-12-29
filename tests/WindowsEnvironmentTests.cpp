#include "../src/WindowsEnvironment.hpp"
#include <cstdio>
#include <cwchar>
#include <stdexcept>

namespace
{
  using namespace vix::engine::detail;
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  std::vector<std::wstring> entries(const WindowsEnvironmentBlock &block)
  {
    require(block.issue.empty(), block.issue.c_str());
    require(block.text.size() >= 2 && block.text.back() == L'\0' &&
            block.text[block.text.size() - 2] == L'\0', "explicit environment lacks its double NUL");
    std::vector<std::wstring> result;
    for (const wchar_t *item = block.text.c_str(); *item; item += std::wcslen(item) + 1) result.emplace_back(item);
    return result;
  }
  struct Restore
  {
    std::wstring name, value;
    bool present{};
    explicit Restore(std::wstring key) : name(std::move(key))
    {
      SetLastError(ERROR_SUCCESS);
      const auto size = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
      present = size != 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
      if (size)
      {
        value.resize(size);
        const auto read = GetEnvironmentVariableW(name.c_str(), value.data(), size);
        require(read < size, "cannot capture native environment fixture"); value.resize(read);
      }
    }
    ~Restore() { SetEnvironmentVariableW(name.c_str(), present ? value.c_str() : nullptr); }
  };
  void child(const std::wstring &block)
  {
    std::wstring self(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
    require(size && size < self.size(), "cannot locate native environment fixture"); self.resize(size);
    std::wstring command = L"\"" + self + L"\" --child";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    // CreateProcessW consumes an environment buffer but does not mutate it.
    auto environment = block;
    require(CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_UNICODE_ENVIRONMENT, environment.data(), nullptr, &startup, &process) != 0,
            "cannot start isolated Windows environment child");
    const auto waited = WaitForSingleObject(process.hProcess, 10000);
    if (waited != WAIT_OBJECT_0) { TerminateProcess(process.hProcess, 90); WaitForSingleObject(process.hProcess, 1000); }
    DWORD code = 91;
    const auto read = GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    require(waited == WAIT_OBJECT_0 && read && code == 41, "child did not receive the exact Unicode environment");
  }
}

int main(int argc, char **)
{
  if (argc > 1)
  {
    wchar_t value[128]{};
    const auto size = GetEnvironmentVariableW(L"VIX_ENV_\u039b", value, 128);
    return size && size < 128 && std::wstring_view{value, size} == L"SDK \u4e2d" ? 41 : 42;
  }
  try
  {
    require(make_windows_environment_block({}, true).text.empty(), "ordinary inheritance copied an environment unnecessarily");
    require(entries(make_windows_environment_block({}, false)).empty(), "closed empty environment inherited values");
    require(windows_environment_name_equal("vix_env_\xce\xbb", "VIX_ENV_\xce\x9b"), "Windows Unicode key equivalence was lost");
    require(!windows_environment_name_equal("A", "A1"), "prefix keys compared equal");
    const std::vector<std::pair<std::string, std::string>> values{
        {"b", "first"}, {"A1", "one"}, {"A", "zero"}, {"B", "last"},
        {"vix_env_\xce\xbb", "old"}, {"VIX_ENV_\xce\x9b", "SDK \xe4\xb8\xad"}};
    const auto closed = make_windows_environment_block(values, false);
    const auto sorted = entries(closed);
    require(sorted == std::vector<std::wstring>{L"A=zero", L"A1=one", L"b=last", L"vix_env_\u03bb=SDK \u4e2d"},
            "environment was not sorted by Unicode-insensitive key or lost an override");
    child(closed.text);
    Restore restore{L"VIX_ENV_\u03bb"};
    require(SetEnvironmentVariableW(restore.name.c_str(), L"inherited") != 0, "cannot set inherited environment fixture");
    const auto inherited = entries(make_windows_environment_block({{"VIX_ENV_\xce\x9b", "override"}}, true));
    std::size_t matches = 0;
    for (const auto &entry : inherited)
      if (entry.starts_with(L"VIX_ENV_\u03bb=") || entry.starts_with(L"VIX_ENV_\u039b="))
      { ++matches; require(entry.substr(entry.find(L'=') + 1) == L"override", "inherited Unicode override lost its value"); }
    require(matches == 1, "Unicode-equivalent inherited environment keys were duplicated");
    for (const auto &bad : std::vector<std::pair<std::string, std::string>>{
        {"", "value"}, {"A=B", "value"}, {std::string{"A\0B", 3}, "value"},
        {"bad_\xff", "value"}, {"valid", "bad_\xff"}, {"valid", std::string{"a\0b", 3}},
        {std::string(32768, 'x'), "value"}, {"valid", std::string(1024 * 1024, 'x')}})
    {
      const auto rejected = make_windows_environment_block({bad}, false);
      require(!rejected.issue.empty() && rejected.text.empty(), "invalid or oversized environment was executable");
    }
    std::puts("Windows Unicode environment sorting, inheritance, isolation, limits and child execution passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
