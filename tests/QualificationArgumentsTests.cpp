#include "AndroidQualificationArguments.hpp"
#include "NativeQualificationTools.hpp"
#include "EnvGuard.hpp"

#include <stdexcept>

namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
}

int main()
{
  try
  {
    vix::engine::tests::EnvGuard selected("VIX_ENGINE_TEST_ANDROID_TOOLCHAIN");
    selected.unset();
    char program[] = "qualification";
    char marker[] = "--native-toolchain";
    char prefix[] = "aarch64-linux-android21";
    char mode[] = "--ipo";
    char *original[] = {program, marker, prefix, mode, nullptr};
    char **arguments = original;
    std::vector<std::string> storage;
    std::vector<char *> pointers;
    require(!vix::engine::testing::bind_android_qualification_arguments(4, arguments, storage, pointers) &&
            arguments == original && storage.empty(), "missing test configuration fabricated an NDK argument");
    const std::string path = "/explicit tool chain/\xcf\x80";
    selected.set(path);
    require(vix::engine::testing::bind_android_qualification_arguments(4, arguments, storage, pointers),
            "explicit test configuration was rejected");
    selected.unset();
    require(arguments != original && std::string_view{arguments[0]} == program &&
            std::string_view{arguments[1]} == path && std::string_view{arguments[2]} == prefix &&
            std::string_view{arguments[3]} == mode && arguments[4] == nullptr,
            "bound argument ownership, order, encoding or termination was lost");
    char direct[] = "/existing explicit argument";
    char *directArguments[] = {program, direct, nullptr};
    arguments = directArguments;
    require(vix::engine::testing::bind_android_qualification_arguments(2, arguments, storage, pointers) &&
            arguments == directArguments, "existing CMake/direct invocation was rewritten");
    require(!vix::engine::testing::has_tool_configuration({{"missing", ""}}) &&
            vix::engine::testing::has_tool_configuration({{"provided", "explicit value"}}),
            "configuration presence was treated as an executed or missing backend");
    vix::engine::tests::EnvGuard configured("VIX_ENGINE_TEST_EXPLICIT_TOOL");
    configured.unset();
    require(vix::engine::testing::configured_tool("VIX_ENGINE_TEST_EXPLICIT_TOOL", "").empty(),
            "missing explicit tool configuration invented a PATH fallback");
    configured.set(path);
    require(vix::engine::testing::configured_tool("VIX_ENGINE_TEST_EXPLICIT_TOOL", "") == path,
            "native fixture configuration lost its owned path or encoding");
    require(vix::engine::testing::configured_tool("VIX_ENGINE_TEST_EXPLICIT_TOOL", "compiled fixture") == "compiled fixture",
            "native configuration replaced an existing external consumer's explicit tool input");
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
