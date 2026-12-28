#ifndef VIX_ENGINE_GENERATED_FILES_OPERATION_HPP
#define VIX_ENGINE_GENERATED_FILES_OPERATION_HPP
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/BuildScheduler.hpp>
#include <map>
#include <mutex>
#include <vix/engine/ObjectCache.hpp>
#include <memory>
namespace vix::engine::detail
{
  // Share only compatible pre-execution tool observations. Every task still
  // uses a separate, fresh session for its post-execution publication gate.
  struct GeneratedToolObservations
  {
    std::mutex mutex;
    InputFingerprintSession files;
  };

  // One owned operation, executed by the ordinary Engine task scheduler. No
  // process, parsing, dependency resolution or scheduler is hidden in this type.
  class GeneratedFilesOperation
  {
  public:
    GeneratedFilesOperation(const BuildTask &task,
        const std::map<std::string, std::shared_ptr<const GeneratedFileSet>> &dependencies, bool useCache, GeneratedToolObservations &tools);
    ~GeneratedFilesOperation();
    GeneratedFilesOperation(const GeneratedFilesOperation &) = delete;
    GeneratedFilesOperation &operator=(const GeneratedFilesOperation &) = delete;
    [[nodiscard]] const std::string &issue() const noexcept;
    [[nodiscard]] const BuildTask &prepared_task() const noexcept;
    [[nodiscard]] std::shared_ptr<const GeneratedFileSet> cached() const noexcept;
    [[nodiscard]] std::shared_ptr<const GeneratedFileSet> publish();
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
  };
  [[nodiscard]] bool generated_file_set_matches(const GeneratedFileSet &files, InputFingerprintSession &observations);
  [[nodiscard]] bool valid_generated_file_name(std::string_view value);
  [[nodiscard]] std::string generated_files_task_issue(const BuildTask &task);
}
#endif
