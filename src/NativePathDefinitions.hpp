#ifndef VIX_ENGINE_NATIVE_PATH_DEFINITIONS_HPP
#define VIX_ENGINE_NATIVE_PATH_DEFINITIONS_HPP
#include <vix/engine/NativeBuildGraph.hpp>
#include <algorithm>
#include <map>
#include <string_view>
namespace vix::engine::native::detail
{
  class NativeArtifactTargetBindings
  {
    const std::vector<ResolvedNativeTarget> &graph_;
    std::map<std::string, const ResolvedNativeTarget *> targets_;
    bool indexed_{false};
  public:
    explicit NativeArtifactTargetBindings(const std::vector<ResolvedNativeTarget> &graph) : graph_(graph) {}
    bool apply(const ResolvedNativeTarget &owner, NativeTarget &adapted, std::vector<std::string> &issues)
    {
      const auto referenceCount = static_cast<std::size_t>(std::count_if(owner.target.pathDefinitions.begin(), owner.target.pathDefinitions.end(),
          [](const auto &reference) { return !reference.target.empty(); })) + owner.target.artifactUses.size();
      if (owner.resolvedArtifactTargets.size() != referenceCount)
      { issues.push_back("artifact requirements need complete source-provider target bindings: " + owner.buildName); return false; }
      if (!referenceCount) return true;
      if (!indexed_)
      {
        for (const auto &entry : graph_)
          if (!targets_.emplace(entry.buildName, &entry).second)
          { issues.push_back("duplicate native artifact reference target identity"); return false; }
        indexed_ = true;
      }
      std::size_t binding = 0;
      for (std::size_t index = 0; index < owner.target.pathDefinitions.size(); ++index)
      {
        const auto &reference = owner.target.pathDefinitions[index];
        if (reference.target.empty()) continue;
        const auto found = targets_.find(owner.resolvedArtifactTargets[binding++]);
        if (found == targets_.end() || found->second->sourceRoot != owner.sourceRoot ||
            found->second->packageNodeId != owner.packageNodeId || found->second->localName != reference.target ||
            found->second->target.kind == TargetKind::interface_library)
        { issues.push_back("artifact definition binding does not match its declared source owner and target: " + owner.buildName + "." + reference.name); return false; }
        adapted.pathDefinitions[index].target = found->first;
      }
      for (std::size_t index = 0; index < owner.target.artifactUses.size(); ++index)
      {
        const auto &reference = owner.target.artifactUses[index];
        const auto found = targets_.find(owner.resolvedArtifactTargets[binding++]);
        if (found == targets_.end() || found->second->sourceRoot != owner.sourceRoot ||
            found->second->packageNodeId != owner.packageNodeId || found->second->localName != reference.target ||
            found->second->target.kind == TargetKind::interface_library)
        { issues.push_back("artifact use binding does not match its source owner and producer: " + owner.buildName); return false; }
        adapted.artifactUses[index].target = found->first;
      }
      return true;
    }
  };

  inline std::string native_path_literal(const std::filesystem::path &path)
  {
    // Fixed-width octal escapes preserve UTF-8 bytes, adjacent digits and C
    // trigraphs independently of the compiler's source execution character set.
    const auto bytes = path.generic_u8string();
    std::string literal{"\""};
    for (const auto value : bytes)
    {
      const auto byte = static_cast<unsigned char>(value);
      if (byte == '"' || byte == '\\') { literal.push_back('\\'); literal.push_back(static_cast<char>(byte)); }
      else if (byte < 32 || byte >= 127 || byte == '?')
      {
        literal.push_back('\\'); literal.push_back(static_cast<char>('0' + (byte >> 6)));
        literal.push_back(static_cast<char>('0' + ((byte >> 3) & 7))); literal.push_back(static_cast<char>('0' + (byte & 7)));
      }
      else literal.push_back(static_cast<char>(byte));
    }
    literal.push_back('"'); return literal;
  }
}
#endif
