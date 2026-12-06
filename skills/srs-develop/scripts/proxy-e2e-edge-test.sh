#!/bin/bash
# E2E test for the edge mode of the proxy: starts one SRS origin, which registers by
# heartbeat, and publishes one RTMP stream to it. Then, for each upstream protocol
# (PROXY_EDGE_PROTOCOL rtmp, flv and flvs), starts the proxy with PROXY_EDGE=on and
# plays the stream through it with two RTMP and two HTTP-FLV viewers, one of each
# late. The origin must see one play of that protocol for all four viewers, each late
# viewer must start at a keyframe, and the play must end after the last viewer leaves.
# Last, with PROXY_EDGE_FOLLOW_CLIENT=on, the viewer that starts the pull picks its
# protocol: an HTTP-FLV viewer pulls HTTP-FLV though rtmp is configured, an RTMP viewer
# pulls RTMP though flvs is configured, and a viewer of the other protocol joins it.
# These two rounds also set PROXY_EDGE_VHOST, so the origin must see the pull, over
# RTMP and HTTP-FLV, on that vhost instead of the viewers'. On the second of them, a
# stream is published through the edge: the origin must see the publish on that vhost,
# and an RTMP and an HTTP-FLV viewer must play it through one pull.
# Last, a second origin registers with the same stream, an RTMP and an HTTP-FLV viewer
# play through the edge, and the origin serving the pull is killed: the other origin
# must take the pull while both viewers keep playing.
# Last, a second proxy edge pulls from the first as its default backend, and an RTMP
# and an HTTP-FLV viewer play through both edges: the origin must see one play.
set -e

SCRIPT_DIR="$(cd -P "$(dirname "$0")" && pwd)"
# Walk up from SCRIPT_DIR looking for go.mod. This avoids brittle "../../../.."
# counting when the skills directory is reached via a symlink (which changes
# the symbolic vs. physical depth).
WORKSPACE="$SCRIPT_DIR"
while [[ "$WORKSPACE" != "/" && ! -f "$WORKSPACE/go.mod" ]]; do
  WORKSPACE="$(dirname "$WORKSPACE")"
done

if [[ ! -f "$WORKSPACE/go.mod" ]]; then
  echo "Error: go.mod not found walking up from: $SCRIPT_DIR" >&2
  exit 1
fi

# Proxy ports — high range, avoids the SRS port range.
# SRS_TEST_PORT_BASE, by default this script's slot in the Port Plan, moves every port,
# so the scripts can run in parallel.
PORT_BASE=${SRS_TEST_PORT_BASE:-11200}
PROXY_RTMP_PORT=$((PORT_BASE + 0))
PROXY_HTTP_API_PORT=$((PORT_BASE + 1))
PROXY_HTTP_SERVER_PORT=$((PORT_BASE + 2))
PROXY_WEBRTC_PORT=$((PORT_BASE + 3))
PROXY_SRT_PORT=$((PORT_BASE + 4))
PROXY_SYSTEM_API_PORT=$((PORT_BASE + 5))

source "$SCRIPT_DIR/proxy-e2e-origin.sh"

# Origin ports from srs_proxy_origin 1 in proxy-e2e-origin.sh.
ORIGIN_RTMP_PORT=$((PORT_BASE + 20))
ORIGIN_HTTP_PORT=$((PORT_BASE + 21))
ORIGIN_API_PORT=$((PORT_BASE + 22))
ORIGIN_RTC_PORT=$((PORT_BASE + 23))
ORIGIN_SRT_PORT=$((PORT_BASE + 24))
ORIGIN_HTTPS_PORT=$((PORT_BASE + 25))
# Origin 2, from srs_proxy_origin 2, for the failover round.
ORIGIN2_RTMP_PORT=$((PORT_BASE + 30))
ORIGIN2_HTTP_PORT=$((PORT_BASE + 31))
ORIGIN2_API_PORT=$((PORT_BASE + 32))
ORIGIN2_RTC_PORT=$((PORT_BASE + 33))
ORIGIN2_SRT_PORT=$((PORT_BASE + 34))
# The second proxy edge, for the two-level round.
EDGE2_RTMP_PORT=$((PORT_BASE + 40))
EDGE2_HTTP_API_PORT=$((PORT_BASE + 41))
EDGE2_HTTP_SERVER_PORT=$((PORT_BASE + 42))
EDGE2_WEBRTC_PORT=$((PORT_BASE + 43))
EDGE2_SRT_PORT=$((PORT_BASE + 44))
EDGE2_SYSTEM_API_PORT=$((PORT_BASE + 45))

SOURCE_FLV="$WORKSPACE/trunk/doc/source.flv"
SRS_BINARY="$WORKSPACE/trunk/objs/srs"
# Randomize per run so each invocation starts from clean state and never
# shares state with sibling E2E tests publishing to live/livestream.
STREAM_NAME="edge$(date +%s)"
STREAM_PATH="live/$STREAM_NAME"
PLAYER_URL="rtmp://localhost:$PROXY_RTMP_PORT/$STREAM_PATH"
FLV_URL="http://localhost:$PROXY_HTTP_SERVER_PORT/$STREAM_PATH.flv"

# PIDs to clean up on exit.
PROXY_PID=""
EDGE2_PID=""
ORIGIN_PID=""
ORIGIN2_PID=""
PUBLISH_PID=""
PUBLISH2_PID=""
EDGE_PUBLISH_PID=""
PLAYER1_PID=""
PLAYER2_PID=""
PLAYER3_PID=""
PLAYER4_PID=""

cleanup() {
  echo ""
  echo "=== Cleaning up ==="
  for pid in $PUBLISH_PID $PUBLISH2_PID $EDGE_PUBLISH_PID $PLAYER1_PID $PLAYER2_PID $PLAYER3_PID $PLAYER4_PID $ORIGIN_PID $ORIGIN2_PID $PROXY_PID $EDGE2_PID; do
    if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
      kill "$pid" 2>/dev/null || true
    fi
  done
  sleep 1
  for pid in $PUBLISH_PID $PUBLISH2_PID $EDGE_PUBLISH_PID $PLAYER1_PID $PLAYER2_PID $PLAYER3_PID $PLAYER4_PID $ORIGIN_PID $ORIGIN2_PID $PROXY_PID $EDGE2_PID; do
    if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
      kill -9 "$pid" 2>/dev/null || true
    fi
  done
  echo "Cleanup done."
}
trap cleanup EXIT

wait_for_http() {
  local url=$1
  local name=$2
  local i

  for i in $(seq 1 30); do
    if curl -fsS --max-time 2 "$url" >/dev/null 2>&1; then
      echo "$name is ready."
      return 0
    fi
    sleep 1
  done

  echo "Error: $name is not ready after 30s: $url" >&2
  return 1
}

api_has_stream() {
  local api_port=$1
  local stream=$2

  curl -fsS --max-time 3 "http://127.0.0.1:$api_port/api/v1/streams/" 2>/dev/null | grep -q "$stream"
}

# Prints the number of players of the stream on the origin, or -1 if the API fails.
# The arguments are the origin's API port, origin 1's by default, and the stream,
# STREAM_NAME by default.
origin_plays() {
  local api_port=${1:-$ORIGIN_API_PORT}
  local stream=${2:-$STREAM_NAME}
  local body

  body=$(curl -fsS --max-time 3 "http://127.0.0.1:$api_port/api/v1/clients/?count=100" 2>/dev/null) || { echo -1; return; }
  echo "$body" | jq --arg s "$stream" '[.clients[] | select(.name == $s and .publish == false)] | length' 2>/dev/null || echo -1
}

# Prints the client types of the stream's players on the origin, such as rtmp-play.
origin_play_types() {
  curl -fsS --max-time 3 "http://127.0.0.1:$ORIGIN_API_PORT/api/v1/clients/?count=100" 2>/dev/null |
    jq -r --arg s "$STREAM_NAME" '[.clients[] | select(.name == $s and .publish == false) | .type] | unique | join(",")' 2>/dev/null || true
}

# Prints the tcUrls of the stream's players on the origin, or of its publisher when the
# second argument is true. The stream is STREAM_NAME by default.
origin_play_tcurls() {
  local stream=${1:-$STREAM_NAME}
  local publish=${2:-false}

  curl -fsS --max-time 3 "http://127.0.0.1:$ORIGIN_API_PORT/api/v1/clients/?count=100" 2>/dev/null |
    jq -r --arg s "$stream" --argjson p "$publish" '[.clients[] | select(.name == $s and .publish == $p) | .tcUrl] | unique | join(",")' 2>/dev/null || true
}

check_player() {
  local label=$1
  local rc=$2
  local log=$3

  if [[ $rc -ne 0 ]]; then
    echo "FAIL: $label exited with code $rc. Logs:" >&2
    cat "$log" >&2
    exit 1
  fi
  # ffmpeg prints frame= once it decodes; a player that returns 0 with no frames failed.
  if ! grep -qE 'frame= *[1-9]' "$log"; then
    echo "FAIL: $label produced no frames. Logs:" >&2
    cat "$log" >&2
    exit 1
  fi
  echo "PASS: $label played successfully."
}

echo "=== E2E Proxy Edge Test ==="
echo "Workspace: $WORKSPACE"
echo "Stream:    $STREAM_PATH"
echo ""

# --- Pre-checks ---
if [[ ! -f "$SOURCE_FLV" ]]; then
  echo "Error: test source not found: $SOURCE_FLV" >&2
  exit 1
fi
for tool in ffmpeg ffprobe curl jq; do
  if ! command -v "$tool" &>/dev/null; then
    echo "Error: $tool not found in PATH" >&2
    exit 1
  fi
done

# --- Step 0: Clean up stale state ---
ALL_PORTS="$PROXY_RTMP_PORT $PROXY_HTTP_API_PORT $PROXY_HTTP_SERVER_PORT $PROXY_WEBRTC_PORT $PROXY_SRT_PORT $PROXY_SYSTEM_API_PORT"
ALL_PORTS="$ALL_PORTS $ORIGIN_RTMP_PORT $ORIGIN_HTTP_PORT $ORIGIN_API_PORT $ORIGIN_RTC_PORT $ORIGIN_SRT_PORT $ORIGIN_HTTPS_PORT"
ALL_PORTS="$ALL_PORTS $ORIGIN2_RTMP_PORT $ORIGIN2_HTTP_PORT $ORIGIN2_API_PORT $ORIGIN2_RTC_PORT $ORIGIN2_SRT_PORT"
for port in $ALL_PORTS; do
  # Kill only listeners: a client of the port, such as another test's player, is not ours.
  lsof -ti TCP:"$port" -sTCP:LISTEN 2>/dev/null | xargs kill 2>/dev/null || true
  lsof -nP -iUDP:"$port" 2>/dev/null | awk -v p=":$port" 'NR > 1 && $9 !~ /->/ && $9 ~ p "$" {print $2}' | xargs kill 2>/dev/null || true
done
sleep 1

# --- Step 1: Build proxy ---
echo "=== Step 1: Building proxy ==="
cd "$WORKSPACE"
make -s 2>&1
echo "Proxy built: $WORKSPACE/bin/srs-proxy"

# --- Step 2: Build SRS (if not already built) ---
if [[ ! -f "$SRS_BINARY" ]]; then
  echo "=== Step 2: Building SRS ==="
  cd "$WORKSPACE/trunk"
  ./configure --simulator=on && make 2>&1 | tail -3
  echo "SRS built: $SRS_BINARY"
else
  echo "=== Step 2: SRS already built ==="
fi

# --- Step 3: Start one origin, with HTTPS-FLV, publish to it ---
# The origin starts first and stays up, while a proxy starts for each upstream
# protocol and the origin registers with it again, every second.
echo "=== Step 3: Starting SRS origin (RTMP :$ORIGIN_RTMP_PORT, HTTPS :$ORIGIN_HTTPS_PORT, API :$ORIGIN_API_PORT) ==="
ulimit -n 10000 2>/dev/null || true
cd "$WORKSPACE/trunk"
srs_proxy_origin 1 SRS_HEARTBEAT_INTERVAL=1 \
  SRS_HTTP_SERVER_HTTPS_ENABLED=on SRS_HTTP_SERVER_HTTPS_LISTEN=$ORIGIN_HTTPS_PORT \
  >/tmp/srs-origin-edge-e2e.log 2>&1 &
ORIGIN_PID=$!
echo "Origin PID: $ORIGIN_PID"

wait_for_http "http://127.0.0.1:$ORIGIN_API_PORT/api/v1/versions" "Origin HTTP API"

if ! kill -0 "$ORIGIN_PID" 2>/dev/null; then
  echo "Error: origin failed to start. Logs:" >&2
  cat /tmp/srs-origin-edge-e2e.log >&2
  exit 1
fi
echo "Origin started."

echo "=== Publishing $STREAM_PATH to the origin ==="
ffmpeg -stream_loop -1 -re -i "$SOURCE_FLV" -c copy -f flv \
  "rtmp://localhost:$ORIGIN_RTMP_PORT/$STREAM_PATH" >/tmp/srs-ffmpeg-edge-e2e.log 2>&1 &
PUBLISH_PID=$!
echo "Publisher PID: $PUBLISH_PID"

reached_origin=0
for i in $(seq 1 15); do
  if api_has_stream "$ORIGIN_API_PORT" "$STREAM_NAME"; then
    reached_origin=1
    echo "Stream visible on origin after ${i}s."
    break
  fi
  sleep 1
done

if [[ $reached_origin -ne 1 ]]; then
  echo "FAIL: stream did not reach the origin. Publisher logs:" >&2
  cat /tmp/srs-ffmpeg-edge-e2e.log >&2
  exit 1
fi
# Let the origin's GOP cache fill, so a viewer gets a keyframe at once.
sleep 2

# --- Step 4: Start the proxy in edge mode, pulling over one protocol ---
start_proxy() {
  local protocol=$1
  local follow_client=${2:-off}
  local vhost=${3:-}

  echo "=== Step 4: Starting proxy with PROXY_EDGE=on, PROXY_EDGE_PROTOCOL=$protocol, PROXY_EDGE_FOLLOW_CLIENT=$follow_client, PROXY_EDGE_VHOST=$vhost ==="
  cd "$WORKSPACE"
  env PROXY_RTMP_SERVER=$PROXY_RTMP_PORT \
      PROXY_HTTP_API=$PROXY_HTTP_API_PORT \
      PROXY_HTTP_SERVER=$PROXY_HTTP_SERVER_PORT \
      PROXY_WEBRTC_SERVER=$PROXY_WEBRTC_PORT \
      PROXY_SRT_SERVER=$PROXY_SRT_PORT \
      PROXY_SYSTEM_API=$PROXY_SYSTEM_API_PORT \
      PROXY_LOAD_BALANCER_TYPE=memory \
      PROXY_EDGE=on PROXY_EDGE_PROTOCOL=$protocol PROXY_EDGE_FOLLOW_CLIENT=$follow_client \
      PROXY_EDGE_VHOST=$vhost PROXY_EDGE_LINGER=3s \
      ./bin/srs-proxy >/tmp/srs-proxy-edge-e2e.log 2>&1 &
  PROXY_PID=$!
  echo "Proxy PID: $PROXY_PID"

  wait_for_http "http://127.0.0.1:$PROXY_SYSTEM_API_PORT/api/v1/versions" "Proxy System API"

  if ! kill -0 "$PROXY_PID" 2>/dev/null; then
    echo "Error: proxy failed to start. Logs:" >&2
    cat /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi

  echo "Waiting for the origin to register with the proxy (up to 20s)..."
  for i in $(seq 1 20); do
    if grep -q "Register SRS media server" /tmp/srs-proxy-edge-e2e.log 2>/dev/null; then
      break
    fi
    sleep 1
  done

  if ! grep -q "Register SRS media server" /tmp/srs-proxy-edge-e2e.log 2>/dev/null; then
    echo "Error: origin did not register with the proxy after 20s. Proxy logs:" >&2
    cat /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "Proxy started and the origin registered."
}

stop_proxy() {
  kill "$PROXY_PID" 2>/dev/null || true
  wait "$PROXY_PID" 2>/dev/null || true
  PROXY_PID=""
}

check_late_viewer() {
  local label=$1
  local rc=$2
  local log=$3
  local npackets first_flags

  if [[ $rc -ne 0 ]]; then
    echo "FAIL: $label (ffprobe) exited with code $rc. Output:" >&2
    cat "$log" >&2
    exit 1
  fi
  npackets=$(grep -c . "$log" || true)
  first_flags=$(head -1 "$log")
  if [[ $npackets -lt 10 || $first_flags != K* ]]; then
    echo "FAIL: $label got $npackets video packets, first flags '$first_flags', want 10 or more starting with K. Output:" >&2
    head -20 "$log" >&2
    exit 1
  fi
  echo "PASS: $label (late joiner) got $npackets video packets, the first a keyframe."
}

# --- Steps 5 to 7: Four viewers through the proxy, one play on the origin ---
# Viewer 1 (RTMP) and viewer 2 (HTTP-FLV) start together; viewers 3 (RTMP) and 4
# (HTTP-FLV) join late, on the running hub, and are ffprobes that print the flags
# of their first video packets.
play_through_edge() {
  local protocol=$1
  local play_type=$2
  local max_plays=0 types="" plays sample_types i
  local player1_rc=0 player2_rc=0 player3_rc=0 player4_rc=0

  echo "=== Step 5: Two RTMP and two HTTP-FLV viewers via the proxy edge, upstream $protocol ==="
  ffmpeg -rw_timeout 5000000 -i "$PLAYER_URL" -t $PLAY_DURATION -c copy -f flv -y /dev/null \
    >/tmp/srs-player1-edge-e2e.log 2>&1 &
  PLAYER1_PID=$!
  ffmpeg -rw_timeout 5000000 -i "$FLV_URL" -t $PLAY_DURATION -c copy -f flv -y /dev/null \
    >/tmp/srs-player2-edge-e2e.log 2>&1 &
  PLAYER2_PID=$!

  sleep 4

  echo "Starting viewers 3 (RTMP) and 4 (HTTP-FLV), late joiners, +4s..."
  ffprobe -v error -rw_timeout 5000000 -select_streams v -show_entries packet=flags \
    -read_intervals "%+6" -of csv=p=0 "$PLAYER_URL" >/tmp/srs-player3-edge-e2e.log 2>&1 &
  PLAYER3_PID=$!
  ffprobe -v error -rw_timeout 5000000 -select_streams v -show_entries packet=flags \
    -read_intervals "%+6" -of csv=p=0 "$FLV_URL" >/tmp/srs-player4-edge-e2e.log 2>&1 &
  PLAYER4_PID=$!

  # Sample the origin while all four viewers play.
  for i in $(seq 1 5); do
    sleep 1
    plays=$(origin_plays)
    sample_types=$(origin_play_types)
    echo "Origin plays of $STREAM_NAME: $plays, types: $sample_types"
    if [[ $plays -lt 0 ]]; then
      echo "FAIL: origin clients API failed." >&2
      exit 1
    fi
    if [[ $plays -gt $max_plays ]]; then
      max_plays=$plays
    fi
    if [[ -n $sample_types ]]; then
      types=$sample_types
    fi
  done

  wait "$PLAYER1_PID" || player1_rc=$?
  wait "$PLAYER2_PID" || player2_rc=$?
  wait "$PLAYER3_PID" || player3_rc=$?
  wait "$PLAYER4_PID" || player4_rc=$?
  # Clear PIDs so cleanup() doesn't try to re-kill exited processes.
  PLAYER1_PID=""
  PLAYER2_PID=""
  PLAYER3_PID=""
  PLAYER4_PID=""

  check_player "$protocol: viewer 1 (RTMP)" "$player1_rc" /tmp/srs-player1-edge-e2e.log
  check_player "$protocol: viewer 2 (HTTP-FLV)" "$player2_rc" /tmp/srs-player2-edge-e2e.log

  if [[ $max_plays -ne 1 || $types != "$play_type" ]]; then
    echo "FAIL: origin saw at most $max_plays plays of type '$types' for four edge viewers, want 1 $play_type." >&2
    echo "Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "PASS: $protocol: origin saw one $play_type for four edge viewers, RTMP and HTTP-FLV."

  echo "=== Step 6: Late viewers start at a keyframe, upstream $protocol ==="
  check_late_viewer "$protocol: viewer 3 (RTMP)" "$player3_rc" /tmp/srs-player3-edge-e2e.log
  check_late_viewer "$protocol: viewer 4 (HTTP-FLV)" "$player4_rc" /tmp/srs-player4-edge-e2e.log

  echo "=== Step 7: Origin play ends after the last viewer leaves, upstream $protocol ==="
  wait_origin_play_ends "$protocol"
}

# The hub keeps the upstream for its PROXY_EDGE_LINGER, 3 s here, after the last
# viewer. The origin is the one of the API port, origin 1 by default.
wait_origin_play_ends() {
  local label=$1
  local api_port=${2:-}
  local plays=-1 i

  for i in $(seq 1 15); do
    plays=$(origin_plays "$api_port")
    if [[ $plays -eq 0 ]]; then
      break
    fi
    sleep 1
  done
  if [[ $plays -ne 0 ]]; then
    echo "FAIL: $label: origin still has $plays plays of $STREAM_NAME 15s after the viewers left." >&2
    exit 1
  fi
  echo "PASS: $label: origin play ended after the viewers left."
}

# --- Step 8: Follow client, the first viewer picks the upstream protocol ---
# The first viewer plays alone until the origin shows its pull, then a viewer of the
# other protocol joins; the origin must see one play, of the first viewer's protocol.
play_follow_client() {
  local protocol=$1
  local first=$2
  local play_type=$3
  local vhost=$4
  local label="follow client, $protocol configured, $first first"
  local first_url second_url second max_plays=0 types="" tcurls="" plays sample_types i
  local player1_rc=0 player2_rc=0

  case $first in
    rtmp) first_url=$PLAYER_URL second_url=$FLV_URL second=HTTP-FLV ;;
    *) first_url=$FLV_URL second_url=$PLAYER_URL second=RTMP ;;
  esac

  echo "=== Step 8: $label ==="
  ffmpeg -rw_timeout 5000000 -i "$first_url" -t 10 -c copy -f flv -y /dev/null \
    >/tmp/srs-player1-edge-e2e.log 2>&1 &
  PLAYER1_PID=$!

  for i in $(seq 1 10); do
    sleep 1
    if [[ $(origin_plays) -gt 0 ]]; then
      break
    fi
  done

  ffmpeg -rw_timeout 5000000 -i "$second_url" -t 5 -c copy -f flv -y /dev/null \
    >/tmp/srs-player2-edge-e2e.log 2>&1 &
  PLAYER2_PID=$!

  for i in $(seq 1 4); do
    sleep 1
    plays=$(origin_plays)
    sample_types=$(origin_play_types)
    echo "Origin plays of $STREAM_NAME: $plays, types: $sample_types"
    if [[ $plays -lt 0 ]]; then
      echo "FAIL: origin clients API failed." >&2
      exit 1
    fi
    if [[ $plays -gt $max_plays ]]; then
      max_plays=$plays
    fi
    if [[ -n $sample_types ]]; then
      types=$sample_types
      tcurls=$(origin_play_tcurls)
    fi
  done

  wait "$PLAYER1_PID" || player1_rc=$?
  wait "$PLAYER2_PID" || player2_rc=$?
  PLAYER1_PID=""
  PLAYER2_PID=""

  check_player "$label: first viewer ($first)" "$player1_rc" /tmp/srs-player1-edge-e2e.log
  check_player "$label: second viewer ($second)" "$player2_rc" /tmp/srs-player2-edge-e2e.log

  if [[ $max_plays -ne 1 || $types != "$play_type" ]]; then
    echo "FAIL: $label: origin saw at most $max_plays plays of type '$types' for two edge viewers, want 1 $play_type." >&2
    echo "Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "PASS: $label: origin saw one $play_type for both viewers."

  # The viewers play localhost, the default vhost.
  if [[ $tcurls != *"://$vhost:"* && $tcurls != *"://$vhost/"* ]]; then
    echo "FAIL: $label: origin saw the pull on tcUrl '$tcurls', want the vhost $vhost." >&2
    exit 1
  fi
  echo "PASS: $label: origin saw the pull on vhost $vhost, tcUrl $tcurls."

  wait_origin_play_ends "$label"
}

# --- Step 9: Publish through the edge, its viewers play it through one pull ---
play_published_through_edge() {
  local vhost=$1
  local stream="${STREAM_NAME}pub"
  local label="publish through the edge"
  local publish_tcurls tcurls="" plays max_plays=0 i
  local player1_rc=0 player2_rc=0

  echo "=== Step 9: $label, live/$stream, PROXY_EDGE_VHOST=$vhost ==="
  ffmpeg -stream_loop -1 -re -i "$SOURCE_FLV" -c copy -f flv \
    "rtmp://localhost:$PROXY_RTMP_PORT/live/$stream" >/tmp/srs-ffmpeg3-edge-e2e.log 2>&1 &
  EDGE_PUBLISH_PID=$!
  for i in $(seq 1 15); do
    if api_has_stream "$ORIGIN_API_PORT" "$stream"; then
      break
    fi
    sleep 1
  done
  if ! api_has_stream "$ORIGIN_API_PORT" "$stream"; then
    echo "FAIL: $label: stream did not reach the origin. Publisher and proxy logs:" >&2
    tail -20 /tmp/srs-ffmpeg3-edge-e2e.log >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  publish_tcurls=$(origin_play_tcurls "$stream" true)
  if [[ $publish_tcurls != *"://$vhost:"* && $publish_tcurls != *"://$vhost/"* ]]; then
    echo "FAIL: $label: origin saw the publish on tcUrl '$publish_tcurls', want the vhost $vhost." >&2
    exit 1
  fi
  echo "PASS: $label: origin saw the publish on vhost $vhost, tcUrl $publish_tcurls."
  # Let the origin's GOP cache fill, so a viewer gets a keyframe at once.
  sleep 2

  ffmpeg -rw_timeout 5000000 -i "rtmp://localhost:$PROXY_RTMP_PORT/live/$stream" -t 5 -c copy -f flv -y /dev/null \
    >/tmp/srs-player1-edge-e2e.log 2>&1 &
  PLAYER1_PID=$!
  ffmpeg -rw_timeout 5000000 -i "http://localhost:$PROXY_HTTP_SERVER_PORT/live/$stream.flv" -t 5 -c copy -f flv -y /dev/null \
    >/tmp/srs-player2-edge-e2e.log 2>&1 &
  PLAYER2_PID=$!

  for i in $(seq 1 4); do
    sleep 1
    plays=$(origin_plays "$ORIGIN_API_PORT" "$stream")
    echo "Origin plays of $stream: $plays"
    if [[ $plays -lt 0 ]]; then
      echo "FAIL: origin clients API failed." >&2
      exit 1
    fi
    if [[ $plays -gt $max_plays ]]; then
      max_plays=$plays
      tcurls=$(origin_play_tcurls "$stream")
    fi
  done

  wait "$PLAYER1_PID" || player1_rc=$?
  wait "$PLAYER2_PID" || player2_rc=$?
  PLAYER1_PID=""
  PLAYER2_PID=""

  check_player "$label: RTMP viewer" "$player1_rc" /tmp/srs-player1-edge-e2e.log
  check_player "$label: HTTP-FLV viewer" "$player2_rc" /tmp/srs-player2-edge-e2e.log

  if [[ $max_plays -ne 1 || ( $tcurls != *"://$vhost:"* && $tcurls != *"://$vhost/"* ) ]]; then
    echo "FAIL: $label: origin saw at most $max_plays plays on tcUrl '$tcurls' for two edge viewers, want 1 on the vhost $vhost." >&2
    echo "Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "PASS: $label: origin saw one pull on vhost $vhost for both viewers, tcUrl $tcurls."

  kill "$EDGE_PUBLISH_PID" 2>/dev/null || true
  wait "$EDGE_PUBLISH_PID" 2>/dev/null || true
  EDGE_PUBLISH_PID=""
}

# The origin's client type of the hub's pull for each PROXY_EDGE_PROTOCOL: flvs
# pulls HTTPS-FLV, which the origin counts as an flv-play too.
PLAY_DURATION=12
for protocol in rtmp flv flvs; do
  case $protocol in
    rtmp) play_type=rtmp-play ;;
    *) play_type=flv-play ;;
  esac
  start_proxy "$protocol"
  play_through_edge "$protocol" "$play_type"
  stop_proxy
done

# Each configured protocol differs from the one the first viewer makes the hub pull.
EDGE_VHOST=origin.edge.test
start_proxy rtmp on $EDGE_VHOST
play_follow_client rtmp flv flv-play $EDGE_VHOST
stop_proxy
start_proxy flvs on $EDGE_VHOST
play_follow_client flvs rtmp rtmp-play $EDGE_VHOST
play_published_through_edge $EDGE_VHOST
stop_proxy

if ! kill -0 "$PUBLISH_PID" 2>/dev/null; then
  echo "FAIL: publisher exited unexpectedly. Logs:" >&2
  cat /tmp/srs-ffmpeg-edge-e2e.log >&2
  exit 1
fi

# Prints the last frame count of an ffmpeg viewer, 0 before its first.
viewer_frames() {
  local frames
  frames=$(tr '\r' '\n' <"$1" | grep -oE 'frame= *[0-9]+' | tail -1 | grep -oE '[0-9]+' || true)
  echo "${frames:-0}"
}

check_viewer_up() {
  local label=$1
  local pid=$2
  local log=$3
  local serving=$4

  if ! kill -0 "$pid" 2>/dev/null; then
    echo "FAIL: failover: $label exited after origin $serving died. Logs:" >&2
    tail -c 3000 "$log" >&2
    exit 1
  fi
}

# --- Step 10: Failover, the hub moves to the other origin and keeps its viewers ---
# The viewers' 5 s read timeout ends them if the edge leaves them without media
# for longer, so they must stay up and keep counting frames after the kill.
play_failover() {
  local serving="" serving_pid other_api i rtmp_before flv_before rtmp_after flv_after

  echo "=== Step 10: Starting SRS origin 2 (RTMP :$ORIGIN2_RTMP_PORT, API :$ORIGIN2_API_PORT) and publishing to it ==="
  cd "$WORKSPACE/trunk"
  srs_proxy_origin 2 SRS_HEARTBEAT_INTERVAL=1 >/tmp/srs-origin2-edge-e2e.log 2>&1 &
  ORIGIN2_PID=$!
  echo "Origin 2 PID: $ORIGIN2_PID"
  wait_for_http "http://127.0.0.1:$ORIGIN2_API_PORT/api/v1/versions" "Origin 2 HTTP API"

  ffmpeg -stream_loop -1 -re -i "$SOURCE_FLV" -c copy -f flv \
    "rtmp://localhost:$ORIGIN2_RTMP_PORT/$STREAM_PATH" >/tmp/srs-ffmpeg2-edge-e2e.log 2>&1 &
  PUBLISH2_PID=$!
  for i in $(seq 1 15); do
    if api_has_stream "$ORIGIN2_API_PORT" "$STREAM_NAME"; then
      break
    fi
    sleep 1
  done
  if ! api_has_stream "$ORIGIN2_API_PORT" "$STREAM_NAME"; then
    echo "FAIL: stream did not reach origin 2. Publisher logs:" >&2
    cat /tmp/srs-ffmpeg2-edge-e2e.log >&2
    exit 1
  fi
  sleep 2

  start_proxy rtmp
  for i in $(seq 1 10); do
    if grep -q "device=origin1" /tmp/srs-proxy-edge-e2e.log && grep -q "device=origin2" /tmp/srs-proxy-edge-e2e.log; then
      break
    fi
    sleep 1
  done
  if ! grep -q "device=origin2" /tmp/srs-proxy-edge-e2e.log || ! grep -q "device=origin1" /tmp/srs-proxy-edge-e2e.log; then
    echo "FAIL: both origins did not register with the proxy after 10s. Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "Both origins registered."

  echo "=== Step 10: An RTMP and an HTTP-FLV viewer via the proxy edge ==="
  ffmpeg -rw_timeout 5000000 -i "$PLAYER_URL" -t 60 -c copy -f flv -y /dev/null \
    >/tmp/srs-player1-edge-e2e.log 2>&1 &
  PLAYER1_PID=$!
  ffmpeg -rw_timeout 5000000 -i "$FLV_URL" -t 60 -c copy -f flv -y /dev/null \
    >/tmp/srs-player2-edge-e2e.log 2>&1 &
  PLAYER2_PID=$!

  for i in $(seq 1 10); do
    sleep 1
    if [[ $(origin_plays "$ORIGIN_API_PORT") -gt 0 ]]; then
      serving=1 serving_pid=$ORIGIN_PID other_api=$ORIGIN2_API_PORT
      break
    fi
    if [[ $(origin_plays "$ORIGIN2_API_PORT") -gt 0 ]]; then
      serving=2 serving_pid=$ORIGIN2_PID other_api=$ORIGIN_API_PORT
      break
    fi
  done
  if [[ -z $serving ]]; then
    echo "FAIL: failover: no origin saw the edge pull after 10s. Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "Origin $serving serves the pull."

  sleep 3
  rtmp_before=$(viewer_frames /tmp/srs-player1-edge-e2e.log)
  flv_before=$(viewer_frames /tmp/srs-player2-edge-e2e.log)
  echo "Killing origin $serving (PID $serving_pid), viewers at $rtmp_before (RTMP) and $flv_before (HTTP-FLV) frames."
  kill -9 "$serving_pid"
  wait "$serving_pid" 2>/dev/null || true
  if [[ $serving == 1 ]]; then ORIGIN_PID=""; else ORIGIN2_PID=""; fi

  for i in $(seq 1 10); do
    sleep 1
    if [[ $(origin_plays "$other_api") -eq 1 ]]; then
      break
    fi
  done
  if [[ $(origin_plays "$other_api") -ne 1 ]]; then
    echo "FAIL: failover: the other origin has $(origin_plays "$other_api") plays 10s after origin $serving died, want 1. Proxy logs:" >&2
    tail -50 /tmp/srs-proxy-edge-e2e.log >&2
    exit 1
  fi
  echo "PASS: failover: the other origin took the pull after origin $serving died, ${i}s."

  sleep 5
  check_viewer_up "viewer 1 (RTMP)" "$PLAYER1_PID" /tmp/srs-player1-edge-e2e.log "$serving"
  check_viewer_up "viewer 2 (HTTP-FLV)" "$PLAYER2_PID" /tmp/srs-player2-edge-e2e.log "$serving"
  rtmp_after=$(viewer_frames /tmp/srs-player1-edge-e2e.log)
  flv_after=$(viewer_frames /tmp/srs-player2-edge-e2e.log)
  if [[ $rtmp_after -lt $((rtmp_before + 50)) || $flv_after -lt $((flv_before + 50)) ]]; then
    echo "FAIL: failover: viewers at $rtmp_after (RTMP) and $flv_after (HTTP-FLV) frames 5s after the other origin took the pull, want 50 more than $rtmp_before and $flv_before." >&2
    exit 1
  fi
  echo "PASS: failover: both viewers kept playing, RTMP $rtmp_before to $rtmp_after frames, HTTP-FLV $flv_before to $flv_after."

  kill "$PLAYER1_PID" "$PLAYER2_PID" 2>/dev/null || true
  wait "$PLAYER1_PID" 2>/dev/null || true
  wait "$PLAYER2_PID" 2>/dev/null || true
  PLAYER1_PID=""
  PLAYER2_PID=""
  stop_proxy
}

play_failover

# --- Step 11: Two levels of edges, the second pulls from the first ---
# A proxy sends no heartbeat, so the second edge reaches the first as its default
# backend. The origin is the one that survived the failover.
play_two_level() {
  local api_port=$ORIGIN_API_PORT max_plays=0 plays i
  local player1_rc=0 player2_rc=0
  if [[ -z $ORIGIN_PID ]]; then
    api_port=$ORIGIN2_API_PORT
  fi

  start_proxy rtmp

  echo "=== Step 11: Starting a second proxy edge, its default backend the first ==="
  cd "$WORKSPACE"
  env PROXY_RTMP_SERVER=$EDGE2_RTMP_PORT \
      PROXY_HTTP_API=$EDGE2_HTTP_API_PORT \
      PROXY_HTTP_SERVER=$EDGE2_HTTP_SERVER_PORT \
      PROXY_WEBRTC_SERVER=$EDGE2_WEBRTC_PORT \
      PROXY_SRT_SERVER=$EDGE2_SRT_PORT \
      PROXY_SYSTEM_API=$EDGE2_SYSTEM_API_PORT \
      PROXY_LOAD_BALANCER_TYPE=memory PROXY_EDGE=on PROXY_EDGE_LINGER=3s \
      PROXY_DEFAULT_BACKEND_ENABLED=on PROXY_DEFAULT_BACKEND_IP=127.0.0.1 \
      PROXY_DEFAULT_BACKEND_RTMP=$PROXY_RTMP_PORT PROXY_DEFAULT_BACKEND_HTTP=$PROXY_HTTP_SERVER_PORT \
      ./bin/srs-proxy >/tmp/srs-proxy-edge2-e2e.log 2>&1 &
  EDGE2_PID=$!
  echo "Second edge PID: $EDGE2_PID"
  wait_for_http "http://127.0.0.1:$EDGE2_SYSTEM_API_PORT/api/v1/versions" "Second edge System API"

  echo "=== Step 11: An RTMP and an HTTP-FLV viewer via both edges ==="
  ffmpeg -rw_timeout 5000000 -i "rtmp://localhost:$EDGE2_RTMP_PORT/$STREAM_PATH" -t $PLAY_DURATION -c copy -f flv -y /dev/null \
    >/tmp/srs-player1-edge2-e2e.log 2>&1 &
  PLAYER1_PID=$!
  ffmpeg -rw_timeout 5000000 -i "http://localhost:$EDGE2_HTTP_SERVER_PORT/$STREAM_PATH.flv" -t $PLAY_DURATION -c copy -f flv -y /dev/null \
    >/tmp/srs-player2-edge2-e2e.log 2>&1 &
  PLAYER2_PID=$!

  for i in $(seq 1 8); do
    sleep 1
    plays=$(origin_plays "$api_port")
    echo "Origin plays of $STREAM_NAME: $plays"
    if [[ $plays -lt 0 ]]; then
      echo "FAIL: origin clients API failed." >&2
      exit 1
    fi
    if [[ $plays -gt $max_plays ]]; then
      max_plays=$plays
    fi
  done

  wait "$PLAYER1_PID" || player1_rc=$?
  wait "$PLAYER2_PID" || player2_rc=$?
  PLAYER1_PID=""
  PLAYER2_PID=""

  check_player "two levels: viewer 1 (RTMP)" "$player1_rc" /tmp/srs-player1-edge2-e2e.log
  check_player "two levels: viewer 2 (HTTP-FLV)" "$player2_rc" /tmp/srs-player2-edge2-e2e.log

  if [[ $max_plays -ne 1 ]]; then
    echo "FAIL: two levels: origin saw at most $max_plays plays for two viewers of the second edge, want 1." >&2
    echo "First edge logs:" >&2
    tail -30 /tmp/srs-proxy-edge-e2e.log >&2
    echo "Second edge logs:" >&2
    tail -30 /tmp/srs-proxy-edge2-e2e.log >&2
    exit 1
  fi
  echo "PASS: two levels: origin saw one play for two viewers of the second edge."

  wait_origin_play_ends "two levels" "$api_port"

  kill "$EDGE2_PID" 2>/dev/null || true
  wait "$EDGE2_PID" 2>/dev/null || true
  EDGE2_PID=""
  stop_proxy
}

play_two_level

echo ""
echo "=== E2E Proxy Edge Test PASSED ==="
