#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <chrono>
#include <optional>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
namespace vix::engine::native
{
  struct NativeBuildLock::Impl
  {
    bool acquired{false};
    bool interrupted{false};
#if defined(_WIN32)
    HANDLE handle{nullptr};
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
    int descriptor{-1};
#endif
    Impl(const std::filesystem::path &root, const std::atomic<bool> *stop,
         const InterruptionScope *signals, bool ownSignals)
    {
      const auto stopped = [&] { return (stop && stop->load()) || (signals && signals->signal()); };
      if (stopped()) { interrupted = true; return; }
      std::error_code error;
      const auto directory = native_build_state_root(root);
      std::filesystem::create_directories(directory, error);
      if (error) return;
#if defined(_WIN32)
      const auto lockPath = directory / ".native-build-lock";
      handle = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE,
          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (handle == INVALID_HANDLE_VALUE) { handle = nullptr; return; }
      BY_HANDLE_FILE_INFORMATION information{};
      if (!GetFileInformationByHandle(handle, &information) ||
          (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return;
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
      descriptor = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
      if (descriptor < 0) return;
#else
      (void)ownSignals;
      return;
#endif
      std::optional<InterruptionScope> waitingSignals;
      for (;;)
      {
        if (stopped() || (waitingSignals && waitingSignals->signal()))
        { interrupted = true; return; }
#if defined(_WIN32)
        OVERLAPPED overlap{};
        if (LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
            0, 1, 0, &overlap)) acquired = true;
        else if (GetLastError() != ERROR_LOCK_VIOLATION) return;
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
        if (::flock(descriptor, LOCK_EX | LOCK_NB) == 0) acquired = true;
        else if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) return;
#endif
        if (acquired)
        {
          interrupted = stopped() || (waitingSignals && waitingSignals->signal());
          return;
        }
        if (ownSignals && !signals && !waitingSignals)
        {
          waitingSignals.emplace(true);
          if (!waitingSignals->valid()) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
    ~Impl()
    {
#if defined(_WIN32)
      if (handle)
      {
        OVERLAPPED overlap{};
        if (acquired) (void)UnlockFileEx(handle, 0, 1, 0, &overlap);
        CloseHandle(handle);
      }
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(__wasi__)
      if (descriptor >= 0) { if (acquired) (void)::flock(descriptor, LOCK_UN); (void)::close(descriptor); }
#endif
    }
  };
  NativeBuildLock::NativeBuildLock(const std::filesystem::path &root, const std::atomic<bool> *stop,
      const InterruptionScope *signals, bool observeInterruptsWhileWaiting)
    : impl_(std::make_unique<Impl>(root, stop, signals, observeInterruptsWhileWaiting)) {}
  NativeBuildLock::~NativeBuildLock() = default;
  bool NativeBuildLock::valid() const noexcept { return impl_->acquired && !impl_->interrupted; }
  bool NativeBuildLock::cancelled() const noexcept { return impl_->interrupted; }
}
