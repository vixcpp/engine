#include <vix/engine/Engine.hpp>
#include <vix/engine/BuildGraph.hpp>
#include <vix/engine/BuildGraphExecutor.hpp>
#include <vix/engine/ContentHash.hpp>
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
int main(int argc, char **argv)
{
  if (argc > 1 && std::string_view{argv[1]} == "--produce")
  {
    if (argc != 7 || std::string_view{argv[5]} != "literal argument with spaces" || vix::env::get_or("EXPECTED") != "literal value") return 18;
    const std::string_view mode{argv[6]};
    if (mode == "wait" || mode == "barrier")
    {
      const fs::path marker{vix::env::get_or("READY")};
      write(fs::path{marker.string() + ".pending"}, "ready"); fs::rename(fs::path{marker.string() + ".pending"}, marker);
      if (mode == "wait") { std::this_thread::sleep_for(std::chrono::seconds{10}); return 0; }
      const auto start = std::chrono::steady_clock::now();
      while (!fs::exists(vix::env::get_or("WAIT_FOR")))
      { if (std::chrono::steady_clock::now() - start > std::chrono::seconds{3}) return 19; std::this_thread::sleep_for(std::chrono::milliseconds{1}); }
    }
    auto bytes = mode == "constant" ? std::string{"constant\n"} : read(argv[2]);
    if (mode == "permissions") bytes = (fs::status(argv[2]).permissions() & fs::perms::owner_exec) != fs::perms::none ? "executable" : "plain";
    write(argv[3], bytes);
    if (mode != "missing") write(argv[4], "header:" + bytes);
    if (mode == "extra") write(fs::path{argv[4]}.parent_path() / "undeclared", "unexpected");
    if (mode == "mutate-input") write(argv[2], "42\n");
    if (mode == "mutate-dependency") write(vix::env::get_or("DEPENDENCY_FILE"), "changed after preparation");
    if (mode == "work") write(fs::current_path() / "intermediate", "private work data");
    if (mode == "block-receipt" && !fs::exists(vix::env::get_or("BLOCK_ONCE")))
    {
      const fs::path receipts{vix::env::get_or("RECEIPT_DIRECTORY")};
      write(vix::env::get_or("BLOCK_ONCE"), "blocked");
      fs::rename(receipts, fs::path{receipts.string() + ".saved"}); write(receipts, "not a directory");
    }
    if (mode == "block-file" && !fs::exists(vix::env::get_or("BLOCK_ONCE")))
    {
      const auto stage = fs::path{argv[4]}.parent_path().parent_path();
      const auto key = stage.filename().string().substr(0, 64);
      const auto blockedPath = fs::path{vix::env::get_or("RECEIPT_DIRECTORY")} / (key + ".json");
      fs::create_directory(blockedPath); write(vix::env::get_or("BLOCKED_PATH"), blockedPath.string());
      write(vix::env::get_or("BLOCK_ONCE"), "blocked");
    }
#ifndef _WIN32
    if (mode == "symlink") { fs::remove(argv[3]); fs::create_symlink(argv[2], argv[3]); }
#endif
#if defined(__linux__) || defined(__APPLE__)
    if (mode == "background")
    {
      const int file = ::open(argv[3], O_WRONLY);
      if (file < 0) return 20;
      const auto child = ::fork();
      if (child < 0) { ::close(file); return 21; }
      if (child == 0)
      {
        ::close(STDIN_FILENO); ::close(STDOUT_FILENO); ::close(STDERR_FILENO);
        const fs::path marker{vix::env::get_or("READY")};
        const auto pending = fs::path{marker.string() + ".pending"};
        write(pending, std::to_string(::getpid())); fs::rename(pending, marker);
        const auto start = std::chrono::steady_clock::now();
        while (!fs::exists(vix::env::get_or("RELEASE")) && std::chrono::steady_clock::now() - start < std::chrono::seconds{5})
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        if (fs::exists(vix::env::get_or("RELEASE")))
        {
          if (::pwrite(file, "99\n", 3, 0) != 3) ::_exit(23);
          write(vix::env::get_or("DONE"), "changed published output");
        }
        ::close(file); ::_exit(0);
      }
      ::close(file);
      const auto start = std::chrono::steady_clock::now();
      while (!fs::exists(vix::env::get_or("READY")) && std::chrono::steady_clock::now() - start < std::chrono::seconds{3})
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      if (!fs::exists(vix::env::get_or("READY"))) return 22;
    }
#endif
    return mode == "failure" ? 17 : 0;
  }
  require(parse_generated_argument("{input:0}")->kind == GeneratedArgumentKind::input &&
      parse_generated_argument("{output:1}")->index == 1 && parse_generated_argument("literal {input:0}")->kind == GeneratedArgumentKind::literal,
      "whole-argument binding grammar changed literal data");
  for (const auto *argument : {"{input:}", "{output:-1}", "{input:0", "{output:999999999999999999999999999999999999999999}"})
    require(!parse_generated_argument(argument), "malformed or overflowing argument binding was accepted");
  Root root; const auto self = fs::absolute(argv[0]);
  explicit_tool_search(root.path / "search", self);
  descendant_lifetime(root.path / "descendants", self);
  incremental(root.path / "incremental", self);
  graph(root.path / "graph", self);
  interruption(root.path / "interruption", self);
  concurrent(root.path / "concurrent", self);
  changed_input_and_publication(root.path / "publication", self);
  tool_observation_changes(root.path / "tool-observation", self);
}
