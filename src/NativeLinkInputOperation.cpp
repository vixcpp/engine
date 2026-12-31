#include "NativeLinkInputOperation.hpp"
#include "MsvcNativeLinkInputs.hpp"
#include "MsvcCoffLinkEvidence.hpp"
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <set>
#include <array>
#include <algorithm>

namespace vix::engine::detail
{
  namespace
  {
    namespace fs = std::filesystem;
    std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
    fs::path path(std::string_view bytes) { return fs::path{std::u8string{bytes.begin(), bytes.end()}}; }
    bool absolute_file(const fs::path &file)
    { return file.is_absolute() && file.has_filename() && file.filename() != "." && file.filename() != ".." &&
        file.native().find(fs::path::value_type{}) == fs::path::string_type::npos; }
    constexpr std::array<std::string_view, 4> consumedVariables{"LIB", "LINK", "_LINK_", "PATH"};
    struct LinkArguments { std::vector<std::string> tuning; std::string issue; fs::path output, debugDatabase, importLibrary, map; };
    LinkArguments inspect(const BuildTask &task)
    {
      LinkArguments result;
      const auto reject = [&](std::string issue) { result.issue = std::move(issue); return result; };
      if (!task.nativeLinkInputs || task.nativeLinkInputs->dialect != native::NativeLinkInputDialect::msvc_coff ||
          task.kind != BuildTaskKind::Link || task.generation || task.expectedExitCode != 0 || task.expectNonzeroExit || task.alternateExitCode ||
          task.command.empty() || task.command.front().size() > 32766 ||
          !absolute_file(path(task.command.front())) || !task.workingDirectory.is_absolute() ||
          task.workingDirectory.native().size() > 4096 ||
          task.workingDirectory.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        return reject("native linker input observation requires an owned MSVC Link task with an absolute selected tool");
      const auto &request = *task.nativeLinkInputs;
      if (request.platform.operatingSystem != native::NativeOperatingSystem::windows || !request.platform.architecture ||
          request.operands.empty() || request.operands.size() > 8192 || task.command.size() > 16384 || task.outputs.size() > 4)
        return reject("native linker input request has an invalid target or operand budget");
      const auto machine = request.platform.architecture == native::NativeArchitecture::x86_32 ? "/MACHINE:X86" :
          request.platform.architecture == native::NativeArchitecture::x86_64 ? "/MACHINE:X64" :
          request.platform.architecture == native::NativeArchitecture::aarch64 ? "/MACHINE:ARM64" : "";
      if (!*machine) return reject("unsupported native MSVC linker input architecture");
      for (const auto &operand : request.operands)
        if (!absolute_file(operand) || operand.native().size() > 4096)
          return reject("native MSVC link operand must be an absolute bounded file path");
      std::set<fs::path> outputs, normalizedOutputs;
      for (const auto &output : task.outputs)
        if (output.size() > 32766 || !absolute_file(path(output)) || !outputs.insert(path(output)).second ||
            !normalizedOutputs.insert(path(output).lexically_normal()).second)
          return reject("native link outputs must be distinct absolute files");
      std::size_t operand = 0, bytes = 0;
      std::set<std::string> controls;
      std::set<fs::path> commandOutputs;
      for (std::size_t index = 1; index < task.command.size(); ++index)
      {
        const auto &argument = task.command[index];
        if (argument.empty() || argument.find('\0') != argument.npos || argument.size() > 1024 * 1024 - bytes)
          return reject("native MSVC link command has invalid or excessive arguments");
        bytes += argument.size();
        if (operand < request.operands.size() && argument == text(request.operands[operand]))
        {
          if (!absolute_file(request.operands[operand]) || normalizedOutputs.contains(request.operands[operand].lexically_normal()))
            return reject("native MSVC link operand is relative or aliases an output");
          ++operand; continue;
        }
        const auto option = native::detail::msvc_link_option_upper(argument);
        const auto colon = option.find(':'); const auto name = option.substr(0, colon);
        if (name == "/OUT" || name == "/PDB" || name == "/IMPLIB" || name == "/MAP")
        {
          if (colon == option.npos || !controls.insert(name).second ||
              !absolute_file(path(std::string_view{argument}.substr(colon + 1))))
            return reject("native MSVC link output control is missing, repeated or relative");
          // Matching logical output locators cannot collapse symlink/.. lookup.
          const auto file = path(std::string_view{argument}.substr(colon + 1));
          if (!outputs.contains(file) || !commandOutputs.insert(file).second)
            return reject("native MSVC link command output is undeclared or overlaps another output");
          if (name == "/OUT") result.output = file;
          else if (name == "/PDB") result.debugDatabase = file;
          else if (name == "/IMPLIB") result.importLibrary = file;
          else if (name == "/MAP") result.map = file;
        }
        else if (name == "/MACHINE" || name == "/DEBUG" || name == "/PDBALTPATH" || option == "/DLL")
        {
          if (!controls.insert(name).second || (name == "/MACHINE" && option != machine) ||
              (name == "/DEBUG" && option != "/DEBUG:FULL") ||
              (name == "/PDBALTPATH" && argument != "/PDBALTPATH:%_PDB%"))
            return reject("native MSVC link target/debug control is conflicting or unsupported");
        }
        else if (const auto issue = validate_msvc_native_link_options({argument})) return reject(issue->message);
        else result.tuning.push_back(argument);
      }
      if (operand != request.operands.size() || !controls.contains("/MACHINE") || !controls.contains("/OUT") ||
          commandOutputs != outputs || controls.contains("/DEBUG") != controls.contains("/PDB") ||
          controls.contains("/DEBUG") != controls.contains("/PDBALTPATH") ||
          (controls.contains("/IMPLIB") && !controls.contains("/DLL")))
        return reject("native MSVC link command does not match its declared operands, machine or complete output set");
      if (request.optionalImportLibrary && (!absolute_file(*request.optionalImportLibrary) ||
          *request.optionalImportLibrary != result.importLibrary || request.optionalImportLibrary->native().size() > 4096))
        return reject("optional MSVC output must identify the declared DLL import library");
      return result;
    }
  }
  std::string native_link_input_task_issue(const BuildTask &task)
  {
    try { return inspect(task).issue; }
    catch (const fs::filesystem_error &) { return "native linker input paths require representable UTF-8"; }
  }
  std::optional<std::vector<std::string>> native_link_input_task_options(const BuildTask &task, std::string &issue)
  {
    try
    {
      auto command = inspect(task); issue = std::move(command.issue);
      if (!issue.empty()) return std::nullopt;
      return std::move(command.tuning);
    }
    catch (const fs::filesystem_error &)
    { issue = "native linker input paths require representable UTF-8"; return std::nullopt; }
  }
  std::string native_link_input_task_identity(const BuildTask &task)
  {
    const auto configuration = build_task_configuration_hash(task);
    if (!task.nativeLinkInputs || configuration.empty()) return {};
    try { return hash_build_command({"native-link-input-task-v1", task.id, configuration, hash_build_command(task.command),
        text(task.workingDirectory), std::to_string(task.timeout.count())}); }
    catch (const fs::filesystem_error &) { return {}; }
  }
  std::optional<std::filesystem::path> native_link_input_task_output(const BuildTask &task, NativeLinkOutputRole role)
  {
    try
    {
      const auto command = inspect(task);
      if (!command.issue.empty()) return std::nullopt;
      const auto *file = role == NativeLinkOutputRole::image ? &command.output :
          role == NativeLinkOutputRole::debug_database ? &command.debugDatabase :
          role == NativeLinkOutputRole::import_library ? &command.importLibrary :
          role == NativeLinkOutputRole::map ? &command.map : nullptr;
      return file && !file->empty() ? std::optional{*file} : std::nullopt;
    }
    catch (const fs::filesystem_error &) { return std::nullopt; }
  }
  NativeLinkInputOperation::NativeLinkInputOperation(const BuildTask &task, const process::ObservationOptions &observation) : prepared_(task)
  {
    const auto arguments = inspect(task);
    if (!arguments.issue.empty()) { issue_ = arguments.issue; return; }
    for (const auto &output : task.outputs)
    {
      std::error_code error; const auto status = fs::symlink_status(path(output), error);
      if (error == std::errc::no_such_file_or_directory || (!error && status.type() == fs::file_type::not_found)) continue;
      issue_ = error ? "cannot inspect native linker output staging" : "native linker output staging must initially be absent";
      return;
    }
    native::NativeToolchainEnvironment overrides{task.environment}, effective;
    if (const auto issue = overrides.issue(); !issue.empty()) { issue_ = issue; return; }
    for (const auto name : consumedVariables)
    {
      const auto value = overrides.value(name);
      effective.variables.emplace_back(name, value ? *value : task.inheritEnvironment ?
          native::native_environment_value(nullptr, name).value_or("") : "");
    }
    // Freeze just the consumed lookup/tuning variables. Preserve every other
    // explicit override and the task's normal environment inheritance policy.
    std::erase_if(prepared_.environment, [](const auto &entry) {
      const native::NativeToolchainEnvironment one{{entry}};
      return std::any_of(consumedVariables.begin(), consumedVariables.end(), [&](const auto name) { return one.value(name).has_value(); });
    });
    prepared_.environment.insert(prepared_.environment.end(), effective.variables.begin(), effective.variables.end());
    const auto inputs = native::detail::observe_msvc_native_link_inputs(task.nativeLinkInputs->operands, task.workingDirectory,
        task.nativeLinkInputs->platform, arguments.tuning, fingerprints_, &effective, &observation, path(task.command.front()).parent_path());
    if (!inputs.valid()) { issue_ = inputs.issue; return; }
    auto snapshot = std::make_shared<native::NativeBuildInputSnapshot>();
    snapshot->configurationInputs = inputs.files;
    for (const auto &[file, hash] : inputs.operandContents)
    {
      native::NativeConfigurationInput input{file, hash}; input.maximumBytes = 256 * 1024 * 1024;
      snapshot->configurationInputs.push_back(std::move(input));
    }
    snapshot->toolFileObservations = std::make_shared<const std::map<fs::path, std::string>>(inputs.observations);
    evidence_ = std::make_shared<native::NativeLinkInputEvidence>();
    evidence_->inputs = std::move(snapshot); evidence_->identity = inputs.identity;
    evidence_->taskIdentity = native_link_input_task_identity(task);
    evidence_->potentiallyMissingLibraries = inputs.potentiallyMissingLibraries; evidence_->hasPotentialExports = inputs.hasPotentialExports;
    (void)validate(observation);
  }
  bool NativeLinkInputOperation::validate(const process::ObservationOptions &observation)
  {
    if (!issue_.empty() || !evidence_ || !evidence_->inputs) return false;
    if (!native::native_input_snapshot_matches(*evidence_->inputs, issue_, &observation))
    { evidence_.reset(); return false; }
    return true;
  }
  bool NativeLinkInputOperation::complete(const process::ObservationOptions &observation)
  {
    if (!validate(observation)) return false;
    std::uintmax_t consumed = 0;
    constexpr std::uintmax_t fileLimit = 1024ull * 1024 * 1024, totalLimit = 2 * fileLimit;
    for (const auto &output : prepared_.outputs)
    {
      if ((observation.stopRequested && observation.stopRequested->load()) ||
          (observation.pollStop && observation.pollStop(observation.stopContext)))
      { issue_ = "native linker output observation interrupted"; evidence_.reset(); return false; }
      const auto file = path(output); std::error_code error;
      const auto status = fs::symlink_status(file, error);
      if (prepared_.nativeLinkInputs->optionalImportLibrary == file && status.type() == fs::file_type::not_found &&
          (!error || error == std::errc::no_such_file_or_directory))
      { evidence_->absentOutputs.insert(file); continue; }
      if (!fs::is_regular_file(status) || error)
      { issue_ = "native linker did not produce a complete regular output set"; evidence_.reset(); return false; }
      const auto size = fs::file_size(file, error);
      if (error || size > fileLimit || size > totalLimit - consumed)
      { issue_ = "native linker outputs exceed their 1 GiB file or 2 GiB total observation budget"; evidence_.reset(); return false; }
      const auto hash = fingerprints_.sha256_file_identity_bounded(file, std::min(fileLimit, totalLimit - consumed));
      if (!hash) { issue_ = "cannot verify completed native linker output bytes"; evidence_.reset(); return false; }
      consumed += size; evidence_->outputContents.emplace(file, *hash);
    }
    return true;
  }
}
