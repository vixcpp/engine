#include <vix/engine/NativeTestInvocation.hpp>
#include <limits>
#include <stdexcept>

namespace vix::engine::native
{
  namespace
  {
    std::string path_text(const std::filesystem::path &path)
    {
      const auto bytes = path.u8string();
      return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    }
  }
  std::vector<std::string> make_native_test_arguments(
      const TestRegistration &registration, const std::filesystem::path &executable)
  {
    if (!registration.artifactArguments.empty())
      throw std::invalid_argument("test artifact arguments require resolved artifact bindings");
    std::vector<std::string> arguments;
    arguments.reserve(registration.runner.size() + 1 + registration.arguments.size());
    arguments.insert(arguments.end(), registration.runner.begin(), registration.runner.end());
    arguments.push_back(path_text(executable));
    arguments.insert(arguments.end(), registration.arguments.begin(), registration.arguments.end());
    return arguments;
  }

  NativeTestInvocation resolve_native_test_invocation(const TestRegistration &registration,
      const std::filesystem::path &executable, const std::map<std::string, std::filesystem::path> &artifacts)
  {
    NativeTestInvocation result;
    const auto fail = [&](std::string issue) {
      result.arguments.clear(); result.issue = std::move(issue); return result;
    };
    if (registration.kind != NativeTestKind::run)
      return fail("only run tests have program argument invocations");
    if (registration.artifactArguments.size() > 256 ||
        registration.arguments.size() > std::numeric_limits<std::size_t>::max() - registration.artifactArguments.size())
      return fail("test artifact arguments exceed their binding budget");
    const auto size = registration.arguments.size() + registration.artifactArguments.size();
    if (executable.empty() || executable.native().size() > 65536)
      return fail("test executable path must be nonempty and at most 64 KiB");
    std::string program;
    try { program = path_text(executable); }
    catch (const std::filesystem::filesystem_error &) { return fail("test executable path cannot be represented as UTF-8"); }
    if (program.size() > 65536 || program.find('\0') != std::string::npos)
      return fail("test executable path must be NUL-free and at most 64 KiB in UTF-8");
    std::size_t boundBytes = 0;
    std::map<std::uint32_t, std::string> bound;
    for (const auto &reference : registration.artifactArguments)
    {
      if (reference.position >= size || bound.contains(reference.position))
        return fail("test artifact argument positions must be distinct and within the final program argument list");
      const auto found = artifacts.find(reference.target);
      if (reference.target.empty() || reference.target.find('\0') != std::string::npos || found == artifacts.end() || found->second.empty())
        return fail("test artifact argument has no built artifact binding: " + reference.target);
      if (found->second.native().size() > 65536)
        return fail("test artifact argument path exceeds 64 KiB");
      std::string path;
      try { path = path_text(found->second); }
      catch (const std::filesystem::filesystem_error &) { return fail("test artifact argument path cannot be represented as UTF-8"); }
      if (path.find('\0') != std::string::npos) return fail("test artifact argument path contains NUL");
      if (path.size() > 65536 || path.size() > 1024 * 1024 - boundBytes)
        return fail("test artifact argument paths exceed their 64 KiB per-path or 1 MiB total binding budget");
      boundBytes += path.size();
      bound.emplace(reference.position, std::move(path));
    }
    result.arguments = registration.runner;
    result.arguments.push_back(std::move(program));
    auto literal = registration.arguments.begin();
    auto reference = bound.begin();
    for (std::size_t index = 0; index < size; ++index)
      if (reference != bound.end() && reference->first == index)
      { result.arguments.push_back(std::move(reference->second)); ++reference; }
      else result.arguments.push_back(*literal++);
    return result;
  }
}
