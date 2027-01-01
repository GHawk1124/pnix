#!/bin/sh
set -eu
cd "$(dirname "$0")"
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
bb=${PNIX_TEST_BUSYBOX:?run the tests with nix develop -c}
dir=$(mktemp -d)
trap 'chmod -R u+w "$dir"; rm -rf "$dir"' EXIT
export HOME="$dir" PNIX_HOME="$dir/pnix"
for m in auto nix bwrap proot; do
    PNIX_RUNTIME=$m ./tests/smoke.sh "$bb"
done
BLOCK_NS=1 ./tests/smoke.sh "$bb" 2>"$dir/log" || { cat "$dir/log"; exit 1; }
grep -q 'runtime=proot' "$dir/log"
echo "Detected namespace restriction and selected PRoot."
BLOCK_MOUNT=1 ./tests/smoke.sh "$bb" 2>"$dir/log" || { cat "$dir/log"; exit 1; }
grep -q 'runtime=proot' "$dir/log"
echo "Detected mount restriction and selected PRoot."
PNIX_MEMFD=1 ./tests/smoke.sh "$bb"
PNIX_MEMFD=1 "$bin" eval --offline --expr 42 | grep -qx 42
test -z "$(find "$dir/pnix" -name nix -type f)"
for i in 1 2 3 4; do "$bin" --version > "$dir/$i" & done
wait
for i in 1 2 3 4; do grep -q '(Nix)' "$dir/$i"; done
"$bin" nix-store --version | grep -q nix-store
test "$("$bin" nix eval --offline --expr 42)" = 42
test "$("$bin" nix-instantiate --eval --expr '6*7')" = 42
if PNIX_RUNTIME=invalid "$bin" --version 2>/dev/null; then exit 1; fi
echo "Concurrent installation, memfd and legacy CLI checks passed."

./tests/nvidia.sh
./tests/artifacts.sh
./tests/git.sh
./tests/failures.sh
