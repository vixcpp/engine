#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativePlatform.hpp>
#include "PortableOutputPath.hpp"
#include "BootstrapWire.hpp"
#include "BootstrapDirectoryNamespace.hpp"
#include "WindowsEnvironment.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    constexpr std::string_view magic = "VIX-BOOTSTRAP-PLAN\n";
    using PathKey = std::filesystem::path::string_type;
    PathKey path_key(std::string_view value)
    {
#ifdef _WIN32
      return path_from_utf8(value).generic_wstring();
#else
      return path_from_utf8(value).generic_string();
#endif
    }
    struct PathLess
    {
      bool operator()(const PathKey &left, const PathKey &right) const
      {
#ifdef _WIN32
        const auto order = CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(), static_cast<int>(right.size()), TRUE);
        if (!order) throw std::runtime_error("cannot compare bootstrap output paths");
        return order == CSTR_LESS_THAN;
#else
        return left < right;
#endif
      }
    };
    bool bounded_text(std::string_view value)
    {
      return value.size() <= maximum_text_bytes &&
          std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; });
    }
    bool digest(std::string_view value)
    {
      return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      });
    }
    bool relative(std::string_view value, bool sourceLocator = false)
    {
      if (value.empty() || !bounded_text(value) || value.find('\\') != value.npos ||
          value.find(':') != value.npos || value.front() == '/' || value.back() == '/') return false;
      const auto path = path_from_utf8(value);
      std::size_t depth = 0;
      for (const auto &component : path)
      {
        if (++depth > 256) return false;
        if (component == ".." || component == ".") { if (sourceLocator) continue; return false; }
        if (native::detail::portable_output_component_issue(path_to_utf8(component))) return false;
      }
      return path.is_relative();
    }
    bool input_path(std::string_view value)
    {
      const auto literal = [](std::string_view text) {
        for (std::size_t index = 0; index < text.size(); ++index)
          if (text[index] == '@')
          { if (index + 1 == text.size() || text[index + 1] != '@') return false; ++index; }
        return true;
      };
      if (value.starts_with("@source@/")) return literal(value.substr(9)) && relative(value.substr(9), true);
      return !value.empty() && bounded_text(value) && literal(value) && path_from_utf8(value).is_absolute();
    }
  }

  std::filesystem::path path_from_utf8(std::string_view value)
  { return std::filesystem::path{std::u8string{value.begin(), value.end()}}; }

  std::string path_to_utf8(const std::filesystem::path &value)
  { const auto bytes = value.generic_u8string(); return {bytes.begin(), bytes.end()}; }

  std::string host_identity()
  {
    const auto platform = native::native_host_source_platform();
    return std::string{platform.operatingSystem ? native::to_string(*platform.operatingSystem) : "unknown"} + "-" +
        std::string{platform.architecture ? native::to_string(*platform.architecture) : "unknown"};
  }

  static std::string validate_impl(const Plan &plan)
  {
    if (plan.format != 1 && plan.format != 2 && plan.format != 3) return "unsupported bootstrap plan format";
    if (plan.format == 1 && (!plan.lookupAccess.empty() || !plan.lookupDirectories.empty()))
      return "bootstrap plan format 1 cannot discard lookup permission witnesses";
    if (plan.format >= 2 && (!digest(plan.lookupAccess) || plan.lookupDirectories.size() != plan.directories.size()))
      return "bootstrap plan requires complete lookup permission witnesses";
    if (plan.host != host_identity() || plan.host.find("unknown") != plan.host.npos)
      return "bootstrap plan requires a different or unsupported host";
    if (!digest(plan.configuration)) return "bootstrap plan requires a configuration identity";
    if (plan.inputs.empty() || plan.inputs.size() > maximum_entries || plan.steps.empty() ||
        plan.steps.size() > maximum_steps || plan.artifacts.empty() || plan.artifacts.size() > maximum_entries)
      return "bootstrap plan is empty or exceeds entry limits";
    if (plan.directories.size() > maximum_entries) return "bootstrap directory count exceeds its limit";
    if (plan.environment.size() > 64) return "bootstrap inherited environment exceeds its entry limit";
    std::set<std::string> inputs, ids, directories, variables, outputNames;
    std::set<PathKey, PathLess> finalOutputs;
    std::set<PathKey, PathLess> outputs;
    std::size_t fields = maximum_fields;
    const auto charge = [&](std::size_t count) { if (count > fields) return false; fields -= count; return true; };
    if (!charge(2 * plan.inputs.size() + 2 * plan.directories.size() + 2 * plan.environment.size() +
        2 * plan.lookupDirectories.size() + plan.artifacts.size() + (plan.format >= 2 ? 18 : 16)))
      return "bootstrap plan exceeds its aggregate field limit";
    for (const auto &variable : plan.environment)
      if (variable.path.empty() || variable.path.size() > 1024 || variable.path.find('=') != variable.path.npos ||
          !bounded_text(variable.path) || !digest(variable.sha256) || !variables.insert(variable.path).second)
        return "bootstrap inherited environment witness is invalid or duplicated";
    for (const auto &input : plan.inputs)
      if (!input_path(input.path) || !digest(input.sha256) || !inputs.insert(input.path).second)
        return "bootstrap plan has an invalid or duplicate input";
    for (const auto &directory : plan.directories)
      if ((directory.path != "@source@" && !input_path(directory.path)) || !digest(directory.sha256) || !directories.insert(directory.path).second)
        return "bootstrap plan has an invalid or duplicate directory witness";
    std::set<std::string> lookups;
    for (const auto &directory : plan.lookupDirectories)
      if (!directories.contains(directory.path) || !digest(directory.sha256) || !lookups.insert(directory.path).second)
        return "bootstrap lookup permission witness is invalid, duplicated or lacks its structural namespace";
    for (const auto &step : plan.steps)
    {
      if (step.dependencies.size() > maximum_steps) return "bootstrap step dependency limit exceeded";
      for (const auto &dependency : step.dependencies)
        if (!ids.contains(dependency)) return "bootstrap steps are not in complete dependency order";
      if (step.id.empty() || !bounded_text(step.id) || !ids.insert(step.id).second ||
          step.arguments.empty() || step.arguments.size() > 4096 || step.outputs.empty() || step.outputs.size() > 256)
        return "bootstrap plan has an invalid or duplicate step";
      if (!charge(step.arguments.size() + step.outputs.size() + step.dependencies.size() + 2 * step.environment.size() + 16))
        return "bootstrap plan exceeds its aggregate field limit";
      if ((step.archiveOutput && (!step.machineOutput || step.linkImage)) ||
          (step.linkImage && !step.machineOutput) || (step.sharedImage && !step.linkImage))
        return "bootstrap output roles are contradictory";
      if (step.compileEvidence)
      {
        const auto &evidence = *step.compileEvidence;
        if (plan.format < 3 || !step.machineOutput || step.archiveOutput || step.linkImage ||
            !inputs.contains(evidence.source) || !relative(evidence.report) ||
            evidence.report == step.outputs.front() ||
            std::find(step.outputs.begin(), step.outputs.end(), evidence.report) == step.outputs.end() ||
            (evidence.format != CompilerDependencyFormat::make && evidence.format != CompilerDependencyFormat::msvc_source_dependencies) ||
            !charge(4)) return "bootstrap compilation evidence is invalid or cannot be represented by its format";
      }
      else if (plan.format >= 3 && step.machineOutput && !step.archiveOutput && !step.linkImage)
        return "bootstrap compilation requires an explicit dependency report";
      if (step.archiveOutput || step.linkImage) finalOutputs.insert(path_key(step.outputs.front()));
      if (step.directory != "@source@" && !(step.directory.starts_with("@source@/") && relative(std::string_view{step.directory}.substr(9), true)))
        return "bootstrap step working directory must belong to its source root";
      if (!inputs.contains(step.arguments.front())) return "bootstrap executable is not a verified input";
      for (const auto &argument : step.arguments)
        if (!bounded_text(argument)) return "bootstrap argument exceeds its limit or contains controls";
      if (step.environment.size() > 256) return "bootstrap environment exceeds its entry limit";
      std::set<std::string> names;
      for (const auto &[name, value] : step.environment)
        if (name.empty() || !bounded_text(name) || name.find('=') != name.npos || !bounded_text(value) || !names.insert(name).second)
          return "bootstrap environment has an invalid or duplicate variable";
      for (const auto &output : step.outputs)
      {
        if (!relative(output)) return "bootstrap outputs collide or escape their operation";
        const auto key = path_key(output);
        const auto equal = [](const PathKey &left, const PathKey &right) { return !PathLess{}(left, right) && !PathLess{}(right, left); };
        if (equal(key, path_key(".bootstrap-complete")) || equal(key, path_key(".bootstrap-complete.tmp")) || !outputs.insert(key).second)
          return "bootstrap outputs collide or escape their operation";
        outputNames.insert(output);
        const auto prefix = path_key(output + '/');
        const auto child = outputs.lower_bound(prefix);
        if (child != outputs.end() && child->size() >= prefix.size() && equal(child->substr(0, prefix.size()), prefix))
          return "bootstrap output file and directory producers collide";
        auto parent = path_from_utf8(output).parent_path();
        while (!parent.empty())
        {
          if (outputs.contains(path_key(path_to_utf8(parent)))) return "bootstrap output file and directory producers collide";
          parent = parent.parent_path();
        }
      }
    }
    std::set<PathKey, PathLess> artifacts;
    for (const auto &artifact : plan.artifacts)
      if (!relative(artifact) || !outputNames.contains(artifact) || !outputs.contains(path_key(artifact)) || !finalOutputs.contains(path_key(artifact)) ||
          !artifacts.insert(path_key(artifact)).second) return "bootstrap artifact lacks a unique final machine producer";
    return {};
  }

  std::string validate(const Plan &plan)
  {
    try { return validate_impl(plan); }
    catch (const std::exception &) { return "bootstrap paths or fields cannot be represented on this host"; }
  }

  std::optional<std::string> encode(const Plan &plan, std::string &issue)
  {
    issue = validate(plan);
    if (!issue.empty()) return std::nullopt;
    try
    {
      wire::Writer writer{magic, "bootstrap plan"};
      writer.number(plan.format); writer.text(plan.host); writer.text(plan.configuration);
      writer.number(plan.inputs.size());
      for (const auto &input : plan.inputs) { writer.text(input.path); writer.text(input.sha256); }
      writer.number(plan.directories.size());
      for (const auto &directory : plan.directories) { writer.text(directory.path); writer.text(directory.sha256); }
      writer.number(plan.environment.size());
      for (const auto &variable : plan.environment) { writer.text(variable.path); writer.text(variable.sha256); }
      if (plan.format >= 2)
      {
        writer.text(plan.lookupAccess); writer.number(plan.lookupDirectories.size());
        for (const auto &directory : plan.lookupDirectories) { writer.text(directory.path); writer.text(directory.sha256); }
      }
      writer.number(plan.steps.size());
      for (const auto &step : plan.steps) wire::write_step(writer, step, plan.format >= 3);
      writer.list(plan.artifacts);
      return std::move(writer.bytes);
    }
    catch (const std::exception &error) { issue = error.what(); return std::nullopt; }
  }

  ReadResult decode(std::string_view bytes)
  {
    if (bytes.size() > maximum_plan_bytes || !bytes.starts_with(magic)) return {{}, "invalid bootstrap plan header or byte limit"};
    try
    {
      wire::Reader reader{bytes.substr(magic.size()), "bootstrap plan"};
      Plan plan;
      plan.format = static_cast<unsigned>(reader.number(std::numeric_limits<unsigned>::max()));
      if (plan.format != 1 && plan.format != 2 && plan.format != 3) return {{}, "unsupported bootstrap plan format"};
      plan.host = reader.text(); plan.configuration = reader.text();
      const auto inputs = reader.number(maximum_entries);
      for (std::size_t index = 0; index < inputs; ++index)
        plan.inputs.push_back({reader.text(), reader.text()});
      const auto directories = reader.number(maximum_entries);
      for (std::size_t index = 0; index < directories; ++index)
        plan.directories.push_back({reader.text(), reader.text()});
      const auto environment = reader.number(64);
      for (std::size_t index = 0; index < environment; ++index)
        plan.environment.push_back({reader.text(), reader.text()});
      if (plan.format >= 2)
      {
        plan.lookupAccess = reader.text();
        const auto lookups = reader.number(maximum_entries);
        for (std::size_t index = 0; index < lookups; ++index) plan.lookupDirectories.push_back({reader.text(), reader.text()});
      }
      const auto steps = reader.number(maximum_steps);
      for (std::size_t index = 0; index < steps; ++index) plan.steps.push_back(wire::read_step(reader, plan.format >= 3));
      plan.artifacts = reader.list(maximum_entries);
      if (!reader.bytes.empty()) return {{}, "trailing bootstrap plan data"};
      const auto issue = validate(plan);
      if (!issue.empty()) return {{}, issue};
      return {std::move(plan), {}};
    }
    catch (const std::exception &error) { return {{}, error.what()}; }
  }

  ReadResult read(const std::filesystem::path &file)
  {
    std::string issue;
    const auto bytes = wire::read_document(file, "bootstrap plan", issue);
    if (!bytes) return {{}, issue};
    return decode(*bytes);
  }

  std::string expand(std::string_view value, const std::filesystem::path &source,
      const std::filesystem::path &build)
  {
    std::string result;
    while (!value.empty())
    {
      if (value.starts_with("@@")) { result += '@'; value.remove_prefix(2); }
      else if (value.starts_with("@source@")) { result += path_to_utf8(source); value.remove_prefix(8); }
      else if (value.starts_with("@build@")) { result += path_to_utf8(build); value.remove_prefix(7); }
      else { result.push_back(value.front()); value.remove_prefix(1); }
    }
    return result;
  }

  std::string escape_literal(std::string_view value)
  {
    std::string result;
    for (const char character : value)
    { result.push_back(character); if (character == '@') result.push_back('@'); }
    return result;
  }

  std::optional<std::string> directory_identity(const std::filesystem::path &directory, DirectoryBudget *shared)
  {
    DirectoryBudget local;
    return namespace_observation::observe(directory, shared ? *shared : local);
  }

}
