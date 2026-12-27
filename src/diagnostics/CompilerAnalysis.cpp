#include <vix/diagnostics/CompilerAnalysis.hpp>
#include <vix/diagnostics/Catalog.hpp>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace vix::diagnostics
{
  namespace
  {
  bool compiler_reports_missing_header(
      const CompilerError &err,
      const std::optional<std::string> &sourceLine)
  {
    if (err.severity == "fatal error" &&
        err.message.rfind("C1083: Cannot open include file", 0) == 0)
      return true;
    if (err.severity != "fatal error" || !sourceLine)
      return false;
    const auto first = sourceLine->find_first_not_of(" \t");
    if (first == std::string::npos || sourceLine->compare(first, 8, "#include") != 0)
      return false;
    const auto afterDirective = first + 8;
    if (afterDirective < sourceLine->size() &&
        sourceLine->at(afterDirective) != ' ' &&
        sourceLine->at(afterDirective) != '\t' &&
        sourceLine->at(afterDirective) != '<' &&
        sourceLine->at(afterDirective) != '"')
      return false;
    const auto &message = err.message;
    return message.find("No such file or directory") != std::string::npos ||
           message.find("file not found") != std::string::npos;
  }

  bool compiler_reports_error_directive(
      const CompilerError &err,
      const std::optional<std::string> &sourceLine)
  {
    if (err.severity != "error") return false;
    if (err.message.rfind("#error", 0) == 0) return true;
    if (!sourceLine) return false;
    const auto first = sourceLine->find_first_not_of(" \t");
    if (first == std::string::npos || sourceLine->compare(first, 6, "#error") != 0)
      return false;
    const auto afterDirective = first + 6;
    return afterDirective == sourceLine->size() ||
      sourceLine->at(afterDirective) == ' ' || sourceLine->at(afterDirective) == '\t';
  }

  bool compiler_reports_unique_ptr_copy(const CompilerError &err)
  {
    auto message = err.message;
    std::transform(message.begin(), message.end(), message.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool ownershipType = message.find("unique_ptr") != std::string::npos;
    const bool deletedCopy =
      message.find("use of deleted function") != std::string::npos ||
      message.find("call to deleted constructor") != std::string::npos ||
      message.find("attempt to use a deleted function") != std::string::npos ||
      message.find("is deleted") != std::string::npos ||
      message.find("implicitly-deleted") != std::string::npos ||
      message.find("deleted constructor") != std::string::npos ||
      message.find("deleted copy constructor") != std::string::npos;
    const bool copyClue =
      message.find("copy constructor") != std::string::npos ||
      message.find("copy assignment") != std::string::npos ||
      message.find("cannot be copied") != std::string::npos ||
      message.find("unique_ptr(const ") != std::string::npos;
    const bool relatedCopy = std::any_of(err.relatedNotes.begin(),
      err.relatedNotes.end(), [](const auto &note) {
        return note.message.find("unique_ptr(const ") != std::string::npos;
      });
    return ownershipType && deletedCopy && (copyClue || relatedCopy);
  }

  std::string_view compiler_identity(
      const CompilerError &err,
      bool confirmedMissingHeader, bool confirmedErrorDirective)
  {
    const auto &message = err.message;
    if (confirmedMissingHeader)
      return "compiler.missing_header";
    if (confirmedErrorDirective)
      return "compiler.preprocessor_error";
    if (err.severity == "warning")
    {
      if ((message.find("[-Wunused-") != std::string::npos ||
           message.find("[-Wunused]") != std::string::npos) &&
          (message.find("unused variable") != std::string::npos ||
           message.find("unused parameter") != std::string::npos ||
           message.find("defined but not used") != std::string::npos))
        return "compiler.unused_warning";
      return "compiler.unrecognized";
    }
    if (err.severity != "error" && err.severity != "fatal error")
      return "compiler.unrecognized";
    // MSVC diagnostic identifiers are stable evidence even when translated
    // message text differs. Retain the original identifier in the title.
    if (message.rfind("C2065:", 0) == 0) return "compiler.undeclared_name";
    if (message.rfind("C2143:", 0) == 0) return "compiler.syntax";
    if (message.rfind("C2338:", 0) == 0) return "compiler.static_assertion";
    if (message.rfind("C2660:", 0) == 0) return "compiler.no_matching_overload";
    if (message.rfind("C2668:", 0) == 0) return "compiler.ambiguous_overload";
    if (message.rfind("C2248:", 0) == 0) return "compiler.inaccessible_member";
    if (message.rfind("C2280:", 0) == 0) return "compiler.deleted_function";
    if (message.rfind("C3668:", 0) == 0) return "compiler.invalid_override";
    const auto related_reports = [&](std::string_view marker)
    {
      return std::any_of(err.relatedNotes.begin(), err.relatedNotes.end(),
          [&](const auto &note) { return note.message.find(marker) != std::string::npos; });
    };
    const bool instantiated = related_reports("In instantiation of") ||
        related_reports("in instantiation of") ||
        related_reports("In substitution of") ||
        related_reports("in substitution of");
    if (message.find("static assertion failed") != std::string::npos)
      return "compiler.static_assertion";
    if (message.find("assignment of read-only variable") != std::string::npos ||
        (message.find("cannot assign to variable") != std::string::npos &&
         message.find("const-qualified type") != std::string::npos))
      return "compiler.read_only_assignment";
    if (message.find("unknown type name") != std::string::npos ||
        message.find("does not name a type") != std::string::npos)
      return "compiler.invalid_type_name";
    if (message.find("redefinition of ") != std::string::npos)
      return "compiler.redefinition";
    if ((message.find("call of overloaded") != std::string::npos ||
         message.find("call to ") != std::string::npos) &&
        message.find("is ambiguous") != std::string::npos &&
        related_reports("candidate"))
      return "compiler.ambiguous_overload";
    if (message.find("private within this context") != std::string::npos ||
        message.find("protected within this context") != std::string::npos ||
        message.find("is a private member of") != std::string::npos ||
        message.find("is a protected member of") != std::string::npos)
      return "compiler.inaccessible_member";
    if (message.find("use of deleted function") != std::string::npos ||
        message.find("call to deleted function") != std::string::npos ||
        message.find("call to deleted constructor") != std::string::npos)
      return "compiler.deleted_function";
    if (message.find("marked") != std::string::npos &&
        message.find("override") != std::string::npos &&
        (message.find("does not override") != std::string::npos ||
         message.find("hides virtual member function") != std::string::npos))
      return "compiler.invalid_override";
    if ((message.find("request for member") != std::string::npos &&
         message.find("non-class type") != std::string::npos) ||
        (message.find("member reference base type") != std::string::npos &&
         message.find("not a structure or union") != std::string::npos))
      return "compiler.invalid_member_access";
    if ((message.find("no matching function for call") != std::string::npos ||
         message.find("no matching function") != std::string::npos) &&
        (related_reports("constraints not satisfied") ||
         related_reports("does not satisfy")))
      return "compiler.constraint_unsatisfied";
    if (message.find("type/value mismatch at argument") != std::string::npos ||
        message.find("template argument for non-type template parameter must be an expression") != std::string::npos ||
        message.find("template argument for template template parameter must be a class template") != std::string::npos)
      return "compiler.template_argument_kind";
    if ((message.find("need ") != std::string::npos &&
         message.find("typename") != std::string::npos &&
         message.find("dependent scope") != std::string::npos) ||
        message.find("missing 'typename' prior to dependent type name") != std::string::npos)
      return "compiler.dependent_typename_missing";
    if (instantiated &&
        (message.find("not a class, struct, or union type") != std::string::npos ||
         (message.find("cannot be used prior to '::'") != std::string::npos &&
          message.find("has no members") != std::string::npos) ||
         message.find("no type named ") != std::string::npos))
      return "compiler.dependent_member_type_invalid";
    if ((message.find("no matching function for call") != std::string::npos ||
         message.find("no matching function") != std::string::npos) &&
        (related_reports("substitution failure") ||
         related_reports("substitution failed") ||
         related_reports("deduction/substitution failed")))
      return "compiler.template_substitution_rejected";
    if (message.find("no matching function for call") != std::string::npos ||
        message.find("no matching function") != std::string::npos ||
        message.find("too few arguments to function") != std::string::npos ||
        message.find("too many arguments to function") != std::string::npos)
      return "compiler.no_matching_overload";
    if (message.find("cannot convert") != std::string::npos ||
        message.find("incompatible type") != std::string::npos ||
        message.find("invalid conversion") != std::string::npos ||
        message.find("narrowing conversion") != std::string::npos ||
        message.find("cannot be narrowed to") != std::string::npos ||
        (message.find("cannot initialize") != std::string::npos &&
         message.find("of type") != std::string::npos &&
         message.find("with") != std::string::npos))
      return "compiler.type_mismatch";
    if (message.find("was not declared in this scope") != std::string::npos ||
        message.find("use of undeclared identifier") != std::string::npos ||
        message.find("has not been declared") != std::string::npos)
      return "compiler.undeclared_name";
    if (message.find("expected primary-expression") != std::string::npos ||
        message.find("expected ‘}’") != std::string::npos ||
        message.find("expected '}'") != std::string::npos ||
        message.find("expected ‘)’") != std::string::npos ||
        message.find("expected ')'") != std::string::npos ||
        message == "expected statement" ||
        message.find("expected ';'") != std::string::npos ||
        message.find("expected ‘;’") != std::string::npos ||
        message.find("expected ',' or ';'") != std::string::npos ||
        message.find("expected ‘,’ or ‘;’") != std::string::npos)
      return "compiler.syntax";
    return "compiler.unrecognized";
  }

  std::optional<std::string> reported_source_line(std::string_view log,
                                                   const CompilerError &err)
  {
    if (err.line <= 0 || err.column <= 0) return std::nullopt;
    const std::string prefix = err.file + ":" + std::to_string(err.line) + ":";
    const auto start = log.find(prefix);
    if (start == std::string_view::npos) return std::nullopt;
    const auto after = log.find('\n', start);
    if (after == std::string_view::npos) return std::nullopt;
    std::size_t cursor = after + 1;
    const std::string lineNumber = std::to_string(err.line);
    for (unsigned next = 0; next < 3 && cursor < log.size(); ++next)
    {
      const auto end = log.find('\n', cursor);
      const auto line = log.substr(cursor, end == std::string_view::npos ?
        log.size() - cursor : end - cursor);
      const auto first = line.find_first_not_of(' ');
      if (first != std::string_view::npos &&
          line.substr(first).starts_with(lineNumber + " | "))
      {
        auto excerpt = line.substr(first + lineNumber.size() + 3);
        if (excerpt.size() > 4096) return std::nullopt;
        return std::string(excerpt);
      }
      if (end == std::string_view::npos) break;
      cursor = end + 1;
    }
    return std::nullopt;
  }

  } // namespace

  CompilerAnalysis analyze_compiler_output(std::string_view output,
                                            CompilerAnalysisOptions options)
  {
    CompilerAnalysis result;
    BoundedParseLimits limits = options.parseLimits;
    limits.includeWarnings = true;
    limits.includeRelatedNotes = true;
    const std::string boundedInput(output.substr(0, limits.inputBytes));
    auto parsed = ClangGccParser::parse_bounded(boundedInput, limits);
    result.batch.complete = parsed.complete && output.size() <= limits.inputBytes;
    std::size_t evidenceCursor = 0;
    for (auto &error : parsed.errors)
    {
      const auto sourceLine = reported_source_line(boundedInput, error);
      Diagnostic finding;
      finding.identity = std::string(compiler_identity(
          error, compiler_reports_missing_header(error, sourceLine),
          compiler_reports_error_directive(error, sourceLine)));
      finding.category = Category::compiler;
      finding.code = catalog_code(finding.identity, Category::compiler);
      finding.domainCode = "CompilerError";
      finding.origin = "compiler";
      finding.basis = ClaimBasis::backend_reported;
      finding.severity = error.severity == "warning" ? Severity::warning : Severity::error;
      finding.title = error.message;
      if (!error.raw.empty())
      {
        const auto offset = boundedInput.find(error.raw, evidenceCursor);
        if (offset != std::string::npos)
        {
          finding.evidence.push_back({"compiler output", offset,
            error.raw.size(), true});
          evidenceCursor = offset + error.raw.size();
        }
      }
      SourceLocation location;
      location.file = error.file;
      if (error.line > 0) location.line = static_cast<std::size_t>(error.line);
      if (error.column > 0) location.column = static_cast<std::size_t>(error.column);
      if (error.endColumn > error.column && error.endColumn > 0)
        location.endColumn = static_cast<std::size_t>(error.endColumn) + 1;
      location.sourceLine = sourceLine;
      location.byteColumnsVerified = location.sourceLine.has_value() &&
        std::all_of(location.sourceLine->begin(), location.sourceLine->end(),
                    [](char byte) { const auto c = static_cast<unsigned char>(byte);
                                    return c >= 32 && c <= 126; });
      finding.primary = std::move(location);
      for (const auto &note : error.relatedNotes)
      {
        RelatedLocation related;
        related.location.file = note.file;
        if (note.line > 0) related.location.line = static_cast<std::size_t>(note.line);
        if (note.column > 0) related.location.column = static_cast<std::size_t>(note.column);
        related.location.role = "compiler note";
        related.message = note.message;
        finding.related.push_back(std::move(related));
      }
      if (finding.identity != "compiler.unrecognized")
        if (const auto *entry = find_catalog_entry(finding.identity))
          finding.helps.emplace_back(entry->helpPolicy);
      if ((finding.identity == "compiler.unrecognized" ||
           finding.identity == "compiler.deleted_function") &&
          compiler_reports_unique_ptr_copy(error))
        finding.helps.emplace_back(
          "use std::move to transfer ownership or pass the std::unique_ptr by reference");
      if (!result.batch.add(std::move(finding), options.diagnosticLimits)) break;
      result.errors.push_back(std::move(error));
    }
    if (!result.batch.complete && !result.batch.findings.empty() &&
        result.batch.findings.back().notes.size() < options.diagnosticLimits.notes)
      result.batch.findings.back().notes.push_back(
          "Compiler diagnostics are incomplete; inspect the retained build log.");
    return result;
  }
} // namespace vix::diagnostics
