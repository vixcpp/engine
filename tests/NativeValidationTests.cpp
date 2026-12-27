#include <vix/engine/NativeValidation.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>

using namespace vix::engine::native;
bool has(const ProjectValidationResult &result, ProjectValidationCode code)
{
  return std::any_of(result.issues.begin(), result.issues.end(),
      [code](const auto &issue) { return issue.code == code; });
}
int main()
{
  NativeProject project;
  project.name = "consumer";
  NativeTarget target;
  target.name = "app";
  target.sources = {"src/main.cpp"};
  project.targets.push_back(target);
  assert(validate_native_project(project).valid());
  project.targets.front().sources = {std::string{"src/main.cpp\0ignored", 20}};
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_path));
  project.targets.front() = target;
  project.format = 3;
  assert(has(validate_native_project(project), ProjectValidationCode::unsupported_format));
  project.format = 1;
  project.cStandard = CStandard::c17;
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_c_standard));
  project.format = 2;
  assert(validate_native_project(project).valid());
  project.targets.front().language = static_cast<NativeLanguage>(99);
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_language));
  project.targets.front().language.reset();
  project.cStandard = static_cast<CStandard>(99);
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_c_standard));
  project.cStandard.reset();
  project.format = 1;
  project.targets.front().sources = {"../outside.cpp"};
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_path));
  project.targets.front().sources = {"src/main.cpp", "src/./main.cpp"};
  assert(has(validate_native_project(project), ProjectValidationCode::duplicate_source));
  project.targets.front() = target;
  project.targets.front().definitions = {{UsageVisibility::private_, {"-DBAD=1"}}};
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_compile_definition));
  project.targets.front() = target;
  project.targets.front().uses = {{UsageVisibility::private_, "missing"}};
  assert(has(validate_native_project(project), ProjectValidationCode::unknown_target));
  project.targets.front().uses = {{UsageVisibility::private_, "app"}};
  assert(has(validate_native_project(project), ProjectValidationCode::target_cycle));
  project.targets.front() = target;
  project.tests = {{"unit", "missing"}};
  assert(has(validate_native_project(project), ProjectValidationCode::invalid_test));
  project.tests.clear();

  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / ("vix-validation-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "src");
  assert(!validate_native_project_paths(project, root).valid());
  std::ofstream(root / "src/main.cpp") << "int main() {}\n";
  assert(validate_native_project_paths(project, root).valid());
  fs::remove_all(root);

  project.targets.resize(10000);
  for (std::size_t i = 0; i < project.targets.size(); ++i)
  {
    auto &node = project.targets[i];
    node.name = std::to_string(i);
    node.kind = TargetKind::static_library;
    node.sources = {"source.cpp"};
    node.uses.clear();
    if (i) node.uses = {{UsageVisibility::public_, std::to_string(i - 1)}};
  }
  assert(validate_native_project(project).valid());
  project.targets.front().uses = {{UsageVisibility::public_, "9999"}};
  assert(has(validate_native_project(project), ProjectValidationCode::target_cycle));
}
