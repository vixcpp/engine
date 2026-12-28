#ifndef VIX_ENGINE_INTERRUPTION_SCOPE_FWD_HPP
#define VIX_ENGINE_INTERRUPTION_SCOPE_FWD_HPP
namespace vix::engine::process::detail { class SignalScope; }
namespace vix::engine
{
  using InterruptionScope = process::detail::SignalScope;
}
#endif
