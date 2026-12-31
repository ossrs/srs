#!/bin/bash
# E2E test for a forward whose destination refuses the publish, against a real nginx-rtmp in Docker, from
# tools/nginx-rtmp. SRS starts env-only, with forward.destination the nginx, and FFmpeg publishes doc/source.flv:
#   - live/<name>, a name another publisher of nginx uses: nginx refuses by NetStream.Publish.BadName and keeps the
#     connection open. The forward is retrying, and the log of SRS has PublishRefused with the code.
#   - The other publisher leaves: the forward is forwarding with the same id, and the stream plays from nginx.
#   - rec/<name>-rec, whose recording nginx can't write: it sends NetStream.Record.Failed and still serves the stream, so
#     the forward stays forwarding on one connection, and the stream plays from nginx.
#
# SRS_TEST_BINARY tests another SRS binary, by default trunk/objs/srs.
# Without a running Docker it prints SKIP nginx-rtmp: unverified: Docker not available, and exits 0.
set -e

SCRIPT_DIR="$(cd -P "$(dirname "$0")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/../../.." && pwd)"

PORT_BASE=${SRS_TEST_PORT_BASE:-17200}
SRS_RTMP=$((PORT_BASE + 0))
SRS_API=$((PORT_BASE + 1))
NGINX_RTMP=$((PORT_BASE + 2))

SOURCE_FLV="$WORKSPACE/trunk/doc/source.flv"
SRS_BINARY="${SRS_TEST_BINARY:-$WORKSPACE/trunk/objs/srs}"
IMAGE=srs-nginx-rtmp:test
CONTAINER=srs-forward-refused-nginx-$PORT_BASE
TEST_DIR=/tmp/srs-forward-refused-$PORT_BASE
API="http://127.0.0.1:$SRS_API"
NAME="refused$(date +%s)"
BUSY_URL="rtmp://127.0.0.1:$NGINX_RTMP/live/$NAME"
REC_URL="rtmp://127.0.0.1:$NGINX_RTMP/rec/$NAME-rec"

SRS_PID=""
OTHER_PID=""
LIVE_PID=""
REC_PID=""

cleanup() {
  for pid in $LIVE_PID $REC_PID $OTHER_PID $SRS_PID; do
    kill "$pid" 2>/dev/null || true
  done
  for pid in $LIVE_PID $REC_PID $OTHER_PID $SRS_PID; do
    wait "$pid" 2>/dev/null || true
  done
  docker rm -f $CONTAINER >/dev/null 2>&1 || true
  rm -rf "/tmp/srs-forward-refused-$PORT_BASE"
}

fail() {
  echo "FAIL: $1" >&2
  echo "Forwards: $(curl -fsS "$API/api/v1/forwards/" 2>/dev/null)" >&2
  echo "--- SRS log:" >&2
  grep -E "WARN|ERROR" "$TEST_DIR/srs.log" 2>/dev/null | tail -10 >&2 || true
  echo "--- nginx log:" >&2
  docker logs $CONTAINER 2>&1 | tail -10 >&2 || true
  exit 1
}

# Publish the source file until killed, and set PUBLISHER_PID: publish <url>.
publish() {
  ffmpeg -v error -stream_loop -1 -re -i "$SOURCE_FLV" -c copy -f flv "$1" </dev/null >>"$TEST_DIR/ffmpeg.log" 2>&1 &
  PUBLISHER_PID=$!
}

# A field of the forward to the url, or empty: forward_field <url> <field>.
forward_field() {
  curl -fsS "$API/api/v1/forwards/" 2>/dev/null |
    jq -r --arg url "$1" --arg field "$2" '.forwards[]? | select(.url | startswith($url)) | .[$field]' 2>/dev/null || true
}

# Wait until the forward to the url is in the state: wait_state <url> <state> <seconds>.
wait_state() {
  for ((i = 1; i <= $3 * 5; i++)); do
    if [[ "$(forward_field "$1" state)" == "$2" ]]; then
      echo "PASS: the forward to $1 is $2."
      return 0
    fi
    sleep 0.2
  done
  fail "the forward to $1 is not $2 in ${3}s."
}

# The number of publishes of a stream nginx got: nginx_publishes <name>.
nginx_publishes() {
  docker logs $CONTAINER 2>&1 | grep -c "publish: name='$1'" || true
}

# Check the stream plays from nginx, with both tracks: check_plays <url>.
check_plays() {
  local tracks
  tracks=$(ffprobe -v error -rw_timeout 8000000 -show_entries stream=codec_type -of csv=p=0 "$1" 2>>"$TEST_DIR/ffprobe.log" | sort | tr '\n' ' ')
  [[ "$tracks" == "audio video " ]] || fail "$1 plays the tracks '$tracks', want audio and video."
  echo "PASS: $1 plays audio and video."
}

for cmd in curl jq ffmpeg ffprobe lsof; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "Error: $cmd not found in PATH" >&2
    exit 1
  fi
done
if [[ ! -x "$SRS_BINARY" ]]; then
  echo "Error: no $SRS_BINARY, build it first." >&2
  exit 1
fi
if ! docker info >/dev/null 2>&1; then
  echo "SKIP nginx-rtmp: unverified: Docker not available"
  exit 0
fi

echo "=== Step 1: Starting nginx-rtmp and SRS ==="
trap cleanup EXIT
docker rm -f $CONTAINER >/dev/null 2>&1 || true
for port in $SRS_RTMP $SRS_API; do
  # Kill only listeners: a client of the port is not ours.
  lsof -ti TCP:"$port" -sTCP:LISTEN 2>/dev/null | xargs kill 2>/dev/null || true
done
rm -rf "/tmp/srs-forward-refused-$PORT_BASE"
mkdir -p "$TEST_DIR/objs/nginx/html"

docker build -q -t $IMAGE "$WORKSPACE/tools/nginx-rtmp" >/dev/null
docker run -d --name $CONTAINER -p "127.0.0.1:$NGINX_RTMP:1935" $IMAGE >/dev/null

(
  for var in $(env | sed -n 's/^\(SRS_[A-Za-z0-9_]*\)=.*/\1/p'); do
    unset "$var"
  done
  cd "$TEST_DIR"
  export SRS_RTMP_LISTEN=$SRS_RTMP SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=$SRS_API SRS_DAEMON=off \
    SRS_PID=$TEST_DIR/srs.pid SRS_SRS_LOG_TANK=file SRS_SRS_LOG_FILE=$TEST_DIR/srs.log \
    SRS_VHOST_FORWARD_ENABLED=on SRS_VHOST_FORWARD_DESTINATION=127.0.0.1:$NGINX_RTMP
  exec "$SRS_BINARY" -e >"$TEST_DIR/stdout.log" 2>&1
) &
SRS_PID=$!
for ((i = 1; i <= 50; i++)); do
  curl -fsS "$API/api/v1/versions" >/dev/null 2>&1 && break
  sleep 0.2
done
curl -fsS "$API/api/v1/versions" >/dev/null 2>&1 || fail "the HTTP API of SRS is not ready."
echo "PASS: SRS and nginx-rtmp are up."

echo "=== Step 2: The stream name is in use at nginx ==="
publish "$BUSY_URL"
OTHER_PID=$PUBLISHER_PID
for ((i = 1; i <= 50; i++)); do
  [[ "$(nginx_publishes "$NAME")" == 1 ]] && break
  sleep 0.2
done
[[ "$(nginx_publishes "$NAME")" == 1 ]] || fail "the other publisher does not publish to nginx."

publish "rtmp://127.0.0.1:$SRS_RTMP/live/$NAME"
LIVE_PID=$PUBLISHER_PID
publish "rtmp://127.0.0.1:$SRS_RTMP/rec/$NAME-rec"
REC_PID=$PUBLISHER_PID

wait_state "$BUSY_URL" retrying 10
ID=$(forward_field "$BUSY_URL" id)
if grep "Forwarder: Ignore error" "$TEST_DIR/srs.log" | grep "PublishRefused" | grep -q "NetStream.Publish.BadName"; then
  echo "PASS: the log of SRS has PublishRefused and NetStream.Publish.BadName."
else
  fail "the log of SRS does not have PublishRefused and NetStream.Publish.BadName."
fi

echo "=== Step 3: nginx can't write the recording, and serves the stream ==="
ffmpeg -v error -t 2 -re -i "$SOURCE_FLV" -c copy -f flv "rtmp://127.0.0.1:$NGINX_RTMP/rec/$NAME-probe" </dev/null >"$TEST_DIR/record.log" 2>&1 || true
grep -q "NetStream.Record.Failed" "$TEST_DIR/record.log" || fail "nginx does not send NetStream.Record.Failed."
echo "PASS: nginx sends NetStream.Record.Failed."
wait_state "$REC_URL" forwarding 5
STATE_AT=$(forward_field "$REC_URL" state_at)
check_plays "$REC_URL"

echo "=== Step 4: The other publisher leaves ==="
kill "$OTHER_PID"
wait "$OTHER_PID" 2>/dev/null || true
OTHER_PID=""
wait_state "$BUSY_URL" forwarding 10
[[ "$(forward_field "$BUSY_URL" id)" == "$ID" ]] || fail "the forward id changed from $ID to $(forward_field "$BUSY_URL" id)."
echo "PASS: the forward keeps its id $ID."
check_plays "$BUSY_URL"

[[ "$(nginx_publishes "$NAME-rec")" == 1 ]] || fail "nginx got $(nginx_publishes "$NAME-rec") publishes of the recorded stream, want 1."
[[ "$(forward_field "$REC_URL" state_at)" == "$STATE_AT" ]] || fail "the forward of the recorded stream did not stay forwarding."
echo "PASS: the forward of the recorded stream stays forwarding on one connection."

echo ""
echo "=== E2E SRS Forward Refused Test PASSED ==="
