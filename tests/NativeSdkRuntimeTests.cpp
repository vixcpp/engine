#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view bytes)
  { std::ofstream output(file, std::ios::binary); output << bytes; output.close(); require(output.good(), "cannot write fixture"); }
  void command(std::vector<std::string> args, const fs::path &root, int exit = 0)
  {
    process::Command request; request.argv = std::move(args); request.workingDirectory = root;
    process::ObservationOptions options; options.timeout = std::chrono::seconds{20}; options.retainedBytes = 1024 * 1024;
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    const auto result = process::observe(request, options);
    require(result.started && result.exitCode == exit && result.captureComplete && result.evidenceComplete &&
        !result.interrupted && !result.timedOut, "fixture command failed: " + result.stdoutEvidence + result.stderrEvidence);
  }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
      for (const auto &task : result.execution.taskResults) std::cerr << task.stderrEvidence << '\n';
    require(result.success(), "native SDK consumer failed: " + result.diagnostic);
  }
}
int main()
{
  try
  {
    n::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated SDK runtime fixture");
    const auto root = fs::canonical(temporary.path), sdk = root / "SDK images", project = root / "consumer", relocated = root / "relocated";
    fs::create_directory(sdk); fs::create_directory(project); fs::create_directory(relocated);
    const auto leaf = sdk / "leaf.data", provider = sdk / "provider.data";
    write(sdk / "leaf.cpp", "extern \"C\" int leaf(){return 41;}\n");
    write(sdk / "provider.cpp", "extern \"C\" int leaf();extern \"C\" int provider(){return leaf();}\n");
    command({VIX_ENGINE_TEST_COMPILER, "-shared", "-fPIC", "-Wl,-soname,libleaf.so", (sdk / "leaf.cpp").string(), "-o", leaf.string()}, sdk);
    command({VIX_ENGINE_TEST_COMPILER, "-shared", "-fPIC", "-Wl,-soname,libprovider.so,-rpath,$ORIGIN", (sdk / "provider.cpp").string(), leaf.string(), "-o", provider.string()}, sdk);
    write(project / "main.cpp", "extern \"C\" int provider();int main(){return provider()==41?0:1;}\n");
    write(project / "vix.toml", "format=2\n[project]\nname=\"SDK-runtime\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nsdk={private=[\"Provider\"]}\n");
    n::NativeSdkUsage usage; usage.prefix = sdk; usage.fingerprint = sha256_hex("verified fixture SDK");
    n::NativeSdkComponent component; component.name = "Provider"; component.kind = "shared"; component.library = provider;
    component.runtime = n::NativeSdkRuntime{provider, "libprovider.so", *sha256_file(provider)};
    component.managedRequirements = {"Leaf"}; usage.components.emplace(component.name, component);
    usage.managedLibraries.emplace("Leaf", leaf); usage.managedLibraryDigests.emplace("Leaf", *sha256_file(leaf));
    usage.managedRuntimes.emplace("Leaf", n::NativeSdkRuntime{leaf, "libleaf.so", *sha256_file(leaf)});
    const auto toolchain = n::native_toolchain_identity(project, VIX_ENGINE_TEST_COMPILER);
    require(!n::native_toolchain_observation_diagnostic(toolchain, n::NativeLanguage::cxx), "cannot observe fixture toolchain");
    usage.libstdcxxAbi = toolchain.libstdcxxAbi;
    usage.targetPlatform = n::native_source_platform_from_compiler_target(toolchain.compilerTarget);
    usage.cxxStandardLibrary = toolchain.cxxStandardLibrary;
    n::NativeSdkComponent unused; unused.name = "Unused"; unused.kind = "shared"; unused.library = sdk / "not-acquired-unused-library";
    usage.components.emplace(unused.name, unused);
    NativeBuildRequest request; request.projectRoot = project; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.usage = usage; request.profile = "release"; request.jobs = 1;
    const auto built = Engine{}.build(request); check(built);
    require(built.plan.runtimeRequirements.size() == 1 && built.plan.runtimeRequirements.front().names.size() == 2,
        "component and managed runtime images did not use one closed publisher");
    {
      auto collision = built.plan;
      require(collision.artifacts.size() == 1, "SDK ownership fixture selected an unexpected artifact set");
      collision.artifacts.front().path = provider;
      std::string issue;
      require(!n::native_plan_artifact_ownership_matches(collision, issue) && issue.find("must not alias") != issue.npos,
          "SDK source image was allowed to alias an Engine-owned target output");
    }
    const auto artifact = built.plan.runtimeRequirements.front().artifact;
    command({artifact.string()}, project);
    const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged SDK consumer repeated native work");
    const auto previous = sha256_file(artifact);
    request.usage->managedRuntimes.at("Leaf").sha256 = std::string(64, '0');
    const auto corrupted = Engine{}.build(request);
    require(!corrupted.success() && corrupted.diagnostic.find("expected content") != std::string::npos &&
        corrupted.execution.tasksRun == 0 && sha256_file(artifact) == previous, "runtime digest mismatch was not a safe admission failure");
    request.usage = usage; request.usage->components.at("Provider").managedRequirements.clear();
    request.usage->managedLibraries.clear(); request.usage->managedLibraryDigests.clear(); request.usage->managedRuntimes.clear();
    const auto incomplete = Engine{}.build(request);
    require(!incomplete.success() && incomplete.diagnostic.find("declared runtime closure") != std::string::npos &&
        sha256_file(artifact) == previous, "unprovided SDK image dependency was silently resolved from the host");
    request.usage = usage; request.outputPath = relocated / "consumer";
    request.controls.emit = std::vector{n::NativeArtifactKind::artifact};
    n::NativeProject standalone; standalone.format = 2; standalone.name = "standalone-sdk";
    n::NativeTarget source; source.name = "app"; source.sources = {"main.cpp"}; source.sdkRequirements = {{n::UsageVisibility::private_, "Provider"}};
    standalone.targets.push_back(source); request.sourceProject = standalone;
    const auto output = Engine{}.build(request); check(output);
    require(output.emittedArtifacts.size() == 1 && output.emittedArtifacts.front().path == *request.outputPath,
        "SDK consumer output was not relocated");
    command({request.outputPath->string()}, relocated);
    const auto &runtime = output.plan.runtimeRequirements.front();
    require(sha256_file(relocated / ".vix-runtime" / runtime.directory.filename() / "libprovider.so") == component.runtime->sha256,
        "relocated SDK output lost its verified runtime image");
    const auto owned = built.plan.runtimeRequirements.front().directory / "libleaf.so";
    const auto saved = root / "saved-leaf"; fs::copy_file(owned, saved);
    write(owned, "corrupted runtime image");
    request.outputPath.reset(); request.controls.emit.reset(); request.sourceProject.reset();
    const auto damaged = Engine{}.build(request);
    require(!damaged.success() && damaged.diagnostic.find("changed outside Vix") != std::string::npos &&
        sha256_file(artifact) == previous, "owned bundle corruption was silently repaired or certified");
    fs::copy_file(saved, owned, fs::copy_options::overwrite_existing);
    const auto recovered = Engine{}.build(request); check(recovered); require(recovered.execution.tasksRun == 0, "valid fixture restoration lost warm reuse");
    std::cout << checks << " real ELF SDK runtime checks passed\n"; return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
