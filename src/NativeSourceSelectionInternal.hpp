#ifndef VIX_ENGINE_NATIVE_SOURCE_SELECTION_INTERNAL_HPP
#define VIX_ENGINE_NATIVE_SOURCE_SELECTION_INTERNAL_HPP
#include <vix/engine/NativeSourceSelection.hpp>
namespace vix::engine::native::detail
{
  [[nodiscard]] bool valid_source_group_condition(const NativeTarget::SourceGroup &group) noexcept;
  [[nodiscard]] bool source_group_conditions_overlap(const NativeTarget::SourceGroup &a,
      const NativeTarget::SourceGroup &b) noexcept;
  [[nodiscard]] bool compile_test_has_single_platform_source(const NativeTarget &target);
}
#endif
