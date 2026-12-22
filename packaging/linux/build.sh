#!/bin/sh
# Build the self-contained archive inside the mcc51-linux-builder image:
#   docker run --rm -v "$PWD:/src" mcc51-linux-builder packaging/linux/build.sh
# Writes dist/mcc51-<version>-linux-x86_64.tar.gz and the SDCC source tarball.
set -eu
src=$(cd "$(dirname "$0")/../.." && pwd)
out=${1:-$src/dist}
build=/tmp/mcc51-build
stage=/tmp/mcc51-stage

cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DMCC51_STATIC=ON \
    -DMCC51_BUNDLE_TOOLS=/opt/sdcc/bin -DBUILD_TESTING=OFF
ninja -C "$build"
version=$(sed -n 's/^#define MCC51_VERSION "\(.*\)"$/\1/p' "$build/generated/Config.h")
name=mcc51-$version-linux-x86_64
root=$stage/$name
rm -rf "$stage"
cmake --install "$build" --prefix "$root"
strip "$root/bin/mcc51"

# Licenses of what the binary contains or ships beside it.
third=$root/share/doc/mcc51/third-party
mkdir -p "$third/llvm" "$third/sdcc"
for f in /usr/share/doc/libllvm*/copyright /usr/share/doc/libclang-cpp*/copyright; do
    [ -f "$f" ] && cp "$f" "$third/llvm/$(basename "$(dirname "$f")").copyright"
done
cp /opt/sdcc/COPYING "$third/sdcc/COPYING"
sdcc_src=$(basename /opt/sdcc/sdcc-src-*.tar.bz2)
cat > "$third/sdcc/README" <<EOF
lib/mcc51/bin/sdas8051 and lib/mcc51/bin/sdld are SDCC's 8051 assembler and
linker, built unmodified from $sdcc_src under the GNU GPL (see COPYING).
The same source tarball is published with each mcc51 release, and at
https://sourceforge.net/projects/sdcc/files/sdcc/
EOF

# The archive must need nothing beyond glibc.
needed=$(objdump -p "$root/bin/mcc51" "$root/lib/mcc51/bin/sdas8051" "$root/lib/mcc51/bin/sdld" |
    sed -n 's/^ *NEEDED *//p' | sort -u)
extra=$(echo "$needed" | grep -vE '^(libc|libm|libdl|libpthread|librt|ld-linux-x86-64)\.so' || true)
if [ -n "$extra" ]; then
    echo "error: the archive needs $extra" >&2
    exit 1
fi

# Smoke test from the staged tree, with no other tools on PATH.
work=$(mktemp -d)
printf '__sfr __at(0x90) P1;\nvoid main(void) { for (unsigned char i = 0;; ++i) P1 = i; }\n' > "$work/t.c"
env -i PATH=/nonexistent "$root/bin/mcc51" -c "$work/t.c" -o "$work/t.bc"
env -i PATH=/nonexistent "$root/bin/mcc51" link "$work/t.bc" -o "$work/t.hex"
test -s "$work/t.hex"

mkdir -p "$out"
tar -C "$stage" --owner=0 --group=0 -czf "$out/$name.tar.gz" "$name"
cp "/opt/sdcc/$sdcc_src" "$out/"
echo "$out/$name.tar.gz"
