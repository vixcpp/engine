#ifndef VIX_ENGINE_NATIVE_PUBLIC_HEADERS_HPP
#define VIX_ENGINE_NATIVE_PUBLIC_HEADERS_HPP

#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/detail/PortableOutputPath.hpp>
#include <set>
#include <utility>

namespace vix::engine::native
{
  // Validate a borrowed declaration before allocating any projection copy.
  // This is the same bounded semantic admission used by project validation.
  [[nodiscard]] inline ProjectValidationResult validate_native_public_header_declarations(
      const NativeTarget &target, std::int64_t format)
  {
    ProjectValidationResult result;
    if (target.publicHeaders.empty()) return result;
    const auto add = [&](ProjectValidationCode code, std::string subject, std::string message)
    { result.issues.push_back({code, std::move(subject), std::move(message)}); };
    const auto field = target.name + ".public-headers";
    if (format != 2 || target.publicHeaders.size() > 64)
      add(ProjectValidationCode::invalid_path, field, "public headers require format 2 and at most 64 roots");
    else
    {
      std::set<std::string> logicalNames;
      std::size_t namesBytes = 0, entries = 0;
      bool exhausted = false;
      for (const auto &group : target.publicHeaders)
      {
        if (exhausted) break;
        if (group.root.size() > 4096 || (group.root != "." && detail::portable_output_path_issue(group.root)))
          add(ProjectValidationCode::invalid_path, field + ".root", "public header root must be a bounded portable project-relative directory");
        if (group.files.empty() || group.files.size() > 65536)
        { add(ProjectValidationCode::invalid_path, field + ".files", "public header files require a nonempty inventory of at most 65536 entries"); continue; }
        for (const auto &file : group.files)
        {
          if (++entries > 65536 || file.size() > 16u * 1024u * 1024u - namesBytes)
          {
            add(ProjectValidationCode::invalid_path, field + ".files", "public header inventory exceeds its entry or aggregate name-byte budget");
            exhausted = true; break;
          }
          namesBytes += file.size();
          if (file.size() > 4096 || detail::portable_output_path_issue(file))
          { add(ProjectValidationCode::invalid_path, field + ".files", "public header file must be a bounded portable relative include path"); continue; }
          auto folded = file;
          for (auto &ch : folded) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
          if (!logicalNames.insert(std::move(folded)).second)
            add(ProjectValidationCode::invalid_path, field + ".files", "public headers contain duplicate or case-colliding include paths");
        }
      }
    }
    return result;
  }

  struct NativePublicHeaderFile
  {
    std::filesystem::path source;
    std::string includePath;
  };
  struct NativePublicHeaderProjection : ProjectValidationResult
  {
    std::vector<NativePublicHeaderFile> files;
  };

  // Project declared public headers without compiler/process/Registry access.
  // This checks their current source containment and existence. It is not a
  // content identity or publication witness: the publisher must bind its copied
  // bytes and provenance using the ordinary fingerprint/publication contracts.
  [[nodiscard]] inline NativePublicHeaderProjection project_native_public_headers(
      const NativeTarget &target, const std::filesystem::path &sourceRoot, std::int64_t format = 2)
  try
  {
    NativePublicHeaderProjection result;
    if (target.publicHeaders.empty())
    {
      if (format != 1 && format != 2)
        result.issues.push_back({ProjectValidationCode::unsupported_format, "format", "native project format must be 1 or 2"});
      return result;
    }
    result.issues = validate_native_public_header_declarations(target, format).issues;
    if (!result.valid()) return result;
    std::error_code error;
    const auto owner = std::filesystem::absolute(sourceRoot, error);
    if (error)
    {
      result.issues.push_back({ProjectValidationCode::invalid_path, target.name + ".public-headers",
          "public header source root could not be resolved"});
      return result;
    }
    // Use the common project validators, without resolving unrelated source
    // files or dependencies of the owning target.
    NativeProject declarations;
    declarations.format = format;
    declarations.name = "public-header-projection";
    NativeTarget inventory;
    inventory.name = "headers";
    inventory.kind = TargetKind::interface_library;
    inventory.publicHeaders = target.publicHeaders;
    declarations.targets.push_back(std::move(inventory));
    result.issues = validate_native_project_paths(declarations, owner).issues;
    if (!result.valid()) return result;
    const auto path = [](const std::string &text) {
      std::u8string bytes;
      bytes.reserve(text.size());
      for (const char byte : text) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
      return std::filesystem::path{bytes};
    };
    for (const auto &group : target.publicHeaders)
      for (const auto &file : group.files)
        result.files.push_back({owner / path(group.root) / path(file), file});
    return result;
  }
  catch (const std::filesystem::filesystem_error &)
  {
    NativePublicHeaderProjection result;
    result.issues.push_back({ProjectValidationCode::invalid_path, target.name + ".public-headers",
        "public header source path cannot be represented or read safely"});
    return result;
  }
}

#endif
