#!/usr/bin/env bash
set -eu
buildflow=$1
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
mkdir "project with spaces"
cd "project with spaces"
cat > CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(example LANGUAGES CXX)
add_subdirectory(src)
EOF
mkdir src
cat > src/CMakeLists.txt <<'EOF'
add_executable(example main.cpp answer.cpp)
EOF
echo 'int answer();' > 'src/shared header.hpp'
cat > src/main.cpp <<'EOF'
#include "shared header.hpp"
int main() { return answer() != 42; }
EOF
cat > src/answer.cpp <<'EOF'
#include "shared header.hpp"
int answer() { return 42; }
EOF
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build
./build/src/example
rm build/src/example build/src/CMakeFiles/example.dir/*.o
build_example() {
    "$buildflow" -j 2 --link-dir build/src build/compile_commands.json -- c++ \
        CMakeFiles/example.dir/main.cpp.o CMakeFiles/example.dir/answer.cpp.o -o example
}
build_example > success.log
./build/src/example
grep -Fq '2 input files' success.log

# A failing command must include its diagnostics, and the link must never run.
rm build/src/example
echo '#error deliberate_failure' >> src/answer.cpp
if build_example > failure.log 2>&1; then exit 1; fi
grep -Fq 'command:' failure.log
grep -Fq 'error: #error deliberate_failure' failure.log
test ! -e build/src/example

# The argument-vector form also accepts JSON Unicode escapes in paths.
echo 'int main() { return 0; }' > 'small file.cpp'
cat > args.json <<EOF
[{"directory":"$PWD","file":"small file.cpp","output":"small.o","arguments":["c++","-c","small\u0020file.cpp","-o","small.o"]}]
EOF
"$buildflow" args.json -- c++ small.o -o small
./small

# Honor explicit depfile outputs, including paths in the compile working directory.
sed 's/"-c"/"-MD","-MF","requested.d","-c"/' args.json > with-deps.json
"$buildflow" with-deps.json -- c++ small.o -o small
grep -Fq 'small\ file.cpp' requested.d

# A syntax check can succeed while an older object is still on disk.
sed 's/"-c"/"-fsyntax-only","-c"/' args.json > syntax.json
if "$buildflow" syntax.json -- c++ small.o -o stale > syntax.log 2>&1; then exit 1; fi
grep -Fq 'object-producing compile' syntax.log
test ! -e stale

if "$buildflow" args.json -- true -o small > old-link.log 2>&1; then exit 1; fi
grep -Fq 'left old output untouched' old-link.log
