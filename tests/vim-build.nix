let
  pkgs = import (builtins.toPath (builtins.getEnv "PNIX_NIXPKGS")) {
    config = {};
    overlays = [];
  };
  vim = pkgs.vim.overrideAttrs (old: {
    allowSubstitutes = false;
    # Distinct output path even if the stock Vim package is already installed.
    pnixSourceBuild = "1";
  });
in { inherit vim; inputs = vim.inputDerivation; }
