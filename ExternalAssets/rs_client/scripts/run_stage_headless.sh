#!/usr/bin/env bash
# run_stage_headless.sh — drive a RealisticSensors stage test, or any verify script, from WSL end-to-end.
#
# Usage:  BOOT_MAP=<map> RS_STAGES_DIR=<stages dir> ./run_stage_headless.sh <stage> [--mode reattach]
#         BOOT_MAP=<map> ./run_stage_headless.sh --verify <path/to/verify_script.py> [<log name>] [args...]
#
# The caller names what is stage-specific (testbed plan 2.2a: the stages left RS for the testbed, whose
# stages/scripts/run_stage.sh sets both for a stage):
#   BOOT_MAP       the map the engine boots (a long package name). REQUIRED: there is no default.
#   RS_STAGES_DIR  a stage run only: the folder holding <stage>/test.py. A --verify run needs no stage; the name
#                  after its script, when given, only names this run's log.
#   PYTHONPATH     appended after this checkout's rs_client, which stays FIRST (a stage's harness package, say).
#
# Sequence:
#   0. Resolve the engine (default: the one under UE_ROOT), print its Build.version, and REFUSE any
#      version other than 5.9 unless RS_UE_VERSION_OVERRIDE=<Major.Minor> names it, and any engine
#      whose BuildId differs from the project's and plugins' binaries (ue_engine_pin.sh).
#   1. REFUSE (exit 3) if another run of this script holds its lock (RS_RUN_LOCK, default
#      /tmp/rs_run_stage.lock), or if an editor — or, in packaged mode, the packaged image — is
#      already running: this runner never kills a process it did not launch. Then REFUSE (exit 2) if
#      anything holds the RPC port (it would answer this run's poll and its output would pass as this
#      run's). Just before the launch, record the port's listeners and the engine image's PIDs.
#   2. Launch UnrealEditor.exe in -game -RenderOffScreen on BOOT_MAP (a stage's own
#      self-contained umap carries its BP_SensorWorldSubsystem), told its API token (128 bits), in tcp mode
#      its bind, its port and its output root (the engine's Saved/) on the command line. Background; log to /tmp/,
#      mode 600 (it holds the token). A stage harness that re-opens its map for a fresh world needs the
#      boot map only to load the plugin.
#   3. Poll the RPC port (RS_RPC_PORT, default the project's HttpPort, else 8991; every RS_RPC_POLL_S, default
#      2 s) through the relay, or in tcp mode across the candidate Windows-host addresses, until UE responds, within a
#      wall-clock deadline (RS_RPC_WAIT_S, default 300), failing at once if the engine dies, and in tcp mode
#      within RS_RPC_UNREACHABLE_S (default 15) if the port LISTENS on Windows but WSL cannot reach
#      it. Then learn the engine's Windows PID from the port's listeners: the ONE listener that was
#      not there before the launch and runs the engine's image (_rs_learn_engine_pid), else none. In relay
#      mode a run that learns none is REFUSED (exit 1): what answers on Windows loopback is then not provably
#      this run's engine.
#   4. Run the stage's test.py ($RS_STAGES_DIR/<stage>/test.py) OR an arbitrary verify
#      script (--verify PATH), via WSL python.
#   5. Kill THIS run's engine only, never by image name: the WSL interop process the launch returned,
#      then its learned Windows PID (taskkill.exe /PID) if that still runs the image it was learned
#      with; then wait (RS_CLEANUP_WAIT_S, default 20; checking every RS_CLEANUP_POLL_S, default 0.5 s)
#      until it is gone.
#
# Exit codes: the test's own rc after a run; 1 the engine died or RPC did not come up; 2 usage or a
# refusal (engine pin, port taken, bad arguments); 3 refused, the test did not run (an infrastructure
# error): an editor or the packaged image is already running, or another run holds the lock.
#
# Extra engine arguments — UE_EXTRA_ARGS="<arg> <arg> ..." (whitespace-separated, each word one argument;
# e.g. UE_EXTRA_ARGS=-NoTextureStreaming): appended to the engine's command line on the editor launch and
# on a packaged launch alike, and echoed in the header (`args:`). A wrapper UE_EXE receives them with the
# rest. Startup console commands are UE_EXEC_CMDS (at the launch, below).
#
# PACKAGED mode — RS_PACKAGED_EXE=<packaged game exe, WSL path> (e.g. the thermal host
# project's tools/package/package.sh core build: .../Windows/<Project>Core.exe): launches that
# build instead of the editor — the map and the same runtime args, NO .uproject. The editor's
# Build.version/BuildId pin does not apply (one monolithic exe cannot mix binaries); the
# packaged build's own version is checked instead (rs_check_packaged), and the packager's
# source stamp is printed with a loud WARNING when it is not this checkout
# (rs_check_package_stamp; the thermal host project's tools/package/package.sh writes it). Its engine log
# also lands in <package>/<Project>/Saved/Logs, not the project's Saved/Logs. UE_ENGINE_EXE must
# be unset in this mode, and UE_EXE may only be a WRAPPER (a script, e.g. the thermal host
# project's tools/dds/launch_ue_ros.sh — never an .exe, never under an engine's Binaries/): the wrapper is launched
# with the packaged run's args and UE_ENGINE_EXE=<the packaged binary> exported, so it launches
# exactly that one. Everything else still keys on the PACKAGED binary: the version and stamp
# checks, the image refused when already running, the Saved/Logs location. An .exe as UE_EXE, or any
# UE_ENGINE_EXE, is refused (which binary runs would be ambiguous).
#
# All paths derive from this script's location (plugin → parent project), so the
# script survives project renames/copies — its ancestor in the original thermal repo rotted exactly
# this way, pinned to a checkout of the older RS demo project.
#
# Codified after "I kept forgetting the exact invocation". The explicit map path matters: -game
# with no map boots the project default map, so the stage world never begins play.

set -u

# Phase timing (testbed 2.1c E1: what a staircase spends per engine). The phase lines — launching UE, RPC up, running
# test (or verify), test exited — carry a UTC ISO time and the seconds since this runner started, and every exit after
# the launch (the EXIT trap, Step 2) prints one last line, stamped the same way:
#   [run_stage] timing startup_s=<start → RPC up> handoff_s=<RPC up → running test> test_s=<running test → test exited>
#                      cleanup_s=<test exited → this line> @ <UTC ISO time> (+<s>s)
# handoff is learning the engine's Windows PID (netstat/tasklist/powershell). A span reads `na` when its start or end
# mark was never reached (cleanup_s after a TERM mid-test, though the cleanup ran) or is negative (below). A refusal
# before the launch prints no summary.
# NOTE: EPOCHREALTIME (bash 5) is seconds with exactly six decimals behind a locale-dependent separator: with every
# non-digit stripped it is microseconds.
_rs_now_us() { echo "${EPOCHREALTIME//[!0-9]/}"; }
_RS_T0_US="$(_rs_now_us)"
_RS_T_RPC=""; _RS_T_TEST=""; _RS_T_TESTED=""
# _rs_secs <microseconds>: seconds, one decimal (truncated); `na` when negative.
# NOTE: EPOCHREALTIME is the WALL clock, so a clock step (NTP, a WSL resync after sleep) can make a later mark earlier
# than an earlier one. Such a span is not a duration; printing it would also be malformed (-500000 µs read `0.-5`).
_rs_secs() {
    if (( $1 < 0 )); then echo na; else printf '%d.%d\n' $(( $1 / 1000000 )) $(( $1 % 1000000 / 100000 )); fi
}
# _rs_mark [var]: set <var> (if named) to now (µs) and _RS_STAMP to "@ <UTC ISO time> (+<s since start>s)" for a line.
_rs_mark() {
    local now since
    now="$(_rs_now_us)"
    [[ -n "${1:-}" ]] && printf -v "$1" '%s' "$now"
    since="$(_rs_secs $(( now - _RS_T0_US )))"
    _RS_STAMP="@ $(date -u -d "@$(( now / 1000000 ))" +%Y-%m-%dT%H:%M:%S).$(printf '%03d' $(( now % 1000000 / 1000 )))Z"
    if [[ "$since" == na ]]; then _RS_STAMP+=" (+na)"; else _RS_STAMP+=" (+${since}s)"; fi
}
# _rs_span <from µs> <to µs>: the seconds between them, or `na` when either mark was never reached.
_rs_span() {
    if [[ -n "$1" && -n "$2" ]]; then _rs_secs $(( $2 - $1 )); else echo na; fi
}
_rs_timing_summary() {
    local end
    _rs_mark end
    echo "[run_stage] timing startup_s=$(_rs_span "$_RS_T0_US" "$_RS_T_RPC")" \
         "handoff_s=$(_rs_span "$_RS_T_RPC" "$_RS_T_TEST") test_s=$(_rs_span "$_RS_T_TEST" "$_RS_T_TESTED")" \
         "cleanup_s=$(_rs_span "$_RS_T_TESTED" "$end") $_RS_STAMP"
}

VERIFY_SCRIPT=""
STAGE=""
EXTRA_ARGS=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --verify)
            VERIFY_SCRIPT="${2:?--verify requires a path}"
            shift 2
            ;;
        *)
            if [[ -z "$STAGE" ]]; then
                STAGE="$1"
            else
                EXTRA_ARGS+=("$1")
            fi
            shift
            ;;
    esac
done

if [[ -z "$STAGE" && -z "$VERIFY_SCRIPT" ]]; then
    echo "usage: BOOT_MAP=<map> RS_STAGES_DIR=<dir> $0 <stage-name>   # run <dir>/<stage>/test.py" >&2
    echo "       BOOT_MAP=<map> $0 --verify <path> [log-name]          # run an arbitrary verify script" >&2
    echo "exit codes: the test's rc; 1 engine died / RPC did not come up; 2 usage or refusal;" \
         "3 an editor (or the packaged image) is already running, or another run holds the lock" >&2
    exit 2
fi

# --------------------------------------------------------------------------
# Step 0: the engine. BEFORE anything else — a refused engine kills nothing and launches nothing.
#   UE_EXE         what is launched (default: the editor of the engine under UE_ROOT). May be a wrapper that
#                  launches the engine itself (the thermal host project's tools/dds/launch_ue_ros.sh).
#   RS_PACKAGED_EXE a packaged game build to launch INSTEAD (header: PACKAGED mode). UE_EXE may then
#                  only be a wrapper, which launches the packaged binary through UE_ENGINE_EXE.
#   UE_ENGINE_EXE  the engine binary whose version is checked, exported so a wrapper launches
#                  exactly it. Default: UE_EXE when that is an engine binary, else the UE_ROOT default.
#                  Packaged mode: never set by the caller; exported as the packaged binary.
# MUST be the engine the project was built against (BuildId trap: ue_engine_pin.sh). Development
# config, NOT DebugGame — DebugGame hangs forever at "Live coding ready" during headless PDB scan.
# --------------------------------------------------------------------------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=ue_engine_pin.sh
source "$SCRIPT_DIR/ue_engine_pin.sh"

# Derive every project path from this script's own location:
#   scripts/ → rs_client → ExternalAssets → <plugin root> → Plugins → <project root>
RS_CLIENT_ROOT="$(dirname "$SCRIPT_DIR")"
PROJECT_ROOT="$(cd "$RS_CLIENT_ROOT/../../../.." && pwd)"
# The Windows image a run refuses to start beside: the editor's, or the packaged game's.
UE_IMAGE="UnrealEditor.exe"
PACKAGED_LOG=""
if [[ -n "${RS_PACKAGED_EXE:-}" ]]; then
    if [[ -n "${UE_ENGINE_EXE:-}" ]]; then
        echo "[run_stage] REFUSING: RS_PACKAGED_EXE is set and so is UE_ENGINE_EXE — which binary runs would be" \
             "ambiguous. The packaged binary is what runs; this runner exports it as UE_ENGINE_EXE to a wrapper" \
             "UE_EXE itself. Unset UE_ENGINE_EXE for a packaged run." >&2
        exit 2
    fi
    _PKG_BIN="$(rs_packaged_binary "$RS_PACKAGED_EXE")" || exit 2
    if [[ -n "${UE_EXE:-}" ]]; then
        # A wrapper is a SCRIPT that launches $UE_ENGINE_EXE. Any .exe (an engine, a game binary, a staged
        # package's bootstrap) or anything under an engine's Binaries/ is not one: it would run INSTEAD of
        # RS_PACKAGED_EXE, or beside it.
        if rs_engine_root "$UE_EXE" > /dev/null || [[ "${UE_EXE,,}" == *.exe ]]; then
            echo "[run_stage] REFUSING: RS_PACKAGED_EXE is set and UE_EXE is a binary ($UE_EXE), not a wrapper —" \
                 "which binary runs would be ambiguous. Unset UE_EXE, or point it at a wrapper script that" \
                 "launches \$UE_ENGINE_EXE (such as the thermal host project's tools/dds/launch_ue_ros.sh)." >&2
            exit 2
        fi
        if [[ ! -f "$UE_EXE" || ! -x "$UE_EXE" ]]; then
            echo "[run_stage] REFUSING: the wrapper UE_EXE '$UE_EXE' is not an executable file." >&2
            exit 2
        fi
        echo "[run_stage] launcher: $UE_EXE (a wrapper; it launches UE_ENGINE_EXE = the packaged binary)"
    else
        UE_EXE="$_PKG_BIN"
    fi
    UE_ENGINE_EXE="$_PKG_BIN"
    export UE_ENGINE_EXE
    rs_check_packaged "$_PKG_BIN" || exit 2
    rs_check_package_stamp "$_PKG_BIN" "$PROJECT_ROOT" "$(dirname "$(dirname "$RS_CLIENT_ROOT")")" || true
    UE_IMAGE="$(basename "$_PKG_BIN")"
    # <package>/<Project>/Binaries/Win64/<Target>.exe -> <package>/<Project>/Saved/Logs/<Project>.log
    _PKG_PROJECT_DIR="$(cd "$(dirname "$_PKG_BIN")/../.." && pwd)"
    PACKAGED_LOG="$_PKG_PROJECT_DIR/Saved/Logs/$(basename "$_PKG_PROJECT_DIR").log"
    _RS_SAVED_DIR="$_PKG_PROJECT_DIR/Saved"
else
# <folder>.uproject, as UBT picks (ProjectDescriptor.FromDirectory); else the ONLY .uproject; else refuse.
# NOT `ls *.uproject | head -1`: a second .uproject beside it (a packaging variant) sorts FIRST under en_US
# collation, which ignores the '.', and the run would boot a different project with no error.
UPROJECT_WSL="$PROJECT_ROOT/$(basename "$PROJECT_ROOT").uproject"
if [[ ! -f "$UPROJECT_WSL" ]]; then
    _UPROJECTS=("$PROJECT_ROOT"/*.uproject)
    if [[ ! -f "${_UPROJECTS[0]}" ]]; then
        echo "[run_stage] no .uproject under $PROJECT_ROOT — is the plugin inside a UE project?" >&2
        exit 2
    fi
    if (( ${#_UPROJECTS[@]} > 1 )); then
        echo "[run_stage] REFUSING: no $(basename "$PROJECT_ROOT").uproject and ${#_UPROJECTS[@]} others under" \
             "$PROJECT_ROOT (${_UPROJECTS[*]##*/}) — which project to boot is ambiguous." >&2
        exit 2
    fi
    UPROJECT_WSL="${_UPROJECTS[0]}"
fi

UE_EXE="${UE_EXE:-$RS_UE_DEFAULT_EXE}"
if [[ -z "$UE_EXE" ]]; then
    echo "[run_stage] REFUSING: no engine is named. Set UE_ROOT to the engine's folder (its WSL path), or UE_EXE" \
         "to its UnrealEditor.exe." >&2
    exit 2
fi
if rs_engine_root "$UE_EXE" > /dev/null; then
    # UE_EXE IS the engine: that is what runs, so that is what is checked. A different
    # UE_ENGINE_EXE beside it would name an engine that is not launched — refuse the ambiguity.
    if [[ -n "${UE_ENGINE_EXE:-}" && "$UE_ENGINE_EXE" != "$UE_EXE" ]]; then
        echo "[run_stage] REFUSING: UE_EXE is an engine binary ($UE_EXE) and UE_ENGINE_EXE names another" \
             "($UE_ENGINE_EXE). UE_ENGINE_EXE is only for a wrapper UE_EXE; unset one of them." >&2
        exit 2
    fi
    UE_ENGINE_EXE="$UE_EXE"
else
    UE_ENGINE_EXE="${UE_ENGINE_EXE:-$RS_UE_DEFAULT_EXE}"
    echo "[run_stage] launcher: $UE_EXE (a wrapper; it launches UE_ENGINE_EXE, checked below)"
fi
export UE_ENGINE_EXE
rs_check_engine "$UE_ENGINE_EXE" || exit 2
rs_check_build_ids "$UE_ENGINE_EXE" "$PROJECT_ROOT" || exit 2
rs_check_target_receipts "$UE_ENGINE_EXE" "$PROJECT_ROOT" || true
UPROJECT="$(wslpath -w "$UPROJECT_WSL")"
_RS_SAVED_DIR="$PROJECT_ROOT/Saved"
fi
# The output root this run's sessions are written under: the engine's own Saved/ folder (the project's, or the
# package's), where a stage's relative output path ("RealisticSensors") lands. The engine is told it with an -ini
# ArrayAdd (`+OutputRoots=`) next to the token (Step 2), so an RPC caller may write there (USensorApiSubsystem::
# OutputRoots, testbed 2.3, owner's decision 1). A `-ini:` override CAN add to a TArray config value: a `+` before the
# key is an ArrayAdd (engine ConfigCacheIni.cpp, FConfigFile::OverrideFromCommandline). Proved by a run (testbed 2.3
# step 1, 2026-11-02): with a second `+OutputRoots=` in UE_EXTRA_ARGS, a session went to that folder, a relative path
# still resolved under this Saved/ (the first root), and a folder in neither was refused. NOTE: it ADDS to the project's own OutputRoots, and a relative output path resolves under the
# FIRST root, so a project that sets roots of its own decides where a relative path lands. A path holding a comma
# cannot be passed this way (the engine splits -ini values on commas).
RS_OUTPUT_ROOT="$(wslpath -w "$_RS_SAVED_DIR")"
# The log is named for the stage (or, for a --verify run, the name given after its script; else "verify"). It holds
# the engine's command line, the API token in it, so it is created mode 600 before the launch writes it (Step 2).
UE_LOG="/tmp/ue-${STAGE:-verify}-$$.log"
# The RPC port: the engine is TOLD it on its command line (Step 2, -ini HttpPort) and the test is given it
# (Step 4, RS_ENDPOINT), so a non-default port holds end to end. It is for tests (each case its own port) and for
# an engine configured off 8991; it does NOT let two real runs share the machine (the run lock and the running-
# engine check in Step 1 still refuse the second).
# Which port: RS_RPC_PORT; else the project's own HttpPort (Config/DefaultEngine.ini,
# [/Script/RealisticSensors.SensorApiSubsystem]); else 8991, USensorApiSubsystem::HttpPort's default. Because the
# launch always passes -ini HttpPort, a literal 8991 default overrode a consumer's configured port with no word
# (testbed 2.1b follow-up, done in 2.1c E2).
# NOTE: only DefaultEngine.ini is read — not a platform ini (Config/Windows/WindowsEngine.ini) or Saved/Config, which
# the engine would layer over it. The last HttpPort line in the section wins.
_RS_ENGINE_INI="$PROJECT_ROOT/Config/DefaultEngine.ini"
# _rs_ini_http_port <ini>: the HttpPort value in the SensorApiSubsystem section of <ini>, or nothing. Section and key
# match case-insensitively (as the engine's config does); CRLF and surrounding blanks are ignored.
_rs_ini_http_port() {
    [[ -f "$1" ]] || return 0
    awk '
        { sub(/\r$/, ""); line = $0; gsub(/^[ \t]+|[ \t]+$/, "", line) }
        line ~ /^\[.*\]$/ { in_api = (tolower(line) == "[/script/realisticsensors.sensorapisubsystem]"); next }
        in_api && tolower(line) ~ /^httpport[ \t]*=/ { v = line; sub(/^[^=]*=[ \t]*/, "", v); port = v; found = 1 }
        END { if (found) print port }
    ' "$1"
}
if [[ -n "${RS_RPC_PORT:-}" ]]; then
    RPC_PORT="$RS_RPC_PORT"; _RPC_PORT_FROM="RS_RPC_PORT"
else
    RPC_PORT="$(_rs_ini_http_port "$_RS_ENGINE_INI")"
    if [[ -n "$RPC_PORT" ]]; then
        _RPC_PORT_FROM="HttpPort in $_RS_ENGINE_INI"
    else
        RPC_PORT=8991; _RPC_PORT_FROM="the default: no HttpPort in $_RS_ENGINE_INI"
    fi
fi
# 1024..65535 in plain decimal (no leading zero): a port below 1024 needs privilege on some systems, and above
# 65535 is not a port. (HttpPort's ClampMin/ClampMax is editor metadata; a config value is NOT clamped.)
if [[ ! "$RPC_PORT" =~ ^[1-9][0-9]{0,4}$ ]] || (( RPC_PORT < 1024 || RPC_PORT > 65535 )); then
    if [[ "$_RPC_PORT_FROM" == RS_RPC_PORT ]]; then
        echo "[run_stage] REFUSING: RS_RPC_PORT='$RPC_PORT' is not a port in 1024..65535." >&2
    else
        echo "[run_stage] REFUSING: HttpPort='$RPC_PORT' in $_RS_ENGINE_INI is not a port in 1024..65535" \
             "(set RS_RPC_PORT to override it)." >&2
    fi
    exit 2
fi
echo "[run_stage] RPC port $RPC_PORT ($_RPC_PORT_FROM)"
# The poll intervals of the RPC wait (Step 3) and of the cleanup's wait (Step 5), in seconds: positive decimals.
RS_RPC_POLL_S="${RS_RPC_POLL_S:-2}"
RS_CLEANUP_POLL_S="${RS_CLEANUP_POLL_S:-0.5}"
for _poll in RS_RPC_POLL_S RS_CLEANUP_POLL_S; do
    if [[ ! "${!_poll}" =~ ^([0-9]+(\.[0-9]*)?|\.[0-9]+)$ || ! "${!_poll}" =~ [1-9] ]]; then
        echo "[run_stage] REFUSING: $_poll='${!_poll}' is not a positive number of seconds." >&2
        exit 2
    fi
done

# Import THIS checkout's rs_client, beating any stale pip/egg-link install; the caller's PYTHONPATH (a stage
# harness package) follows it.
export PYTHONPATH="$RS_CLIENT_ROOT${PYTHONPATH:+:$PYTHONPATH}"

# The project config binds the API to loopback (testbed Config/DefaultEngine.ini, owner 2026-10-21),
# and WSL2 here is NAT-mode: WSL cannot reach Windows loopback directly. The relay (the default, below) reaches it
# through WSL interop; in tcp mode this runner widens the bind (HttpBindAddress=any) for its OWN launch only. Either
# way the launch carries a token: a bind other machines can reach must not answer without one, and the token in the
# engine's command line is how this runner knows its own engine (_rs_pid_is_ours). It does NOT turn console exec on (that also needs bEnableConsoleExec; nothing
# the stages run uses exec since testbed 2.1d, and a diagnostic script that does says how to turn it on
# with UE_EXTRA_ARGS). Mint a per-run token and inject both via
# command-line -ini overrides (Step 2) — never by editing the project's DefaultEngine.ini
# (it carries uncommitted owner config). rs_client picks the token up from
# $RS_API_TOKEN (core.py). The token is 128 bits from /dev/urandom, 32 lower-case hex characters (testbed 2.3;
# 1.5 review F16: `rsrun-$$-${RANDOM}${RANDOM}` was the PID and about 30 bits). A caller's RS_API_TOKEN is used as
# it is. NOTE: the token is on the engine's command line, which the engine log records; that log is mode 600 (Step 2).
if [[ -z "${RS_API_TOKEN:-}" ]]; then
    RS_API_TOKEN="$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')"
    if [[ ! "$RS_API_TOKEN" =~ ^[0-9a-f]{32}$ ]]; then
        echo "[run_stage] REFUSING: could not mint an API token from /dev/urandom." >&2
        exit 2
    fi
fi
export RS_API_TOKEN

# How this run reaches the engine's RPC (RS_RPC_TRANSPORT; testbed relay design, 2026-11-06):
#   relay  the default: a relay through WSL interop (rs_client/relay.py) carries every RPC to the engine over
#          Windows' 127.0.0.1, which no firewall rule touches, so the engine keeps its loopback bind (no
#          HttpBindAddress override) and no firewall rule or VPN is needed. RS_RPC_HOST / RS_ENDPOINT name the relay
#          (127.0.0.1:<its port> in WSL).
#   tcp    the network path: the engine listens on every interface (HttpBindAddress=any, beside the token) and WSL
#          reaches it at a Windows address, which needs the firewall rule (scripts/enable_wsl_rpc.ps1).
# tcp is chosen when the caller names the address (UE_RPC_HOST) or there is no powershell.exe (WSL interop off).
RS_RPC_TRANSPORT="${RS_RPC_TRANSPORT:-}"
if [[ -z "$RS_RPC_TRANSPORT" ]]; then
    if [[ -n "${UE_RPC_HOST:-}" ]]; then
        RS_RPC_TRANSPORT=tcp
    elif command -v powershell.exe > /dev/null 2>&1; then
        RS_RPC_TRANSPORT=relay
    else
        RS_RPC_TRANSPORT=tcp
        echo "[run_stage] no powershell.exe (WSL interop off?): reaching the engine over the network (tcp)"
    fi
fi
case "$RS_RPC_TRANSPORT" in
    relay) BIND_ARGS=() ;;
    tcp)   BIND_ARGS=("-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:HttpBindAddress=any") ;;
    *)     echo "[run_stage] REFUSING: RS_RPC_TRANSPORT must be relay or tcp, not '$RS_RPC_TRANSPORT'." >&2; exit 2 ;;
esac
echo "[run_stage] transport: $RS_RPC_TRANSPORT"

# The boot map is the caller's (a stage's map path is the stages' business, not this runner's), and a stage run's
# test.py is under the caller's RS_STAGES_DIR. Refused after the engine checks, before anything is launched.
if [[ -z "${BOOT_MAP:-}" ]]; then
    echo "[run_stage] REFUSING: BOOT_MAP is not set — name the map the engine boots (a long package name, e.g." \
         "/Game/Maps/MyMap). There is no default; a testbed stage run sets it through" \
         "stages/scripts/run_stage.sh." >&2
    exit 2
fi
STAGE_DIR=""
if [[ -z "$VERIFY_SCRIPT" ]]; then
    if [[ -z "${RS_STAGES_DIR:-}" ]]; then
        echo "[run_stage] REFUSING: a stage run needs RS_STAGES_DIR, the folder holding $STAGE/test.py" \
             "(a testbed stage run sets it through stages/scripts/run_stage.sh)." >&2
        exit 2
    fi
    if [[ ! -d "$RS_STAGES_DIR" ]]; then
        echo "[run_stage] RS_STAGES_DIR is not a folder: $RS_STAGES_DIR" >&2
        exit 2
    fi
    # Absolute and exported: the test runs from inside its stage folder (Step 4), and a stage harness reads
    # RS_STAGES_DIR for the stage list, so a relative value would point somewhere else by then.
    RS_STAGES_DIR="$(cd "$RS_STAGES_DIR" && pwd)"
    export RS_STAGES_DIR
    STAGE_DIR="$RS_STAGES_DIR/$STAGE"
    if [[ ! -d "$STAGE_DIR" ]]; then
        echo "[run_stage] no stage at $STAGE_DIR" >&2
        exit 2
    fi
    if [[ ! -f "$STAGE_DIR/test.py" ]]; then
        echo "[run_stage] no test.py in $STAGE_DIR" >&2
        exit 2
    fi
elif [[ ! -f "$VERIFY_SCRIPT" ]]; then
    echo "[run_stage] verify script not found: $VERIFY_SCRIPT" >&2
    exit 2
fi

# NOTE: this script no longer clears Saved/RealisticSensors/<Stage>_* before a run. It could only
# clear the session names it guessed, and a stale folder under any other name read as the new run's
# frames (NOTES G67 cost ~4 hours to exactly that in 2026-05-26). The harness now starts
# every session it reads with start_recording(fresh=True): the SERVER empties the folder the session
# is about to write, whatever its name, and reads go by frame number inside it.

# --------------------------------------------------------------------------
# Step 1: refuse to start beside another run, or a running editor (or the packaged image)
# --------------------------------------------------------------------------
# One run at a time from WSL: two runners started seconds apart would each pass the checks below and
# then race for the port and for each other's engine (testbed 2.1a review 2026-10-22). The lock is
# held for the whole run (flock: released when this shell exits, however it exits); the launched
# engine does not inherit it (Step 2).
RS_RUN_LOCK="${RS_RUN_LOCK:-/tmp/rs_run_stage.lock}"
if ! exec {_RS_LOCK_FD}>> "$RS_RUN_LOCK"; then
    echo "[run_stage] REFUSING: cannot open the run lock $RS_RUN_LOCK. (exit 3: the test did not run)" >&2
    exit 3
fi
if ! flock -n "$_RS_LOCK_FD"; then
    echo "[run_stage] REFUSING: another run_stage_headless.sh holds the run lock $RS_RUN_LOCK — one run at a" \
         "time. Wait for it to finish and rerun. (exit 3: the test did not run)" >&2
    exit 3
fi

# The machine is shared: another session's editor or build is not this run's to kill. This runner
# used to kill every UnrealEditor.exe (and, packaged, every copy of the game) by image name before
# and after each run, which ends any other editor on the machine (testbed review 2026-10-21,
# 1.7-F01). It refuses instead, and its cleanup kills only the engine it launched (Step 2).
# An editor would also answer this run's RPC poll in packaged mode, so it is refused there too.
# The -Cmd images are the fast lane's C++ test engine (testbed 2.1a review 2026-10-22).
_EDITOR_IMAGES=(UnrealEditor.exe UnrealEditor-Cmd.exe UnrealEditor-Win64-DebugGame.exe
                UnrealEditor-Win64-DebugGame-Cmd.exe)
_REFUSE_IMAGES=("${_EDITOR_IMAGES[@]}")
[[ -n "$PACKAGED_LOG" ]] && _REFUSE_IMAGES+=("$UE_IMAGE")
# The images this run's engine can have: what the cleanup may kill (Step 3 learns its PID).
if [[ -n "$PACKAGED_LOG" ]]; then
    _ENGINE_IMAGES=("$UE_IMAGE")
else
    _ENGINE_IMAGES=("${_EDITOR_IMAGES[@]}")
fi
_RUNNING=""
if command -v tasklist.exe > /dev/null 2>&1; then
    for _img in "${_REFUSE_IMAGES[@]}"; do
        _pids="$(rs_image_pids "$_img")"
        [[ -n "$_pids" ]] && _RUNNING+="  $_img: pid $(echo $_pids)"$'\n'
    done
else
    echo "[run_stage] WARNING: tasklist.exe unavailable — cannot check for a running editor" >&2
fi
if [[ -n "$_RUNNING" ]]; then
    echo "[run_stage] REFUSING: an engine is already running on this machine:" >&2
    printf '%s' "$_RUNNING" >&2
    echo "[run_stage] This runner never kills a process it did not launch. Close it (or wait for its owner)" \
         "and rerun. (exit 3: the test did not run)" >&2
    exit 3
fi

# --------------------------------------------------------------------------
# Step 1b: the RPC port must be FREE before this run launches anything
# --------------------------------------------------------------------------
# Candidates, most-reliable first:
#   1. UE_RPC_HOST, when the caller already knows the address.
#   2. The WSL default gateway — on WSL2 that IS the Windows host's vNIC address,
#      and it stays correct whichever private range Hyper-V hands out.
#   3. An ipconfig scan over all private ranges, as a fallback.
# NOTE(host-discovery): observed on the thermal host project's machine 2026-08-12 — UE binds 0.0.0.0,
# and the address that actually answered was a VPN tunnel's. The stable
# WSL path (the WSL gateway) did NOT answer in the same pass, which points at the
# missing scoped firewall rule (scripts/enable_wsl_rpc.ps1, needs elevation) — inferred
# from the poll order, not yet isolated. So the old "10.*" scan worked here by accident of
# the VPN being up; this version prefers the gateway, covers all private ranges, and takes
# an explicit override, so the run stops depending on which interfaces happen to exist.
# NOTE: WSL2 mirrored networking is unavailable on Win10 19045.
# The scan takes ONLY the "IPv4 Address" lines (rs_ipconfig_hosts): a "Default Gateway" line is another machine (the
# LAN router, a VPN gateway), and every RPC of the run, the bearer token with it, goes to the first candidate that
# answers (testbed 2.3; 1.5 review F17: the old grep took every 10/172/192 number in the output, unanchored).
if [[ -n "${UE_RPC_HOST:-}" ]]; then
    IPS="$UE_RPC_HOST"
else
    IPS="$(ip route 2>/dev/null | awk '/^default/ {print $3; exit}')
$(ipconfig.exe 2>/dev/null | rs_ipconfig_hosts)"
    IPS="$(echo "$IPS" | grep -v '^$' | awk '!seen[$0]++')"
fi
if [[ -z "$IPS" ]]; then
    echo "[run_stage] WARNING: no candidate IP found; trying loopback"
    IPS="127.0.0.1"
fi
echo "[run_stage] candidate IPs: $(echo $IPS | tr '\n' ' ')"
# Anything already answering would answer THIS run's poll below — a leftover packaged game once did in a
# review simulation, which would record its output as the editor run's evidence (found in review).
if rs_rpc_port_busy "$RPC_PORT" $IPS; then
    echo "[run_stage] REFUSING: something already holds RPC port $RPC_PORT, and it would answer this run's" \
         "poll. Stop it (tasklist.exe / netstat.exe -ano) and rerun." >&2
    exit 2
fi

# What already runs, recorded as the last thing before the launch: nothing here is this run's engine,
# so Step 3 never learns (and the cleanup never kills) one of these PIDs. The checks above refused
# any of them they saw; this closes the window between those checks and the launch.
_PRE_LAUNCH_PIDS=" $( { rs_port_listeners "$RPC_PORT" | awk '{print $1}'
                         for _img in "${_ENGINE_IMAGES[@]}"; do rs_image_pids "$_img"; done; } \
                       | sort -un | tr '\n' ' ')"

# --------------------------------------------------------------------------
# Step 2: launch UE headless
# --------------------------------------------------------------------------
_rs_mark
echo "[run_stage] launching UE: $UE_EXE $_RS_STAMP"
if [[ -n "$PACKAGED_LOG" ]]; then
    [[ "$UE_EXE" == "$UE_ENGINE_EXE" ]] || echo "[run_stage]   binary:   $UE_ENGINE_EXE (through the wrapper)"
    echo "[run_stage]   packaged: (no .uproject) engine log also at $PACKAGED_LOG"
else
    echo "[run_stage]   uproject: $UPROJECT"
fi
echo "[run_stage]   map:      $BOOT_MAP"
# The log is created mode 600 BEFORE the launch writes it: it holds the engine's command line, the token with it
# (testbed 2.3; 1.5 review F16: 4,244 of 6,006 /tmp/ue-*.log files held a token, mode 644). Never an existing file:
# a log left by an earlier run with this PID is removed first, and a file this run cannot remove or create refuses.
rm -f "$UE_LOG" 2>/dev/null
if ! ( umask 077 && set -o noclobber && : > "$UE_LOG" ) 2>/dev/null || [[ "$(stat -c %a "$UE_LOG" 2>/dev/null)" != 600 ]]; then
    echo "[run_stage] REFUSING: cannot create the engine log $UE_LOG as a new file of mode 600 (it holds the API" \
         "token). Remove it, or whatever holds that path, and rerun." >&2
    exit 2
fi
echo "[run_stage]   log:      $UE_LOG (mode 600)"
echo "[run_stage]   output root: $RS_OUTPUT_ROOT"

# Optional startup console commands (e.g. enable Global Distance Field in the capture):
#   UE_EXEC_CMDS="r.AOGlobalDistanceField.DetailedNecessityCheck 0" BOOT_MAP=<map> RS_STAGES_DIR=<dir> \
#       ./run_stage_headless.sh S09_Outdoor      (the testbed's stages/scripts/run_stage.sh S09_Outdoor sets both)
EXEC_ARG=()
if [[ -n "${UE_EXEC_CMDS:-}" ]]; then
    EXEC_ARG=(-ExecCmds="$UE_EXEC_CMDS")
    echo "[run_stage]   exec:     $UE_EXEC_CMDS"
fi

# Optional extra engine arguments, whitespace-separated (one word, one argument; no quoting inside):
#   UE_EXTRA_ARGS="-NoTextureStreaming" ./run_stage_headless.sh --verify <script> <stage>
UE_EXTRA_ARG_LIST=()
if [[ -n "${UE_EXTRA_ARGS:-}" ]]; then
    read -r -a UE_EXTRA_ARG_LIST <<< "${UE_EXTRA_ARGS//$'\n'/ }"
    echo "[run_stage]   args:     ${UE_EXTRA_ARG_LIST[*]}"
fi

# -stdout -FullStdOutLogOutput: without them $UE_LOG holds only LiveCoding chatter and the
# real engine log lands in Saved/Logs/<Project>.log, which the next run overwrites —
# three review rounds on 2026-09-01 found "evidence" logs that were 7-line stubs.
# With them, $UE_LOG IS the engine log for this run.
if [[ -n "$PACKAGED_LOG" ]]; then
    # A packaged game IS the game: no .uproject, no -game, no live coding. Everything else as the editor run.
    # UE_EXE is the packaged binary itself, or a wrapper that launches it (UE_ENGINE_EXE) with these args.
    "$UE_EXE" "$BOOT_MAP" \
        -RenderOffScreen -NoSplash -NOSOUND -stdout -FullStdOutLogOutput \
        "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:ApiToken=${RS_API_TOKEN}" \
        "${BIND_ARGS[@]}" \
        "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:+OutputRoots=${RS_OUTPUT_ROOT}" \
        "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:HttpPort=${RPC_PORT}" \
        "${EXEC_ARG[@]}" "${UE_EXTRA_ARG_LIST[@]}" \
        > "$UE_LOG" 2>&1 {_RS_LOCK_FD}>&- &
else
"$UE_EXE" "$UPROJECT" "$BOOT_MAP" \
    -game -RenderOffScreen -NoSplash -NOSOUND -NoLiveCoding -stdout -FullStdOutLogOutput \
    "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:ApiToken=${RS_API_TOKEN}" \
    "${BIND_ARGS[@]}" \
    "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:+OutputRoots=${RS_OUTPUT_ROOT}" \
    "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:HttpPort=${RPC_PORT}" \
    "${EXEC_ARG[@]}" "${UE_EXTRA_ARG_LIST[@]}" \
    > "$UE_LOG" 2>&1 {_RS_LOCK_FD}>&- &
fi
# NOTE: $! is the WSL-side interop process, NOT the engine's Windows PID — it serves the WSL-side
# liveness check (kill -0) and the cleanup's first kill. The Windows PID is learned from the RPC port (Step 3), and
# only when its command line carries this run's token (_rs_pid_is_ours).
UE_PID=$!
UE_WIN_PID=""
UE_WIN_IMAGE=""
echo "[run_stage] UE started (WSL pid $UE_PID)"

# _rs_is_engine_image <image>: 0 when <image> is one this run's engine can have (_ENGINE_IMAGES; any case).
_rs_is_engine_image() {
    local img
    for img in "${_ENGINE_IMAGES[@]}"; do
        [[ "${1,,}" == "${img,,}" ]] && return 0
    done
    return 1
}

# _rs_pid_is_ours <pid>: 0 when the command line of Windows process <pid> carries THIS run's token (the ApiToken -ini
# override above): proof that it is this run's engine, where its image, its age and its bind are only hints. 1 when
# the command line is readable and does not carry it; 2 when it cannot be read (the process is gone, not readable,
# no powershell.exe) or this run has no token — unknown, so never ours.
_rs_pid_is_ours() {
    local cl
    [[ -n "${RS_API_TOKEN:-}" ]] || return 2
    cl="$(rs_pid_cmdline "$1")"
    [[ -n "$cl" ]] || return 2
    # The token ends at a quote, a space or the end of the line: a token "ab12" is not "ab123" (a caller's
    # RS_API_TOKEN can be anything, and the minted one could be a prefix of another run's).
    [[ "$cl " == *"ApiToken=${RS_API_TOKEN}"[\"\ ]* ]] && return 0
    return 1
}

# _rs_engine_alive: 0 while this run's engine runs — its Windows PID with the image it was learned with, or,
# with no Windows PID, the WSL interop process.
_rs_engine_alive() {
    if [[ -n "$UE_WIN_PID" ]]; then
        local img
        img="$(rs_pid_image "$UE_WIN_PID")"
        [[ -n "$img" && "${img,,}" == "${UE_WIN_IMAGE,,}" ]]
    else
        kill -0 "$UE_PID" 2>/dev/null
    fi
}

# Cleanup on every exit: normal, error, Ctrl+C (INT) or TERM — the signal traps turn into an exit, so
# the EXIT trap runs once. It kills THIS run's engine only, never by image name, and waits for it to be
# gone: the next stage of a sweep (run_all_stages.sh) refuses to start beside a running editor (Step 1).
# A learned PID is killed only if it still runs the image it was learned with and still carries this run's
# token: a PID freed by our engine and reused by another process is not ours (testbed 2.1a review 2026-10-22).
RS_CLEANUP_WAIT_S="${RS_CLEANUP_WAIT_S:-20}"
_rs_cleanup() {
    trap '' INT TERM                    # a second Ctrl+C must not abandon the engine half-killed
    local img pid rc deadline ours=() unread=()
    # Ending the interop process ends the Windows process it launched, for a direct .exe launch and for a wrapper
    # that `exec`s it; a wrapper that does not is what the Windows PID below is for.
    # NOTE: measured 2026-10-22 on this host with PING.EXE, NOT UnrealEditor.exe (the engine was not measured):
    # `PING.EXE -n 30 127.0.0.1 &` from bash, then `kill` of its WSL pid — tasklist.exe counted 1 PING.EXE two
    # seconds after the launch and 0 two seconds after the kill. An engine that survives anyway, with no Windows PID
    # learned, is found after the wait below by its token and ended by PID.
    # The relay first, without waiting on it: it ends its Windows half within about a second (relay.py close, which
    # never waits for a request in flight); the engine's kill below must not wait on anything the engine holds.
    [[ -n "${RELAY_PID:-}" ]] && kill "$RELAY_PID" 2>/dev/null
    echo "[run_stage] cleaning up UE: ending the WSL interop process $UE_PID"
    kill "$UE_PID" 2>/dev/null || true
    if [[ -n "$UE_WIN_PID" ]]; then
        img="$(rs_pid_image "$UE_WIN_PID")"
        if [[ -z "$img" ]]; then
            echo "[run_stage] cleaning up UE: Windows pid $UE_WIN_PID ($UE_WIN_IMAGE) is gone"
        elif [[ "${img,,}" != "${UE_WIN_IMAGE,,}" ]]; then
            echo "[run_stage] WARNING: Windows pid $UE_WIN_PID is now $img, not the engine's $UE_WIN_IMAGE —" \
                 "the PID was reused; NOT killing it" >&2
            UE_WIN_PID=""               # the engine is gone; the wait below watches the WSL process
        elif ! _rs_pid_is_ours "$UE_WIN_PID"; then
            echo "[run_stage] WARNING: Windows pid $UE_WIN_PID ($img) no longer carries this run's token, or its" \
                 "command line is unreadable — the PID was reused, or cannot be proven ours; NOT killing it" >&2
            UE_WIN_PID=""
        else
            echo "[run_stage] cleaning up UE: Windows pid $UE_WIN_PID ($UE_WIN_IMAGE)"
            taskkill.exe /F /PID "$UE_WIN_PID" > /dev/null 2>&1 \
                || echo "[run_stage] WARNING: taskkill.exe /F /PID $UE_WIN_PID failed" >&2
        fi
    else
        echo "[run_stage] cleaning up UE: its Windows PID was never learned; the WSL interop process $UE_PID" \
             "is all this run can end directly (an engine that survives it is looked for by its token)"
    fi
    # NOTE: the bound is wall-clock (SECONDS), not a count of polls: the poll interval changes neither.
    deadline=$(( SECONDS + RS_CLEANUP_WAIT_S ))
    while _rs_engine_alive && (( SECONDS < deadline )); do
        sleep "$RS_CLEANUP_POLL_S"
    done
    if _rs_engine_alive; then
        echo "[run_stage] WARNING: ==================================================================" >&2
        echo "[run_stage] WARNING: this run's engine is STILL RUNNING ${RS_CLEANUP_WAIT_S}s after cleanup" \
             "(${UE_WIN_PID:+Windows pid $UE_WIN_PID $UE_WIN_IMAGE, }WSL pid $UE_PID)." >&2
        echo "[run_stage] WARNING: the next run will refuse beside it. End it by PID once you have checked it." >&2
        echo "[run_stage] WARNING: ==================================================================" >&2
    fi
    # No Windows PID: the WSL side says nothing about the Windows engine. Any engine-image process new since the
    # launch that carries this run's token is this run's engine, still running — say so, and end it by PID.
    [[ -z "$UE_WIN_PID" ]] || return 0
    for img in "${_ENGINE_IMAGES[@]}"; do
        for pid in $(rs_image_pids "$img"); do
            [[ "$_PRE_LAUNCH_PIDS " == *" $pid "* ]] && continue
            _rs_pid_is_ours "$pid"; rc=$?
            if (( rc == 0 )); then
                ours+=("$pid $img")
            elif (( rc == 2 )); then
                unread+=("$pid")
            fi
        done
    done
    if (( ${#ours[@]} )); then
        echo "[run_stage] WARNING: ==================================================================" >&2
        echo "[run_stage] WARNING: this run's engine is STILL RUNNING after its WSL interop process ended:" \
             "Windows pid $(printf '%s, ' "${ours[@]}" | sed 's/, $//') (carries this run's token)." >&2
        echo "[run_stage] WARNING: ending it by PID now." >&2
        echo "[run_stage] WARNING: ==================================================================" >&2
        for pid in "${ours[@]}"; do
            taskkill.exe /F /PID "${pid%% *}" > /dev/null 2>&1 \
                || echo "[run_stage] WARNING: taskkill.exe /F /PID ${pid%% *} failed" >&2
        done
    fi
    if (( ${#unread[@]} )); then
        echo "[run_stage] WARNING: new engine process(es) since the launch whose command line cannot be read:" \
             "pid ${unread[*]} — cannot be proven this run's; NOT killed. Check them by PID." >&2
    fi
    if [[ -n "${RELAY_PID:-}" ]]; then
        for _ in $(seq 1 50); do kill -0 "$RELAY_PID" 2>/dev/null || break; sleep 0.1; done
        if kill -0 "$RELAY_PID" 2>/dev/null; then
            echo "[run_stage] WARNING: the RPC relay (pid $RELAY_PID) did not stop in 5 s: killing it" >&2
            kill -9 "$RELAY_PID" 2>/dev/null
        fi
        wait "$RELAY_PID" 2>/dev/null
    fi
}
# The timing summary comes last: cleanup_s ends when the cleanup has. The trap keeps the exit status `exit` gave.
trap '_rs_cleanup; _rs_timing_summary' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# --------------------------------------------------------------------------
# Step 3: poll the RPC port across candidate Windows-host addresses
# --------------------------------------------------------------------------
# 300 s: a cold boot that compiles shaders needs it (the earlier unbounded wait ran ~270 s and more).
RS_RPC_WAIT_S="${RS_RPC_WAIT_S:-300}"
RS_RPC_UNREACHABLE_S="${RS_RPC_UNREACHABLE_S:-15}"
echo "[run_stage] polling RPC port $RPC_PORT (deadline ${RS_RPC_WAIT_S}s)"

# _rs_learn_engine_pid: set UE_WIN_PID / UE_WIN_IMAGE to the ONE port listener that is provably this run's engine:
# its command line carries this run's token (_rs_pid_is_ours). Two cheap filters run first, so powershell.exe is
# asked only about what is left: not there before the launch (_PRE_LAUNCH_PIDS), and running an engine image
# (_ENGINE_IMAGES). Where it listens proves nothing: an editor of this project opened during the boot binds
# loopback (the project config), takes the port first and leaves ours unbound, so "the one new loopback-only editor
# listener" is exactly that owner's editor (found in review 2026-10-22). None, more than one, or an unreadable
# command line: learn nothing and say so — the cleanup then ends the WSL interop process and looks for a tokened
# survivor. Taking the first listener, unchecked, killed a foreign listener or a second run's engine and leaked ours
# (testbed 2.1a review 2026-10-22).
_rs_learn_engine_pid() {
    local pid addr img rc cands=() picked=() unread=() why pre=""
    UE_WIN_PID=""
    UE_WIN_IMAGE=""
    while read -r pid addr; do
        [[ -n "$pid" ]] || continue
        [[ "$_PRE_LAUNCH_PIDS " == *" $pid "* ]] && continue
        [[ " ${cands[*]} " == *" $pid "* ]] && continue
        img="$(rs_pid_image "$pid")"
        _rs_is_engine_image "$img" && cands+=("$pid")
    done <<< "$(rs_port_listeners "$RPC_PORT")"
    for pid in "${cands[@]}"; do
        _rs_pid_is_ours "$pid"; rc=$?
        if (( rc == 0 )); then
            picked+=("$pid")
        elif (( rc == 2 )); then
            unread+=("$pid")
        fi
    done
    if (( ${#picked[@]} == 1 )); then
        UE_WIN_PID="${picked[0]}"
        UE_WIN_IMAGE="$(rs_pid_image "$UE_WIN_PID")"
        echo "[run_stage] engine Windows pid $UE_WIN_PID ($UE_WIN_IMAGE)"
        return 0
    fi
    if [[ -z "${RS_API_TOKEN:-}" ]]; then
        why="this run has no API token, so no listener can be proven to be its engine"
    elif (( ${#picked[@]} > 1 )); then
        why="${#picked[@]} listeners on port $RPC_PORT carry this run's token (pids ${picked[*]})"
    elif (( ${#unread[@]} )); then
        why="the command line of new ${_ENGINE_IMAGES[*]} listener(s) pid ${unread[*]} cannot be read, so none"
        why+=" can be proven to be this run's engine"
    elif (( ${#cands[@]} )); then
        why="no new ${_ENGINE_IMAGES[*]} listener on port $RPC_PORT carries this run's token (pid ${cands[*]}: not ours)"
    else
        why="no listener on port $RPC_PORT is a new ${_ENGINE_IMAGES[*]} process"
    fi
    [[ -n "${_PRE_LAUNCH_PIDS// /}" ]] && pre="; there before the launch, not ours: $(echo $_PRE_LAUNCH_PIDS)"
    echo "[run_stage] WARNING: learned no Windows PID: $why (listeners: $(echo $(rs_rpc_port_owner "$RPC_PORT"))$pre)." \
         "The cleanup ends the WSL interop process $UE_PID only." >&2
    return 1
}

# _rs_public_ignores_local_rules: 0 when this machine's active firewall policy sets AllowLocalFirewallRules=False on
# the Public profile: a group policy that drops every locally added rule there. WSL's adapter has no network profile
# of its own and falls under Public (inferred), so scripts/enable_wsl_rpc.ps1's rule cannot help (seen on a
# corporate-managed machine, 2026-11-05). 1 when allowed, or unknown (no powershell.exe). Needs no elevation; called
# only on the listening-but-unreachable path. Test: tests/test_runner_launch.py, the unreachable cases.
_rs_public_ignores_local_rules() {
    local v
    v="$(powershell.exe -NoProfile -NonInteractive -Command \
        "(Get-NetFirewallProfile -PolicyStore ActiveStore -Name Public).AllowLocalFirewallRules" 2>/dev/null)"
    [[ "${v//[$'\r\n ']/}" == "False" ]]
}

# _rs_log_tail: the last 60 lines of the engine log, for stderr, with this run's token printed as <token>. The log
# holds the engine's command line, the token in it, and a caller (run_all_stages.sh) saves stderr to a file.
_rs_log_tail() {
    local tail_text
    tail_text="$(tail -60 "$UE_LOG")"
    [[ -n "${RS_API_TOKEN:-}" ]] && tail_text="${tail_text//"$RS_API_TOKEN"/<token>}"
    printf '%s\n' "$tail_text"
}

# The relay (relay mode): started once the cleanup trap is armed, so the cleanup stops it; if this runner is killed
# outright (SIGKILL, no cleanup), --with-parent ends it too. It does not inherit the run lock (as the engine does
# not), and -P keeps the caller's cwd off its import path, so it is THIS checkout's rs_client (PYTHONPATH, above).
# Its endpoint file appears once it listens; a relay that cannot start (no interop, its Windows half died) fails the
# run here.
RELAY_PID=""
RELAY_ENDPOINT=""
if [[ "$RS_RPC_TRANSPORT" == relay ]]; then
    _RELAY_EP_FILE="$(mktemp -u /tmp/rs_relay_endpoint.XXXXXX)"
    python3 -P -m rs_client.relay serve --port "$RPC_PORT" --endpoint-file "$_RELAY_EP_FILE" --with-parent \
        > /dev/null {_RS_LOCK_FD}>&- &
    RELAY_PID=$!
    for _ in $(seq 1 100); do
        [[ -s "$_RELAY_EP_FILE" ]] && break
        kill -0 "$RELAY_PID" 2>/dev/null || break
        sleep 0.1
    done
    RELAY_ENDPOINT="$(cat "$_RELAY_EP_FILE" 2>/dev/null)"
    rm -f "$_RELAY_EP_FILE"
    if [[ -z "$RELAY_ENDPOINT" ]]; then
        echo "[run_stage] the RPC relay did not start (rs_client/relay.py; WSL interop and powershell.exe are" \
             "needed). RS_RPC_TRANSPORT=tcp reaches the engine over the network instead." >&2
        exit 1
    fi
    echo "[run_stage] relay: $RELAY_ENDPOINT -> Windows 127.0.0.1:$RPC_PORT"
fi

UE_HOST=""
_DEADLINE=$(( SECONDS + RS_RPC_WAIT_S ))
_LISTEN_SEEN=""                     # SECONDS when the port was first seen LISTENING on Windows
while (( SECONDS < _DEADLINE )); do
    if ! kill -0 "$UE_PID" 2>/dev/null; then
        echo "[run_stage] the engine EXITED before RPC came up — its log: $UE_LOG (last 60 lines):" >&2
        _rs_log_tail >&2
        exit 1
    fi
    if [[ "$RS_RPC_TRANSPORT" == relay ]]; then
        if ! kill -0 "$RELAY_PID" 2>/dev/null; then
            echo "[run_stage] the RPC relay EXITED before RPC came up (its Windows half ended)." >&2
            exit 1
        fi
        # Any HTTP answer from the engine, a refusal included, means it is up; the relay's own 502 means not yet.
        if _RELAY_WHY="$(python3 -P -m rs_client.relay probe "$RELAY_ENDPOINT" --timeout 5)"; then
            UE_HOST="${RELAY_ENDPOINT%:*}"
            break
        fi
        sleep "$RS_RPC_POLL_S"
        continue
    fi
    for ip in $IPS; do
        if timeout 1 bash -c "echo > /dev/tcp/$ip/$RPC_PORT" 2>/dev/null; then
            UE_HOST="$ip"
            break 2
        fi
    done
    # Listening on Windows but unreachable from WSL is a bind or firewall fault, not a slow boot: fail
    # fast. Triage: the ue-windows-wsl skill, "WSL→Windows networking" (REFERENCE.md#networking) — bound to
    # 127.0.0.1 is the bind (the -ini override above did not take); bound to 0.0.0.0 is the firewall on the
    # WSL vNIC (scripts/enable_wsl_rpc.ps1, elevated) or a VPN filter.
    # Only a listener new since the launch can be this run's engine (_PRE_LAUNCH_PIDS).
    _owner="$(rs_rpc_port_owner "$RPC_PORT" | while read -r _ _p _rest; do
                  [[ "$_PRE_LAUNCH_PIDS " == *" $_p "* ]] || echo "pid $_p $_rest"; done)"
    if [[ -n "$_owner" ]]; then
        [[ -n "$_LISTEN_SEEN" ]] || _LISTEN_SEEN=$SECONDS
        if (( SECONDS - _LISTEN_SEEN > RS_RPC_UNREACHABLE_S )); then
            _rs_learn_engine_pid; _learned=$?
            echo "[run_stage] RPC port $RPC_PORT is LISTENING on Windows ($(echo $_owner)) but unreachable from" \
                 "WSL at $(echo $IPS) for over ${RS_RPC_UNREACHABLE_S}s: a bind or firewall fault, not a slow boot." >&2
            echo "[run_stage] Triage (ue-windows-wsl skill, REFERENCE.md#networking): netstat.exe -ano | grep" \
                 ":$RPC_PORT — 127.0.0.1 = the bind; 0.0.0.0 = the firewall (scripts/enable_wsl_rpc.ps1) or a VPN." >&2
            _rs_public_ignores_local_rules && echo "[run_stage] This machine's group policy ignores locally added" \
                 "firewall rules on the Public profile (AllowLocalFirewallRules=False), where WSL's adapter falls, so" \
                 "scripts/enable_wsl_rpc.ps1's rule cannot fix this. What works: a program rule for the engine on the" \
                 "Domain profile, reached over the VPN IP; run enable_wsl_rpc.ps1 to print it." >&2
            (( _learned == 0 )) || echo "[run_stage] No listener is provably this run's engine (above): if another" \
                 "process holds the port, this run's engine could not bind it. Close that process and rerun." >&2
            exit 1
        fi
    fi
    sleep "$RS_RPC_POLL_S"
done

if [[ -z "$UE_HOST" ]]; then
    [[ "$RS_RPC_TRANSPORT" == relay ]] && echo "[run_stage] the relay's last answer: ${_RELAY_WHY:-none}" >&2
    echo "[run_stage] RPC did not come up within ${RS_RPC_WAIT_S}s — last 60 lines of UE log ($UE_LOG):" >&2
    _rs_log_tail >&2
    exit 1
fi
_rs_mark _RS_T_RPC
# The address a client uses: the relay's in relay mode, the engine's in tcp mode.
if [[ "$RS_RPC_TRANSPORT" == relay ]]; then RPC_ENDPOINT="$RELAY_ENDPOINT"; else RPC_ENDPOINT="${UE_HOST}:${RPC_PORT}"; fi
echo "[run_stage] RPC up at $RPC_ENDPOINT $_RS_STAMP"
# The engine's Windows PID, from the port's listeners: the one Windows process the cleanup may kill. The port
# was free before the launch (Step 1b), but anything may have started listening since — another user's engine,
# a foreign server on loopback — so a listener is taken only when its command line carries this run's token.
# In relay mode that is also the proof that the relay reached THIS run's engine: it posts to Windows 127.0.0.1, where
# an editor of this project opened during the boot binds first (the project config: loopback, no token), and the
# test would drive that editor's world. tcp mode could never reach such a loopback editor (testbed review, 2026-11-06).
if ! _rs_learn_engine_pid && [[ "$RS_RPC_TRANSPORT" == relay ]]; then
    echo "[run_stage] REFUSING: the engine answering on Windows 127.0.0.1:$RPC_PORT is not provably this run's (no" \
         "new listener carries its token): another engine holds the port. Close it and rerun." >&2
    exit 1
fi

# --------------------------------------------------------------------------
# Step 4: run the test
# --------------------------------------------------------------------------
export RS_RPC_HOST="$RPC_ENDPOINT"
# The stage client's endpoint (rs_client core.default_endpoint, a stage harness's --endpoint default) is RS_ENDPOINT,
# read verbatim; without it, port 8991. Verify scripts read RS_RPC_HOST above. Set unconditionally: a caller's
# RS_ENDPOINT names another server.
export RS_ENDPOINT="$RPC_ENDPOINT"
# The engine's log of THIS run, for a script that records what rendered its output (the engine
# build, the GPU and its driver are stated there: golden_output.py generated.render).
export RS_UE_LOG="$UE_LOG"
_rs_mark _RS_T_TEST
if [[ -n "$VERIFY_SCRIPT" ]]; then
    echo "[run_stage] running verify: $VERIFY_SCRIPT $_RS_STAMP"
    python3 "$VERIFY_SCRIPT" "${EXTRA_ARGS[@]}"
else
    echo "[run_stage] running test: $STAGE_DIR/test.py $_RS_STAMP"
    cd "$STAGE_DIR" && python3 test.py "${EXTRA_ARGS[@]}"
fi
TEST_RC=$?
_rs_mark _RS_T_TESTED

echo "[run_stage] test exited with rc=$TEST_RC $_RS_STAMP"
echo "[run_stage] UE engine log (full, this run) saved at: $UE_LOG"
if [[ -n "$PACKAGED_LOG" ]]; then
    echo "[run_stage] packaged build's own log (next run overwrites it): $PACKAGED_LOG"
fi
exit $TEST_RC
