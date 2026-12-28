#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary);output<<text;assert(output.good()); }
  std::string read(const fs::path &path)
  { std::ifstream input(path,std::ios::binary);return {std::istreambuf_iterator<char>{input},{}}; }
  void check(const NativeBuildResult &built)
  {
    if (!built.success())
    { std::cerr<<built.diagnostic<<'\n';for(const auto &task:built.execution.taskResults)std::cerr<<task.output; }
    assert(built.success());
  }
  void output(const fs::path &program,std::string_view expected)
  { process::Command command;command.argv={program.string()};const auto ran=process::execute(command);assert(ran.success()&&ran.output==expected); }
  auto compiles(const NativeBuildResult &built)
  { return std::count_if(built.plan.tasks.begin(),built.plan.tasks.end(),[](const auto &task){return task.kind==BuildTaskKind::Compile;}); }
}
int main()
{
  const auto root=fs::temp_directory_path()/("vix-shared-link,root: space-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  write(root/"vix.toml",R"(format=1
[project]
name="shared-inputs"
[[targets]]
name="base"
kind="shared"
sources=["base.cpp"]
[[targets]]
name="middle"
kind="shared"
sources=["middle.cpp"]
uses={private=["base"]}
[[targets]]
name="upper"
kind="shared"
sources=["upper.cpp"]
uses={private=["middle"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["upper"]}
)");
  const std::string originalBase="int base(){return 41;} int extra(){return 0;}\n";
  const std::string originalMiddle="int base();int extra();int middle(){return base()+extra()+0;}\n";
  write(root/"base.cpp",originalBase);write(root/"middle.cpp",originalMiddle);
  write(root/"upper.cpp","int middle();int upper(){return middle();}\n");
  write(root/"main.cpp","#include <cstdio>\nint upper();int main(){std::printf(\"%d\\n\",upper());}\n");
  NativeBuildRequest request;request.projectRoot=root;request.profile="release";
  request.compiler=VIX_ENGINE_TEST_COMPILER;request.target="app";request.jobs=2;
  Engine engine;
  const auto first=engine.build(request);check(first);
  const auto program=first.context.backendDir/"app";output(program,"41\n");
  const auto application=std::find_if(first.plan.publications.begin(),first.plan.publications.end(),[](const auto &item){return item.taskId=="link:app";});
  assert(application!=first.plan.publications.end());
  assert(std::any_of(application->linkInputs.begin(),application->linkInputs.end(),[&](const auto &input){return input.stablePath==first.context.backendDir/"libbase.so";}));
  const auto warm=engine.build(request);check(warm);assert(warm.plan.tasks.empty());
  const auto middleTime=fs::last_write_time(root/"middle.cpp");
  auto changedMiddle=originalMiddle;changedMiddle[changedMiddle.find("+0")+1]='1';
  write(root/"middle.cpp",changedMiddle);fs::last_write_time(root/"middle.cpp",middleTime);
  const auto mixed=engine.build(request);check(mixed);assert(compiles(mixed)==1);output(program,"42\n");
  write(root/"middle.cpp",originalMiddle);fs::last_write_time(root/"middle.cpp",middleTime);
  const auto restored=engine.build(request);check(restored);assert(compiles(restored)==0);output(program,"41\n");
  const auto middle=first.context.backendDir/"libmiddle.so";
  const auto upper=first.context.backendDir/"libupper.so";
  const auto middleBytes=read(middle),upperBytes=read(upper);
  const auto baseTime=fs::last_write_time(root/"base.cpp");
  auto changedBase=originalBase;changedBase.replace(changedBase.find("41"),2,"42");
  write(root/"base.cpp",changedBase);fs::last_write_time(root/"base.cpp",baseTime);
  request.target="middle";check(engine.build(request));
  request.target="upper";check(engine.build(request));
  // Private dependency content is not embedded into these shared libraries.
  // Its actual identity must still reach the final executable's link receipt.
  assert(read(middle)==middleBytes&&read(upper)==upperBytes);
  request.target="app";const auto indirect=engine.build(request);check(indirect);
  assert(indirect.plan.tasks.size()==1&&indirect.plan.tasks.front().kind==BuildTaskKind::Link);
  output(program,"42\n");
  const auto current=engine.build(request);check(current);assert(current.plan.tasks.empty());
  const auto previousProgram=sha256_file(program);
  auto brokenBase=changedBase;brokenBase.replace(brokenBase.find("extra"),5,"spare");
  write(root/"base.cpp",brokenBase);fs::last_write_time(root/"base.cpp",baseTime);
  request.target="middle";const auto brokenMiddle=engine.build(request);
  if (brokenMiddle.success())
  {
    request.target="upper";const auto brokenUpper=engine.build(request);
    if (brokenUpper.success())
    {
      // Removing an export can change middle's undefined symbol type.
      // The direct input of app still has exactly the previous bytes.
      assert(read(upper)==upperBytes);
      request.target="app";
      for(int retry=0;retry<2;++retry)
      {
        const auto failed=engine.build(request);
        assert(!failed.success());
        assert(failed.plan.tasks.size()==1&&failed.plan.tasks.front().kind==BuildTaskKind::Link);
        assert(std::any_of(failed.execution.taskResults.begin(),failed.execution.taskResults.end(),[](const auto &task){return task.output.find("extra")!=std::string::npos;}));
        assert(sha256_file(program)==previousProgram);
      }
    }
    else
      assert(std::any_of(brokenUpper.execution.taskResults.begin(),brokenUpper.execution.taskResults.end(),[](const auto &task){return task.output.find("extra")!=std::string::npos;}));
  }
  else
    assert(std::any_of(brokenMiddle.execution.taskResults.begin(),brokenMiddle.execution.taskResults.end(),[](const auto &task){return task.output.find("extra")!=std::string::npos;}));
  write(root/"base.cpp",originalBase);fs::last_write_time(root/"base.cpp",baseTime);
  request.target="app";check(engine.build(request));output(program,"41\n");
  const auto final=engine.build(request);check(final);assert(final.plan.tasks.empty());
  assert(!std::any_of(fs::recursive_directory_iterator(first.context.backendDir),fs::recursive_directory_iterator{},[](const auto &entry){return entry.path().filename().string().starts_with(".vix-tmp-");}));
  // A separate evidence traversal must not spend the ordered linker-argument
  // budget a second time on a valid, entirely static/interface closure.
  write(root/"large.cpp","int main(){return 0;}\n");
  vix::engine::native::NativeProject large;
  large.name="large-interface-closure";
  constexpr int count=35000;
  for(int index=0;index<count;++index)
  {
    vix::engine::native::NativeTarget target;
    target.name="interface"+std::to_string(index);
    target.kind=vix::engine::native::TargetKind::interface_library;
    if(index)target.uses.push_back({vix::engine::native::UsageVisibility::interface_,"interface"+std::to_string(index-1)});
    large.targets.push_back(std::move(target));
  }
  vix::engine::native::NativeTarget applicationTarget;
  applicationTarget.name="large-app";applicationTarget.sources={"large.cpp"};
  applicationTarget.uses.push_back({vix::engine::native::UsageVisibility::private_,"interface"+std::to_string(count-1)});
  large.targets.push_back(std::move(applicationTarget));
  const auto planned=vix::engine::native::plan_native_project(large,root,
      first.context.backendDir/"large-graph",VIX_ENGINE_TEST_COMPILER,
      "isolated-planning-fixture","release",SanitizerMode::None,"large-app");
  for(const auto &issue:planned.issues)std::cerr<<issue<<'\n';
  assert(planned.valid());
  fs::remove_all(root);
}
