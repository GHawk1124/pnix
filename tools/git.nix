{ pkgs }:
let
  inherit (pkgs) lib pkgsStatic;
  # Git handles SSH separately. libssh2 would pull OpenSSL back into libcurl.
  noSsh = { scpSupport = false; };
  curl = (pkgsStatic.curlWithGnuTls.override noSsh).overrideAttrs (old: {
    configureFlags = old.configureFlags ++ [
      # Without a prefix, curl uses pkg-config for GnuTLS's static dependencies.
      "--with-gnutls"
      # GnuTLS exports a private memset_explicit that musl headers don't declare.
      "ac_cv_func_memset_explicit=no"
    ];
    # Skip the GnuTLS variant's symlinks to shared libraries on static targets.
    postInstall = (pkgsStatic.curl.override noSsh).postInstall;
  });
  git = pkgsStatic.gitMinimal.override { inherit curl; openssl = null; };
in
git.overrideAttrs (old: {
  configureFlags = old.configureFlags ++ [ "--without-openssl" "ac_cv_lib_curl_curl_global_init=yes" ];
  makeFlags = old.makeFlags ++ [ "NO_OPENSSL=1" "CURL_CONFIG=${lib.getDev curl}/bin/curl-config" ];
  # Rename Git’s error symbol to avoid a static collision with gnulib in libidn2.
  postPatch = (old.postPatch or "") + ''
    sed -i '/^int error(/s/ __attribute__/ __asm__("git_error") __attribute__/' git-compat-util.h
    grep -q '__asm__("git_error")' git-compat-util.h
    # Wrappers can hide the target of the host's /bin/sh. Fall back to PATH.
    substituteInPlace run-command.c --replace-fail 'return xstrdup(SHELL_PATH);' \
      'char *sh = access(SHELL_PATH, X_OK) ? locate_in_PATH("sh") : NULL; return sh ? sh : xstrdup(SHELL_PATH);'
  '';
  postInstall = (old.postInstall or "") + ''
    # Inspect both payloads before stripping. A static ELF has no DT_NEEDED list.
    ${pkgsStatic.stdenv.cc.targetPrefix}nm -j --defined-only "$out/bin/git" > git.symbols
    ${pkgsStatic.stdenv.cc.targetPrefix}nm -j --defined-only "$out/libexec/git-core/git-remote-https" > https.symbols
    if grep -Em1 '^(SSL_|OPENSSL_|OpenSSL_|EVP_|OSSL_|CRYPTO_|ossl_)' git.symbols https.symbols; then
      echo "Unexpected OpenSSL symbols in bundled Git" >&2
      exit 1
    fi
    grep -qx gnutls_handshake https.symbols || { echo "Missing GnuTLS in Git HTTPS helper" >&2; exit 1; }
  '';
  doCheck = false;
})
