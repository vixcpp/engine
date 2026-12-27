#include <vix/engine/Engine.hpp>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace fs = std::filesystem;

int main(int argc, char **argv)
{
  if (argc >= 3 && std::string(argv[1]) == "write")
  {
    std::ofstream(argv[2]) << "completed";
    return 0;
  }
  if (argc >= 3 && std::string(argv[1]) == "verify")
  {
    if (!fs::exists(argv[2]))
      return 13;
    std::cout << "verified\n";
    return 0;
  }
  if (argc >= 2 && std::string(argv[1]) == "wait")
  {
    std::this_thread::sleep_for(std::chrono::seconds(5));
    return 0;
  }
  if (argc >= 3 && std::string(argv[1]) == "environment")
  {
    const char *value = std::getenv("VIX_ENGINE_TEST_VALUE");
    return value && std::string(value) == argv[2] ? 0 : 17;
  }
  if (argc >= 3 && std::string(argv[1]) == "empty")
    return std::string(argv[2]).empty() ? 0 : 19;

  using namespace vix::engine;
  const fs::path fixture =
      fs::temp_directory_path() /
      ("vix engine execution " +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(fixture);
  const fs::path artifact = fixture / "artifact with spaces";
  const std::string self = fs::absolute(argv[0]).string();

  BuildTask first;
  first.id = "first";
  first.command = {self, "write", artifact.string()};
  first.workingDirectory = fixture;
  BuildTask second;
  second.id = "second";
  second.deps = {"first"};
  second.command = {self, "verify", artifact.string()};

  Engine engine;
  Options plan;
  plan.jobs = 2;
  plan.tasks = {second, first};
  std::atomic<int> started{0};
  std::atomic<int> finished{0};
  plan.onEvent = [&](const Event &event)
  {
    if (event.kind == EventKind::TaskStarted)
      ++started;
    if (event.kind == EventKind::TaskFinished)
      ++finished;
  };
  const auto success = engine.execute(plan);
  assert(success.success());
  assert(success.tasksRun == 2);
  assert(success.taskResults.size() == 2);
  assert(started == 2 && finished == 2);
  const bool artifactExists = fs::exists(artifact);
  assert(artifactExists);

  // A callback may wait for another worker's event without blocking that
  // event behind the journal lock.
  Options concurrentEvents;
  concurrentEvents.jobs = 2;
  BuildTask parallelFirst = first;
  parallelFirst.deps.clear();
  BuildTask parallelSecond = second;
  parallelSecond.deps.clear();
  concurrentEvents.tasks = {parallelFirst, parallelSecond};
  concurrentEvents.taskExecutor = [](BuildTask &task)
  {
    BuildTaskResult result;
    result.taskId = task.id;
    result.state = BuildTaskState::Done;
    return result;
  };
  std::mutex callbackMutex;
  std::condition_variable callbackCondition;
  unsigned startedCallbacks = 0;
  bool parallelCallbacksObserved = false;
  concurrentEvents.onEvent = [&](const Event &event)
  {
    if (event.kind != EventKind::TaskStarted) return;
    std::unique_lock<std::mutex> lock(callbackMutex);
    ++startedCallbacks;
    if (startedCallbacks == 1)
      parallelCallbacksObserved = callbackCondition.wait_for(
          lock, std::chrono::seconds(2), [&] { return startedCallbacks == 2; });
    else
      callbackCondition.notify_all();
  };
  const auto concurrentResult = engine.execute(concurrentEvents);
  assert(concurrentResult.success());
  assert(startedCallbacks == 2);
  assert(parallelCallbacksObserved);

  BuildTask environment;
  environment.id = "environment";
  environment.command = {self, "environment", "value with spaces"};
  environment.environment.push_back({"VIX_ENGINE_TEST_VALUE", "value with spaces"});
  plan.tasks = {environment};
  assert(engine.execute(plan).success());

  environment.command = {self, "empty", ""};
  plan.tasks = {environment};
  assert(engine.execute(plan).success());

  first.deps = {"second"};
  plan.tasks = {first, second};
  const auto cycle = engine.execute(plan);
  assert(cycle.status == ExecutionStatus::Unsupported);

  first.deps.clear();
  first.command = {self, "verify", (fixture / "missing").string()};
  plan.tasks = {first, second};
  const auto failure = engine.execute(plan);
  assert(failure.status == ExecutionStatus::Failed);
  assert(failure.exitCode == 13);
  assert(failure.tasksRun == 0);

  BuildTask independent;
  independent.id = "later";
  independent.command = {self, "write", (fixture / "later").string()};
  plan.tasks = {first, independent};
  plan.jobs = 1;
  plan.stopOnFirstFailure = false;
  const auto continued = engine.execute(plan);
  assert(continued.status == ExecutionStatus::Failed);
  const bool laterExists = fs::exists(fixture / "later");
  assert(laterExists);
  assert(continued.taskResults.size() == 2);
  const auto failedTask = std::find_if(continued.taskResults.begin(), continued.taskResults.end(),
      [](const auto &item) { return item.taskId == "first"; });
  assert(failedTask != continued.taskResults.end());
  assert(failedTask->exitCode == 13 && failedTask->started && failedTask->processId != 0);
  assert(failedTask->evidenceComplete && failedTask->captureComplete);
  plan.stopOnFirstFailure = true;

  std::atomic<bool> stop{false};
  first.command = {self, "wait"};
  plan.tasks = {first};
  plan.jobs = 1;
  plan.stopRequested = &stop;
  std::thread canceller(
      [&]
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        stop.store(true);
      });
  const auto cancelled = engine.execute(plan);
  canceller.join();
  assert(cancelled.status == ExecutionStatus::Cancelled);
  assert(cancelled.exitCode == 130);

  stop.store(false);
  BuildTask other = first;
  other.id = "other";
  plan.jobs = 2;
  plan.tasks = {first, other};
  std::thread parallelCanceller(
      [&]
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        stop.store(true);
      });
  const auto parallelCancelled = engine.execute(plan);
  parallelCanceller.join();
  assert(parallelCancelled.status == ExecutionStatus::Cancelled);
  assert(parallelCancelled.exitCode == 130);

  plan.stopRequested = nullptr;
  plan.tasks = {first, second};
  plan.taskExecutor = [&](BuildTask &task)
  {
    BuildTaskResult result;
    result.taskId = task.id;
    result.state = task.id == "first" ? BuildTaskState::Skipped : BuildTaskState::Done;
    return result;
  };
  const auto cached = engine.execute(plan);
  assert(cached.success());
  assert(cached.tasksSkipped == 1);
  assert(cached.tasksRun == 1);

  plan.tasks = {first};
  plan.taskExecutor = [&](BuildTask &task)
  {
    BuildTaskResult result;
    result.taskId = task.id;
    result.state = BuildTaskState::Done;
    result.exitCode = 5;
    return result;
  };
  const auto inconsistent = engine.execute(plan);
  assert(inconsistent.status == ExecutionStatus::Failed);
  assert(inconsistent.exitCode == 5);

  fs::remove_all(fixture);
}
