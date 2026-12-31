#!/bin/bash
# Builds the Saturn SDK with kcc: libsaturn.a and crt0.o, and with a program's
# source files also the program, as <name>.elf and as <name>.bin. With -i, -n, -f
# or -s it makes a disc image of it too: <name>.iso, and <name>.cue about that.
#
# Usage: build.sh [options] <kcc> <output folder> [<name> <file.c>...]
#   -t <folder>  where the sh-elf tools are, if not in PATH
#   -i           make a disc image
#   -n <title>   the title of the disc
#   -f <folder>  files to put on the disc
#   -s <file>    take the security code from this file: IP.BIN or the image of a Saturn disc

sdk=$(cd "$(dirname "$0")" && pwd)
usage() { sed -n '2,12s/^# \{0,1\}//p' "$0"; exit 2; }
image=no
disc_options=()
while getopts t:in:f:s: option; do
    case $option in
        t) PATH="$OPTARG:$PATH" ;;
        i) image=yes ;;
        n | f | s) image=yes; disc_options+=("-$option" "$OPTARG") ;;
        *) usage ;;
    esac
done
shift $((OPTIND - 1))
if [ $# -lt 2 ] || [ $# -eq 3 ] || { [ $image = yes ] && [ $# -lt 4 ]; }; then usage; fi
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
sh-elf-objcopy -O binary "$out/$name.elf" "$out/$name.bin" || exit 1
[ $image = yes ] || exit 0

# This tool runs here and not on the Saturn, so it needs the normal compiler
"${CC:-cc}" -o "$out/disc" "$sdk/disc.c" || exit 1
"$out/disc" ${disc_options[@]+"${disc_options[@]}"} "$out/$name.bin" "$out/$name"
