#!/bin/sh
# Usage: ./tests/smoke.sh /absolute/path/to/static/busybox
set -eu
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
dir=$(mktemp -d)
trap 'chmod -R u+w "$dir"; rm -rf "$dir"' EXIT
mkdir "$dir/bin" "$dir/home"
cp "$1" "$dir/bin/busybox"
cat > "$dir/example.nix" <<'NIX'
derivation {
  name = "echo";
  system = builtins.currentSystem;
  builder = /bin/busybox;
  bb = /bin/busybox;
  args = [ "sh" "-c" ''
    "$bb" mkdir -p "$out/bin"
    "$bb" cp "$bb" "$out/bin/echo"
  '' ];
}
NIX
# Seccomp filter: mount(2) returns EACCES and everything else is allowed.
printf '\040\000\000\000\000\000\000\000\025\000\000\001\245\000\000\000\006\000\000\000\015\000\005\000\006\000\000\000\000\000\377\177' > "$dir/no-mount"
minimal() {
    bwrap ${BLOCK_NS:+--unshare-user --disable-userns} ${BLOCK_MOUNT:+--seccomp 9} --ro-bind "$dir/bin" /bin --ro-bind "$bin" /pnix \
        --ro-bind "$dir/example.nix" /example.nix --bind "$dir/home" /home \
        --dev /dev --proc /proc --tmpfs /tmp --clearenv --setenv HOME /home \
        --setenv PNIX_DEBUG 1 --setenv PNIX_RUNTIME "${PNIX_RUNTIME:-auto}" --setenv PNIX_MEMFD "${PNIX_MEMFD:-0}" --setenv PATH /bin --chdir /home /pnix "$@" 9<"$dir/no-mount"
}
test "$(minimal eval --offline --expr '6*7')" = 42
test "$(minimal run --offline --impure --expr "{ app = import /example.nix; }" app -- 'hello world')" = 'hello world'
echo "Offline eval, build and execution passed without host /nix."
