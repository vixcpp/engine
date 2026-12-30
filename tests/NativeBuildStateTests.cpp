#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/ContentHash.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

int main()
{
  using namespace vix::engine;
  using namespace vix::engine::native;
  namespace fs = std::filesystem;
  assert(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  assert(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  vix::engine::native::detail::CompilerToolQueryDirectory temporary;
  assert(!temporary.path.empty());
  const auto root = temporary.path;
  for (const auto &[size, expected] : std::vector<std::pair<std::size_t, std::string>>{
    {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
    {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
    {63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
    {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
    {65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
    {119, "31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb"},
    {120, "2f3d335432c70b580af0e8e1b3674a7c020d683aa5f73aaaedfdc55af904c21c"},
    {127, "c57e9278af78fa3cab38667bef4ce29d783787a2f731d4e12200270f0c32320a"},
    {128, "6836cf13bac400e9105071cd6af47084dfacad4e5e302c94bfed24e013afb73e"},
    {65535, "6e1bebca6a8229364a162a72ef064826c4cd7457bf54f190ef782bd9deff3e42"},
    {65536, "bf718b6f653bebc184e1479f1935b8da974d701b893afcf49e701f3e2f9f9c5a"},
    {65537, "008ffc88d3c96a9f307524eb361e47c5222a887fc45fa0c1fb8d429c5c23b430"},
    {1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"},
  })
  {
    const std::string content(size, 'a');
    assert(sha256_hex(content) == expected);
    { std::ofstream output(root / "bytes", std::ios::binary); output << content; }
    assert(sha256_file(root / "bytes") == std::optional<std::string>{expected});
  }
  assert(!sha256_file(root));
  assert(!sha256_file(root / "missing"));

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
  auto macroTools = tools;
  macroTools.predefinedMacrosIdentity = sha256_hex("#define SELECTED 41\n");
  const auto macroContext = make_native_build_state_context(root, "Release", "host", macroTools,
      "native-engine", SanitizerMode::None);
  assert(macroContext.id != context.id);
  macroTools.predefinedMacrosIdentity = sha256_hex("#define SELECTED 42\n");
  const auto changedMacros = make_native_build_state_context(root, "Release", "host", macroTools,
      "native-engine", SanitizerMode::None);
  assert(changedMacros.id != macroContext.id);
  assert(native_build_context_metadata(changedMacros, "").find(macroTools.predefinedMacrosIdentity) != std::string::npos);
  auto unicodeTools = tools;
  unicodeTools.sysroot = root / fs::path{u8"SDK space é"};
  unicodeTools.observedSysroot = unicodeTools.sysroot;
  unicodeTools.resolvedSysroot = unicodeTools.sysroot;
  unicodeTools.probeInputHashes.emplace(unicodeTools.sysroot / fs::path{u8"header é.hpp"}, sha256_hex("observed header"));
  const auto unicode = make_native_build_state_context(root, "Release", "host", unicodeTools, "native-engine", SanitizerMode::None);
  const auto sdkBytes = unicodeTools.sysroot.generic_u8string();
  assert(native_build_context_metadata(unicode, "").find(std::string{sdkBytes.begin(), sdkBytes.end()}) != std::string::npos);
  unicodeTools.sysroot = root / fs::path{u8"different SDK é"};
  assert(make_native_build_state_context(root, "Release", "host", unicodeTools, "native-engine", SanitizerMode::None).id != unicode.id);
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
}
