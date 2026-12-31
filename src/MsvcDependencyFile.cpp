#include <vix/engine/DependencyFile.hpp>
#include <vix/path/IsAbsolute.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <initializer_list>
#include <fstream>
#include <set>
#include <string_view>

namespace vix::engine
{
  namespace
  {
    constexpr std::size_t maxReportBytes = 16 * 1024 * 1024;
    constexpr std::size_t maxInputs = 65536;
    constexpr std::size_t maxPathBytes = 128 * 1024;
    struct InvalidReport {};
    using Json = nlohmann::json;

    bool fields(const Json &value, std::initializer_list<std::string_view> allowed)
    {
      if (!value.is_object()) return false;
      for (const auto &entry : value.items())
        if (std::find(allowed.begin(), allowed.end(), entry.key()) == allowed.end()) return false;
      return true;
    }

    bool path_bytes(const std::string &value)
    {
      if (value.empty() || value.size() > maxPathBytes ||
          std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32; })) return false;
      // Use the shared lexical platform contract, without normalizing '..'
      // across symlinks or converting bytes to the reader's host path style.
      return fs::path{std::u8string{value.begin(), value.end()}}.is_absolute() ||
          (vix::path::is_absolute(value, vix::path::PathStyle::Windows) &&
           ((value.size() >= 3 && value[1] == ':') ||
            (value.size() > 2 && value[0] == '\\' && value[1] == '\\')));
    }

    bool native_regular(const fs::path &path)
    { std::error_code error; return fs::is_regular_file(path, error) && !error; }
  }

  std::optional<DependencyFile> parse_msvc_dependency_file_text(const std::string &text,
      const fs::path &object, std::string &diagnostic, const fs::path &dependencyFilePath)
  {
    diagnostic.clear();
    const auto fail = [&](std::string message) -> std::optional<DependencyFile> {
      diagnostic = std::move(message); return std::nullopt;
    };
    if (text.empty() || text.size() > maxReportBytes) return fail("MSVC dependency report is empty or exceeds 16 MiB");
    if (object.empty() || object.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
      return fail("MSVC dependency report requires an explicit output-object binding");
    try
    {
      std::vector<std::set<std::string>> keys;
      std::size_t events = 0;
      const auto callback = [&](int depth, Json::parse_event_t event, Json &value) {
        if (++events > 512 * 1024) { diagnostic = "MSVC dependency report exceeds 524288 JSON events"; throw InvalidReport{}; }
        if (depth > 16) { diagnostic = "MSVC dependency report exceeds JSON depth 16"; throw InvalidReport{}; }
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::key && (keys.empty() || !keys.back().insert(value.get<std::string>()).second))
        { diagnostic = "MSVC dependency report contains duplicate JSON fields"; throw InvalidReport{}; }
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        return true;
      };
      const auto json = Json::parse(text, callback);
      if (!fields(json, {"Version", "Data"}) || !json.contains("Version") || !json.at("Version").is_string() ||
          !json.contains("Data")) return fail("MSVC dependency report requires Version and Data with supported fields and types");
      if (json.at("Version") != "1.2") return fail("unsupported MSVC dependency report Version; expected 1.2");
      const auto &data = json.at("Data");
      if (!fields(data, {"Source", "Includes", "ProvidedModule", "ImportedModules", "ImportedHeaderUnits"}) ||
          !data.contains("Source") || !data.at("Source").is_string() || !data.contains("Includes") || !data.at("Includes").is_array())
        return fail("MSVC dependency report Data requires Source and Includes with supported fields and types");
      if (data.contains("ProvidedModule") && !data.at("ProvidedModule").is_string())
        return fail("MSVC dependency report ProvidedModule must be a string");
      DependencyFile result; result.path = dependencyFilePath; result.target = object;
      std::set<fs::path> seen;
      const auto add = [&](const Json &value) {
        if (!value.is_string()) { diagnostic = "MSVC dependency path must be a string"; return false; }
        const auto bytes = value.get<std::string>();
        if (!path_bytes(bytes)) { diagnostic = "MSVC dependency path must be absolute, bounded and free of control characters"; return false; }
        fs::path path{std::u8string{bytes.begin(), bytes.end()}};
        if (seen.insert(path).second)
        {
          if (seen.size() > maxInputs) { diagnostic = "MSVC dependency report exceeds 65536 distinct file inputs"; return false; }
          result.dependencies.push_back(std::move(path));
        }
        return true;
      };
      if (!add(data.at("Source"))) return std::nullopt;
      for (const auto &include : data.at("Includes")) if (!add(include)) return std::nullopt;
      for (const auto *key : {"ImportedModules", "ImportedHeaderUnits"})
      {
        if (!data.contains(key)) continue;
        const auto &imports = data.at(key);
        if (!imports.is_array()) return fail(std::string{"MSVC dependency report "} + key + " must be an array");
        for (const auto &entry : imports)
        {
          const bool header = std::string_view{key} == "ImportedHeaderUnits";
          if (!(header ? fields(entry, {"Header", "BMI"}) : fields(entry, {"Name", "BMI"})) ||
              !entry.contains(header ? "Header" : "Name") || !entry.contains("BMI"))
            return fail(std::string{"MSVC dependency report "} + key + " has invalid fields");
          if (header) { if (!add(entry.at("Header"))) return std::nullopt; }
          else if (!entry.at("Name").is_string() || entry.at("Name").get_ref<const std::string &>().empty())
            return fail("MSVC imported module Name must be a nonempty string");
          if (!add(entry.at("BMI"))) return std::nullopt;
        }
      }
      return result;
    }
    catch (const InvalidReport &) { return std::nullopt; }
    catch (const Json::exception &) { return fail("invalid MSVC dependency report JSON or field types"); }
    catch (const fs::filesystem_error &) { return fail("MSVC dependency report contains an invalid native path"); }
  }

  std::optional<DependencyFile> read_msvc_dependency_file(const fs::path &path,
      const fs::path &object, std::string &diagnostic)
  {
    diagnostic.clear();
    if (path.empty() || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
    { diagnostic = "invalid MSVC dependency report path"; return std::nullopt; }
    if (!native_regular(path)) { diagnostic = "MSVC dependency report must be a regular file"; return std::nullopt; }
    std::ifstream input(path, std::ios::binary);
    if (!input) { diagnostic = "cannot open MSVC dependency report"; return std::nullopt; }
    std::string bytes; std::array<char, 16384> block{};
    while (input)
    {
      input.read(block.data(), static_cast<std::streamsize>(block.size()));
      const auto count = input.gcount();
      if (count < 0 || static_cast<std::size_t>(count) > maxReportBytes - bytes.size())
      { diagnostic = "MSVC dependency report exceeds 16 MiB"; return std::nullopt; }
      bytes.append(block.data(), static_cast<std::size_t>(count));
    }
    if (input.bad()) { diagnostic = "cannot read complete MSVC dependency report"; return std::nullopt; }
    return parse_msvc_dependency_file_text(bytes, object, diagnostic, path);
  }

  bool msvc_dependency_file_matches(const fs::path &path, const fs::path &source,
      const fs::path &object, std::vector<fs::path> &dependencies, std::string &diagnostic)
  {
    const auto parsed = read_msvc_dependency_file(path, object, diagnostic);
    if (!parsed) return false;
    return parsed_msvc_dependency_file_matches(*parsed, source, dependencies, diagnostic);
  }

  bool parsed_msvc_dependency_file_matches(const DependencyFile &report, const fs::path &source,
      std::vector<fs::path> &dependencies, std::string &diagnostic)
  {
    diagnostic.clear();
    std::error_code error;
    if (!report.valid() || report.dependencies.empty() || source.empty() || source.native().find(fs::path::value_type{}) != fs::path::string_type::npos ||
        !native_regular(source) || !native_regular(report.dependencies.front()) ||
        !fs::equivalent(report.dependencies.front(), source, error) || error)
    { diagnostic = "MSVC dependency report Source does not match the expected source file"; return false; }
    std::vector<fs::path> verified;
    // Keep the original logical source spelling when it differs, since paths
    // remain significant even if two names resolve to the same file identity.
    for (const auto &dependency : report.dependencies)
    {
      if (!native_regular(dependency)) { diagnostic = "MSVC dependency input is missing or is not a regular file"; return false; }
      if (dependency != source) verified.push_back(dependency);
    }
    dependencies.insert(dependencies.end(), verified.begin(), verified.end());
    return true;
  }
}
