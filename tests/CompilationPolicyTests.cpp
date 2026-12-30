#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/NativeLinkOptions.hpp>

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

  assert(std::find(gnu_strict_warning_options.begin(), gnu_strict_warning_options.end(), "-Wformat=2") != gnu_strict_warning_options.end());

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
  assert(!validate_gnu_sanitizer_options(SanitizerMode::AddressUndefined, {"-fsanitize=address,undefined"}));
  assert(validate_gnu_sanitizer_options(SanitizerMode::Address, {"-fsanitize=thread"}) == SanitizerOptionIssue::conflict);
  assert(validate_gnu_sanitizer_options(SanitizerMode::None, {"-fsanitize=address"}) == SanitizerOptionIssue::conflict);
  assert(validate_gnu_sanitizer_options(SanitizerMode::Undefined, {"-fno-sanitize=undefined"}) == SanitizerOptionIssue::conflict);
  assert(validate_gnu_sanitizer_options(SanitizerMode::None, {"-fsanitize="}) == SanitizerOptionIssue::empty);
  assert(validate_gnu_sanitizer_options(SanitizerMode::None, {"-fsanitize=leak"}) == SanitizerOptionIssue::unsupported);
  assert(validate_gnu_sanitizer_options(static_cast<SanitizerMode>(999), {}) == SanitizerOptionIssue::invalid_mode);
  assert(!validate_msvc_sanitizer_options(SanitizerMode::Address, {"/fsanitize=address"}));
  assert(!validate_msvc_sanitizer_options(SanitizerMode::Address, {"-fsanitize=address"}));
  assert(!validate_msvc_sanitizer_options(SanitizerMode::None, {"/W4", "/MD"}));
  assert(validate_msvc_sanitizer_options(SanitizerMode::None, {"/fsanitize=address"}) == SanitizerOptionIssue::conflict);
  assert(validate_msvc_sanitizer_options(SanitizerMode::Address, {"/fsanitize="}) == SanitizerOptionIssue::empty);
  assert(validate_msvc_sanitizer_options(SanitizerMode::Address, {"/fsanitize=address,undefined"}) == SanitizerOptionIssue::unsupported);
  assert(validate_msvc_sanitizer_options(SanitizerMode::Thread, {}) == SanitizerOptionIssue::invalid_mode);
  assert(validate_msvc_sanitizer_options(static_cast<SanitizerMode>(999), {}) == SanitizerOptionIssue::invalid_mode);
  for (const auto &options : std::vector<std::vector<std::string>>{
      {}, {"-Wl,--as-needed"}, {"-Wl,-O1,--as-needed,-z,relro,-z,now"},
      {"-fuse-ld=bfd", "-B", "tools with spaces"}, {"-Btools"}, {"-pthread", "-static-libstdc++"},
      {"-flto", "-flto=thin", "-flto=2"}, {"-g", "-O3"},
      {"-Xlinker", "--undefined", "-Xlinker", "symbol"},
      {"-Wl,--hash-style=gnu,--build-id=sha1"},
      {"-Wl,--start-group,--end-group,--whole-archive,--no-whole-archive"},
      {"-u", "symbol", "-Wl,--defsym=answer=42"}, {"-fsanitize=address,undefined"}})
    assert(!validate_gnu_native_link_options(options));
  for (const auto &options : std::vector<std::vector<std::string>>{
      {"archive.a"}, {"file.o"}, {"@response"}, {"-L", "vendor"}, {"-Lvendor", "-lfoo"},
      {"-Wl,-lfoo"}, {"-Wl,@response"}, {"-Xlinker", "object.o"},
      {"-u", "@response"}, {"-B", "@response"}, {"-Wl,-rpath,@response"},
      {"-Xlinker", "-rpath", "-Xlinker", "@response"},
      {"-Wl,-rpath,$ORIGIN/lib"}, {"-Wl,--rpath-link=vendor"},
      {"-Xlinker", "-rpath", "-Xlinker", "vendor"},
      {"-Wl,--version-script=exports.map"}, {"-T", "script"}, {"-Wl,-T,script"},
      {"-Wl,--plugin=plugin.so"}, {"-Wl,-Map=map.txt"}, {"-o", "other"},
      {"-r"}, {"-shared"}, {"-Wl,-soname,other.so"}, {"-Xlinker"}, {"-B"}, {"-Wl,"},
      {"-Wl,-z"}, {"-Wl,--as-needed,"}, {"-flto=@response"}, {""}, {std::string{"-s\0extra", 8}}})
  {
    const auto issue = validate_gnu_native_link_options(options);
    assert(issue && issue->argument < options.size() && issue->message.find("declare file and library inputs") != std::string::npos);
  }
}
