from __future__ import annotations

import pytest

from rs_client import core as c


def test_wslpath_from_windows_translation(monkeypatch):
    monkeypatch.setattr(c, "_is_wsl", lambda: True)
    assert c.wslpath_from_windows("D:/Data/Run1") == "/mnt/d/Data/Run1"
    assert c.wslpath_from_windows(r"D:\Data\Run1") == "/mnt/d/Data/Run1"
    assert c.wslpath_from_windows("relative/path") == "relative/path"
    assert c.wslpath_from_windows(None) is None


def test_recording_keeps_wire_paths(stub_server, monkeypatch):
    # Finding 1.3: the WSL-translated path was round-tripped back to the
    # Windows server on session restore. Wire fields must stay raw.
    monkeypatch.setattr(c, "_is_wsl", lambda: True)
    stub_server.behavior = "ok"
    stub_server.result = {
        "session_id": "S1",
        "output_path": "D:/Proj/Saved/RealisticSensors/S1",
        "previous_session": {
            "session_id": "S0", "session_name": "BPSession",
            "output_root": "D:/Data", "output_path": "D:/Data/S0",
            "mode": "FixedTimestep", "timestep_seconds": 0.033,
            "frames_captured": 7,
        },
    }
    rs = c.RsClient(stub_server.endpoint, timeout_s=5)
    session = rs.start_recording()
    assert session.output_path == "/mnt/d/Proj/Saved/RealisticSensors/S1"
    assert session.output_path_wire == "D:/Proj/Saved/RealisticSensors/S1"
    assert session.previous.output_root == "/mnt/d/Data"
    assert session.previous.output_root_wire == "D:/Data"
    assert session.previous.output_path_wire == "D:/Data/S0"
