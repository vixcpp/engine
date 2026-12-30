#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeValidation.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}
int main()
{
  try
  {
    const std::string base = "format=2\n[project]\nname='policies'\n[[targets]]\nname='app'\n"
        "kind='executable'\nsources=['main.cpp']\n[[tests]]\nname='first'\ntarget='app'\n";
    const auto parsed = n::parse_native_manifest_text(base + "skip-exit-code=77\nrun-serial=true\n");
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "valid run policies rejected");
    auto registration = parsed.value->tests.front();
    require(registration.skipExitCode == 77 && registration.runSerial, "run policies lost during parsing");
    require(n::native_test_exit_is_skipped(registration, 77) && !n::native_test_exit_is_skipped(registration, 0) &&
        !n::native_test_exit_is_skipped(registration, 7), "skip status inferred from an unrelated normal exit");
    registration.expectedExitCode = 17; registration.skipExitCode = 0;
    require(n::native_test_exit_is_skipped(registration, 0) && !n::native_test_exit_is_skipped(registration, 17), "distinct zero skip policy rejected");
    registration.skipExitCode = 17;
    require(!n::native_test_exit_is_skipped(registration, 17), "ambiguous skip policy accepted");
    for (const auto *declaration : {"skip-exit-code=0", "skip-exit-code=256", "skip-exit-code=-1",
        "skip-exit-code='77'", "run-serial=1", "kind='compile-pass'\nskip-exit-code=77",
        "kind='compile-pass'\nrun-serial=true"})
    {
      const auto invalid = n::parse_native_manifest_text(base + declaration + "\n");
      const auto field = std::string_view{declaration}.find("skip-exit-code") != std::string_view::npos ? "skip-exit-code" : "run-serial";
      require(!invalid.valid() && !invalid.issues.empty() && invalid.issues.front().fieldPath.find(field) != std::string::npos,
          "invalid run policy accepted or failed for an unrelated field");
    }
    auto legacy = base; legacy.replace(legacy.find("format=2"), 8, "format=1");
    require(!n::parse_native_manifest_text(legacy + "run-serial=true\n").valid(), "legacy manifest accepted new run policy");
    for (const auto value : {-1, 0, 256})
    {
      auto project = *parsed.value; project.tests.front().skipExitCode = value;
      const auto rejected = n::validate_native_project(project);
      require(!rejected.valid() && std::any_of(rejected.issues.begin(), rejected.issues.end(), [](const auto &issue) {
        return issue.code == n::ProjectValidationCode::invalid_test && issue.subject == "first.skip-exit-code";
      }), "C++ model bypassed skip policy validation or failed for an unrelated reason");
    }
    const auto conditional = n::parse_native_manifest_text(base + "when={os=['linux'],architecture=['x86_64']}\n");
    require(conditional.valid() && n::validate_native_project(*conditional.value).valid(), "valid test eligibility rejected");
    std::vector<n::TestRegistration> eligibleTests{conditional.value->tests.front(), {"any", "app"}, {"windows", "app"}};
    eligibleTests.back().operatingSystems = {n::NativeOperatingSystem::windows};
    std::vector<const n::TestRegistration *> choices;
    for (const auto &test : eligibleTests) choices.push_back(&test);
    const auto linuxSelection = n::select_native_tests(choices, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64});
    require(linuxSelection.valid() && linuxSelection.selected == std::vector<std::size_t>{0, 1} && linuxSelection.excluded == std::vector<std::size_t>{2},
        "execution-platform eligibility lost unconditional tests or selected foreign declarations");
    const auto windowsSelection = n::select_native_tests(choices, {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64});
    require(windowsSelection.valid() && windowsSelection.selected == std::vector<std::size_t>{1, 2} && windowsSelection.excluded == std::vector<std::size_t>{0},
        "eligibility depended on the build machine instead of supplied facts");
    require(!n::select_native_tests(choices, {}).valid(), "unknown execution facts guessed eligibility");
    eligibleTests.front().operatingSystems = {static_cast<n::NativeOperatingSystem>(999)};
    require(!n::select_native_tests(choices, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}).valid(),
        "invalid C++ eligibility declaration silently excluded a test");
    for (const auto *value : {"{}", "{os=['unknown']}", "{architecture=['unknown']}", "{os=['linux'],extra=true}", "42"})
    {
      const auto invalid = n::parse_native_manifest_text(base + "when=" + value + "\n");
      require(!invalid.valid() && !invalid.issues.empty() && invalid.issues.front().fieldPath.find("when") != std::string::npos,
          "malformed test eligibility accepted or lost its field diagnostic");
    }
    std::vector<n::TestRegistration> tests(7);
    tests[2].runSerial = tests[5].runSerial = true;
    std::vector<const n::TestRegistration *> selected;
    for (const auto &test : tests) selected.push_back(&test);
    const auto plan = n::make_native_test_dependencies(selected);
    require(plan.valid() && plan.dependencies == std::vector<std::vector<std::size_t>>{
        {}, {}, {0, 1}, {2}, {2}, {3, 4}, {5}}, "serial barriers changed independent execution or preceding dependencies");
    tests[0].runSerial = tests[1].runSerial = true;
    const auto consecutive = n::make_native_test_dependencies(selected);
    require(consecutive.valid() && consecutive.dependencies[0].empty() && consecutive.dependencies[1] == std::vector<std::size_t>{0} &&
        consecutive.dependencies[2] == std::vector<std::size_t>{1}, "consecutive serial barriers lost their ordering");
    for (auto &test : tests) test.runSerial = false;
    const auto independent = n::make_native_test_dependencies(selected);
    require(independent.valid() && std::all_of(independent.dependencies.begin(), independent.dependencies.end(),
        [](const auto &dependencies) { return dependencies.empty(); }), "ordinary registrations were needlessly serialized");
    require(n::make_native_test_dependencies({}).valid(), "empty dependency projection is invalid");
    selected.front() = nullptr;
    require(!n::make_native_test_dependencies(selected).valid(), "null registration accepted");
    selected.assign(65537, &tests.front());
    require(!n::make_native_test_dependencies(selected).valid(), "dependency projection ignored its resource bound");
    require(!n::select_native_tests(selected, {}).valid(), "eligibility projection ignored its resource bound");
    n::NativeBuildPlan altered;
    vix::engine::BuildTask task; task.id = "altered"; task.command = {"not-executed"}; task.alternateExitCode = 77;
    altered.tasks.push_back(task);
    std::string diagnostic;
    require(!n::native_plan_configuration_matches(altered, diagnostic) && diagnostic.find("alternate process exit") != std::string::npos,
        "changing a native task into a generic alternate-exit process bypassed artifact publication policy");
    altered.tasks.front().alternateExitCode.reset(); altered.tasks.front().expectedExitCode = 17;
    require(n::native_plan_configuration_matches(altered, diagnostic), "negative checks without published artifacts were disabled");
    altered.publications.emplace_back(); altered.publications.back().taskId = task.id;
    require(!n::native_plan_configuration_matches(altered, diagnostic) && diagnostic.find("normal process exit zero") != std::string::npos,
        "a declared nonzero status could certify a published native artifact");
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
