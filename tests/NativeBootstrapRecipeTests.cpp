#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBootstrapRecipe.hpp>
#include <vix/engine/NativeBootstrapEntry.hpp>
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
  void windows_transcript_contract()
  {
    // Code-generation admission only: these paths do not exist, no MSVC tool
    // or PowerShell is executed, and this is not Windows qualification.
    b::Recipe recipe;
    recipe.host = "windows-x86_64"; recipe.variant = "windows-render-fixture-only";
    recipe.roots = {"tools", "sdk"};
    recipe.sourceInputs = {{"@source@/not on disk.cpp", vix::engine::sha256_hex("fixture")}};
    recipe.localInputs = {"@root:tools@/cl.exe", "@root:tools@/link.exe"};
    b::Step compile;
    compile.id = "compile"; compile.directory = "@source@"; compile.msvcArgumentFile = true; compile.machineOutput = true;
    compile.arguments = {recipe.localInputs.front(), "/c", "/Fo@build@/objects/main.obj", "/sourceDependencies",
        "@build@/objects/main.json", "/Tp@source@/not on disk.cpp", "/DUSER=\"'$(unexpected) @@source@@ \xCE\xA9'\""};
    compile.outputs = {"objects/main.obj", "objects/main.json"};
    compile.inheritEnvironment = false; compile.environment = {{"VIX_FIXTURE", "literal ' @@data"}};
    b::Step link;
    link.id = "link"; link.directory = "@source@"; link.dependencies = {compile.id};
    link.msvcArgumentFile = true; link.machineOutput = true; link.linkImage = true;
    link.arguments = {recipe.localInputs.back(), "@build@/objects/main.obj", "/OUT:@build@/app.exe"};
    link.outputs = {"app.exe"}; recipe.steps = {compile, link}; recipe.artifacts = {"app.exe"};
    b::RecipeProbe probe;
    probe.step.id = "query"; probe.step.arguments = {recipe.localInputs.front(), "/?"};
    probe.step.directory = "@source@"; probe.step.outputs = {"query/version"};
    probe.expected = vix::engine::sha256_hex("compiler fixture evidence"); recipe.probes = {probe};
    const auto rendered = b::render_stage0_entrypoint(recipe, "app.exe");
    require(rendered.recipe.has_value(), rendered.issue);
    require(rendered.dialect == b::Stage0Dialect::windows_powershell && rendered.posixShell.empty() &&
        rendered.document() == rendered.windowsPowerShell, "Windows transcript did not retain its explicit dialect");
    require(rendered.document().starts_with("\xef\xbb\xbf#requires -Version 5.1"), "Windows script lost its explicit UTF-8 BOM/host contract");
    require(rendered.document().find("GetFinalPathNameByHandleW") != std::string_view::npos &&
        rendered.document().find("CreateFileW") != std::string_view::npos,
        "Windows transcript fell back to lexical path isolation");
    require(rendered.document().find("WriteAllText($response, $body, [Text.UTF8Encoding]::new($true))") != std::string_view::npos &&
        rendered.document().find("& $tool ('@' + $response)") != std::string_view::npos,
        "Windows transcript lost its single-argument Unicode response transport");
    require(rendered.document().find("Invoke-Expression") == std::string_view::npos &&
        rendered.document().find("Set-ExecutionPolicy") == std::string_view::npos &&
        rendered.document().find("Add-Type -") == std::string_view::npos,
        "Windows transcript introduced shell evaluation, policy changes or a C# compiler");
    require(rendered.document().find("literal '' @data") != std::string_view::npos,
        "PowerShell environment data did not preserve apostrophes and literal root markers");
    require(rendered.document().find(".bootstrap-complete") == std::string_view::npos,
        "provisional Windows transcript could publish successful bootstrap evidence");
    auto bad = recipe; bad.steps.front().msvcArgumentFile = false;
    require(!b::render_stage0_entrypoint(bad, "app.exe").recipe, "Windows accepted unqualified native argument transport");
    bad = recipe; bad.steps.front().arguments.push_back("@@external.rsp");
    require(!b::render_stage0_entrypoint(bad, "app.exe").recipe, "Windows admitted an opaque nested response file");
    require(!b::render_stage0_entrypoint(recipe, "missing.exe").recipe, "Stage 0 accepted an undeclared entry executable");
    std::atomic<bool> stop{true}; b::LaunchOptions cancellation; cancellation.stopRequested = &stop;
    const auto interrupted = b::render_stage0_entrypoint(recipe, "app.exe", cancellation);
    require(!interrupted.recipe && interrupted.document().empty() && interrupted.cancelled,
        "interrupted transcript rendering returned partial executable content");
  }
}

int main(int argc, char **argv)
{
  windows_transcript_contract();
  require(argc == 1 || argc == 4, "expected CXX CC AUTHORIZED-TOOL-ROOT, or configured test compilers");
  const std::string compiler = argc == 4 ? argv[1] : VIX_ENGINE_TEST_COMPILER;
  const std::string cCompiler = argc == 4 ? argv[2] : VIX_ENGINE_TEST_C_COMPILER;
  const auto toolRoot = b::path_from_utf8(argc == 4 ? argv[3] : "/usr");
  require(!compiler.empty() && !cCompiler.empty(), "native recipe fixture compilers are not configured");
  vix::engine::native::detail::CompilerToolQueryDirectory owner;
  require(!owner.path.empty(), "cannot own isolated native recipe fixture");
  const auto source = owner.path / b::path_from_utf8("native source ' @ \xCE\xA9");
  const auto state = owner.path / "native-state";
  const auto sdk = owner.path / "local SDK";
  const auto optionalHeaders = sdk / "optional headers";
  fs::create_directories(optionalHeaders);
  const auto externalConfiguration = sdk / "build-options.txt";
  write(externalConfiguration, "opaque frontend configuration\n");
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
  request.controls.compilerArguments = {"-DVIX_STAGE0_LITERAL=\"'$(touch stage0-injected) @source@'\""};
  request.controls.compilerArguments.insert(request.controls.compilerArguments.end(),
      {"-I" + b::path_to_utf8(optionalHeaders)});
  const auto cold = vix::engine::Engine{}.build(request);
  require(cold.success(), cold.diagnostic);
  std::vector<b::RecipeRoot> roots{{"system", toolRoot}, {"sdk", sdk}};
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
  auto opaqueConfiguration = cold;
  opaqueConfiguration.plan.configurationInputs.push_back({externalConfiguration,
      vix::engine::sha256_hex("opaque frontend configuration\n")});
  const auto rejectedConfiguration = b::export_native_recipe(opaqueConfiguration, roots, "unprepared-configuration");
  require(!rejectedConfiguration.recipe && rejectedConfiguration.issue.find("source-owned configuration") != rejectedConfiguration.issue.npos,
      "recipe discarded an opaque external frontend configuration instead of requiring its verified source closure");
  require(recipe.format == 3 && std::all_of(recipe.steps.begin(), recipe.steps.end(), [](const auto &step) {
    return !step.machineOutput || step.linkImage || step.archiveOutput || step.compileEvidence.has_value();
  }), "native recipe omitted actual compilation evidence");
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
  require(std::count_if(recipe.probes.begin(), recipe.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::compiler_macros;
  }) == 2, "recipe lacks its typed C/C++ macro compatibility contract");
  require(std::none_of(recipe.probes.begin(), recipe.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::content_identity &&
        std::find(probe.step.arguments.begin(), probe.step.arguments.end(), "--version") != probe.step.arguments.end();
  }), "compiler vendor banner was mistaken for an ABI compatibility requirement");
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
  const auto entrypoint = b::export_native_stage0(cold, roots, recipe.variant);
  require(entrypoint.recipe && !entrypoint.posixShell.empty() && !entrypoint.executable.empty(), entrypoint.issue);
  require(entrypoint.posixShell.find(vix::engine::sha256_hex(*encoded)) != entrypoint.posixShell.npos,
      "Stage 0 transcript is not identified by the actual Engine recipe");
  require(entrypoint.posixShell.find(b::path_to_utf8(source)) == entrypoint.posixShell.npos,
      "Stage 0 transcript retained producer source paths");
  const auto script = owner.path / "Stage 0 ' @ entry.sh";
  write(script, entrypoint.posixShell);
  const auto publishedEntry = b::publish_native_stage0(cold, roots, recipe.variant, owner.path / "published-entrypoint.sh");
  require(publishedEntry.recipe && publishedEntry.output == owner.path / "published-entrypoint.sh", publishedEntry.issue);
  const auto entryTime = fs::last_write_time(publishedEntry.output);
  const auto repeatedEntry = b::publish_native_stage0(cold, roots, recipe.variant, publishedEntry.output);
  require(repeatedEntry.recipe && fs::last_write_time(repeatedEntry.output) == entryTime,
      "identical entrypoint publication replaced its bytes");
  const auto invalidEntry = b::publish_native_stage0(cold, roots, recipe.variant, source / "generated.sh");
  require(!invalidEntry.recipe && invalidEntry.issue.find("outside its source tree") != invalidEntry.issue.npos &&
      !fs::exists(source / "generated.sh"), "entrypoint publication wrote into its immutable sources");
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
  const auto relocated = owner.path / b::path_from_utf8("relocated ' @ \xC3\xA9");
  fs::copy(source, relocated, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
  const auto relocatedHeader = relocated / header.lexically_relative(source);
  fs::rename(source, owner.path / "held-original");
  const auto initialState = owner.path / "stage0-state";
  fs::create_directory(initialState);
  vix::engine::process::Command initial;
  initial.argv = {"/bin/sh", b::path_to_utf8(script), b::path_to_utf8(relocated), b::path_to_utf8(initialState)};
  for (const auto &name : entrypoint.recipe->roots)
  {
    const auto binding = std::find_if(roots.begin(), roots.end(), [&](const auto &root) { return root.name == name; });
    require(binding != roots.end(), "Stage 0 root has no fixture binding");
    initial.argv.push_back(b::path_to_utf8(binding->directory));
  }
  initial.workingDirectory = owner.path;
  const auto initialBuild = vix::engine::process::execute(initial);
  require(initialBuild.success(), "generated Stage 0 transcript failed: " + initialBuild.output);
  const auto marker = initialBuild.output.rfind("Stage 0 executable: ");
  require(marker != initialBuild.output.npos, "Stage 0 transcript did not report its provisional executable");
  auto initialPath = initialBuild.output.substr(marker + std::string_view{"Stage 0 executable: "}.size());
  while (!initialPath.empty() && (initialPath.back() == '\n' || initialPath.back() == '\r')) initialPath.pop_back();
  vix::engine::process::Command initialRun;
  initialRun.argv = {initialPath}; initialRun.workingDirectory = initialState;
  const auto initialResult = vix::engine::process::execute(initialRun);
  require(initialResult.started && initialResult.exitCode == 41, "system-tool transcript produced an incorrect provisional program");
  require(!fs::exists(relocated / "stage0-injected"), "Stage 0 interpreted a literal compiler argument as shell code");
  const auto sourceTime = fs::last_write_time(relocated / "main.cpp");
  write(relocated / "main.cpp", "this is deliberately invalid C++\n");
  const auto failedInitial = vix::engine::process::execute(initial);
  write(relocated / "main.cpp", "#include <string>\nextern \"C\" int core(void);\nint main(){std::string text=\"vix\";return text.empty()?1:core();}\n");
  fs::last_write_time(relocated / "main.cpp", sourceTime);
  require(failedInitial.started && failedInitial.exitCode != 0 && failedInitial.output.find("Stage 0 executable: ") == failedInitial.output.npos,
      "Stage 0 reported a provisional executable after a failed compilation");
  const auto retryInitial = vix::engine::process::execute(initial);
  require(retryInitial.success() && retryInitial.output.find("Stage 0 executable: ") != retryInitial.output.npos,
      "Stage 0 could not retry in a fresh private operation after failure");
  require(!fs::exists(initialState / ".bootstrap-complete") && !fs::exists(relocated / ".vix"),
      "Stage 0 transcript certified an unverified result or changed sources");
  auto overlap = initial; overlap.argv[3] = b::path_to_utf8(relocated);
  const auto rejectedState = vix::engine::process::execute(overlap);
  require(rejectedState.started && rejectedState.exitCode == 2 && rejectedState.output.find("separate source") != rejectedState.output.npos,
      "Stage 0 transcript accepted source-owned build state");
  // Exercise the actual exported recipe, without repairing its local inputs
  // in the test. An unused include directory may be absent on a compatible
  // machine; fresh compiler evidence must retain that machine's namespaces.
  std::vector<std::string> executableInputs;
  for (const auto &step : recipe.steps) executableInputs.push_back(step.arguments.front());
  for (const auto &probe : recipe.probes)
  {
    executableInputs.push_back(probe.step.arguments.front());
    if (probe.nativeInputs) executableInputs.push_back(probe.nativeInputs->compiler);
  }
  require(std::all_of(recipe.localInputs.begin(), recipe.localInputs.end(), [&](const auto &input) {
    return std::find(executableInputs.begin(), executableInputs.end(), input) != executableInputs.end();
  }) && recipe.localDirectories.empty(), "export retained preparation-machine SDK filenames instead of local observation requests");
  require(fs::remove(optionalHeaders), "cannot vary the owned local SDK lookup layout");
  const auto local = b::resolve_recipe(recipe, relocated, owner.path / "resolved", roots);
  require(local.plan.has_value(), local.issue);
  require(std::any_of(local.plan->inputs.begin(), local.plan->inputs.end(), [](const auto &input) {
    return input.path.ends_with("/libc.so.6");
  }), "local native observers did not retain the actual selected Linux C runtime");
  require(local.plan->format == 3 && !local.plan->lookupDirectories.empty(), "local runtime lookup permissions were not retained");
  auto incompatible = recipe;
  const auto nativeProbe = std::find_if(incompatible.probes.begin(), incompatible.probes.end(), [](const auto &probe) {
    return probe.kind == b::RecipeProbeKind::native_inputs;
  });
  require(nativeProbe != incompatible.probes.end(), "missing typed native probe");
  nativeProbe->nativeInputs->compilerTarget = "incompatible-target";
  const auto rejectedContext = b::resolve_recipe(incompatible, relocated, owner.path / "incompatible-context", roots);
  require(!rejectedContext.plan && rejectedContext.issue.find("compatibility context") != rejectedContext.issue.npos &&
      rejectedContext.planFile.empty(), "different native compiler compatibility context was certified");
  require(fs::create_directory(optionalHeaders), "cannot mutate the owned local SDK lookup namespace");
  const auto changedLookup = b::launch(*local.plan, relocated, owner.path / "changed-sdk-layout");
  require(!changedLookup.succeeded && changedLookup.issue.find("namespace") != changedLookup.issue.npos &&
      (changedLookup.operation.empty() || !fs::exists(changedLookup.operation / ".bootstrap-complete")),
      "locally resolved plan accepted a changed SDK lookup namespace or certified a failed build");
  require(fs::remove(optionalHeaders), "cannot restore the owned local SDK layout");
  const auto rebound = b::resolve_recipe(recipe, relocated, owner.path / "rebound-sdk-layout", roots);
  require(rebound.plan.has_value(), rebound.issue);
  const auto built = b::launch(*rebound.plan, relocated, owner.path / "built");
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
