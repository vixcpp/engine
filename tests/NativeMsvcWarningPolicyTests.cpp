#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }

  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix MSVC warning policy " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot claim isolated MSVC warning fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };

  void check(std::string_view mode, std::string_view source, std::string_view expectedCode = {},
      bool all = false, bool c = false)
  {
    Root root;
    const auto filename = c ? "main.c" : "main.cpp";
    {
      std::ofstream manifest(root.path / "vix.toml");
      manifest << "format=2\n[project]\nname='msvc-warning-policy'\n[[targets]]\n"
          "name='app'\nkind='executable'\nsources=['" << filename << "']\n"
          "compile={private={warnings='" << mode << "',warnings-as-errors=true";
      if (all) manifest << ",warning-options={msvc=['/Wall']}";
      manifest << "}}\n";
      std::ofstream code(root.path / filename); code << source;
      require(manifest.good() && code.good(), "cannot write MSVC warning fixture");
    }
    NativeBuildRequest request;
    request.projectRoot = root.path; request.target = "app"; request.profile = "release";
    request.compiler = "cl.exe"; request.cCompiler = "cl.exe"; request.jobs = 1;
    const auto result = Engine{}.build(request);
    if (!expectedCode.empty())
    {
      std::string evidence = result.diagnostic;
      for (const auto &task : result.execution.taskResults) evidence += task.output;
      require(!result.success() && evidence.find(expectedCode) != std::string::npos,
          "MSVC warning policy did not reject the intended source with its specific diagnostic");
      return;
    }
    require(result.success(), "valid MSVC warning-policy control failed");
    const auto found = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app"; });
    require(found != result.plan.artifacts.end(), "successful MSVC control lacks its executable");
    const auto bytes = found->path.u8string();
    process::Command command; command.argv = {std::string{bytes.begin(), bytes.end()}};
    require(process::execute(command).success(), "actual MSVC control executable failed");
  }
}

int main()
{
#ifndef _WIN32
  return 77;
#endif
  constexpr std::string_view unused = "int f(int unused){return 0;} int main(){return f(1);}\n";
  constexpr std::string_view padded = "struct Value {char tag;int value;};int main(){Value value{'x',0};return value.value;}\n";
  check("default", unused);
  check("strict", padded);
  check("strict", unused, "C4100");
  check("strict", "char narrow(int value){return value;}int main(){return narrow(0);}\n", "C4244");
  check("strict", "struct Base {virtual void f(){} ~Base(){}};int main(){Base base;base.f();}\n", "C4265");
  check("strict", padded, "C4820", true);
  check("strict", "struct Value {char tag;int value;};int main(void){struct Value value={'x',0};return value.value;}\n", {}, false, true);
  check("strict", "int f(int unused){return 0;}int main(void){return f(1);}\n", "C4100", false, true);
}
