#!/bin/bash
# Compiles tests/sh2 with kcc for the SH-2 and runs the programs in QEMU, whose
# output must be what the .expected files say. What the target doesn't support
# yet must be an error. Running needs sh-elf-as, sh-elf-ld, sh-elf-objcopy and
# qemu-system-sh4eb; without them only the compiler is checked.
#
# Usage: run_sh2.sh <path to kcc> [folder with the sh-elf tools]

kcc=$1
[ -n "$2" ] && PATH="$2:$PATH"
tests=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failures=0

fail() { echo "FAIL: $*"; failures=$((failures + 1)); }

runs=yes
for tool in sh-elf-as sh-elf-ld sh-elf-objcopy qemu-system-sh4eb; do
    command -v $tool >/dev/null || { echo "$tool is not installed: the SH-2 programs are only compiled"; runs=no; break; }
done

compile() {
    "$kcc" -arch sh2 -S -o "$work/$1" "$2" >"$work/$1.log" 2>&1 || { fail "$1: kcc"; cat "$work/$1.log"; return 1; }
    [ $runs = no ] || assemble "$1" "$work/$1.s"
}

# --isa=sh2 refuses what only later CPUs of the family have
assemble() { sh-elf-as --isa=sh2 -big -o "$work/$1.o" "$2" || { fail "$1: assembler"; return 1; }; }

# QEMU stops when the program turns the machine off; if it doesn't, stop it after a while
run() {
    qemu-system-sh4eb -M r2d -kernel "$work/$1.bin" -display none -monitor none -no-reboot \
        -serial null -serial "file:$work/$1.actual" </dev/null >/dev/null 2>&1 &
    local machine=$!
    for ((i = 0; i < 200; i++)); do kill -0 $machine 2>/dev/null || return 0; sleep 0.1; done
    kill $machine 2>/dev/null
    fail "$1 did not finish"
}

compile runtime "$tests/sh2/runtime.c"
[ $runs = no ] || { assemble start "$tests/sh2/start.s"; assemble abi_asm "$tests/sh2/abi.s"; }
for source in "$tests"/sh2/*.c; do
    name=$(basename "$source" .c)
    [ "$name" = runtime ] && continue
    compile "$name" "$source" || continue
    if [ $runs = no ]; then echo "ok: $name (sh2, not run)"; continue; fi
    other=
    [ "$name" = abi ] && other="$work/abi_asm.o"
    sh-elf-ld -EB --no-warn-rwx-segments -T "$tests/sh2/link.ld" -o "$work/$name.elf" "$work/start.o" "$work/runtime.o" "$work/$name.o" $other &&
        sh-elf-objcopy -O binary "$work/$name.elf" "$work/$name.bin" || { fail "$name: linker"; continue; }
    run "$name"
    if diff "$tests/sh2/$name.expected" "$work/$name.actual"; then echo "ok: $name (sh2)"; else fail "$name (sh2): output"; fi
done

for source in "$tests"/sh2/errors/*.c; do
    name=$(basename "$source")
    if "$kcc" -arch sh2 -S -o "$work/error" "$source" >"$work/log" 2>&1; then fail "$name was accepted"; fi
    grep -qi "error" "$work/log" || fail "$name: no error message"
done

if [ $failures -ne 0 ]; then echo "$failures failed"; exit 1; fi
echo "All SH-2 tests passed"
