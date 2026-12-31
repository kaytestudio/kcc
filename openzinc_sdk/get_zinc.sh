#!/bin/sh
# Takes the Zinc source files this SDK needs out of the original OpenZinc
# archive and applies openzinc.patch. CMake runs this when it configures KCC.
#
# Usage: get_zinc.sh <OZ1.zip> <folder>
# Fills <folder>/include and <folder>/zinc-4.2.
set -e
sdk=$(cd "$(dirname "$0")" && pwd)
archive=$1 folder=$2

# Nothing to do if these same files were made before
version=$(cat "$sdk/get_zinc.sh" "$sdk/zinc_files.txt" "$sdk/openzinc.patch" | cksum)
if [ "$(cat "$folder/zinc-4.2/version" 2>/dev/null)" != "$version" ]; then
    for tool in unzip patch; do
        command -v $tool >/dev/null || { echo "$tool is needed to unpack OpenZinc" >&2; exit 1; }
    done
    mkdir -p "$folder"
    work=$(mktemp -d "$folder/unpack.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    mkdir "$work/raw" "$work/src" "$work/include"
    # Without the archive's folders, so nothing can land outside $work
    xargs unzip -qq -j "$archive" -d "$work/raw" <"$sdk/zinc_files.txt"
    # Lower-case names, because the #include lines use those, and Unix line endings
    while read -r path; do
        name=${path##*/}
        lower=$(echo "$name" | tr 'A-Z' 'a-z')
        case $lower in ui_*.hpp) to=include ;; *) to=src ;; esac
        LC_ALL=C tr -d '\r' <"$work/raw/$name" >"$work/$to/$lower"
    done <"$sdk/zinc_files.txt"
    rm -r "$work/raw"
    (cd "$work" && patch -s -p1 <"$sdk/openzinc.patch")
    echo "$version" >"$work/version"

    rm -rf "$folder/zinc-4.2"
    mkdir "$folder/zinc-4.2"
    mv "$work/src" "$work/include" "$work/version" "$folder/zinc-4.2/"
fi

# One folder for programs to include from. Unchanged files keep their time, so
# that nothing is compiled again without need.
mkdir -p "$folder/include"
for file in "$folder"/zinc-4.2/include/*.hpp "$sdk/include/openzinc.h"; do
    cmp -s "$file" "$folder/include/${file##*/}" || cp "$file" "$folder/include/"
done
