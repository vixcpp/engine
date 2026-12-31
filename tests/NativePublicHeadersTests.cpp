#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativePublicHeaders.hpp>
#include <vix/engine/NativeWorkspace.hpp>

#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  struct Fixture
  {
    fs::path root;
    Fixture()
    {
      std::random_device random;
      for (unsigned attempt = 0; attempt < 128; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-public-headers-" + std::to_string(random()));
        if (fs::create_directory(candidate)) { root = candidate; return; }
      }
      throw std::runtime_error("cannot claim isolated public header fixture");
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(root, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary); output << bytes;
    require(output.good(), "cannot write public header fixture");
  }
}

int main()
try
{
  const std::string prefix = "format=2\n[project]\nname='headers'\n[[targets]]\nname='api'\nkind='interface'\n";
  const auto parsed = n::parse_native_manifest_text(prefix +
      "[[targets.public-headers]]\nroot='include'\nfiles=['vix/api.h','vix/\xc3\xa9 header.hpp']\n");
  require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "explicit public header declaration was rejected");
  const auto target = parsed.value->targets.front();
  require(target.publicHeaders.size() == 1 && target.publicHeaders.front().files.size() == 2,
      "public header root or ordered files were lost");
  for (const auto *fields : {"root='include'\nfiles=[]\nextra=1\n", "root='include'\nfiles='bad'\n", "root='include'\n"})
  {
    const auto invalid = n::parse_native_manifest_text(prefix + "[[targets.public-headers]]\n" + fields);
    require(!invalid.valid() && invalid.issues.front().fieldPath.find("public-headers") != std::string::npos,
        "invalid public header fields were accepted or lost their field diagnostic");
  }
  auto model = *parsed.value;
  for (const auto *file : {"../outside.hpp", "/absolute.h", "vix/../private.h", "vix/*.hpp", "vix/CON.h", "vix/name.", "vix/name:stream"})
  {
    model.targets.front().publicHeaders.front().files = {file};
    require(!n::validate_native_project(model).valid(), "nonportable public include name was accepted");
  }
  model = *parsed.value;
  model.targets.front().publicHeaders.front().files = {"vix/API.h", "vix/api.h"};
  require(!n::validate_native_project(model).valid(), "case-colliding public include paths were accepted");
  model = *parsed.value; model.targets.front().publicHeaders.front().root = "../outside";
  require(!n::validate_native_project(model).valid(), "escaping public header root was accepted");
  model = *parsed.value; model.format = 1;
  require(!n::validate_native_project(model).valid(), "format 1 programmatic declarations accepted format 2 public headers");
  model = *parsed.value; model.targets.front().publicHeaders.resize(65);
  require(!n::validate_native_project(model).valid(), "excess public header roots bypassed their budget");
  model = *parsed.value; model.targets.front().publicHeaders.front().files.assign(65537, "vix/api.h");
  require(!n::validate_native_project(model).valid(), "excess public header entries bypassed their budget");
  n::NativeTarget absent;
  require(n::project_native_public_headers(absent, fs::path{"unavailable"}, 1).valid(),
      "a legacy target with no public inventory acquired a filesystem dependency");
  Fixture fixture;
  write(fixture.root / "include/vix/api.h", "int api(void);\n");
  write(fixture.root / fs::path{u8"include/vix/\u00e9 header.hpp"}, "struct Api {};\n");
  write(fixture.root / "include/vix/private.hpp", "private header\n");
  const auto projected = n::project_native_public_headers(target, fixture.root);
  require(projected.valid() && projected.files.size() == 2 && projected.files[0].includePath == "vix/api.h" &&
      projected.files[0].source == fixture.root / "include/vix/api.h", "projection expanded an include tree or lost its declared paths");
  const auto relative = n::project_native_public_headers(target, fs::relative(fixture.root, fs::current_path()));
  require(relative.valid() && relative.files.front().source.is_absolute(),
      "public header projection retained a caller-cwd-dependent source path");
  fs::remove(fixture.root / "include/vix/api.h");
  require(!n::project_native_public_headers(target, fixture.root).valid(), "missing declared public header was ignored");
  require(n::validate_native_build_paths(*parsed.value, fixture.root, nullptr,
      n::ConditionalInputAvailability::deferred_to_native_plan).valid(),
      "an unavailable publication inventory blocked deferred build selection");
  require(!n::validate_native_build_paths(*parsed.value, fixture.root).valid(),
      "default availability admission silently deferred public headers");
  const auto publication = n::validate_native_project_paths(*parsed.value, fixture.root, true, nullptr,
      n::ConditionalInputAvailability::deferred_to_native_plan);
  require(!publication.valid() && publication.issues.front().subject == "api.public-headers.files" &&
      publication.issues.front().message == "public header file does not exist",
      "deferred build availability weakened strict publication admission");
  write(fixture.root / ".vix/private.hpp", "private build state\n");
  auto state = target; state.publicHeaders = {{".vix", {"private.hpp"}}};
  require(!n::project_native_public_headers(state, fixture.root).valid(), "public metadata exposed private Vix build state");
  model = *parsed.value; model.targets.front() = state;
  require(!n::validate_native_build_paths(model, fixture.root, nullptr,
      n::ConditionalInputAvailability::deferred_to_native_plan).valid(),
      "deferred public headers exposed private build state");
#ifndef _WIN32
  Fixture outside;
  write(outside.root / "api.h", "outside\n");
  fs::create_symlink(outside.root / "api.h", fixture.root / "include/vix/api.h");
  require(!n::project_native_public_headers(target, fixture.root).valid(), "public header followed a source alias outside its owner");
  require(!n::validate_native_build_paths(*parsed.value, fixture.root, nullptr,
      n::ConditionalInputAvailability::deferred_to_native_plan).valid(),
      "deferred public header containment followed an escaping alias");
#endif
  const auto standalone = n::parse_native_manifest_text("format=1\n[project]\nname='legacy'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n");
  require(standalone.valid(), "legacy manifests lost compatibility");
  const auto legacyHeaders = n::parse_native_manifest_text("format=1\n[project]\nname='legacy'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n"
      "[[targets.public-headers]]\nroot='include'\nfiles=['api.h']\n");
  require(!legacyHeaders.valid() && legacyHeaders.issues.front().fieldPath.find("public-headers") != std::string::npos,
      "format 1 parsing silently accepted a format 2 publication declaration");
  std::cout << "Explicit public header declaration, admission and independent projection: PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
