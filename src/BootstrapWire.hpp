#ifndef VIX_ENGINE_BOOTSTRAP_WIRE_HPP
#define VIX_ENGINE_BOOTSTRAP_WIRE_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <charconv>
#include <fstream>
#include <stdexcept>

namespace vix::engine::bootstrap::wire
{
  inline std::optional<std::string> read_document(const std::filesystem::path &file,
      std::string_view kind, std::string &issue)
  {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) { issue = "cannot open " + std::string{kind}; return std::nullopt; }
    std::string bytes;
    char buffer[8192];
    while (stream)
    {
      stream.read(buffer, sizeof(buffer));
      const auto count = static_cast<std::size_t>(stream.gcount());
      if (count > maximum_plan_bytes - bytes.size())
      { issue = std::string{kind} + " exceeds its byte limit"; return std::nullopt; }
      bytes.append(buffer, count);
    }
    if (!stream.eof()) { issue = "cannot read complete " + std::string{kind}; return std::nullopt; }
    issue.clear(); return bytes;
  }

  // Shared bounded primitives for Engine-generated bootstrap documents.
  // This reads literal fields; it interprets neither manifests nor commands.
  struct Reader
  {
    std::string_view bytes;
    std::string kind;
    std::size_t remaining{maximum_fields};

    Reader(std::string_view input, std::string_view label) : bytes(input), kind(label) {}
    std::size_t number(std::size_t maximum)
    {
      if (remaining == 0) throw std::runtime_error(kind + " exceeds its aggregate field limit");
      --remaining;
      const auto end = bytes.find('\n');
      if (end == bytes.npos || end == 0 || end > 10) throw std::runtime_error("invalid " + kind + " count");
      const auto token = bytes.substr(0, end);
      std::size_t value = 0;
      const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
      if (result.ec != std::errc{} || result.ptr != token.data() + token.size() || value > maximum ||
          (token.size() > 1 && token.front() == '0'))
        throw std::runtime_error(kind + " count exceeds its limit or is malformed");
      bytes.remove_prefix(end + 1);
      return value;
    }
    std::string text()
    {
      const auto size = number(maximum_text_bytes);
      if (bytes.size() <= size || bytes[size] != '\n') throw std::runtime_error("truncated " + kind + " field");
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
    std::string bytes;
    std::string kind;
    std::size_t remaining{maximum_fields};

    Writer(std::string_view magic, std::string_view label) : bytes(magic), kind(label)
    {
      if (bytes.size() > maximum_plan_bytes) throw std::runtime_error(kind + " exceeds its byte limit");
    }
    void append(std::string_view value)
    {
      if (value.size() > maximum_plan_bytes - bytes.size()) throw std::runtime_error(kind + " exceeds its byte limit");
      bytes.append(value);
    }
    void number(std::size_t value)
    {
      if (remaining == 0) throw std::runtime_error(kind + " exceeds its aggregate field limit");
      --remaining; append(std::to_string(value)); append("\n");
    }
    void text(std::string_view value) { number(value.size()); append(value); append("\n"); }
    void list(const std::vector<std::string> &values)
    {
      number(values.size());
      for (const auto &value : values) text(value);
    }
  };

  inline void write_step(Writer &writer, const Step &step, bool compileEvidence = false)
  {
    writer.text(step.id); writer.list(step.arguments); writer.text(step.directory);
    writer.list(step.outputs); writer.list(step.dependencies);
    writer.number(step.environment.size());
    for (const auto &[name, value] : step.environment) { writer.text(name); writer.text(value); }
    writer.number(step.inheritEnvironment ? 1 : 0); writer.number(step.msvcArgumentFile ? 1 : 0);
    writer.number(step.machineOutput ? 1 : 0); writer.number(step.archiveOutput ? 1 : 0);
    writer.number(step.linkImage ? 1 : 0); writer.number(step.sharedImage ? 1 : 0);
    if (compileEvidence)
    {
      writer.number(step.compileEvidence ? 1 : 0);
      if (step.compileEvidence)
      {
        writer.number(static_cast<std::size_t>(step.compileEvidence->format));
        writer.text(step.compileEvidence->source); writer.text(step.compileEvidence->report);
      }
    }
    else if (step.compileEvidence) throw std::runtime_error("legacy bootstrap step cannot discard compilation evidence");
  }

  inline Step read_step(Reader &reader, bool compileEvidence = false)
  {
    Step step;
    step.id = reader.text(); step.arguments = reader.list(4096); step.directory = reader.text();
    step.outputs = reader.list(256); step.dependencies = reader.list(maximum_steps);
    const auto variables = reader.number(256);
    for (std::size_t variable = 0; variable < variables; ++variable)
    {
      auto name = reader.text();
      auto value = reader.text();
      step.environment.emplace_back(std::move(name), std::move(value));
    }
    step.inheritEnvironment = reader.number(1) != 0; step.msvcArgumentFile = reader.number(1) != 0;
    step.machineOutput = reader.number(1) != 0; step.archiveOutput = reader.number(1) != 0;
    step.linkImage = reader.number(1) != 0; step.sharedImage = reader.number(1) != 0;
    if (compileEvidence && reader.number(1))
      step.compileEvidence = CompileEvidence{static_cast<CompilerDependencyFormat>(reader.number(1)), reader.text(), reader.text()};
    return step;
  }
}
#endif
