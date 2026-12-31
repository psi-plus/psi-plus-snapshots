#!/bin/bash
# Run with absolute paths to CoreDNS and the integration client.
set -eu
dir=$(mktemp -d)
cp "$(dirname "$0")/Corefile" "$dir/"
cd "$dir"
trap 'rm -rf "$dir"' EXIT
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -sha256 \
    -subj /CN=resolver.test -addext subjectAltName=DNS:resolver.test \
    -keyout key.pem -out cert.pem
echo '192.0.2.1 one.test' > records
"$1" -conf Corefile >server.log 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" || true; cat server.log; rm -rf "$dir"' EXIT
# The plugin attaches to its parent server on the first regular DNS query.
for i in {1..30}; do
    kill -0 "$pid"
    if dig +short +tries=1 +time=1 @127.0.0.1 -p 15353 one.test. A | grep -qx '192\.0\.2\.1'; then
        break
    fi
    sleep 0.2
done
"$2"
