#include "NativeLinkInputPublication.hpp"
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "NativeLinkInputOperation.hpp"
#include "WindowsEnvironment.hpp"
#include <vix/engine/NativeLinkInputs.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <set>

namespace vix::engine::native::detail
{
  NativeLinkPublicationInputs native_link_publication_inputs(const NativeBuildPlan &plan,
      const ExecutionResult &result, const process::ObservationOptions *observation)
  {
    namespace fs = std::filesystem;
    NativeLinkPublicationInputs inputs;
    if (std::none_of(plan.tasks.begin(), plan.tasks.end(), [](const auto &task) { return static_cast<bool>(task.nativeLinkInputs); })) return inputs;
    const auto reject = [&](std::string issue) { inputs.issue = std::move(issue); return inputs; };
    std::map<std::string, const BuildTask *> tasks;
    std::map<std::string, const BuildTaskResult *> completed;
    for (const auto &task : plan.tasks)
      if (!tasks.emplace(task.id, &task).second) return reject("duplicate native publication task identity");
    for (const auto &task : result.taskResults)
      if (!completed.emplace(task.taskId, &task).second) return reject("duplicate native linker execution result");
    struct PathLess
    {
      bool operator()(const fs::path &left, const fs::path &right) const
      {
#ifdef _WIN32
        return vix::engine::detail::WindowsEnvironmentNameLess{}(left.native(), right.native());
#else
        return left < right;
#endif
      }
    };
    std::set<fs::path, PathLess> moving, owned, destinations;
    const auto reserve = [&](const fs::path &file) { return destinations.insert(file).second; };
    const auto locate = [](const fs::path &path, bool replacement = false) -> std::optional<fs::path> {
      if (!path.is_absolute() || !path.has_filename() || path.filename() == "." || path.filename() == ".." || path.native().size() > 32766 ||
          path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return std::nullopt;
      // Publication replaces the final component, including an old symlink;
      // it must not claim ownership of that symlink's external target.
      std::error_code error; auto resolved = fs::weakly_canonical(replacement ? path.parent_path() : path, error);
      if (replacement && !error) resolved /= path.filename();
      if (error) return std::nullopt;
      return resolved.make_preferred();
    };
    for (const auto &publication : plan.publications)
    {
      const auto temporary = locate(publication.temporaryPath), final = locate(publication.finalPath, true);
      if (!temporary || !final) return reject("cannot resolve native publication input ownership");
      if (!reserve(*final)) return reject("native publication outputs have colliding destinations");
      moving.insert(*temporary); owned.insert(*final);
      for (const auto &output : publication.additionalOutputs)
      {
        const auto staged = locate(output.temporaryPath), target = locate(output.finalPath, true);
        if (!staged || !target) return reject("cannot resolve associated publication input ownership");
        if (!reserve(*target)) return reject("native associated publication outputs have colliding destinations");
        moving.insert(*staged); owned.insert(*target);
      }
    }
    for (const auto &artifact : plan.artifacts)
      if (!artifact.imported)
      {
        const auto location = locate(artifact.path, true);
        if (!location) return reject("cannot resolve native artifact ownership for linker inputs");
        owned.insert(*location);
      }
    std::map<fs::path, NativeConfigurationInput> files;
    std::map<fs::path, std::string> observations;
    for (const auto &publication : plan.publications)
    {
      const auto planned = tasks.find(publication.taskId);
      if (planned == tasks.end() || !planned->second->nativeLinkInputs) continue;
      const auto &task = *planned->second;
      const auto found = completed.find(task.id);
      if (!result.success() || found == completed.end()) return reject("native link publication has no successful owned execution result");
      const auto &execution = *found->second;
      const auto &evidence = execution.nativeLinkInputs;
      const auto output = vix::engine::detail::native_link_input_task_output(task);
      if (!output || *output != publication.temporaryPath || !publication.machineOutput ||
          publication.machinePlatform.operatingSystem != task.nativeLinkInputs->platform.operatingSystem ||
          publication.machinePlatform.architecture != task.nativeLinkInputs->platform.architecture ||
          publication.compileObject || publication.archiveOutput || !execution.started || !execution.processId ||
          execution.state != BuildTaskState::Done || execution.exitCode != 0 || execution.interrupted || execution.timedOut ||
          !execution.evidenceComplete || !execution.captureComplete || !execution.errorMessage.empty() || !evidence ||
          !evidence->inputs || evidence->identity.empty() || evidence->taskIdentity.empty() ||
          !vix::engine::detail::native_link_input_task_issue(task).empty() ||
          evidence->taskIdentity != vix::engine::detail::native_link_input_task_identity(task))
        return reject("native link publication requires matching, complete Engine-owned input evidence");
      if (!publication.implicitLinkInputsAtPlan.empty() && publication.implicitLinkInputsAtPlan != evidence->identity)
        return reject("native implicit linker inputs changed after planning");
      if (evidence->outputContents.size() + evidence->absentOutputs.size() != task.outputs.size()) return reject("native linker output evidence is incomplete");
      InputFingerprintSession outputFiles;
      for (const auto &outputName : task.outputs)
      {
        const fs::path file{std::u8string{outputName.begin(), outputName.end()}};
        const auto expected = evidence->outputContents.find(file);
        std::error_code error;
        if (evidence->absentOutputs.contains(file))
        {
          const auto status = fs::symlink_status(file, error);
          if (expected != evidence->outputContents.end() || task.nativeLinkInputs->optionalImportLibrary != file ||
              status.type() != fs::file_type::not_found || (error && error != std::errc::no_such_file_or_directory))
            return reject("optional native linker output changed after owned process completion");
          continue;
        }
        if (expected == evidence->outputContents.end() || !fs::is_regular_file(fs::symlink_status(file, error)) || error ||
            outputFiles.sha256_file_identity_bounded(file, 1024ull * 1024 * 1024) != expected->second)
          return reject("native linker output changed after owned process completion");
      }
      if (!inputs.expectedOutputs.emplace(publication.finalPath, evidence->outputContents.at(publication.temporaryPath)).second)
        return reject("duplicate native linker primary publication output");
      std::set<fs::path> publishedStages{publication.temporaryPath}, declaredStages;
      for (const auto &name : task.outputs) declaredStages.emplace(std::u8string{name.begin(), name.end()});
      for (const auto &outputFile : publication.additionalOutputs)
        if (!outputFile.symbolicTarget)
        {
          if (!publishedStages.insert(outputFile.temporaryPath).second)
            return reject("duplicate native associated output stage");
          if (outputFile.kind == NativeAssociatedArtifactKind::debug_database &&
              vix::engine::detail::native_link_input_task_output(task, vix::engine::detail::NativeLinkOutputRole::debug_database) != outputFile.temporaryPath)
            return reject("native debug database has no matching owned PDB output role");
          if (outputFile.kind == NativeAssociatedArtifactKind::optional_import_library &&
              task.nativeLinkInputs->optionalImportLibrary != outputFile.temporaryPath)
            return reject("native optional import library has no matching owned output role");
          if (evidence->absentOutputs.contains(outputFile.temporaryPath))
          {
            if (outputFile.kind != NativeAssociatedArtifactKind::optional_import_library ||
                !inputs.absentOutputs.insert(outputFile.finalPath).second)
              return reject("native associated output absence has no matching process-completion evidence");
          }
          else
          {
            const auto expected = evidence->outputContents.find(outputFile.temporaryPath);
            if (expected == evidence->outputContents.end() || !inputs.expectedOutputs.emplace(outputFile.finalPath, expected->second).second)
              return reject("native associated output has no matching process-completion evidence");
          }
        }
      if (publishedStages != declaredStages) return reject("native link publication does not own the complete declared output set");
      std::string issue;
      if (!native_input_snapshot_matches(*evidence->inputs, issue, observation)) return reject(std::move(issue));
      std::set<fs::path, PathLess> explicitInputs;
      for (const auto &operand : task.nativeLinkInputs->operands)
      {
        const auto location = locate(operand);
        if (!location) return reject("cannot resolve explicit native linker input");
        explicitInputs.insert(*location);
      }
      for (const auto &file : evidence->inputs->configurationInputs)
      {
        const auto location = locate(file.path);
        if (!location) return reject("cannot resolve discovered native linker input");
        const auto logical = locate(file.path, true);
        if (!logical) return reject("cannot resolve a logical native linker input locator");
        if (!explicitInputs.contains(*location) && (owned.contains(*location) || owned.contains(*logical) || moving.contains(*location)))
          return reject("implicit linker input refers to an Engine-owned artifact; declare a target dependency instead");
        if (moving.contains(*location)) continue;
        const auto [existing, inserted] = files.emplace(file.path, file);
        if (!inserted)
        {
          if (existing->second.sha256 != file.sha256 || existing->second.resolvedPathAtLoad != file.resolvedPathAtLoad ||
              existing->second.expectAbsent != file.expectAbsent || existing->second.sourceRootAtLoad != file.sourceRootAtLoad ||
              existing->second.symbolicTargetAtLoad != file.symbolicTargetAtLoad)
            return reject("native linker input observations disagree between tasks");
          if (file.maximumBytes && (!existing->second.maximumBytes || *file.maximumBytes < *existing->second.maximumBytes))
            existing->second.maximumBytes = file.maximumBytes;
        }
      }
      if (evidence->inputs->toolFileObservations)
        for (const auto &[path, expected] : *evidence->inputs->toolFileObservations)
        {
          const auto location = locate(path);
          if (!location) return reject("cannot resolve native linker lookup observation");
          if (moving.contains(*location)) continue;
          const auto [existing, inserted] = observations.emplace(path, expected);
          if (!inserted && existing->second != expected)
          {
            const bool oldFollow = !vix::engine::detail::is_native_file_binding_identity(existing->second);
            const bool newFollow = !vix::engine::detail::is_native_file_binding_identity(expected);
            if (oldFollow == newFollow) return reject("native linker lookup observations disagree between tasks");
            if (newFollow) existing->second = expected;
          }
        }
      if (!inputs.identities.emplace(task.id, evidence->identity).second) return reject("duplicate native linker publication");
    }
    for (auto &[path, file] : files) { (void)path; inputs.retained.configurationInputs.push_back(std::move(file)); }
    if (!observations.empty()) inputs.retained.toolFileObservations = std::make_shared<const std::map<fs::path, std::string>>(std::move(observations));
    return inputs;
  }
}
