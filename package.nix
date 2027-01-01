{ pkgs }:
let
  inherit (pkgs) pkgsStatic;
  nix = "${pkgsStatic.nix.out}/bin/nix";
  git = import ./tools/git.nix { inherit pkgs; };
  portable = pkgs.fetchurl {
    url = "https://github.com/DavHau/nix-portable/releases/download/v012/nix-portable-x86_64";
    hash = "sha256-tAnFWQTJCaw67aP7ElMxn4aond0boxpd7DPUoGQUxyo=";
  };

  # Editing the launcher should not recompress the bundled tools.
  payload = pkgs.runCommand "pnix-payload" {
    nativeBuildInputs = with pkgs; [ python3 binutils zstd ];
  } ''
    mkdir "$out"
    export HOME="$TMPDIR" NIX_REMOTE="$TMPDIR/root"
    python3 ${./tools/options.py} ${nix} > "$out/options.h"
    python3 ${./tools/pack.py} "$out" \
      nix=${nix} \
      bwrap=${pkgsStatic.bubblewrap}/bin/bwrap \
      proot=${portable} \
      bash=${pkgsStatic.bashNonInteractive}/bin/bash \
      cert=${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt \
      git=${git}/bin/git \
      remote=${git}/libexec/git-core/git-remote-https
  '';
in
pkgsStatic.stdenv.mkDerivation {
  name = "pnix";
  src = ./src;
  strictDeps = true;
  buildInputs = with pkgsStatic; [ libsodium zstd ];
  buildPhase = ''
    $CC -static -Os -s -Wall -Wextra -Werror -I${payload} \
      launcher.c nvidia.c artifacts.c ${payload}/payload.S -lzstd -lsodium -o pnix
  '';
  installPhase = ''install -Dm755 pnix "$out/bin/pnix"'';

  # Skip static stdenv's propagation metadata. The launcher must stand alone.
  dontFixup = true;
  allowedReferences = [ ];
  passthru = { inherit nix portable; };
  meta.mainProgram = "pnix";
  meta.platforms = [ "x86_64-linux" ];
}
