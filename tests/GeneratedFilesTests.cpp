#include <vix/engine/Engine.hpp>
#include <vix/engine/BuildGraph.hpp>
#include <vix/engine/BuildGraphExecutor.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#endif
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix generated files " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create isolated generation fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, const std::string &bytes)
  { fs::create_directories(path.parent_path()); std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "fixture write failed"); }
  std::string read(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>{input}, {}}; }
  std::shared_ptr<const GeneratedFileSet> outputs(const ExecutionResult &result, std::string_view id)
  {
    for (const auto &task : result.taskResults) if (task.taskId == id) return task.generatedFiles;
    return {};
  }
  BuildTask generator(const fs::path &root, const fs::path &self, std::string id, std::string mode = "normal")
  {
    BuildTask task; task.id = std::move(id); task.kind = BuildTaskKind::Generate;
    task.workingDirectory = root; task.inheritEnvironment = false;
    task.environment = {{"EXPECTED", "literal value"}};
    task.command = {self.string(), "--produce", "{input:0}", "{output:0}", "{output:1}", "literal argument with spaces", std::move(mode)};
    auto recipe = std::make_shared<GeneratedFilesTask>(); recipe->stateRoot = root / "state" / task.id;
    recipe->inputs = {{root / "input with spaces"}}; recipe->outputs = {"nested/data.bin", "header.hpp"};
    task.generation = std::move(recipe); return task;
  }
  void stdout_output(const fs::path &root, const fs::path &self)
  {
    const std::string content{"source\0\xff\r\n", 10};
    write(root / "input", content);
    BuildTask task; task.id = "stdout-output"; task.kind = BuildTaskKind::Generate;
    task.workingDirectory = root; task.inheritEnvironment = false;
    task.command = {self.string(), "--stdout", "{input:0}", "normal", "{output-root}"};
    auto recipe = std::make_shared<GeneratedFilesTask>(); recipe->stateRoot = root / "state";
    recipe->inputs = {{root / "input"}}; recipe->outputs = {"nested/data.bin"}; recipe->stdoutOutput = recipe->outputs.front();
    task.generation = recipe;
    Options options; options.projectDir = root; options.tasks = {task};
    const auto first = Engine{}.execute(options);
    require(first.success() && first.tasksRun == 1, "declared stdout output was not generated");
    const auto files = outputs(first, task.id);
    require(files && read(files->directory / "nested/data.bin") == content, "stdout binary bytes were changed or not published");
    require(first.taskResults.front().stdoutEvidence.empty() && first.taskResults.front().stderrEvidence.find("remains evidence") != std::string::npos,
        "stdout data leaked into diagnostic evidence or stderr was lost");
    const auto warm = Engine{}.execute(options);
    require(warm.success() && warm.tasksRun == 0 && warm.tasksSkipped == 1, "unchanged stdout generator repeated work");
    for (const auto mode : {"failure", "tamper", "large"})
    {
      options.tasks.front().command[3] = mode;
      options.tasks.front().timeout = std::chrono::seconds{3};
      const auto invalid = Engine{}.execute(options);
      require(!invalid.success() && invalid.status != ExecutionStatus::Cancelled && !outputs(invalid, task.id),
          "failed, replaced or oversized stdout data was certified or misclassified as cancellation");
      require(invalid.taskResults.size() == 1 && invalid.taskResults.front().started,
          "stdout rejection did not exercise the actual producer process");
      const auto &result = invalid.taskResults.front();
      if (std::string_view{mode} == "failure") require(result.exitCode == 17, "failed producer lost its actual exit status");
      if (std::string_view{mode} == "tamper") require(result.output.find("differs from its observed stream") != std::string::npos, "replacement did not exercise stdout corroboration");
      if (std::string_view{mode} == "large") require(!result.timedOut && result.output.find("exceeds 8 MiB") != std::string::npos, "output overflow was hidden by a timeout or lacked its cause");
      require(read(files->directory / "nested/data.bin") == content, "failed stdout generation changed verified cached content");
      require(fs::is_empty(recipe->stateRoot / "staging"), "stdout failure left incomplete owned staging files");
    }
    options.tasks.front().command[3] = "exact";
    const auto exact = Engine{}.execute(options);
    const auto exactFiles = outputs(exact, task.id);
    require(exact.success() && exactFiles && exactFiles->files.front().size == 8 * 1024 * 1024, "exact stdout limit was rejected");
    options.tasks.front().command[3] = "normal";
    const auto recovered = Engine{}.execute(options);
    require(recovered.success() && recovered.tasksRun == 0 && outputs(recovered, task.id)->identity == files->identity, "valid stdout output could not be recovered after failures");
    auto invalidRecipe = std::make_shared<GeneratedFilesTask>(*recipe); invalidRecipe->stdoutOutput = "undeclared";
    options.tasks.front().generation = invalidRecipe;
    const auto invalidName = Engine{}.execute(options);
    require(!invalidName.success() && invalidName.tasksRun == 0, "undeclared stdout destination executed a producer");
    options.tasks.front().generation = recipe;
    options.tasks.front().command.push_back("{output:0}");
    const auto duplicateWriter = Engine{}.execute(options);
    require(!duplicateWriter.success() && duplicateWriter.tasksRun == 0, "reserved stdout file was exposed to a second explicit writer");
  }
  void check(const ExecutionResult &result)
  {
    if (!result.success())
    {
      for (const auto &task : result.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
      for (const auto &diagnostic : result.diagnostics) std::cerr << diagnostic.title << '\n';
    }
    require(result.success(), "generated-file task execution failed");
  }
  void explicit_tool_search(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n");
    const auto tools = root / "tools with spaces"; fs::create_directories(tools);
#ifdef _WIN32
    const auto name = "declared-generator.exe";
#else
    const auto name = "declared-generator";
#endif
    fs::copy_file(self, tools / name);
    auto task = generator(root, self, "explicit-search");
    task.command.front() = name; task.environment.emplace_back("PATH", tools.string());
    Options options; options.tasks = {task};
    const auto found = Engine{}.execute(options); check(found);
    require(outputs(found, task.id)->observedInputs.front().resolvedPath == fs::canonical(tools / name),
        "generator search ignored its declared PATH");
    options.tasks.front().environment.back().second = (root / "missing-directory").string();
    const auto missing = Engine{}.execute(options);
    require(!missing.success() && !missing.taskResults.front().started,
        "missing declared tool fell back to a parent environment search");
  }

  void descendant_lifetime(const fs::path &root, const fs::path &self)
  {
#if defined(__linux__) || defined(__APPLE__)
    write(root / "input with spaces", "41\n");
    auto task = generator(root, self, "descendants", "background");
    task.environment.insert(task.environment.end(), {{"READY", (root / "ready").string()},
        {"RELEASE", (root / "release").string()}, {"DONE", (root / "done").string()}});
    Options options; options.tasks = {task};
    const auto result = Engine{}.execute(options);
    if (!result.success())
    {
      require(!outputs(result, task.id) && result.taskResults.front().started &&
          (!result.taskResults.front().evidenceComplete || !result.taskResults.front().captureComplete),
          "descendant lifetime fixture failed without detecting incomplete process ownership");
      return;
    }
    const auto files = outputs(result, task.id); require(static_cast<bool>(files), "successful descendant fixture has no result");
    const auto child = static_cast<pid_t>(std::stol(read(root / "ready")));
    const auto group = static_cast<pid_t>(result.taskResults.front().processId);
    const bool retained = ::getpgid(child) == group;
    write(root / "release", "release");
    if (retained)
    {
      const auto start = std::chrono::steady_clock::now();
      while (!fs::exists(root / "done") && std::chrono::steady_clock::now() - start < std::chrono::seconds{3})
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    require(!retained && read(files->directory / "nested/data.bin") == "41\n",
        "a process descendant outlived generation and could mutate an already published output");
#else
    (void)root; (void)self;
#endif
  }

  void incremental(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n");
    Options options; options.projectDir = root; options.jobs = 2; options.tasks = {generator(root, self, "first")};
    const auto first = Engine{}.execute(options); check(first);
    const auto original = outputs(first, "first"); require(original && read(original->directory / "nested/data.bin") == "41\n", "generated bytes are incorrect");
    const auto warm = Engine{}.execute(options); check(warm); require(warm.tasksRun == 0 && warm.tasksSkipped == 1, "unchanged generator executed again");
    options.useCache = false; const auto forced = Engine{}.execute(options); check(forced);
    require(forced.tasksRun == 1 && outputs(forced, "first")->directory == original->directory, "explicit cache bypass did not execute the generator");
    options.useCache = true;
    auto reordered = options;
    auto reorderedRecipe = std::make_shared<GeneratedFilesTask>(*reordered.tasks.front().generation);
    std::reverse(reorderedRecipe->outputs.begin(), reorderedRecipe->outputs.end()); reordered.tasks.front().generation = reorderedRecipe;
    reordered.tasks.front().command[3] = "{output:1}"; reordered.tasks.front().command[4] = "{output:0}";
    const auto sameSet = Engine{}.execute(reordered); check(sameSet);
    require(sameSet.tasksRun == 1 && outputs(sameSet, "first")->directory == original->directory,
        "reordered declarations changed the path of the same generated content set");
    const auto time = fs::last_write_time(root / "input with spaces");
    write(root / "input with spaces", "42\n"); fs::last_write_time(root / "input with spaces", time);
    const auto changed = Engine{}.execute(options); check(changed);
    require(changed.tasksRun == 1 && read(outputs(changed, "first")->directory / "nested/data.bin") == "42\n", "same-size restored-time input was ignored");
    write(root / "input with spaces", "41\n"); fs::last_write_time(root / "input with spaces", time);
    const auto restored = Engine{}.execute(options); check(restored);
    require(restored.tasksRun == 0 && outputs(restored, "first")->directory == original->directory, "A/B/A did not reuse verified generated data");
    options.tasks.front().commandHash = "configuration changed, output unchanged";
    const auto identical = Engine{}.execute(options); check(identical);
    require(identical.tasksRun == 1 && outputs(identical, "first")->directory == original->directory, "identical regenerated bytes changed their stable source path");
    write(original->directory / "nested/data.bin", "99\n");
    const auto repaired = Engine{}.execute(options); check(repaired);
    require(repaired.tasksRun == 1 && read(original->directory / "nested/data.bin") == "41\n", "corrupt derived output was accepted");
    fs::remove(original->directory / "header.hpp");
    const auto missing = Engine{}.execute(options); check(missing); require(missing.tasksRun == 1 && fs::exists(original->directory / "header.hpp"), "missing output was accepted");
    const auto before = read(original->directory / "header.hpp");
    for (const auto *mode : {"missing", "extra", "failure"})
    {
      options.tasks = {generator(root, self, "first", mode)};
      const auto failed = Engine{}.execute(options);
      require(!failed.success() && !outputs(failed, "first") && read(original->directory / "header.hpp") == before,
          "incomplete or failed generation certified/overwrote the old valid output set");
      if (std::string_view{mode} == "failure") require(failed.exitCode == 17, "generator exit status was lost");
      require(std::any_of(failed.diagnostics.begin(), failed.diagnostics.end(), [](const auto &finding) {
        return finding.identity == "engine.generated_files" && finding.category == vix::diagnostics::Category::build && !finding.primary;
      }), "generation failure lost its structured build diagnostic or invented a source location");
    }
    options.tasks = {generator(root, self, "first")}; check(Engine{}.execute(options));
    for (const auto &entry : fs::directory_iterator(root / "state/first/receipts")) write(entry.path(), "{\"schema\":42}");
    const auto badMetadata = Engine{}.execute(options); check(badMetadata);
    require(badMetadata.tasksRun == 1 && outputs(badMetadata, "first")->directory == original->directory,
        "invalid generation metadata was accepted or prevented safe regeneration");
    options.tasks.front().command.back() = "constant";
    const auto constant = Engine{}.execute(options); check(constant);
    const auto fixed = outputs(constant, "first")->directory;
    write(root / "input with spaces", "42\n");
    const auto sameOutput = Engine{}.execute(options); check(sameOutput);
    require(sameOutput.tasksRun == 1 && outputs(sameOutput, "first")->directory == fixed,
        "input invalidation with identical output changed the consumer source path");
    options.tasks.front().environment.emplace_back("CONFIGURATION", "changed");
    const auto environment = Engine{}.execute(options); check(environment);
    require(environment.tasksRun == 1 && outputs(environment, "first")->directory == fixed, "relevant environment change was ignored");
#ifdef __linux__
    const auto selectedTool = root / "generator executable";
    fs::copy_file(self, selectedTool); options.tasks.front().command.front() = selectedTool.string();
    const auto tool = Engine{}.execute(options); check(tool);
    { std::ofstream changedTool(selectedTool, std::ios::binary | std::ios::app); changedTool << 'x'; }
    const auto modifiedTool = Engine{}.execute(options); check(modifiedTool);
    require(modifiedTool.tasksRun == 1 && outputs(modifiedTool, "first")->directory == outputs(tool, "first")->directory,
        "changed executable bytes were trusted from a previous tool observation");
#endif
    write(root / "input with spaces", "41\n");
#ifndef _WIN32
    options.tasks = {generator(root, self, "permissions", "permissions")};
    fs::permissions(root / "input with spaces", fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
    const auto plain = Engine{}.execute(options); check(plain);
    fs::permissions(root / "input with spaces", fs::perms::owner_exec, fs::perm_options::add);
    const auto executableInput = Engine{}.execute(options); check(executableInput);
    require(executableInput.tasksRun == 1 && read(outputs(plain, "permissions")->directory / "nested/data.bin") == "plain" &&
        read(outputs(executableInput, "permissions")->directory / "nested/data.bin") == "executable", "significant input executable mode was ignored");
    fs::permissions(root / "input with spaces", fs::perms::owner_exec, fs::perm_options::remove);
#endif
    options.tasks = {generator(root, self, "first")};
    const auto tooLarge = root / "oversized"; write(tooLarge, ""); fs::resize_file(tooLarge, 64 * 1024 * 1024 + 1);
    auto recipe = std::make_shared<GeneratedFilesTask>(*options.tasks.front().generation); recipe->inputs = {{tooLarge}};
    options.tasks.front().generation = recipe;
    const auto refused = Engine{}.execute(options); require(!refused.success() && !refused.taskResults.front().started, "oversized source input started a generator");
#ifndef _WIN32
    // Aliases add locator identities, not additional copies of file contents.
    // The resource budget still rejects too much distinct resolved content.
    const auto aliased = root / "aliased input";
    write(aliased, ""); fs::resize_file(aliased, 22 * 1024 * 1024);
    fs::create_symlink(aliased.filename(), root / "first alias");
    fs::create_symlink(aliased.filename(), root / "second alias");
    options.tasks = {generator(root, self, "alias-budget")};
    auto aliases = std::make_shared<GeneratedFilesTask>(*options.tasks.front().generation);
    aliases->inputs.push_back({aliased}); aliases->inputs.push_back({root / "first alias"}); aliases->inputs.push_back({root / "second alias"});
    options.tasks.front().generation = aliases;
    const auto aliasBudget = Engine{}.execute(options); check(aliasBudget);
    const auto aliasWarm = Engine{}.execute(options); check(aliasWarm);
    require(aliasWarm.tasksRun == 0, "compatible alias observations did not reuse their verified generated result");
    const auto extra = root / "distinct input"; write(extra, ""); fs::resize_file(extra, 43 * 1024 * 1024);
    aliases->inputs.push_back({extra});
    const auto overBudget = Engine{}.execute(options);
    require(!overBudget.success() && !overBudget.taskResults.front().started, "alias accounting removed the distinct-content resource bound");
#endif
    require(!sha256_file_bounded(root / "input with spaces", 2) && sha256_file_bounded(root / "input with spaces", 3) == sha256_hex("41\n"),
        "bounded SHA stream accepted truncation or changed the digest");
  }
  void graph(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n");
    auto first = generator(root, self, "first"), second = generator(root, self, "second");
    auto recipe = std::make_shared<GeneratedFilesTask>(*second.generation);
    recipe->inputs = {{{}, "first", "nested/data.bin"}}; second.generation = recipe; second.deps = {"first"};
    Options options; options.jobs = 2; options.tasks = {second, first};
    const auto built = Engine{}.execute(options); check(built);
    require(read(outputs(built, "second")->directory / "nested/data.bin") == "41\n", "producer/consumer ordering lost the generated input");
    const auto warm = Engine{}.execute(options); check(warm); require(warm.tasksSkipped == 2 && warm.tasksRun == 0, "warm chain executed generators");
    const auto producer = outputs(built, "first");
    auto supplied = second;
    auto previous = std::make_shared<GeneratedFilesTask>(*supplied.generation);
    supplied.deps.clear(); previous->priorOutputs.emplace("first", producer); supplied.generation = previous;
    Options staged; staged.tasks = {supplied};
    const auto reusedStage = Engine{}.execute(staged); check(reusedStage);
    require(reusedStage.tasksRun == 0 && outputs(reusedStage, "second")->identity == outputs(built, "second")->identity,
        "prior verified producer outputs changed generation identity or required replaying a producer");
    const auto inconsistent = std::make_shared<GeneratedFileSet>(*producer); ++inconsistent->files.front().size;
    auto inconsistentRecipe = std::make_shared<GeneratedFilesTask>(*previous); inconsistentRecipe->priorOutputs["first"] = inconsistent;
    auto inconsistentOptions = staged; inconsistentOptions.tasks.front().generation = inconsistentRecipe;
    const auto inconsistentResult = Engine{}.execute(inconsistentOptions);
    require(!inconsistentResult.success() && !inconsistentResult.taskResults.front().started,
        "contradictory prior output metadata was accepted as verified content");
    write(producer->directory / "header.hpp", "corrupt order-only evidence");
    const auto contradictoryStage = Engine{}.execute(staged);
    require(!contradictoryStage.success() && !contradictoryStage.taskResults.front().started,
        "prior output evidence bypassed full producer-set verification");

    options.onEvent = [&](const Event &event) {
      if (event.kind == EventKind::TaskFinished && event.taskId == "first") write(producer->directory / "nested/data.bin", "99\n");
    };
    const auto mutated = Engine{}.execute(options);
    require(!mutated.success() && std::any_of(mutated.taskResults.begin(), mutated.taskResults.end(), [](const auto &task) {
      return task.taskId == "second" && !task.started && task.errorMessage.find("producer output changed") != std::string::npos;
    }), "consumer accepted a modified producer output as the published result");
    options.onEvent = {};
    check(Engine{}.execute(options));
    // The dependency is order-only, so it is not repeated in declared inputs.
    auto during = second; during.generation = generator(root, self, "unused").generation;
    during.command.back() = "mutate-dependency";
    during.environment.emplace_back("DEPENDENCY_FILE", (producer->directory / "header.hpp").string());
    options.tasks = {during, first};
    const auto changedDuring = Engine{}.execute(options);
    require(!changedDuring.success() && !outputs(changedDuring, "second") &&
        std::any_of(changedDuring.taskResults.begin(), changedDuring.taskResults.end(), [](const auto &task) {
          return task.taskId == "second" && task.started && task.exitCode == 0 &&
              task.errorMessage.find("changed during execution") != std::string::npos;
        }), "order-only generated dependency changed during execution but its consumer was certified");
    options.tasks = {second, first};
    options.tasks.front().deps.clear();
    require(!Engine{}.execute(options).success(), "generated input without a producer dependency was accepted");
    options.tasks = {second, first}; options.tasks.back().deps = {"second"};
    require(!Engine{}.execute(options).success(), "generator cycle was accepted");
    options.tasks = {first}; recipe = std::make_shared<GeneratedFilesTask>(*first.generation); recipe->outputs = {"data", "data/child"}; options.tasks.front().generation = recipe;
    require(!Engine{}.execute(options).success(), "overlapping declared outputs were accepted");
    recipe->outputs = {"Header.hpp", "header.hpp"};
    require(!Engine{}.execute(options).success(), "nonportable output name collision was accepted");
    options.tasks = {first}; recipe = std::make_shared<GeneratedFilesTask>(*first.generation);
    recipe->isolatedWorkingDirectory = true; recipe->workingSubdirectory = "private directory";
    options.tasks.front().generation = recipe; options.tasks.front().command.back() = "work";
    const auto workspace = Engine{}.execute(options); check(workspace);
    require(!fs::exists(root / "intermediate"), "generator working data contaminated the source directory");
    require(fs::is_empty(root / "state/first/staging"), "generator working data escaped operation cleanup");
#ifndef _WIN32
    const auto script = root / "unresolved interpreter";
    write(script, "#!/bin/sh\nexit 0\n"); fs::permissions(script, fs::perms::owner_exec, fs::perm_options::add);
    options.tasks = {first}; options.tasks.front().command.front() = script.string();
    const auto opaqueInterpreter = Engine{}.execute(options);
    require(!opaqueInterpreter.success() && !opaqueInterpreter.taskResults.front().started &&
        opaqueInterpreter.taskResults.front().errorMessage.find("explicitly selected interpreter") != std::string::npos,
        "script bytes were accepted as the complete identity of an implicit interpreter");
    write(script, "#!/bin/sh\nprintf '41\\n' > \"$1\"\nprintf 'header:41\\n' > \"$2\"\n");
    auto explicitInterpreter = generator(root, self, "explicit-interpreter");
    auto explicitRecipe = std::make_shared<GeneratedFilesTask>(*explicitInterpreter.generation);
    explicitRecipe->inputs = {{script}}; explicitInterpreter.generation = explicitRecipe;
    const auto shell = resolve_executable_on_path("sh"); require(shell.has_value(), "explicit interpreter control requires a shell fixture tool");
    explicitInterpreter.command = {shell->string(), "{input:0}", "{output:0}", "{output:1}"};
    options.tasks = {explicitInterpreter}; const auto interpreted = Engine{}.execute(options); check(interpreted);
    require(interpreted.tasksRun == 1 && read(outputs(interpreted, explicitInterpreter.id)->directory / "nested/data.bin") == "41\n",
        "explicit interpreter and declared script input did not execute correctly");
#endif
    options.tasks = {first}; options.taskExecutor = [](BuildTask &) { return BuildTaskResult{}; };
    require(!Engine{}.execute(options).success(), "custom executor certified generated files without owned process execution");
    BuildGraph legacy; require(legacy.add_task(first), "cannot construct adapter rejection fixture");
    require(legacy.fingerprint().empty(), "legacy graph fingerprint certified an unrepresented generation recipe");
    write(root / "saved-graph", "preserved graph");
    require(!legacy.save(root / "saved-graph") && read(root / "saved-graph") == "preserved graph", "legacy graph serialization silently discarded a generation recipe");
    const auto adapter = BuildGraphExecutor{BuildGraphExecutorOptions{}}.run_target(legacy);
    require(!adapter.success() && !adapter.usedNinja && adapter.reason.find("generation execution") != std::string::npos,
        "CMake graph adapter silently ignored or delegated native generation work");
  }
  void concurrent(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n");
    auto left = generator(root, self, "shared", "barrier"), right = left;
    left.timeout = std::chrono::seconds{5}; right.timeout = left.timeout;
    left.environment.insert(left.environment.end(), {{"READY", (root / "left").string()}, {"WAIT_FOR", (root / "right").string()}});
    right.environment.insert(right.environment.end(), {{"READY", (root / "right").string()}, {"WAIT_FOR", (root / "left").string()}});
    Options a, b; a.tasks = {left}; b.tasks = {right};
    auto pending = std::async(std::launch::async, [&] { return Engine{}.execute(a); });
    const auto second = Engine{}.execute(b); const auto first = pending.get(); check(first); check(second);
    require(first.tasksRun == 1 && second.tasksRun == 1 && outputs(first, "shared")->directory == outputs(second, "shared")->directory,
        "concurrent generation did not publish the same complete content set safely");
    fs::remove(root / "left"); fs::remove(root / "right");
    left.id = "left"; right.id = "right";
    auto recipe = std::make_shared<GeneratedFilesTask>(*left.generation); recipe->stateRoot = root / "state/left"; left.generation = recipe;
    recipe = std::make_shared<GeneratedFilesTask>(*right.generation); recipe->stateRoot = root / "state/right"; right.generation = recipe;
    a.tasks = {left, right}; a.jobs = 2;
    const auto parallel = Engine{}.execute(a); check(parallel);
    require(parallel.tasksRun == 2 && outputs(parallel, "left") && outputs(parallel, "right"), "independent generators did not run in parallel");
  }
  void changed_input_and_publication(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n"); Options options; options.tasks = {generator(root, self, "guarded")};
    const auto first = Engine{}.execute(options); check(first); const auto original = outputs(first, "guarded");
    options.tasks.front().command.back() = "mutate-input";
    const auto changed = Engine{}.execute(options);
    require(!changed.success() && changed.taskResults.front().errorMessage.find("changed during execution") != std::string::npos &&
        read(original->directory / "nested/data.bin") == "41\n", "input mutation certified stale generation data");
    options.tasks.front().command.back() = "block-receipt";
    options.tasks.front().environment.insert(options.tasks.front().environment.end(), {
        {"RECEIPT_DIRECTORY", (root / "state/guarded/receipts").string()}, {"BLOCK_ONCE", (root / "blocked-once").string()}});
    const auto failed = Engine{}.execute(options);
    require(!failed.success() && failed.taskResults.front().started && !outputs(failed, "guarded") &&
        fs::is_regular_file(root / "state/guarded/receipts"), "controlled publication failure was not reached or admitted incomplete metadata");
    fs::remove(root / "state/guarded/receipts");
    fs::rename(root / "state/guarded/receipts.saved", root / "state/guarded/receipts");
    const auto retried = Engine{}.execute(options); check(retried);
    require(retried.tasksRun == 1 && read(outputs(retried, "guarded")->directory / "nested/data.bin") == "42\n",
        "publication retry reused a result that was never certified");
    options.tasks.front().command.back() = "block-file";
    for (auto &[name, value] : options.tasks.front().environment)
      if (name == "BLOCK_ONCE") value = (root / "blocked-file-once").string();
    options.tasks.front().environment.emplace_back("BLOCKED_PATH", (root / "blocked-path").string());
    const auto blocked = Engine{}.execute(options);
    require(!blocked.success() && blocked.taskResults.front().started && blocked.taskResults.front().exitCode == 0 &&
        blocked.taskResults.front().errorMessage.find("cannot publish generated output receipt") != std::string::npos,
        "receipt publication failure was not distinguished from a successful generator process");
    const fs::path blockedPath{read(root / "blocked-path")};
    require(fs::is_directory(blockedPath) && fs::is_empty(blockedPath), "receipt publication fixture did not block its final rename");
    fs::remove(blockedPath);
    const auto recovered = Engine{}.execute(options); check(recovered);
    require(recovered.tasksRun == 1 && read(outputs(recovered, "guarded")->directory / "nested/data.bin") == "42\n",
        "failed receipt publication was incorrectly reused on retry");
#ifndef _WIN32
    options.tasks.front().command.back() = "symlink";
    const auto symlink = Engine{}.execute(options);
    require(!symlink.success() && !outputs(symlink, "guarded") && read(root / "input with spaces") == "42\n", "symlink output escaped the owned output policy");
#endif
  }
  void tool_observation_changes(const fs::path &root, const fs::path &self)
  {
#ifdef __linux__
    write(root / "input with spaces", "41\n");
    const auto tool = root / "selected generator"; fs::copy_file(self, tool);
    auto first = generator(root, tool, "first"), second = generator(root, tool, "second"); second.deps = {"first"};
    Options options; options.tasks = {second, first}; options.jobs = 2;
    options.onEvent = [&](const Event &event) {
      if (event.kind == EventKind::TaskFinished && event.taskId == "first")
      { std::ofstream changed(tool, std::ios::binary | std::ios::app); changed << 'x'; }
    };
    const auto built = Engine{}.execute(options); check(built);
    const auto before = outputs(built, "first"), after = outputs(built, "second");
    require(before && after && before->observedInputs.front().sha256 != after->observedInputs.front().sha256 &&
        after->observedInputs.front().sha256 == sha256_file(tool), "shared tool observations reused stale executable bytes after replacement");
#else
    (void)root; (void)self;
#endif
  }
  void interruption(const fs::path &root, const fs::path &self)
  {
    write(root / "input with spaces", "41\n");
    auto task = generator(root, self, "interrupted", "wait");
    task.environment.emplace_back("READY", (root / "ready").string()); task.timeout = std::chrono::milliseconds{150};
    Options options; options.tasks = {task};
    const auto timed = Engine{}.execute(options);
    require(!timed.success() && timed.taskResults.front().timedOut && !outputs(timed, task.id), "generator timeout published incomplete output");
    fs::remove(root / "ready");
    options.tasks.front().timeout = std::chrono::seconds{5}; std::atomic<bool> stop{false}; options.stopRequested = &stop;
    auto pending = std::async(std::launch::async, [&] { return Engine{}.execute(options); });
    const auto start = std::chrono::steady_clock::now();
    while (!fs::exists(root / "ready") && std::chrono::steady_clock::now() - start < std::chrono::seconds{3})
    { if (pending.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready) break; std::this_thread::sleep_for(std::chrono::milliseconds{1}); }
    const bool reached = fs::exists(root / "ready"); stop.store(true); const auto cancelled = pending.get();
    require(reached && cancelled.status == ExecutionStatus::Cancelled && !outputs(cancelled, task.id), "running generation was not cancelled safely");
    options.stopRequested = nullptr; options.tasks = {generator(root, self, "interrupted")};
    check(Engine{}.execute(options));
    require(fs::is_empty(root / "state/interrupted/staging"), "failed generation leaked its owned staging data");
  }
}
int main()
{
  require(parse_generated_argument("{input:0}")->kind == GeneratedArgumentKind::input &&
      parse_generated_argument("{output:1}")->index == 1 && parse_generated_argument("literal {input:0}")->kind == GeneratedArgumentKind::literal,
      "whole-argument binding grammar changed literal data");
  for (const auto *argument : {"{input:}", "{output:-1}", "{input:0", "{output:999999999999999999999999999999999999999999}"})
    require(!parse_generated_argument(argument), "malformed or overflowing argument binding was accepted");
  Root root; const fs::path self{VIX_ENGINE_TEST_GENERATOR};
  stdout_output(root.path / "stdout", self);
  explicit_tool_search(root.path / "search", self);
  descendant_lifetime(root.path / "descendants", self);
  incremental(root.path / "incremental", self);
  graph(root.path / "graph", self);
  interruption(root.path / "interruption", self);
  concurrent(root.path / "concurrent", self);
  changed_input_and_publication(root.path / "publication", self);
  tool_observation_changes(root.path / "tool-observation", self);
}
