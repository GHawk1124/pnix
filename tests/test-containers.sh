#!/usr/bin/env bash
# Offline image builds after one signed input fetch. No registry or daemon.
set -euo pipefail
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
: "${PNIX_NIXPKGS:?Set PNIX_NIXPKGS to an absolute nixpkgs source directory}"
[[ -f $PNIX_NIXPKGS/flake.nix && $PNIX_NIXPKGS == /* ]]
app=${APPTAINER_BIN:-apptainer}
podman --version
"$app" version
sha256sum "$bin" tests/container.nix
mkdir -p .build
out=$(mktemp -d "$PWD/.build/images.XXXXXXXX")
work=$(mktemp -d "$PWD/.build/container-test.XXXXXXXX")
echo "Artifacts: $out"
trap 'find "$work" -type d -exec chmod u+w {} +; rm -rf "$work"' EXIT
# Host store paths disappear when Bubblewrap or PRoot maps the private store.
cp -a "$PNIX_NIXPKGS/" "$work/pkgs"
export PNIX_NIXPKGS=$work/pkgs
builder() (
    export HOME=$work/home PNIX_HOME=$work/$mode PNIX_RUNTIME=$runtime PNIX_DEBUG=1
    unset NIX_CONFIG NIX_PATH NIX_USER_CONF_FILES XDG_CACHE_HOME XDG_DATA_HOME XDG_CONFIG_HOME
    mkdir -p "$HOME"
    "$bin" "$@"
)
mode=seed runtime=nix
builder hash path "$PNIX_NIXPKGS"
builder build --impure --dry-run -f tests/container.nix >"$work/plan" 2>&1
# Only prefetch substitute paths. Leave the image derivations unbuilt.
mapfile -t paths < <(awk '/^  \/nix\/store\// && !/\.drv$/ {print $1}' "$work/plan")
if (( ! ${#paths[@]} )); then cat "$work/plan" >&2; exit 1; fi
echo "Prefetching ${#paths[@]} paths"
builder copy --from https://cache.nixos.org "${paths[@]}" >"$work/copy.log" 2>&1 ||
    { tail -20 "$work/copy.log"; exit 1; }
pod() {
    podman --root "$dir/root" --runroot "$dir/run" --storage-driver=vfs \
        --tmpdir "$dir/tmp/podman" --events-backend=file "$@"
}
check() {
    local engine=$1 expected=$2 actual
    shift 2
    actual=$("$@")
    echo "$mode $engine $actual"
    [[ $actual == "$expected" ]]
}
tag=localhost/pnix-squares:1
for mode in nix bwrap proot; do
    runtime=$mode
    dir=$work/engine-$mode
    mkdir -p "$dir"/{tmp,cache}
    export APPTAINER_CACHEDIR=$dir/cache APPTAINER_TMPDIR=$dir/tmp APPTAINER_CONFIGDIR=$dir/config
    export TMPDIR=$dir/tmp
    cp -a --reflink=auto "$work/seed" "$work/$mode"
    opts=(--offline --option substitute false --impure -f tests/container.nix)
    log=$out/$mode.log
    builder build --cores 4 --max-jobs 2 -L "${opts[@]}" -o "$work/$mode.result" >"$log" 2>&1 ||
        { tail -25 "$log"; exit 1; }
    grep -Fx "pnix runtime=$mode" "$log"
    grep "^building .*pnix-squares.tar.drv" "$log"
    grep "^building .*pnix-squares-normalized.tar.drv" "$log"
    builder export "${opts[@]}" -o "$out/$mode.tar"
    cmp "$work/$mode.result" "$out/$mode.tar"
    sha256sum "$out/$mode.tar"
    pod load -i "$work/$mode.result" >"$dir/load.log" 2>&1 ||
        { cat "$dir/load.log"; exit 1; }
    id=$(pod image inspect --format '{{.Id}}' "$tag")
    echo "$mode Podman image $id"
    [[ -n $id && $id == "${reference:=$id}" ]]
    check Podman '{"n":100,"sum":338350}' pod run --rm --pull=never --network=none "$tag"
    check Podman '{"n":37,"sum":17575}' pod run --rm --pull=never --network=none "$tag" 37
    pod image rm "$tag" > /dev/null
    "$app" build --mksquashfs-args "-processors 4" "$out/$mode.sif" "docker-archive://$out/$mode.tar"
    check Apptainer '{"n":100,"sum":338350}' "$app" run --containall --cleanenv "$out/$mode.sif"
    check Apptainer '{"n":37,"sum":17575}' "$app" run --containall --cleanenv "$out/$mode.sif" 37
    echo "PASS $mode"
done
cmp "$out/nix.tar" "$out/bwrap.tar"
cmp "$out/nix.tar" "$out/proot.tar"
echo 'PASS: all three Docker archives are byte-identical'
