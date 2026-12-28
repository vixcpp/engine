#include <vix/engine/Process.hpp>

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <exception>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "ProcessSignals.hpp"

namespace vix::engine::process
{
  namespace
  {
    static std::wstring widen(const std::string &value)
    {
      if (value.empty())
        return {};

      const int size = MultiByteToWideChar(
          CP_UTF8,
          0,
          value.c_str(),
          static_cast<int>(value.size()),
          nullptr,
          0);

      if (size <= 0)
        return std::wstring(value.begin(), value.end());

      std::wstring out(static_cast<std::size_t>(size), L'\0');
      MultiByteToWideChar(
          CP_UTF8,
          0,
          value.c_str(),
          static_cast<int>(value.size()),
          out.data(),
          size);
      return out;
    }

    static std::string narrow(const std::wstring &value)
    {
      if (value.empty())
        return {};

      const int size = WideCharToMultiByte(
          CP_UTF8,
          0,
          value.c_str(),
          static_cast<int>(value.size()),
          nullptr,
          0,
          nullptr,
          nullptr);

      if (size <= 0)
        return {};

      std::string out(static_cast<std::size_t>(size), '\0');
      WideCharToMultiByte(
          CP_UTF8,
          0,
          value.c_str(),
          static_cast<int>(value.size()),
          out.data(),
          size,
          nullptr,
          nullptr);
      return out;
    }

    static std::wstring quote_windows_arg(const std::string &arg)
    {
      if (arg.empty())
        return L"\"\"";

      bool needsQuotes = false;
      for (char c : arg)
      {
        if (c == ' ' || c == '\t' || c == '"' || c == '\n')
        {
          needsQuotes = true;
          break;
        }
      }

      const std::wstring wide = widen(arg);
      if (!needsQuotes)
        return wide;

      std::wstring out = L"\"";
      std::size_t backslashes = 0;

      for (wchar_t c : wide)
      {
        if (c == L'\\')
        {
          ++backslashes;
          continue;
        }

        if (c == L'"')
        {
          out.append(backslashes * 2 + 1, L'\\');
          out.push_back(c);
          backslashes = 0;
          continue;
        }

        out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
      }

      out.append(backslashes * 2, L'\\');
      out.push_back(L'"');
      return out;
    }

    static std::wstring command_line(const std::vector<std::string> &argv)
    {
      std::wstring out;

      for (std::size_t i = 0; i < argv.size(); ++i)
      {
        if (i > 0)
          out.push_back(L' ');
        out += quote_windows_arg(argv[i]);
      }

      return out;
    }

    static std::string last_error_message(const char *prefix)
    {
      const DWORD code = GetLastError();
      LPWSTR buffer = nullptr;

      FormatMessageW(
          FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
          nullptr,
          code,
          MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
          reinterpret_cast<LPWSTR>(&buffer),
          0,
          nullptr);

      std::ostringstream out;
      out << prefix << ": ";
      if (buffer)
      {
        out << narrow(buffer);
        LocalFree(buffer);
      }
      else
      {
        out << "Windows error " << code;
      }

      return out.str();
    }

    static std::wstring build_environment_block(const Command &command)
    {
      if (command.environment.empty())
        return {};

      std::vector<std::wstring> entries;

      if (command.inheritEnvironment)
      {
        LPWCH env = GetEnvironmentStringsW();
        if (env)
        {
          for (LPWCH it = env; *it; it += wcslen(it) + 1)
            entries.emplace_back(it);
          FreeEnvironmentStringsW(env);
        }
      }

      for (const auto &kv : command.environment)
      {
        const std::wstring key = widen(kv.first);
        const std::wstring prefix = key + L"=";

        entries.erase(
            std::remove_if(
                entries.begin(),
                entries.end(),
                [&](const std::wstring &entry)
                {
                  return _wcsnicmp(entry.c_str(), prefix.c_str(), prefix.size()) == 0;
                }),
            entries.end());

        entries.push_back(prefix + widen(kv.second));
      }

      std::sort(entries.begin(), entries.end());

      std::wstring block;
      for (const auto &entry : entries)
      {
        block += entry;
        block.push_back(L'\0');
      }
      block.push_back(L'\0');
      return block;
    }
  } // namespace

  int normalize_exit_code(int raw) noexcept
  {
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

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;

    if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
    {
      result.exitCode = 127;
      result.errorMessage = last_error_message("CreatePipe failed");
      return result;
    }

    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION info{};
    std::wstring cmd = command_line(command.argv);
    std::wstring cwd = command.workingDirectory.empty()
                           ? std::wstring()
                           : command.workingDirectory.wstring();
    std::wstring envBlock = build_environment_block(command);
    const bool customEnvironment = !command.inheritEnvironment || !command.environment.empty();
    // A null environment means inheritance to CreateProcessW. An explicitly
    // empty environment is a double-NUL block, not a null pointer.
    if (customEnvironment && envBlock.empty()) envBlock.assign(2, L'\0');

    const BOOL ok = CreateProcessW(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        customEnvironment ? CREATE_UNICODE_ENVIRONMENT : 0,
        customEnvironment ? envBlock.data() : nullptr,
        cwd.empty() ? nullptr : cwd.c_str(),
        &startup,
        &info);

    CloseHandle(writePipe);

    if (!ok)
    {
      result.exitCode = 127;
      result.errorMessage = last_error_message("CreateProcessW failed");
      CloseHandle(readPipe);
      return result;
    }

    result.started = true;

    char buffer[8192];
    DWORD read = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
      result.output.append(buffer, buffer + read);

    CloseHandle(readPipe);

    WaitForSingleObject(info.hProcess, INFINITE);

    DWORD exitCode = 0;
    if (!GetExitCodeProcess(info.hProcess, &exitCode))
      exitCode = 127;

    CloseHandle(info.hProcess);
    CloseHandle(info.hThread);

    result.exitCode = normalize_exit_code(static_cast<int>(exitCode));
    result.producedOutput = !result.output.empty();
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
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE outRead = nullptr, outWrite = nullptr;
    HANDLE errRead = nullptr, errWrite = nullptr;
    auto close_if = [](HANDLE handle) noexcept { if (handle) CloseHandle(handle); };
    if (!CreatePipe(&outRead, &outWrite, &sa, 0))
    {
      result.errorMessage = last_error_message("stdout pipe failed");
      return result;
    }
    if (!command.mergeStdErr && !CreatePipe(&errRead, &errWrite, &sa, 0))
    {
      result.errorMessage = last_error_message("stderr pipe failed");
      close_if(outRead); close_if(outWrite);
      return result;
    }
    if (!SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0) ||
        (errRead && !SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0)))
    {
      result.errorMessage = last_error_message("pipe inheritance setup failed");
      close_if(outRead); close_if(outWrite); close_if(errRead); close_if(errWrite);
      return result;
    }
    if (options.inheritOutput &&
        (!SetHandleInformation(outWrite, HANDLE_FLAG_INHERIT, 0) ||
         (errWrite && !SetHandleInformation(errWrite, HANDLE_FLAG_INHERIT, 0))))
    {
      close_if(outRead);
      close_if(outWrite);
      close_if(errRead);
      close_if(errWrite);
      result.errorMessage = "inherited output setup failed";
      return result;
    }
    HANDLE inRead = nullptr, inWrite = nullptr;
    if (options.standardInput && (!CreatePipe(&inRead, &inWrite, &sa, 0) ||
                                  !SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0)))
    {
      close_if(inRead);
      close_if(inWrite);
      close_if(outRead);
      close_if(outWrite);
      close_if(errRead);
      close_if(errWrite);
      result.errorMessage = "stdin pipe setup failed";
      return result;
    }
    struct JobGuard
    {
      HANDLE handle{};
      ~JobGuard()
      {
        if (handle)
          CloseHandle(handle);
      }
    } job;
    if (options.ownProcessGroup)
    {
      job.handle = CreateJobObjectW(nullptr, nullptr);
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      if (!job.handle || !SetInformationJobObject(job.handle, JobObjectExtendedLimitInformation,
                                                  &limits, sizeof(limits)))
      {
        close_if(inRead);
        close_if(inWrite);
        close_if(outRead);
        close_if(outWrite);
        close_if(errRead);
        close_if(errWrite);
        result.errorMessage = "owned process job setup failed";
        return result;
      }
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = options.inheritOutput ? GetStdHandle(STD_OUTPUT_HANDLE) : outWrite;
    startup.hStdError = options.inheritOutput ? GetStdHandle(STD_ERROR_HANDLE)
                        : command.mergeStdErr ? outWrite
                                              : errWrite;
    startup.hStdInput = options.standardInput ? inRead : GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION info{};
    std::wstring line = command_line(command.argv);
    std::wstring cwd = command.workingDirectory.empty() ? std::wstring() : command.workingDirectory.wstring();
    std::wstring env = build_environment_block(command);
    const bool customEnvironment = !command.inheritEnvironment || !command.environment.empty();
    if (customEnvironment && env.empty()) env.assign(2, L'\0');
    const BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                                        (customEnvironment ? CREATE_UNICODE_ENVIRONMENT : 0) |
                                            (job.handle ? CREATE_SUSPENDED : 0),
                                        customEnvironment ? env.data() : nullptr,
                                        cwd.empty() ? nullptr : cwd.c_str(), &startup, &info);
    const DWORD createError = started ? 0 : GetLastError();
    close_if(outWrite);
    close_if(errWrite);
    close_if(inRead);
    if (!started)
    {
      SetLastError(createError);
      result.errorMessage = last_error_message("CreateProcessW failed");
      close_if(outRead);
      close_if(errRead);
      close_if(inWrite);
      return result;
    }
    if (job.handle && (!AssignProcessToJobObject(job.handle, info.hProcess) ||
                       ResumeThread(info.hThread) == static_cast<DWORD>(-1)))
    {
      TerminateProcess(info.hProcess, 127);
      WaitForSingleObject(info.hProcess, INFINITE);
      close_if(info.hProcess);
      close_if(info.hThread);
      close_if(inWrite);
      close_if(outRead);
      close_if(errRead);
      result.errorMessage = "could not assign child to owned process job";
      return result;
    }
    result.started = true;
    result.processId = static_cast<unsigned long long>(info.dwProcessId);
    const auto startedAt = options.timeout.count() > 0 ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    const std::size_t limit = std::min(options.retainedBytes,
                                        static_cast<std::size_t>(16 * 1024 * 1024));
    std::mutex evidenceMutex;
    std::mutex sinkMutex;
    std::atomic<bool> captureComplete{true};
    std::atomic<bool> evidenceComplete{true};
    std::atomic<bool> sinkClosed{false};
    std::size_t retained = 0;
    auto drain = [&](HANDLE source, OutputStream stream, std::string &evidence,
                     std::size_t &total)
    {
      std::array<char, 65536> buffer{};
      DWORD got = 0;
      BOOL readOk = FALSE;
      while ((readOk = ReadFile(source, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) && got)
      {
        const auto count = static_cast<std::size_t>(got);
        if (count > static_cast<std::size_t>(-1) - total)
        { total = static_cast<std::size_t>(-1); captureComplete.store(false); }
        else total += count;
        if (options.sink.write && !sinkClosed.load())
        {
          std::lock_guard<std::mutex> guard(sinkMutex);
          if (!sinkClosed.load() && !options.sink.write(options.sink.context, stream,
                                                         std::string_view(buffer.data(), count)))
            sinkClosed.store(true);
        }
        std::lock_guard<std::mutex> guard(evidenceMutex);
        const std::size_t keep = std::min(count, limit > retained ? limit - retained : 0);
        try
        {
          evidence.append(buffer.data(), keep);
          retained += keep;
        }
        catch (...)
        {
          captureComplete.store(false);
          evidenceComplete.store(false);
        }
        if (keep != count) evidenceComplete.store(false);
      }
      if (!readOk && GetLastError() != ERROR_BROKEN_PIPE)
        captureComplete.store(false);
      close_if(source);
    };
    std::thread inputThread;
    std::atomic<bool> inputComplete{!options.standardInput};
    std::thread stdoutThread;
    std::thread stderrThread;
    try
    {
      if (options.standardInput)
        inputThread = std::thread(
            [&]
            {
              std::size_t position = 0;
              while (position < options.standardInput->size())
              {
                DWORD written = 0;
                if (!WriteFile(inWrite, options.standardInput->data() + position,
                               static_cast<DWORD>(std::min<std::size_t>(
                                   65536, options.standardInput->size() - position)),
                               &written, nullptr) ||
                    !written)
                  break;
                position += written;
              }
              inputComplete.store(position == options.standardInput->size());
              close_if(inWrite);
            });
      stdoutThread = std::thread(drain, outRead, OutputStream::stdout_stream,
                                 std::ref(result.stdoutEvidence), std::ref(result.stdoutBytes));
      if (errRead)
        stderrThread = std::thread(drain, errRead, OutputStream::stderr_stream,
                                   std::ref(result.stderrEvidence), std::ref(result.stderrBytes));
    }
    catch (const std::exception &error)
    {
      if (job.handle)
        TerminateJobObject(job.handle, 127);
      else
        TerminateProcess(info.hProcess, 127);
      if (inputThread.joinable())
      {
        CancelSynchronousIo(inputThread.native_handle());
        inputThread.join();
      }
      else
        close_if(inWrite);
      if (stdoutThread.joinable())
      { CancelSynchronousIo(stdoutThread.native_handle()); stdoutThread.join(); }
      else close_if(outRead);
      if (stderrThread.joinable())
      { CancelSynchronousIo(stderrThread.native_handle()); stderrThread.join(); }
      else close_if(errRead);
      WaitForSingleObject(info.hProcess, INFINITE);
      close_if(info.hProcess); close_if(info.hThread);
      result.captureComplete = false;
      result.evidenceComplete = false;
      result.exitCode = 127;
      result.errorMessage = std::string("output reader creation failed: ") + error.what();
      return result;
    }
    DWORD waited = WAIT_TIMEOUT;
    auto interruptionAt = std::chrono::steady_clock::time_point{};
    while ((waited = WaitForSingleObject(info.hProcess, 50)) == WAIT_TIMEOUT)
    {
      const bool stop = (signals.signal() != 0) ||
          (options.stopRequested && options.stopRequested->load(std::memory_order_acquire)) ||
          (options.pollStop && options.pollStop(options.stopContext));
      const bool expired = options.timeout.count() > 0 &&
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt) >= options.timeout;
      if (stop || expired)
      {
        if (!result.interrupted)
        {
          interruptionAt = std::chrono::steady_clock::now();
          result.timedOut = !stop && expired;
        }
        result.interrupted = true;
        result.captureComplete = false;
        // Console events already reach attached children. Allow their handlers
        // to run before escalation; owned acquisition jobs are cancellable too.
        if (!signals.signal() ||
            std::chrono::steady_clock::now() - interruptionAt >= std::chrono::milliseconds(500))
        {
          if (job.handle)
            TerminateJobObject(job.handle, result.timedOut ? 124U : 130U);
          else
            TerminateProcess(info.hProcess, result.timedOut ? 124U : 130U);
        }
      }
    }
    const auto grace = std::max(options.postExitDrainGrace,
                                std::chrono::milliseconds::zero());
    const auto endDrain = std::chrono::steady_clock::now() + grace;
    if (options.retireDescendantsOnExit && waited == WAIT_OBJECT_0 && job.handle)
    {
      bool terminated = false;
      while (true)
      {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
        if (!QueryInformationJobObject(job.handle, JobObjectBasicAccountingInformation, &accounting,
                static_cast<DWORD>(sizeof(accounting)), nullptr))
        { result.evidenceComplete = false; result.errorMessage = last_error_message("owned process job observation failed"); break; }
        if (accounting.ActiveProcesses == 0) break;
        if (!terminated)
        {
          if (!TerminateJobObject(job.handle, 0))
          { result.evidenceComplete = false; result.errorMessage = last_error_message("owned process job retirement failed"); break; }
          terminated = true;
        }
        if (std::chrono::steady_clock::now() >= endDrain)
        { result.evidenceComplete = false; result.errorMessage = "Owned process job did not retire within its completion grace"; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      }
    }
    auto finish_reader = [&](std::thread &reader)
    {
      if (!reader.joinable()) return;
      const auto now = std::chrono::steady_clock::now();
      const auto remaining = now < endDrain ?
        std::chrono::duration_cast<std::chrono::milliseconds>(endDrain - now).count() : 0;
      const auto waitMs = static_cast<DWORD>(std::min<long long>(remaining, 0x7fffffff));
      if (WaitForSingleObject(reader.native_handle(), waitMs) != WAIT_OBJECT_0)
      {
        result.captureComplete = false;
        evidenceComplete.store(false);
        result.descendantPipeRetained = true;
        // Repeat cancellation until retirement: the worker can be between
        // synchronous calls when the first cancellation request arrives.
        do
        {
          CancelSynchronousIo(reader.native_handle());
        } while (WaitForSingleObject(reader.native_handle(), 10) == WAIT_TIMEOUT);
      }
      reader.join();
    };
    finish_reader(inputThread);
    result.inputComplete = inputComplete.load();
    finish_reader(stdoutThread);
    finish_reader(stderrThread);
    DWORD exitCode = 127;
    if (waited != WAIT_OBJECT_0 || !GetExitCodeProcess(info.hProcess, &exitCode))
      result.captureComplete = false;
    result.exitCode = static_cast<int>(exitCode);
    result.captureComplete = result.captureComplete && captureComplete.load();
    result.evidenceComplete = result.evidenceComplete && evidenceComplete.load();
    result.sinkClosed = sinkClosed.load();
    close_if(info.hProcess); close_if(info.hThread);
    return result;
  }
} // namespace vix::engine::process

#endif
