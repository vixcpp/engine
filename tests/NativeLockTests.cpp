#include <vix/engine/NativeBuildLock.hpp>
#include "../src/ArtifactDirectoryLock.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main() try
{
  namespace n = vix::engine::native;
  using namespace std::chrono_literals;
  n::detail::CompilerToolQueryDirectory root;
  require(!root.path.empty(), "cannot claim isolated lock fixture");
  {
    n::NativeBuildLock first(root.path);
    require(first.valid(), "native transaction lock is unavailable on this host");
    std::atomic<bool> cancel{false};
    std::promise<void> started;
    auto ready = started.get_future();
    auto contender = std::async(std::launch::async, [&] {
      started.set_value();
      n::NativeBuildLock second(root.path, &cancel);
      return !second.valid() && second.cancelled();
    });
    ready.get();
    require(contender.wait_for(40ms) == std::future_status::timeout,
        "a second transaction acquired an already owned native root");
    cancel.store(true);
    require(contender.wait_for(2s) == std::future_status::ready && contender.get(),
        "waiting native lock did not preserve cancellation");
  }
  n::NativeBuildLock next(root.path);
  require(next.valid(), "native transaction lock was not released");
  {
    using Lock = vix::engine::detail::ArtifactDirectoryLock;
    auto first = std::make_unique<Lock>(root.path);
    require(first->valid(), "artifact publication lock is unavailable on this host");
    auto contender = std::async(std::launch::async, [&] { Lock second(root.path); return second.valid(); });
    const bool exclusive = contender.wait_for(40ms) == std::future_status::timeout;
    first.reset();
    require(exclusive, "artifact directory permitted simultaneous publication ownership");
    require(contender.wait_for(2s) == std::future_status::ready && contender.get(),
        "artifact publication lock was not released");
  }
  std::cout << "Native transaction and artifact publication locks passed\n";
  return 0;
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
