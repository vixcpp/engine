#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/MsvcBootstrapDependencyProbe.hpp"
#include "../src/MsvcNativeLinkCommand.hpp"
#include "../src/NativeLinkInputOperation.hpp"
#include <vix/engine/NativeToolchain.hpp>
#include "../src/WindowsArguments.hpp"
#include "Utf8TestMain.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace
{
  namespace fs = std::filesystem;
  namespace b = vix::engine::bootstrap;
  unsigned checks = 0;
  void require(bool condition, std::string_view message)
  { ++checks; if (!condition) throw std::runtime_error(std::string{message}); }
  void write(const fs::path &file, std::string_view bytes)
  {
    std::ofstream stream(file, std::ios::binary); stream << bytes; stream.close();
    require(stream.good(), "cannot write isolated MSVC bootstrap fixture");
  }
  std::string read(const fs::path &file)
  { std::ifstream stream(file, std::ios::binary); return {std::istreambuf_iterator<char>{stream}, {}}; }
  int provider(const std::vector<std::string> &arguments, const fs::path &tools)
  {
    // Controlled report provider only. No MSVC compiler or Windows SDK is
    // invoked, and fixture objects are not claimed as compiled artifacts.
    fs::path object, report, source;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const auto &argument = arguments[index];
      if (argument.starts_with("/Fo")) object = b::path_from_utf8(argument.substr(3));
      else if (argument == "/sourceDependencies" && index + 1 < arguments.size()) report = b::path_from_utf8(arguments[++index]);
      else if (argument.starts_with("/Tp")) source = b::path_from_utf8(argument.substr(3));
    }
    if (object.empty() || report.empty() || source.empty() || !fs::is_regular_file(source)) return 11;
    write(object, "controlled object fixture");
    const auto header = tools / b::path_from_utf8("SDK header Î©.h");
    const auto mode = read(tools / "mode");
    nlohmann::json value{{"Version", "1.2"}, {"Data", {{"Source", b::path_to_utf8(mode == "wrong-source" ? header : source)},
        {"Includes", nlohmann::json::array({b::path_to_utf8(header)})}}}};
    write(report, mode == "malformed" ? "incomplete-json" : value.dump());
    return 0;
  }
}

int engine_test_main(int argc, char **argv)
{
  try
  {
    if (argc > 1)
    {
      std::vector<std::string> arguments;
      for (int index = 1; index < argc; ++index) arguments.emplace_back(argv[index]);
      if (arguments.size() == 1 && arguments.front().starts_with('@'))
      {
        auto text = read(b::path_from_utf8(arguments.front().substr(1)));
        if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
        const auto parsed = vix::engine::detail::parse_windows_arguments(text, 32767, 4096);
        if (!parsed) return 12;
        arguments = *parsed;
      }
      return provider(arguments, fs::absolute(engine_test_argument_path(argv[0])).parent_path());
    }
    vix::engine::native::detail::CompilerToolQueryDirectory owner;
    require(!owner.path.empty(), "cannot own MSVC recipe test directories");
    const auto base = fs::canonical(owner.path);
    const auto source = base / b::path_from_utf8("sources Î©"), tools = base / "tool space", state = base / "state";
    fs::create_directory(source); fs::create_directory(tools);
    const auto executable = tools / engine_test_argument_path(argv[0]).filename();
    fs::copy_file(fs::absolute(engine_test_argument_path(argv[0])), executable);
    write(source / "unit.cpp", "// controlled source fixture\n");
    const auto header = tools / b::path_from_utf8("SDK header Î©.h");
    write(header, "verified-sdk-header\n"); write(tools / "mode", "valid");
    b::Recipe recipe; recipe.format = 2; recipe.host = b::host_identity(); recipe.variant = "controlled-msvc-report-fixture";
    recipe.roots = {"tools"}; recipe.localInputs = {"@root:tools@/" + b::escape_literal(b::path_to_utf8(executable.filename()))};
    recipe.sourceInputs = {{"@source@/unit.cpp", vix::engine::sha256_hex(read(source / "unit.cpp"))}};
    b::Step compile;
    compile.id = "actual-compile"; compile.directory = "@source@"; compile.machineOutput = true; compile.msvcArgumentFile = true;
    compile.outputs = {"objects/unit.obj", "objects/unit.json"};
    compile.arguments = {recipe.localInputs.front(), "/c", "/Fo@build@/objects/unit.obj", "/sourceDependencies",
        "@build@/objects/unit.json", "/Tp@source@/unit.cpp", "/DKEEP=\"quoted Î© argument\""};
    compile.compileEvidence = b::CompileEvidence{vix::engine::CompilerDependencyFormat::msvc_source_dependencies,
        recipe.sourceInputs.front().path, compile.outputs.back()};
    std::string issue;
    const auto probe = b::msvc::dependency_probe(compile, "query", "queries/unit.obj", "queries/unit.json", issue);
    require(probe.has_value(), issue);
    require(probe->step.arguments.back() == compile.arguments.back() && probe->source == compile.compileEvidence->source &&
        !probe->step.compileEvidence && !probe->step.machineOutput && probe->step.msvcArgumentFile,
        "probe lost literal compiler options, source binding or its query role");
    auto wrong = compile; wrong.arguments[2] = "/Fo@build@/other.obj";
    require(!b::msvc::dependency_probe(wrong, "query", "queries/unit.obj", "queries/unit.json", issue),
        "a contradictory object output option was admitted");
    wrong = compile; wrong.arguments[4] = "@build@/other.json";
    require(!b::msvc::dependency_probe(wrong, "query", "queries/unit.obj", "queries/unit.json", issue),
        "a contradictory report output option was admitted");
    wrong = compile; wrong.arguments.insert(wrong.arguments.end(), {"/sourceDependencies", "@build@/objects/unit.json"});
    require(!b::msvc::dependency_probe(wrong, "query", "queries/unit.obj", "queries/unit.json", issue),
        "repeated report controls were admitted");
    vix::engine::native::detail::MsvcNativeLinkCommandInput link;
    link.linker = executable; link.output = base / "fixture.exe"; link.profile = "release";
    link.platform = vix::engine::native::native_source_platform_from_compiler_target("x86_64-pc-windows-msvc");
    link.operands = {base / "fixture.obj"}; link.options = {"/OPT:REF"};
    const auto invocation = vix::engine::native::detail::make_msvc_native_link_command(link);
    require(invocation.valid(), invocation.issue);
    vix::engine::BuildTask task;
    task.id = "link"; task.kind = vix::engine::BuildTaskKind::Link; task.workingDirectory = source;
    task.command = invocation.arguments; task.outputs = {b::path_to_utf8(link.output)};
    auto request = std::make_shared<vix::engine::native::NativeLinkInputRequest>();
    request->platform = link.platform; request->operands = link.operands; task.nativeLinkInputs = request;
    const auto tuning = vix::engine::detail::native_link_input_task_options(task, issue);
    require(tuning && std::find(tuning->begin(), tuning->end(), "/OPT:REF") != tuning->end() &&
        std::none_of(tuning->begin(), tuning->end(), [](const auto &option) { return option.starts_with("/OUT:") || option.starts_with("/MACHINE:"); }),
        "shared native command admission lost tuning or leaked output controls into runtime observation");
    task.command.push_back("/OUT:" + b::path_to_utf8(base / "undeclared.exe"));
    require(!vix::engine::detail::native_link_input_task_options(task, issue) && !issue.empty(),
        "bootstrap tuning extraction bypassed native output admission");
    b::Step final;
    final.id = "final-image"; final.arguments = {recipe.localInputs.front(), "--not-executed"};
    final.directory = "@source@"; final.outputs = {"fixture.exe"}; final.machineOutput = true; final.linkImage = true;
    recipe.steps = {final}; recipe.artifacts = final.outputs; recipe.probes = {*probe};
    const auto encoded = b::encode_recipe(recipe, issue); require(encoded.has_value(), issue);
    const auto decoded = b::decode_recipe(*encoded);
    require(decoded.recipe && b::encode_recipe(*decoded.recipe, issue) == encoded, "MSVC query role lost wire compatibility");
    auto invalid = recipe; invalid.format = 1;
    require(!b::encode_recipe(invalid, issue), "legacy recipe silently accepted a new MSVC query role");
    invalid = recipe; invalid.probes.front().dependencyTarget = "undeclared.obj";
    require(!b::encode_recipe(invalid, issue), "undeclared query object was admitted");
    const auto resolved = b::resolve_recipe(recipe, source, state, {{"tools", tools}});
    require(resolved.plan.has_value(), resolved.issue);
    require(resolved.plan->format == 3 && !resolved.planFile.empty() &&
        std::any_of(resolved.plan->inputs.begin(), resolved.plan->inputs.end(), [&](const auto &input) {
          return b::path_from_utf8(b::expand(input.path, source, resolved.operation)) == header &&
              input.sha256 == vix::engine::sha256_hex(read(header));
        }), "local plan did not verify the SDK dependency reported by the owned query");
    require(std::none_of(resolved.plan->inputs.begin(), resolved.plan->inputs.end(), [&](const auto &input) {
          return b::expand(input.path, source, resolved.operation).find(b::path_to_utf8(resolved.operation)) == 0;
        }), "temporary probe objects leaked into the persistent build input closure");
    require(!fs::exists(resolved.operation / ".bootstrap-complete"), "resolution certified an unbuilt final artifact");
    for (const auto *mode : {"wrong-source", "malformed"})
    {
      write(tools / "mode", mode);
      const auto rejected = b::resolve_recipe(recipe, source, state, {{"tools", tools}});
      require(!rejected.plan && rejected.planFile.empty() && rejected.issue.find("dependency evidence does not match") != std::string::npos,
          "invalid MSVC compiler evidence produced a local plan");
      require(!fs::exists(rejected.operation / "bootstrap.plan") && !fs::exists(rejected.operation / ".bootstrap-complete"),
          "failed evidence validation left published success metadata");
    }
    std::cout << checks << " controlled MSVC bootstrap recipe checks passed; no MSVC or Windows execution was performed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
