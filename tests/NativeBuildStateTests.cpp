#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/ContentHash.hpp>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>

int main()
{
  using namespace vix::engine;
  using namespace vix::engine::native;
  namespace fs = std::filesystem;
  assert(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  assert(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const auto root = fs::temp_directory_path() / ("vix-context-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  NativeToolchainIdentity tools;
  tools.compilerPath = "compiler";
  tools.compilerVersion = "version";
  auto context = make_native_build_state_context(root, "Release", "host", tools,
      "native-engine", SanitizerMode::None);
  const auto debug = make_native_build_state_context(root, "Debug", "host", tools,
      "native-engine", SanitizerMode::None);
  assert(context.id != debug.id);
  const auto address = make_native_build_state_context(root, "Release", "host", tools,
      "native-engine", SanitizerMode::Address);
  assert(context.id != address.id);
  std::string error;
  assert(reset_native_build_state_context(context, error));
  const auto marker = context.backendDir / "owned";
  std::ofstream(marker) << "artifact";
  auto forged = context;
  forged.root = root;
  assert(!reset_native_build_state_context(forged, error));
  assert(fs::exists(marker));
  assert(reset_native_build_state_context(debug, error));
  assert(fs::exists(marker));
  assert(reset_native_build_state_context(context, error));
  assert(!fs::exists(marker));
  assert(fs::exists(debug.backendDir));
  fs::remove_all(root);
}
