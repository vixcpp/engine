#include <vix/engine/BootstrapPlan.hpp>
#include "../src/BootstrapWire.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message)
  {
    ++checks;
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
  }
  template<class Operation> void rejects(Operation operation, const char *message)
  {
    bool rejected = false;
    try { operation(); }
    catch (const std::runtime_error &) { rejected = true; }
    require(rejected, message);
  }
}

int main(int argc, char **argv)
{
  namespace b = vix::engine::bootstrap;
  namespace wire = b::wire;
  require(argc <= 2, "provide at most one historical bootstrap plan");
  for (const std::string value : {"", "-1\n", "+1\n", "01\n", "x\n", "42949672960\n", "2\n"})
  {
    wire::Reader reader{value, "bootstrap fixture"};
    rejects([&] { (void)reader.number(1); }, "malformed or excessive wire number was accepted");
  }
  wire::Reader truncated{"3\nab", "bootstrap fixture"};
  rejects([&] { (void)truncated.text(); }, "truncated length-delimited text was accepted");
  wire::Reader aggregate{"0\n", "bootstrap fixture"};
  aggregate.remaining = 0;
  rejects([&] { (void)aggregate.number(1); }, "reader aggregate field limit was ignored");

  wire::Writer writer{"", "bootstrap fixture"};
  b::Step step;
  step.id = "compile with spaces";
  step.arguments = {"compiler", "", "-DVALUE=literal && data", "C:\\source with spaces\\main.cpp", "/source \xCE\xA9/main.cpp"};
  step.directory = "@source@"; step.outputs = {"objects/main.o", "objects/main.o.d"};
  step.dependencies = {"generate"}; step.environment = {{"FIRST", "value"}, {"SECOND", ""}};
  step.msvcArgumentFile = true; step.machineOutput = true;
  wire::write_step(writer, step);
  wire::Reader reader{writer.bytes, "bootstrap fixture"};
  const auto decoded = wire::read_step(reader);
  require(reader.bytes.empty(), "step decoding left trailing fields");
  require(decoded.id == step.id && decoded.arguments == step.arguments && decoded.directory == step.directory &&
      decoded.outputs == step.outputs && decoded.dependencies == step.dependencies && decoded.environment == step.environment,
      "wire step lost literal bytes, ordering or empty arguments");
  wire::Writer repeated{"", "bootstrap fixture"};
  wire::write_step(repeated, decoded);
  require(repeated.bytes == writer.bytes, "step flags or fields changed during canonical round trip");
  wire::Writer noFields{"", "bootstrap fixture"};
  noFields.remaining = 0;
  rejects([&] { noFields.number(0); }, "writer aggregate field limit was ignored");
  wire::Writer full{"HEADER", "bootstrap fixture"};
  full.append(std::string(b::maximum_plan_bytes - full.bytes.size(), 'x'));
  require(full.bytes.size() == b::maximum_plan_bytes, "writer rejected an exact byte budget");
  rejects([&] { full.append("x"); }, "writer byte budget was exceeded");

  if (argc == 2)
  {
    const auto file = b::path_from_utf8(argv[1]);
    std::ifstream input(file, std::ios::binary);
    require(input.good(), "cannot open historical bootstrap plan");
    std::string bytes(b::maximum_plan_bytes + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto count = static_cast<std::size_t>(input.gcount());
    require(count <= b::maximum_plan_bytes && input.eof() && !input.bad(),
        "historical bootstrap plan is oversized or could not be read completely");
    bytes.resize(count);
    const auto plan = b::decode(bytes);
    require(plan.plan.has_value(), plan.issue.c_str());
    std::string issue;
    require(b::encode(*plan.plan, issue) == std::optional{bytes}, "historical plan wire bytes changed");
  }
  std::cout << checks << " bootstrap wire checks passed\n";
}
