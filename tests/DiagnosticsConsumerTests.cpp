#include <vix/diagnostics/Catalog.hpp>
#include <vix/diagnostics/BuildAnalysis.hpp>
#include <vix/diagnostics/CompilerAnalysis.hpp>
#include <vix/diagnostics/LinkerAnalysis.hpp>
#include <vix/diagnostics/RuntimeAnalysis.hpp>
#include <vix/diagnostics/SourceMap.hpp>

#include <stdexcept>
#include <future>
#include <array>
#include <csignal>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#define check(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

int main(int argc, char **argv)
{
  namespace d = vix::diagnostics;
  if (argc == 2 && std::string_view(argv[1]) == "--test-compiler")
  {
#ifdef VIX_DIAGNOSTICS_TEST_COMPILER
    constexpr std::string_view compiler = VIX_DIAGNOSTICS_TEST_COMPILER;
    // A NUL-terminated path retains spaces, Unicode and embedded newlines.
    std::cout.write(compiler.data(), static_cast<std::streamsize>(compiler.size()));
    std::cout.put('\0');
    return std::cout ? 0 : 1;
#else
    std::cerr << "The native fixture compiler path was not configured\n";
    return 2;
#endif
  }
  if (argc == 2 && std::string_view(argv[1]) == "--analyze-compiler")
  {
    const std::string output(std::istreambuf_iterator<char>{std::cin},
                             std::istreambuf_iterator<char>{});
    auto analysis = d::analyze_compiler_output(output);
    const auto linker = d::analyze_linker_output(output);
    for (const auto &finding : analysis.batch.findings)
    {
      const auto *entry = d::find_catalog_entry(finding.identity);
      std::cout << (entry ? entry->code : d::fallback_entry(d::Category::compiler).code)
                << '\n';
    }
    for (const auto &finding : linker.findings)
    {
      const auto *entry = d::find_catalog_entry(finding.identity);
      std::cout << (entry ? entry->code : d::fallback_entry(d::Category::linker).code)
                << '\n';
    }
    return (analysis.batch.complete && linker.complete) ? 0 : 2;
  }
  check(d::catalog_is_unique());
  const std::string compilerLog =
    "notebook temporary.cpp:24:8: error: missing_name was not declared in this scope\n"
    "notebook temporary.cpp:21:4: note: candidate declared here\n"
    "other.cpp:3: warning: unused variable 'x' [-Wunused-variable]\n";
  auto compiler = d::analyze_compiler_output(compilerLog);
  check(compiler.batch.complete && compiler.batch.findings.size() == 2);
  check(compiler.batch.findings[0].identity == "compiler.undeclared_name");
  check(compiler.batch.findings[0].primary->line == 24);
  check(compiler.batch.findings[0].related.size() == 1);
  check(compiler.batch.findings[1].severity == d::Severity::warning);
  const auto msvc = d::analyze_compiler_output(
    "C:\\project dir\\main.cpp(12,8): error C2065: 'missing': undeclared identifier\r\n");
  check(msvc.batch.findings.size() == 1 &&
        msvc.batch.findings[0].identity == "compiler.undeclared_name" &&
        msvc.batch.findings[0].primary->line == 12);
  const auto clangCl = d::analyze_compiler_output(
    "C:\\project dir\\main.cpp(1,2): error: intentional toolchain check\r\n"
    "C:\\project dir\\decl.hpp(7,3): note: candidate declared here\r\n"
    "C:\\project dir\\main.cpp(4): warning: unused variable 'x' [-Wunused-variable]\r\n");
  check(clangCl.batch.complete && clangCl.batch.findings.size() == 2);
  check(clangCl.batch.findings[0].title == "intentional toolchain check" &&
        clangCl.batch.findings[0].primary->line == 1 && clangCl.batch.findings[0].primary->column == 2);
  check(clangCl.batch.findings[0].related.size() == 1 && clangCl.batch.findings[0].related[0].location.line == 7);
  check(clangCl.batch.findings[1].severity == d::Severity::warning && !clangCl.batch.findings[1].primary->column);
  const auto appleClang = d::analyze_compiler_output(
    "/project with spaces/main.cpp:5:3: error: use of undeclared identifier 'missing'\n");
  check(appleClang.batch.findings.size() == 1 &&
        appleClang.batch.findings[0].identity == "compiler.undeclared_name");
  const auto ownership = d::analyze_compiler_output(
    "main.cpp:4:3: error: use of deleted function 'std::unique_ptr<int>::unique_ptr(const std::unique_ptr<int>&)'\n");
  check(ownership.batch.findings.size() == 1 &&
        ownership.batch.findings[0].identity == "compiler.deleted_function");
  check(!ownership.batch.findings[0].helps.empty() &&
        ownership.batch.findings[0].helps.back().find("std::move") != std::string::npos);

  const std::vector<d::SourceMapping> mappings{
    {"notebook temporary.cpp", "notebook-cell-3", 20, 1, 10, 1, 1}};
  check(d::remap_diagnostic(compiler.batch.findings[0], mappings) == 2);
  const auto &remapped = *compiler.batch.findings[0].primary;
  check(remapped.file == "notebook-cell-3" && remapped.line == 5 &&
         remapped.column == 8 && remapped.original &&
         remapped.original->file == "notebook temporary.cpp" &&
         remapped.original->line == 24);
  check(compiler.batch.findings[0].related[0].location.line == 2);
  check(d::remap_diagnostic(compiler.batch.findings[0], mappings) == 0);
  d::SourceLocation invalid{}; invalid.file = "temporary.cpp"; invalid.line = 0;
  check(!d::remap_location(invalid, mappings));
  d::SourceLocation windows{}; windows.file = "C:\\scratch dir\\generated.cpp"; windows.line = 2; windows.column = 6;
  check(d::remap_location(windows, {{"C:\\scratch dir\\generated.cpp",
    "mémoire:cell-1", 2, 3, 1, 4, 2}}));
  check(windows.file == "mémoire:cell-1" && windows.line == 3 &&
        windows.column == 4 && windows.original &&
        windows.original->column == 6);
  d::SourceLocation outside{}; outside.file = "C:\\scratch dir\\generated.cpp"; outside.line = 3; outside.column = 6;
  check(!d::remap_location(outside, {{"C:\\scratch dir\\generated.cpp",
    "memory", 2, 3, 1, 1, 1}}));

  const auto linker = d::analyze_linker_output(
    "ld: error: undefined reference to `missing()'\n"
    "error LNK2005: duplicate symbol\n");
  check(linker.findings.size() == 2);
  check(linker.findings[0].identity == "linker.unresolved_symbol");
  check(linker.findings[1].identity == "linker.duplicate_symbol");
  check(linker.findings[1].code == "L2001");
  check(d::analyze_build_output("unknown backend failure", true).findings[0].code == "B0000");
  check(d::analyze_build_output("unknown backend output", false).findings.empty());
  const auto incompleteUnknown = d::analyze_build_output(std::string(1024 * 1024 + 1, 'x'), false);
  check(incompleteUnknown.findings.empty() && !incompleteUnknown.complete);
  const auto combined = d::analyze_build_output(
    "main.cpp:1:1: warning: unused variable 'x' [-Wunused-variable]\n"
    "ld: error: undefined reference to 'missing'\n", true);
  check(combined.findings.size() == 2 &&
        combined.findings[0].severity == d::Severity::warning &&
        combined.findings[1].code == "L1001");

  d::ReportInspection report;
  report.status = d::ReportStatus::corroborated;
  report.evidence = "main.cpp:4:8: runtime error: division by zero\n";
  report.findings.push_back({report.evidence.find("runtime error:"),
    report.evidence.size() - report.evidence.find("runtime error:") - 1});
  d::RuntimeEvidence runtime;
  runtime.exitCode = 1;
  runtime.sanitizerReport = &report;
  runtime.sanitizerKind = d::SanitizerKind::undefined;
  auto diagnosed = d::analyze_runtime_evidence(runtime);
  check(diagnosed.findings.size() == 1);
  check(diagnosed.findings[0].identity == "runtime.division_by_zero");
  report.status = d::ReportStatus::missing;
  diagnosed = d::analyze_runtime_evidence(runtime);
  check(diagnosed.findings.size() == 1);
  check(diagnosed.findings[0].identity == "runtime.unrecognized");
  report.status = d::ReportStatus::corroborated;
  report.findings.clear();
  diagnosed = d::analyze_runtime_evidence(runtime);
  check(!diagnosed.complete && diagnosed.findings.size() == 1);
  check(diagnosed.findings[0].identity == "runtime.unrecognized");
  runtime.exitCode.reset();
  runtime.stderrText = "ERROR: AddressSanitizer: heap-use-after-free";
  check(d::analyze_runtime_evidence(runtime).findings.empty());

  struct SanitizerCase
  {
    d::SanitizerKind kind;
    const char *line;
    const char *identity;
  };
  const SanitizerCase cases[] = {
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: heap-use-after-free", "runtime.address_use_after_free"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: heap-buffer-overflow", "runtime.heap_buffer_overflow"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: stack-buffer-overflow", "runtime.stack_buffer_overflow"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: global-buffer-overflow", "runtime.global_buffer_overflow"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: attempting double-free", "runtime.double_free"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: attempting free on address which was not malloc()-ed", "runtime.invalid_free"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: alloc-dealloc-mismatch", "runtime.allocation_deallocation_mismatch"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: stack-use-after-scope", "runtime.stack_use_after_scope"},
    {d::SanitizerKind::address, "ERROR: LeakSanitizer: detected memory leaks", "runtime.memory_leak"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: signed integer overflow", "runtime.undefined_signed_overflow"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: load of null pointer", "runtime.null_pointer_access"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: division by zero", "runtime.division_by_zero"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: index 2 out of bounds for type 'int [2]'", "runtime.array_index_out_of_bounds"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: division of -2 by -1 cannot be represented in type 'int'", "runtime.signed_division_overflow"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: shift exponent 32 is too large for type 'int'", "runtime.shift_exponent_too_large"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: shift exponent -1 is negative", "runtime.negative_shift_exponent"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: load of misaligned address 0x1 which requires 4 byte alignment", "runtime.misaligned_access"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: load of value 2, not a valid value for type 'bool'", "runtime.invalid_bool_representation"},
    {d::SanitizerKind::thread, "WARNING: ThreadSanitizer: data race", "runtime.thread_data_race"},
    {d::SanitizerKind::thread, "WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread)", "runtime.mutex_unlock_without_ownership"},
    {d::SanitizerKind::thread, "WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock)", "runtime.lock_order_inversion"},
    {d::SanitizerKind::address, "ERROR: AddressSanitizer: unknown future report", "runtime.unrecognized"},
    {d::SanitizerKind::undefined, "main.cpp:1:1: runtime error: unknown future report", "runtime.unrecognized"},
    {d::SanitizerKind::thread, "WARNING: ThreadSanitizer: unknown future report", "runtime.unrecognized"},
  };
  std::size_t runtimeCases = 0;
  for (const auto &item : cases)
  {
    d::ReportInspection sample;
    sample.status = d::ReportStatus::corroborated;
    sample.evidence = std::string(item.line) + '\n';
    sample.findings.push_back({0, sample.evidence.size() - 1});
    const auto result = d::sanitizer_diagnostics(sample, item.kind);
    check(result.complete && result.findings.size() == 1 &&
          result.findings[0].identity == item.identity);
    ++runtimeCases;
  }
  check(runtimeCases == 24);
  report.status = d::ReportStatus::mismatched;
  check(d::sanitizer_diagnostics(report, d::SanitizerKind::undefined).findings.empty());
  ++runtimeCases;
  report.status = d::ReportStatus::corroborated;
  report.findings = {{report.evidence.size() + 1, 4}};
  check(!d::sanitizer_diagnostics(report, d::SanitizerKind::undefined).complete);
  ++runtimeCases;
  check(d::analyze_runtime_evidence({0, {}, {}, {}, "ERROR: AddressSanitizer: fake"}).findings.empty());
  ++runtimeCases;
  check(d::analyze_runtime_evidence({{}, SIGABRT, {}, {}, {}}).findings.size() == 1);
  ++runtimeCases;
  check(runtimeCases == 28);
  d::ReportInspection oversized;
  oversized.status = d::ReportStatus::corroborated;
  oversized.evidence.assign(16 * 1024 * 1024 + 1, 'x');
  oversized.findings.push_back({0, 5});
  check(!d::sanitizer_diagnostics(oversized, d::SanitizerKind::address).complete);

  d::CompilerAnalysisOptions bounded;
  bounded.parseLimits.inputBytes = 20;
  check(!d::analyze_compiler_output(compilerLog, bounded).batch.complete);
  check(d::analyze_compiler_output("").batch.findings.empty());
  std::promise<void> start;
  auto ready = start.get_future().share();
  std::array<std::future<bool>, 4> tasks;
  for (auto &task : tasks)
    task = std::async(std::launch::async, [&, ready] {
      ready.wait();
      for (unsigned iteration = 0; iteration < 32; ++iteration)
      {
        const auto analysis = d::analyze_compiler_output(compilerLog);
        if (!analysis.batch.complete || analysis.batch.findings.size() != 2 ||
            analysis.batch.findings[0].identity != "compiler.undeclared_name")
          return false;
      }
      return true;
    });
  start.set_value();
  for (auto &task : tasks) check(task.get());
}
