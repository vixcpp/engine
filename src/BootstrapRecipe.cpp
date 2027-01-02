#include <vix/engine/BootstrapRecipe.hpp>
#include "BootstrapWire.hpp"
#include <algorithm>
#include <iterator>
#include <limits>
#include <set>

namespace vix::engine::bootstrap
{
  namespace
  {
    constexpr std::string_view magic = "VIX-BOOTSTRAP-RECIPE\n";
    bool digest(std::string_view value)
    {
      return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      });
    }
    bool name(std::string_view value)
    {
      return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
      });
    }
    struct Budget
    {
      std::size_t fields{maximum_fields}, bytes{maximum_plan_bytes};
      bool text(std::string_view value, bool input = false)
      {
        if (!fields || value.size() > maximum_text_bytes || value.size() > bytes) return false;
        --fields; bytes -= value.size();
        return std::none_of(value.begin(), value.end(), [input](unsigned char c) {
          return (c < 32 && !(input && (c == '\n' || c == '\r' || c == '\t'))) || c == 127;
        });
      }
    };
    bool relative(std::string_view value)
    {
      if (value.empty() || value.front() == '/' || value.back() == '/' ||
          value.find('\\') != value.npos || value.find(':') != value.npos) return false;
      const auto path = path_from_utf8(value);
      return path.is_relative() && static_cast<std::size_t>(std::distance(path.begin(), path.end())) <= 256;
    }
    bool literal(std::string_view value)
    {
      for (std::size_t index = 0; index < value.size(); ++index)
        if (value[index] == '@')
        { if (index + 1 == value.size() || value[index + 1] != '@') return false; ++index; }
      return true;
    }
    bool output_path(std::string_view value)
    {
      if (!relative(value)) return false;
      for (const auto &part : path_from_utf8(value)) if (part == "." || part == "..") return false;
      return true;
    }
    bool fragments(std::string_view value, const std::set<std::string> &roots)
    {
      while (!value.empty())
      {
        const auto at = value.find('@');
        if (at == value.npos) return true;
        value.remove_prefix(at);
        if (value.starts_with("@@")) value.remove_prefix(2);
        else if (value.starts_with("@source@")) value.remove_prefix(8);
        else if (value.starts_with("@build@")) value.remove_prefix(7);
        else if (value.starts_with("@root:"))
        {
          const auto end = value.find('@', 6);
          if (end == value.npos || !roots.contains(std::string{value.substr(6, end - 6)})) return false;
          value.remove_prefix(end + 1);
        }
        else return false;
      }
      return true;
    }
    bool source_locator(std::string_view value, bool directory, const std::set<std::string> &roots)
    {
      return (directory && value == "@source@") ||
          (value.starts_with("@source@/") && relative(value.substr(9)) && literal(value.substr(9)) && fragments(value, roots));
    }
    bool local_locator(std::string_view value, bool directory, const std::set<std::string> &roots)
    {
      if (!value.starts_with("@root:")) return false;
      const auto end = value.find('@', 6);
      return end != value.npos && roots.contains(std::string{value.substr(6, end - 6)}) &&
          ((directory && end + 1 == value.size()) ||
           (value.size() > end + 2 && value[end + 1] == '/' && relative(value.substr(end + 2)) && literal(value.substr(end + 2)))) &&
          fragments(value, roots);
    }
    bool step_fields(const Step &step, Budget &budget, const std::set<std::string> &roots)
    {
      if (step.id.empty() || !budget.text(step.id) || step.arguments.empty() || step.arguments.size() > 4096 ||
          step.outputs.empty() || step.outputs.size() > 256 || step.dependencies.size() > maximum_steps ||
          step.environment.size() > 256 || !budget.text(step.directory) || !source_locator(step.directory, true, roots)) return false;
      for (const auto &argument : step.arguments)
        if (!budget.text(argument) || !fragments(argument, roots)) return false;
      for (const auto &output : step.outputs)
      {
        if (!budget.text(output) || !output_path(output)) return false;
      }
      for (const auto &dependency : step.dependencies) if (dependency.empty() || !budget.text(dependency)) return false;
      std::set<std::string> variables;
      for (const auto &[key, value] : step.environment)
        if (key.empty() || key.find('=') != key.npos || !budget.text(key) || !budget.text(value) ||
            !fragments(value, roots) || !variables.insert(key).second) return false;
      return true;
    }
  }

  std::string validate_recipe_document(const Recipe &recipe)
  {
    try
    {
      if (recipe.format != 1 && recipe.format != 2 && recipe.format != 3) return "unsupported bootstrap recipe format";
      if (recipe.manifestFormat != 1 && recipe.manifestFormat != 2) return "unsupported bootstrap recipe source manifest format";
      Budget budget;
      if (recipe.host.empty() || recipe.variant.empty() || !budget.text(recipe.host) || !budget.text(recipe.variant))
        return "bootstrap recipe requires a bounded host and toolchain variant";
      if (recipe.roots.empty() || recipe.roots.size() > 32 || recipe.sourceInputs.empty() || recipe.sourceInputs.size() > maximum_entries ||
          recipe.sourceDirectories.size() > maximum_entries || recipe.localInputs.size() > maximum_entries ||
          recipe.localDirectories.size() > maximum_entries || recipe.inheritedEnvironment.size() > 64 ||
          recipe.probes.empty() || recipe.probes.size() > maximum_steps || recipe.steps.empty() || recipe.steps.size() > maximum_steps ||
          recipe.artifacts.empty() || recipe.artifacts.size() > maximum_entries) return "bootstrap recipe is empty or exceeds entry limits";
      std::set<std::string> roots, inputs, directories, variables, ids;
      for (const auto &root : recipe.roots)
        if (!name(root) || !budget.text(root) || !roots.insert(root).second) return "bootstrap recipe has an invalid or duplicate root name";
      for (const auto &input : recipe.sourceInputs)
        if (!budget.text(input.path) || !budget.text(input.sha256) || !source_locator(input.path, false, roots) ||
            !digest(input.sha256) || !inputs.insert(input.path).second) return "bootstrap recipe has an invalid or duplicate source input";
      for (const auto &directory : recipe.sourceDirectories)
        if (!budget.text(directory.path) || !budget.text(directory.sha256) || !source_locator(directory.path, true, roots) ||
            !digest(directory.sha256) || !directories.insert(directory.path).second) return "bootstrap recipe has an invalid or duplicate source namespace";
      for (const auto &input : recipe.localInputs)
        if (!budget.text(input) || !local_locator(input, false, roots) || !inputs.insert(input).second)
          return "bootstrap recipe has an invalid or duplicate local input locator";
      for (const auto &directory : recipe.localDirectories)
        if (!budget.text(directory) || !local_locator(directory, true, roots) || !directories.insert(directory).second)
          return "bootstrap recipe has an invalid or duplicate local namespace locator";
      for (const auto &variable : recipe.inheritedEnvironment)
        if (variable.empty() || variable.size() > 1024 || variable.find('=') != variable.npos || !budget.text(variable) ||
            !variables.insert(variable).second) return "bootstrap recipe has an invalid or duplicate inherited environment name";
      for (const auto &step : recipe.steps)
      {
        if (!step_fields(step, budget, roots) || !inputs.contains(step.arguments.front()) || !ids.insert(step.id).second)
          return "bootstrap recipe has invalid build-step fields or an undeclared executable";
        if (step.compileEvidence)
        {
          const auto &evidence = *step.compileEvidence;
          if (recipe.format < 2 || !step.machineOutput || step.archiveOutput || step.linkImage ||
              !inputs.contains(evidence.source) || !source_locator(evidence.source, false, roots) ||
              !budget.text(evidence.source) || !budget.text(evidence.report) || !output_path(evidence.report) ||
              evidence.report == step.outputs.front() ||
              std::find(step.outputs.begin(), step.outputs.end(), evidence.report) == step.outputs.end() ||
              (evidence.format != CompilerDependencyFormat::make && evidence.format != CompilerDependencyFormat::msvc_source_dependencies))
            return "bootstrap recipe has invalid compilation evidence";
        }
        else if (recipe.format >= 2 && step.machineOutput && !step.linkImage && !step.archiveOutput)
          return "bootstrap recipe compilation requires explicit dependency evidence";
      }
      for (const auto &probe : recipe.probes)
      {
        if (!step_fields(probe.step, budget, roots) || !inputs.contains(probe.step.arguments.front()) ||
            !ids.insert(probe.step.id).second || !probe.step.dependencies.empty() || probe.step.machineOutput ||
            probe.step.archiveOutput || probe.step.linkImage || probe.step.sharedImage || probe.step.compileEvidence || !budget.text(probe.standardInput, true) ||
            !budget.text(probe.expected) || !budget.text(probe.source) || !budget.text(probe.dependencyTarget))
          return "bootstrap recipe has invalid toolchain probe fields";
        if (probe.kind != RecipeProbeKind::native_inputs && probe.nativeInputs)
          return "bootstrap recipe has native-input fields on another probe kind";
        if (probe.kind == RecipeProbeKind::content_identity || probe.kind == RecipeProbeKind::compiler_macros)
        {
          if (probe.kind == RecipeProbeKind::compiler_macros && recipe.format < 3)
            return "compiler macro compatibility requires bootstrap recipe format 3";
          if (!digest(probe.expected) || !probe.source.empty() || !probe.dependencyTarget.empty()) return "invalid bootstrap recipe content probe";
        }
        else if (probe.kind == RecipeProbeKind::executable_location)
        {
          if (!inputs.contains(probe.expected) || !local_locator(probe.expected, false, roots) ||
              !probe.source.empty() || !probe.dependencyTarget.empty()) return "invalid bootstrap recipe executable probe";
        }
        else if (probe.kind == RecipeProbeKind::make_dependencies || probe.kind == RecipeProbeKind::msvc_dependencies)
        {
          if (!inputs.contains(probe.source) || !source_locator(probe.source, false, roots) ||
              !output_path(probe.dependencyTarget) ||
              std::find(probe.step.outputs.begin(), probe.step.outputs.end(), probe.expected) == probe.step.outputs.end())
            return "invalid bootstrap recipe dependency probe";
          if (probe.kind == RecipeProbeKind::msvc_dependencies && (recipe.format < 2 || !probe.step.msvcArgumentFile ||
              probe.step.outputs.front() != probe.dependencyTarget || probe.expected == probe.dependencyTarget))
            return "MSVC bootstrap dependency probes require explicit object and report outputs";
        }
        else if (probe.kind == RecipeProbeKind::native_inputs)
        {
          if (!probe.nativeInputs || !probe.expected.empty() || !probe.source.empty() || !probe.dependencyTarget.empty() ||
              !probe.standardInput.empty() || probe.step.outputs.size() != 1)
            return "invalid bootstrap native-input probe fields";
          const auto &native = *probe.nativeInputs;
          if ((native.language != RecipeSourceLanguage::c && native.language != RecipeSourceLanguage::cxx) ||
              !inputs.contains(native.compiler) || !budget.text(native.compiler) ||
              (native.compilerFamily != "gcc" && native.compilerFamily != "clang" && native.compilerFamily != "msvc") ||
              !budget.text(native.compilerFamily) || native.compilerTarget.empty() || !budget.text(native.compilerTarget) ||
              !digest(native.dataLayout) || !budget.text(native.dataLayout) || !budget.text(native.standardLibrary) ||
              !budget.text(native.standardLibraryAbi) || !budget.text(native.sysroot) || !budget.text(native.linkerSelection) ||
              !fragments(native.linkerSelection, roots) ||
              (!native.sysroot.empty() && !source_locator(native.sysroot, true, roots) && !local_locator(native.sysroot, true, roots)) ||
              native.toolOptions.size() > 4096 || native.operands.size() > maximum_entries ||
              (!native.linking && !native.operands.empty())) return "invalid bootstrap native-input context";
          for (const auto &argument : native.toolOptions)
            if (!budget.text(argument) || !fragments(argument, roots)) return "invalid bootstrap native-input tool option";
          for (const auto &operand : native.operands)
            if (!budget.text(operand) || !fragments(operand, roots) ||
                !(inputs.contains(operand) || (operand.starts_with("@build@/") && output_path(std::string_view{operand}.substr(8)))))
              return "invalid bootstrap native-input operand";
          if (probe.step.inheritEnvironment && std::any_of(probe.step.environment.begin(), probe.step.environment.end(), [](const auto &entry) {
                return entry.first != "LC_ALL" || entry.second != "C";
              })) return "native-input probes require a closed environment or inherited Engine metadata locale";
        }
        else return "unsupported bootstrap recipe probe kind";
      }
      for (const auto &artifact : recipe.artifacts)
        if (!budget.text(artifact) || !output_path(artifact)) return "invalid bootstrap recipe artifact field";
      return {};
    }
    catch (const std::exception &) { return "bootstrap recipe fields cannot be represented on this host"; }
  }

  std::optional<std::string> encode_recipe(const Recipe &recipe, std::string &issue)
  {
    issue = validate_recipe_document(recipe);
    if (!issue.empty()) return std::nullopt;
    try
    {
      wire::Writer writer{magic, "bootstrap recipe"};
      writer.number(recipe.format); writer.number(static_cast<std::size_t>(recipe.manifestFormat));
      writer.text(recipe.host); writer.text(recipe.variant); writer.list(recipe.roots);
      for (const auto *records : {&recipe.sourceInputs, &recipe.sourceDirectories})
      {
        writer.number(records->size());
        for (const auto &input : *records) { writer.text(input.path); writer.text(input.sha256); }
      }
      writer.list(recipe.localInputs); writer.list(recipe.localDirectories); writer.list(recipe.inheritedEnvironment);
      writer.number(recipe.probes.size());
      for (const auto &probe : recipe.probes)
      {
        writer.number(static_cast<std::size_t>(probe.kind)); wire::write_step(writer, probe.step, recipe.format >= 2);
        writer.text(probe.standardInput); writer.text(probe.expected); writer.text(probe.source); writer.text(probe.dependencyTarget);
        if (probe.kind == RecipeProbeKind::native_inputs)
        {
          const auto &native = *probe.nativeInputs;
          writer.number(static_cast<std::size_t>(native.language)); writer.text(native.compiler);
          writer.text(native.compilerFamily); writer.text(native.compilerTarget); writer.text(native.dataLayout);
          writer.text(native.standardLibrary); writer.text(native.standardLibraryAbi); writer.text(native.sysroot);
          writer.number(native.linking ? 1 : 0); writer.number(native.interprocedural ? 1 : 0); writer.text(native.linkerSelection);
          writer.list(native.toolOptions); writer.list(native.operands);
        }
      }
      writer.number(recipe.steps.size());
      for (const auto &step : recipe.steps) wire::write_step(writer, step, recipe.format >= 2);
      writer.list(recipe.artifacts);
      return std::move(writer.bytes);
    }
    catch (const std::exception &error) { issue = error.what(); return std::nullopt; }
  }

  RecipeReadResult decode_recipe(std::string_view bytes)
  {
    if (bytes.size() > maximum_plan_bytes || !bytes.starts_with(magic)) return {{}, "invalid bootstrap recipe header or byte limit"};
    try
    {
      wire::Reader reader{bytes.substr(magic.size()), "bootstrap recipe"};
      Recipe recipe;
      recipe.format = static_cast<unsigned>(reader.number(std::numeric_limits<unsigned>::max()));
      if (recipe.format != 1 && recipe.format != 2 && recipe.format != 3) return {{}, "unsupported bootstrap recipe format"};
      recipe.manifestFormat = static_cast<std::int64_t>(reader.number(std::numeric_limits<unsigned>::max()));
      if (recipe.manifestFormat != 1 && recipe.manifestFormat != 2) return {{}, "unsupported bootstrap recipe source manifest format"};
      recipe.host = reader.text(); recipe.variant = reader.text(); recipe.roots = reader.list(32);
      for (auto *records : {&recipe.sourceInputs, &recipe.sourceDirectories})
      {
        const auto count = reader.number(maximum_entries);
        for (std::size_t index = 0; index < count; ++index) records->push_back({reader.text(), reader.text()});
      }
      recipe.localInputs = reader.list(maximum_entries); recipe.localDirectories = reader.list(maximum_entries);
      recipe.inheritedEnvironment = reader.list(64);
      const auto probes = reader.number(maximum_steps);
      for (std::size_t index = 0; index < probes; ++index)
      {
        RecipeProbe probe;
        const auto kind = reader.number(std::numeric_limits<unsigned>::max());
        if (kind > 5) return {{}, "unsupported bootstrap recipe probe kind"};
        probe.kind = static_cast<RecipeProbeKind>(kind); probe.step = wire::read_step(reader, recipe.format >= 2);
        probe.standardInput = reader.text(); probe.expected = reader.text(); probe.source = reader.text(); probe.dependencyTarget = reader.text();
        if (probe.kind == RecipeProbeKind::native_inputs)
        {
          RecipeNativeInputs native;
          native.language = static_cast<RecipeSourceLanguage>(reader.number(1)); native.compiler = reader.text();
          native.compilerFamily = reader.text(); native.compilerTarget = reader.text(); native.dataLayout = reader.text();
          native.standardLibrary = reader.text(); native.standardLibraryAbi = reader.text(); native.sysroot = reader.text();
          native.linking = reader.number(1) != 0; native.interprocedural = reader.number(1) != 0; native.linkerSelection = reader.text();
          native.toolOptions = reader.list(4096); native.operands = reader.list(maximum_entries);
          probe.nativeInputs = std::move(native);
        }
        recipe.probes.push_back(std::move(probe));
      }
      const auto steps = reader.number(maximum_steps);
      for (std::size_t index = 0; index < steps; ++index) recipe.steps.push_back(wire::read_step(reader, recipe.format >= 2));
      recipe.artifacts = reader.list(maximum_entries);
      if (!reader.bytes.empty()) return {{}, "trailing bootstrap recipe data"};
      const auto issue = validate_recipe_document(recipe);
      if (!issue.empty()) return {{}, issue};
      return {std::move(recipe), {}};
    }
    catch (const std::exception &error) { return {{}, error.what()}; }
  }
  RecipeReadResult read_recipe(const std::filesystem::path &file)
  {
    std::string issue;
    const auto bytes = wire::read_document(file, "bootstrap recipe", issue);
    if (!bytes) return {{}, issue};
    return decode_recipe(*bytes);
  }

}
