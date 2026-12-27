#include <vix/engine/NativeTargetResolution.hpp>
#include <algorithm>
#include <cassert>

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
}
