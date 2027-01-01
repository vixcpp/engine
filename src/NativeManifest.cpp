#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/detail/ManifestReader.hpp>
#include "CompilerTargetName.hpp"
#include "NativeCompileRequirements.hpp"
#include <algorithm>
#include <limits>
namespace vix::engine::native
{
  namespace
  {
    using namespace detail;
    using namespace std::string_view_literals;
    std::int64_t bounded_integer(const Node &node, std::int64_t minimum,
        std::int64_t maximum, const std::string &path)
    {
      if (!node.is_integer()) fail(ParseErrorCode::wrong_type, path, "expected an integer", &node);
      const auto value = node.value<std::int64_t>();
      if (!value || *value < minimum || *value > maximum)
        fail(ParseErrorCode::invalid_value, path, "expected an integer between " +
            std::to_string(minimum) + " and " + std::to_string(maximum), &node);
      return *value;
    }
    std::vector<std::string> feature_names(const Table &table, std::string_view key, const std::string &path, bool needed = false)
    {
      const auto *node = table.get(key);
      if (!node)
      {
        if (needed) (void)required(table, key, path);
        return {};
      }
      const auto field = path.empty() ? std::string{key} : path + "." + std::string{key};
      if (as_array(*node, field).size() > 256)
        fail(ParseErrorCode::invalid_value, field, "a feature list supports at most 256 entries", node);
      return string_array(*node, field);
    }
    std::vector<std::string> visibility_array(const Table &table, std::string_view key, const std::string &path)
    {
      const auto *node = table.get(key);
      if (!node)
        return {};
      return string_array(*node, path + "." + std::string(key));
    }

    std::vector<IncludeRequirement> include_requirements(const Table &root, const std::string &path, bool system = false)
    {
      const auto field = path + (system ? ".system-includes" : ".includes");
      const auto *node = root.get(system ? "system-includes" : "includes");
      if (!node)
        return {};
      const auto &table = as_table(*node, field);
      strict_keys(table, {"private", "public", "interface"}, field);
      std::vector<IncludeRequirement> result;
      for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
                                            std::pair{"public"sv, UsageVisibility::public_},
                                            std::pair{"interface"sv, UsageVisibility::interface_}})
      {
        auto values = visibility_array(table, key, field);
        if (!values.empty() || table.contains(key))
          result.push_back({visibility, std::move(values), system});
      }
      return result;
    }

    std::vector<InternalTargetUse> internal_uses(const Table &root, const std::string &path, std::int64_t format)
    {
      const auto *node = root.get("uses");
      if (!node)
        return {};
      if (node->is_array())
      {
        const auto field = path + ".uses";
        if (format != 2)
          fail(ParseErrorCode::invalid_value, field, "ordered target uses require format 2", node);
        const auto &uses = as_array(*node, field);
        if (uses.size() > 65536)
          fail(ParseErrorCode::invalid_value, field, "ordered target uses exceed their entry budget", node);
        std::vector<InternalTargetUse> result;
        result.reserve(uses.size());
        for (std::size_t index = 0; index < uses.size(); ++index)
        {
          const auto subject = field + '[' + std::to_string(index) + ']';
          const auto &item = as_table(uses[index], subject);
          strict_keys(item, {"target", "visibility"}, subject);
          const auto &visibility = required(item, "visibility", subject);
          result.push_back({visibility_value(string_value(visibility, subject + ".visibility"),
              subject + ".visibility", &visibility), required_string(item, "target", subject)});
        }
        return result;
      }
      const auto &table = as_table(*node, path + ".uses");
      strict_keys(table, {"private", "public", "interface"}, path + ".uses");
      std::vector<InternalTargetUse> result;
      for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
                                            std::pair{"public"sv, UsageVisibility::public_},
                                            std::pair{"interface"sv, UsageVisibility::interface_}})
        for (auto &target : visibility_array(table, key, path + ".uses"))
          result.push_back({visibility, std::move(target)});
      return result;
    }

    std::vector<CompileDefinitions> definitions(const Table &root, const std::string &path)
    {
      const auto *node = root.get("definitions");
      if (!node)
        return {};
      const auto &table = as_table(*node, path + ".definitions");
      strict_keys(table, {"private", "public", "interface"}, path + ".definitions");
      std::vector<CompileDefinitions> result;
      for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
                                            std::pair{"public"sv, UsageVisibility::public_},
                                            std::pair{"interface"sv, UsageVisibility::interface_}})
      {
        auto values = visibility_array(table, key, path + ".definitions");
        if (!values.empty() || table.contains(key))
          result.push_back({visibility, std::move(values)});
      }
      return result;
    }

    std::vector<NativeCompileRequirement> compile_requirements(const Table &root, const std::string &path)
    {
      const auto *node = root.get("compile");
      if (!node) return {};
      const auto &groups = as_table(*node, path + ".compile");
      strict_keys(groups, {"private", "public", "interface"}, path + ".compile");
      std::vector<NativeCompileRequirement> result;
      for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
          std::pair{"public"sv, UsageVisibility::public_}, std::pair{"interface"sv, UsageVisibility::interface_}})
        if (const auto *group = groups.get(key))
        {
          const auto field = path + ".compile." + std::string{key};
          const auto &values = as_table(*group, field);
          strict_keys(values, {"exceptions", "rtti", "pic", "warnings", "warnings-as-errors", "warning-options", "assertions", "msvc-runtime"}, field);
          NativeCompileOptions options;
          const auto boolean = [&](std::string_view name) -> std::optional<bool> {
            const auto *value = values.get(name);
            if (!value) return std::nullopt;
            if (!value->is_boolean()) fail(ParseErrorCode::wrong_type, field + "." + std::string{name}, "expected a boolean", value);
            return value->value<bool>();
          };
          options.exceptions = boolean("exceptions"); options.rtti = boolean("rtti"); options.pic = boolean("pic");
          options.warningsAsErrors = boolean("warnings-as-errors"); options.assertions = boolean("assertions");
          if (const auto *extra = values.get("warning-options"))
          {
            const auto extraField = field + ".warning-options";
            const auto &dialects = as_table(*extra, extraField);
            strict_keys(dialects, {"gnu", "msvc"}, extraField);
            if (dialects.empty()) fail(ParseErrorCode::invalid_value, extraField, "expected an explicit compiler dialect", extra);
            for (const auto &[name, destination] : {std::pair{"gnu", &options.gnuWarningOptions}, std::pair{"msvc", &options.msvcWarningOptions}})
              if (const auto *optionNode = dialects.get(name))
              {
                *destination = string_array(*optionNode, extraField + "." + name);
                if (!detail::valid_native_warning_options(*destination, std::string_view{name} == "msvc"))
                  fail(ParseErrorCode::invalid_value, extraField + "." + name,
                      "expected at most 64 distinct enabling warning options; inputs, suppression and driver controls are not permitted", optionNode);
              }
          }
          if (const auto warnings = optional_string(values, "warnings", field))
          {
            if (*warnings == "default") options.warnings = NativeWarningMode::default_;
            else if (*warnings == "strict") options.warnings = NativeWarningMode::strict;
            else if (*warnings == "omit") options.warnings = NativeWarningMode::omit;
            else fail(ParseErrorCode::invalid_value, field + ".warnings", "expected default, strict or omit", values.get("warnings"));
          }
          if (const auto runtime = optional_string(values, "msvc-runtime", field))
          {
            for (const auto value : {NativeMsvcRuntime::dynamic, NativeMsvcRuntime::dynamic_debug,
                NativeMsvcRuntime::static_, NativeMsvcRuntime::static_debug})
              if (*runtime == to_string(value)) options.msvcRuntime = value;
            if (!options.msvcRuntime)
              fail(ParseErrorCode::invalid_value, field + ".msvc-runtime",
                  "expected dynamic, dynamic-debug, static or static-debug", values.get("msvc-runtime"));
          }
          result.push_back({visibility, options});
        }
      return result;
    }

    std::vector<SystemRequirement> system_requirements(const Table &table, const std::string &path)
    {
      std::vector<SystemRequirement> result;
      if (const auto *systemNode = table.get("system"))
      {
        const auto &system = as_table(*systemNode, path + ".system");
        strict_keys(system, {"private", "public", "interface"}, path + ".system");
        for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
            std::pair{"public"sv, UsageVisibility::public_}, std::pair{"interface"sv, UsageVisibility::interface_}})
          if (const auto *values = system.get(key))
          {
            const auto &requirements = as_array(*values, path + ".system." + std::string{key});
            for (std::size_t index = 0; index < requirements.size(); ++index)
            {
              const auto field = path + ".system." + std::string{key} + "[" + std::to_string(index) + "]";
              const auto &value = requirements[index];
              const auto name = string_value(value, field);
              const auto requirement = parse_native_system_requirement(name, visibility);
              if (!requirement && name.starts_with("framework:"))
                fail(ParseErrorCode::invalid_value, field, "framework requires a portable bundle name of at most 128 characters, without paths or options", &value);
              if (!requirement)
                fail(ParseErrorCode::invalid_value, field, "unsupported system requirement; expected threads, math, dynamic-loader, ws2_32, crypt32, advapi32, user32, gdi32 or framework:<bundle-name>", &value);
              result.push_back(*requirement);
            }
          }
      }
      return result;
    }

    void parse_platform_condition(const Node &condition, const std::string &field,
        std::vector<NativeOperatingSystem> &systems, std::vector<NativeArchitecture> &architectures,
        std::vector<std::string> *compilerTargets = nullptr, std::optional<unsigned> *minimumAndroidApi = nullptr)
    {
      NativeTarget::SourceGroup result;
      const auto &when = as_table(condition, field + ".when");
      if (minimumAndroidApi) strict_keys(when, {"os", "architecture", "triple", "android-api-min"}, field + ".when");
      else if (compilerTargets) strict_keys(when, {"os", "architecture", "triple"}, field + ".when");
      else strict_keys(when, {"os", "architecture"}, field + ".when");
      for (const auto key : {"os", "architecture"})
        if (const auto *node = when.get(key))
        {
          const auto name = field + ".when." + key;
          const auto &values = as_array(*node, name);
          if (values.empty()) fail(ParseErrorCode::invalid_value, name, "platform selection must not be empty", node);
          if (values.size() > (std::string_view{key} == "os" ? 5U : 7U))
            fail(ParseErrorCode::invalid_value, name, "platform selection exceeds the supported value count", node);
          std::size_t index = 0;
          for (const auto &entry : values)
          {
            const auto element = name + "[" + std::to_string(index++) + "]";
            const auto value = string_value(entry, element);
            if (std::string_view{key} == "os")
            {
              const auto parsed = parse_native_operating_system(value);
              if (!parsed) fail(ParseErrorCode::invalid_value, element, "expected linux, windows, macos, android or wasi", &entry);
              result.operatingSystems.push_back(*parsed);
            }
            else
            {
              const auto parsed = parse_native_architecture(value);
              if (!parsed) fail(ParseErrorCode::invalid_value, element, "expected x86_64, aarch64, i686, arm, riscv64, wasm32 or wasm64", &entry);
              result.architectures.push_back(*parsed);
            }
          }
        }
      if (compilerTargets)
        if (const auto *node = when.get("triple"))
        {
          const auto name = field + ".when.triple";
          const auto &values = as_array(*node, name);
          if (values.empty() || values.size() > 16)
            fail(ParseErrorCode::invalid_value, name, "a triple condition requires 1 to 16 distinct target spellings", node);
          for (const auto &entry : values)
          {
            auto value = string_value(entry, name);
            if (!detail::valid_compiler_target_name(value))
              fail(ParseErrorCode::invalid_value, name, "expected a bounded literal compiler target triple", &entry);
            if (std::any_of(compilerTargets->begin(), compilerTargets->end(), [&](const auto &previous) {
                  return detail::compiler_target_name_parts(previous) == detail::compiler_target_name_parts(value);
                }))
              fail(ParseErrorCode::invalid_value, name, "duplicate or equivalent compiler target triple", &entry);
            compilerTargets->push_back(std::move(value));
          }
        }
      if (minimumAndroidApi)
        if (const auto *node = when.get("android-api-min"))
        {
          const auto name = field + ".when.android-api-min";
          *minimumAndroidApi = static_cast<unsigned>(bounded_integer(*node, 1, std::numeric_limits<unsigned>::max(), name));
          if (result.operatingSystems != std::vector<NativeOperatingSystem>{NativeOperatingSystem::android})
            fail(ParseErrorCode::invalid_value, name, "android-api-min requires os = ['android']", node);
        }
      if (result.operatingSystems.empty() && result.architectures.empty() && (!compilerTargets || compilerTargets->empty()))
        fail(ParseErrorCode::invalid_value, field + ".when", compilerTargets ?
            "a condition requires an OS, architecture or compiler triple selection" :
            "a condition requires an OS or architecture selection", &condition);
      systems = std::move(result.operatingSystems);
      architectures = std::move(result.architectures);
    }
    std::vector<std::string> generator_strings(const Table &table, std::string_view key,
        const std::string &field, bool needed = false)
    {
      const auto *node = table.get(key);
      if (!node) { if (needed) (void)required(table, key, field); return {}; }
      const auto path = field + "." + std::string{key};
      if (as_array(*node, path).size() > 256)
        fail(ParseErrorCode::invalid_value, path, "a generator list supports at most 256 entries", node);
      return string_array(*node, path);
    }
    NativeGenerator generator_value(const Table &table, const std::string &field)
    {
      strict_keys(table, {"name", "tool", "arguments", "inputs", "outputs", "depends-on", "environment",
          "inherit-environment", "working-directory", "timeout-ms", "requires-features", "when", "stdout-output"}, field);
      NativeGenerator result;
      result.name = required_string(table, "name", field);
      const auto &tool = as_table(required(table, "tool", field), field + ".tool");
      strict_keys(tool, {"executable", "host-target", "member"}, field + ".tool");
      if (const auto value = optional_string(tool, "executable", field + ".tool")) result.executable = *value;
      if (const auto value = optional_string(tool, "host-target", field + ".tool")) result.hostTarget = *value;
      if (const auto value = optional_string(tool, "member", field + ".tool")) result.hostMember = *value;
      if (result.executable.empty() == result.hostTarget.empty() || (!result.hostMember.empty() && result.hostTarget.empty()))
        fail(ParseErrorCode::invalid_discriminated_shape, field + ".tool",
            "expected exactly one nonempty executable or host-target; member qualifies a host-target", &required(table, "tool", field));
      result.arguments = generator_strings(table, "arguments", field);
      result.outputs = generator_strings(table, "outputs", field, true);
      if (const auto value = optional_string(table, "stdout-output", field))
      {
        if (value->empty()) fail(ParseErrorCode::invalid_value, field + ".stdout-output", "expected a declared output name", table.get("stdout-output"));
        result.stdoutOutput = *value;
      }
      result.dependencies = generator_strings(table, "depends-on", field);
      result.inheritedEnvironment = generator_strings(table, "inherit-environment", field);
      result.requiresFeatures = feature_names(table, "requires-features", field);
      if (const auto value = optional_string(table, "working-directory", field)) result.workingDirectory = *value;
      if (const auto *inputs = table.get("inputs"))
      {
        const auto &values = as_array(*inputs, field + ".inputs");
        if (values.size() > 256) fail(ParseErrorCode::invalid_value, field + ".inputs", "a generator supports at most 256 inputs", inputs);
        std::size_t index = 0;
        for (const auto &value : values)
        {
          const auto path = field + ".inputs[" + std::to_string(index++) + "]";
          if (value.is_string()) result.inputs.push_back({string_value(value, path), {}, {}});
          else
          {
            const auto &input = as_table(value, path); strict_keys(input, {"generator", "output"}, path);
            result.inputs.push_back({{}, required_string(input, "generator", path), required_string(input, "output", path)});
          }
        }
      }
      if (const auto *environment = table.get("environment"))
      {
        const auto &values = as_table(*environment, field + ".environment");
        if (values.size() > 256) fail(ParseErrorCode::invalid_value, field + ".environment", "a generator supports at most 256 environment entries", environment);
        for (const auto &[key, value] : values)
          result.environment.emplace_back(std::string{key.str()}, string_value(value, field + ".environment." + std::string{key.str()}));
      }
      if (const auto *timeout = table.get("timeout-ms"))
      {
        const auto value = std::chrono::duration<std::int64_t, std::milli>{
            bounded_integer(*timeout, 0, std::numeric_limits<std::int64_t>::max(), field + ".timeout-ms")};
        if (value > std::chrono::milliseconds::max()) fail(ParseErrorCode::invalid_value, field + ".timeout-ms", "time limit cannot be represented", timeout);
        result.timeout = std::chrono::duration_cast<std::chrono::milliseconds>(value);
      }
      if (const auto *when = table.get("when")) parse_platform_condition(*when, field, result.operatingSystems, result.architectures);
      return result;
    }

    NativeTarget target_value(const Table &table, const std::string &path, std::int64_t format)
    {
      if (format == 1)
        strict_keys(table, {"name", "kind", "sources", "cxx-standard", "includes", "uses", "definitions", "package-uses", "sdk"}, path);
      else
        strict_keys(table, {"name", "kind", "sources", "source-groups", "cxx-standard", "c-standard", "language", "includes", "system-includes", "uses", "definitions", "package-uses", "local-uses", "sdk", "artifact", "platform-artifacts", "system", "compile", "default-build", "interprocedural-optimization", "configured-headers", "configured-sources", "requires-features", "feature-uses", "host-tool", "generated-sources", "generated-includes", "generators", "artifact-role", "platform-requirements", "output-name", "library-prefix", "shared-version", "runtime", "path-definitions", "artifact-uses", "public-headers"}, path);
      NativeTarget target;
      target.name = required_string(table, "name", path);
      if (const auto *headers = table.get("public-headers"))
        if (as_array(*headers, path + ".public-headers").size() > 64)
          fail(ParseErrorCode::invalid_value, path + ".public-headers", "a target supports at most 64 public header roots", headers);
      target.publicHeaders = table_array<NativePublicHeaders>(table, "public-headers", path, false,
          [](const Table &item, const std::string &field) {
            strict_keys(item, {"root", "files"}, field);
            const auto &files = required(item, "files", field);
            if (as_array(files, field + ".files").size() > 65536)
              fail(ParseErrorCode::invalid_value, field + ".files", "a public header inventory supports at most 65536 entries", &files);
            return NativePublicHeaders{required_string(item, "root", field), string_array(files, field + ".files")};
          });
      if (const auto *runtime = table.get("runtime"))
      {
        const auto field = path + ".runtime";
        const auto &value = as_table(*runtime, field);
        strict_keys(value, {"name", "system", "file"}, field);
        target.runtime = NativeImportedRuntime{required_string(value, "name", field), generator_strings(value, "system", field), optional_string(value, "file", field)};
      }
      target.outputName = optional_string(table, "output-name", path);
      target.libraryPrefix = optional_string(table, "library-prefix", path);
      if (const auto *version = table.get("shared-version"))
      {
        const auto field = path + ".shared-version";
        const auto &value = as_table(*version, field);
        strict_keys(value, {"version", "abi"}, field);
        target.sharedVersion = NativeSharedVersion{required_string(value, "version", field), required_string(value, "abi", field)};
      }
      if (const auto *items = table.get("path-definitions"))
        if (as_array(*items, path + ".path-definitions").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".path-definitions", "a target supports at most 256 path definitions", items);
      target.pathDefinitions = table_array<NativePathDefinition>(table, "path-definitions", path, false,
          [](const Table &item, const std::string &field) {
            strict_keys(item, {"name", "target", "source", "tool", "visibility"}, field);
            const auto artifactTarget = optional_string(item, "target", field), source = optional_string(item, "source", field), tool = optional_string(item, "tool", field);
            if (static_cast<unsigned>(artifactTarget.has_value()) + static_cast<unsigned>(source.has_value()) + static_cast<unsigned>(tool.has_value()) != 1 ||
                (artifactTarget && artifactTarget->empty()) || (source && source->empty()) || (tool && tool->empty()))
              fail(ParseErrorCode::invalid_discriminated_shape, field, "a path definition requires exactly one nonempty target, source or tool", &item);
            return NativePathDefinition{visibility_value(required_string(item, "visibility", field), field + ".visibility", item.get("visibility")),
                required_string(item, "name", field), artifactTarget.value_or(""), source.value_or(""), tool.value_or("")};
          });
      target.requiresFeatures = feature_names(table, "requires-features", path);
      if (const auto *uses = table.get("artifact-uses"))
        if (as_array(*uses, path + ".artifact-uses").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".artifact-uses", "a target supports at most 256 artifact uses", uses);
      target.artifactUses = table_array<NativeArtifactUse>(table, "artifact-uses", path, false,
          [&](const Table &use, const std::string &field) {
            strict_keys(use, {"target", "when"}, field);
            NativeArtifactUse result; result.target = required_string(use, "target", field);
            if (const auto *when = use.get("when"))
              parse_platform_condition(*when, field, result.operatingSystems, result.architectures);
            return result;
          });
      if (const auto *host = table.get("host-tool"))
      {
        if (!host->is_boolean()) fail(ParseErrorCode::wrong_type, path + ".host-tool", "expected a boolean", host);
        target.hostTool = *host->value<bool>();
      }
      target.generatorUses = generator_strings(table, "generators", path);
      if (const auto role = optional_string(table, "artifact-role", path))
      {
        if (*role == "host") target.artifactRole = NativeBuildRole::host;
        else if (*role != "target") fail(ParseErrorCode::invalid_value, path + ".artifact-role", "expected host or target", table.get("artifact-role"));
      }
      for (const auto key : {"generated-sources", "generated-includes"})
        if (const auto *node = table.get(key))
          if (as_array(*node, path + "." + key).size() > 256)
            fail(ParseErrorCode::invalid_value, path + "." + key, "a target supports at most 256 generated references", node);
      target.generatedSources = table_array<NativeGeneratedSource>(table, "generated-sources", path, false,
          [](const Table &item, const std::string &field) {
            strict_keys(item, {"generator", "output"}, field);
            return NativeGeneratedSource{required_string(item, "generator", field), required_string(item, "output", field)};
          });
      target.generatedIncludes = table_array<NativeGeneratedInclude>(table, "generated-includes", path, false,
          [](const Table &item, const std::string &field) {
            strict_keys(item, {"generator", "path", "visibility"}, field);
            return NativeGeneratedInclude{visibility_value(required_string(item, "visibility", field), field + ".visibility", item.get("visibility")),
                required_string(item, "generator", field), optional_string(item, "path", field).value_or(".")};
          });
      if (const auto *uses = table.get("feature-uses"))
        if (as_array(*uses, path + ".feature-uses").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".feature-uses", "a target supports at most 256 conditional uses", uses);
      target.featureUses = table_array<NativeFeatureTargetUse>(table, "feature-uses", path, false,
          [&](const Table &use, const std::string &field) {
            strict_keys(use, {"target", "visibility", "requires-features", "excludes-features"}, field);
            return NativeFeatureTargetUse{visibility_value(required_string(use, "visibility", field), field + ".visibility", use.get("visibility")),
                required_string(use, "target", field), feature_names(use, "requires-features", field),
                feature_names(use, "excludes-features", field)};
          });
      if (const auto *selected = table.get("default-build"))
      {
        if (!selected->is_boolean()) fail(ParseErrorCode::wrong_type, path + ".default-build", "expected a boolean", selected);
        target.defaultBuild = *selected->value<bool>();
      }
      if (const auto *ipo = table.get("interprocedural-optimization"))
      {
        const auto field = path + ".interprocedural-optimization";
        if (ipo->is_boolean()) target.interproceduralOptimization = *ipo->value<bool>();
        else if (ipo->is_table())
        {
          const auto &profiles = as_table(*ipo, field);
          strict_keys(profiles, {"debug", "release"}, field);
          if (profiles.empty()) fail(ParseErrorCode::invalid_value, field, "expected at least one debug/release selection", ipo);
          for (const auto &[name, destination] : {std::pair{"debug", &target.interproceduralOptimizationProfiles.debug},
              std::pair{"release", &target.interproceduralOptimizationProfiles.release}})
            if (const auto *value = profiles.get(name))
            {
              if (!value->is_boolean()) fail(ParseErrorCode::wrong_type, field + "." + name, "expected a boolean", value);
              *destination = *value->value<bool>();
            }
        }
        else fail(ParseErrorCode::wrong_type, field, "expected a boolean or debug/release boolean table", ipo);
      }
      target.configuredHeaders = table_array<NativeConfiguredHeader>(table, "configured-headers", path, false,
          [&](const Table &item, const std::string &field) {
            strict_keys(item, {"input", "output", "visibility", "values"}, field);
            NativeConfiguredHeader header;
            header.input = required_string(item, "input", field);
            header.output = required_string(item, "output", field);
            const auto visibility = required_string(item, "visibility", field);
            if (visibility == "private") header.visibility = UsageVisibility::private_;
            else if (visibility == "public") header.visibility = UsageVisibility::public_;
            else if (visibility == "interface") header.visibility = UsageVisibility::interface_;
            else fail(ParseErrorCode::invalid_value, field + ".visibility", "expected private, public or interface", item.get("visibility"));
            if (const auto *values = item.get("values"))
              for (const auto &[key, value] : as_table(*values, field + ".values"))
                header.values.emplace_back(std::string{key.str()}, string_value(value, field + ".values." + std::string{key.str()}));
            return header;
          });
      if (const auto *sources = table.get("configured-sources"))
        if (as_array(*sources, path + ".configured-sources").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".configured-sources", "a target supports at most 256 configured sources", sources);
      target.configuredSources = table_array<NativeConfiguredSource>(table, "configured-sources", path, false,
          [&](const Table &item, const std::string &field) {
            strict_keys(item, {"input", "output", "values"}, field);
            NativeConfiguredSource source{required_string(item, "input", field), required_string(item, "output", field)};
            if (const auto *values = item.get("values"))
              for (const auto &[key, value] : as_table(*values, field + ".values"))
                source.values.emplace_back(std::string{key.str()}, string_value(value, field + ".values." + std::string{key.str()}));
            return source;
          });
      if (const auto *groups = table.get("platform-requirements"))
        if (as_array(*groups, path + ".platform-requirements").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".platform-requirements", "a target supports at most 256 platform requirement groups", groups);
      target.platformRequirements = table_array<NativePlatformRequirements>(table, "platform-requirements", path, false,
          [&](const Table &group, const std::string &field) {
            strict_keys(group, {"when", "includes", "system-includes", "definitions", "system", "compile"}, field);
            NativePlatformRequirements requirements;
            parse_platform_condition(required(group, "when", field), field, requirements.operatingSystems, requirements.architectures, &requirements.compilerTargets, &requirements.minimumAndroidApi);
            requirements.includes = include_requirements(group, field);
            for (auto &include : include_requirements(group, field, true)) requirements.includes.push_back(std::move(include));
            requirements.definitions = definitions(group, field);
            requirements.systemRequirements = system_requirements(group, field);
            requirements.compileRequirements = compile_requirements(group, field);
            if (requirements.includes.empty() && requirements.definitions.empty() && requirements.systemRequirements.empty() && requirements.compileRequirements.empty())
              fail(ParseErrorCode::invalid_value, field, "a platform requirement group must declare usage requirements", &group);
            return requirements;
          });
      target.artifact = optional_string(table, "artifact", path);
      if (const auto *variants = table.get("platform-artifacts"))
        if (as_array(*variants, path + ".platform-artifacts").empty() || as_array(*variants, path + ".platform-artifacts").size() > 64)
          fail(ParseErrorCode::invalid_value, path + ".platform-artifacts", "a target requires 1 to 64 imported platform artifacts", variants);
      target.platformArtifacts = table_array<NativePlatformArtifact>(table, "platform-artifacts", path, false,
          [&](const Table &variant, const std::string &field) {
            strict_keys(variant, {"file", "when"}, field);
            NativePlatformArtifact result;
            result.file = required_string(variant, "file", field);
            parse_platform_condition(required(variant, "when", field), field, result.operatingSystems,
                result.architectures, &result.compilerTargets, &result.minimumAndroidApi);
            return result;
          });
      if (const auto standard = optional_string(table, "c-standard", path))
        target.cStandard = c_standard_value(*standard, path + ".c-standard", table.get("c-standard"));
      if (const auto language = optional_string(table, "language", path))
      {
        if (*language == "c") target.language = NativeLanguage::c;
        else if (*language == "c++") target.language = NativeLanguage::cxx;
        else fail(ParseErrorCode::invalid_value, path + ".language", "expected c or c++", table.get("language"));
      }
      const auto &kindNode = required(table, "kind", path);
      const auto kind = string_value(kindNode, path + ".kind");
      if (kind == "executable")
        target.kind = TargetKind::executable;
      else if (kind == "static")
        target.kind = TargetKind::static_library;
      else if (kind == "shared")
        target.kind = TargetKind::shared_library;
      else if (kind == "interface")
        target.kind = TargetKind::interface_library;
      else
        fail(ParseErrorCode::invalid_value, path + ".kind", "unknown target kind", &kindNode);
      if (const auto *sources = table.get("sources"))
        target.sources = string_array(*sources, path + ".sources");
      if (const auto *groups = table.get("source-groups"))
        if (as_array(*groups, path + ".source-groups").size() > 256)
          fail(ParseErrorCode::invalid_value, path + ".source-groups", "a target supports at most 256 source groups", groups);
      target.sourceGroups = table_array<NativeTarget::SourceGroup>(table, "source-groups", path, false,
          [&](const Table &group, const std::string &field) {
            strict_keys(group, {"sources", "when"}, field);
            NativeTarget::SourceGroup result;
            result.sources = string_array(required(group, "sources", field), field + ".sources");
            parse_platform_condition(required(group, "when", field), field, result.operatingSystems, result.architectures, &result.compilerTargets, &result.minimumAndroidApi);
            return result;
          });
      if (const auto standard = optional_string(table, "cxx-standard", path))
        target.cxxStandard = standard_value(*standard, path + ".cxx-standard", table.get("cxx-standard"));
      target.includes = include_requirements(table, path);
      for (auto &include : include_requirements(table, path, true)) target.includes.push_back(std::move(include));
      target.uses = internal_uses(table, path, format);
      target.definitions = definitions(table, path);
      target.compileRequirements = compile_requirements(table, path);
      target.systemRequirements = system_requirements(table, path);
      target.localUses = table_array<LocalTargetUse>(table, "local-uses", path, false,
          [](const Table &use, const std::string &usePath)
          {
            strict_keys(use, {"member", "target", "visibility", "requires-features"}, usePath);
            const auto &visibilityNode = required(use, "visibility", usePath);
            return LocalTargetUse{visibility_value(string_value(visibilityNode, usePath + ".visibility"),
                usePath + ".visibility", &visibilityNode), required_string(use, "member", usePath),
                required_string(use, "target", usePath), feature_names(use, "requires-features", usePath)};
          });
      target.packageUses = table_array<PackageTargetUse>(table, "package-uses", path, false,
                                                         [](const Table &use, const std::string &usePath)
                                                         {
                                                           strict_keys(use, {"package", "target", "visibility"}, usePath);
                                                           const auto &visibilityNode = required(use, "visibility", usePath);
                                                           const auto visibility = visibility_value(string_value(visibilityNode, usePath + ".visibility"), usePath + ".visibility", &visibilityNode);
                                                           return PackageTargetUse{visibility, required_string(use, "package", usePath), required_string(use, "target", usePath)};
                                                         });
      if (const auto *sdkNode = table.get("sdk"))
      {
        const auto &sdk = as_table(*sdkNode, path + ".sdk");
        strict_keys(sdk, {"private", "public"}, path + ".sdk");
        for (const auto &[key, visibility] : {std::pair{"private"sv, UsageVisibility::private_},
                                              std::pair{"public"sv, UsageVisibility::public_}})
          for (auto &component : visibility_array(sdk, key, path + ".sdk"))
            target.sdkRequirements.push_back({visibility, std::move(component)});
      }
      if (table.contains("artifact-role") && !native_target_is_imported(target))
        fail(ParseErrorCode::invalid_value, path + ".artifact-role", "artifact-role requires an imported library", table.get("artifact-role"));
      return target;
    }

    NativeProject native_project(const Table &root)
    {
      NativeProject project;
      project.format = format_value(root, 2);
      if (project.format == 1) strict_keys(root, {"format", "project", "packages", "targets", "tests"}, "");
      else strict_keys(root, {"format", "project", "packages", "targets", "tests", "workspace", "features", "generators"}, "");
      const auto &projectNode = required(root, "project", "");
      const auto &projectTable = as_table(projectNode, "project");
      if (project.format == 1) strict_keys(projectTable, {"name", "cxx-standard"}, "project");
      else strict_keys(projectTable, {"name", "cxx-standard", "c-standard", "features"}, "project");
      project.name = required_string(projectTable, "name", "project");
      project.enabledFeatures = feature_names(projectTable, "features", "project");
      if (const auto *features = root.get("features"))
        if (as_array(*features, "features").size() > 256)
          fail(ParseErrorCode::invalid_value, "features", "a project supports at most 256 features", features);
      project.features = table_array<NativeFeature>(root, "features", "", false,
          [&](const Table &feature, const std::string &field) {
            strict_keys(feature, {"name", "requires", "conflicts"}, field);
            return NativeFeature{required_string(feature, "name", field),
                feature_names(feature, "requires", field), feature_names(feature, "conflicts", field)};
          });
      if (const auto standard = optional_string(projectTable, "c-standard", "project"))
        project.cStandard = c_standard_value(*standard, "project.c-standard", projectTable.get("c-standard"));
      if (const auto standard = optional_string(projectTable, "cxx-standard", "project"))
        project.cxxStandard = standard_value(*standard, "project.cxx-standard", projectTable.get("cxx-standard"));
      project.packages = requirements(root, "");
      if (const auto *node = root.get("generators"))
        if (as_array(*node, "generators").size() > 256)
          fail(ParseErrorCode::invalid_value, "generators", "a project supports at most 256 generators", node);
      project.generators = table_array<NativeGenerator>(root, "generators", "", false, generator_value);
      if (const auto *workspaceNode = root.get("workspace"))
      {
        const auto &workspace = as_table(*workspaceNode, "workspace");
        strict_keys(workspace, {"members"}, "workspace");
        project.members = table_array<WorkspaceMember>(workspace, "members", "workspace", true,
            [](const Table &member, const std::string &memberPath)
            {
              strict_keys(member, {"name", "path", "features", "requires-features"}, memberPath);
              WorkspaceMember value{required_string(member, "name", memberPath), required_string(member, "path", memberPath)};
              if (member.contains("features")) value.features = feature_names(member, "features", memberPath);
              value.requiresFeatures = feature_names(member, "requires-features", memberPath);
              return value;
            });
        if (project.members.empty()) fail(ParseErrorCode::invalid_value, "workspace.members", "workspace members must be nonempty", workspaceNode);
      }
      project.targets = table_array<NativeTarget>(root, "targets", "", project.members.empty(),
        [&](const Table &table, const std::string &path) { return target_value(table, path, project.format); });
      project.tests = table_array<TestRegistration>(root, "tests", "", false,
                                                    [&](const Table &table, const std::string &path)
                                                    {
                                                      if (project.format == 1) strict_keys(table, {"name", "target"}, path);
                                                      else strict_keys(table, {"name", "target", "command", "arguments", "environment", "timeout-ms", "expected-exit-code", "kind", "expected-diagnostic", "runner", "artifact-arguments", "skip-exit-code", "run-serial", "when"}, path);
                                                      TestRegistration test;
                                                      test.name = required_string(table, "name", path);
                                                      if (const auto *command = table.get("command"))
                                                      {
                                                        const auto count = as_array(*command, path + ".command").size();
                                                        if (count == 0 || count > 256)
                                                          fail(ParseErrorCode::invalid_value, path + ".command", "a test command requires 1 to 256 literal argv entries", command);
                                                        if (table.get("target") || table.get("runner"))
                                                          fail(ParseErrorCode::invalid_value, path + ".command", "test command is mutually exclusive with target and runner", command);
                                                        test.command = string_array(*command, path + ".command");
                                                      }
                                                      else test.target = required_string(table, "target", path);
                                                      if (const auto *when = table.get("when"))
                                                        parse_platform_condition(*when, path, test.operatingSystems, test.architectures);
                                                      if (const auto kind = optional_string(table, "kind", path))
                                                      {
                                                        if (*kind == "run") test.kind = NativeTestKind::run;
                                                        else if (*kind == "compile-fail") test.kind = NativeTestKind::compile_fail;
                                                        else if (*kind == "compile-pass") test.kind = NativeTestKind::compile_pass;
                                                        else fail(ParseErrorCode::invalid_value, path + ".kind", "expected run, compile-fail or compile-pass", table.get("kind"));
                                                      }
                                                      if (const auto expected = optional_string(table, "expected-diagnostic", path)) test.expectedDiagnostic = *expected;
                                                      if (const auto *arguments = table.get("arguments"))
                                                        test.arguments = string_array(*arguments, path + ".arguments");
                                                      if (const auto *references = table.get("artifact-arguments"))
                                                        if (as_array(*references, path + ".artifact-arguments").size() > 256)
                                                          fail(ParseErrorCode::invalid_value, path + ".artifact-arguments", "a test supports at most 256 artifact arguments", references);
                                                      test.artifactArguments = table_array<NativeTestArtifactArgument>(table, "artifact-arguments", path, false,
                                                          [](const Table &reference, const std::string &field) {
                                                            strict_keys(reference, {"position", "target"}, field);
                                                            const auto *position = reference.get("position");
                                                            if (!position) fail(ParseErrorCode::missing_field, field + ".position", "artifact argument position is required", &reference);
                                                            return NativeTestArtifactArgument{static_cast<std::uint32_t>(bounded_integer(*position, 0,
                                                                std::numeric_limits<std::uint32_t>::max(), field + ".position")), required_string(reference, "target", field)};
                                                          });
                                                      if (const auto *runner = table.get("runner"))
                                                      {
                                                        if (as_array(*runner, path + ".runner").size() > 256)
                                                          fail(ParseErrorCode::invalid_value, path + ".runner", "a test runner supports at most 256 argv entries", runner);
                                                        test.runner = string_array(*runner, path + ".runner");
                                                      }
                                                      if (const auto *environment = table.get("environment"))
                                                        for (const auto &[key, value] : as_table(*environment, path + ".environment"))
                                                          test.environment.emplace_back(std::string{key.str()},
                                                              string_value(value, path + ".environment." + std::string{key.str()}));
                                                      if (const auto *timeout = table.get("timeout-ms"))
                                                      {
                                                        const auto value = std::chrono::duration<std::int64_t, std::milli>{
                                                            bounded_integer(*timeout, 0, std::numeric_limits<std::int64_t>::max(), path + ".timeout-ms")};
                                                        if (value > std::chrono::milliseconds::max())
                                                          fail(ParseErrorCode::invalid_value, path + ".timeout-ms", "time limit cannot be represented on this platform", timeout);
                                                        test.timeout = std::chrono::duration_cast<std::chrono::milliseconds>(value);
                                                      }
                                                      if (const auto *expected = table.get("expected-exit-code"))
                                                      {
                                                        test.expectedExitCode = static_cast<int>(bounded_integer(*expected, 0, 255, path + ".expected-exit-code"));
                                                        if (test.kind == NativeTestKind::compile_fail && test.expectedExitCode == 0)
                                                          fail(ParseErrorCode::invalid_value, path + ".expected-exit-code", "compile-fail expects an ordinary nonzero exit; omit this field to accept any", expected);
                                                        if (test.kind == NativeTestKind::compile_pass && test.expectedExitCode != 0)
                                                          fail(ParseErrorCode::invalid_value, path + ".expected-exit-code", "compile-pass requires compiler exit code zero", expected);
                                                      }
                                                      if (const auto *skip = table.get("skip-exit-code"))
                                                      {
                                                        test.skipExitCode = static_cast<int>(bounded_integer(*skip, 0, 255, path + ".skip-exit-code"));
                                                        if (test.kind != NativeTestKind::run || *test.skipExitCode == test.expectedExitCode)
                                                          fail(ParseErrorCode::invalid_value, path + ".skip-exit-code", "skip exit requires a run test and must differ from its expected exit", skip);
                                                      }
                                                      if (const auto *serial = table.get("run-serial"))
                                                      {
                                                        if (!serial->is_boolean()) fail(ParseErrorCode::wrong_type, path + ".run-serial", "expected a boolean", serial);
                                                        test.runSerial = *serial->value<bool>();
                                                        if (test.runSerial && test.kind != NativeTestKind::run)
                                                          fail(ParseErrorCode::invalid_value, path + ".run-serial", "run-serial requires a run test", serial);
                                                      }
                                                      return test;
                                                    });
      return project;
    }

  }
  std::string_view to_string(ParseErrorCode code) noexcept
  {
    switch (code)
    {
    case ParseErrorCode::toml_syntax_error:
      return "toml_syntax_error";
    case ParseErrorCode::unsupported_format:
      return "unsupported_format";
    case ParseErrorCode::missing_field:
      return "missing_field";
    case ParseErrorCode::unknown_field:
      return "unknown_field";
    case ParseErrorCode::wrong_type:
      return "wrong_type";
    case ParseErrorCode::invalid_value:
      return "invalid_value";
    case ParseErrorCode::invalid_discriminated_shape:
      return "invalid_discriminated_shape";
    case ParseErrorCode::io_error:
      return "io_error";
    }
    return "invalid_value";
  }

  ParseResult<NativeProject> parse_native_manifest_text(std::string_view text, std::string_view source)
  {
    return parse_text<NativeProject>(text, source, native_project);
  }
  ParseResult<NativeProject> parse_native_manifest_file(const std::filesystem::path &path)
  {
    return parse_file<NativeProject>(path, parse_native_manifest_text);
  }

}
