#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeLinkInputs.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/MsvcNativeLinkCommand.hpp"
#include "../src/NativeLinkInputOperation.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "Utf8TestMain.hpp"
#include "EnvGuard.hpp"
#include <atomic>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  fs::path path(std::string_view value) { return fs::path{std::u8string{value.begin(), value.end()}}; }
  std::string read(const fs::path &file) { std::ifstream stream(file, std::ios::binary); return {std::istreambuf_iterator<char>{stream}, {}}; }
  void write(const fs::path &file, std::string_view bytes)
  {
    std::ofstream stream(file, std::ios::binary); stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); stream.close();
    require(stream.good(), "cannot write owned link execution fixture");
  }
  std::string object(std::string_view directive)
  {
    std::string result(60, '\0'); result[0] = '\x64'; result[1] = '\x86'; result[2] = 1;
    result.replace(20, 8, ".drectve"); const auto size = static_cast<std::uint32_t>(directive.size());
    for (unsigned index = 0; index < 4; ++index) result[36 + index] = static_cast<char>((size >> (index * 8)) & 255u);
    result[40] = 60; result += directive; return result;
  }
  int child(int argc, char **argv)
  {
    // A controlled process exercises Engine's actual activation/verification
    // boundary. It is not an MSVC compiler/linker or a Windows qualification.
    const auto mode = n::native_environment_value(nullptr, "VIX_ENGINE_LINK_MODE").value_or("");
    fs::path output;
    for (int index = 1; index < argc; ++index)
      if (std::string_view{argv[index]}.starts_with("/OUT:")) output = path(std::string_view{argv[index]}.substr(5));
    if (output.empty()) return 81;
    if (mode == "fail") return 9;
    if (mode == "no-output") return 0;
    if (mode == "wait") { std::this_thread::sleep_for(std::chrono::seconds{2}); return 0; }
    if (mode == "mutate")
    {
      const auto file = path(n::native_environment_value(nullptr, "VIX_ENGINE_LINK_INPUT").value_or(""));
      const auto modified = fs::last_write_time(file); auto bytes = read(file);
      const auto position = bytes.find("revision=41"); if (position == bytes.npos) return 82;
      bytes[position + 10] = '2';
      std::ofstream stream(file, std::ios::binary);
      if (!stream.is_open()) { write(output, "input-write-denied"); return 0; }
      stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); stream.close(); if (!stream.good()) return 83;
      fs::last_write_time(file, modified); write(output, "input-was-mutated"); return 0;
    }
    write(output, n::native_environment_value(nullptr, "LIB").value_or("missing") + "|" +
        n::native_environment_value(nullptr, "VIX_ENGINE_LINK_EXTRA").value_or("missing"));
    return 0;
  }
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    if (argc > 1) return child(argc, argv);
    d::CompilerToolQueryDirectory temporary; require(!temporary.path.empty(), "cannot claim isolated link execution fixture");
    const auto root = temporary.path, owner = root / "project", sdk = root / fs::path{u8"SDK \u03bb"}, build = root / "build";
    fs::create_directory(owner); fs::create_directory(sdk); fs::create_directory(build);
    const auto tool = root / fs::path{u8"selected linker \u03bb.exe"};
    fs::copy_file(fs::absolute(engine_test_argument_path(argv[0])), tool);
    const auto source = owner / "input.obj", library = sdk / "runtime.lib", output = build / "output.exe";
    write(source, object("/DEFAULTLIB:runtime.lib")); write(library, object("/FAILIFMISMATCH:revision=41"));
    d::MsvcNativeLinkCommandInput command;
    command.linker = tool; command.output = output; command.profile = "release";
    command.platform = n::native_source_platform_from_compiler_target("x86_64-pc-windows-msvc"); command.operands = {source};
    const auto invocation = d::make_msvc_native_link_command(command); require(invocation.valid(), "controlled typed LINK invocation was rejected");
    BuildTask task;
    task.id = "link:controlled"; task.kind = BuildTaskKind::Link; task.command = invocation.arguments;
    task.commandHash = hash_build_command(task.command); task.workingDirectory = owner; task.inputs = {text(source)}; task.outputs = {text(output)};
    task.environment = {{"LIB", text(sdk)}, {"LINK", ""}, {"_LINK_", ""}, {"VIX_ENGINE_LINK_MODE", "normal"},
        {"VIX_ENGINE_LINK_INPUT", text(library)}, {"VIX_ENGINE_LINK_EXTRA", "preserved"}};
    auto request = std::make_shared<n::NativeLinkInputRequest>(); request->platform = command.platform; request->operands = {source};
    task.nativeLinkInputs = request;
    require(vix::engine::detail::native_link_input_task_issue(task).empty(), "valid explicit LINK task did not admit input discovery");
    const auto withoutRequest = [&] { auto copy = task; copy.nativeLinkInputs.reset(); return build_task_configuration_hash(copy); }();
    require(!build_task_configuration_hash(task).empty() && build_task_configuration_hash(task) != withoutRequest,
        "link-input discovery policy was omitted from task configuration identity");
    Engine engine; Options options; options.jobs = 1; options.projectDir = owner; options.tasks = {task};
    const auto completed = engine.execute(options);
    if (!completed.success()) for (const auto &result : completed.taskResults) std::cerr << result.output << '\n';
    require(completed.success() && completed.tasksRun == 1 && completed.taskResults.front().started &&
        completed.taskResults.front().nativeLinkInputs && read(output) == text(sdk) + "|preserved",
        "actual owned process did not consume the prepared environment or return link-input evidence");
    const auto evidence = completed.taskResults.front().nativeLinkInputs;
    std::string issue;
    require(evidence->inputs && !evidence->identity.empty() &&
        evidence->taskIdentity == vix::engine::detail::native_link_input_task_identity(task) &&
        evidence->outputContents.at(output) == sha256_hex(read(output)) && n::native_input_snapshot_matches(*evidence->inputs, issue),
        "Engine-owned link evidence lost its independently verifiable snapshot or data lifetime");
    const auto preexisting = engine.execute(options);
    require(!preexisting.success() && !preexisting.taskResults.front().started &&
        preexisting.taskResults.front().errorMessage.find("staging") != std::string::npos && read(output) == text(sdk) + "|preserved",
        "pre-existing output was accepted as a newly produced native link artifact");
    auto forged = options; unsigned calls = 0;
    forged.taskExecutor = [&](BuildTask &) { ++calls; BuildTaskResult result; result.state = BuildTaskState::Done; return result; };
    const auto rejected = engine.execute(forged);
    require(rejected.status == ExecutionStatus::Unsupported && calls == 0 && rejected.taskResults.empty(),
        "custom task executor could forge owned link-input provenance");
    auto colliding = options;
    auto duplicate = task; duplicate.id = "link:colliding";
    colliding.tasks.push_back(duplicate);
    const auto collision = engine.execute(colliding);
    require(collision.status == ExecutionStatus::Unsupported && collision.taskResults.empty() &&
        !collision.diagnostics.empty() && collision.diagnostics.front().title.find("multiple task producers") != std::string::npos,
        "concurrent native link tasks could write one output slot");
    colliding.tasks.back().nativeLinkInputs.reset(); colliding.tasks.back().kind = BuildTaskKind::Compile;
    const auto mixedCollision = engine.execute(colliding);
    require(mixedCollision.status == ExecutionStatus::Unsupported && mixedCollision.taskResults.empty(),
        "an ordinary producer could overwrite a native link output concurrently");
    for (const auto *argument : {"/DEFAULTLIB:hidden.lib", "/LIBPATH:hidden", "@response.rsp", "/OUT:undeclared.exe", "/MACHINE:ARM64"})
    {
      auto invalid = task; invalid.command.push_back(argument);
      require(!vix::engine::detail::native_link_input_task_issue(invalid).empty(), "untracked link command control bypassed typed input discovery");
    }
    auto invalid = task; invalid.kind = BuildTaskKind::Compile;
    require(!vix::engine::detail::native_link_input_task_issue(invalid).empty() && build_task_configuration_hash(invalid).empty(),
        "compile task accepted a linker input-discovery identity");
    invalid = task; invalid.expectedExitCode = 9;
    require(!vix::engine::detail::native_link_input_task_issue(invalid).empty() && build_task_configuration_hash(invalid).empty(),
        "expected failed linkage could receive successful native input evidence");
    invalid = task; invalid.outputs = {text(build / "alias" / ".." / "output.exe")};
    require(!vix::engine::detail::native_link_input_task_issue(invalid).empty(),
        "lexical normalization certified a different logical output locator without observing its lookup");
    fs::remove(output); options.tasks.front().environment[3].second = "mutate";
    const auto mutation = engine.execute(options);
#ifdef _WIN32
    require(mutation.success() && read(output) == "input-write-denied" && read(library) == object("/FAILIFMISMATCH:revision=41"),
        "native read lease allowed the child to replace a bound runtime input");
#else
    require(mutation.status == ExecutionStatus::Failed && mutation.taskResults.front().started && mutation.taskResults.front().exitCode == 0 &&
        !mutation.taskResults.front().nativeLinkInputs && mutation.taskResults.front().errorMessage.find("changed") != std::string::npos &&
        read(output) == "input-was-mutated", "successful child process certified inputs modified during linkage");
#endif
    write(library, object("/FAILIFMISMATCH:revision=41")); fs::remove(output);
    const auto oldPublished = build / "previous valid.exe"; write(oldPublished, "previous valid result");
    options.tasks.front().environment[3].second = "fail";
    const auto failed = engine.execute(options);
    require(!failed.success() && failed.exitCode == 9 && !failed.taskResults.front().nativeLinkInputs && !fs::exists(output) &&
        read(oldPublished) == "previous valid result",
        "failed LINK received success evidence or replaced an untouched prior output");
    options.tasks.front().environment[3].second = "wait"; options.tasks.front().timeout = std::chrono::milliseconds{50};
    const auto timeout = engine.execute(options);
    require(!timeout.success() && timeout.taskResults.front().timedOut && !timeout.taskResults.front().nativeLinkInputs &&
        !fs::exists(output) && read(oldPublished) == "previous valid result", "timed-out LINK received completed input evidence");
    options.tasks.front().environment[3].second = "normal"; options.tasks.front().timeout = std::chrono::milliseconds{};
    require(engine.execute(options).success(), "valid retry after LINK failure/timeout could not observe its inputs again");
    std::atomic<bool> stop{true}; options.stopRequested = &stop;
    const auto cancelled = engine.execute(options);
    require(cancelled.status == ExecutionStatus::Cancelled && cancelled.taskResults.empty(),
        "cancelled LINK received completed input evidence");
    options.stopRequested = nullptr;
    fs::remove(output);
    {
      tests::EnvGuard ambient("LIB"); ambient.set(text(sdk));
      auto inherited = task; inherited.environment.erase(inherited.environment.begin());
      process::ObservationOptions observation;
      vix::engine::detail::NativeLinkInputOperation prepared(inherited, observation);
      require(prepared.issue().empty(), "inherited LIB observation failed");
      ambient.set(text(root / "incompatible SDK"));
      const n::NativeToolchainEnvironment frozen{prepared.prepared_task().environment};
      require(frozen.value("LIB") == text(sdk) && frozen.value("VIX_ENGINE_LINK_EXTRA") == "preserved" &&
          prepared.prepared_task().inheritEnvironment, "prepared LINK did not freeze consumed variables while preserving unrelated overrides/inheritance");
    }
    options.tasks.front().environment[3].second = "no-output";
    const auto incomplete = engine.execute(options);
    require(!incomplete.success() && incomplete.taskResults.front().started && incomplete.taskResults.front().exitCode == 0 &&
        !incomplete.taskResults.front().nativeLinkInputs && incomplete.taskResults.front().errorMessage.find("complete regular output") != std::string::npos,
        "zero exit without a newly produced output received successful native completion evidence");
#if defined(VIX_TEST_LINK_INPUT_COMPILER) && defined(VIX_TEST_LINK_INPUT_LINKER)
    const auto actualSource = owner / fs::path{u8"actual source \u03bb.cpp"};
    write(actualSource, "extern \"C\" void mainCRTStartup(){}\n");
    for (const auto triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc", "aarch64-pc-windows-msvc"})
    {
      const auto actualObject = build / "actual object.obj", actualOutput = build / "actual program.exe";
      BuildTask compile; compile.id = "compile:actual"; compile.kind = BuildTaskKind::Compile; compile.workingDirectory = owner;
      compile.command = {VIX_TEST_LINK_INPUT_COMPILER, "--driver-mode=cl", "--target=" + std::string{triple}, "/nologo", "/c", "/Zl", "/GS-",
          "/Fo" + text(actualObject), text(actualSource)};
      compile.commandHash = hash_build_command(compile.command); compile.outputs = {text(actualObject)};
      compile.environment = {{"CL", ""}, {"_CL_", ""}, {"LINK", ""}, {"_LINK_", ""}, {"LIB", ""}};
      command.linker = path(VIX_TEST_LINK_INPUT_LINKER); command.output = actualOutput; command.operands = {actualObject};
      command.platform = n::native_source_platform_from_compiler_target(triple); command.options = {"/NODEFAULTLIB", "/SUBSYSTEM:CONSOLE"};
      const auto actualCommand = d::make_msvc_native_link_command(command); require(actualCommand.valid(), "real dependency-ordered LINK command was rejected");
      BuildTask link; link.id = "link:actual"; link.kind = BuildTaskKind::Link; link.workingDirectory = owner;
      link.command = actualCommand.arguments; link.commandHash = hash_build_command(link.command);
      link.inputs = {text(actualObject)}; link.outputs = {text(actualOutput)}; link.deps = {compile.id}; link.environment = compile.environment;
      auto actualRequest = std::make_shared<n::NativeLinkInputRequest>(); actualRequest->platform = command.platform; actualRequest->operands = {actualObject};
      link.nativeLinkInputs = actualRequest;
      require(!fs::exists(actualObject), "real producer fixture reused an existing object");
      options.tasks = {compile, link}; options.jobs = 2;
      const auto actual = engine.execute(options);
      if (!actual.success()) for (const auto &result : actual.taskResults) std::cerr << result.output << '\n';
      require(actual.success() && actual.tasksRun == 2, "Engine failed to discover COFF inputs after the actual compiler dependency finished");
      const auto linked = std::find_if(actual.taskResults.begin(), actual.taskResults.end(), [&](const auto &result) { return result.taskId == link.id; });
      require(linked != actual.taskResults.end() && linked->nativeLinkInputs && linked->nativeLinkInputs->inputs &&
          n::native_input_snapshot_matches(*linked->nativeLinkInputs->inputs, issue), "actual dependency-ordered link lost verifiable input evidence");
      const auto image = n::inspect_native_artifact(actualOutput);
      require(image.valid() && !image.machines.empty() && image.machines.front().format == n::NativeObjectFormat::pe &&
          n::native_artifact_target_issue(image, command.platform).empty(), "actual Engine-produced PE image has the wrong architecture or format");
      n::NativeBuildPlan plan;
      plan.projectRoot = owner; plan.buildRoot = build; plan.tasks = options.tasks;
      const auto published = build / "published.exe", receipt = build / "published.exe.vix-signature";
      n::NativeBuildPlan::Publication publication;
      publication.taskId = link.id; publication.temporaryPath = actualOutput; publication.finalPath = published;
      publication.commandHash = link.commandHash; publication.linkInputs.push_back({actualObject, actualObject, {}});
      publication.machineOutput = true; publication.machinePlatform = command.platform;
      publication.implicitLinkInputsAtPlan = linked->nativeLinkInputs->identity;
      plan.publications.push_back(publication);
      n::NativeBuildInputSnapshot publishedInputs;
      require(n::publish_native_plan_outputs(plan, actual, issue, &publishedInputs), "actual PE publication lost its owned input/output evidence");
      const auto expectedImage = read(published), expectedReceipt = read(receipt);
      require(!expectedImage.empty() && expectedReceipt.starts_with("native-link-publication-v3\n") &&
          n::native_input_snapshot_matches(publishedInputs, issue), "published PE lost its persistent receipt or surviving input snapshot");
      const auto restoreStage = [&] { fs::copy_file(published, actualOutput); };
      restoreStage();
      auto unrelated = plan; unrelated.tasks.back().command.push_back("/WX");
      require(!n::publish_native_plan_outputs(unrelated, actual, issue) && issue.find("matching") != issue.npos &&
          read(published) == expectedImage && read(receipt) == expectedReceipt, "evidence from a different command certified a new artifact");
      restoreStage();
      auto mismatched = plan; mismatched.publications.front().implicitLinkInputsAtPlan = "different implicit input identity";
      require(!n::publish_native_plan_outputs(mismatched, actual, issue) && issue.find("changed after planning") != issue.npos &&
          read(published) == expectedImage && read(receipt) == expectedReceipt, "changed implicit planning inputs damaged or replaced a prior successful receipt");
      restoreStage();
      auto incompleteResult = actual;
      for (auto &result : incompleteResult.taskResults) if (result.taskId == link.id) result.nativeLinkInputs.reset();
      require(!n::publish_native_plan_outputs(plan, incompleteResult, issue) && issue.find("evidence") != issue.npos &&
          read(published) == expectedImage && read(receipt) == expectedReceipt, "missing owned completion evidence certified a staged PE");
      restoreStage();
      auto alteredImage = expectedImage; alteredImage.back() = static_cast<char>(static_cast<unsigned char>(alteredImage.back()) ^ 1u);
      const auto stagedTime = fs::last_write_time(actualOutput); write(actualOutput, alteredImage); fs::last_write_time(actualOutput, stagedTime);
      require(!n::publish_native_plan_outputs(plan, actual, issue) && issue.find("output changed") != issue.npos &&
          read(published) == expectedImage && read(receipt) == expectedReceipt, "same-size/timestamp output mutation was certified after owned LINK completion");
      restoreStage();
      const auto originalObject = read(actualObject);
      const auto objectTime = fs::last_write_time(actualObject);
      auto alteredObject = originalObject; alteredObject.back() = static_cast<char>(static_cast<unsigned char>(alteredObject.back()) ^ 1u);
      write(actualObject, alteredObject); fs::last_write_time(actualObject, objectTime);
      require(!n::publish_native_plan_outputs(plan, actual, issue) && issue.find("changed") != issue.npos &&
          read(published) == expectedImage && read(receipt) == expectedReceipt, "input mutation after LINK escaped publication revalidation");
      fs::remove(actualObject); fs::remove(actualOutput);
      fs::remove(published); fs::remove(receipt);
    }
#endif
    std::cout << checks << " Engine-owned link-input execution checks passed; controlled process is not MSVC qualification\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
