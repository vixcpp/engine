#include "../src/MsvcCompilerProbe.hpp"
#include "../src/MsvcNativeEnvironment.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "Utf8TestMain.hpp"
#include <nlohmann/json.hpp>
#include <atomic>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  std::string read(const fs::path &path) { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>{file}, {}}; }
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream file(path, std::ios::binary); file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); file.close(); require(file.good(), "cannot write isolated compiler probe fixture"); }
  std::string facts(bool isC)
  {
    return "VIX_NATIVE_MSVC_FACT:msc=1942\nVIX_NATIVE_MSVC_FACT:version=194234433\n"
        "VIX_NATIVE_MSVC_FACT:vendor=msvc\nVIX_NATIVE_MSVC_FACT:vendor-major=0\nVIX_NATIVE_MSVC_FACT:vendor-minor=0\n"
        "VIX_NATIVE_MSVC_FACT:vendor-patch=0\nVIX_NATIVE_MSVC_FACT:architecture=x86_64\nVIX_NATIVE_MSVC_FACT:pointer=8\n"
        "VIX_NATIVE_MSVC_FACT:long=4\nVIX_NATIVE_MSVC_FACT:bits=8\nVIX_NATIVE_MSVC_FACT:order=little\n"
        "VIX_NATIVE_MSVC_FACT:stl=143\nVIX_NATIVE_MSVC_FACT:stl-update=202411L\nVIX_NATIVE_MSVC_FACT:dynamic-crt=1\n"
        "VIX_NATIVE_MSVC_FACT:debug-crt=0\nVIX_NATIVE_MSVC_FACT:windows-minimum=0x0A00\nVIX_NATIVE_MSVC_FACT:language=" + std::string{isC ? "c" : "cxx"} +
        "\nVIX_NATIVE_MSVC_FACT:language-level=" + (isC ? "201710L" : "202002L") + '\n';
  }
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    if (argc > 1)
    {
      // A controlled subprocess provider tests admission/retirement contracts.
      // Its small COFF header is a format fixture, not a compiled MSVC artifact.
      const auto root = fs::absolute(engine_test_argument_path(argv[0])).parent_path();
      const auto mode = read(root / "mode");
      if (mode == "timeout") std::this_thread::sleep_for(std::chrono::seconds{2});
      if (mode == "failure") { std::cerr << "owned compiler failure"; return 9; }
      fs::path output, report, source; bool isC = false;
      for (int index = 1; index < argc; ++index)
      {
        const std::string_view argument{argv[index]};
        if (argument.starts_with("/Fo")) output = fs::path{std::u8string{argument.begin() + 3, argument.end()}};
        else if (argument == "/sourceDependencies" && index + 1 < argc) report = fs::path{std::u8string{argv[index + 1], argv[index + 1] + std::char_traits<char>::length(argv[index + 1])}};
        else if (argument.starts_with("/Tp") || argument.starts_with("/Tc"))
        { source = fs::path{std::u8string{argument.begin() + 3, argument.end()}}; isC = argument.starts_with("/Tc"); }
      }
      if (output.empty() || report.empty() || source.empty() || !fs::is_regular_file(source)) return 10;
      { std::ofstream count(root / "count", std::ios::app); count << "probe\n"; }
      if (mode != "missing-object")
      {
        std::string object(64, '\0'); object[0] = static_cast<char>(0x64);
        object[1] = static_cast<char>(mode == "wrong-machine" ? 0xaa : 0x86); object[2] = 1;
        object.replace(20, 5, ".text"); object[36] = 4; object[40] = 60;
        object[56] = 0x20; object[59] = 0x60; object[60] = static_cast<char>(0xc3);
        write(output, object);
      }
      const auto dependency = root / "sdk" / "observed header.h";
      if (mode == "mutate-header") write(dependency, read(dependency) + "x");
      if (mode != "missing-report")
      {
        nlohmann::json data{{"Version", "1.2"}, {"Data", {{"Source", text(mode == "wrong-source" ? dependency : source)},
            {"Includes", nlohmann::json::array({text(dependency)})}}}};
        write(report, data.dump());
      }
      std::cout << (mode == "truncated-facts" ? "VIX_NATIVE_MSVC_FACT:msc=1942\n" : facts(isC));
      return 0;
    }
    d::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated MSVC observation fixture");
    const auto root = fs::canonical(temporary.path);
    const auto tools = root / fs::path{u8"tool space \u00e9"}, sdk = tools / "sdk", project = root / "project";
    fs::create_directory(tools); fs::create_directory(sdk); fs::create_directory(project);
    const auto compiler = tools / engine_test_argument_path(argv[0]).filename(); fs::copy_file(fs::absolute(engine_test_argument_path(argv[0])), compiler);
    const auto header = sdk / "observed header.h";
    write(header, "verified-header-A"); write(tools / "mode", "success");
    n::NativeToolchainEnvironment environment;
    for (const auto *name : {"PATH", "SystemRoot", "WINDIR", "TEMP", "TMP"})
      if (const auto value = n::native_environment_value(nullptr, name)) environment.variables.emplace_back(name, *value);
    environment.variables.insert(environment.variables.end(), {{"INCLUDE", text(sdk)}, {"CL", ""}, {"_CL_", ""}});
    require(environment.issue().empty(), "invalid controlled compiler environment");
    {
      n::NativeToolchainEnvironment configured;
      configured.variables = {{"CL", "/I\"prepend include\""}, {"_CL_", "/I\"append include\""},
          {"INCLUDE", "\"system include\";."}};
      const auto selected = d::resolve_msvc_compiler_environment(project, &configured, true);
      require(selected.valid() && selected.prependIncludes == std::vector<fs::path>{project / "prepend include"} &&
          selected.appendIncludes == std::vector<fs::path>{project / "append include"} &&
          selected.systemIncludes == std::vector<fs::path>{project / "system include", project},
          "MSVC compiler environment lost source ownership or CL/explicit/_CL_/INCLUDE lookup groups");
      auto appended = configured;
      for (auto &[name, value] : appended.variables) if (name == "_CL_") value += " /MTd /GR- /UNDEBUG";
      const auto constrained = d::resolve_msvc_compiler_environment(project, &appended);
      require(constrained.valid() && constrained.appendRequirements.msvcRuntime == n::NativeMsvcRuntime::static_debug &&
          constrained.appendRequirements.rtti == false && constrained.appendRequirements.assertions == true,
          "configured appended compiler environment lost its typed CRT/RTTI/assertion constraints");
      require(!fs::exists(project / "system include"), "pure MSVC environment resolution unexpectedly prepared source directories");
      for (const auto *variable : {"CL", "_CL_"})
      {
        auto instrumented = configured;
        for (auto &[name, value] : instrumented.variables) if (name == variable) value += " /fsanitize=address";
        const auto resolved = d::resolve_msvc_compiler_environment(project, &instrumented);
        const auto issueForNone = d::msvc_environment_sanitizer_issue(resolved, vix::engine::SanitizerMode::None);
        require(resolved.valid() && issueForNone.starts_with(std::string{variable} + ":") && issueForNone.find("conflicts") != std::string::npos &&
            d::msvc_environment_sanitizer_issue(resolved, vix::engine::SanitizerMode::Address).empty(),
            "inherited MSVC sanitizer request contradicted or lost the selected diagnostic policy");
        n::NativeToolchainIdentity reported;
        reported.compilerFamily = "msvc"; reported.compilerTarget = "x86_64-pc-windows-msvc";
        const auto build = project / "must not prepare";
        const auto rejected = n::plan_native_project({}, project, build, "compiler-that-must-not-run", "controlled-metadata",
            "release", vix::engine::SanitizerMode::None, std::nullopt, {}, {}, std::nullopt, nullptr, nullptr, nullptr,
            nullptr, &instrumented, n::NativeBuildRole::target, nullptr, {}, nullptr, &reported);
        require(!rejected.valid() && !rejected.issues.empty() && rejected.issues.front() == issueForNone &&
            rejected.tasks.empty() && !fs::exists(build), "public planner did not reject inherited sanitizer conflict before source/tool/output access");
      }
      for (const auto &entry : std::vector<std::pair<std::string, std::string>>{
          {"CL", "@response.rsp"}, {"_CL_", "/Fooutside.obj"}, {"INCLUDE", "unbalanced\"include"},
          {"INCLUDE", std::string(65537, 'x')}, {"INCLUDE", std::string{"bad\0include", 11}}})
      {
        auto invalid = configured;
        for (auto &[name, value] : invalid.variables) if (name == entry.first) value = entry.second;
        require(!d::resolve_msvc_compiler_environment(project, &invalid).valid(), "invalid or untracked MSVC environment was accepted");
      }
      n::NativeToolchainEnvironment closed;
      require(d::resolve_msvc_compiler_environment(project, &closed).valid() &&
          !d::resolve_msvc_compiler_environment(project, &closed, true).valid(), "SDK-free environment invented standard-library include roots");
      require(!d::resolve_msvc_compiler_environment("relative-owner", &closed).valid(), "relative source owner made MSVC lookup depend on process cwd");
      std::string many;
      for (unsigned index = 0; index < 63; ++index) { if (index) many += ';'; many += "root" + std::to_string(index); }
      closed.variables = {{"INCLUDE", many}};
      require(d::resolve_msvc_compiler_environment(project, &closed).valid(), "bounded conventional SDK search roots were rejected");
      closed.variables.front().second += ";root63";
      require(!d::resolve_msvc_compiler_environment(project, &closed).valid(), "MSVC include-root limit was not enforced");
      closed.variables.front().second = "same/;same;./same";
      require(d::resolve_msvc_compiler_environment(project, &closed).systemIncludes == std::vector<fs::path>{project / "same"},
          "equivalent declared include roots were scanned repeatedly");
#ifdef _WIN32
      closed.variables.front().second = "D:ambiguous";
      require(!d::resolve_msvc_compiler_environment(project, &closed).valid(), "MSVC SDK search accepted an ambient drive-relative root");
#endif
    }
    d::CompilerProbeInputs inputs; std::string issue;
    const auto observe = [&](const vix::engine::process::ObservationOptions *options = nullptr) {
      return d::observe_msvc_compiler_facts(text(compiler), project, n::NativeLanguage::cxx,
          n::NativeToolchainProbeMode::standard_library, options, &environment, inputs, issue);
    };
    const auto first = observe();
    require(first && issue.empty() && first->target == "x86_64-pc-windows-msvc" && inputs.files.contains(header), "verified MSVC provider observation failed: " + issue);
    require(read(tools / "count") == "probe\nprobe\n", "MSVC metadata discovery was not followed by a verified second observation");
    for (const auto &[path, ignored] : inputs.observations)
    {
      (void)ignored;
      require(fs::exists(path),
          "a short-lived source/output directory escaped into persistent MSVC metadata");
    }
    vix::engine::InputFingerprintSession fresh;
    require(inputs.matches(fresh), "verified MSVC probe inputs cannot be reused after owned temporary cleanup");
    const auto firstHashes = inputs.files;
    const auto modified = fs::last_write_time(header); write(header, "verified-header-B"); fs::last_write_time(header, modified);
    vix::engine::InputFingerprintSession changed;
    require(!inputs.matches(changed), "MSVC header bytes with restored timestamp reused stale metadata");
    const auto second = observe(); require(second && inputs.files != firstHashes,
        "new MSVC observation retained the preceding SDK header content identity");
    const auto extraInclude = project / "extra include";
    fs::create_directory(extraInclude);
    environment.variables[environment.variables.size() - 2].second = "/I\"extra include\" /DNATIVE_VALUE#41";
    environment.variables.back().second = "/DNATIVE_VALUE#42";
    require(observe().has_value() && inputs.observations.contains(extraInclude),
        "validated CL/_CL_ include roots were not part of MSVC metadata observations: " + issue);
    for (const auto mode : {"missing-object", "wrong-machine", "missing-report", "wrong-source", "truncated-facts", "mutate-header", "failure"})
    {
      write(tools / "mode", mode);
      require(!observe() && !issue.empty() && inputs.files.empty(), "failed MSVC observation certified partial metadata: " + std::string{mode});
    }
    write(tools / "mode", "timeout");
    vix::engine::process::ObservationOptions shortTimeout; shortTimeout.timeout = std::chrono::milliseconds{50};
    require(!observe(&shortTimeout) && issue.find("timed out") != issue.npos, "MSVC observation did not retire its timed-out child: " + issue);
    std::atomic<bool> stop{true}; shortTimeout.stopRequested = &stop;
    require(!observe(&shortTimeout) && issue.find("interrupted") != issue.npos, "MSVC observation lost caller cancellation");
    write(tools / "mode", "success"); require(observe().has_value(), "MSVC observation did not recover after process retirement");
    environment.variables.back().second = "/Foescape.obj";
    require(!observe() && issue.find("_CL_") != issue.npos, "opaque inherited MSVC output controls escaped Engine ownership");
    environment.variables.back().second.clear();
    vix::engine::InputFingerprintSession toolInputs;
    const auto originalTools = d::observe_msvc_compiler_programs(compiler, toolInputs, n::NativeLanguage::cxx);
    require(originalTools.valid(), "cannot observe finite conventional MSVC toolset: " + originalTools.issue);
    const auto dll = tools / "c1xx.dll"; write(dll, "frontend-A");
    vix::engine::InputFingerprintSession dllInputs;
    const auto withDll = d::observe_msvc_compiler_programs(compiler, dllInputs, n::NativeLanguage::cxx);
    require(withDll.valid() && withDll.identity != originalTools.identity, "newly supplied MSVC frontend did not invalidate tool identity");
    const auto dllTime = fs::last_write_time(dll); write(dll, "frontend-B"); fs::last_write_time(dll, dllTime);
    const auto changedDll = d::observe_msvc_compiler_programs(compiler, dllInputs, n::NativeLanguage::cxx);
    require(changedDll.valid() && changedDll.identity != withDll.identity, "same-size DLL mutation with restored timestamp reused MSVC tool identity");
    write(tools / "unrelated", "unrelated");
    vix::engine::InputFingerprintSession unrelatedInputs;
    require(d::observe_msvc_compiler_programs(compiler, unrelatedInputs, n::NativeLanguage::cxx).identity == changedDll.identity,
        "an unrelated directory entry contaminated MSVC tool content identity");
    const auto countBeforeStages = read(tools / "count");
    for (const auto stage : {n::NativeArtifactKind::preprocessed, n::NativeArtifactKind::assembly, n::NativeArtifactKind::object})
    {
      vix::engine::InputFingerprintSession stageInputs;
      const auto observed = d::observe_native_driver_tools(text(compiler), n::NativeLanguage::cxx, project,
          {}, false, false, "msvc", "x86_64-pc-windows-msvc", nullptr, &stageInputs, &environment, {}, stage);
      require(observed.valid() && observed.identity == changedDll.identity && !observed.inputs.empty() &&
          std::all_of(observed.inputs.begin(), observed.inputs.end(), [](const auto &entry) {
            return entry.maximumBytes && entry.resolvedPathAtLoad && !entry.sha256.empty();
          }), "MSVC compiler-stage observation lost bounded byte inputs for publication validation");
    }
    require(read(tools / "count") == countBeforeStages, "MSVC tool observation executed a GNU metadata query through the compiler");
    for (unsigned unsupported = 0; unsupported < 4; ++unsupported)
    {
      vix::engine::InputFingerprintSession stageInputs;
      const auto observed = d::observe_native_driver_tools(text(compiler), n::NativeLanguage::cxx, project,
          {}, unsupported == 0, unsupported == 1, "msvc", "x86_64-pc-windows-msvc", nullptr,
          &stageInputs, &environment, unsupported == 2 ? sdk : fs::path{},
          unsupported == 3 ? n::NativeArtifactKind::artifact : n::NativeArtifactKind::object);
      require(!observed.valid() && !observed.issue.empty(), "compiler observation certified an unavailable MSVC linker, LTCG, sysroot or emission capability");
    }
    vix::engine::InputFingerprintSession invalidInputs;
    require(!d::observe_msvc_compiler_programs(tools / "missing compiler.exe", invalidInputs, n::NativeLanguage::cxx).valid() &&
        !d::observe_msvc_compiler_programs("relative.exe", invalidInputs, n::NativeLanguage::cxx).valid() &&
        !d::observe_msvc_compiler_programs(compiler, invalidInputs, static_cast<n::NativeLanguage>(999)).valid(),
        "missing compiler, ambient relative tool or unknown language produced a toolset identity");
    std::atomic<bool> cancelled{true}; vix::engine::process::ObservationOptions cancelledObservation;
    cancelledObservation.stopRequested = &cancelled;
    require(d::observe_native_driver_tools(text(compiler), n::NativeLanguage::cxx, project, {}, false, false, "msvc",
        "x86_64-pc-windows-msvc", &cancelledObservation, &invalidInputs, &environment).issue.find("interrupted") != std::string::npos,
        "MSVC compiler-stage observation ignored prior cancellation");
    // Sparse length mutation must fail before reading hundreds of megabytes.
    fs::resize_file(dll, 256 * 1024 * 1024 + 1);
    const auto excessive = d::observe_msvc_compiler_programs(compiler, invalidInputs, n::NativeLanguage::cxx);
    require(!excessive.valid() && excessive.issue.find("observation limit") != std::string::npos,
        "MSVC tool content observation ignored its resource bound");
    write(dll, "frontend-B");
    vix::engine::InputFingerprintSession recoveredInputs;
    require(d::observe_msvc_compiler_programs(compiler, recoveredInputs, n::NativeLanguage::cxx).identity == changedDll.identity,
        "MSVC tool observation did not recover after rejecting an oversized file");
    std::cout << checks << " controlled MSVC observation contracts passed; no real MSVC or Windows SDK was executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
