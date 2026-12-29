#ifndef VIX_ENGINE_INPUT_FINGERPRINT_METRICS_HPP
#define VIX_ENGINE_INPUT_FINGERPRINT_METRICS_HPP

#ifdef VIX_INPUT_FINGERPRINT_METRICS
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>

namespace vix::engine::detail
{
  struct InputFingerprintMetrics
  {
    std::atomic<std::uint64_t> inputHashRequests{0};
    std::atomic<std::uint64_t> fileHashRequests{0};
    std::atomic<std::uint64_t> fileHashBytes{0};
    std::atomic<std::uint64_t> fingerprintReuses{0};
    std::atomic<std::uint64_t> fileExistenceChecks{0};
    std::atomic<std::uint64_t> fileSizeChecks{0};
    std::atomic<std::uint64_t> objectComparisons{0};
    std::atomic<std::uint64_t> objectComparisonBytes{0};
    std::atomic<std::uint64_t> dependencyFileReads{0};
    std::atomic<std::uint64_t> dependencyParses{0};
    std::atomic<std::uint64_t> inputHashNs{0};
    std::atomic<std::uint64_t> fileHashNs{0};
    std::atomic<std::uint64_t> objectComparisonNs{0};
    std::atomic<std::uint64_t> dependencyParseNs{0};
    std::mutex filesMutex;
    std::set<std::string> hashedFiles;

    void observe_file(const std::filesystem::path &path)
    {
      std::lock_guard lock{filesMutex};
      const auto bytes = path.lexically_normal().generic_u8string();
      hashedFiles.emplace(bytes.begin(), bytes.end());
    }

    ~InputFingerprintMetrics()
    {
      std::fprintf(stderr,
          "INPUT_FINGERPRINT_METRICS input_hash_requests=%llu file_hash_requests=%llu "
          "distinct_hashed_paths=%zu file_hash_bytes=%llu fingerprint_reuses=%llu file_existence_checks=%llu "
          "file_size_checks=%llu object_comparisons=%llu object_comparison_bytes=%llu "
          "dependency_file_reads=%llu dependency_parses=%llu input_hash_ns=%llu "
          "file_hash_ns=%llu object_comparison_ns=%llu dependency_parse_ns=%llu\n",
          static_cast<unsigned long long>(inputHashRequests.load()),
          static_cast<unsigned long long>(fileHashRequests.load()),
          hashedFiles.size(),
          static_cast<unsigned long long>(fileHashBytes.load()),
          static_cast<unsigned long long>(fingerprintReuses.load()),
          static_cast<unsigned long long>(fileExistenceChecks.load()),
          static_cast<unsigned long long>(fileSizeChecks.load()),
          static_cast<unsigned long long>(objectComparisons.load()),
          static_cast<unsigned long long>(objectComparisonBytes.load()),
          static_cast<unsigned long long>(dependencyFileReads.load()),
          static_cast<unsigned long long>(dependencyParses.load()),
          static_cast<unsigned long long>(inputHashNs.load()),
          static_cast<unsigned long long>(fileHashNs.load()),
          static_cast<unsigned long long>(objectComparisonNs.load()),
          static_cast<unsigned long long>(dependencyParseNs.load()));
    }
  };

  inline InputFingerprintMetrics &input_fingerprint_metrics()
  {
    static InputFingerprintMetrics metrics;
    return metrics;
  }

  class InputMetricTimer
  {
  public:
    explicit InputMetricTimer(std::atomic<std::uint64_t> &counter)
        : counter_(counter), started_(std::chrono::steady_clock::now()) {}

    ~InputMetricTimer()
    {
      counter_.fetch_add(static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - started_).count()),
          std::memory_order_relaxed);
    }

  private:
    std::atomic<std::uint64_t> &counter_;
    std::chrono::steady_clock::time_point started_;
  };
}

#define VIX_INPUT_COUNT(field) ::vix::engine::detail::input_fingerprint_metrics().field.fetch_add(1, std::memory_order_relaxed)
#define VIX_INPUT_ADD(field, value) ::vix::engine::detail::input_fingerprint_metrics().field.fetch_add((value), std::memory_order_relaxed)
#define VIX_INPUT_CONCAT_IMPL(a, b) a##b
#define VIX_INPUT_CONCAT(a, b) VIX_INPUT_CONCAT_IMPL(a, b)
#define VIX_INPUT_TIMER(field) ::vix::engine::detail::InputMetricTimer VIX_INPUT_CONCAT(vixInputTimer, __LINE__){::vix::engine::detail::input_fingerprint_metrics().field}
#define VIX_INPUT_FILE(path) ::vix::engine::detail::input_fingerprint_metrics().observe_file(path)
#else
#define VIX_INPUT_COUNT(field) ((void)0)
#define VIX_INPUT_ADD(field, value) ((void)0)
#define VIX_INPUT_TIMER(field) ((void)0)
#define VIX_INPUT_FILE(path) ((void)0)
#endif

#endif
