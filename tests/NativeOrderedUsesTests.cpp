#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/Process.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  struct Fixture
  {
    fs::path root;
    Fixture()
    {
      std::random_device random;
      for (unsigned attempt = 0; attempt < 128; ++attempt)
      {
        auto path = fs::temp_directory_path() / ("vix-ordered-uses-" + std::to_string(random()));
        if (fs::create_directory(path)) { root = std::move(path); return; }
      }
      throw std::runtime_error("cannot claim isolated ordered-uses fixture");
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(root, ignored); }
  };
  void write(const fs::path &path, std::string_view text)
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc); output << text;
    require(output.good(), "cannot write ordered-uses fixture");
  }
}

int main()
try
{
  const std::string manifest = R"(format=2
[project]
name="ordered-uses"
[[targets]]
name="A"
kind="static"
sources=["a1.cpp","a2.cpp"]
[[targets]]
name="B"
kind="static"
sources=["b.cpp"]
[[targets]]
name="rootlib"
kind="static"
sources=["root.cpp"]
uses=[{target="A",visibility="public"},{target="B",visibility="private"},{target="A",visibility="public"}]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["rootlib"]}
)";
  const auto parsed = n::parse_native_manifest_text(manifest);
  require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "ordered native uses were rejected");
  const auto &uses = parsed.value->targets[2].uses;
  require(uses.size() == 3 && uses[0].target == "A" && uses[0].visibility == n::UsageVisibility::public_ &&
      uses[1].target == "B" && uses[1].visibility == n::UsageVisibility::private_ && uses[2].target == "A",
      "native use order, visibility or significant duplicate was lost");
  const std::string prefix = "format=2\n[project]\nname='invalid'\n[[targets]]\nname='api'\nkind='interface'\n";
  for (const auto *bad : {"uses=[{target='A',visibility='unknown'}]\n", "uses=[{target='A'}]\n",
      "uses=[{target='A',visibility='interface',extra=1}]\n", "uses=['A']\n"})
  {
    const auto invalid = n::parse_native_manifest_text(prefix + bad);
    require(!invalid.valid() && invalid.issues.front().fieldPath.find("uses") != std::string::npos,
        "malformed ordered uses were admitted or lost their field diagnostic");
  }
  const auto legacy = n::parse_native_manifest_text("format=1\n[project]\nname='legacy'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nuses=[]\n");
  require(!legacy.valid() && legacy.issues.front().message.find("format 2") != std::string::npos,
      "ordered native uses silently changed the format 1 contract");
  Fixture fixture;
  write(fixture.root / "vix.toml", manifest);
  write(fixture.root / "a1.cpp", "int b();int a1(){return b();}\n");
  write(fixture.root / "a2.cpp", "int a2(){return 41;}\n");
  write(fixture.root / "b.cpp", "int a2();int b(){return a2();}\n");
  write(fixture.root / "root.cpp", "int a1();int root_value(){return a1();}\n");
  write(fixture.root / "main.cpp", "int root_value();int main(){return root_value();}\n");
  NativeBuildRequest request;
  request.projectRoot = fixture.root; request.target = "app"; request.profile = "release";
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 1;
  Engine engine;
  const auto build = [&](int expected)
  {
    const auto result = engine.build(request);
    if (!result.success()) std::cerr << result.diagnostic << '\n';
    require(result.success(), "ordered archive linkage did not build");
    const auto artifact = [&](std::string_view name) {
      const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
          [&](const auto &item) { return item.target == name; });
      require(found != result.plan.artifacts.end(), "ordered-use artifact is missing");
      return found->path;
    };
    const auto a = artifact("A").filename(), b = artifact("B").filename();
    bool publishedLink = false;
    for (const auto &publication : result.plan.publications)
    {
      if (publication.finalPath != artifact("app")) continue;
      publishedLink = true;
      std::vector<fs::path> operands;
      for (const auto &input : publication.linkInputs)
        if (input.stablePath.filename() == a || input.stablePath.filename() == b)
          operands.push_back(input.stablePath.filename());
      require(operands == std::vector<fs::path>{a, b, a}, "published link inputs lost their significant archive order");
    }
    require(publishedLink || result.execution.tasksRun == 0, "changed ordered-use artifact has no successful link publication");
    const auto executable = artifact("app").u8string();
    process::Command command; command.argv = {std::string{executable.begin(), executable.end()}};
    const auto executed = process::execute(command);
    require(executed.started && executed.exitCode == expected, "ordered archive executable has stale or incorrect behavior");
    return result;
  };
  (void)build(41);
  const auto headerTime = fs::last_write_time(fixture.root / "a2.cpp");
  write(fixture.root / "a2.cpp", "int a2(){return 42;}\n");
  fs::last_write_time(fixture.root / "a2.cpp", headerTime); (void)build(42);
  write(fixture.root / "a2.cpp", "int a2(){return 41;}\n");
  fs::last_write_time(fixture.root / "a2.cpp", headerTime);
  const auto restored = build(41);
  require(std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(),
      [](const auto &task) { return task.kind == BuildTaskKind::Compile; }), "returning to cached input repeated compilation");
  const auto warm = build(41);
  require(warm.execution.tasksRun == 0, "unchanged ordered uses repeated native work");
  std::cout << "Ordered native uses, repeated archives, ABA and warm reuse: PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
