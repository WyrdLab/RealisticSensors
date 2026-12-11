"""Behavioral tests for run_workflow.launch() — the process-spawning boundary.
Uses a fake Popen (no real UE) to lock in two robustness fixes (review 2026-07-02
§2): shell=False (no cmd.exe layer — no %VAR% expansion, metacharacter
interpretation, or injection), and Ctrl+C kills the editor instead of orphaning
a headless UE process."""
import importlib.util
import pathlib

_MOD = pathlib.Path(__file__).resolve().parents[1] / "run_workflow.py"
spec = importlib.util.spec_from_file_location("run_workflow", _MOD)
rw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rw)


class _FakePopen:
    """Records construction; simulates wait()/kill() with no real process."""
    last = None

    def __init__(self, cmd, stdout=None, stderr=None, shell=False, **kw):
        self.cmd = cmd
        self.shell = shell
        self.returncode = 0
        self.killed = False
        self.raise_kbi = False
        self._waits = 0
        _FakePopen.last = self

    def wait(self, timeout=None):
        self._waits += 1
        if self.raise_kbi and self._waits == 1:
            raise KeyboardInterrupt
        return self.returncode

    def kill(self):
        self.killed = True
        self.returncode = 1


def test_launch_uses_no_shell(tmp_path, monkeypatch):
    monkeypatch.setattr(rw.subprocess, "Popen", _FakePopen)
    rc = rw.launch('"C:/UE.exe" "D:/p.uproject" -ExecCmds="py x"', tmp_path / "w.log")
    # shell=False: the pre-quoted string is CreateProcess's lpCommandLine on
    # Windows — cmd.exe never sees it, so paths with % / & / | are safe.
    assert _FakePopen.last.shell is False
    assert rc == 0


def test_launch_kills_editor_on_ctrl_c(tmp_path, monkeypatch):
    def _factory(*a, **k):
        p = _FakePopen(*a, **k)
        p.raise_kbi = True
        return p
    monkeypatch.setattr(rw.subprocess, "Popen", _factory)
    rc = rw.launch("cmd", tmp_path / "w.log")
    assert _FakePopen.last.killed is True     # editor not left orphaned
    assert rc == 130                          # 128 + SIGINT convention
