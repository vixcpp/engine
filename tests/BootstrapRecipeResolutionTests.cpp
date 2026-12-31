#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>

namespace
{
  namespace fs = std::filesystem;
  namespace b = vix::engine::bootstrap;
  unsigned checks = 0;
  void require(bool condition, std::string_view message)
  {
    ++checks;
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
  }
  void write(const fs::path &path, std::string_view value)
  {
    std::ofstream stream(path, std::ios::binary); stream << value; stream.close();
    require(static_cast<bool>(stream), "cannot write isolated bootstrap fixture");
  }
  void compiler_fixture(const fs::path &compiler, const fs::path &root)
  {
    vix::engine::native::detail::CompilerToolQueryDirectory owner;
    require(!owner.path.empty(), "cannot own real compiler recipe fixture");
    const auto source = owner.path / "source with spaces";
    fs::create_directory(source);
    write(source / "main.cpp", "#include <cstddef>\n#include \"value.hpp\"\nint main(){return value;}\n");
    write(source / "value.hpp", "inline constexpr int value=41;\n");
    b::Recipe recipe;
    recipe.host = b::host_identity(); recipe.variant = "actual-local-compiler-fixture"; recipe.roots = {"tools"};
    const auto relative = compiler.lexically_relative(root);
    require(!relative.empty() && *relative.begin() != "..", "fixture compiler does not belong to its explicit root");
    const auto executable = "@root:tools@/" + b::escape_literal(b::path_to_utf8(relative));
    recipe.localInputs = {executable}; recipe.localDirectories = {"@root:tools@/" + b::escape_literal(b::path_to_utf8(relative.parent_path()))};
    for (const auto *name : {"main.cpp", "value.hpp"})
    {
      const auto hash = vix::engine::sha256_file_bounded(source / name, 1024);
      require(hash.has_value(), "cannot identify real compiler fixture source");
      recipe.sourceInputs.push_back({"@source@/" + std::string{name}, *hash});
    }
    const auto namespaceHash = b::directory_identity(source);
    require(namespaceHash.has_value(), "cannot identify real compiler fixture namespace");
    recipe.sourceDirectories = {{"@source@", *namespaceHash}};
    b::Step build;
    build.id = "app"; build.directory = "@source@"; build.outputs = {"app"}; build.machineOutput = true; build.linkImage = true;
    build.arguments = {executable, "-std=c++20", "-O2", "@source@/main.cpp", "-o", "@build@/app"};
    recipe.steps = {build}; recipe.artifacts = {"app"};
    const auto query = [&](const std::string &argument) {
      vix::engine::process::Command command;
      command.argv = {b::path_to_utf8(compiler), argument}; command.workingDirectory = source; command.mergeStdErr = false;
      vix::engine::process::ObservationOptions options;
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true; options.timeout = std::chrono::seconds{20};
      options.standardInput = std::string_view{};
      const auto observed = vix::engine::process::observe(command, options);
      require(observed.started && observed.exitCode == 0 && observed.evidenceComplete && observed.captureComplete, "fixture compiler query failed");
      return observed.stdoutEvidence;
    };
    b::RecipeProbe version;
    version.step.id = "version"; version.step.directory = "@source@"; version.step.outputs = {"queries/version.txt"};
    version.step.arguments = {executable, "--version"}; version.expected = vix::engine::sha256_hex(query("--version"));
    recipe.probes.push_back(version);
    // Bind tools reported by this compiler rather than guessing their paths.
    for (const auto *program : {"as", "ld"})
    {
      auto reported = query("-print-prog-name=" + std::string{program});
      while (!reported.empty() && (reported.back() == '\n' || reported.back() == '\r')) reported.pop_back();
      const auto selected = vix::engine::resolve_executable_on_path(b::path_from_utf8(reported), source);
      require(selected.has_value(), "fixture compiler reported an unavailable tool");
      const auto location = selected->lexically_relative(root);
      require(!location.empty() && *location.begin() != "..", "fixture tool is outside its explicit root");
      const auto locator = "@root:tools@/" + b::escape_literal(b::path_to_utf8(location));
      recipe.localInputs.push_back(locator);
      b::RecipeProbe tool;
      tool.kind = b::RecipeProbeKind::executable_location; tool.step.id = std::string{"tool-"} + program;
      tool.step.directory = "@source@"; tool.step.outputs = {std::string{"queries/"} + program + ".txt"};
      tool.step.arguments = {executable, "-print-prog-name=" + std::string{program}}; tool.expected = locator;
      recipe.probes.push_back(tool);
    }
    b::RecipeProbe dependencies;
    dependencies.kind = b::RecipeProbeKind::make_dependencies; dependencies.step.id = "preprocess";
    dependencies.step.directory = "@source@"; dependencies.step.outputs = {"queries/main.ii", "queries/main.d"};
    dependencies.step.arguments = {executable, "-std=c++20", "-O2", "-E", "-MD", "-MF", "@build@/queries/main.d",
        "-MQ", "@build@/objects/main.o", "-v", "@source@/main.cpp", "-o", "@build@/queries/main.ii"};
    dependencies.expected = "queries/main.d"; dependencies.source = "@source@/main.cpp"; dependencies.dependencyTarget = "objects/main.o";
    recipe.probes.push_back(dependencies);
    const auto resolved = b::resolve_recipe(recipe, source, owner.path / "resolved", {{"tools", root}});
    require(resolved.plan.has_value(), resolved.issue);
    require(resolved.plan->inputs.size() > recipe.sourceInputs.size() + recipe.localInputs.size(), "real compiler headers were not bound into the local plan");
    const auto built = b::launch(*resolved.plan, source, owner.path / "built");
    require(built.succeeded && built.artifacts.size() == 1, built.issue);
    vix::engine::process::Command run;
    run.argv = {b::path_to_utf8(built.artifacts.front())}; run.workingDirectory = built.operation;
    const auto ran = vix::engine::process::execute(run);
    require(ran.started && ran.exitCode == 41, "locally resolved real compiler artifact returned the wrong value");
    require(fs::is_regular_file(built.operation / ".bootstrap-complete"), "real compiler build did not publish a receipt");
    require(!fs::exists(source / ".vix"), "real recipe build contaminated its source tree");
    write(source / "value.hpp", "#include \"unverified.hpp\"\ninline constexpr int value=41;\n");
    write(source / "unverified.hpp", "// deliberately absent from the recipe input closure\n");
    const auto modifiedHeader = vix::engine::sha256_file_bounded(source / "value.hpp", 1024);
    const auto modifiedNamespace = b::directory_identity(source);
    require(modifiedHeader && modifiedNamespace, "cannot identify deliberately incomplete source closure");
    recipe.sourceInputs.back().sha256 = *modifiedHeader; recipe.sourceDirectories.front().sha256 = *modifiedNamespace;
    const auto incomplete = b::resolve_recipe(recipe, source, owner.path / "incomplete", {{"tools", root}});
    require(!incomplete.plan && incomplete.issue.find("outside the verified recipe closure") != std::string::npos,
        "compiler-discovered source without an expected content identity was accepted");
    require(incomplete.planFile.empty() && !fs::exists(incomplete.operation / "bootstrap.plan"), "incomplete source closure published a plan");
    std::cout << "Real local compiler recipe resolved, linked and executed: " << b::path_to_utf8(compiler) << '\n';
  }
  void rejected(const b::RecipeResolution &result, std::string_view reason)
  {
    require(!result.plan && result.planFile.empty(), reason);
    require(result.issue.find(reason) != result.issue.npos, result.issue);
    require(result.operation.empty() || !fs::exists(result.operation / "bootstrap.plan"), "failed resolution published a plan");
    require(result.operation.empty() || !fs::exists(result.operation / ".bootstrap-complete"), "resolution published a build receipt");
  }
}

int main(int argc, char **argv)
{
  // An ordinary local fixture executable, not compiler qualification evidence.
  if (argc == 2 && std::string_view{argv[1]} == "--probe")
  { std::cout << "bootstrap-resolution-fixture-v1"; return 0; }
  if (argc == 2 && std::string_view{argv[1]} == "--fail") return 9;
  if (argc == 2 && std::string_view{argv[1]} == "--restore-source")
  {
    const auto stamp = fs::last_write_time("main.cpp");
    write("main.cpp", "int main(){return 42;}\n");
    write("main.cpp", "int main(){return 41;}\n");
    fs::last_write_time("main.cpp", stamp);
    std::cout << "bootstrap-resolution-fixture-v1"; return 0;
  }
  vix::engine::native::detail::CompilerToolQueryDirectory owner;
  require(!owner.path.empty(), "cannot own independent bootstrap fixture directory");
  const auto source = owner.path / b::path_from_utf8("source @ \xCE\xA9");
  const auto toolRoot = owner.path / b::path_from_utf8("tools @ \xCE\xA9");
  fs::create_directory(source); fs::create_directory(toolRoot);
  const auto self = fs::absolute(b::path_from_utf8(argv[0]));
  const auto toolName = self.filename();
  fs::copy_file(self, toolRoot / toolName);
  write(source / "main.cpp", "int main(){return 41;}\n");
  const auto hash = vix::engine::sha256_file_bounded(source / "main.cpp", 1024);
  const auto namespaceHash = b::directory_identity(source);
  require(hash && namespaceHash, "cannot identify bootstrap fixture sources");
  b::Recipe recipe;
  recipe.host = b::host_identity(); recipe.variant = "local-fixture-not-a-toolchain"; recipe.roots = {"tools"};
  recipe.sourceInputs = {{"@source@/main.cpp", *hash}};
  recipe.sourceDirectories = {{"@source@", *namespaceHash}};
  const auto executable = "@root:tools@/" + b::escape_literal(b::path_to_utf8(toolName));
  recipe.localInputs = {executable}; recipe.localDirectories = {"@root:tools@"};
  b::Step build;
  build.id = "build"; build.arguments = {executable, "--not-executed-by-resolution"};
  build.directory = "@source@"; build.outputs = {"app"}; build.machineOutput = true; build.linkImage = true;
  recipe.steps = {build}; recipe.artifacts = {"app"};
  b::RecipeProbe probe;
  probe.step.id = "probe"; probe.step.arguments = {executable, "--probe"};
  probe.step.directory = "@source@"; probe.step.outputs = {"evidence/version.txt"};
  probe.expected = vix::engine::sha256_hex("bootstrap-resolution-fixture-v1");
  recipe.probes = {probe};
  const std::vector<b::RecipeRoot> roots{{"tools", toolRoot}};
  const auto state = owner.path / "state";
  const auto resolve = [&](const b::Recipe &document) { return b::resolve_recipe(document, source, state, roots); };
  const auto first = resolve(recipe);
  require(first.plan.has_value(), first.issue);
  require(fs::is_regular_file(first.planFile), "successful resolution did not publish its local plan");
  require(!fs::exists(first.operation / ".bootstrap-complete"), "resolution claimed the artifact was built");
  require(!fs::exists(first.operation / "app"), "resolution executed a build step");
  require(!fs::exists(source / ".vix"), "resolution contaminated the immutable source tree");
  require(first.plan->steps.size() == 1 && first.plan->steps.front().arguments.front().find("@root:") == std::string::npos,
      "resolved plan retained a symbolic tool root");
  require(first.plan->inputs.front().sha256 == *hash, "resolution replaced expected source identity");
  const auto read = b::read(first.planFile);
  require(read.plan.has_value(), read.issue);
  require(first.plan->format == 2 && first.plan->lookupDirectories.size() == first.plan->directories.size(),
      "resolved plan did not persist complete local lookup permissions");
  std::string formatIssue;
  const auto localBytes = b::encode(*first.plan, formatIssue);
  require(localBytes.has_value(), formatIssue);
  require(b::encode(*read.plan, formatIssue) == localBytes, "local format 2 plan did not round trip");
  auto legacyLoss = *first.plan; legacyLoss.format = 1;
  require(!b::encode(legacyLoss, formatIssue) && formatIssue.find("cannot discard") != formatIssue.npos,
      "legacy encoding silently discarded new lookup witnesses");
  auto missingLookup = *first.plan; missingLookup.lookupDirectories.clear();
  require(!b::encode(missingLookup, formatIssue), "incomplete lookup witnesses were accepted");
  auto changedAccess = *first.plan; changedAccess.lookupAccess = vix::engine::sha256_hex("different access context");
  const auto incompatibleAccess = b::launch(changedAccess, source, owner.path / "incompatible-access");
  require(!incompatibleAccess.succeeded && incompatibleAccess.issue.find("lookup access context") != incompatibleAccess.issue.npos &&
      !fs::exists(incompatibleAccess.operation / ".bootstrap-complete"), "different lookup access context was certified");
#ifndef _WIN32
  const auto permissions = fs::status(toolRoot / toolName).permissions();
  fs::permissions(toolRoot / toolName, permissions ^ fs::perms::group_read, fs::perm_options::replace);
  const auto changedPermissions = b::launch(*first.plan, source, owner.path / "changed-permissions");
  fs::permissions(toolRoot / toolName, permissions, fs::perm_options::replace);
  require(!changedPermissions.succeeded && changedPermissions.issue.find("lookup permissions") != changedPermissions.issue.npos &&
      !fs::exists(changedPermissions.operation / ".bootstrap-complete"), "changed lookup permissions were certified");
#endif
  if (argc == 3 && std::string_view{argv[1]} == "--launcher")
  {
    std::string issue;
    const auto encoded = b::encode_recipe(recipe, issue);
    require(encoded.has_value(), issue);
    const auto document = owner.path / "portable recipe";
    write(document, *encoded);
    const auto decoded = b::read_recipe(document);
    require(decoded.recipe.has_value(), decoded.issue);
    vix::engine::process::Command command;
    command.argv = {argv[2], "resolve", b::path_to_utf8(document), b::path_to_utf8(source),
        b::path_to_utf8(owner.path / "frontend"), "--root", "tools=" + b::path_to_utf8(toolRoot)};
    const auto resolved = vix::engine::process::execute(command);
    require(resolved.success() && resolved.output.starts_with("Plan: "), "launcher recipe translation failed: " + resolved.output);
    command.argv.push_back("--unsupported");
    const auto invalid = vix::engine::process::execute(command);
    require(invalid.started && invalid.exitCode == 2 && invalid.output.find("expected --root") != std::string::npos,
        "launcher ignored an unsupported recipe argument");
  }
#ifndef _WIN32
  const auto alias = toolRoot / "tool-alias";
  const auto alternate = toolRoot / "same-byte-alternate";
  fs::copy_file(toolRoot / toolName, alternate);
  fs::create_symlink(toolName, alias);
  auto aliasRecipe = recipe;
  const auto aliasLocator = "@root:tools@/tool-alias";
  aliasRecipe.localInputs = {aliasLocator}; aliasRecipe.localDirectories.clear();
  aliasRecipe.steps.front().arguments.front() = aliasLocator;
  aliasRecipe.probes.front().step.arguments.front() = aliasLocator;
  const auto aliasPlan = resolve(aliasRecipe);
  require(aliasPlan.plan.has_value(), aliasPlan.issue);
  fs::remove(alias); fs::create_symlink(alternate.filename(), alias);
  const auto replacedAlias = b::launch(*aliasPlan.plan, source, owner.path / "changed-tool-alias");
  require(!replacedAlias.succeeded && replacedAlias.issue.find("namespace changed") != replacedAlias.issue.npos &&
      !fs::exists(replacedAlias.operation / ".bootstrap-complete"), "same-byte tool alias replacement escaped local plan validation");
  fs::remove(alias); fs::remove(alternate);
  const auto externalBindings = owner.path / "external alias bindings";
  fs::create_directory(externalBindings);
  const auto selection = externalBindings / "selected";
  fs::create_symlink(toolRoot / toolName, selection);
  fs::create_symlink(selection, alias);
  const auto externalAliasPlan = resolve(aliasRecipe);
  require(externalAliasPlan.plan.has_value(), externalAliasPlan.issue);
  require(std::any_of(externalAliasPlan.plan->directories.begin(), externalAliasPlan.plan->directories.end(), [&](const auto &entry) {
    return b::path_from_utf8(b::expand(entry.path, source, externalAliasPlan.operation)) == externalBindings;
  }), "authorized tool alias traversal dropped its bounded external parent witness");
  require(std::none_of(externalAliasPlan.plan->inputs.begin(), externalAliasPlan.plan->inputs.end(), [&](const auto &entry) {
    return b::path_from_utf8(b::expand(entry.path, source, externalAliasPlan.operation)).parent_path() == externalBindings;
  }), "external alias metadata authorized an undeclared file-content read");
  auto externalSearch = recipe;
  externalSearch.localDirectories = {"@root:tools@/../external alias bindings"};
  rejected(resolve(externalSearch), "authorized roots");
  fs::copy_file(toolRoot / toolName, alternate);
  fs::remove(selection); fs::create_symlink(alternate, selection);
  const auto changedExternalAlias = b::launch(*externalAliasPlan.plan, source, owner.path / "changed-external-alias");
  require(!changedExternalAlias.succeeded && changedExternalAlias.issue.find("namespace changed") != changedExternalAlias.issue.npos,
      "retargeting an external intermediate alias escaped local plan verification");
  fs::remove(selection); fs::copy_file(toolRoot / toolName, selection);
  rejected(resolve(aliasRecipe), "authorized roots");
  fs::remove(alias); fs::remove(selection); fs::remove(alternate);
#endif
  auto noHints = recipe; noHints.localDirectories.clear();
  const auto noHintPlan = resolve(noHints);
  require(noHintPlan.plan && noHintPlan.plan->lookupDirectories.size() >= 2,
      "regular tool inputs did not retain their local lookup permissions without producer hints");
  const auto next = resolve(recipe);
  require(next.plan.has_value() && first.operation != next.operation, "independent resolutions shared operation state");
  auto left = std::async(std::launch::async, [&] { return resolve(recipe); });
  auto right = std::async(std::launch::async, [&] { return resolve(recipe); });
  const auto leftResult = left.get(), rightResult = right.get();
  require(leftResult.plan && rightResult.plan && leftResult.operation != rightResult.operation, "concurrent resolutions collided");
  auto bad = recipe; bad.host = "other-host"; rejected(resolve(bad), "different host");
  rejected(b::resolve_recipe(recipe, source, state, {}), "root bindings");
  rejected(b::resolve_recipe(recipe, source, state, {{"other", toolRoot}}), "undeclared");
  rejected(b::resolve_recipe(recipe, source, state, {{"tools", source}}), "separate bounded");
  rejected(b::resolve_recipe(recipe, source, state, {{"tools", toolRoot.root_path()}}), "separate bounded");
  rejected(b::resolve_recipe(recipe, source, source / "state", roots), "separate from");
  rejected(b::resolve_recipe(recipe, source, toolRoot / "state", roots), "separate from");
  bad = recipe; bad.steps.front().dependencies = {"unbuilt"}; rejected(resolve(bad), "dependency order");
  bad = recipe; bad.probes.front().step.outputs = {"app"}; rejected(resolve(bad), "collide");
  bad = recipe; bad.probes.front().step.outputs = {"Bootstrap.Plan"}; rejected(resolve(bad), "plan publication");
  bad = recipe; bad.probes.front().expected = vix::engine::sha256_hex("different"); rejected(resolve(bad), "compatibility evidence");
  bad = recipe; bad.probes.front().step.arguments.back() = "--fail"; rejected(resolve(bad), "compatibility query failed");
  bad = recipe; bad.probes.front().step.arguments.back() = "--restore-source";
  rejected(resolve(bad), "input observation changed");
  std::atomic<bool> cancelled{true}; b::LaunchOptions options; options.stopRequested = &cancelled;
  const auto interrupted = b::resolve_recipe(recipe, source, state, roots, options);
  rejected(interrupted, "interrupted"); require(interrupted.cancelled, "cancellation lost its structured result");
  const auto time = fs::last_write_time(source / "main.cpp");
  write(source / "main.cpp", "int main(){return 42;}\n"); fs::last_write_time(source / "main.cpp", time);
  rejected(resolve(recipe), "input identity mismatch");
  write(source / "main.cpp", "int main(){return 41;}\n"); fs::last_write_time(source / "main.cpp", time);
  write(source / "shadow.hpp", "// an undeclared lookup candidate\n");
  rejected(resolve(recipe), "namespace changed"); fs::remove(source / "shadow.hpp");
  const auto restored = resolve(recipe);
  require(restored.plan.has_value(), restored.issue);
  {
    std::ofstream changed(toolRoot / toolName, std::ios::binary | std::ios::app); changed << 'x';
  }
  const auto staleTool = b::launch(*restored.plan, source, owner.path / "stale-tool");
  require(!staleTool.succeeded && staleTool.issue.find("input identity mismatch") != std::string::npos,
      "resolved plan accepted different tool bytes before execution");
  require(!fs::exists(staleTool.operation / ".bootstrap-complete"), "stale tool produced a completion receipt");
  require(!fs::exists(source / "app"), "fixture source tree gained an artifact");
  if (argc == 4 && std::string_view{argv[1]} == "--compiler")
    compiler_fixture(b::path_from_utf8(argv[2]), b::path_from_utf8(argv[3]));
  else require(argc == 1 || (argc == 3 && std::string_view{argv[1]} == "--launcher"),
      "expected --compiler COMPILER AUTHORIZED-ROOT, --launcher LAUNCHER, or no arguments");
  std::cout << checks << " local bootstrap recipe resolution checks passed\n";
}
