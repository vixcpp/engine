#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/NativeImportedRuntime.hpp"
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
  void run(std::vector<std::string> argv, const fs::path &root)
  {
    process::Command command; command.argv = std::move(argv); command.workingDirectory = root;
    process::ObservationOptions options; options.timeout = std::chrono::seconds{20}; options.retainedBytes = 1024 * 1024;
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    const auto result = process::observe(command, options);
    require(result.started && result.exitCode == 0 && result.captureComplete && !result.timedOut && !result.interrupted,
        "cannot produce SDK archive fixture: " + result.stdoutEvidence + result.stderrEvidence);
  }
}
int main()
{
  try
  {
    n::detail::CompilerToolQueryDirectory temporary; require(!temporary.path.empty(), "cannot claim SDK budget fixture");
    const auto root = fs::canonical(temporary.path), source = root / "value.cpp", object = root / "value.o", archive = root / "sdk.a", image = root / "runtime.so";
    { std::ofstream output(source); output << "extern \"C\" int sdk_value(){return 41;}\n"; require(output.good(), "cannot write fixture source"); }
    run({VIX_ENGINE_TEST_COMPILER, "-c", source.string(), "-o", object.string()}, root);
    // Valid ELF objects may contain trailing bytes. Sparse padding exercises
    // archive admission above the image-copy budget without a large project.
    constexpr std::uintmax_t paddedSize = 65 * 1024 * 1024;
    fs::resize_file(object, paddedSize);
    run({VIX_ENGINE_TEST_ARCHIVER, "rcs", archive.string(), object.string()}, root);
    n::NativeSdkUsage usage; usage.prefix = root;
    n::NativeSdkComponent component; component.name = "Library"; component.kind = "static"; component.library = archive;
    usage.components.emplace(component.name, component);
    n::NativeBuildPlan plan; plan.projectRoot = root; plan.buildRoot = root / "build"; plan.sdkUsage = usage;
    n::NativeTarget app; app.name = "app"; app.sdkRequirements = {{n::UsageVisibility::private_, "Library"}};
    std::map<std::string, n::NativeTarget> targets{{"app", app}}; std::set<std::string> providers;
    InputFingerprintSession observations;
    const auto accepted = n::detail::append_sdk_runtime_targets(plan, targets, providers, n::NativeBuildRole::target, observations, n::native_host_source_platform());
    require(accepted, plan.issues.empty() ? "valid SDK archive was treated as a deployable runtime image" : plan.issues.front());
    require(plan.configurationInputs.size() == 1 && plan.configurationInputs.front().path == archive &&
        plan.configurationInputs.front().maximumBytes && *plan.configurationInputs.front().maximumBytes >= fs::file_size(archive),
        "archive input retention retained the smaller runtime-image budget");
    run({VIX_ENGINE_TEST_COMPILER, "-shared", "-fPIC", "-Wl,-soname,libruntime.so", source.string(), "-o", image.string()}, root);
    fs::resize_file(image, paddedSize);
    const auto digest = sha256_file(image); require(digest.has_value(), "cannot identify padded runtime fixture");
    component.kind = "shared"; component.library = image; component.runtime = n::NativeSdkRuntime{image, "libruntime.so", *digest};
    plan = {}; plan.projectRoot = root; plan.buildRoot = root / "build"; usage.components.at("Library") = component; plan.sdkUsage = usage;
    targets = {{"app", app}}; providers.clear(); InputFingerprintSession imageObservations;
    require(!n::detail::append_sdk_runtime_targets(plan, targets, providers, n::NativeBuildRole::target, imageObservations, n::native_host_source_platform()) &&
        !plan.issues.empty() && plan.issues.front().find("runtime image exceeds the 64 MiB") != std::string::npos,
        "separating archive budgets weakened the runtime-image publication limit");
    std::cout << checks << " SDK archive/image budget checks passed\n"; return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
