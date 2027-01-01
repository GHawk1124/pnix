#!/bin/sh
# The launcher inspects the fixture's ELF header but never loads a fake driver.
set -eu
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
dir=$(mktemp -d)
trap 'chmod -R u+w "$dir"; rm -rf "$dir"' EXIT
export HOME="$dir" PNIX_HOME="$dir/pnix" PNIX_NVIDIA_LIB_DIR="$dir/missing"
unset PNIX_NVIDIA
PNIX_NVIDIA=off "$bin" --version >/dev/null
if "$bin" --version 2>/dev/null; then exit 1; fi

# A SONAME in a different directory can point to the versioned driver.
mkdir "$dir/driver" "$dir/links"
export PNIX_NVIDIA_LIB_DIR="$dir/links"
cd "$dir/driver"
cc -shared -x c /dev/null -o libcuda.so.620.85.02
ln -s ../driver/libcuda.so.620.85.02 "$dir/links/libcuda.so.1"
touch libnvidia-ptxjitcompiler.so.620.85.02
ln -s libnvidia-ptxjitcompiler.so.620.85.02 libnvidia-ptxjitcompiler.so.1
selected='libnvidia-ml.so.1 libnvidia-nvvm70.so.4 libdxcore.so libnvidia-tileiras.so.1 libnvidia-opencl.so.1 libcudadebugger.so.1'
excluded='libunrelated.so libc.so.6 libnvidia-glcore.so.1 libnvidia-encode.so.1 libcuda.so.bak libnvidia-ml.so.1.old'
for name in $selected $excluded; do touch "$name"; done
ln -s libunrelated.so libnvidia-allocator.so.1
if PNIX_NVIDIA=invalid "$bin" --version 2>/dev/null; then exit 1; fi
PNIX_NVIDIA=on "$bin" --version >/dev/null
set -- "$PNIX_HOME/nvidia/"*
test "$#" -eq 1
cache=$1
test "$cache/libcuda.so.1" -ef libcuda.so.620.85.02
test "$cache/libnvidia-ptxjitcompiler.so.1" -ef libnvidia-ptxjitcompiler.so.620.85.02
for name in $selected; do
    test "$cache/$name" -ef "$name" || { echo "Missing driver library $name" >&2; exit 1; }
done
for name in $excluded libnvidia-allocator.so.1; do
    if [ -e "$cache/$name" ] || [ -L "$cache/$name" ]; then
        echo "Unexpected driver library $name" >&2
        exit 1
    fi
done
echo "NVIDIA policy, compute libraries, SONAMEs and excluded aliases passed."
