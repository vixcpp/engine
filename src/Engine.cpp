#include "ProcessSignals.hpp"
#include "GeneratedFilesOperation.hpp"
#include "NativeLinkInputOperation.hpp"
#include "MsvcArgumentFile.hpp"
#ifdef _WIN32
#include "WindowsEnvironment.hpp"
#endif
#include <map>
#include <vix/engine/BuildScheduler.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/diagnostics/BuildAnalysis.hpp>
#include <iterator>
#include <algorithm>

#include <cstddef>
#include <exception>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace vix::engine
{
  namespace
  {
    void analyze_task_evidence(ExecutionResult &result, const Options &options)
    {
      vix::diagnostics::DiagnosticBatch batch;
      std::unordered_map<std::string_view, const BuildTask *> kinds;
      bool indexed = false;
      for (const auto &completed : result.taskResults)
      {
        if (completed.timedOut)
        {
          Diagnostic timeout;
          timeout.identity = "engine.process_timeout";
          timeout.domainCode = "process_timeout";
          timeout.origin = options.taskExecutor ? "task executor" : "engine";
          timeout.basis = options.taskExecutor ? vix::diagnostics::ClaimBasis::backend_reported :
              vix::diagnostics::ClaimBasis::observed;
          timeout.title = options.taskExecutor ? "Task executor reported a process time limit" :
              "Process exceeded its configured time limit";
          timeout.notes.push_back("task: " + completed.taskId);
          timeout.evidence.push_back({completed.taskId + (options.taskExecutor ? ":executor" : ":process"), 0, 0, true});
          if (!batch.add(std::move(timeout))) break;
          batch.complete = false;
          if (completed.output.empty()) continue;
        }
        if (completed.output.empty() && completed.state != BuildTaskState::Failed) continue;
        if (batch.findings.size() >= vix::diagnostics::DiagnosticLimits{}.findings)
        { batch.complete = false; break; }
        if (!indexed)
        {
          kinds.reserve(options.tasks.size());
          for (const auto &task : options.tasks) kinds.emplace(task.id, &task);
          indexed = true;
        }
        const auto task = kinds.find(completed.taskId);
        if (task != kinds.end() && task->second->generation && completed.state == BuildTaskState::Failed &&
            !completed.timedOut && !completed.interrupted)
        {
          Diagnostic finding;
          finding.identity = "engine.generated_files";
          finding.category = vix::diagnostics::Category::build;
          finding.origin = "engine"; finding.basis = vix::diagnostics::ClaimBasis::observed;
          finding.title = completed.errorMessage.empty() ? "Generated-file task failed" : completed.errorMessage;
          finding.notes.push_back("task: " + completed.taskId);
          if (completed.started) finding.notes.push_back("exit code: " + std::to_string(completed.exitCode));
          finding.evidence.push_back({completed.taskId + ":process", 0, 0, completed.evidenceComplete});
          if (!batch.add(std::move(finding))) break;
          continue;
        }
        if (task == kinds.end() || (task->second->kind != BuildTaskKind::Compile &&
            task->second->kind != BuildTaskKind::Link && task->second->kind != BuildTaskKind::Archive)) continue;
        auto findings = vix::diagnostics::analyze_build_output(completed.output,
            completed.state == BuildTaskState::Failed && completed.exitCode != 0 && !completed.timedOut);
        batch.complete = batch.complete && findings.complete && completed.evidenceComplete && completed.captureComplete;
        for (auto &finding : findings.findings)
        {
          for (auto &reference : finding.evidence)
          {
            reference.source = completed.taskId + ":output";
            reference.complete = reference.complete && completed.evidenceComplete && completed.captureComplete;
          }
          if (!batch.add(std::move(finding))) break;
        }
      }
      result.diagnosticsComplete = result.diagnosticsComplete && batch.complete;
      result.diagnostics.insert(result.diagnostics.end(),
          std::make_move_iterator(batch.findings.begin()), std::make_move_iterator(batch.findings.end()));
    }

    struct StopContext
    {
      const std::atomic<bool> *external;
      const process::detail::SignalScope *signals;
    };

    bool poll_stop(void *context) noexcept
    {
      const auto &stop = *static_cast<const StopContext *>(context);
      return (stop.external && stop.external->load()) || stop.signals->signal() != 0;
    }

    struct GeneratedStopContext
    {
      StopContext *outer;
      detail::GeneratedFilesOperation *operation;
      static bool stopped(void *context) noexcept
      {
        const auto &value = *static_cast<GeneratedStopContext *>(context);
        return poll_stop(value.outer) || value.operation->capture_failed();
      }
      static bool output(void *context, process::OutputStream stream, std::string_view bytes) noexcept
      { return static_cast<detail::GeneratedFilesOperation *>(context)->capture_stdout(stream, bytes); }
    };

    ExecutionResult invalid_plan(const std::string &message)
    {
      ExecutionResult result;
      result.status = ExecutionStatus::Unsupported;
      result.exitCode = 2;
      Diagnostic finding;
      finding.severity = DiagnosticSeverity::error;
      finding.identity = "engine.invalid_plan";
      finding.code = "engine.invalid_plan";
      finding.domainCode = "engine.invalid_plan";
      finding.category = vix::diagnostics::Category::build;
      finding.origin = "engine";
      finding.title = message;
      result.diagnostics.push_back(std::move(finding));
      return result;
    }
  } // namespace

  ExecutionResult Engine::execute(const Options &options) const
  { return execute_impl(options, nullptr); }

  ExecutionResult Engine::execute_impl(const Options &options,
      const process::detail::SignalScope *inheritedSignals) const
  {
    if (options.tasks.empty())
      return invalid_plan("a resolved task plan is required");

    struct IndexedTask
    {
      const BuildTask *task;
      unsigned char mark{0};
    };
    std::unordered_map<std::string, IndexedTask> byId;
    for (const auto &task : options.tasks)
    {
      if (!task.valid() || task.command.empty() || task.command.front().empty())
        return invalid_plan("each task requires an id and executable argv");
      if (task.expectedExitCode < 0 || task.expectedExitCode > 255)
        return invalid_plan("expected task exit code must be between 0 and 255");
      if (task.expectNonzeroExit && task.expectedExitCode != 0)
        return invalid_plan("ordinary nonzero exit expectation cannot be combined with an exact exit code");
      if (task.alternateExitCode && (*task.alternateExitCode < 0 || *task.alternateExitCode > 255 ||
          *task.alternateExitCode == task.expectedExitCode || task.expectNonzeroExit ||
          task.kind != BuildTaskKind::Unknown || !task.outputs.empty() || task.generation || task.nativeLinkInputs))
        return invalid_plan("alternate exit status requires a distinct code in [0, 255] and an output-free generic process");
      if (task.timeout.count() < 0)
        return invalid_plan("task time limit cannot be negative");
      if (task.timeout.count() > 0 && options.taskExecutor)
        return invalid_plan("task time limits require Engine-owned process execution");
      if (task.generation)
      {
        if (options.taskExecutor) return invalid_plan("generated-file publication requires Engine-owned process execution");
        if (const auto issue = detail::generated_files_task_issue(task); !issue.empty()) return invalid_plan(issue);
      }
      if (task.nativeLinkInputs)
      {
        if (options.taskExecutor) return invalid_plan("native linker input evidence requires Engine-owned process execution");
        if (const auto issue = detail::native_link_input_task_issue(task); !issue.empty()) return invalid_plan(issue);
      }
      if (task.msvcArgumentFile && (options.taskExecutor || task.generation ||
          (task.kind != BuildTaskKind::Compile && task.kind != BuildTaskKind::Link && task.kind != BuildTaskKind::Archive)))
        return invalid_plan("MSVC argument-file transport requires an Engine-owned compilation, linkage or archive task");
      if (!byId.emplace(task.id, IndexedTask{&task}).second)
        return invalid_plan("duplicate task id: " + task.id);
    }

    if (std::any_of(options.tasks.begin(), options.tasks.end(), [](const auto &task) { return static_cast<bool>(task.nativeLinkInputs); }))
    {
#ifdef _WIN32
      // Conservatively reject aliases even in a case-sensitive Windows folder.
      std::map<std::wstring, bool, detail::WindowsEnvironmentNameLess> producers;
#else
      std::map<std::filesystem::path, bool> producers;
#endif
      for (const auto &task : options.tasks)
        for (const auto &output : task.outputs)
        {
          if (output.size() > 32766) return invalid_plan("native link task graph has an excessive output locator");
          try
          {
            const std::filesystem::path path{std::u8string{output.begin(), output.end()}};
            if (!path.is_absolute()) continue; // Other legacy task node IDs need not be paths.
            std::error_code error; auto resolved = std::filesystem::weakly_canonical(path, error);
            if (error) return invalid_plan("cannot resolve a native linker output producer");
#ifdef _WIN32
            const auto [existing, inserted] = producers.emplace(resolved.make_preferred().native(), static_cast<bool>(task.nativeLinkInputs));
#else
            const auto [existing, inserted] = producers.emplace(resolved, static_cast<bool>(task.nativeLinkInputs));
#endif
            if (!inserted && (existing->second || task.nativeLinkInputs))
              return invalid_plan("native linker output has multiple task producers");
          }
          catch (const std::filesystem::filesystem_error &) { return invalid_plan("native linker output locators require representable UTF-8"); }
        }
    }

    for (const auto &task : options.tasks)
      if (task.generation)
        for (const auto &[name, files] : task.generation->priorOutputs)
        {
          (void)files;
          if (byId.contains(name)) return invalid_plan("prior generated producer aliases a live task: " + name);
        }

    for (const auto &task : options.tasks)
      if (task.generation)
        for (const auto &input : task.generation->inputs)
          if (!input.producer.empty())
          {
            const auto producer = byId.find(input.producer);
            const auto prior = task.generation->priorOutputs.find(input.producer);
            if (prior != task.generation->priorOutputs.end())
            {
              if (producer != byId.end() || !prior->second || prior->second->files.size() > 256 ||
                  std::none_of(prior->second->files.begin(), prior->second->files.end(), [&](const auto &file) { return file.name == input.output; }))
                return invalid_plan("prior generated input is ambiguous or does not name an observed output: " + input.producer);
              continue;
            }
            if (producer == byId.end() || !producer->second.task->generation ||
                std::find(producer->second.task->generation->outputs.begin(), producer->second.task->generation->outputs.end(), input.output) ==
                    producer->second.task->generation->outputs.end())
              return invalid_plan("generated input does not name a declared producer output: " + input.producer + "/" + input.output);
          }

    {
      // The index is complete before traversal, so node addresses stay stable.
      // An explicit work stack bounds call-stack use even for deep cycles.
      // Colors share the existing index instead of copying every id again.
      struct Frame { IndexedTask *node; std::size_t next; };
      std::vector<Frame> pending;
      for (auto &[id, task] : byId)
      {
        if (task.mark == 2) continue;
        task.mark = 1;
        pending.push_back({&task, 0});
        while (!pending.empty())
        {
          auto &frame = pending.back();
          const auto &dependencies = frame.node->task->deps;
          if (frame.next == dependencies.size())
          {
            frame.node->mark = 2;
            pending.pop_back();
            continue;
          }
          const auto found = byId.find(dependencies[frame.next++]);
          if (found == byId.end() || found->second.mark == 1)
            return invalid_plan("task dependency is missing or cyclic: " + id);
          if (found->second.mark == 0)
          {
            found->second.mark = 1;
            pending.push_back({&found->second, 0});
          }
        }
      }
    }

    ExecutionResult result;
    std::optional<process::detail::SignalScope> ownedSignals;
    if (!inheritedSignals) ownedSignals.emplace(options.forwardInterrupts);
    const auto &signals = inheritedSignals ? *inheritedSignals : *ownedSignals;
    if (!signals.valid())
      return invalid_plan("process interruption ownership is unavailable");
    StopContext stop{options.stopRequested, &signals};
    if (poll_stop(&stop))
    {
      result.status = ExecutionStatus::Cancelled;
      result.exitCode = 130;
      return result;
    }

    BuildSchedulerOptions schedulerOptions;
    schedulerOptions.jobs = options.jobs;
    schedulerOptions.stopOnFirstFailure = options.stopOnFirstFailure;
    BuildScheduler scheduler(schedulerOptions);
    scheduler.add_tasks(options.tasks);
    std::mutex eventMutex;
    std::vector<Event> events;
    const auto emit = [&](Event event)
    {
      {
        std::lock_guard<std::mutex> lock(eventMutex);
        events.push_back(event);
      }
      if (options.onEvent)
      {
        try
        {
          options.onEvent(event);
        }
        catch (...)
        {
          // A presentation callback cannot invalidate completed build work.
        }
      }
    };

    std::unique_ptr<detail::GeneratedToolObservations> generationTools;
    if (std::any_of(options.tasks.begin(), options.tasks.end(), [](const auto &task) { return static_cast<bool>(task.generation); }))
      generationTools = std::make_unique<detail::GeneratedToolObservations>();
    std::mutex generationMutex;
    std::map<std::string, std::shared_ptr<const GeneratedFileSet>> generatedFiles;
    const auto summary = scheduler.run(
        [&](BuildTask &task)
        {
          // The executor receives a mutable working copy. Its changes cannot
          // replace the identity or completion policy requested by the caller.
          const auto &requested = *byId.at(task.id).task;
          emit({EventKind::TaskStarted, {}, requested.id});
          BuildTaskResult out;
          out.taskId = requested.id;
          if (poll_stop(&stop))
          {
            out.state = BuildTaskState::Failed;
            out.exitCode = 130;
            out.interrupted = true;
            emit({EventKind::TaskFinished, {}, requested.id});
            return out;
          }
          if (options.taskExecutor)
          {
            try
            {
              out = options.taskExecutor(task);
            }
            catch (const std::exception &error)
            {
              out.state = BuildTaskState::Failed;
              out.exitCode = 1;
              out.output = error.what();
            }
            catch (...)
            {
              out.state = BuildTaskState::Failed;
              out.exitCode = 1;
              out.output = "task executor failed";
            }
            if (out.taskId.empty())
              out.taskId = requested.id;
            else if (out.taskId != requested.id)
            {
              out.taskId = requested.id;
              out.state = BuildTaskState::Failed;
              out.exitCode = 1;
              out.output += "task executor returned a different task id";
            }
            if (out.state != BuildTaskState::Done &&
                out.state != BuildTaskState::Skipped &&
                out.state != BuildTaskState::Failed)
            {
              out.state = BuildTaskState::Failed;
              out.exitCode = 1;
              out.output += "task executor returned a nonterminal state";
            }
            if ((out.state == BuildTaskState::Done && !requested.accepts_exit_code(out.exitCode)) ||
                (out.state == BuildTaskState::Skipped &&
                 (out.exitCode != 0 || requested.expectedExitCode != 0 || requested.expectNonzeroExit)) ||
                ((out.state == BuildTaskState::Done || out.state == BuildTaskState::Skipped) &&
                 (out.terminatingSignal != 0 || out.timedOut || out.interrupted)))
              out.state = BuildTaskState::Failed;
            if (poll_stop(&stop))
            {
              out.state = BuildTaskState::Failed;
              out.exitCode = 130;
              out.interrupted = true;
            }
            emit({EventKind::TaskFinished, {}, requested.id});
            return out;
          }
          std::unique_ptr<detail::GeneratedFilesOperation> generation;
          std::unique_ptr<detail::NativeLinkInputOperation> linkInputs;
          process::ObservationOptions linkInputOptions;
          linkInputOptions.stopContext = &stop; linkInputOptions.pollStop = poll_stop;
          linkInputOptions.timeout = requested.timeout;
          const auto *processTask = &task;
          if (requested.nativeLinkInputs)
          {
            try { linkInputs = std::make_unique<detail::NativeLinkInputOperation>(requested, linkInputOptions); }
            catch (const std::exception &error) { out.errorMessage = std::string{"cannot observe native link inputs: "} + error.what(); }
            if (linkInputs && !linkInputs->issue().empty()) out.errorMessage = linkInputs->issue();
            if (!out.errorMessage.empty())
            {
              out.state = BuildTaskState::Failed; out.interrupted = poll_stop(&stop);
              out.exitCode = out.interrupted ? 130 : 1; out.output = out.errorMessage;
              emit({EventKind::TaskFinished, {}, requested.id}); return out;
            }
            processTask = &linkInputs->prepared_task();
          }
          if (requested.generation)
          {
            auto dependencies = requested.generation->priorOutputs;
            {
              std::lock_guard<std::mutex> lock(generationMutex);
              for (const auto &id : requested.deps)
                if (const auto found = generatedFiles.find(id); found != generatedFiles.end()) dependencies.emplace(*found);
            }
            try { generation = std::make_unique<detail::GeneratedFilesOperation>(requested, dependencies, options.useCache, *generationTools); }
            catch (const std::exception &error)
            { out.errorMessage = std::string{"cannot prepare generated files: "} + error.what(); }
            if (generation && !generation->issue().empty()) out.errorMessage = generation->issue();
            if (!out.errorMessage.empty())
            {
              out.state = BuildTaskState::Failed; out.exitCode = 1; out.output = out.errorMessage;
              emit({EventKind::TaskFinished, {}, requested.id}); return out;
            }
            if (generation->cached())
            {
              if (poll_stop(&stop)) { out.state = BuildTaskState::Failed; out.exitCode = 130; out.interrupted = true; }
              else
              {
                out.generatedFiles = generation->cached(); out.state = BuildTaskState::Skipped;
                std::lock_guard<std::mutex> lock(generationMutex); generatedFiles.emplace(out.taskId, out.generatedFiles);
              }
              emit({EventKind::TaskFinished, {}, requested.id}); return out;
            }
            processTask = &generation->prepared_task();
          }
          if (generation && poll_stop(&stop))
          {
            out.state = BuildTaskState::Failed; out.exitCode = 130; out.interrupted = true;
            emit({EventKind::TaskFinished, {}, requested.id}); return out;
          }
          process::Command command;
          command.argv = processTask->command;
          command.workingDirectory =
              processTask->workingDirectory.empty() ? options.projectDir : processTask->workingDirectory;
          command.environment = processTask->environment;
          command.inheritEnvironment = processTask->inheritEnvironment;
          std::unique_ptr<detail::MsvcArgumentFile> arguments;
          try { if (processTask->msvcArgumentFile) arguments = std::make_unique<detail::MsvcArgumentFile>(command, true); }
          catch (const std::exception &error) { out.errorMessage = std::string{"cannot prepare MSVC argument transport: "} + error.what(); }
          if (arguments && !arguments->issue().empty()) out.errorMessage = arguments->issue();
          if (!out.errorMessage.empty())
          {
            out.state = BuildTaskState::Failed; out.exitCode = 1; out.output = out.errorMessage;
            emit({EventKind::TaskFinished, {}, requested.id}); return out;
          }
          process::ObservationOptions observationOptions;
          observationOptions.stopContext = &stop;
          observationOptions.pollStop = poll_stop;
          observationOptions.ownProcessGroup = true;
          observationOptions.timeout = requested.timeout;
          if (generation || linkInputs || processTask->msvcArgumentFile)
          {
            observationOptions.standardInput = std::string_view{};
            observationOptions.retireDescendantsOnExit = true;
          }
          GeneratedStopContext generatedStop{&stop, generation.get()};
          const bool stdoutArtifact = generation && generation->captures_stdout();
          if (stdoutArtifact)
          {
            command.mergeStdErr = false;
            observationOptions.sink = {generation.get(), GeneratedStopContext::output};
            observationOptions.stopContext = &generatedStop;
            observationOptions.pollStop = GeneratedStopContext::stopped;
          }
          const auto observed = process::observe(command, observationOptions);
          out.stdoutEvidence = observed.stdoutEvidence;
          out.stderrEvidence = observed.stderrEvidence;
          std::string artifactStdout;
          if (stdoutArtifact)
          {
            artifactStdout = std::move(out.stdoutEvidence);
            out.stdoutEvidence.clear();
          }
          out.started = observed.started;
          out.processId = observed.processId;
          out.terminatingSignal = observed.terminatingSignal;
          out.evidenceComplete = observed.evidenceComplete;
          out.captureComplete = observed.captureComplete && !observed.sinkClosed;
          out.errorMessage = observed.errorMessage;
          out.output = out.stdoutEvidence + out.stderrEvidence;
          out.timedOut = observed.timedOut;
          const bool captureFailure = stdoutArtifact && generation->capture_failed();
          out.interrupted = (observed.interrupted && !observed.timedOut && !captureFailure) || poll_stop(&stop);
          out.exitCode = out.interrupted ? 130 : observed.exitCode;
          out.state = observed.started && requested.accepts_exit_code(observed.exitCode) &&
                              observed.terminatingSignal == 0 && observed.evidenceComplete &&
                              out.captureComplete && observed.errorMessage.empty() &&
                              !out.interrupted && !out.timedOut
                          ? BuildTaskState::Done
                          : BuildTaskState::Failed;
          if (!observed.errorMessage.empty())
            out.output += observed.errorMessage;
          if (!observed.evidenceComplete)
            out.output += observed.descendantPipeRetained
                ? "process descendants retained output pipes"
                : "process output evidence was incomplete";
          if (captureFailure)
          {
            out.errorMessage = std::string{generation->capture_issue()};
            out.output += out.errorMessage;
          }
          if (arguments && out.state == BuildTaskState::Done && !arguments->validate())
          { out.state = BuildTaskState::Failed; out.errorMessage = arguments->issue(); out.output += out.errorMessage; }
          if (linkInputs && out.state == BuildTaskState::Done)
          {
            bool verified = false;
            try { verified = linkInputs->complete(linkInputOptions); }
            catch (const std::exception &error) { out.errorMessage = error.what(); }
            if (!verified)
            {
              out.state = BuildTaskState::Failed;
              if (out.errorMessage.empty()) out.errorMessage = linkInputs->issue();
              out.output += out.errorMessage;
              if (poll_stop(&stop)) { out.interrupted = true; out.exitCode = 130; }
            }
            else out.nativeLinkInputs = linkInputs->evidence();
          }
          if (generation && out.state == BuildTaskState::Done)
          {
            if (poll_stop(&stop)) { out.state = BuildTaskState::Failed; out.exitCode = 130; out.interrupted = true; }
            else
            {
              try { out.generatedFiles = generation->publish(artifactStdout); }
              catch (const std::exception &error) { out.errorMessage = error.what(); }
              if (!out.generatedFiles)
              {
                // Keep the observed process exit status. The task fails at
                // publication; aggregate status converts a failed zero to one.
                out.state = BuildTaskState::Failed;
                if (out.errorMessage.empty()) out.errorMessage = generation->issue();
                out.output += out.errorMessage;
              }
              else
              { std::lock_guard<std::mutex> lock(generationMutex); generatedFiles.emplace(out.taskId, out.generatedFiles); }
            }
          }
          if (generation && poll_stop(&stop))
          { out.state = BuildTaskState::Failed; out.exitCode = 130; out.interrupted = true; out.generatedFiles.reset(); }
          emit({EventKind::TaskFinished, {}, requested.id});
          return out;
        });

    result.events = std::move(events);
    result.taskResults = summary.results;
    result.tasksRun = summary.done;
    result.tasksSkipped = summary.skipped;
    result.status = summary.success() ? ExecutionStatus::Succeeded : ExecutionStatus::Failed;
    result.exitCode = summary.success() ? 0 : 1;
    for (const auto &task : summary.results)
    {
      if (task.interrupted)
      {
        result.status = ExecutionStatus::Cancelled;
        result.exitCode = 130;
        break;
      }
      if (task.state == BuildTaskState::Failed && result.exitCode == 1)
        result.exitCode = task.exitCode == 0 ? 1 : task.exitCode;
    }
    analyze_task_evidence(result, options);
    return result;
  }
} // namespace vix::engine
