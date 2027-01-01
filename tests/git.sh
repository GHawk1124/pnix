#!/bin/sh
# Offline checks of the bundled Git. The host OpenSSL CLI issues a test certificate.
set -eu
cd "$(dirname "$0")/.."
bin=${PNIX_TEST_BIN:-$PWD/result/bin/pnix}
tmp=$(mktemp -d)
server=
cleanup() {
    if [ -n "$server" ]; then
        kill "$server" 2>/dev/null || true
        wait "$server" 2>/dev/null || true
    fi
    chmod -R u+w "$tmp"
    rm -rf "$tmp"
}
trap cleanup EXIT
export HOME="$tmp" PNIX_GIT=1 GIT_CONFIG_NOSYSTEM=1
export NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
unset NIX_CONFIG NIX_PATH NIX_USER_CONF_FILES PNIX_HOME NIX_SSL_CERT_FILE SSL_CERT_FILE
unset GIT_EXEC_PATH GIT_SSL_CAINFO GIT_SSL_CAPATH GIT_SSL_NO_VERIFY XDG_CONFIG_HOME
unset GIT_CONFIG_GLOBAL GIT_CONFIG_PARAMETERS GIT_CONFIG_COUNT
mkdir "$tmp/www" "$tmp/empty"
git init -q -b main "$tmp/work"
echo fetched > "$tmp/work/file"
git -C "$tmp/work" add file
git -C "$tmp/work" -c user.name=t -c user.email=t@example.invalid commit -qm fixture
git clone -q --bare "$tmp/work" "$tmp/www/bare.git"
git -C "$tmp/www/bare.git" update-server-info
rev=$(git -C "$tmp/work" rev-parse HEAD)
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=127.0.0.1 \
    -addext subjectAltName=IP:127.0.0.1 -keyout "$tmp/key.pem" -out "$tmp/cert.pem" \
    2>"$tmp/openssl.log" || { cat "$tmp/openssl.log" >&2; exit 1; }
python3 -I -u - "$tmp" >"$tmp/server" 2>"$tmp/requests" <<'PY' &
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import os, ssl, sys, threading

os.chdir(sys.argv[1])
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain("cert.pem", "key.pem")
os.chdir("www")
http = ThreadingHTTPServer(("127.0.0.1", 0), SimpleHTTPRequestHandler)
https = ThreadingHTTPServer(("127.0.0.1", 0), SimpleHTTPRequestHandler)
https.socket = context.wrap_socket(https.socket, server_side=True)
threading.Thread(target=http.serve_forever, daemon=True).start()
print(http.server_port, https.server_port)
https.serve_forever()
PY
server=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do
    if [ -s "$tmp/server" ]; then break; fi
    sleep 0.2
done
read -r port tls_port < "$tmp/server" || { cat "$tmp/requests" >&2; exit 1; }
tls_url="https://127.0.0.1:$tls_port/bare.git"
# Make Git fail if the packaged curl doesn't support the selected TLS backend.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=http.sslBackend GIT_CONFIG_VALUE_0=gnutls
fetch() {
    "$bin" eval --raw --impure --expr \
        "builtins.readFile ((builtins.fetchGit { url = \"$1\"; ref = \"main\"; rev = \"$rev\"; }) + \"/file\")"
}
for mode in ${1:-nix bwrap proot}; do
    export PNIX_RUNTIME="$mode" PNIX_HOME="$tmp/store-$mode" XDG_CACHE_HOME="$tmp/cache-$mode"
    # Check rejection first, before a successful fetch can populate Nix's cache.
    if PATH="$tmp/empty" fetch "$tls_url" >"$tmp/out" 2>"$tmp/err"; then
        echo "Unexpectedly trusted a self-signed Git server" >&2
        exit 1
    fi
    grep -Eiq 'certificate (verification|verify) failed|self.signed certificate|certificate is not trusted' "$tmp/err" ||
        { cat "$tmp/err" >&2; exit 1; }
    test "$(PATH="$tmp/empty" NIX_SSL_CERT_FILE="$tmp/cert.pem" fetch "$tls_url")" = fetched
    test "$(fetch "http://127.0.0.1:$port/bare.git")" = fetched
    test "$(fetch "file://$tmp/www/bare.git")" = fetched
    # A host with no shell or Git on PATH must still fetch a local repository.
    export XDG_CACHE_HOME="$tmp/cache-bare-$mode"
    test "$(PATH=$tmp/empty PNIX_HOME="$tmp/store-bare-$mode" fetch "file://$tmp/www/bare.git")" = fetched
    # A user's own Git must keep its own helper directory.
    test "$("$bin" eval --impure --raw --expr 'builtins.getEnv "GIT_EXEC_PATH"')" = ''
    echo "PASS $mode: bundled Git rejects untrusted TLS and fetches over HTTPS, HTTP and file"
done
