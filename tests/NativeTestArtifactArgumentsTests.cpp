#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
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
        const auto next = fs::temp_directory_path() / ("vix test artifact arguments " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot claim test artifact fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "test artifact fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    require(result.success(), "test artifact fixture build failed");
  }
  constexpr auto project = "format=2\n[project]\nname='artifact-tests'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n"
      "[[targets]]\nname='fixture'\nkind='executable'\nsources=['fixture.cpp']\n"
      "[[targets]]\nname='archive'\nkind='static'\nsources=['unit.cpp']\n"
      "[[targets]]\nname='shared'\nkind='shared'\nsources=['unit.cpp']\n";
  constexpr auto registration = "[[tests]]\nname='consume'\ntarget='app'\narguments=['--artifacts','']\n"
      "artifact-arguments=[{position=1,target='fixture'},{position=2,target='archive'},{position=3,target='shared'}]\n";
}
int main()
{
  const auto parsed = n::parse_native_manifest_text(std::string{project} + registration);
  require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "artifact argument model rejected");
  auto model = *parsed.value;
  const auto invalid = [&](std::string_view reason) {
    const auto issues = n::validate_native_project(model);
    require(std::any_of(issues.issues.begin(), issues.issues.end(), [&](const auto &issue) {
      return issue.code == n::ProjectValidationCode::invalid_test && issue.subject.find("artifact-arguments") != issue.subject.npos &&
          issue.message.find(reason) != issue.message.npos;
    }), "invalid artifact argument lost its expected reason");
    model = *parsed.value;
  };
  model.tests.front().artifactArguments.back().position = 1; invalid("distinct");
  model.tests.front().artifactArguments.back().position = 5; invalid("within");
  model.tests.front().artifactArguments.front().target = "missing"; invalid("declared target");
  model.targets[1].kind = n::TargetKind::interface_library; model.targets[1].sources.clear(); invalid("interface or host tool");
  model.targets[1].hostTool = true; invalid("interface or host tool");
  model.tests.front().kind = n::NativeTestKind::compile_pass; invalid("run test");
  model.tests.front().artifactArguments.resize(257); invalid("256");
  for (const auto *shape : {"[{position=-1,target='fixture'}]", "[{position=4294967296,target='fixture'}]",
      "[{position=0,target=17}]", "[{target='fixture'}]", "[{position='zero',target='fixture'}]",
      "[{position=0,target='fixture',unknown=1}]"})
  {
    const auto bad = n::parse_native_manifest_text(std::string{project} + "[[tests]]\nname='bad'\ntarget='app'\nartifact-arguments=" + shape, "artifact-tests.toml");
    require(!bad.valid() && bad.issues.front().location && bad.issues.front().fieldPath.find("artifact-arguments") != bad.issues.front().fieldPath.npos,
        "invalid artifact argument shape lost its field or location");
  }
  n::TestRegistration literal{"virtual", "app", {"first", "", "last"}};
  literal.runner = {"runner with spaces", "literal;$<CONFIG>"};
  literal.artifactArguments = {{3, "windows"}, {1, "unicode"}};
  std::map<std::string, fs::path> paths{{"windows", fs::path{"C:/virtual tree/a.exe"}}, {"unicode", fs::path{u8"virtual sources/\u00e9 \u03bb.so"}}};
  const auto resolved = n::resolve_native_test_invocation(literal, "program with spaces", paths);
  const auto unicode = paths.at("unicode").u8string();
  const std::vector<std::string> expected{"runner with spaces", "literal;$<CONFIG>", "program with spaces", "first",
      std::string{reinterpret_cast<const char *>(unicode.data()), unicode.size()}, "", "C:/virtual tree/a.exe", "last"};
  require(resolved.valid() && resolved.arguments == expected, "literal argv order or path bytes changed");
  std::vector<std::future<n::NativeTestInvocation>> calls;
  for (unsigned index = 0; index < 8; ++index)
    calls.push_back(std::async(std::launch::async, [&] { return n::resolve_native_test_invocation(literal, "program with spaces", paths); }));
  for (auto &call : calls) { const auto value = call.get(); require(value.valid() && value.arguments == expected, "concurrent artifact argument resolution changed its result"); }
  require(!n::resolve_native_test_invocation(literal, "program", {}).valid(), "missing producer binding was silently omitted");
  bool rejected = false;
  try { (void)n::make_native_test_arguments(literal, "program"); } catch (const std::invalid_argument &) { rejected = true; }
  require(rejected, "legacy binding API silently dropped artifact arguments");
  n::TestRegistration oversized{"bound", "app"}; oversized.artifactArguments = {{0, "binary"}};
  const auto tooLong = n::resolve_native_test_invocation(oversized, "app", {{"binary", fs::path{std::string(65537, 'a')}}});
  require(!tooLong.valid() && tooLong.arguments.empty() && tooLong.issue.find("64 KiB") != tooLong.issue.npos,
      "oversized artifact path bypassed its binding limit");
  for (std::uint32_t index = 1; index < 17; ++index) oversized.artifactArguments.push_back({index, "binary"});
  const auto tooManyBytes = n::resolve_native_test_invocation(oversized, "app", {{"binary", fs::path{std::string(65536, 'a')}}});
  require(!tooManyBytes.valid() && tooManyBytes.arguments.empty() && tooManyBytes.issue.find("1 MiB") != tooManyBytes.issue.npos,
      "artifact path set bypassed its aggregate binding budget");
  require(!n::resolve_native_test_invocation(literal, {}, paths).valid(), "empty test executable binding was accepted");
  paths.clear(); literal.arguments.clear(); literal.runner.clear(); literal.artifactArguments.clear();
  require(resolved.arguments == expected, "resolved argv borrowed caller storage");
  // Explicit build roots can include an imported artifact; defaults still omit it.
  auto importedModel = model;
  n::NativeTarget imported; imported.name = "imported"; imported.kind = n::TargetKind::static_library; imported.artifact = "vendor.a";
  importedModel.targets.push_back(imported);
  const auto explicitRoots = n::resolve_targets(importedModel.targets, {}, {"app", "imported"});
  const auto defaultRoots = n::resolve_targets(importedModel.targets, {}, {});
  require(explicitRoots.valid() && explicitRoots.selected.contains("imported") && !defaultRoots.selected.contains("imported"), "explicit artifact roots were confused with default compilation roots");
  require(!n::resolve_targets(importedModel.targets, {}, {"missing"}).valid(), "unknown explicit build root was ignored");
  importedModel.targets.front().sources = {"main.c"};
  const auto dataLanguages = n::native_source_languages(importedModel, {}, {}, {"app", "imported"});
  require(dataLanguages.valid() && dataLanguages.c && !dataLanguages.cxx, "a C-only test required C++ for an imported data argument");
  importedModel.targets.front().uses = {{n::UsageVisibility::private_, "imported"}};
  const auto linkLanguages = n::native_source_languages(importedModel, {}, {}, {"app", "imported"});
  require(linkLanguages.valid() && linkLanguages.cxx, "data argument handling hid a real C++ linkage requirement");
  Root root;
  write(root.path / "vix.toml", std::string{project} + registration);
  write(root.path / "fixture.cpp", "int main(){return 41;}\n");
  write(root.path / "unit.cpp", "int unit(){return 41;}\n");
  write(root.path / "main.cpp", R"(#include <cstdio>
#include <cstring>
int main(int argc,char**argv){if(argc!=6||std::strcmp(argv[1],"--artifacts")||*argv[5])return 10;for(int i=2;i<=4;++i){auto*f=std::fopen(argv[i],"rb");if(!f)return 11;std::fclose(f);}std::puts("artifact arguments reached consumer");return 0;}
)");
  NativeBuildRequest request; request.projectRoot = root.path; request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
  Engine engine; const auto built = engine.build(request); check(built);
  std::map<std::string, fs::path> produced;
  for (const auto &artifact : built.plan.artifacts) produced.emplace(artifact.target, artifact.path);
  require(produced.size() == 4, "independent build did not produce all fixture artifact kinds");
  const auto invocation = n::resolve_native_test_invocation(parsed.value->tests.front(), produced.at("app"), produced);
  require(invocation.valid(), "independent consumer could not bind actual artifacts");
  Options options; BuildTask task; task.id = "test:consume"; task.command = invocation.arguments; task.workingDirectory = root.path;
  options.tasks.push_back(std::move(task));
  const auto executed = engine.execute(options);
  require(executed.success() && executed.tasksRun == 1 && executed.taskResults.front().output.find("artifact arguments reached consumer") != std::string::npos,
      "independent Engine test did not execute the bound consumer");
  const auto warm = engine.build(request); check(warm); require(warm.execution.tasksRun == 0, "binding test artifacts repeated build work");
  std::cout << "native test artifact argument tests passed\n";
}
