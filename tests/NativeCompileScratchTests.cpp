#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix compiler scratch " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated compiler scratch fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "cannot write compiler scratch fixture"); }
}
int main()
{
  try
  {
    Root root, cache;
    tests::EnvGuard home("HOME"); home.set(cache.path.string());
    const auto sourceRoot = root.path / "project"; fs::create_directory(sourceRoot);
    const auto protectedFile = root.path / "outside operation"; write(protectedFile, "protected");
    const auto protectedIdentity = sha256_file(protectedFile);
    write(sourceRoot / "vix.toml", "format=2\n[project]\nname='scratch'\n[[targets]]\n"
        "name='core'\nkind='static'\nsources=['unit.cpp']\n");
    write(sourceRoot / "unit.cpp", "int answer(){return 41;}\n");
    NativeBuildRequest request; request.jobs = 2; request.projectRoot = sourceRoot; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.target = "core"; request.controls.emit = n::parse_native_artifact_selection("assembly").kinds;
    const auto initial = Engine{}.build(request);
    if (!initial.success()) std::fprintf(stderr, "%s\n", initial.diagnostic.c_str());
    require(initial.success() && initial.plan.publications.size() == 1,
        "actual assembly preparation did not produce a compiler publication");
    auto plan = initial.plan;
    auto &publication = plan.publications.front();
    const auto original = sha256_file(publication.finalPath);
    require(original.has_value(), "qualified assembly output is missing");
    const auto scratch = publication.temporaryPath.parent_path() / "compiler scratch.obj";
    std::string diagnostic;
    publication.temporaryAuxiliaryOutputs.assign(65, scratch);
    require(!n::native_plan_configuration_matches(plan, diagnostic) && diagnostic.find("64") != std::string::npos,
        "compiler scratch declarations exceeded their bounded file count");
    publication.temporaryAuxiliaryOutputs = {scratch};
    const auto stage = [&] {
      fs::create_directories(publication.temporaryPath.parent_path());
      fs::copy_file(publication.finalPath, publication.temporaryPath, fs::copy_options::overwrite_existing);
      fs::copy_file(publication.finalDependencyFile, publication.temporaryDependencyFile, fs::copy_options::overwrite_existing);
    };
    ExecutionResult succeeded; succeeded.status = ExecutionStatus::Succeeded;
    stage();
    require(!n::publish_native_plan_outputs(plan, succeeded, diagnostic) && diagnostic.find("required compiler scratch") != std::string::npos,
        "missing compiler scratch certified a successful publication");
    require(sha256_file(publication.finalPath) == original && !fs::exists(publication.temporaryPath.parent_path()),
        "failed scratch publication replaced the previous artifact or retained owned staging files");
    stage(); write(scratch, "partial object");
    ExecutionResult cancelled; cancelled.status = ExecutionStatus::Cancelled;
    require(!n::publish_native_plan_outputs(plan, cancelled, diagnostic) && diagnostic.find("cancelled") != std::string::npos,
        "cancelled compiler publication was accepted");
    require(!fs::exists(scratch) && sha256_file(publication.finalPath) == original,
        "cancellation retained compiler scratch or replaced a qualified output");
    stage(); publication.temporaryAuxiliaryOutputs = {protectedFile};
    require(!n::native_plan_configuration_matches(plan, diagnostic) && diagnostic.find("operation-owned") != std::string::npos,
        "external scratch ownership was not rejected before execution");
    require(!n::publish_native_plan_outputs(plan, succeeded, diagnostic) && sha256_file(protectedFile) == protectedIdentity,
        "invalid scratch declaration deleted an external file");
    publication.temporaryAuxiliaryOutputs = {scratch, scratch}; stage(); write(scratch, "temporary object");
    require(!n::publish_native_plan_outputs(plan, succeeded, diagnostic) && diagnostic.find("unique") != std::string::npos,
        "duplicate compiler scratch outputs were accepted");
    publication.temporaryAuxiliaryOutputs = {scratch}; stage();
    fs::create_symlink(protectedFile, scratch);
    require(!n::publish_native_plan_outputs(plan, succeeded, diagnostic) && diagnostic.find("required compiler scratch") != std::string::npos &&
        sha256_file(protectedFile) == protectedIdentity && !fs::is_symlink(scratch),
        "compiler scratch symlink was followed or left behind");
    stage(); write(scratch, "temporary object");
    const auto published = n::publish_native_plan_outputs(plan, succeeded, diagnostic);
    require(published, diagnostic.c_str());
    require(!fs::exists(scratch) && !fs::exists(publication.temporaryPath.parent_path()) &&
        sha256_file(publication.finalPath) == original && sha256_file(protectedFile) == protectedIdentity,
        "successful publication exposed compiler scratch or changed the published assembly bytes");
    stage(); write(scratch, "temporary compiler-check object");
    auto checked = plan;
    checked.compilerChecks.emplace(publication.taskId, n::NativeBuildPlan::CompilerCheck{n::NativeTestKind::compile_pass, {}});
    const auto checkedPublication = n::publish_native_plan_outputs(checked, succeeded, diagnostic);
    require(checkedPublication, diagnostic.c_str());
    require(!fs::exists(scratch) && !fs::exists(publication.temporaryPath.parent_path()) &&
        sha256_file(publication.finalPath) == original, "compiler-check scratch was retained or published");
    const auto warm = Engine{}.build(request);
    require(warm.success() && warm.execution.tasksRun == 0,
        "valid compiler scratch lifecycle prevented ordinary verified assembly cache reuse");
    std::puts("compiler scratch: missing outputs, cancellation, ownership, symlinks, retry and warm reuse passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
