/**
 *
 *  @file GraphExecutorTests.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2026, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 *  Build graph executor tests
 *
 */

#include <vix/engine.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
  namespace fs = std::filesystem;

  fs::path make_temp_dir()
  {
    const auto base = fs::temp_directory_path();
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
      // Claim the whole fixture atomically rather than sharing a timestamp
      // directory if another test operation creates the same name.
      const auto candidate = base / ("vix engine graph executor " +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
              "-" + std::to_string(attempt));
      if (fs::create_directory(candidate)) return candidate;
    }
    throw std::runtime_error("cannot claim an isolated graph executor fixture");
  }

  std::string dependency_path(const fs::path &path)
  {
    const auto bytes = path.generic_u8string();
    std::string result;
    for (const char byte : std::string{bytes.begin(), bytes.end()})
    {
      if (byte == ' ' || byte == '\t' || byte == '\\' || byte == '#' || byte == ':') result += '\\';
      result += byte;
    }
    return result;
  }

  void write_file(const fs::path &path, const std::string &text)
  {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
  }

  vix::engine::BuildNode node(
      vix::engine::BuildNodeKind kind,
      const fs::path &path,
      vix::engine::BuildNodeState state)
  {
    vix::engine::BuildNode out;
    out.id = vix::engine::make_build_node_id(kind, path);
    out.kind = kind;
    out.state = state;
    out.path = path;
    out.hash = path.generic_string();
    return out;
  }

  struct Fixture
  {
    fs::path root;
    fs::path project;
    fs::path build;
    fs::path cacheRoot;
    fs::path source;
    fs::path header;
    fs::path object;
    fs::path depFile;
    fs::path executable;

    vix::engine::BuildGraph graph;
  };

  Fixture make_fixture(
      vix::engine::BuildNodeState sourceState =
          vix::engine::BuildNodeState::Dirty,
      vix::engine::BuildNodeState headerState =
          vix::engine::BuildNodeState::Clean,
      vix::engine::BuildNodeState objectState =
          vix::engine::BuildNodeState::Missing,
      vix::engine::BuildNodeState executableState =
          vix::engine::BuildNodeState::Missing)
  {
    Fixture fixture;
    fixture.root = make_temp_dir();
    fixture.project = fixture.root / "project";
    fixture.build = fixture.root / "build";
    fixture.cacheRoot = fixture.root / "cache";
    fixture.source = fixture.project / "src" / "main.cpp";
    fixture.header = fixture.project / "include" / "app.hpp";
    fixture.object = fixture.build / "CMakeFiles" / "app.dir" / "main.cpp.o";
    fixture.depFile = vix::engine::dependency_file_for_object(fixture.object);
    fixture.executable = fixture.build / "app";

    write_file(fixture.source, "#include \"app.hpp\"\nint main(){return value();}\n");
    write_file(fixture.header, "inline int value(){return 1;}\n");
    fs::create_directories(fixture.build);

    if (objectState != vix::engine::BuildNodeState::Missing)
      write_file(fixture.object, "old object");

    if (executableState != vix::engine::BuildNodeState::Missing)
      write_file(fixture.executable, "exe");

    vix::engine::BuildGraphConfig config;
    config.projectDir = fixture.project;
    config.buildDir = fixture.build;
    config.objectDir = fixture.build / ".vix" / "obj";
    config.compiler = "c++";
    config.buildFingerprint = "fingerprint";

    fixture.graph = vix::engine::BuildGraph(config);

    const auto sourceNode =
        node(vix::engine::BuildNodeKind::Source, fixture.source, sourceState);
    const auto headerNode =
        node(vix::engine::BuildNodeKind::Header, fixture.header, headerState);
    const auto objectNode =
        node(vix::engine::BuildNodeKind::Object, fixture.object, objectState);
    const auto executableNode =
        node(vix::engine::BuildNodeKind::Executable, fixture.executable, executableState);

    assert(fixture.graph.add_node(sourceNode));
    assert(fixture.graph.add_node(headerNode));
    assert(fixture.graph.add_node(objectNode));
    assert(fixture.graph.add_node(executableNode));

    vix::engine::BuildTask compile;
    compile.id = "compile:main";
    compile.kind = vix::engine::BuildTaskKind::Compile;
    compile.state = vix::engine::BuildTaskState::Pending;
    compile.inputs = {sourceNode.id, headerNode.id};
    compile.outputs = {objectNode.id};
    compile.command = {"compile", fixture.object.string(), fixture.depFile.string()};
    compile.commandHash = "command-hash";
    compile.workingDirectory = fixture.project;
    assert(fixture.graph.add_task(compile));

    vix::engine::BuildTask link;
    link.id = "link:app";
    link.kind = vix::engine::BuildTaskKind::Link;
    link.state = vix::engine::BuildTaskState::Pending;
    link.inputs = {objectNode.id};
    link.outputs = {executableNode.id};
    link.command = {"link"};
    link.commandHash = "link-hash";
    assert(fixture.graph.add_task(link));

    return fixture;
  }

  vix::engine::BuildGraphExecutorOptions options_for(const Fixture &fixture)
  {
    vix::engine::BuildGraphExecutorOptions options;
    options.buildDir = fixture.build;
    options.target = "app";
    options.jobs = 1;
    return options;
  }

  vix::engine::BuildGraphExecutorDependencies dependencies_for(
      const Fixture &fixture,
      int *compileCalls = nullptr,
      int *ninjaCalls = nullptr,
      std::vector<vix::engine::BuildGraphExecutorEvent> *events = nullptr)
  {
    vix::engine::BuildGraphExecutorDependencies dependencies;
    dependencies.objectCacheRoot = fixture.cacheRoot;
    dependencies.executeCompileTask =
        [compileCalls, object = fixture.object, source = fixture.source,
         header = fixture.header](vix::engine::BuildTask &task)
        {
          if (compileCalls)
            ++*compileCalls;

          if (task.command.size() > 1)
            write_file(task.command[1], "compiled object");
          if (task.command.size() > 2)
            write_file(task.command[2], dependency_path(object) + ": " +
                                             dependency_path(source) + " " +
                                             dependency_path(header) + "\n");

          vix::engine::BuildTaskResult result;
          result.taskId = task.id;
          result.state = vix::engine::BuildTaskState::Done;
          result.exitCode = 0;
          result.output = "compiled " + task.id + "\n";
          return result;
        };
    dependencies.executeNinjaTarget =
        [ninjaCalls](const vix::engine::BuildGraphExecutorNinjaRequest &request)
        {
          if (ninjaCalls)
            ++*ninjaCalls;

          assert(request.target == "app" || request.target == "missing" ||
                 request.target == "generated" || request.target == "ambiguous");
          assert(!request.buildDir.empty());
          assert(request.command.size() == 4);
          assert(request.command[0] == "ninja");
          assert(request.command[1] == "-C");
          assert(request.command[2] == request.buildDir.string());
          assert(request.command[3] == request.target);

          vix::engine::BuildGraphExecutorNinjaResult result;
          result.started = true;
          result.exitCode = 0;
          result.producedOutput = true;
          result.output = "ninja ok\n";
          result.displayCommand = "ninja -C " + request.buildDir.string() + " " + request.target;
          return result;
        };
    dependencies.onEvent =
        [events](const vix::engine::BuildGraphExecutorEvent &event)
        {
          if (events)
            events->push_back(event);
        };
    return dependencies;
  }
}

int run_tests()
{
  using namespace vix::engine;

  {
    auto fixture = make_fixture();
    auto options = options_for(fixture);
    options.target.clear();
    BuildGraphExecutor executor(options, dependencies_for(fixture));
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::InvalidRequest);
    assert(result.exitCode == 2);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    BuildGraph empty(fixture.graph.config());
    BuildGraphExecutor executor(options_for(fixture), dependencies_for(fixture));
    const auto result = executor.run_target(empty);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::InvalidGraph);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture(
        BuildNodeState::Clean,
        BuildNodeState::Clean,
        BuildNodeState::Clean,
        BuildNodeState::Clean);
    int ninjaCalls = 0;
    BuildGraphExecutor executor(
        options_for(fixture),
        dependencies_for(fixture, nullptr, &ninjaCalls));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.status == BuildGraphExecutorStatus::UpToDate);
    assert(result.selectedTasks == 2);
    assert(result.selectedCompileTasks == 1);
    assert(result.skippedCompileTasks == 1);
    assert(ninjaCalls == 0);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    int compileCalls = 0;
    int ninjaCalls = 0;
    std::vector<BuildGraphExecutorEvent> events;
    BuildGraphExecutor executor(
        options_for(fixture),
        dependencies_for(fixture, &compileCalls, &ninjaCalls, &events));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.status == BuildGraphExecutorStatus::Success);
    assert(result.executedCompileTasks == 1);
    assert(result.skippedCompileTasks == 0);
    assert(result.usedGraph);
    assert(result.usedNinja);
    assert(compileCalls == 1);
    assert(ninjaCalls == 1);
    assert(!events.empty());
    assert(fs::exists(fixture.object));
    assert(fs::exists(fixture.depFile));
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeCompileTask = [&](BuildTask &task)
    {
      fs::create_directories(fixture.object.parent_path());
      std::ofstream(fixture.object) << "incomplete object";
      BuildTaskResult result;
      result.taskId = task.id;
      result.state = BuildTaskState::Failed;
      result.exitCode = 0;
      return result;
    };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.executedCompileTasks == 0);
    const ObjectCache cache(options_for(fixture).buildDir,
                            *dependencies.objectCacheRoot);
    assert(!fs::exists(cache.root() / "index.vix"));
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeCompileTask = [&](BuildTask &task)
    {
      write_file(fixture.object, "object compiled against old header");
      write_file(fixture.header, "inline int value(){return 2;}\n");
      BuildTaskResult result;
      result.taskId = task.id;
      result.state = BuildTaskState::Done;
      return result;
    };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::CompileFailed);
    assert(result.output.find("Compile inputs changed during task") != std::string::npos);
    const ObjectCache cache(fixture.build, fixture.cacheRoot);
    assert(!fs::exists(cache.index_path()));
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    ObjectCache cache(fixture.build, fixture.cacheRoot);
    assert(cache.ensure_layout());
    const std::vector<fs::path> deps = {fixture.header};
    const std::string inputHash =
        ObjectCache::compute_input_hash(fixture.source, deps);
    const std::string key =
        ObjectCache::compute_object_key(
            fixture.source,
            inputHash,
            "command-hash",
            fixture.graph.config().buildFingerprint);
    write_file(fixture.root / "cached.o", "cached object");
    const std::string depText = dependency_path(fixture.object) + ": " +
                                dependency_path(fixture.source) + " " +
                                dependency_path(fixture.header) + "\n";
    write_file(fixture.root / "cached.d", depText);
    write_file(fixture.depFile, depText);
    std::vector<fs::path> observedDependencies;
    assert(dependency_file_matches(fixture.depFile, fixture.source, fixture.object, observedDependencies));
    assert(observedDependencies == deps);
    assert(cache.store(
        key,
        fixture.source,
        fixture.root / "cached.o",
        fixture.root / "cached.d",
        inputHash,
        "command-hash"));

    int compileCalls = 0;
    int ninjaCalls = 0;
    std::vector<BuildGraphExecutorEvent> events;
    BuildGraphExecutor executor(
        options_for(fixture),
        dependencies_for(fixture, &compileCalls, &ninjaCalls, &events));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.executedCompileTasks == 0);
    assert(result.skippedCompileTasks == 1);
    assert(compileCalls == 0);
    assert(ninjaCalls == 1);
    assert(std::none_of(events.begin(), events.end(), [](const auto &event)
                        { return event.kind == BuildGraphExecutorEventKind::CompilingTask; }));
    assert(fs::exists(fixture.object));
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    const fs::path transitive = fixture.project / "include" / "transitive.hpp";
    write_file(transitive, "inline int extra(){return 1;}\n");
    int compileCalls = 0;
    auto dependencies = dependencies_for(fixture, nullptr);
    dependencies.executeCompileTask = [&](BuildTask &task)
    {
      ++compileCalls;
      write_file(fixture.object, "compiled object");
      write_file(fixture.depFile, dependency_path(fixture.object) + ": " +
                  dependency_path(fixture.source) + " " + dependency_path(fixture.header) +
                  " " + dependency_path(transitive) + "\n");
      BuildTaskResult result;
      result.taskId = task.id;
      result.state = BuildTaskState::Done;
      return result;
    };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    assert(executor.run_target(fixture.graph).ok);
    assert(compileCalls == 1);
    fs::remove(fixture.object);
    auto unchanged = executor.run_target(fixture.graph);
    assert(unchanged.ok && unchanged.skippedCompileTasks == 1);
    assert(compileCalls == 1);
    fs::remove(fixture.object);
    write_file(transitive, "inline int extra(){return 2;}\n");
    auto changed = executor.run_target(fixture.graph);
    assert(changed.ok && changed.executedCompileTasks == 1);
    assert(compileCalls == 2);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeCompileTask = [&](BuildTask &task)
    {
      write_file(fixture.object, "compiled object");
      write_file(fixture.depFile, dependency_path(fixture.object) +
                  ": unrelated.cpp\n");
      BuildTaskResult result;
      result.taskId = task.id;
      result.state = BuildTaskState::Done;
      return result;
    };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    const ObjectCache cache(fixture.build, fixture.cacheRoot);
    assert(!fs::exists(cache.index_path()));
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeCompileTask =
        [](BuildTask &task)
        {
          BuildTaskResult result;
          result.taskId = task.id;
          result.state = BuildTaskState::Failed;
          result.exitCode = 42;
          result.output = "compile failed\n";
          return result;
        };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::CompileFailed);
    assert(result.usedGraph);
    assert(!result.usedNinja);
    assert(result.output.find("compile failed") != std::string::npos);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeCompileTask =
        [](BuildTask &)
        {
          throw std::runtime_error("boom");
          return BuildTaskResult{};
        };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::CompileFailed);
    assert(result.output.find("boom") != std::string::npos);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto options = options_for(fixture);
    options.target = "missing";
    int ninjaCalls = 0;
    BuildGraphExecutor executor(
        options,
        dependencies_for(fixture, nullptr, &ninjaCalls));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.status == BuildGraphExecutorStatus::DelegatedToNinja);
    assert(result.usedFallback);
    assert(result.usedNinja);
    assert(ninjaCalls == 1);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto options = options_for(fixture);
    options.target = "missing";
    options.allowNinjaFallback = false;
    BuildGraphExecutor executor(options, dependencies_for(fixture));
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::UnsupportedTarget);
    assert(!result.usedNinja);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto options = options_for(fixture);
    options.maxGraphDirtyCompileTasks = 0;
    auto dependencies = dependencies_for(fixture);
    dependencies.executeNinjaTarget = {};
    BuildGraphExecutor executor(options, dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::NinjaFailed);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto dependencies = dependencies_for(fixture);
    dependencies.executeNinjaTarget =
        [](const BuildGraphExecutorNinjaRequest &)
        {
          BuildGraphExecutorNinjaResult result;
          result.started = true;
          result.exitCode = 9;
          result.displayCommand = "ninja app";
          result.output = "ninja failed\n";
          result.producedOutput = true;
          return result;
        };
    BuildGraphExecutor executor(options_for(fixture), dependencies);
    const auto result = executor.run_target(fixture.graph);
    assert(!result.ok);
    assert(result.status == BuildGraphExecutorStatus::NinjaFailed);
    assert(result.output.find("ninja failed") != std::string::npos);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto options = options_for(fixture);
    options.maxGraphDirtyCompileTasks = 0;

    auto generated = node(
        BuildNodeKind::Executable,
        fixture.build / "generated",
        BuildNodeState::Missing);
    assert(fixture.graph.add_node(generated));
    BuildTask task;
    task.id = "generate:target";
    task.kind = BuildTaskKind::Generate;
    task.outputs = {generated.id};
    assert(fixture.graph.add_task(task));

    options.target = "generated";
    int ninjaCalls = 0;
    BuildGraphExecutor executor(
        options,
        dependencies_for(fixture, nullptr, &ninjaCalls));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.status == BuildGraphExecutorStatus::DelegatedToNinja);
    assert(ninjaCalls == 1);
    fs::remove_all(fixture.root);
  }

  {
    auto fixture = make_fixture();
    auto duplicate = node(
        BuildNodeKind::Executable,
        fixture.root / "other" / "ambiguous",
        BuildNodeState::Missing);
    assert(fixture.graph.add_node(duplicate));
    BuildTask first;
    first.id = "link:first";
    first.kind = BuildTaskKind::Link;
    first.outputs = {duplicate.id};
    assert(fixture.graph.add_task(first));

    auto secondNode = node(
        BuildNodeKind::Executable,
        fixture.root / "third" / "ambiguous",
        BuildNodeState::Missing);
    assert(fixture.graph.add_node(secondNode));
    BuildTask second;
    second.id = "link:second";
    second.kind = BuildTaskKind::Link;
    second.outputs = {secondNode.id};
    assert(fixture.graph.add_task(second));

    auto options = options_for(fixture);
    options.target = "ambiguous";
    int ninjaCalls = 0;
    BuildGraphExecutor executor(
        options,
        dependencies_for(fixture, nullptr, &ninjaCalls));
    const auto result = executor.run_target(fixture.graph);
    assert(result.ok);
    assert(result.status == BuildGraphExecutorStatus::DelegatedToNinja);
    assert(ninjaCalls == 1);
    fs::remove_all(fixture.root);
  }

  assert(std::string(to_string(BuildGraphExecutorStatus::Success)) == "success");
  assert(std::string(to_string(BuildGraphExecutorStatus::UpToDate)) == "up-to-date");
  BuildGraphExecutorNinjaResult ninjaSuccess;
  ninjaSuccess.started = true;
  ninjaSuccess.exitCode = 0;
  assert(ninjaSuccess.success());

  return 0;
}

int main()
{
  try
  {
    return run_tests();
  }
  catch (const std::exception &error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
