#!/bin/bash
# Builds the Saturn SDK with kcc, and runs tests/saturn/sdk.c with it on a model
# of the Saturn (tests/saturn/machine.c). Building needs sh-elf-as, sh-elf-ar,
# sh-elf-ld and sh-elf-objcopy; without them the SDK is only compiled to assembly.
#
# Usage: run_saturn.sh <path to kcc> [folder with the sh-elf tools]

kcc=$1
[ -n "$2" ] && PATH="$2:$PATH"
tests=$(cd "$(dirname "$0")" && pwd)
sdk=$tests/../saturn_sdk
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failures=0

fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
finish() {
    if [ $failures -ne 0 ]; then echo "$failures failed"; exit 1; fi
    echo "All Saturn tests passed"
    exit 0
}

compile() { "$kcc" -arch sh2 -I "$tests/../include" -S -o "$work/out" "$1" >"$work/log" 2>&1 || { fail "$2: kcc"; cat "$work/log"; }; }

# Each header has to work without the others
for header in "$tests"/../include/saturn*.h; do
    name=$(basename "$header")
    printf '#include "%s"\nint x;\n' "$name" >"$work/header.c"
    compile "$work/header.c" "$name"
done

for tool in sh-elf-as sh-elf-ar sh-elf-ld sh-elf-objcopy; do
    command -v $tool >/dev/null && continue
    echo "$tool is not installed: the Saturn SDK is only compiled"
    for source in "$sdk"/src/*.c "$tests/saturn/sdk.c"; do compile "$source" "$(basename "$source")"; done
    finish
done

"${CC:-cc}" -O1 -o "$work/machine" "$tests/saturn/machine.c" || { fail "machine.c"; finish; }
"$sdk/build.sh" "$kcc" "$work" sdk "$tests/saturn/sdk.c" || { fail "building the SDK"; finish; }

# The machine watches that the program does not write over its code
end=$(awk '$2 == "__init_array_end" {print $1}' "$work/sdk.map")
[ -n "$end" ] || fail "no end of the code in the map"
"$work/machine" $end "$work/sdk.bin" >"$work/actual" || fail "sdk.c stopped"
diff "$tests/saturn/sdk.expected" "$work/actual" || fail "sdk.c: output"

# 1 MB of data leaves no room for the stacks
echo 'char large[0xF0000]; int main(void) { return large[0]; }' >"$work/large.c"
"$sdk/build.sh" "$kcc" "$work" large "$work/large.c" >"$work/log" 2>&1 && fail "a program that is too large was linked"
grep -q "too large" "$work/log" || { fail "too large: no error message"; cat "$work/log"; }
finish
