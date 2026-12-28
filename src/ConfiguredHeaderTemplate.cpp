#include "ConfiguredHeaderTemplate.hpp"
#include <vix/engine/NativeValidation.hpp>
#include <algorithm>
#include <map>
#include <set>
namespace vix::engine::native::detail
{
  namespace
  {
    bool identifier(std::string_view text)
    {
      const auto letter = [](char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_'; };
      return !text.empty() && text.size() <= 128 && letter(text.front()) &&
          std::all_of(text.begin(), text.end(), [&](char ch) { return letter(ch) || (ch >= '0' && ch <= '9'); });
    }
    std::optional<std::string> configured_values_issue(const std::vector<std::pair<std::string, std::string>> &values)
    {
      if (values.size() > 256) return "configured file has more than 256 values";
      std::set<std::string_view> keys;
      std::size_t bytes = 0;
      for (const auto &[key, value] : values)
      {
        if (!identifier(key) || !keys.insert(key).second)
          return "configured file values require unique ASCII identifiers of at most 128 bytes";
        if (value.size() > 65536 || value.find('\0') != std::string::npos || value.size() > configuredTemplateLimit - bytes)
          return "configured file values exceed their byte budget or contain NUL";
        bytes += value.size();
      }
      return std::nullopt;
    }
  }
  static std::optional<std::string> configured_file_issue(std::string_view inputPath,
      std::string_view outputPath, const std::vector<std::pair<std::string, std::string>> &values, bool source)
  {
    const auto input = normalize_project_relative_path(inputPath);
    const auto output = normalize_project_relative_path(outputPath);
    auto first = input.substr(0, input.find('/'));
    for (auto &ch : first) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    if (input.empty() || first == ".vix")
      return "configured file input must remain in project sources, outside .vix build state";
    if (output.empty() || output != outputPath)
      return "configured file output must be a normalized relative path";
    // Manifest paths use normalized '/' separators on every host. Validate
    // their bytes without interpreting UTF-8 through a host locale or drive API.
    for (std::size_t begin = 0; begin < output.size();)
    {
      const auto slash = output.find('/', begin);
      const auto component = std::string_view{output}.substr(begin,
          slash == std::string::npos ? output.size() - begin : slash - begin);
      begin = slash == std::string::npos ? output.size() : slash + 1;
      if (component.empty() || component.back() == '.' || component.back() == ' ' ||
          component.find_first_of("<>\"|?*") != std::string::npos ||
          std::any_of(component.begin(), component.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
        return "configured file output contains a nonportable path component";
      auto stem = std::string{component.substr(0, component.find('.'))};
      for (auto &ch : stem) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
      if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
          (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem.back() >= '1' && stem.back() <= '9'))
        return "configured file output contains a reserved Windows device name";
    }
    const auto dot = output.find_last_of('.');
    const auto slash = output.find_last_of('/');
    const auto extension = dot == std::string::npos || (slash != std::string::npos && dot < slash)
        ? std::string_view{} : std::string_view{output}.substr(dot);
    if (source)
    {
      if (extension != ".c" && extension != ".cc" && extension != ".cpp" && extension != ".cxx" && extension != ".C")
        return "configured source output must use .c, .cc, .cpp, .cxx or .C";
    }
    else if (extension != ".h" && extension != ".hpp" && extension != ".hh" && extension != ".hxx" && extension != ".inc")
      return "configured header output must use .h, .hpp, .hh, .hxx or .inc";
    return configured_values_issue(values);
  }
  std::optional<std::string> configured_header_issue(const NativeConfiguredHeader &header)
  { return configured_file_issue(header.input, header.output, header.values, false); }
  std::optional<std::string> configured_source_issue(const NativeConfiguredSource &source)
  { return configured_file_issue(source.input, source.output, source.values, true); }
  std::optional<std::string> render_configured_header(
      std::string_view source, const std::vector<std::pair<std::string, std::string>> &providedValues, std::string &diagnostic)
  {
    diagnostic.clear();
    if (const auto issue = configured_values_issue(providedValues)) { diagnostic = *issue; return std::nullopt; }
    if (source.size() > configuredTemplateLimit || source.find('\0') != std::string_view::npos)
    { diagnostic = "configured file template exceeds 1 MiB or contains NUL"; return std::nullopt; }
    std::map<std::string_view, std::string_view> values;
    for (const auto &[key, value] : providedValues) values.emplace(key, value);
    std::string output;
    output.reserve(source.size());
    const auto append = [&](std::string_view text) {
      if (text.size() > configuredOutputLimit - output.size())
      { diagnostic = "configured file output exceeds 8 MiB"; return false; }
      output.append(text); return true;
    };
    std::size_t cursor = 0;
    while (cursor < source.size())
    {
      const auto at = source.find('@', cursor);
      if (at == std::string_view::npos)
      { if (!append(source.substr(cursor))) return std::nullopt; break; }
      if (!append(source.substr(cursor, at - cursor))) return std::nullopt;
      if (at + 1 < source.size() && source[at + 1] == '@')
      { if (!append("@")) return std::nullopt; cursor = at + 2; continue; }
      const auto end = source.find('@', at + 1);
      if (end == std::string_view::npos || !identifier(source.substr(at + 1, end - at - 1)))
      { if (!append("@")) return std::nullopt; cursor = at + 1; continue; }
      const auto key = source.substr(at + 1, end - at - 1);
      const auto found = values.find(key);
      if (found == values.end())
      { diagnostic = "configured file template references an undeclared value: " + std::string{key}; return std::nullopt; }
      if (!append(found->second)) return std::nullopt;
      cursor = end + 1;
    }
    return output;
  }
}
