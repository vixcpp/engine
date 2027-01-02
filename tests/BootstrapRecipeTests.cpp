#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/BootstrapCompilerCompatibility.hpp"
#include <cstdlib>
#include <future>
#include <iostream>

namespace
{
  namespace b = vix::engine::bootstrap;
  unsigned checks = 0;
  void require(bool condition, std::string_view message)
  {
    ++checks;
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
  }
  b::Recipe fixture()
  {
    b::Recipe recipe;
    recipe.host = b::host_identity(); recipe.variant = "schema-fixture-only"; recipe.roots = {"system"};
    recipe.sourceInputs = {{"@source@/not present/main.cpp", vix::engine::sha256_hex("fixture source bytes")}};
    recipe.sourceDirectories = {{"@source@", vix::engine::sha256_hex("fixture namespace bytes")}};
    recipe.localInputs = {"@root:system@/bin/c++"}; recipe.localDirectories = {"@root:system@/bin"};
    recipe.inheritedEnvironment = {"PATH", "CPATH"};
    b::Step build;
    build.id = "link"; build.arguments = {recipe.localInputs.front(), recipe.sourceInputs.front().path, "-o", "@build@/app"};
    build.directory = "@source@"; build.outputs = {"app"}; build.machineOutput = true; build.linkImage = true;
    recipe.steps = {build}; recipe.artifacts = {"app"};
    b::RecipeProbe probe;
    probe.step.id = "compiler-query"; probe.step.arguments = {recipe.localInputs.front(), "--version"};
    probe.step.directory = "@source@"; probe.step.outputs = {"checks/compiler.stdout"};
    probe.expected = vix::engine::sha256_hex("fixture compiler evidence");
    recipe.probes = {probe};
    return recipe;
  }
  void rejected(const b::Recipe &recipe, std::string_view reason)
  {
    std::string issue;
    require(!b::encode_recipe(recipe, issue), reason);
    require(!issue.empty(), "invalid recipe lacked a diagnostic");
  }
}

int main()
{
  {
    const auto identity = b::compiler_compatibility::macro_identity;
    const std::string facts = "#define __GNUC__ 13\n#define __GNUC_MINOR__ 3\n"
        "#define __GNUC_PATCHLEVEL__ 0\n#define __VERSION__ \"13.3.0 (vendor A)\"\n"
        "#define __cplusplus 202002L\n#define __SIZEOF_POINTER__ 8\n"
        "#define _GLIBCXX_USE_CXX11_ABI 1\n";
    const auto expected = identity(facts);
    require(expected.has_value(), "valid compiler facts were rejected");
    auto release = facts;
    release.replace(release.find("__GNUC_MINOR__ 3"), std::string{"__GNUC_MINOR__ 3"}.size(), "__GNUC_MINOR__ 4");
    release.replace(release.find("13.3.0 (vendor A)"), std::string{"13.3.0 (vendor A)"}.size(), "13.4.1 (vendor B)");
    require(identity(release) == expected, "compiler minor/vendor branding became a cache identity requirement");
    for (const auto &[before, after] : {std::pair{"__GNUC__ 13", "__GNUC__ 14"},
           std::pair{"__cplusplus 202002L", "__cplusplus 202302L"},
           std::pair{"__SIZEOF_POINTER__ 8", "__SIZEOF_POINTER__ 4"},
           std::pair{"_GLIBCXX_USE_CXX11_ABI 1", "_GLIBCXX_USE_CXX11_ABI 0"}})
    {
      auto incompatible = facts;
      incompatible.replace(incompatible.find(before), std::string_view{before}.size(), after);
      require(identity(incompatible) != expected, "significant compiler compatibility fact was discarded");
    }
    require(identity(facts + "#define __SANITIZE_ADDRESS__ 1\n") != expected, "sanitizer facts were discarded");
    require(identity(facts + "#define USER_SETTING 42\n") != expected, "additional macro facts were discarded");
    require(!identity(facts + "#define __GNUC__ 13\n"), "duplicate macro facts were accepted");
    require(!identity("#define __GNUC_MINOR__ 3\n"), "missing compiler major was accepted");
    require(!identity(facts + "unexpected tool output\n"), "non-macro evidence was silently discarded");
    require(!identity(std::string(1024 * 1024 + 1, 'x')), "oversized macro evidence was accepted");
    require(!identity(facts + "#define INCOMPLETE \\\n"), "incomplete macro continuation was accepted");
    const auto clang = facts + "#define __clang_major__ 18\n#define __clang_minor__ 1\n"
        "#define __clang_patchlevel__ 2\n#define __clang_version__ \"18.1.2 vendor\"\n";
    auto patched = clang;
    patched.replace(patched.find("18.1.2 vendor"), std::string{"18.1.2 vendor"}.size(), "18.1.9 other vendor");
    require(identity(clang) == identity(patched), "Clang vendor version text became a compatibility requirement");
    patched.replace(patched.find("__clang_major__ 18"), std::string{"__clang_major__ 18"}.size(), "__clang_major__ 19");
    require(identity(clang) != identity(patched), "Clang compiler major was discarded");
  }
  auto recipe = fixture();
  recipe.steps.front().arguments.push_back("literal @@data && not a command");
  recipe.steps.front().arguments.push_back("Unicode \xCE\xA9 and spaces");
  std::string issue;
  const auto encoded = b::encode_recipe(recipe, issue);
  require(encoded.has_value(), issue);
  const auto decoded = b::decode_recipe(*encoded);
  require(decoded.recipe.has_value(), decoded.issue);
  require(b::encode_recipe(*decoded.recipe, issue) == encoded, "recipe round trip changed wire bytes");
  {
    auto compatible = recipe;
    compatible.format = 3;
    compatible.probes.front().kind = b::RecipeProbeKind::compiler_macros;
    compatible.probes.front().step.arguments = {compatible.localInputs.front(), "-dM", "-E", "-x", "c++", "-"};
    const auto modern = b::encode_recipe(compatible, issue);
    require(modern.has_value(), issue);
    const auto read = b::decode_recipe(*modern);
    require(read.recipe && read.recipe->format == 3 &&
        read.recipe->probes.front().kind == b::RecipeProbeKind::compiler_macros,
        "compiler compatibility probe lost its explicit format/kind");
    compatible.format = 2;
    rejected(compatible, "legacy recipe format accepted an unknown compatibility contract");
  }
  require(decoded.recipe->steps.front().arguments == recipe.steps.front().arguments,
      "recipe round trip lost literal argv or Unicode bytes");
  auto copiedBytes = *encoded;
  const auto owned = b::decode_recipe(copiedBytes);
  copiedBytes.assign(copiedBytes.size(), 'x');
  require(owned.recipe && b::encode_recipe(*owned.recipe, issue) == encoded, "decoded recipe borrowed its input buffer");
  require(!b::decode_recipe("").recipe, "empty recipe was accepted");
  require(!b::decode_recipe(*encoded + "extra").recipe, "trailing recipe fields were accepted");
  require(!b::decode_recipe(encoded->substr(0, encoded->size() - 1)).recipe, "truncated recipe was accepted");
  require(!b::decode_recipe(std::string(b::maximum_plan_bytes + 1, 'x')).recipe, "oversized recipe was accepted");
  auto unknown = *encoded;
  const auto format = std::string_view{"VIX-BOOTSTRAP-RECIPE\n"}.size();
  unknown[format] = '9';
  require(b::decode_recipe(unknown).issue.find("unsupported bootstrap recipe format") != std::string::npos,
      "unknown recipe format lacked a useful diagnostic");
  unknown = *encoded; unknown[format + 2] = '3';
  require(b::decode_recipe(unknown).issue.find("manifest format") != std::string::npos,
      "unknown source manifest format lacked a useful diagnostic");

  auto bad = recipe; bad.roots.push_back("system"); rejected(bad, "duplicate roots were accepted");
  bad = recipe; bad.localInputs.front() = "/producer/bin/c++"; rejected(bad, "producer tool path was accepted as a local locator");
  bad = recipe; bad.localInputs.front() = "@root:missing@/bin/c++"; rejected(bad, "undeclared local root was accepted");
  bad = recipe; bad.localInputs.front() = "@root:system@/@source@/tool"; rejected(bad, "nested source interpolation in a locator was accepted");
  bad = recipe; bad.sourceInputs.front().sha256.clear(); rejected(bad, "missing source identity was accepted");
  bad = recipe; bad.sourceInputs.front().path = "/producer/main.cpp"; rejected(bad, "absolute producer source locator was accepted");
  bad = recipe; bad.sourceInputs.push_back(bad.sourceInputs.front()); rejected(bad, "duplicate source identity was accepted");
  bad = recipe; bad.inheritedEnvironment.push_back("TOKEN=secret"); rejected(bad, "environment value was accepted in the inherited-name list");
  bad = recipe; bad.steps.front().outputs = {"../escape"}; rejected(bad, "escaping recipe output was accepted");
  bad = recipe; bad.artifacts = {"../escape"}; rejected(bad, "escaping recipe artifact was accepted");
  bad = recipe; bad.steps.front().arguments.push_back("@unknown@"); rejected(bad, "unknown interpolation was accepted");
  bad = recipe; bad.steps.front().arguments.push_back(std::string(b::maximum_text_bytes + 1, 'x'));
  rejected(bad, "excessive recipe argument was accepted");
  bad = recipe; bad.steps.front().arguments.push_back(std::string{"control\0data", 12});
  rejected(bad, "control bytes in recipe argv were accepted");
  bad = recipe; bad.probes.front().kind = static_cast<b::RecipeProbeKind>(99); rejected(bad, "unknown probe kind was accepted");
  bad = recipe; bad.probes.front().step.machineOutput = true; rejected(bad, "metadata probe could claim a machine artifact");
  bad = recipe; bad.probes.front().step.dependencies = {"link"}; rejected(bad, "metadata probe depended on an unbuilt artifact");

  auto selected = recipe;
  selected.probes.front().kind = b::RecipeProbeKind::executable_location;
  selected.probes.front().expected = recipe.localInputs.front();
  require(b::encode_recipe(selected, issue).has_value(), issue);
  selected.probes.front().expected = "@root:system@/undeclared";
  rejected(selected, "undeclared executable probe result was accepted");
  auto dependencies = recipe;
  auto &probe = dependencies.probes.front();
  probe.kind = b::RecipeProbeKind::make_dependencies;
  probe.step.outputs = {"checks/source.ii", "checks/source.d"}; probe.expected = "checks/source.d";
  probe.source = recipe.sourceInputs.front().path; probe.dependencyTarget = "objects/main.o";
  probe.standardInput = "#include <cstddef>\n\t// literal source input\n";
  require(b::encode_recipe(dependencies, issue).has_value(), issue);
  probe.expected = "not-declared.d"; rejected(dependencies, "undeclared dependency report was accepted");

  auto actual = recipe;
  actual.format = 2;
  b::Step compile;
  compile.id = "compile"; compile.arguments = {recipe.localInputs.front(), "-c", recipe.sourceInputs.front().path};
  compile.directory = "@source@"; compile.machineOutput = true; compile.outputs = {"objects/main.o", "objects/main.d"};
  compile.compileEvidence = b::CompileEvidence{vix::engine::CompilerDependencyFormat::make, recipe.sourceInputs.front().path, "objects/main.d"};
  actual.steps.front().dependencies = {compile.id};
  actual.steps.insert(actual.steps.begin(), compile);
  const auto actualBytes = b::encode_recipe(actual, issue);
  require(actualBytes.has_value(), issue);
  const auto actualDecoded = b::decode_recipe(*actualBytes);
  require(actualDecoded.recipe && b::encode_recipe(*actualDecoded.recipe, issue) == actualBytes,
      "actual compiler dependency roles did not round trip");
  require(actualDecoded.recipe->steps.front().compileEvidence &&
      actualDecoded.recipe->steps.front().compileEvidence->source == recipe.sourceInputs.front().path,
      "recipe lost its actual compiler source binding");
  bad = actual; bad.steps.front().compileEvidence.reset(); rejected(bad, "compilation without an actual dependency role was accepted");
  bad = actual; bad.format = 1; rejected(bad, "legacy recipe discarded new compilation evidence");
  bad = actual; bad.steps.front().compileEvidence->report = "unlisted.d"; rejected(bad, "unlisted actual report was accepted");
  bad = actual; bad.steps.front().compileEvidence->source = "@source@/unlisted.cpp"; rejected(bad, "unverified compile source was accepted");
  bad = actual; bad.probes.front().step.compileEvidence = compile.compileEvidence; rejected(bad, "metadata query could certify actual compilation evidence");

  auto native = recipe;
  native.probes.front().kind = b::RecipeProbeKind::native_inputs;
  native.probes.front().expected.clear();
  b::RecipeNativeInputs context;
  context.compiler = recipe.localInputs.front(); context.compilerFamily = "gcc";
  context.compilerTarget = "x86_64-linux-gnu"; context.dataLayout = vix::engine::sha256_hex("fixture data layout");
  context.linking = true; context.operands = {recipe.sourceInputs.front().path};
  context.toolOptions = {"-Wl,--as-needed"};
  native.probes.front().nativeInputs = context;
  const auto nativeBytes = b::encode_recipe(native, issue);
  require(nativeBytes.has_value(), issue);
  const auto nativeDecoded = b::decode_recipe(*nativeBytes);
  require(nativeDecoded.recipe && b::encode_recipe(*nativeDecoded.recipe, issue) == nativeBytes,
      "typed native-input context did not round trip");
  native.probes.front().nativeInputs->compilerFamily = "invented";
  rejected(native, "unknown native compiler family was accepted");
  native.probes.front().nativeInputs = context;
  native.probes.front().nativeInputs->dataLayout.clear();
  rejected(native, "missing native data-layout expectation was accepted");
  native.probes.front().nativeInputs = context;
  native.probes.front().nativeInputs->operands = {"@build@/../escape"};
  rejected(native, "escaping native input operand was accepted");
  native.probes.front().nativeInputs = context;
  native.probes.front().step.environment = {{"CPATH", "unobserved override"}};
  rejected(native, "partial native-input environment was accepted");
  bad = recipe; bad.probes.front().nativeInputs = context;
  rejected(bad, "native context on a different probe family was accepted");

  const auto independently = [bytes = *encoded] {
    const auto value = b::decode_recipe(bytes);
    if (!value.recipe) return false;
    std::string error;
    return b::encode_recipe(*value.recipe, error) == std::optional{bytes};
  };
  auto first = std::async(std::launch::async, independently);
  auto second = std::async(std::launch::async, independently);
  require(first.get() && second.get(), "independent concurrent recipe reads interfered");
  std::cout << checks << " bootstrap recipe document checks passed; no tool execution\n";
}
