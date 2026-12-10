#ifndef VIX_ENGINE_INTERRUPTION_SCOPE_HPP
#define VIX_ENGINE_INTERRUPTION_SCOPE_HPP
#include <atomic>
#include <csignal>
#include <mutex>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#endif
namespace vix::engine::process::detail
{
  // Explicitly opted-in CLI supervision only. Concurrent signal owners are
  // rejected; ordinary Engine callers never change process signal policy.
  inline std::mutex signalOwner;
  inline std::atomic<int> observedSignal{0};
  static_assert(std::atomic<int>::is_always_lock_free);
#ifdef _WIN32
  inline BOOL WINAPI observe_console(DWORD event)
  {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT)
      return FALSE;
    observedSignal.store(event == CTRL_CLOSE_EVENT ? SIGTERM : SIGINT);
    return TRUE;
  }
#else
  inline void observe_signal(int number)
  {
    observedSignal.store(number);
  }
#endif
  class SignalScope
  {
    std::unique_lock<std::mutex> lock_;
    bool enabled_{false};
    bool valid_{true};
#ifdef _WIN32
    bool installed_{false};
#else
    struct sigaction previous_[3]{};
    int installed_{0};
    static constexpr int signals_[3]{SIGINT, SIGTERM, SIGHUP};
#endif
  public:
    explicit SignalScope(bool enabled) : enabled_(enabled)
    {
      if (!enabled)
        return;
      lock_ = std::unique_lock<std::mutex>(signalOwner, std::try_to_lock);
      if (!lock_.owns_lock())
      {
        valid_ = false;
        return;
      }
      observedSignal.store(0);
#ifdef _WIN32
      installed_ = SetConsoleCtrlHandler(observe_console, TRUE) != 0;
      valid_ = installed_;
#else
      struct sigaction action
      {
      };
      action.sa_handler = observe_signal;
      sigemptyset(&action.sa_mask);
      for (int signal : signals_)
      {
        if (sigaction(signal, &action, &previous_[installed_]) != 0)
        {
          valid_ = false;
          break;
        }
        ++installed_;
      }
#endif
    }
    ~SignalScope()
    {
#ifdef _WIN32
      if (installed_)
        SetConsoleCtrlHandler(observe_console, FALSE);
#else
      for (int i = 0; i < installed_; ++i)
        sigaction(signals_[i], &previous_[i], nullptr);
#endif
    }
    bool valid() const
    {
      return valid_;
    }
    int signal() const
    {
      return enabled_ && valid_ ? observedSignal.load() : 0;
    }
  };
} // namespace vix::engine::process::detail

namespace vix::engine
{
  // Share the Engine's signal ownership with CLI work that precedes task
  // execution, such as waiting for a native build transaction lock.
  using InterruptionScope = process::detail::SignalScope;
}
#endif
