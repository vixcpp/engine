#include <vix/engine/NativeTargetResolution.hpp>

#include <map>
#include <utility>

namespace vix::engine::native
{
  TargetSelection resolve_target_closure(const std::vector<NativeTarget> &targets,
      const std::vector<std::string> &roots)
  {
    TargetSelection result;
    std::map<std::string, const NativeTarget *> byName;
    for (const auto &target : targets)
      if (!byName.emplace(target.name, &target).second)
        result.issues.push_back("duplicate native target identity: " + target.name);
    if (!result.valid()) return result;

    auto pending = roots;
    while (!pending.empty())
    {
      auto name = std::move(pending.back());
      pending.pop_back();
      if (!result.selected.insert(name).second) continue;
      const auto found = byName.find(name);
      if (found == byName.end())
      {
        result.issues.push_back("native target dependency is missing: " + name);
        continue;
      }
      for (const auto &use : found->second->uses) pending.push_back(use.target);
    }
    if (!result.valid()) return result;

    std::map<std::string, std::set<std::string>> consumers;
    std::map<std::string, std::size_t> remaining;
    std::set<std::string> ready;
    for (const auto &name : result.selected)
    {
      std::set<std::string> dependencies;
      for (const auto &use : byName.at(name)->uses) dependencies.insert(use.target);
      remaining[name] = dependencies.size();
      if (dependencies.empty()) ready.insert(name);
      for (const auto &dependency : dependencies) consumers[dependency].insert(name);
    }
    while (!ready.empty())
    {
      auto name = *ready.begin();
      ready.erase(ready.begin());
      result.dependencyOrder.push_back(name);
      for (const auto &consumer : consumers[name])
        if (--remaining.at(consumer) == 0) ready.insert(consumer);
    }
    if (result.dependencyOrder.size() != result.selected.size())
      result.issues.emplace_back("native target dependency graph is cyclic");
    return result;
  }
  TargetSelection resolve_targets(const std::vector<NativeTarget> &targets,
      const std::optional<std::string> &requested,
      const std::set<std::string> &defaultTargets)
  {
    std::vector<std::string> roots;
    if (requested) roots.push_back(*requested);
    else
      for (const auto &target : targets)
        if (target.kind != TargetKind::interface_library &&
            (defaultTargets.empty() || defaultTargets.contains(target.name)))
          roots.push_back(target.name);
    auto result = resolve_target_closure(targets, roots);
    if (result.valid() && result.selected.empty())
      result.issues.emplace_back("native project has no buildable targets");
    return result;
  }

}
