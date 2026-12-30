#ifndef VIX_ENGINE_TEST_ANDROID_QUALIFICATION_ARGUMENTS_HPP
#define VIX_ENGINE_TEST_ANDROID_QUALIFICATION_ARGUMENTS_HPP

#include <vix/env/Get.hpp>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vix::engine::testing
{
  // Bind an explicitly requested test environment value to the existing NDK
  // argument. This neither discovers nor provisions a toolchain. The fixture
  // retains responsibility for validating the directory and every produced
  // artifact through Engine. Caller-owned storage keeps argv valid until exit.
  inline bool bind_android_qualification_arguments(int argc, char **&argv,
      std::vector<std::string> &storage, std::vector<char *> &pointers)
  {
    if (argc < 2 || !argv || !argv[1] || std::string_view{argv[1]} != "--native-toolchain") return true;
    const auto selected = vix::env::get("VIX_ENGINE_TEST_ANDROID_TOOLCHAIN");
    if (!selected || selected.value().empty())
    {
      std::cerr << "Qualification tool configuration is required: VIX_ENGINE_TEST_ANDROID_TOOLCHAIN\n";
      return false;
    }
    std::vector<std::string> resolved;
    resolved.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index)
      resolved.emplace_back(index == 1 ? selected.value() : std::string{argv[index]});
    storage = std::move(resolved);
    pointers.clear();
    pointers.reserve(storage.size() + 1);
    for (auto &argument : storage) pointers.push_back(argument.data());
    pointers.push_back(nullptr);
    argv = pointers.data();
    return true;
  }
}

#endif
