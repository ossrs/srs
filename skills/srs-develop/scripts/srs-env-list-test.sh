#!/bin/bash
# E2E test for the settings that take a list, set by an environment variable and
# by the config file. Each case starts its own SRS, and they run in parallel.
#
# Candidate cases: FFmpeg publishes over WHIP, and tries only the first candidate
# of the answer. 127.0.0.1 is first in every list and 10.255.255.1, which sorts before
# it, never answers, so the publish works only when SRS keeps the order. Each checks the candidates
# of the answer, and the stream's video frames in the HTTP API.
#   env-one       SRS_RTC_SERVER_CANDIDATE=$CANDIDATE, one address
#   env-list      SRS_RTC_SERVER_CANDIDATE="$CANDIDATE", two addresses
#   env-lines     the same, one address per line, as the output of a command has
#   env-wins      a list in the environment and another in the config file
#   conf-list     candidate 127.0.0.1 10.255.255.1;
#   conf-env      candidate $CANDIDATE; with two addresses in CANDIDATE
#
# Listen cases: two ports for RTMP, the HTTP API, the HTTP server and WebRTC.
# FFmpeg publishes RTMP to the second port, and the stream plays over RTMP and
# HTTP-FLV from both ports, with the HTTP API on both.
#   listen-env    SRS_RTMP_LISTEN="<port>  <port> " and the others alike
#   listen-conf   listen <port> <port>;
set -euo pipefail

SCRIPT_DIR="$(cd -P "$(dirname "$0")" && pwd)"
WORKSPACE="$SCRIPT_DIR"
while [[ "$WORKSPACE" != "/" && ! -f "$WORKSPACE/go.mod" ]]; do
  WORKSPACE="$(dirname "$WORKSPACE")"
done
if [[ ! -f "$WORKSPACE/go.mod" ]]; then
  echo "Error: go.mod not found walking up from: $SCRIPT_DIR" >&2
  exit 1
fi

# SRS_TEST_PORT_BASE, by default this script's slot in the Port Plan, moves every port,
# so the scripts can run in parallel. Each case takes 10 ports.
PORT_BASE=${SRS_TEST_PORT_BASE:-17100}
SRS_BINARY="${SRS_TEST_BINARY:-$WORKSPACE/trunk/objs/srs}"
SOURCE_FLV="$WORKSPACE/trunk/doc/source.flv"
TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/srs-env-list.XXXXXX")

REACHABLE=127.0.0.1
UNREACHABLE=10.255.255.1
LIST="$REACHABLE $UNREACHABLE"

for cmd in curl jq; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "Error: $cmd is required" >&2
    exit 1
  fi
done
if [[ ! -x "$SRS_BINARY" ]]; then
  echo "Error: $SRS_BINARY not found, build SRS first" >&2
  exit 1
fi

ffmpeg_has_whip() {
  [[ -x "$1" && -x "${1%ffmpeg}ffprobe" ]] && "$1" -hide_banner -muxers 2>/dev/null | grep -w whip >/dev/null
}
FFMPEG_BIN="$(command -v ffmpeg || true)"
if ! ffmpeg_has_whip "$FFMPEG_BIN"; then
  FFMPEG_BIN="$HOME/.local/bin/ffmpeg"
  if ! ffmpeg_has_whip "$FFMPEG_BIN"; then
    bash "$SCRIPT_DIR/setup-ffmpeg-with-whip.sh"
  fi
fi
FFPROBE_BIN="${FFMPEG_BIN%ffmpeg}ffprobe"

# The caller's SRS_* variables must not configure the servers.
for name in $(env | sed -n 's/^\(SRS_[A-Za-z0-9_]*\)=.*/\1/p') CANDIDATE; do
  unset "$name"
done

cleanup() {
  local code=$? pids pid
  pids=$(cat "$TEST_DIR"/*.job 2>/dev/null | sort -u || true)
  for pid in $pids; do
    kill "$pid" 2>/dev/null || true
  done

  # SRS shares its ports, so one that still exits would take the clients of the next run.
  for pid in $pids; do
    for _ in {1..50}; do
      kill -0 "$pid" 2>/dev/null || break
      sleep 0.1
    done
    kill -9 "$pid" 2>/dev/null || true
  done

  if [[ $code == 0 ]]; then
    rm -rf "$TEST_DIR"
  else
    echo "Logs kept in $TEST_DIR" >&2
  fi
}
trap cleanup EXIT

# start_srs <case> <api-port> <srs-args...>, with the environment of the caller.
start_srs() {
  local name=$1 api=$2
  shift 2
  (cd "$WORKSPACE/trunk" && exec "$SRS_BINARY" "$@") >"$TEST_DIR/$name.srs.log" 2>&1 &
  echo $! >"$TEST_DIR/$name.srs.job"

  local i
  for i in {1..50}; do
    curl -fs "http://127.0.0.1:$api/api/v1/versions" >/dev/null && return 0
    kill -0 $! 2>/dev/null || break
    sleep 0.1
  done
  echo "FAIL $name: SRS did not start: $(grep -a 'code=' "$TEST_DIR/$name.srs.log" | tail -1)"
  return 1
}

# The video frames SRS got for a stream, 0 when it is not published.
video_frames() {
  curl -fs "http://127.0.0.1:$1/api/v1/streams/" |
    jq -r --arg name "$2" '[.streams[]? | select(.name == $name and .publish.active) | .video_frames][0] // 0' || echo 0
}

wait_frames() {
  local i
  for i in {1..80}; do
    [[ "$(video_frames "$1" "$2")" -ge 10 ]] && return 0
    sleep 0.1
  done
  return 1
}

# check_candidates <case> <port-offset> <want> <srs-args...>
check_candidates() {
  local name=$1 api=$((PORT_BASE + $2 + 1)) want=$3
  shift 3
  start_srs "$name" "$api" "$@" || return 1

  "$FFMPEG_BIN" -hide_banner -re -stream_loop -1 -i "$SOURCE_FLV" -t 15 \
    -c:v libx264 -profile:v baseline -pix_fmt yuv420p -preset ultrafast -tune zerolatency -g 25 \
    -c:a libopus -ar 48000 -ac 2 \
    -f whip "http://127.0.0.1:$api/rtc/v1/whip/?app=live&stream=$name" >"$TEST_DIR/$name.ffmpeg.log" 2>&1 &
  echo $! >"$TEST_DIR/$name.ffmpeg.job"

  local published=yes
  wait_frames "$api" "$name" || published=no

  # SRS logs the answer in one line, with \r\n as text. Each media section has every candidate.
  local got
  got=$(grep -a -m1 "RTC local answer:" "$TEST_DIR/$name.srs.log" | awk '{ gsub(/\\r\\n/, "\n"); print }' |
    awk '/^a=candidate:/ && !seen[$5]++ { printf "%s%s", sep, $5; sep = " " }' || true)
  if [[ "$got" != "$want" ]]; then
    echo "FAIL $name: candidates '$got', want '$want'"
    return 1
  fi
  if [[ $published != yes ]]; then
    echo "FAIL $name: candidates '$got', but FFmpeg did not publish"
    return 1
  fi
  echo "PASS $name: candidates '$got', published by FFmpeg"
}

# candidate_conf <case> <port-offset> <candidate-directive>, prints the config file.
candidate_conf() {
  local base=$((PORT_BASE + $2)) conf="$TEST_DIR/$1.conf"
  cat >"$conf" <<CONF
listen $base;
pid $TEST_DIR/$1.srs.pid;
daemon off;
srs_log_tank console;
http_api { enabled on; listen $((base + 1)); }
rtc_server { enabled on; listen $((base + 2)); api_as_candidates off; $3 }
vhost __defaultVhost__ { rtc { enabled on; } }
CONF
  echo "$conf"
}

# candidate_env <case> <port-offset>, sets everything but the candidate.
candidate_env() {
  local base=$((PORT_BASE + $2))
  export SRS_PID="$TEST_DIR/$1.srs.pid" SRS_DAEMON=off SRS_SRS_LOG_TANK=console SRS_RTMP_LISTEN=$base \
    SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=$((base + 1)) \
    SRS_RTC_SERVER_ENABLED=on SRS_RTC_SERVER_LISTEN=$((base + 2)) SRS_RTC_SERVER_API_AS_CANDIDATES=off \
    SRS_VHOST_RTC_ENABLED=on
}

env_one() {
  candidate_env env-one 0
  export CANDIDATE="$REACHABLE"
  export SRS_RTC_SERVER_CANDIDATE=$CANDIDATE
  check_candidates env-one 0 "$REACHABLE" -e
}
env_list() {
  candidate_env env-list 10
  export CANDIDATE="$LIST"
  export SRS_RTC_SERVER_CANDIDATE="$CANDIDATE"
  check_candidates env-list 10 "$LIST" -e
}
env_lines() {
  candidate_env env-lines 20
  export SRS_RTC_SERVER_CANDIDATE="$REACHABLE"$'\n'"$UNREACHABLE"
  check_candidates env-lines 20 "$LIST" -e
}
env_wins() {
  local conf
  conf=$(candidate_conf env-wins 30 "candidate $UNREACHABLE 192.0.2.1;")
  export SRS_RTC_SERVER_CANDIDATE="$LIST"
  check_candidates env-wins 30 "$LIST" -c "$conf"
}
conf_list() {
  check_candidates conf-list 40 "$LIST" -c "$(candidate_conf conf-list 40 "candidate $LIST;")"
}
conf_env() {
  local conf
  conf=$(candidate_conf conf-env 50 'candidate $CANDIDATE;')
  export CANDIDATE="$LIST"
  check_candidates conf-env 50 "$LIST" -c "$conf"
}

# check_listens <case> <port-offset> <srs-args...>
check_listens() {
  local name=$1 base=$((PORT_BASE + $2)) port url
  shift 2
  start_srs "$name" $((base + 2)) "$@" || return 1

  "$FFMPEG_BIN" -hide_banner -re -stream_loop -1 -i "$SOURCE_FLV" -t 15 -c copy \
    -f flv "rtmp://127.0.0.1:$((base + 1))/live/$name" >"$TEST_DIR/$name.ffmpeg.log" 2>&1 &
  echo $! >"$TEST_DIR/$name.ffmpeg.job"

  for port in $((base + 2)) $((base + 3)); do
    if ! wait_frames "$port" "$name"; then
      echo "FAIL $name: no stream in the HTTP API at port $port, published to RTMP port $((base + 1))"
      return 1
    fi
  done

  for url in "rtmp://127.0.0.1:$base/live/$name" "rtmp://127.0.0.1:$((base + 1))/live/$name" \
    "http://127.0.0.1:$((base + 4))/live/$name.flv" "http://127.0.0.1:$((base + 5))/live/$name.flv"; do
    if ! "$FFPROBE_BIN" -v error -rw_timeout 5000000 -show_streams "$url" 2>&1 | grep "codec_type=video" >/dev/null; then
      echo "FAIL $name: no video from $url"
      return 1
    fi
  done

  # An unused WebRTC port is silent, so check the sockets.
  for port in $((base + 6)) $((base + 7)); do
    if ! lsof -nP -a -p "$(cat "$TEST_DIR/$name.srs.job")" -iUDP:"$port" >/dev/null 2>&1; then
      echo "FAIL $name: SRS does not listen on WebRTC UDP port $port"
      return 1
    fi
  done
  echo "PASS $name: RTMP, HTTP API, HTTP server and WebRTC on two ports each"
}

listen_env() {
  local base=$((PORT_BASE + 60))
  export SRS_PID="$TEST_DIR/listen-env.srs.pid" SRS_DAEMON=off SRS_SRS_LOG_TANK=console \
    SRS_HTTP_API_ENABLED=on SRS_HTTP_SERVER_ENABLED=on SRS_RTC_SERVER_ENABLED=on SRS_VHOST_HTTP_REMUX_ENABLED=on \
    SRS_RTMP_LISTEN="$base  $((base + 1)) " SRS_HTTP_API_LISTEN="$((base + 2))  $((base + 3)) " \
    SRS_HTTP_SERVER_LISTEN="$((base + 4))  $((base + 5)) " SRS_RTC_SERVER_LISTEN="$((base + 6))  $((base + 7)) "
  check_listens listen-env 60 -e
}
listen_conf() {
  local base=$((PORT_BASE + 70)) conf="$TEST_DIR/listen-conf.conf"
  cat >"$conf" <<CONF
listen $base $((base + 1));
pid $TEST_DIR/listen-conf.srs.pid;
daemon off;
srs_log_tank console;
http_api { enabled on; listen $((base + 2)) $((base + 3)); }
http_server { enabled on; listen $((base + 4)) $((base + 5)); }
rtc_server { enabled on; listen $((base + 6)) $((base + 7)); }
vhost __defaultVhost__ { http_remux { enabled on; mount [vhost]/[app]/[stream].flv; } }
CONF
  check_listens listen-conf 70 -c "$conf"
}

echo "=== E2E SRS Environment List Test ==="
echo "SRS:    $SRS_BINARY"
echo "ffmpeg: $FFMPEG_BIN"

JOBS=""
for name in env_one env_list env_lines env_wins conf_list conf_env listen_env listen_conf; do
  # A case has its own environment, and leaves its server and FFmpeg to the cleanup.
  ($name) &
  JOBS="$JOBS $!"
done
FAILED=0
for job in $JOBS; do
  wait "$job" || FAILED=$((FAILED + 1))
done

if [[ $FAILED != 0 ]]; then
  echo "=== E2E SRS Environment List Test FAILED: $FAILED cases ===" >&2
  exit 1
fi
echo "=== E2E SRS Environment List Test PASSED ==="
