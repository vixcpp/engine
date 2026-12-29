#include "AppleTextStub.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <utility>

namespace vix::engine::native::detail
{
  namespace
  {
    using Json = nlohmann::json;
    // Stop at the SAX boundary before allocating an unbounded DOM or retaining
    // deeply nested untrusted values. Duplicate keys cannot conceal metadata.
    struct BoundedJson final : nlohmann::json_sax<Json>
    {
      struct Frame { Json value; std::string key; std::set<std::string> keys; };
      std::vector<Frame> stack;
      Json root;
      bool rooted{false};
      std::size_t nodes{0}, keys{0};
      std::string issue;
      bool fail(std::string message) { issue = std::move(message); return false; }
      bool count() { return ++nodes <= 262144 || fail("JSON SDK text stub exceeds its node limit"); }
      bool text(const std::string &value)
      {
        return (value.size() <= 16384 && std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; })) ||
            fail("JSON SDK text stub contains an excessive string or control bytes");
      }
      bool attach(Json value)
      {
        if (stack.empty())
        { if (rooted) return fail("JSON SDK text stub has multiple roots"); root = std::move(value); rooted = true; return true; }
        auto &frame = stack.back();
        if (frame.value.is_array()) frame.value.push_back(std::move(value));
        else
        {
          if (frame.key.empty()) return fail("JSON SDK text stub has an invalid mapping");
          frame.value.emplace(std::move(frame.key), std::move(value)); frame.key.clear();
        }
        return true;
      }
      bool scalar(Json value) { return count() && attach(std::move(value)); }
      bool null() override { return scalar(nullptr); }
      bool boolean(bool value) override { return scalar(value); }
      bool number_integer(number_integer_t value) override { return scalar(value); }
      bool number_unsigned(number_unsigned_t value) override { return scalar(value); }
      bool number_float(number_float_t, const string_t &) override { return fail("JSON SDK text stub requires integer numeric fields"); }
      bool string(string_t &value) override { return text(value) && scalar(std::move(value)); }
      bool binary(binary_t &) override { return fail("JSON SDK text stub cannot contain binary values"); }
      bool start(bool object)
      {
        if (stack.size() >= 16 || !count()) return fail("JSON SDK text stub exceeds its depth/node limit");
        stack.push_back({object ? Json::object() : Json::array(), {}, {}}); return true;
      }
      bool start_object(std::size_t) override { return start(true); }
      bool start_array(std::size_t) override { return start(false); }
      bool key(string_t &value) override
      {
        if (stack.empty() || !stack.back().value.is_object() || value.empty() || value.size() > 128 || !text(value) || ++keys > 65536)
          return fail("JSON SDK text stub has an invalid key or exceeds its field limit");
        if (!stack.back().keys.insert(value).second) return fail("duplicate JSON SDK text-stub field: " + value);
        stack.back().key = std::move(value); return true;
      }
      bool end()
      {
        if (stack.empty() || !stack.back().key.empty()) return fail("JSON SDK text stub has an incomplete mapping");
        auto value = std::move(stack.back().value); stack.pop_back(); return attach(std::move(value));
      }
      bool end_object() override { return end(); }
      bool end_array() override { return end(); }
      bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override
      { return fail("malformed or truncated JSON SDK text stub"); }
    };

    bool fields(const Json &object, std::initializer_list<std::string_view> allowed, std::string &issue)
    {
      if (!object.is_object()) { issue = "JSON SDK text stub requires an object"; return false; }
      for (const auto &entry : object.items())
        if (std::find(allowed.begin(), allowed.end(), entry.key()) == allowed.end())
        { issue = "unsupported JSON SDK text-stub field: " + entry.key(); return false; }
      return true;
    }
    bool string_array(const Json &value, std::size_t limit, std::vector<std::string> *output = nullptr)
    {
      if (!value.is_array() || value.size() > limit) return false;
      for (const auto &entry : value)
      {
        if (!entry.is_string() || entry.get_ref<const std::string &>().empty()) return false;
        if (output) output->push_back(entry.get<std::string>());
      }
      return true;
    }
    bool targets(const Json &record, const std::vector<std::string> &all, std::vector<std::string> &selected)
    {
      if (!record.contains("targets")) { selected = all; return true; }
      if (!string_array(record["targets"], 64, &selected)) return false;
      std::set<std::string> seen;
      for (const auto &target : selected)
        if (std::find(all.begin(), all.end(), target) == all.end() || !seen.insert(target).second) return false;
      return true;
    }
    bool library(const Json &value, AppleTextStubDocument &document, std::string &issue)
    {
      if (!fields(value, {"target_info", "install_names", "current_versions", "compatibility_versions", "swift_abi", "flags",
          "parent_umbrellas", "allowable_clients", "reexported_libraries", "exported_symbols", "reexported_symbols", "undefined_symbols", "rpaths"}, issue)) return false;
      if (!value.contains("target_info") || !value["target_info"].is_array() || value["target_info"].empty() || value["target_info"].size() > 64)
      { issue = "JSON SDK text stub requires 1..64 target_info entries"; return false; }
      std::set<std::string> known;
      for (const auto &target : value["target_info"])
      {
        if (!fields(target, {"target", "min_deployment"}, issue) || !target.contains("target") || !target["target"].is_string() ||
            target["target"].get_ref<const std::string &>().empty() ||
            (target.contains("min_deployment") && !target["min_deployment"].is_string())) return false;
        const auto name = target["target"].get<std::string>();
        if (!known.insert(name).second) { issue = "duplicate JSON SDK text-stub target"; return false; }
        document.targets.push_back(name);
      }
      if (!value.contains("install_names") || !value["install_names"].is_array() || value["install_names"].empty() || value["install_names"].size() > 64)
      { issue = "JSON SDK text stub requires bounded install_names"; return false; }
      for (const auto &name : value["install_names"])
      {
        std::vector<std::string> selected;
        if (!fields(name, {"targets", "name"}, issue) || !targets(name, document.targets, selected) || !name.contains("name") ||
            !name["name"].is_string() || name["name"].get_ref<const std::string &>().empty()) return false;
        const auto id = name["name"].get<std::string>();
        if (!document.installName.empty() && document.installName != id)
        { issue = "JSON SDK text stub has conflicting target-specific install_names; selected-linker name semantics require one identity"; return false; }
        document.installName = id;
      }
      for (const auto &section : value.items())
      {
        const auto &key = section.key();
        if (key == "target_info" || key == "install_names") continue;
        if (!section.value().is_array() || section.value().size() > 256)
        { issue = "JSON SDK text-stub section exceeds its group limit or is not an array: " + key; return false; }
        for (const auto &record : section.value())
        {
          std::vector<std::string> selected;
          if (!record.is_object() || !targets(record, document.targets, selected)) return false;
          if (key == "exported_symbols" || key == "reexported_symbols" || key == "undefined_symbols")
          {
            if (!fields(record, {"targets", "text", "data"}, issue) || (!record.contains("text") && !record.contains("data"))) return false;
            for (const auto *segment : {"text", "data"})
              if (record.contains(segment))
              {
                if (!fields(record[segment], {"global", "weak", "thread_local", "objc_class", "objc_eh_type", "objc_ivar"}, issue)) return false;
                for (const auto &symbols : record[segment].items())
                  if (!string_array(symbols.value(), 262144)) return false;
              }
            continue;
          }
          const auto member = key == "current_versions" || key == "compatibility_versions" ? "version" : key == "swift_abi" ? "abi" :
              key == "flags" ? "attributes" : key == "parent_umbrellas" ? "umbrella" : key == "allowable_clients" ? "clients" :
              key == "reexported_libraries" ? "names" : "paths";
          if (!fields(record, {"targets", member}, issue) || !record.contains(member)) return false;
          const auto &data = record[member];
          if (key == "swift_abi")
          { if (!data.is_number_unsigned() || data.get<std::uint64_t>() > 255) return false; }
          else if (key == "current_versions" || key == "compatibility_versions" || key == "parent_umbrellas")
          { if (!data.is_string() || data.get_ref<const std::string &>().empty()) return false; }
          else
          {
            std::vector<std::string> libraries;
            if (!string_array(data, key == "reexported_libraries" ? 256u : 262144u,
                key == "reexported_libraries" ? &libraries : nullptr)) return false;
            if (key == "reexported_libraries") document.reexports.push_back({std::move(selected), std::move(libraries)});
          }
        }
      }
      return true;
    }
  }

  AppleTextStub parse_apple_json_text_stub(std::string_view bytes)
  {
    AppleTextStub result;
    if (bytes.empty() || bytes.size() > 4 * 1024 * 1024)
    { result.issue = "JSON SDK text stub exceeds its size limit or is empty"; return result; }
    BoundedJson parsed;
    if (!Json::sax_parse(bytes.begin(), bytes.end(), &parsed) || !parsed.rooted || !parsed.stack.empty())
    { result.issue = parsed.issue.empty() ? "invalid JSON SDK text stub" : parsed.issue; return result; }
    const auto &root = parsed.root;
    if (!fields(root, {"tapi_tbd_version", "main_library", "libraries"}, result.issue)) return result;
    if (!root.contains("tapi_tbd_version") || !root["tapi_tbd_version"].is_number_unsigned() || root["tapi_tbd_version"] != 5)
    { result.issue = "unsupported JSON SDK text-stub tapi_tbd_version; expected integer version 5"; return result; }
    if (!root.contains("main_library")) { result.issue = "JSON SDK text stub has no main_library"; return result; }
    const auto add = [&](const Json &value) {
      AppleTextStubDocument document;
      if (!library(value, document, result.issue))
      { if (result.issue.empty()) result.issue = "invalid JSON SDK text-stub library metadata"; return false; }
      result.documents.push_back(std::move(document)); return true;
    };
    if (!add(root["main_library"])) return result;
    if (root.contains("libraries"))
    {
      if (!root["libraries"].is_array() || root["libraries"].size() > 127)
      { result.issue = "JSON SDK text stub exceeds its embedded-document limit"; return result; }
      for (const auto &value : root["libraries"]) if (!add(value)) return result;
    }
    return result;
  }
}
