#!/usr/bin/env bash
set -euo pipefail

binary=$(realpath "${1:?Pass the path to the buildflow executable}")
work=$(mktemp -d)
coordinator=
cleanup() {
    if [[ -n $coordinator ]]; then
        kill "$coordinator" 2>/dev/null || true
        wait "$coordinator" 2>/dev/null || true
    fi
    if [[ -d $work/objects ]]; then chmod u+w "$work/objects"; fi
    rm -rf -- "$work"
}
trap cleanup EXIT

cd "$work"
cat >main.cpp <<'EOF'
#include "gate.hpp"
char bytes[200000] = {42};
int main() { return answer == bytes[0] ? 0 : 1; }
EOF
cat >compile_commands.json <<EOF
[{"directory":"$PWD","file":"main.cpp","arguments":["/usr/bin/g++","-c","main.cpp","-o","main.o"]}]
EOF
mkfifo gate.hpp

await_log() {
    for ((i = 0; i < 200; ++i)); do
        if grep -qE "$1" log; then return; fi
        if ! kill -0 "$coordinator" 2>/dev/null; then break; fi
        sleep .05
    done
    cat log >&2
    echo "Missing log entry $1" >&2
    exit 1
}

await_compiler() {
    local worker=$1 driver
    for ((i = 0; i < 200; ++i)); do
        driver=$(pgrep -P "$worker" -x 'g[+][+]' | head -n1 || true)
        if [[ -n $driver ]] && pgrep -P "$driver" -x cc1plus >/dev/null; then return; fi
        sleep .05
    done
    cat log >&2
    echo "Worker $worker never started compiling" >&2
    exit 1
}

start() {
    "$binary" --workers "$1" compile_commands.json -- /usr/bin/g++ main.o -o "$2" >output 2>log &
    coordinator=$!
    await_log '^Worker [0-9]+ assigned task 0 attempt 1$'
    first=$(awk '/^Worker / && $6 == "attempt" && $7 == 1 {print $2; exit}' log)
    await_compiler "$first"
}

send_header() {
    timeout 10 bash -c 'printf "%s\n" "$1" >gate.hpp' _ "$1"
}

finish() {
    if ! wait "$coordinator"; then
        cat log >&2
        exit 1
    fi
    coordinator=
    "./$1"
    cat log
}

start 2 recovered
kill -KILL "$first"
await_log "^Lost worker $first .*returning task 0"
await_log '^Worker [0-9]+ assigned task 0 attempt 2$'
second=$(awk '/^Worker / && $6 == "attempt" && $7 == 2 {print $2; exit}' log)
[[ $first != "$second" ]]
await_compiler "$second"
send_header 'constexpr int answer = 42;'
finish recovered
[[ $(stat -c %s main.o) -gt 65536 ]]
echo 'The surviving worker finished the reassigned compile and the linked binary ran.'

if [[ ${2:-} != --check ]]; then exit 0; fi

start 2 expired
kill -STOP "$first"
await_log "^Lost worker $first .*heartbeat timeout"
await_log '^Worker [0-9]+ assigned task 0 attempt 2$'
second=$(awk '/^Worker / && $6 == "attempt" && $7 == 2 {print $2; exit}' log)
await_compiler "$second"
send_header 'constexpr int answer = 42;'
finish expired
echo 'A worker with an open socket and no heartbeats timed out.'

start 1 responsive
sleep 4
send_header 'constexpr int answer = 42;'
finish responsive
if grep -q 'Lost worker' log; then exit 1; fi
echo 'A slow compiler kept its assignment through the heartbeat deadline.'

start 1 failed
kill -KILL "$first"
if wait "$coordinator"; then exit 1; fi
coordinator=
grep -q 'all workers lost' log
[[ ! -e failed ]]
echo 'Losing every worker failed the build before linking.'

printf '#error buildflow compiler error check\n' >>main.cpp
start 2 invalid
send_header 'constexpr int answer = 42;'
if wait "$coordinator"; then exit 1; fi
coordinator=
grep -q 'error: #error buildflow compiler error check' log
[[ ! -e invalid ]]
if grep -q 'attempt 2' log; then exit 1; fi
echo 'An active compiler error kept its diagnostic and stopped the build.'

cat >main.cpp <<'EOF'
#warning buildflow worker warning
int fallback();
int main() { return fallback() == 42 ? 0 : 1; }
EOF
echo 'int fallback() { return 42; }' >fallback.cpp
sed -i '$s/]$/,/' compile_commands.json
cat >>compile_commands.json <<EOF
{"directory":"$PWD","file":"fallback.cpp","arguments":["/usr/bin/g++","-MMD","-c","fallback.cpp","-o","fallback.o"]}]
EOF
"$binary" --workers 2 compile_commands.json -- /usr/bin/g++ main.o fallback.o -o mixed >output 2>log
./mixed
grep -q 'warning: #warning buildflow worker warning' log
grep -q 'fallback.cpp' fallback.d
grep -q 'assigned task 0' log
if grep -q 'assigned task 1' log; then exit 1; fi
echo 'A mixed build preserved worker warnings and the local compile’s public dependency file.'

# Direct GCC can update this object even when its directory disallows staging.
mkdir objects
cp main.o objects/main.o
chmod a-w objects
if [[ ! -w objects ]]; then
    sed 's/"main.o"/"objects\/main.o"/' compile_commands.json >readonly.json
    if ! "$binary" --workers 1 readonly.json -- /usr/bin/g++ objects/main.o fallback.o -o readonly >output 2>log; then
        cat log >&2
        exit 1
    fi
    ./readonly
    if grep -q 'assigned task 0' log; then exit 1; fi
    echo 'An existing writable object in a read-only directory compiled locally.'
fi
chmod u+w objects

if [[ -x /usr/bin/cc ]]; then
    printf 'int main(void) { return 0; }\n' >alias.c
    cat >alias.json <<EOF
[{"directory":"$PWD","file":"alias.c","arguments":["/usr/bin/cc","-c","alias.c","-o","alias.o"]}]
EOF
    "$binary" --workers 1 alias.json -- /usr/bin/cc alias.o -o alias >output 2>log
    ./alias
    if [[ /usr/bin/cc -ef /usr/bin/gcc || /usr/bin/cc -ef /usr/bin/g++ ]]; then
        grep -q 'assigned task 0' log
    elif grep -q 'assigned task 0' log; then
        exit 1
    fi
fi
