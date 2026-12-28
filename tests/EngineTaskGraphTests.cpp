#include <vix/engine/Engine.hpp>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace vix::engine;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) { std::cerr << message << '\n'; std::exit(1); } }

  void deep_graphs()
  {
    constexpr unsigned depth = 100000;
    Options options;
    options.tasks.reserve(depth);
    for (unsigned index = 0; index < depth; ++index)
    {
      BuildTask task;
      task.id = std::to_string(index);
      task.command = {"never-executed"};
      task.deps = {std::to_string((index + 1) % depth)};
      options.tasks.push_back(std::move(task));
    }
    bool called = false;
    options.taskExecutor = [&](BuildTask &) { called = true; return BuildTaskResult{}; };
    const auto cycle = Engine{}.execute(options);
    require(cycle.status == ExecutionStatus::Unsupported && cycle.exitCode == 2 && !called,
        "a deep cycle reached the executor or escaped structured validation");
    require(cycle.diagnostics.size() == 1 && cycle.diagnostics.front().identity == "engine.invalid_plan" &&
        cycle.diagnostics.front().title.find("cyclic") != std::string::npos,
        "deep cycle lost its structural diagnostic");
    require(cycle.taskResults.empty() && cycle.events.empty(), "invalid graph started build work");

    // The same depth is valid once the closing edge is removed. Cancellation
    // avoids scheduling the stress graph; graph validation still runs first.
    options.tasks.back().deps.clear();
    std::atomic<bool> stop{true};
    options.stopRequested = &stop;
    for (unsigned repetition = 0; repetition < 2; ++repetition)
    {
      const auto cancelled = Engine{}.execute(options);
      require(cancelled.status == ExecutionStatus::Cancelled && cancelled.exitCode == 130 && !called &&
          cancelled.taskResults.empty(), "valid deep graph was rejected or lost cancellation");
    }
    options.tasks.back().deps = {"missing-dependency"};
    const auto missing = Engine{}.execute(options);
    require(missing.status == ExecutionStatus::Unsupported && missing.diagnostics.size() == 1 &&
        missing.diagnostics.front().title.find("missing") != std::string::npos && !called,
        "missing deep dependency was mistaken for cancellation or valid work");
  }
  void normal_execution()
  {
    Options options;
    options.jobs = 1;
    for (const auto *id : {"leaf", "middle", "root"})
    { BuildTask task; task.id = id; task.command = {"executor-owned"}; options.tasks.push_back(std::move(task)); }
    options.tasks[1].deps = {"leaf", "leaf"};
    options.tasks[2].deps = {"middle", "leaf"};
    std::vector<std::string> completed;
    options.taskExecutor = [&](BuildTask &task) {
      completed.push_back(task.id);
      BuildTaskResult result; result.taskId = task.id; result.state = BuildTaskState::Done; return result;
    };
    const auto built = Engine{}.execute(options);
    require(built.success() && built.tasksRun == 3 && completed == std::vector<std::string>{"leaf", "middle", "root"},
        "validation changed dependency ordering or duplicate-edge semantics");
    for (const auto &task : options.tasks)
      require(task.state == BuildTaskState::Pending, "validation mutated the caller's tasks");
    const auto before = completed.size();
    BuildTask detached; detached.id = "detached"; detached.command = {"executor-owned"}; detached.deps = {"detached"};
    options.tasks.push_back(std::move(detached));
    const auto rejected = Engine{}.execute(options);
    require(rejected.status == ExecutionStatus::Unsupported && completed.size() == before && rejected.events.empty(),
        "an unrelated valid component concealed a cycle");
  }
}
int main()
{
  deep_graphs();
  normal_execution();
}
