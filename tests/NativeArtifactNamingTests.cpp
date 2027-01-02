#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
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
{
  if (!value)
  {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
struct Root
{
  fs::path path;
  Root()
  {
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
      const auto candidate =
          fs::temp_directory_path() /
          ("vix artifact naming, " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(attempt));
      if (fs::create_directory(candidate))
      {
        path = fs::canonical(candidate);
        return;
      }
    }
    throw std::runtime_error("cannot claim isolated artifact naming fixture");
  }
  ~Root()
  {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};
void write(const fs::path &file, std::string_view value)
{
  fs::create_directories(file.parent_path());
  std::ofstream stream(file, std::ios::binary);
  stream << value;
  require(stream.good(), "fixture write failed");
}
std::string read(const fs::path &file)
{
  std::ifstream stream(file, std::ios::binary);
  return {std::istreambuf_iterator<char>{stream}, {}};
}
void check(const NativeBuildResult &result)
{
  if (!result.success())
  {
    std::cerr << result.diagnostic << '\n';
    for (const auto &task : result.execution.taskResults)
      std::cerr << task.output;
  }
  require(result.success(), "named native artifact build failed");
}
const n::NativePlannedArtifact &artifact(const NativeBuildResult &result, std::string_view target)
{
  const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
                                  [&](const auto &value) { return value.target == target; });
  require(found != result.plan.artifacts.end(), "named artifact metadata is missing");
  return *found;
}
void run(const fs::path &executable, int expected)
{
  process::Command command;
  command.argv = {executable.string()};
  const auto result = process::execute(command);
  require(result.started && result.exitCode == expected, "versioned library consumer is stale or not relocatable");
}
bool compiled(const NativeBuildResult &result)
{
  return std::any_of(result.plan.tasks.begin(), result.plan.tasks.end(),
                     [](const auto &task) { return task.kind == BuildTaskKind::Compile; });
}
void aliases_match(const n::NativePlannedArtifact &value)
{
  require(!value.aliases.empty(), "versioned shared library has no declared aliases");
  for (const auto &alias : value.aliases)
    require(fs::is_symlink(fs::symlink_status(alias)) && fs::read_symlink(alias) == value.path.filename(),
            "published library alias is missing, absolute or points at another version");
}
} // namespace
int main()
{
  const auto parse = [](std::string_view fields)
  {
    return n::parse_native_manifest_text(
        std::string{
            "format=2\n[project]\nname='naming'\n[[targets]]\nname='library'\nkind='shared'\nsources=['unit.cpp']\n"} +
        std::string{fields});
  };
  const auto contract = parse("output-name='public-api'\nlibrary-prefix=''\nshared-version={version='1.2.3',abi='1'}");
  require(contract.valid() && n::validate_native_project(*contract.value).valid(),
          "valid naming declarations were rejected");
  for (const auto fields : {"shared-version={version='1.2.3'}", "shared-version={version=1,abi='0'}", "output-name=3",
                            "shared-version={version='1.2.3',abi='1',command='hidden'}"})
    require(!parse(fields).valid(), "malformed artifact declaration was accepted");
  for (const auto name : {"", "../escape", "folder/file", "CON", "name.", "NUL.so", "with:drive"})
  {
    auto invalid = *contract.value;
    invalid.targets.front().outputName = name;
    require(!n::validate_native_project(invalid).valid(), "unsafe output filename was accepted");
  }
  for (const auto version : {"", "01.2.3", "1.", "1..2", "one", "1.2.3.4.5", "1/2"})
  {
    auto invalid = *contract.value;
    invalid.targets.front().sharedVersion->abi = version;
    require(!n::validate_native_project(invalid).valid(), "invalid shared ABI identity was accepted");
  }
  for (const auto kind : {n::TargetKind::executable, n::TargetKind::static_library, n::TargetKind::interface_library})
  {
    auto invalid = *contract.value;
    invalid.targets.front().kind = kind;
    require(!n::validate_native_project(invalid).valid(),
            "versioned artifacts were invented for an incompatible target kind");
  }

  Root root, storage;
  const auto member = root.path / "library member, sources";
  write(root.path / "vix.toml", R"(format=2
[project]
name="naming-workspace"
[workspace]
members=[{name="lib",path="library member, sources"}]
[[targets]]
name="app"
kind="executable"
output-name="vix-probe"
sources=["main.cpp"]
local-uses=[{member="lib",target="beta",visibility="private"}]
)");
  write(root.path / "main.cpp", "int beta();int main(){return beta();}\n");
  write(member / "value.hpp", "inline constexpr int value=41;\n");
  write(member / "alpha.cpp", "#include \"value.hpp\"\nint alpha(){return value;}\n");
  write(member / "beta.cpp", "int alpha();int beta(){return alpha();}\n");
  auto manifest = std::string{R"(format=2
[project]
name="libraries"
[[targets]]
name="alpha"
kind="shared"
output-name="alpha, api"
library-prefix=""
shared-version={version="1.2.3",abi="1"}
sources=["alpha.cpp"]
[[targets]]
name="beta"
kind="shared"
output-name="beta_api"
shared-version={version="2.4.0",abi="2"}
sources=["beta.cpp"]
uses={private=["alpha"]}
)"};
  write(member / "vix.toml", manifest);
  NativeBuildRequest request;
  request.projectRoot = root.path;
  request.target = "app";
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.jobs = 2;
  Engine engine;
  const auto first = engine.build(request);
  check(first);
  const auto &alpha = artifact(first, "lib::alpha");
  require(alpha.path.filename() == "alpha, api.so.1.2.3" &&
              artifact(first, "lib::beta").path.filename() == "libbeta_api.so.2.4.0" &&
              artifact(first, "app").path.filename() == "vix-probe",
          "workspace identifiers leaked into explicit artifact names");
  aliases_match(alpha);
  aliases_match(artifact(first, "lib::beta"));
  run(artifact(first, "app").path, 41);
  const auto warm = engine.build(request);
  check(warm);
  require(warm.execution.tasksRun == 0, "unchanged versioned artifacts repeated native work");

  fs::remove(alpha.aliases.front());
  fs::create_symlink("wrong-version.so", alpha.aliases.front());
  const auto repaired = engine.build(request);
  check(repaired);
  aliases_match(artifact(repaired, "lib::alpha"));
  run(artifact(repaired, "app").path, 41);
  require(!compiled(repaired), "alias repair unnecessarily recompiled valid objects");
  const auto stamp = fs::last_write_time(member / "value.hpp");
  write(member / "value.hpp", "inline constexpr int value=42;\n");
  fs::last_write_time(member / "value.hpp", stamp);
  const auto changed = engine.build(request);
  check(changed);
  run(artifact(changed, "app").path, 42);
  write(member / "value.hpp", "inline constexpr int value=41;\n");
  fs::last_write_time(member / "value.hpp", stamp);
  const auto restored = engine.build(request);
  check(restored);
  run(artifact(restored, "app").path, 41);
  require(!compiled(restored), "return to cached source content recompiled versioned shared objects");

  // Obstruct an alias publication after the primary has been produced. A
  // receipt must not certify a partial set, even across a subsequent process.
  const auto blocked = artifact(restored, "lib::alpha").aliases.back();
  fs::remove(blocked);
  fs::create_directory(blocked);
  write(member / "value.hpp", "inline constexpr int value=43;\n");
  fs::last_write_time(member / "value.hpp", stamp);
  const auto failed = engine.build(request);
  require(!failed.success() && !fs::exists(fs::path{alpha.path.string() + ".vix-signature"}),
          "failed alias publication retained a successful artifact certificate");
  fs::remove(blocked);
  const auto retried = Engine{}.build(request);
  check(retried);
  aliases_match(artifact(retried, "lib::alpha"));
  run(artifact(retried, "app").path, 43);
  require(!compiled(retried), "publication retry recompiled already published objects");

  manifest.replace(manifest.find("1.2.3"), 5, "1.2.4");
  write(member / "vix.toml", manifest);
  const auto version = engine.build(request);
  check(version);
  aliases_match(artifact(version, "lib::alpha"));
  run(artifact(version, "app").path, 43);
  require(artifact(version, "lib::alpha").path.filename() == "alpha, api.so.1.2.4" && !compiled(version),
          "library version changed the compile identity or failed to update its aliases");
  const auto versionWarm = engine.build(request);
  check(versionWarm);
  require(versionWarm.execution.tasksRun == 0, "updated version did not settle to a warm build");

  write(artifact(version, "lib::alpha").path.string() + ".vix-signature", std::string(4096, 'x'));
  const auto malformedReceipt = engine.build(request);
  check(malformedReceipt);
  require(!compiled(malformedReceipt), "invalid oversized receipt forced compilation instead of link requalification");
  run(artifact(malformedReceipt, "app").path, 43);

  // Remove access to the original build context before running the relocated
  // closure. Success cannot come from an absolute path to a source/build tree.
  fs::create_directory(storage.path / "relocated");
  for (const auto &value : version.plan.artifacts)
  {
    fs::copy_file(value.path, storage.path / "relocated" / value.path.filename());
    for (const auto &alias : value.aliases)
      fs::copy_symlink(alias, storage.path / "relocated" / alias.filename());
  }
  fs::rename(version.plan.buildRoot, storage.path / "hidden-backend");
  run(storage.path / "relocated/vix-probe", 43);
  fs::rename(storage.path / "hidden-backend", version.plan.buildRoot);

  Root collision;
  write(collision.path / "unit.cpp", "int main(){return 0;}\n");
  n::NativeProject model;
  model.format = 2;
  model.name = "collisions";
  n::NativeTarget left;
  left.name = "left";
  left.sources = {"unit.cpp"};
  left.outputName = "same";
  auto right = left;
  right.name = "right";
  model.targets = {left, right};
  request = {};
  request.projectRoot = collision.path;
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.sourceProject = model;
  const auto duplicate = engine.build(request);
  require(!duplicate.success() && duplicate.execution.tasksRun == 0 &&
              duplicate.diagnostic.find("conflicting artifact") != std::string::npos,
          "two targets silently overwrote the same explicit output");
  Root hostCollision;
  write(hostCollision.path / "tool.cpp",
        "#include <cstdio>\n#ifdef LATER_TOOL\n#include <a.hpp>\n#endif\nint main(){\n#ifdef LATER_TOOL\nreturn "
        "std::fputs(\"#pragma once\\ninline constexpr int generated=2;\\n\",stdout)<0;\n#else\nreturn "
        "std::fputs(\"#pragma once\\ninline constexpr int generated=1;\\n\",stdout)<0;\n#endif\n}\n");
  write(hostCollision.path / "unit.cpp", "int main(){return 0;}\n");
  n::NativeTarget early;
  early.name = "early";
  early.sources = {"tool.cpp"};
  early.hostTool = true;
  early.defaultBuild = false;
  early.outputName = "generator";
  auto later = early;
  later.name = "later";
  later.definitions = {{n::UsageVisibility::private_, {"LATER_TOOL=1"}}};
  later.generatedIncludes = {{n::UsageVisibility::private_, "first", "."}};
  n::NativeTarget consumer;
  consumer.name = "consumer";
  consumer.sources = {"unit.cpp"};
  consumer.generatorUses = {"second"};
  n::NativeGenerator firstGenerator;
  firstGenerator.name = "first";
  firstGenerator.hostTarget = "early";
  firstGenerator.outputs = {"a.hpp"};
  firstGenerator.stdoutOutput = "a.hpp";
  auto secondGenerator = firstGenerator;
  secondGenerator.name = "second";
  secondGenerator.hostTarget = "later";
  secondGenerator.outputs = {"b.hpp"};
  secondGenerator.stdoutOutput = "b.hpp";
  n::NativeProject hostModel;
  hostModel.format = 2;
  hostModel.name = "host-collisions";
  hostModel.targets = {early, later, consumer};
  hostModel.generators = {firstGenerator, secondGenerator};
  NativeBuildRequest hostRequest; hostRequest.jobs = 2;
  hostRequest.projectRoot = hostCollision.path;
  hostRequest.compiler = VIX_ENGINE_TEST_COMPILER;
  hostRequest.host.compiler = VIX_ENGINE_TEST_COMPILER;
  hostRequest.sourceProject = hostModel;
  hostRequest.target = "consumer";
  const auto hostRejected = engine.build(hostRequest);
  require(!hostRejected.success() && hostRejected.execution.tasksRun == 0 &&
              hostRejected.diagnostic.find("host artifacts have conflicting") != std::string::npos,
          "host artifacts from separate preparation stages overwrote the same context before detecting their output "
          "collision");

  Root hostWorkspace;
  write(hostWorkspace.path / "tool.cpp",
        "#include <cstdio>\nint main(){return std::fputs(\"#pragma once\\n\",stdout)<0;}\n");
  write(hostWorkspace.path / "unit.cpp", "int main(){return 0;}\n");
  write(hostWorkspace.path / "vix.toml", R"(format=2
[project]
name="separate-host-members"
[workspace]
members=[{name="a",path="a"},{name="b",path="b"}]
[[generators]]
name="first"
tool={host-target="codegen",member="a"}
arguments=[]
inputs=[]
outputs=["a.hpp"]
stdout-output="a.hpp"
[[generators]]
name="second"
tool={host-target="codegen",member="b"}
arguments=[]
inputs=[]
outputs=["b.hpp"]
stdout-output="b.hpp"
[[targets]]
name="consumer"
kind="executable"
sources=["unit.cpp"]
output-name="generator"
generators=["first","second"]
)");
  const auto hostMemberManifest = std::string{R"(format=2
[project]
name="tools"
[[targets]]
name="codegen"
kind="executable"
sources=["tool.cpp"]
host-tool=true
)"};
  for (const auto *name : {"a", "b"})
  {
    write(hostWorkspace.path / name / "vix.toml", hostMemberManifest);
    write(hostWorkspace.path / name / "tool.cpp", read(hostWorkspace.path / "tool.cpp"));
  }
  NativeBuildRequest memberRequest; memberRequest.jobs = 2;
  memberRequest.projectRoot = hostWorkspace.path;
  memberRequest.compiler = VIX_ENGINE_TEST_COMPILER;
  memberRequest.host.compiler = VIX_ENGINE_TEST_COMPILER;
  memberRequest.target = "consumer";
  const auto separateMembers = engine.build(memberRequest);
  check(separateMembers);
  run(artifact(separateMembers, "consumer").path, 0);
  require(separateMembers.preparation.hostArtifacts.size() == 2 &&
              separateMembers.preparation.hostArtifacts.front().path !=
                  separateMembers.preparation.hostArtifacts.back().path,
          "host reservation confused equal local names in distinct workspace members");
  write(hostWorkspace.path / "a/vix.toml", hostMemberManifest + "output-name=\"generator\"\n");
  const auto separateRoles = engine.build(memberRequest);
  check(separateRoles);
  const auto hostNamed =
      std::find_if(separateRoles.preparation.hostArtifacts.begin(), separateRoles.preparation.hostArtifacts.end(),
                   [](const auto &value) { return value.path.filename() == "generator"; });
  require(hostNamed != separateRoles.preparation.hostArtifacts.end() &&
              hostNamed->path != artifact(separateRoles, "consumer").path &&
              artifact(separateRoles, "consumer").path.filename() == "generator",
          "host and target contexts were incorrectly merged by output naming");
}
