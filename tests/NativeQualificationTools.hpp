#ifndef VIX_ENGINE_TEST_NATIVE_QUALIFICATION_TOOLS_HPP
#define VIX_ENGINE_TEST_NATIVE_QUALIFICATION_TOOLS_HPP

#include <initializer_list>
#include <iostream>
#include <string_view>
#include <utility>

namespace vix::engine::testing
{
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
