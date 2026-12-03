#!/bin/sh
# Run h2spec (https://github.com/summerwind/h2spec) against a -tls
# server: the default suite, then --strict. Each binary gets a fresh
# throwaway certificate and an ephemeral port.
#
# usage: c/h2spec.sh TLS_BIN...
# H2SPEC names the h2spec binary (default: h2spec on PATH).
# H2SPEC_TIMEOUT is the per-case timeout in seconds (default 2).
set -eu

H2SPEC=${H2SPEC:-h2spec}
H2SPEC_TIMEOUT=${H2SPEC_TIMEOUT:-2}

if ! command -v "$H2SPEC" >/dev/null 2>&1; then
  echo "h2spec: $H2SPEC not found; install h2spec 2.6.0 or set H2SPEC" >&2
  exit 1
fi
if [ "$#" -eq 0 ]; then
  echo "usage: $0 TLS_BIN..." >&2
  exit 2
fi

dir=$(mktemp -d)
pid=
cleanup() {
  if [ -n "$pid" ]; then
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  fi
  rm -rf "$dir"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if ! openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 \
  -nodes -days 1 -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 \
  -keyout "$dir/server.key" -out "$dir/server.pem" >"$dir/openssl.out" 2>&1; then
  echo "h2spec: openssl failed to make a test certificate" >&2
  cat "$dir/openssl.out" >&2
  exit 1
fi

status=0
for bin in "$@"; do
  : >"$dir/srv.out"
  # MURO_* variables are test hooks; the server runs without them.
  env $(env | sed -n 's/^\(MURO_[A-Za-z0-9_]*\)=.*/-u \1/p') \
    "$bin" --bind 127.0.0.1 --port 0 --idle-ms 5000 \
    --tls-cert "$dir/server.pem" --tls-key "$dir/server.key" \
    >"$dir/srv.out" 2>"$dir/srv.err" &
  pid=$!
  port=
  i=0
  while [ "$i" -lt 100 ]; do
    port=$(sed -n 's/^listening .* \([0-9][0-9]*\)$/\1/p' "$dir/srv.out")
    [ -n "$port" ] && break
    if ! kill -0 "$pid" 2>/dev/null; then break; fi
    sleep 0.05
    i=$((i + 1))
  done
  if [ -z "$port" ]; then
    echo "h2spec: $bin did not print a listening port" >&2
    cat "$dir/srv.err" >&2
    exit 1
  fi
  for mode in "" "--strict"; do
    label="$bin${mode:+ $mode}"
    if "$H2SPEC" --tls --insecure $mode -h 127.0.0.1 -p "$port" \
         -o "$H2SPEC_TIMEOUT" >"$dir/out.txt" 2>&1 \
       && grep -q ' 0 failed$' "$dir/out.txt"; then
      echo "h2spec $label: $(grep ' tests, ' "$dir/out.txt" | tail -n 1)"
    else
      cat "$dir/out.txt"
      echo "h2spec $label: FAILED" >&2
      status=1
    fi
  done
  kill "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  pid=
done
exit "$status"
