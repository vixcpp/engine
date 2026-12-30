#include <vix/engine/BootstrapLauncher.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/Process.hpp>
#include "MsvcArgumentFile.hpp"
#include "NativeEnvironmentValue.hpp"

#include <chrono>
#include <fstream>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    constexpr std::uintmax_t maximumFileBytes = 256ULL * 1024 * 1024;
    constexpr std::uintmax_t maximumInputBytes = 2ULL * 1024 * 1024 * 1024;
    bool cancelled(void *scope) noexcept
    { return static_cast<InterruptionScope *>(scope)->signal() != 0; }

    bool inside(const fs::path &path, const fs::path &root)
    {
      const auto relative = path.lexically_relative(root);
      if (relative.empty() || relative.is_absolute()) return path == root;
      for (const auto &part : relative) if (part == "..") return false;
      return true;
    }

    void verify(const Plan &plan, const fs::path &source, const fs::path &operation)
    {
      std::uintmax_t total = 0;
      for (const auto &input : plan.inputs)
      {
        const auto path = path_from_utf8(expand(input.path, source, operation));
        if (input.path.starts_with("@source@/") && !inside(fs::canonical(path), source))
          throw std::runtime_error("bootstrap source input escapes its declared root");
        const auto size = fs::file_size(path);
        if (size > maximumFileBytes || size > maximumInputBytes - total)
          throw std::runtime_error("bootstrap input exceeds its byte budget");
        total += size;
        const auto hash = sha256_file_bounded(path, maximumFileBytes);
        if (!hash || *hash != input.sha256) throw std::runtime_error("bootstrap input identity mismatch: " + input.path);
      }
      DirectoryBudget budget;
      for (const auto &directory : plan.directories)
      {
        const auto path = path_from_utf8(expand(directory.path, source, operation));
        if (directory.path.starts_with("@source@") && !inside(fs::canonical(path), source))
          throw std::runtime_error("bootstrap namespace escapes its declared source root");
        const auto hash = directory_identity(path, &budget);
        if (!hash || *hash != directory.sha256) throw std::runtime_error("bootstrap include namespace changed: " + directory.path);
      }
      for (const auto &variable : plan.environment)
        if (native::detail::inherited_environment_identity(variable.path) != variable.sha256)
          throw std::runtime_error("bootstrap inherited tool environment changed: " + variable.path);
    }
  }

  LaunchResult launch(const Plan &plan, const fs::path &sourceRoot, const fs::path &stateRoot)
  {
    LaunchResult result;
    const auto fail = [&](std::string issue) { result.artifacts.clear(); result.issue = std::move(issue); return result; };
    if (const auto issue = validate(plan); !issue.empty()) return fail(issue);
    InterruptionScope signals(true);
    if (!signals.valid()) return fail("cannot own bootstrap interruption policy");
    try
    {
      const auto source = fs::canonical(sourceRoot);
      if (!fs::is_directory(source)) return fail("bootstrap source root is not a directory");
      if (inside(fs::weakly_canonical(fs::absolute(stateRoot)), source))
        return fail("bootstrap state must be outside the immutable source root");
      fs::create_directories(stateRoot);
      const auto state = fs::canonical(stateRoot);
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto path = state / ("bootstrap-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(path)) { result.operation = path; break; }
      }
      if (result.operation.empty()) return fail("cannot create private bootstrap operation");
      fs::permissions(result.operation, fs::perms::owner_all, fs::perm_options::replace);
      verify(plan, source, result.operation);
      for (const auto &step : plan.steps)
      {
        if (signals.signal()) { result.cancelled = true; return fail("bootstrap interrupted"); }
        process::Command command;
        for (const auto &argument : step.arguments) command.argv.push_back(expand(argument, source, result.operation));
        command.workingDirectory = path_from_utf8(expand(step.directory, source, result.operation));
        if (!inside(fs::canonical(command.workingDirectory), source)) return fail("bootstrap working directory escapes source root");
        for (const auto &[name, value] : step.environment)
          command.environment.emplace_back(name, expand(value, source, result.operation));
        command.inheritEnvironment = step.inheritEnvironment;
        for (const auto &output : step.outputs) fs::create_directories((result.operation / path_from_utf8(output)).parent_path());
        detail::MsvcArgumentFile arguments(command, step.msvcArgumentFile);
        if (!arguments.issue().empty()) return fail(arguments.issue());
        process::ObservationOptions observation;
        observation.ownProcessGroup = true;
        observation.retireDescendantsOnExit = true;
        observation.stopContext = &signals; observation.pollStop = &cancelled;
        observation.retainedBytes = 1024 * 1024;
        const auto ran = process::observe(command, observation);
        if (signals.signal() || ran.interrupted)
        { result.cancelled = true; return fail("bootstrap interrupted"); }
        if (!arguments.validate()) return fail("bootstrap MSVC argument transport changed");
        if (!ran.started || ran.exitCode != 0 || ran.terminatingSignal || !ran.captureComplete || !ran.evidenceComplete)
          return fail("bootstrap step failed: " + step.id + ": " + ran.errorMessage + "\n" + ran.stdoutEvidence + ran.stderrEvidence);
        for (const auto &output : step.outputs)
        {
          const auto path = result.operation / path_from_utf8(output);
          if (fs::symlink_status(path).type() != fs::file_type::regular || !inside(fs::canonical(path), result.operation) ||
              !sha256_file_bounded(path, maximumFileBytes)) return fail("bootstrap step did not produce its complete declared outputs: " + step.id);
        }
      }
      verify(plan, source, result.operation);
      if (signals.signal()) { result.cancelled = true; return fail("bootstrap interrupted before completion"); }
      std::string issue;
      const auto encoded = encode(plan, issue);
      if (!encoded) return fail(issue);
      std::string receipt = "VIX-BOOTSTRAP-COMPLETE\n1\n" + sha256_hex(*encoded) + "\n";
      for (const auto &artifact : plan.artifacts)
      {
        const auto path = result.operation / path_from_utf8(artifact);
        const auto hash = sha256_file_bounded(path, maximumFileBytes);
        if (!hash) return fail("cannot identify completed bootstrap artifact");
        receipt += *hash + " " + artifact + "\n"; result.artifacts.push_back(path);
      }
      const auto temporary = result.operation / ".bootstrap-complete.tmp";
      std::ofstream stream(temporary, std::ios::binary);
      stream << receipt; stream.close();
      if (!stream) return fail("cannot write complete bootstrap receipt");
      if (signals.signal()) { result.cancelled = true; return fail("bootstrap interrupted before completion publication"); }
      fs::rename(temporary, result.operation / ".bootstrap-complete");
      result.succeeded = true;
      return result;
    }
    catch (const std::exception &error) { return fail(error.what()); }
  }
}
