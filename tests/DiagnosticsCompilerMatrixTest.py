#!/usr/bin/env python3
"""Exercise the independent Diagnostics consumer with all historical source cases."""
import argparse
from pathlib import Path
import subprocess
import tempfile

CASES = {'01-missing-semicolon': 'int main() { int value = 1 return value; }\n', '02-missing-brace': 'int main() { return 0;\n', '03-missing-parenthesis': 'int main() { if (true { return 0; } }\n', '04-undeclared-name': 'int main() { return missing_name; }\n', '05-unknown-type': 'UnknownType value; int main() { return 0; }\n', '06-invalid-conversion': 'int main() { const char* text = "x"; int value = text; return value; }\n', '07-const-assignment': 'int main() { const int value = 1; value = 2; return value; }\n', '08-narrowing': 'int main() { int value{1.5}; return value; }\n', '09-wrong-argument-count': 'void call(int); int main() { call(); }\n', '10-invalid-overload-conversion': 'void call(int); int main() { call("x"); }\n', '11-ambiguous-overload': 'void call(long); void call(double); int main() { call(1); }\n', '12-private-member': 'class Item { int hidden = 1; }; int main() { Item item; return item.hidden; }\n', '13-deleted-function': 'struct Item { Item() = default; Item(const Item&) = delete; }; int main() { Item a; Item b(a); }\n', '14-invalid-override': 'struct Base { virtual void run() {} }; struct Child : Base { void run(int) override {} }; int main() {}\n', '15-static-assert': 'static_assert(sizeof(int) == 0, "expected failure"); int main() {}\n', '16-concept': '#include <concepts>\ntemplate<std::integral T> void call(T) {}\nint main() { call(1.5); }\n', '17-template-instantiation': 'template<class T> int call(T value) { return value.missing; }\nint main() { return call(1); }\n', '18-nested-template': 'template<class T> struct Read { using type = typename T::missing; };\ntemplate<class T> int call() { typename Read<T>::type value{}; return value; }\nint main() { return call<int>(); }\n', '19-noncopyable-container': '#include <memory>\n#include <vector>\nint main() { std::vector<std::unique_ptr<int>> values; auto value = std::make_unique<int>(1); values.push_back(value); }\n', '20-tuple-index': '#include <tuple>\nint main() { auto value = std::tuple{1}; return std::get<2>(value); }\n', '21-missing-header': '#include <missing_vix_770_header.hpp>\nint main() {}\n', '22-user-header': '#include "broken.hpp"\nint main() { return broken(); }\n', '23-preprocessor-error': '#error deliberate_fixture_failure\nint main() {}\n', '24-independent-errors': 'int main() { missing_first(); missing_second(); return 0; }\n', '25-unsupported-print': '#include <vix/Print.hpp>\nstruct Custom {};\nint main() { vix::print(Custom{}); }\n', '26-undefined-reference': 'int unresolved(); int main() { return unresolved(); }\n', '27-missing-main': 'int utility() { return 1; }\n', '28-one-tu-redefinition': 'int repeated() { return 1; } int repeated() { return 2; } int main() { return repeated(); }\n', '29-space-path': 'int main() { return missing_from_space_path; }\n', '30-utf8-line': 'int main() { int café = 1; return café + inconnu; }\n', '31-valid-ordinary': 'int main() { return 0; }\n', '32-valid-concept': '#include <concepts>\ntemplate<std::integral T> int same(T value) { return value; }\nint main() { return same(1) - 1; }\n', '33-valid-print': '#include <vix/Print.hpp>\nint main() { return vix::print("hello") ? 0 : 1; }\n'}
EXPECTED_PRIMARY_CODES = ('C2001', 'C2001', 'C2001', 'C1002', 'C1003', 'C2002', 'C2003', 'C2002', 'C3001', None, 'C3002', 'C3003', 'C3004', 'C3005', 'C2004', 'C4005', 'C3006', 'C4004', 'C4003', 'C2004', 'C1001', 'C1002', 'C2005', 'C1002', 'C2004', 'L1001', 'L1001', 'C2006', 'C1002', 'C1002')


def main():
    if not __debug__:
        raise RuntimeError("the diagnostics compiler matrix requires active assertions")
    parser = argparse.ArgumentParser()
    parser.add_argument("--consumer", required=True)
    parser.add_argument("--compiler")
    args = parser.parse_args()
    if not args.compiler:
        selected = subprocess.run([args.consumer, "--test-compiler"], capture_output=True, timeout=15)
        if selected.returncode or not selected.stdout.endswith(b"\0") or len(selected.stdout) > 65536:
            parser.error("the native fixture did not provide its selected compiler path")
        args.compiler = selected.stdout[:-1].decode("utf-8")
        if not args.compiler or "\0" in args.compiler:
            parser.error("the native fixture compiler path is invalid")
    with tempfile.TemporaryDirectory(prefix="vix-diagnostics-matrix-") as temp:
        root = Path(temp)
        incomplete = 0
        sdk_include = Path(__file__).resolve().parents[3] / "standard" / "include"
        include = root / "include" / "vix"
        include.mkdir(parents=True)
        (include / "Print.hpp").write_text(
            "#pragma once\n#include <cstddef>\nnamespace vix { "
            "template<class T> bool print(const T&) = delete; "
            "template<std::size_t N> bool print(const char (&)[N]) { return true; } }\n")
        for index, (name, source) in enumerate(CASES.items(), 1):
            directory = root / name
            directory.mkdir()
            filename = "file with spaces.cpp" if index == 29 else "main.cpp"
            (directory / filename).write_text(source)
            if index == 22:
                (directory / "broken.hpp").write_text(
                    "inline int broken() { return unknown_in_header; }\n")
            raw = subprocess.run(
                [args.compiler, "-std=c++20", "-fdiagnostics-color=never",
                 "-I", str(sdk_include if (sdk_include / "vix" / "Print.hpp").is_file() else root / "include"), filename, "-o", "raw-app"],
                cwd=directory, text=True, capture_output=True, timeout=60)
            parsed = subprocess.run([args.consumer, "--analyze-compiler"],
                input=raw.stderr, text=True, capture_output=True, timeout=15)
            assert parsed.returncode in (0, 2), (name, parsed)
            incomplete += parsed.returncode == 2
            codes = parsed.stdout.splitlines()
            valid = index >= 31
            assert (raw.returncode == 0) == valid, (name, raw.stderr)
            assert bool(codes) != valid, (name, codes, raw.stderr)
            if not valid:
                expected = EXPECTED_PRIMARY_CODES[index - 1]
                if index == 25 and not (sdk_include / "vix" / "Print.hpp").is_file():
                    expected = "C3004"
                if expected:
                    assert codes[0] == expected, (name, codes, raw.stderr)
                if index == 10:
                    assert codes[0] in ("C2002", "C3001"), (name, codes, raw.stderr)
            if index == 24:
                assert codes.count("C1002") == 2, (name, codes, raw.stderr)
    print(f"Diagnostics: 30/30 rejected, 3/3 valid controls; "
          f"{incomplete} bounded analyses incomplete")


if __name__ == "__main__":
    main()
