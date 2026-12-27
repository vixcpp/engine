#include <vix/engine/CompilationPolicy.hpp>

#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

namespace
{
  bool contains(const std::vector<std::string> &options, const std::string &value)
  {
    return std::find(options.begin(), options.end(), value) != options.end();
  }
}

int main()
{
  using namespace vix::engine;

  const auto debug = resolve_gnu_compilation_policy("debug", SanitizerMode::None);
  assert(contains(debug.compileOptions, "-O0"));
  assert(contains(debug.compileOptions, "-g"));
  assert(contains(debug.compileOptions, "-Wall"));
  assert(debug.linkOptions.empty());

  const auto release = resolve_gnu_compilation_policy("release", SanitizerMode::None);
  assert(contains(release.compileOptions, "-O3"));
  assert(contains(release.compileOptions, "-DNDEBUG"));
  assert(release.linkOptions.empty());

  const auto package = resolve_gnu_compilation_policy(
      "release", SanitizerMode::AddressUndefined, DefaultWarningMode::Omitted);
  assert(!contains(package.compileOptions, "-Wall"));
  assert(contains(package.compileOptions, "-fsanitize=address,undefined"));
  assert(contains(package.compileOptions, "-fno-sanitize-recover=all"));
  assert(contains(package.linkOptions, "-fsanitize=address,undefined"));

  const auto thread = resolve_gnu_compilation_policy("debug", SanitizerMode::Thread);
  assert(contains(thread.compileOptions, "-O1"));
  assert(!contains(thread.compileOptions, "-O0"));
  assert(contains(thread.linkOptions, "-fsanitize=thread"));
}
