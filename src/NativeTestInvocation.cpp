#include <vix/engine/NativeTestInvocation.hpp>

namespace vix::engine::native
{
  std::vector<std::string> make_native_test_arguments(
      const TestRegistration &registration, const std::filesystem::path &executable)
  {
    std::vector<std::string> arguments;
    arguments.reserve(registration.runner.size() + 1 + registration.arguments.size());
    arguments.insert(arguments.end(), registration.runner.begin(), registration.runner.end());
    const auto bytes = executable.u8string();
    arguments.emplace_back(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    arguments.insert(arguments.end(), registration.arguments.begin(), registration.arguments.end());
    return arguments;
  }
}
