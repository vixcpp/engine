#include "GeneratedFilesOperation.hpp"
#include "FileReplacement.hpp"
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <set>
namespace vix::engine::detail
{
  namespace
  {
    namespace fs = std::filesystem;
    constexpr std::uintmax_t byteLimit = 64 * 1024 * 1024;
    std::string text(const fs::path &path)
    { const auto bytes = path.generic_u8string(); return {bytes.begin(), bytes.end()}; }
    fs::path path(std::string_view value)
    {
      std::u8string bytes;
      for (const char byte : value) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
      return fs::path{bytes};
    }
    bool digest(std::string_view value)
    { return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); }
    std::string environment_key(std::string name)
    {
#ifdef _WIN32
      for (auto &c : name) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
#endif
      return name;
    }
    bool relative_name(std::string_view value)
    {
      if (value.empty() || value.size() > 1024 || native::normalize_project_relative_path(value) != value) return false;
      for (const auto &component : path(value))
      {
        const auto name = text(component);
        if (name.empty() || name.back() == '.' || name.back() == ' ' || name.find_first_of("<>\"|?*") != std::string::npos ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; })) return false;
        auto stem = name.substr(0, name.find('.'));
        for (auto &c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
            (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem.back() >= '1' && stem.back() <= '9')) return false;
      }
      return true;
    }
    bool directory(const fs::path &value)
    {
      std::error_code error;
      auto status = fs::symlink_status(value, error);
      if (status.type() == fs::file_type::not_found || error == std::errc::no_such_file_or_directory)
      { error.clear(); fs::create_directory(value, error); if (error && error != std::errc::file_exists) return false; error.clear(); status = fs::symlink_status(value, error); }
      return !error && fs::is_directory(status) && !fs::is_symlink(status);
    }
    std::optional<std::string> bounded_read(const fs::path &value)
    {
      std::error_code error;
      if (!fs::is_regular_file(fs::symlink_status(value, error)) || error) return std::nullopt;
      std::ifstream input(value, std::ios::binary); std::string bytes; std::array<char, 8192> buffer{};
      while (input)
      {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > 1024 * 1024 - bytes.size()) return std::nullopt;
        bytes.append(buffer.data(), count);
      }
      if (!input.eof() || input.bad()) return std::nullopt;
      return bytes;
    }
    std::optional<GeneratedFileSet> observe_outputs(const fs::path &root, const std::vector<std::string> &names,
        InputFingerprintSession *borrowed = nullptr, std::uintmax_t maxBytes = byteLimit)
    {
      std::error_code error;
      if (!fs::is_directory(fs::symlink_status(root, error)) || error) return std::nullopt;
      if (names.empty() || names.size() > 256) return std::nullopt;
      std::set<fs::path> directories, files;
      std::set<std::string> portableNames;
      for (const auto &name : names)
      {
        if (!relative_name(name)) return std::nullopt;
        auto folded = name;
        for (auto &c : folded) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!portableNames.insert(folded).second) return std::nullopt;
        const auto file = path(name); files.insert(file);
        for (auto parent = file.parent_path(); !parent.empty(); parent = parent.parent_path()) directories.insert(parent);
      }
      std::size_t entries = 0;
      for (fs::recursive_directory_iterator entry(root, error), end; !error && entry != end; entry.increment(error))
      {
        if (++entries > 4096) return std::nullopt;
        const auto relative = entry->path().lexically_relative(root);
        const auto status = entry->symlink_status(error);
        if (error || fs::is_symlink(status)) return std::nullopt;
        if (fs::is_directory(status)) { if (!directories.contains(relative)) return std::nullopt; }
        else if (!fs::is_regular_file(status) || !files.contains(relative)) return std::nullopt;
      }
      if (error) return std::nullopt;
      GeneratedFileSet result; result.directory = root;
      std::uintmax_t bytes = 0;
      std::optional<InputFingerprintSession> localObservations;
      if (!borrowed) { localObservations.emplace(); borrowed = &*localObservations; }
      for (const auto &name : names)
      {
        const auto file = root / path(name);
        const auto status = fs::symlink_status(file, error);
        if (error || !fs::is_regular_file(status) || fs::hard_link_count(file, error) != 1 || error) return std::nullopt;
        const auto size = fs::file_size(file, error);
        if (error || size > maxBytes - bytes) return std::nullopt;
        const auto sha = borrowed->sha256_file_identity_bounded(file, maxBytes - bytes);
        if (!sha) return std::nullopt;
        const auto observedSize = fs::file_size(file, error);
        if (error || observedSize > maxBytes - bytes) return std::nullopt;
        bytes += observedSize;
        const auto observedStatus = fs::symlink_status(file, error);
        if (error || !fs::is_regular_file(observedStatus) || fs::hard_link_count(file, error) != 1 || error) return std::nullopt;
        const bool executable = (observedStatus.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
        result.files.push_back({name, *sha, executable, observedSize});
      }
      std::map<std::string_view, const GeneratedFileIdentity *> ordered;
      for (const auto &file : result.files) ordered.emplace(file.name, &file);
      std::string material{"vix.generated-outputs.v1;"};
      for (const auto &[name, file] : ordered)
        material += std::to_string(name.size()) + ":" + std::string{name} + ":" + file->sha256 + (file->executable ? ":x;" : ":-;");
      result.identity = sha256_hex(material);
      return result;
    }
  }

  bool generated_file_set_matches(const GeneratedFileSet &files, InputFingerprintSession &observations)
  {
    if (files.files.empty() || files.files.size() > 256 || !digest(files.identity)) return false;
    std::error_code error;
    if (fs::canonical(files.directory, error) != files.directory || error) return false;
    std::vector<std::string> names;
    std::set<std::string> unique;
    for (const auto &file : files.files)
    {
      if (!relative_name(file.name) || !unique.insert(file.name).second) return false;
      names.push_back(file.name);
    }
    const auto current = observe_outputs(files.directory, names, &observations);
    return current && current->identity == files.identity && std::equal(current->files.begin(), current->files.end(), files.files.begin(), files.files.end(),
        [](const auto &a, const auto &b) { return a.name == b.name && a.sha256 == b.sha256 && a.executable == b.executable && a.size == b.size; });
  }

  bool valid_generated_file_name(std::string_view value) { return relative_name(value); }

  std::string generated_files_task_issue(const BuildTask &task)
  {
    if (!task.generation) return {};
    const auto &recipe = *task.generation;
    if (task.kind != BuildTaskKind::Generate || task.inheritEnvironment || task.expectedExitCode != 0 || task.expectNonzeroExit)
      return "generated-file tasks require Generate, an explicit environment and normal exit zero";
    if (task.command.empty() || task.command.front().empty() || !recipe.stateRoot.is_absolute() ||
        !task.workingDirectory.is_absolute() || recipe.outputs.empty() || recipe.outputs.size() > 256 || recipe.inputs.size() > 256 || task.deps.size() > 256 ||
        task.command.size() > 256 || task.environment.size() > 256 || recipe.priorOutputs.size() > 256 ||
        task.deps.size() + recipe.priorOutputs.size() > 256) return "generated-file task exceeds its declaration limits";
    const auto nulPath = [](const fs::path &value) { return value.native().find(fs::path::value_type{}) != fs::path::string_type::npos; };
    if (nulPath(recipe.stateRoot) || nulPath(task.workingDirectory)) return "generated-file paths must not contain NUL";
    for (const auto &input : recipe.inputs) if (nulPath(input.path)) return "generated input paths must not contain NUL";
    if (recipe.workingSubdirectory != "." && !relative_name(recipe.workingSubdirectory))
      return "generated-file working subdirectory must remain in its owned workspace";
    std::set<std::string> names;
    std::size_t bytes = task.commandHash.size() + text(recipe.stateRoot).size() + text(task.workingDirectory).size();
    for (const auto &[name, files] : recipe.priorOutputs)
    {
      if (name.empty() || name.size() > 1024 || !files || files->files.empty() || files->files.size() > 256 || task.has_dependency(name))
        return "prior generated outputs require distinct bounded producer names and complete output evidence";
      bytes += name.size();
    }
    for (const auto &dependency : task.deps)
    {
      if (dependency.size() > 1024) return "generator dependency name exceeds its length limit";
      bytes += dependency.size();
    }
    bytes += recipe.workingSubdirectory.size();
    for (const auto &input : recipe.inputs)
    {
      if (input.path.native().size() > 32768 || input.producer.size() > 1024) return "generated input locator exceeds its length limit";
      bytes += text(input.path).size() + input.producer.size() + input.output.size();
    }
    for (const auto &name : recipe.outputs)
    {
      auto folded = name;
      for (auto &c : folded) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      if (!relative_name(name) || !names.insert(folded).second) return "generated outputs require unique portable relative file names";
      for (auto parent = path(folded).parent_path(); !parent.empty(); parent = parent.parent_path())
        if (names.contains(text(parent))) return "generated outputs cannot overlap a parent file";
      bytes += name.size();
    }
    for (const auto &a : names) for (const auto &b : names)
      if (a != b && b.starts_with(a + '/')) return "generated outputs cannot overlap a parent file";
    if (!recipe.stdoutOutput.empty() && std::find(recipe.outputs.begin(), recipe.outputs.end(), recipe.stdoutOutput) == recipe.outputs.end())
      return "generator stdout-output must name one declared output";
    bytes += recipe.stdoutOutput.size();
    std::set<fs::path> parents;
    for (const auto &name : names)
      for (auto parent = path(name).parent_path(); !parent.empty(); parent = parent.parent_path())
      {
        parents.insert(parent);
        if (parents.size() + names.size() > 4096) return "declared generation output tree exceeds 4096 entries";
      }
    std::set<std::string> environment;
    for (const auto &[name, value] : task.environment)
    {
      if (name.empty() || name.find_first_of("=\0", 0, 2) != name.npos || value.find('\0') != value.npos || !environment.insert(environment_key(name)).second)
        return "generated-file environment names must be unique and values must not contain NUL";
      bytes += name.size() + value.size();
    }
    for (const auto &arg : task.command) { if (arg.find('\0') != arg.npos) return "generated-file arguments must not contain NUL"; bytes += arg.size(); }
    for (std::size_t index = 1; index < task.command.size(); ++index)
    {
      const auto binding = parse_generated_argument(task.command[index]);
      if (!binding || (binding->kind == GeneratedArgumentKind::input && binding->index >= recipe.inputs.size()) ||
          (binding->kind == GeneratedArgumentKind::output && (binding->index >= recipe.outputs.size() ||
              (!recipe.stdoutOutput.empty() && recipe.outputs[binding->index] == recipe.stdoutOutput))))
        return "invalid generator input/output argument placeholder";
    }
    if (bytes > 1024 * 1024) return "generated-file declarations exceed 1 MiB";
    for (const auto &input : recipe.inputs)
      if ((!input.path.empty() && (!input.producer.empty() || !input.output.empty())) ||
          (input.path.empty() && (input.producer.empty() || !relative_name(input.output) || (!task.has_dependency(input.producer) && !recipe.priorOutputs.contains(input.producer)))))
        return "generated-file input requires a path or a declared producer dependency and output";
    return {};
  }

  struct GeneratedFilesOperation::Impl
  {
    struct Input { fs::path path; fs::path resolved; std::string sha; bool executable; };
    BuildTask task;
    std::string problem, key;
    fs::path root, temporary, receipt, workingDirectory, stagingParent, originalWorkingDirectory;
    std::vector<Input> inputs;
    std::map<std::string, std::shared_ptr<const GeneratedFileSet>> dependencies;
    std::uintmax_t inputBytes{0};
    std::ofstream stdoutFile;
    std::size_t stdoutBytes{0};
    std::atomic<int> stdoutFailure{0}; // 1: resource limit; 2: file write.

    std::shared_ptr<const GeneratedFileSet> reused;
    explicit Impl(const BuildTask &source) : task(source), originalWorkingDirectory(source.workingDirectory) {}
    ~Impl()
    {
      if (stdoutFile.is_open()) stdoutFile.close();
      if (temporary.empty()) return;
      std::error_code error;
      const auto status = fs::symlink_status(temporary.parent_path(), error);
      if (error || !fs::is_directory(status) || fs::is_symlink(status) ||
          fs::canonical(temporary.parent_path(), error) != stagingParent || error) return;
      fs::remove_all(temporary, error);
    }
    bool owned_directories_match()
    {
      std::error_code error;
      for (const auto *name : {"objects", "receipts", "staging"})
      {
        const auto file = root / name;
        const auto status = fs::symlink_status(file, error);
        if (error || !fs::is_directory(status) || fs::is_symlink(status)) return false;
      }
      if (!temporary.empty())
      {
        const auto status = fs::symlink_status(temporary, error);
        if (error || !fs::is_directory(status) || fs::is_symlink(status)) return false;
      }
      return !stagingParent.empty() && fs::canonical(root / "staging", error) == stagingParent && !error;
    }
    void fail(std::string message) { if (problem.empty()) problem = std::move(message); }
    bool observe(const fs::path &file, InputFingerprintSession &observations, std::string &material)
    {
      std::error_code error;
      const auto logical = fs::absolute(file, error);
      if (error) return false;
      const auto resolved = fs::canonical(logical, error);
      if (error || !fs::is_regular_file(resolved, error) || error) return false;
      const auto size = fs::file_size(resolved, error);
      if (error || size > byteLimit - inputBytes) return false;
      const auto sha = observations.sha256_file_identity_bounded(resolved, byteLimit - inputBytes);
      if (!sha || fs::canonical(logical, error) != resolved || error) return false;
      const auto observedSize = fs::file_size(resolved, error);
      if (error || observedSize > byteLimit - inputBytes) return false;
      const auto status = fs::status(resolved, error);
      if (error || !fs::is_regular_file(status)) return false;
      const bool executable = (status.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
      inputBytes += observedSize;
      inputs.push_back({logical, resolved, *sha, executable}); material += *sha;
      return true;
    }
    bool inputs_match()
    {
      std::error_code error;
      if (fs::canonical(task.generation->stateRoot, error) != root || error ||
          fs::canonical(originalWorkingDirectory, error) != workingDirectory || error) return false;
      InputFingerprintSession fresh;
      for (const auto &input : inputs)
      {
        if (fs::canonical(input.path, error) != input.resolved || error) return false;
        const auto sha = fresh.sha256_file_identity_bounded(input.resolved, byteLimit);
        if (!sha || *sha != input.sha || fs::canonical(input.path, error) != input.resolved || error) return false;
        const auto status = fs::status(input.resolved, error);
        const bool executable = (status.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
        if (error || !fs::is_regular_file(status) || executable != input.executable) return false;
      }
      for (const auto &[name, dependency] : dependencies)
      {
        (void)name;
        std::vector<std::string> names;
        for (const auto &file : dependency->files) names.push_back(file.name);
        if (fs::canonical(dependency->directory, error) != dependency->directory || error) return false;
        const auto current = observe_outputs(dependency->directory, names, &fresh);
        if (!current || current->identity != dependency->identity) return false;
      }
      return true;
    }
  };

  GeneratedFilesOperation::GeneratedFilesOperation(const BuildTask &task,
      const std::map<std::string, std::shared_ptr<const GeneratedFileSet>> &dependencies, bool useCache, GeneratedToolObservations &tools) : impl_(std::make_unique<Impl>(task))
  {
    auto &state = *impl_;
    if (const auto issue = generated_files_task_issue(task); !issue.empty()) { state.fail(issue); return; }
    const auto &recipe = *task.generation;
    std::error_code error;
    fs::create_directories(recipe.stateRoot.parent_path(), error);
    if (error || !directory(recipe.stateRoot)) { state.fail("generation state root is unavailable or is a symlink"); return; }
    state.root = fs::canonical(recipe.stateRoot, error);
    if (error || !directory(state.root / "objects") || !directory(state.root / "receipts") || !directory(state.root / "staging"))
    { state.fail("generation state directories are unavailable or contain a symlink"); return; }
    state.workingDirectory = fs::canonical(task.workingDirectory, error);
    if (error) { state.fail("generator working directory is unavailable"); return; }
    state.stagingParent = fs::canonical(state.root / "staging", error);
    if (error) { state.fail("cannot bind generation staging directory"); return; }
    auto keyData = nlohmann::json{{"schema", "generated-files-v1"}, {"argv", task.command}, {"environment", task.environment},
        {"working-directory", text(state.workingDirectory)}, {"isolated-working-directory", recipe.isolatedWorkingDirectory},
        {"working-subdirectory", recipe.workingSubdirectory}, {"outputs", recipe.outputs}, {"configuration", task.commandHash}};
    if (!recipe.stdoutOutput.empty()) keyData["stdout-output"] = recipe.stdoutOutput;
    if (error) { state.fail("generator working directory is unavailable"); return; }
    InputFingerprintSession observations;
    ExecutableSearchEnvironment searchEnvironment;
    for (const auto &[name, value] : task.environment)
    {
      if (environment_key(name) == "PATH") searchEnvironment.path = value;
      if (environment_key(name) == "PATHEXT") searchEnvironment.pathExtensions = value;
    }
    const auto tool = resolve_executable_on_path(path(task.command.front()), task.workingDirectory, searchEnvironment);
    std::string toolIdentity;
    {
      std::lock_guard<std::mutex> lock(tools.mutex);
      if (!tool || !state.observe(*tool, tools.files, toolIdentity))
      { state.fail("generator tool is not a verified executable file"); return; }
    }
    {
      std::ifstream executable(state.inputs.back().resolved, std::ios::binary);
      char magic[2]{};
      if (executable.read(magic, static_cast<std::streamsize>(sizeof(magic))) && magic[0] == '#' && magic[1] == '!')
      {
        state.fail("generator scripts require an explicitly selected interpreter executable and a declared script input"); return;
      }
    }
    keyData["tool"] = {text(*tool), text(state.inputs.back().resolved), toolIdentity, state.inputs.back().executable};
    state.task.command.front() = text(*tool);
    std::vector<fs::path> actualInputs;
    for (const auto &input : recipe.inputs)
    {
      auto file = input.path;
      const GeneratedFileIdentity *expectedOutput = nullptr;
      nlohmann::json identity;
      if (!input.producer.empty())
      {
        const auto producer = dependencies.find(input.producer);
        if (producer == dependencies.end() || !producer->second ||
            std::none_of(producer->second->files.begin(), producer->second->files.end(), [&](const auto &item) { return item.name == input.output; }))
        { state.fail("required generated input is unavailable: " + input.producer + "/" + input.output); return; }
        const auto expected = std::find_if(producer->second->files.begin(), producer->second->files.end(), [&](const auto &item) { return item.name == input.output; });
        expectedOutput = &*expected;
        file = producer->second->directory / path(input.output);
        identity = {input.producer, input.output};
      }
      else { if (file.is_relative()) file = task.workingDirectory / file; identity = {"source", text(file)}; }
      std::string sha;
      if (!state.observe(file, observations, sha)) { state.fail("generator input is not a readable stable regular file: " + text(file)); return; }
      if (expectedOutput)
      {
        const auto status = fs::symlink_status(file, error);
        const bool executable = (status.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
        if (error || !fs::is_regular_file(status) || fs::hard_link_count(file, error) != 1 || error ||
            sha != expectedOutput->sha256 || executable != expectedOutput->executable || state.inputs.back().resolved != file.lexically_normal())
        { state.fail("generated producer output changed after publication: " + input.producer + "/" + input.output); return; }
      }
      actualInputs.push_back(file); if (input.producer.empty()) identity.push_back(text(state.inputs.back().resolved)); identity.push_back(sha); identity.push_back(state.inputs.back().executable); keyData["inputs"].push_back(std::move(identity));
    }
    std::uintmax_t dependencyBytes = 0;
    for (const auto &[name, files] : dependencies)
    {
      if (!files) { state.fail("generated dependency has no verified output set"); return; }
      std::vector<std::string> names;
      for (const auto &file : files->files) names.push_back(file.name);
      if (fs::canonical(files->directory, error) != files->directory || error)
      { state.fail("generated dependency output directory changed: " + name); return; }
      const auto current = observe_outputs(files->directory, names, &observations, byteLimit - dependencyBytes);
      if (!current || current->identity != files->identity ||
          !std::equal(current->files.begin(), current->files.end(), files->files.begin(), files->files.end(),
              [](const auto &a, const auto &b) { return a.name == b.name && a.sha256 == b.sha256 && a.executable == b.executable && a.size == b.size; }))
      { state.fail("generated dependency output set changed after publication: " + name); return; }
      for (const auto &file : current->files) dependencyBytes += file.size;
      keyData["dependencies"][name] = files->identity;
    }
    state.dependencies = dependencies;
    state.key = sha256_hex(keyData.dump());
    state.receipt = state.root / "receipts" / (state.key + ".json");
    const auto receiptStatus = fs::symlink_status(state.receipt, error);
    if (!error && fs::exists(receiptStatus) && (!fs::is_regular_file(receiptStatus) || fs::is_symlink(receiptStatus)))
    { state.fail("generation receipt is not a regular owned file"); return; }
    error.clear();
    const auto cachedRecord = useCache ? bounded_read(state.receipt) : std::optional<std::string>{};
    if (const auto &bytes = cachedRecord; bytes)
    {
      const auto record = nlohmann::json::parse(*bytes, nullptr, false);
      if (record.is_object() && record.contains("schema") && record["schema"].is_string() && record["schema"] == "generated-files-v1" &&
          record.contains("key") && record["key"].is_string() && record["key"] == state.key && record.contains("content") && record["content"].is_string() && digest(record["content"].get<std::string>()))
      {
        auto files = observe_outputs(state.root / "objects" / record["content"].get<std::string>(), recipe.outputs);
        if (files && files->identity == record["content"].get<std::string>() && state.inputs_match() && state.owned_directories_match())
        {
          for (const auto &input : state.inputs) files->observedInputs.push_back({input.path, input.resolved, input.sha, input.executable});
          files->workingDirectory = task.workingDirectory; files->resolvedWorkingDirectory = state.workingDirectory;
          state.reused = std::make_shared<GeneratedFileSet>(*files); return;
        }
      }
    }
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
      const auto candidate = state.root / "staging" / (state.key + "-" +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
      if (fs::create_directory(candidate, error)) { state.temporary = candidate; break; }
      if (error && error != std::errc::file_exists) break;
      error.clear();
    }
    if (state.temporary.empty() || !directory(state.temporary / "outputs")) { state.fail("cannot create owned generation staging directory"); return; }
    if (recipe.isolatedWorkingDirectory)
    {
      state.task.workingDirectory = state.temporary / "work" / path(recipe.workingSubdirectory);
      fs::create_directories(state.task.workingDirectory, error);
      if (error) { state.fail("cannot prepare generator's owned working directory"); return; }
    }
    for (const auto &output : recipe.outputs)
    {
      const auto parent = (state.temporary / "outputs" / path(output)).parent_path();
      fs::create_directories(parent, error);
      if (error) { state.fail("cannot prepare declared generation output parents"); return; }
    }
    if (!recipe.stdoutOutput.empty())
    {
      state.stdoutFile.open(state.temporary / "outputs" / path(recipe.stdoutOutput), std::ios::binary | std::ios::trunc);
      if (!state.stdoutFile) { state.fail("cannot open declared generator stdout output"); return; }
    }
    const auto expand = [&](const std::string &argument) -> std::optional<std::string> {
      const auto binding = parse_generated_argument(argument);
      if (!binding) return std::nullopt;
      switch (binding->kind)
      {
      case GeneratedArgumentKind::literal: return argument;
      case GeneratedArgumentKind::output_root: return text(state.temporary / "outputs");
      case GeneratedArgumentKind::input:
        return binding->index < actualInputs.size() ? std::optional{text(actualInputs[binding->index])} : std::nullopt;
      case GeneratedArgumentKind::output:
        return binding->index < recipe.outputs.size() ? std::optional{text(state.temporary / "outputs" / path(recipe.outputs[binding->index]))} : std::nullopt;
      }
      return std::nullopt;
    };
    for (std::size_t index = 1; index < state.task.command.size(); ++index)
    {
      const auto expanded = expand(state.task.command[index]);
      if (!expanded) { state.fail("invalid generator input/output argument placeholder"); return; }
      state.task.command[index] = *expanded;
    }
  }
  GeneratedFilesOperation::~GeneratedFilesOperation() = default;
  const std::string &GeneratedFilesOperation::issue() const noexcept { return impl_->problem; }
  const BuildTask &GeneratedFilesOperation::prepared_task() const noexcept { return impl_->task; }
  std::shared_ptr<const GeneratedFileSet> GeneratedFilesOperation::cached() const noexcept { return impl_->reused; }

  bool GeneratedFilesOperation::captures_stdout() const noexcept
  { return !impl_->task.generation->stdoutOutput.empty(); }
  bool GeneratedFilesOperation::capture_failed() const noexcept
  { return impl_->stdoutFailure.load(std::memory_order_relaxed) != 0; }
  std::string_view GeneratedFilesOperation::capture_issue() const noexcept
  {
    switch (impl_->stdoutFailure.load(std::memory_order_relaxed))
    {
    case 1: return "generator stdout output exceeds 8 MiB";
    case 2: return "cannot write declared generator stdout output";
    default: return {};
    }
  }
  bool GeneratedFilesOperation::capture_stdout(process::OutputStream stream, std::string_view bytes) noexcept
  {
    if (stream != process::OutputStream::stdout_stream) return true;
    if (capture_failed()) return false;
    auto &state = *impl_;
    constexpr std::size_t limit = 8 * 1024 * 1024;
    if (bytes.size() > limit - state.stdoutBytes)
    { state.stdoutFailure.store(1, std::memory_order_relaxed); return false; }
    try
    {
      state.stdoutFile.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      if (!state.stdoutFile) { state.stdoutFailure.store(2, std::memory_order_relaxed); return false; }
      state.stdoutBytes += bytes.size();
      return true;
    }
    catch (...) { state.stdoutFailure.store(2, std::memory_order_relaxed); return false; }
  }

  std::shared_ptr<const GeneratedFileSet> GeneratedFilesOperation::publish(std::string_view capturedStdout)
  {
    auto &state = *impl_;
    if (!state.problem.empty()) return {};
    if (captures_stdout())
    {
      state.stdoutFile.flush(); state.stdoutFile.close();
      if (!state.stdoutFile || capture_failed() || capturedStdout.size() != state.stdoutBytes)
      { state.fail("declared generator stdout output is incomplete"); return {}; }
    }
    if (!state.inputs_match() || !state.owned_directories_match())
    { state.fail("generator inputs, tool or owned state directories changed during execution"); return {}; }
    const auto outputs = observe_outputs(state.temporary / "outputs", state.task.generation->outputs);
    if (!outputs) { state.fail("generator did not produce a complete regular declared output set within 64 MiB"); return {}; }
    if (captures_stdout())
    {
      const auto selected = std::find_if(outputs->files.begin(), outputs->files.end(), [&](const auto &file) {
        return file.name == state.task.generation->stdoutOutput;
      });
      if (selected == outputs->files.end() || selected->sha256 != sha256_hex(capturedStdout))
      { state.fail("declared generator stdout file differs from its observed stream"); return {}; }
    }
    const auto destination = state.root / "objects" / outputs->identity;
    std::error_code error;
    if (!fs::exists(destination, error))
    {
      error.clear(); fs::rename(state.temporary / "outputs", destination, error);
      if (error && !fs::exists(destination)) { state.fail("cannot publish generated content directory"); return {}; }
    }
    auto current = observe_outputs(destination, state.task.generation->outputs);
    if (!current || current->identity != outputs->identity)
    {
      // Derived data may be missing/corrupt. Repair declared regular files only;
      // never follow a conflicting symlink or remove undeclared user content.
      if (!directory(destination)) { state.fail("generation content directory is contradictory"); return {}; }
      for (const auto &file : outputs->files)
      {
        auto parent = destination;
        for (const auto &component : path(file.name).parent_path())
        { parent /= component; if (!directory(parent)) { state.fail("generated output parent is contradictory"); return {}; } }
        const auto final = destination / path(file.name);
        const auto status = fs::symlink_status(final, error);
        if (!error && fs::exists(status) && (!fs::is_regular_file(status) || fs::is_symlink(status)))
        { state.fail("generated output is not an owned regular file"); return {}; }
        error.clear();
        const auto staged = state.temporary / "outputs" / path(file.name);
        if (!replace_file(staged, final, error)) { state.fail("cannot publish a regenerated output file"); return {}; }
      }
      current = observe_outputs(destination, state.task.generation->outputs);
    }
    if (!current || current->identity != outputs->identity || !state.inputs_match() || !state.owned_directories_match())
    { state.fail("generated output set or inputs changed before receipt publication"); return {}; }
    const auto record = nlohmann::json{{"schema", "generated-files-v1"}, {"key", state.key}, {"content", outputs->identity}}.dump();
    const auto receipt = state.temporary / "receipt.json";
    { std::ofstream stream(receipt, std::ios::binary); stream << record; stream.close(); if (!stream) { state.fail("cannot write generated output receipt"); return {}; } }
    if (!replace_file(receipt, state.receipt, error)) { state.fail("cannot publish generated output receipt"); return {}; }
    for (const auto &input : state.inputs) current->observedInputs.push_back({input.path, input.resolved, input.sha, input.executable});
    current->workingDirectory = state.originalWorkingDirectory; current->resolvedWorkingDirectory = state.workingDirectory;
    return std::make_shared<GeneratedFileSet>(*current);
  }
}
