#include "NativeLinkInputPublication.hpp"
#include "NativeLinkInputOperation.hpp"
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
    std::set<fs::path> moving, owned;
    const auto locate = [](const fs::path &path, bool replacement = false) -> std::optional<fs::path> {
      // Publication replaces the final component, including an old symlink;
      // it must not claim ownership of that symlink's external target.
      std::error_code error; auto resolved = fs::weakly_canonical(replacement ? path.parent_path() : path, error);
      if (replacement && !error) resolved /= path.filename();
      return error ? std::nullopt : std::optional{std::move(resolved)};
    };
    for (const auto &publication : plan.publications)
    {
      const auto temporary = locate(publication.temporaryPath), final = locate(publication.finalPath, true);
      if (!temporary || !final) return reject("cannot resolve native publication input ownership");
      moving.insert(*temporary); owned.insert(*final);
      for (const auto &output : publication.additionalOutputs)
      {
        const auto staged = locate(output.temporaryPath), target = locate(output.finalPath, true);
        if (!staged || !target) return reject("cannot resolve associated publication input ownership");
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
      if (evidence->outputContents.size() != task.outputs.size()) return reject("native linker output evidence is incomplete");
      InputFingerprintSession outputFiles;
      for (const auto &outputName : task.outputs)
      {
        const fs::path file{std::u8string{outputName.begin(), outputName.end()}};
        const auto expected = evidence->outputContents.find(file);
        std::error_code error;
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
          const auto expected = evidence->outputContents.find(outputFile.temporaryPath);
          if (expected == evidence->outputContents.end() || !publishedStages.insert(outputFile.temporaryPath).second ||
              !inputs.expectedOutputs.emplace(outputFile.finalPath, expected->second).second)
            return reject("native associated output has no matching process-completion evidence");
        }
      if (publishedStages != declaredStages) return reject("native link publication does not own the complete declared output set");
      std::string issue;
      if (!native_input_snapshot_matches(*evidence->inputs, issue, observation)) return reject(std::move(issue));
      std::set<fs::path> explicitInputs;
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
            const bool oldFollow = !existing->second.starts_with("native-file-binding-v1:");
            const bool newFollow = !expected.starts_with("native-file-binding-v1:");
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
