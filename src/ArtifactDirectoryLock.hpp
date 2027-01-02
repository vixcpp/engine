#ifndef VIX_ENGINE_ARTIFACT_DIRECTORY_LOCK_HPP
#define VIX_ENGINE_ARTIFACT_DIRECTORY_LOCK_HPP
#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
namespace vix::engine::detail
{
  inline std::string artifact_publication_path_text(const std::filesystem::path &path)
  { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  inline std::string artifact_directory_lock_key(const std::string &value)
  {
    std::uint64_t hash = 1469598103934665603ull;
    for (const char byte : value) { hash ^= static_cast<unsigned char>(byte); hash *= 1099511628211ull; }
    std::ostringstream output; output << std::hex;
    output.width(16); output.fill('0'); output << hash;
    return output.str();
  }
  // Reuse Engine's output-directory lock for atomic cache entry observations.
  // The legacy Windows name is preserved for existing output publishers.
  class ArtifactDirectoryLock
  {
#ifdef _WIN32
    HANDLE handle{nullptr};
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
    int descriptor{-1};
#endif
  public:
    explicit ArtifactDirectoryLock(const std::filesystem::path &directory)
    {
#ifdef _WIN32
      const auto key = artifact_directory_lock_key(artifact_publication_path_text(directory));
      const std::wstring name = L"Local\\VixStandaloneOutput-" + std::wstring(key.begin(), key.end());
      handle = CreateMutexW(nullptr, FALSE, name.c_str());
      const DWORD acquired = handle ? WaitForSingleObject(handle, INFINITE) : WAIT_FAILED;
      if (handle && acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED)
      { CloseHandle(handle); handle = nullptr; }
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
      descriptor = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (descriptor >= 0 && ::flock(descriptor, LOCK_EX) != 0)
      { ::close(descriptor); descriptor = -1; }
#else
      (void)directory;
#endif
    }
    ~ArtifactDirectoryLock()
    {
#ifdef _WIN32
      if (handle) { ReleaseMutex(handle); CloseHandle(handle); }
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
      if (descriptor >= 0) { ::flock(descriptor, LOCK_UN); ::close(descriptor); }
#endif
    }
    ArtifactDirectoryLock(const ArtifactDirectoryLock &) = delete;
    ArtifactDirectoryLock &operator=(const ArtifactDirectoryLock &) = delete;
    [[nodiscard]] bool valid() const noexcept
    {
#ifdef _WIN32
      return handle != nullptr;
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
      return descriptor >= 0;
#else
      return false;
#endif
    }
  };
}
#endif
