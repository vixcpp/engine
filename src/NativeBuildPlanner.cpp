#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include "NativeLinkInputPublication.hpp"
#include "NativeObservationMerge.hpp"
#include "PublicationInputAliases.hpp"
#include "NativeArtifactNaming.hpp"
#include "NativePlatformEnvironment.hpp"
#include "NativeArchiver.hpp"
#include "NativeLinker.hpp"
#include "NativeEnvironmentValue.hpp"
#include <vix/engine/NativeLinkInputs.hpp>
#include "MsvcNativeLinkCommand.hpp"
#include "MsvcNativeLinkInputs.hpp"
#include "MsvcCompilerProbe.hpp"
#include "NativeArchiveCommand.hpp"
#include "MsvcNativeEnvironment.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include "NativePathDefinitions.hpp"
#include "IncludeNamespace.hpp"
#include "ArtifactPublicationPaths.hpp"
#include "NativeImportedRuntime.hpp"
#include "NativePreparedLibraryProjection.hpp"
#include "NativeSdkProjectProjection.hpp"
#include "PhysicalPath.hpp"
#include <vix/engine/NativeGeneration.hpp>
#include "GeneratedFilesOperation.hpp"
#include "NativeCompilerArguments.hpp"
#include "NativeSystemRequirements.hpp"
#include "NativeMacroDefinition.hpp"
#include "CompilerProbeInputs.hpp"

#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include "NativeCompileRequirements.hpp"
#include "NativeLtoTools.hpp"
#include "NativeDriverLinkInputs.hpp"
#include "GnuNativeCompileCommand.hpp"
#include "ConfiguredHeaderTemplate.hpp"
#include "FileReplacement.hpp"
#include <vix/engine/NativeUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/env/Get.hpp>
#include <vix/env/GetOr.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#ifdef VIX_INPUT_FINGERPRINT_METRICS
#include <cstdio>
#endif
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <tuple>

namespace vix::engine::native
{
  namespace fs = std::filesystem;
  namespace
  {
    std::atomic<unsigned long long> operationCounter{0};

#ifdef VIX_INPUT_FINGERPRINT_METRICS
    struct NativePlanningMetrics
    {
      std::atomic<std::uint64_t> includeIdentityRequests{0};
      std::atomic<std::uint64_t> dependencyMatchRequests{0};
      std::atomic<std::uint64_t> olderThanRequests{0};
      std::atomic<std::uint64_t> candidateDirectoryRequests{0};
      std::atomic<std::uint64_t> includeIdentityNs{0};
      std::atomic<std::uint64_t> dependencyMatchNs{0};
      std::atomic<std::uint64_t> olderThanNs{0};
      std::atomic<std::uint64_t> candidateDirectoryNs{0};
      std::atomic<std::uint64_t> planNs{0};

      ~NativePlanningMetrics()
      {
        std::fprintf(stderr,
            "NATIVE_PLANNING_METRICS include_identity_requests=%llu "
            "dependency_match_requests=%llu older_than_requests=%llu "
            "candidate_directory_requests=%llu include_identity_ns=%llu "
            "dependency_match_ns=%llu older_than_ns=%llu "
            "candidate_directory_ns=%llu plan_ns=%llu\n",
            static_cast<unsigned long long>(includeIdentityRequests.load()),
            static_cast<unsigned long long>(dependencyMatchRequests.load()),
            static_cast<unsigned long long>(olderThanRequests.load()),
            static_cast<unsigned long long>(candidateDirectoryRequests.load()),
            static_cast<unsigned long long>(includeIdentityNs.load()),
            static_cast<unsigned long long>(dependencyMatchNs.load()),
            static_cast<unsigned long long>(olderThanNs.load()),
            static_cast<unsigned long long>(candidateDirectoryNs.load()),
            static_cast<unsigned long long>(planNs.load()));
      }
    };

    NativePlanningMetrics &planning_metrics()
    {
      static NativePlanningMetrics metrics;
      return metrics;
    }

    class NativePlanTimer
    {
    public:
      explicit NativePlanTimer(std::atomic<std::uint64_t> &counter)
          : counter_(counter), started_(std::chrono::steady_clock::now()) {}
      ~NativePlanTimer()
      {
        counter_.fetch_add(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started_).count()),
            std::memory_order_relaxed);
      }
    private:
      std::atomic<std::uint64_t> &counter_;
      std::chrono::steady_clock::time_point started_;
    };

#define VIX_PLAN_COUNT(field) planning_metrics().field.fetch_add(1, std::memory_order_relaxed)
#define VIX_PLAN_CONCAT_IMPL(a, b) a##b
#define VIX_PLAN_CONCAT(a, b) VIX_PLAN_CONCAT_IMPL(a, b)
#define VIX_PLAN_TIMER(field) NativePlanTimer VIX_PLAN_CONCAT(vixPlanTimer, __LINE__){planning_metrics().field}
#else
#define VIX_PLAN_COUNT(field) ((void)0)
#define VIX_PLAN_TIMER(field) ((void)0)
#endif

    std::string command_hash(const std::vector<std::string> &argv)
    {
      std::string material;
      for (const auto &part : argv)
      {
        material += std::to_string(part.size());
        material.push_back(':');
        material += part;
        material.push_back('\n');
      }
      return sha256_hex(material);
    }

    std::string include_directory_identity(const std::vector<fs::path> &paths,
        detail::IncludeNamespaceSession &names)
    {
      VIX_PLAN_COUNT(includeIdentityRequests);
      VIX_PLAN_TIMER(includeIdentityNs);
      std::string material{"native-include-search-v2\n"};
      for (const auto &path : paths)
      {
        const auto identity = names.identity(path);
        if (!identity) return {};
        const auto encoded = path.generic_u8string();
        material += std::to_string(encoded.size()) + ":";
        material.append(encoded.begin(), encoded.end());
        material += ":" + *identity + "\n";
      }
      return sha256_hex(material);
    }

    bool namespace_observations_match(const std::shared_ptr<const std::map<fs::path, std::string>> &observed,
        InputFingerprintSession &inputs, std::string &diagnostic, std::string_view subject = "native include search path")
    {
      if (!observed) return true;
      for (const auto &[path, expected] : *observed)
      {
        const auto actual = inputs.file_observation_identity(path, !vix::engine::detail::is_native_file_binding_identity(expected));
        if (!actual || *actual != expected)
        { diagnostic = std::string{subject} + " changed after observation: " + detail::native_command_path(path); return false; }
      }
      return true;
    }

    std::string compiler_environment_identity(std::string_view compiler,
        const process::ObservationOptions *observation, const fs::path &workingDirectory,
        const NativeToolchainEnvironment *environment, InputFingerprintSession *fingerprints,
        std::map<fs::path, std::string> *toolObservations, std::string_view compilerTarget, const fs::path &sysroot,
        std::string_view compilerFamily)
    {
      std::string material;
      for (const auto name : detail::shared_tool_environment)
      {
        if (compilerFamily == "msvc" && std::string_view{name} != "PATH" && std::string_view{name} != "AR") continue;
        const auto value = native_environment_value(environment, name);
        material += name;
        material.push_back('=');
        if (value)
          material += value.value();
        material.push_back('\n');
      }
      if (const auto linkFlags = native_environment_value(environment, "LDFLAGS");
          linkFlags && !linkFlags.value().empty())
        material += std::string{"LDFLAGS="} + linkFlags.value() + "\n";
      for (const auto name : detail::native_platform_tool_environment(compilerTarget))
      {
        const auto value = native_environment_value(environment, name);
        material += std::string{name} + ':' + (value ? std::to_string(value->size()) + ':' + *value : "absent") + '\n';
      }
      const auto archiver = detail::resolve_native_archiver(compiler, compilerTarget, workingDirectory, environment, compilerFamily);
      material += "archiver_file=" + (archiver ? vix::engine::executable_file_identity(
          vix::engine::detail::tool_identity_path_text(*archiver), workingDirectory, environment, fingerprints, toolObservations) : "unresolved-archiver") + "\n";
      if (compilerFamily == "msvc")
      {
        const auto bytes = std::u8string{compiler.begin(), compiler.end()};
        const auto selected = detail::resolve_native_msvc_linker(fs::path{bytes}, compilerTarget, workingDirectory, environment, compilerFamily);
        if (!selected) return material + "linker_file=unresolved-native-msvc-linker\n";
        material += "linker_file=" + vix::engine::linker_file_identity(vix::engine::detail::tool_identity_path_text(*selected), {}, {},
            observation, workingDirectory, environment, fingerprints, toolObservations, false, compilerTarget,
            LinkerIdentityEvidence::selected_program) + "\n";
        InputFingerprintSession local; auto &inputs = fingerprints ? *fingerprints : local;
        const auto programs = detail::observe_msvc_linker_programs(*selected, inputs, false);
        if (!programs.valid()) return material + "linker_programs=unresolved:" + programs.issue + "\n";
        if (toolObservations)
          for (const auto &[path, expected] : programs.observations)
          {
            const auto [existing, inserted] = toolObservations->emplace(path, expected);
            if (!inserted && existing->second != expected)
            {
              const bool oldFollow = !vix::engine::detail::is_native_file_binding_identity(existing->second);
              const bool newFollow = !vix::engine::detail::is_native_file_binding_identity(expected);
              if (oldFollow == newFollow || inputs.file_observation_identity(path, oldFollow) != existing->second)
                return material + "linker_programs=unresolved:tool binding changed\n";
              if (newFollow) existing->second = expected;
            }
          }
        return material + "linker_programs=" + programs.identity + "\n";
      }
      std::string linker;
      std::vector<std::string> linkOptions;
      if (const auto flags = native_environment_value(environment, "LDFLAGS"); flags && !flags.value().empty())
      {
        linkOptions = vix::engine::split_compile_command(flags.value());
        for (const auto &option : linkOptions)
          if (option.rfind("-fuse-ld=", 0) == 0)
          {
            linker = option.substr(sizeof("-fuse-ld=") - 1);
          }
      }
      if (!sysroot.empty())
      {
        const auto bytes = sysroot.generic_u8string();
        material += "explicit-sysroot=" + std::string{bytes.begin(), bytes.end()} + "\n";
        linkOptions.insert(linkOptions.begin(), "--sysroot=" + detail::native_command_path(sysroot));
      }
      material += "linker_file=" + vix::engine::linker_file_identity(compiler, linker,
          linkOptions, observation, workingDirectory, environment, fingerprints, toolObservations, false, compilerTarget) + "\n";
      return material;
    }

    bool older_than(const fs::path &output, const fs::path &input)
    {
      VIX_PLAN_COUNT(olderThanRequests);
      VIX_PLAN_TIMER(olderThanNs);
      std::error_code ec;
      if (!fs::is_regular_file(input, ec) || ec)
        return true;
      const auto outputTime = fs::last_write_time(output, ec);
      if (ec)
        return true;
      const auto inputTime = fs::last_write_time(input, ec);
      return ec || inputTime > outputTime;
    }

    bool append_requirements(const std::map<std::string, const NativeTarget *> &targets,
                             const std::string &name, std::set<std::string> &visited,
                             std::vector<std::string> &includes,
                             std::set<std::string> &systemIncludes,
                             std::vector<std::string> &definitions, bool &threads,
                             CxxStandard projectStandard, CxxStandard &standard,
                             const std::map<std::string, std::optional<CStandard>> &ownerCMinima,
                             std::optional<CStandard> projectCStandard, CStandard &cStandard,
                             NativeCompileOptions &compile, bool cxx, std::string &conflict,
                             const std::map<std::string, std::vector<IncludeRequirement>> &configuredIncludes,
                             const std::map<std::string, std::vector<CompileDefinitions>> &pathDefinitions)
    {
      std::vector<const NativeTarget *> pending{targets.at(name)};
      while (!pending.empty())
      {
        const auto *target = pending.back(); pending.pop_back();
        if (!visited.insert(target->name).second) continue;
        // Export the declared minimum and public/interface edges. A standard
        // needed only by a private implementation must not leak to consumers.
        if ((target->cxxStandard && *target->cxxStandard == CxxStandard::cxx23) ||
            (!native_target_is_imported(*target) && !target->cxxStandard && projectStandard == CxxStandard::cxx23))
          standard = CxxStandard::cxx23;
        const auto owner = ownerCMinima.find(target->name);
        const auto requiredC = owner != ownerCMinima.end() ? owner->second :
            target->cStandard ? target->cStandard : native_target_is_imported(*target) ? std::nullopt : projectCStandard;
        if (requiredC && *requiredC > cStandard) cStandard = *requiredC;
        for (const auto &requirement : target->compileRequirements)
          if (requirement.visibility != UsageVisibility::private_)
          {
            if (const auto field = detail::merge_compile_options(requirement.options, compile, cxx, false))
            { conflict = "incompatible native compile requirement '" + std::string{*field} + "' from target " + target->name; return false; }
            detail::inherit_compile_policy(requirement.options, compile);
          }
        for (const auto &group : target->includes)
          if (group.visibility != UsageVisibility::private_)
          {
            includes.insert(includes.end(), group.paths.begin(), group.paths.end());
            if (group.system) systemIncludes.insert(group.paths.begin(), group.paths.end());
          }
        if (const auto generated = configuredIncludes.find(target->name); generated != configuredIncludes.end())
          for (const auto &group : generated->second)
            if (group.visibility != UsageVisibility::private_)
              includes.insert(includes.end(), group.paths.begin(), group.paths.end());
        for (const auto &group : target->definitions)
          if (group.visibility != UsageVisibility::private_)
            definitions.insert(definitions.end(), group.values.begin(), group.values.end());
        if (const auto found = pathDefinitions.find(target->name); found != pathDefinitions.end())
          for (const auto &group : found->second)
            if (group.visibility != UsageVisibility::private_)
              definitions.insert(definitions.end(), group.values.begin(), group.values.end());
        for (const auto &requirement : target->systemRequirements)
          if (requirement.visibility != UsageVisibility::private_ && requirement.kind == SystemRequirementKind::threads)
            threads = true;
        for (auto use = target->uses.rbegin(); use != target->uses.rend(); ++use)
          if (use->visibility != UsageVisibility::private_) pending.push_back(targets.at(use->target));
      }
      return true;
    }

    bool dependency_file_matches(const fs::path &path, const fs::path &source,
                                 const fs::path &object,
                                 std::vector<fs::path> &dependencies,
                                 CompilerDependencyFormat format = CompilerDependencyFormat::make)
    {
      VIX_PLAN_COUNT(dependencyMatchRequests);
      VIX_PLAN_TIMER(dependencyMatchNs);
      std::string diagnostic;
      return vix::engine::compiler_dependency_file_matches(path, format, source, object, dependencies, diagnostic);
    }

    std::optional<fs::path> create_native_temporary_directory(const fs::path &buildRoot,
                                                             std::string_view role)
    {
      const auto parent = buildRoot / ".vix-staging";
      std::error_code error;
      fs::create_directories(parent, error);
      if (error) return std::nullopt;
      for (unsigned attempt = 0; attempt < 16; ++attempt)
      {
        const auto name = ".vix-tmp-" + std::string{role} + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
            "-" + std::to_string(operationCounter.fetch_add(1));
        const auto directory = parent / name;
        if (fs::create_directory(directory, error)) return directory;
        if (error && error != std::errc::file_exists) return std::nullopt;
        error.clear();
      }
      return std::nullopt;
    }

    bool write_text(const fs::path &path, std::string_view content, const fs::path &stagingRoot = {})
    {
      // Receipts and link outputs share no flat temporary namespace with
      // user-selected artifact names. Creation claims this directory exclusively.
      const auto directory = create_native_temporary_directory(stagingRoot.empty() ? path.parent_path() : stagingRoot, "receipt");
      if (!directory) return false;
      struct RetireReceipt
      {
        fs::path directory;
        ~RetireReceipt()
        {
          std::error_code ignored;
          fs::remove(directory / "content", ignored);
          fs::remove(directory, ignored);
        }
      } retire{*directory};
      const auto temporary = *directory / "content";
      {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(content.data(), static_cast<std::streamsize>(content.size()));
        output.flush();
        output.close();
        if (!output.good()) return false;
      }
      std::error_code error;
      return vix::engine::detail::replace_file(temporary, path, error);
    }

    fs::path configured_file_directory(std::string_view name, std::size_t index, bool source)
    {
      return fs::path{".vix-generated"} / sha256_hex(std::string{name}) /
          ((source ? "source-" : "") + std::to_string(index));
    }

    bool prepare_configured_files(NativeBuildPlan &plan,
        const std::map<std::string, const NativeTarget *> &targets,
        const std::set<std::string> &selected,
        std::map<std::string, std::vector<IncludeRequirement>> &configuredIncludes,
        const process::ObservationOptions *observation)
    {
      std::error_code ec;
      std::map<fs::path, std::string> templateBytes;
      std::size_t templateBudget = 16 * 1024 * 1024;
      std::size_t outputBudget = 64 * 1024 * 1024;
      const auto generatedDirectory = [&](const fs::path &relative) {
        fs::path current = plan.buildRoot;
        const auto rootStatus = fs::symlink_status(current, ec);
        if (ec || fs::is_symlink(rootStatus) || !fs::is_directory(rootStatus)) return false;
        for (const auto &part : relative)
        {
          current /= part;
          auto status = fs::symlink_status(current, ec);
          if (ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found)
          {
            ec.clear(); fs::create_directory(current, ec);
            if (ec && ec != std::errc::file_exists) return false;
            ec.clear(); status = fs::symlink_status(current, ec);
          }
          if (ec || !fs::is_directory(status) || fs::is_symlink(status)) return false;
        }
        return true;
      };
      const auto generatedRoot = fs::weakly_canonical(plan.buildRoot / ".vix-generated", ec);
      if (ec) { plan.issues.push_back("cannot resolve configured header build root"); return false; }
      for (const auto &name : selected)
        if (const auto &input = targets.at(name)->artifact; input)
        {
          const auto path = fs::weakly_canonical(plan.projectRoot / detail::native_environment_path(*input), ec);
          const auto relative = path.lexically_relative(generatedRoot);
          if (ec || (!relative.empty() && !relative.is_absolute() && *relative.begin() != ".."))
          { plan.issues.push_back("imported libraries must not alias the configured header output tree"); return false; }
        }
      for (const auto &name : selected)
      {
        const auto &target = *targets.at(name);
        for (std::size_t index = 0; index < target.configuredHeaders.size() + target.configuredSources.size(); ++index)
        {
          const bool sourceOutput = index >= target.configuredHeaders.size();
          const auto localIndex = sourceOutput ? index - target.configuredHeaders.size() : index;
          const auto &inputName = sourceOutput ? target.configuredSources[localIndex].input : target.configuredHeaders[localIndex].input;
          const auto &outputName = sourceOutput ? target.configuredSources[localIndex].output : target.configuredHeaders[localIndex].output;
          const auto &values = sourceOutput ? target.configuredSources[localIndex].values : target.configuredHeaders[localIndex].values;
          const auto visibility = sourceOutput ? UsageVisibility::private_ : target.configuredHeaders[localIndex].visibility;
          const std::string role = sourceOutput ? "configured source" : "configured header";
          if (plan.configuredHeaders.size() + plan.configuredSources.size() >= 4096)
          { plan.issues.push_back("a native plan supports at most 4096 configured files"); return false; }
          if (observation && ((observation->stopRequested && observation->stopRequested->load()) ||
              (observation->pollStop && observation->pollStop(observation->stopContext))))
          { plan.issues.push_back(role + " preparation cancelled"); return false; }
          const auto input = (plan.projectRoot / inputName).lexically_normal();
          auto found = templateBytes.find(input);
          if (found == templateBytes.end())
          {
            if (!fs::is_regular_file(input, ec) || ec)
            { plan.issues.push_back(role + " template is not a readable regular file"); return false; }
            std::ifstream source(input, std::ios::binary);
            if (!source) { plan.issues.push_back("cannot read " + role + " template: " + detail::native_command_path(input)); return false; }
            std::array<char, 8192> buffer{};
            std::string bytes;
            while (source)
            {
              source.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
              const auto count = static_cast<std::size_t>(source.gcount());
              if (count > detail::configuredTemplateLimit - bytes.size())
              { plan.issues.push_back(role + " template exceeds its 1 MiB input limit"); return false; }
              bytes.append(buffer.data(), count);
            }
            if (source.bad() || (!source.eof() && source.fail()))
            { plan.issues.push_back("cannot completely read " + role + " template"); return false; }
            if (bytes.capacity() > templateBudget)
            { plan.issues.push_back(role + " template storage exceeds its 16 MiB budget"); return false; }
            // Account retained storage, including spare capacity, rather than
            // reserving one full input budget for every tiny source template.
            templateBudget -= bytes.capacity();
            plan.configurationInputs.push_back({input, sha256_hex(bytes)});
            found = templateBytes.emplace(input, std::move(bytes)).first;
          }
          std::string issue;
          const auto content = detail::render_configured_header(found->second, values, issue);
          if (!content)
          { plan.issues.push_back(role + " template " + detail::native_command_path(input) + ": " + issue); return false; }
          if (content->size() > outputBudget)
          { plan.issues.push_back("configured files exceed their 64 MiB output byte budget"); return false; }
          outputBudget -= content->size();
          const auto relative = configured_file_directory(name, localIndex, sourceOutput);
          const auto directory = plan.buildRoot / relative;
          const auto output = directory / outputName;
          if (!generatedDirectory(relative / fs::path{outputName}.parent_path()))
          { plan.issues.push_back(role + " directory is unavailable or contains a symlink"); return false; }
          const auto status = fs::symlink_status(output, ec);
          const bool missing = ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found;
          if ((!missing && ec) || (!missing && (!fs::is_regular_file(status) || fs::is_symlink(status))))
          { plan.issues.push_back(role + " output is not a regular owned build file"); return false; }
          ec.clear();
          const auto digest = sha256_hex(*content);
          bool written = true;
          if (!missing && fs::file_size(output, ec) == content->size() && !ec)
          {
            const auto previous = sha256_file(output);
            written = !previous || *previous != digest;
          }
          if (written && (!generatedDirectory(".vix-staging") || !write_text(output, *content, plan.buildRoot)))
          { plan.issues.push_back("cannot atomically publish " + role); return false; }
          if (sourceOutput) plan.configuredSources.push_back({name, outputName, output, written, visibility});
          else
          {
            plan.configuredHeaders.push_back({name, outputName, output, written, visibility});
            configuredIncludes[name].push_back({visibility, {detail::native_command_path(directory)}});
          }
          plan.configurationInputs.push_back({output, digest});
        }
      }
      return true;
    }

    std::optional<std::string> file_content_identity(
        const fs::path &path, const std::string &verifiedHash = {},
        vix::engine::InputFingerprintSession *fingerprints = nullptr)
    {
      if (verifiedHash.empty() && fingerprints)
        return fingerprints->file_content_identity(path);
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || ec)
        return std::nullopt;
      const auto size = fs::file_size(path, ec);
      if (ec)
        return std::nullopt;
      const auto hash = verifiedHash.empty()
                            ? vix::engine::ObjectCache::file_content_identity(path)
                            : std::optional<std::string>{verifiedHash};
      if (!hash)
        return std::nullopt;
      return std::to_string(size) + ":" + *hash;
    }

    std::string link_input_evidence(
        std::string_view commandSignature,
        const std::vector<NativeBuildPlan::Publication::LinkInput> &inputs,
        const std::vector<std::string> &identities, std::string_view implicitIdentity = {})
    {
      std::vector<std::string> parts{"native-link-inputs-v1",
                                     std::string{commandSignature}};
      for (std::size_t index = 0; index < inputs.size(); ++index)
      {
        parts.push_back(inputs[index].stablePath.lexically_normal().generic_string());
        parts.push_back(identities[index]);
      }
      const auto explicitEvidence = command_hash(parts);
      return implicitIdentity.empty() ? explicitEvidence :
          command_hash({"native-link-implicit-inputs-v1", explicitEvidence, std::string{implicitIdentity}});
    }

    struct AdditionalOutputEvidence
    {
      std::string identity;
      std::map<fs::path, std::string> files;
      std::set<fs::path> absent;
    };
    std::optional<AdditionalOutputEvidence> additional_output_evidence(
        const std::vector<NativeBuildPlan::Publication::AdditionalOutput> &outputs,
        bool staged, InputFingerprintSession *fingerprints = nullptr)
    {
      if (outputs.size() > 64) return std::nullopt;
      if (outputs.empty()) return AdditionalOutputEvidence{};
      AdditionalOutputEvidence result;
      InputFingerprintSession fresh;
      auto &observations = fingerprints ? *fingerprints : fresh;
      std::vector<std::string> material;
      std::set<fs::path> destinations;
      for (const auto &output : outputs)
      {
        if (!destinations.insert(output.finalPath.lexically_normal()).second ||
            (output.kind != NativeAssociatedArtifactKind::regular_file &&
                output.kind != NativeAssociatedArtifactKind::debug_database &&
                output.kind != NativeAssociatedArtifactKind::optional_import_library) ||
            (output.symbolicTarget && output.kind != NativeAssociatedArtifactKind::regular_file)) return std::nullopt;
        const auto &path = staged ? output.temporaryPath : output.finalPath;
        std::error_code error;
        const auto status = fs::symlink_status(path, error);
        if (output.symbolicTarget)
        {
          const auto target = error ? fs::path{} : fs::read_symlink(path, error);
          if (error || status.type() != fs::file_type::symlink || target != *output.symbolicTarget) return std::nullopt;
          material.push_back("native-relative-artifact-alias-v1");
          material.push_back(output.finalPath.lexically_normal().generic_string()); material.push_back(target.generic_string());
          continue;
        }
        if (output.kind == NativeAssociatedArtifactKind::optional_import_library && status.type() == fs::file_type::not_found &&
            (!error || error == std::errc::no_such_file_or_directory))
        {
          result.absent.insert(output.finalPath);
          material.push_back("native-absent-import-library-v1");
          material.push_back(output.finalPath.lexically_normal().generic_string());
          continue;
        }
        if (error || status.type() != fs::file_type::regular) return std::nullopt;
        // PDBs have an explicit MSVC role and bounded streaming policy. Maps
        // and ordinary ancillary files retain their existing 64 MiB limit.
        const std::uintmax_t limit = output.kind == NativeAssociatedArtifactKind::debug_database ?
            1024ull * 1024 * 1024 : 64ull * 1024 * 1024;
        if (fs::file_size(path, error) > limit || error) return std::nullopt;
        const auto identity = observations.file_content_identity_bounded(path, limit);
        if (!identity || !result.files.emplace(output.finalPath, *identity).second) return std::nullopt;
        material.push_back(output.finalPath.lexically_normal().generic_string());
        material.push_back(*identity);
      }
      if (!outputs.empty()) result.identity = command_hash(material);
      return result;
    }

    std::optional<std::string> read_publication_record(const fs::path &path)
    {
      std::error_code error;
      if (fs::symlink_status(path, error).type() != fs::file_type::regular || error)
        return std::nullopt;
      std::ifstream input(path, std::ios::binary);
      char bytes[513]{};
      input.read(bytes, static_cast<std::streamsize>(sizeof(bytes)));
      if (input.bad() || input.gcount() > 512 || !input.eof()) return std::nullopt;
      return std::string{bytes, static_cast<std::size_t>(input.gcount())};
    }

    std::string link_publication_record(std::string_view commandSignature,
                                        std::string_view inputEvidence,
                                        std::string_view outputIdentity,
                                        std::string_view additionalEvidence = {})
    {
      auto record = (additionalEvidence.empty() ? std::string{"native-link-publication-v3\n"}
                                               : std::string{"native-link-publication-v4\n"}) +
          std::string{commandSignature} + "\n" + std::string{inputEvidence} + "\n" + std::string{outputIdentity} + "\n";
      if (!additionalEvidence.empty()) record += std::string{additionalEvidence} + "\n";
      return record;
    }

    bool owned_compile_auxiliary_output(const NativeBuildPlan::Publication &publication, const fs::path &path)
    {
      const auto directory = publication.temporaryPath.parent_path();
      if (!publication.compileObject || directory.parent_path() != publication.finalPath.parent_path() ||
          !detail::native_command_path(directory.filename()).starts_with(".vix-tmp-") ||
          publication.temporaryPath.filename() != publication.finalPath.filename() ||
          path.parent_path() != directory || path.filename().empty() || path.filename() == "." || path.filename() == ".." ||
          path == publication.temporaryPath || path == publication.temporaryDependencyFile) return false;
      std::error_code error;
      const auto status = fs::symlink_status(directory, error);
      // Compiler checks may already have retired their validated outputs when
      // the final input gate rechecks this declaration. Absence grants no file
      // access; an existing parent must still be an ordinary owned directory.
      return (!error && fs::is_directory(status)) ||
          (status.type() == fs::file_type::not_found && (!error || error == std::errc::no_such_file_or_directory));
    }

    bool validate_compile_auxiliary_outputs(const NativeBuildPlan &plan, std::string &diagnostic)
    {
      for (const auto &publication : plan.publications)
      {
        if (publication.temporaryAuxiliaryOutputs.size() > 64)
        { diagnostic = "native compiler scratch outputs exceed 64 files"; return false; }
        std::set<fs::path> unique;
        for (const auto &path : publication.temporaryAuxiliaryOutputs)
          if (!owned_compile_auxiliary_output(publication, path) || !unique.insert(path).second)
          { diagnostic = "native compiler scratch output is not a unique operation-owned file"; return false; }
      }
      return true;
    }

    void discard_compile_auxiliary_outputs(const NativeBuildPlan::Publication &publication)
    {
      if (publication.temporaryAuxiliaryOutputs.size() > 64) return;
      for (const auto &path : publication.temporaryAuxiliaryOutputs)
        if (owned_compile_auxiliary_output(publication, path))
        { std::error_code ignored; fs::remove(path, ignored); }
    }

    void retire_temporary_directory(const NativeBuildPlan::Publication &publication)
    {
      std::error_code ignored;
      // Remove only an empty operation-owned directory. Never traverse or
      // recursively delete another operation's files after a failed build.
      const auto directory = publication.temporaryPath.parent_path();
      const bool compiled = publication.compileObject &&
          directory.parent_path() == publication.finalPath.parent_path();
      const bool linked = !publication.compileObject &&
          directory.parent_path() == publication.finalPath.parent_path() / ".vix-staging";
      if ((compiled || linked) && detail::native_command_path(directory.filename()).starts_with(".vix-tmp-") &&
          (publication.temporaryPath.filename() == publication.finalPath.filename() ||
           std::any_of(publication.additionalOutputs.begin(), publication.additionalOutputs.end(), [&](const auto &output) {
             return output.symbolicTarget == publication.finalPath.filename() && output.finalPath.filename() == publication.temporaryPath.filename();
           })))
        fs::remove(directory, ignored);
      for (const auto &output : publication.additionalOutputs)
      {
        const auto associated = output.temporaryPath.parent_path();
        if (associated.parent_path() == publication.finalPath.parent_path() / ".vix-staging" &&
            detail::native_command_path(associated.filename()).starts_with(".vix-tmp-associated-"))
          fs::remove(associated, ignored);
      }
    }

    void discard_temporary_output(const NativeBuildPlan::Publication &publication)
    {
      std::error_code ignored;
      fs::remove(publication.temporaryPath, ignored);
      if (!publication.temporaryDependencyFile.empty())
        fs::remove(publication.temporaryDependencyFile, ignored);
      for (const auto &output : publication.additionalOutputs)
        fs::remove(output.temporaryPath, ignored);
      discard_compile_auxiliary_outputs(publication);
      retire_temporary_directory(publication);
    }

    std::set<fs::path> imported_artifact_inputs(const NativeBuildPlan &plan)
    {
      std::set<fs::path> imports;
      for (const auto &artifact : plan.artifacts) if (artifact.imported) imports.insert(artifact.path);
      if (plan.sdkUsage)
      {
        // SDK libraries use the same ownership boundary as project imports.
        // Only retained (actually selected) inputs participate; unused provider
        // components must not cause filesystem reads.
        const auto add = [&](const fs::path &path) {
          if (!path.empty() && std::any_of(plan.configurationInputs.begin(), plan.configurationInputs.end(),
              [&](const auto &input) { return input.path == path; })) imports.insert(path);
        };
        for (const auto &[name, component] : plan.sdkUsage->components)
        { (void)name; add(component.library); if (component.runtime) add(component.runtime->file); }
        for (const auto &[name, library] : plan.sdkUsage->managedLibraries) { (void)name; add(library); }
        for (const auto &[name, runtime] : plan.sdkUsage->managedRuntimes) { (void)name; add(runtime.file); }
      }
      return imports;
    }

    bool validate_imported_artifact_ownership(const NativeBuildPlan &plan, std::string &diagnostic)
    {
      const auto imports = imported_artifact_inputs(plan);
      if (imports.empty()) return true;
      std::map<fs::path, fs::path> parents;
      const auto location = [&](const fs::path &path) -> std::optional<fs::path>
      {
        auto found = parents.find(path.parent_path());
        if (found == parents.end())
        {
          std::error_code error;
          auto parent = fs::weakly_canonical(path.parent_path(), error);
          if (error) return std::nullopt;
          found = parents.emplace(path.parent_path(), std::move(parent)).first;
        }
        // Publication replaces the final component, including an old symlink.
        return (found->second / path.filename()).lexically_normal();
      };
      std::set<fs::path> outputs;
      for (const auto &artifact : plan.artifacts)
        if (!artifact.imported)
        {
          const auto output = location(artifact.path);
          if (!output)
          { diagnostic = "cannot resolve native artifact output location"; return false; }
          outputs.insert(*output);
          outputs.insert(fs::path{*output}.concat(".vix-signature"));
          for (const auto &alias : artifact.aliases)
          {
            const auto aliasLocation = location(alias);
            if (!aliasLocation) { diagnostic = "cannot resolve native artifact alias location"; return false; }
            outputs.insert(*aliasLocation);
          }
        }
      for (const auto &emitted : plan.emittedArtifacts)
        if (emitted.category == NativeArtifactKind::link_map)
        {
          const auto output = location(emitted.path);
          if (!output) { diagnostic = "cannot resolve native map output location"; return false; }
          outputs.insert(*output);
        }
      for (const auto &publication : plan.publications)
        for (const auto &additional : publication.additionalOutputs)
        {
          const auto output = location(additional.finalPath);
          if (!output) { diagnostic = "cannot resolve native associated output location"; return false; }
          outputs.insert(*output);
        }
      for (const auto &header : plan.configuredHeaders)
      {
        const auto output = location(header.path);
        if (!output) { diagnostic = "cannot resolve configured header output location"; return false; }
        outputs.insert(*output);
      }
      for (const auto &source : plan.configuredSources)
      {
        const auto output = location(source.path);
        if (!output) { diagnostic = "cannot resolve configured source output location"; return false; }
        outputs.insert(*output);
      }
      if (outputs.empty()) return true;
      for (const auto &artifact : imports)
      {
        const auto input = location(artifact);
        std::error_code error;
        const auto target = fs::canonical(artifact, error);
        if (!input || error)
        { diagnostic = "imported library became unavailable during build"; return false; }
        // A hardlink at a different path remains an independent input when
        // an output is atomically replaced. A symlink follows that replacement.
        if (outputs.contains(*input) || outputs.contains(target))
        { diagnostic = "imported libraries must not alias native target outputs"; return false; }
      }
      return true;
    }

    bool publish_file(const fs::path &temporary, const fs::path &destination)
    {
      std::error_code ec;
      fs::create_directories(destination.parent_path(), ec);
      if (ec)
        return false;
      return vix::engine::detail::replace_file(temporary, destination, ec);
    }
  } // namespace

  bool native_plan_artifact_ownership_matches(const NativeBuildPlan &plan, std::string &diagnostic)
  { return validate_imported_artifact_ownership(plan, diagnostic); }

  static bool native_inputs_match(const std::vector<NativeConfigurationInput> &inputs, std::string &diagnostic,
      vix::engine::InputFingerprintSession *fingerprints = nullptr)
  {
    for (const auto &input : inputs)
    {
      const auto symbolicMatches = [&] {
        if (!input.symbolicTargetAtLoad) return true;
        std::error_code error;
        const auto target = fs::read_symlink(input.path, error);
        return !error && target == *input.symbolicTargetAtLoad;
      };
      if (!symbolicMatches())
      { diagnostic = "native configuration input alias changed during build: " + detail::native_command_path(input.path); return false; }
      if (input.resolvedPathAtLoad)
      {
        std::error_code error;
        const auto path = fs::canonical(input.path, error);
        if (error || path != *input.resolvedPathAtLoad)
        {
          diagnostic = "native configuration input location changed during build: " + detail::native_command_path(input.path);
          return false;
        }
      }
      if (input.sourceRootAtLoad)
      {
        std::error_code error;
        const auto parent = input.path.has_parent_path() ? input.path.parent_path() : fs::path{"."};
        const auto currentRoot = fs::canonical(parent, error);
        if (error || !fs::equivalent(currentRoot, *input.sourceRootAtLoad, error) || error)
        {
          const auto bytes = input.path.generic_u8string();
          diagnostic = "native configuration source root changed during build: " +
              std::string{reinterpret_cast<const char *>(bytes.data()), bytes.size()};
          return false;
        }
      }
      bool matches = false;
      if (input.expectAbsent)
      {
        std::error_code error;
        const auto status = fs::symlink_status(input.path, error);
        matches = status.type() == fs::file_type::not_found &&
            (!error || error == std::errc::no_such_file_or_directory);
      }
      else
      {
        const auto &contentPath = input.resolvedPathAtLoad ? *input.resolvedPathAtLoad : input.path;
        const auto digest = input.maximumBytes ?
            (fingerprints ? fingerprints->sha256_file_identity_bounded(contentPath, *input.maximumBytes) : sha256_file_bounded(contentPath, *input.maximumBytes)) :
            (fingerprints ? fingerprints->sha256_file_identity(contentPath) : sha256_file(contentPath));
        matches = digest && *digest == input.sha256;
        if (matches && input.resolvedPathAtLoad)
        {
          std::error_code error;
          matches = fs::canonical(input.path, error) == *input.resolvedPathAtLoad && !error;
        }
      }
      matches = matches && symbolicMatches();
      if (!matches)
      {
        diagnostic = "native configuration input changed during build: " + detail::native_command_path(input.path);
        return false;
      }
    }
    return true;
  }

  static bool linker_selections_match(const NativeBuildInputSnapshot &snapshot,
      std::string &diagnostic, InputFingerprintSession &inputs, const process::ObservationOptions *observation)
  {
    if (!snapshot.linkerSelectionsComplete || snapshot.linkerSelections.size() > 128)
    { diagnostic = "native linker selection observations are incomplete"; return false; }
    for (const auto &selection : snapshot.linkerSelections)
    {
      const auto actual = linker_file_identity(selection.compiler, selection.selection, selection.searchOptions,
          observation, selection.workingDirectory, selection.environment ? &*selection.environment : nullptr, &inputs, nullptr, true, selection.compilerTarget, selection.evidence);
      if (actual != selection.identity || actual.starts_with("unresolved-") ||
          actual.starts_with("unresolved:") || actual.starts_with("unstable-or-unreadable-tool:") || actual.starts_with("unreadable:"))
      { diagnostic = "native linker selection changed or cannot be verified after observation: " + selection.compiler; return false; }
    }
    return true;
  }

  static void retain_linker_selection(NativeBuildInputSnapshot &snapshot,
      NativeBuildInputSnapshot::LinkerSelection selected)
  {
    for (auto &previous : snapshot.linkerSelections)
    {
      const bool sameEnvironment = (!previous.environment && !selected.environment) ||
          (previous.environment && selected.environment && previous.environment->variables == selected.environment->variables);
      if (previous.compiler != selected.compiler || previous.selection != selected.selection ||
          previous.searchOptions != selected.searchOptions || previous.workingDirectory != selected.workingDirectory ||
          previous.compilerTarget != selected.compilerTarget || previous.evidence != selected.evidence || !sameEnvironment) continue;
      if (previous.identity != selected.identity) snapshot.linkerSelectionsComplete = false;
      return;
    }
    if (snapshot.linkerSelections.size() == 128) { snapshot.linkerSelectionsComplete = false; return; }
    snapshot.linkerSelections.push_back(std::move(selected));
  }

  static bool input_snapshot_matches(const NativeBuildInputSnapshot &snapshot,
      std::string &diagnostic, InputFingerprintSession &observations, bool checkNamespaces = true,
      const process::ObservationOptions *observation = nullptr)
  {
    for (const auto &[name, identity] : snapshot.inheritedEnvironment)
      if (detail::inherited_environment_identity(name) != identity)
      { diagnostic = "native inherited tool environment changed after observation: " + name; return false; }
    if (!namespace_observations_match(snapshot.toolFileObservations, observations, diagnostic, "tool input")) return false;
    if (!native_inputs_match(snapshot.configurationInputs, diagnostic, &observations)) return false;
    for (const auto &files : snapshot.generatedFileSets)
      if (!files || !vix::engine::detail::generated_file_set_matches(*files, observations))
      { diagnostic = "native generated output set changed after observation"; return false; }
    for (const auto &[file, expected] : snapshot.files)
    {
      const auto actual = observations.compute_input_hash(file, {});
      if (!actual || *actual != expected)
      { diagnostic = "native build source input changed after its observation: " + detail::native_command_path(file); return false; }
    }
    for (const auto &[file, expected] : snapshot.artifactContents)
    {
      const auto actual = observations.file_content_identity(file);
      if (!actual || *actual != expected)
      { diagnostic = "native published artifact changed after its observation: " + detail::native_command_path(file); return false; }
    }
    for (const auto &[file, expected] : snapshot.publicationRecords)
      if (expected.size() > 512 || read_publication_record(file) != expected)
      { diagnostic = "native publication record changed after its observation: " + detail::native_command_path(file); return false; }
    for (const auto &[alias, expected] : snapshot.artifactAliases)
    {
      std::error_code error;
      const auto actual = fs::read_symlink(alias, error);
      if (error || actual != expected)
      { diagnostic = "native published artifact alias changed after its observation: " + detail::native_command_path(alias); return false; }
    }
    if (checkNamespaces)
    {
      if (!linker_selections_match(snapshot, diagnostic, observations, observation)) return false;
      NativeIncludeNamespacePolicy empty;
      std::shared_ptr<const NativeIncludeNamespacePolicy> selectedPolicy;
      std::unique_ptr<detail::IncludeNamespaceSession> names;
      for (const auto &record : snapshot.includeNamespaces)
      {
        if (!names || selectedPolicy != record.policy)
        {
          selectedPolicy = record.policy;
          names = std::make_unique<detail::IncludeNamespaceSession>(record.policy ? *record.policy : empty, observations);
        }
        if (include_directory_identity(record.paths, *names) != record.identity)
        { diagnostic = names->issue().empty() ? "native include search path changed during compilation or after observation" : names->issue(); return false; }
      }
    }
    return namespace_observations_match(snapshot.toolFileObservations, observations, diagnostic, "tool input");
  }
  bool native_input_snapshot_matches(const NativeBuildInputSnapshot &snapshot, std::string &diagnostic,
      const process::ObservationOptions *observation)
  {
    InputFingerprintSession observations;
    return input_snapshot_matches(snapshot, diagnostic, observations, true, observation);
  }

  static bool native_configuration_matches(const NativeBuildPlan &plan, std::string &diagnostic, bool checkNamespaces,
      const process::ObservationOptions *observation = nullptr)
  {
    std::set<std::string_view> nonzeroTasks;
    for (const auto &task : plan.tasks)
    {
      if (task.alternateExitCode)
      { diagnostic = "native artifact plans cannot accept alternate process exit statuses"; return false; }
      if (task.expectedExitCode != 0 || task.expectNonzeroExit) nonzeroTasks.insert(task.id);
    }
    for (const auto &publication : plan.publications)
      if (nonzeroTasks.contains(publication.taskId))
      { diagnostic = "native published artifacts require normal process exit zero"; return false; }
    if (!validate_compile_auxiliary_outputs(plan, diagnostic)) return false;
    InputFingerprintSession observations;
    if (!native_inputs_match(plan.configurationInputs, diagnostic, &observations)) return false;
    if (!namespace_observations_match(plan.compilerObservations, observations, diagnostic, "native compiler toolchain")) return false;
    for (const auto &files : plan.generatedFileSets)
      if (!files || !vix::engine::detail::generated_file_set_matches(*files, observations))
      { diagnostic = "prepared generated output set changed during native build"; return false; }
    if (!input_snapshot_matches(plan.inputSnapshot, diagnostic, observations, checkNamespaces, observation)) return false;
    for (const auto &snapshot : plan.inheritedInputSnapshots)
      if (!input_snapshot_matches(snapshot, diagnostic, observations, checkNamespaces, observation)) return false;
    for (const auto &snapshot : plan.preparedInputSnapshots)
    {
      if (!snapshot)
      { diagnostic = "prepared native library lacks an owned input snapshot"; return false; }
      if (!input_snapshot_matches(*snapshot, diagnostic, observations, checkNamespaces, observation)) return false;
    }
    if (checkNamespaces && !namespace_observations_match(plan.includeNamespaceDirectoryObservations, observations, diagnostic)) return false;
    // Metadata queries execute the selected driver. Recheck tool witnesses
    // after those processes, as well as before permitting their execution.
    return namespace_observations_match(plan.compilerObservations, observations, diagnostic, "native compiler toolchain");
  }
  bool native_plan_configuration_matches(const NativeBuildPlan &plan, std::string &diagnostic,
      const process::ObservationOptions *observation)
  { return native_configuration_matches(plan, diagnostic, true, observation); }
  bool detail::native_configuration_matches_without_namespaces(const NativeBuildPlan &plan, std::string &diagnostic)
  { return native_configuration_matches(plan, diagnostic, false); }

  std::string native_compiler_environment_identity(std::string_view compiler,
      const process::ObservationOptions *observation, const fs::path &workingDirectory,
      const NativeToolchainIdentity *cToolchain, const NativeToolchainEnvironment *environment,
      InputFingerprintSession *fingerprints, std::map<fs::path, std::string> *toolObservations, std::string_view compilerTarget, const fs::path &sysroot,
      std::string_view compilerFamily)
  {
    std::string material = compiler_environment_identity(compiler, observation, workingDirectory, environment, fingerprints, toolObservations, compilerTarget, sysroot, compilerFamily);
    if (cToolchain)
    {
      material += "\nC=" + native_toolchain_identity_material(*cToolchain) + "\n" +
          executable_file_identity(cToolchain->compilerPath, workingDirectory, environment, fingerprints, toolObservations) + "\n";
      if (cToolchain->compilerPath != compiler)
        material += compiler_environment_identity(cToolchain->compilerPath, observation, workingDirectory, environment, fingerprints, toolObservations, cToolchain->compilerTarget, cToolchain->sysroot, cToolchain->compilerFamily);
    }
    if (environment) material += "\nclosed-environment=" + environment->identity();
    return material;
  }

  static NativeBuildPlan
  plan_native_project_impl(const NativeProject &declaredProject, const fs::path &projectRoot,
                      const fs::path &buildRoot, std::string compiler,
                      std::string compilerIdentity, std::string_view profile,
                      vix::engine::SanitizerMode diagnostics,
                      const std::optional<std::string> &requestedTarget,
                      const fs::path &sdkPrefix, bool verifiedGraph,
                      std::string compilerLibstdcxxAbi,
                      const std::optional<NativeSdkUsage> &providedUsage,
                      const process::ObservationOptions *observation,
                      const NativeToolchainIdentity *cToolchain,
                      const std::set<std::string> &defaultTargets = {},
                      const TestRegistration *compileTest = nullptr,
                      const std::map<std::string, std::optional<CStandard>> &ownerCMinima = {},
                      const NativeGeneratedInputs *generated = nullptr,
                      const NativeToolchainEnvironment *environment = nullptr,
                      NativeBuildRole role = NativeBuildRole::target,
                      const NativeBuildControls *requestedControls = nullptr,
                      const std::map<std::string, fs::path> &argumentRoots = {},
                      const fs::path &projectedOutput = {}, InputFingerprintSession *compilerInputs = nullptr, const NativeToolchainIdentity *targetToolchain = nullptr,
                      const std::map<std::string, std::shared_ptr<const NativePreparedLibrary>> &preparedLibraries = {})
  {
    VIX_PLAN_TIMER(planNs);
    NativeBuildPlan plan;
    std::size_t compileCommandBytes = 0;
    const NativeBuildControls defaultControls;
    const auto &controls = requestedControls ? *requestedControls : defaultControls;
    plan.retainInputSnapshots = controls.retainInputSnapshots;
    if (const auto issue = native_build_controls_issue(controls); !issue.empty())
    { plan.issues.push_back(issue); return plan; }
    if (compileTest && controls.retainInputSnapshots)
    { plan.issues.push_back("registered compiler checks do not publish reusable build input snapshots"); return plan; }
    if (compileTest && !controls.empty())
    { plan.issues.push_back("registered compiler checks cannot override their emission or tool arguments"); return plan; }
    std::optional<NativeToolchainIdentity> sdkToolchain;
    if (!targetToolchain && providedUsage &&
        (providedUsage->targetPlatform.operatingSystem || providedUsage->targetPlatform.architecture ||
            !providedUsage->compilerTarget.empty() || !providedUsage->cxxStandardLibrary.empty()))
    {
      // Compatibility entry points may supply an SDK but predate the explicit
      // observed-tool parameter. Establish its facts through the same probe;
      // modern Engine callers already supply them and do no additional work.
      if (providedUsage->compilerTarget.size() > 4096 || providedUsage->cxxStandardLibrary.size() > 64)
      { plan.issues.push_back("resolved SDK target metadata exceeds its bounded identity limits"); return plan; }
      // Establish the caller-owned output directory before retaining directory
      // lookup witnesses; creating it afterwards invalidates the probe's source
      // namespace on a first build. Keep all subsequent validation intact.
      std::error_code sdkDirectoryError;
      const auto sdkBuildRoot = fs::absolute(buildRoot, sdkDirectoryError);
      if (!sdkDirectoryError) fs::create_directories(sdkBuildRoot, sdkDirectoryError);
      if (sdkDirectoryError)
      { plan.issues.push_back("cannot create native Engine SDK build directory: " + sdkDirectoryError.message()); return plan; }
      sdkToolchain = native_toolchain_identity(projectRoot, compiler, observation, NativeLanguage::cxx,
          environment, buildRoot, compilerInputs);
      if (const auto finding = native_toolchain_observation_diagnostic(*sdkToolchain, NativeLanguage::cxx))
      { plan.issues.push_back(finding->title); return plan; }
      targetToolchain = &*sdkToolchain;
      compiler = sdkToolchain->compilerPath;
      compilerLibstdcxxAbi = sdkToolchain->libstdcxxAbi;
      compilerIdentity = sha256_hex(compilerIdentity + "\nresolved-sdk-toolchain-v1:" + native_toolchain_identity_material(*sdkToolchain));
    }
    if (const auto issue = native_toolchain_build_controls_issue(controls, diagnostics,
        targetToolchain ? targetToolchain->compilerFamily : "gcc"); !issue.empty())
    { plan.issues.push_back(issue); return plan; }
    const auto selectedPolicy = resolve_native_compilation_policy(
        targetToolchain ? targetToolchain->compilerFamily : "gcc", profile, diagnostics);
    if (!selectedPolicy)
    { plan.issues.push_back("native compilation policy is incompatible with the selected compiler dialect, profile or sanitizer"); return plan; }
    const auto &compilationPolicy = *selectedPolicy;
    const bool msvc = targetToolchain && targetToolchain->compilerFamily == "msvc";
    const auto selectedPlatform = targetToolchain ? native_source_platform_from_compiler_target(targetToolchain->compilerTarget) : native_host_source_platform();
    std::optional<detail::MsvcCompilerEnvironment> msvcEnvironment;
    if (targetToolchain && targetToolchain->compilerFamily == "msvc")
    {
      msvcEnvironment = detail::resolve_msvc_compiler_environment(fs::absolute(projectRoot), environment);
      if (!msvcEnvironment->valid()) { plan.issues.push_back(msvcEnvironment->issue); return plan; }
      if (const auto issue = detail::msvc_environment_sanitizer_issue(*msvcEnvironment, diagnostics); !issue.empty())
      { plan.issues.push_back(issue); return plan; }
      if (native_emission_requires_final_artifact(controls) && !compileTest)
      {
        const auto languages = native_source_languages(declaredProject, {}, requestedTarget, defaultTargets, false, &selectedPlatform);
        if (languages.valid() && languages.linkRequired)
        {
          const auto linkEnvironment = detail::resolve_msvc_link_environment(fs::absolute(projectRoot), environment);
          if (!linkEnvironment.valid()) { plan.issues.push_back(linkEnvironment.issue); return plan; }
          if (const auto issue = detail::msvc_link_environment_sanitizer_issue(linkEnvironment, diagnostics); !issue.empty())
          { plan.issues.push_back(issue); return plan; }
        }
      }
    }
    const auto dependencyFormat = targetToolchain && targetToolchain->compilerFamily == "msvc"
        ? CompilerDependencyFormat::msvc_source_dependencies : CompilerDependencyFormat::make;
    std::optional<NativeProject> selectedProject;
    if (std::any_of(declaredProject.targets.begin(), declaredProject.targets.end(), [](const auto &target) {
          return !target.platformRequirements.empty() || !target.platformArtifacts.empty() || !target.artifactUses.empty(); }))
    {
      selectedProject = declaredProject;
      const auto &platform = selectedPlatform;
      for (auto &target : selectedProject->targets)
      {
        if (!target.platformRequirements.empty())
        {
          auto selected = select_native_requirements(target, platform, selectedProject->format);
          if (!selected.valid()) { plan.issues = std::move(selected.issues); return plan; }
          target = std::move(*selected.target);
        }
        if (!target.artifactUses.empty())
        {
          auto selected = select_native_artifact_uses(target, platform);
          if (!selected.valid()) { plan.issues = std::move(selected.issues); return plan; }
          target = std::move(*selected.target);
        }
      }
    }
    const bool produceFinal = !compileTest && native_emission_requires_final_artifact(controls);
    std::set<std::string> sdkBinaryTargets;
    const bool nativeSdk = providedUsage && providedUsage->nativeProject;
    if (nativeSdk)
    {
      const auto &source = selectedProject ? *selectedProject : declaredProject;
      if (!verifiedGraph)
      {
        const auto validation = validate_native_project(source);
        if (!validation.valid())
        {
          for (const auto &issue : validation.issues) plan.issues.push_back(issue.message);
          return plan;
        }
      }
      if (role != NativeBuildRole::target)
      { plan.issues.push_back("a target SDK project cannot supply a host-tool build context"); return plan; }
      auto projected = detail::project_native_sdk_project(source, *providedUsage, requestedTarget,
          defaultTargets, produceFinal, selectedPlatform);
      if (!projected.valid()) { plan.issues = std::move(projected.issues); return plan; }
      selectedProject = std::move(*projected.project);
      sdkBinaryTargets = std::move(projected.binaryTargets);
    }
    const auto &project = selectedProject ? *selectedProject : declaredProject;
    const bool cross = targetToolchain ? !native_host_toolchain_compatible(*targetToolchain) : false;
    if (const auto issue = gnu_native_target_capability_issue(selectedPlatform, controls, diagnostics, compileTest != nullptr); !issue.empty())
    { plan.issues.push_back(issue); return plan; }
    if (targetToolchain)
      if (const auto issue = native_toolchain_instrumentation_issue(*targetToolchain, diagnostics); !issue.empty())
      { plan.issues.push_back(issue); return plan; }
    if (role == NativeBuildRole::host && cross)
    { plan.issues.push_back("native host tools must match the supported host platform"); return plan; }
    const bool foreignIntermediate = selectedPlatform.operatingSystem != NativeOperatingSystem::linux_;
    const bool objectDisassembly = native_disassembly_uses_objects(controls);
    const bool retainInputSnapshot = role == NativeBuildRole::host || controls.retainInputSnapshots ||
        requests_native_artifact(controls, NativeArtifactKind::disassembly);
    if (environment && !environment->issue().empty()) { plan.issues.push_back(environment->issue()); return plan; }
    plan.role = role;
    const std::string taskPrefix = role == NativeBuildRole::host ? "host:" : "";
    plan.projectRoot = fs::absolute(projectRoot).lexically_normal();
    plan.buildRoot = fs::absolute(buildRoot).lexically_normal();
    plan.compiler = std::move(compiler);
    plan.compilerIdentity = std::move(compilerIdentity);
    plan.requestedTarget = requestedTarget.value_or("");

#if !defined(__linux__) && !defined(__APPLE__) && !defined(_WIN32)
    plan.issues.emplace_back(
        "native Engine planner requires a supported Linux, Windows or macOS host backend");
    return plan;
#endif

    const auto linkEnvironment = native_environment_value(environment, "LDFLAGS").value_or("");
    const auto environmentLinkOptions = split_compile_command(linkEnvironment);
    if (const auto issue = msvc ? validate_msvc_native_link_options(environmentLinkOptions) : validate_gnu_native_link_options(environmentLinkOptions))
    { plan.issues.push_back("LDFLAGS: " + issue->message); return plan; }
    if (const auto issue = msvc ? validate_msvc_sanitizer_options(diagnostics, environmentLinkOptions) : validate_gnu_sanitizer_options(diagnostics,
        environmentLinkOptions))
    {
      plan.issues.emplace_back(sanitizer_option_issue_message(*issue));
      return plan;
    }

    if (!verifiedGraph && !project.packages.empty())
      plan.issues.emplace_back(
          "native Engine planner currently requires package-free vix.toml");
    if (!verifiedGraph && !project.members.empty())
      plan.issues.emplace_back("workspace members require native workspace resolution");
    for (const auto &target : project.targets)
    {
      if (!target.packageUses.empty())
        plan.issues.emplace_back("package target use is not yet represented by "
                                 "the native Engine planner: " +
                                 target.name);
      if (!target.localUses.empty())
        plan.issues.push_back("local target uses require native workspace resolution: " + target.name);
    }
    if (!plan.issues.empty())
      return plan;

    std::map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets)
    {
      const auto leaf = detail::native_environment_path(target.name);
      if (target.name.empty() || target.name.find('\0') != std::string::npos ||
          (target.kind != TargetKind::interface_library && (leaf.has_parent_path() ||
           leaf.has_root_path() || target.name == "." || target.name == "..")))
        plan.issues.emplace_back("native target identity is not a safe artifact filename: " + target.name);
      if (!targets.emplace(target.name, &target).second)
        plan.issues.emplace_back("duplicate native target identity: " +
                                 target.name);
    }
    if (!plan.issues.empty())
      return plan;

    if (has_native_generation(project) && !generated)
    { plan.issues.emplace_back("native generators must be prepared before compilation planning"); return plan; }
    const auto rootValidation = verifiedGraph || nativeSdk ? ProjectValidationResult{} : validate_native_project(project);
    if (!rootValidation.valid())
    {
      plan.issues.emplace_back(rootValidation.issues.empty()
                                   ? "invalid native project"
                                   : rootValidation.issues.front().message);
      return plan;
    }

    const auto selection = vix::engine::native::resolve_targets(
        project.targets, requestedTarget, defaultTargets, produceFinal);
    plan.issues.insert(plan.issues.end(), selection.issues.begin(), selection.issues.end());
    if (!plan.issues.empty()) return plan;
    const auto &selected = selection.selected;
    std::set<std::string> availabilityTargets;
    for (const auto &name : selected)
      for (const auto &use : targets.at(name)->artifactUses)
        availabilityTargets.insert(use.target);
    if (foreignIntermediate && produceFinal && !msvc && selectedPlatform.operatingSystem != NativeOperatingSystem::android &&
        selectedPlatform.operatingSystem != NativeOperatingSystem::wasi && selectedPlatform.operatingSystem != NativeOperatingSystem::macos)
    {
      if (const auto issue = native_final_artifact_toolchain_issue(selectedPlatform, targetToolchain ? targetToolchain->compilerFamily : "gcc"); !issue.empty())
      { plan.issues.push_back(issue); return plan; }
      if (std::any_of(selected.begin(), selected.end(), [&](const auto &name) {
            const auto kind = targets.at(name)->kind;
            return kind != TargetKind::static_library && kind != TargetKind::interface_library;
          }))
      { plan.issues.push_back("non-Linux executable/shared-library and Windows final targets require intermediate-only emission; this backend currently publishes only non-Windows static archives"); return plan; }
    }
    if (selectedPlatform.operatingSystem == NativeOperatingSystem::wasi && produceFinal && targetToolchain &&
        targetToolchain->compilerTarget.find("-wasip2") != std::string::npos &&
        std::any_of(selected.begin(), selected.end(), [&](const auto &name) { return targets.at(name)->kind == TargetKind::executable; }))
    { plan.issues.push_back("WASI Preview2 executables require component-aware linkage and publication; a core WebAssembly module does not establish that contract"); return plan; }
    if (selectedPlatform.operatingSystem == NativeOperatingSystem::wasi && produceFinal &&
        std::any_of(selected.begin(), selected.end(), [&](const auto &name) { return targets.at(name)->kind == TargetKind::shared_library; }))
    { plan.issues.push_back("WASI shared libraries and shared imports require an explicit dynamic-linking/runtime contract; select a static library or module"); return plan; }
    if (role == NativeBuildRole::target && std::any_of(selected.begin(), selected.end(), [&](const auto &name) { return targets.at(name)->hostTool; }))
    { plan.issues.push_back("host-tool targets are built for the host through generator references, not as target artifacts"); return plan; }
    if (cross && selectedPlatform.operatingSystem != NativeOperatingSystem::android && selectedPlatform.operatingSystem != NativeOperatingSystem::windows &&
        selectedPlatform.operatingSystem != NativeOperatingSystem::macos && produceFinal && std::any_of(selected.begin(), selected.end(), [&](const auto &name) {
        const auto &target = *targets.at(name); return native_target_is_imported(target) && target.kind == TargetKind::shared_library;
      }))
    { plan.issues.push_back("cross-target shared imports require target-aware runtime metadata, which is not yet supported"); return plan; }
    std::set<std::string> exposedTargets;
    if (requestedTarget) exposedTargets.insert(*requestedTarget);
    else if (!defaultTargets.empty()) exposedTargets = defaultTargets;
    else for (const auto &target : project.targets)
      if (target.defaultBuild && !target.hostTool && !native_target_is_imported(target) && target.kind != TargetKind::interface_library)
        exposedTargets.insert(target.name);
    if ((!controls.compilerArguments.empty() || !controls.linkerArguments.empty()) && exposedTargets.size() != 1)
    { plan.issues.push_back("temporary compiler/linker arguments require exactly one selected native target"); return plan; }
    if (!controls.empty())
      for (const auto &name : exposedTargets)
      {
        const auto &target = *targets.at(name);
        if (!controls.compilerArguments.empty() && (native_target_is_imported(target) || target.kind == TargetKind::interface_library))
        { plan.issues.push_back("compiler arguments require a locally compiled selected target: " + name); return plan; }
        if (requests_native_artifact(controls, NativeArtifactKind::disassembly) &&
            target.kind == TargetKind::interface_library)
        { plan.issues.push_back("disassembly requires a machine artifact; interface targets have no machine code: " + name); return plan; }
        if (requests_native_artifact(controls, NativeArtifactKind::link_map) &&
            (native_target_is_imported(target) || target.kind == TargetKind::interface_library || target.kind == TargetKind::static_library))
        { plan.issues.push_back("link-map requires a selected executable or shared-library link, not an archive or import: " + name); return plan; }
        if (!controls.linkerArguments.empty() && (native_target_is_imported(target) || target.kind == TargetKind::interface_library || target.kind == TargetKind::static_library))
        { plan.issues.push_back("linker arguments require a selected executable or shared-library link, not an archive or import: " + name); return plan; }
        if (controls.emit && (native_target_is_imported(target) || target.kind == TargetKind::interface_library))
          for (const auto category : *controls.emit)
            if ((category != NativeArtifactKind::artifact && category != NativeArtifactKind::disassembly) || target.kind == TargetKind::interface_library)
            { plan.issues.push_back("selected target does not produce the requested artifact category: " + name + ": " + std::string{to_string(category)}); return plan; }
      }
    // Unused imports and header-only consumption do not require an archive.
    // Resolve physical locations after roles and tool identities are known,
    // before observing artifact paths or linkage inputs.
    if (selectedProject)
    {
      std::set<std::string> referencedArtifacts;
      for (const auto &name : selected)
        for (const auto &reference : targets.at(name)->pathDefinitions)
          if (!reference.target.empty()) referencedArtifacts.insert(reference.target);
      for (auto &target : selectedProject->targets)
        if (!target.platformArtifacts.empty() && (referencedArtifacts.contains(target.name) ||
            (selected.contains(target.name) && (produceFinal || exposedTargets.contains(target.name)))))
        {
          auto projected = select_native_artifact(target, selectedPlatform);
          if (!projected.valid()) { plan.issues = std::move(projected.issues); return plan; }
          target = std::move(*projected.target);
        }
    }
    for (const auto &name : selected)
      for (const auto &requirement : targets.at(name)->systemRequirements)
        if (const auto issue = detail::native_system_requirement_issue(requirement.kind, *selectedPlatform.operatingSystem, msvc); !issue.empty())
        { plan.issues.push_back(issue + ": " + name + ".system: " + to_string(requirement)); return plan; }
    std::map<std::string, std::vector<std::string>> conditionalSources;
    std::optional<NativeSourcePlatform> sourcePlatform;
    for (const auto &name : selected)
    {
      const auto &target = *targets.at(name);
      const auto produced = generated ? generated->targets.find(name) : std::map<std::string, NativeGeneratedTargetInputs>::const_iterator{};
      if (target.sourceGroups.empty() && target.configuredSources.empty() && target.generatedSources.empty()) continue;
      if (!target.generatedSources.empty() && (!generated || produced == generated->targets.end() ||
          produced->second.sources.size() != target.generatedSources.size()))
      { plan.issues.push_back("generated sources have not been prepared for target: " + name); return plan; }
      if (!sourcePlatform) sourcePlatform = selectedPlatform;
      auto sources = select_native_sources(target, *sourcePlatform);
      if (!sources.valid()) { plan.issues = std::move(sources.issues); return plan; }
      for (std::size_t index = 0; index < target.configuredSources.size(); ++index)
        sources.sources.push_back(detail::native_command_path(plan.buildRoot / configured_file_directory(name, index, true) /
            detail::native_environment_path(target.configuredSources[index].output)));
      if (generated && produced != generated->targets.end())
        for (const auto &source : produced->second.sources)
        {
          if (!source.is_absolute()) { plan.issues.push_back("prepared generated source must be absolute"); return plan; }
          sources.sources.push_back(detail::native_command_path(source));
          plan.generatedSources.push_back({name, detail::native_command_path(source.filename()), source, false, UsageVisibility::private_});
        }
      if (sources.sources.empty() && target.kind != TargetKind::interface_library && !native_target_is_imported(target))
      { plan.issues.push_back("native target has no sources for the selected platform: " + name); return plan; }
      conditionalSources.emplace(name, std::move(sources.sources));
    }
    const auto sourcesOf = [&](const NativeTarget &target) -> const std::vector<std::string> & {
      const auto found = conditionalSources.find(target.name);
      return found == conditionalSources.end() ? target.sources : found->second;
    };
    if ((selectedPlatform.operatingSystem == NativeOperatingSystem::android ||
        (selectedPlatform.operatingSystem == NativeOperatingSystem::wasi && !native_disables_default_libraries(controls, environmentLinkOptions))) && produceFinal &&
        std::any_of(selected.begin(), selected.end(), [&](const auto &name) {
          const auto &target = *targets.at(name);
          return !native_target_is_imported(target) && (target.kind == TargetKind::executable || target.kind == TargetKind::shared_library);
        }) && (!targetToolchain || targetToolchain->compilerFamily != "clang" || targetToolchain->probeInputHashes.empty() ||
          (std::any_of(selected.begin(), selected.end(), [&](const auto &name) {
            const auto &target = *targets.at(name);
            return std::any_of(sourcesOf(target).begin(), sourcesOf(target).end(), [&](const auto &source) {
              return source_language(target, source) == NativeLanguage::cxx;
            });
          }) && targetToolchain->cxxStandardLibrary != "libc++")))
    { plan.issues.push_back(selectedPlatform.operatingSystem == NativeOperatingSystem::android ?
        "Android final artifacts require observed NDK-compatible target headers and runtimes; intermediate-only emission does not establish this capability" :
        "WASI final modules require observed compatible target headers and runtime inputs; compiler-only emission does not establish this capability"); return plan; }
    if (compileTest)
    {
      const auto found = targets.find(compileTest->target);
      if (!requestedTarget || *requestedTarget != compileTest->target || found == targets.end() ||
          (compileTest->kind != NativeTestKind::compile_fail && compileTest->kind != NativeTestKind::compile_pass) ||
          (compileTest->kind == NativeTestKind::compile_fail && (compileTest->expectedDiagnostic.empty() ||
              compileTest->expectedDiagnostic.size() > 1024 || found->second->kind != TargetKind::executable)) ||
          (compileTest->kind == NativeTestKind::compile_pass && (!compileTest->expectedDiagnostic.empty() || compileTest->expectedExitCode != 0)) ||
          !compileTest->arguments.empty() || !compileTest->runner.empty() || !compileTest->command.empty() || found->second->artifact ||
          found->second->kind == TargetKind::interface_library || found->second->defaultBuild || sourcesOf(*found->second).size() != 1)
      { plan.issues.push_back("compiler checks require an explicitly selected, nondefault compiled target with one source and a valid acceptance policy"); return plan; }
    }
    // Every selected target must retain a distinct artifact destination, even
    // when another target is already cached. Names are not output identities:
    // a static "core" and executable "libcore.a" otherwise share both their
    // final file and operation-local output, invalidating publication evidence.
    const bool hasConfiguredFiles = std::any_of(selected.begin(), selected.end(),
        [&](const auto &name) { return !targets.at(name)->configuredHeaders.empty() || !targets.at(name)->configuredSources.empty(); });
    std::set<fs::path> artifactDestinations{
        plan.buildRoot / "objects", plan.buildRoot / ".vix-runtime",
        plan.buildRoot / ".vix-staging"};
    if (hasConfiguredFiles) artifactDestinations.insert(plan.buildRoot / ".vix-generated");
    if (generated) artifactDestinations.insert(plan.buildRoot / ".vix-generators");
    if (controls.emit) artifactDestinations.insert(plan.buildRoot / "emitted");
    std::map<std::string, detail::NativeArtifactNames> artifactNames;
    for (const auto &name : selected)
    {
      const auto &target = *targets.at(name);
      if (target.kind == TargetKind::interface_library || native_target_is_imported(target)) continue;
      const auto names = detail::native_artifact_names(target, *selectedPlatform.operatingSystem);
      if (names.primary.size() > 255 || names.runtime.size() > 255)
      { plan.issues.push_back("native artifact filename exceeds 255 bytes: " + name + ".output-name"); return plan; }
      artifactNames.emplace(name, names);
      if (!detail::reserve_native_artifact_names(names, plan.buildRoot, artifactDestinations))
      { plan.issues.push_back("native targets have conflicting artifact output paths or aliases"); return plan; }
      if (msvc && target.kind != TargetKind::static_library)
      {
        for (const auto &suffix : std::vector<std::string>{profile != "release" ? ".pdb" : "", target.kind == TargetKind::shared_library ? ".lib" : ""})
          if (!suffix.empty() && !artifactDestinations.insert(plan.buildRoot / detail::native_environment_path(names.primary + suffix)).second)
          { plan.issues.push_back("native targets have conflicting associated output paths"); return plan; }
      }
    }


    bool needsC = std::any_of(selected.begin(), selected.end(), [&](const auto &name) {
      return std::any_of(targets.at(name)->pathDefinitions.begin(), targets.at(name)->pathDefinitions.end(),
          [](const auto &reference) { return reference.tool == "c"; });
    });
    for (const auto &name : selected)
      if (produceFinal || exposedTargets.contains(name))
      for (const auto &source : sourcesOf(*targets.at(name)))
        if (source_language(*targets.at(name), source) == NativeLanguage::c)
        {
          if (project.format == 1)
          { plan.issues.push_back("C sources require native manifest format 2"); return plan; }
          needsC = true;
        }
    std::optional<NativeToolchainIdentity> cObservation;
    if (needsC)
    {
      if (!native_environment_value(environment, "CFLAGS").value_or("").empty())
      { plan.issues.push_back("CFLAGS is not supported by the native Engine planner because its effects cannot be validated"); return plan; }
      if (!cToolchain) cObservation = native_toolchain_identity(plan.projectRoot, {}, observation, NativeLanguage::c, environment, plan.buildRoot, nullptr,
          NativeToolchainProbeMode::standard_library, targetToolchain ? targetToolchain->sysroot : fs::path{});
      const auto &cTools = cToolchain ? *cToolchain : *cObservation;
      cToolchain = &cTools;
      if (const auto finding = native_toolchain_observation_diagnostic(cTools, NativeLanguage::c))
      { plan.issues.push_back(finding->title); return plan; }
      if (const auto issue = native_toolchain_instrumentation_issue(cTools, diagnostics); !issue.empty())
      { plan.issues.push_back(issue); return plan; }
      if ((!cross && !native_host_toolchain_compatible(cTools)) ||
          (targetToolchain && (!cTools.dataLayout.valid() || !targetToolchain->dataLayout.valid() || cTools.dataLayout != targetToolchain->dataLayout)))
      { plan.issues.push_back("native C and C++ compiler data layouts must match the selected build context"); return plan; }
      if (targetToolchain && cTools.sysroot != targetToolchain->sysroot)
      { plan.issues.push_back("native C and C++ sysroots must match the selected target context"); return plan; }
      if (!native_toolchain_matches(cTools, selectedPlatform) || (cross && targetToolchain && cTools.compilerTarget != targetToolchain->compilerTarget))
      { plan.issues.push_back("native C compilation requires a matching compiler dialect, target and observed data layout"); return plan; }
      plan.cCompiler = cTools.compilerPath;

    }

    std::optional<NativeSdkUsage> sdkUsage = providedUsage;
    NativeSdkSelection sdkSelection;
    if (std::any_of(selected.begin(), selected.end(), [&](const auto &name) { return !targets.at(name)->sdkRequirements.empty(); }))
      sdkSelection = native_sdk_components(project.targets, requestedTarget, defaultTargets, produceFinal);
    if (!sdkSelection.valid()) { plan.issues = sdkSelection.issues; return plan; }
    const auto &requestedSdkComponents = sdkSelection.components;
    if (cross && (!sdkPrefix.empty() || !requestedSdkComponents.empty()) && !sdkUsage)
    { plan.issues.push_back("cross-target SDK include prefixes and usage require target-aware SDK metadata from their provider"); return plan; }
    if (sdkUsage)
      if (const auto issue = native_sdk_target_issue(*sdkUsage, selectedPlatform, targetToolchain); !issue.empty())
      { plan.issues.push_back(issue); return plan; }
    if (!requestedSdkComponents.empty())
    {
      if (sdkPrefix.empty())
      {
        plan.issues.emplace_back("native SDK component requirements need a selected Vix SDK");
        return plan;
      }
      if (!sdkUsage)
      {
        plan.issues.emplace_back("native SDK usage metadata is unavailable: provider did not supply resolved usage");
        return plan;
      }
      for (const auto &component : requestedSdkComponents)
        if (!sdkUsage->components.contains(component))
          plan.issues.emplace_back("selected SDK does not provide component " + component);
      if (!plan.issues.empty())
        return plan;
    }
    if (sdkUsage)
    {
      // A provider authenticates its metadata; Engine still enforces the
      // structural invariants required to consume the supplied requirements.
      std::vector<NativeTarget> components;
      for (const auto &[name, component] : sdkUsage->components)
      {
        if (component.name != name || (component.kind != "interface" &&
            component.kind != "static" && component.kind != "shared"))
          plan.issues.push_back("invalid resolved SDK component: " + name);
        if (component.kind != "interface" && component.library.empty())
          plan.issues.push_back("resolved SDK component lacks its library: " + name);
        for (const auto &system : component.systemRequirements)
          if (const auto issue = native_sdk_system_requirement_issue(system, *selectedPlatform.operatingSystem, msvc); !issue.empty())
            plan.issues.push_back("resolved SDK component " + name + ": " + issue);
        NativeTarget node;
        node.name = name;
        node.kind = TargetKind::interface_library;
        for (const auto &required : component.requiresComponents)
          node.uses.push_back({UsageVisibility::interface_, required});
        for (const auto &managed : component.managedRequirements)
          if (!sdkUsage->managedLibraries.contains(managed))
            plan.issues.push_back("resolved SDK component requires a missing managed library: " + managed);
        components.push_back(std::move(node));
      }
      std::vector<std::string> componentRoots;
      for (const auto &component : components) componentRoots.push_back(component.name);
      const auto closure = resolve_target_closure(components, componentRoots);
      for (const auto &issue : closure.issues)
        plan.issues.push_back("invalid resolved SDK requirements: " + issue);
      for (const auto &[name, library] : sdkUsage->managedLibraries)
      {
        const auto runtime = sdkUsage->managedRuntimeNames.find(name);
        const auto digest = sdkUsage->managedLibraryDigests.find(name);
        if (library.empty() || (runtime != sdkUsage->managedRuntimeNames.end() &&
            (runtime->second.empty() || runtime->second.find_first_of("/\\:\r\n") != std::string::npos ||
            runtime->second == "." || runtime->second == "..")) ||
            digest == sdkUsage->managedLibraryDigests.end() || digest->second.size() != 64 ||
            !std::all_of(digest->second.begin(), digest->second.end(), [](char byte) {
              return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'); }))
          plan.issues.push_back("invalid resolved managed SDK library: " + name);
      }
      if (!plan.issues.empty()) return plan;
    }
    plan.sdkUsage = sdkUsage;
    if (nativeSdk)
    {
      const auto &sdk = *providedUsage->nativeProject;
      NativeConfigurationInput document;
      document.path = sdk.declared_root() / "vix.toml";
      document.sha256 = sdk.manifest_identity();
      document.sourceRootAtLoad = sdk.source_root();
      document.maximumBytes = 16u * 1024u * 1024u;
      plan.configurationInputs.push_back(std::move(document));
      if (produceFinal && !sdk.artifact_digests().empty())
      {
        std::set<fs::path> retained;
        const auto retain = [&](const fs::path &file) {
          if (!retained.insert(file).second) return true;
          const auto relative = file.lexically_relative(sdk.declared_root()).generic_u8string();
          const auto expected = sdk.artifact_digests().find(std::string{relative.begin(), relative.end()});
          if (expected == sdk.artifact_digests().end())
          { plan.issues.push_back("selected native SDK artifact lacks its provider SHA-256: " + detail::native_command_path(file)); return false; }
          std::error_code error;
          const auto physical = fs::canonical(file, error);
          if (error || !vix::engine::detail::physical_relative_locator(physical, sdk.source_root()))
          { plan.issues.push_back("selected native SDK artifact is missing or escaped its source root"); return false; }
          NativeConfigurationInput input;
          input.path = file; input.sha256 = expected->second;
          input.resolvedPathAtLoad = physical;
          input.maximumBytes = 256u * 1024u * 1024u;
          plan.configurationInputs.push_back(std::move(input));
          return true;
        };
        for (const auto &name : sdkBinaryTargets)
        {
          const auto &target = *targets.at(name);
          if (!target.artifact)
          { plan.issues.push_back("selected native SDK library has no resolved artifact"); return plan; }
          if (!retain(detail::native_environment_path(*target.artifact))) return plan;
          if (target.runtime && target.runtime->file &&
              !retain(detail::native_environment_path(*target.runtime->file))) return plan;
        }
      }
    }
    std::optional<fs::path> selectedArchiver;
    const auto archiverPath = [&]() -> const std::optional<fs::path> & {
      if (!selectedArchiver)
      {
        selectedArchiver = detail::resolve_native_archiver(plan.compiler, targetToolchain ? targetToolchain->compilerTarget : std::string_view{}, plan.projectRoot, environment,
            targetToolchain ? targetToolchain->compilerFamily : std::string_view{});
        if (!selectedArchiver) plan.issues.push_back(foreignIntermediate ? "native target archiver was not found; select a compatible AR or provide llvm-ar beside the compiler or on PATH" : "native archiver was not found");
      }
      return selectedArchiver;
    };
    std::map<std::string, std::vector<CompileDefinitions>> pathDefinitions;
    for (const auto &name : selected)
      for (const auto &reference : targets.at(name)->pathDefinitions)
      {
        fs::path location;
        if (!reference.target.empty())
        {
          const auto &producer = *targets.at(reference.target);
          if ((role == NativeBuildRole::target && producer.hostTool) || (producer.artifact && producer.artifactRole != role))
          { plan.issues.push_back("artifact definition producer role is incompatible with its build context: " + name + "." + reference.name); return plan; }
          location = producer.artifact ? (plan.projectRoot / *producer.artifact).lexically_normal() :
              plan.buildRoot / detail::native_artifact_names(producer, *selectedPlatform.operatingSystem).primary;
        }
        else if (!reference.source.empty())
        {
          const auto owner = argumentRoots.find(name);
          const std::u8string path(reference.source.begin(), reference.source.end());
          location = owner == argumentRoots.end() ? plan.projectRoot : owner->second;
          if (reference.source != ".") location = (location / fs::path{path}).lexically_normal();
        }
        else if (reference.tool == "c") location = detail::native_environment_path(plan.cCompiler);
        else if (reference.tool == "c++") location = detail::native_environment_path(plan.compiler);
        else if (reference.tool == "archiver")
        {
          const auto &archiver = archiverPath();
          if (!archiver) return plan;
          location = *archiver;
        }
        else { plan.issues.push_back("invalid native tool path definition: " + name + "." + reference.name); return plan; }
        if (location.empty()) { plan.issues.push_back("selected tool path is unavailable: " + name + "." + reference.name); return plan; }
        pathDefinitions[name].push_back({reference.visibility, {reference.name + "=" + detail::native_path_literal(location)}});
      }
    if (controls.retainInputSnapshots) plan.resolvedPathDefinitions = pathDefinitions;

    std::error_code ec;
    fs::create_directories(plan.buildRoot, ec);
    if (ec)
    {
      plan.issues.emplace_back("cannot create native Engine build directory: " +
                               ec.message());
      return plan;
    }
    std::map<std::string, std::vector<IncludeRequirement>> configuredIncludes;
    if (generated)
    {
      plan.configurationInputs.insert(plan.configurationInputs.end(), generated->observations.begin(), generated->observations.end());
      plan.generatedFileSets = generated->outputSets;
      plan.inheritedInputSnapshots = generated->hostInputs;
      for (const auto &files : plan.generatedFileSets)
      {
        if (!files) { plan.issues.push_back("prepared generation has an empty output-set reference"); return plan; }
        for (const auto &file : files->files)
          for (auto directory = (files->directory / fs::path{file.name}).parent_path(); ; directory = directory.parent_path())
          {
            plan.generatedDirectories.insert(directory);
            if (directory == files->directory || directory == directory.parent_path()) break;
          }
      }
      for (const auto &name : selected)
      {
        const auto found = generated->targets.find(name);
        if ((!targets.at(name)->generatedIncludes.empty() || !targets.at(name)->generatorUses.empty()) && found == generated->targets.end())
        { plan.issues.push_back("generated requirements have not been prepared for target: " + name); return plan; }
        if (found != generated->targets.end()) configuredIncludes[name] = found->second.includes;
      }
    }
    if (hasConfiguredFiles && !prepare_configured_files(plan, targets, selected, configuredIncludes, observation))
      return plan;
    std::set<fs::path> generatedContentFiles;
    for (const auto &files : plan.generatedFileSets)
      for (const auto &file : files->files) generatedContentFiles.insert(files->directory / fs::path{file.name});
    // Configured files are also owned, content-verified generated inputs. A
    // replacement timestamp must not invalidate an already verified cache hit.
    for (const auto &header : plan.configuredHeaders) generatedContentFiles.insert(header.path);
    for (const auto &source : plan.configuredSources) generatedContentFiles.insert(source.path);
    std::set<fs::path> generatedSourcePaths;
    for (const auto &source : plan.configuredSources) generatedSourcePaths.insert(source.path);
    for (const auto &source : plan.generatedSources) generatedSourcePaths.insert(source.path);
    vix::engine::InputFingerprintSession inputFingerprints;
    detail::NativeDriverLinkObservationSession runtimeObservations;
    auto &toolFingerprints = compilerInputs ? *compilerInputs : inputFingerprints;
    const auto compilerBefore = toolFingerprints.file_observation_identity(detail::native_environment_path(plan.compiler));
    const auto cCompilerBefore = plan.cCompiler.empty() ? compilerBefore : toolFingerprints.file_observation_identity(detail::native_environment_path(plan.cCompiler));
    const auto compilerContent = toolFingerprints.file_content_identity(detail::native_environment_path(plan.compiler));
    const auto cCompilerContent = plan.cCompiler.empty() || plan.cCompiler == plan.compiler
        ? compilerContent : toolFingerprints.file_content_identity(detail::native_environment_path(plan.cCompiler));
    if (!compilerContent || !cCompilerContent || !toolFingerprints.valid())
    { plan.issues.push_back("cannot observe selected native compiler content"); return plan; }
    if (targetToolchain && (targetToolchain->compilerPath != plan.compiler ||
        targetToolchain->executableContentIdentity != *compilerContent || !native_toolchain_matches(*targetToolchain, selectedPlatform)))
    { plan.issues.push_back("native target toolchain must match the selected observed compiler and its content"); return plan; }
    auto compilerObservations = std::make_shared<std::map<fs::path, std::string>>();
    const auto retainObservedInput = [&](const fs::path &path, const std::optional<std::string> &before) {
      const auto after = toolFingerprints.file_observation_identity(path);
      if (!before || !after || *before != *after) return false;
      compilerObservations->emplace(path, *after); return true;
    };
    if (!retainObservedInput(detail::native_environment_path(plan.compiler), compilerBefore) ||
        (!plan.cCompiler.empty() && !retainObservedInput(detail::native_environment_path(plan.cCompiler), cCompilerBefore)))
    { plan.issues.push_back("native compiler changed or cannot be observed reliably during planning"); return plan; }
    plan.compilerObservations = compilerObservations;
    // A selected prefix only changes compilation when it contributes an
    // include directory (or resolved SDK usage). Observe the lookup once so
    // all translation units use the same decision, and reject changes before
    // execution/publication without making an unused prefix a cache input.
    std::optional<fs::path> selectedSdkInclude;
    if (!sdkPrefix.empty())
    {
      const auto directory = fs::absolute(sdkPrefix).lexically_normal() / "include";
      const auto before = toolFingerprints.file_observation_identity(directory);
      std::error_code includeError;
      if (fs::is_directory(directory, includeError) && !includeError)
        selectedSdkInclude = directory;
      if (!retainObservedInput(directory, before))
      { plan.issues.push_back("native SDK include lookup changed or cannot be observed during planning"); return plan; }
    }
    const auto retainProbe = [&](const NativeToolchainIdentity *toolchain) {
      if (!toolchain) return true;
      for (const auto &[path, hash] : toolchain->probeInputHashes)
      {
        if (toolFingerprints.sha256_file_identity_bounded(path, detail::CompilerProbeInputs::fileBytes) != hash) return false;
        const auto previous = std::find_if(plan.toolchainInputs.begin(), plan.toolchainInputs.end(),
            [&](const auto &input) { return input.path == path; });
        if (previous == plan.toolchainInputs.end()) plan.toolchainInputs.push_back({path, hash, false, {}, {}, {}, detail::CompilerProbeInputs::fileBytes});
        else if (previous->sha256 != hash) return false;
      }
      for (const auto &[path, expected] : toolchain->probeObservations)
      {
        if (toolFingerprints.file_observation_identity(path, !vix::engine::detail::is_native_file_binding_identity(expected)) != expected) return false;
        if (!detail::merge_native_path_observation(*compilerObservations, path, expected, toolFingerprints)) return false;
      }
      return true;
    };
    if (!retainProbe(targetToolchain) || !retainProbe(cToolchain))
    { plan.issues.push_back("compiler metadata inputs changed after their observed probe"); return plan; }
    if (!environment)
    {
      for (const auto name : detail::shared_tool_environment)
        plan.inputSnapshot.inheritedEnvironment.emplace(name, detail::inherited_environment_identity(name));
      for (const auto name : detail::native_platform_tool_environment(selectedPlatform))
        plan.inputSnapshot.inheritedEnvironment.emplace(name, detail::inherited_environment_identity(name));
      for (const auto *name : {"CPPFLAGS", "CXXFLAGS", "CFLAGS", "LDFLAGS"})
        plan.inputSnapshot.inheritedEnvironment.emplace(name, detail::inherited_environment_identity(name));
    }
    const std::string buildFingerprint = sha256_hex(
        std::string{"native-machine-output-validation-v1\n"} +
        (selectedPlatform.operatingSystem == NativeOperatingSystem::windows ? std::string{"native-pe-runtime-metadata-validation-v1\n"} : std::string{}) +
        (selectedPlatform.operatingSystem == NativeOperatingSystem::wasi ? std::string{"native-wasm-memory-validation-v1\n"} : std::string{}) +
        // Older receipts did not validate Mach-O loader strings. Requalify
        // those objects/artifacts once before retaining the stronger contract.
        (selectedPlatform.operatingSystem == NativeOperatingSystem::macos ? std::string{"native-apple-platform-validation-v2\n"} : std::string{}) +
        (role == NativeBuildRole::host ? std::string{"host\n"} : std::string{}) + plan.compilerIdentity + "\ncompiler-content-v1:" + *compilerContent + ":" + *cCompilerContent + "\n" + std::string{profile} + "\n" +
        std::to_string(static_cast<int>(diagnostics)) + "\n" +
        detail::native_command_path(plan.projectRoot) + "\n" +
        ((sdkPrefix.empty() || (!sdkUsage && !selectedSdkInclude))
             ? std::string{}
             : detail::native_command_path(fs::absolute(sdkPrefix).lexically_normal())) +
        "\n" + (sdkUsage ? sdkUsage->fingerprint + native_sdk_target_identity(*sdkUsage) : std::string{}) +
        "\n" + native_compiler_environment_identity(plan.compiler, observation, plan.projectRoot, cToolchain, environment,
            &toolFingerprints, compilerObservations.get(), targetToolchain ? targetToolchain->compilerTarget : std::string{}, targetToolchain ? targetToolchain->sysroot : fs::path{},
            targetToolchain ? targetToolchain->compilerFamily : std::string_view{}));
    plan.configurationIdentity = buildFingerprint;
    const auto operation =
        std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) +
        "-" + std::to_string(operationCounter.fetch_add(1));
    vix::engine::ObjectCache objectCache(plan.buildRoot);
    if (!objectCache.ensure_layout())
    {
      plan.issues.emplace_back("cannot initialize native Engine object cache");
      return plan;
    }
    auto namespacePolicy = std::make_shared<NativeIncludeNamespacePolicy>();
    namespacePolicy->excludedDirectories = {plan.projectRoot / ".vix", plan.buildRoot};
    if (!projectedOutput.empty())
    {
      std::error_code error;
      const auto parent = fs::canonical(projectedOutput.parent_path(), error);
      if (error) { plan.issues.push_back("standalone output directory must already exist"); return plan; }
      const auto output = parent / projectedOutput.filename();
      namespacePolicy->excludedDirectories.insert(output);
      namespacePolicy->excludedDirectories.insert(vix::engine::detail::standalone_receipt_path(output));
      namespacePolicy->excludedDirectories.insert(vix::engine::detail::runtime_bundle_root(parent));
    }
    namespacePolicy->sourceRoots.insert(plan.projectRoot);
    for (const auto &[name, root] : argumentRoots)
    {
      (void)name;
      namespacePolicy->sourceRoots.insert(root);
      namespacePolicy->excludedDirectories.insert(root / ".vix");
    }
    if (sdkUsage)
      for (const auto &[component, usage] : sdkUsage->components)
      {
        (void)component;
        for (const auto &include : usage.includes) namespacePolicy->sourceRoots.insert(include);
      }
    if (nativeSdk) namespacePolicy->sourceRoots.insert(providedUsage->nativeProject->declared_root());
    namespacePolicy->generatedDirectories = plan.generatedDirectories;
    for (const auto &[name, groups] : configuredIncludes)
    {
      (void)name;
      for (const auto &group : groups)
        for (const auto &path : group.paths) namespacePolicy->generatedDirectories.insert(fs::path{path});
    }
    for (const auto &source : generatedSourcePaths) namespacePolicy->generatedDirectories.insert(source.parent_path());
    plan.includeNamespacePolicy = namespacePolicy;
    detail::IncludeNamespaceSession includeNamespaces(*namespacePolicy, inputFingerprints);
    std::map<std::string, NativeTarget> runtimeTargets;
    auto runtimeView = targets;
    auto runtimeSelection = selected;
    std::set<std::string> sdkRuntimeProviders;
    if (produceFinal && sdkUsage)
    {
      for (const auto &name : selected) runtimeTargets.emplace(name, *targets.at(name));
      if (!detail::append_sdk_runtime_targets(plan, runtimeTargets, sdkRuntimeProviders, role, inputFingerprints, selectedPlatform)) return plan;
      runtimeView.clear(); runtimeSelection.clear();
      for (const auto &[name, target] : runtimeTargets) { runtimeView.emplace(name, &target); runtimeSelection.insert(name); }
    }
    const auto importedRuntimes = produceFinal ? detail::inspect_imported_runtimes(plan, runtimeView, runtimeSelection, role, inputFingerprints, selectedPlatform, targetToolchain, *compilerObservations, sdkRuntimeProviders, preparedLibraries) : detail::ImportedRuntimeLibraries{};
    if (!plan.issues.empty()) return plan;
    std::map<std::tuple<std::string, NativeLanguage, bool, std::vector<std::string>, NativeArtifactKind>, detail::NativeLtoTools> ltoTools;
    const auto observeLto = [&](NativeLanguage language, bool linking,
        const std::vector<std::string> &toolOptions,
        NativeArtifactKind emission = NativeArtifactKind::object) -> const detail::NativeLtoTools & {
      const auto &compilerPath = language == NativeLanguage::c ? plan.cCompiler : plan.compiler;
      const auto key = std::tuple{compilerPath, language, linking, toolOptions, emission};
      auto found = ltoTools.find(key);
      if (found == ltoTools.end())
      {
        // Metadata and tool choices belong to this same planning phase. Reuse
        // its fingerprint session, then retain fresh publication-time checks.
        const auto *known = language == NativeLanguage::c ? cToolchain : targetToolchain;
        auto tools = known && known->compilerPath == compilerPath ?
            detail::observe_native_driver_tools(compilerPath, language, plan.projectRoot,
                toolOptions, linking, true, known->compilerFamily, known->compilerTarget,
                observation, &toolFingerprints, environment, known->sysroot, emission) :
            detail::observe_native_lto_tools(compilerPath, language, plan.projectRoot,
                toolOptions, linking, observation, &toolFingerprints, environment, plan.buildRoot,
                targetToolchain ? targetToolchain->sysroot : fs::path{}, emission);
        if (!tools.valid()) plan.issues.push_back(tools.issue);
        else for (const auto &input : tools.inputs)
        {
          const auto previous = std::find_if(plan.toolchainInputs.begin(), plan.toolchainInputs.end(), [&](const auto &item) {
            return item.path == input.path;
          });
          if (previous == plan.toolchainInputs.end()) plan.toolchainInputs.push_back(input);
          else if (previous->sha256 != input.sha256 ||
              (previous->resolvedPathAtLoad && previous->resolvedPathAtLoad != input.resolvedPathAtLoad))
            plan.issues.push_back("interprocedural optimization tool changed during planning");
          else previous->resolvedPathAtLoad = input.resolvedPathAtLoad;
        }
        found = ltoTools.emplace(key, std::move(tools)).first;
      }
      return found->second;
    };
    std::map<std::tuple<std::string, NativeLanguage, NativeArtifactKind>, detail::NativeLtoTools> compilerStages;
    const auto observeCompilerStage = [&](NativeLanguage language, NativeArtifactKind emission) -> const detail::NativeLtoTools & {
      const auto &compilerPath = language == NativeLanguage::c ? plan.cCompiler : plan.compiler;
      const auto key = std::tuple{compilerPath, language, emission};
      auto found = compilerStages.find(key);
      if (found == compilerStages.end())
      {
        detail::NativeLtoTools tools;
        const auto *known = language == NativeLanguage::c ? cToolchain : targetToolchain;
        if (emission == NativeArtifactKind::preprocessed && known && known->compilerFamily != "msvc" && known->compilerPath == compilerPath &&
            !known->compilerProgramsIdentity.empty())
        {
          tools.identity = known->compilerProgramsIdentity;
          tools.observations = known->probeObservations;
        }
        else tools = detail::observe_native_driver_tools(compilerPath, language, plan.projectRoot, {}, false, false,
            known ? known->compilerFamily : "gcc", known ? known->compilerTarget : "",
            observation, &toolFingerprints, environment, known ? known->sysroot : fs::path{}, emission);
        if (!tools.valid()) plan.issues.push_back(tools.issue);
        else
        {
          if (known && known->compilerFamily == "msvc" && !known->compilerProgramsIdentity.empty() &&
              tools.identity != known->compilerProgramsIdentity)
            plan.issues.push_back("MSVC compiler toolset changed after its metadata observation");
          for (const auto &input : tools.inputs)
          {
            const auto previous = std::find_if(plan.toolchainInputs.begin(), plan.toolchainInputs.end(),
                [&](const auto &entry) { return entry.path == input.path; });
            if (previous == plan.toolchainInputs.end()) plan.toolchainInputs.push_back(input);
            else if (previous->sha256 != input.sha256 || (previous->resolvedPathAtLoad && previous->resolvedPathAtLoad != input.resolvedPathAtLoad))
              plan.issues.push_back("compiler execution input changed during planning");
          }
          for (const auto &[path, expected] : tools.observations)
          {
            if (!detail::merge_native_path_observation(*compilerObservations, path, expected, toolFingerprints) ||
                compilerObservations->size() > detail::CompilerProbeInputs::observationLimit)
              plan.issues.push_back("compiler execution tool changed during planning or exceeded its observation limit");
          }
        }
        found = compilerStages.emplace(key, std::move(tools)).first;
      }
      return found->second;
    };
    std::map<std::string, fs::path> artifacts;
    std::map<std::string, fs::path> executionArtifacts;
    // On COFF a DLL is the runtime artifact, while its import library is the link operand.
    std::map<std::string, fs::path> executionImportLibraries;
    std::map<std::string, std::string> stablePublicationPaths;
    std::optional<fs::path> linkTemporaryDirectory;
    std::map<fs::path, std::string> importedContentIdentities;
    std::map<std::string, bool> dirtyTargets;
    std::map<std::string, bool> sharedClosures;
    std::map<std::string, bool> cxxObjects;
    std::map<std::string, std::vector<std::string>> compileTaskIds;

    const auto appendSdkCompile = [&](const std::string &root, std::set<std::string> &seen,
        std::vector<std::string> &includes, std::vector<std::string> &definitions,
        std::vector<std::string> &options)
    {
      if (!sdkUsage) return;
      std::vector<std::string> pending{root};
      while (!pending.empty())
      {
        auto name = std::move(pending.back()); pending.pop_back();
        if (!seen.insert(name).second) continue;
        const auto &component = sdkUsage->components.at(name);
        if (const auto issue = msvc ? validate_msvc_sanitizer_options(diagnostics, component.compileOptions) : validate_gnu_sanitizer_options(diagnostics, component.compileOptions))
        {
          plan.issues.push_back("resolved SDK component " + name + ": " +
              std::string{sanitizer_option_issue_message(*issue)});
          return;
        }
        if (std::any_of(component.compileOptions.begin(), component.compileOptions.end(), [](const auto &option) {
              return option.starts_with("-std=") || option.starts_with("--std=") ||
                  option == "-std" || option == "--std" || option == "-ansi";
            }))
        {
          plan.issues.push_back("resolved SDK component " + name +
              ": raw language-standard overrides require a native target standard declaration");
          return;
        }
        const auto msvcOptions = msvc ? detail::resolve_native_compiler_arguments(component.compileOptions, plan.projectRoot, "msvc") : detail::NativeCompilerArguments{};
        if (!msvcOptions.issue.empty()) { plan.issues.push_back("resolved SDK component " + name + ": " + msvcOptions.issue); return; }
        if (const auto index = msvc ? std::nullopt : detail::untracked_compile_option(component.compileOptions))
        {
          plan.issues.push_back("resolved SDK component " + name +
              ": unsupported or untracked SDK compile option at argument " + std::to_string(*index + 1) +
              "; use resolved include/definition fields and native compile requirements");
          return;
        }
        for (const auto &include : component.includes) includes.push_back(detail::native_command_path(include));
        definitions.insert(definitions.end(), component.definitions.begin(), component.definitions.end());
        options.insert(options.end(), component.compileOptions.begin(), component.compileOptions.end());
        for (const auto &system : component.systemRequirements)
          if (const auto requirement = native_sdk_system_requirement(system);
              requirement && requirement->kind == SystemRequirementKind::threads && !msvc)
            options.push_back("-pthread");
        for (auto required = component.requiresComponents.rbegin(); required != component.requiresComponents.rend(); ++required)
          pending.push_back(*required);
      }
    };
    const auto appendPublicSdkCompile = [&](const std::string &root,
        std::set<std::string> &seenTargets, std::set<std::string> &seenComponents,
        std::vector<std::string> &includes, std::vector<std::string> &definitions,
        std::vector<std::string> &options)
    {
      if (!sdkUsage) return;
      std::vector<const NativeTarget *> pending{targets.at(root)};
      while (!pending.empty())
      {
        const auto *dependency = pending.back(); pending.pop_back();
        if (!seenTargets.insert(dependency->name).second) continue;
        for (const auto &requirement : dependency->sdkRequirements)
          if (requirement.visibility != UsageVisibility::private_)
            appendSdkCompile(requirement.component, seenComponents, includes, definitions, options);
        for (auto use = dependency->uses.rbegin(); use != dependency->uses.rend(); ++use)
          if (use->visibility != UsageVisibility::private_) pending.push_back(targets.at(use->target));
      }
    };

    std::size_t emittedMetadataBytes = 0;
    const auto planTarget = [&](const std::string &name)
    {
      const NativeTarget &target = *targets.at(name);
      if (selectedPlatform.operatingSystem == NativeOperatingSystem::macos && target.sharedVersion)
      {
        const auto version = detail::native_apple_library_version(target.sharedVersion->version);
        const auto abi = detail::native_apple_library_version(target.sharedVersion->abi);
        if (!version || !abi || *abi > *version)
        { plan.issues.push_back(name + ".shared-version: macOS requires major[.minor[.patch]] within 16/8/8-bit version limits and compatibility <= current version"); return false; }
      }
      const auto ipo = native_interprocedural_optimization(target, profile);
      const bool exposed = exposedTargets.contains(name);
      if (!produceFinal && !exposed)
      {
        artifacts[name] = fs::path{}; executionArtifacts[name] = fs::path{}; dirtyTargets[name] = false;
        cxxObjects[name] = false; sharedClosures[name] = false;
        return true;
      }
      const auto owner = argumentRoots.find(name);
      const auto extra = detail::resolve_native_compiler_arguments(
          exposed ? controls.compilerArguments : std::vector<std::string>{}, owner == argumentRoots.end() ? plan.projectRoot : owner->second,
          targetToolchain ? targetToolchain->compilerFamily : "gcc");
      if (!extra.issue.empty()) { plan.issues.push_back(extra.issue); return false; }
      if (foreignIntermediate && selectedPlatform.operatingSystem != NativeOperatingSystem::android && ipo.value_or(false))
      { plan.issues.push_back("non-Linux cross emission does not yet support interprocedural optimization"); return false; }
      const auto emit = [&](NativeArtifactKind category, const fs::path &path, const fs::path &source,
          const std::vector<std::string> &command, std::string producer) {
        if (!exposed || !requests_native_artifact(controls, category)) return;
        if (plan.emittedArtifacts.size() >= 16384)
        { plan.issues.push_back("native emission exceeds 16384 output records"); return; }
        constexpr std::size_t budget = 16 * 1024 * 1024;
        const auto retain = [&](std::string_view value) {
          if (value.size() > budget - emittedMetadataBytes) return false;
          emittedMetadataBytes += value.size(); return true;
        };
        if (!retain(name) || !retain(detail::native_command_path(source)) || !retain(detail::native_command_path(path)) || !retain(producer) ||
            !retain(plan.compilerIdentity) || !retain(plan.configurationIdentity) ||
            std::any_of(command.begin(), command.end(), [&](const auto &argument) { return !retain(argument); }))
        { plan.issues.push_back("native emission metadata exceeds 16 MiB"); return; }
        plan.emittedArtifacts.push_back({category, name, source, path, std::move(producer), plan.compilerIdentity,
            std::string{profile}, plan.configurationIdentity, command, {}, {}});
      };
      const bool compileProbe = compileTest && name == compileTest->target;
      bool dependencyDirty = false;
      bool sharedClosure = target.kind == TargetKind::shared_library;
      for (const auto &use : target.uses)
      {
        sharedClosure = sharedClosure || sharedClosures.at(use.target);
        if (target.kind == TargetKind::interface_library || use.visibility != UsageVisibility::interface_)
          dependencyDirty = dependencyDirty || dirtyTargets.at(use.target);
      }
      sharedClosures[name] = sharedClosure;

      const fs::path targetOutput = target.kind == TargetKind::interface_library || native_target_is_imported(target) ? fs::path{} :
          plan.buildRoot / detail::native_environment_path(artifactNames.at(name).primary);
      if (target.kind == TargetKind::interface_library)
      {
        artifacts[name] = fs::path{};
        executionArtifacts[name] = fs::path{};
        dirtyTargets[name] = dependencyDirty;
        return true;
      }

      if (target.artifact)
      {
        if (target.artifactRole != role)
        { plan.issues.push_back("imported library role is incompatible with its build context: " + name); return false; }
        const auto input = (plan.projectRoot / detail::native_environment_path(*target.artifact)).lexically_normal();
        std::error_code inputError;
        if (!fs::is_regular_file(input, inputError) || inputError)
        { plan.issues.push_back("imported artifact file does not exist: " + detail::native_command_path(input)); return false; }
        const auto before = file_content_identity(input, {}, &inputFingerprints);
        if (!before)
        { plan.issues.push_back("cannot read imported native library"); return false; }
        if (target.kind == TargetKind::static_library)
        {
          char magic[8]{};
          std::ifstream archive(input, std::ios::binary);
          archive.read(magic, static_cast<std::streamsize>(sizeof(magic)));
          const std::string_view header{magic, sizeof(magic)};
          if (header == "!<thin>\n")
          { plan.issues.push_back("thin archive imports require an explicit member input closure and are not supported"); return false; }
          if (archive.gcount() != static_cast<std::streamsize>(sizeof(magic)) || header != "!<arch>\n")
          { plan.issues.push_back("imported static library must be a self-contained archive"); return false; }
          const auto machine = inspect_native_artifact(input);
          if (const auto issue = native_artifact_target_issue(machine, selectedPlatform, true); !issue.empty())
          { plan.issues.push_back("imported native library: " + name + ": " + issue); return false; }
        }
        const auto after = file_content_identity(input, {}, &inputFingerprints);
        if (!after || before != after)
        { plan.issues.push_back("imported native library changed while being inspected"); return false; }
        const auto [observed, inserted] = importedContentIdentities.emplace(input, *after);
        if (!inserted && observed->second != *after)
        { plan.issues.push_back("imported native library changed during native planning"); return false; }
        if (retainInputSnapshot)
        {
          const auto snapshot = inputFingerprints.compute_input_hash(input, {});
          if (!snapshot) { plan.issues.push_back("cannot snapshot host imported library"); return false; }
          plan.inputSnapshot.files.emplace(input, *snapshot);
        }
        if (availabilityTargets.contains(name))
          plan.inputSnapshot.artifactContents.emplace(input, *after);
        artifacts[name] = input;
        executionArtifacts[name] = input;
        dirtyTargets[name] = false;
        cxxObjects[name] = target.language.value_or(NativeLanguage::cxx) == NativeLanguage::cxx;
        plan.artifacts.push_back({name, target.kind, input, true, role});
        plan.artifacts.back().linkFile = input;
        emit(NativeArtifactKind::artifact, input, {}, {}, target.runtime ? "verified imported shared library" : "imported native archive");
        return true;
      }

      std::vector<fs::path> objects;
      std::map<fs::path, std::string> verifiedObjectHashes;
      bool ownDirty = false;
      cxxObjects[name] = false;
      std::set<std::string> visitedRequirements;
      std::set<std::string> visitedSdkTargets, visitedSdkComponents;
      std::vector<std::string> includes, definitions;
      std::set<std::string> systemIncludes;
      bool threads = false;
      const auto projectStandard = project.cxxStandard.value_or(CxxStandard::cxx20);
      auto cxxStandard = target.cxxStandard.value_or(projectStandard);
      auto cStandard = target.cStandard.value_or(project.cStandard.value_or(CStandard::c17));
      const auto &sources = sourcesOf(target);
      const bool hasCxx = std::any_of(sources.begin(), sources.end(), [&](const auto &source) {
        return source_language(target, source) == NativeLanguage::cxx;
      });
      NativeCompileOptions compile;
      NativeCompileOptions publicPolicy, privatePolicy;
      for (const auto &requirement : target.compileRequirements)
        if (requirement.visibility != UsageVisibility::interface_)
        {
          if (const auto field = detail::merge_compile_options(requirement.options, compile, hasCxx, false))
          { plan.issues.push_back("incompatible native compile requirement '" + std::string{*field} + "' for target " + name); return false; }
          detail::override_compile_policy(requirement.options,
              requirement.visibility == UsageVisibility::private_ ? privatePolicy : publicPolicy);
        }
      std::vector<std::string> sdkCompileOptions;
      for (const auto &group : target.includes)
        if (group.visibility != UsageVisibility::interface_)
        {
          includes.insert(includes.end(), group.paths.begin(), group.paths.end());
          if (group.system) systemIncludes.insert(group.paths.begin(), group.paths.end());
        }
      if (const auto configured = configuredIncludes.find(name); configured != configuredIncludes.end())
        for (const auto &group : configured->second)
          if (group.visibility != UsageVisibility::interface_)
            includes.insert(includes.end(), group.paths.begin(), group.paths.end());
      for (const auto &group : target.definitions)
        if (group.visibility != UsageVisibility::interface_)
          definitions.insert(definitions.end(), group.values.begin(), group.values.end());
      if (const auto found = pathDefinitions.find(name); found != pathDefinitions.end())
        for (const auto &group : found->second)
          if (group.visibility != UsageVisibility::interface_)
            definitions.insert(definitions.end(), group.values.begin(), group.values.end());
      for (const auto &requirement : target.systemRequirements)
        if (requirement.visibility != UsageVisibility::interface_ && requirement.kind == SystemRequirementKind::threads)
          threads = true;
      for (const auto &use : target.uses)
        if (use.visibility != UsageVisibility::interface_)
        {
          std::string conflict;
          if (!append_requirements(targets, use.target, visitedRequirements, includes, systemIncludes, definitions, threads,
              projectStandard, cxxStandard, ownerCMinima, project.cStandard, cStandard, compile, hasCxx, conflict, configuredIncludes, pathDefinitions))
          { plan.issues.push_back("target " + name + ": " + conflict); return false; }
        }
      for (const auto &requirement : target.sdkRequirements)
        if (requirement.visibility != UsageVisibility::interface_)
          appendSdkCompile(requirement.component, visitedSdkComponents, includes, definitions, sdkCompileOptions);
      for (const auto &use : target.uses)
        if (use.visibility != UsageVisibility::interface_)
          appendPublicSdkCompile(use.target, visitedSdkTargets, visitedSdkComponents,
              includes, definitions, sdkCompileOptions);
      if (!plan.issues.empty()) return false;
      for (const auto &option : sdkCompileOptions)
      {
        NativeCompileOptions sdk;
        if (option == "-fexceptions") sdk.exceptions = true;
        else if (option == "-fno-exceptions") sdk.exceptions = false;
        else if (option == "-frtti") sdk.rtti = true;
        else if (option == "-fno-rtti") sdk.rtti = false;
        else if (option == "-fPIC" || option == "-fpic") sdk.pic = true;
        else if (option == "-fno-PIC" || option == "-fno-pic") sdk.pic = false;
        if (const auto field = detail::merge_compile_options(sdk, compile, hasCxx))
        { plan.issues.push_back("target " + name + ": incompatible SDK compile requirement '" + std::string{*field} + "'"); return false; }
      }
      if (compile.assertions.value_or(false) && std::any_of(definitions.begin(), definitions.end(),
          [](const auto &definition) { return detail::native_macro_identifier(definition) == "NDEBUG"; }))
      { plan.issues.push_back("target " + name + ": enabled assertions contradict an explicit NDEBUG definition"); return false; }
      auto requestedRequirements = compile;
      if (const auto field = detail::merge_compile_options(extra.requirements, requestedRequirements, hasCxx))
      { plan.issues.push_back("compiler arguments contradict native requirement '" + std::string{*field} + "' for target " + name); return false; }
      if (selectedPlatform.operatingSystem == NativeOperatingSystem::wasi && requestedRequirements.exceptions.value_or(false))
      { plan.issues.push_back("WASI exception requirements need a qualified target exception runtime; this backend does not provide one: " + name + ".compile.exceptions"); return false; }
      const bool portablePic = selectedPlatform.operatingSystem != NativeOperatingSystem::windows &&
          selectedPlatform.operatingSystem != NativeOperatingSystem::wasi;
      if (!portablePic && requestedRequirements.pic.value_or(false))
      { plan.issues.push_back("explicit PIC is not supported by the selected COFF or WASI backend"); return false; }
      if (!portablePic && !msvc && (threads || std::find(extra.arguments.begin(), extra.arguments.end(), "-pthread") != extra.arguments.end()))
      { plan.issues.push_back("thread requirements need a qualified target runtime for the selected backend"); return false; }
      compile.pic = compile.pic.value_or(portablePic &&
          (target.kind == TargetKind::static_library || target.kind == TargetKind::shared_library));
      // Explicit owner policy wins over inherited policy; private overrides
      // public locally without changing what the target exports to consumers.
      detail::override_compile_policy(publicPolicy, compile);
      detail::override_compile_policy(privatePolicy, compile);
      compile.warnings = compile.warnings.value_or(NativeWarningMode::default_);
      plan.compileRequirements.emplace(name, compile);
      const auto warningMode = compile.warnings == NativeWarningMode::omit ?
          DefaultWarningMode::Omitted : DefaultWarningMode::Enabled;
      const auto cxxPolicy = resolve_native_compilation_policy(targetToolchain ? targetToolchain->compilerFamily : "gcc",
          profile, diagnostics, warningMode, CompilationLanguage::Cxx);
      const auto cPolicy = resolve_native_compilation_policy(cToolchain ? cToolchain->compilerFamily :
          targetToolchain ? targetToolchain->compilerFamily : "gcc", profile, diagnostics, warningMode, CompilationLanguage::C);
      if (!cxxPolicy || !cPolicy)
      { plan.issues.push_back("target " + name + ": unsupported native compiler/profile/sanitizer policy"); return false; }

      if (sdkUsage && (!targetToolchain || targetToolchain->cxxStandardLibrary == "libstdc++") &&
          (std::any_of(visitedRequirements.begin(), visitedRequirements.end(),
              [&](const auto &dependency) { return sdkBinaryTargets.contains(dependency); }) ||
          std::any_of(visitedSdkComponents.begin(), visitedSdkComponents.end(),
                      [&](const auto &component) {
                        return sdkUsage->components.at(component).kind != "interface";
                      })))
      {
        if (compilerLibstdcxxAbi != sdkUsage->libstdcxxAbi)
        {
          plan.issues.emplace_back(
              compilerLibstdcxxAbi == "unknown" || compilerLibstdcxxAbi.empty()
                  ? "cannot establish the compiler's libstdc++ ABI for native target " + name
                  : "native target " + name + " uses compiler libstdc++ ABI " +
                        compilerLibstdcxxAbi + " but the selected Vix SDK uses ABI " +
                        sdkUsage->libstdcxxAbi);
          return false;
        }
        constexpr std::string_view abiMacro = "_GLIBCXX_USE_CXX11_ABI";
        auto abiDefinitions = definitions;
        abiDefinitions.insert(abiDefinitions.end(), extra.definitions.begin(), extra.definitions.end());
        for (const auto &definition : abiDefinitions)
        {
          if (const auto value = detail::native_macro_value(definition, abiMacro))
          {
            if (*value != sdkUsage->libstdcxxAbi)
            {
              plan.issues.emplace_back(
                  "native target " + name + " selects libstdc++ ABI " + std::string{*value} +
                  " but the selected Vix SDK uses ABI " + sdkUsage->libstdcxxAbi);
              return false;
            }
          }
        }
      }

      std::vector<NativeArtifactKind> stages;
      if (exposed && controls.emit)
      {
        if (requests_native_artifact(controls, NativeArtifactKind::preprocessed) || requests_native_artifact(controls, NativeArtifactKind::dependencies))
          stages.push_back(NativeArtifactKind::preprocessed);
        if (requests_native_artifact(controls, NativeArtifactKind::assembly)) stages.push_back(NativeArtifactKind::assembly);
        if (produceFinal || requests_native_artifact(controls, NativeArtifactKind::object)) stages.push_back(NativeArtifactKind::object);
      }
      else stages.push_back(NativeArtifactKind::object);
      for (std::size_t index = 0; index < sources.size(); ++index)
      for (const auto stage : stages)
      {
        const fs::path source =
            (plan.projectRoot / detail::native_environment_path(sources[index])).lexically_normal();
        if (!fs::is_regular_file(source, ec) || ec)
        {
          plan.issues.emplace_back("source file does not exist or is not regular: " + detail::native_command_path(source));
          ec.clear();
          return false;
        }
        const auto language = source_language(target, sources[index]);
        const bool isC = language == NativeLanguage::c;
        if (isC) plan.minimumCStandards.emplace(name, cStandard);
        else if (!cxxObjects[name]) plan.minimumCxxStandards.emplace(name, cxxStandard);
        cxxObjects[name] = cxxObjects[name] || !isC;
        const bool machineObject = stage == NativeArtifactKind::object;
        const auto extension = machineObject ? (selectedPlatform.operatingSystem == NativeOperatingSystem::windows ? ".obj" : ".o") : stage == NativeArtifactKind::assembly ? (msvc ? ".asm" : ".s") : isC ? ".i" : ".ii";
        const fs::path object =
            (machineObject ? plan.buildRoot / "objects" : plan.buildRoot / "emitted" / std::string{to_string(stage)}) / detail::native_environment_path(name) /
            detail::native_environment_path(detail::native_command_path(source.filename()) + "." + std::to_string(index) + extension);
        fs::create_directories(object.parent_path(), ec);
        if (ec)
        {
          plan.issues.emplace_back("cannot create native object directory: " +
                                   ec.message());
          return false;
        }
        const auto depfile = fs::path{object}.concat(".d");
        detail::NativeCompileCommandInput commandInput{
            .compiler = isC ? plan.cCompiler : plan.compiler,
            .language = language, .forceLanguage = isC || target.language.has_value(),
            .cxxStandard = cxxStandard,
            .cStandard = cStandard,
            .policy = isC ? *cPolicy : *cxxPolicy, .options = compile, .threads = threads,
            .includes = includes, .definitions = definitions, .sdkOptions = sdkCompileOptions,
            .projectRoot = plan.projectRoot, .source = source, .object = object, .depfile = depfile,
            .sdkInclude = selectedSdkInclude, .syntaxOnly = compileProbe && compileTest->kind == NativeTestKind::compile_fail,
            .interproceduralOptimization = ipo,
            .emission = stage, .extraArguments = &extra.arguments, .extraIncludeDirectories = &extra.includeDirectories,
            .sysroot = targetToolchain ? targetToolchain->sysroot : fs::path{},
            .msvcEnvironment = msvcEnvironment ? &*msvcEnvironment : nullptr,
            .systemIncludePaths = &systemIncludes, .retainAbiEvidence = controls.retainInputSnapshots};
        const auto family = targetToolchain ? std::string_view{targetToolchain->compilerFamily} : std::string_view{"gcc"};
        auto command = detail::make_native_compile_command(commandInput, family);
        if (!command.valid()) { plan.issues.push_back(command.issue); return false; }
        if (controls.retainCompileCommands && machineObject && !compileProbe)
        {
          constexpr std::size_t metadataLimit = 128u * 1024u * 1024u;
          if (plan.compileCommands.size() >= 100000)
          { plan.issues.emplace_back("native compilation database exceeds its entry budget"); return false; }
          for (const auto &argument : command.arguments)
          {
            if (argument.size() >= metadataLimit - compileCommandBytes)
            { plan.issues.emplace_back("native compilation database exceeds its byte budget"); return false; }
            compileCommandBytes += argument.size() + 1;
          }
          plan.compileCommands.push_back({plan.projectRoot, source, object, command.arguments, {}});
        }
        if (controls.retainInputSnapshots)
        {
          if (command.msvcRuntime) plan.compileRequirements.at(name).msvcRuntime = command.msvcRuntime;
          if (!isC && (compilerLibstdcxxAbi == "0" || compilerLibstdcxxAbi == "1"))
          {
            const auto abi = command.libstdcxxAbiOverride.value_or(compilerLibstdcxxAbi);
            const auto [entry, inserted] = plan.libstdcxxAbiRequirements.emplace(name, abi);
            if (!inserted && entry->second != abi) entry->second.clear();
          }
        }
        auto &argv = command.arguments;
        auto &includeDirectories = command.includeDirectories;
        // Environment search roots remain environment settings, not injected
        // -I options. Observe their namespace without changing compiler priority.
        if (!msvc) for (const auto *key : {"CPATH", isC ? "C_INCLUDE_PATH" : "CPLUS_INCLUDE_PATH"})
          if (const auto value = native_environment_value(environment, key); value && !value->empty())
          {
#ifdef _WIN32
            constexpr char separator = ';';
#else
            constexpr char separator = ':';
#endif
            std::size_t begin = 0;
            for (;;)
            {
              const auto end = value->find(separator, begin);
              const auto part = value->substr(begin, end == std::string::npos ? value->size() - begin : end - begin);
              const auto directory = part.empty() ? plan.projectRoot : fs::path{part}.is_absolute() ? fs::path{part} : plan.projectRoot / fs::path{part};
              if (std::find(includeDirectories.begin(), includeDirectories.end(), directory) == includeDirectories.end()) includeDirectories.push_back(directory);
              if (end == std::string::npos) break;
              begin = end + 1;
            }
          }
        const std::string includeIdentity = include_directory_identity(includeDirectories, includeNamespaces);
        if (includeIdentity.empty())
        { plan.issues.push_back(includeNamespaces.issue().empty() ? "cannot observe native include namespace" : includeNamespaces.issue()); return false; }
        std::string ltoIdentity;
        if (ipo.value_or(false) && stage != NativeArtifactKind::preprocessed)
        {
          const auto &tools = observeLto(language, false, {}, commandInput.syntaxOnly ? NativeArtifactKind::preprocessed : stage);
          if (!plan.issues.empty()) return false;
          ltoIdentity = tools.identity;
        }
        const auto &executionTools = observeCompilerStage(language, commandInput.syntaxOnly ? NativeArtifactKind::preprocessed : stage);
        if (!plan.issues.empty()) return false;
        const std::string cmdHash = sha256_hex(command_hash(argv) + includeIdentity + ltoIdentity + executionTools.identity);
        emit(stage, object, source, argv, stage == NativeArtifactKind::assembly ?
            "compiler assembly/listing; not a disassembly of the linked artifact" : machineObject ?
            "compiler native object; may contain toolchain-specific LTO representation" : "compiler preprocessor");
        if (stage == NativeArtifactKind::preprocessed)
          emit(NativeArtifactKind::dependencies, depfile, source, argv, "compiler-observed dependency file");
        if (!plan.valid()) return false;

        if (compileProbe)
        {
          const auto identity = vix::engine::sha256_file(source);
          if (!identity) { plan.issues.push_back("cannot observe compiler-check source"); return false; }
          plan.configurationInputs.push_back({source, *identity});
        }
        if (compileProbe && compileTest->kind == NativeTestKind::compile_fail)
        {
          vix::engine::BuildTask probe;
          probe.id = taskPrefix + "compile-check:" + name;
          probe.kind = vix::engine::BuildTaskKind::Compile;
          probe.msvcArgumentFile = msvc;
          probe.command = std::move(argv); probe.commandHash = cmdHash;
          probe.workingDirectory = plan.projectRoot;
          probe.inputs = {detail::native_command_path(source)};
          probe.expectedExitCode = compileTest->expectedExitCode;
          probe.expectNonzeroExit = compileTest->expectedExitCode == 0;
          probe.timeout = compileTest->timeout.value_or(std::chrono::milliseconds{});
          probe.environment = compileTest->environment;
          plan.compilerChecks.emplace(probe.id, NativeBuildPlan::CompilerCheck{compileTest->kind, compileTest->expectedDiagnostic});
          if (environment) environment->apply(probe);
          plan.tasks.push_back(std::move(probe));
          continue;
        }

        vix::engine::BuildTask cacheTask;
        cacheTask.id = compileProbe ? taskPrefix + "compile-check:" + name : taskPrefix +
            (machineObject ? "compile:" : stage == NativeArtifactKind::assembly ? "assembly:" : "preprocess:") + name + ":" + std::to_string(index);
        cacheTask.kind = vix::engine::BuildTaskKind::Compile;
        cacheTask.inputs = {detail::native_command_path(source)};
        cacheTask.outputs = {detail::native_command_path(object)};
        cacheTask.commandHash = cmdHash;
        cacheTask.dependencyFormat = dependencyFormat;
        if (environment) environment->apply(cacheTask);
        const auto cacheCommandHash = build_task_configuration_hash(cacheTask);
        std::vector<fs::path> dependencies;
        const bool haveDepfile =
            dependency_file_matches(depfile, source, object, dependencies, dependencyFormat);
        const auto cached = haveDepfile && !compileProbe ? objectCache.resolve_compile_task(
                                              cacheTask, source, dependencies,
                                              object, depfile, buildFingerprint,
                                              inputFingerprints)
                                        : vix::engine::ObjectCacheResult{};
        if (!inputFingerprints.valid())
        {
          plan.issues.emplace_back(
              "cannot verify native input while validating the object cache: " +
              detail::native_command_path(source));
          return false;
        }
        if (retainInputSnapshot)
        {
          const auto retain = [&](const fs::path &file) {
            const auto snapshot = inputFingerprints.compute_input_hash(file, {});
            if (!snapshot) return false;
            const auto [found, inserted] = plan.inputSnapshot.files.emplace(file, *snapshot);
            return inserted || found->second == *snapshot;
          };
          if (!retain(source) || std::any_of(dependencies.begin(), dependencies.end(), [&](const auto &file) { return !retain(file); }))
          { plan.issues.push_back("cannot retain coherent native compilation input observations"); return false; }
        }
        bool compileDirty = compileProbe || !cached.hit;
        if (!compileDirty)
          for (const auto &dependency : dependencies)
            if (!generatedContentFiles.contains(dependency) && older_than(object, dependency))
            {
              compileDirty = true;
              break;
            }
        if (!compileDirty)
        {
          if (controls.retainInputSnapshots)
          {
            const auto objectIdentity = file_content_identity(object, cached.objectContentHash);
            const auto dependencyIdentity = file_content_identity(depfile, cached.entry.dependencyContentHash);
            if (!objectIdentity || !dependencyIdentity)
            { plan.issues.push_back("cannot retain verified cached compilation outputs"); return false; }
            plan.inputSnapshot.artifactContents.emplace(object, *objectIdentity);
            plan.inputSnapshot.artifactContents.emplace(depfile, *dependencyIdentity);
          }
          for (auto &emitted : plan.emittedArtifacts)
            if (emitted.path == object || emitted.path == depfile)
            {
              const auto observed = file_content_identity(emitted.path,
                  emitted.path == object ? cached.objectContentHash : std::string{}, &inputFingerprints);
              if (!observed) { plan.issues.push_back("cannot retain verified emitted content identity"); return false; }
              emitted.contentIdentity = *observed;
            }
          if (machineObject)
          {
            verifiedObjectHashes.emplace(object, cached.objectContentHash);
            plan.cachedObjects.push_back(detail::native_command_path(source)); objects.push_back(object);
          }
          continue;
        }

        if (!includeNamespaces.observe_files(includeDirectories))
        { plan.issues.push_back(includeNamespaces.issue()); return false; }
        ownDirty = ownDirty || machineObject;
        const auto sourceModifiedBefore = fs::last_write_time(source, ec);
        if (ec)
        {
          plan.issues.emplace_back("cannot snapshot native source before compilation: " +
                                   detail::native_command_path(source));
          return false;
        }
        const auto sourceInputHash =
            vix::engine::ObjectCache::compute_input_hash(source, {});
        const auto sourceModifiedAfter = fs::last_write_time(source, ec);
        if (ec || sourceModifiedBefore != sourceModifiedAfter)
        {
          plan.issues.emplace_back("native source changed while creating the build plan: " +
                                   detail::native_command_path(source));
          return false;
        }
        const auto dependencyObservationTime = fs::file_time_type::clock::now();
        std::vector<NativeBuildPlan::Publication::DependencySnapshot>
            dependencySnapshots;
        for (const auto &dependency : dependencies)
        {
          const auto modifiedBefore = fs::last_write_time(dependency, ec);
          if (ec)
          {
            plan.issues.emplace_back("cannot snapshot native dependency before compilation: " +
                                     detail::native_command_path(dependency));
            return false;
          }
          const auto contentHash =
              vix::engine::ObjectCache::compute_input_hash(dependency, {});
          const auto modifiedAfter = fs::last_write_time(dependency, ec);
          if (ec || modifiedBefore != modifiedAfter)
          {
            plan.issues.emplace_back("native dependency changed while creating the build plan: " +
                                     detail::native_command_path(dependency));
            return false;
          }
          dependencySnapshots.push_back(
              {dependency, contentHash, modifiedAfter});
        }
        // Archive tools retain the basename of each input. Isolate operation
        // outputs in a directory while keeping the stable object basename.
        const fs::path temporaryObject =
            object.parent_path() / (".vix-tmp-" + operation) / object.filename();
        fs::create_directories(temporaryObject.parent_path(), ec);
        if (ec)
        { plan.issues.push_back("cannot create temporary native object directory: " + ec.message()); return false; }
        const auto temporaryDepfile = fs::path{depfile}.concat(".vix-tmp-" + operation);
        commandInput.destinations = detail::NativeCompileDestinations{temporaryObject, temporaryDepfile};
        auto materialized = detail::make_native_compile_command(commandInput, family);
        if (!materialized.valid()) { plan.issues.push_back(materialized.issue); return false; }
        const std::string taskId = cacheTask.id;
        vix::engine::BuildTask task;
        task.id = taskId;
        task.kind = vix::engine::BuildTaskKind::Compile;
        task.command = std::move(materialized.arguments);
        task.commandHash = cmdHash;
        task.dependencyFormat = dependencyFormat;
        task.msvcArgumentFile = msvc;
        task.workingDirectory = plan.projectRoot;
        task.inputs = {detail::native_command_path(source)};
        task.outputs = {detail::native_command_path(temporaryObject)};
        for (const auto &auxiliary : materialized.auxiliaryOutputs) task.outputs.push_back(detail::native_command_path(auxiliary));
        if (compileProbe)
        {
          task.timeout = compileTest->timeout.value_or(std::chrono::milliseconds{});
          task.environment = compileTest->environment;
          plan.compilerChecks.emplace(task.id, NativeBuildPlan::CompilerCheck{compileTest->kind, {}});
        }
        if (environment) environment->apply(task);
        plan.tasks.push_back(std::move(task));
        NativeBuildPlan::Publication publication;
        publication.taskId = taskId;
        publication.temporaryPath = temporaryObject;
        publication.finalPath = object;
        publication.temporaryDependencyFile = temporaryDepfile;
        publication.finalDependencyFile = depfile;
        publication.source = source;
        publication.sourceInputHashAtPlan = sourceInputHash;
        publication.sourceModifiedAtPlan = sourceModifiedAfter;
        publication.dependencyObservationTime = dependencyObservationTime;
        publication.dependenciesAtPlan = std::move(dependencySnapshots);
        publication.includeSearchRootsAtPlan = includeDirectories;
        publication.includeDirectoriesAtPlan = includeDirectories;
        publication.includeDirectoryIdentityAtPlan = includeIdentity;
        publication.commandHash = cacheCommandHash;
        publication.buildFingerprint = buildFingerprint;
        publication.compileObject = true;
        publication.dependencyFormat = dependencyFormat;
        publication.machineOutput = machineObject;
        publication.machinePlatform = selectedPlatform;
        publication.temporaryAuxiliaryOutputs = std::move(materialized.auxiliaryOutputs);
        plan.publications.push_back(std::move(publication));
        if (machineObject)
        {
          compileTaskIds[name].push_back(taskId);
          stablePublicationPaths.emplace(detail::native_command_path(temporaryObject), detail::native_command_path(object));
          objects.push_back(temporaryObject);
        }
      }

      std::vector<fs::path> linkInputs = objects;
      std::vector<std::string> targetDeps = compileTaskIds[name];
      if (compileProbe || !produceFinal)
      {
        artifacts[name] = fs::path{}; executionArtifacts[name] = fs::path{}; dirtyTargets[name] = false;
        return true;
      }
      const auto importedRuntimeDirectory = target.kind == TargetKind::static_library ? fs::path{} :
          detail::prepare_imported_runtime(plan, name, importedRuntimes, runtimeView, retainInputSnapshot, selectedPlatform);
      if (!plan.issues.empty()) return false;
      std::vector<std::string> linkLibraries;
      std::vector<std::string> sdkLinkOptions;
      bool cxxLinkRequired = cxxObjects[name];
      bool ltoLinkRequired = ipo.value_or(false);
      std::set<std::string> dependencyTasks(targetDeps.begin(),
                                            targetDeps.end());
      // Availability dependencies gate publication without changing the link
      // command, input-content receipt or inherited compilation requirements.
      for (const auto &use : target.artifactUses)
        if (dirtyTargets.at(use.target) && dependencyTasks.insert(taskPrefix + "link:" + use.target).second)
          targetDeps.push_back(taskPrefix + "link:" + use.target);
      // Preserve ordered archive repetitions while bounding expansion of
      // large diamond graphs. These traversals never use the process stack.
      constexpr std::size_t linkTraversalBudget = 65536;
      std::size_t linkVisits = 0;
      const auto withinLinkBudget = [&] {
        if (++linkVisits <= linkTraversalBudget) return true;
        plan.issues.push_back("link dependency expansion exceeds the native planning budget");
        return false;
      };
      const auto appendSdkLink = [&](const std::string &root)
      {
        if (!sdkUsage) return;
        cxxLinkRequired = true; // The current SDK usage contract describes C++ components.
        struct Frame { const NativeSdkComponent *component; bool finish; };
        std::vector<Frame> pending{{&sdkUsage->components.at(root), false}};
        while (!pending.empty() && plan.issues.empty())
        {
          const auto frame = pending.back(); pending.pop_back();
          const auto &component = *frame.component;
          if (frame.finish)
          {
            for (const auto &managed : component.managedRequirements)
            {
              const auto &library = sdkUsage->managedLibraries.at(managed);
              linkLibraries.push_back(detail::native_command_path(library));
              linkInputs.push_back(library);
            }
            if (const auto issue = msvc ? validate_msvc_sanitizer_options(diagnostics, component.linkOptions) : validate_gnu_sanitizer_options(diagnostics, component.linkOptions))
            {
              plan.issues.push_back("resolved SDK component " + component.name + ": " +
                  std::string{sanitizer_option_issue_message(*issue)});
              return;
            }
            if (const auto issue = msvc ? validate_msvc_native_link_options(component.linkOptions) : validate_gnu_native_link_options(component.linkOptions))
            {
              plan.issues.push_back("resolved SDK component " + component.name + ": " + issue->message);
              return;
            }
            if (!msvc) linkLibraries.insert(linkLibraries.end(), component.linkOptions.begin(), component.linkOptions.end());
            sdkLinkOptions.insert(sdkLinkOptions.end(), component.linkOptions.begin(), component.linkOptions.end());
            for (const auto &system : component.systemRequirements)
              if (const auto requirement = native_sdk_system_requirement(system))
                detail::append_native_system_link_options(*requirement, linkLibraries, *selectedPlatform.operatingSystem, msvc);
            continue;
          }
          if (!withinLinkBudget()) return;
          if (!component.library.empty())
          { linkLibraries.push_back(detail::native_command_path(component.library)); linkInputs.push_back(component.library); }
          pending.push_back({frame.component, true});
          for (auto required = component.requiresComponents.rbegin(); required != component.requiresComponents.rend(); ++required)
            pending.push_back({&sdkUsage->components.at(*required), false});
        }
      };
      const auto appendLinkDependency = [&](const std::string &root)
      {
        struct Frame { const NativeTarget *target; bool finish; };
        std::vector<Frame> pending{{targets.at(root), false}};
        while (!pending.empty() && plan.issues.empty())
        {
          const auto frame = pending.back(); pending.pop_back();
          const auto &dependency = *frame.target;
          if (dependency.kind != TargetKind::interface_library)
            cxxLinkRequired = cxxLinkRequired || cxxObjects.at(dependency.name);
          if (dependency.kind == TargetKind::static_library && native_interprocedural_optimization(dependency, profile).value_or(false))
            ltoLinkRequired = true;
          if (frame.finish)
          {
            for (const auto &requirement : dependency.sdkRequirements)
              if (requirement.visibility != UsageVisibility::private_ || dependency.kind == TargetKind::static_library)
                appendSdkLink(requirement.component);
            for (const auto &requirement : dependency.systemRequirements)
              if (requirement.visibility != UsageVisibility::private_ || dependency.kind == TargetKind::static_library)
                detail::append_native_system_link_options(requirement, linkLibraries, *selectedPlatform.operatingSystem, msvc);
            continue;
          }
          if (!withinLinkBudget()) return;
          if (dependency.kind != TargetKind::interface_library)
          {
            const auto &artifact = msvc && dependency.kind == TargetKind::shared_library && !dependency.artifact
                ? executionImportLibraries.at(dependency.name) : executionArtifacts.at(dependency.name);
            linkInputs.push_back(artifact); linkLibraries.push_back(detail::native_command_path(artifact));
            if (dirtyTargets.at(dependency.name) && dependencyTasks.insert(taskPrefix + "link:" + dependency.name).second)
              targetDeps.push_back(taskPrefix + "link:" + dependency.name);
          }
          pending.push_back({frame.target, true});
          for (auto use = dependency.uses.rbegin(); use != dependency.uses.rend(); ++use)
            if (use->visibility != UsageVisibility::private_ || dependency.kind == TargetKind::static_library)
              pending.push_back({targets.at(use->target), false});
        }
      };
      if (target.kind != TargetKind::static_library)
      {
        for (const auto &use : target.uses)
          if (use.visibility != UsageVisibility::interface_) appendLinkDependency(use.target);
        for (const auto &requirement : target.sdkRequirements)
          if (requirement.visibility != UsageVisibility::interface_) appendSdkLink(requirement.component);
        for (const auto &requirement : target.systemRequirements)
          if (requirement.visibility != UsageVisibility::interface_)
            detail::append_native_system_link_options(requirement, linkLibraries, *selectedPlatform.operatingSystem, msvc);
      }
      if (!plan.issues.empty())
        return false;
      if (!importedRuntimeDirectory.empty() && !msvc)
      {
        const auto relative = importedRuntimeDirectory.lexically_relative(plan.buildRoot);
        const bool apple = selectedPlatform.operatingSystem == NativeOperatingSystem::macos;
        linkLibraries.insert(linkLibraries.end(), {"-Xlinker", "-rpath", "-Xlinker", std::string{apple ? "@loader_path/" : "$ORIGIN/"} + relative.generic_string(),
            "-Xlinker", apple ? "-L" : "-rpath-link", "-Xlinker", detail::native_command_path(importedRuntimeDirectory)});
      }
      // A shared library's private dependencies are not consumer link
      // operands, but the linker can still inspect them while resolving its
      // undefined symbols. Bind their identities without leaking usage flags.
      bool nativeSharedInputs = false;
      if (target.kind != TargetKind::static_library && sharedClosure)
      {
        std::set<fs::path> observedInputs(linkInputs.begin(), linkInputs.end());
        std::set<std::string> visited;
        std::vector<const NativeTarget *> pending;
        for (auto use = target.uses.rbegin(); use != target.uses.rend(); ++use)
          if (use->visibility != UsageVisibility::interface_)
            pending.push_back(targets.at(use->target));
        while (!pending.empty())
        {
          const auto *dependency = pending.back(); pending.pop_back();
          if (!visited.insert(dependency->name).second) continue;
          if (visited.size() > linkTraversalBudget)
          { plan.issues.push_back("shared link evidence exceeds the native planning budget"); return false; }
          if (dependency->kind == TargetKind::shared_library)
          {
            nativeSharedInputs = true;
            const auto &input = msvc && !dependency->artifact ? executionImportLibraries.at(dependency->name) : executionArtifacts.at(dependency->name);
            if (observedInputs.insert(input).second) linkInputs.push_back(input);
            if (dirtyTargets.at(dependency->name) &&
                dependencyTasks.insert(taskPrefix + "link:" + dependency->name).second)
              targetDeps.push_back(taskPrefix + "link:" + dependency->name);
          }
          for (auto use = dependency->uses.rbegin(); use != dependency->uses.rend(); ++use)
            pending.push_back(targets.at(use->target));
        }
      }

      std::string ltoLinkIdentity;
      if (!msvc && target.kind != TargetKind::static_library)
      {
        std::vector<std::string> effectiveLinkOptions = sdkLinkOptions;
        effectiveLinkOptions.insert(effectiveLinkOptions.end(), environmentLinkOptions.begin(), environmentLinkOptions.end());
        if (exposed) effectiveLinkOptions.insert(effectiveLinkOptions.end(), controls.linkerArguments.begin(), controls.linkerArguments.end());
        std::optional<bool> explicitLinkLto, explicitPlugin;
        for (const auto &option : effectiveLinkOptions)
        {
          if (option == "-flto" || option.starts_with("-flto=")) explicitLinkLto = true;
          else if (option == "-fno-lto") explicitLinkLto = false;
          else if (option == "-fuse-linker-plugin") explicitPlugin = true;
          else if (option == "-fno-use-linker-plugin") explicitPlugin = false;
        }
        if ((ltoLinkRequired && ((ipo && !*ipo) ||
                (explicitLinkLto && !*explicitLinkLto) || (explicitPlugin && !*explicitPlugin))) ||
            (ipo && !*ipo && explicitLinkLto.value_or(false)))
        { plan.issues.push_back("interprocedural optimization link requirements contradict an explicit disable: " + name); return false; }
        ltoLinkRequired = ltoLinkRequired || explicitLinkLto.value_or(false);
        if (ltoLinkRequired)
        {
          const auto &tools = observeLto(cxxLinkRequired ? NativeLanguage::cxx : NativeLanguage::c, true, effectiveLinkOptions);
          if (!plan.issues.empty()) return false;
          ltoLinkIdentity = tools.identity;
        }
      }
      std::vector<NativeBuildPlan::Publication::AdditionalOutput> additionalOutputs;
      std::optional<detail::MsvcNativeLinkCommandInput> msvcLink;
      std::string msvcProgramIdentity;
      std::vector<std::string> linkArgv;
      if (target.kind == TargetKind::static_library)
      {
        const auto &archiver = archiverPath();
        if (!archiver) return false;
        if (ipo.value_or(false))
        {
          const auto input = detail::observe_native_tool_file(*archiver, toolFingerprints);
          if (!input) { plan.issues.push_back("cannot verify the selected LTO archiver"); return false; }
          const auto previous = std::find_if(plan.toolchainInputs.begin(), plan.toolchainInputs.end(), [&](const auto &item) { return item.path == input->path; });
          if (previous == plan.toolchainInputs.end()) plan.toolchainInputs.push_back(*input);
          else if (previous->sha256 != input->sha256 || previous->resolvedPathAtLoad != input->resolvedPathAtLoad)
          { plan.issues.push_back("LTO archiver changed during planning"); return false; }
          ltoLinkIdentity = detail::native_tool_input_identity(*input);
        }
        auto command = detail::make_native_archive_command(*archiver, targetOutput, objects,
            targetToolchain ? targetToolchain->compilerFamily : "gcc", ipo.value_or(false));
        if (!command.valid()) { plan.issues.push_back(command.issue); return false; }
        linkArgv = std::move(command.arguments);
      }
      else if (msvc)
      {
        const auto selectedLinker = detail::resolve_native_msvc_linker(detail::native_environment_path(plan.compiler),
            targetToolchain->compilerTarget, plan.projectRoot, environment, "msvc");
        if (!selectedLinker) { plan.issues.push_back("native MSVC linkage requires an installed LINK-compatible linker in the selected toolset or PATH"); return false; }
        const auto programs = detail::observe_msvc_linker_programs(*selectedLinker, toolFingerprints, profile != "release");
        if (!programs.valid()) { plan.issues.push_back(programs.issue); return false; }
        msvcProgramIdentity = programs.identity;
        for (const auto &input : programs.inputs) plan.toolchainInputs.push_back(input);
        for (const auto &[path, expected] : programs.observations)
        {
          if (!detail::merge_native_path_observation(*compilerObservations, path, expected, toolFingerprints))
          { plan.issues.push_back("native MSVC linker toolset changed during planning"); return false; }
        }
        msvcLink.emplace();
        msvcLink->linker = *selectedLinker; msvcLink->output = targetOutput;
        msvcLink->platform = selectedPlatform; msvcLink->kind = target.kind;
        msvcLink->profile = profile; msvcLink->sanitizer = diagnostics;
        msvcLink->operands = objects;
        const auto configured = detail::resolve_msvc_link_environment(plan.projectRoot, environment);
        if (!configured.valid()) { plan.issues.push_back(configured.issue); return false; }
        for (const auto &library : linkLibraries)
        {
          auto file = detail::native_environment_path(library);
          if (!file.is_absolute())
          {
            bool found = false;
            for (const auto &directory : configured.libraryDirectories)
            {
              const auto candidate = directory / file;
              const auto witness = toolFingerprints.file_observation_identity(candidate);
              const auto directoryWitness = toolFingerprints.file_observation_identity(directory);
              if (!witness || !directoryWitness) { plan.issues.push_back("cannot observe MSVC system library search"); return false; }
              compilerObservations->insert_or_assign(candidate, *witness);
              compilerObservations->insert_or_assign(directory, *directoryWitness);
              std::error_code error;
              if (fs::is_regular_file(candidate, error) && !error) { file = candidate; found = true; break; }
            }
            if (!found) { plan.issues.push_back("selected Windows SDK does not provide system library: " + library); return false; }
            linkInputs.push_back(file);
          }
          msvcLink->operands.push_back(file);
        }
        msvcLink->options = sdkLinkOptions;
        msvcLink->options.insert(msvcLink->options.end(), environmentLinkOptions.begin(), environmentLinkOptions.end());
        if (exposed) msvcLink->options.insert(msvcLink->options.end(), controls.linkerArguments.begin(), controls.linkerArguments.end());
        if (profile != "release")
        {
          msvcLink->programDatabase = plan.buildRoot / detail::native_environment_path(artifactNames.at(name).primary + ".pdb");
          additionalOutputs.push_back({{}, *msvcLink->programDatabase, {}, NativeAssociatedArtifactKind::debug_database});
        }
        if (target.kind == TargetKind::shared_library)
        {
          msvcLink->importLibrary = plan.buildRoot / detail::native_environment_path(artifactNames.at(name).primary + ".lib");
          additionalOutputs.push_back({{}, *msvcLink->importLibrary, {}, NativeAssociatedArtifactKind::optional_import_library});
        }
        if (exposed && requests_native_artifact(controls, NativeArtifactKind::link_map))
        {
          msvcLink->linkMap = plan.buildRoot / "emitted/link-map" / (name + ".map");
          additionalOutputs.push_back({{}, *msvcLink->linkMap});
        }
        auto command = detail::make_msvc_native_link_command(*msvcLink);
        if (!command.valid()) { plan.issues.push_back(command.issue); return false; }
        linkArgv = std::move(command.arguments);
      }
      else
      {
        linkArgv = {cxxLinkRequired ? plan.compiler : plan.cCompiler};
        if (targetToolchain && !targetToolchain->sysroot.empty()) linkArgv.push_back("--sysroot=" + detail::native_command_path(targetToolchain->sysroot));
        linkArgv.insert(linkArgv.end(), compilationPolicy.linkOptions.begin(),
                        compilationPolicy.linkOptions.end());
        if (ltoLinkRequired) linkArgv.push_back("-flto");
        else if (ipo) linkArgv.push_back("-fno-lto");
        if (nativeSharedInputs && !msvc && selectedPlatform.operatingSystem != NativeOperatingSystem::macos)
        {
          // Match the final $ORIGIN directory for warm native dependencies.
          // Relative argv avoids turning commas in project paths into driver
          // separators, and avoids colon-bearing absolute path prefixes.
          auto directory = plan.buildRoot.lexically_relative(plan.projectRoot);
          if (directory.empty()) directory = plan.buildRoot;
          linkArgv.insert(linkArgv.end(), {"-Xlinker", "-rpath-link", "-Xlinker", detail::native_command_path(directory)});
        }
        if (target.kind == TargetKind::shared_library)
        {
          if (selectedPlatform.operatingSystem == NativeOperatingSystem::macos)
          {
            linkArgv.push_back("-dynamiclib");
            linkArgv.insert(linkArgv.end(), {"-Xlinker", "-install_name", "-Xlinker", "@rpath/" + artifactNames.at(name).runtime});
            if (target.sharedVersion)
              linkArgv.insert(linkArgv.end(), {"-Xlinker", "-current_version", "-Xlinker", target.sharedVersion->version,
                  "-Xlinker", "-compatibility_version", "-Xlinker", target.sharedVersion->abi});
          }
          else
          {
            linkArgv.push_back("-shared");
            linkArgv.insert(linkArgv.end(), {"-Xlinker", "-soname", "-Xlinker", artifactNames.at(name).runtime});
          }
        }
        if (selectedPlatform.operatingSystem != NativeOperatingSystem::wasi &&
            (target.kind == TargetKind::executable || target.kind == TargetKind::shared_library))
        {
          if (selectedPlatform.operatingSystem == NativeOperatingSystem::macos)
            linkArgv.insert(linkArgv.end(), {"-Xlinker", "-rpath", "-Xlinker", "@loader_path"});
          else linkArgv.push_back("-Wl,-rpath,$ORIGIN");
        }
        for (const auto &object : objects)
          linkArgv.push_back(detail::native_command_path(object));
        for (const auto &library : linkLibraries)
          linkArgv.push_back(library);
        // The generated native CMake route passed the caller's LDFLAGS to
        // executable and shared links. Include them in the structured link
        // command so the signature invalidates when that environment changes.
        if (!linkEnvironment.empty())
        {
          linkArgv.insert(linkArgv.end(), environmentLinkOptions.begin(), environmentLinkOptions.end());
        }
        if (exposed) linkArgv.insert(linkArgv.end(), controls.linkerArguments.begin(), controls.linkerArguments.end());
        linkArgv.insert(linkArgv.end(), {"-o", detail::native_command_path(targetOutput)});
      }
      for (const auto &alias : artifactNames.at(name).aliases)
        additionalOutputs.push_back({{}, plan.buildRoot / alias, targetOutput.filename()});
      if (exposed && requests_native_artifact(controls, NativeArtifactKind::link_map))
      {
        const auto path = plan.buildRoot / "emitted/link-map" / (name + ".map");
        if (!msvc)
        {
          linkArgv.insert(linkArgv.end(), {"-Xlinker", selectedPlatform.operatingSystem == NativeOperatingSystem::macos ? "-map" : "-Map", "-Xlinker", detail::native_command_path(path)});
          additionalOutputs.push_back({{}, path});
        }
        emit(NativeArtifactKind::link_map, path, {}, linkArgv, "linker map produced by the same successful artifact link");
      }
      emit(NativeArtifactKind::artifact, targetOutput, {}, linkArgv,
          target.kind == TargetKind::static_library ? "native archive operation" : "native linker operation");
      std::string targetRuntimeIdentity;
      if ((selectedPlatform.operatingSystem == NativeOperatingSystem::android || selectedPlatform.operatingSystem == NativeOperatingSystem::wasi ||
          selectedPlatform.operatingSystem == NativeOperatingSystem::macos ||
          (selectedPlatform.operatingSystem == NativeOperatingSystem::linux_ && targetToolchain && !targetToolchain->sysroot.empty())) &&
          target.kind != TargetKind::static_library)
      {
        auto runtime = detail::observe_native_driver_link_inputs(linkArgv, linkInputs, plan.projectRoot, selectedPlatform,
            toolFingerprints, observation, environment, &runtimeObservations);
        if (!runtime.valid()) { plan.issues.push_back(runtime.issue); return false; }
        targetRuntimeIdentity = std::move(runtime.identity);
        for (const auto &input : runtime.files)
        {
          std::string inspection;
          const auto dynamic = inspect_elf_dynamic(input.path, selectedPlatform, inspection);
          if (!dynamic || !dynamic->sharedLibrary || !dynamic->soname) continue;
          for (const auto &[provider, library] : importedRuntimes)
            if (library.declaration.name == *dynamic->soname && library.sha256 != input.sha256)
            { plan.issues.push_back("imported runtime conflicts with the selected target toolchain library: " + provider); return false; }
        }
        for (const auto &input : runtime.files)
        {
          const auto previous = std::find_if(plan.toolchainInputs.begin(), plan.toolchainInputs.end(), [&](const auto &known) { return known.path == input.path; });
          if (previous == plan.toolchainInputs.end()) plan.toolchainInputs.push_back(input);
          else if (previous->sha256 != input.sha256 || (previous->resolvedPathAtLoad && previous->resolvedPathAtLoad != input.resolvedPathAtLoad))
          { plan.issues.push_back("target runtime file changed during planning"); return false; }
        }
        for (const auto &[path, expected] : runtime.observations)
        {
          if (!detail::merge_native_path_observation(*compilerObservations, path, expected, toolFingerprints))
          { plan.issues.push_back("target runtime search changed during planning"); return false; }
        }
      }
      // Retain the backend's stable output set before staging rewrites or
      // publication moves it. Warm plans expose exactly the same declarations.
      const auto stableLinkFile = msvcLink && msvcLink->importLibrary ? *msvcLink->importLibrary : targetOutput;
      std::vector<NativePlannedArtifact::AssociatedFile> artifactFiles;
      artifactFiles.reserve(additionalOutputs.size());
      for (const auto &output : additionalOutputs)
        artifactFiles.push_back({output.finalPath, output.kind, output.symbolicTarget});
      auto signatureParts = linkArgv;
      if (!targetRuntimeIdentity.empty()) signatureParts.push_back(targetRuntimeIdentity);
      if (!msvcProgramIdentity.empty()) signatureParts.push_back(msvcProgramIdentity);
      for (const auto &output : additionalOutputs)
        if (output.symbolicTarget)
        { signatureParts.push_back("native-library-alias-v1"); signatureParts.push_back(detail::native_command_path(output.finalPath)); signatureParts.push_back(output.symbolicTarget->generic_string()); }
      if (target.kind == TargetKind::static_library)
        signatureParts.push_back(executable_file_identity(linkArgv.front(), plan.projectRoot, environment,
            &toolFingerprints, compilerObservations.get()));
      else
      {
        std::vector<std::string> toolOptions;
        vix::engine::detail::append_compiler_tool_search_options(toolOptions, linkArgv);
        std::string linker;
        for (const auto &option : linkArgv) if (option.starts_with("-fuse-ld=")) linker = option.substr(9);
        const auto toolIdentity = linker_file_identity(linkArgv.front(), linker, toolOptions, observation, plan.projectRoot, environment,
            &toolFingerprints, compilerObservations.get(), true, targetToolchain ? targetToolchain->compilerTarget : std::string{},
            msvc ? LinkerIdentityEvidence::selected_program : LinkerIdentityEvidence{});
        NativeBuildInputSnapshot::LinkerSelection selectedTool;
        selectedTool.compiler = linkArgv.front(); selectedTool.selection = linker;
        selectedTool.searchOptions = std::move(toolOptions); selectedTool.workingDirectory = plan.projectRoot;
        if (environment) selectedTool.environment = *environment;
        selectedTool.identity = toolIdentity;
        if (msvc) selectedTool.evidence = LinkerIdentityEvidence::selected_program;
        if (targetToolchain) selectedTool.compilerTarget = targetToolchain->compilerTarget;
        retain_linker_selection(plan.inputSnapshot, std::move(selectedTool));
        signatureParts.push_back(toolIdentity);
      }
      for (auto &argument : signatureParts)
      {
        if (const auto stable = stablePublicationPaths.find(argument); stable != stablePublicationPaths.end())
          argument = stable->second;
      }
      if (nativeSharedInputs && !msvc) signatureParts.push_back(selectedPlatform.operatingSystem == NativeOperatingSystem::macos
          ? "native-shared-darwin-library-search-staging-first-v1" : "native-shared-link-search-staging-first-v1");
      signatureParts.push_back(buildFingerprint);
      if (!ltoLinkIdentity.empty()) signatureParts.push_back(ltoLinkIdentity);
      const std::string signature = command_hash(signatureParts);
      const auto signaturePath = fs::path{targetOutput}.concat(".vix-signature");
      std::vector<NativeBuildPlan::Publication::LinkInput> plannedInputs;
      std::vector<std::string> identitiesAtPlan;
      plannedInputs.reserve(linkInputs.size());
      identitiesAtPlan.reserve(linkInputs.size());
      for (const auto &input : linkInputs)
      {
        NativeBuildPlan::Publication::LinkInput inputObservation;
        inputObservation.actualPath = input;
        inputObservation.stablePath = input;
        for (const auto &publication : plan.publications)
        {
          if (publication.temporaryPath == input) inputObservation.stablePath = publication.finalPath;
          for (const auto &associated : publication.additionalOutputs)
            if (associated.temporaryPath == input) inputObservation.stablePath = associated.finalPath;
        }
        if (inputObservation.stablePath == input)
        {
          const auto verified = verifiedObjectHashes.find(input);
          const auto identity = file_content_identity(
              input, verified == verifiedObjectHashes.end()
                         ? std::string{} : verified->second,
              &inputFingerprints);
          if (!identity)
          {
            plan.issues.emplace_back("cannot inspect native link input: " +
                                     detail::native_command_path(input));
            return false;
          }
          if (const auto imported = importedContentIdentities.find(input);
              imported != importedContentIdentities.end() && imported->second != *identity)
          { plan.issues.push_back("imported native library changed during native planning"); return false; }
          inputObservation.contentIdentityAtPlan = *identity;
        }
        identitiesAtPlan.push_back(inputObservation.contentIdentityAtPlan);
        plannedInputs.push_back(std::move(inputObservation));
      }
      std::string implicitIdentity;
      if (msvcLink && std::all_of(plannedInputs.begin(), plannedInputs.end(), [](const auto &input) { return !input.contentIdentityAtPlan.empty(); }))
      {
        auto observedOptions = msvcLink->options;
        observedOptions.insert(observedOptions.begin(), diagnostics == SanitizerMode::Address ? "/INFERASANLIBS" : "/INFERASANLIBS:NO");
        const auto implicit = detail::observe_msvc_native_link_inputs(msvcLink->operands, plan.projectRoot, selectedPlatform,
            observedOptions, toolFingerprints, environment, observation, msvcLink->linker.parent_path());
        if (!implicit.valid()) { plan.issues.push_back(implicit.issue); return false; }
        implicitIdentity = implicit.identity;
        for (const auto &input : implicit.files) plan.toolchainInputs.push_back(input);
        for (const auto &[path, expected] : implicit.observations)
        {
          if (!detail::merge_native_path_observation(*compilerObservations, path, expected, toolFingerprints))
          { plan.issues.push_back("native MSVC implicit link input changed during planning"); return false; }
        }
      }
      const auto previousSignature = read_publication_record(signaturePath).value_or("");
      // A command-only signature from an older build cannot certify its
      // linked inputs. Rebuild it once with publication evidence.
      bool linkDirty = ownDirty ||
                       (target.kind != TargetKind::static_library &&
                        dependencyDirty);
      if (!linkDirty)
      {
        const auto outputIdentity = file_content_identity(
            targetOutput, {}, &inputFingerprints);
        const auto additional = additional_output_evidence(additionalOutputs, false, &inputFingerprints);
        if (!outputIdentity || !additional ||
            previousSignature != link_publication_record(
                signature, link_input_evidence(signature, plannedInputs,
                                               identitiesAtPlan, implicitIdentity),
                *outputIdentity, additional->identity))
          linkDirty = true;
        else
        {
          for (auto &emitted : plan.emittedArtifacts)
            if (const auto found = additional->files.find(emitted.path); found != additional->files.end())
              emitted.contentIdentity = found->second;
          if (retainInputSnapshot || availabilityTargets.contains(name))
          {
            plan.inputSnapshot.artifactContents.emplace(targetOutput, *outputIdentity);
            plan.inputSnapshot.publicationRecords.emplace(signaturePath, previousSignature);
            for (const auto &[file, identity] : additional->files) plan.inputSnapshot.artifactContents.emplace(file, identity);
            for (const auto &file : additional->absent)
              plan.inputSnapshot.configurationInputs.push_back({file, {}, true});
            for (const auto &output : additionalOutputs)
              if (output.symbolicTarget) plan.inputSnapshot.artifactAliases.emplace(output.finalPath, *output.symbolicTarget);
          }
        }
      }

      artifacts[name] = targetOutput;
      dirtyTargets[name] = linkDirty;
      if (linkDirty)
      {
        if (!linkTemporaryDirectory)
          linkTemporaryDirectory = create_native_temporary_directory(plan.buildRoot, "link");
        if (!linkTemporaryDirectory)
        { plan.issues.push_back("cannot claim native link staging directory"); return false; }
        // Naming the staged primary by its SONAME makes it available to
        // dependent links before the versioned library/alias set is published.
        const fs::path temporaryOutput = *linkTemporaryDirectory / detail::native_environment_path(artifactNames.at(name).runtime);
        if (nativeSharedInputs && !msvc && selectedPlatform.operatingSystem != NativeOperatingSystem::macos)
        {
          // Prefer this operation's new shared outputs; the stable directory
          // above supplies dependencies which do not need rebuilding.
          auto directory = linkTemporaryDirectory->lexically_relative(plan.projectRoot);
          if (directory.empty()) directory = *linkTemporaryDirectory;
          linkArgv.insert(linkArgv.begin() + 1,
              {"-Xlinker", "-rpath-link", "-Xlinker", detail::native_command_path(directory)});
        }
        if (nativeSharedInputs && selectedPlatform.operatingSystem == NativeOperatingSystem::macos)
        {
          // Darwin searches indirect install names through library paths, not
          // ELF's rpath-link. The complete native shared closure is observed
          // above. Prefer this operation's staged libraries over stable ones;
          // keep temporary paths outside the persistent command identity.
          linkArgv.insert(linkArgv.begin() + 1, {"-Xlinker", "-L", "-Xlinker", detail::native_command_path(*linkTemporaryDirectory),
              "-Xlinker", "-L", "-Xlinker", detail::native_command_path(plan.buildRoot)});
        }
        for (std::size_t arg = 0; arg + 1 < linkArgv.size(); ++arg)
          if (linkArgv[arg] == "-o")
            linkArgv[arg + 1] = detail::native_command_path(temporaryOutput);
        for (auto &output : additionalOutputs)
        {
          const auto associatedDirectory = create_native_temporary_directory(plan.buildRoot, "associated");
          if (!associatedDirectory)
          { plan.issues.push_back("cannot claim associated link output staging directory"); return false; }
          output.temporaryPath = *associatedDirectory / (msvc || output.symbolicTarget ? output.finalPath.filename() : fs::path{targetOutput.filename()}.concat(".map"));
          if (!output.symbolicTarget)
            for (auto &argument : linkArgv)
              if (argument == detail::native_command_path(output.finalPath)) argument = detail::native_command_path(output.temporaryPath);
        }
        if (target.kind == TargetKind::static_library)
        {
          const auto &archiver = archiverPath();
          if (!archiver) return false;
          auto command = detail::make_native_archive_command(*archiver, temporaryOutput, objects,
              targetToolchain ? targetToolchain->compilerFamily : "gcc", ipo.value_or(false));
          if (!command.valid()) { plan.issues.push_back(command.issue); return false; }
          linkArgv = std::move(command.arguments);
        }
        if (msvcLink)
        {
          msvcLink->output = temporaryOutput;
          for (const auto &output : additionalOutputs)
          {
            if (output.kind == NativeAssociatedArtifactKind::debug_database) msvcLink->programDatabase = output.temporaryPath;
            else if (output.kind == NativeAssociatedArtifactKind::optional_import_library) msvcLink->importLibrary = output.temporaryPath;
            else if (!output.symbolicTarget) msvcLink->linkMap = output.temporaryPath;
          }
          auto command = detail::make_msvc_native_link_command(*msvcLink);
          if (!command.valid()) { plan.issues.push_back(command.issue); return false; }
          linkArgv = std::move(command.arguments);
        }
        vix::engine::BuildTask task;
        task.id = taskPrefix + "link:" + name;
        task.kind = target.kind == TargetKind::static_library
                        ? vix::engine::BuildTaskKind::Archive
                        : vix::engine::BuildTaskKind::Link;
        task.command = std::move(linkArgv);
        task.msvcArgumentFile = msvc;
        task.commandHash = signature;
        task.workingDirectory = plan.projectRoot;
        task.deps = std::move(targetDeps);
        for (const auto &input : linkInputs)
          task.inputs.push_back(detail::native_command_path(input));
        task.outputs = {detail::native_command_path(temporaryOutput)};
        for (const auto &output : additionalOutputs)
          if (!output.symbolicTarget) task.outputs.push_back(detail::native_command_path(output.temporaryPath));
        if (environment) environment->apply(task);
        if (msvcLink)
        {
          auto inputs = std::make_shared<NativeLinkInputRequest>();
          inputs->platform = selectedPlatform; inputs->operands = msvcLink->operands;
          inputs->optionalImportLibrary = msvcLink->importLibrary;
          task.nativeLinkInputs = std::move(inputs);
        }
        plan.tasks.push_back(std::move(task));
        NativeBuildPlan::Publication publication;
        publication.taskId = taskPrefix + "link:" + name;
        publication.implicitLinkInputsAtPlan = std::move(implicitIdentity);
        publication.temporaryPath = temporaryOutput;
        publication.finalPath = targetOutput;
        publication.commandHash = signature;
        publication.linkInputs = std::move(plannedInputs);
        publication.additionalOutputs = std::move(additionalOutputs);
        publication.machineOutput = true;
        publication.archiveOutput = target.kind == TargetKind::static_library;
        publication.machinePlatform = selectedPlatform;
        plan.publications.push_back(std::move(publication));
        stablePublicationPaths.emplace(detail::native_command_path(temporaryOutput), detail::native_command_path(targetOutput));
        executionArtifacts[name] = temporaryOutput;
        if (msvcLink && msvcLink->importLibrary)
        {
          executionImportLibraries[name] = *msvcLink->importLibrary;
          stablePublicationPaths.emplace(detail::native_command_path(*msvcLink->importLibrary),
              detail::native_command_path(plan.buildRoot / detail::native_environment_path(artifactNames.at(name).primary + ".lib")));
        }
      }
      else
      {
        executionArtifacts[name] = targetOutput;
        if (msvc && target.kind == TargetKind::shared_library)
          executionImportLibraries[name] = plan.buildRoot / detail::native_environment_path(artifactNames.at(name).primary + ".lib");
      }

      if (target.kind == TargetKind::executable ||
          target.kind == TargetKind::shared_library ||
          target.kind == TargetKind::static_library)
      {
        NativePlannedArtifact artifact{name, target.kind, targetOutput};
        artifact.linkFile = stableLinkFile;
        artifact.associatedFiles = std::move(artifactFiles);
        for (const auto &alias : artifactNames.at(name).aliases) artifact.aliases.push_back(plan.buildRoot / alias);
        if (msvc && !importedRuntimeDirectory.empty()) artifact.runtimeLibraryDirectories.push_back(importedRuntimeDirectory);
        plan.artifacts.push_back(std::move(artifact));
      }
      return true;
    };

    for (const auto &name : selection.dependencyOrder)
      if (!planTarget(name))
        break;
    if (plan.valid() && requests_native_artifact(controls, NativeArtifactKind::disassembly))
    {
      const bool llvmInspector = cross || selectedPlatform.operatingSystem == NativeOperatingSystem::windows || selectedPlatform.operatingSystem == NativeOperatingSystem::macos;
      // GNU objdump retains the ordinary host ELF contract. Cross-format
      // inspection uses LLVM's format-aware reader, never a host-only fallback.
      std::optional<fs::path> inspector;
      if (llvmInspector)
      {
#ifdef _WIN32
        constexpr auto llvmName = "llvm-objdump.exe";
#else
        constexpr auto llvmName = "llvm-objdump";
#endif
        inspector = resolve_native_executable(detail::native_environment_path(plan.compiler).parent_path() / llvmName, plan.projectRoot, environment);
        if (!inspector) inspector = resolve_native_executable(llvmName, plan.projectRoot, environment);
      }
      else inspector = resolve_native_executable("objdump", plan.projectRoot, environment);
      struct MachineInput { std::string target; fs::path path; bool archive{false}; bool imported{false}; };
      std::vector<MachineInput> machineInputs;
      if (objectDisassembly)
      {
        for (const auto &artifact : plan.emittedArtifacts)
          if (artifact.category == NativeArtifactKind::object) machineInputs.push_back({artifact.target, artifact.path});
      }
      else for (const auto &artifact : plan.artifacts)
        machineInputs.push_back({artifact.target, artifact.path, artifact.kind == TargetKind::static_library,
            targets.at(artifact.target)->artifact.has_value()});
      if (!inspector) plan.issues.push_back(cross ?
          "cross-target disassembly requires a compatible llvm-objdump in the compiler directory or selected PATH" :
          "disassembly requires a compatible objdump executable in the selected tool environment");
      else for (std::size_t inputIndex = 0; inputIndex < machineInputs.size(); ++inputIndex)
      {
        const auto &artifact = machineInputs[inputIndex];
        if (exposedTargets.contains(artifact.target))
        {
          if (plan.inspections.size() + plan.emittedArtifacts.size() >= 16384)
          { plan.issues.push_back("native emission exceeds 16384 output records"); break; }
          BuildTask task; task.id = taskPrefix + "inspect:disassembly:" + artifact.target;
          if (objectDisassembly) task.id += ":object:" + std::to_string(inputIndex);
          task.kind = BuildTaskKind::Generate; task.workingDirectory = plan.projectRoot;
          task.inheritEnvironment = false; task.environment = {{"LC_ALL", "C"}};
          if (const auto selectedPath = native_environment_value(environment, "PATH")) task.environment.emplace_back("PATH", *selectedPath);
          task.command = {detail::native_command_path(*inspector), "-d"};
          // LLVM objdump releases do not all accept GNU's `--`. The input
          // is an Engine-owned absolute path, never an option or shell text.
          if (!llvmInspector) task.command.push_back("--");
          task.command.push_back("{input:0}");
          task.commandHash = sha256_hex(std::string{objectDisassembly ? "native-object-disassembly-v1\n" : "native-disassembly-v1\n"} + plan.configurationIdentity);
          auto recipe = std::make_shared<GeneratedFilesTask>();
          recipe->stateRoot = plan.buildRoot / ".vix-generators" / "inspections";
          recipe->isolatedWorkingDirectory = true;
          recipe->inputs = {{artifact.path, {}, {}}};
          recipe->outputs = {"disassembly.txt"}; recipe->stdoutOutput = recipe->outputs.front();
          task.generation = std::move(recipe);
          NativeEmittedArtifact emitted{NativeArtifactKind::disassembly, artifact.target, artifact.path, {},
              std::string{llvmInspector ? "llvm-objdump" : "objdump"} + (objectDisassembly ? " disassembly of the published native object" :
                  artifact.archive ? artifact.imported ? " disassembly of the imported native archive" : " disassembly of the published native archive" :
                  artifact.imported ? " disassembly of the imported native machine artifact" : " disassembly of the published native machine artifact"), plan.compilerIdentity,
              std::string{profile}, plan.configurationIdentity, task.command, {}, {}};
          emitted.command.back() = detail::native_command_path(artifact.path);
          std::size_t bytes = emitted.target.size() + detail::native_command_path(emitted.source).size() + emitted.producer.size() +
              emitted.toolchainIdentity.size() + emitted.configurationIdentity.size() + task.commandHash.size() +
              detail::native_command_path(task.workingDirectory).size() + detail::native_command_path(task.generation->stateRoot).size() + 256;
          for (const auto &argument : task.command) bytes += argument.size();
          for (const auto &[key, value] : task.environment) bytes += key.size() + value.size();
          if (bytes > 16 * 1024 * 1024 - emittedMetadataBytes)
          { plan.issues.push_back("native emission metadata exceeds 16 MiB"); break; }
          emittedMetadataBytes += bytes;
          plan.inspections.push_back({std::move(task), std::move(emitted)});
        }
      }
    }
    for (const auto &[root, identity] : includeNamespaces.observed_roots())
    {
      (void)identity;
      const auto combined = include_directory_identity({root}, includeNamespaces);
      plan.inputSnapshot.includeNamespaces.push_back({{root}, {}, {}, combined, namespacePolicy});
    }
    plan.includeNamespaceDirectoryObservations = includeNamespaces.release_directory_observations();
    plan.includeNamespaceFileObservations = includeNamespaces.release_file_observations();
    std::string namespaceIssue;
    if (!namespace_observations_match(plan.includeNamespaceDirectoryObservations, inputFingerprints, namespaceIssue))
      plan.issues.push_back(std::move(namespaceIssue));
    for (auto &artifact : plan.artifacts) artifact.role = role;
    if (plan.issues.empty())
    {
      std::string ownershipError;
      if (!validate_imported_artifact_ownership(plan, ownershipError))
        plan.issues.push_back(std::move(ownershipError));
    }
    if (!plan.issues.empty())
    {
      for (const auto &publication : plan.publications)
        discard_temporary_output(publication);
    }
    return plan;
  }

  NativeBuildPlan plan_native_project(
      const NativeProject &project, const fs::path &projectRoot,
      const fs::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &requestedTarget,
      const fs::path &sdkPrefix, std::string compilerLibstdcxxAbi,
      const std::optional<NativeSdkUsage> &usage,
      const process::ObservationOptions *observation, const NativeToolchainIdentity *cToolchain,
      const TestRegistration *compileTest, const NativeGeneratedInputs *generated, const NativeToolchainEnvironment *environment,
      NativeBuildRole role, const NativeBuildControls *controls, const fs::path &projectedOutput, InputFingerprintSession *compilerInputs, const NativeToolchainIdentity *targetToolchain)
  {
    NativeFeatureConfiguration configured;
    const auto *effective = &project;
    if (has_native_feature_configuration(project))
    {
      configured = configure_native_features(project);
      if (!configured.valid())
      {
        NativeBuildPlan invalid;
        for (const auto &issue : configured.validation.issues) invalid.issues.push_back(issue.message);
        return invalid;
      }
      effective = &*configured.project;
    }
    return plan_native_project_impl(*effective, projectRoot, buildRoot,
        std::move(compiler), std::move(compilerIdentity), profile,
        diagnostics, requestedTarget, sdkPrefix, false,
        std::move(compilerLibstdcxxAbi), usage, observation, cToolchain, {}, compileTest, {}, generated, environment, role, controls, {}, projectedOutput, compilerInputs, targetToolchain);
  }

  NativeBuildPlan plan_resolved_native_graph(
      const NativeProject &rootProject, const std::vector<ResolvedNativeTarget> &graph,
      const fs::path &projectRoot, const fs::path &buildRoot,
      std::string compiler, std::string compilerIdentity,
      std::string_view profile, vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &requestedTarget,
      const fs::path &sdkPrefix, std::string compilerLibstdcxxAbi,
      const std::optional<NativeSdkUsage> &usage,
      const process::ObservationOptions *observation, const NativeToolchainIdentity *cToolchain,
      const std::set<std::string> &defaultTargets, const TestRegistration *compileTest,
      const NativeGeneratedInputs *generated, const NativeToolchainEnvironment *environment,
      NativeBuildRole role, const NativeBuildControls *controls, const fs::path &projectedOutput, InputFingerprintSession *compilerInputs, const NativeToolchainIdentity *targetToolchain)
  {
    NativeBuildPlan invalid;
    std::map<std::string, fs::path> argumentRoots;
    std::set<std::string> legacyCTargets;
    std::map<std::string, std::optional<CStandard>> ownerCMinima;
    const auto pathPlatform = targetToolchain ? native_source_platform_from_compiler_target(targetToolchain->compilerTarget) :
        usage && !usage->compilerTarget.empty() ? native_source_platform_from_compiler_target(usage->compilerTarget) : native_host_source_platform();
    {
      std::map<std::pair<std::string, fs::path>, NativeProject> projects;
      std::map<std::pair<std::string, fs::path>, std::shared_ptr<const NativeGenerationCatalog>> generationOwners;
      std::set<std::string> buildNames;
      for (const auto &entry : graph)
      {
        if (entry.buildName.empty() || !buildNames.insert(entry.buildName).second)
          invalid.issues.push_back("duplicate or empty resolved native target identity");
        if (!entry.target.localUses.empty())
          invalid.issues.push_back("resolved native target retains unresolved local target uses: " + entry.buildName);
        auto &local = projects[{entry.packageNodeId, entry.sourceRoot}];
        if (!local.name.empty() && (local.format != entry.projectFormat ||
            local.cStandard != entry.projectCStandard || local.cxxStandard != entry.projectStandard))
          invalid.issues.push_back("inconsistent resolved native project metadata");
        if (entry.generation)
        {
          const auto [owner, inserted] = generationOwners.emplace(std::pair{entry.packageNodeId, entry.sourceRoot}, entry.generation);
          if (inserted) local.generators = entry.generation->generators;
          else if (owner->second != entry.generation) invalid.issues.push_back("inconsistent resolved native generation catalog");
        }
        local.name = "resolved";
        local.format = entry.projectFormat;
        local.cStandard = entry.projectCStandard;
        local.cxxStandard = entry.projectStandard;
        auto target = entry.target;
        target.packageUses.clear(); // Resolved edges are checked by resolve_targets.
        if (entry.projectFormat == 1)
          for (const auto &source : target.sources)
            if (fs::path{source}.extension() == ".c") legacyCTargets.insert(entry.buildName);
        local.targets.push_back(std::move(target));
      }
      for (const auto &[key, local] : projects)
      {
        for (const auto &issue : validate_native_project(local).issues)
          invalid.issues.push_back(issue.message);
        for (const auto &issue : validate_native_build_paths(local, key.second, &pathPlatform,
            ConditionalInputAvailability::deferred_to_native_plan).issues)
          invalid.issues.push_back(issue.message);
      }
    }
    if (!invalid.valid()) return invalid;
    NativeProject merged;
    merged.name = rootProject.name;
    merged.format = rootProject.format;
    merged.cStandard = rootProject.cStandard;
    merged.cxxStandard = rootProject.cxxStandard;
    merged.tests = rootProject.tests;
    std::set<std::string> identities;
    for (const auto &entry : graph)
      identities.insert(entry.buildName);
    std::set<std::string> roots;
    if (!defaultTargets.empty()) roots = defaultTargets;
    else for (const auto &target : rootProject.targets)
      if (target.defaultBuild && !target.hostTool && !native_target_is_imported(target) && target.kind != TargetKind::interface_library) roots.insert(target.name);
    if (!requestedTarget && roots.empty())
    { invalid.issues.emplace_back("native project has no buildable targets"); return invalid; }
    std::set<std::string> preparedSelection;
    std::map<std::string, std::shared_ptr<const NativePreparedLibrary>> preparedLibraries;
    std::set<std::string> preparedNames;
    if (role == NativeBuildRole::target)
      for (const auto &entry : graph) if (entry.preparedLibrary) preparedNames.insert(entry.buildName);
    if (!preparedNames.empty())
    {
      auto bound = resolve_native_target_bindings(graph);
      if (!bound.valid()) { invalid.issues = std::move(bound.issues); return invalid; }
      for (auto &target : bound.targets)
      {
        if (preparedNames.contains(target.name)) { target.pathDefinitions.clear(); target.artifactUses.clear(); }
        if (!target.artifactUses.empty())
        {
          auto selected = select_native_artifact_uses(target, pathPlatform);
          if (!selected.valid()) { invalid.issues = std::move(selected.issues); return invalid; }
          target = std::move(*selected.target);
        }
      }
      const NativeBuildControls defaults;
      const auto selected = resolve_targets(bound.targets, requestedTarget, roots,
          !compileTest && native_emission_requires_final_artifact(controls ? *controls : defaults));
      if (!selected.valid()) { invalid.issues = selected.issues; return invalid; }
      preparedSelection = selected.selected;
    }
    detail::NativeArtifactTargetBindings artifactBindings(graph);
    for (const auto &entry : graph)
    {
      NativeTarget target = entry.target;
      if (!artifactBindings.apply(entry, target, invalid.issues)) continue;
      argumentRoots.emplace(entry.buildName, entry.sourceRoot);
      // Preserve usage declarations independently of the frozen compilation
      // default; a root default must not become another member's requirement.
      ownerCMinima.emplace(entry.buildName, native_target_is_imported(target) ? std::nullopt :
          target.cStandard ? target.cStandard : entry.projectCStandard);
      target.name = entry.buildName;
      if (!target.cxxStandard && !native_target_is_imported(target)) target.cxxStandard = entry.projectStandard.value_or(CxxStandard::cxx20);
      if (!target.cStandard && !native_target_is_imported(target) && entry.projectFormat >= 2 && target.kind != TargetKind::interface_library)
        target.cStandard = entry.projectCStandard.value_or(CStandard::c17);
      // Interface targets export an explicitly declared owner C minimum. They
      // do not acquire C17 merely because the current root defaults to it.
      if (!target.cStandard && !native_target_is_imported(target) && entry.projectFormat >= 2 && target.kind == TargetKind::interface_library)
        target.cStandard = entry.projectCStandard;
      if (preparedSelection.contains(entry.buildName) && entry.preparedLibrary &&
          !detail::project_prepared_native_library(entry, target, profile, diagnostics, targetToolchain, cToolchain, usage, environment, invalid.issues))
        continue;
      if (preparedSelection.contains(entry.buildName) && entry.preparedLibrary)
        preparedLibraries.emplace(entry.buildName, entry.preparedLibrary);
      merged.format = std::max(merged.format, entry.projectFormat);
      for (auto &source : target.sources)
        source = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(source)).lexically_normal());
      for (auto &group : target.sourceGroups)
        for (auto &source : group.sources)
          source = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(source)).lexically_normal());
      for (auto &group : target.includes)
        for (auto &include : group.paths)
          include = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(include)).lexically_normal());
      for (auto &requirements : target.platformRequirements)
        for (auto &group : requirements.includes)
          for (auto &include : group.paths)
            include = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(include)).lexically_normal());
      for (auto &header : target.configuredHeaders)
        header.input = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(header.input)).lexically_normal());
      for (auto &source : target.configuredSources)
        source.input = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(source.input)).lexically_normal());
      if (target.artifact) *target.artifact = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(*target.artifact)).lexically_normal());
      for (auto &candidate : target.platformArtifacts)
        candidate.file = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(candidate.file)).lexically_normal());
      if (target.runtime && target.runtime->file)
        *target.runtime->file = detail::native_command_path((entry.sourceRoot / detail::native_environment_path(*target.runtime->file)).lexically_normal());
      target.uses = entry.resolvedUses;
      target.packageUses.clear();
      for (const auto &use : target.uses)
        if (!identities.contains(use.target))
          invalid.issues.emplace_back("native Engine planner cannot consume external CMake target: " + use.target);
      merged.targets.push_back(std::move(target));
    }
    if (!invalid.valid()) return invalid;
    if (merged.format >= 2 && !legacyCTargets.empty())
    {
      auto targets = merged.targets;
      for (auto &target : targets)
        if (!target.artifactUses.empty())
        {
          auto projected = select_native_artifact_uses(target, targetToolchain ?
              native_source_platform_from_compiler_target(targetToolchain->compilerTarget) : native_host_source_platform());
          if (!projected.valid()) { invalid.issues = std::move(projected.issues); return invalid; }
          target = std::move(*projected.target);
        }
      const auto selected = resolve_targets(targets, requestedTarget, roots);
      if (!selected.valid()) { invalid.issues = selected.issues; return invalid; }
      for (const auto &name : legacyCTargets)
        if (selected.selected.contains(name))
          invalid.issues.push_back("C sources require native manifest format 2: " + name);
      if (!invalid.valid()) return invalid;
    }
    auto plan = plan_native_project_impl(merged, projectRoot, buildRoot,
        std::move(compiler), std::move(compilerIdentity), profile,
        diagnostics, requestedTarget, sdkPrefix, true,
        std::move(compilerLibstdcxxAbi), usage, observation, cToolchain, roots, compileTest, ownerCMinima, generated, environment, role, controls, argumentRoots, projectedOutput, compilerInputs, targetToolchain, preparedLibraries);
    if (role == NativeBuildRole::target)
    {
      std::set<const NativePreparedLibrary *> retained;
      std::set<const NativeBuildInputSnapshot *> snapshots;
      for (const auto &entry : graph)
        if (preparedSelection.contains(entry.buildName) && entry.preparedLibrary && retained.insert(entry.preparedLibrary.get()).second)
        {
          const auto &inputs = entry.preparedLibrary->data().inputs;
          for (const auto &snapshot : inputs)
            if (snapshots.insert(snapshot.get()).second) plan.preparedInputSnapshots.push_back(snapshot);
        }
    }
    return plan;
  }

  bool publish_native_plan_outputs(const NativeBuildPlan &plan,
                                   const vix::engine::ExecutionResult &result,
                                   std::string &diagnostic)
  { return publish_native_plan_outputs(plan, result, diagnostic, nullptr); }

  bool publish_native_plan_outputs(const NativeBuildPlan &plan,
      const vix::engine::ExecutionResult &result, std::string &diagnostic,
      NativeBuildInputSnapshot *publishedInputs, const process::ObservationOptions *observation)
  {
    if (publishedInputs) *publishedInputs = plan.inputSnapshot;
    const auto discard_unpublished = [&]
    {
      for (const auto &publication : plan.publications)
        discard_temporary_output(publication);
    };
    if (result.status != vix::engine::ExecutionStatus::Succeeded)
    {
      diagnostic = result.status == vix::engine::ExecutionStatus::Cancelled
                       ? "native Engine build cancelled"
                       : "native Engine task graph failed";
      discard_unpublished();
      return false;
    }

    if (!validate_imported_artifact_ownership(plan, diagnostic))
    { discard_unpublished(); return false; }

    // Tools have finished producing the staged data. Verify their observed
    // bytes once at this gate; subsequent renames execute no tool processes.
    if (!plan.toolchainInputs.empty())
    {
      vix::engine::InputFingerprintSession publicationToolFingerprints;
      if (!native_inputs_match(plan.toolchainInputs, diagnostic, &publicationToolFingerprints))
      { discard_unpublished(); return false; }
    }
    if (!native_plan_configuration_matches(plan, diagnostic, observation))
    { discard_unpublished(); return false; }
    InputFingerprintSession lookupObservations;
    if (!namespace_observations_match(plan.includeNamespaceFileObservations, lookupObservations, diagnostic, "native compiler lookup input"))
    { discard_unpublished(); return false; }
    auto lateInputs = detail::native_link_publication_inputs(plan, result, observation);
    if (!lateInputs.valid()) { diagnostic = lateInputs.issue; discard_unpublished(); return false; }
    vix::engine::ObjectCache cache(plan.buildRoot);
    std::map<fs::path, std::string> compilerObservations;
    std::map<std::string, std::string> verifiedCompileInputs;
    InputFingerprintSession compilerMetadata, publicationInputs;
    std::unique_ptr<detail::IncludeNamespaceSession> compilerPaths;
    const auto observeCompilerInput = [&](const fs::path &file) {
      if (!compilerPaths)
        compilerPaths = std::make_unique<detail::IncludeNamespaceSession>(plan.includeNamespacePolicy ? *plan.includeNamespacePolicy : NativeIncludeNamespacePolicy{}, compilerMetadata);
      std::error_code error;
      const auto path = fs::canonical(file, error);
      if (error || !fs::is_regular_file(path, error) || error || !compilerPaths->permitted(path))
      { diagnostic = "compiler dependency is not a regular declared source or generated input: " + detail::native_command_path(file); return false; }
      const auto actual = compilerMetadata.file_observation_identity(path);
      if (!actual) { diagnostic = "cannot observe published compiler input: " + detail::native_command_path(file); return false; }
      if (plan.includeNamespaceFileObservations)
        if (const auto expected = plan.includeNamespaceFileObservations->find(path); expected != plan.includeNamespaceFileObservations->end() && *actual != expected->second)
        { diagnostic = "native compiler input changed after its pre-compilation observation: " + detail::native_command_path(file); return false; }
      const auto [previous, inserted] = compilerObservations.emplace(path, *actual);
      if (!inserted && previous->second != *actual)
      { diagnostic = "native compiler input changed during publication: " + detail::native_command_path(file); return false; }
      return true;
    };
    std::map<std::string, AdditionalOutputEvidence> additionalEvidence;
    std::map<fs::path, TargetKind> publishedKinds;
    for (const auto &artifact : plan.artifacts)
      if (!artifact.imported)
      {
        const auto [known, inserted] = publishedKinds.emplace(artifact.path, artifact.kind);
        if (!inserted && known->second != artifact.kind)
        { diagnostic = "native output has contradictory target kinds"; discard_unpublished(); return false; }
      }
    for (const auto &publication : plan.publications)
    {
      std::error_code ec;
      for (const auto &output : publication.additionalOutputs)
      {
        if (output.kind != NativeAssociatedArtifactKind::regular_file && !lateInputs.identities.contains(publication.taskId))
        { diagnostic = "typed associated outputs require Engine-owned native linker evidence"; discard_unpublished(); return false; }
        if (lateInputs.absentOutputs.contains(output.finalPath))
        {
          const auto status = fs::symlink_status(output.finalPath, ec);
          if ((ec && ec != std::errc::no_such_file_or_directory) ||
              (status.type() != fs::file_type::not_found && !fs::is_regular_file(status) && !fs::is_symlink(status)))
          { diagnostic = "cannot retire a non-file native import-library output"; discard_unpublished(); return false; }
          ec.clear();
        }
      }
      for (const auto &auxiliary : publication.temporaryAuxiliaryOutputs)
        if (!fs::is_regular_file(fs::symlink_status(auxiliary, ec)) || ec)
        {
          diagnostic = "Engine task did not produce its required compiler scratch output: " + publication.taskId;
          discard_unpublished(); return false;
        }
      if (!fs::is_regular_file(publication.temporaryPath, ec) || ec)
      {
        diagnostic = "Engine task did not produce a publishable artifact: " +
                     publication.taskId;
        discard_unpublished();
        return false;
      }
      if (publication.machineOutput)
      {
        const auto info = inspect_native_artifact(publication.temporaryPath);
        const auto issue = native_artifact_target_issue(info, publication.machinePlatform, publication.archiveOutput);
        const bool invalidLinkImage = lateInputs.identities.contains(publication.taskId) &&
            (info.archive || info.machines.empty() || std::any_of(info.machines.begin(), info.machines.end(), [](const auto &machine) {
              return machine.format != NativeObjectFormat::pe;
            }));
        const auto declaredKind = publishedKinds.find(publication.finalPath);
        const bool invalidPeRole = lateInputs.identities.contains(publication.taskId) && declaredKind != publishedKinds.end() &&
            (info.peImages.size() != 1 || info.peImages.front().dynamicLibrary != (declaredKind->second == TargetKind::shared_library));
        if (!issue.empty() || invalidLinkImage || invalidPeRole)
        {
          diagnostic = "native output is incompatible with its declared target: " + publication.taskId + ": " +
              (invalidPeRole ? "PE image kind contradicts its executable or DLL target" : invalidLinkImage ? "MSVC LINK did not produce a PE image" : issue);
          discard_unpublished(); return false;
        }
      }
      for (const auto &output : publication.additionalOutputs)
        if (output.kind == NativeAssociatedArtifactKind::optional_import_library &&
            !lateInputs.absentOutputs.contains(output.finalPath))
        {
          const auto info = inspect_native_artifact(output.temporaryPath);
          const auto bytes = publication.finalPath.filename().u8string();
          const std::string imageName{bytes.begin(), bytes.end()};
          // Traditional descriptor-only import libraries need not have short
          // import records. Their command provenance still binds the DLL name;
          // reject every contradictory name which the format reader observes.
          if (!info.archive || !native_artifact_target_issue(info, publication.machinePlatform).empty() ||
              publication.temporaryPath.filename() != publication.finalPath.filename() ||
              std::any_of(info.coffImportLibraries.begin(), info.coffImportLibraries.end(),
                  [&](const auto &name) { return name != imageName; }))
          { diagnostic = "native import library is incompatible with its published DLL"; discard_unpublished(); return false; }
        }
      for (const auto &output : publication.additionalOutputs)
        if (output.symbolicTarget)
        {
          if (publication.compileObject || *output.symbolicTarget != publication.finalPath.filename() ||
              output.finalPath.parent_path() != publication.finalPath.parent_path() || output.finalPath == publication.finalPath)
          { diagnostic = "invalid native artifact alias declaration"; discard_unpublished(); return false; }
          ec.clear();
          fs::create_symlink(*output.symbolicTarget, output.temporaryPath, ec);
          if (ec)
          { diagnostic = "cannot prepare native artifact alias: " + detail::native_command_path(output.finalPath); discard_unpublished(); return false; }
        }
      if (!publication.additionalOutputs.empty())
      {
        const auto evidence = additional_output_evidence(publication.additionalOutputs, true);
        if (!evidence)
        { diagnostic = "Engine task did not produce a complete, bounded associated output set: " + publication.taskId; discard_unpublished(); return false; }
        additionalEvidence.emplace(publication.taskId, *evidence);
      }
      if (publication.compileObject)
      {
        if (!observeCompilerInput(publication.source)) { discard_unpublished(); return false; }
        const auto currentModified = fs::last_write_time(publication.source, ec);
        if (ec || currentModified != publication.sourceModifiedAtPlan ||
            vix::engine::ObjectCache::compute_input_hash(publication.source, {}) !=
                publication.sourceInputHashAtPlan)
        {
          diagnostic = "native source changed during compilation: " +
                       detail::native_command_path(publication.source);
          discard_unpublished();
          return false;
        }
        std::vector<fs::path> dependencies;
        if (!fs::is_regular_file(publication.temporaryDependencyFile, ec) ||
            ec ||
            !dependency_file_matches(publication.temporaryDependencyFile,
                                     publication.source, publication.finalPath,
                                     dependencies, publication.dependencyFormat))
        {
          diagnostic = "compiler dependency evidence is invalid for " +
                       publication.taskId;
          discard_unpublished();
          return false;
        }
        for (const auto &dependency : dependencies)
        {
          if (!observeCompilerInput(dependency)) { discard_unpublished(); return false; }
          const auto known = std::find_if(
              publication.dependenciesAtPlan.begin(),
              publication.dependenciesAtPlan.end(),
              [&](const auto &snapshot) { return snapshot.path == dependency; });
          const auto modified = fs::last_write_time(dependency, ec);
          if (ec || (known == publication.dependenciesAtPlan.end()
                         ? modified > publication.dependencyObservationTime
                         : modified != known->modified ||
                               vix::engine::ObjectCache::compute_input_hash(
                                   dependency, {}) != known->contentHash))
          {
            diagnostic = "native dependency changed during compilation: " +
                         detail::native_command_path(dependency);
            discard_unpublished();
            return false;
          }
        }
        const auto inputHash = publicationInputs.compute_input_hash(publication.source, dependencies);
        if (!inputHash || !publicationInputs.valid())
        { diagnostic = "cannot verify native compilation input identity before publication"; discard_unpublished(); return false; }
        verifiedCompileInputs.emplace(publication.taskId, *inputHash);
      }
    }
    vix::engine::InputFingerprintSession publicationFingerprints;
    std::map<std::string, std::string> linkEvidence;
    for (const auto &publication : plan.publications)
    {
      if (publication.compileObject)
        continue;
      std::vector<std::string> identities;
      identities.reserve(publication.linkInputs.size());
      for (const auto &input : publication.linkInputs)
      {
        const auto identity = file_content_identity(
            input.actualPath, {}, &publicationFingerprints);
        if (!identity ||
            (!input.contentIdentityAtPlan.empty() &&
             *identity != input.contentIdentityAtPlan))
        {
          diagnostic = "native link input changed during build: " +
                       detail::native_command_path(input.stablePath);
          discard_unpublished();
          return false;
        }
        identities.push_back(*identity);
      }
      const auto implicit = lateInputs.identities.find(publication.taskId);
      linkEvidence.emplace(publication.taskId,
                           link_input_evidence(publication.commandHash,
                                               publication.linkInputs, identities,
                                               implicit == lateInputs.identities.end() ? std::string_view{} : std::string_view{implicit->second}));
    }
    for (const auto &requirement : plan.runtimeRequirements)
    {
      auto candidate = requirement.artifact;
      for (const auto &publication : plan.publications)
        if (publication.finalPath == candidate) { candidate = publication.temporaryPath; break; }
      const auto dynamic = inspect_native_runtime(candidate, requirement.machinePlatform.operatingSystem ? requirement.machinePlatform : native_host_source_platform(), diagnostic);
      const auto dependencyMatches = [&](std::string_view name) {
        return std::any_of(dynamic->dependencies.begin(), dynamic->dependencies.end(), [&](const auto &dependency) {
          return dependency == name || dependency == "@rpath/" + std::string{name} || dependency == "@loader_path/" + std::string{name};
        });
      };
      bool unknownWindowsDependency = false;
      if (dynamic && requirement.machinePlatform.operatingSystem == NativeOperatingSystem::windows)
      {
        const auto folded = [](std::string value) {
          for (auto &character : value) if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
          return value;
        };
        for (const auto &needed : dynamic->dependencies)
          if (!native_platform_runtime_name(needed, requirement.machinePlatform) &&
              std::none_of(requirement.names.begin(), requirement.names.end(), [&](const auto &provided) { return folded(provided) == folded(needed); }) &&
              std::none_of(plan.artifacts.begin(), plan.artifacts.end(), [&](const auto &provided) {
                return provided.kind == TargetKind::shared_library && provided.path.parent_path() == requirement.artifact.parent_path() &&
                    folded(detail::native_command_path(provided.path.filename())) == folded(needed);
              }))
            unknownWindowsDependency = true;
      }
      if (!dynamic || unknownWindowsDependency || (!requirement.searchPath.empty() && std::any_of(requirement.names.begin(), requirement.names.end(), dependencyMatches) &&
          !native_runtime_has_search_path(*dynamic, requirement.machinePlatform.operatingSystem ? requirement.machinePlatform : native_host_source_platform(), requirement.searchPath)))
      {
        diagnostic = "native artifact does not preserve its declared imported runtime closure: " + detail::native_command_path(requirement.artifact) + ": " + diagnostic;
        discard_unpublished(); return false;
      }
    }
    detail::PublicationInputAliases publicationAliases;
    std::set<fs::path> replacedOutputs;
    for (const auto &publication : plan.publications)
    {
      if (plan.compilerChecks.contains(publication.taskId)) continue;
      replacedOutputs.insert(publication.finalPath);
      for (const auto &output : publication.additionalOutputs)
        if (!output.symbolicTarget) replacedOutputs.insert(output.finalPath);
    }
    if (!publicationAliases.capture(imported_artifact_inputs(plan), replacedOutputs, diagnostic))
    { discard_unpublished(); return false; }
    for (const auto &publication : plan.publications)
    {
      if (plan.compilerChecks.contains(publication.taskId))
      {
        discard_temporary_output(publication);
        continue;
      }
      std::error_code ec;
      const auto signature = fs::path{publication.finalPath}.concat(".vix-signature");
      if (!publication.compileObject)
      {
        // Remove the old evidence before replacing the output. An interrupted
        // publication must leave the next build unable to certify that output.
        fs::remove(signature, ec);
        if (ec)
        {
          diagnostic = "cannot invalidate native target signature: " +
                       detail::native_command_path(signature);
          discard_unpublished();
          return false;
        }
      }
      if (!detail::native_configuration_matches_without_namespaces(plan, diagnostic))
      { discard_unpublished(); return false; }
      if (!publish_file(publication.temporaryPath, publication.finalPath))
      {
        diagnostic = "Engine task did not produce a publishable artifact: " +
                     publication.taskId;
        discard_unpublished();
        return false;
      }
      for (const auto &output : publication.additionalOutputs)
      {
        if (lateInputs.absentOutputs.contains(output.finalPath))
        {
          // This is a declared owned output slot. Unlink only its final file
          // component; never follow an old alias or recursively remove a tree.
          if (!vix::engine::detail::retire_artifact_file(output.finalPath, ec))
          { diagnostic = "cannot retire native import-library output: " + detail::native_command_path(output.finalPath); discard_unpublished(); return false; }
        }
        else if (!publish_file(output.temporaryPath, output.finalPath))
        { diagnostic = "cannot publish native associated output: " + detail::native_command_path(output.finalPath); discard_unpublished(); return false; }
      }
      if (publication.compileObject)
      {
        if (!fs::is_regular_file(publication.temporaryDependencyFile, ec) ||
            ec ||
            !publish_file(publication.temporaryDependencyFile,
                          publication.finalDependencyFile))
        {
          diagnostic =
              "compiler dependency evidence could not be published for " +
              publication.taskId;
          discard_unpublished();
          return false;
        }
        std::vector<fs::path> dependencies;
        if (!dependency_file_matches(publication.finalDependencyFile,
                                     publication.source, publication.finalPath,
                                     dependencies, publication.dependencyFormat))
        {
          diagnostic = "compiler dependency evidence is invalid for " +
                       publication.taskId;
          discard_unpublished();
          return false;
        }
        vix::engine::BuildTask cacheTask;
        cacheTask.id = publication.taskId;
        cacheTask.kind = vix::engine::BuildTaskKind::Compile;
        cacheTask.commandHash = publication.commandHash;
        const auto &inputHash = verifiedCompileInputs.at(publication.taskId);
        const auto key = vix::engine::ObjectCache::compute_object_key(
            publication.source, inputHash, publication.commandHash,
            publication.buildFingerprint);
        if (!cache.store(key, publication.source, publication.finalPath,
                         publication.finalDependencyFile, inputHash,
                         publication.commandHash))
        {
          diagnostic = "unable to publish native object cache evidence";
          discard_unpublished();
          return false;
        }
      }
      else
      {
        std::optional<InputFingerprintSession> completedOutputs;
        if (const auto expected = lateInputs.expectedOutputs.find(publication.finalPath); expected != lateInputs.expectedOutputs.end())
        {
          completedOutputs.emplace();
          const auto matches = [&](const fs::path &file) {
            const auto hash = lateInputs.expectedOutputs.find(file);
            return hash != lateInputs.expectedOutputs.end() &&
                completedOutputs->sha256_file_identity_bounded(file, 1024ull * 1024 * 1024) == hash->second;
          };
          if (!matches(publication.finalPath) || std::any_of(publication.additionalOutputs.begin(), publication.additionalOutputs.end(), [&](const auto &output) {
                if (lateInputs.absentOutputs.contains(output.finalPath))
                {
                  std::error_code error; const auto status = fs::symlink_status(output.finalPath, error);
                  return status.type() != fs::file_type::not_found || (error && error != std::errc::no_such_file_or_directory);
                }
                return !output.symbolicTarget && !matches(output.finalPath);
              }))
          { diagnostic = "native published linker output does not match owned process completion"; discard_unpublished(); return false; }
        }
        const auto outputIdentity = file_content_identity(publication.finalPath, {}, completedOutputs ? &*completedOutputs : nullptr);
        const auto associated = additional_output_evidence(publication.additionalOutputs, false);
        const std::string expectedAdditional = publication.additionalOutputs.empty() ? std::string{} : additionalEvidence.at(publication.taskId).identity;
        const auto record = outputIdentity ? link_publication_record(publication.commandHash,
            linkEvidence.at(publication.taskId), *outputIdentity, expectedAdditional) : std::string{};
        if (!outputIdentity || (completedOutputs && !completedOutputs->valid()) || !associated ||
            associated->identity != expectedAdditional || !write_text(signature, record))
        {
          diagnostic = "unable to publish native target signature";
          discard_unpublished();
          return false;
        }
        if (publishedInputs)
        {
          publishedInputs->artifactContents.insert_or_assign(publication.finalPath, *outputIdentity);
          publishedInputs->publicationRecords.insert_or_assign(signature, record);
          for (const auto &[file, identity] : associated->files) publishedInputs->artifactContents.insert_or_assign(file, identity);
          for (const auto &file : associated->absent) publishedInputs->configurationInputs.push_back({file, {}, true});
          for (const auto &output : publication.additionalOutputs)
            if (output.symbolicTarget) publishedInputs->artifactAliases.insert_or_assign(output.finalPath, *output.symbolicTarget);
        }
      }
    }
    if (!publicationAliases.verify(diagnostic)) { discard_unpublished(); return false; }
    if (!plan.publications.empty())
    {
      InputFingerprintSession finalMetadata;
      const auto actualInputs = publicationAliases.translate(
          std::make_shared<const std::map<fs::path, std::string>>(std::move(compilerObservations)));
      if (!namespace_observations_match(actualInputs, finalMetadata, diagnostic, "native compiler input") ||
          !namespace_observations_match(publicationAliases.translate(plan.includeNamespaceFileObservations), finalMetadata, diagnostic, "native compiler lookup input") ||
          !native_plan_configuration_matches(plan, diagnostic, observation))
      { discard_unpublished(); return false; }
    }
    if (!lateInputs.identities.empty())
    {
      lateInputs.retained.toolFileObservations = publicationAliases.translate(lateInputs.retained.toolFileObservations);
      if (!native_input_snapshot_matches(lateInputs.retained, diagnostic, observation))
      { discard_unpublished(); return false; }
      if (publishedInputs)
      {
        publishedInputs->configurationInputs.insert(publishedInputs->configurationInputs.end(),
            lateInputs.retained.configurationInputs.begin(), lateInputs.retained.configurationInputs.end());
        if (lateInputs.retained.toolFileObservations)
        {
          auto merged = publishedInputs->toolFileObservations ? *publishedInputs->toolFileObservations : std::map<fs::path, std::string>{};
          for (const auto &[path, expected] : *lateInputs.retained.toolFileObservations)
          {
            const auto [existing, inserted] = merged.emplace(path, expected);
            if (!inserted && existing->second != expected)
            {
              const bool oldFollow = !vix::engine::detail::is_native_file_binding_identity(existing->second);
              const bool newFollow = !vix::engine::detail::is_native_file_binding_identity(expected);
              if (oldFollow == newFollow)
              { diagnostic = "native published linker input observations disagree"; discard_unpublished(); return false; }
              if (newFollow) existing->second = expected;
            }
          }
          publishedInputs->toolFileObservations = std::make_shared<const std::map<fs::path, std::string>>(std::move(merged));
        }
      }
    }
    for (const auto &publication : plan.publications)
    {
      discard_compile_auxiliary_outputs(publication);
      retire_temporary_directory(publication);
    }
    return true;
  }
} // namespace vix::engine::native
