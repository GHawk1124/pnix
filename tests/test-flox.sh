#!/usr/bin/env bash
# Integration test for x86-64 Linux. Requires cc and a compatible NVIDIA GPU.
set -euo pipefail
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
mkdir -p .build
work=$(mktemp -d "$PWD/.build/flox.XXXXXXXX")
trap 'find "$work" -type d -exec chmod u+w {} +; rm -rf "$work"' EXIT
export HOME="$work/home" PNIX_HOME="$work/data" PNIX_DEBUG=1
mkdir "$HOME"
unset PNIX_NVIDIA PNIX_NVIDIA_LIB_DIR NIX_PATH NIX_USER_CONF_FILES XDG_CONFIG_HOME XDG_CACHE_HOME XDG_DATA_HOME
export NIX_CONFIG='substituters = https://cache.flox.dev
trusted-public-keys = flox-cache-public-1:7F4OyH7ZCnFhcze3fJdfyXYLQw/aV7GEed86nQ7IsOs=
require-sigs = true
max-jobs = 0
builders ='
expr='let
  src = builtins.fetchTarball {
    url = "https://codeload.github.com/flox/nixpkgs/tar.gz/0a961f2ba865a8881a7689536f72d7a37a9b0c9b";
    sha256 = "sha256-cFFBlN1oB3vUYCTO5xXnLITRXejvLt/Nu7qx63hJFRs=";
  };
  cuda = (import src { system = "x86_64-linux"; config.allowUnfree = true; }).cudaPackages;
in [ cuda.cuda_cudart cuda.cuda_nvrtc.lib cuda.cuda_nvrtc.include ]'
echo "pnix SHA-256: $(sha256sum "$bin")"
echo "Flox nixpkgs 0a961f2ba865a8881a7689536f72d7a37a9b0c9b"
for key in substituters trusted-public-keys require-sigs max-jobs builders; do
    echo "$key = $("$bin" config show "$key")"
done
"$bin" build --no-link --print-out-paths --expr "$expr" > "$work/out"
mapfile -t outputs < "$work/out"
[[ ${#outputs[@]} == 3 ]]
"$bin" store verify --offline --recursive --sigs-needed 1 "${outputs[@]}"
"$bin" path-info --offline --sigs "${outputs[@]}" | tee "$work/sigs"
[[ $(grep -c 'flox-cache-public-1:' "$work/sigs") == 3 ]]
echo 'PASS: Flox signatures and closure contents verified offline'
if [[ ${1:-} == --cache-only ]]; then exit 0; fi
root=$PNIX_HOME/root
rt=$(grep cuda_cudart "$work/out")
nv=$(grep 'cuda_nvrtc-.*-lib' "$work/out")
header=$(grep 'cuda_nvrtc-.*-include' "$work/out")
loader=("$root"/nix/store/*-glibc-*/lib/ld-linux-x86-64.so.2)
glibc=${loader[0]#"$root"}
cc -O2 -I"$root$rt/include" -I"$root$header/include" -I "$root"/nix/store/*-cuda_crt-*/include \
  tests/flox-cuda.c -L"$root$rt/lib" -L"$root$nv/lib" -L"$root$rt/lib/stubs" \
  -lcudart -lnvrtc -lcuda -ldl -o "$work/probe"
# Supply only the private CUDA toolkit and libc. pnix must locate libcuda.
for mode in nix bwrap proot; do
    echo "Testing NVIDIA passthrough with $mode"
    PNIX_RUNTIME=$mode CUDA_CACHE_DISABLE=1 LD_LIBRARY_PATH="$rt/lib:$nv/lib:${glibc%/*}" \
        "$bin" shell --offline "$rt" "$nv" -c "$glibc" "$work/probe"
done
