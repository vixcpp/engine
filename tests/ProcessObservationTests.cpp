#include <vix/engine/Process.hpp>
#ifdef __APPLE__
#include <vix/engine/ExecutableLookup.hpp>
#endif

#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <atomic>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#else
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace p = vix::engine::process;

static void require(bool value, const char *message)
{ if (!value) throw std::runtime_error(message); }

struct Sink
{
  std::string out;
  std::string err;
  bool close{false};
  static bool write(void *context, p::OutputStream stream,
                    std::string_view bytes) noexcept
  {
    auto &self = *static_cast<Sink *>(context);
    if (self.close) return false;
    try
    {
      (stream == p::OutputStream::stdout_stream ? self.out : self.err)
        .append(bytes.data(), bytes.size());
    }
    catch (...) { return false; }
    return true;
  }
};

static p::Command self(const fs::path &path, std::string mode,
                       std::string value = {})
{
  p::Command c;
  c.argv = {path.string(), std::move(mode), std::move(value)};
  c.mergeStdErr = false;
  return c;
}

static void write_bytes(FILE *stream, const char *data, std::size_t n)
{
  while (n)
  {
    const auto written = std::fwrite(data, 1, n, stream);
    if (written == 0) std::exit(3);
    data += written;
    n -= written;
  }
  std::fflush(stream);
}

int main(int argc, char **argv)
{
  if (argc >= 2)
  {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    const std::string mode = argv[1];
    if (mode == "input-echo")
    {
      // Fill both output pipes before reading stdin: a serial writer deadlocks.
      std::string initial(256 * 1024, 'o');
      write_bytes(stdout, initial.data(), initial.size());
      write_bytes(stderr, initial.data(), initial.size());
      std::array<char, 8192> input{};
      while (const auto count = std::fread(input.data(), 1, input.size(), stdin))
        write_bytes(stdout, input.data(), count);
      return std::ferror(stdin) ? 8 : 0;
    }
    if (mode == "binary")
    {
      const char out[]{'A','\0','B'};
      const char err[]{'E',static_cast<char>(0xff),'R'};
      write_bytes(stdout,out,sizeof(out));
      write_bytes(stderr,err,sizeof(err));
      return 7;
    }
    if (mode == "quick" || mode == "slow")
    {
      if (mode == "slow")
      {
        write_bytes(stdout, "SLOW\n", 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
      }
      else
        write_bytes(stdout, "QUICK\n", 6);
      return 0;
    }
    if (mode == "large")
    {
      std::array<char,65536> bytes{};
      bytes.fill('x');
      for (int i=0;i<320;++i)
      { write_bytes(stdout,bytes.data(),bytes.size()); write_bytes(stderr,bytes.data(),bytes.size()); }
      return 0;
    }
    if (mode == "marker" && argc >= 3)
    {
      write_bytes(stdout,"READY\n",6);
      const fs::path marker(argv[2]);
      const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
      while (!fs::exists(marker))
      {
        if (std::chrono::steady_clock::now() >= deadline) return 5;
        std::this_thread::yield();
      }
      write_bytes(stderr,"DONE\n",5);
      return 0;
    }
    if (mode == "block")
    {
      write_bytes(stdout,"READY\n",6);
#ifdef _WIN32
      Sleep(INFINITE);
#else
      for (;;) ::pause();
#endif
    }
#ifndef _WIN32
    if (mode == "owned-descendant")
    {
      const pid_t child = ::fork();
      if (child < 0)
        return 6;
      if (child == 0)
      {
        std::signal(SIGTERM,
                    [](int)
                    {
                      const char retired[] = "RETIRED\n";
                      if (::write(STDERR_FILENO, retired, sizeof(retired) - 1) !=
                          static_cast<ssize_t>(sizeof(retired) - 1))
                        _exit(9);
                      _exit(0);
                    });
        write_bytes(stdout, "READY\n", 6);
      }
      for (;;)
        ::pause();
    }
    if (mode == "descendant-hold" && argc >= 3)
    {
      const pid_t child=::fork();
      if (child < 0) return 6;
      if (child == 0)
      {
        const fs::path marker(argv[2]);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!fs::exists(marker) && std::chrono::steady_clock::now()<deadline)
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::error_code ignored;
        fs::remove(marker,ignored);
        _exit(0);
      }
      return 0;
    }
    if (mode == "descendant")
    {
      int signalPipe[2]{};
      if (::pipe(signalPipe) != 0) return 6;
      const pid_t child=::fork();
      if (child < 0) return 6;
      if (child == 0)
      {
        ::close(signalPipe[1]);
        char ignored{};
        while (::read(signalPipe[0],&ignored,1) < 0 && errno == EINTR) {}
        ::close(signalPipe[0]);
        write_bytes(stderr,"DESCENDANT\n",11);
        _exit(0);
      }
      ::close(signalPipe[0]);
      ::close(signalPipe[1]);
      return 0;
    }
    if (mode == "signal") { std::raise(SIGTERM); return 0; }
#endif
    return 4;
  }
  try
  {
    const fs::path executable = fs::absolute(argv[0]);
    {
      p::ObservationOptions options;
      options.ownProcessGroup = true;
      options.retireDescendantsOnExit = true;
      options.timeout = std::chrono::seconds(15);
      const auto completed = p::observe(self(executable, "quick"), options);
      require(completed.started && completed.exitCode == 0 && completed.captureComplete && completed.evidenceComplete &&
          completed.errorMessage.empty() && completed.stdoutEvidence == "QUICK\n",
          "a completed owned process group was not retired with complete evidence");
#ifdef __APPLE__
      const auto compiler = vix::engine::resolve_executable_on_path("clang");
      require(compiler.has_value(), "Darwin compiler observation requires an installed Clang driver");
      const auto bytes = compiler->u8string();
      p::Command query;
      query.argv = {std::string{bytes.begin(), bytes.end()}, "-###", "-E", "-x", "c++", "-"};
      options.standardInput = std::string_view{};
      for (int repetition = 0; repetition < 3; ++repetition)
      {
        const auto observed = p::observe(query, options);
        if (!observed.evidenceComplete) std::cerr << observed.errorMessage << '\n';
        require(observed.started && observed.exitCode == 0 && observed.terminatingSignal == 0 &&
            observed.captureComplete && observed.evidenceComplete && observed.inputComplete &&
            !observed.timedOut && !observed.interrupted && observed.errorMessage.empty(),
            "completed Darwin compiler observation lost process-group retirement evidence");
      }
#endif
    }
    const std::string payload(1024 * 1024, '\0');
    p::ObservationOptions inputOptions;
    inputOptions.standardInput = payload;
    const auto echoed = p::observe(self(executable, "input-echo"), inputOptions);
    require(echoed.exitCode == 0 && echoed.inputComplete && echoed.captureComplete,
            "concurrent stdin delivery and output draining");
    require(echoed.stdoutEvidence == std::string(256 * 1024, 'o') + payload &&
                echoed.stderrEvidence == std::string(256 * 1024, 'o'),
            "exact binary payload");
    const auto closedInput = p::observe(self(executable, "binary"), inputOptions);
    require(closedInput.exitCode == 7 && !closedInput.inputComplete,
            "closed child stdin must not terminate parent or claim complete delivery");
    inputOptions.standardInput = std::string_view{};
    const auto emptyInput = p::observe(self(executable, "input-echo"), inputOptions);
    require(emptyInput.exitCode == 0 && emptyInput.inputComplete, "explicit empty stdin EOF");
    Sink sink;
    const auto binary = p::observe(self(executable,"binary"), {1024,{&sink,&Sink::write}});
    require(binary.started && binary.exitCode==7 && binary.terminatingSignal==0,
            "binary child status");
    require(binary.stdoutEvidence == std::string("A\0B",3), "binary stdout evidence");
    require(binary.stderrEvidence == std::string("E\xffR",3), "binary stderr evidence");
    require(sink.out==binary.stdoutEvidence && sink.err==binary.stderrEvidence,
            "stream forwarding");
    require(binary.captureComplete && binary.evidenceComplete, "binary completeness");

    Sink largeSink;
    const auto large = p::observe(self(executable,"large"), {65536,{&largeSink,&Sink::write}});
    require(large.started && large.exitCode==0 && large.captureComplete,
            "large child status");
    require(large.stdoutBytes==20*1024*1024 && large.stderrBytes==20*1024*1024,
            "large stream byte counts");
    require(largeSink.out.size()==large.stdoutBytes && largeSink.err.size()==large.stderrBytes,
            "large stream forwarding");
    require(!large.evidenceComplete && large.stdoutEvidence.size()+large.stderrEvidence.size()==65536,
            "retention cap/completeness");

    Sink closed;
    closed.close=true;
    const auto afterClose=p::observe(self(executable,"binary"),{1024,{&closed,&Sink::write}});
    require(afterClose.sinkClosed && afterClose.captureComplete && afterClose.exitCode==7 &&
            afterClose.stdoutEvidence.size()==3 && afterClose.stderrEvidence.size()==3,
            "sink closure must not stop draining");

    p::Command missing;
    missing.argv={"definitely-absent-vix-observation-executable"};
    const auto failed=p::observe(missing);
    require(failed.exitCode==127 && !failed.errorMessage.empty(), "failed spawn identity");

    const fs::path marker=fs::temp_directory_path()/
      ("vix-observation-marker-"+std::to_string(std::rand()));
    std::error_code ec; fs::remove(marker,ec);
    struct MarkerSink
    {
      fs::path path;
      bool observed{false};
      static bool write(void *ctx,p::OutputStream stream,std::string_view data) noexcept
      {
        auto &self=*static_cast<MarkerSink *>(ctx);
        if (stream==p::OutputStream::stdout_stream && data=="READY\n")
        {
          self.observed=true;
          std::ofstream file(self.path); file << "release";
          return static_cast<bool>(file);
        }
        return true;
      }
    } markerSink{marker,false};
    const auto interactive=p::observe(self(executable,"marker",marker.string()),
                                      {1024,{&markerSink,&MarkerSink::write}});
    fs::remove(marker,ec);
    require(markerSink.observed && interactive.exitCode==0 &&
            interactive.stdoutEvidence=="READY\n" && interactive.stderrEvidence=="DONE\n",
            "interactive forwarding before exit");
#ifndef _WIN32
    const fs::path descendantMarker=fs::temp_directory_path()/
      ("vix-descendant-release-"+std::to_string(std::rand()));
    fs::remove(descendantMarker,ec);
    p::ObservationOptions descendantOptions;
    descendantOptions.postExitDrainGrace=std::chrono::milliseconds(100);
    const auto retained=p::observe(self(executable,"descendant-hold",descendantMarker.string()),
                                   descendantOptions);
    { std::ofstream release(descendantMarker); release << "release"; }
    const auto retirementDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (fs::exists(descendantMarker) &&
           std::chrono::steady_clock::now()<retirementDeadline)
      std::this_thread::yield();
    const bool descendantRetired=!fs::exists(descendantMarker);
    fs::remove(descendantMarker,ec);
    require(retained.started && retained.exitCode==0 &&
            retained.descendantPipeRetained && !retained.captureComplete &&
            !retained.evidenceComplete && descendantRetired,
            "inherited descendant pipe was treated as complete or blocked forever");
#endif

    struct StopSink
    {
      std::mutex mutex;
      std::condition_variable cv;
      bool ready{false};
      static bool write(void *ctx,p::OutputStream stream,std::string_view data) noexcept
      {
        auto &self=*static_cast<StopSink *>(ctx);
        if (stream==p::OutputStream::stdout_stream && data=="READY\n")
        {
          std::lock_guard<std::mutex> guard(self.mutex);
          self.ready=true;
          self.cv.notify_one();
        }
        return true;
      }
    };
    for (const bool useProbe : {false, true})
    {
    StopSink stopSink;
    std::atomic<bool> stopRequested{false};
    p::Observation stopped;
    std::thread stoppedObserver([&]
    {
      p::ObservationOptions options;
      options.sink={&stopSink,&StopSink::write};
      if (useProbe)
      {
        options.stopContext = &stopRequested;
        options.pollStop = [](void *context) noexcept {
          return static_cast<std::atomic<bool> *>(context)->load(std::memory_order_acquire);
        };
      }
      else options.stopRequested=&stopRequested;
      stopped=p::observe(self(executable,"block"), options);
    });
    {
      std::unique_lock<std::mutex> lock(stopSink.mutex);
      const bool ready=stopSink.cv.wait_for(lock,std::chrono::seconds(5),
        [&]{return stopSink.ready;});
      stopRequested.store(true,std::memory_order_release);
      lock.unlock();
      stoppedObserver.join();
      require(ready && stopped.started && stopped.interrupted &&
              !stopped.captureComplete && stopped.stdoutEvidence=="READY\n" &&
              stopped.exitCode!=0, "interrupt did not retire observation");
    }

    } // both borrowed cancellation forms retire the same observation

#ifndef _WIN32
    for (int round = 0; round < 3; ++round)
    {
      constexpr int count = 12;
      std::array<p::Observation, count> observations;
      std::atomic<int> ready{0};
      std::vector<std::thread> workers;
      workers.reserve(count);
      for (int index = 0; index < count; ++index)
        workers.emplace_back([&, index]
        {
          ready.fetch_add(1, std::memory_order_acq_rel);
          while (ready.load(std::memory_order_acquire) != count)
            std::this_thread::yield();
          p::ObservationOptions options;
          options.postExitDrainGrace = std::chrono::milliseconds(50);
          observations[index] = p::observe(
              self(executable, index % 2 ? "slow" : "quick"), options);
        });
      for (auto &worker : workers)
        worker.join();
      for (int index = 0; index < count; ++index)
      {
        const auto &observed = observations[index];
        const bool complete = observed.exitCode == 0 &&
            observed.evidenceComplete && !observed.descendantPipeRetained &&
            observed.stdoutEvidence == (index % 2 ? "SLOW\n" : "QUICK\n");
        if (!complete)
          std::cerr << "observation round=" << round << " index=" << index
                    << " exit=" << observed.exitCode
                    << " started=" << observed.started
                    << " capture=" << observed.captureComplete
                    << " evidence=" << observed.evidenceComplete
                    << " retained=" << observed.descendantPipeRetained
                    << " stdout=" << observed.stdoutEvidence
                    << " stderr=" << observed.stderrEvidence
                    << " error=" << observed.errorMessage << '\n';
        require(complete, "concurrent process observation did not retire complete output");
      }
    }

    {
      std::atomic<bool> stop{false};
      p::ObservationOptions options;
      options.ownProcessGroup = true;
      options.stopRequested = &stop;
      options.sink = {
          &stop, [](void *context, p::OutputStream stream, std::string_view bytes) noexcept
          {
            if (stream == p::OutputStream::stdout_stream && bytes == "READY\n")
              static_cast<std::atomic<bool> *>(context)->store(true, std::memory_order_release);
            return true;
          }};
      const auto retired = p::observe(self(executable, "owned-descendant"), options);
      require(retired.interrupted && retired.exitCode != 0, "owned group interruption status");
      require(retired.stderrEvidence == "RETIRED\n", "owned descendant did not receive retirement");
      require(!retired.descendantPipeRetained, "owned descendant retained output pipes");
    }
#endif

    struct BackpressureSink
    {
      std::mutex mutex;
      std::condition_variable cv;
      bool entered{false};
      bool released{false};
      static bool write(void *ctx,p::OutputStream,std::string_view) noexcept
      {
        auto &self=*static_cast<BackpressureSink *>(ctx);
        std::unique_lock<std::mutex> lock(self.mutex);
        if (!self.entered)
        {
          self.entered=true;
          self.cv.notify_one();
          self.cv.wait(lock,[&]{return self.released;});
        }
        return true;
      }
    } pressure;
    p::Observation pressureResult;
    std::thread observer([&]
    {
      pressureResult=p::observe(self(executable,"large"),
        {65536,{&pressure,&BackpressureSink::write}});
    });
    {
      std::unique_lock<std::mutex> lock(pressure.mutex);
      const bool ready=pressure.cv.wait_for(lock,std::chrono::seconds(5),
        [&]{return pressure.entered;});
      pressure.released=true;
      lock.unlock();
      pressure.cv.notify_one();
      observer.join();
      require(ready && pressureResult.exitCode==0 && pressureResult.captureComplete &&
              pressureResult.stdoutBytes==20*1024*1024 &&
              pressureResult.stderrBytes==20*1024*1024,
              "backpressure did not eventually progress");
    }
#ifndef _WIN32
    const auto descendant=p::observe(self(executable,"descendant"));
    require(descendant.exitCode==0 && descendant.captureComplete &&
            descendant.stderrEvidence=="DESCENDANT\n",
            "inherited descriptor was retired before descendant output");
    const auto signal=p::observe(self(executable,"signal"));
    require(signal.terminatingSignal==SIGTERM && signal.exitCode==128+SIGTERM,
            "signal evidence");
#endif
  }
  catch (const std::exception &ex)
  {
    std::cerr << "ProcessObservationTests: " << ex.what() << '\n';
    return 1;
  }
}
