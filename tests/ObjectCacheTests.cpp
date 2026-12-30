/**
 *
 *  @file ObjectCacheTests.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2026, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 *  Object cache tests
 *
 */

#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ContentHash.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace vix::engine;

namespace
{
  namespace fs = std::filesystem;

  struct TempDir
  {
    fs::path path;

    TempDir()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() /
            ("vix-engine-object-cache-test-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
             "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated object cache fixture");
    }

    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;

    ~TempDir()
    {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  };

  static void require(bool condition, const std::string &message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }

  static void write_file(const fs::path &path, const std::string &content)
  {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
  }

  static std::string read_file(const fs::path &path)
  {
    std::ifstream in(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(in),
        std::istreambuf_iterator<char>());
  }

  static ObjectCache make_cache(const TempDir &temp)
  {
    return ObjectCache(temp.path / "build", temp.path / "cache" / "objects");
  }

  static BuildTask compile_task(std::string commandHash = "command-hash")
  {
    BuildTask task;
    task.id = "compile:main";
    task.kind = BuildTaskKind::Compile;
    task.commandHash = std::move(commandHash);
    return task;
  }

  static void test_construction_and_paths()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    require(cache.root() == temp.path / "cache" / "objects", "explicit root");
    require(cache.index_path() == cache.root() / "index.vix", "index path");
    require(cache.object_path_for_key("abc") == cache.root() / "abc" / "object.o", "object path");
    require(cache.dependency_path_for_key("abc") == cache.root() / "abc" / "object.d", "dependency path");
    require(cache.ensure_layout(), "layout creation");
    require(fs::is_directory(cache.root()), "layout exists");

    const ObjectCache defaultCache(temp.path / "build");
    require(defaultCache.root().generic_u8string().find(u8".vix/cache/objects") != std::u8string::npos,
            "default root structure");
  }

  static void test_hashing_regression_and_determinism()
  {
    require(ObjectCache::compute_object_key("src/main.cpp", "", "command", "build").empty(),
            "failed input observation cannot produce a cache key");
    const std::string inputHash =
        ObjectCache::compute_input_hash(
            "src/main.cpp",
            {"include/z.hpp", "include/a.hpp", "include/a.hpp"});

    require(inputHash == "0027f91ffed20947", "fixed missing-file input hash");

    const std::string key =
        ObjectCache::compute_object_key(
            "src/main.cpp",
            inputHash,
            "command-hash",
            "build-fingerprint");

    require(key == "ce377869273cc8ff", "fixed object key");
    require(ObjectCache::compute_object_key("src/main.cpp", inputHash, "other-command", "build-fingerprint") ==
                "26d580a3a771b9ed",
            "command hash affects key");
    require(ObjectCache::compute_object_key("src/main.cpp", inputHash, "command-hash", "other-build") ==
                "103c27a2c97a3c09",
            "build fingerprint affects key");

    TempDir temp;
    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path depA = temp.path / "include" / "a.hpp";
    const fs::path depB = temp.path / "include" / "b.hpp";

    write_file(source, "int main() { return 0; }\n");
    write_file(depA, "#pragma once\n");
    write_file(depB, "constexpr int b = 1;\n");

    const std::string first =
        ObjectCache::compute_input_hash(source, {depB, depA, depA});
    const std::string second =
        ObjectCache::compute_input_hash(source, {depA, depB});

    require(first == second, "dependency ordering and duplicates are deterministic");

    write_file(source, "int main() { return 1; }\n");
    require(ObjectCache::compute_input_hash(source, {depA, depB}) != first,
            "source content affects hash");

    write_file(source, "int main() { return 0; }\n");
    write_file(depA, "#pragma once\n#define A 1\n");
    require(ObjectCache::compute_input_hash(source, {depA, depB}) != second,
            "dependency content affects hash");

    require(ObjectCache::compute_input_hash(source, {depA, depB, temp.path / "missing.hpp"}) !=
                ObjectCache::compute_input_hash(source, {depA, depB}),
            "missing dependency affects hash");
  }

  static void test_file_content_identity()
  {
    TempDir temp;
    const fs::path object = temp.path / "object.o";
    write_file(object, "object-A");
    const auto original = ObjectCache::file_content_identity(object);
    require(original.has_value(), "readable object has content identity");
    const auto modified = fs::last_write_time(object);
    write_file(object, "object-B");
    fs::last_write_time(object, modified);
    const auto changed = ObjectCache::file_content_identity(object);
    require(changed && changed != original,
            "same-size change with restored timestamp changes identity");
    write_file(object, "object-A");
    require(ObjectCache::file_content_identity(object) == original,
            "restored bytes recover their original identity");
    require(!ObjectCache::file_content_identity(temp.path / "missing.o"),
            "missing object has no content identity");
    require(!ObjectCache::file_content_identity(temp.path),
            "directory has no content identity");

    InputFingerprintSession bounded;
    const auto limited = bounded.file_content_identity_bounded(object, 8);
    require(limited.has_value(), "exact-size bounded observation failed");
    require(!bounded.file_content_identity_bounded(object, 7), "retained observation bypassed a smaller bound");
    require(bounded.file_content_identity_bounded(object, 8) == limited, "size rejection poisoned independent valid observations");
    const auto empty = temp.path / "empty"; write_file(empty, "");
    require(bounded.file_content_identity_bounded(empty, 0).has_value(), "empty file cannot satisfy a zero-byte bound");
    const auto block = temp.path / "block"; write_file(block, std::string(64 * 1024, 'x'));
    require(bounded.file_content_identity_bounded(block, 64 * 1024).has_value(), "exact chunk-boundary file was rejected");
    require(!bounded.file_content_identity_bounded(block, 64 * 1024 - 1), "chunk-boundary bound was ignored");
    InputFingerprintSession session;
    const auto retained = session.file_content_identity(object);
    require(retained.has_value(), "session observes a regular file");
    require(session.file_content_identity(object) == retained,
            "session reuses the unchanged file identity");
    write_file(object, "object-B");
    fs::last_write_time(object, modified);
    require(session.file_content_identity(object) != retained,
            "session invalidates a same-size replacement with restored mtime");
    require(!session.file_content_identity(temp.path / "missing.o"),
            "session rejects a missing link input");
  }

  static void test_sha256_observation_session()
  {
    TempDir temp;
    const auto file = temp.path / "tool";
    write_file(file, "tool-A");
    const auto modified = fs::last_write_time(file);
    InputFingerprintSession planning;
    const auto first = planning.sha256_file_identity(file);
    require(first == sha256_hex("tool-A"), "SHA observation does not identify exact bytes");
    require(!planning.sha256_file_identity_bounded(file, 5) && planning.sha256_file_identity_bounded(file, 6) == first,
        "bounded SHA session reused a file exceeding the caller's byte limit");
    require(planning.sha256_file_identity(file) == first, "unchanged SHA observation changed its value");
    const auto inputKey = planning.compute_input_hash(file, {});
    require(inputKey == ObjectCache::compute_input_hash(file, {}), "SHA observations changed existing FNV cache keys");
    write_file(file, "tool-B"); fs::last_write_time(file, modified);
    require(planning.sha256_file_identity(file) == sha256_hex("tool-B"), "SHA observation ignored same-size, restored-time mutation");
    require(planning.compute_input_hash(file, {}) == ObjectCache::compute_input_hash(file, {}), "SHA and FNV observations interfered");
    write_file(temp.path / "replacement", "tool-C");
    fs::last_write_time(temp.path / "replacement", modified);
    fs::remove(file); fs::rename(temp.path / "replacement", file);
    require(planning.sha256_file_identity(file) == sha256_hex("tool-C"), "SHA observation ignored replacement of the observed file");
    InputFingerprintSession publication;
    require(publication.sha256_file_identity(file) == sha256_hex("tool-C"), "fresh publication observation reused an earlier phase's bytes");
    require(!publication.sha256_file_identity(temp.path / "missing"), "missing SHA input has a content identity");
    require(!publication.sha256_file_identity(temp.path), "directory has a SHA file identity");
#if defined(__linux__) || defined(__APPLE__)
    write_file(temp.path / "other", "tool-D");
    fs::create_symlink(file, temp.path / "selected");
    require(planning.sha256_file_identity(temp.path / "selected") == sha256_hex("tool-C"), "SHA symlink observation failed");
    fs::remove(temp.path / "selected"); fs::create_symlink(temp.path / "other", temp.path / "selected");
    require(planning.sha256_file_identity(temp.path / "selected") == sha256_hex("tool-D"), "SHA observation ignored a changed symlink target");
#endif
    InputFingerprintSession moved = std::move(planning);
    require(!planning.sha256_file_identity(file) && moved.sha256_file_identity(file) == sha256_hex("tool-C"),
        "moved SHA session lost ownership or retained a second active state");
  }

  static void test_input_fingerprint_session_invalidation()
  {
    TempDir temp;
    const fs::path source = temp.path / "main.cpp";
    const fs::path header = temp.path / "header.hpp";
    const fs::path missing = temp.path / "missing.hpp";
    write_file(source, "int main() { return 0; }\n");
    write_file(header, "constexpr int value = 1;\n");

    InputFingerprintSession session;
    const auto first = session.compute_input_hash(source, {header, missing});
    require(first && *first == ObjectCache::compute_input_hash(source, {header, missing}),
            "session preserves the existing input key");
    require(session.compute_input_hash(source, {header, missing}) == first,
            "unchanged inputs retain the same fingerprint");

    const auto originalTime = fs::last_write_time(header);
    write_file(header, "constexpr int value = 2;\n");
    fs::last_write_time(header, originalTime);
    const auto changed = session.compute_input_hash(source, {header, missing});
    require(changed && changed != first &&
                *changed == ObjectCache::compute_input_hash(source, {header, missing}),
            "same-size content change with restored mtime invalidates the observation");

    const fs::path replacement = temp.path / "replacement.hpp";
    write_file(replacement, "constexpr int value = 3;\n");
    fs::last_write_time(replacement, originalTime);
#ifdef _WIN32
    fs::remove(header);
#endif
    fs::rename(replacement, header);
    const auto replaced = session.compute_input_hash(source, {header, missing});
    require(replaced && replaced != changed &&
                *replaced == ObjectCache::compute_input_hash(source, {header, missing}),
            "replacement inode invalidates the observation");

    write_file(missing, "constexpr int other = 1;\n");
    const auto appeared = session.compute_input_hash(source, {header, missing});
    require(appeared && appeared != replaced &&
                *appeared == ObjectCache::compute_input_hash(source, {header, missing}),
            "new dependency invalidates the missing marker");
    fs::remove(missing);
    require(session.compute_input_hash(source, {header, missing}) == replaced,
            "removed dependency restores the missing marker");

    InputFingerprintSession nextPreparation;
    require(nextPreparation.compute_input_hash(source, {header, missing}) == replaced,
            "new planning pass verifies its own inputs");

#if defined(__linux__) || defined(__APPLE__)
    const fs::path link = temp.path / "link.hpp";
    const fs::path alternative = temp.path / "alternative.hpp";
    write_file(alternative, "constexpr int value = 4;\n");
    fs::create_symlink(header, link);
    const auto linked = session.compute_input_hash(source, {link});
    require(linked && *linked == ObjectCache::compute_input_hash(source, {link}),
            "symlink input matches the existing hash");
    fs::remove(link);
    fs::create_symlink(alternative, link);
    const auto retargeted = session.compute_input_hash(source, {link});
    require(retargeted && retargeted != linked &&
                *retargeted == ObjectCache::compute_input_hash(source, {link}),
            "symlink retargeting invalidates the observation");

    const fs::path linkedParent = temp.path / "linked-parent";
    const fs::path resolvedParent = temp.path / "resolved-parent";
    fs::create_directories(linkedParent);
    fs::create_directories(resolvedParent / "child");
    write_file(linkedParent / "value.hpp", "constexpr int value = 6;\n");
    write_file(resolvedParent / "value.hpp", "constexpr int value = 7;\n");
    fs::create_symlink(resolvedParent / "child", linkedParent / "link");
    const fs::path throughLink = linkedParent / "link" / ".." / "value.hpp";
    const auto throughLinkHash = session.compute_input_hash(source, {throughLink});
    require(throughLinkHash &&
                *throughLinkHash == ObjectCache::compute_input_hash(source, {throughLink}),
            "input observation preserves symlink and parent traversal semantics");
    const auto lexicalOther = linkedParent / "value.hpp";
    const auto both = session.compute_input_hash(source, {throughLink, lexicalOther});
    write_file(lexicalOther, "constexpr int value = 8;\n");
    const auto changedOther = session.compute_input_hash(source, {throughLink, lexicalOther});
    require(both && changedOther && both != changedOther,
        "logical dependencies with equal lexical cancellation lost a distinct input");
    write_file(resolvedParent / "value.hpp", "constexpr int value = 9;\n");
    const auto changedLink = session.compute_input_hash(source, {throughLink, lexicalOther});
    require(changedLink && changedLink != changedOther,
        "symlink/.. dependency content was replaced by a lexical sibling");

    const fs::path hardlink = temp.path / "hardlink.hpp";
    fs::create_hard_link(alternative, hardlink);
    const auto hardlinked = session.compute_input_hash(source, {hardlink});
    write_file(alternative, "constexpr int value = 5;\n");
    const auto mutated = session.compute_input_hash(source, {hardlink});
    require(mutated && mutated != hardlinked &&
                *mutated == ObjectCache::compute_input_hash(source, {hardlink}),
            "hardlink mutation invalidates the observation");

    fs::permissions(header, fs::perms::none, fs::perm_options::replace);
    std::ifstream unreadableFile(header, std::ios::binary);
    if (!unreadableFile)
    {
      InputFingerprintSession unreadableSession;
      require(!unreadableSession.compute_input_hash(source, {header}) &&
                  !unreadableSession.valid(),
              "unreadable input fails instead of restoring a cached object");
    }
    fs::permissions(header, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace);
#endif
    require(session.valid(), "session remains valid after coherent changes");
  }

  static void test_store_read_and_manifest()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path object = temp.path / "build" / "main.o";
    const fs::path dep = temp.path / "build" / "main.d";

    write_file(source, "int main(){}\n");
    write_file(object, "object-bytes");
    write_file(dep, "main.o: main.cpp main.hpp\n");

    require(!cache.store("", source, object, dep, "input", "command"), "empty key store rejected");
    require(!cache.store("missing-object", source, temp.path / "missing.o", dep, "input", "command"),
            "missing object store rejected");

    require(cache.store("key1", source, object, dep, "input", "command"), "store with dep");
    require(cache.exists("key1"), "exists after store");
    write_file(cache.object_path_for_key("unpublished"), "orphan object");
    require(!cache.exists("unpublished"), "object without manifest is not published");
    require(cache.store("key1", source, object, dep, "input", "command"), "repeated store");

    const auto entry = cache.read_entry("key1");
    require(entry.has_value(), "read stored entry");
    require(entry->key == "key1", "entry key");
    require(entry->source == source.lexically_normal(), "entry source");
    require(entry->object == cache.object_path_for_key("key1").lexically_normal(), "entry object");
    require(entry->dependencyFile == cache.dependency_path_for_key("key1").lexically_normal(), "entry dep");
    require(entry->commandHash == "command", "entry command hash");
    require(entry->inputHash == "input", "entry input hash");
    require(entry->finalHash == "key1", "entry final hash");
    require(entry->objectSize == 12, "entry object size");
    require(entry->updatedUnixMs > 0, "entry timestamp");

    write_file(cache.object_path_for_key("key1"), "partial");
    require(!cache.read_entry("key1"), "truncated cached object rejected");
    require(cache.store("key1", source, object, dep, "input", "command"),
            "restore complete cache entry");
    fs::remove(cache.dependency_path_for_key("key1"));
    require(!cache.read_entry("key1"), "missing declared depfile rejected");
    require(cache.store("key1", source, object, dep, "input", "command"),
            "restore complete depfile entry");

    const std::string manifest = read_file(cache.root() / "key1" / "manifest.json");
    require(manifest.find("\"dependency_file\"") != std::string::npos, "manifest dependency field");
    require(manifest.find("\"updated_unix_ms\"") != std::string::npos, "manifest timestamp field");

    write_file(cache.root() / "bad" / "manifest.json", "{not valid json");
    require(!cache.read_entry("bad"), "malformed manifest rejected");

    fs::create_directories(cache.root() / "wrong");
    write_file(cache.root() / "wrong" / "manifest.json", manifest);
    require(!cache.read_entry("wrong"), "mismatched manifest key rejected");

    fs::remove(cache.object_path_for_key("key1"));
    require(!cache.read_entry("key1"), "entry with missing cached object rejected");
  }

  static void test_store_without_dependency_file()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path object = temp.path / "build" / "main.o";
    const fs::path dep = temp.path / "build" / "missing.d";

    write_file(source, "int main(){}\n");
    write_file(object, "object");

    require(cache.store("nodep", source, object, dep, "input", "command"), "store without dep");
    require(cache.read_entry("nodep").has_value(), "read entry without dep");
    require(!fs::exists(cache.dependency_path_for_key("nodep")), "missing dep not materialized in cache");
  }

  static void test_utf8_cache_manifest()
  {
    TempDir temp;
    const ObjectCache cache(temp.path / fs::path{u8"build \u00e9 \u7a7a"},
                            temp.path / fs::path{u8"cache \u00e9 \u7a7a"});
    const auto source = temp.path / fs::path{u8"source \u00e9 \u7a7a.cpp"};
    const auto object = temp.path / fs::path{u8"object \u00e9 \u7a7a.o"};
    const auto dependency = temp.path / fs::path{u8"dependency \u00e9 \u7a7a.d"};
    write_file(source, "int value = 41;\n");
    write_file(object, "object bytes");
    write_file(dependency, "dependency bytes");
    require(cache.store("utf8", source, object, dependency, "input", "command"),
            "store UTF-8 paths without locale conversion");
    const auto entry = cache.read_entry("utf8");
    require(entry && entry->source == source.lexically_normal() &&
                entry->object == cache.object_path_for_key("utf8").lexically_normal() &&
                entry->dependencyFile == cache.dependency_path_for_key("utf8").lexically_normal(),
            "UTF-8 manifest paths round trip exactly");
  }

  static void test_legacy_metadata_requires_content_evidence()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);
    const fs::path object = cache.object_path_for_key("fixture");
    const fs::path dep = cache.dependency_path_for_key("fixture");

    write_file(object, "fixture-object");
    write_file(dep, "fixture.o: fixture.cpp\n");

    require(cache.store("fixture", "src/fixture.cpp", object, dep, "input", "cmd") && cache.read_entry("fixture"),
            "legacy fixture must start from valid content-bound metadata");
    const auto manifestPath = cache.root() / "fixture" / "manifest.json";
    std::istringstream manifest{read_file(manifestPath)};
    std::string legacy, line;
    while (std::getline(manifest, line))
      if (line.find("\"object_content_hash\"") == line.npos && line.find("\"dependency_content_hash\"") == line.npos)
        legacy += line + '\n';
    // Preserve the writer's valid UTF-8/escaped paths, including Windows
    // backslashes. This must test missing evidence, not malformed JSON.
    write_file(manifestPath, legacy);

    require(!cache.read_entry("fixture"), "legacy metadata cannot attest cached output bytes");
    const auto restored = temp.path / "restored.o";
    require(!cache.restore("fixture", restored, temp.path / "restored.d").hit,
            "legacy entry requires a new successful producer");
    require(!fs::exists(restored), "legacy metadata materialized unverified bytes");
    require(cache.store("fixture", "src/fixture.cpp", object, dep, "input", "cmd"),
            "publish content evidence after a successful producer");
    const auto entry = cache.read_entry("fixture");
    require(entry.has_value(), "content-bound metadata is readable");
    require(entry->commandHash == "cmd" && entry->inputHash == "input", "cache key inputs preserved");
    require(entry->objectSize == 14, "fixture object size");
    require(entry->objectContentHash == ObjectCache::file_content_identity(object),
            "metadata records actual published bytes");
    require(cache.restore("fixture", restored, temp.path / "restored.d").hit,
            "content-bound fixture restored");
  }

  static void test_restore()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path object = temp.path / "build" / "main.o";
    const fs::path dep = temp.path / "build" / "main.d";

    write_file(source, "int main(){}\n");
    write_file(object, "object-v1");
    write_file(dep, "main.o: main.cpp\n");

    require(cache.store("restore", source, object, dep, "input", "command"), "store for restore");

    const fs::path restoredObject = temp.path / "out" / "nested" / "main.o";
    const fs::path restoredDep = temp.path / "out" / "nested" / "main.d";
    write_file(restoredObject, "old");

    const ObjectCacheResult result = cache.restore("restore", restoredObject, restoredDep);
    require(result.hit, "restore hit");
    require(result.materializedObject == restoredObject.lexically_normal(), "materialized object path");
    require(result.materializedDependencyFile == restoredDep.lexically_normal(), "materialized dep path");
    require(result.objectContentHash ==
                ObjectCache::file_content_identity(restoredObject),
            "restored bytes match the recorded object identity");
    require(read_file(restoredObject) == "object-v1", "object restored and replaced");
    require(read_file(restoredDep) == "main.o: main.cpp\n", "dep restored");

    const auto unchangedTime = fs::file_time_type::clock::now() - std::chrono::hours(2);
    fs::last_write_time(restoredObject, unchangedTime);
    fs::last_write_time(restoredDep, unchangedTime);
    const auto matching = cache.restore("restore", restoredObject, restoredDep);
    require(matching.hit && matching.objectContentHash == result.objectContentHash,
            "matching files reuse their verified content identity");
    require(fs::last_write_time(restoredObject) == unchangedTime &&
            fs::last_write_time(restoredDep) == unchangedTime,
            "matching files are not republished");

    write_file(restoredObject, "object-v2");
    write_file(restoredDep, "main.o: xxxx.cpp\n");
    require(cache.restore("restore", restoredObject, restoredDep).hit,
            "same-size corruption restore hit");
    require(read_file(restoredObject) == "object-v1" &&
            read_file(restoredDep) == "main.o: main.cpp\n",
            "same-size corruption is replaced from cache");

    require(!cache.restore("missing", restoredObject, restoredDep).hit, "missing key restore miss");

    fs::path badParent = temp.path / "file-parent";
    write_file(badParent, "not a directory");
    require(!cache.restore("restore", badParent / "main.o", temp.path / "x.d").hit,
            "copy failure restore miss");
  }

  static void test_restore_without_dependency_file()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path object = temp.path / "build" / "main.o";
    const fs::path dep = temp.path / "build" / "missing.d";

    write_file(source, "int main(){}\n");
    write_file(object, "object");
    require(cache.store("nodep", source, object, dep, "input", "command"), "store no dep for restore");

    const fs::path restoredObject = temp.path / "out" / "main.o";
    const fs::path restoredDep = temp.path / "out" / "main.d";
    const ObjectCacheResult result = cache.restore("nodep", restoredObject, restoredDep);

    require(result.hit, "restore hit without dep");
    require(read_file(restoredObject) == "object", "object restored without dep");
    require(!fs::exists(restoredDep), "missing cached dep not restored");
  }

  static void test_compile_task_resolution()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);

    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path header = temp.path / "src" / "main.hpp";
    const fs::path object = temp.path / "build" / "main.o";
    const fs::path dep = temp.path / "build" / "main.d";
    const std::string fingerprint = "build-fingerprint";

    write_file(source, "int main(){return answer;}\n");
    write_file(header, "constexpr int answer = 0;\n");
    write_file(object, "compiled-object");
    write_file(dep, "main.o: main.cpp main.hpp\n");

    const BuildTask task = compile_task();
    const std::string inputHash = ObjectCache::compute_input_hash(source, {header});
    const std::string key =
        ObjectCache::compute_object_key(source, inputHash, task.commandHash, fingerprint);

    require(cache.store(key, source, object, dep, inputHash, task.commandHash), "store compile key");

    fs::remove(object);
    fs::remove(dep);

    const ObjectCacheResult hit =
        cache.resolve_compile_task(task, source, {header}, object, dep, fingerprint);
    require(hit.hit, "compile task cache hit");
    require(read_file(object) == "compiled-object", "compile object restored");
    require(read_file(dep) == "main.o: main.cpp main.hpp\n", "compile dep restored");

    InputFingerprintSession session;
    const auto sessionHit = cache.resolve_compile_task(
        task, source, {header}, object, dep, fingerprint, session);
    require(sessionHit.hit && session.valid(), "planning session restores the same cached object");

    require(!cache.resolve_compile_task(task, source, {header}, temp.path / "other.o", temp.path / "other.d", "other")
                 .hit,
            "changed build fingerprint misses");

    write_file(header, "constexpr int answer = 1;\n");
    require(!cache.resolve_compile_task(task, source, {header}, object, dep,
                                        fingerprint, session).hit,
            "planning session invalidates a changed dependency");
    require(!cache.resolve_compile_task(task, source, {header}, temp.path / "changed.o", temp.path / "changed.d", fingerprint)
                 .hit,
            "changed dependency misses");

    BuildTask invalidKind = task;
    invalidKind.kind = BuildTaskKind::Link;
    require(!cache.resolve_compile_task(invalidKind, source, {header}, object, dep, fingerprint).hit,
            "invalid task kind misses");

    BuildTask missingCommandHash = task;
    missingCommandHash.commandHash.clear();
    require(!cache.resolve_compile_task(missingCommandHash, source, {header}, object, dep, fingerprint).hit,
            "missing command hash misses");
  }

  static void test_cached_payload_corruption_is_not_restored()
  {
    TempDir temp;
    const auto cache = make_cache(temp);
    const auto source = temp.path / "main.cpp";
    const auto object = temp.path / "produced.o";
    const auto dependencies = temp.path / "produced.d";
    const auto destination = temp.path / "build/object.o";
    const auto destinationDependencies = temp.path / "build/object.d";
    write_file(source, "int main(){}\n");
    write_file(object, "object-A");
    write_file(dependencies, "object.o: main.cpp\n");
    require(cache.store("content-bound", source, object, dependencies, "inputs", "command"), "publish content-bound entry");
    write_file(destination, "object-A");
    write_file(destinationDependencies, "object.o: main.cpp\n");
    const auto cachedObject = cache.object_path_for_key("content-bound");
    const auto stamp = fs::last_write_time(cachedObject);
    write_file(cachedObject, "object-B"); fs::last_write_time(cachedObject, stamp);
    require(!cache.restore("content-bound", destination, destinationDependencies).hit,
        "same-size corrupted cached object was accepted as verified compiler output");
    require(read_file(destination) == "object-A", "a rejected cache entry replaced the existing object");
    require(cache.store("content-bound", source, object, dependencies, "inputs", "command"), "recover by a new successful producer");
    write_file(cache.dependency_path_for_key("content-bound"), "object.o: evil.cpp\n");
    require(!cache.restore("content-bound", destination, destinationDependencies).hit,
        "corrupted cached dependency evidence was accepted");
    require(read_file(destinationDependencies) == "object.o: main.cpp\n", "rejected dependency evidence replaced valid inputs");
    require(cache.store("content-bound", source, object, dependencies, "inputs", "command"), "restore valid producer evidence");
    write_file(cachedObject, "object-B"); write_file(destination, "object-B");
    require(!cache.restore("content-bound", destination, destinationDependencies).hit,
        "matching corrupted cache and materialized bytes bypassed producer evidence");
    require(cache.store("content-bound", source, object, dependencies, "inputs", "command"), "restore valid producer evidence again");
    const auto manifest = cache.root() / "content-bound/manifest.json";
    const auto recorded = read_file(manifest);
    write_file(manifest, "{\"key\":\"content-bound\"}");
    require(!cache.restore("content-bound", destination, destinationDependencies).hit,
        "incomplete producer receipt certified a cache hit");
    write_file(manifest, recorded);
    require(cache.restore("content-bound", destination, destinationDependencies).hit && read_file(destination) == "object-A",
        "a subsequent complete producer receipt could not recover the entry");
  }

  static void test_concurrent_publication()
  {
    TempDir temp;
    const ObjectCache cache = make_cache(temp);
    const fs::path source = temp.path / "src" / "main.cpp";
    const fs::path first = temp.path / "first.o";
    const fs::path second = temp.path / "second.o";
    write_file(source, "int main(){}\n");
    write_file(first, std::string(1024 * 1024, 'A'));
    write_file(second, std::string(1024 * 1024, 'B'));
    require(cache.store("shared-key", source, first, {}, "input", "command"),
            "initial publication");

    std::atomic<bool> ok{true};
    auto writer = [&](const fs::path &object)
    {
      for (int i = 0; i < 12; ++i)
        if (!cache.store("shared-key", source, object, {}, "input", "command"))
          ok.store(false);
    };
    std::thread a(writer, std::cref(first));
    std::thread b(writer, std::cref(second));
    for (int i = 0; i < 24; ++i)
    {
      const fs::path destination = temp.path / ("restored-" + std::to_string(i));
      const auto result = cache.restore("shared-key", destination, {});
      if (!result.hit)
      {
        ok.store(false);
        continue;
      }
      const std::string bytes = read_file(destination);
      if (bytes.size() != 1024 * 1024 ||
          (bytes != std::string(bytes.size(), 'A') &&
           bytes != std::string(bytes.size(), 'B')))
        ok.store(false);
    }
    a.join();
    b.join();
    require(ok.load(), "concurrent publication exposed incomplete object");
  }
} // namespace

int main()
{
  try
  {
    test_construction_and_paths();
    test_hashing_regression_and_determinism();
    test_file_content_identity();
    test_input_fingerprint_session_invalidation();
    test_sha256_observation_session();
    test_store_read_and_manifest();
    test_store_without_dependency_file();
    test_utf8_cache_manifest();
    test_legacy_metadata_requires_content_evidence();
    test_restore();
    test_restore_without_dependency_file();
    test_cached_payload_corruption_is_not_restored();
    test_compile_task_resolution();
    test_concurrent_publication();
  }
  catch (const std::exception &ex)
  {
    std::cerr << "ObjectCacheTests failed: " << ex.what() << "\n";
    return 1;
  }

  return 0;
}
