#ifndef VIX_ENGINE_NATIVE_LINK_INPUT_OPERATION_HPP
#define VIX_ENGINE_NATIVE_LINK_INPUT_OPERATION_HPP
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/NativeLinkInputs.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/Process.hpp>

namespace vix::engine::detail
{
  [[nodiscard]] std::string native_link_input_task_issue(const BuildTask &task);
  // Share admission of an already planned command with bootstrap recipe
  // preparation; output and machine controls are not runtime tuning options.
  [[nodiscard]] std::optional<std::vector<std::string>> native_link_input_task_options(
      const BuildTask &task, std::string &issue);
  [[nodiscard]] std::string native_link_input_task_identity(const BuildTask &task);
  enum class NativeLinkOutputRole { image, debug_database, import_library, map };
  [[nodiscard]] std::optional<std::filesystem::path> native_link_input_task_output(const BuildTask &task,
      NativeLinkOutputRole role = NativeLinkOutputRole::image);
  class NativeLinkInputOperation
  {
    BuildTask prepared_;
    // Retain operation-scoped native read leases through owned linkage.
    InputFingerprintSession fingerprints_;
    std::shared_ptr<native::NativeLinkInputEvidence> evidence_;
    std::string issue_;
  public:
    NativeLinkInputOperation(const BuildTask &task, const process::ObservationOptions &observation);
    [[nodiscard]] const BuildTask &prepared_task() const noexcept { return prepared_; }
    [[nodiscard]] const std::string &issue() const noexcept { return issue_; }
    [[nodiscard]] bool validate(const process::ObservationOptions &observation);
    [[nodiscard]] bool complete(const process::ObservationOptions &observation);
    [[nodiscard]] std::shared_ptr<const native::NativeLinkInputEvidence> evidence() const noexcept { return evidence_; }
  };
}
#endif
