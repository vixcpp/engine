#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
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
        const auto next = fs::temp_directory_path() / ("vix paths \"caf\xc3\xa9\" " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot claim path definition fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "path-valued build failed");
  }
  const n::NativePlannedArtifact &artifact(const NativeBuildResult &result, std::string_view target)
  {
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(), [&](const auto &item) { return item.target == target; });
    require(found != result.plan.artifacts.end(), "path fixture artifact missing"); return *found;
  }
  void run(const fs::path &path, int expected, std::vector<std::string> arguments = {})
  {
    process::Command command; command.argv = {path.string()};
    command.argv.insert(command.argv.end(), arguments.begin(), arguments.end());
    const auto result = process::execute(command);
    require(result.started && result.exitCode == expected, "path fixture execution mismatch");
  }
  constexpr auto base = "format=2\n[project]\nname='paths'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp','unit.c']\n";
  constexpr auto helper = "[[targets]]\nname='helper'\nkind='executable'\nsources=['helper.c']\ndefault-build=false\ndefinitions={private=['HELPER_ONLY=1']}\n";
  constexpr auto reference = "[[targets.path-definitions]]\nname='HELPER_PATH'\ntarget='helper'\nvisibility='private'\n";
  bool no_target_work(const NativeBuildResult &result, std::string_view name)
  {
    return std::none_of(result.plan.tasks.begin(), result.plan.tasks.end(), [&](const auto &task) {
      return task.id.starts_with("compile:" + std::string{name} + ":") || task.id == "link:" + std::string{name};
    });
  }
}
int main()
{
  for (const auto *definition : {
      "{name='P',source='.',visibility='private'}", "{name='P',source='data',visibility='private'}",
      "{name='P',tool='c',visibility='private'}", "{name='P',tool='c++',visibility='private'}",
      "{name='P',tool='archiver',visibility='private'}", "{name='P',target='helper',visibility='private'}"})
  {
    const auto parsed = n::parse_native_manifest_text(std::string{base} + "path-definitions=[" + definition + "]\n" + helper);
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "valid path definition rejected");
  }
  for (const auto *definition : {
      "{name='P',source='.',tool='c',visibility='private'}", "{name='P',visibility='private'}",
      "{name='P',target='',visibility='private'}", "{name='P',source=42,visibility='private'}",
      "{name='P',source='.',visibility='private',unknown=true}"})
  {
    const auto parsed = n::parse_native_manifest_text(std::string{base} + "path-definitions=[" + definition + "]\n" + helper, "paths.toml");
    require(!parsed.valid() && parsed.issues.front().location && parsed.issues.front().fieldPath.find("path-definitions") != std::string::npos,
        "invalid path shape lost its field or location");
  }
  for (const auto *definition : {
      "{name='P',source='../escape',visibility='private'}", "{name='P',source='data/../x',visibility='private'}",
      "{name='P',source='/tmp/x',visibility='private'}", "{name='P',tool='linker',visibility='private'}",
      "{name='bad-name',source='.',visibility='private'}", "{name='P',target='absent',visibility='private'}",
      "{name='P',target='app',visibility='private'}", "{name='P',source='.',visibility='interface'}"})
  {
    const auto parsed = n::parse_native_manifest_text(std::string{base} + "path-definitions=[" + definition + "]\n" + helper);
    require(parsed.valid() && !n::validate_native_project(*parsed.value).valid(), "invalid path semantics accepted");
  }
  const auto duplicate = n::parse_native_manifest_text(std::string{base} + "definitions={private=['P=1']}\npath-definitions=[{name='P',source='.',visibility='private'}]\n");
  require(duplicate.valid() && !n::validate_native_project(*duplicate.value).valid(), "path definition replaced a literal macro");
  auto pure = *n::parse_native_manifest_text(std::string{base} + reference + helper).value;
  pure.targets.front().sources = {"main.c"};
  pure.targets.back().sources.clear(); pure.targets.back().artifact = "vendor/payload.a";
  pure.targets.back().kind = n::TargetKind::static_library; pure.targets.back().definitions.clear();
  const auto dataOnly = n::native_source_languages(pure, {}, "app", {}, true);
  require(dataOnly.valid() && dataOnly.c && !dataOnly.cxx, "a C++ data artifact path incorrectly required C++ compilation");
  pure.targets.front().pathDefinitions = {{n::UsageVisibility::private_, "CXX", "", "", "c++"}};
  const auto explicitTool = n::native_source_languages(pure, {}, "app", {}, true);
  require(explicitTool.valid() && explicitTool.c && explicitTool.cxx, "an explicit compiler path did not request its tool identity");
  pure.targets.front().pathDefinitions.front().source = ".";
  require(!n::validate_native_project(pure).valid(), "owned API accepted multiple path origins");
  auto cyclic = *n::parse_native_manifest_text(std::string{base} + reference + helper).value;
  cyclic.targets.back().uses = {{n::UsageVisibility::private_, "app"}};
  const auto cycleIssues = n::validate_native_project(cyclic);
  require(std::any_of(cycleIssues.issues.begin(), cycleIssues.issues.end(), [](const auto &issue) {
    return issue.code == n::ProjectValidationCode::target_cycle;
  }), "artifact availability and usage edges concealed a cycle");
  Root root;
  write(root.path / "helper.c", "#ifndef HELPER_ONLY\n#error helper usage lost\n#endif\nint main(void){return 41;}\n");
  write(root.path / "unit.c", "#include <string.h>\nint source_matches(const char*p){return strcmp(SOURCE_PATH,p)==0;}\n");
  write(root.path / "main.cpp", R"(#include <cstdio>
#include <cstring>
#ifdef HELPER_ONLY
#error artifact availability propagated compilation requirements
#endif
extern "C" int source_matches(const char*);
int main(int argc,char**argv){
 if(argc!=5||!source_matches(argv[1])||std::strcmp(SOURCE_PATH,argv[1])||std::strcmp(CC_PATH,argv[2])||std::strcmp(CXX_PATH,argv[3])||std::strcmp(AR_PATH,argv[4]))return 20;
 auto*f=std::fopen(HELPER_PATH,"rb");if(!f)return 21;std::fclose(f);return 0;
}
)");
  const std::string paths = std::string{reference} +
      "[[targets.path-definitions]]\nname='SOURCE_PATH'\nsource='.'\nvisibility='private'\n"
      "[[targets.path-definitions]]\nname='CC_PATH'\ntool='c'\nvisibility='private'\n"
      "[[targets.path-definitions]]\nname='CXX_PATH'\ntool='c++'\nvisibility='private'\n"
      "[[targets.path-definitions]]\nname='AR_PATH'\ntool='archiver'\nvisibility='private'\n";
  write(root.path / "vix.toml", std::string{base} + paths + helper);
  Root outside;
  fs::create_directory_symlink(outside.path, root.path / "foreign");
  const auto escaped = n::parse_native_manifest_text(std::string{base} +
      "path-definitions=[{name='P',source='foreign',visibility='private'}]\n" + helper);
  require(escaped.valid() && !n::validate_native_build_paths(*escaped.value, root.path).valid(), "source metadata path escaped its owning project through a symlink");
  NativeBuildRequest request; request.projectRoot = root.path; request.target = "app"; request.jobs = 2;
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  Engine engine;
  request.controls.emit = std::vector{n::NativeArtifactKind::object};
  const auto intermediate = engine.build(request); check(intermediate);
  require(no_target_work(intermediate, "helper") && !fs::exists(intermediate.plan.buildRoot / "helper"), "object emission built a metadata-only producer");
  request.controls = {};
  const auto built = engine.build(request); check(built);
  const auto helperPath = artifact(built, "helper").path;
  const auto appPath = artifact(built, "app").path;
  const auto archiver = n::resolve_native_executable("ar", root.path, nullptr);
  require(archiver.has_value(), "test archiver missing");
  run(appPath, 0, {root.path.string(), built.plan.cCompiler, built.plan.compiler, archiver->string()}); run(helperPath, 41);
  require(no_target_work(built, "app") || std::none_of(built.plan.tasks.begin(), built.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile && task.id.starts_with("compile:app:"); }),
      "final artifact selection invalidated object-only compilation with the same path values");
  const auto appBytes = sha256_file(appPath);
  for (const auto value : {42, 41, 42})
  {
    write(root.path / "helper.c", "#ifndef HELPER_ONLY\n#error helper usage lost\n#endif\nint main(void){return " + std::to_string(value) + ";}\n");
    const auto changed = engine.build(request); check(changed); run(helperPath, value);
    require(no_target_work(changed, "app") && sha256_file(appPath) == appBytes, "metadata-only producer content changes rebuilt its consumer");
  }
  const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged path graph repeated work");
  // Interface requirements preserve availability and path scope without linkage.
  write(root.path / "main.cpp", "#include <cstdio>\nint main(){auto*f=std::fopen(HELPER_PATH,\"rb\");if(!f)return 1;std::fclose(f);return 0;}\n");
  write(root.path / "vix.toml", "format=2\n[project]\nname='paths'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nuses={private=['paths']}\n"
      "[[targets]]\nname='paths'\nkind='interface'\npath-definitions=[{name='HELPER_PATH',target='helper',visibility='interface'}]\n" + std::string{helper});
  const auto inherited = engine.build(request); check(inherited); run(artifact(inherited, "app").path, 0);
  // A member's relative metadata belongs to the member, not the workspace root.
  const auto member = root.path / "member space";
  write(member / "vix.toml", "format=2\n[project]\nname='member'\n[[targets]]\nname='member'\nkind='executable'\nsources=['main.c']\npath-definitions=[{name='SOURCE_PATH',source='.',visibility='private'},{name='HELPER_PATH',target='helper',visibility='private'}]\n"
      "[[targets]]\nname='helper'\nkind='executable'\nsources=['helper.c']\ndefault-build=false\n");
  write(member / "main.c", "#include <string.h>\n#include <stdio.h>\nint main(int argc,char**argv){if(argc!=2||strcmp(SOURCE_PATH,argv[1]))return 1;FILE*f=fopen(HELPER_PATH,\"rb\");if(!f)return 2;fclose(f);return 0;}\n");
  write(member / "helper.c", "int main(void){return 41;}\n");
  write(root.path / "vix.toml", "format=2\n[project]\nname='workspace'\n[[workspace.members]]\nname='part'\npath='member space'\n");
  request.target = "part::member";
  const auto workspace = engine.build(request); check(workspace);
  require(workspace.plan.artifacts.size() == 2, "workspace artifact availability was incomplete");
  run(artifact(workspace, "part::member").path, 0, {member.string()});
  run(artifact(workspace, "part::helper").path, 41);
  auto parsed = n::parse_native_manifest_text(std::string{base} + paths + helper);
  require(parsed.valid(), "provider fixture invalid");
  std::vector<n::ResolvedNativeTarget> provider;
  for (const auto &target : parsed.value->targets)
  {
    n::ResolvedNativeTarget entry; entry.buildName = entry.localName = target.name; entry.target = target; entry.sourceRoot = root.path; entry.projectFormat = 2;
    provider.push_back(std::move(entry));
  }
  require(!n::native_source_languages(*parsed.value, provider, "app").valid(), "source provider omitted an artifact binding without rejection");
  provider.front().resolvedArtifactTargets = {"helper"};
  require(n::native_source_languages(*parsed.value, provider, "app").valid(), "valid source provider artifact binding rejected");
  provider.back().sourceRoot = member;
  require(!n::native_source_languages(*parsed.value, provider, "app").valid(), "artifact binding crossed its verified source owner");
  std::cout << "native path definitions tests passed\n";
}
