#!/bin/bash
# Builds the Saturn SDK with kcc, starts the disc image of its demo, and runs tests/saturn/sdk.c with it on a model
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
    for source in "$sdk"/src/*.c "$sdk/demo/demo.c" "$tests/saturn/sdk.c"; do compile "$source" "$(basename "$source")"; done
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

# The demo starts from its disc, shows the text of a file on it, and moves the square to the right
"$sdk/build.sh" -f "$sdk/demo/disc" "$kcc" "$work" demo "$sdk/demo/demo.c" >"$work/log" 2>&1 || { fail "building the demo"; cat "$work/log"; finish; }
"$work/machine" -d "$work/demo.iso" 400 "$work/demo.ppm" >"$work/log" || { fail "the demo stopped"; cat "$work/log"; finish; }
[ "$(cksum <"$work/demo.ppm")" = "$(cat "$tests/saturn/demo.cksum")" ] || fail "the picture of the demo is different"

# A disc with more files than one sector of a folder can name, and folders in folders
mkdir -p "$work/files/data/more"
for ((i = 0; i < 100; i++)); do echo "file $i" >"$work/files/data/file$i.txt"; done
head -c 5000 "$work/demo.bin" >"$work/files/data/more/noext"
"$work/disc" -f "$work/files" "$work/demo.bin" "$work/large" >"$work/log" || { fail "disc with folders"; cat "$work/log"; }
"$work/machine" -d "$work/large.iso" 1 "$work/large.ppm" | grep -q "display is off" || fail "the disc with folders does not start"
if tar --version 2>/dev/null | grep -q bsdtar; then      # which can read ISO 9660
    mkdir "$work/read"
    tar -xf "$work/large.iso" -C "$work/read" || fail "tar cannot read the disc"
    cmp "$work/demo.bin" "$work/read/0.BIN" || fail "the program on the disc"
    cmp "$work/files/data/more/noext" "$work/read/DATA/MORE/NOEXT" || fail "a file in two folders"
    for ((i = 0; i < 100; i++)); do cmp "$work/files/data/file$i.txt" "$work/read/DATA/FILE$i.TXT" || fail "file $i"; done
fi

# The security code comes from a file with only that, or from the start of a disc
head -c 3328 "$work/demo.bin" >"$work/security"
"$work/disc" -s "$work/security" "$work/demo.bin" "$work/first" >/dev/null && "$work/disc" -s "$work/first.iso" "$work/demo.bin" "$work/second" >/dev/null
for name in first second; do
    dd if="$work/$name.iso" bs=1 skip=256 count=3328 2>/dev/null | cmp - "$work/security" || fail "security code of the $name disc"
done

# refuse <what> <options for the disc>
refuse() {
    "$work/disc" "${@:2}" "$work/demo.bin" "$work/bad" >"$work/log" 2>&1 && fail "$1 was accepted"
    grep -q "^disc: " "$work/log" || fail "$1: no error message"
}
refuse "a wrong security code" -s "$work/demo.bin"
mkdir "$work/long" "$work/early"
touch "$work/long/longfilename.txt" "$work/early/0.a"
refuse "a long name" -f "$work/long"
refuse "a file before the program" -f "$work/early"
refuse "a missing folder" -f "$work/none"
finish
