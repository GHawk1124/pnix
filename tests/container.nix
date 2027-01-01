let
  pkgs = import (builtins.toPath (builtins.getEnv "PNIX_NIXPKGS")) {
    system = "x86_64-linux";
    config = {};
    overlays = [];
  };
  workload = pkgs.writeScriptBin "sum-squares" ''
    #!/bin/sh
    exec /bin/jq -cn --argjson n "''${1:-100}" \
      '{n: $n, sum: ([range(1; $n+1) | . * .] | add)}'
  '';
  image = pkgs.dockerTools.buildLayeredImage {
    name = "localhost/pnix-squares";
    tag = "1";
    compressor = "none";
    contents = [ pkgs.busybox pkgs.jq.bin workload ];
    config.Entrypoint = [ "/bin/sum-squares" ];
    extraCommands = ''
      mkdir -p etc
      echo 'root:x:0:0:root:/root:/bin/sh' > etc/passwd
      echo 'root:x:0:' > etc/group
    '';
  };
# The outer tar can record the builder's account on its last layer member.
# Normalize the transport metadata without changing any layer or config bytes.
in pkgs.runCommand "pnix-squares-normalized.tar" {} ''
  mkdir image
  tar --no-same-owner -xf ${image} -C image
  tar --format=gnu --sort=name --mtime=@1 --owner=0 --group=0 --numeric-owner \
    -cf "$out" -C image $(cd image && printf '%s\n' *)
''
