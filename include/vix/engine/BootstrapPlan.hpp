#ifndef VIX_ENGINE_BOOTSTRAP_PLAN_HPP
#define VIX_ENGINE_BOOTSTRAP_PLAN_HPP

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <vix/engine/DependencyFile.hpp>

namespace vix::engine::bootstrap
{
  // A bootstrap plan is a finite, ordered program of already resolved tool
  // invocations. It is trusted build configuration, not a sandbox or a second
  // project format. The launcher neither parses manifests nor schedules work.
  struct Input
  {
    // Source-relative paths start with "@source@/". Absolute external inputs
    // bind the selected local toolchain; they are not downloaded or provisioned.
    std::string path;
    std::string sha256;
  };

  struct CompileEvidence
  {
    CompilerDependencyFormat format{CompilerDependencyFormat::make};
    std::string source; // A verified input locator.
    std::string report; // A declared operation-relative output.
  };

  struct Step
  {
    std::string id;
    std::vector<std::string> arguments;
    std::string directory;
    std::vector<std::string> outputs; // Relative to the fresh operation directory.
    std::vector<std::string> dependencies; // Must precede this step in the wire order.
    std::vector<std::pair<std::string, std::string>> environment;
    bool inheritEnvironment{true};
    bool msvcArgumentFile{false};
    bool machineOutput{false};
    bool archiveOutput{false};
    bool linkImage{false};
    bool sharedImage{false};
    // Plan 3 / Recipe 2: verify the dependencies actually reported by this
    // compilation, not just those predicted by preparation-time queries.
    std::optional<CompileEvidence> compileEvidence{};
  };

  struct Plan
  {
    unsigned format{1};
    std::string host;
    std::string configuration;
    std::vector<Input> inputs;
    std::vector<Input> directories; // Structural namespace witnesses, without timestamps.
    std::vector<Input> environment; // Names and digests, never inherited values.
    std::vector<Step> steps;
    std::vector<std::string> artifacts; // Relative to the fresh operation directory.
    // Format 2 adds machine-local lookup permissions and access context. Source
    // recipe identities remain portable; these witnesses belong to local plans.
    // Format 3 also records actual compiler dependency-report roles on steps.
    std::string lookupAccess{};
    std::vector<Input> lookupDirectories{};
  };

  inline constexpr std::size_t maximum_plan_bytes = 16 * 1024 * 1024;
  inline constexpr std::size_t maximum_text_bytes = 128 * 1024;
  inline constexpr std::size_t maximum_entries = 65536;
  inline constexpr std::size_t maximum_steps = 16384;
  inline constexpr std::size_t maximum_fields = 262144;

  struct ReadResult
  {
    std::optional<Plan> plan;
    std::string issue;
  };

  [[nodiscard]] std::string host_identity();
  struct DirectoryBudget
  {
    std::size_t entries{1024 * 1024};
    std::size_t bytes{64 * 1024 * 1024};
  };
  // Structural names/types and link lookup targets, without timestamps. On
  // Windows this includes directory reparse bindings not exposed as symlinks;
  // older proofs omitting those bindings must be regenerated, not trusted.
  [[nodiscard]] std::optional<std::string> directory_identity(const std::filesystem::path &directory,
      DirectoryBudget *budget = nullptr);
  [[nodiscard]] std::string validate(const Plan &plan);
  // Byte lengths, not delimiter escaping, preserve Unicode, spaces and argv.
  // The bounded wire representation is independent of JSON/TOML libraries.
  [[nodiscard]] std::optional<std::string> encode(const Plan &plan, std::string &issue);
  [[nodiscard]] ReadResult decode(std::string_view bytes);
  [[nodiscard]] ReadResult read(const std::filesystem::path &file);
  [[nodiscard]] std::filesystem::path path_from_utf8(std::string_view value);
  [[nodiscard]] std::string path_to_utf8(const std::filesystem::path &value);
  // In templated fields, @@ represents one literal @. Only Engine inserts
  // @source@ and @build@ root fragments; arbitrary argv remains literal data.
  [[nodiscard]] std::string escape_literal(std::string_view value);
  [[nodiscard]] std::string expand(std::string_view value,
      const std::filesystem::path &source, const std::filesystem::path &build);
}
#endif
