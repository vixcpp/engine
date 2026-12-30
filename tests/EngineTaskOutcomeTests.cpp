#include <vix/engine/Engine.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#ifndef _WIN32
#include <csignal>
#else
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif
using namespace vix::engine;
using namespace std::chrono_literals;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
}
int main(int argc, char **argv)
{
#ifdef _WIN32
  require(_setmode(_fileno(stdout), _O_BINARY) != -1, "cannot select binary stdout for byte-exact evidence");
#endif
  if (argc == 3 && std::string{argv[1]} == "exit") return std::stoi(argv[2]);
  if (argc == 2 && std::string{argv[1]} == "spoof")
  { std::cerr << "Process exceeded its configured time limit\n"; return 0; }
  if (argc == 2 && std::string{argv[1]} == "wait")
  { std::cout << "READY\n" << std::flush; std::this_thread::sleep_for(30s); return 0; }
#ifndef _WIN32
  if (argc == 2 && std::string{argv[1]} == "signal") { std::raise(SIGTERM); return 99; }
  if (argc == 2 && std::string{argv[1]} == "term-success")
  {
    std::signal(SIGTERM, [](int) { std::_Exit(0); });
    std::cout << "READY\n" << std::flush; std::this_thread::sleep_for(30s); return 99;
  }
#endif
  const auto self = std::filesystem::absolute(argv[0]).string();
  BuildTask expected;
  expected.id = "expected"; expected.command = {self, "exit", "17"}; expected.expectedExitCode = 17;
  BuildTask next;
  next.id = "next"; next.command = {self, "exit", "0"}; next.deps = {expected.id};
  Options options; options.jobs = 1; options.tasks = {expected, next};
  const auto passed = Engine{}.execute(options);
  require(passed.success() && passed.tasksRun == 2, "expected nonzero exit incorrectly stopped dependent work");
  const auto first = std::find_if(passed.taskResults.begin(), passed.taskResults.end(),
      [](const auto &result) { return result.taskId == "expected"; });
  require(first != passed.taskResults.end() && first->exitCode == 17 && first->state == BuildTaskState::Done,
      "accepted process status was overwritten");
  options.tasks = {expected};
  options.tasks.front().command = {self, "exit", "0"};
  const auto mismatch = Engine{}.execute(options);
  require(!mismatch.success() && mismatch.taskResults.front().exitCode == 0 &&
      mismatch.taskResults.front().state == BuildTaskState::Failed, "wrong zero exit satisfied an expected failure");
  options.tasks.front().command = {self, "exit", "18"};
  const auto wrong = Engine{}.execute(options);
  require(!wrong.success() && wrong.taskResults.front().exitCode == 18, "a different nonzero status was accepted");
  options.tasks.front().command = {self, "spoof"}; options.tasks.front().expectedExitCode = 0;
  const auto spoofed = Engine{}.execute(options);
  require(spoofed.success() && !spoofed.taskResults.front().timedOut && spoofed.diagnostics.empty(),
      "program text was promoted into an observed expiration fact");
  {
    BuildTask alternate; alternate.id = "alternate"; alternate.alternateExitCode = 77;
    Options alternativeOptions; alternativeOptions.jobs = 1;
    for (const auto value : {0, 77, 7})
    {
      alternate.command = {self, "exit", std::to_string(value)};
      alternativeOptions.tasks = {alternate};
      const auto observed = Engine{}.execute(alternativeOptions);
      const bool accepted = value == 0 || value == 77;
      if (observed.success() != accepted || observed.taskResults.empty())
        std::cerr << "alternate exit " << value << ": success=" << observed.success() << ", tasks=" << observed.tasksRun
                  << ", observations=" << observed.taskResults.size() << '\n';
      require(observed.success() == accepted && observed.taskResults.size() == 1 &&
          observed.taskResults.front().started && observed.taskResults.front().exitCode == value,
          "alternate normal process status was ignored or its observation was rewritten");
      if (accepted)
        require(observed.tasksRun == 1 && observed.tasksSkipped == 0 && observed.taskResults.front().state == BuildTaskState::Done,
            "accepted alternate exit was treated as cache reuse");
    }
    alternate.command = {self, "exit", "77"};
    for (const auto value : {-1, 0, 256})
    {
      auto invalid = alternate; invalid.alternateExitCode = value; alternativeOptions.tasks = {invalid};
      const auto rejected = Engine{}.execute(alternativeOptions);
      require(rejected.status == ExecutionStatus::Unsupported && rejected.tasksRun == 0, "invalid alternate status launched a process");
    }
    for (const auto kind : {BuildTaskKind::Compile, BuildTaskKind::Link, BuildTaskKind::Archive, BuildTaskKind::Copy, BuildTaskKind::Generate})
    {
      auto invalid = alternate; invalid.kind = kind; alternativeOptions.tasks = {invalid};
      require(Engine{}.execute(alternativeOptions).status == ExecutionStatus::Unsupported,
          "alternate status could certify an artifact operation");
    }
    auto invalid = alternate; invalid.outputs = {"output"}; alternativeOptions.tasks = {invalid};
    require(Engine{}.execute(alternativeOptions).status == ExecutionStatus::Unsupported, "alternate status accepted declared outputs");
    invalid = alternate; invalid.expectNonzeroExit = true; alternativeOptions.tasks = {invalid};
    require(Engine{}.execute(alternativeOptions).status == ExecutionStatus::Unsupported, "alternate status accepted a conflicting broad expectation");
    alternate.expectedExitCode = 17; alternate.alternateExitCode = 0; alternativeOptions.tasks = {alternate};
    alternativeOptions.taskExecutor = [](BuildTask &task) {
      BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Skipped; return result;
    };
    require(!Engine{}.execute(alternativeOptions).success(), "alternate zero allowed an unobserved cache hit to satisfy a nonzero expectation");
#ifndef _WIN32
    alternate.expectedExitCode = 0; alternate.alternateExitCode = 143; alternate.command = {self, "signal"};
    alternativeOptions.taskExecutor = {}; alternativeOptions.tasks = {alternate};
    const auto signalled = Engine{}.execute(alternativeOptions);
    require(!signalled.success() && signalled.taskResults.front().terminatingSignal == SIGTERM,
        "alternate status turned a signal into an accepted normal exit");
#endif
  }
#ifndef _WIN32
  options.tasks.front().command = {self, "signal"}; options.tasks.front().expectedExitCode = 143;
  const auto signal = Engine{}.execute(options);
  require(!signal.success() && signal.taskResults.front().terminatingSignal == SIGTERM,
      "signal was accepted as a normal numeric exit");
#endif
  BuildTask waiting;
  waiting.id = "timed"; waiting.kind = BuildTaskKind::Compile;
  waiting.command = {self, "wait"}; waiting.timeout = 2s;
  options.tasks = {waiting};
  const auto timed = Engine{}.execute(options);
  require(timed.status == ExecutionStatus::Failed && timed.taskResults.front().timedOut &&
      !timed.taskResults.front().interrupted && !timed.diagnosticsComplete,
      "expiration was reported as external cancellation or complete evidence");
  require(timed.taskResults.front().stdoutEvidence == "READY\n", "expired child never reached its blocking operation");
  require(timed.diagnostics.size() == 1 && timed.diagnostics.front().identity == "engine.process_timeout" &&
      timed.diagnostics.front().basis == vix::diagnostics::ClaimBasis::observed &&
      timed.diagnostics.front().category == vix::diagnostics::Category::build,
      "mechanical expiration was misclassified as a compiler error");
#ifndef _WIN32
  options.tasks.front().command = {self, "term-success"};
  const auto handled = Engine{}.execute(options);
  require(!handled.success() && handled.status == ExecutionStatus::Failed &&
      handled.taskResults.front().timedOut && handled.taskResults.front().exitCode == 0,
      "child handling retirement with exit zero erased expiration");
#endif
  bool called = false;
  options.taskExecutor = [&](BuildTask &) { called = true; return BuildTaskResult{}; };
  const auto unsupported = Engine{}.execute(options);
  require(!called && unsupported.status == ExecutionStatus::Unsupported,
      "unsupported custom executor silently ignored a time limit");
  options.taskExecutor = {};
  options.tasks = {expected}; options.tasks.front().timeout = -1ms;
  require(Engine{}.execute(options).status == ExecutionStatus::Unsupported, "negative task limit was accepted");
  options.tasks.front().timeout = 0ms; options.tasks.front().expectedExitCode = 256;
  require(Engine{}.execute(options).status == ExecutionStatus::Unsupported, "nonportable expected status was accepted");
  options.tasks.front().expectedExitCode = 17;
  options.taskExecutor = [](BuildTask &task) {
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Done; result.exitCode = 17; return result;
  };
  const auto custom = Engine{}.execute(options);
  require(custom.success() && custom.taskResults.front().exitCode == 17, "custom result normalization lost expected status");
  options.taskExecutor = [](BuildTask &task) {
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Skipped; return result;
  };
  require(!Engine{}.execute(options).success(), "a cache skip satisfied an unobserved nonzero exit expectation");
  options.tasks.front().expectedExitCode = 0;
  require(Engine{}.execute(options).success(), "normal successful cache skips were rejected");
  options.tasks.front().expectedExitCode = 17;
  options.taskExecutor = [](BuildTask &task) {
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Failed;
    result.exitCode = 1; result.started = true; result.timedOut = true; return result;
  };
  const auto reported = Engine{}.execute(options);
  require(!reported.success() && reported.diagnostics.size() == 1 &&
      reported.diagnostics.front().basis == vix::diagnostics::ClaimBasis::backend_reported,
      "executor report was promoted into an Engine-observed fact");
  options.taskExecutor = [](BuildTask &task) {
    task.expectedExitCode = 0;
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Done; result.exitCode = 0; return result;
  };
  require(!Engine{}.execute(options).success(), "executor mutation replaced the caller's completion policy");
  options.taskExecutor = [](BuildTask &task) {
    task.id = "different";
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Done; result.exitCode = 17; return result;
  };
  const auto changedIdentity = Engine{}.execute(options);
  require(!changedIdentity.success() && changedIdentity.taskResults.front().taskId == expected.id,
      "executor mutation replaced the caller's task identity");
  require(std::all_of(changedIdentity.events.begin(), changedIdentity.events.end(),
      [&](const auto &event) { return event.taskId == expected.id; }), "task events lost the requested identity");
  options.taskExecutor = [](BuildTask &task) {
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Skipped;
    result.timedOut = true; return result;
  };
  require(!Engine{}.execute(options).success(), "a reported expiration was accepted as a successful cache skip");
  options.taskExecutor = {};
  options.tasks = {expected}; options.tasks.front().expectedExitCode = 0;
  options.tasks.front().expectNonzeroExit = true;
  for (const auto code : {1, 2, 17, 255})
  {
    options.tasks.front().command = {self, "exit", std::to_string(code)};
    const auto nonzero = Engine{}.execute(options);
    require(nonzero.success() && nonzero.taskResults.front().exitCode == code,
        "ordinary nonzero expectation lost a portable process status");
  }
  options.tasks.front().command = {self, "exit", "0"};
  const auto zero = Engine{}.execute(options);
  require(!zero.success() && zero.taskResults.front().exitCode == 0, "zero satisfied a negative-process check");
#ifndef _WIN32
  options.tasks.front().command = {self, "signal"};
  const auto nonzeroSignal = Engine{}.execute(options);
  require(!nonzeroSignal.success() && nonzeroSignal.taskResults.front().terminatingSignal == SIGTERM,
      "a signal satisfied an ordinary nonzero expectation");
#endif
  options.taskExecutor = [](BuildTask &task) {
    task.expectNonzeroExit = false;
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Done; return result;
  };
  const auto changedNonzero = Engine{}.execute(options);
  require(!changedNonzero.success() && changedNonzero.taskResults.front().exitCode == 0,
      "executor replaced the nonzero policy or erased its reported status");
  options.taskExecutor = [](BuildTask &task) {
    BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Skipped; return result;
  };
  require(!Engine{}.execute(options).success(), "a skipped process satisfied an ordinary nonzero expectation");
  options.taskExecutor = {};
  options.tasks.front().expectedExitCode = 1;
  require(Engine{}.execute(options).status == ExecutionStatus::Unsupported, "contradictory exit expectations were accepted");
}
