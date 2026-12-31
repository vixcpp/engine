#include <vix/engine/Engine.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/Env.hpp>
#include "../src/IncludeNamespace.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace d = n::detail;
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
        const auto next = fs::temp_directory_path() / ("vix include namespace " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot claim include namespace fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  struct Environment
  {
    std::string name; std::optional<std::string> previous;
    Environment(std::string key, std::string value) : name(std::move(key))
    {
      if (const auto old = vix::env::get(name)) previous = old.value();
      require(vix::env::set(name, value).ok(), "cannot configure namespace environment fixture");
    }
    ~Environment() { if (previous) (void)vix::env::set(name, *previous); else (void)vix::env::unset(name); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "namespace fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "include namespace build failed");
  }
  std::string identity(const fs::path &root, const n::NativeIncludeNamespacePolicy &policy)
  {
    InputFingerprintSession input; d::IncludeNamespaceSession names(policy, input);
    const auto result = names.identity(root);
    if (!result) std::cerr << names.issue() << '\n';
    require(result.has_value(), "namespace observation failed"); return *result;
  }
  bool compiled(const NativeBuildResult &result)
  { return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }); }
  void run(const NativeBuildResult &result, int expected)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [](const auto &item) { return item.target == "app"; });
    require(found != result.plan.artifacts.end(), "namespace executable missing");
    process::Command command; command.argv = {found->path.string()}; const auto actual = process::execute(command);
    require(actual.started && actual.exitCode == expected, "native artifact does not match current include lookup state");
  }
  void primitives()
  {
    Root root;
    write(root.path / "nested/header.hpp", "41\n");
    write(root.path / ".vix/cache/state", "private\n");
    n::NativeIncludeNamespacePolicy policy;
    policy.sourceRoots.insert(root.path); policy.excludedDirectories.insert(root.path / ".vix");
    const auto initial = identity(root.path, policy);
    const auto modified = fs::last_write_time(root.path / "nested");
    write(root.path / "nested/priority.hpp", "42\n");
    fs::last_write_time(root.path / "nested", modified);
    require(identity(root.path, policy) != initial, "restored directory time hid a new nested name");
    fs::remove(root.path / "nested/priority.hpp");
    require(identity(root.path, policy) == initial, "namespace identity included irrelevant timestamps or inode identities");
    write(root.path / "nested/header.hpp", "42\n");
    require(identity(root.path, policy) == initial, "namespace observation duplicated header byte fingerprinting");
    write(root.path / ".vix/cache/another", "private state\n");
    require(identity(root.path, policy) == initial, "owned cache publication contaminated source identity");
    const auto permissions = fs::status(root.path / "nested/header.hpp").permissions();
    fs::permissions(root.path / "nested/header.hpp", fs::perms::none);
    require(identity(root.path, policy) != initial, "header lookup permission change was ignored");
    fs::permissions(root.path / "nested/header.hpp", permissions);
    fs::create_directory(root.path / "links");
    fs::create_directory_symlink(root.path, root.path / "links/back");
    const auto cyclic = identity(root.path, policy);
    require(cyclic == identity(root.path, policy), "directory symlink graph was not finite or deterministic");
    Root external;
    fs::create_symlink(external.path / "missing.hpp", root.path / "dangling.hpp");
    const auto missing = identity(root.path, policy);
    write(external.path / "missing.hpp", "");
    require(identity(root.path, policy) != missing, "a newly available symlink target did not change header lookup identity");
    const auto generated = root.path / ".vix/generated";
    write(generated / "value.hpp", "value\n");
    policy.generatedDirectories.insert(generated);
    (void)identity(generated, policy);
    InputFingerprintSession input;
    d::IncludeNamespaceSession protectedState(policy, input);
    require(!protectedState.identity(root.path / ".vix/cache") && protectedState.issue().find("private build state") != std::string::npos,
        "undeclared build-state inputs were admitted as source namespaces");
    for (const auto limits : {d::IncludeNamespaceLimits{0, 65536, 64 * 1024 * 1024},
        d::IncludeNamespaceLimits{1024, 1, 64 * 1024 * 1024}, d::IncludeNamespaceLimits{1024, 1024, 32}})
    {
      InputFingerprintSession limitedInput;
      d::IncludeNamespaceSession limited(policy, limitedInput, limits);
      require(!limited.identity(root.path) && limited.issue().find("budget") != std::string::npos, "namespace resource limit did not fail closed");
    }
    InputFingerprintSession fileInput;
    d::IncludeNamespaceSession observed(policy, fileInput);
    require(observed.identity(root.path).has_value() && observed.observe_files({root.path}), "cold compiler observations failed");
    const auto files = observed.release_file_observations();
    const auto directories = observed.release_directory_observations();
    const auto file = root.path / "nested/header.hpp";
    const auto previous = fs::last_write_time(file);
    write(file, "43\n"); fs::last_write_time(file, previous);
    InputFingerprintSession fresh;
    require(files->contains(file) && fresh.file_observation_identity(file) != files->at(file), "restored file timestamp hid an in-flight byte mutation");
    require(std::all_of(directories->begin(), directories->end(), [&](const auto &item) {
      return fresh.file_observation_identity(item.first, !vix::engine::detail::is_native_file_binding_identity(item.second)) == item.second;
    }), "a regular file byte change was confused with a directory name change");
  }
  void project(bool nested, bool probeOnly)
  {
    Root root;
    const auto relative = nested ? fs::path{"nested/value.hpp"} : fs::path{"value.hpp"};
    const auto priority = root.path / "priority" / relative;
    const auto fallback = root.path / "fallback" / relative;
    fs::create_directories(priority.parent_path()); fs::create_directories(fallback.parent_path());
    if (!probeOnly) write(fallback, "#pragma once\ninline constexpr int value=41;\n");
    const auto include = relative.generic_string();
    const auto source = probeOnly ? "#if __has_include(<" + include + ">)\ninline constexpr int value=42;\n#else\ninline constexpr int value=41;\n#endif\n" : "#include <" + include + ">\n";
    write(root.path / "main.cpp", source + "int other();int main(){return value==other()?value:99;}\n");
    write(root.path / "other.cpp", source + "int other(){return value;}\n");
    write(root.path / "vix.toml", "format=2\n[project]\nname='include-names'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp','other.cpp']\nincludes={private=['priority','fallback']}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.target = "app";
    request.profile = "release"; request.jobs = 2;
    Engine engine;
    const auto dependencyClosure = [](const NativeBuildResult &result) {
      std::map<fs::path, std::vector<fs::path>> closure;
      for (const auto &publication : result.plan.publications)
        if (publication.compileObject)
        {
          std::vector<fs::path> dependencies;
          require(dependency_file_matches(publication.finalDependencyFile, publication.source, publication.finalPath, dependencies), "fixture lacks actual compiler dependency evidence");
          closure.emplace(publication.source, std::move(dependencies));
        }
      return closure;
    };
    const auto first = engine.build(request); check(first); run(first, 41);
    const auto initialDependencies = dependencyClosure(first);
    require(first.plan.inputSnapshot.includeNamespaces.size() == 3, "shared translation units duplicated namespace root observations");
    const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged namespace repeated compilation or linkage");
    require(warm.plan.includeNamespaceFileObservations && warm.plan.includeNamespaceFileObservations->empty(), "warm namespace validation added unnecessary header metadata snapshots");
    const auto rootTime = fs::last_write_time(root.path / "priority");
    const auto nestedTime = fs::last_write_time(priority.parent_path());
    write(priority, "#pragma once\ninline constexpr int value=42;\n");
    fs::last_write_time(priority.parent_path(), nestedTime); fs::last_write_time(root.path / "priority", rootTime);
    const auto added = engine.build(request); check(added); run(added, 42);
    const bool sameClosure = initialDependencies == dependencyClosure(added);
    if (!probeOnly)
    {
      const auto fileTime = fs::last_write_time(priority);
      write(priority, "#pragma once\ninline constexpr int value=41;\n"); fs::last_write_time(priority, fileTime);
      const auto contentChanged = engine.build(request); check(contentChanged); run(contentChanged, 41);
      write(priority, "#pragma once\ninline constexpr int value=42;\n"); fs::last_write_time(priority, fileTime);
      const auto objectRestored = engine.build(request); check(objectRestored); run(objectRestored, 42);
      require(!compiled(objectRestored), "restoring cached header bytes unnecessarily recompiled valid objects");
    }
    fs::remove(priority);
    fs::last_write_time(priority.parent_path(), nestedTime); fs::last_write_time(root.path / "priority", rootTime);
    const auto restored = engine.build(request); check(restored); run(restored, 41);
    // Clang records a successful __has_include probe in its .d file; GCC
    // does not. Exact-key restoration can only reuse the same dependency closure.
    if (probeOnly && sameClosure)
      require(!compiled(restored), "restoring a verified namespace failed to reuse cached objects with the same dependency closure");
    const auto unchanged = engine.build(request); check(unchanged); require(unchanged.execution.tasksRun == 0, "restored namespace did not become up to date");
    // A namespace mutation after planning must fail before an obsolete object
    // or successful-link record is admitted, even if its directory time returns.
    const auto planned = engine.build(request); check(planned);
    write(priority, "#pragma once\ninline constexpr int value=42;\n"); fs::last_write_time(priority.parent_path(), nestedTime);
    const auto rejected = engine.execute_native_plan(planned.plan, {});
    require(!rejected.success() && rejected.diagnostic.find("include") != std::string::npos, "a stale prepared namespace was accepted for artifact reuse");
    const auto retry = engine.build(request); check(retry); run(retry, 42);
  }
  void projected_output()
  {
    Root root, state;
    write(root.path / "main.cpp", "int main(){return 41;}\n");
    NativeBuildRequest request; request.projectRoot = root.path; request.stateDirectory = state.path;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    n::NativeProject model; model.format = 2; model.name = "projected-output";
    n::NativeTarget target; target.name = "app"; target.sources = {"main.cpp"}; model.targets.push_back(target);
    request.sourceProject = model; request.target = "app";
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    request.outputPath = root.path / "owned object.o";
    Engine engine;
    const auto first = engine.build(request); check(first);
    const auto warm = engine.build(request); check(warm);
    require(warm.execution.tasksRun == 0, "owned output publication contaminated source namespace identity");
  }
  void environment(std::string key, bool c)
  {
    Root root, headers;
    const auto priority = headers.path / "priority", fallback = headers.path / "fallback";
    fs::create_directory(priority); fs::create_directory(fallback);
    write(fallback / "vix_namespace_env.hpp", "#define VALUE 41\n");
    write(root.path / (c ? "main.c" : "main.cpp"), "#include <vix_namespace_env.hpp>\nint main(void){return VALUE;}\n");
    write(root.path / "vix.toml", std::string{"format=2\n[project]\nname='environment-includes'\n[[targets]]\nname='app'\nkind='executable'\nsources=['"} + (c ? "main.c" : "main.cpp") + "']\n");
    Environment clearCpath("CPATH", ""), clearC("C_INCLUDE_PATH", ""), clearCxx("CPLUS_INCLUDE_PATH", "");
    Environment selected(std::move(key), priority.string() + ":" + fallback.string());
    NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.target = "app"; request.profile = "release";
    Engine engine;
    const auto initial = engine.build(request); check(initial); run(initial, 41);
    const auto old = fs::last_write_time(priority);
    write(priority / "vix_namespace_env.hpp", "#define VALUE 42\n"); fs::last_write_time(priority, old);
    const auto changed = engine.build(request); check(changed); run(changed, 42);
    const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged environment namespace repeated build work");
  }
}
int main()
{
  Environment cpath("CPATH", ""), cInclude("C_INCLUDE_PATH", ""), cxxInclude("CPLUS_INCLUDE_PATH", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
  primitives();
  project(false, false);
  project(true, false);
  project(true, true);
  projected_output();
  environment("CPATH", false);
  environment("CPLUS_INCLUDE_PATH", false);
  environment("C_INCLUDE_PATH", true);
  std::cout << "native include namespace tests passed\n";
}
