#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
: "${PNIX_NIXPKGS:?Set PNIX_NIXPKGS to an absolute nixpkgs source path}"
export PNIX_NIXPKGS PNIX_DEBUG=1
mkdir -p .build
dir=$(mktemp -d "$PWD/.build/vim.XXXXXXXX")
echo "Private store and logs in $dir"
mkdir "$dir/home"
export HOME="$dir/home" PNIX_HOME="$dir/home/data"
unset NIX_PATH NIX_CONFIG
timed_build() {
    phase=$1
    shift
    start=$(date +%s%N)
    "$bin" build --no-link --print-out-paths --cores 8 --max-jobs 1 --impure -L "$@" > "$dir/$phase.out" 2> "$dir/$phase.log" || {
        tail -35 "$dir/$phase.log" >&2
        exit 1
    }
    end=$(date +%s%N)
    echo "$phase $(( (end-start)/1000000 )) ms" | tee -a "$dir/times"
}
: > "$dir/times"
echo "pnix SHA-256: $(sha256sum "$bin")"
timed_build inputs -f tests/vim-build.nix inputs
timed_build source --offline --option substitute false -f tests/vim-build.nix vim
grep -q 'building .*vim-.*drv' "$dir/source.log" || { echo 'Already built. Use a fresh store to time compilation.' >&2; exit 1; }
timed_build cached --offline --option substitute false -f tests/vim-build.nix vim
cmp "$dir/source.out" "$dir/cached.out"
out=$(head -1 "$dir/source.out")
for mode in nix bwrap proot; do
    export PNIX_RUNTIME=$mode
    "$bin" shell --offline "$out" -c vim --version > "$dir/version"
    head -1 "$dir/version"
    printf 'pnix test\n' > "$dir/input"
    "$bin" shell --offline "$out" -c vim -Nu NONE -i NONE -n -es "$dir/input" -c '%s/pnix/compiled/' -c 'wq'
    grep -qx 'compiled test' "$dir/input"
    echo "Headless edit passed under $mode using $out"
done
