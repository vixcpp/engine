#include "../src/ContentHashStream.hpp"
#include <vix/engine/ContentHash.hpp>
#include <array>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>

namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  class FailedRead : public std::streambuf
  {
    std::array<char, 3> bytes{'a', 'b', 'c'};
    int_type underflow() override { throw std::ios_base::failure("injected source read failure"); }
  public:
    FailedRead() { setg(bytes.data(), bytes.data(), bytes.data() + bytes.size()); }
  };
}
int main()
{
  using namespace vix::engine;
  try
  {
    for (const auto &[text, expected] : std::array<std::pair<std::string, std::string>, 2>{
        std::pair{"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        std::pair{"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}})
    {
      std::istringstream input{text};
      require(sha256_hex(text) == expected && detail::sha256_stream_bounded(input, text.size()) == expected,
          "opened-stream hashing changed the established SHA-256 byte identity");
    }
    for (const auto size : {0u, 1u, 55u, 56u, 63u, 64u, 65u, 65535u, 65536u, 65537u, 131073u})
    {
      std::string bytes(size, '\0');
      for (std::size_t index = 0; index < bytes.size(); ++index) bytes[index] = static_cast<char>(index & 255u);
      const auto expected = sha256_hex(bytes);
      std::istringstream input{bytes};
      require(detail::sha256_stream_bounded(input, size) == expected, "stream chunk boundaries changed binary-byte hashing");
      if (size)
      {
        std::istringstream bounded{bytes};
        require(!detail::sha256_stream_bounded(bounded, size - 1), "stream hashing certified bytes beyond its caller's limit");
      }
    }
    FailedRead failure; std::istream failed{&failure};
    require(!detail::sha256_stream_bounded(failed, 65536), "a partial read failure certified a stream prefix");
    std::istringstream alreadyFailed{"abc"}; alreadyFailed.setstate(std::ios::badbit);
    require(!detail::sha256_stream_bounded(alreadyFailed, 3), "a failed input stream was certified");
    std::istringstream offset{"prefixabc"}; offset.seekg(6);
    require(detail::sha256_stream_bounded(offset, 3) == sha256_hex("abc"), "stream hashing ignored the caller's established read position");
    std::cout << checks << " opened-stream content identity checks passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
