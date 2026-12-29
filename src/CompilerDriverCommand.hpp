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
  // Driver command evidence is data. Select exactly one printed producer of
  // the operation-owned output; never execute a parsed command or a shell.
  inline std::optional<std::vector<std::string>> compiler_driver_output_command(
      std::string_view evidence, const std::filesystem::path &output)
  {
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
        if (argument == "-o" && index + 1 < arguments->size() && (*arguments)[index + 1] == output.string()) producesOutput = true;
        if (argument.size() > 5)
        {
          auto flag = argument.substr(0, 5);
          for (auto &c : flag) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
          if ((flag == "-out:" || flag == "/out:") && argument.substr(5) == output.string()) producesOutput = true;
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
