#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativePlatform.hpp>
#include "PortableOutputPath.hpp"
#include "WindowsEnvironment.hpp"

#include <algorithm>
#include <charconv>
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
    struct Reader
    {
      std::string_view bytes;
      std::size_t remaining{maximum_fields};
      std::size_t number(std::size_t maximum)
      {
        if (remaining == 0) throw std::runtime_error("bootstrap plan exceeds its aggregate field limit");
        --remaining;
        const auto end = bytes.find('\n');
        if (end == bytes.npos || end == 0 || end > 10) throw std::runtime_error("invalid bootstrap plan count");
        const auto token = bytes.substr(0, end);
        std::size_t value = 0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size() || value > maximum ||
            (token.size() > 1 && token.front() == '0')) throw std::runtime_error("bootstrap plan count exceeds its limit or is malformed");
        bytes.remove_prefix(end + 1);
        return value;
      }
      std::string text()
      {
        const auto size = number(maximum_text_bytes);
        if (bytes.size() <= size || bytes[size] != '\n') throw std::runtime_error("truncated bootstrap plan field");
        std::string result{bytes.substr(0, size)};
        bytes.remove_prefix(size + 1);
        return result;
      }
      std::vector<std::string> list(std::size_t maximum)
      {
        const auto count = number(maximum);
        std::vector<std::string> result;
        for (std::size_t index = 0; index < count; ++index) result.push_back(text());
        return result;
      }
    };
    struct Writer
    {
      std::string bytes{magic};
      std::size_t remaining{maximum_fields};
      void append(std::string_view value)
      {
        if (value.size() > maximum_plan_bytes - bytes.size()) throw std::runtime_error("bootstrap plan exceeds its byte limit");
        bytes.append(value);
      }
      void number(std::size_t value)
      {
        if (remaining == 0) throw std::runtime_error("bootstrap plan exceeds its aggregate field limit");
        --remaining; append(std::to_string(value)); append("\n");
      }
      void text(std::string_view value) { number(value.size()); append(value); append("\n"); }
      void list(const std::vector<std::string> &values)
      {
        number(values.size());
        for (const auto &value : values) text(value);
      }
    };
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
    if (plan.format != 1) return "unsupported bootstrap plan format";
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
    if (!charge(2 * plan.inputs.size() + 2 * plan.directories.size() + 2 * plan.environment.size() + plan.artifacts.size() + 16))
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
      Writer writer;
      writer.number(plan.format); writer.text(plan.host); writer.text(plan.configuration);
      writer.number(plan.inputs.size());
      for (const auto &input : plan.inputs) { writer.text(input.path); writer.text(input.sha256); }
      writer.number(plan.directories.size());
      for (const auto &directory : plan.directories) { writer.text(directory.path); writer.text(directory.sha256); }
      writer.number(plan.environment.size());
      for (const auto &variable : plan.environment) { writer.text(variable.path); writer.text(variable.sha256); }
      writer.number(plan.steps.size());
      for (const auto &step : plan.steps)
      {
        writer.text(step.id); writer.list(step.arguments); writer.text(step.directory); writer.list(step.outputs); writer.list(step.dependencies);
        writer.number(step.environment.size());
        for (const auto &[name, value] : step.environment) { writer.text(name); writer.text(value); }
        writer.number(step.inheritEnvironment ? 1 : 0);
        writer.number(step.msvcArgumentFile ? 1 : 0);
        writer.number(step.machineOutput ? 1 : 0); writer.number(step.archiveOutput ? 1 : 0);
        writer.number(step.linkImage ? 1 : 0); writer.number(step.sharedImage ? 1 : 0);
      }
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
      Reader reader{bytes.substr(magic.size())};
      Plan plan;
      plan.format = static_cast<unsigned>(reader.number(std::numeric_limits<unsigned>::max()));
      if (plan.format != 1) return {{}, "unsupported bootstrap plan format"};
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
      const auto steps = reader.number(maximum_steps);
      for (std::size_t index = 0; index < steps; ++index)
      {
        Step step;
        step.id = reader.text(); step.arguments = reader.list(4096); step.directory = reader.text(); step.outputs = reader.list(256); step.dependencies = reader.list(maximum_steps);
        const auto variables = reader.number(256);
        for (std::size_t variable = 0; variable < variables; ++variable)
        {
          auto name = reader.text();
          auto value = reader.text();
          step.environment.emplace_back(std::move(name), std::move(value));
        }
        step.inheritEnvironment = reader.number(1) != 0;
        step.msvcArgumentFile = reader.number(1) != 0;
        step.machineOutput = reader.number(1) != 0; step.archiveOutput = reader.number(1) != 0;
        step.linkImage = reader.number(1) != 0; step.sharedImage = reader.number(1) != 0;
        plan.steps.push_back(std::move(step));
      }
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
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return {{}, "cannot open bootstrap plan"};
    std::string bytes;
    char buffer[8192];
    while (stream)
    {
      stream.read(buffer, sizeof(buffer));
      const auto count = static_cast<std::size_t>(stream.gcount());
      if (count > maximum_plan_bytes - bytes.size()) return {{}, "bootstrap plan exceeds its byte limit"};
      bytes.append(buffer, count);
    }
    if (!stream.eof()) return {{}, "cannot read complete bootstrap plan"};
    return decode(bytes);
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
    auto &budget = shared ? *shared : local;
    std::error_code error;
    std::vector<std::string> names;
    std::size_t bytes = 0;
    std::filesystem::directory_iterator iterator(directory, error), end;
    if (error) return std::nullopt;
    for (; iterator != end; iterator.increment(error))
    {
      if (error || names.size() == maximum_entries) return std::nullopt;
      const auto name = path_to_utf8(iterator->path().filename());
      if (name == ".git" || name == ".vix") continue;
      if (budget.entries == 0) return std::nullopt;
      --budget.entries;
      const auto type = iterator->symlink_status(error).type();
      if (error) return std::nullopt;
      const auto role = type == std::filesystem::file_type::regular ? 'f' : type == std::filesystem::file_type::directory ? 'd' :
          type == std::filesystem::file_type::symlink ? 'l' : 'x';
      auto entry = std::to_string(name.size()) + ":" + name + ":" + role;
      if (type == std::filesystem::file_type::symlink)
      {
        const auto target = std::filesystem::read_symlink(iterator->path(), error);
        if (error) return std::nullopt;
        entry += ":" + path_to_utf8(target);
      }
      if (entry.size() > maximum_plan_bytes - bytes || entry.size() > budget.bytes) return std::nullopt;
      budget.bytes -= entry.size();
      bytes += entry.size(); names.push_back(std::move(entry));
    }
    if (error) return std::nullopt;
    std::sort(names.begin(), names.end());
    std::string content;
    for (const auto &name : names) { content += std::to_string(name.size()); content += ':'; content += name; }
    return sha256_hex(content);
  }
}
