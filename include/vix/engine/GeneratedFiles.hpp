#ifndef VIX_ENGINE_GENERATED_FILES_HPP
#define VIX_ENGINE_GENERATED_FILES_HPP
#include <filesystem>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <map>
#include <optional>
#include <string_view>
#include <string>
#include <vector>
namespace vix::engine
{
  enum class GeneratedArgumentKind { literal, input, output, output_root };
  struct GeneratedArgument
  {
    GeneratedArgumentKind kind{GeneratedArgumentKind::literal};
    std::size_t index{0};
  };
  // Whole-argument, zero-based binding only. Parsing never reads files or
  // executes code; unknown text remains literal and malformed bindings fail.
  [[nodiscard]] std::optional<GeneratedArgument> parse_generated_argument(std::string_view argument) noexcept;

  // Exactly one of path or (producer, output) names a declared file input.
  struct GeneratedFileInput
  {
    std::filesystem::path path;
    std::string producer;
    std::string output;
  };
  struct GeneratedFileSet;
  struct GeneratedFilesTask
  {
    std::filesystem::path stateRoot;
    std::vector<GeneratedFileInput> inputs;
    std::vector<std::string> outputs;
    // Opt-in owned workspace. The task working directory remains the logical
    // source/tool-resolution anchor, while the child runs in private work data.
    bool isolatedWorkingDirectory{false};
    std::string workingSubdirectory{"."};
    // Output evidence produced by an earlier explicit scheduling stage. Every
    // use verifies the complete set again; this is never persistent trust.
    std::map<std::string, std::shared_ptr<const GeneratedFileSet>> priorOutputs;
    // Optional declared file receiving exact stdout bytes (at most 8 MiB).
    // Stderr remains diagnostic evidence; this is not shell redirection.
    std::string stdoutOutput;

  };
  struct GeneratedFileIdentity
  {
    std::string name;
    std::string sha256;
    bool executable{false};
    std::uintmax_t size{0};
  };
  struct GeneratedFileObservation
  {
    std::filesystem::path path;
    std::filesystem::path resolvedPath;
    std::string sha256;
    bool executable{false};
  };
  struct GeneratedFileSet
  {
    std::filesystem::path directory;
    std::string identity;
    std::vector<GeneratedFileIdentity> files;
    std::vector<GeneratedFileObservation> observedInputs;
    std::filesystem::path workingDirectory;
    std::filesystem::path resolvedWorkingDirectory;
  };
}
#endif
