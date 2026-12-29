#ifndef VIX_ENGINE_TESTS_ENV_GUARD_HPP
#define VIX_ENGINE_TESTS_ENV_GUARD_HPP

#include <vix/env/Env.hpp>
#include <optional>
#include <stdexcept>
#include <string>


namespace vix::engine::tests
{
  class EnvGuard
  {
  public:
    explicit EnvGuard(const char *name)
        : name_(name)
    {
      if (const auto value = vix::env::get(name))
        oldValue_ = value.value();
    }

    EnvGuard(const EnvGuard &) = delete;
    EnvGuard &operator=(const EnvGuard &) = delete;

    ~EnvGuard()
    {
      if (oldValue_)
        set(*oldValue_);
      else
        unset();
    }

    void set(const std::string &value)
    { if (!vix::env::set(name_, value).ok()) throw std::runtime_error("cannot set test environment variable"); }

    void unset()
    { if (!vix::env::unset(name_).ok()) throw std::runtime_error("cannot unset test environment variable"); }

  private:
    std::string name_;
    std::optional<std::string> oldValue_;
  };
} // namespace vix::engine::tests

#endif
