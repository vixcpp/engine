#include <vix/engine/NativeTargetResolution.hpp>
#include <algorithm>
#include <cassert>
namespace n = vix::engine::native;

int main()
{
  using namespace vix::engine::native;
  NativeTarget api;
  api.name = "api";
  api.kind = TargetKind::interface_library;
  NativeTarget library;
  library.name = "library";
  library.kind = TargetKind::static_library;
  library.uses = {{UsageVisibility::public_, "api"}};
  NativeTarget app;
  app.name = "app";
  app.uses = {{UsageVisibility::private_, "library"}, {UsageVisibility::private_, "api"}};
  auto result = resolve_targets({app, library, api}, "app");
  assert(result.valid());
  assert((result.dependencyOrder == std::vector<std::string>{"api", "library", "app"}));
  result = resolve_targets({app, library, api}, std::nullopt, {"library"});
  assert(result.valid() && result.selected.size() == 2);
  result = resolve_targets({app, library, api}, "unknown");
  assert(!result.valid() && result.issues.front().find("missing") != std::string::npos);
  assert(!resolve_targets({app, app}).valid());
  auto optional = app;
  optional.name = "optional";
  optional.defaultBuild = false;
  result = resolve_targets({app, library, api, optional});
  assert(result.valid() && !result.selected.contains("optional"));
  result = resolve_targets({app, library, api, optional}, "optional");
  assert(result.valid() && result.selected.contains("optional"));
  NativeProject emptyDefaults;
  emptyDefaults.targets = {optional};
  ResolvedNativeTarget foreign;
  foreign.buildName = "foreign";
  foreign.target = library;
  const auto foreignOnly = native_source_languages(emptyDefaults, {foreign});
  assert(!foreignOnly.valid() && foreignOnly.issues.front().find("no buildable targets") != std::string::npos);
  library.defaultBuild = false;
  result = resolve_targets({app, library, api, optional});
  assert(result.valid() && result.selected.contains("library"));
  result = resolve_targets({app, library, api, optional}, std::nullopt, {"optional"});
  assert(result.valid() && result.selected.contains("optional") && !result.selected.contains("app"));

  api.uses = {{UsageVisibility::interface_, "app"}};
  result = resolve_targets({app, library, api});
  assert(!result.valid() && result.issues.front().find("cyclic") != std::string::npos);

  // Long dependency chains must not consume the C++ call stack.
  std::vector<NativeTarget> chain(10000);
  for (std::size_t i = 0; i < chain.size(); ++i)
  {
    chain[i].name = std::to_string(i);
    if (i) chain[i].uses = {{UsageVisibility::private_, std::to_string(i - 1)}};
  }
  result = resolve_targets(chain, "9999");
  assert(result.valid() && result.dependencyOrder.size() == chain.size());
  assert(result.dependencyOrder.front() == "0");
  n::NativeTarget requirement;
  requirement.name = "interface-only";
  requirement.kind = n::TargetKind::interface_library;
  assert(n::resolve_target_closure({requirement}, {"interface-only"}).valid());
  assert(!n::resolve_targets({requirement}).valid());
  assert(n::resolve_target_closure({requirement}, {}).valid());
  requirement.uses.push_back({n::UsageVisibility::interface_, "absent"});
  const auto incomplete = n::resolve_target_closure({requirement}, {"interface-only"});
  assert(!incomplete.valid() && incomplete.issues.front().find("dependency is missing: absent") != std::string::npos);
}
