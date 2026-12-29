#ifndef VIX_ENGINE_WINDOWS_NAMESPACE_HPP
#define VIX_ENGINE_WINDOWS_NAMESPACE_HPP
#ifdef _WIN32
#include "WindowsInputFile.hpp"
#include <vix/engine/ContentHash.hpp>
#include <cstring>
#include <vector>

namespace vix::engine::detail
{
  // Windows security observations are bounded, read-only and local. They do
  // not enable privileges, impersonate a caller, or claim an ACL is a complete
  // description of filesystem/provider behavior. Actual lookup access is also
  // tested below, and unknown observations fail closed.
  struct WindowsSecurityBuffer
  {
    std::vector<std::uint64_t> storage;
    DWORD bytes{0};
    explicit WindowsSecurityBuffer(DWORD size) : storage((size + 7u) / 8u), bytes(size) {}
    void *data() { return storage.data(); }
    bool contains(const void *pointer, std::size_t count) const
    {
      const auto start = reinterpret_cast<std::uintptr_t>(storage.data());
      const auto address = reinterpret_cast<std::uintptr_t>(pointer);
      return address >= start && address - start <= bytes && count <= bytes - (address - start);
    }
    template<class T> const T *get() const
    { return sizeof(T) <= bytes ? reinterpret_cast<const T *>(storage.data()) : nullptr; }
  };
  inline std::optional<WindowsSecurityBuffer> windows_token_information(HANDLE token, TOKEN_INFORMATION_CLASS kind)
  {
    DWORD bytes = 0;
    if (GetTokenInformation(token, kind, nullptr, 0, &bytes) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        bytes == 0 || bytes > 65536) return std::nullopt;
    WindowsSecurityBuffer buffer{bytes}; DWORD actual = 0;
    if (!GetTokenInformation(token, kind, buffer.data(), bytes, &actual) || actual == 0 || actual > bytes) return std::nullopt;
    buffer.bytes = actual; return buffer;
  }
  inline void windows_security_integer(std::string &material, std::uint64_t value)
  { material += std::to_string(value); material.push_back(':'); }
  inline bool windows_security_sid(std::string &material, const WindowsSecurityBuffer &buffer, PSID sid)
  {
    if (!buffer.contains(sid, 8)) return false;
    const auto *raw = static_cast<const unsigned char *>(sid);
    const auto bytes = 8u + 4u * raw[1];
    if (raw[1] > SID_MAX_SUB_AUTHORITIES || !buffer.contains(sid, bytes) || !IsValidSid(sid) || GetLengthSid(sid) != bytes)
      return false;
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned index = 0; index < bytes; ++index)
    { material.push_back(hex[raw[index] >> 4u]); material.push_back(hex[raw[index] & 15u]); }
    material.push_back(':'); return true;
  }
  inline std::optional<std::string> windows_namespace_access_identity()
  {
    HANDLE thread = nullptr;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &thread))
    { CloseHandle(thread); return std::nullopt; }
    if (GetLastError() != ERROR_NO_TOKEN) return std::nullopt;
    // CreateProcess uses the primary process token, not a thread impersonation
    // token. Do not certify namespace observations made under a different one.
    HANDLE primary = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &primary)) return std::nullopt;
    WindowsInputHandle owner{primary};
    const auto before = windows_token_information(primary, TokenStatistics);
    if (!before || !before->get<TOKEN_STATISTICS>()) return std::nullopt;
    const auto initial = *before->get<TOKEN_STATISTICS>();
    if (initial.TokenType != TokenPrimary) return std::nullopt;
    std::string material{"lookup-access-v1:windows-primary:"};
    for (const auto kind : {TokenUser, TokenIntegrityLevel})
    {
      const auto data = windows_token_information(primary, kind);
      const auto *entry = data ? data->get<SID_AND_ATTRIBUTES>() : nullptr;
      if (!entry || !windows_security_sid(material, *data, entry->Sid)) return std::nullopt;
      windows_security_integer(material, entry->Attributes);
    }
    for (const auto kind : {TokenGroups, TokenRestrictedSids})
    {
      const auto data = windows_token_information(primary, kind);
      if (!data || data->bytes < offsetof(TOKEN_GROUPS, Groups)) return std::nullopt;
      DWORD count = 0; std::memcpy(&count, data->storage.data(), sizeof(count));
      if (count > (data->bytes - offsetof(TOKEN_GROUPS, Groups)) / sizeof(SID_AND_ATTRIBUTES)) return std::nullopt;
      windows_security_integer(material, count);
      const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(data->storage.data());
      for (DWORD index = 0; index < count; ++index)
      {
        if (!windows_security_sid(material, *data, groups->Groups[index].Sid)) return std::nullopt;
        windows_security_integer(material, groups->Groups[index].Attributes);
      }
    }
    const auto privileges = windows_token_information(primary, TokenPrivileges);
    if (!privileges || privileges->bytes < offsetof(TOKEN_PRIVILEGES, Privileges)) return std::nullopt;
    DWORD count = 0; std::memcpy(&count, privileges->storage.data(), sizeof(count));
    if (count > (privileges->bytes - offsetof(TOKEN_PRIVILEGES, Privileges)) / sizeof(LUID_AND_ATTRIBUTES)) return std::nullopt;
    windows_security_integer(material, count);
    const auto *list = reinterpret_cast<const TOKEN_PRIVILEGES *>(privileges->storage.data());
    for (DWORD index = 0; index < count; ++index)
    {
      const auto &entry = list->Privileges[index];
      windows_security_integer(material, entry.Luid.LowPart);
      windows_security_integer(material, static_cast<std::uint32_t>(entry.Luid.HighPart));
      windows_security_integer(material, entry.Attributes);
    }
    for (const auto kind : {TokenElevationType, TokenSessionId, TokenVirtualizationAllowed, TokenVirtualizationEnabled,
                            TokenUIAccess, TokenIsAppContainer})
    {
      const auto data = windows_token_information(primary, kind);
      const auto *value = data ? data->get<DWORD>() : nullptr;
      if (!value || (kind == TokenIsAppContainer && *value != 0)) return std::nullopt;
      windows_security_integer(material, *value);
    }
    const auto after = windows_token_information(primary, TokenStatistics);
    const auto *final = after ? after->get<TOKEN_STATISTICS>() : nullptr;
    if (!final || initial.TokenId.LowPart != final->TokenId.LowPart || initial.TokenId.HighPart != final->TokenId.HighPart ||
        initial.ModifiedId.LowPart != final->ModifiedId.LowPart || initial.ModifiedId.HighPart != final->ModifiedId.HighPart)
      return std::nullopt;
    return "lookup-access-v1:windows:" + sha256_hex(material);
  }
  inline std::optional<std::string> windows_namespace_entry_identity(const std::filesystem::path &path)
  {
    const auto before = observe_windows_input(path, false);
    if (!before) return std::nullopt;
    if (!before->link.exists) return "lookup-entry-v1:windows:missing";
    const auto &facts = before->target;
    const auto raw = CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return std::nullopt;
    WindowsInputHandle handle{raw};
    const auto actualFacts = windows_input_facts(raw);
    if (!actualFacts || !windows_input_facts_match(facts, *actualFacts)) return std::nullopt;
    constexpr SECURITY_INFORMATION requested = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD bytes = 0;
    if (GetKernelObjectSecurity(raw, requested, nullptr, 0, &bytes) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        bytes == 0 || bytes > 65536) return std::nullopt;
    WindowsSecurityBuffer descriptor{bytes}; DWORD actual = 0;
    if (!GetKernelObjectSecurity(raw, requested, descriptor.data(), bytes, &actual) || actual == 0 || actual > bytes ||
        !IsValidSecurityDescriptor(descriptor.data()) || GetSecurityDescriptorLength(descriptor.data()) != actual)
      return std::nullopt;
    const auto readable = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    const auto accessError = GetLastError();
    if (readable != INVALID_HANDLE_VALUE) CloseHandle(readable);
    else if (accessError != ERROR_ACCESS_DENIED && accessError != ERROR_SHARING_VIOLATION) return std::nullopt;
    const auto after = observe_windows_input(path, false);
    if (!after || before->link != after->link || before->target != after->target) return std::nullopt;
    const auto security = sha256_hex(std::string_view{reinterpret_cast<const char *>(descriptor.storage.data()), actual});
    return std::string{"lookup-entry-v1:windows:"} + (readable == INVALID_HANDLE_VALUE ? "unreadable:" : "readable:") +
        std::to_string(facts.attributes) + ':' + security;
  }
}
#endif
#endif
