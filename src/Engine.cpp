#include "ProcessSignals.hpp"
#include <vix/engine/BuildScheduler.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/diagnostics/BuildAnalysis.hpp>
#include <iterator>

#include <functional>
#include <exception>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace vix::engine
{
  namespace
  {
    void analyze_task_evidence(ExecutionResult &result, const Options &options)
    {
      vix::diagnostics::DiagnosticBatch batch;
      std::unordered_map<std::string_view, BuildTaskKind> kinds;
      bool indexed = false;
      for (const auto &completed : result.taskResults)
      {
        if (completed.output.empty() && completed.state != BuildTaskState::Failed) continue;
        if (batch.findings.size() >= vix::diagnostics::DiagnosticLimits{}.findings)
        { batch.complete = false; break; }
        if (!indexed)
        {
          kinds.reserve(options.tasks.size());
          for (const auto &task : options.tasks) kinds.emplace(task.id, task.kind);
          indexed = true;
        }
        const auto task = kinds.find(completed.taskId);
        if (task == kinds.end() || (task->second != BuildTaskKind::Compile &&
            task->second != BuildTaskKind::Link && task->second != BuildTaskKind::Archive)) continue;
        auto findings = vix::diagnostics::analyze_build_output(completed.output,
            completed.state == BuildTaskState::Failed);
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

    std::unordered_map<std::string, const BuildTask *> byId;
    for (const auto &task : options.tasks)
    {
      if (!task.valid() || task.command.empty() || task.command.front().empty())
        return invalid_plan("each task requires an id and executable argv");
      if (!byId.emplace(task.id, &task).second)
        return invalid_plan("duplicate task id: " + task.id);
    }

    std::unordered_map<std::string, unsigned char> marks;
    std::function<bool(const std::string &)> visit = [&](const std::string &id)
    {
      auto &mark = marks[id];
      if (mark == 1)
        return false;
      if (mark == 2)
        return true;
      mark = 1;
      for (const auto &dep : byId.at(id)->deps)
      {
        if (!byId.count(dep) || !visit(dep))
          return false;
      }
      mark = 2;
      return true;
    };
    for (const auto &[id, task] : byId)
    {
      (void)task;
      if (!visit(id))
        return invalid_plan("task dependency is missing or cyclic: " + id);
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

    const auto summary = scheduler.run(
        [&](BuildTask &task)
        {
          emit({EventKind::TaskStarted, {}, task.id});
          BuildTaskResult out;
          out.taskId = task.id;
          if (poll_stop(&stop))
          {
            out.state = BuildTaskState::Failed;
            out.exitCode = 130;
            out.interrupted = true;
            emit({EventKind::TaskFinished, {}, task.id});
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
              out.taskId = task.id;
            else if (out.taskId != task.id)
            {
              out.taskId = task.id;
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
            if (out.exitCode != 0 && out.state != BuildTaskState::Failed)
              out.state = BuildTaskState::Failed;
            if (out.state == BuildTaskState::Failed && out.exitCode == 0)
              out.exitCode = 1;
            if (poll_stop(&stop))
            {
              out.state = BuildTaskState::Failed;
              out.exitCode = 130;
              out.interrupted = true;
            }
            emit({EventKind::TaskFinished, {}, task.id});
            return out;
          }
          process::Command command;
          command.argv = task.command;
          command.workingDirectory =
              task.workingDirectory.empty() ? options.projectDir : task.workingDirectory;
          command.environment = task.environment;
          command.inheritEnvironment = task.inheritEnvironment;
          process::ObservationOptions observationOptions;
          observationOptions.stopContext = &stop;
          observationOptions.pollStop = poll_stop;
          observationOptions.ownProcessGroup = true;
          const auto observed = process::observe(command, observationOptions);
          out.stdoutEvidence = observed.stdoutEvidence;
          out.stderrEvidence = observed.stderrEvidence;
          out.started = observed.started;
          out.processId = observed.processId;
          out.terminatingSignal = observed.terminatingSignal;
          out.evidenceComplete = observed.evidenceComplete;
          out.captureComplete = observed.captureComplete && !observed.sinkClosed;
          out.errorMessage = observed.errorMessage;
          out.output = out.stdoutEvidence + out.stderrEvidence;
          out.interrupted = observed.interrupted || poll_stop(&stop);
          out.exitCode = out.interrupted ? 130 : observed.exitCode;
          out.state = observed.started && observed.exitCode == 0 && observed.evidenceComplete &&
                              out.captureComplete && observed.errorMessage.empty() &&
                              !out.interrupted
                          ? BuildTaskState::Done
                          : BuildTaskState::Failed;
          if (!observed.errorMessage.empty())
            out.output += observed.errorMessage;
          if (!observed.evidenceComplete)
            out.output += observed.descendantPipeRetained
                ? "process descendants retained output pipes"
                : "process output evidence was incomplete";
          emit({EventKind::TaskFinished, {}, task.id});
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
