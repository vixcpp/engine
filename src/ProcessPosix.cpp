#include <vix/engine/Process.hpp>

#ifndef _WIN32

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/select.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

extern char **environ;

#include "ProcessSignals.hpp"

namespace vix::engine::process
{
  namespace
  {
    // FD_CLOEXEC closes at exec, not at fork. Serialize Engine-owned pipe
    // creation, fork and parent write-end retirement so another child cannot
    // retain an observation's pipe while it prepares to exec. This also
    // closes the non-atomic pipe()/fcntl() gap on hosts without pipe2().
    std::mutex launch_mutex;

#ifdef __APPLE__
    static bool darwin_group_is_quiescent(pid_t group, pid_t reservedLeader = 0) noexcept
    {
      // Darwin can refuse signals to a protected executable even after it is
      // waitable. Keep the leader's PID reserved while proving that every
      // group member is a zombie; permission failure alone is never success.
      try
      {
        int query[]{CTL_KERN, KERN_PROC, KERN_PROC_PGRP, static_cast<int>(group)};
        constexpr std::size_t maximum = 16 * 1024 * 1024 / sizeof(kinfo_proc);
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
          std::size_t bytes = 0;
          if (::sysctl(query, 4, nullptr, &bytes, nullptr, 0) != 0 || bytes > maximum * sizeof(kinfo_proc)) return false;
          std::vector<kinfo_proc> members(std::min(maximum, bytes / sizeof(kinfo_proc) + 16));
          bytes = members.size() * sizeof(kinfo_proc);
          if (::sysctl(query, 4, members.data(), &bytes, nullptr, 0) != 0)
          { if (errno == ENOMEM) continue; return false; }
          if (bytes > members.size() * sizeof(kinfo_proc) || bytes % sizeof(kinfo_proc)) return false;
          bool foundLeader = reservedLeader == 0;
          for (std::size_t index = 0; index < bytes / sizeof(kinfo_proc); ++index)
          {
            const auto &member = members[index];
            if (member.kp_eproc.e_pgid != group || member.kp_proc.p_pid <= 0 || member.kp_proc.p_stat != SZOMB) return false;
            foundLeader = foundLeader || member.kp_proc.p_pid == reservedLeader;
          }
          return foundLeader;
        }
      }
      catch (...) {}
      return false;
    }
#endif

    static void close_fd(int fd) noexcept
    {
      if (fd >= 0)
        ::close(fd);
    }

    static void write_child_error_code_or_exit(int fd, int code) noexcept
    {
      const auto *bytes = reinterpret_cast<const unsigned char *>(&code);
      std::size_t offset = 0;
      while (offset < sizeof(code))
      {
        const ssize_t written = ::write(fd, bytes + offset, sizeof(code) - offset);
        if (written > 0)
        {
          offset += static_cast<std::size_t>(written);
          continue;
        }
        if (written < 0 && errno == EINTR)
          continue;
        _exit(127);
      }
    }

#if !defined(__linux__)
    static bool set_close_on_exec(int fd) noexcept
    {
      const int flags = ::fcntl(fd, F_GETFD);
      if (flags < 0)
        return false;
      return ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
    }
#endif

    static bool make_pipe_close_on_exec(int (&fds)[2]) noexcept
    {
#if defined(__linux__)
      return ::pipe2(fds, O_CLOEXEC) == 0;
#else
      if (::pipe(fds) != 0)
        return false;
      if (set_close_on_exec(fds[0]) && set_close_on_exec(fds[1]))
        return true;
      const int saved = errno;
      close_fd(fds[0]);
      close_fd(fds[1]);
      fds[0] = fds[1] = -1;
      errno = saved;
      return false;
#endif
    }

    static bool make_input_pair_close_on_exec(int (&fds)[2]) noexcept
    {
#if defined(__linux__)
      return ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0;
#else
      if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return false;
      if (set_close_on_exec(fds[0]) && set_close_on_exec(fds[1]))
        return true;
      const int saved = errno;
      close_fd(fds[0]);
      close_fd(fds[1]);
      fds[0] = fds[1] = -1;
      errno = saved;
      return false;
#endif
    }

    static std::string errno_message(const char *prefix, int code)
    {
      std::ostringstream out;
      out << prefix << ": " << std::strerror(code);
      return out.str();
    }

    static std::vector<std::string> build_environment_strings(const Command &command)
    {
      std::map<std::string, std::string> env;

      if (command.inheritEnvironment)
      {
        for (char **it = environ; it && *it; ++it)
        {
          std::string entry(*it);
          const auto eq = entry.find('=');
          if (eq == std::string::npos)
            continue;

          env[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
      }

      for (const auto &kv : command.environment)
        env[kv.first] = kv.second;

      std::vector<std::string> strings;
      strings.reserve(env.size());
      for (const auto &kv : env)
        strings.push_back(kv.first + "=" + kv.second);

      return strings;
    }

    static const char *find_environment_value(
        std::vector<std::string> &envStrings,
        const char *name)
    {
      const std::string prefix = std::string(name) + "=";

      for (auto &entry : envStrings)
      {
        if (entry.rfind(prefix, 0) == 0)
          return entry.c_str() + prefix.size();
      }

      return nullptr;
    }

    static void exec_with_environment(
        const std::vector<std::string> &args,
        std::vector<char *> &argv,
        std::vector<std::string> &envStrings,
        std::vector<char *> &envp)
    {
      if (args.front().find('/') != std::string::npos)
      {
        ::execve(args.front().c_str(), argv.data(), envp.data());
        return;
      }

      const char *pathValue = find_environment_value(envStrings, "PATH");
      if (!pathValue || !*pathValue)
      {
        ::execve(args.front().c_str(), argv.data(), envp.data());
        return;
      }

      std::string path(pathValue);
      std::size_t begin = 0;

      while (begin <= path.size())
      {
        const std::size_t end = path.find(':', begin);
        const std::string dir =
            path.substr(begin, end == std::string::npos ? std::string::npos : end - begin);

        const std::string candidate =
            (dir.empty() ? "." : dir) + "/" + args.front();

        ::execve(candidate.c_str(), argv.data(), envp.data());

        if (end == std::string::npos)
          break;

        begin = end + 1;
      }
    }

    static bool read_available(int fd, std::string &out, bool &open)
    {
      char buffer[8192];

      while (true)
      {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0)
        {
          out.append(buffer, static_cast<std::size_t>(n));
          continue;
        }

        if (n == 0)
        {
          open = false;
          close_fd(fd);
          return true;
        }

        if (errno == EINTR)
          continue;

        if (errno == EAGAIN || errno == EWOULDBLOCK)
          return true;

        open = false;
        close_fd(fd);
        return false;
      }
    }
  } // namespace

  int normalize_exit_code(int raw) noexcept
  {
    if (raw == -1)
      return 127;

    if (WIFEXITED(raw))
      return WEXITSTATUS(raw);

    if (WIFSIGNALED(raw))
      return 128 + WTERMSIG(raw);

    return raw;
  }

  Result execute(const Command &command)
  {
    Result result;
    result.displayCommand = display_command(command);

    if (!command.valid())
    {
      result.exitCode = 127;
      result.errorMessage = "Empty process command.";
      return result;
    }

    int stdoutPipe[2] = {-1, -1};
    int stderrPipe[2] = {-1, -1};
    int errorPipe[2] = {-1, -1};
    std::unique_lock<std::mutex> launch_lock(launch_mutex);

    if (!make_pipe_close_on_exec(stdoutPipe))
    {
      result.exitCode = 127;
      result.errorMessage = errno_message("pipe failed", errno);
      return result;
    }

    if (!command.mergeStdErr && !make_pipe_close_on_exec(stderrPipe))
    {
      result.exitCode = 127;
      result.errorMessage = errno_message("pipe failed", errno);
      close_fd(stdoutPipe[0]);
      close_fd(stdoutPipe[1]);
      return result;
    }

    if (!make_pipe_close_on_exec(errorPipe))
    {
      result.exitCode = 127;
      result.errorMessage = errno_message("pipe failed", errno);
      close_fd(stdoutPipe[0]);
      close_fd(stdoutPipe[1]);
      close_fd(stderrPipe[0]);
      close_fd(stderrPipe[1]);
      return result;
    }

    const pid_t pid = ::fork();
    if (pid < 0)
    {
      result.exitCode = 127;
      result.errorMessage = errno_message("fork failed", errno);
      close_fd(stdoutPipe[0]);
      close_fd(stdoutPipe[1]);
      close_fd(stderrPipe[0]);
      close_fd(stderrPipe[1]);
      close_fd(errorPipe[0]);
      close_fd(errorPipe[1]);
      return result;
    }

    if (pid == 0)
    {
      close_fd(stdoutPipe[0]);
      close_fd(errorPipe[0]);

      if (::dup2(stdoutPipe[1], STDOUT_FILENO) < 0)
      {
        const int code = errno;
        write_child_error_code_or_exit(errorPipe[1], code);
        _exit(127);
      }

      if (command.mergeStdErr)
      {
        if (::dup2(stdoutPipe[1], STDERR_FILENO) < 0)
        {
          const int code = errno;
          write_child_error_code_or_exit(errorPipe[1], code);
          _exit(127);
        }
      }
      else
      {
        close_fd(stderrPipe[0]);
        if (::dup2(stderrPipe[1], STDERR_FILENO) < 0)
        {
          const int code = errno;
          write_child_error_code_or_exit(errorPipe[1], code);
          _exit(127);
        }
      }

      close_fd(stdoutPipe[1]);
      close_fd(stderrPipe[1]);

      if (!command.workingDirectory.empty() &&
          ::chdir(command.workingDirectory.c_str()) != 0)
      {
        const int code = errno;
        write_child_error_code_or_exit(errorPipe[1], code);
        _exit(127);
      }

      std::vector<char *> argv;
      argv.reserve(command.argv.size() + 1);
      for (const auto &arg : command.argv)
        argv.push_back(const_cast<char *>(arg.c_str()));
      argv.push_back(nullptr);

      if (command.inheritEnvironment && command.environment.empty())
      {
        ::execvp(argv[0], argv.data());
      }
      else
      {
        std::vector<std::string> envStrings = build_environment_strings(command);
        std::vector<char *> envp;
        envp.reserve(envStrings.size() + 1);
        for (auto &entry : envStrings)
          envp.push_back(entry.data());
        envp.push_back(nullptr);

        exec_with_environment(command.argv, argv, envStrings, envp);
      }

      const int code = errno;
      write_child_error_code_or_exit(errorPipe[1], code);
      _exit(127);
    }

    result.started = true;

    close_fd(stdoutPipe[1]);
    close_fd(stderrPipe[1]);
    close_fd(errorPipe[1]);
    launch_lock.unlock();

    (void)::fcntl(stdoutPipe[0], F_SETFL, ::fcntl(stdoutPipe[0], F_GETFL, 0) | O_NONBLOCK);
    if (!command.mergeStdErr)
      (void)::fcntl(stderrPipe[0], F_SETFL, ::fcntl(stderrPipe[0], F_GETFL, 0) | O_NONBLOCK);
    (void)::fcntl(errorPipe[0], F_SETFL, ::fcntl(errorPipe[0], F_GETFL, 0) | O_NONBLOCK);

    bool stdoutOpen = true;
    bool stderrOpen = !command.mergeStdErr;
    bool errorOpen = true;
    std::string startupErrorBytes;
    int status = 0;
    bool waited = false;

    while (stdoutOpen || stderrOpen || errorOpen || !waited)
    {
      fd_set readSet;
      FD_ZERO(&readSet);
      int maxFd = -1;

      if (stdoutOpen)
      {
        FD_SET(stdoutPipe[0], &readSet);
        maxFd = std::max(maxFd, stdoutPipe[0]);
      }

      if (stderrOpen)
      {
        FD_SET(stderrPipe[0], &readSet);
        maxFd = std::max(maxFd, stderrPipe[0]);
      }

      if (errorOpen)
      {
        FD_SET(errorPipe[0], &readSet);
        maxFd = std::max(maxFd, errorPipe[0]);
      }

      if (maxFd >= 0)
      {
        const int selected = ::select(maxFd + 1, &readSet, nullptr, nullptr, nullptr);
        if (selected < 0 && errno != EINTR)
          break;
      }

      if (stdoutOpen && FD_ISSET(stdoutPipe[0], &readSet))
        (void)read_available(stdoutPipe[0], result.output, stdoutOpen);

      if (stderrOpen && FD_ISSET(stderrPipe[0], &readSet))
        (void)read_available(stderrPipe[0], result.output, stderrOpen);

      if (errorOpen && FD_ISSET(errorPipe[0], &readSet))
        (void)read_available(errorPipe[0], startupErrorBytes, errorOpen);

      if (!waited)
      {
        const pid_t waitedPid = ::waitpid(pid, &status, WNOHANG);
        if (waitedPid == pid)
          waited = true;
        else if (waitedPid < 0 && errno != EINTR)
        {
          waited = true;
          status = -1;
        }
      }

      if (waited && !stdoutOpen && !stderrOpen && !errorOpen)
        break;
    }

    while (!waited)
    {
      const pid_t waitedPid = ::waitpid(pid, &status, 0);
      if (waitedPid == pid)
        waited = true;
      else if (waitedPid < 0 && errno != EINTR)
      {
        status = -1;
        waited = true;
      }
    }

    result.exitCode = normalize_exit_code(status);
    result.producedOutput = !result.output.empty();

    if (!startupErrorBytes.empty())
    {
      int code = 0;
      std::memcpy(&code, startupErrorBytes.data(), std::min(sizeof(code), startupErrorBytes.size()));
      result.errorMessage = errno_message("process startup failed", code);
      result.exitCode = 127;
    }

    return result;
  }

  Observation observe(const Command &command, ObservationOptions options)
  {
    Observation result;
    if (options.timeout.count() < 0)
    {
      result.errorMessage = "Process time limit cannot be negative";
      return result;
    }
    if (options.retireDescendantsOnExit && !options.ownProcessGroup)
    { result.errorMessage = "Strict process retirement requires an owned process group"; return result; }
#if !defined(WNOWAIT)
    if (options.retireDescendantsOnExit)
    { result.errorMessage = "Strict process retirement is unavailable on this platform"; return result; }
#endif
    detail::SignalScope signals(options.forwardInterrupts);
    if (!signals.valid())
    {
      result.errorMessage = "Could not acquire process interruption ownership";
      return result;
    }
    if (!command.valid())
    {
      result.errorMessage = "Empty process command.";
      return result;
    }

    // Prepare all allocation-dependent launch state before fork. Only
    // descriptor operations, chdir and execve run in the child.
    auto environment = build_environment_strings(command);
    std::vector<char *> envp;
    envp.reserve(environment.size() + 1);
    for (auto &entry : environment) envp.push_back(entry.data());
    envp.push_back(nullptr);
    std::vector<char *> argv;
    argv.reserve(command.argv.size() + 1);
    for (const auto &arg : command.argv) argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
    std::vector<std::string> candidates;
    if (command.argv.front().find('/') != std::string::npos)
      candidates.push_back(command.argv.front());
    else
    {
      const char *path = find_environment_value(environment, "PATH");
      std::string searchPath = path ? path :
        command.inheritEnvironment && command.environment.empty() ? "/bin:/usr/bin" : "";
      if (searchPath.empty()) candidates.push_back(command.argv.front());
      else
      {
        std::size_t begin = 0;
        while (begin <= searchPath.size())
        {
          const auto end = searchPath.find(':', begin);
          const auto dir = searchPath.substr(begin,
            end == std::string::npos ? std::string::npos : end - begin);
          candidates.push_back((dir.empty() ? "." : dir) + "/" + command.argv.front());
          if (end == std::string::npos) break;
          begin = end + 1;
        }
      }
    }

    int inputPair[2]{-1, -1};
    int outPipe[2]{-1, -1};
    int errPipe[2]{-1, -1};
    int startupPipe[2]{-1, -1};
    std::unique_lock<std::mutex> launch_lock(launch_mutex);
    auto close_all = [&]() noexcept
    {
      for (int fd : inputPair)
        close_fd(fd);
      for (int fd : outPipe)
        close_fd(fd);
      for (int fd : errPipe)
        close_fd(fd);
      for (int fd : startupPipe)
        close_fd(fd);
    };
    if ((options.standardInput && !make_input_pair_close_on_exec(inputPair)) ||
        !make_pipe_close_on_exec(outPipe) ||
        (!command.mergeStdErr && !make_pipe_close_on_exec(errPipe)) ||
        !make_pipe_close_on_exec(startupPipe))
    {
      result.errorMessage = errno_message("process pipe setup failed", errno);
      close_all();
      return result;
    }

    if (options.standardInput)
    {
#ifdef SO_NOSIGPIPE
      int enabled = 1;
      if (::setsockopt(inputPair[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0)
      {
        close_all();
        result.errorMessage = "stdin socket configuration failed";
        return result;
      }
#endif
    }
    const pid_t child = ::fork();
    if (child < 0)
    {
      result.errorMessage = errno_message("fork failed", errno);
      close_all();
      return result;
    }
    if (child == 0)
    {
      if (options.forwardInterrupts)
      {
        struct sigaction action
        {
        };
        action.sa_handler = SIG_DFL;
        sigemptyset(&action.sa_mask);
        for (const int number : {SIGINT, SIGTERM, SIGHUP})
          if (::sigaction(number, &action, nullptr) != 0)
          {
            write_child_error_code_or_exit(startupPipe[1], errno);
            _exit(127);
          }
      }
      close_fd(outPipe[0]); close_fd(errPipe[0]); close_fd(startupPipe[0]);
      close_fd(inputPair[0]);
      if (options.standardInput && ::dup2(inputPair[1], STDIN_FILENO) < 0)
      {
        write_child_error_code_or_exit(startupPipe[1], errno);
        _exit(127);
      }
      close_fd(inputPair[1]);
      if (options.ownProcessGroup && ::setpgid(0, 0) != 0)
      {
        write_child_error_code_or_exit(startupPipe[1], errno);
        _exit(127);
      }
      if (!options.inheritOutput &&
          (::dup2(outPipe[1], STDOUT_FILENO) < 0 ||
           ::dup2(command.mergeStdErr ? outPipe[1] : errPipe[1], STDERR_FILENO) < 0))
      {
        write_child_error_code_or_exit(startupPipe[1], errno);
        _exit(127);
      }
      close_fd(outPipe[1]); close_fd(errPipe[1]);
      if (!command.workingDirectory.empty() &&
          ::chdir(command.workingDirectory.c_str()) != 0)
      {
        write_child_error_code_or_exit(startupPipe[1], errno);
        _exit(127);
      }
      int finalError = ENOENT;
      bool sawPermissionDenied = false;
      for (const auto &candidate : candidates)
      {
        ::execve(candidate.c_str(), argv.data(), envp.data());
        if (errno == EACCES) sawPermissionDenied = true;
        finalError = errno;
      }
      if (sawPermissionDenied && (finalError == ENOENT || finalError == ENOTDIR))
        finalError = EACCES;
      write_child_error_code_or_exit(startupPipe[1], finalError);
      _exit(127);
    }

    close_fd(inputPair[1]);
    inputPair[1] = -1;
    struct InputGuard
    {
      int fd;
      ~InputGuard()
      {
        close_fd(fd);
      }
    } input{inputPair[0]};
    std::size_t inputPosition = 0;
    if (input.fd >= 0)
    {
      const int flags = ::fcntl(input.fd, F_GETFL, 0);
      if (flags < 0 || ::fcntl(input.fd, F_SETFL, flags | O_NONBLOCK) < 0)
      {
        close_fd(input.fd);
        input.fd = -1;
        result.inputComplete = false;
      }
    }
    // Repeat in the parent to close the cancellation-before-exec race.
    if (options.ownProcessGroup)
      ::setpgid(child, child);
    const pid_t signalTarget = options.ownProcessGroup ? -child : child;
    result.started = true;
    result.processId = static_cast<unsigned long long>(child);
    const auto startedAt = options.timeout.count() > 0 ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    close_fd(outPipe[1]); outPipe[1] = -1;
    close_fd(errPipe[1]); errPipe[1] = -1;
    close_fd(startupPipe[1]); startupPipe[1] = -1;
    launch_lock.unlock();
    int reads[3]{outPipe[0], command.mergeStdErr ? -1 : errPipe[0], startupPipe[0]};
    struct ChildGuard
    {
      pid_t pid;
      pid_t signalTarget;
      int *reads;
      bool reaped{false};
      ~ChildGuard() noexcept
      {
        for (int i = 0; i < 3; ++i)
          if (reads[i] >= 0) { ::close(reads[i]); reads[i] = -1; }
        if (!reaped)
        {
          ::kill(signalTarget, SIGKILL);
          int ignored = 0;
          while (::waitpid(pid, &ignored, 0) < 0 && errno == EINTR) {}
        }
      }
    } guard{child, signalTarget, reads, false};
    for (int fd : reads)
      if (fd >= 0)
      {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
          result.captureComplete = false;
      }
    const std::size_t retainLimit = std::min(options.retainedBytes,
                                              static_cast<std::size_t>(16 * 1024 * 1024));
    bool retainAvailable = true;
    std::array<char, 65536> buffer{};
    std::array<unsigned char, sizeof(int)> startupBytes{};
    std::size_t startupCount = 0;
    int status = -1;
    bool childExited = false;
    bool retiredAtExit = false;
    bool groupDrainRequired = false;
    auto exitObservedAt = std::chrono::steady_clock::time_point{};
    auto stopRequestedAt = std::chrono::steady_clock::time_point{};
    const auto grace = std::max(options.postExitDrainGrace,
                                std::chrono::milliseconds::zero());
    while (reads[0] >= 0 || reads[1] >= 0 || reads[2] >= 0 || !childExited || groupDrainRequired)
    {
      if (!childExited)
      {
        const bool inheritedWait =
            options.inheritOutput && reads[0] < 0 && reads[1] < 0 && reads[2] < 0 && input.fd < 0 &&
            !signals.signal() && !result.interrupted && !options.stopRequested && !options.pollStop &&
            options.timeout.count() == 0;
        pid_t observed = 0;
#if defined(WNOWAIT)
        if (options.retireDescendantsOnExit)
        {
          // Keep the leader waitable until the group has been signalled: its
          // reserved PID prevents accidentally signalling a reused group ID.
          siginfo_t information{};
          const int waited = ::waitid(P_PID, static_cast<id_t>(child), &information, WEXITED | WNOHANG | WNOWAIT);
          if (waited < 0) observed = -1;
          else if (information.si_pid == child)
          {
            retiredAtExit = true;
            bool quiescent = false;
            if (::kill(signalTarget, SIGKILL) != 0 && errno != ESRCH)
            {
              const int error = errno;
#ifdef __APPLE__
              quiescent = error == EPERM && darwin_group_is_quiescent(child, child);
#endif
              if (!quiescent)
              { result.evidenceComplete = false; result.errorMessage = errno_message("owned process group retirement failed", error); }
            }
            do { observed = ::waitpid(child, &status, 0); } while (observed < 0 && errno == EINTR);
            groupDrainRequired = observed == child && !quiescent;
          }
        }
        else
#endif
          observed = ::waitpid(child, &status, inheritedWait ? 0 : WNOHANG);
        if (observed == child)
        {
          childExited = true;
          guard.reaped = true;
          exitObservedAt = std::chrono::steady_clock::now();
        }
        else if (observed < 0 && errno != EINTR)
        {
          result.captureComplete = false;
          childExited = true;
          guard.reaped = errno == ECHILD;
          if (options.retireDescendantsOnExit && guard.reaped) retiredAtExit = true;
          exitObservedAt = std::chrono::steady_clock::now();
        }
      }
      if (input.fd >= 0 && (childExited || inputPosition == options.standardInput->size()))
      {
        close_fd(input.fd);
        input.fd = -1;
      }
      if (groupDrainRequired)
      {
        if (::kill(signalTarget, 0) != 0 && errno == ESRCH) groupDrainRequired = false;
#ifdef __APPLE__
        else if (darwin_group_is_quiescent(child)) groupDrainRequired = false;
#endif
        else if (std::chrono::steady_clock::now() - exitObservedAt >= grace)
        {
          result.evidenceComplete = false;
          result.errorMessage = "Owned process group did not retire within its completion grace";
          groupDrainRequired = false;
        }
      }
      // waitpid may complete the last outstanding work in this iteration.
      // Do not sleep in poll with three closed descriptors after retirement.
      if (childExited && !groupDrainRequired && reads[0] < 0 && reads[1] < 0 && reads[2] < 0)
        break;
      const auto now = std::chrono::steady_clock::now();
      const bool stop = !childExited && !result.interrupted &&
          ((signals.signal() != 0) ||
           (options.stopRequested && options.stopRequested->load(std::memory_order_acquire)) ||
           (options.pollStop && options.pollStop(options.stopContext)));
      const bool expired = !childExited && options.timeout.count() > 0 &&
          std::chrono::duration_cast<std::chrono::milliseconds>(now - startedAt) >= options.timeout;
      if (!childExited && !result.interrupted && (stop || expired))
      {
        result.interrupted = true;
        result.timedOut = !stop && expired;
        result.captureComplete = false;
        stopRequestedAt = now;
        if (!childExited)
          ::kill(signalTarget, signals.signal() ? signals.signal() : SIGTERM);
      }
      if (result.interrupted && !childExited &&
          now - stopRequestedAt >= std::chrono::milliseconds(500))
        ::kill(signalTarget, SIGKILL);
      pollfd fds[4]{{reads[0], static_cast<short>(POLLIN), 0},
                    {reads[1], static_cast<short>(POLLIN), 0},
                    {reads[2], static_cast<short>(POLLIN), 0},
                    {input.fd, static_cast<short>(POLLOUT), 0}};
      const bool graceExpired = childExited && now - exitObservedAt >= grace;
      const int ready = ::poll(fds, 4, graceExpired ? 0 : 50);
      if (ready < 0 && errno == EINTR) continue;
      if (ready < 0) { result.captureComplete = false; break; }
      if (input.fd >= 0 && fds[3].revents)
      {
#ifdef MSG_NOSIGNAL
        constexpr int sendFlags = MSG_NOSIGNAL;
#else
        constexpr int sendFlags = 0;
#endif
        const auto count = ::send(
            input.fd, options.standardInput->data() + inputPosition,
            std::min<std::size_t>(65536, options.standardInput->size() - inputPosition), sendFlags);
        if (count > 0)
          inputPosition += static_cast<std::size_t>(count);
        else if (count == 0 || (errno != EAGAIN && errno != EINTR))
        {
          close_fd(input.fd);
          input.fd = -1;
          result.inputComplete = false;
        }
      }
      for (int i = 0; i < 3; ++i)
      {
        if (reads[i] < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
        const ssize_t n = ::read(reads[i], buffer.data(), buffer.size());
        if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN))
        {
          if (n < 0) result.captureComplete = false;
          close_fd(reads[i]); reads[i] = -1;
          continue;
        }
        if (n < 0) continue;
        const std::size_t count = static_cast<std::size_t>(n);
        if (i == 2)
        {
          const std::size_t copy = std::min(count, startupBytes.size() - startupCount);
          std::memcpy(startupBytes.data() + startupCount, buffer.data(), copy);
          startupCount += copy;
          if (copy != count) result.captureComplete = false;
          continue;
        }
        auto &bytes = i == 0 ? result.stdoutBytes : result.stderrBytes;
        auto &evidence = i == 0 ? result.stdoutEvidence : result.stderrEvidence;
        if (count > static_cast<std::size_t>(-1) - bytes)
        { result.captureComplete = false; bytes = static_cast<std::size_t>(-1); }
        else bytes += count;
        if (options.sink.write && !result.sinkClosed &&
            !options.sink.write(options.sink.context,
              i == 0 ? OutputStream::stdout_stream : OutputStream::stderr_stream,
              std::string_view(buffer.data(), count))) result.sinkClosed = true;
        const std::size_t used = result.stdoutEvidence.size() + result.stderrEvidence.size();
        const std::size_t keep = std::min(count, retainLimit > used ? retainLimit - used : 0);
        if (retainAvailable && keep)
        {
          try { evidence.append(buffer.data(), keep); }
          catch (...)
          {
            retainAvailable = false;
            result.evidenceComplete = false;
            result.captureComplete = false;
          }
        }
        if (!retainAvailable || keep != count) result.evidenceComplete = false;
      }
      if (graceExpired && (reads[0] >= 0 || reads[1] >= 0 || reads[2] >= 0))
      {
        // A child can exit before we next poll its buffered output. Drain
        // readable/HUP pipes even after the grace period; only classify a
        // retained writer when an open pipe has no closure evidence.
        bool closingPipe = false;
        for (int i = 0; i < 3; ++i)
          closingPipe = closingPipe || (reads[i] >= 0 && (fds[i].revents & POLLHUP));
        if (!closingPipe)
        {
          result.descendantPipeRetained = true;
          result.captureComplete = false;
          result.evidenceComplete = false;
          break;
        }
      }
    }
    // A terminal SIGINT can terminate the child before the parent reaches
    // the interruption check above. The waitpid/pipe-retirement fast path
    // must still report the signal observed by this operation's signal scope.
    if (signals.signal() != 0 && !result.interrupted)
    {
      result.interrupted = true;
      result.captureComplete = false;
    }
    if (options.ownProcessGroup && !retiredAtExit &&
        (result.interrupted || result.descendantPipeRetained || !result.captureComplete))
      ::kill(signalTarget, SIGKILL);
    for (int &fd : reads) { close_fd(fd); fd = -1; }
    outPipe[0] = errPipe[0] = startupPipe[0] = -1;
    if (!childExited)
    {
      if (result.interrupted || !result.captureComplete)
        ::kill(signalTarget, SIGKILL);
      pid_t waited = -1;
      do { waited = ::waitpid(child, &status, 0); }
      while (waited < 0 && errno == EINTR);
      guard.reaped = waited == child || (waited < 0 && errno == ECHILD);
    }
    if (!guard.reaped) result.captureComplete = false;
    if (options.standardInput && inputPosition != options.standardInput->size())
      result.inputComplete = false;
    result.exitCode = normalize_exit_code(status);
    if (status >= 0 && WIFSIGNALED(status)) result.terminatingSignal = WTERMSIG(status);
    if (startupCount == sizeof(int))
    {
      int code = 0;
      std::memcpy(&code, startupBytes.data(), sizeof(code));
      result.errorMessage = errno_message("process startup failed", code);
      result.exitCode = 127;
    }
    else if (startupCount != 0) result.captureComplete = false;
    return result;
  }
} // namespace vix::engine::process

#endif
