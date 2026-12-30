/**
 * @file Process.hpp
 *
 * Structured process execution for Vix Engine.
 */
#ifndef VIX_ENGINE_PROCESS_HPP
#define VIX_ENGINE_PROCESS_HPP

#include <filesystem>
#include <optional>
#include <atomic>
#include <cstddef>
#include <chrono>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vix::engine::process
{
  namespace fs = std::filesystem;

  /**
   * @brief Structured command to execute.
   *
   * argv[0] is the executable. Each argv entry is passed as one process
   * argument and is never shell-split by the engine.
   * Windows arguments must be valid UTF-8 without embedded NUL. Engine owns
   * quoting and rejects an encoded command longer than 32766 UTF-16 units
   * (the operating-system limit excludes one terminating NUL here).
   * An executable name must not be prequoted. Native absolute executable paths
   * are supplied explicitly to CreateProcessW; relative calls retain Windows
   * executable search behavior. POSIX arguments retain their byte semantics.
   */
  struct Command
  {
    std::vector<std::string> argv; ///< Executable and arguments
    fs::path workingDirectory;     ///< Optional child working directory

    /**
     * @brief Environment overrides applied to the child process.
     *
     * Values replace existing variables with the same name. They do not mutate
     * the parent process environment.
     */
    // Windows explicit blocks require UTF-8 keys/values without NULs, names
    // without '=' and at most 32767 bytes, and at most 1 Mi UTF-16 code units
    // for the resulting block. Equivalent Unicode names override without locale.
    std::vector<std::pair<std::string, std::string>> environment;

    bool inheritEnvironment{true}; ///< Include the parent environment
    bool mergeStdErr{true};        ///< Capture stderr in stdout order when true

    /**
     * @brief Check whether the command has an executable.
     */
    bool valid() const;
  };

  /**
   * @brief Structured process result.
   */
  struct Result
  {
    bool started{false};        ///< true after the child process starts
    int exitCode{0};            ///< Normalized process exit code
    std::string displayCommand; ///< Human-readable command representation
    std::string output;         ///< Captured stdout and optionally stderr
    std::string errorMessage;   ///< Spawn or setup error, when available
    bool producedOutput{false}; ///< true if output was captured

    /**
     * @brief Check whether the process started and exited successfully.
     */
    bool success() const;
  };

  enum class OutputStream { stdout_stream, stderr_stream };

  // The callback must return promptly and must not throw. false means its
  // destination closed; the provider continues draining the child pipes.
  struct OutputSink
  {
    void *context{nullptr};
    bool (*write)(void *, OutputStream, std::string_view) noexcept{nullptr};
  };

  struct ObservationOptions
  {
    std::size_t retainedBytes{16 * 1024 * 1024};
    OutputSink sink{};
    // Borrowed for the duration of observe(). The caller must keep the flag
    // alive until observe() returns; a true value requests interruption.
    const std::atomic<bool> *stopRequested{nullptr};
    // Optional borrowed cancellation adapter, polled only on the observe caller
    // thread. Must return promptly, must not throw, and outlive observe(). This
    // bridges existing caller cancellation/deadline state without a worker.
    void *stopContext{nullptr};
    bool (*pollStop)(void *) noexcept{nullptr};
    // After the direct child exits, inherited pipes may remain open in a
    // descendant. Retire observation after this grace, marking it incomplete.
    std::chrono::milliseconds postExitDrainGrace{1000};
    // POSIX: own a new process group and retire it on interruption or failed
    // observation. Descendants that deliberately leave it are outside ownership.
    // Windows: an owned job contains the suspended child before execution and
    // retires remaining members when observation ends. Interactive callers leave
    // this disabled to preserve the caller's terminal foreground group.
    bool ownProcessGroup{false};
    // Preserve the caller's output descriptors/console. No output capture or
    // sink callbacks in this mode; stdin already inherits by default.
    bool inheritOutput{false};
    // Opt-in single-owner CLI signal/console supervision. Restores the prior
    // policy on return; concurrent signal-owning observations are rejected.
    bool forwardInterrupts{false};
    // Borrowed until observe returns. Present empty input closes child stdin;
    // absent input preserves inherited stdin. Pumped concurrently with output.
    std::optional<std::string_view> standardInput{};
    // Positive child-running time limit, measured with the steady clock after
    // process creation. Zero is unlimited; negative limits are invalid. Owned
    // descendants use the existing interruption and drain retirement policy.
    std::chrono::milliseconds timeout{0};
    // Opt-in finite task lifetime: retire the owned group/job when its leader
    // exits, then verify retirement before returning complete evidence.
    // Requires ownProcessGroup. Escaped descendants remain outside ownership.
    bool retireDescendantsOnExit{false};
  };

  struct Observation
  {
    bool started{false};
    unsigned long long processId{0};
    int exitCode{127};
    int terminatingSignal{0}; // POSIX only; zero on Windows
    std::string errorMessage;
    std::string stdoutEvidence;
    std::string stderrEvidence;
    std::size_t stdoutBytes{0};
    std::size_t stderrBytes{0};
    bool evidenceComplete{true};
    bool captureComplete{true};
    bool sinkClosed{false};
    bool interrupted{false};
    bool descendantPipeRetained{false};
    bool inputComplete{true};
    bool timedOut{false}; // Retirement was first requested by the time limit.
  };

  // Opt-in stream observation for future CLI routes. Existing execute()
  // retains its established merged-output semantics.
  [[nodiscard]] Observation observe(const Command &command,
                                    ObservationOptions options = {});

  /**
   * @brief Execute a structured command and capture output.
   */
  Result execute(const Command &command);

  /**
   * @brief Normalize a platform raw exit status into a process exit code.
   */
  [[nodiscard]] int normalize_exit_code(int raw) noexcept;

  /**
   * @brief Build a diagnostic-only display command.
   */
  std::string display_command(const Command &command);

} // namespace vix::engine::process

#endif
