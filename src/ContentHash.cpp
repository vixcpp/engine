#include <vix/engine/ContentHash.hpp>
#include "ContentHashStream.hpp"
#include <array>
#include <fstream>
#include <limits>
#include <cstdint>
#include <algorithm>
#include <cstring>

namespace vix::engine
{
  namespace
  {
    constexpr std::array<std::uint32_t, 64> round_constants{
      0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
      0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
      0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
      0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
      0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
      0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
      0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
      0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

    constexpr std::array<std::uint32_t, 8> initial_state{
      0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    constexpr std::uint32_t rotate_right(std::uint32_t value, unsigned int amount) noexcept
    {
      return (value >> amount) | (value << (32u - amount));
    }

    class Sha256State
    {
      std::array<std::uint32_t, 8> state = initial_state;
      std::array<std::uint8_t, 64> pending{};
      std::size_t pendingSize{0};
      std::uint64_t byteLength{0};
      void compress(const std::uint8_t *message) noexcept
      {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t i = 0; i < 16u; ++i)
        {
          const auto base = i * 4u;
          words[i] = (static_cast<std::uint32_t>(message[base]) << 24u) |
            (static_cast<std::uint32_t>(message[base + 1u]) << 16u) |
            (static_cast<std::uint32_t>(message[base + 2u]) << 8u) |
            static_cast<std::uint32_t>(message[base + 3u]);
        }
        for (std::size_t i = 16u; i < words.size(); ++i)
        {
          const auto s0 = rotate_right(words[i - 15u], 7u) ^ rotate_right(words[i - 15u], 18u) ^ (words[i - 15u] >> 3u);
          const auto s1 = rotate_right(words[i - 2u], 17u) ^ rotate_right(words[i - 2u], 19u) ^ (words[i - 2u] >> 10u);
          words[i] = words[i - 16u] + s0 + words[i - 7u] + s1;
        }

        auto a = state[0];
        auto b = state[1];
        auto c = state[2];
        auto d = state[3];
        auto e = state[4];
        auto f = state[5];
        auto g = state[6];
        auto h = state[7];
        for (std::size_t i = 0; i < words.size(); ++i)
        {
          const auto sum1 = rotate_right(e, 6u) ^ rotate_right(e, 11u) ^ rotate_right(e, 25u);
          const auto choice = (e & f) ^ (~e & g);
          const auto temp1 = h + sum1 + choice + round_constants[i] + words[i];
          const auto sum0 = rotate_right(a, 2u) ^ rotate_right(a, 13u) ^ rotate_right(a, 22u);
          const auto majority = (a & b) ^ (a & c) ^ (b & c);
          const auto temp2 = sum0 + majority;
          h = g;
          g = f;
          f = e;
          e = d + temp1;
          d = c;
          c = b;
          b = a;
          a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
      }
    public:
      void update(std::string_view input) noexcept
      {
        byteLength += static_cast<std::uint64_t>(input.size());
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(input.data());
        std::size_t offset = 0;
        if (pendingSize != 0 && !input.empty())
        {
          const auto count = std::min(pending.size() - pendingSize, input.size());
          std::memcpy(pending.data() + pendingSize, bytes, count);
          pendingSize += count; offset += count;
          if (pendingSize == pending.size())
          { compress(pending.data()); pendingSize = 0; }
        }
        while (input.size() - offset >= pending.size())
        { compress(bytes + offset); offset += pending.size(); }
        if (offset < input.size())
        {
          pendingSize = input.size() - offset;
          std::memcpy(pending.data(), bytes + offset, pendingSize);
        }
      }
      std::string finish()
      {
        pending[pendingSize++] = 0x80u;
        std::fill(pending.begin() + static_cast<std::ptrdiff_t>(pendingSize), pending.end(), std::uint8_t{0});
        if (pendingSize > 56)
        { compress(pending.data()); pending.fill(0); }
        const auto bitLength = byteLength * 8u;
        for (std::size_t i = 0; i < 8; ++i)
          pending[63u - i] = static_cast<std::uint8_t>((bitLength >> (i * 8u)) & 0xffu);
        compress(pending.data());
        constexpr char hex[] = "0123456789abcdef";
        std::string output;
        output.reserve(64);
        for (const auto word : state)
          for (int shift = 28; shift >= 0; shift -= 4)
            output.push_back(hex[(word >> static_cast<unsigned int>(shift)) & 0xfu]);
        return output;
      }
    };
  }
  std::string sha256_hex(std::string_view bytes)
  {
    Sha256State state;
    state.update(bytes);
    return state.finish();
  }
  std::optional<std::string> sha256_file(const std::filesystem::path &path)
  { return sha256_file_bounded(path, std::numeric_limits<std::uintmax_t>::max()); }
  std::optional<std::string> sha256_file_bounded(const std::filesystem::path &path, std::uintmax_t maxBytes)
  {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    return detail::sha256_stream_bounded(input, maxBytes);
  }
  std::optional<std::string> detail::sha256_stream_bounded(std::istream &input, std::uintmax_t maxBytes)
  {
    Sha256State state;
    std::array<char, 65536> buffer{};
    std::uintmax_t readBytes = 0;
    while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount())
    {
      const auto count = static_cast<std::size_t>(input.gcount());
      if (count > maxBytes - readBytes) return std::nullopt;
      readBytes += count;
      state.update(std::string_view{buffer.data(), count});
    }
    if (input.bad() || !input.eof()) return std::nullopt;
    return state.finish();
  }
}
