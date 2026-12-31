#!/bin/bash
# Compiles tests/programs with kcc for each CPU this machine can run and checks
# that the output and exit code match the system compiler's. Also checks that
# every file in tests/errors is rejected.
#
# Usage: run_programs.sh <path to kcc>

kcc=$1
tests=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failures=0

fail() { echo "FAIL: $*"; failures=$((failures + 1)); }

if [ "$(uname -s)" = Darwin ]; then
    archs="x86_64"
    [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ] && archs="arm64 x86_64"
    if [ "$archs" != x86_64 ] && ! arch -x86_64 /usr/bin/true 2>/dev/null; then
        echo "Rosetta is not installed: x86_64 programs are not tested"
        archs="arm64"
    fi
else
    archs=$(uname -m)
fi

for arch in $archs; do
    if [ "$(uname -s)" = Darwin ]; then cc="clang -arch $arch"; else cc=cc; fi
    cc="$cc -ffp-contract=off"      # as kcc never joins a * b + c into one operation
    for source in "$tests"/programs/*.c; do
        name=$(basename "$source" .c)
        out="$work/$name-$arch"
        $cc -w -o "$out.ref" "$source" || { fail "$name ($arch): system compiler"; continue; }
        "$kcc" -arch "$arch" -o "$out" "$source" >"$out.log" 2>&1 || {
            fail "$name ($arch): kcc"; cat "$out.log"; continue; }
        (cd "$work" && "$out.ref" >"$out.expected"; echo "exit $?" >>"$out.expected")
        (cd "$work" && "$out" >"$out.actual"; echo "exit $?" >>"$out.actual")
        if diff "$out.expected" "$out.actual"; then echo "ok: $name ($arch)"; else fail "$name ($arch): output"; fi
    done

    # Calls must follow the platform's ABI: link kcc's code with the system
    # compiler's, in both directions.
    sed -e 's/many_extern/unused/; s/int many(/int many_extern(/; /^int main/,$d' \
        "$tests/programs/calls.c" >"$work/helper.c"
    sed -e 's/^#ifdef KCC_TEST_HELPER/#if 1/' "$tests/programs/calls.c" >"$work/caller.c"
    for kind in struct_calls linkage; do
        { echo '#define HELPER_ONLY'; cat "$tests/programs/$kind.c"; } >"$work/${kind}_helper.c"
        { echo '#define CALLER_ONLY'; cat "$tests/programs/$kind.c"; } >"$work/${kind}_caller.c"
    done
    for kind in "" struct_calls_ linkage_; do
        abi="$work/${kind}abi-$arch"
        if "$kcc" -arch "$arch" -c -o "$abi-helper-kcc.o" "$work/${kind}helper.c" >"$abi.log" 2>&1 &&
           "$kcc" -arch "$arch" -c -o "$abi-caller-kcc.o" "$work/${kind}caller.c" >>"$abi.log" 2>&1 &&
           $cc -w -c -o "$abi-helper-cc.o" "$work/${kind}helper.c" &&
           $cc -w -c -o "$abi-caller-cc.o" "$work/${kind}caller.c"; then
            for pair in "cc cc" "kcc cc" "cc kcc" "kcc kcc"; do
                set -- $pair
                $cc -o "$abi-$1-$2" "$abi-caller-$1.o" "$abi-helper-$2.o" && "$abi-$1-$2" >"$abi-$1-$2.txt"
                if [ -s "$abi-cc-cc.txt" ] && diff "$abi-cc-cc.txt" "$abi-$1-$2.txt"; then
                    echo "ok: ${kind:-calls_}split, $1 calling $2 ($arch)"
                else
                    fail "${kind:-calls_}split, $1 calling $2 ($arch)"
                fi
            done
        else
            fail "${kind:-calls_}split ($arch)"; cat "$abi.log"
        fi
    done
done

# Every target must at least generate assembly
for target in arm64-macos x86_64-macos arm64-linux x86_64-linux; do
    for source in "$tests"/programs/*.c; do
        "$kcc" --target=$target -S -o "$work/$target" "$source" >"$work/log" 2>&1 ||
            { fail "$(basename "$source") ($target)"; cat "$work/log"; }
    done
done

# Without an operating system: ELF files, and C names as they are
for arch in arm64 x86_64; do
    out="$work/bare-$arch"
    if "$kcc" -arch $arch --bare-metal -S -o "$out" "$tests/programs/calls.c" >"$out.log" 2>&1 &&
       grep -q '^main:' "$out.s" && ! grep -q '_main\|__TEXT\|build_version' "$out.s" &&
       { ! command -v clang >/dev/null || clang -target $arch-none-elf -c -o "$out.o" "$out.s" 2>>"$out.log"; }; then
        echo "ok: bare metal ($arch)"
    else
        fail "bare metal ($arch)"; cat "$out.log"
    fi
done

# Plain char is unsigned on arm64, except on Apple's systems
echo 'int f(char *p) { return *p; }' >"$work/char.c"
for pair in "arm64-linux ldrb" "arm64-macos ldrsb" "x86_64-linux movsbq"; do
    set -- $pair
    "$kcc" --target=$1 -S -o "$work/char" "$work/char.c" >/dev/null 2>&1 && grep -q "$2" "$work/char.s" ||
        fail "sign of char ($1)"
done

for source in "$tests"/errors/*.c; do
    name=$(basename "$source")
    if "$kcc" -S -o "$work/error" "$source" >"$work/log" 2>&1; then fail "$name was accepted"; fi
    grep -qi "error" "$work/log" || fail "$name: no error message"
done

if [ $failures -ne 0 ]; then echo "$failures failed"; exit 1; fi
echo "All programs passed"
