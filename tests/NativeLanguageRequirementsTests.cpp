#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct TempRoot
  {
    fs::path path;
    TempRoot()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-native-language-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated language requirements fixture");
    }
    TempRoot(const TempRoot &) = delete;
    TempRoot &operator=(const TempRoot &) = delete;
    ~TempRoot() { std::error_code error; fs::remove_all(path, error); }
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; require(out.good(), "fixture write failed"); }
  void check(const NativeBuildResult &built)
  {
    if (!built.success())
    { std::cerr << built.diagnostic << '\n'; for (const auto &task : built.execution.taskResults) std::cerr << task.output; }
    require(built.success(), "native language requirements build failed");
  }
  void run(const NativeBuildResult &built, std::string_view name, std::string_view expected)
  {
    const auto found = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [&](const auto &artifact) { return artifact.target == name; });
    require(found != built.plan.artifacts.end(), "missing consumer artifact");
    process::Command command; command.argv = {found->path.string()};
    const auto result = process::execute(command);
    require(result.success() && result.output == expected, "consumer used an incorrect language mode");
  }
  void scoped_requirements(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="language-visibility"
cxx-standard="c++20"
[[targets]]
name="api"
kind="interface"
cxx-standard="c++23"
[[targets]]
name="relay"
kind="interface"
uses={interface=["api"]}
[[targets]]
name="interface-owner"
kind="static"
sources=["interface-owner.cpp"]
uses={interface=["relay"]}
[[targets]]
name="private-owner"
kind="static"
sources=["private-owner.cpp"]
uses={private=["api"]}
[[targets]]
name="consumer"
kind="executable"
sources=["consumer.cpp"]
uses={private=["interface-owner"]}
[[targets]]
name="private-consumer"
kind="executable"
sources=["private-consumer.cpp"]
uses={private=["private-owner"]}
[[targets]]
name="public-owner"
kind="static"
cxx-standard="c++23"
sources=["public-owner.cpp"]
[[targets]]
name="public-consumer"
kind="executable"
sources=["public-consumer.cpp"]
uses={private=["public-owner"]}
)");
    const std::string mode20 = "#if __cplusplus != 202002L\n#error C++20 requirement was changed by a private or interface-only edge\n#endif\n";
    const std::string mode23 = "#if __cplusplus <= 202002L\n#error C++23 requirement was not propagated\n#endif\n";
    write(root / "interface-owner.cpp", mode20 + "int interface_value(){return 20;}\n");
    write(root / "private-owner.cpp", mode23 + "int private_value(){return 23;}\n");
    write(root / "public-owner.cpp", mode23 + "int public_value(){return 23;}\n");
    write(root / "consumer.cpp", mode23 + "#include <cstdio>\nint interface_value();int main(){std::puts(\"23\");return interface_value()!=20;}\n");
    write(root / "private-consumer.cpp", mode20 + "#include <cstdio>\nint private_value();int main(){std::puts(\"20\");return private_value()!=23;}\n");
    write(root / "public-consumer.cpp", mode23 + "#include <cstdio>\nint public_value();int main(){std::puts(\"23\");return public_value()!=23;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.profile = "release";
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
    const auto built = Engine{}.build(request); check(built);
    run(built, "consumer", "23\n"); run(built, "private-consumer", "20\n"); run(built, "public-consumer", "23\n");
    for (const auto &[name, standard] : {
        std::pair{"interface-owner", native::CxxStandard::cxx20},
        std::pair{"private-owner", native::CxxStandard::cxx23},
        std::pair{"public-owner", native::CxxStandard::cxx23},
        std::pair{"consumer", native::CxxStandard::cxx23},
        std::pair{"private-consumer", native::CxxStandard::cxx20},
        std::pair{"public-consumer", native::CxxStandard::cxx23}})
      require(built.plan.minimumCxxStandards.contains(name) && built.plan.minimumCxxStandards.at(name) == standard,
          "structured language requirement does not match compilation");
    const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "unchanged language requirements started work");
    require(warm.plan.minimumCxxStandards == built.plan.minimumCxxStandards, "cache-only plan lost language requirements");
  }

  void cached_transitions(const fs::path &root)
  {
    write(root / "main.cpp", "#include <cstdio>\nint main(){std::puts(__cplusplus>202002L ? \"23\" : \"20\");}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER;
    request.jobs = 2;
    for (const auto *profile : {"debug", "release"})
    {
      request.profile = profile;
      unsigned step = 0;
      for (const auto *standard : {"20", "23", "20", "23"})
      {
        write(root / "vix.toml", std::string{"format=2\n[project]\nname=\"cached-language\"\ncxx-standard=\"c++20\"\n"} +
            "[[targets]]\nname=\"api\"\nkind=\"interface\"\ncxx-standard=\"c++" + standard + "\"\n" +
            "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"api\"]}\n");
        const auto built = Engine{}.build(request); check(built); run(built, "app", std::string{standard} + "\n");
        const auto compiles = std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(),
            [](const auto &task) { return task.kind == BuildTaskKind::Compile; });
        const auto links = std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(),
            [](const auto &task) { return task.kind == BuildTaskKind::Link; });
        require(links == 1, "language change reused an obsolete executable");
        require(compiles == (step < 2 ? 1 : 0), "language transition did not reuse the matching object");
        if (step >= 2) require(built.plan.cachedObjects.size() == 1, "expected historical compile cache hit");
        const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "warm language build started work");
        ++step;
      }
    }
  }
  void c_only(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="c-with-cxx-interface"
[[targets]]
name="api"
kind="interface"
cxx-standard="c++23"
[[targets]]
name="app"
kind="executable"
c-standard="c11"
sources=["main.c"]
uses={private=["api"]}
)");
    write(root / "main.c", "#include <stdio.h>\n_Static_assert(__STDC_VERSION__==201112L,\"C11\");int main(void){puts(\"C\");}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = "/missing-unused-cxx";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    const auto built = Engine{}.build(request); check(built); run(built, "app", "C\n");
    require(built.plan.minimumCxxStandards.empty(), "C-only plan requires a C++ compiler");
  }
  void workspace(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="workspace"
cxx-standard="c++23"
[[workspace.members]]
name="api"
path="api"
[[workspace.members]]
name="consumer"
path="consumer"
[[workspace.members]]
name="independent"
path="independent"
)");
    write(root / "api/vix.toml", R"(format=2
[project]
name="api"
[[targets]]
name="modern"
kind="interface"
cxx-standard="c++23"
)");
    write(root / "consumer/vix.toml", R"(format=2
[project]
name="consumer"
cxx-standard="c++20"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.local-uses]]
member="api"
target="modern"
visibility="private"
)");
    write(root / "consumer/main.cpp", "#include <cstdio>\n#if __cplusplus<=202002L\n#error member requirement was lost\n#endif\nint main(){std::puts(\"23\");}\n");
    write(root / "independent/vix.toml", "format=2\n[project]\nname=\"independent\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
    write(root / "independent/main.cpp", "#include <cstdio>\n#if __cplusplus!=202002L\n#error unrelated root standard leaked\n#endif\nint main(){std::puts(\"20\");}\n");
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 2;
    const auto built = Engine{}.build(request); check(built);
    run(built, "consumer::app", "23\n"); run(built, "independent::app", "20\n");
    const auto warm = Engine{}.build(request); check(warm); require(warm.plan.tasks.empty(), "warm workspace started work");
  }
}
int main()
{
  TempRoot root;
  scoped_requirements(root.path / "scoped");
  cached_transitions(root.path / "cached");
  c_only(root.path / "c-only");
  workspace(root.path / "workspace");
}
