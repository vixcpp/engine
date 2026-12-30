#ifndef VIX_ENGINE_COMPILER_DRIVER_COMMAND_HPP
#define VIX_ENGINE_COMPILER_DRIVER_COMMAND_HPP
#include <vix/engine/CompileCommands.hpp>
#include <algorithm>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>
namespace vix::engine::detail
{
  inline std::optional<std::filesystem::path> compiler_command_sysroot(const std::vector<std::string> &arguments)
  {
    std::optional<std::filesystem::path> result;
    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      std::optional<std::filesystem::path> root;
      if (arguments[index] == "-isysroot" || arguments[index] == "--sysroot")
      { if (index + 1 == arguments.size()) return std::nullopt; root = std::filesystem::path{std::u8string{arguments[index + 1].begin(), arguments[index + 1].end()}}; ++index; }
      else if (arguments[index].starts_with("--sysroot=")) root = std::filesystem::path{std::u8string{arguments[index].begin() + 10, arguments[index].end()}};
      if (!root) continue;
      if (root->empty() || (result && *result != *root)) return std::nullopt;
      result = std::move(root);
    }
    return result;
  }

  // Observe a preprocessor's actual sysroot argument, rather than treating the
  // requested driver option as proof that a wrapper forwarded it.
  inline std::optional<std::filesystem::path> compiler_driver_sysroot(std::string_view evidence)
  {
    std::optional<std::filesystem::path> selected;
    std::istringstream lines{std::string{evidence}};
    std::string line;
    while (std::getline(lines, line))
    {
      if (line.empty() || (line.front() != ' ' && line.front() != '\t')) continue;
      if (line.size() > 65536) return std::nullopt;
      const auto arguments = parse_compile_command_arguments(line);
      if (!arguments || arguments->empty() || arguments->size() > 4096) continue;
      const auto name = std::filesystem::path{std::u8string{arguments->front().begin(), arguments->front().end()}}.filename();
      if (std::find(arguments->begin(), arguments->end(), "-cc1") == arguments->end() &&
          ((name != "cc1" && name != "cc1plus") || std::find(arguments->begin(), arguments->end(), "-E") == arguments->end())) continue;
      const auto root = compiler_command_sysroot(*arguments);
      if (!root || root->empty() || (selected && *selected != *root)) return std::nullopt;
      selected = std::move(root);
    }
    return selected;
  }

  // Driver command evidence is data. Select exactly one printed producer of
  // the operation-owned output; never execute a parsed command or a shell.
  inline std::optional<std::vector<std::string>> compiler_driver_output_command(
      std::string_view evidence, const std::filesystem::path &output)
  {
    const auto encoded = output.u8string(); const std::string outputName{encoded.begin(), encoded.end()};
    std::optional<std::vector<std::string>> selected;
    std::istringstream lines{std::string{evidence}};
    std::string line;
    while (std::getline(lines, line))
    {
      if (line.empty() || (line.front() != ' ' && line.front() != '\t')) continue;
      if (line.size() > 65536) return std::nullopt;
      const auto arguments = parse_compile_command_arguments(line);
      if (!arguments || arguments->size() > 4096) return std::nullopt;
      if (arguments->empty() || std::find(arguments->begin(), arguments->end(), "-cc1") != arguments->end() ||
          std::find(arguments->begin(), arguments->end(), "-cc1as") != arguments->end()) continue;
      bool producesOutput = false;
      for (std::size_t index = 1; index < arguments->size(); ++index)
      {
        const auto &argument = (*arguments)[index];
        if (argument == "-o" && index + 1 < arguments->size() && (*arguments)[index + 1] == outputName) producesOutput = true;
        if (argument.size() > 5)
        {
          auto flag = argument.substr(0, 5);
          for (auto &c : flag) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
          if ((flag == "-out:" || flag == "/out:") && argument.substr(5) == outputName) producesOutput = true;
        }
      }
      if (!producesOutput) continue;
      if (selected) return std::nullopt;
      selected = *arguments;
    }
    return selected;
  }
}
#endif
