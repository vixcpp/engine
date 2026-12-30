#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeLinkInputs.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/MsvcNativeLinkCommand.hpp"
#include "../src/NativeLinkInputOperation.hpp"
#include "../src/FileReplacement.hpp"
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
  std::string metadata_image()
  {
    // A bounded format fixture, not an executable Windows implementation.
    std::string bytes(0x80 + 24 + 112, '\0'); bytes[0] = 'M'; bytes[1] = 'Z'; bytes[60] = '\x80';
    bytes[0x80] = 'P'; bytes[0x81] = 'E'; bytes[0x84] = '\x64'; bytes[0x85] = '\x86';
    bytes[0x94] = 112; bytes[0x96] = 2; bytes[0x97] = '\x20'; bytes[0x98] = '\x0b'; bytes[0x99] = 2;
    return bytes;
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
    if (mode == "pe-output") { write(output, metadata_image()); return 0; }
    if (mode == "large-pdb" || mode == "excessive-pdb")
    {
      fs::path pdb;
      for (int index = 1; index < argc; ++index)
        if (std::string_view{argv[index]}.starts_with("/PDB:")) pdb = path(std::string_view{argv[index]}.substr(5));
      if (pdb.empty()) return 84;
      write(output, metadata_image());
      std::ofstream stream(pdb, std::ios::binary);
      stream.seekp(mode == "large-pdb" ? 64 * 1024 * 1024 : 1024 * 1024 * 1024);
      stream.put('x'); stream.close(); return stream.good() ? 0 : 85;
    }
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
    {
      const auto pdb = build / "bounded symbols.pdb", imports = build / "potential imports.lib";
      auto dllCommand = command; dllCommand.kind = n::TargetKind::shared_library; dllCommand.importLibrary = imports;
      const auto dllInvocation = d::make_msvc_native_link_command(dllCommand);
      require(dllInvocation.valid(), "controlled optional import command was rejected");
      auto optional = task; optional.command = dllInvocation.arguments; optional.commandHash = hash_build_command(optional.command);
      optional.outputs.push_back(text(imports));
      auto optionalRequest = std::make_shared<n::NativeLinkInputRequest>(*request); optionalRequest->optionalImportLibrary = imports;
      optional.nativeLinkInputs = optionalRequest; optional.environment[3].second = "pe-output"; options.tasks = {optional};
      require(build_task_configuration_hash(optional) != build_task_configuration_hash(task), "optional output policy was not part of task identity");
      auto omitted = engine.execute(options);
      require(omitted.success() && omitted.taskResults.front().nativeLinkInputs &&
          omitted.taskResults.front().nativeLinkInputs->absentOutputs == std::set<fs::path>{imports},
          "owned successful process could not report an absent DLL import library");
      n::NativeBuildPlan optionalPlan; optionalPlan.projectRoot = owner; optionalPlan.buildRoot = build; optionalPlan.tasks = options.tasks;
      const auto finalImage = build / "published controlled.exe", finalLibrary = build / "published controlled.lib";
      n::NativeBuildPlan::Publication optionalPublication;
      optionalPublication.taskId = optional.id; optionalPublication.temporaryPath = output; optionalPublication.finalPath = finalImage;
      optionalPublication.commandHash = optional.commandHash; optionalPublication.machineOutput = true; optionalPublication.machinePlatform = command.platform;
      optionalPublication.linkInputs.push_back({source, source, {}});
      optionalPublication.additionalOutputs.push_back({imports, finalLibrary, {}, n::NativeAssociatedArtifactKind::optional_import_library});
      optionalPlan.publications.push_back(optionalPublication);
      auto collisionPlan = optionalPlan; collisionPlan.publications.front().additionalOutputs.front().finalPath = finalImage;
      require(!n::publish_native_plan_outputs(collisionPlan, omitted, issue) && issue.find("colliding destinations") != issue.npos &&
          !fs::exists(finalImage), "optional associated output overlapped its primary publication slot");
      omitted = engine.execute(options); require(omitted.success(), "retry after rejected publication collision failed");
      write(finalLibrary, "obsolete owned import-library slot");
      n::NativeBuildInputSnapshot optionalSnapshot;
      require(n::publish_native_plan_outputs(optionalPlan, omitted, issue, &optionalSnapshot) && !fs::exists(finalLibrary) &&
          n::native_input_snapshot_matches(optionalSnapshot, issue), "owned absent-output publication did not retire the obsolete file or retain absence");
      write(finalLibrary, "unexpected output");
      require(!n::native_input_snapshot_matches(optionalSnapshot, issue), "published snapshot forgot optional output absence");
      fs::remove(finalLibrary); fs::remove(finalImage); fs::remove(fs::path{text(finalImage) + ".vix-signature"});
      auto required = optional; required.nativeLinkInputs = request; options.tasks = {required};
      require(!engine.execute(options).success(), "required associated output was treated as optional");
      fs::remove(output);
      auto invalidOptional = std::make_shared<n::NativeLinkInputRequest>(*optionalRequest); invalidOptional->optionalImportLibrary = output;
      optional.nativeLinkInputs = invalidOptional;
      require(!vix::engine::detail::native_link_input_task_issue(optional).empty(), "primary image was accepted as an optional import library");
      invalidOptional->optionalImportLibrary = fs::path{};
      require(!vix::engine::detail::native_link_input_task_issue(optional).empty(), "empty optional import-library locator was admitted");
      auto debugCommand = command; debugCommand.profile = "debug"; debugCommand.programDatabase = pdb;
      const auto debugInvocation = d::make_msvc_native_link_command(debugCommand);
      require(debugInvocation.valid(), "controlled bounded PDB command was rejected");
      auto debugTask = task; debugTask.command = debugInvocation.arguments; debugTask.commandHash = hash_build_command(debugTask.command);
      debugTask.outputs.push_back(text(pdb)); debugTask.environment[3].second = "large-pdb"; options.tasks = {debugTask};
      auto bounded = engine.execute(options);
      require(bounded.success() && bounded.taskResults.front().nativeLinkInputs->outputContents.contains(pdb) &&
          fs::file_size(pdb) == 64ull * 1024 * 1024 + 1, "bounded native PDB observation retained an arbitrary map-size limit");
      n::NativeBuildPlan debugPlan; debugPlan.projectRoot = owner; debugPlan.buildRoot = build; debugPlan.tasks = options.tasks;
      n::NativeBuildPlan::Publication debugPublication; debugPublication.taskId = debugTask.id;
      debugPublication.temporaryPath = output; debugPublication.finalPath = build / "large.exe"; debugPublication.commandHash = debugTask.commandHash;
      debugPublication.machineOutput = true; debugPublication.machinePlatform = command.platform;
      debugPublication.linkInputs.push_back({source, source, {}});
      debugPublication.additionalOutputs.push_back({pdb, build / "large.pdb", {}, n::NativeAssociatedArtifactKind::debug_database});
      debugPlan.publications.push_back(debugPublication);
      auto ordinaryPlan = debugPlan;
      ordinaryPlan.publications.front().additionalOutputs.front().kind = n::NativeAssociatedArtifactKind::regular_file;
      require(!n::publish_native_plan_outputs(ordinaryPlan, bounded, issue) && issue.find("bounded associated output set") != issue.npos &&
          !fs::exists(build / "large.exe"), "PDB resource policy silently raised the ordinary ancillary file limit");
      bounded = engine.execute(options); require(bounded.success(), "retry after rejected ancillary resource policy failed");
      require(n::publish_native_plan_outputs(debugPlan, bounded, issue) && fs::file_size(build / "large.pdb") == 64ull * 1024 * 1024 + 1,
          "PDB-specific bounded publication incorrectly applied the map-size limit");
      fs::remove(build / "large.exe"); fs::remove(build / "large.pdb"); fs::remove(build / "large.exe.vix-signature");
      options.tasks.front().environment[3].second = "excessive-pdb";
      const auto excessive = engine.execute(options);
      require(!excessive.success() && !excessive.taskResults.front().nativeLinkInputs &&
          excessive.taskResults.front().errorMessage.find("budget") != std::string::npos,
          "oversized PDB was read or certified without a bounded output policy");
      fs::remove(output); fs::remove(pdb);
      std::error_code error;
      require(vix::engine::detail::retire_artifact_file(imports, error) && !error, "absent artifact retirement failed");
      fs::create_directory(imports);
      require(!vix::engine::detail::retire_artifact_file(imports, error) && fs::is_directory(imports),
          "file-only artifact retirement removed a directory");
      fs::remove(imports);
    }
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
    for (const auto triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc", "aarch64-pc-windows-msvc"})
      for (const bool debug : {false, true})
      {
        const auto stage = build / "DLL staging"; fs::create_directory(stage);
        const auto dll = stage / "candidate.dll", imports = stage / "candidate.lib", pdb = stage / "candidate.pdb";
        const auto finalDll = build / "candidate.dll", finalImports = build / "candidate.lib", finalPdb = build / "candidate.pdb";
        const auto receipt = build / "candidate.dll.vix-signature", actualObject = build / "DLL input.obj";
        for (const bool exported : {true, false, true})
        {
          write(actualSource, std::string{exported ? "extern \"C\" __declspec(dllexport) int value(){return 41;}\n" : ""} +
              "extern \"C\" int __stdcall _DllMainCRTStartup(void*,unsigned,void*){return 1;}\n");
          BuildTask compile; compile.id = "compile:DLL"; compile.kind = BuildTaskKind::Compile; compile.workingDirectory = owner;
          compile.command = {VIX_TEST_LINK_INPUT_COMPILER, "--driver-mode=cl", "--target=" + std::string{triple},
              "/nologo", "/c", "/Zl", "/GS-", "/Fo" + text(actualObject), text(actualSource)};
          if (debug) compile.command.push_back("/Z7");
          compile.commandHash = hash_build_command(compile.command); compile.outputs = {text(actualObject)};
          compile.environment = {{"CL", ""}, {"_CL_", ""}, {"LIB", ""}, {"LINK", ""}, {"_LINK_", ""}};
          d::MsvcNativeLinkCommandInput dllCommand;
          dllCommand.linker = path(VIX_TEST_LINK_INPUT_LINKER); dllCommand.platform = n::native_source_platform_from_compiler_target(triple);
          dllCommand.kind = n::TargetKind::shared_library; dllCommand.profile = debug ? "debug" : "release";
          dllCommand.output = dll; dllCommand.importLibrary = imports; dllCommand.operands = {actualObject};
          if (debug) dllCommand.programDatabase = pdb;
          dllCommand.options = {"/NODEFAULTLIB"};
          const auto actualDllInvocation = d::make_msvc_native_link_command(dllCommand);
          require(actualDllInvocation.valid(), "DLL associated-output command was rejected");
          BuildTask link; link.id = "link:DLL"; link.kind = BuildTaskKind::Link; link.workingDirectory = owner;
          link.command = actualDllInvocation.arguments; link.commandHash = hash_build_command(link.command); link.environment = compile.environment;
          link.inputs = {text(actualObject)}; link.outputs = {text(dll), text(imports)}; link.deps = {compile.id};
          if (debug) link.outputs.push_back(text(pdb));
          auto dllRequest = std::make_shared<n::NativeLinkInputRequest>(); dllRequest->platform = dllCommand.platform;
          dllRequest->operands = {actualObject}; dllRequest->optionalImportLibrary = imports; link.nativeLinkInputs = dllRequest;
          options.tasks = {compile, link}; options.jobs = 2;
          auto actual = engine.execute(options);
          if (!actual.success()) for (const auto &taskResult : actual.taskResults) std::cerr << taskResult.errorMessage << taskResult.output << '\n';
          require(actual.success(), "real DLL optional-output graph failed");
          const bool emittedImports = fs::exists(imports);
          n::NativeBuildPlan plan; plan.projectRoot = owner; plan.buildRoot = build; plan.tasks = options.tasks;
          n::NativeBuildPlan::Publication publication; publication.taskId = link.id; publication.temporaryPath = dll; publication.finalPath = finalDll;
          publication.commandHash = link.commandHash; publication.linkInputs.push_back({actualObject, actualObject, {}});
          publication.machineOutput = true; publication.machinePlatform = dllCommand.platform;
          publication.additionalOutputs.push_back({imports, finalImports, {}, n::NativeAssociatedArtifactKind::optional_import_library});
          if (debug) publication.additionalOutputs.push_back({pdb, finalPdb, {}, n::NativeAssociatedArtifactKind::debug_database});
          plan.publications.push_back(publication);
          if (!exported)
          {
            require(fs::exists(finalImports), "no-export transition did not begin with a published import library");
            const auto oldImage = read(finalDll), oldReceipt = read(receipt), oldImports = read(finalImports);
            write(imports, "injected after completed process");
            require(!n::publish_native_plan_outputs(plan, actual, issue) && issue.find("changed after owned") != issue.npos &&
                read(finalDll) == oldImage && read(receipt) == oldReceipt && read(finalImports) == oldImports,
                "changed optional-output absence damaged the last published DLL or receipt");
            actual = engine.execute(options);
            require(actual.success(), "retry after optional-output corruption did not recreate the DLL set");
          }
          n::NativeBuildInputSnapshot snapshot;
          const auto published = n::publish_native_plan_outputs(plan, actual, issue, &snapshot);
          if (!published) std::cerr << triple << " debug=" << debug << " exported=" << exported << ": " << issue << '\n';
          require(published, "real DLL associated-output publication failed");
          require(n::native_input_snapshot_matches(snapshot, issue) &&
              n::native_artifact_target_issue(n::inspect_native_artifact(finalDll), dllCommand.platform).empty() &&
              read(receipt).starts_with("native-link-publication-v4\n"), "DLL associated-output receipt or surviving inputs are invalid");
          require(fs::exists(finalImports) == emittedImports, "publication disagrees with actual owned import-library presence");
          if (debug) require(fs::file_size(finalPdb) > 0, "PDB was not published with its DLL");
          if (emittedImports)
          {
            const auto info = n::inspect_native_artifact(finalImports);
            require(info.archive && n::native_artifact_target_issue(info, dllCommand.platform).empty() &&
                std::all_of(info.coffImportLibraries.begin(), info.coffImportLibraries.end(), [](const auto &name) { return name == "candidate.dll"; }),
                "published import library has contradictory architecture or DLL evidence");
            if (exported) require(!info.coffImportLibraries.empty(), "exported symbol import evidence was not observed");
          }
          else
          {
            write(finalImports, "unexpected formerly absent output");
            require(!n::native_input_snapshot_matches(snapshot, issue), "published snapshot forgot import-library absence");
            fs::remove(finalImports);
            require(n::native_input_snapshot_matches(snapshot, issue), "removing unexpected output did not restore absence observation");
          }
        }
        fs::remove(finalDll); fs::remove(finalImports); fs::remove(finalPdb); fs::remove(receipt); fs::remove(actualObject);
      }
#endif
    std::cout << checks << " Engine-owned link-input execution checks passed; controlled process is not MSVC qualification\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
