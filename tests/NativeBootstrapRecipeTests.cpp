#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBootstrapRecipe.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#ifndef VIX_ENGINE_TEST_COMPILER
#define VIX_ENGINE_TEST_COMPILER ""
#endif
#ifndef VIX_ENGINE_TEST_C_COMPILER
#define VIX_ENGINE_TEST_C_COMPILER ""
#endif

namespace
{
  namespace fs = std::filesystem;
  namespace b = vix::engine::bootstrap;
  unsigned checks = 0;
  void require(bool condition, std::string_view message)
  { ++checks; if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  void write(const fs::path &path, std::string_view bytes)
  {
    std::ofstream stream(path, std::ios::binary); stream << bytes; stream.close();
    require(static_cast<bool>(stream), "cannot write native recipe fixture source");
  }
}

int main(int argc, char **argv)
{
  require(argc == 1 || argc == 4, "expected CXX CC AUTHORIZED-TOOL-ROOT, or configured test compilers");
  const std::string compiler = argc == 4 ? argv[1] : VIX_ENGINE_TEST_COMPILER;
  const std::string cCompiler = argc == 4 ? argv[2] : VIX_ENGINE_TEST_C_COMPILER;
  const auto toolRoot = b::path_from_utf8(argc == 4 ? argv[3] : "/usr");
  require(!compiler.empty() && !cCompiler.empty(), "native recipe fixture compilers are not configured");
  vix::engine::native::detail::CompilerToolQueryDirectory owner;
  require(!owner.path.empty(), "cannot own isolated native recipe fixture");
  const auto source = owner.path / b::path_from_utf8("native source @ \xCE\xA9");
  const auto state = owner.path / "native-state";
  fs::create_directory(source); fs::create_directory(source / "usr");
  auto header = source / "usr/value.h";
  std::string include = "value.h";
#ifndef _WIN32
  fs::create_directories(source / "usr/else/nested");
  fs::create_directory_symlink("else/nested", source / "usr/alias");
  // Lexically erasing alias/.. would select this different valid header.
  write(header, "#define VALUE 99\n");
  header = source / "usr/else/value.h"; include = "alias/../value.h";
#endif
  write(source / "vix.toml", "format=2\n[project]\nname=\"recipe-fixture\"\nc-standard=\"c17\"\ncxx-standard=\"c++20\"\n"
      "[[targets]]\nname=\"core\"\nkind=\"static\"\nsources=[\"core.c\"]\nincludes={public=[\"usr\"]}\n"
      "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"core\"]}\n");
  write(header, "#define VALUE 41\n");
  write(source / "core.c", "#include \"" + include + "\"\nint core(void){return VALUE;}\n");
  write(source / "main.cpp", "#include <string>\nextern \"C\" int core(void);\nint main(){std::string text=\"vix\";return text.empty()?1:core();}\n");
  vix::engine::NativeBuildRequest request;
  request.projectRoot = source; request.stateDirectory = state; request.target = "app";
  request.compiler = compiler; request.cCompiler = cCompiler; request.profile = "release"; request.jobs = 1;
  const auto cold = vix::engine::Engine{}.build(request);
  require(cold.success(), cold.diagnostic);
  std::vector<b::RecipeRoot> roots{{"system", toolRoot}};
  for (const auto &command : {compiler, cCompiler})
  {
    const auto selected = fs::absolute(b::path_from_utf8(command));
    const auto relative = selected.lexically_relative(toolRoot);
    if (relative.empty() || *relative.begin() == "..")
    {
      const auto root = selected.parent_path().parent_path();
      if (std::none_of(roots.begin(), roots.end(), [&](const auto &existing) { return existing.directory == root; }))
        roots.push_back({"compiler-" + std::to_string(roots.size()), root});
    }
  }
  const auto exported = b::export_native_recipe(cold, roots, "local-mixed-c17-cxx20-release");
  require(exported.recipe.has_value(), exported.issue);
  const auto &recipe = *exported.recipe;
  require(recipe.steps.size() == cold.plan.tasks.size(), "recipe did not retain the actual native graph");
  require(std::all_of(recipe.probes.begin(), recipe.probes.end(), [](const auto &probe) {
    return std::find(probe.step.environment.begin(), probe.step.environment.end(), std::pair<std::string, std::string>{"LC_ALL", "C"}) != probe.step.environment.end();
  }), "compiler evidence queries did not preserve the common C-locale policy");
  require(std::all_of(recipe.steps.begin(), recipe.steps.end(), [](const auto &step) { return step.environment.empty(); }),
      "compiler evidence locale leaked into the actual build commands");
  require(std::count_if(recipe.probes.begin(), recipe.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::make_dependencies;
  }) == 2, "recipe lacks one dependency probe per actual compiler task");
  require(std::count_if(recipe.probes.begin(), recipe.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::native_inputs;
  }) == 3, "recipe did not retain C/C++ execution-tool and final runtime observations");
  std::string issue;
  const auto encoded = b::encode_recipe(recipe, issue);
  require(encoded.has_value(), issue);
  require(encoded->find(b::path_to_utf8(source)) == encoded->npos, "recipe leaked the producer's source location");
  require(encoded->find(b::path_to_utf8(state)) == encoded->npos, "recipe leaked the producer's build location");
  require(encoded->find("/usr/bin/") == encoded->npos, "recipe retained an absolute producer tool path");
  std::atomic<bool> stop{true}; b::LaunchOptions cancelled; cancelled.stopRequested = &stop;
  const auto stopped = b::export_native_recipe(cold, roots, "cancelled", cancelled);
  require(!stopped.recipe && stopped.cancelled, "recipe export lost its structured cancellation result");
  require(std::any_of(recipe.steps.begin(), recipe.steps.end(), [](const auto &step) {
    return std::find(step.arguments.begin(), step.arguments.end(), "@source@/usr") != step.arguments.end();
  }), "source directory named usr was rewritten as a system tool root");
  const auto destination = owner.path / "published.recipe";
  const auto published = b::publish_native_recipe(cold, roots, recipe.variant, destination);
  require(published.recipe && published.output == destination, published.issue);
  const auto retained = b::read_recipe(destination);
  require(retained.recipe && b::encode_recipe(*retained.recipe, issue) == encoded, "published recipe changed the qualified graph");
  const auto publishedTime = fs::last_write_time(destination);
  const auto repeated = b::publish_native_recipe(cold, roots, recipe.variant, destination);
  require(repeated.recipe && fs::last_write_time(destination) == publishedTime, "identical recipe publication rewrote its contents");
  const auto contamination = b::publish_native_recipe(cold, roots, recipe.variant, source / "bootstrap.recipe");
  require(!contamination.recipe && contamination.issue.find("outside its immutable source tree") != contamination.issue.npos &&
      !fs::exists(source / "bootstrap.recipe"), "recipe publication contaminated its immutable source namespace");
  require(!b::export_native_recipe(cold, {}, "invalid").recipe, "recipe export accepted no explicit local roots");
  require(!b::export_native_recipe(cold, {{"system", source}}, "invalid").recipe, "recipe export accepted its source as a mutable tool root");
  const auto warm = vix::engine::Engine{}.build(request);
  require(warm.success() && warm.execution.tasksRun == 0, "unchanged native fixture performed new work");
  const auto partial = b::export_native_recipe(warm, roots, "invalid-warm");
  require(!partial.recipe && partial.issue.find("complete successful cold") != partial.issue.npos,
      "incomplete warm task graph was accepted as a complete recipe");
  const auto relocated = owner.path / b::path_from_utf8("relocated @ \xC3\xA9");
  fs::copy(source, relocated, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
  const auto relocatedHeader = relocated / header.lexically_relative(source);
  fs::rename(source, owner.path / "held-original");
  auto localRecipe = recipe;
  // The selected machine tools/runtime must be observed locally; retaining
  // only preparation-time filenames is insufficient when driver selection
  // changes. Keep declared executables, then require fresh native observers
  // to discover the rest of this compatible toolchain's actual closure.
  std::vector<std::string> executableInputs;
  for (const auto &step : recipe.steps) executableInputs.push_back(step.arguments.front());
  for (const auto &probe : recipe.probes)
  {
    executableInputs.push_back(probe.step.arguments.front());
    if (probe.nativeInputs) executableInputs.push_back(probe.nativeInputs->compiler);
  }
  std::erase_if(localRecipe.localInputs, [&](const auto &input) {
    return std::find(executableInputs.begin(), executableInputs.end(), input) == executableInputs.end();
  });
  localRecipe.localDirectories.clear();
  require(localRecipe.localInputs.size() < recipe.localInputs.size(), "native observer fixture retained all producer-selected runtime files");
  const auto local = b::resolve_recipe(localRecipe, relocated, owner.path / "resolved", roots);
  require(local.plan.has_value(), local.issue);
  require(std::any_of(local.plan->inputs.begin(), local.plan->inputs.end(), [](const auto &input) {
    return input.path.ends_with("/libc.so.6");
  }), "local native observers did not retain the actual selected Linux C runtime");
  require(local.plan->format == 2 && !local.plan->lookupDirectories.empty(), "local runtime lookup permissions were not retained");
  auto incompatible = localRecipe;
  const auto nativeProbe = std::find_if(incompatible.probes.begin(), incompatible.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::native_inputs;
  });
  require(nativeProbe != incompatible.probes.end(), "missing typed native probe");
  nativeProbe->nativeInputs->compilerTarget = "incompatible-target";
  const auto rejectedContext = b::resolve_recipe(incompatible, relocated, owner.path / "incompatible-context", roots);
  require(!rejectedContext.plan && rejectedContext.issue.find("compatibility context") != rejectedContext.issue.npos &&
      rejectedContext.planFile.empty(), "different native compiler compatibility context was certified");
  const auto built = b::launch(*local.plan, relocated, owner.path / "built");
  require(built.succeeded && built.artifacts.size() == cold.plan.artifacts.size(), built.issue);
  const auto executable = std::find_if(built.artifacts.begin(), built.artifacts.end(), [](const auto &path) {
    return path.filename() == "app" || path.filename() == "app.exe";
  });
  require(executable != built.artifacts.end(), "native recipe did not produce its executable");
  vix::engine::process::Command run;
  run.argv = {b::path_to_utf8(*executable)}; run.workingDirectory = built.operation;
  const auto ran = vix::engine::process::execute(run);
  require(ran.started && ran.exitCode == 41, "relocated native recipe produced an incorrect program");
  require(!fs::exists(relocated / ".vix"), "bootstrap recipe mutated relocated source storage");
  const auto headerTime = fs::last_write_time(relocatedHeader);
  write(relocatedHeader, "#define VALUE 42\n"); fs::last_write_time(relocatedHeader, headerTime);
  const auto stale = b::resolve_recipe(recipe, relocated, owner.path / "stale", roots);
  require(!stale.plan && stale.issue.find("input identity mismatch") != stale.issue.npos, "stale recipe accepted changed equal-size source bytes");
  require(stale.planFile.empty(), "stale source recipe published a local plan");
  std::cout << checks << " Engine-generated native recipe checks passed; relocated mixed C/C++ artifact returned 41\n";
}
