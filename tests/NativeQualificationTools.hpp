#ifndef VIX_ENGINE_TEST_NATIVE_QUALIFICATION_TOOLS_HPP
#define VIX_ENGINE_TEST_NATIVE_QUALIFICATION_TOOLS_HPP

#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vix/env/Get.hpp>

namespace vix::engine::testing
{
  // Native registrations bind explicit test inputs at execution time. Retain
  // compile-time values for existing external consumers. This does not search
  // PATH, install tools or establish their compatibility or identity.
  inline std::string configured_tool(std::string_view name, std::string_view compiled)
  {
    if (!compiled.empty()) return std::string{compiled};
    if (const auto value = vix::env::get(name)) return value.value();
    return {};
  }

  // Only configuration presence is checked here. The fixture must still
  // validate the selected tools and produced artifacts through Engine.
  // Missing qualification inputs are not evidence of a passing backend.
  inline bool has_tool_configuration(
      std::initializer_list<std::pair<std::string_view, std::string_view>> tools)
  {
    bool complete = true;
    for (const auto &[name, value] : tools)
      if (value.empty())
      {
        std::cerr << "Qualification tool configuration is required: " << name << '\n';
        complete = false;
      }
    return complete;
  }
}

#endif
