#ifndef VIX_ENGINE_APPLE_TEXT_STUB_HPP
#define VIX_ENGINE_APPLE_TEXT_STUB_HPP

#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  struct AppleTextStubReexports
  {
    std::vector<std::string> targets, libraries;
  };
  struct AppleTextStubDocument
  {
    std::string installName;
    std::vector<std::string> targets;
    std::vector<AppleTextStubReexports> reexports;
  };
  struct AppleTextStub
  {
    std::vector<AppleTextStubDocument> documents;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !documents.empty(); }
  };
  // Bounded dependency metadata for declarative TBD v4 YAML and v5 JSON emitted
  // by SDK tools. No filesystem access, symbol interpretation or YAML execution.
  // Aliases, arbitrary tags, flow maps and unsupported schema extensions fail
  // explicitly. The selected linker remains responsible for symbol semantics.
  // Limits: 4 MiB, 128 documents, 65,536 fields, 262,144 scalar values,
  // 64 targets/document, 256 reexport groups/document, 256 libraries/group.
  // JSON additionally limits nesting to 16 and rejects duplicate mapping keys.
  [[nodiscard]] AppleTextStub parse_apple_text_stub(std::string_view bytes);
  // JSON v5 reader used by the common format dispatch. Shares the semantic
  // dependency model; no independent file lookup or runtime policy.
  [[nodiscard]] AppleTextStub parse_apple_json_text_stub(std::string_view bytes);
}
#endif
