#include <vix/env/Env.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#endif
namespace fs = std::filesystem;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  void write(const fs::path &path, const std::string &bytes)
  { fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary); file << bytes; require(file.good(), "generator fixture write failed"); }
  std::string read(const fs::path &path)
  { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>{file}, {}}; }
}
int main(int argc, char **argv)
{
  if (argc == 5 && std::string_view{argv[1]} == "--stdout")
  {
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 19;
#endif
    const std::string_view mode{argv[3]};
    if (mode == "large" || mode == "exact")
    {
      const std::string block(4096, 'x');
      const std::size_t blocks = mode == "exact" ? 2048 : 4096;
      for (std::size_t index = 0; index < blocks; ++index)
      { std::cout.write(block.data(), static_cast<std::streamsize>(block.size())); std::cout.flush(); }
    }
    else
    {
      const auto content = read(argv[2]);
      std::cout.write(content.data(), static_cast<std::streamsize>(content.size())); std::cout.flush();
    }
    if (mode == "tamper")
    {
      const auto output = fs::path{argv[4]} / "nested/data.bin";
      write(output, std::string(4096, 'Z'));
    }
    std::cerr << "generator stderr remains evidence\n";
    return mode == "failure" ? 17 : 0;
  }
  if (argc == 3 && std::string_view{argv[1]} == "--stdout-header")
  {
    std::cout << "#pragma once\ninline constexpr int stdout_value=" << read(argv[2]) << ";\n";
    return 0;
  }
  if (argc > 1 && std::string_view{argv[1]} == "--produce")
  {
    if (argc != 7 || std::string_view{argv[5]} != "literal argument with spaces" || vix::env::get_or("EXPECTED") != "literal value") return 18;
    const std::string_view mode{argv[6]};
    if (mode == "wait" || mode == "barrier")
    {
      const fs::path marker{vix::env::get_or("READY")};
      write(fs::path{marker.string() + ".pending"}, "ready"); fs::rename(fs::path{marker.string() + ".pending"}, marker);
      if (mode == "wait") { std::this_thread::sleep_for(std::chrono::seconds{10}); return 0; }
      const auto start = std::chrono::steady_clock::now();
      while (!fs::exists(vix::env::get_or("WAIT_FOR")))
      { if (std::chrono::steady_clock::now() - start > std::chrono::seconds{3}) return 19; std::this_thread::sleep_for(std::chrono::milliseconds{1}); }
    }
    auto bytes = mode == "constant" ? std::string{"constant\n"} : read(argv[2]);
    if (mode == "permissions") bytes = (fs::status(argv[2]).permissions() & fs::perms::owner_exec) != fs::perms::none ? "executable" : "plain";
    write(argv[3], bytes);
    if (mode != "missing") write(argv[4], "header:" + bytes);
    if (mode == "extra") write(fs::path{argv[4]}.parent_path() / "undeclared", "unexpected");
    if (mode == "mutate-input") write(argv[2], "42\n");
    if (mode == "mutate-dependency") write(vix::env::get_or("DEPENDENCY_FILE"), "changed after preparation");
    if (mode == "work") write(fs::current_path() / "intermediate", "private work data");
    if (mode == "block-receipt" && !fs::exists(vix::env::get_or("BLOCK_ONCE")))
    {
      const fs::path receipts{vix::env::get_or("RECEIPT_DIRECTORY")};
      write(vix::env::get_or("BLOCK_ONCE"), "blocked");
      fs::rename(receipts, fs::path{receipts.string() + ".saved"}); write(receipts, "not a directory");
    }
    if (mode == "block-file" && !fs::exists(vix::env::get_or("BLOCK_ONCE")))
    {
      const auto stage = fs::path{argv[4]}.parent_path().parent_path();
      const auto key = stage.filename().string().substr(0, 64);
      const auto blockedPath = fs::path{vix::env::get_or("RECEIPT_DIRECTORY")} / (key + ".json");
      fs::create_directory(blockedPath); write(vix::env::get_or("BLOCKED_PATH"), blockedPath.string());
      write(vix::env::get_or("BLOCK_ONCE"), "blocked");
    }
#ifndef _WIN32
    if (mode == "symlink") { fs::remove(argv[3]); fs::create_symlink(argv[2], argv[3]); }
#endif
#if defined(__linux__) || defined(__APPLE__)
    if (mode == "background")
    {
      const int file = ::open(argv[3], O_WRONLY);
      if (file < 0) return 20;
      const auto child = ::fork();
      if (child < 0) { ::close(file); return 21; }
      if (child == 0)
      {
        ::close(STDIN_FILENO); ::close(STDOUT_FILENO); ::close(STDERR_FILENO);
        const fs::path marker{vix::env::get_or("READY")};
        const auto pending = fs::path{marker.string() + ".pending"};
        write(pending, std::to_string(::getpid())); fs::rename(pending, marker);
        const auto start = std::chrono::steady_clock::now();
        while (!fs::exists(vix::env::get_or("RELEASE")) && std::chrono::steady_clock::now() - start < std::chrono::seconds{5})
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        if (fs::exists(vix::env::get_or("RELEASE")))
        {
          if (::pwrite(file, "99\n", 3, 0) != 3) ::_exit(23);
          write(vix::env::get_or("DONE"), "changed published output");
        }
        ::close(file); ::_exit(0);
      }
      ::close(file);
      const auto start = std::chrono::steady_clock::now();
      while (!fs::exists(vix::env::get_or("READY")) && std::chrono::steady_clock::now() - start < std::chrono::seconds{3})
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      if (!fs::exists(vix::env::get_or("READY"))) return 22;
    }
#endif
    return mode == "failure" ? 17 : 0;
  }
  if (argc == 6 && std::string_view{argv[1]} == "--generate")
  {
    const auto input = read(argv[2]);
    if (input == "timeout") std::this_thread::sleep_for(std::chrono::seconds{10});
    const auto value = input == "41" || input == "constant A" || input == "constant B" ? "41" : "42";
    write(argv[3], std::string{"#pragma once\ninline constexpr int generated_value="} + value + ";\nint from_generated();\n");
    if (input == "fail") return 17;
    write(argv[4], "#include \"generated.hpp\"\nint from_generated(){return generated_value;}\n");
    return std::string_view{argv[5]} == "literal argument with spaces" ? 0 : 18;
  }
  if (argc == 5 && std::string_view{argv[1]} == "--seed")
  {
    const auto value = read(argv[2]);
    write(argv[3], "#pragma once\ninline constexpr int bootstrap_value=" + value + ";\n"); write(argv[4], value); return 0;
  }
  std::cerr << "Invalid generator fixture invocation\n";
  return 2;
}
