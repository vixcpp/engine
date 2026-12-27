#ifndef VIX_ENGINE_EXECUTABLE_LOOKUP_HPP
#define VIX_ENGINE_EXECUTABLE_LOOKUP_HPP
#include <vix/engine/ExecutableLookup.hpp>
#include <string_view>
namespace vix::engine::detail
{
  bool is_executable_file(const std::filesystem::path &path);
  inline bool executable_on_path(std::string_view name)
  { return resolve_executable_on_path(std::filesystem::path{name}).has_value(); }
}
#endif
