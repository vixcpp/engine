#include <vix/engine/NativeCompileDatabase.hpp>
#include <nlohmann/json.hpp>

namespace vix::engine::native
{
  NativeCompileDatabase native_compilation_database(const NativeBuildPlan &plan)
  {
    if (!plan.valid() || plan.compileCommands.empty() || plan.compileCommands.size() > 100000)
      return {{}, "native compilation database requires a valid plan with retained compilation commands"};
    try
    {
      constexpr std::size_t limit = 128u * 1024u * 1024u;
      std::string result{"[\n"};
      const auto path_text = [](const std::filesystem::path &path) {
        const auto bytes = path.u8string();
        return std::string{bytes.begin(), bytes.end()};
      };
      bool first = true;
      for (const auto &entry : plan.compileCommands)
      {
        if (!entry.valid() || !entry.has_output() || !entry.rawCommand.empty())
          return {{}, "native compilation database requires complete logical argv and output paths"};
        // Bound individual records before JSON escaping allocates storage.
        std::size_t bytes = 0;
        const auto count = [&](std::size_t size) {
          if (size > limit / 8 - bytes) return false;
          bytes += size;
          return true;
        };
        if (entry.arguments.size() > 100000 || !count(path_text(entry.directory).size()) ||
            !count(path_text(entry.source).size()) || !count(path_text(entry.output).size()))
          return {{}, "native compilation database record exceeds its byte budget"};
        for (const auto &argument : entry.arguments)
          if (!count(argument.size()) || !count(1)) return {{}, "native compilation database record exceeds its byte budget"};
        const auto text = nlohmann::json{{"directory", path_text(entry.directory)}, {"file", path_text(entry.source)},
            {"output", path_text(entry.output)}, {"arguments", entry.arguments}}.dump();
        if (text.size() + 4 > limit - result.size())
          return {{}, "native compilation database exceeds its encoded byte budget"};
        if (!first) result += ",\n";
        first = false;
        result += text;
      }
      result += "\n]\n";
      return {std::move(result), {}};
    }
    catch (const std::exception &)
    { return {{}, "native compilation database contains invalid text or unrepresentable metadata"}; }
  }
}
