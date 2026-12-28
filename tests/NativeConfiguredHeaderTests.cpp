#include "../src/ConfiguredHeaderTemplate.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <string_view>
#include <string>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  void rendering()
  {
    n::NativeConfiguredHeader header{n::UsageVisibility::interface_, "configuration.in", "public/config.hpp", {{"VALUE", "41"}}};
    require(!n::detail::configured_header_issue(header), "valid configured header rejected");
    std::string issue;
    const auto rendered = n::detail::render_configured_header("\xc3\xa9\r\n@VALUE@ ${ENV} @@VALUE@@\r\n", header.values, issue);
    require(rendered && *rendered == "\xc3\xa9\r\n41 ${ENV} @VALUE@\r\n", "byte substitution changed literal content or line endings");
    header.values.front().second = "@OTHER@";
    require(n::detail::render_configured_header("@VALUE@", header.values, issue) == "@OTHER@", "replacement values expanded recursively");
    require(!n::detail::render_configured_header("@MISSING@", header.values, issue) && issue.find("undeclared value") != std::string::npos,
        "an unknown placeholder was silently removed");
    require(!n::detail::render_configured_header(std::string(n::detail::configuredTemplateLimit + 1, 'x'), {}, issue), "input budget ignored");
    require(!n::detail::render_configured_header(std::string("x\0y", 3), {}, issue), "binary template accepted");
    header.values.front().second = std::string(65536, 'x');
    std::string expansion;
    for (unsigned i = 0; i < 129; ++i) expansion += "@VALUE@";
    require(!n::detail::render_configured_header(expansion, header.values, issue) && issue.find("8 MiB") != std::string::npos,
        "output expansion budget ignored");
    for (const auto *path : {"../escape.h", "/absolute.h", "C:/absolute.h", "bad\\path.h", "a/../b.hpp", "NUL.h", "con/file.h", "with space /x.h", "bad?.h", "core.a"})
    { header.output = path; require(n::detail::configured_header_issue(header).has_value(), "unsafe configured output accepted"); }
    header.output = "valid.hpp";
    header.input = ".vix/config.in";
    require(n::detail::configured_header_issue(header).has_value(), "build-state template accepted as a source input");
    header.input = "config.in";
    header.values = {{"X", "first"}, {"X", "second"}};
    require(n::detail::configured_header_issue(header).has_value(), "duplicate configuration values accepted");
  }
  const std::string manifest = R"(format=2
[project]
name="configured-header"
[[targets]]
name="config"
kind="interface"
[[targets.configured-headers]]
input="configuration.in"
output="public/value.hpp"
visibility="interface"
values={VALUE="41"}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["config"]}
[[targets]]
name="unused"
kind="executable"
default-build=false
sources=["main.cpp"]
[[targets.configured-headers]]
input="unused.in"
output="unused.hpp"
visibility="private"
)";
  void model()
  {
    auto parsed = n::parse_native_manifest_text(manifest);
    if (!parsed.valid()) for (const auto &issue : parsed.issues) std::cerr << issue.fieldPath << ": " << issue.message << '\n';
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "configured header manifest was rejected");
    require(parsed.value->targets.front().configuredHeaders.front().values.front().second == "41", "configuration value lost");
    auto invalid = *parsed.value; invalid.format = 1;
    require(!n::validate_native_project(invalid).valid(), "format-1 configured header accepted");
    invalid = *parsed.value; invalid.targets.front().configuredHeaders.front().visibility = n::UsageVisibility::private_;
    require(!n::validate_native_project(invalid).valid(), "interface target accepted a private header");
    auto unknown = manifest; unknown.insert(unknown.find("values="), "unknown=true\n");
    const auto rejected = n::parse_native_manifest_text(unknown);
    require(!rejected.valid() && rejected.issues.front().code == n::ParseErrorCode::unknown_field && rejected.issues.front().location.has_value(),
        "unknown configure field lost its structured diagnostic");
  }
#ifdef VIX_ENGINE_TEST_COMPILER
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-headers-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated configured header fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete; Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  {
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(out.good(), "fixture write failed");
  }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "configured native build failed");
  }
  void build_contract(const fs::path &root)
  {
    write(root / "vix.toml", manifest);
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    write(root / "unused.in", "@UNDECLARED_IN_AN_UNSELECTED_TARGET@\n");
    write(root / "main.cpp", "#include <public/value.hpp>\nint main(){return value;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    Engine engine;
    const auto before = engine.build(request); check(before);
    require(before.plan.configuredHeaders.size() == 1 && before.plan.configuredHeaders.front().written,
        "unselected header was configured or initial output missing");
    require(before.plan.configuredHeaders.front().visibility == n::UsageVisibility::interface_,
        "configured header output lost its usage visibility");
    const auto header = before.plan.configuredHeaders.front().path;
    const auto date = fs::last_write_time(header);
    const auto executable = before.plan.artifacts.front().path;
    const auto run = [&](int expected) {
      process::Command command; command.argv = {executable.string()};
      const auto result = process::execute(command);
      require(result.started && result.exitCode == expected, "program used a stale configured value");
    };
    run(41);
    const auto warm = engine.build(request); check(warm);
    require(warm.plan.tasks.empty() && !warm.plan.configuredHeaders.front().written && fs::last_write_time(header) == date,
        "unchanged configuration rewrote a header or started build work");
    for (const auto value : {42, 41, 42})
    {
      auto current = manifest;
      current.replace(current.find("VALUE=\"41\""), 10, "VALUE=\"" + std::to_string(value) + "\"");
      write(root / "vix.toml", current);
      const auto built = engine.build(request); check(built); run(value);
      require(built.plan.configuredHeaders.front().written, "changed configuration did not replace its output");
      if (value == 41) require(built.execution.tasksRun == 1, "returning to a cached configuration recompiled an object");
    }
    const auto headerBeforeFailure = sha256_file(header);
    const auto artifactBeforeFailure = sha256_file(executable);
    const auto staging = before.context.backendDir / ".vix-staging";
    const auto savedStaging = before.context.backendDir / ".test-saved-staging";
    fs::rename(staging, savedStaging);
    write(staging, "not a directory");
    auto blocked = manifest;
    blocked.replace(blocked.find("VALUE=\"41\""), 10, "VALUE=\"43\"");
    write(root / "vix.toml", blocked);
    const auto failedPublication = engine.build(request);
    require(!failedPublication.success() && failedPublication.diagnostic.find("atomically publish configured header") != std::string::npos &&
        sha256_file(header) == headerBeforeFailure && sha256_file(executable) == artifactBeforeFailure,
        "failed configured publication replaced a complete header or executable");
    fs::remove(staging); fs::rename(savedStaging, staging);
    blocked = manifest; blocked.replace(blocked.find("VALUE=\"41\""), 10, "VALUE=\"42\"");
    write(root / "vix.toml", blocked);
    check(engine.build(request)); run(42);
    // Imports cannot name a generated output that preparation would overwrite.
    const auto beforeAlias = sha256_file(executable);
    write(header, "!<arch>\n");
    auto aliased = blocked;
    aliased.replace(aliased.find("uses={private=[\"config\"]}"), 25, "uses={private=[\"config\",\"imported\"]}");
    aliased += "\n[[targets]]\nname=\"imported\"\nkind=\"static\"\nartifact=\"" + header.lexically_relative(root).generic_string() + "\"\n";
    write(root / "vix.toml", aliased);
    const auto rejectedAlias = engine.build(request);
    require(!rejectedAlias.success() && rejectedAlias.diagnostic.find("must not alias the configured header output tree") != std::string::npos &&
        sha256_file(header) == sha256_hex("!<arch>\n") && sha256_file(executable) == beforeAlias,
        "configuration overwrote an aliased imported library before rejecting it");
    write(root / "vix.toml", blocked); check(engine.build(request)); run(42);
    const auto templateDate = fs::last_write_time(root / "configuration.in");
    for (const auto value : {43, 44, 43})
    {
      write(root / "configuration.in", "#pragma once\ninline constexpr int value=" + std::to_string(value) + ";\n");
      fs::last_write_time(root / "configuration.in", templateDate);
      const auto changedTemplate = engine.build(request); check(changedTemplate); run(value);
    }
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    check(engine.build(request)); run(42);
    const auto executableHash = sha256_file(executable);
    write(root / "configuration.in", "@UNKNOWN@\n");
    const auto invalid = engine.build(request);
    require(!invalid.success() && invalid.diagnostic.find("undeclared value") != std::string::npos && sha256_file(executable) == executableHash,
        "bad template replaced a valid final executable");
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    const auto recovered = engine.build(request); check(recovered); run(42);
    auto plan = recovered.plan;
    write(header, "#pragma once\ninline constexpr int value=99;\n");
    const auto changed = engine.execute_native_plan(plan, {});
    require(!changed.success() && changed.execution.tasksRun == 0, "modified configured output passed plan validation");
    const auto repaired = engine.build(request); check(repaired); run(42);
    require(repaired.plan.configuredHeaders.front().written, "owned generated data was not restored");
    // Existing include-search/timestamp guards may conservatively rebuild after
    // external corruption and replacement. An unchanged subsequent build must
    // still have no work, without forging directory or header timestamps.
    const auto afterRepair = engine.build(request); check(afterRepair);
    require(afterRepair.plan.tasks.empty() && !afterRepair.plan.configuredHeaders.front().written,
        "generated data repair caused repeated build work");
    const auto foreign = root / "foreign.hpp";
    write(foreign, "do not overwrite\n");
    fs::remove(header); fs::create_symlink(foreign, header);
    const auto symlink = engine.build(request);
    require(!symlink.success() && symlink.diagnostic.find("regular owned build file") != std::string::npos,
        "symlink destination accepted");
    require(sha256_file(foreign) == sha256_hex("do not overwrite\n"), "configuration wrote through a foreign symlink");
    fs::remove(header); check(engine.build(request));
    const auto headerBeforeAlias = sha256_file(header);
    fs::remove(root / "configuration.in");
    fs::create_symlink(header, root / "configuration.in");
    const auto sourceAlias = engine.build(request);
    require(!sourceAlias.success() && sourceAlias.diagnostic.find("template resolves into Vix build state") != std::string::npos &&
        sha256_file(header) == headerBeforeAlias, "source symlink concealed an undeclared generated-input cycle");
    fs::remove(root / "configuration.in");
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    write(root / "core.cpp", "#include <secret/only.hpp>\n#include <public/core.hpp>\nint read(){return secret+exposed;}\n");
    write(root / "core.in", "#pragma once\ninline constexpr int @NAME@=@NUMBER@;\n");
    write(root / "main.cpp", "#include <public/core.hpp>\n#if __has_include(<secret/only.hpp>)\n#error private configured header leaked\n#endif\nint read();int main(){return read()==exposed+2 ? 0 : 1;}\n");
    auto transitive = manifest + R"(
[[targets]]
name="core"
kind="static"
sources=["core.cpp"]
[[targets.configured-headers]]
input="core.in"
output="secret/only.hpp"
visibility="private"
values={NAME="secret",NUMBER="2"}
[[targets.configured-headers]]
input="core.in"
output="public/core.hpp"
visibility="public"
values={NAME="exposed",NUMBER="7"}
)";
    transitive.replace(transitive.find("uses={private=[\"config\"]}"), 25, "uses={private=[\"core\"]}");
    write(root / "vix.toml", transitive);
    const auto scoped = engine.build(request); check(scoped);
    process::Command command; command.argv = {scoped.plan.artifacts.back().path.string()};
    // Artifact order follows dependency order; select the executable explicitly.
    for (const auto &artifact : scoped.plan.artifacts) if (artifact.target == "app") command.argv = {artifact.path.string()};
    require(process::execute(command).success(), "transitive public/private configured includes were not preserved");
    require(scoped.plan.configuredHeaders.size() == 2, "unused interface configuration was generated outside the selected closure");
    write(root / "vix.toml", manifest);
    write(root / "main.cpp", "#include <public/value.hpp>\nint main(){return value;}\n");
    check(engine.build(request));
    // Templates are source observations as well as generated outputs.
    plan = engine.build(request).plan;
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=88;\n");
    require(!engine.execute_native_plan(plan, {}).success(), "changed template reused a prior configuration observation");
  }
  void small_templates_contract(const fs::path &root)
  {
    std::string project = "format=2\n[project]\nname=\"small-templates\"\n[[targets]]\nname=\"headers\"\nkind=\"interface\"\n";
    for (unsigned index = 0; index < 32; ++index)
    {
      const auto name = std::to_string(index);
      write(root / (name + ".in"), "#pragma once\n");
      project += "[[targets.configured-headers]]\ninput=\"" + name + ".in\"\noutput=\"" + name + ".hpp\"\nvisibility=\"interface\"\n";
    }
    write(root / "vix.toml", project);
    NativeBuildRequest request;
    request.projectRoot = root; request.profile = "release"; request.target = "headers";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    const auto built = Engine{}.build(request); check(built);
    require(built.plan.configuredHeaders.size() == 32 && built.execution.tasksRun == 0,
        "small templates consumed one full source budget each or scheduled a compilation task");
    const auto warm = Engine{}.build(request); check(warm);
    require(warm.plan.configuredHeaders.size() == 32 && std::none_of(warm.plan.configuredHeaders.begin(), warm.plan.configuredHeaders.end(),
        [](const auto &header) { return header.written; }), "small unchanged headers were rewritten");
  }
  void c_contract(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="configured-c"
c-standard="c11"
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
[[targets.configured-headers]]
input="settings.in"
output="settings.h"
visibility="private"
values={VALUE="41"}
)");
    write(root / "settings.in", "#define VALUE @VALUE@\r\n");
    write(root / "main.c", "#include <settings.h>\nint main(void){return VALUE;}\n");
    NativeBuildRequest request;
    request.projectRoot = root; request.profile = "release";
    request.compiler = "/vix-cxx-must-not-be-used";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    const auto result = Engine{}.build(request); check(result);
    const auto &command = result.plan.tasks.front().command;
    require(std::find(command.begin(), command.end(), "-std=c11") != command.end(), "configured C header selected the C++ driver policy");
    process::Command run; run.argv = {result.plan.artifacts.front().path.string()};
    require(process::execute(run).exitCode == 41, "C compiler did not consume its generated header");
    const auto warm = Engine{}.build(request); check(warm);
    require(warm.plan.tasks.empty() && !warm.plan.configuredHeaders.front().written, "unchanged C configuration started work");
  }
  void concurrent_contract(const fs::path &root)
  {
    write(root / "vix.toml", manifest);
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    write(root / "unused.in", "@UNUSED@\n");
    write(root / "main.cpp", "#include <public/value.hpp>\nint main(){return value;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    std::promise<void> start;
    const auto gate = start.get_future().share();
    auto first = std::async(std::launch::async, [&] { gate.wait(); return Engine{}.build(request); });
    auto second = std::async(std::launch::async, [&] { gate.wait(); return Engine{}.build(request); });
    start.set_value();
    const auto a = first.get(); const auto b = second.get(); check(a); check(b);
    require(a.execution.tasksRun + b.execution.tasksRun == 2, "concurrent preparations duplicated compilation or linkage");
    require(a.plan.configuredHeaders.front().written != b.plan.configuredHeaders.front().written,
        "concurrent preparations did not reuse complete configured data");
    process::Command command; command.argv = {a.plan.artifacts.front().path.string()};
    require(process::execute(command).exitCode == 41, "concurrent build published inconsistent generated data");
  }
  void execution_mutation_contract(const fs::path &root, const std::string &compiler)
  {
    write(root / "vix.toml", manifest);
    write(root / "configuration.in", "#pragma once\ninline constexpr int value=@VALUE@;\n");
    write(root / "unused.in", "@UNUSED@\n");
    write(root / "main.cpp", "#include <public/value.hpp>\nint main(){return value;}\n");
    write(root / "mutation-observed", "no");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = compiler; request.profile = "release";
    Engine engine;
    const auto baseline = engine.build(request); check(baseline);
    const auto executable = baseline.plan.artifacts.front().path;
    const auto previous = sha256_file(executable);
    auto changed = manifest;
    changed.replace(changed.find("VALUE=\"41\""), 10, "VALUE=\"42\"");
    changed.insert(changed.find("uses={private="), "definitions={private=[\"VIX_MUTATE_HEADER=1\"]}\n");
    write(root / "vix.toml", changed);
    const auto modified = engine.build(request);
    if (modified.success() || modified.diagnostic.find("configuration input changed") == std::string::npos)
    { std::cerr << modified.diagnostic << '\n'; for (const auto &task : modified.execution.taskResults) std::cerr << task.output; }
    require(!modified.success() && modified.diagnostic.find("configuration input changed") != std::string::npos,
        "real compiler mutation did not report the required configuration-input failure");
    require(sha256_file(root / "mutation-observed") == sha256_hex("yes") &&
        std::any_of(modified.execution.taskResults.begin(), modified.execution.taskResults.end(), [](const auto &task) {
          return task.taskId.starts_with("compile:") && task.started && task.exitCode == 0;
        }), "mutation fixture did not reach a successful real compilation");
    require(sha256_file(executable) == previous, "modified generated input published over the previous executable");
    changed = manifest; changed.replace(changed.find("VALUE=\"41\""), 10, "VALUE=\"42\"");
    write(root / "vix.toml", changed);
    const auto recovered = engine.build(request); check(recovered);
    process::Command command; command.argv = {recovered.plan.artifacts.front().path.string()};
    require(process::execute(command).exitCode == 42, "build did not recover after concurrent generated input modification");
    const auto warm = engine.build(request); check(warm);
    require(warm.plan.tasks.empty(), "recovered configuration did not become current");
  }
#endif
}
int main(int argc, char **argv)
{
#ifdef VIX_ENGINE_TEST_COMPILER
  if (argc > 1)
  {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (std::find(arguments.begin(), arguments.end(), "-c") != arguments.end() &&
        std::find(arguments.begin(), arguments.end(), "-DVIX_MUTATE_HEADER=1") != arguments.end())
    {
      bool modified = false;
      for (std::size_t index = 0; index + 1 < arguments.size(); ++index)
        if (arguments[index] == "-I" && arguments[index + 1].find(".vix-generated") != std::string::npos)
        {
          write(fs::path{arguments[index + 1]} / "public/value.hpp", "#pragma once\ninline constexpr int value=99;\n");
          write("mutation-observed", "yes");
          modified = true; break;
        }
      if (!modified) return 222;
    }
    process::Command command; command.argv = {VIX_ENGINE_TEST_COMPILER};
    command.argv.insert(command.argv.end(), arguments.begin(), arguments.end());
    const auto result = process::execute(command);
    std::cout << result.output; return result.exitCode;
  }
#else
  (void)argc; (void)argv;
#endif
  rendering(); model();
#ifdef VIX_ENGINE_TEST_COMPILER
  Root root; build_contract(root.path);
  execution_mutation_contract(root.path / "execution", fs::absolute(argv[0]).string());
  concurrent_contract(root.path / "concurrent");
  c_contract(root.path / "c");
  small_templates_contract(root.path / "small");
#endif
}
