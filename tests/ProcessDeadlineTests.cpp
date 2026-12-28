#include <vix/engine/Process.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif

namespace p = vix::engine::process;
using namespace std::chrono_literals;
namespace
{
  void require(bool condition, const char *message)
  {
    if (!condition) { std::cerr << message << '\n'; std::abort(); }
  }
}
int main(int argc, char **argv)
{
#ifdef _WIN32
  require(_setmode(_fileno(stdout), _O_BINARY) != -1, "cannot select binary stdout for byte-exact evidence");
#endif
  if (argc == 2 && std::string{argv[1]} == "wait")
  {
    std::cout << "TIME_LIMIT_READY\n" << std::flush;
    std::this_thread::sleep_for(30s);
    return 0;
  }
  if (argc == 2 && std::string{argv[1]} == "fast")
  { std::cout << "completed\n"; return 0; }
  const auto self = std::filesystem::absolute(argv[0]).string();
  p::Command waiting;
  waiting.argv = {self, "wait"};
  for (const bool inherited : {false, true})
  {
    p::ObservationOptions options;
    options.ownProcessGroup = true;
    options.inheritOutput = inherited;
    options.timeout = 2s;
    const auto start = std::chrono::steady_clock::now();
    const auto observed = p::observe(waiting, options);
    require(std::chrono::steady_clock::now() - start < 10s, "time limit did not retire the child");
    require(observed.started && observed.processId != 0 && observed.interrupted && observed.timedOut,
        "time limit lost its observed retirement cause");
    require(!observed.captureComplete && observed.errorMessage.empty(),
        "time-limited output must retain the existing partial-capture contract");
    if (!inherited)
      require(observed.stdoutEvidence == "TIME_LIMIT_READY\n", "child did not reach its blocking operation");
  }
  p::Command fast;
  fast.argv = {self, "fast"};
  p::ObservationOptions unowned;
  unowned.retireDescendantsOnExit = true;
  const auto unownedResult = p::observe(fast, unowned);
  require(!unownedResult.started && unownedResult.errorMessage.find("owned process") != std::string::npos,
      "strict completion policy accepted an unowned process lifetime");
  p::ObservationOptions finite;
  finite.ownProcessGroup = true; finite.retireDescendantsOnExit = true; finite.timeout = 2s;
  const auto completedScope = p::observe(fast, finite);
  require(completedScope.started && completedScope.exitCode == 0 && completedScope.evidenceComplete &&
      completedScope.captureComplete && !completedScope.interrupted,
      "strict process completion rejected a fully retired successful command");
  for (const auto timeout : {0ms, std::chrono::milliseconds::max()})
  {
    p::ObservationOptions options;
    options.timeout = timeout;
    const auto observed = p::observe(fast, options);
    require(observed.started && observed.exitCode == 0 && !observed.interrupted && !observed.timedOut &&
        observed.captureComplete && observed.evidenceComplete && observed.stdoutEvidence == "completed\n",
        "unlimited or very large time limit changed a completed process");
  }
  p::ObservationOptions invalid;
  invalid.timeout = -1ms;
  const auto rejected = p::observe(fast, invalid);
  require(!rejected.started && !rejected.timedOut && rejected.errorMessage.find("negative") != std::string::npos,
      "negative time limit must fail before starting a child");
  std::atomic<bool> stop{true};
  p::ObservationOptions cancelled;
  cancelled.ownProcessGroup = true;
  cancelled.stopRequested = &stop;
  cancelled.timeout = 2s;
  const auto observed = p::observe(waiting, cancelled);
  require(observed.started && observed.interrupted && !observed.timedOut,
      "external cancellation was mislabeled as expiration");
}
