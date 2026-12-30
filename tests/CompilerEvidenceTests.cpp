#include <vix/diagnostics/CompilerAnalysis.hpp>

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace d = vix::diagnostics;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }

  void check_range(const d::Diagnostic &finding, std::string_view output,
                   std::string_view expected, std::size_t offset, bool complete = true)
  {
    require(finding.evidence.size() == 1, "compiler finding lost its original evidence range");
    const auto &range = finding.evidence.front();
    require(range.source == "compiler output" && range.offset == offset && range.complete == complete,
            "compiler evidence source, offset or completeness changed");
    require(range.offset <= output.size() && range.retainedBytes <= output.size() - range.offset,
            "compiler evidence escaped its original output");
    require(output.substr(range.offset, range.retainedBytes) == expected,
            "compiler evidence points to transformed context instead of original bytes");
  }
}

int main()
{
  try
  {
    const std::string context = "In file included from /project/main.cpp:1:\r\n"
        "/project/header.hpp: In instantiation of 'void example()':\r\n"
        "/project/main.cpp:4:8:   required from here\r\n";
    const std::string line = "/project/header.hpp:12:3: error: static assertion failed: required contract";
    const std::string report = context + line + "\r\n  12 | static_assert(false);\r\n"
        "     | ^~~~~~~~~~~~~\r\n/project/header.hpp:12:3: note: constraint evaluated to false\r\n";
    const auto included = d::analyze_compiler_output(report);
    require(included.batch.complete && included.batch.findings.size() == 1 &&
            included.batch.findings.front().title.find("required contract") != std::string::npos,
            "include/template context lost the semantic compiler finding");
    check_range(included.batch.findings.front(), report, line + "\r", context.size());
    require(included.errors.front().raw.find("included from") != std::string::npos,
            "compatibility presentation context was removed");

    const auto repeatedReport = line + "\n" + line + "\n";
    const auto repeated = d::analyze_compiler_output(repeatedReport);
    require(repeated.batch.findings.size() == 2, "repeated diagnostics were collapsed");
    check_range(repeated.batch.findings[0], repeatedReport, line, 0);
    check_range(repeated.batch.findings[1], repeatedReport, line, line.size() + 1);

    const std::string coloredLine = "\x1b[01m/project/space source.cpp:2:7:\x1b[0m "
        "\x1b[01;31merror:\x1b[0m unknown symbol";
    const auto coloredReport = std::string{"compiler context\n"} + coloredLine + "\n";
    const auto colored = d::analyze_compiler_output(coloredReport);
    require(colored.batch.findings.size() == 1 && colored.batch.findings[0].title == "unknown symbol",
            "ANSI presentation changed the parsed message");
    check_range(colored.batch.findings[0], coloredReport, coloredLine, std::string_view{"compiler context\n"}.size());

    const std::string msvcLine = "C:\\project with spaces\\source.cpp(4,8): error C2338: required contract";
    const auto msvc = d::analyze_compiler_output(msvcLine);
    require(msvc.batch.findings.size() == 1, "MSVC source evidence was not parsed");
    check_range(msvc.batch.findings[0], msvcLine, msvcLine, 0);

    const std::string macroReport = "<command-line>: error: macro failure\n"
        "/virtual/notebook.cpp:5:6: note: in expansion of macro 'BROKEN'\n";
    const auto macro = d::analyze_compiler_output(macroReport);
    require(macro.batch.findings.size() == 1 && macro.batch.findings.front().primary &&
            macro.batch.findings.front().primary->file == "/virtual/notebook.cpp",
            "macro expansion lost its corroborating source location");
    check_range(macro.batch.findings.front(), macroReport,
                std::string_view{macroReport}.substr(0, macroReport.size() - 1), 0);

    d::CompilerAnalysisOptions limit;
    limit.parseLimits.inputBytes = line.size() - 2;
    const auto truncated = d::analyze_compiler_output(line + "\n", limit);
    require(!truncated.batch.complete && truncated.batch.findings.size() == 1,
            "a truncated diagnostic line was presented as complete");
    check_range(truncated.batch.findings[0], line, std::string_view{line}.substr(0, limit.parseLimits.inputBytes), 0, false);

    limit = {};
    limit.parseLimits.findings = 1;
    const auto limited = d::analyze_compiler_output(repeatedReport, limit);
    require(!limited.batch.complete && limited.batch.findings.size() == 1,
            "finding limit lost its incompleteness status");
    check_range(limited.batch.findings[0], repeatedReport, line, 0);
    require(d::analyze_compiler_output({}).batch.findings.empty() &&
            d::analyze_compiler_output("unknown tool output").batch.findings.empty(),
            "unrecognized data invented a located compiler finding");
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
