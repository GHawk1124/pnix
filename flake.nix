{
  description = "Single-file Nix launcher for x86-64 Linux";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { nixpkgs, ... }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      pnix = import ./package.nix { inherit pkgs; };
      testEnv = {
        PNIX_TEST_BIN = "${pnix}/bin/pnix";
        PNIX_NIXPKGS = nixpkgs.outPath;
      };
      nvidiaLibs = pkgs.runCommand "nvidia-libs.h" { } ''
        ${pkgs.python3}/bin/python3 ${./tools/nvidia.py} \
          ${pkgs.libnvidia-container.src}/src/nvc_info.c \
          ${pkgs.nvidia-container-toolkit.src}/pkg/nvcdi/driver-nvml.go > "$out"
      '';
    in {
      packages.${system} = {
        default = pnix;
        inherit pnix;
        nvidia-libs = nvidiaLibs;
      };

      checks.${system}.launcher = pkgs.runCommandCC "pnix-check" testEnv ''
        diff -u ${./src/nvidia-libs.h} ${nvidiaLibs}
        export HOME="$TMPDIR" PNIX_RUNTIME=nix
        "$PNIX_TEST_BIN" --version
        test "$("$PNIX_TEST_BIN" eval --offline --expr '6*7')" = 42
        sh ${./tests/nvidia.sh}
        touch "$out"
      '';

      devShells.${system} = {
        default = pkgs.mkShell (testEnv // {
          packages = with pkgs; [ binutils bubblewrap git openssl procps python3 util-linux ];
          PNIX_TEST_BUSYBOX = "${pkgs.pkgsStatic.busybox}/bin/busybox";
          PNIX_TEST_NIX = pnix.nix;
          PNIX_TEST_PORTABLE = pnix.portable;
        });
        containers = pkgs.mkShellNoCC (testEnv // { packages = [ pkgs.apptainer ]; });
      };
    };
}
