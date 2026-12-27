#ifndef VIX_ENGINE_NATIVE_BUILD_LOCK_HPP
#define VIX_ENGINE_NATIVE_BUILD_LOCK_HPP
#include <vix/engine/InterruptionScope.hpp>
#include <atomic>
#include <filesystem>
#include <memory>
namespace vix::engine::native
{
  // Cross-process ownership of a project's native planning/publication
  // transaction. Cleaning a context never removes this project's lock root.
  class NativeBuildLock
  {
    struct Impl;
    std::unique_ptr<Impl> impl_;
  public:
    explicit NativeBuildLock(const std::filesystem::path &projectRoot,
        const std::atomic<bool> *stop = nullptr,
        const InterruptionScope *signals = nullptr,
        bool observeInterruptsWhileWaiting = false);
    ~NativeBuildLock();
    NativeBuildLock(const NativeBuildLock &) = delete;
    NativeBuildLock &operator=(const NativeBuildLock &) = delete;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool cancelled() const noexcept;
  };
}
#endif
