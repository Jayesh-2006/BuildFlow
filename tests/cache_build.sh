#!/usr/bin/env bash
set -eu -o pipefail
bf=$1
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
mkdir early late
echo '#define VALUE 12' > late/shared.hpp
cat > first.cpp <<'CPP'
#include <shared.hpp>
int first(){return VALUE;}
CPP
sed 's/first()/second()/' first.cpp > second.cpp
echo 'int first(); int second(); int main(){return first()+second();}' > main.cpp
python3 - <<'PY'
import json, os
files = ["main", "first", "second"]
with open("compile_commands.json", "w") as f:
    json.dump([dict(file=n+".cpp",directory=os.getcwd(),
                    arguments=["/usr/bin/g++","-Iearly","-Ilate","-c",n+".cpp","-o",n+".o"])
               for n in files],f)
PY
build() {
    env -i PATH=/usr/bin:/bin LC_ALL=C "$bf" --cache-dir cache --explain -j 3 compile_commands.json \
        -- /usr/bin/g++ first.o second.o main.o -o app > log 2>&1 || { cat log; exit 1; }
    cat log
}
counts() {
    test "$(grep -c '^Compiled ' log || true)" = "$1"
    test "$(grep -c '^Reused ' log || true)" = "$2"
    test "$(grep -c '^Linked ' log)" = 1
}
result() {
    local status=0
    ./app || status=$?
    test "$status" = "$1"
}
build; counts 3 0; result 24
rm first.o second.o main.o app
build; counts 0 3; result 24
echo '#define VALUE 15' > late/shared.hpp
build; counts 2 1; result 30
grep -F 'source or included header changed' log
echo '#define VALUE 17' > early/shared.hpp
build; counts 2 1; result 34
echo 'int second(){return 1;}' > second.cpp
build; counts 1 2; result 18
sed -i '0,/"-c"/s//"-O2", "-c"/' compile_commands.json
build; counts 1 2
grep -F 'compile command changed' log

# The assembler reads the payload after preprocessing. Changing it must reach the executable.
cat > second.cpp <<'CPP'
extern "C" const unsigned char payload[];
asm(".pushsection .rodata\n.global payload\npayload:\n.incbin \"payload.bin\"\n.popsection");
int second(){return payload[0];}
CPP
printf '\005' > payload.bin
build; counts 1 2; result 22
printf '\011' > payload.bin
build; counts 1 2; result 26
grep -F 'assembler input' log

# GAS reports a basename for an out-of-directory source. A real file at the label blocks hits.
mkdir nested
echo 'int second(){return 9;}' > nested/second.cpp
sed -i "s|\"second.cpp\"|\"$PWD/nested/second.cpp\"|g" compile_commands.json
build; counts 1 2; result 26
grep -F 'source label collides' log
rm second.cpp
build; counts 1 2; result 26
build; counts 0 3; result 26
echo 'int second(){return 11;}' > second.cpp
build; counts 1 2; result 26
sed -i "s|\"$PWD/nested/second.cpp\"|\"second.cpp\"|g" compile_commands.json
cat > second.cpp <<'CPP'
extern "C" const unsigned char payload[];
asm(".pushsection .rodata\n.global payload\npayload:\n.incbin \"payload.bin\"\n.popsection");
int second(){return payload[0];}
CPP

# The payload may initially alias the source, then resolve to different bytes.
echo '// alias case' >> second.cpp
rm payload.bin
ln -s second.cpp payload.bin
build; counts 1 2; result 118
grep -F 'assembler input' log
rm payload.bin
printf '\011' > payload.bin
build; counts 1 2; result 26

# A replacement driver at the same path must execute, even with a populated cache.
mkdir bin
printf '#!/bin/sh\nexec /usr/bin/g++ "$@"\n' > bin/g++
chmod +x bin/g++
sed -i "s|/usr/bin/g++|$PWD/bin/g++|g" compile_commands.json
build; counts 3 0
printf '#!/bin/sh\necho simulated-compiler-v2 >&2\nexec /usr/bin/g++ "$@"\n' > bin/g++
build; counts 3 0
grep -F 'simulated-compiler-v2' log
