"""Behavioral tests for the freeze watchdog in run_workflow.launch().

The watchdog replaced a flat 1-hour ceiling that series mode falsified (one series
is ~110k frames and lands on the hour, so healthy renders died at 95%). It declares
a render frozen when it stops PRODUCING — no log growth AND no new output — rather
than when it runs long.

The load-bearing test here is test_activity_prevents_kill: a false kill is the
failure mode that motivated the change, so "long but alive survives" matters more
than "wedged dies".
"""
import importlib.util
import os
import pathlib
import subprocess

_MOD = pathlib.Path(__file__).resolve().parents[1] / "run_workflow.py"
spec = importlib.util.spec_from_file_location("run_workflow_wd", _MOD)
rw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rw)


class _FakeProc:
    """Never exits on its own; records kill(). wait() always times out, which is
    what a wedged editor looks like to the poller."""

    def __init__(self, exits_after: int | None = None):
        self.killed = False
        self.returncode = 0
        self._waits = 0
        self._exits_after = exits_after

    def wait(self, timeout=None):
        self._waits += 1
        if self._exits_after is not None and self._waits >= self._exits_after:
            return self.returncode
        raise subprocess.TimeoutExpired("ue", timeout)

    def kill(self):
        self.killed = True
        self.returncode = -9


def _fast_poll(monkeypatch, clock):
    """Drive the watchdog off a synthetic monotonic clock so tests are instant."""
    monkeypatch.setattr(rw, "_POLL_INTERVAL_S", 0.0)
    monkeypatch.setattr(rw.time, "monotonic", lambda: clock[0])


def test_stall_kills_and_reports_125(tmp_path, monkeypatch):
    log = tmp_path / "w.log"
    log.write_text("boot")
    clock = [0.0]
    _fast_poll(monkeypatch, clock)

    proc = _FakeProc()

    # Nothing ever touches the log or the output dir: time advances, activity does not.
    def _wait(timeout=None):
        if proc.killed:                 # post-kill reap
            return proc.returncode
        clock[0] += 10.0
        raise subprocess.TimeoutExpired("ue", timeout)

    proc.wait = _wait
    rc = rw._wait_with_watchdog(proc, log, None, stall_s=60.0,
                                startup_stall_s=100.0, watch_dir=None)
    assert rc == rw.RC_STALL
    assert proc.killed is True


def test_activity_prevents_kill(tmp_path, monkeypatch):
    """A render that keeps writing survives far past the stall window — this is the
    regression the 1-hour ceiling caused."""
    log = tmp_path / "w.log"
    log.write_text("boot")
    clock = [0.0]
    _fast_poll(monkeypatch, clock)

    state = {"n": 0, "mtime": 1000.0}

    def _wait(timeout=None):
        state["n"] += 1
        clock[0] += 10.0
        state["mtime"] += 10.0          # the log keeps growing: alive
        os.utime(log, (state["mtime"], state["mtime"]))
        if state["n"] >= 50:            # 500 simulated seconds, 8x the stall window
            return 0
        raise subprocess.TimeoutExpired("ue", timeout)

    proc = _FakeProc()
    proc.wait = _wait
    rc = rw._wait_with_watchdog(proc, log, None, stall_s=60.0,
                                startup_stall_s=100.0, watch_dir=None)
    assert rc is None                   # exited normally
    assert proc.killed is False


def test_startup_window_is_used_before_first_output(tmp_path, monkeypatch):
    """Boot/shader-compile gets the long window; a 90s quiet start must NOT die
    under a 60s render window."""
    log = tmp_path / "w.log"
    log.write_text("boot")
    clock = [0.0]
    _fast_poll(monkeypatch, clock)

    def _wait(timeout=None):
        clock[0] += 10.0
        if clock[0] >= 90.0:
            return 0
        raise subprocess.TimeoutExpired("ue", timeout)

    proc = _FakeProc()
    proc.wait = _wait
    rc = rw._wait_with_watchdog(proc, log, None, stall_s=60.0,
                                startup_stall_s=1200.0, watch_dir=None)
    assert rc is None
    assert proc.killed is False


def test_total_ceiling_still_honoured_when_set(tmp_path, monkeypatch):
    log = tmp_path / "w.log"
    log.write_text("boot")
    clock = [0.0]
    _fast_poll(monkeypatch, clock)
    state = {"mtime": 1000.0}

    proc = _FakeProc()

    def _wait(timeout=None):
        if proc.killed:                 # post-kill reap
            return proc.returncode
        clock[0] += 10.0
        state["mtime"] += 10.0          # alive, so only the ceiling can stop it
        os.utime(log, (state["mtime"], state["mtime"]))
        raise subprocess.TimeoutExpired("ue", timeout)

    proc.wait = _wait
    rc = rw._wait_with_watchdog(proc, log, 50.0, stall_s=60.0,
                                startup_stall_s=1200.0, watch_dir=None)
    assert rc == rw.RC_TIMEOUT
    assert proc.killed is True


def test_output_activity_watches_dirs_not_frames(tmp_path):
    """The probe must never enumerate frames — walking one 6-second run's tree took
    >120s on DrvFs. It reads directory mtimes, whose count is fixed by the sensor
    layout."""
    root = tmp_path / "run90"
    leaf = root / "SensorSystem" / "BP_EventSensor" / "DVSSensor"
    leaf.mkdir(parents=True)

    act = rw._OutputActivity(root)
    first = act.newest()
    assert first is not None

    import os
    os.utime(leaf, (first + 100, first + 100))
    assert act.newest() >= first + 100          # a new frame moves its parent dir


def test_output_activity_none_before_dir_exists(tmp_path):
    act = rw._OutputActivity(tmp_path / "not_yet")
    assert act.newest() is None


def test_bare_run_dir_is_not_output(tmp_path):
    """run_batch creates the run directory and writes config/manifest into it BEFORE
    launching, so the root exists at t=0. Treating that as output would (a) flip the
    watchdog to the short render window during shader compilation and (b) freeze the
    watch list to [root], whose mtime stops moving once the engine writes into
    leaves — a watchdog that reports "frozen" forever."""
    root = tmp_path / "run90"
    root.mkdir()
    (root / "run90.json").write_text("{}")          # what run_batch drops in
    act = rw._OutputActivity(root)
    assert act.newest() is None                     # bare run dir != progress

    (root / "SensorSystem" / "BP_EventSensor").mkdir(parents=True)
    assert act.newest() is not None                 # engine started writing
    assert act.newest() is not None                 # and stays live once discovered


def test_sensor_output_dir_derives_from_config(tmp_path):
    cfg = tmp_path / "run90.json"
    cfg.write_text('{"actors":[{"name":"BP_SensorWorldSubsystem",'
                   '"variables":{"OutputPath":"RealisticSensors/run90"}}]}')
    got = rw.sensor_output_dir(cfg, tmp_path / "proj")
    assert got == tmp_path / "proj" / "Saved" / "RealisticSensors" / "run90"


def test_sensor_output_dir_none_without_subsystem(tmp_path):
    """An MRQ-only config has no sensor subsystem; the watchdog then runs on log
    activity alone rather than failing to arm."""
    cfg = tmp_path / "mrq.json"
    cfg.write_text('{"actors":[{"name":"BP_Something"}]}')
    assert rw.sensor_output_dir(cfg, tmp_path / "proj") is None
