#!/bin/sh
# Interrupted launches, full disks, unusual users and environments. Offline.
set -eu
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
tmp=$(mktemp -d)
trap 'chmod -R u+w "$tmp"; rm -rf "$tmp"' EXIT
cp "${PNIX_TEST_BUSYBOX:?run the tests with nix develop -c}" "$tmp/busybox"
cd "$tmp"
export HOME="$tmp"
unset NIX_CONFIG NIX_PATH PNIX_RUNTIME PNIX_NVIDIA PNIX_NVIDIA_LIB_DIR
cat > fixture.nix <<'NIX'
let
  mk = name: script: derivation {
    inherit name;
    system = builtins.currentSystem;
    builder = ./busybox;
    bb = ./busybox;
    args = [ "sh" "-c" script ];
  };
in rec {
  slow = mk "slow" ''echo started; "$bb" sleep 8; echo done > "$out"'';
  # dd replaces its stdout, so the shell must stay to keep Nix's log pipe open.
  big = mk "big" ''"$bb" dd if=/dev/zero of="$out" bs=1M count=1500 2>/dev/null; true'';
  quick = mk "quick" ''echo quick > "$out"'';
}
NIX
wait_for() {
    for _ in $(seq 100); do
        if "$@"; then return; fi
        sleep 0.1
    done
    echo "Timed out waiting for $*" >&2
    exit 1
}
jobs_finished() { ! pgrep -f "$PNIX_HOME" >/dev/null; }
copy_started() { test -n "$(ls -A copy)"; }
for mode in ${1:-nix bwrap proot}; do
    export PNIX_RUNTIME="$mode" PNIX_HOME="$tmp/store-$mode"
    mkdir "$mode"
    cd "$mode"
    # Signal only the launcher. The build must stop and leave no roots behind.
    "$bin" build --offline -L -f ../fixture.nix slow > log 2>&1 &
    pid=$!
    wait_for grep -q started log
    kill -TERM "$pid"
    start=$(date +%s)
    rc=0
    wait "$pid" || rc=$?
    test "$rc" -eq 143
    test $(($(date +%s)-start)) -lt 4
    test ! -L result
    test -z "$(ls "$PNIX_HOME/links")"
    wait_for jobs_finished
    # The same without a result link, and for a hangup that only the session
    # leader receives.
    "$bin" build --offline --no-link -L -f ../fixture.nix slow > log 2>&1 &
    pid=$!
    wait_for grep -q started log
    kill -TERM "$pid"
    wait "$pid" || true
    wait_for jobs_finished
    python3 -I -c '
import os, pty, sys
pid, fd = pty.fork()
if not pid:
    os.execv(sys.argv[1], sys.argv[1:])
seen = b""
while b"started" not in seen:
    seen += os.read(fd, 4096)
os.close(fd)
' "$bin" build --offline -L -f ../fixture.nix slow
    wait_for jobs_finished
    test -z "$(ls "$PNIX_HOME/links")"
    # A killed Nix is a failed build, even if the wrapper reports success.
    "$bin" build --offline -L -f ../fixture.nix slow > log 2>&1 &
    pid=$!
    wait_for grep -q started log
    pkill -KILL -f "^$PNIX_HOME/runtime/[^ ]*/nix build"
    if wait "$pid"; then echo "A killed build succeeded" >&2; exit 1; fi
    wait_for jobs_finished
    echo "PASS $mode: termination, hangup and a killed Nix"
    cd ..
done
export PNIX_RUNTIME=nix PNIX_HOME="$tmp/store"
if [ "${1:-nix}" != nix ]; then exit 0; fi

# Interrupt an export during its copy.
mkdir copy
"$bin" build --offline --no-link -f fixture.nix big 2>log
"$bin" export --offline -f fixture.nix big -o copy/big 2>log &
pid=$!
wait_for copy_started
kill -TERM "$pid"
if wait "$pid"; then echo "Export survived the signal" >&2; exit 1; fi
test -z "$(ls -A copy)"
echo "PASS interrupted export leaves no partial file"

# Extraction onto a full filesystem reports the cause and cleans up.
mkdir small
unshare -Urm sh -es -- "$bin" <<'SH'
    mount -t tmpfs -o size=12m,mode=0700 tmpfs small
    rc=0
    PNIX_HOME="$PWD/small/p" "$1" --version 2>full.err || rc=$?
    test "$rc" -eq 1
    test -z "$(find small -type f -name "nix*")"
SH
grep -q 'No space left' full.err
echo "PASS full disk is reported without debris"

# Root in a namespace has no build group and cannot call setgroups.
unshare -Urm env PNIX_HOME="$tmp/root-store" "$bin" build --offline --no-link -f fixture.nix quick 2>root.err ||
    { cat root.err >&2; exit 1; }
if unshare -Ur --map-auto true 2>/dev/null; then
    unshare -Ur --map-auto env PNIX_HOME="$tmp/mapped-store" "$bin" build --offline --no-link -f fixture.nix quick 2>root.err ||
        { cat root.err >&2; exit 1; }
    unshare -Ur --map-auto rm -rf "$tmp/mapped-store" 2>/dev/null || true
fi
echo "PASS root without a build group"

# One store under two mount points is still one store.
mkdir -p one/store two
unshare -Urm sh -es -- "$bin" 2>bind.err <<'SH' || { cat bind.err >&2; exit 1; }
    mount --bind one two
    PNIX_HOME="$PWD/two/store" "$1" build --offline -f fixture.nix quick -o bound
    PNIX_HOME="$PWD/one/store" "$1" store gc --offline
    test "$(cat bound)" = quick
SH
echo "PASS bind-mounted store keeps its roots"

# A directory named git is not Git, and files hidden by a wrapper are replaced.
mkdir -p names/git hide
PNIX_HOME="$tmp/gitdir" PATH="$tmp/names" "$bin" --version >/dev/null
test -n "$(find "$tmp/gitdir/runtime" -name git)"
ln -s /nix/store/missing hide/ca
ca=$(PNIX_RUNTIME=bwrap NIX_SSL_CERT_FILE="$tmp/hide/ca" "$bin" eval --impure --raw --expr 'builtins.getEnv "NIX_SSL_CERT_FILE"')
test -s "$ca"
# The chain may also pass through the hidden /nix and come out again.
ln -s "$tmp/hide/ca" hide/indirect
ca=$(PNIX_RUNTIME=bwrap GIT_SSL_CAINFO="$tmp/hide/indirect" "$bin" eval --impure --raw --expr 'builtins.getEnv "GIT_SSL_CAINFO"')
test -s "$ca"
ca=$(NIX_SSL_CERT_FILE=/missing/ca "$bin" eval --impure --raw --expr 'builtins.getEnv "NIX_SSL_CERT_FILE"')
test -s "$ca"
echo "PASS Git and certificate discovery"
