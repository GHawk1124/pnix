#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
tmp=$(mktemp -d)
trap 'find "$tmp" -type d -exec chmod u+w {} +; rm -rf "$tmp"' EXIT
cp "${PNIX_TEST_BUSYBOX:?run the tests with nix develop -c}" "$tmp/busybox"
cd "$tmp"
# The nix-shell exit hook needs rm even when the wrapper hides the host tools.
mkdir tools
ln -s ../busybox tools/rm
export HOME="$tmp"
unset NIX_CONFIG NIX_PATH NIX_USER_CONF_FILES PNIX_NVIDIA PNIX_NVIDIA_LIB_DIR
# nix develop exports out. An exported store path can keep the GC fixture alive.
unset out
printf ok > reference
expr='builtins.toFile "pnix-export-probe" "ok"'
other='builtins.toFile "pnix-rebuild" "updated"'
cat > fixture.nix <<'NIX'
let
  mk = name: outputs: script: derivation {
    inherit name outputs;
    system = builtins.currentSystem;
    builder = ./busybox;
    bb = ./busybox;
    args = [ "sh" "-c" script ];
  };
in rec {
  binary = mk "binary" ["out"] ''"$bb" cp "$bb" "$out"'';
  directory = mk "directory" ["out"] ''"$bb" mkdir "$out"'';
  multiple = mk "multiple" ["out" "dev"] ''printf main > "$out"; printf extra > "$dev"'';
  linked = mk "linked" ["out"] ''"$bb" ln -s ${builtins.toFile "target" "via link"} "$out"'';
  relative = mk "relative" ["out"] ''l=${linked}; "$bb" ln -s "''${l##*/}" "$out"'';
  inner = mk "inner" ["out"] ''"$bb" mkdir -p "$out/real"; echo; printf 'via link' > "$out/real/file"; "$bb" ln -s "$out/real" "$out/dir"'';
  through = mk "through" ["out"] ''"$bb" ln -s ${inner}/dir/file "$out"'';
  failing = mk "failed" ["out"] ''printf unfinished > "$out"; exit 42'';
}
NIX
cat > shell.nix <<'NIX'
derivation {
  name = "shell";
  system = builtins.currentSystem;
  builder = ./busybox;
  tool = (import ./fixture.nix).binary;
}
NIX
reject() {
    if "$@" >stdout 2>stderr; then echo "Unexpected success: $*" >&2; exit 1; fi
    test -s stderr
}
check_relink() {
    rm -f relinked
    "$bin" "$@" build --offline --expr "$expr" -o relinked/ 2>/dev/null
    cmp relinked ../reference
}
check_gc() {
    "$bin" build --offline --expr 'builtins.toFile "released" "x"' -o released
    dead=$(readlink released)
    rm released
    "$bin" store gc --dry-run --offline >>gc.log 2>dry.err
    grep -q 'would also release 1 obsolete' dry.err
    test -e "$dead"
    "$bin" "$@" >>gc.log 2>&1
    test ! -e "$dead"
}
for mode in ${1:-nix bwrap proot}; do
    echo "Checking artifacts with $mode"
    export PNIX_RUNTIME="$mode" PNIX_HOME="$tmp/store-$mode"
    mkdir "$mode"
    cd "$mode"
    "$bin" export --offline --expr "$expr" -o 'file with spaces'
    test -f 'file with spaces'
    test ! -L 'file with spaces'
    cmp 'file with spaces' ../reference
    test ! -e result
    test ! -L result
    "$bin" export --offline --expr "$expr" -o race 2>first.err &
    first=$!
    "$bin" export --offline --expr "$expr" -o race 2>second.err &
    second=$!
    winners=0
    if wait "$first"; then winners=$((winners+1)); fi
    if wait "$second"; then winners=$((winners+1)); fi
    test "$winners" -eq 1
    cmp race ../reference
    mkdir flake
    cp ../busybox flake/busybox
    cat >flake/flake.nix <<'FLAKE'
{
  outputs = { self }: {
    packages.x86_64-linux.image = derivation {
      name = "artifact-fixture";
      system = "x86_64-linux";
      builder = ./busybox;
      bb = ./busybox;
      args = [ "sh" "-c" ''printf archive > payload.txt; "$bb" tar -cf "$out" payload.txt'' ];
    };
  };
}
FLAKE
    (
        cd flake
        "$bin" export .#image -o image.tar --offline
        test "$(tar -xOf image.tar payload.txt)" = archive
        "$bin" build .#image --offline
        cmp result image.tar
        test "$(tar -xOf result payload.txt)" = archive
    )
    "$bin" export -o artifact --offline -f ../fixture.nix binary
    mv artifact "../saved-$mode"
    reject "$bin" export --offline --expr "$other" -o 'file with spaces'
    cmp 'file with spaces' ../reference
    ln -s missing dangling
    reject "$bin" export --offline --expr "$expr" -o dangling
    test "$(readlink dangling)" = missing
    test ! -e missing
    for attr in failing directory multiple; do
        reject "$bin" export --offline -f ../fixture.nix "$attr" -o rejected
        case "$attr" in
            directory) grep -q 'regular file' stderr ;;
            multiple) grep -q 'exactly one output' stderr ;;
        esac
        test ! -e rejected
        test ! -L rejected
    done
    out=$("$bin" build --offline --expr "$expr" --print-out-paths)
    test "$out" = /nix/store/f3is2yryacsmn4r5rngwi7pv3x890cvs-pnix-export-probe
    test -L result
    test result -ef "$PNIX_HOME/root$out"
    cmp result ../reference
    "$bin" build --offline --no-link --expr "$other"
    cmp result ../reference
    "$bin" build --offline -o 'named link' --expr "$other"
    test "$(cat 'named link')" = updated
    "$bin" build --offline --out-link pair -f ../fixture.nix multiple
    test "$(cat pair)" = main
    test "$(cat pair-dev)" = extra
    "$bin" export --offline -f ../fixture.nix 'multiple^dev' -o selected
    test "$(cat selected)" = extra
    "$bin" store gc --offline >gc.log 2>&1
    cmp result ../reference
    test "$(cat pair-dev)" = extra
    "$bin" build --offline --expr "$other"
    test "$(cat result)" = updated
    "$bin" store gc --offline >>gc.log 2>&1
    test ! -e "$PNIX_HOME/root$out"
    test "$(cat result)" = updated
    # Recreating a link or respelling PNIX_HOME must not release a live output.
    cp -P result moved
    rm result
    mv moved result
    "$bin" build --offline --expr "$other"
    PNIX_HOME="$PNIX_HOME//" "$bin" store gc --offline >>gc.log 2>&1
    test "$(cat result)" = updated
    hosts=$(find "$PNIX_HOME/links" -name 'host-*' -lname "$PWD/result" | wc -l)
    test "$hosts" -eq 1
    ln -s .. parent
    PNIX_HOME="$PWD/parent/store-$mode" "$bin" build --offline -o alias --expr "$other"
    PNIX_HOME="$PWD/parent/store-$mode" "$bin" store gc --offline >>gc.log 2>&1
    test "$(cat result)" = updated
    test "$(cat alias)" = updated
    # Links made by older launchers record the spelling used at build time.
    ln -sfn "$PWD/parent/store-$mode/root$("$bin" eval --offline --raw --expr "$other")" result
    "$bin" store gc --offline >>gc.log 2>&1
    test "$(cat result)" = updated
    "$bin" build --offline --expr "$other"
    test "$(readlink result)" = "$PNIX_HOME/root$("$bin" eval --offline --raw --expr "$other")"
    rm result alias 'named link'
    "$bin" store gc --offline >>gc.log 2>&1
    test ! -e "$PNIX_HOME/root$("$bin" eval --offline --raw --read-only --expr "$other")"
    reject "$bin" build --offline --expr "$expr" -o 'file with spaces'
    cmp 'file with spaces' ../reference
    # Nix accepts options before the command, grouped short options and a last -o.
    "$bin" --offline -L build -f ../fixture.nix multiple -vLo grouped 2>/dev/null
    test "$(cat grouped)" = main
    "$bin" nix --option substitute false build --offline --expr "$expr" -o first -o last
    test ! -L first
    cmp last ../reference
    "$bin" --offline export --expr "$expr" -o leading
    cmp leading ../reference
    reject "$bin" export --offline --expr "$expr" -Lo bar -o foo
    test ! -L bar
    "$bin" build --offline --expr "$expr" --no-link -o relinked
    cmp relinked ../reference
    check_relink -j 1
    check_relink -vj 1
    check_relink -vj1
    check_relink --build-cores 1
    # Exported files follow the umask.
    (umask 022; "$bin" export --offline --expr "$expr" -o shared; "$bin" export --offline -f ../fixture.nix binary -o program)
    test "$(stat -c %a shared)" = 644
    test "$(stat -c %a program)" = 755
    # An output can be a link to another store path.
    "$bin" build --offline -f ../fixture.nix linked -o linked
    "$bin" store gc --offline >>gc.log 2>&1
    test "$(cat linked)" = 'via link'
    "$bin" build --offline -f ../fixture.nix relative -o relative
    "$bin" build --offline -f ../fixture.nix through -o through
    "$bin" build --offline -f ../fixture.nix through -o through
    "$bin" store gc --offline >>gc.log 2>&1
    test "$(cat relative)" = 'via link'
    test "$(cat through)" = 'via link'
    # A link the user made to a file inside an output is not a result link.
    ln -s "$(readlink through)" mine
    reject "$bin" build --offline --expr "$expr" -o mine
    test "$(cat mine)" = 'via link'
    reject "$bin" export --offline -f ../fixture.nix linked -o rejected
    grep -q 'not a symlink' stderr
    # Every spelling of GC releases roots. A dry run must not.
    check_gc --offline store gc
    check_gc store --offline gc
    check_gc nix-store -v --gc
    check_gc nix-collect-garbage
    # A rebuild replaces a result made with another PNIX_HOME.
    PNIX_HOME="$PNIX_HOME-other" "$bin" build --offline --expr "$expr" -o last
    cmp last ../reference
    # nix-shell cannot enter the native chroot store, so auto must use a wrapper.
    shell() {
        # shellcheck disable=SC2016  # nix-shell supplies and expands $tool.
        PATH="$tmp/tools:$PATH" "$bin" nix-shell --option substitute false ../shell.nix \
            --run 'test -x "$tool" && echo inside'
    }
    if [ "$mode" = nix ]; then
        reject shell
        grep -q 'nix-shell needs' stderr
        test "$(PNIX_RUNTIME=auto shell)" = inside
    else
        test "$(shell)" = inside
    fi
    cd ..
    find "$PNIX_HOME" -type d -exec chmod u+w {} +
    rm -rf "$PNIX_HOME"
    cmp "saved-$mode" busybox
    cmp "$mode/file with spaces" reference
    test "$(tar -xOf "$mode/flake/image.tar" payload.txt)" = archive
    echo "PASS $mode: export, rejection, links, GC and independent bytes"
done
