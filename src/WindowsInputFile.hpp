#ifndef VIX_ENGINE_WINDOWS_INPUT_FILE_HPP
#define VIX_ENGINE_WINDOWS_INPUT_FILE_HPP
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include "WindowsUsnRecord.hpp"
#include "WindowsReparseRecord.hpp"
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <istream>
#include <iterator>
#include <memory>
#include <optional>
#include <streambuf>
#include <string>
#include <utility>

namespace vix::engine::detail
{
  struct WindowsInputHandle
  {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit WindowsInputHandle(HANDLE handle) noexcept : value(handle) {}
    ~WindowsInputHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    WindowsInputHandle(const WindowsInputHandle &) = delete;
    WindowsInputHandle &operator=(const WindowsInputHandle &) = delete;
  };
  struct WindowsInputFacts
  {
    bool exists{false}, directory{false}, reparse{false};
    std::array<std::uint8_t, 16> fileId{};
    std::uint64_t volume{0}, size{0};
    std::int64_t modified{0}, changed{0}, created{0};
    std::uint32_t attributes{0}, tag{0}, links{0};
    // Optional additional change evidence. A journal may be unavailable and
    // repeated writes can coalesce; a USN never substitutes for a read lease.
    std::optional<std::uint64_t> usn;
    std::string reparseLookupIdentity;
    bool operator==(const WindowsInputFacts &) const = default;
  };
  inline bool windows_missing_input(DWORD error) noexcept
  { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }
  inline bool windows_input_facts_match(WindowsInputFacts left, WindowsInputFacts right)
  {
    // A metadata-only handle may not be authorized to query a change journal.
    // Compare every fact actually available from both handles, then retain the
    // stronger observation from the content lease. Never invent a zero USN.
    if (!left.usn || !right.usn) { left.usn.reset(); right.usn.reset(); }
    return left == right;
  }
  inline std::optional<WindowsInputFacts> windows_input_facts(HANDLE handle)
  {
#if defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0602
    (void)handle;
    return std::nullopt; // This SDK target cannot express a full native file ID.
#else
    if (GetFileType(handle) != FILE_TYPE_DISK) return std::nullopt;
    FILE_ID_INFO identity{}; FILE_BASIC_INFO basic{}; FILE_STANDARD_INFO standard{}; FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &identity, static_cast<DWORD>(sizeof(identity))) ||
        !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, static_cast<DWORD>(sizeof(basic))) ||
        !GetFileInformationByHandleEx(handle, FileStandardInfo, &standard, static_cast<DWORD>(sizeof(standard))) ||
        !GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, static_cast<DWORD>(sizeof(tag))) ||
        standard.DeletePending || standard.EndOfFile.QuadPart < 0) return std::nullopt;
    WindowsInputFacts facts;
    facts.exists = true; facts.directory = standard.Directory != FALSE;
    facts.volume = identity.VolumeSerialNumber;
    std::copy(std::begin(identity.FileId.Identifier), std::end(identity.FileId.Identifier), facts.fileId.begin());
    if (std::all_of(facts.fileId.begin(), facts.fileId.end(), [](auto byte) { return byte == 0; })) return std::nullopt;
    facts.size = static_cast<std::uint64_t>(standard.EndOfFile.QuadPart);
    facts.modified = basic.LastWriteTime.QuadPart; facts.changed = basic.ChangeTime.QuadPart; facts.created = basic.CreationTime.QuadPart;
    facts.attributes = basic.FileAttributes; facts.links = standard.NumberOfLinks; facts.tag = tag.ReparseTag;
    facts.reparse = (facts.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (tag.FileAttributes != basic.FileAttributes) return std::nullopt;
    if (facts.reparse)
    {
      std::array<std::byte, 16384> data{}; DWORD bytes = 0;
      if (!DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, data.data(), static_cast<DWORD>(data.size()), &bytes, nullptr) ||
          bytes > data.size()) return std::nullopt;
      const auto parsed = decode_windows_reparse_record(std::span{data}.first(bytes));
      if (!parsed || parsed->tag != facts.tag) return std::nullopt;
      facts.reparseLookupIdentity = vix::engine::sha256_hex(windows_reparse_lookup_material(*parsed));
    }
    std::array<std::byte, 4096> record{}; DWORD returned = 0;
    if (DeviceIoControl(handle, FSCTL_READ_FILE_USN_DATA, nullptr, 0, record.data(), static_cast<DWORD>(record.size()), &returned, nullptr))
    {
      if (returned > record.size()) return std::nullopt;
      const auto parsed = decode_windows_usn_file_record(std::span{record}.first(returned));
      if (!parsed || !std::equal(parsed->fileId.begin(), parsed->fileId.begin() + (parsed->majorVersion == 2 ? 8 : 16), facts.fileId.begin()))
        return std::nullopt;
      facts.usn = parsed->usn;
    }
    return facts;
#endif
  }
  inline std::shared_ptr<WindowsInputHandle> windows_open_input(const std::filesystem::path &path, bool follow, bool content)
  {
    if (path.empty() || path.native().find(L'\0') != std::wstring::npos)
    { SetLastError(ERROR_INVALID_NAME); return {}; }
    // No inheritable handle and no write sharing for content readers. This
    // refuses an existing writer and prevents in-place changes for the lease's
    // lifetime. Delete sharing preserves atomic replacement by path; callers
    // recheck that path's physical identity before reusing retained bytes.
    const DWORD access = static_cast<DWORD>(content ? GENERIC_READ : FILE_READ_ATTRIBUTES);
    const DWORD sharing = static_cast<DWORD>(content ? FILE_SHARE_READ | FILE_SHARE_DELETE : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    const DWORD flags = static_cast<DWORD>(FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0u : FILE_FLAG_OPEN_REPARSE_POINT));
    // Allocate the owner before acquiring a native resource so an allocation
    // failure cannot leak an open handle. Preserve the actual open error.
    auto owner = std::make_shared<WindowsInputHandle>(INVALID_HANDLE_VALUE);
    owner->value = CreateFileW(path.c_str(), access, sharing, nullptr, OPEN_EXISTING, flags, nullptr);
    if (owner->value == INVALID_HANDLE_VALUE)
    { const auto error = GetLastError(); owner.reset(); SetLastError(error); return {}; }
    return owner;
  }
  struct WindowsInputObservation
  {
    bool present{false};
    WindowsInputFacts link, target;
    std::shared_ptr<WindowsInputHandle> lease;
  };
  inline std::optional<WindowsInputObservation> observe_windows_input(const std::filesystem::path &path, bool content)
  {
    WindowsInputObservation observed;
    const auto link = windows_open_input(path, false, false);
    if (!link) return windows_missing_input(GetLastError()) ? std::optional{observed} : std::nullopt;
    const auto linkFacts = windows_input_facts(link->value); if (!linkFacts) return std::nullopt;
    observed.link = *linkFacts;
    if (linkFacts->reparse && linkFacts->tag != IO_REPARSE_TAG_SYMLINK && linkFacts->tag != IO_REPARSE_TAG_MOUNT_POINT)
      return std::nullopt; // Do not hydrate cloud placeholders or follow unknown providers.
    auto target = linkFacts->reparse ? windows_open_input(path, true, false) : link;
    if (!target) return windows_missing_input(GetLastError()) ? std::optional{observed} : std::nullopt;
    const auto targetFacts = windows_input_facts(target->value); if (!targetFacts || targetFacts->reparse) return std::nullopt;
    observed.target = *targetFacts; observed.present = !targetFacts->directory;
    if (content && observed.present)
    {
      observed.lease = windows_open_input(path, true, true); if (!observed.lease) return std::nullopt;
      const auto locked = windows_input_facts(observed.lease->value);
      if (!locked || !windows_input_facts_match(*locked, *targetFacts)) return std::nullopt;
      observed.target = *locked;
    }
    const auto finalLink = windows_input_facts(link->value);
    if (!finalLink || *finalLink != observed.link) return std::nullopt;
    return observed;
  }
  inline bool same_windows_input(const WindowsInputObservation &left, const WindowsInputObservation &right)
  { return left.present && right.present && left.link == right.link && left.target == right.target; }
  inline std::string windows_input_facts_identity(const WindowsInputFacts &facts)
  {
    std::string result = std::to_string(facts.exists) + ':' + std::to_string(facts.directory) + ':' + std::to_string(facts.reparse) + ':';
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : facts.fileId) { result.push_back(hex[byte >> 4u]); result.push_back(hex[byte & 15u]); }
    return result + ':' + std::to_string(facts.volume) + ':' + std::to_string(facts.size) + ':' + std::to_string(facts.modified) + ':' +
        std::to_string(facts.changed) + ':' + std::to_string(facts.created) + ':' + std::to_string(facts.attributes) + ':' +
        std::to_string(facts.tag) + ':' + std::to_string(facts.links) + ':' + (facts.usn ? std::to_string(*facts.usn) : "unavailable") +
        ':' + (facts.reparse ? facts.reparseLookupIdentity : "none");
  }
  class WindowsInputBuffer : public std::streambuf
  {
    std::shared_ptr<WindowsInputHandle> handle;
    std::array<char, 65536> buffer{};
    int_type underflow() override
    {
      if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
      DWORD count = 0;
      if (!ReadFile(handle->value, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
        throw std::ios_base::failure("cannot read leased Windows input");
      if (count > buffer.size()) throw std::ios_base::failure("Windows input reader exceeded its buffer");
      if (!count) return traits_type::eof();
      setg(buffer.data(), buffer.data(), buffer.data() + count); return traits_type::to_int_type(*gptr());
    }
  public:
    explicit WindowsInputBuffer(std::shared_ptr<WindowsInputHandle> source) : handle(std::move(source))
    {
      LARGE_INTEGER offset{};
      if (!handle || !SetFilePointerEx(handle->value, offset, nullptr, FILE_BEGIN))
        throw std::ios_base::failure("cannot rewind leased Windows input");
    }
    WindowsInputBuffer(const WindowsInputBuffer &) = delete;
    WindowsInputBuffer &operator=(const WindowsInputBuffer &) = delete;
  };
  struct WindowsInputStream
  {
    WindowsInputBuffer buffer;
    std::istream stream;
    explicit WindowsInputStream(std::shared_ptr<WindowsInputHandle> source) : buffer(std::move(source)), stream(&buffer) {}
  };
}
#endif
#endif
