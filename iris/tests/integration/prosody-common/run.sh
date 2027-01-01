#!/usr/bin/env bash
# Run only disposable loopback Prosody fixtures against already built clients.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
mode=${1:?Expected stanza, omemo2, legacy or pqomemo}
bin=$(realpath "${2:?Expected built client executable}")
jingle_bin=${3:-}
if [[ -n "$jingle_bin" ]]; then
  jingle_bin=$(realpath "$jingle_bin")
fi
work=$(mktemp -d "${RUNNER_TEMP:-/tmp}/iris-prosody.XXXXXX")
server_pid=
cleanup() {
  local status=$?
  trap - EXIT
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  if [[ $status -ne 0 && -f "$work/prosody.log" ]]; then
    tail -n 500 "$work/prosody.log" >&2
  fi
  rm -rf -- "$work"
  exit "$status"
}
trap cleanup EXIT

export PROSODY_DATA_DIR="$work/data"
export PROSODY_PID_FILE="$work/prosody.pid"
mkdir -p "$PROSODY_DATA_DIR"
case "$mode" in
  stanza)
    export PROSODY_PLUGIN_PATH="$root/jinglepub-prosody"
    cfg="$root/jinglepub-prosody/prosody.cfg.lua"
    ;;
  omemo2|legacy|pqomemo)
    cfg="$root/omemo-prosody/prosody.cfg.lua"
    ;;
  *) echo "Unknown test mode: $mode" >&2; exit 2 ;;
esac
prosodyctl --config "$cfg" check config
if [[ "$mode" == stanza ]]; then
  prosodyctl --config "$cfg" register protocol01 localhost ci-pass-protocol01
  prosodyctl --config "$cfg" register protocol02 localhost ci-pass-protocol02
  prosodyctl --config "$cfg" register protocol03 localhost ci-pass-protocol03
  if [[ -n "$jingle_bin" ]]; then
    prosodyctl --config "$cfg" register user01 localhost ci-pass-01
    prosodyctl --config "$cfg" register user02 localhost ci-pass-02
  fi
else
  prosodyctl --config "$cfg" register alice localhost ci-alice
  prosodyctl --config "$cfg" register bob localhost ci-bob
fi
prosody -F --config "$cfg" >"$work/prosody.log" 2>&1 &
server_pid=$!
ready=false
for i in $(seq 1 100); do
  if ! kill -0 "$server_pid" 2>/dev/null; then
    break
  fi
  if (echo > /dev/tcp/127.0.0.1/5222) 2>/dev/null; then
    ready=true
    break
  fi
  sleep 0.1
done
[[ "$ready" == true ]]

if [[ "$mode" == stanza ]]; then
  timeout 180s "$bin" protocol01@localhost/alice ci-pass-protocol01 protocol02@localhost/bob ci-pass-protocol02 protocol03@localhost/sm ci-pass-protocol03 2>&1 | tee "$work/stanza.log"
  grep -F 'LIVE_PROTOCOL_RESULT=success' "$work/stanza.log"
  if [[ -n "$jingle_bin" ]]; then
    timeout 60s "$jingle_bin" user01@localhost ci-pass-01 2>&1 | tee "$work/jinglepub-clean.log"
    grep -F 'LIVE_JINGLEPUB_RESULT=success' "$work/jinglepub-clean.log"
    timeout 60s "$jingle_bin" user02@localhost ci-pass-02 race 2>&1 | tee "$work/jinglepub-race.log"
    grep -F 'LIVE_JINGLEPUB_RESULT=success' "$work/jinglepub-race.log"
  fi
else
  timeout 180s "$bin" "$mode" 2>&1 | tee "$work/omemo.log"
  grep -F "LIVE_OMEMO_RESULT=success $mode" "$work/omemo.log"
fi
