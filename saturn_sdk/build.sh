#!/bin/bash
# Builds the Saturn SDK with kcc: libsaturn.a and crt0.o, and with a program's
# source files also the program, as <name>.elf and as <name>.bin for the CD.
#
# Usage: build.sh [-t folder with the sh-elf tools] <kcc> <output folder> [<name> <file.c>...]

sdk=$(cd "$(dirname "$0")" && pwd)
if [ "$1" = -t ]; then PATH="$2:$PATH"; shift 2; fi
if [ $# -lt 2 ] || [ $# -eq 3 ]; then sed -n '2,6s/^# *//p' "$0"; exit 2; fi
kcc=$1 out=$2 name=$3
shift $(($# < 3 ? $# : 3))
for tool in as ar ld objcopy; do
    command -v sh-elf-$tool >/dev/null || { echo "sh-elf-$tool is not installed or not in PATH" >&2; exit 1; }
done
mkdir -p "$out" || exit 1

# --isa=sh2 refuses what only later CPUs of the family have
assemble() { sh-elf-as --isa=sh2 -big -o "$1" "$2"; }

# compile <object without .o> <file.c>
compile() {
    messages=$("$kcc" -arch sh2 -I "$sdk/../include" -S -o "$1" "$2" 2>&1) || { echo "$messages" >&2; return 1; }
    assemble "$1.o" "$1.s"
}

objects=()
for source in "$sdk"/src/*.c; do
    object="$out/$(basename "$source" .c)"
    compile "$object" "$source" || exit 1
    objects+=("$object.o")
done
assemble "$out/crt0.o" "$sdk/crt0.S" || exit 1
rm -f "$out/libsaturn.a"
sh-elf-ar rcs "$out/libsaturn.a" "${objects[@]}" || exit 1
[ -n "$name" ] || exit 0

mkdir -p "$out/$name.objects" || exit 1
objects=()
for source in "$@"; do
    object="$out/$name.objects/$(basename "$source" .c)"
    compile "$object" "$source" || exit 1
    objects+=("$object.o")
done
sh-elf-ld -EB --no-warn-rwx-segments -T "$sdk/saturn.ld" -Map "$out/$name.map" -o "$out/$name.elf" \
    "$out/crt0.o" "${objects[@]}" "$out/libsaturn.a" || exit 1
sh-elf-objcopy -O binary "$out/$name.elf" "$out/$name.bin"
