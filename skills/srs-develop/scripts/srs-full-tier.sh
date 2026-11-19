#!/bin/bash
#
# Run the Full tier of references/integration-tests.md on this checkout: Step 1 builds, then lanes A-G and
# the Chrome lane I in parallel, then lane H and the SRT proxy lane J, each alone, under the SRS global lock. On native Windows, in Git Bash,
# it runs lane W instead: the Windows build, utest and integ, with the OBS and Chrome cases on that host. Every
# log is in /tmp/srs-full-tier; the summary is one row per layer, then the unverified OBS and Chrome checks.
#
# Usage:
#   bash skills/srs-develop/scripts/srs-full-tier.sh [--ssl-4]
#
#   --ssl-4   Build with the Full-tier flags plus --ssl-4=on, the bundled OpenSSL 4.1, and run every layer on it.
#             Step 1 configures objs again when it has other flags, so run srs-utest-run.sh --configure after it
#             to go back to the default build. The OBS and Chrome Linux builds in Docker stay on the default
#             build. Not on native Windows, whose build has no OpenSSL 4.1.
#
# Environment:
#   SRS_TEST_OBS               1 by default; 0 skips the OBS builds and lane G.
#   SRS_TEST_CHROME            1 by default; 0 skips the Chrome Linux build and lane I.
#   SRS_TEST_WINDOWS_HOST      the Windows test host; when set, lane G runs obs-windows-test.sh and lane I
#                              chrome-windows-test.sh, which build srs.exe there. Not read on native Windows.
#   SRS_FULL_TIER_LOGS         the log directory, /tmp/srs-full-tier by default; srs-full-tier-test.sh moves it.
#
# Exit code is 0 only if every layer passes.

FLAGS="--srt=on --gb28181=on --rtsp=on --utest=on --sanitizer=on --ffmpeg-opus=off --simulator=on"
LOGS=${SRS_FULL_TIER_LOGS:-/tmp/srs-full-tier}
OBS=${SRS_TEST_OBS:-1}
CHROME=${SRS_TEST_CHROME:-1}

usage() {
    echo "Usage: bash skills/srs-develop/scripts/srs-full-tier.sh [--ssl-4]"
    exit 2
}
SSL4=
for arg in "$@"; do
    case $arg in
        --ssl-4) SSL4=1; FLAGS="$FLAGS --ssl-4=on" ;;
        *) usage ;;
    esac
done

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
SCRIPTS="$ROOT/skills/srs-develop/scripts"
cd "$ROOT" || exit 1

# Native Windows runs lane W only, which needs fewer tools.
WINDOWS=
TOOLS="go ffmpeg ffprobe curl jq node"
case $(uname -s) in
    MINGW64*|MSYS*) WINDOWS=1; TOOLS="go ffmpeg curl" ;;
esac
if [[ -n $WINDOWS && -n $SSL4 ]]; then
    echo "--ssl-4: the native Windows build has no OpenSSL 4.1"
    usage
fi
for cmd in $TOOLS; do
    if ! command -v $cmd >/dev/null 2>&1; then
        echo "no $cmd in PATH"
        exit 1
    fi
done

mkdir -p $LOGS
rm -f $LOGS/*.log $LOGS/*.result

echo "lock: waiting, $(bash $SCRIPTS/full-tier-lock.sh status)"
LOCK_START=$(date +%s)
TOKEN=$(bash $SCRIPTS/full-tier-lock.sh acquire --wait 600 --pid $$)
if [[ -z "$TOKEN" ]]; then
    echo "lock: not acquired"
    exit 1
fi
echo "lock: acquired after $(( $(date +%s) - LOCK_START ))s"
trap 'bash $SCRIPTS/full-tier-lock.sh release "$TOKEN"' EXIT

# Run one layer: name, then the command. Writes <name>.log and <name>.result with the exit code and duration.
layer() {
    local name=$1; shift
    local start=$(date +%s)
    "$@" >$LOGS/$name.log 2>&1
    local code=$?
    echo "$code $(( $(date +%s) - start ))" >$LOGS/$name.result
    return $code
}

# Summary: exit code, pass and fail counts, duration. Go tests count --- PASS/FAIL, gtest counts [ OK ]/[ FAILED ],
# srs-integ the passed cases and known bugs of its own summary, since it runs without -v, and the OBS and Chrome
# layers their PASS and FAIL lines. Their SKIP or KNOWN lines are listed as unverified, never counted as passed. The Windows
# runner shows only summaries: its CHECK and START lines, and the gtest PASSED count.
integ_passes() {
    sed -nE 's/^srs-integ [a-z]+: [0-9]+ cases, ([0-9]+) passed, [0-9]+ failed, [0-9]+ skipped, ([0-9]+) known bugs$/\1 \2/p' |
        awk '{ s += $1 + $2 } END { print s + 0 }'
}
summary() {
    FAILED=0
    UNVERIFIED=
    printf '%-32s %5s %6s %6s %6s\n' layer exit pass fail secs
    for r in $LOGS/*.result; do
        name=$(basename $r .result)
        read code secs <$r
        clean=$(tr -d '\r' <$LOGS/$name.log | sed 's/\x1b\[[0-9;]*m//g')
        pass=$(echo "$clean" | grep -cE -e '--- PASS|^\[       OK \]')
        pass=$(( pass + $(echo "$clean" | integ_passes) ))
        fail=$(echo "$clean" | grep -cE -e '--- FAIL|^\[  FAILED  \] [A-Za-z]')
        if [[ $name == obs-* || $name == chrome-* || $name == forward-refused-test ]]; then
            pass=$(( pass + $(echo "$clean" | grep -c '^PASS ') ))
            fail=$(( fail + $(echo "$clean" | grep -c '^FAIL ') ))
            UNVERIFIED="$UNVERIFIED
$(echo "$clean" | sed -nE "s/^((SKIP|KNOWN) .*)/unverified $name: \1/p")"
        fi
        if [[ $name == windows-* ]]; then
            pass=$(( pass + $(echo "$clean" | grep -cE '^(CHECK|START) [a-z-]+ PASS') ))
            pass=$(( pass + $(echo "$clean" | sed -nE 's/^\[  PASSED  \] ([0-9]+) tests?\.$/\1/p' | awk '{ s += $1 } END { print s + 0 }') ))
            fail=$(( fail + $(echo "$clean" | grep -cE '^(CHECK|START) [a-z-]+ FAIL') ))
        fi
        printf '%-32s %5s %6s %6s %6s\n' $name $code $pass $fail $secs
        if [[ $code != 0 ]]; then FAILED=1; fi
    done
    echo "$UNVERIFIED" | sed '/^$/d'
    if [[ $OBS == 0 ]]; then
        echo "lane G: skipped (SRS_TEST_OBS=0)"
    fi
    if [[ $CHROME == 0 ]]; then
        echo "lane I: skipped (SRS_TEST_CHROME=0)"
    fi
    echo "lanes: $(( $(date +%s) - START ))s, logs in $LOGS"
    exit $FAILED
}

# Native Windows: lane W, srs-windows-runner.sh's build, then its utest beside the OBS cases on this host, then
# the Chrome cases there, then its integ alone, as lane H. The Chrome cases run alone: beside the utest and the
# OBS cases, the host was too loaded and both the OBS and the Chrome cases failed. The Unix build and lanes A-H
# need ./configure, so they do not run here.
if [[ -n $WINDOWS ]]; then
    echo "step 1: lane W build"
    if ! layer windows-build bash $SCRIPTS/srs-windows-runner.sh build; then
        echo "build failed, log $LOGS/windows-build.log"
        tail -n 30 $LOGS/windows-build.log
        exit 1
    fi
    START=$(date +%s)
    if [[ $OBS != 0 ]]; then
        echo "step 2: lane W utest, lane G"
        layer obs-windows bash $SCRIPTS/obs-windows-test.sh --host-cases & PG=$!
    else
        echo "step 2: lane W utest, lane G: skipped (SRS_TEST_OBS=0)"
    fi
    layer windows-utest bash $SCRIPTS/srs-windows-runner.sh --alone utest
    wait $PG
    if [[ $CHROME != 0 ]]; then
        echo "step 3: lane I"
        layer chrome-windows bash $SCRIPTS/chrome-windows-test.sh --host-cases
    else
        echo "step 3: lane I: skipped (SRS_TEST_CHROME=0)"
    fi
    echo "step 4: lane W integ"
    layer windows-integ bash $SCRIPTS/srs-windows-runner.sh --alone integ
    summary
fi

# Step 1: build. The OBS and Chrome Linux builds run beside the local one, since Docker copies only the tracked
# files.
build() {
    # The utest objects do not depend on the configure header, so remove them after a configure.
    if ! grep -q "\"$FLAGS\"" trunk/objs/srs_auto_headers.hpp 2>/dev/null || [[ trunk/configure -nt trunk/objs/Makefile || trunk/auto/module_files.sh -nt trunk/objs/Makefile ]]; then
        (cd trunk && ./configure $FLAGS && find objs -path '*/utest/*.o' -delete) || return 1
    fi
    (cd trunk && make -j10 server) || return 1
    make || return 1
    # The SRT cases' libsrt v1.5.7 client, built once and reused.
    bash $SCRIPTS/srt-libsrt-build.sh || return 1
    (cd trunk/3rdparty/srs-bench && make test) || return 1
}
obs_build() {
    layer obs-linux-build bash $SCRIPTS/obs-linux-test.sh --build
}
chrome_build() {
    layer chrome-linux-build bash $SCRIPTS/chrome-linux-test.sh --build
}
echo "flags: $FLAGS"
echo "step 1: build"
if [[ $OBS != 0 ]]; then
    obs_build & PO=$!
fi
if [[ $CHROME != 0 ]]; then
    chrome_build & PCB=$!
fi
layer build build
code=$?
wait $PO $PCB
if [[ $code != 0 ]]; then
    echo "build failed, log $LOGS/build.log"
    tail -n 30 $LOGS/build.log
    exit 1
fi

PROXY_E2E="proxy-e2e-test.sh proxy-e2e-cluster-test.sh proxy-e2e-edge-test.sh proxy-e2e-redis-test.sh
    proxy-e2e-transmux-test.sh proxy-e2e-srt-test.sh proxy-e2e-whip-test.sh proxy-e2e-bearer-auth-test.sh
    proxy-e2e-rtc-session-test.sh"
FEATURE_SH="gb28181-api-timeout-test.sh gb28181-tcp-disconnect-test.sh srs-reload-test.sh install-target-test.sh
    rtc-rtx-whip-publish-test.sh rtc-rtx-whep-play-test.sh rtc-plain-whep-play-test.sh rtc-plain-whip-publish-test.sh
    srs-env-list-test.sh"
if [[ -f $SCRIPTS/forward-status-test.sh ]]; then
    FEATURE_SH="$FEATURE_SH forward-status-test.sh"
fi
if [[ -f $SCRIPTS/forward-refused-test.sh ]]; then
    FEATURE_SH="$FEATURE_SH forward-refused-test.sh"
fi

BB="./objs/srs_blackbox_test -test.v -srs-ffmpeg $(command -v ffmpeg) -srs-ffprobe $(command -v ffprobe)"

lane_a() {
    layer proxy-utest bash $SCRIPTS/proxy-utest.sh --coverage
    for s in $PROXY_E2E; do layer ${s%.sh} bash $SCRIPTS/$s & done
    wait
}
lane_b() { (cd trunk/3rdparty/srs-bench && layer blackbox-fast $BB -test.run '^TestFast' -test.parallel 64); }
lane_c() { (cd trunk/3rdparty/srs-bench && layer blackbox-slow $BB -test.run '^TestSlow' -test.parallel 3); }
lane_d() {
    local base=${SRS_TEST_PORT_BASE:-13000}
    mkdir -p /tmp/srs-regression
    (cd trunk && env SRS_RTMP_LISTEN=$base SRS_HTTP_API_LISTEN=$((base + 1)) SRS_HTTP_SERVER_LISTEN=$((base + 2)) \
        SRS_RTC_SERVER_LISTEN=$((base + 3)) SRS_RTSP_SERVER_LISTEN=$((base + 4)) SRS_STREAM_CASTER_LISTEN=$((base + 5)) \
        SRS_STREAM_CASTER_OUTPUT="rtmp://127.0.0.1:$base/live/[stream]" \
        SRS_PID=/tmp/srs-regression/srs.pid SRS_SRS_LOG_FILE=/tmp/srs-regression/srs.log \
        ./objs/srs -c conf/regression-test.conf >$LOGS/regression-srs.log 2>&1 &)
    for i in 1 2 3 4 5 6 7 8 9 10; do
        curl -fs http://127.0.0.1:$((base + 1))/api/v1/versions >/dev/null && break
        sleep 1
    done
    local args="-test.v -srs-rtmp-port $base -srs-api-port $((base + 1)) -srs-rtsp-port $((base + 4)) -srs-http-server 127.0.0.1:$((base + 2))"
    (cd trunk/3rdparty/srs-bench && layer regression-dtls-passive ./objs/srs_test $args -test.run '^TestRtcDTLS_ClientPassive') &
    (cd trunk/3rdparty/srs-bench && layer regression-dtls-active ./objs/srs_test $args -test.run '^TestRtcDTLS_ClientActive') &
    (cd trunk/3rdparty/srs-bench && layer regression-rtx ./objs/srs_test $args -test.run '^TestRtx') &
    (cd trunk/3rdparty/srs-bench && layer regression-other ./objs/srs_test $args -test.skip '^(TestRtcDTLS_Client(Passive|Active)|TestRtx)') &
    wait
    kill $(cat /tmp/srs-regression/srs.pid) 2>/dev/null
}
lane_e() {
    layer srs-config-file bash $SCRIPTS/srs-config-file-test.sh &
    layer browser-page-url node $SCRIPTS/browser-page-url-test.js &
    for s in $FEATURE_SH; do SRS_GB_SKIP_BUILD=1 layer ${s%.sh} bash $SCRIPTS/$s & done
    wait
}
lane_f() { (cd trunk && layer utest-build make -j10 utest && layer utest ./objs/srs_utest); }
# The OBS cases, on their own port slots. The Linux cases start a second after the local ones, so no two fresh
# OBS instances reset their video at the same moment.
lane_g() {
    layer obs-lane bash $SCRIPTS/obs-lane-test.sh &
    sleep 1
    layer obs-linux bash $SCRIPTS/obs-linux-test.sh &
    if [[ -n ${SRS_TEST_WINDOWS_HOST:-} ]]; then
        layer obs-windows bash $SCRIPTS/obs-windows-test.sh &
    fi
    wait
}
# The Chrome unit tests and cases, then the same cases against SRS for Linux in Docker. One after the other: with
# both sets of browsers at once, the players froze at their start on the Mac. The Windows host's cases run beside
# them, with the browsers on that host.
lane_i() {
    if [[ -n ${SRS_TEST_WINDOWS_HOST:-} ]]; then
        layer chrome-windows bash $SCRIPTS/chrome-windows-test.sh &
    fi
    layer chrome-lane bash $SCRIPTS/chrome-lane-test.sh
    layer chrome-linux bash $SCRIPTS/chrome-linux-test.sh
    wait
}
# Alone: its cases have time limits, and its timer cases measure SRS timers, which the other lanes delay. Its unit
# tests run first, with -v so the summary counts them. Its main process still runs beside its timer process, so its
# limits get half again.
lane_h() {
    layer integ-unit make integ-unit INTEG_UNIT_ARGS=-v
    layer integ make integ INTEG_ARGS=-integ.limit-scale=1.5
}
# Alone after lane H, for the same reason: the SRT proxy cases are srs-integ timer cases through the proxy, and
# beside lane A one went over its limit.
lane_j() { layer proxy-e2e-srt-impair bash $SCRIPTS/proxy-e2e-srt-impair-test.sh; }

START=$(date +%s)
LANES="A-F" SKIPPED=
if [[ $OBS != 0 ]]; then
    LANES="A-G"
    lane_g & PG=$!
else
    SKIPPED="$SKIPPED, lane G: skipped (SRS_TEST_OBS=0)"
fi
if [[ $CHROME != 0 ]]; then
    LANES="$LANES, I"
    lane_i & PI=$!
else
    SKIPPED="$SKIPPED, lane I: skipped (SRS_TEST_CHROME=0)"
fi
echo "step 2: lanes $LANES$SKIPPED"
lane_a & PA=$!
lane_b & PB=$!
lane_c & PC=$!
lane_d & PD=$!
lane_e & PE=$!
lane_f & PF=$!
wait $PA $PB $PC $PD $PE $PF $PG $PI
echo "step 3: lane H"
lane_h
echo "step 4: lane J"
lane_j

summary
