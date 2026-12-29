#ifndef VIX_ENGINE_ELF_MACHINE_HPP
#define VIX_ENGINE_ELF_MACHINE_HPP
#include <vix/engine/NativeProject.hpp>
#include <cstdint>
#include <optional>
namespace vix::engine::native::detail
{
  inline std::optional<NativeArchitecture> elf_architecture(std::uint64_t machine)
  {
    switch (machine)
    {
    case 3: return NativeArchitecture::x86_32;
    case 40: return NativeArchitecture::arm32;
    case 62: return NativeArchitecture::x86_64;
    case 183: return NativeArchitecture::aarch64;
    case 243: return NativeArchitecture::riscv64;
    default: return std::nullopt;
    }
  }
}
#endif
