#include <vix/engine/GeneratedFiles.hpp>
#include <limits>
#include <initializer_list>
namespace vix::engine
{
  std::optional<GeneratedArgument> parse_generated_argument(std::string_view argument) noexcept
  {
    if (argument == "{output-root}") return GeneratedArgument{GeneratedArgumentKind::output_root, 0};
    for (const auto kind : {GeneratedArgumentKind::input, GeneratedArgumentKind::output})
    {
      const auto prefix = kind == GeneratedArgumentKind::input ? std::string_view{"{input:"} : std::string_view{"{output:"};
      if (!argument.starts_with(prefix)) continue;
      const auto number = argument.substr(prefix.size());
      if (number.size() < 2 || number.back() != '}') return std::nullopt;
      std::size_t index = 0;
      for (const auto c : number.substr(0, number.size() - 1))
      {
        if (c < '0' || c > '9') return std::nullopt;
        const auto digit = static_cast<std::size_t>(c - '0');
        if (index > (std::numeric_limits<std::size_t>::max() - digit) / 10) return std::nullopt;
        index = index * 10 + digit;
      }
      return GeneratedArgument{kind, index};
    }
    return GeneratedArgument{GeneratedArgumentKind::literal, 0};
  }
}
