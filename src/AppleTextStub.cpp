#include "AppleTextStub.hpp"
#include <algorithm>
#include <iterator>
#include <optional>
#include <set>
#include <utility>

namespace vix::engine::native::detail
{
  namespace
  {
    std::string_view trim(std::string_view text)
    {
      while (!text.empty() && (text.front() == ' ' || text.front() == '\r' || text.front() == '\n')) text.remove_prefix(1);
      while (!text.empty() && (text.back() == ' ' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
      return text;
    }
    bool has(const std::vector<std::string> &values, std::string_view value)
    { return std::find(values.begin(), values.end(), value) != values.end(); }
    template<std::size_t N> bool one_of(std::string_view text, const char *const (&values)[N])
    { return std::find(std::begin(values), std::end(values), text) != std::end(values); }
    struct Field
    {
      std::size_t indentation{0};
      bool record{false}, list{false}, block{false};
      std::string key;
      std::vector<std::string> values;
    };

    // Deliberately bounded scalar grammar. Unsupported YAML features cannot
    // conceal a dependency-bearing field from this metadata reader.
    std::optional<std::string> scalar(std::string_view &text, bool list)
    {
      text = trim(text);
      if (text.empty()) return std::nullopt;
      std::string value;
      if (text.front() == '\'' || text.front() == '"')
      {
        const auto quote = text.front(); text.remove_prefix(1); bool closed = false;
        while (!text.empty())
        {
          const auto c = text.front(); text.remove_prefix(1);
          // YAML folds multiline quoted scalars. Do not retain different path
          // bytes from those the linker would consume; this subset rejects them.
          if (c == '\n' || c == '\r') return std::nullopt;
          if (c == quote)
          {
            if (quote == '\'' && text.starts_with('\'')) { value.push_back('\''); text.remove_prefix(1); continue; }
            closed = true; break;
          }
          if (c == '\\' && quote == '"')
          {
            if (text.empty() || (text.front() != '\\' && text.front() != '"' && text.front() != '/')) return std::nullopt;
            value.push_back(text.front()); text.remove_prefix(1);
          }
          else value.push_back(c);
          if (value.size() > 16384) return std::nullopt;
        }
        if (!closed) return std::nullopt;
      }
      else
      {
        auto end = text.find_first_of(list ? ",]" : "\n");
        if (end == text.npos) end = text.size();
        const auto part = trim(text.substr(0, end));
        if (part.empty() || part.size() > 16384 || part.find_first_of("[]{}&*!|>'\"\\#\r") != part.npos ||
            part.find(": ") != part.npos || part.find('\n') != part.npos) return std::nullopt;
        value = part; text.remove_prefix(end);
      }
      text = trim(text);
      return value;
    }

    bool values(Field &field, std::string_view text, std::size_t &count)
    {
      text = trim(text);
      if (text.empty()) { field.block = true; return true; }
      field.list = text.front() == '[';
      if (field.list) text.remove_prefix(1);
      if (field.list && trim(text) == "]") return true;
      for (;;)
      {
        const auto value = scalar(text, field.list);
        if (!value || ++count > 262144) return false;
        field.values.push_back(*value);
        if (!field.list) return text.empty();
        if (text == "]") return true;
        if (!text.starts_with(',')) return false;
        text.remove_prefix(1); text = trim(text);
        if (text == "]") return true;
      }
    }

    bool finish_document(const std::vector<Field> &fields, AppleTextStubDocument &document, std::string &issue)
    {
      std::set<std::string> topKeys, recordKeys;
      std::string section;
      std::size_t recordIndent = 0;
      AppleTextStubReexports reexport;
      bool record = false;
      const auto finishRecord = [&]() {
        if (!record) return true;
        if (section == "reexported-libraries")
        {
          if (reexport.targets.empty() || reexport.libraries.empty() ||
              reexport.targets.size() > 64 || reexport.libraries.size() > 256 ||
              document.reexports.size() >= 256)
          { issue = "SDK text-stub reexport group exceeds target/library limits or is incomplete"; return false; }
          document.reexports.push_back(std::move(reexport)); reexport = {};
        }
        recordKeys.clear(); record = false; return true;
      };
      bool version = false;
      for (const auto &field : fields)
      {
        if (!field.indentation)
        {
          if (!finishRecord() || field.record) return false;
          if (!topKeys.insert(field.key).second)
          { issue = "duplicate SDK text-stub field: " + field.key; return false; }
          recordIndent = 0; section.clear();
          if (field.key == "tbd-version")
          {
            version = !field.block && !field.list && field.values == std::vector<std::string>{"4"};
            if (!version) { issue = "unsupported SDK text-stub tbd-version; expected version 4"; return false; }
          }
          else if (field.key == "targets")
          {
            if (!field.list || field.values.empty() || field.values.size() > 64) return false;
            document.targets = field.values;
          }
          else if (field.key == "install-name")
          {
            if (field.block || field.list || field.values.size() != 1 || field.values.front().empty() || field.values.front().size() > 4096) return false;
            document.installName = field.values.front();
          }
          else if (one_of(field.key, {"exports", "re-exports", "undefineds", "reexported-libraries", "allowable-clients", "parent-umbrella", "uuids"}))
          {
            if (!field.block && !(field.list && field.values.empty())) return false;
            section = field.key;
          }
          else if (field.key == "flags") { if (!field.list) return false; }
          else if (one_of(field.key, {"current-version", "compatibility-version", "swift-abi-version"}))
          { if (field.block || field.list || field.values.size() != 1) return false; }
          else { issue = "unsupported SDK text-stub field: " + field.key; return false; }
          continue;
        }
        if (section.empty() || field.block) return false;
        if (field.record)
        {
          if (!finishRecord() || (recordIndent && recordIndent != field.indentation)) return false;
          recordIndent = field.indentation; record = true;
        }
        else if (!record || field.indentation != recordIndent + 2) return false;
        if (!recordKeys.insert(field.key).second)
        { issue = "duplicate SDK text-stub record field: " + field.key; return false; }
        if (section == "reexported-libraries")
        {
          if (!field.list) return false;
          if (field.key == "targets") reexport.targets = field.values;
          else if (field.key == "libraries") reexport.libraries = field.values;
          else return false;
        }
        else if (section == "uuids")
        { if ((field.key != "target" && field.key != "value") || field.list || field.values.size() != 1) return false; }
        else if (field.key == "targets") { if (!field.list || field.values.empty() || field.values.size() > 64) return false; }
        else if (section == "parent-umbrella")
        { if (field.key != "umbrella" || field.list || field.values.size() != 1) return false; }
        else if (section == "allowable-clients")
        { if (field.key != "clients" || !field.list) return false; }
        else if (!one_of(field.key, {"symbols", "objc-classes", "objc-eh-types", "objc-ivars", "weak-symbols", "thread-local-symbols"}) || !field.list) return false;
      }
      if (!finishRecord() || !version || document.installName.empty() || document.targets.empty()) return false;
      std::set<std::string> targets;
      for (const auto &target : document.targets)
        if (target.empty() || target.size() > 128 || target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != target.npos ||
            !targets.insert(target).second) return false;
      for (const auto &group : document.reexports)
        for (const auto &target : group.targets) if (!has(document.targets, target)) return false;
      return true;
    }
  }

  AppleTextStub parse_apple_text_stub(std::string_view bytes)
  {
    AppleTextStub result;
    const auto fail = [&](std::string issue) { result.issue = std::move(issue); return result; };
    if (bytes.empty() || bytes.size() > 4 * 1024 * 1024) return fail("SDK text stub exceeds its size limit or is empty");
    auto leading = bytes;
    if (leading.starts_with("\xef\xbb\xbf")) leading.remove_prefix(3);
    const auto first = leading.find_first_not_of(" \t\r\n");
    if (first != leading.npos && (leading[first] == '{' || leading[first] == '[')) return parse_apple_json_text_stub(bytes);
    for (const auto c : bytes)
      if ((static_cast<unsigned char>(c) < 32 && c != '\r' && c != '\n') || c == '\x7f')
        return fail("SDK text stub contains unsupported control bytes");
    std::vector<Field> fields;
    std::size_t scalarCount = 0, fieldCount = 0;
    bool open = false;
    const auto finish = [&]() {
      if (!open) return true;
      AppleTextStubDocument document;
      if (!finish_document(fields, document, result.issue)) return false;
      result.documents.push_back(std::move(document)); fields.clear(); open = false; return true;
    };
    while (!bytes.empty())
    {
      const auto newline = bytes.find('\n');
      auto line = bytes.substr(0, newline);
      bytes.remove_prefix(newline == bytes.npos ? bytes.size() : newline + 1);
      if (line.ends_with('\r')) line.remove_suffix(1);
      auto text = trim(line);
      if (text.empty() || text.starts_with('#')) continue;
      if (text == "--- !tapi-tbd")
      {
        if (line != text || result.documents.size() >= 128) return fail("invalid or excessive SDK text-stub documents");
        if (!finish()) return fail(result.issue.empty() ? "invalid SDK text-stub document" : result.issue);
        if (result.documents.size() >= 128) return fail("excessive SDK text-stub documents");
        open = true; continue;
      }
      if (text == "...")
      {
        if (line != text || !open) return fail("invalid SDK text-stub document end");
        if (!finish()) return fail(result.issue.empty() ? "invalid SDK text-stub document end" : result.issue);
        continue;
      }
      if (!open || ++fieldCount > 65536 || text.starts_with("---")) return fail("unsupported SDK text-stub format or field limit");
      Field field; field.indentation = static_cast<std::size_t>(text.data() - line.data());
      if (text.starts_with("- ")) { field.record = true; text.remove_prefix(2); }
      const auto colon = text.find(':');
      if (colon == text.npos || !colon) return fail("invalid SDK text-stub mapping");
      const auto key = text.substr(0, colon);
      if (key.find_first_not_of("abcdefghijklmnopqrstuvwxyz-") != key.npos) return fail("unsupported SDK text-stub mapping key");
      field.key = key; text.remove_prefix(colon + 1); text = trim(text);
      // Flow lists may span lines; quoted delimiters do not end the list.
      std::string value{text};
      if (text.starts_with('['))
      {
        char quote = 0;
        std::size_t cursor = 1;
        const auto closed = [&]() {
          for (; cursor < value.size(); ++cursor)
          {
            const auto c = value[cursor];
            if (quote)
            {
              if (quote == '"' && c == '\\') { ++cursor; continue; }
              if (c == quote)
              {
                if (quote == '\'' && cursor + 1 < value.size() && value[cursor + 1] == '\'') { ++cursor; continue; }
                quote = 0;
              }
            }
            else if (c == '\'' || c == '"') quote = c;
            else if (c == ']') return true;
          }
          return false;
        };
        while (!closed())
        {
          if (bytes.empty()) return fail("truncated SDK text-stub list");
          const auto end = bytes.find('\n'); const auto continuation = trim(bytes.substr(0, end));
          value.push_back('\n'); value.append(continuation);
          bytes.remove_prefix(end == bytes.npos ? bytes.size() : end + 1);
        }
      }
      if (!values(field, value, scalarCount)) return fail("unsupported or malformed SDK text-stub scalar/list");
      fields.push_back(std::move(field));
    }
    if (!finish() || result.documents.empty())
      return fail(result.issue.empty() ? "invalid or incomplete SDK text-stub document" : result.issue);
    return result;
  }
}
