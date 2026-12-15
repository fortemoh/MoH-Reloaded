#!/bin/bash
# Repeatable performance baseline: a timedemo of a fixed demo, in a 1280x720 window, vsync off, fps uncapped.
#   port/bench.sh run [flavor] [runs] [engine args...]
#                                        play the demo back as a timedemo <runs> times (default 3), print each result
#   port/bench.sh trace [flavor]         one timedemo under Metal System Trace: GPU busy time and utilization
#   port/bench.sh record [flavor]        re-record the demo (only if the reference demo must change; then re-baseline
#                                        every flavor and replace port/bench/bench_mohdm6.dm_8)
# Flavors: metal (the game) and gl (the GL1 reference, port/build.sh gl: the last commit that had GL1).
# The reference demo is port/bench/bench_mohdm6.dm_8 (dm/mohdm6, 120 s, spectator following 8 bots, 2398 timedemo
# frames). Update the digest and counts below when replacing it. A stale home copy fails the check.
# For old builds predating the work column only, BENCH_LEGACY_MS=1 requires a single ms column instead.
# Results: one line per run, "<frames> frames <seconds> seconds <fps> fps <min>/<avg>/<max>/<sdev> ms | work: <ms>/frame".
# The engine never runs a frame shorter than 1 ms (Com_Frame pads it), so fps saturates near 1000; "work" is the
# frame time without that padding (wall minus frame-limiter wait), the number to compare once frames are < 1 ms.
# Per-frame durations are written to home.noindex/main/bench/<flavor>-<n>.txt: integer ms, then the frame's work in us
# (wall minus frame-limiter wait, the same measure as "work"). Each run's line ends with the work's percentiles
# (p50/p95/p99/p99.9/max in us, nearest rank), and a last line gives them over all the runs of the call.
set -euo pipefail
source "$(dirname "$0")/env.sh"

MODE="${1:-run}"
FLAVOR="${2:-gl}"
RUNS="${3:-3}"
[ $# -ge 3 ] && shift 3 || shift $#
EXTRA=("$@")        # extra engine args for "run", e.g. +set r_primitives 2
DEMO="bench_mohdm6"
DEMO_SHA256=c62f7972735b60c15b32392168f41235849407b637c9ac6004d68a36312320a2
FRAMES=2398
LOGDIR="$OMM_BUILD/bench"
mkdir -p "$LOGDIR" "$OMM_HOME/main"

# Same video/sound settings for every run and every flavor. Sound stays initialised but muted
# (s_initsound 0 crashes on the first footstep upstream). r_primitives 2 (glDrawElements) is the user's setting and
# GL1's fastest path on macOS (the default 0 falls back to glArrayElement immediate mode: ~3x slower); the Metal
# renderer ignores it. Pass "+set r_primitives 0" as extra args to measure upstream's default. r_uselod 1 (the game's
# default is 0 since session 46): the models' LOD, as in every earlier number and in the references. r_fastentlight 0
# (the default before session 104; r_fastentlightChecked 1 keeps the fresh config's one-time switch to 1 away): the
# models' spherical lighting, as in every earlier number (1 costs ~3 us a frame more on this demo).
VIDEO=(+set r_mode -1 +set r_customwidth 1280 +set r_customheight 720 +set r_fullscreen 0
	+set r_swapInterval 0 +set com_maxfpsUnfocused 0 +set com_maxfpsMinimized 0
	+set s_volume 0 +set s_musicvolume 0 +set r_primitives 2 +set r_uselod 1
	+set r_fastentlight 0 +set r_fastentlightChecked 1)

# A watchdog so a hung run never blocks a session: kill the game after N seconds.
watchdog() { local secs="$1"; shift; perl -e 'alarm shift; exec @ARGV' "$secs" "$@"; }

# Fresh default config each time, so nothing from an earlier run leaks in.
reset_config() { rm -rf "$OMM_HOME/main/configs"; }

prepare_demo() {
	local ref="$OMM_PORT/bench/$DEMO.dm_8" copy="$OMM_HOME/main/demos/$DEMO.dm_8"
	if [ "$(shasum -a 256 "$ref" | cut -d' ' -f1)" != "$DEMO_SHA256" ]; then
		echo "bench.sh: wrong reference demo SHA-256: $ref" >&2
		return 1
	fi
	mkdir -p "$OMM_HOME/main/demos"
	[ -e "$copy" ] || cp "$ref" "$copy"
	if ! cmp -s "$ref" "$copy"; then
		echo "bench.sh: stale demo, move it aside before running: $copy" >&2
		return 1
	fi
}

# Both run and trace need a fresh, complete result. Require one fewer interval than frames.
validate_run() {
	local log="$1" intervals="$2" legacy="${BENCH_LEGACY_MS:-0}"
	local decimal='[0-9]+[.][0-9]+'
	local summary="^$FRAMES frames $decimal seconds $decimal fps $decimal/$decimal/$decimal/$decimal ms$"
	local timing="^work: $decimal ms/frame [(]wall $decimal, frame limiter wait $decimal[)]$"
	result=$(grep -E '^[0-9]+ frames ' "$log") || return 1
	[[ $result =~ $summary ]] || return 1
	work=$(sed -n 's/^timedemo work: /work: /p' "$log") || return 1
	if [ "$legacy" != 1 ] || [ -n "$work" ]; then
		[[ $work =~ $timing ]] || return 1
	fi
	awk -v n="$FRAMES" -v legacy="$legacy" '
		/^#/ { next }
		NF != (legacy ? 1 : 2) || $1 !~ /^[0-9]+$/ || (!legacy && $2 !~ /^[0-9]+$/) { bad = 1 }
		{ count++ }
		END { exit (bad || count != n - 1) }
	' "$intervals"
}

# p50/p95/p99/p99.9/max (nearest rank) of the per-frame work us, the second column of timedemo logs.
work_pct() {
	awk '!/^#/ { print $2 }' "$@" | sort -n | awk '
		{ v[NR] = $1 }
		END {
			if (NR == 0) exit
			n = split("50 95 99 99.9", p, " ")
			for (i = 1; i <= n; i++) { r = NR * p[i] / 100; k = int(r); if (k < r) k++; if (k < 1) k = 1; printf "%d/", v[k] }
			printf "%d us (%d frames)", v[NR], NR
		}'
}

case "$MODE" in
record)
	cp "$OMM_PORT/bench/record_mohdm6.cfg" "$OMM_HOME/main/"
	reset_config
	watchdog 300 "$OMM_PORT/run.sh" "$FLAVOR" "${VIDEO[@]}" +set com_maxfps 60 \
		+set g_gametype 1 +set sv_maxclients 16 +set sv_maxbots 8 +set sv_numbots 8 \
		+set fraglimit 0 +set timelimit 0 \
		+devmap dm/mohdm6 +exec record_mohdm6.cfg > "$LOGDIR/record.log" 2>&1
	ls -la "$OMM_HOME/main/demos/$DEMO.dm_8"
	shasum -a 256 "$OMM_HOME/main/demos/$DEMO.dm_8"
	;;
run)
	[[ "$RUNS" =~ ^[1-9][0-9]*$ ]] || { echo "bench.sh: expected a positive run count" >&2; exit 1; }
	prepare_demo
	FRAMELOGS=()
	failed=0
	for n in $(seq 1 "$RUNS"); do
		reset_config
		LOG="$LOGDIR/$FLAVOR-$n.log"
		FRAMELOG="$OMM_HOME/main/bench/$FLAVOR-$n.txt"
		rm -f "$FRAMELOG"
		status=0
		watchdog 300 "$OMM_PORT/run.sh" "$FLAVOR" "${VIDEO[@]}" +set com_maxfps 0 \
			+set cl_timedemoLog "bench/$FLAVOR-$n.txt" +set nextdemo quit \
			${EXTRA[@]+"${EXTRA[@]}"} +set timedemo 1 +demo "$DEMO" > "$LOG" 2>&1 || status=$?
		if [ "$status" -ne 0 ] || ! validate_run "$LOG" "$FRAMELOG"; then
			echo "$FLAVOR run $n: FAILED (exit $status, see $LOG and $FRAMELOG)"
			failed=1
			continue
		fi
		pct=""
		if [ "${BENCH_LEGACY_MS:-0}" != 1 ]; then
			pct="$(work_pct "$FRAMELOG")"
			FRAMELOGS+=("$FRAMELOG")
		fi
		echo "$FLAVOR run $n: $result${work:+ | $work}${pct:+ | p50/p95/p99/p99.9/max $pct}"
	done
	if [ "${#FRAMELOGS[@]}" -gt 1 ]; then
		echo "$FLAVOR ${#FRAMELOGS[@]} valid runs: p50/p95/p99/p99.9/max $(work_pct "${FRAMELOGS[@]}")"
	fi
	exit "$failed"
	;;
trace)
	# One timedemo under Instruments' Metal System Trace (all processes), then GPU busy time per game frame.
	# xctrace --launch is unreliable here (the game often stays suspended), so the trace records every process
	# while the game is started normally. The trace (~0.5 GB) is deleted unless KEEP_TRACE=1.
	prepare_demo
	FRAMELOG="$OMM_HOME/main/bench/$FLAVOR-trace.txt"
	rm -f "$FRAMELOG"
	reset_config
	TRACE="$LOGDIR/$FLAVOR.trace"
	rm -rf "$TRACE" "$LOGDIR/$FLAVOR-gpu.xml"
	xcrun xctrace record --template 'Metal System Trace' --output "$TRACE" --time-limit 30s --all-processes \
		> "$LOGDIR/$FLAVOR-xctrace.log" 2>&1 &
	XCTRACE_PID=$!
	sleep 4                       # let the recording start
	status=0
	watchdog 60 "$OMM_PORT/run.sh" "$FLAVOR" "${VIDEO[@]}" +set com_maxfps 0 +set nextdemo quit \
		+set cl_timedemoLog "bench/$FLAVOR-trace.txt" +set timedemo 1 +demo "$DEMO" > "$LOGDIR/$FLAVOR-trace.log" 2>&1 || status=$?
	wait "$XCTRACE_PID" || true   # xctrace exits non-zero when it reaches the time limit
	if [ "$status" -ne 0 ] || ! validate_run "$LOGDIR/$FLAVOR-trace.log" "$FRAMELOG"; then
		echo "$FLAVOR traced run: FAILED (exit $status, see $LOGDIR/$FLAVOR-trace.log)" >&2
		[ "${KEEP_TRACE:-0}" = 1 ] || rm -rf "$TRACE"
		exit 1
	fi
	echo "$FLAVOR traced run: $result"
	demo_secs="$(echo "$result" | cut -d' ' -f3)"
	xcrun xctrace export --input "$TRACE" \
		--xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-gpu-intervals"]' > "$LOGDIR/$FLAVOR-gpu.xml"
	omm_game "$FLAVOR" || true
	/usr/bin/python3 -I "$OMM_PORT/gpu_frame_times.py" "$LOGDIR/$FLAVOR-gpu.xml" "${OMM_EXE_NAME:-mohreloaded}" "$demo_secs" "$FRAMES"
	[ "${KEEP_TRACE:-0}" = 1 ] || rm -rf "$TRACE" "$LOGDIR/$FLAVOR-gpu.xml"
	;;
*)
	echo "usage: port/bench.sh record|run|trace [flavor] [runs]" >&2
	exit 1
	;;
esac
