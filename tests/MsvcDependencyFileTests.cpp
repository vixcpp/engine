#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message)
  { ++checks; if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix MSVC dependency report " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated MSVC dependency fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  std::string bytes(const fs::path &path)
  { const auto value = path.u8string(); return {value.begin(), value.end()}; }
  void write(const fs::path &path, const std::string &text)
  { std::ofstream output(path, std::ios::binary); output << text; require(output.good(), "cannot write MSVC dependency fixture"); }
  nlohmann::json report(const std::string &source, const std::vector<std::string> &includes)
  { return {{"Version", "1.2"}, {"Data", {{"Source", source}, {"Includes", includes}}}}; }
  void bad(const std::string &text, const char *reason)
  {
    std::string diagnostic;
    require(!parse_msvc_dependency_file_text(text, "object.obj", diagnostic) && diagnostic.find(reason) != std::string::npos,
        "MSVC dependency rejection did not preserve its expected reason");
  }
}
int main()
{
  std::string diagnostic;
  auto windows = report(R"(C:\project files\main.cpp)", {R"(C:\include\header.hpp)", R"(C:\include\header.hpp)"});
  auto parsed = parse_msvc_dependency_file_text(windows.dump(), "bound object.obj", diagnostic);
  require(parsed && diagnostic.empty() && parsed->target == "bound object.obj" && parsed->dependencies.size() == 2,
      "explicit object binding or Windows path deduplication was lost");
  require(bytes(parsed->dependencies.front()) == R"(C:\project files\main.cpp)", "Windows path spelling was rewritten by the host parser");
  auto unicode = report("C:/project/\xc3\xa9tude.cpp", {"//server/share/space path.hpp"});
  parsed = parse_msvc_dependency_file_text(unicode.dump(), "object.obj", diagnostic);
  require(parsed && bytes(parsed->dependencies.front()) == "C:/project/\xc3\xa9tude.cpp", "UTF-8 source identity was not preserved");
  windows["Data"]["ProvidedModule"] = "sample";
  windows["Data"]["ImportedModules"] = {{{"Name", "base"}, {"BMI", R"(C:\build\base.ifc)"}}};
  windows["Data"]["ImportedHeaderUnits"] = {{{"Header", R"(C:\include\unit.hpp)"}, {"BMI", R"(C:\build\unit.ifc)"}}};
  parsed = parse_msvc_dependency_file_text(windows.dump(), "object.obj", diagnostic);
  require(parsed && parsed->dependencies.size() == 5 &&
      std::find(parsed->dependencies.begin(), parsed->dependencies.end(), fs::path{R"(C:\build\base.ifc)"}) != parsed->dependencies.end(),
      "MSVC BMI or imported-header inputs were silently omitted");
  auto invalid = windows; invalid["Version"] = "9.0"; bad(invalid.dump(), "Version");
  invalid = windows; invalid["Data"]["Source"] = 42; bad(invalid.dump(), "Source");
  invalid = windows; invalid["Data"]["Includes"] = "header.hpp"; bad(invalid.dump(), "Includes");
  invalid = windows; invalid["Data"]["Includes"] = {42}; bad(invalid.dump(), "path");
  invalid = windows; invalid["Data"]["Includes"] = {"relative.hpp"}; bad(invalid.dump(), "absolute");
  invalid = windows; invalid["Data"]["Includes"] = {std::string{"C:/invalid\0path", 15}}; bad(invalid.dump(), "control");
  invalid = windows; invalid["Data"]["Includes"] = {"C:/" + std::string(128 * 1024, 'x')}; bad(invalid.dump(), "bounded");
  invalid = windows; invalid["Unexpected"] = true; bad(invalid.dump(), "fields");
  invalid = windows; invalid["Data"]["UnexpectedInput"] = "C:/hidden"; bad(invalid.dump(), "fields");
  invalid = windows; invalid["Data"]["ImportedModules"][0]["BMI"] = 42; bad(invalid.dump(), "path");
  invalid = windows; invalid["Data"]["ImportedModules"][0]["Name"] = ""; bad(invalid.dump(), "Name");
  invalid = windows; invalid["Data"]["ImportedHeaderUnits"][0].erase("BMI"); bad(invalid.dump(), "fields");
  bad(R"({"Version":"1.2","Version":"1.2","Data":{}})", "duplicate");
  bad(R"({"Version":"1.2","Data":{"Source":"C:/s","Source":"C:/other","Includes":[]}})", "duplicate");
  bad(windows.dump().substr(0, windows.dump().size() - 2), "JSON");
  bad("{\"a\":" + std::string(20, '[') + "0" + std::string(20, ']') + "}", "depth");
  bad(std::string(16 * 1024 * 1024 + 1, ' '), "16 MiB");
  invalid = report("C:/s", {});
  for (unsigned index = 0; index < 65536; ++index) invalid["Data"]["Includes"].push_back("C:/header" + std::to_string(index));
  bad(invalid.dump(), "distinct file inputs");
  invalid = report("C:/s", {});
  invalid["Data"]["Includes"] = std::vector<std::string>(524288, "C:/same");
  bad(invalid.dump(), "JSON events");
  require(!parse_msvc_dependency_file_text(windows.dump(), {}, diagnostic) && diagnostic.find("object") != std::string::npos,
      "unbound MSVC report was allowed to assert an output-object identity");

  Root root;
  const auto source = root.path / "source.cpp", header = root.path / "header with spaces.hpp", object = root.path / "output.obj";
  const auto other = root.path / "other.cpp", depfile = root.path / "source.json";
  write(source, "#include \"header with spaces.hpp\"\n"); write(header, "#define VALUE 41\n"); write(other, "other source\n");
  const auto valid = report(bytes(source), {bytes(header)}).dump();
  write(depfile, valid);
  std::vector<fs::path> dependencies;
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == std::vector<fs::path>{header},
      "MSVC report did not bind its source and complete file input closure");
  const std::vector<fs::path> sentinel{root.path / "retained"};
  dependencies = sentinel;
  write(depfile, report(bytes(other), {bytes(source), bytes(header)}).dump());
  require(!msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == sentinel &&
      diagnostic.find("Source") != std::string::npos, "an include was allowed to impersonate the reported source");
  write(depfile, valid); fs::remove(header);
  require(!msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == sentinel,
      "a missing MSVC input altered the caller's dependency set");
  write(header, "#define VALUE 41\n"); dependencies.clear();
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic), "MSVC file input verification did not recover");
  require(!dependency_file_matches(depfile, source, object, dependencies), "GNU dependency validation accepted MSVC JSON without an explicit format");
  const auto inputHash = ObjectCache::compute_input_hash(source, dependencies);
  const auto time = fs::last_write_time(header);
  write(header, "#define VALUE 42\n"); fs::last_write_time(header, time);
  require(ObjectCache::compute_input_hash(source, dependencies) != inputHash, "MSVC dependency content was reduced to metadata");
  write(header, "#define VALUE 41\n"); fs::last_write_time(header, time);
  write(object, "fixture object bytes; no compiler execution is claimed\n");
  ObjectCache cache(root.path / "build", root.path / "cache");
  const auto key = ObjectCache::compute_object_key(source, inputHash, "msvc-fixture-command", "fixture-context");
  require(cache.store(key, source, object, depfile, inputHash, "msvc-fixture-command"), "existing object cache rejected opaque MSVC dependency evidence");
  fs::remove(object); fs::remove(depfile);
  require(cache.restore(key, object, depfile).hit, "existing object cache did not restore MSVC evidence");
  dependencies.clear();
  require(msvc_dependency_file_matches(depfile, source, object, dependencies, diagnostic) && dependencies == std::vector<fs::path>{header},
      "cached MSVC evidence lost its explicit compilation-context binding");
  write(cache.dependency_path_for_key(key), "corrupt evidence");
  require(!cache.restore(key, object, depfile).hit, "corrupt MSVC dependency evidence bypassed existing cache integrity checks");
  require(!read_msvc_dependency_file(root.path, object, diagnostic) && diagnostic.find("regular") != std::string::npos,
      "a directory was read as a compiler dependency report");
  std::cout << checks << " MSVC dependency checks passed; no MSVC execution was performed\n";
}
