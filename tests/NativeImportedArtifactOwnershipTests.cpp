#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Process.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void write(const fs::path &path, std::string_view text)
  { std::ofstream out(path, std::ios::binary); out << text; assert(out.good()); }
  std::string read(const fs::path &path)
  { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>{in}, {}}; }
  void check(const NativeBuildResult &result)
  {
    if (!result.success()) { std::cerr << result.diagnostic << '\n'; for (const auto &task : result.execution.taskResults) std::cerr << task.output; }
    assert(result.success());
  }
  void output(const fs::path &program, std::string_view expected)
  { process::Command command; command.argv={program.string()}; const auto ran=process::execute(command); assert(ran.success() && ran.output==expected); }
}
int main()
{
  const auto root=fs::temp_directory_path() / ("vix-import-ownership-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  const std::string base="format=2\n[project]\nname=\"ownership\"\n[[targets]]\nname=\"core\"\nkind=\"static\"\nsources=[\"value.c\",\"removed.c\"]\n";
  write(root/"vix.toml",base);
  write(root/"value.c","int value(void){return 41;}\n");
  write(root/"removed.c","int removed(void){return 1;}\n");
  write(root/"main.c","#include <stdio.h>\nint value(void);int removed(void);int main(void){printf(\"%d\\n\",value()+removed());}\n");
  Engine engine; NativeBuildRequest request; request.jobs = 2;
  request.projectRoot=root;request.profile="release";request.compiler=VIX_ENGINE_TEST_COMPILER;request.cCompiler=VIX_ENGINE_TEST_C_COMPILER;request.target="core";
  auto core=engine.build(request);check(core);
  const auto archive=core.plan.artifacts.front().path;const auto original=read(archive);
  const auto manifest=[&](const fs::path &input) { return base+"[[targets]]\nname=\"imported\"\nkind=\"static\"\nlanguage=\"c\"\nartifact=\""+input.generic_string()+"\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.c\"]\nuses={private=[\"core\",\"imported\"]}\n"; };
  request.target="app";
  write(root/"vix.toml",manifest(fs::relative(archive,root)));
  const auto direct=engine.build(request);
  assert(!direct.success() && direct.execution.taskResults.empty());
  assert(direct.diagnostic.find("must not alias native target outputs")!=std::string::npos);
  assert(read(archive)==original);
  const auto input=root/"vendor.a";
  fs::create_symlink(archive,input);write(root/"vix.toml",manifest("vendor.a"));
  const auto symlink=engine.build(request);
  assert(!symlink.success() && symlink.execution.taskResults.empty());
  assert(symlink.diagnostic.find("must not alias native target outputs")!=std::string::npos);
  fs::remove(input);fs::create_hard_link(archive,input);
  auto first=engine.build(request);check(first);
  const auto program=first.context.backendDir/"app";output(program,"42\n");
  write(root/"value.c","int value(void){return 42;}\n");
  write(root/"removed.c","int unrelated(void){return 1;}\n");
  // A symlink introduced after planning must not certify inputs which the
  // pending output publications themselves will replace.
  {
    n::NativeBuildLock lock(root);assert(lock.valid());
    const auto loaded=n::read_native_project(root);assert(loaded.valid());
    const auto cTools=n::native_toolchain_identity(root,VIX_ENGINE_TEST_C_COMPILER,nullptr,n::NativeLanguage::c);
    const auto plan=n::plan_native_project(loaded.value->project,
      root,first.context.backendDir,first.plan.compiler,
      first.plan.compilerIdentity,request.profile,SanitizerMode::None,request.target,
      {},{}, {},nullptr,&cTools);
    for (const auto &issue : plan.issues) std::cerr << issue << '\n';
    assert(plan.valid() && !plan.tasks.empty());
    fs::remove(input);fs::create_symlink(archive,input);
    Options options;const auto executed=engine.execute_native_plan(plan,options);
    if (executed.success() || executed.diagnostic.find("must not alias native target outputs")==std::string::npos) std::cerr << executed.diagnostic << '\n';
    assert(!executed.success());
    assert(executed.diagnostic.find("must not alias native target outputs")!=std::string::npos);
    assert(read(archive)==original);output(program,"42\n");
  }
  fs::remove(input);fs::create_hard_link(archive,input);
  {
    n::NativeBuildLock lock(root);assert(lock.valid());
    const auto loaded=n::read_native_project(root);assert(loaded.valid());
    const auto cTools=n::native_toolchain_identity(root,VIX_ENGINE_TEST_C_COMPILER,nullptr,n::NativeLanguage::c);
    const auto plan=n::plan_native_project(loaded.value->project,
      root,first.context.backendDir,first.plan.compiler,first.plan.compilerIdentity,
      request.profile,SanitizerMode::None,request.target,{}, {}, {},nullptr,&cTools);
    assert(plan.valid() && !plan.tasks.empty());
    bool replaced=false;
    Options options;
    options.onEvent=[&](const Event &event)
    {
      if (event.kind==EventKind::TaskFinished && event.taskId=="link:app")
      { fs::remove(input);fs::create_symlink(archive,input);replaced=true; }
    };
    const auto executed=engine.execute_native_plan(plan,options);
    assert(replaced && !executed.success() && !executed.execution.taskResults.empty());
    if (executed.diagnostic.find("must not alias native target outputs")==std::string::npos) std::cerr << executed.diagnostic << '\n';
    assert(executed.diagnostic.find("must not alias native target outputs")!=std::string::npos);
    assert(read(archive)==original);output(program,"42\n");
  }
  fs::remove(input);write(input,original);
  // A distinct hardlink is an independent input: atomic publication replaces
  // the output directory entry while this input retains the old library.
  fs::remove(input);fs::create_hard_link(archive,input);
  const auto rebuilt=engine.build(request);check(rebuilt);
  assert(read(archive)!=original && read(input)==original);output(program,"43\n");
  const auto warm=engine.build(request);check(warm);assert(warm.plan.tasks.empty());
  fs::remove_all(root);
}
