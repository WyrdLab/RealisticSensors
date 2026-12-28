# ue_engine_pin.sh — the ONE engine the headless runner launches, and the check that it is that one.
# Sourced by run_stage_headless.sh (and by tests/test_engine_pin.py); defines variables and
# functions only, runs nothing.
#
# Why a refusal and not a warning: a BuildId mismatch between the engine and the binaries the
# project was built with silently SKIPS the plugin modules ("Incompatible or missing module:
# RealisticSensors") and the engine exits before the RPC binds — a hang in the RPC poll, not an
# error (hit 2026-06-20; on 2026-09-01 an unset UE_EXE cost a 10-minute hang). The runner used to
# default to UE 5.7 when UE_EXE was unset.
#
# The launcher moves a binary engine between patch releases unannounced (5.8.1 -> 5.8.2 between
# 2026-09-02 and 09-08), so the version is read from the engine's own
# Engine/Build/Build.version at every run, never assumed from the install folder's name.

# Major.Minor the runner accepts without an override.
RS_UE_EXPECTED="5.9"
# The editor of the engine under UE_ROOT (the engine's WSL path; the caller's environment names it). Empty when
# UE_ROOT is unset: the runner then refuses unless UE_EXE is given. Overridable from the environment so a
# TEST HARNESS can point the default at a fake: a test whose case falls through to the default (a runner
# older than the case it tests, or a refusal that did not fire) must never launch a REAL editor — one
# did, and orphaned it. tests/conftest.py always sets it.
RS_UE_DEFAULT_EXE="${RS_UE_DEFAULT_EXE:-${UE_ROOT:+$UE_ROOT/Engine/Binaries/Win64/UnrealEditor.exe}}"

# rs_engine_root <engine exe>: the engine root (the folder holding Engine/), or return 1 when the
# path is not an engine binary under <root>/Engine/Binaries/ (a wrapper script, say).
rs_engine_root() {
    local exe="$1"
    case "$exe" in
        */Engine/Binaries/*) printf '%s\n' "${exe%%/Engine/Binaries/*}" ;;
        *) return 1 ;;
    esac
}

# rs_check_engine <engine exe>: print the engine path and its Build.version, then
#   return 0 when Major.Minor is RS_UE_EXPECTED, or equals RS_UE_VERSION_OVERRIDE (an explicit
#            "I mean this other engine", e.g. RS_UE_VERSION_OVERRIDE=5.7 for a 5.7 consumer);
#   return 1 when it is another version and no matching override is set;
#   return 2 when the version cannot be read (not an engine binary, no Build.version).
rs_check_engine() {
    local exe="$1" root bv parsed maj min pat cl
    echo "[run_stage] engine: $exe"
    if ! root="$(rs_engine_root "$exe")"; then
        echo "[run_stage] REFUSING: '$exe' is not an engine binary under <root>/Engine/Binaries/, so its" \
             "version cannot be checked. When UE_EXE is a wrapper, set UE_ENGINE_EXE to the engine it launches." >&2
        return 2
    fi
    bv="$root/Engine/Build/Build.version"
    if ! parsed="$(python3 - "$bv" 2>&1 <<'PY'
import json, sys
with open(sys.argv[1], encoding="utf-8-sig") as f:
    v = json.load(f)
print(v["MajorVersion"], v["MinorVersion"], v["PatchVersion"], v.get("Changelist", "?"))
PY
    )"; then
        echo "[run_stage] REFUSING: cannot read the engine version from $bv: $parsed" >&2
        return 2
    fi
    read -r maj min pat cl <<< "$parsed"
    echo "[run_stage] Build.version: $maj.$min.$pat CL $cl ($bv)"
    if [[ "$maj.$min" == "$RS_UE_EXPECTED" ]]; then
        return 0
    fi
    if [[ -n "${RS_UE_VERSION_OVERRIDE:-}" && "${RS_UE_VERSION_OVERRIDE}" == "$maj.$min" ]]; then
        echo "[run_stage] WARNING: engine $maj.$min is not $RS_UE_EXPECTED — running it because" \
             "RS_UE_VERSION_OVERRIDE=$RS_UE_VERSION_OVERRIDE says so" >&2
        return 0
    fi
    echo "[run_stage] REFUSING: engine $maj.$min.$pat is not UE $RS_UE_EXPECTED. The project's binaries are" \
         "built against $RS_UE_EXPECTED, and a mismatched engine silently skips the plugin modules. To run" \
         "this engine anyway, set RS_UE_VERSION_OVERRIDE=$maj.$min." >&2
    return 1
}

# rs_check_build_ids <engine exe> <project root>: the engine's BuildId (UnrealEditor.modules next to
# the exe) must equal the BuildId of every Development editor binary set the project would load —
# the project's own and each plugin's, a plugin being any folder under Plugins/ that holds a .uplugin, at ANY depth
# (Plugins/<Plugin> or nested, Plugins/<Group>/<Plugin>; links are followed; a Content folder is not searched, as in
# Unreal's own discovery, and dot-folders are skipped for cost). Major.Minor alone passes the 5.8.0 SOURCE tree
# (a source-built engine checkout) against binaries built by the 5.8.3 BINARY engine; the BuildId is
# what UE itself compares, and a mismatch is the silent module skip above. Prints each BuildId;
#   return 0 all equal; 1 a mismatch (named); 2 unreadable (no engine .modules, or none in the project).
rs_check_build_ids() {
    local exe="$1" project="$2" out rc
    out="$(python3 - "$(dirname "$exe")/UnrealEditor.modules" "$project" 2>&1 <<'PY'
import json, os, sys
engine_mod, project = sys.argv[1], sys.argv[2]
REL = os.path.join("Binaries", "Win64", "UnrealEditor.modules")
def build_id(path):
    with open(path, encoding="utf-8-sig") as f:
        return str(json.load(f)["BuildId"])
try:
    want = build_id(engine_mod)
except (OSError, ValueError, KeyError) as e:
    print(f"cannot read the engine's BuildId from {engine_mod}: {e}"); sys.exit(2)
print(f"engine BuildId {want} ({engine_mod})")
# Walk Plugins/ down to each .uplugin and no further: a plugin's own tree is huge, and this runs over drvfs. Links are
# followed (an NTFS junction reads as a symlink through /mnt). A Content folder (any case) is not searched, as in
# FPluginManager::FindPluginsInDirectory; dot-folders (.git) are skipped for COST only — Unreal would search them.
# NOTE: no link-cycle guard (a realpath per folder costs seconds over drvfs): two links in one non-plugin folder that
# point back at an ancestor would hang this walk.
# NOTE: the same walk is pkg_plugin_names in the thermal host project's tools/package/package_lib.sh — change the rule in both.
plugin_mods = []
for d, subdirs, files in os.walk(os.path.join(project, "Plugins"), followlinks=True):
    if any(f.endswith(".uplugin") for f in files):
        subdirs[:] = []
        if os.path.isfile(os.path.join(d, REL)):
            plugin_mods.append(os.path.join(d, REL))
    subdirs[:] = [s for s in subdirs if s.lower() != "content" and not s.startswith(".")]
project_mods = [m for m in [os.path.join(project, REL)] if os.path.isfile(m)]
mods = project_mods + sorted(plugin_mods)
if not mods:
    print(f"no Development editor binaries (UnrealEditor.modules) under {project} — build the project first"); sys.exit(2)
bad = []
for m in mods:
    try:
        got = build_id(m)
    except (OSError, ValueError, KeyError) as e:
        got = f"unreadable ({e})"
    if got != want:
        bad.append(f"{os.path.relpath(m, project)}: BuildId {got}")
if bad:
    print(f"BuildId mismatch with the engine ({want}): " + "; ".join(bad)); sys.exit(1)
if project_mods:
    print(f"project + {len(plugin_mods)} plugin binary set(s) match")
else:
    print(f"{len(plugin_mods)} plugin binary set(s) match; the project has no binaries of its own")
PY
    )"; rc=$?
    if [[ $rc -eq 0 ]]; then
        echo "$out" | sed 's/^/[run_stage] /'
        return 0
    fi
    echo "[run_stage] REFUSING: $out. The engine would silently skip the plugin modules it cannot load" \
         "and exit before the RPC binds. Launch the engine these binaries were built with, or rebuild" \
         "the project against this one." >&2
    return "$rc"
}

# rs_check_target_receipts <engine exe> <project root>: WARN (stderr) when the receipt of the target the runner
# LOADS — the Development editor target, Binaries/Win64/<Project>Editor.target, the same scope as rs_check_build_ids;
# <Project> is the .uproject the runner picks — was written by an engine Changelist (JSON Version.Changelist) other
# than the engine's Build.version Changelist. Other receipts (a stale DebugGame one, a game target) are not checked.
# Silent when they match, when the receipt is missing, and when anything is unreadable or malformed. Always returns 0.
# NOTE: a warning, not a refusal, and needed BESIDE rs_check_build_ids: the BuildId UE compares is the engine's
# CompatibleChangelist, which a hotfix keeps (5.8.2 and 5.8.3 are both 55116800), so the BuildId
# check cannot tell binaries compiled against 5.8.2 headers from 5.8.3 ones. Loading them is ABI-safe across a
# hotfix — Epic's contract for CompatibleChangelist — so the receipt check reports provenance only.
rs_check_target_receipts() {
    local exe="$1" project="$2" root
    root="$(rs_engine_root "$exe")" || return 0
    python3 - "$root/Engine/Build/Build.version" "$project" <<'PY' >&2 || true
import glob, json, os, sys
bv, project = sys.argv[1], sys.argv[2]
def version(path):
    with open(path, encoding="utf-8-sig") as f:
        v = json.load(f)
    return v.get("Version", v)
# The runner's pick: <folder>.uproject, else the only .uproject there.
uprojects = glob.glob(os.path.join(glob.escape(project), "*.uproject"))
name = os.path.basename(os.path.normpath(project))
if not os.path.isfile(os.path.join(project, name + ".uproject")) and len(uprojects) == 1:
    name = os.path.splitext(os.path.basename(uprojects[0]))[0]
receipt = os.path.join(project, "Binaries", "Win64", name + "Editor.target")
try:
    want = version(bv)["Changelist"]
    v = version(receipt)
    got, label = v["Changelist"], f"{v['MajorVersion']}.{v['MinorVersion']}.{v['PatchVersion']} CL {v['Changelist']}"
except Exception:   # missing, unreadable or malformed (a top-level list, Version a string): provenance unknown, quiet
    sys.exit(0)
if got != want:
    print(f"[run_stage] WARNING: target receipt {os.path.relpath(receipt, project)} was built by engine {label}, not "
          f"this engine's CL {want}. The BuildId still matches (a hotfix keeps it), so the binaries load; "
          f"rebuild the editor target if its provenance matters.")
PY
    return 0
}

# ---------------------------------------------------------------- packaged builds (RS_PACKAGED_EXE)
# A packaged game is ONE monolithic exe: it cannot mix an engine with foreign plugin binaries, so the
# editor's Build.version/BuildId pin above does not apply. What can still be wrong is WHICH engine built
# it (its version resource) and WHICH source it was built from (the packager's stamp, rs_check_package_stamp).

# The stamp a packager writes beside the staged build (<archive>/Windows/), read by rs_check_package_stamp.
RS_PACKAGE_STAMP="rs_package_stamp.json"

# rs_packaged_binary <exe>: print the game binary to launch, or refuse (return 2). Accepts the real binary
# (<package>/<Project>/Binaries/Win64/<Target>.exe) or the staged bootstrap beside it (<package>/<Name>.exe,
# resolved to <package>/<Name>/Binaries/Win64/<Name>.exe). The bootstrap is never launched: it starts the real
# binary as a CHILD, so the runner's PID and stdout redirection would hold the wrong process. The binary must
# sit in a STAGED build (<Project>/Content/Paks beside Binaries/): UBT's own output exe in the project's
# Binaries/ has no cooked content and would run against whatever it happens to find.
rs_packaged_binary() {
    local exe="$1" dir name bin=""
    if [[ ! -f "$exe" ]]; then
        echo "[run_stage] REFUSING: RS_PACKAGED_EXE '$exe' does not exist." >&2
        return 2
    fi
    case "$exe" in
        */Binaries/Win64/*.exe) bin="$exe" ;;
        *)
            dir="$(dirname "$exe")"; name="$(basename "$exe" .exe)"
            [[ -f "$dir/$name/Binaries/Win64/$name.exe" ]] && bin="$dir/$name/Binaries/Win64/$name.exe"
            ;;
    esac
    if [[ -z "$bin" ]]; then
        echo "[run_stage] REFUSING: '$exe' is neither <Project>/Binaries/Win64/<Target>.exe nor a staged bootstrap" \
             "with $name/Binaries/Win64/$name.exe beside it. Point RS_PACKAGED_EXE at the game binary." >&2
        return 2
    fi
    if [[ ! -d "$(dirname "$bin")/../../Content/Paks" ]]; then
        echo "[run_stage] REFUSING: '$bin' is not in a staged build (no Content/Paks beside its Binaries/) — an" \
             "unstaged UBT output exe has no cooked content. Point RS_PACKAGED_EXE at the ARCHIVED package." >&2
        return 2
    fi
    printf '%s\n' "$bin"
}

# rs_exe_product_version <exe>: print "<Major>.<Minor>.<Build>" from the exe's NUMERIC version resource
# (ProductMajorPart/MinorPart/BuildPart). Not the ProductVersion STRING: a build can replace that with
# BUILD_VERSION text. Empty output when unreadable.
rs_exe_product_version() {
    local win
    win="$(wslpath -w "$1" 2>/dev/null)" || return 1
    powershell.exe -NoProfile -NonInteractive -Command \
        "\$v=(Get-Item -LiteralPath '$win').VersionInfo; '{0}.{1}.{2}' -f \$v.ProductMajorPart,\$v.ProductMinorPart,\$v.ProductBuildPart" \
        2>/dev/null | tr -d '\r' | head -1
}

# rs_check_packaged <game exe>: print the binary and its engine version, then return 0 when Major.Minor is
# RS_UE_EXPECTED (or RS_UE_VERSION_OVERRIDE names it), 1 another version, 2 unreadable.
rs_check_packaged() {
    local exe="$1" ver maj min
    echo "[run_stage] packaged: $exe"
    ver="$(rs_exe_product_version "$exe")"
    if [[ ! "$ver" =~ ^([0-9]+)\.([0-9]+)(\.[0-9]+)?$ || "$ver" == 0.0* ]]; then
        echo "[run_stage] REFUSING: cannot read the engine version of '$exe' (product version '$ver')." >&2
        return 2
    fi
    maj="${BASH_REMATCH[1]}"; min="${BASH_REMATCH[2]}"
    echo "[run_stage] packaged engine version: $ver"
    if [[ "$maj.$min" == "$RS_UE_EXPECTED" ]]; then
        return 0
    fi
    if [[ -n "${RS_UE_VERSION_OVERRIDE:-}" && "${RS_UE_VERSION_OVERRIDE}" == "$maj.$min" ]]; then
        echo "[run_stage] WARNING: packaged build is UE $maj.$min, not $RS_UE_EXPECTED — running it because" \
             "RS_UE_VERSION_OVERRIDE=$RS_UE_VERSION_OVERRIDE says so" >&2
        return 0
    fi
    echo "[run_stage] REFUSING: the packaged build is UE $ver, not UE $RS_UE_EXPECTED. To run it anyway, set" \
         "RS_UE_VERSION_OVERRIDE=$maj.$min." >&2
    return 1
}

# The BUILD INPUTS a package stamp identifies, relative to the project dir and to
# the plugin dir: what a cooked build is made from. A docs, notes or Python edit changes none of them, so it no
# longer fires the stamp-mismatch warning. The project's Plugins/ covers each submodule's POINTER (TempoROS;
# RealisticSensorsROS through RealisticSensorsBridges) and any in-tree plugin; the RS plugin's own contents are
# its own state.
RS_PROJECT_BUILD_INPUTS=(Source Config Content "*.uproject" Plugins)
RS_PLUGIN_BUILD_INPUTS=(Source Shaders Content Config "*.uplugin")

# rs_repo_state <dir> [path...]: print one JSON object for the git checkout holding <dir>, over <path...>
# (relative to <dir>; globs allowed) — or the whole checkout when none are given:
#   {"sha": HEAD (informational), "tree_sha256": sha256 of HEAD's entries for those paths, "dirty": bool,
#    "diff_sha256": sha256 of (git diff HEAD --binary + every untracked file's name and bytes) under those
#    paths} — the diff hash makes two DIRTY trees comparable, not merely "both dirty". A commit that touches
#    none of the paths leaves tree_sha256 unchanged. {"sha": null, ...} when <dir> is not in a git checkout.
rs_repo_state() {
    python3 - "$@" <<'PY'
import glob, hashlib, json, os, subprocess, sys
d, pats = sys.argv[1], sys.argv[2:]
def git(*a, cwd):
    return subprocess.run(["git", "-C", cwd, *a], capture_output=True, check=True).stdout
try:
    # Everything from the checkout's TOP, with top-relative pathspecs: `ls-files --others` is scoped to the
    # cwd, so the same checkout read from a subfolder would otherwise hash differently.
    top = git("rev-parse", "--show-toplevel", cwd=d).decode().strip()
    sha = git("rev-parse", "HEAD", cwd=top).decode().strip()
    base, rtop = os.path.realpath(d), os.path.realpath(top)
    spec = []
    for p in pats:
        hits = sorted(glob.glob(os.path.join(base, p))) or [os.path.join(base, p)]
        spec += [os.path.relpath(h, rtop).replace(os.sep, "/") for h in hits]
    spec = spec or ["."]
    tree = git("ls-tree", "HEAD", "--", *spec, cwd=top)
    # ONE working-tree scan (git status + git diff each cost ~20 s on a UE tree over drvfs). A submodule's own
    # edits are not scanned here (--ignore-submodules=dirty): its pointer is, and the plugin gets its own state.
    diff = git("diff", "HEAD", "--binary", "--ignore-submodules=dirty", "--", *spec, cwd=top)
    h = hashlib.sha256(diff)
    untracked = sorted(p for p in git("ls-files", "--others", "--exclude-standard", "-z", "--", *spec,
                                      cwd=top).decode().split("\0") if p)
    for p in untracked:
        h.update(b"\0untracked\0" + p.encode())
        try:
            with open(os.path.join(top, p), "rb") as f:
                h.update(f.read())
        except OSError:
            pass
    dirty = bool(diff) or bool(untracked)
    print(json.dumps({"sha": sha, "tree_sha256": hashlib.sha256(tree).hexdigest(), "dirty": dirty,
                      "diff_sha256": h.hexdigest() if dirty else None}))
except (OSError, subprocess.CalledProcessError):
    print(json.dumps({"sha": None, "tree_sha256": None, "dirty": None, "diff_sha256": None}))
PY
}

# rs_project_state <project dir> / rs_plugin_state <plugin dir>: rs_repo_state over the build inputs above —
# the ONE definition both the packager's stamp and the runner's check use.
rs_project_state() { rs_repo_state "$1" "${RS_PROJECT_BUILD_INPUTS[@]}"; }
rs_plugin_state() { rs_repo_state "$1" "${RS_PLUGIN_BUILD_INPUTS[@]}"; }

# rs_check_package_stamp <game exe> <project dir> <plugin dir>: print the package's stamp
# (<package>/<Project>/Binaries/Win64/<exe> -> <package>/$RS_PACKAGE_STAMP) and WARN LOUDLY when the build it
# records is not the current checkout's BUILD INPUTS (project or plugin: the inputs' tree at HEAD, the dirty flag,
# or the dirty diff — rs_project_state / rs_plugin_state; the SHA is printed, not compared). Never refuses:
# running an older package on purpose is legitimate; running one BY ACCIDENT and reading it as the current code
# is what this prevents. Returns 0 when it matches, 1 when it warned.
rs_check_package_stamp() {
    local exe="$1" project="$2" plugin="$3" stamp out
    stamp="$(dirname "$exe")/../../../$RS_PACKAGE_STAMP"
    out="$(python3 - "$stamp" "$(rs_project_state "$project")" "$(rs_plugin_state "$plugin")" <<'PY'
import json, os, sys
path, cur_proj, cur_plug = sys.argv[1], json.loads(sys.argv[2]), json.loads(sys.argv[3])
if not os.path.isfile(path):
    print(f"WARN no package stamp at {os.path.normpath(path)} — which source this build came from is UNKNOWN")
    sys.exit(1)
with open(path, encoding="utf-8") as f:
    st = json.load(f)
print(f"INFO package stamp: built {st.get('built_utc')} with UE {st.get('engine_version')}; "
      f"project {st.get('project', {}).get('sha')} dirty={st.get('project', {}).get('dirty')}; "
      f"plugin {st.get('plugin', {}).get('sha')} dirty={st.get('plugin', {}).get('dirty')}")
bad = []
for label, cur in (("project", cur_proj), ("plugin", cur_plug)):
    was = st.get(label, {})
    for key in ("tree_sha256", "dirty", "diff_sha256"):
        if was.get(key) != cur.get(key):
            bad.append(f"{label} {key}: package {was.get(key)} != checkout {cur.get(key)}")
for b in bad:
    print("WARN " + b)
sys.exit(1 if bad else 0)
PY
    )"; local rc=$?
    while IFS= read -r line; do
        case "$line" in
            INFO\ *) echo "[run_stage] ${line#INFO }" ;;
            WARN\ *) echo "[run_stage] WARNING: ${line#WARN }" >&2 ;;
        esac
    done <<< "$out"
    if [[ $rc -ne 0 ]]; then
        echo "[run_stage] WARNING: ============================================================================" >&2
        echo "[run_stage] WARNING: THIS PACKAGE IS NOT THE CURRENT CHECKOUT — its output is not evidence about" >&2
        echo "[run_stage] WARNING: the code you have. Repackage, or say in the record which build this was." >&2
        echo "[run_stage] WARNING: ============================================================================" >&2
        return 1
    fi
    echo "[run_stage] package stamp matches the current checkout"
    return 0
}

# rs_ipconfig_hosts: read `ipconfig.exe` output on stdin and print the address of every "IPv4 Address" line that is
# a private IPv4 address (10/8, 172.16/12, 192.168/16), once each, in order. ONLY those lines, anchored at the line
# start, as rs_client's own discovery reads them (core.py default_endpoint): a "Default Gateway" line is another
# machine, and the runner sends its token to the first candidate that answers (testbed 2.3; 1.5 review F17). An
# address is four dot-separated numbers ending the line or followed by a non-address character ("(Preferred)" in
# /all output), so 110.x or 1192.x inside a longer number is no match. CRLF line ends are ignored.
rs_ipconfig_hosts() {
    tr -d '\r' \
        | sed -nE 's/^[[:space:]]*IPv4[[:alnum:]_. ]*\.[[:space:]]*:[[:space:]]*([0-9]{1,3}(\.[0-9]{1,3}){3})([^0-9.].*)?$/\1/p' \
        | awk -F. '$1 <= 255 && $2 <= 255 && $3 <= 255 && $4 <= 255 &&
                   ($1 == 10 || ($1 == 172 && $2 >= 16 && $2 <= 31) || ($1 == 192 && $2 == 168)) && !seen[$0]++'
}

# rs_port_listeners <port>: print "<pid> <local address>" for every socket LISTENING on <port> (netstat.exe), one
# per line; nothing when none or when netstat.exe is unavailable.
rs_port_listeners() {
    command -v netstat.exe > /dev/null 2>&1 || return 0
    netstat.exe -ano -p TCP 2>/dev/null | tr -d '\r' \
        | awk -v p=":$1" '$4=="LISTENING" && substr($2, length($2)-length(p)+1)==p {print $5, $2}' | sort -u
}

# rs_pid_image <pid>: print the image name of the running Windows process <pid> (tasklist.exe), nothing when no
# such process runs or when tasklist.exe is unavailable. A non-match prints an "INFO: No tasks" line, not a CSV
# row, so only quoted rows are read.
rs_pid_image() {
    command -v tasklist.exe > /dev/null 2>&1 || return 0
    tasklist.exe /FI "PID eq $1" /FO CSV /NH 2>/dev/null | tr -d '\r' \
        | awk -F'","' '/^"/ {sub(/^"/, "", $1); print $1; exit}'
}

# rs_pid_cmdline <pid>: print the command line of the running Windows process <pid> (Win32_Process, through
# powershell.exe), nothing when no such process runs, when its command line is unreadable (another user's process
# without elevation), or when powershell.exe is unavailable.
rs_pid_cmdline() {
    [[ "$1" =~ ^[0-9]+$ ]] || return 0
    command -v powershell.exe > /dev/null 2>&1 || return 0
    powershell.exe -NoProfile -NonInteractive -Command \
        "(Get-CimInstance Win32_Process -Filter 'ProcessId=$1').CommandLine" 2>/dev/null | tr -d '\r'
}

# rs_rpc_port_owner <port>: print "pid <pid> <image> <local address>" for every socket LISTENING on <port>, nothing
# when none or when netstat.exe is unavailable. For messages: which listener is the engine is the runner's call.
rs_rpc_port_owner() {
    local pid addr img
    while read -r pid addr; do
        [[ -n "$pid" ]] || continue
        img="$(rs_pid_image "$pid")"
        echo "pid $pid ${img:-?} $addr"
    done <<< "$(rs_port_listeners "$1")"
}

# rs_image_pids <image>: print the Windows PIDs of every running process named <image> (tasklist.exe, one per
# line), nothing when none or when tasklist.exe is unavailable. A non-match prints an "INFO: No tasks" line, not a
# CSV row, so only quoted rows are read.
rs_image_pids() {
    command -v tasklist.exe > /dev/null 2>&1 || return 0
    tasklist.exe /FI "IMAGENAME eq $1" /FO CSV /NH 2>/dev/null | tr -d '\r' \
        | awk -F'","' '/^"/ {print $2}'
}

# rs_rpc_port_busy <port> <ip...>: return 0 (busy) and say who, when anything ANSWERS on <port> at any of the
# addresses or a Windows process LISTENS on it; 1 when free. A leftover UE — an editor, or any other build's
# packaged game — would otherwise answer the new run's RPC poll, and its output would be recorded as the new run's
# evidence.
rs_rpc_port_busy() {
    local port="$1" ip owner answered=""
    shift
    for ip in "$@"; do
        if timeout 1 bash -c "echo > /dev/tcp/$ip/$port" 2>/dev/null; then
            answered="$ip"
            break
        fi
    done
    owner="$(rs_rpc_port_owner "$port")"
    if [[ -z "$answered" && -z "$owner" ]]; then
        return 1
    fi
    echo "[run_stage] RPC port $port is TAKEN${answered:+ (answers at $answered)}${owner:+; listener: $(echo $owner)}" >&2
    return 0
}
