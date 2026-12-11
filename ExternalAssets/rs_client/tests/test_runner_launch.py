"""What ``run_stage_headless.sh`` actually LAUNCHES, and what it refuses to launch next to (found in review; added 2026-09-29).

The runner is driven end to end over a FAKE engine: the "exe" is a shell script that records its argv and then
listens on 127.0.0.1 at the port its HttpPort -ini argument names until the verify script tells it to stop, so the
runner's own poll, verify and cleanup all run for real. Each case has its own RPC port, picked free by the OS
(RS_RPC_PORT), polls every 0.1 s (RS_RPC_POLL_S) and checks its cleanup every 0.05 s (RS_CLEANUP_POLL_S).

The runner runs from a COPY: a tiny project in the test's temp folder (a .uproject, an UnrealEditor.modules with a
BuildId, a plugin, a stage folder, one git commit) with the two runner scripts copied to their real place inside it.
The runner finds its project from its own location, so its real logic runs on a small tree instead of scanning the
real testbed over drvfs (131 s for this file before; 2.1b A2).

``cmd.exe`` / ``netstat.exe`` / ``tasklist.exe`` / ``taskkill.exe`` / ``powershell.exe`` are shims first on PATH: no
Windows process is killed, queried or launched (another session may have a real engine running).
``UE_RPC_HOST=127.0.0.1`` keeps the poll off the real Windows host, and ``RS_RUN_LOCK`` points the run lock into the
test's own folder. The netstat and tasklist shims can show a process only once the fake engine has started, which is
how a test gives "the engine" a Windows PID; or only from the runner's second netstat call on (after its port check,
before its launch), which is how a test starts a foreign process inside that window; and a taskkill ends the shim's
process. The powershell shim answers a Win32_Process query with the command line a test gave that PID (an engine
of THIS run carries its token, ``_ours``; an owner's editor does not, ``OWNER_CMDLINE``; none given = unreadable), in
the same visibility phases, and logs each PID it was asked about; any other query gets the version "5.8.2". ``kill`` is
a bash builtin, so the runner's kill of its WSL launch process is seen by its effect: the fake
engine (whose PID it writes to $FAKE_PID) is gone.

Covered: the packaged launch line (no .uproject, no -game, the token and bind -ini overrides present), direct and
through a WRAPPER UE_EXE (the wrapper gets the same args and UE_ENGINE_EXE = the packaged binary); the editor launch
line (a golden list, the same two overrides); UE_EXTRA_ARGS appended to both launch lines and echoed in the header;
the refusal (exit 3) when an editor, a -Cmd editor or the packaged image is already running, or another run holds the
lock; cleanup killing only the engine's own Windows PID (the one new engine-image listener whose command line carries
this run's token, wherever it listens; none for an owner's loopback editor without the token, for two tokened
listeners, for an unreadable command line, or when the only listener was there before the launch; not when the PID
now runs another image or no longer carries the token), always ending the WSL launch process, on a normal exit and on
TERM, and never by image name; with no PID learned, a tokened engine that survives the WSL kill named STILL RUNNING and
ended by PID; the port wait's deadline, its fast fail on a dead engine and on a port listening but unreachable
(naming a group policy that ignores local firewall rules, when the machine has one); the port guard refusing — in both
modes — when something already answers or listens on the RPC port; the package-stamp warning when the package is not
this checkout; the default port (the project's configured HttpPort, else 8991; RS_RPC_PORT overrides it; a bad one
refused); the phase times on the four phase lines and the one timing summary (``na`` when a span's start or end mark was
never reached, or the span is negative).
"""
from __future__ import annotations

import calendar
import json
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import textwrap
import threading
import time

import pytest

SCRIPTS = pathlib.Path(__file__).resolve().parents[1] / "scripts"
RUNNER = SCRIPTS / "run_stage_headless.sh"
PIN = SCRIPTS / "ue_engine_pin.sh"
BUILD_ID = "rs-test-build-id"                       # the copied project's (and its fake engines') BuildId
PROJECT: pathlib.Path                               # the copied project (_project_copy)
PLUGIN: pathlib.Path                                # its RealisticSensors plugin
PORT: int                                           # this case's RPC port (_rpc_port)
TOKEN = "rsrun-test-token"
STAGE = "S00_Static"
BOOT_MAP = "/Game/Maps/Showcase"                     # the runner has no default boot map: every case passes one
INI = f"-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:ApiToken={TOKEN}"
BIND = "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:HttpBindAddress=any"


def _port_ini():
    """The -ini override that tells the engine this case's RPC port."""
    return f"-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:HttpPort={PORT}"


def _root_ini(saved):
    """The -ini ArrayAdd that gives the engine the run's output root: ``saved``, the engine's Saved/ folder, as Windows
    spells it (testbed 2.3)."""
    win = subprocess.run(["wslpath", "-w", str(saved)], capture_output=True, text=True, check=True).stdout.strip()
    return f"-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:+OutputRoots={win}"


pytestmark = [
    pytest.mark.skipif(shutil.which("bash") is None or shutil.which("wslpath") is None,
                       reason="needs bash + WSL (the runner is a WSL->Windows script)"),
    pytest.mark.skipif(shutil.which("git") is None, reason="the copied project is a git checkout"),
]

FAKE_BODY = textwrap.dedent("""\
    #!/usr/bin/env bash
    # A fake UE: record argv (one per line) and its PID, then answer on the RPC port until the verify script says stop.
    printf '%s\\n' "$@" > "$FAKE_ARGS"
    echo $$ > "$FAKE_PID"
    exec {py} - "$@" <<'PY'
    import os, socket, sys, time
    # The port the runner told it (a real engine reads the same -ini override); none given = a crash on boot.
    port = int(next(a.rsplit("=", 1)[1] for a in sys.argv[1:] if ":HttpPort=" in a))
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port)); s.listen(8); s.settimeout(0.2)
    end = time.time() + {life}
    while time.time() < end and ({stubborn} or not os.path.exists(os.environ["FAKE_STOP"])):
        try:
            s.accept()[0].close()
        except OSError:
            pass
    PY
    """)
# A fake UE that answers until told to stop; and one that ignores the stop file, so only a kill ends it within 60 s.
FAKE_EXE = FAKE_BODY.format(py=sys.executable, life=30, stubborn=False)
STUBBORN_EXE = FAKE_BODY.format(py=sys.executable, life=60, stubborn=True)

# A fake UE that answers HTTP on the RPC port, as a real one does (the relay needs an HTTP answer, where the tcp poll
# needs only a connection): each request's headers go, one JSON line each, to $FAKE_HTTP_LOG.
HTTP_EXE = textwrap.dedent("""\
    #!/usr/bin/env bash
    printf '%s\\n' "$@" > "$FAKE_ARGS"
    echo $$ > "$FAKE_PID"
    exec {py} - "$@" <<'PY'
    import http.server, json, os, sys, threading, time
    port = int(next(a.rsplit("=", 1)[1] for a in sys.argv[1:] if ":HttpPort=" in a))
    class H(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            self.rfile.read(int(self.headers.get("Content-Length") or 0))
            with open(os.environ["FAKE_HTTP_LOG"], "a") as f:
                f.write(json.dumps(dict(self.headers.items())) + "\\n")
            out = b'{{"jsonrpc": "2.0", "id": 1, "result": {{"recording": false}}}}'
            self.send_response(200); self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out))); self.end_headers(); self.wfile.write(out)
        def log_message(self, *a): pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    end = time.time() + 30
    while time.time() < end and not os.path.exists(os.environ["FAKE_STOP"]):
        time.sleep(0.05)
    PY
    """).format(py=sys.executable)
FAKE_RELAY = pathlib.Path(__file__).with_name("fake_windows_relay.py")
RS_CLIENT_ROOT = pathlib.Path(__file__).resolve().parents[1]

# A fake UE that dies at once (a crash on boot), and one that lives but never opens the RPC port (a hung boot).
DEAD_EXE = "#!/usr/bin/env bash\nprintf '%s\\n' \"$@\" > \"$FAKE_ARGS\"\necho 'fake engine: crashed on boot'\nexit 1\n"
SILENT_EXE = textwrap.dedent("""\
    #!/usr/bin/env bash
    printf '%s\\n' "$@" > "$FAKE_ARGS"
    for _ in $(seq 1 300); do [[ -e "$FAKE_STOP" ]] && exit 0; sleep 0.1; done
    """)

# Two fakes that write their command line into the log as a real engine does ("Command Line: ...", the token in it),
# then crash on boot, or hang without opening the RPC port: the runner then prints the log's tail.
DEAD_TOKEN_EXE = ("#!/usr/bin/env bash\nprintf '%s\\n' \"$@\" > \"$FAKE_ARGS\"\n"
                  "echo \"LogInit: Command Line: $*\"\necho 'fake engine: crashed on boot'\nexit 1\n")
SILENT_TOKEN_EXE = ("#!/usr/bin/env bash\nprintf '%s\\n' \"$@\" > \"$FAKE_ARGS\"\necho \"LogInit: Command Line: $*\"\n"
                    "for _ in $(seq 1 300); do [[ -e \"$FAKE_STOP\" ]] && exit 0; sleep 0.1; done\n")

VERIFY = "import os, pathlib; pathlib.Path(os.environ['FAKE_STOP']).touch(); print('fake verify PASSED')\n"


@pytest.fixture(autouse=True)
def _rpc_port(monkeypatch):
    """This case's own RPC port, picked free by the OS: no case waits for another's fake engine to let go of it,
    and a real run on 8991 beside the suite is never in the way."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    monkeypatch.setitem(globals(), "PORT", port)


def _git(d, *args):
    subprocess.run(["git", "-C", str(d), "-c", "user.name=rs-test", "-c", "user.email=rs-test@invalid",
                    "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgSign=false", *args],
                   check=True, capture_output=True, timeout=60)


# The copied stage's test.py: what the STAGE CLIENT resolves as its endpoint (rs_client core.default_endpoint, from
# THIS checkout's rs_client: the default of a stage harness's --endpoint, the testbed's StageRunner among them), written
# to $FAKE_ENDPOINT; then it stops the fake engine as the verify script does.
STAGE_TEST = textwrap.dedent("""\
    import os, pathlib, sys
    sys.path.insert(0, os.environ["RS_TEST_CLIENT_ROOT"])
    from rs_client.core import default_endpoint
    pathlib.Path(os.environ["FAKE_ENDPOINT"]).write_text(default_endpoint())
    if "FAKE_STAGES_DIR" in os.environ:
        pathlib.Path(os.environ["FAKE_STAGES_DIR"]).write_text(os.environ.get("RS_STAGES_DIR", "(unset)"))
    pathlib.Path(os.environ["FAKE_STOP"]).touch()
    """)


def _build_project(parent, engine_ini=None):
    """A tiny project for the runner to run in, under ``parent``: the shape it looks for (``<folder>.uproject``, the
    project's and the plugin's UnrealEditor.modules with BUILD_ID; a stages folder OUTSIDE the plugin, as the testbed's
    is, with the stage's test.py) with the two runner scripts copied to their real place, committed once so the
    package-stamp scan has a checkout to read. Binaries are
    ignored, as in a real one. ``engine_ini``: the text of its Config/DefaultEngine.ini (none by default). Returns
    (project, plugin)."""
    project = parent / "RsTestbed"
    plugin = project / "Plugins" / "RealisticSensors"
    scripts = plugin / "ExternalAssets" / "rs_client" / "scripts"
    scripts.mkdir(parents=True)
    for script in (RUNNER, PIN):
        shutil.copy2(script, scripts / script.name)
    (project / "RsTestbed.uproject").write_text(json.dumps({"FileVersion": 3, "EngineAssociation": "5.8"}))
    (project / ".gitignore").write_text("Binaries/\n")
    (plugin / "RealisticSensors.uplugin").write_text(json.dumps({"FileVersion": 3}))
    (plugin / "Source").mkdir()
    (plugin / "Source" / "RealisticSensors.Build.cs").write_text("// a build input, so the plugin state covers one\n")
    stage = project / "stages" / STAGE
    stage.mkdir(parents=True)
    (stage / "stage.json").write_text("{}\n")
    (stage / "test.py").write_text(STAGE_TEST)
    if engine_ini is not None:
        (project / "Config").mkdir()
        (project / "Config" / "DefaultEngine.ini").write_bytes(engine_ini.encode())
    for d in (project, plugin):
        mods = d / "Binaries" / "Win64" / "UnrealEditor.modules"
        mods.parent.mkdir(parents=True)
        mods.write_text(json.dumps({"BuildId": BUILD_ID, "Modules": {}}))
    _git(project, "init", "-q")
    _git(project, "add", "-A")
    _git(project, "commit", "-q", "-m", "the copied project")
    return project, plugin


@pytest.fixture(scope="module", autouse=True)
def _project_copy(tmp_path_factory):
    """The copied project every case runs in (_build_project); its tree never changes, so its stamp is computed once."""
    project, plugin = _build_project(tmp_path_factory.mktemp("tree"))
    with pytest.MonkeyPatch.context() as mp:
        mp.setitem(globals(), "PROJECT", project)
        mp.setitem(globals(), "PLUGIN", plugin)
        yield


def _write_exe(path, body=FAKE_EXE):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(body)
    path.chmod(0o755)


# When a shim row is visible: `always`; `after` the fake engine has started ($FAKE_ARGS exists); `snap` from the
# runner's second netstat call on (its port check is the first, its pre-launch record the second); `running` after the
# start until the verify script has run ($FAKE_STOP exists); `stopped` once it has.
VISIBLE = """\
visible() {
    case "$1" in
        after) [ -f "$FAKE_ARGS" ] ;;
        snap) [ "$(cat "$FAKE_NETSTAT_CALLS" 2>/dev/null || echo 0)" -ge 2 ] ;;
        running) [ -f "$FAKE_ARGS" ] && [ ! -f "$FAKE_STOP" ] ;;
        stopped) [ -f "$FAKE_STOP" ] ;;
        *) true ;;
    esac
}
"""

# tasklist.exe: answers `/FI "PID eq N"` and `/FI "IMAGENAME eq X"` from a table of `image,pid,when` rows (`when`:
# VISIBLE above), in the real CSV /NH form with CRLF line ends, and with the real "INFO: No tasks" line when nothing
# matches. taskkill.exe removes a PID's rows: the process is gone.
TASKLIST_SHIM = VISIBLE + """\
filter=""
while [ $# -gt 0 ]; do [ "$1" = "/FI" ] && filter="$2"; shift; done
set -- $filter
key="$1"; val="$3"; n=0
while IFS=, read -r img pid when; do
    [ -n "$img" ] || continue
    visible "$when" || continue
    case "$key" in
        PID) [ "$pid" = "$val" ] || continue ;;
        IMAGENAME) [ "$(printf %s "$img" | tr A-Z a-z)" = "$(printf %s "$val" | tr A-Z a-z)" ] || continue ;;
    esac
    printf '"%s","%s","Console","1","100 K"\\r\\n' "$img" "$pid"; n=1
done < "{tasks}"
[ $n = 1 ] || printf 'INFO: No tasks are running which match the specified criteria.\\r\\n'
"""


# netstat.exe: counts its calls ($FAKE_NETSTAT_CALLS) and prints the rows visible now.
NETSTAT_SHIM = VISIBLE + """\
echo $(( $(cat "$FAKE_NETSTAT_CALLS" 2>/dev/null || echo 0) + 1 )) > "$FAKE_NETSTAT_CALLS"
while IFS='|' read -r when line; do
    [ -n "$line" ] && visible "$when" && printf '%s\\r\\n' "$line"
done < "{rows}"
exit 0
"""


# powershell.exe: a Win32_Process query (rs_pid_cmdline) logs its PID ($FAKE_PS_QUERIES) and prints the command line of
# the visible `pid|when|cmdline` rows for that PID, nothing when none; the Public profile's AllowLocalFirewallRules
# query (_rs_public_ignores_local_rules) prints $FAKE_PUBLIC_ALLOW_LOCAL (default True), CRLF-ended as PowerShell does;
# an -EncodedCommand call (the relay's Windows half, rs_client/relay.py) runs tests/fake_windows_relay.py; any other
# query (rs_exe_product_version) "5.8.2".
POWERSHELL_SHIM = VISIBLE + """\
case "$*" in
    *-EncodedCommand*) exec "{py}" "{fake_relay}" "$@" ;;
    *AllowLocalFirewallRules*) printf '%s\\r\\n' "${FAKE_PUBLIC_ALLOW_LOCAL:-True}"; exit 0 ;;
    *Win32_Process*) ;;
    *) echo 5.8.2; exit 0 ;;
esac
pid="$(printf '%s' "$*" | sed -n 's/.*ProcessId=\\([0-9]*\\).*/\\1/p')"
echo "$pid" >> "$FAKE_PS_QUERIES"
while IFS='|' read -r p when line; do
    [ "$p" = "$pid" ] && visible "$when" && printf '%s\\r\\n' "$line"
done < "{cmdlines}"
exit 0
"""


def _ours(pid, when="always"):
    """A cmdlines row: <pid> is THIS run's engine — its command line carries the run's token (as a real one does,
    unquoted: measured on a WSL-launched process 2026-10-22)."""
    return (f"{pid}|{when}|C:\\UE_5.8\\Engine\\Binaries\\Win64\\UnrealEditor.exe D:\\P\\P.uproject {BOOT_MAP} -game "
            f"{INI} {BIND}")


OWNER_CMDLINE = ("C:\\UE_5.8\\Engine\\Binaries\\Win64\\UnrealEditor.exe "
                 "D:\\Projects\\RealisticSensorsTestbed\\RealisticSensorsTestbed.uproject")


def _owner(pid, when="always"):
    """A cmdlines row: <pid> is the owner's own editor of this project — no token on its command line."""
    return f"{pid}|{when}|{OWNER_CMDLINE}"


def _shims(tmp_path, netstat_lines="", netstat_after_launch="", tasks="Leftover.exe,4242,always",
           netstat_before_launch="", cmdlines=""):
    d = tmp_path / "shim"
    d.mkdir()
    marker = tmp_path / "kills"                      # every cmd.exe and taskkill.exe call, one line each
    tasks_file = tmp_path / "tasks"
    tasks_file.write_text(tasks + "\n")
    rows = [f"{when}|{line}" for when, lines in (("always", netstat_lines), ("snap", netstat_before_launch),
                                                 ("after", netstat_after_launch))
            for line in lines.splitlines() if line.strip()]
    (tmp_path / "netstat_rows").write_text("".join(r + "\n" for r in rows))
    (tmp_path / "cmdlines").write_text("".join(r + "\n" for r in cmdlines.splitlines() if r.strip()))
    for name, body in {
        "cmd.exe": f'echo "cmd.exe $*" >> "{marker}"\nexit 0',
        "taskkill.exe": (f'echo "taskkill.exe $*" >> "{marker}"\n'
                         f'while [ $# -gt 0 ]; do [ "$1" = "/PID" ] && sed -i "/^[^,]*,$2,/d" "{tasks_file}"; shift; done\n'
                         'exit 0'),
        "netstat.exe": NETSTAT_SHIM.replace("{rows}", str(tmp_path / "netstat_rows")),
        "tasklist.exe": TASKLIST_SHIM.replace("{tasks}", str(tasks_file)),
        "powershell.exe": POWERSHELL_SHIM.replace("{cmdlines}", str(tmp_path / "cmdlines"))
                                         .replace("{py}", sys.executable).replace("{fake_relay}", str(FAKE_RELAY)),
    }.items():
        p = d / name
        p.write_text(f"#!/bin/sh\n{body}\n")
        p.chmod(0o755)
    return d, marker


def _run(tmp_path, env_extra, netstat_lines="", netstat_after_launch="", tasks="Leftover.exe,4242,always",
         netstat_before_launch="", verify_body=VERIFY, cmdlines="", stage_test=False, verify_stage=STAGE, cwd=None):
    """Run the copy's runner over the fakes: ``--verify`` a script (``verify_body``) with ``verify_stage`` as its log
    name (None: no stage named), or, with ``stage_test``, the copied stage's own test.py (STAGE_TEST), found through
    RS_STAGES_DIR. BOOT_MAP is set, as every caller must. A None in ``env_extra`` unsets that variable (RS_RPC_PORT:
    None runs on the port the runner picks itself; BOOT_MAP or RS_STAGES_DIR: None leaves it out). ``cwd``: where the
    runner is started (default: this process's)."""
    shim, marker = _shims(tmp_path, netstat_lines, netstat_after_launch, tasks, netstat_before_launch, cmdlines)
    verify = tmp_path / "verify.py"
    verify.write_text(verify_body)
    env = {k: v for k, v in os.environ.items()
           if k not in ("UE_EXE", "UE_ENGINE_EXE", "RS_UE_VERSION_OVERRIDE", "RS_PACKAGED_EXE", "BOOT_MAP", "RS_STAGES_DIR",
                        "UE_EXEC_CMDS", "UE_EXTRA_ARGS", "RS_RPC_WAIT_S", "RS_RPC_UNREACHABLE_S",
                        "RS_CLEANUP_WAIT_S", "RS_RPC_PORT", "RS_RPC_POLL_S", "RS_CLEANUP_POLL_S", "RS_ENDPOINT",
                        "RS_RPC_TRANSPORT")}
    env.update({"PATH": f"{shim}{os.pathsep}{env.get('PATH', '')}", "UE_RPC_HOST": "127.0.0.1",
                "RS_API_TOKEN": TOKEN, "FAKE_ARGS": str(tmp_path / "args"), "FAKE_STOP": str(tmp_path / "stop"),
                "FAKE_PID": str(tmp_path / "engine.pid"), "FAKE_NETSTAT_CALLS": str(tmp_path / "netstat_calls"),
                "FAKE_PS_QUERIES": str(tmp_path / "ps_queries"),
                "RS_RUN_LOCK": str(tmp_path / "run.lock"), "RS_RPC_PORT": str(PORT), "RS_RPC_POLL_S": "0.1",
                "RS_CLEANUP_POLL_S": "0.05", "BOOT_MAP": BOOT_MAP})
    if stage_test:
        env["RS_STAGES_DIR"] = str(PROJECT / "stages")
    env.update(env_extra)
    env = {k: v for k, v in env.items() if v is not None}
    runner = PLUGIN / RUNNER.relative_to(SCRIPTS.parents[2])         # the copy's runner, at its real place
    argv = [STAGE] if stage_test else ["--verify", str(verify), *([verify_stage] if verify_stage else [])]
    r = subprocess.run(["bash", str(runner), *argv], capture_output=True, text=True, env=env, timeout=120, cwd=cwd)
    (tmp_path / "stop").touch()            # whatever happened, release a still-listening fake exe
    # Whatever the case, what the runner launched is one of THIS test's fakes, never a real engine.
    for line in r.stdout.splitlines():
        if "launching UE:" in line:
            assert str(tmp_path) in line, f"the runner launched something outside the test's fakes: {line}"
    args = (tmp_path / "args").read_text().splitlines() if (tmp_path / "args").exists() else None
    return r, args, marker


def _kills(marker):
    return marker.read_text() if marker.exists() else ""


def _queried(tmp_path):
    """The PIDs the runner asked powershell.exe for a command line, one per line."""
    q = tmp_path / "ps_queries"
    return q.read_text().split() if q.exists() else []


def _listening(pid, addr="0.0.0.0"):
    return f"  TCP    {addr}:{PORT}           0.0.0.0:0              LISTENING       {pid}"


def _engine_gone(tmp_path, within=3.0):
    """True once the fake engine's process (its PID in $FAKE_PID) no longer exists."""
    pid = int((tmp_path / "engine.pid").read_text())
    end = time.monotonic() + within
    while time.monotonic() < end:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        time.sleep(0.1)
    return False


def _staged_package(tmp_path, stamp=None):
    win = tmp_path / "pkg" / "Windows"
    exe = win / "Proj" / "Binaries" / "Win64" / "Proj.exe"
    _write_exe(exe)
    (win / "Proj" / "Content" / "Paks").mkdir(parents=True)
    if stamp is not None:
        (win / "rs_package_stamp.json").write_text(json.dumps(stamp))
    return exe


def _repo_state(fn, d):
    out = subprocess.run(["bash", "-c", f'source "{PIN}"; {fn} "$1"', "_", str(d)],
                         capture_output=True, text=True, check=True, timeout=60).stdout
    return json.loads(out)


_STAMP_CACHE: dict = {}


def _current_stamp():
    """The stamp a package built from the copied project would carry (computed once per module: its tree does not
    change)."""
    if _STAMP_CACHE.get("root") != str(PROJECT):
        _STAMP_CACHE.clear()
        _STAMP_CACHE.update({"built_utc": "2026-09-28T00:00:00Z", "engine_version": "5.8.2 CL 56702186",
                             "project": _repo_state("rs_project_state", PROJECT),
                             "plugin": _repo_state("rs_plugin_state", PLUGIN), "root": str(PROJECT)})
    return {k: v for k, v in json.loads(json.dumps(_STAMP_CACHE)).items() if k != "root"}


def _fake_engine(tmp_path):
    """A fake UE 5.8.2 engine tree whose BuildId is the copied project's own, so the editor pin passes."""
    root = tmp_path / "UE_5.8"
    exe = root / "Engine" / "Binaries" / "Win64" / "UnrealEditor.exe"
    _write_exe(exe)
    (exe.parent / "UnrealEditor.modules").write_text(json.dumps({"BuildId": BUILD_ID, "Modules": {}}))
    bv = root / "Engine" / "Build" / "Build.version"
    bv.parent.mkdir(parents=True)
    bv.write_text(json.dumps({"MajorVersion": 5, "MinorVersion": 8, "PatchVersion": 2, "Changelist": 56702186}))
    return exe


# ------------------------------------------------------------------ what is launched

def test_packaged_launch_line(tmp_path):
    exe = _staged_package(tmp_path, stamp=_current_stamp())
    r, args, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)})
    assert r.returncode == 0, r.stdout + r.stderr
    assert args == [BOOT_MAP, "-RenderOffScreen", "-NoSplash", "-NOSOUND", "-stdout", "-FullStdOutLogOutput", INI, BIND,
                    _root_ini(exe.parents[2] / "Saved"), _port_ini()]
    assert not any(a.endswith(".uproject") for a in args) and "-game" not in args
    assert "package stamp matches the current checkout" in r.stdout
    assert "NOT THE CURRENT CHECKOUT" not in r.stderr


WRAPPER = textwrap.dedent("""\
    #!/usr/bin/env bash
    # A fake launch_ue_ros.sh: record what it was told to launch, then launch it with the args plus one of its own.
    printf '%s\\n' "$UE_ENGINE_EXE" > "$FAKE_WRAPPED"
    exec "$UE_ENGINE_EXE" "$@" -wrapper-arg
    """)


def test_packaged_launch_through_a_wrapper(tmp_path):
    """RS_PACKAGED_EXE + a wrapper UE_EXE (such as the thermal host project's tools/dds/launch_ue_ros.sh): the wrapper
    runs with the packaged argv and UE_ENGINE_EXE = the packaged BINARY (the bootstrap resolved), and every packaged-mode
    check and cleanup still keys on that binary, not on the wrapper."""
    exe = _staged_package(tmp_path, stamp=_current_stamp())
    boot = exe.parents[3] / "Proj.exe"                       # the staged bootstrap beside <Project>/
    boot.write_text("")
    wrapper = tmp_path / "launch_ue_ros.sh"
    wrapper.write_text(WRAPPER)
    wrapper.chmod(0o755)
    r, args, marker = _run(tmp_path, {"RS_PACKAGED_EXE": str(boot), "UE_EXE": str(wrapper),
                                      "FAKE_WRAPPED": str(tmp_path / "wrapped")},
                           netstat_after_launch=_listening(5150), tasks="Proj.exe,5150,after", cmdlines=_ours(5150))
    assert r.returncode == 0, r.stdout + r.stderr
    assert f"launching UE: {wrapper}" in r.stdout and "a wrapper" in r.stdout
    assert (tmp_path / "wrapped").read_text().strip() == str(exe)
    assert args == [BOOT_MAP, "-RenderOffScreen", "-NoSplash", "-NOSOUND", "-stdout", "-FullStdOutLogOutput", INI, BIND,
                    _root_ini(exe.parents[2] / "Saved"), _port_ini(), "-wrapper-arg"]
    assert "package stamp matches the current checkout" in r.stdout
    assert f"engine log also at {exe.parents[2]}/Saved/Logs/Proj.log" in r.stdout
    # The cleanup kills the packaged binary's own Windows PID (the port's listener), not the wrapper, not by image.
    assert "engine Windows pid 5150" in r.stdout
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 5150"]


def test_editor_launch_line_is_unchanged(tmp_path):
    """The editor branch's argv, pinned: the packaged mode must not have moved a byte of it. Both branches carry the
    token AND the bind override (the project config binds loopback; WSL2 NAT cannot reach it), and the run's output
    root (testbed 2.3)."""
    uproject = subprocess.run(["wslpath", "-w", str(PROJECT / f"{PROJECT.name}.uproject")],
                              capture_output=True, text=True, check=True).stdout.strip()
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})
    assert r.returncode == 0, r.stdout + r.stderr
    assert args == [uproject, BOOT_MAP, "-game", "-RenderOffScreen", "-NoSplash", "-NOSOUND", "-NoLiveCoding",
                    "-stdout", "-FullStdOutLogOutput", INI, BIND, _root_ini(PROJECT / "Saved"), _port_ini()]


def test_extra_engine_arguments_reach_the_editor_launch_line(tmp_path):
    """UE_EXTRA_ARGS: whitespace-separated words, each one argument, appended to the engine's argv and echoed."""
    uproject = subprocess.run(["wslpath", "-w", str(PROJECT / f"{PROJECT.name}.uproject")],
                              capture_output=True, text=True, check=True).stdout.strip()
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)),
                                 "UE_EXTRA_ARGS": "  -NoTextureStreaming   -ResX=640\n-ResY=480 "})
    assert r.returncode == 0, r.stdout + r.stderr
    assert args == [uproject, BOOT_MAP, "-game", "-RenderOffScreen", "-NoSplash", "-NOSOUND", "-NoLiveCoding",
                    "-stdout", "-FullStdOutLogOutput", INI, BIND, _root_ini(PROJECT / "Saved"), _port_ini(),
                    "-NoTextureStreaming", "-ResX=640",
                    "-ResY=480"]
    assert "[run_stage]   args:     -NoTextureStreaming -ResX=640 -ResY=480" in r.stdout


def test_extra_engine_arguments_reach_the_packaged_launch_line(tmp_path):
    exe = _staged_package(tmp_path, stamp=_current_stamp())
    r, args, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe), "UE_EXTRA_ARGS": "-NoTextureStreaming"})
    assert r.returncode == 0, r.stdout + r.stderr
    assert args == [BOOT_MAP, "-RenderOffScreen", "-NoSplash", "-NOSOUND", "-stdout", "-FullStdOutLogOutput", INI, BIND,
                    _root_ini(exe.parents[2] / "Saved"), _port_ini(), "-NoTextureStreaming"]
    assert "[run_stage]   args:     -NoTextureStreaming" in r.stdout


def test_no_extra_arguments_no_header_line(tmp_path):
    r, _, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "UE_EXTRA_ARGS": ""})
    assert r.returncode == 0, r.stdout + r.stderr
    assert "[run_stage]   args:" not in r.stdout


# ------------------------------------------------------------------ the token, the log, the output root (testbed 2.3)

def test_a_minted_token_is_128_bits_from_urandom(tmp_path):
    """No RS_API_TOKEN: the runner mints 32 lower-case hex characters (128 bits), puts them on the launch line and gives
    the same token to the test (1.5 review F16: it was `rsrun-<pid>-<two $RANDOMs>`, about 30 bits). Two runs mint two
    tokens."""
    tokens = []
    for case in ("one", "two"):
        d = tmp_path / case
        d.mkdir()
        r, args, _ = _run(d, {"UE_EXE": str(_fake_engine(d)), "RS_API_TOKEN": None},
                          verify_body="import os, pathlib; pathlib.Path(os.environ['FAKE_STOP']).touch(); "
                                      "print('token seen by the test: ' + os.environ['RS_API_TOKEN'])\n")
        assert r.returncode == 0, r.stdout + r.stderr
        minted = [a for a in args if a.startswith(INI.split("=")[0] + "=")]
        assert len(minted) == 1, args
        token = minted[0].split("=", 1)[1]
        assert re.fullmatch(r"[0-9a-f]{32}", token), token
        assert f"token seen by the test: {token}" in r.stdout
        tokens.append(token)
    assert tokens[0] != tokens[1]


def test_a_callers_token_is_used_as_it_is(tmp_path):
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})          # _run sets RS_API_TOKEN=TOKEN
    assert r.returncode == 0, r.stdout + r.stderr
    assert INI in args


def test_the_engine_log_is_mode_600(tmp_path):
    """The engine log holds the engine's command line, the token in it: it is created mode 600 before the launch
    writes it (1.5 review F16: the logs were 644, readable by every WSL user)."""
    r, _, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})
    assert r.returncode == 0, r.stdout + r.stderr
    m = re.search(r"^\[run_stage\]   log:      (\S+) \(mode 600\)$", r.stdout, re.M)
    assert m, r.stdout
    log = pathlib.Path(m.group(1))
    try:
        assert log.stat().st_mode & 0o777 == 0o600
    finally:
        log.unlink(missing_ok=True)


def test_the_run_gives_the_engine_its_saved_folder_as_output_root(tmp_path):
    """The engine is told the run's output root (the project's Saved/, where a stage's relative output path lands) with
    an -ini ArrayAdd next to the token, and the header names it."""
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})
    assert r.returncode == 0, r.stdout + r.stderr
    assert _root_ini(PROJECT / "Saved") in args
    assert args.index(_root_ini(PROJECT / "Saved")) == args.index(BIND) + 1
    assert f"[run_stage]   output root: {_root_ini(PROJECT / 'Saved').split('=', 1)[1]}" in r.stdout


# ------------------------------------------------------------------ provenance

def test_a_package_from_another_checkout_warns_loudly(tmp_path):
    stamp = _current_stamp()
    stamp["plugin"] = dict(stamp["plugin"], tree_sha256="0" * 64)
    exe = _staged_package(tmp_path, stamp=stamp)
    r, args, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)})
    assert r.returncode == 0, r.stdout + r.stderr          # a warning, not a refusal
    assert "NOT THE CURRENT CHECKOUT" in r.stderr and "plugin tree_sha256" in r.stderr
    assert args is not None


@pytest.mark.parametrize("wrong_diff", [False, True])
def test_a_dirty_checkout_is_compared_by_its_diff(tmp_path, monkeypatch, wrong_diff):
    """A DIRTY checkout (an uncommitted edit to a tracked build input): its stamp matches only with the same diff hash.
    A package built from another dirty state — same tree, same dirty flag, another diff — warns."""
    project, plugin = _build_project(tmp_path / "dirty")
    (plugin / "Source" / "RealisticSensors.Build.cs").write_text("// an uncommitted edit\n")
    monkeypatch.setitem(globals(), "PROJECT", project)
    monkeypatch.setitem(globals(), "PLUGIN", plugin)
    stamp = _current_stamp()
    assert stamp["plugin"]["dirty"] is True and stamp["plugin"]["diff_sha256"], stamp   # the diff path, not None
    if wrong_diff:
        stamp["plugin"] = dict(stamp["plugin"], diff_sha256="0" * 64)
    exe = _staged_package(tmp_path, stamp=stamp)
    r, args, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)})
    assert r.returncode == 0, r.stdout + r.stderr
    if wrong_diff:
        assert "NOT THE CURRENT CHECKOUT" in r.stderr and "plugin diff_sha256" in r.stderr
        assert "plugin tree_sha256" not in r.stderr and "plugin dirty" not in r.stderr
    else:
        assert "package stamp matches the current checkout" in r.stdout and "NOT THE CURRENT" not in r.stderr


def test_a_package_without_a_stamp_warns_loudly(tmp_path):
    exe = _staged_package(tmp_path, stamp=None)
    r, _, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)})
    assert "no package stamp" in r.stderr and "NOT THE CURRENT CHECKOUT" in r.stderr


# ------------------------------------------------------------------ the port guard

def _hold_port(stop):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", PORT))
    s.listen(8)
    s.settimeout(0.2)

    def loop():
        while not stop.is_set():
            try:
                s.accept()[0].close()
            except OSError:
                pass
        s.close()
    t = threading.Thread(target=loop, daemon=True)
    t.start()
    return t


@pytest.mark.parametrize("mode", ["packaged", "editor"])
def test_refuses_when_something_already_answers_on_the_rpc_port(tmp_path, mode):
    env = ({"RS_PACKAGED_EXE": str(_staged_package(tmp_path, stamp=_current_stamp()))} if mode == "packaged"
           else {"UE_EXE": str(_fake_engine(tmp_path))})
    stop = threading.Event()
    t = _hold_port(stop)
    try:
        r, args, _ = _run(tmp_path, env)
    finally:
        stop.set()
        t.join(timeout=5)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "already holds RPC port" in r.stderr and "answers at 127.0.0.1" in r.stderr
    assert args is None, "the runner launched next to a live server"


def test_refuses_when_a_windows_process_listens_on_the_rpc_port(tmp_path):
    """Nothing answers from WSL (a firewall), but netstat shows a listener: still refused, and named."""
    exe = _staged_package(tmp_path, stamp=_current_stamp())
    r, args, _ = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)}, netstat_lines=_listening(4242))
    assert r.returncode == 2, r.stdout + r.stderr
    assert "pid 4242" in r.stderr and "Leftover.exe" in r.stderr
    assert args is None


@pytest.mark.parametrize("var, value, says", [
    ("RS_RPC_PORT", "80", "is not a port in 1024..65535"),
    ("RS_RPC_PORT", "1023", "is not a port in 1024..65535"),
    ("RS_RPC_PORT", "65536", "is not a port in 1024..65535"),
    ("RS_RPC_PORT", "08991", "is not a port in 1024..65535"),               # leading zero
    ("RS_RPC_PORT", "010000", "is not a port in 1024..65535"),
    ("RS_RPC_PORT", "89x1", "is not a port in 1024..65535"),
    ("RS_RPC_PORT", "99999999999999999999", "is not a port in 1024..65535"),  # would overflow bash arithmetic
    ("RS_RPC_POLL_S", "0", "is not a positive number of seconds"),
    ("RS_RPC_POLL_S", "-1", "is not a positive number of seconds"),
    ("RS_RPC_POLL_S", "1e-1", "is not a positive number of seconds"),
    ("RS_CLEANUP_POLL_S", "0.00", "is not a positive number of seconds"),
    ("RS_CLEANUP_POLL_S", "fast", "is not a positive number of seconds"),
])
def test_refuses_a_bad_port_or_poll_setting(tmp_path, var, value, says):
    """RS_RPC_PORT outside 1024..65535 (below needs privilege on some systems; above is not a port), with a leading
    zero, or not a number; a poll interval that is not a positive decimal: refused (exit 2) before anything is
    launched."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), var: value})
    assert r.returncode == 2, r.stdout + r.stderr
    assert f"{var}='{value}' {says}" in r.stderr
    assert args is None and _kills(marker) == ""


@pytest.mark.parametrize("var, value", [("RS_RPC_PORT", "1024"), ("RS_RPC_PORT", "65535"),
                                        ("RS_RPC_POLL_S", "2"), ("RS_RPC_POLL_S", ".05"),
                                        ("RS_CLEANUP_POLL_S", "0.5"), ("RS_CLEANUP_POLL_S", "3.")])
def test_accepts_the_edges_of_the_port_and_poll_settings(tmp_path, var, value):
    """Accepted: the run gets past the setting checks to the next refusal (an editor already running, exit 3), so
    nothing is launched and no port is bound."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), var: value},
                           tasks="UnrealEditor.exe,777,always")
    assert r.returncode == 3, r.stdout + r.stderr
    assert "already running" in r.stderr and "REFUSING: RS_" not in r.stderr
    assert args is None and _kills(marker) == ""


def test_the_runs_port_reaches_the_stage_client(tmp_path):
    """A stage run (the stage's test.py, not --verify) on a non-default port: the stage client's endpoint
    (core.default_endpoint, a stage harness's --endpoint default) is this run's host and port — not 8991, and not a
    caller's stale RS_ENDPOINT."""
    assert PORT != 8991
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_ENDPOINT": "10.9.9.9:8991",
                                 "RS_TEST_CLIENT_ROOT": str(SCRIPTS.parent),
                                 "FAKE_ENDPOINT": str(tmp_path / "endpoint")}, stage_test=True)
    assert r.returncode == 0, r.stdout + r.stderr
    assert "running test:" in r.stdout
    assert (tmp_path / "endpoint").read_text() == f"127.0.0.1:{PORT}"


# ------------------------------------------------------------------ what a run needs (testbed plan 2.2a)

def test_a_verify_run_needs_no_stage(tmp_path):
    """M1's use: a --verify run with BOOT_MAP and no RS_STAGES_DIR starts the engine on that map and runs the script,
    with a stage name given only as a log name, or none at all. The stages left RS, so a --verify run must not look
    for one."""
    for name, stage in (("named", "S12_Radiometry"), ("unnamed", None)):
        case = tmp_path / name
        case.mkdir()
        r, args, _ = _run(case, {"UE_EXE": str(_fake_engine(case))}, verify_stage=stage)
        assert r.returncode == 0, r.stdout + r.stderr
        assert "fake verify PASSED" in r.stdout and args is not None and BOOT_MAP in args


@pytest.mark.parametrize("stage_test", [False, True])
def test_a_run_without_a_boot_map_is_refused(tmp_path, stage_test):
    """The runner has no default boot map (the stage maps' path is the caller's): without BOOT_MAP it refuses,
    launching nothing."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "BOOT_MAP": None}, stage_test=stage_test)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "BOOT_MAP" in r.stderr and args is None and _kills(marker) == ""


def test_a_stage_run_without_a_stages_dir_is_refused(tmp_path):
    """A stage run finds <stage>/test.py under RS_STAGES_DIR, and nowhere else: without it the runner refuses."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_STAGES_DIR": None}, stage_test=True)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "RS_STAGES_DIR" in r.stderr and args is None and _kills(marker) == ""


def test_a_relative_stages_dir_reaches_the_stage_absolute(tmp_path):
    """The stage's test.py runs from inside its stage folder, so a relative RS_STAGES_DIR would point elsewhere by
    then: the runner resolves it before its existence check and exports it, absolute."""
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_STAGES_DIR": "stages",
                                 "RS_TEST_CLIENT_ROOT": str(SCRIPTS.parent), "FAKE_ENDPOINT": str(tmp_path / "endpoint"),
                                 "FAKE_STAGES_DIR": str(tmp_path / "stages_dir")}, stage_test=True, cwd=PROJECT)
    assert r.returncode == 0, r.stdout + r.stderr
    seen = (tmp_path / "stages_dir").read_text()
    assert os.path.isabs(seen) and pathlib.Path(seen).resolve() == (PROJECT / "stages").resolve()
    assert f"running test: {seen}/{STAGE}/test.py" in r.stdout
    # A relative value that names no folder from where the runner starts is refused, launching nothing.
    case = tmp_path / "missing"
    case.mkdir()
    r, args, marker = _run(case, {"UE_EXE": str(_fake_engine(case)), "RS_STAGES_DIR": "no_such_stages"},
                           stage_test=True, cwd=PROJECT)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "RS_STAGES_DIR is not a folder: no_such_stages" in r.stderr and args is None and _kills(marker) == ""


API_SECTION = "[/Script/RealisticSensors.SensorApiSubsystem]"


def _engine_ini(port_line, section=API_SECTION):
    """A DefaultEngine.ini as a real one is written (CRLF, comments), with ``port_line`` in ``section``. HttpPort lines
    in OTHER sections, and in a comment, must not be read as the RPC port."""
    return "\r\n".join(["[/Script/Engine.Engine]", "HttpPort=1111", "", section,
                         "; a comment, not a setting: HttpPort=2222", "HttpBindAddress=localhost", port_line, "",
                         "[/Script/Other.Thing]", "HttpPort=3333", ""])


def _project_with_ini(tmp_path, monkeypatch, ini):
    """Run the cases below in their own copied project, whose Config/DefaultEngine.ini is ``ini`` (None: no file)."""
    project, plugin = _build_project(tmp_path / "ini", engine_ini=ini)
    monkeypatch.setitem(globals(), "PROJECT", project)
    monkeypatch.setitem(globals(), "PLUGIN", plugin)
    return project / "Config" / "DefaultEngine.ini"


def test_the_default_port_is_the_projects_http_port(tmp_path, monkeypatch):
    """No RS_RPC_PORT: the run's port is the project's configured HttpPort (its section only; key and section case and
    blanks as the engine reads them), told to the engine and named in the header — not a literal 8991 that would
    override the consumer's setting with no word (2.1b follow-up)."""
    ini = _project_with_ini(tmp_path, monkeypatch, _engine_ini(f"  httpport = {PORT}  ", API_SECTION.lower()))
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_RPC_PORT": None})
    assert r.returncode == 0, r.stdout + r.stderr
    assert args[-1] == _port_ini()
    assert f"[run_stage] RPC port {PORT} (HttpPort in {ini})" in r.stdout
    assert f"RPC up at 127.0.0.1:{PORT} " in r.stdout


def test_rs_rpc_port_overrides_the_projects_http_port(tmp_path, monkeypatch):
    _project_with_ini(tmp_path, monkeypatch, _engine_ini("HttpPort=8991"))
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})      # _run sets RS_RPC_PORT=PORT
    assert r.returncode == 0, r.stdout + r.stderr
    assert args[-1] == _port_ini()
    assert f"[run_stage] RPC port {PORT} (RS_RPC_PORT)" in r.stdout


@pytest.mark.parametrize("ini", [None, _engine_ini("HttpBindAddress=any"), _engine_ini("HttpPort=4444", "[/Script/X]")],
                         ids=["no-ini", "no-key", "other-section-only"])
def test_without_a_configured_http_port_the_port_is_8991(tmp_path, monkeypatch, ini):
    """No RS_RPC_PORT and no HttpPort in the project's SensorApiSubsystem section: 8991, the engine's own default. An
    editor already running stops the run before its launch (exit 3), so nothing binds 8991."""
    path = _project_with_ini(tmp_path, monkeypatch, ini)
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_RPC_PORT": None},
                           tasks="UnrealEditor.exe,777,always")
    assert r.returncode == 3, r.stdout + r.stderr
    assert f"[run_stage] RPC port 8991 (the default: no HttpPort in {path})" in r.stdout
    assert args is None and _kills(marker) == ""


@pytest.mark.parametrize("value", ["80", "08991", "70000", "x"])
def test_refuses_a_bad_configured_http_port(tmp_path, monkeypatch, value):
    """A configured HttpPort the runner would refuse from RS_RPC_PORT is refused the same way (exit 2, nothing launched),
    naming the ini it came from."""
    ini = _project_with_ini(tmp_path, monkeypatch, _engine_ini(f"HttpPort={value}"))
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_RPC_PORT": None})
    assert r.returncode == 2, r.stdout + r.stderr
    assert f"HttpPort='{value}' in {ini} is not a port in 1024..65535" in r.stderr
    assert args is None and _kills(marker) == ""


# ------------------------------------------------------------------ phase timing

STAMP = r" @ (\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z) \(\+(\d+\.\d)s\)$"
SUMMARY = re.compile(r"\[run_stage\] timing startup_s=(\S+) handoff_s=(\S+) test_s=(\S+) cleanup_s=(\S+)" + STAMP)
# A truncated-to-0.1 s difference and the difference of two truncated values differ by up to 0.1 s.
TRUNC = 0.11


def test_a_run_prints_its_phase_times(tmp_path):
    """The four phase lines and the summary carry a UTC ISO time inside the run's wall-clock span and the seconds since
    the runner started, in order; the run's LAST line is the timing summary. Each span is pinned to the lines that
    bound it, so a span measured from the wrong mark fails: startup_s is the RPC-up line's elapsed, handoff_s RPC up →
    running verify, test_s running verify → test exited (the verify sleeps 1 s, so test_s >= 1.0), cleanup_s test
    exited → the summary."""
    t_before = time.time()
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                      verify_body="import time; time.sleep(1.0)\n" + VERIFY)
    t_after = time.time()
    assert r.returncode == 0, r.stdout + r.stderr
    lines = r.stdout.splitlines()
    stamps = []
    for phase in ("launching UE: ", f"RPC up at 127.0.0.1:{PORT}", "running verify: ", "test exited with rc=0",
                  "timing "):
        line = next(ln for ln in lines if ln.startswith(f"[run_stage] {phase}"))
        m = re.search(STAMP, line)
        assert m, f"no time on: {line}"
        when = calendar.timegm(time.strptime(m[1][:19], "%Y-%m-%dT%H:%M:%S"))                # UTC → epoch
        assert t_before - 1 <= when <= t_after + 1, line
        stamps.append(float(m[2]))
    assert stamps == sorted(stamps), stamps
    _, rpc, test_start, tested, end = stamps
    m = SUMMARY.fullmatch(lines[-1])
    assert m, f"the last line is not the timing summary: {lines[-1]}"
    startup, handoff, test, cleanup = (float(v) for v in m.groups()[:4])
    assert startup == rpc
    assert abs(handoff - (test_start - rpc)) <= TRUNC
    assert test >= 1.0 and abs(test - (tested - test_start)) <= TRUNC
    assert abs(cleanup - (end - tested)) <= TRUNC
    assert len([ln for ln in lines if SUMMARY.fullmatch(ln)]) == 1


@pytest.mark.parametrize("us, want", [(0, "0.0"), (1_234_567, "1.2"), (99_999, "0.0"), (-1, "na"), (-500_000, "na")])
def test_a_span_prints_one_decimal_and_na_when_negative(us, want):
    """The runner's _rs_secs/_rs_span, run from its source: a negative span (the wall clock stepped back between two
    marks) reads `na`, not the malformed `0.-5`; a span with a mark never reached reads `na`."""
    src = RUNNER.read_text()
    funcs = "\n".join(re.search(rf"^{name}\(\) {{\n.*?^}}$", src, re.M | re.S)[0] for name in ("_rs_secs", "_rs_span"))
    out = subprocess.run(["bash", "-c", f'{funcs}\n_rs_secs "$1"; _rs_span 5 ""; _rs_span 0 "$1"', "_", str(us)],
                         capture_output=True, text=True, check=True).stdout.split()
    assert out == [want, "na", want]


# ------------------------------------------------------------------ never kill another engine

def test_no_kill_by_image_name_in_the_scripts():
    """Source check: neither script kills by image name, and every taskkill names a PID."""
    for script in (RUNNER, PIN):
        text = script.read_text()
        assert "/IM" not in text, f"{script.name} kills by image name"
        for line in re.findall(r"^.*taskkill.*$", text, re.M):
            if not line.lstrip().startswith("#"):
                assert "/PID" in line, f"{script.name}: a taskkill without /PID: {line}"


@pytest.mark.parametrize("mode", ["editor", "packaged"])
def test_refuses_when_an_engine_is_already_running(tmp_path, mode):
    """An editor (or, packaged, the packaged image) already running: refused with exit 3, its PID named, nothing
    launched, nothing killed."""
    if mode == "packaged":
        env = {"RS_PACKAGED_EXE": str(_staged_package(tmp_path, stamp=_current_stamp()))}
        tasks, pid = "Proj.exe,888,always", 888
    else:
        env, tasks, pid = {"UE_EXE": str(_fake_engine(tmp_path))}, "UnrealEditor.exe,777,always", 777
    r, args, marker = _run(tmp_path, env, tasks=tasks)
    assert r.returncode == 3, r.stdout + r.stderr
    assert "already running" in r.stderr and f"pid {pid}" in r.stderr
    assert args is None, "the runner launched beside a running engine"
    assert _kills(marker) == ""
    assert "timing" not in r.stdout                     # refused before the launch: no phase, no summary


@pytest.mark.parametrize("image", ["UnrealEditor-Cmd.exe", "UnrealEditor-Win64-DebugGame-Cmd.exe"])
def test_refuses_beside_a_cmd_editor(tmp_path, image):
    """The fast lane's C++ test engine is an editor too: refused, not launched beside, not killed."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))}, tasks=f"{image},780,always")
    assert r.returncode == 3, r.stdout + r.stderr
    assert f"{image}: pid 780" in r.stderr and args is None and _kills(marker) == ""


def test_refuses_while_another_run_holds_the_lock(tmp_path):
    """A second runner started beside a first: refused with exit 3 before it checks or launches anything."""
    import fcntl
    with open(tmp_path / "run.lock", "a") as held:
        fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
        r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))})
    assert r.returncode == 3, r.stdout + r.stderr
    assert "holds the run lock" in r.stderr and args is None and _kills(marker) == ""


def test_packaged_mode_refuses_beside_an_editor(tmp_path):
    exe = _staged_package(tmp_path, stamp=_current_stamp())
    r, args, marker = _run(tmp_path, {"RS_PACKAGED_EXE": str(exe)}, tasks="UnrealEditor.exe,779,always")
    assert r.returncode == 3, r.stdout + r.stderr
    assert "UnrealEditor.exe: pid 779" in r.stderr and args is None and _kills(marker) == ""


def test_cleanup_kills_only_the_engines_own_windows_pid(tmp_path):
    """The owner's editor started after the checks (pid 1234, no token) listens on loopback beside this run's engine
    (5150, its token on its command line): the tokened listener is learned and killed, 1234 is never touched (taking
    the first listener would have picked 1234). The WSL launch process is ended too."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_after_launch=_listening(1234, "127.0.0.1") + "\n" + _listening(5150),
                           tasks="UnrealEditor.exe,1234,after\nUnrealEditor.exe,5150,after",
                           cmdlines=_owner(1234) + "\n" + _ours(5150))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "engine Windows pid 5150 (UnrealEditor.exe)" in r.stdout
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 5150"]
    assert _engine_gone(tmp_path)
    assert "STILL RUNNING" not in r.stderr


def test_a_foreign_listener_from_before_the_launch_is_never_learned(tmp_path):
    """A foreign loopback listener (pid 1234, an editor image) that appeared after the port check but before the
    launch is in the pre-launch record: not learned, not killed, even though it is the only engine-image listener and
    carries this run's token (a caller-set RS_API_TOKEN reused from an earlier run) — its command line is never even
    asked for."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_before_launch=_listening(1234, "127.0.0.1"), tasks="UnrealEditor.exe,1234,snap",
                           cmdlines=_ours(1234))
    assert r.returncode == 0, r.stdout + r.stderr
    assert args is not None, "the fake engine never ran"
    assert "learned no Windows PID" in r.stderr and "there before the launch, not ours: 1234" in r.stderr
    assert "engine Windows pid" not in r.stdout
    assert _kills(marker) == ""
    assert "1234" not in _queried(tmp_path)
    assert _engine_gone(tmp_path)


def test_untokened_listeners_learn_nothing(tmp_path):
    """Two new engine-image listeners, both bound `any`, neither carrying this run's token: neither is ours, so nothing
    is learned and nothing is taskkilled — not at the learn, not by the cleanup's survivor search; the WSL launch
    process still ends this run's engine."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_after_launch=_listening(5150) + "\n" + _listening(6001),
                           tasks="UnrealEditor.exe,5150,after\nUnrealEditor.exe,6001,after",
                           cmdlines=_owner(5150) + "\n" + _owner(6001))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "learned no Windows PID: no new" in r.stderr and "carries this run's token (pid 5150 6001: not ours)" in r.stderr
    assert _kills(marker) == ""
    assert "STILL RUNNING" not in r.stderr
    assert _engine_gone(tmp_path)


def test_two_tokened_listeners_learn_nothing_and_both_are_ended(tmp_path):
    """Two new listeners both carrying this run's token: no ONE Windows PID is learned, but both are provably this
    run's, so the cleanup's survivor search names them STILL RUNNING and ends each by PID."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_after_launch=_listening(5150) + "\n" + _listening(6001),
                           tasks="UnrealEditor.exe,5150,after\nUnrealEditor.exe,6001,after",
                           cmdlines=_ours(5150) + "\n" + _ours(6001))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "learned no Windows PID: 2 listeners" in r.stderr and "pids 5150 6001" in r.stderr
    assert "STILL RUNNING after its WSL interop process ended" in r.stderr
    assert sorted(_kills(marker).splitlines()) == ["taskkill.exe /F /PID 5150", "taskkill.exe /F /PID 6001"]
    assert _engine_gone(tmp_path)


def test_a_reused_pid_is_not_killed(tmp_path):
    """The engine's PID (5150) runs another image by cleanup time: the PID was reused, so it is not killed."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_after_launch=_listening(5150),
                           tasks="UnrealEditor.exe,5150,running\nNotepad.exe,5150,stopped", cmdlines=_ours(5150))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "engine Windows pid 5150 (UnrealEditor.exe)" in r.stdout
    assert "pid 5150 is now Notepad.exe" in r.stderr and "NOT killing it" in r.stderr
    assert _kills(marker) == ""
    assert _engine_gone(tmp_path)


def test_a_reused_pid_with_the_same_image_but_no_token_is_not_killed(tmp_path):
    """The engine's PID (5150) runs the SAME image by cleanup time but without this run's token (another editor got
    the freed PID): the image check alone would kill it; the token check does not."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           netstat_after_launch=_listening(5150), tasks="UnrealEditor.exe,5150,after",
                           cmdlines=_ours(5150, "running") + "\n" + _owner(5150, "stopped"))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "engine Windows pid 5150 (UnrealEditor.exe)" in r.stdout
    assert "no longer carries this run's token" in r.stderr and "NOT killing it" in r.stderr
    assert _kills(marker) == ""
    assert "STILL RUNNING" not in r.stderr
    assert _engine_gone(tmp_path)


TERM_VERIFY = "import os, signal; os.kill(os.getppid(), signal.SIGTERM); print('fake verify sent TERM')\n"


def test_cleanup_runs_on_term(tmp_path):
    """TERM to the runner mid-test: it exits 143 and its cleanup still kills its own engine — the Windows PID by
    taskkill, and the WSL launch process (a fake that ignores the stop file, so only that kill ends it in time)."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, STUBBORN_EXE)
    t0 = time.monotonic()
    r, args, marker = _run(tmp_path, {"UE_EXE": str(exe)}, netstat_after_launch=_listening(5150),
                           tasks="UnrealEditor.exe,5150,after", verify_body=TERM_VERIFY, cmdlines=_ours(5150))
    assert r.returncode == 143, r.stdout + r.stderr
    assert "fake verify sent TERM" in r.stdout and "cleaning up UE" in r.stdout
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 5150"]
    assert _engine_gone(tmp_path), "the WSL launch process outlived the runner"
    assert time.monotonic() - t0 < 45, "the fake engine was left to time out"
    assert re.search(r"\[run_stage\] timing startup_s=\d+\.\d handoff_s=\d+\.\d test_s=na cleanup_s=na @ ", r.stdout), \
        r.stdout


# ------------------------------------------------------------------ the host scan (testbed 2.3; 1.5 review F17)

# What `ipconfig.exe` prints (its CRLF line ends included): the WSL vNIC, a LAN adapter with its router as the
# Default Gateway, a VPN, a public address, and a 110.x decoy that an unanchored grep for 10.x matched.
IPCONFIG_SAMPLE = (
    "\r\nWindows IP Configuration\r\n\r\n\r\nEthernet adapter vEthernet (WSL):\r\n\r\n"
    "   Connection-specific DNS Suffix  . : \r\n"
    "   Link-local IPv6 Address . . . . . : fe80::1234:5678:9abc:def0%23\r\n"
    "   IPv4 Address. . . . . . . . . . . : 172.16.9.9\r\n"
    "   Subnet Mask . . . . . . . . . . . : 255.255.240.0\r\n"
    "   Default Gateway . . . . . . . . . : \r\n\r\n"
    "Wireless LAN adapter Wi-Fi:\r\n\r\n"
    "   IPv4 Address. . . . . . . . . . . : 192.168.1.5(Preferred)\r\n"
    "   Subnet Mask . . . . . . . . . . . : 255.255.255.0\r\n"
    "   Default Gateway . . . . . . . . . : 192.168.9.9\r\n"
    "                                       10.0.0.1\r\n\r\n"
    "Unknown adapter VPN:\r\n\r\n"
    "   IPv4 Address. . . . . . . . . . . : 10.9.9.9\r\n"
    "   Default Gateway . . . . . . . . . : 172.16.5.1\r\n"
    "   DNS Servers . . . . . . . . . . . : 10.0.0.7\r\n\r\n"
    "Ethernet adapter Public:\r\n\r\n"
    "   IPv4 Address. . . . . . . . . . . : 110.10.20.30\r\n"
    "   IPv4 Address. . . . . . . . . . . : 8.8.8.8\r\n"
    "   IPv4 Address. . . . . . . . . . . : 172.16.9.9\r\n"
)


def test_the_host_scan_takes_only_ipv4_address_lines():
    """rs_ipconfig_hosts: the private addresses of the "IPv4 Address" lines, once each, in order; never a Default
    Gateway (another machine), a DNS server, a public address or the 110.x decoy."""
    out = subprocess.run(["bash", "-c", f'source "{PIN}"; rs_ipconfig_hosts'], input=IPCONFIG_SAMPLE,
                         capture_output=True, text=True, check=True, timeout=30).stdout
    assert out.split() == ["172.16.9.9", "192.168.1.5", "10.9.9.9"]


def test_the_runner_scans_with_rs_ipconfig_hosts(tmp_path):
    """No UE_RPC_HOST: the candidates are the WSL default gateway (first) and the IPv4 Address lines of ipconfig.exe
    (here a shim printing IPCONFIG_SAMPLE) — no gateway line, no decoy. The engine dies on boot, so the run ends
    there."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, DEAD_EXE)
    extra = tmp_path / "bin"
    extra.mkdir()
    (extra / "ipconfig.sample").write_text(IPCONFIG_SAMPLE)
    _write_exe(extra / "ipconfig.exe", f'#!/bin/sh\ncat "{extra / "ipconfig.sample"}"\n')
    r, _, _ = _run(tmp_path, {"UE_EXE": str(exe), "UE_RPC_HOST": None,
                              "PATH": f"{extra}{os.pathsep}{tmp_path / 'shim'}{os.pathsep}{os.environ.get('PATH', '')}"})
    line = next((ln for ln in r.stdout.splitlines() if ln.startswith("[run_stage] candidate IPs: ")), None)
    assert line, r.stdout + r.stderr
    ips = line.split(": ", 1)[1].split()
    gateway = subprocess.run(["bash", "-c", "ip route 2>/dev/null | awk '/^default/ {print $3; exit}'"],
                             capture_output=True, text=True).stdout.strip()
    want = ([gateway] if gateway else []) + [ip for ip in ["172.16.9.9", "192.168.1.5", "10.9.9.9"]
                                             if ip != gateway]
    assert ips == want
    for never in ("192.168.9.9", "10.0.0.1", "172.16.5.1", "10.0.0.7", "110.10.20.30", "8.8.8.8"):
        assert never not in ips


# ------------------------------------------------------------------ the port wait

def test_a_dead_engine_fails_at_once(tmp_path):
    """The engine exits on boot: the wait fails within seconds (not the 300 s deadline), naming the log, and the
    cleanup says it falls back to the WSL process because no Windows PID was learned."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, DEAD_EXE)
    t0 = time.monotonic()
    r, args, marker = _run(tmp_path, {"UE_EXE": str(exe)})
    elapsed = time.monotonic() - t0
    assert r.returncode == 1, r.stdout + r.stderr
    assert args is not None, "the fake engine never ran"
    assert "EXITED before RPC came up" in r.stderr and "/tmp/ue-" in r.stderr
    assert "fake engine: crashed on boot" in r.stderr                  # the log's tail is shown
    assert elapsed < 30, f"a dead engine took {elapsed:.0f}s to fail"
    assert "Windows PID was never learned" in r.stdout and _kills(marker) == ""
    assert "[run_stage] timing startup_s=na handoff_s=na test_s=na cleanup_s=na @ " in r.stdout   # no mark reached


@pytest.mark.parametrize("body, extra, says", [
    (DEAD_TOKEN_EXE, {}, "EXITED before RPC came up"),
    (SILENT_TOKEN_EXE, {"RS_RPC_WAIT_S": "3"}, "did not come up within 3s"),
], ids=["dead", "hung"])
def test_the_log_tail_it_prints_has_no_token(tmp_path, body, extra, says):
    """The log tail the runner prints on a failed boot holds the engine's command line, the token in it; stderr is
    saved by run_all_stages.sh, so the token is printed as <token> (testbed 2.3 step 1 fix round)."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, body)
    r, args, _ = _run(tmp_path, {"UE_EXE": str(exe), **extra})
    assert r.returncode == 1, r.stdout + r.stderr
    assert args is not None and INI in args, "the fake engine never got the token"
    assert says in r.stderr
    assert "LogInit: Command Line:" in r.stderr                         # the tail is shown...
    assert "ApiToken=<token>" in r.stderr                               # ...with the token replaced
    assert TOKEN not in r.stderr and TOKEN not in r.stdout


def test_the_wait_honours_its_wall_clock_deadline(tmp_path):
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    t0 = time.monotonic()
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_WAIT_S": "3"})
    elapsed = time.monotonic() - t0
    assert r.returncode == 1, r.stdout + r.stderr
    assert "did not come up within 3s" in r.stderr
    assert elapsed < 20, f"a 3 s deadline took {elapsed:.0f}s"
    assert "Windows PID was never learned" in r.stdout and _kills(marker) == ""


def test_listening_but_unreachable_fails_fast_and_kills_by_pid(tmp_path):
    """The port LISTENS on Windows (netstat) but nothing answers from WSL (a bind or firewall fault): fail after
    RS_RPC_UNREACHABLE_S, not the deadline, cite the triage, and kill the listener's PID. (0 here and below: the runner
    fails once a whole second of its SECONDS clock has passed since the port was first seen listening — the same path,
    without the 2 s wait.)"""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    t0 = time.monotonic()
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_UNREACHABLE_S": "0"},
                        netstat_after_launch=_listening(6000), tasks="UnrealEditor.exe,6000,after",
                        cmdlines=_ours(6000))
    elapsed = time.monotonic() - t0
    assert r.returncode == 1, r.stdout + r.stderr
    assert "LISTENING on Windows" in r.stderr and "unreachable from WSL" in r.stderr
    assert "REFERENCE.md#networking" in r.stderr
    assert "group policy" not in r.stderr   # local rules are allowed here (the shim's default)
    assert elapsed < 30, f"took {elapsed:.0f}s"
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 6000"]


def test_listening_but_unreachable_names_a_group_policy_that_ignores_local_rules(tmp_path):
    """On a machine whose group policy sets AllowLocalFirewallRules=False on the Public profile, the
    enable_wsl_rpc.ps1 rule cannot work (WSL's adapter falls under Public): the fast fail says so and points at the
    rule that does (seen on a corporate-managed machine, 2026-11-05)."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_UNREACHABLE_S": "0", "FAKE_PUBLIC_ALLOW_LOCAL": "False"},
                        netstat_after_launch=_listening(6000), tasks="UnrealEditor.exe,6000,after",
                        cmdlines=_ours(6000))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "unreachable from WSL" in r.stderr
    assert "group policy ignores locally added firewall rules on the Public profile" in r.stderr
    assert "Domain profile" in r.stderr and "enable_wsl_rpc.ps1" in r.stderr
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 6000"]


def test_an_owners_loopback_editor_is_never_learned_or_killed(tmp_path):
    """The owner opens this project's editor during the boot: it binds 127.0.0.1 (the project config) first, so this
    run's engine never binds. After RS_RPC_UNREACHABLE_S the run fails fast — and learns nothing, because the only new
    editor-image listener (1234) does not carry this run's token: the owner's editor is never taskkilled. (The old
    loopback fallback learned the one loopback-only candidate and killed it.)"""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_UNREACHABLE_S": "0"},
                        netstat_after_launch=_listening(1234, "127.0.0.1"), tasks="UnrealEditor.exe,1234,after",
                        cmdlines=_owner(1234))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "LISTENING on Windows" in r.stderr
    assert "learned no Windows PID" in r.stderr and "(pid 1234: not ours)" in r.stderr
    assert "No listener is provably this run's engine" in r.stderr
    assert "engine Windows pid" not in r.stdout
    assert _kills(marker) == "", "the owner's editor was taskkilled"
    assert "STILL RUNNING" not in r.stderr


def test_our_loopback_only_engine_is_learned_by_its_token(tmp_path):
    """This run's engine bound loopback only (the bind override lost): its command line carries the token, so it is
    learned, and the bind-fault fast fail kills it by PID."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_UNREACHABLE_S": "0"},
                        netstat_after_launch=_listening(6000, "127.0.0.1"), tasks="UnrealEditor.exe,6000,after",
                        cmdlines=_ours(6000))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "engine Windows pid 6000 (UnrealEditor.exe)" in r.stdout
    assert "No listener is provably" not in r.stderr
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 6000"]


def test_an_unreadable_command_line_learns_nothing(tmp_path):
    """The only new editor-image listener's command line cannot be read (no row: powershell prints nothing): it cannot
    be proven ours, so nothing is learned or killed, and both the learn and the cleanup say why."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, SILENT_EXE)
    r, _, marker = _run(tmp_path, {"UE_EXE": str(exe), "RS_RPC_UNREACHABLE_S": "0"},
                        netstat_after_launch=_listening(6000), tasks="UnrealEditor.exe,6000,after")
    assert r.returncode == 1, r.stdout + r.stderr
    assert "learned no Windows PID" in r.stderr and "pid 6000 cannot be read" in r.stderr
    assert "pid 6000 — cannot be proven this run's; NOT killed" in r.stderr
    assert "engine Windows pid" not in r.stdout
    assert _kills(marker) == ""


def test_with_no_pid_learned_a_tokened_survivor_is_named_and_ended(tmp_path):
    """No Windows PID was learned (no Windows listener shows on the port), and after the WSL launch process is ended a
    new editor-image process carrying this run's token (7000) still runs: the cleanup names it STILL RUNNING and ends
    it by PID. The owner's untokened editor beside it (1234) is not touched."""
    r, args, marker = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path))},
                           tasks="UnrealEditor.exe,7000,after\nUnrealEditor.exe,1234,after",
                           cmdlines=_ours(7000) + "\n" + _owner(1234))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "learned no Windows PID: no listener" in r.stderr
    assert "Windows PID was never learned" in r.stdout
    assert "STILL RUNNING after its WSL interop process ended" in r.stderr and "pid 7000 UnrealEditor.exe" in r.stderr
    assert _kills(marker).splitlines() == ["taskkill.exe /F /PID 7000"]
    assert _engine_gone(tmp_path)


# The relay (rs_client/relay.py; testbed relay design, 2026-11-06). The relay's Windows half is the powershell.exe
# shim's -EncodedCommand case (tests/fake_windows_relay.py), and the engine is HTTP_EXE, so the run goes through the
# real forwarder in WSL. The runner imports THIS checkout's rs_client for the relay: the copied project has none.
RELAY_VERIFY = textwrap.dedent("""\
    import json, os, pathlib, urllib.request
    host = os.environ["RS_RPC_HOST"]
    assert os.environ["RS_ENDPOINT"] == host, (os.environ["RS_ENDPOINT"], host)
    req = urllib.request.Request(f"http://{host}/rpc", data=b'{"jsonrpc": "2.0", "id": 1, "method": "x"}',
                                 method="POST", headers={"Content-Type": "application/json",
                                                         "Authorization": "Bearer " + os.environ["RS_API_TOKEN"]})
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(req, timeout=10) as r:
        print("relayed", r.status, json.loads(r.read())["result"])
    print("verify saw", host)
    pathlib.Path(os.environ["FAKE_STOP"]).touch()
    """)


def _relay_run(tmp_path, env_extra, cmdlines=None):
    """A relay-mode run over HTTP_EXE. The engine listens on Windows loopback (netstat, from its start on) as PID
    5150, whose command line carries this run's token unless ``cmdlines`` says otherwise."""
    exe = _fake_engine(tmp_path)
    _write_exe(exe, HTTP_EXE)
    env = {"UE_EXE": str(exe), "UE_RPC_HOST": None, "PYTHONPATH": str(RS_CLIENT_ROOT),
           "FAKE_HTTP_LOG": str(tmp_path / "http.log"), "FAKE_RELAY_PID": str(tmp_path / "relay.pid")}
    env.update(env_extra)
    return _run(tmp_path, env, verify_body=RELAY_VERIFY, netstat_after_launch=_listening(5150, "127.0.0.1"),
                tasks="UnrealEditor.exe,5150,after", cmdlines=_ours(5150) if cmdlines is None else cmdlines)


def test_relay_is_the_default_keeps_the_loopback_bind_and_carries_the_test(tmp_path):
    """With powershell.exe reachable and no address named, the run goes through the relay: no bind override on the
    launch line (the engine keeps its loopback bind), the test's RS_RPC_HOST is the relay's address in WSL, an RPC
    through it reaches the engine with its token, and the relay's Windows half is gone after the run."""
    r, args, _ = _relay_run(tmp_path, {})
    assert r.returncode == 0, r.stdout + r.stderr
    assert "[run_stage] transport: relay" in r.stdout
    assert BIND not in args and not any("HttpBindAddress" in a for a in args)
    assert INI in args                                      # the token still goes to the engine
    seen = re.search(r"verify saw (127\.0\.0\.1:\d+)", r.stdout).group(1)
    assert seen != f"127.0.0.1:{PORT}"                      # the relay's own address, not the engine's
    assert "relayed 200 {'recording': False}" in r.stdout
    assert f"RPC up at {seen}" in r.stdout
    headers = [json.loads(line) for line in (tmp_path / "http.log").read_text().splitlines()]
    assert any(h.get("Authorization") == f"Bearer {TOKEN}" for h in headers)
    relay_pid = int((tmp_path / "relay.pid").read_text())
    for _ in range(40):
        try:
            os.kill(relay_pid, 0)
        except OSError:
            break
        time.sleep(0.05)
    else:
        pytest.fail("the relay's Windows half still runs after the run")


def test_relay_mode_refuses_an_engine_that_is_not_provably_this_runs(tmp_path):
    """The owner opens this project's editor during the boot: it binds Windows 127.0.0.1 first (the project config,
    no token), and the relay would carry the test to THAT world. The listener's command line carries no token, so
    the run is refused before the test runs, and the owner's editor is not killed (testbed review, 2026-11-06)."""
    r, _, marker = _relay_run(tmp_path, {}, cmdlines=_owner(5150))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "REFUSING: the engine answering on Windows 127.0.0.1" in r.stderr
    assert "verify saw" not in r.stdout                      # the test never ran
    assert "taskkill.exe /F /PID 5150" not in _kills(marker)


def test_a_named_address_or_tcp_keeps_the_network_path(tmp_path):
    """RS_RPC_TRANSPORT=tcp: the bind override is back and no relay runs (the other cases here run this way through
    UE_RPC_HOST)."""
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_RPC_TRANSPORT": "tcp"})
    assert r.returncode == 0, r.stdout + r.stderr
    assert "[run_stage] transport: tcp" in r.stdout and "relay:" not in r.stdout
    assert BIND in args


def test_an_unknown_transport_is_refused(tmp_path):
    r, args, _ = _run(tmp_path, {"UE_EXE": str(_fake_engine(tmp_path)), "RS_RPC_TRANSPORT": "carrier-pigeon"})
    assert r.returncode == 2, r.stdout + r.stderr
    assert "RS_RPC_TRANSPORT must be relay or tcp" in r.stderr
    assert args is None                                     # nothing was launched
