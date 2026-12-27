#include <vix/engine/DependencyFile.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
  namespace fs = std::filesystem;

  struct TemporaryDirectory
  {
    fs::path path;

    TemporaryDirectory()
    {
      const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
      for (int attempt = 0; attempt < 32; ++attempt)
      {
        auto candidate = fs::temp_directory_path() /
            ("vix-engine-dependency-file-" + std::to_string(stamp) +
             "-" + std::to_string(attempt));
        std::error_code ec;
        if (fs::create_directory(candidate, ec))
        {
          path = std::move(candidate);
          return;
        }
        assert(!ec || ec == std::errc::file_exists);
      }
      assert(false && "cannot create isolated dependency-file test directory");
    }

    ~TemporaryDirectory()
    {
      if (!path.empty())
      {
        std::error_code ignored;
        fs::remove_all(path, ignored);
      }
    }
  };

  void write(const fs::path &path, const std::string &content)
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    assert(output);
    output << content;
    output.close();
    assert(output.good());
  }

  std::string escaped(fs::path path)
  {
    std::string value = path.generic_string();
    std::string result;
    for (char ch : value)
    {
      if (ch == ' ' || ch == '\\') result.push_back('\\');
      result.push_back(ch);
    }
    return result;
  }
}

int main()
{
  TemporaryDirectory temporary;
  const auto source = temporary.path / "main.cpp";
  const auto header = temporary.path / "shared header.hpp";
  const auto object = temporary.path / "main.o";
  const auto depfile = temporary.path / "main.d";
  write(source, "int main() { return 0; }\n");
  write(header, "#pragma once\n");
  write(object, "object\n");

  write(depfile, escaped(object.filename()) + ": " +
                     escaped(source.filename()) + " " +
                     escaped(header.filename()) + "\n" +
                     escaped(header.filename()) + ":\n");
  std::vector<fs::path> dependencies;
  assert(vix::engine::dependency_file_matches(depfile, source, object,
                                              dependencies));
  assert((dependencies == std::vector<fs::path>{header}));

  std::error_code sourceError;
  std::error_code objectError;
  const auto relativeSource = fs::relative(source, fs::current_path(), sourceError);
  const auto relativeObject = fs::relative(object, fs::current_path(), objectError);
  if (!sourceError && !objectError)
  {
    std::vector<fs::path> relativeDependencies;
    assert(vix::engine::dependency_file_matches(
        depfile, relativeSource, relativeObject, relativeDependencies));
    assert((relativeDependencies == std::vector<fs::path>{header}));
  }

  const std::vector<fs::path> sentinel{temporary.path / "previous.hpp"};
  dependencies = sentinel;
  fs::remove(header);
  assert(!vix::engine::dependency_file_matches(depfile, source, object,
                                               dependencies));
  assert(dependencies == sentinel);
  write(header, "#pragma once\n");

  write(depfile, "wrong.o: " + escaped(source.filename()) + " " +
                     escaped(header.filename()) + "\n");
  assert(!vix::engine::dependency_file_matches(depfile, source, object,
                                               dependencies));
  assert(dependencies == sentinel);

  write(depfile, escaped(object.filename()) + ": " +
                     escaped(header.filename()) + "\n");
  assert(!vix::engine::dependency_file_matches(depfile, source, object,
                                               dependencies));
  assert(dependencies == sentinel);

  write(depfile, "incomplete dependency file\n");
  assert(!vix::engine::dependency_file_matches(depfile, source, object,
                                               dependencies));
  assert(dependencies == sentinel);
}
