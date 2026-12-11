"""Pure-function tests for sequence.py (imported under the fake 'unreal' from
conftest.py). Engine behavior is NOT asserted here — create_sequence's live
tag/refuse/replace semantics are covered by the manual editor verification."""
import importlib.util
import pathlib

_DIR = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("sequence", _DIR / "sequence.py")
seq = importlib.util.module_from_spec(spec); spec.loader.exec_module(seq)

_decide = seq._sequence_overwrite_action


def test_free_path_creates_regardless_of_flags():
    assert _decide(exists=False, is_generated=False, force_overwrite=False) == 'create'
    assert _decide(exists=False, is_generated=False, force_overwrite=True) == 'create'


def test_own_generated_asset_is_replaced_without_force():
    assert _decide(exists=True, is_generated=True, force_overwrite=False) == 'replace'


def test_untagged_asset_is_refused_by_default():
    # The M5 fix: a hand-authored (or pre-tag) sequence must survive a collision.
    assert _decide(exists=True, is_generated=False, force_overwrite=False) == 'refuse'


def test_force_overwrites_untagged_asset():
    assert _decide(exists=True, is_generated=False, force_overwrite=True) == 'replace'


def test_generated_tag_constant_is_stable():
    # Persisted in saved .uasset metadata — renaming it would orphan every
    # previously generated sequence (they'd all start refusing).
    assert seq.SEQUENCE_GENERATED_TAG == "RenderAPI.Generated"


# --- actor names: asking the plugin for its audit (the glue; the rules are actor_names.py) ---

def _with_library(monkeypatch, library):
    monkeypatch.setattr(seq, "unreal", type("FakeUnreal", (), {})(), raising=True)
    if library is not None:
        seq.unreal.RsActorNameLibrary = library
    seq.unreal.UnrealEditorSubsystem = object
    seq.unreal.get_editor_subsystem = lambda cls: type("Sub", (), {"get_editor_world": staticmethod(lambda: "the world")})()


def test_audit_actor_names_with_a_plugin_that_has_no_such_function(monkeypatch):
    # An older plugin binary: no library at all, or a library without the function.
    for library in (None, type("Lib", (), {})):
        _with_library(monkeypatch, library)
        s = seq._audit_actor_names()
        assert s.outcome == "unavailable" and len(s.lines) == 1
        assert "no RsActorNameLibrary.audit_actor_names" in s.headline


def test_audit_actor_names_asks_for_the_exported_scope_and_summarizes(monkeypatch):
    asked = []

    def audit(world, scope, restamp):
        asked.append((world, scope, restamp))
        return ('{"verdict": "problems", "error": "", "level_mark": "", "not_loaded": 0, "rows": '
                '[{"export_name": "StaticMeshActor_4", "problems": ["untagged"], "wanted": "Crate"}]}')
    _with_library(monkeypatch, type("Lib", (), {"audit_actor_names": staticmethod(audit)}))
    s = seq._audit_actor_names()
    assert asked == [("the world", "exported", False)]
    assert s.outcome == "problems" and s.actors == ["StaticMeshActor_4"]


def test_audit_actor_names_a_call_that_fails_is_an_outcome_not_a_crash(monkeypatch):
    def audit(world, scope, restamp):
        raise RuntimeError("boom")
    _with_library(monkeypatch, type("Lib", (), {"audit_actor_names": staticmethod(audit)}))
    s = seq._audit_actor_names()
    assert s.outcome == "unavailable" and "the audit failed: boom" in s.headline


def _judge_level(monkeypatch, mode, rows):
    """Run the check BEFORE the render (_judge_level_names) on an audit of `rows`. Returns
    (whether the run goes on, the warning lines, what _finish was called with)."""
    import json
    _with_library(monkeypatch, type("Lib", (), {"audit_actor_names": staticmethod(
        lambda world, scope, restamp: json.dumps({"verdict": "problems", "error": "", "level_mark": "", "not_loaded": 0,
                                                  "rows": rows}))}))
    warned, finished = [], []
    monkeypatch.setattr(seq.unreal, "log", lambda line: None, raising=False)
    monkeypatch.setattr(seq.unreal, "log_warning", warned.append, raising=False)
    monkeypatch.setattr(seq.unreal, "log_error", lambda line: None, raising=False)
    monkeypatch.setattr(seq, "_finish", lambda status, **fields: finished.append((status, fields)))
    goes_on, names = seq._judge_level_names(mode)
    return goes_on, warned, finished


_CHILD_ROW = {"export_name": "ChildActor_GEN_1", "problems": ["untagged"], "unnameable": True, "play_world_only": True,
              "unnameable_reason": "a child actor: name it in the play world with Set RS Name"}


def test_before_the_render_refuse_renders_a_level_whose_only_rows_the_play_world_alone_can_name(monkeypatch):
    # Owner's decision 2026-10-14: warned, rendered - and judged at the end of the render.
    goes_on, warned, finished = _judge_level(monkeypatch, "refuse", [_CHILD_ROW])
    assert goes_on is True and finished == []
    assert warned and "the end of the render judges them" in warned[0]


def test_before_the_render_refuse_still_ends_the_run_on_a_nameable_untagged_row(monkeypatch):
    goes_on, warned, finished = _judge_level(monkeypatch, "refuse", [
        _CHILD_ROW, {"export_name": "StaticMeshActor_4", "problems": ["untagged"], "wanted": "Crate"}])
    assert goes_on is False
    assert finished == [("actor_names_error", {"error": warned[0], "actors": ["StaticMeshActor_4"], "outcome": "problems"})]


# A tracked actor whose name an actor nothing exports carries too (the plugin's
# `shared_with_unexported`, no `shared` problem): at most one output carries the name.
_LONE_ROW = {"export_name": "Cylinder_9", "problems": [], "shared_with_unexported": True, "shared_with_count": 1,
             "shared_with": ["/L.L:PersistentLevel.TargetPoint_3"]}


def test_before_the_render_refuse_renders_a_level_whose_only_finding_is_a_name_shared_with_an_unexported_actor(monkeypatch):
    # C1: warned and rendered - the data is correct, only a by-name lookup is ambiguous.
    goes_on, warned, finished = _judge_level(monkeypatch, "refuse", [_LONE_ROW])
    assert goes_on is True and finished == []
    assert warned and "share their name with no clash" in warned[0]


def test_before_the_render_refuse_ends_the_run_when_a_second_exported_actor_shares_the_name(monkeypatch):
    goes_on, warned, finished = _judge_level(monkeypatch, "refuse", [
        {"export_name": "Cylinder_9", "problems": ["shared"], "shared_with_count": 2},
        {"export_name": "Cylinder_9", "problems": ["shared"], "shared_with_count": 2}])
    assert goes_on is False and finished[0][1]["outcome"] == "problems"


# --- actor names at the END of a render: the reports of the game worlds that ended during it ---

def _unnamed(name, spawned=True):
    return {"actor": "/L.L:PersistentLevel." + name, "name": name, "writers": ["tracked_actor"], "owners": ["world"],
            "spawned": spawned, "problems": "untagged", "reason": ""}


_NO_WARNINGS = {"shared_with_unwritten": 0, "tracker_and_actor": 0, "thermal_key": 0, "renamed": 0}


def _report(names=(), placed=()):
    rows = [_unnamed(n) for n in names] + [_unnamed(n, spawned=False) for n in placed]
    return {"schema": "2026-10-19.1", "world": "/L.L", "since_seq": 0, "objects": len(rows), "unnamed_count": len(rows),
            "unnamed": rows, "shared_count": 0, "shared": [], "warning_count": 0, "warning_counts": dict(_NO_WARNINGS),
            "warnings": {k: [] for k in _NO_WARNINGS}, "thermal_keys_judged": True}


class _Plugin:
    """The plugin's counters and reports as RsActorNameLibrary gives them: `started` / `ended` now,
    `reports` every report handed off so far (oldest first)."""

    def __init__(self, started, ended, reports=()):
        self.started, self.ended, self.reports, self.asked = started, ended, list(reports), []

    def library(self):
        plugin = self

        def ended_since(since):
            plugin.asked.append(since)
            import json
            return json.dumps({"worlds_started": plugin.started, "worlds_ended": plugin.ended, "since": since,
                               "dropped": 0, "reports": plugin.reports[since:]})
        return type("Lib", (), {"get_worlds_started": staticmethod(lambda: plugin.started),
                                "get_worlds_ended": staticmethod(lambda: plugin.ended),
                                "get_ended_world_actor_names": staticmethod(ended_since)})


def _finished_render(monkeypatch, mode, before, plugin, errors=None, success=True):
    """Run _on_mrq_finished(success) as the executor's delegate does, with the plugin's counters
    reading `before` when the render started and `plugin` now. Returns (_finish's status, its
    fields, the warning lines logged). `errors`, when given, collects the Error lines; `success`
    is what the executor reports."""
    _with_library(monkeypatch, plugin.library())
    warned, finished = [], []
    monkeypatch.setattr(seq.unreal, "log", lambda line: None, raising=False)
    monkeypatch.setattr(seq.unreal, "log_warning", warned.append, raising=False)
    monkeypatch.setattr(seq.unreal, "log_error", errors.append if errors is not None else (lambda line: None), raising=False)
    monkeypatch.setattr(seq, "_finish", lambda status, **fields: finished.append((status, fields)))
    monkeypatch.setattr(seq, "_ACTOR_NAMES_MODE", mode)
    monkeypatch.setattr(seq, "_EXPECTED_FRAMES", {"frames_expected": 120})
    monkeypatch.setattr(seq, "_WORLDS_BEFORE", before)
    seq._on_mrq_finished(None, success)
    assert len(finished) == 1, "ONE terminal path"
    return finished[0][0], finished[0][1], warned


def test_world_counters_with_a_plugin_that_has_no_such_function(monkeypatch):
    for library in (None, type("Lib", (), {}), type("Lib", (), {"get_worlds_started": staticmethod(lambda: 1)})):
        _with_library(monkeypatch, library)
        assert "no RsActorNameLibrary.get_worlds_started / get_worlds_ended" in seq._world_counters()["error"]
        assert "no RsActorNameLibrary.get_ended_world_actor_names" in seq._ended_world_names(0)["error"]


def test_world_counters_and_reports_a_call_or_json_that_fails_is_a_reason_not_a_crash(monkeypatch):
    def boom(*args):
        raise RuntimeError("boom")
    _with_library(monkeypatch, type("Lib", (), {"get_worlds_started": staticmethod(boom), "get_worlds_ended": staticmethod(boom)}))
    assert "failed: boom" in seq._world_counters()["error"]
    for read, needle in ((boom, "failed: boom"), (lambda since: "not json", "failed: "),
                         (lambda since: "[1, 2]", "are not a JSON object")):
        _with_library(monkeypatch, type("Lib", (), {"get_ended_world_actor_names": staticmethod(read)}))
        assert needle in seq._ended_world_names(3)["error"]
    # No count read before the render: nothing to ask from.
    assert "were not read before the render" in seq._ended_world_names(None)["error"]
    plugin = _Plugin(5, 5, [_report(), _report(["X"])])
    _with_library(monkeypatch, plugin.library())
    assert seq._world_counters() == {"started": 5, "ended": 5}
    assert seq._ended_world_names(1)["reports"] == [_report(["X"])] and plugin.asked == [1]


def test_render_finished_no_game_world_ran_is_a_plain_success_in_both_modes(monkeypatch):
    for mode in ("report", "refuse"):
        status, fields, warned = _finished_render(monkeypatch, mode, {"started": 1, "ended": 1}, _Plugin(1, 1, [_report(["Old"])]))
        assert status == "success" and warned == []
        assert fields == {"frames_expected": 120, "actor_names_end": {"outcome": "none", "headline": "", "worlds_started": 0,
                                                                      "worlds_ended": 0, "reports": []}}


def test_render_finished_reads_the_reports_since_the_count_before_the_render(monkeypatch):
    # An EARLIER world's report (with an unnamed actor) is not this render's: asked from 1.
    plugin = _Plugin(2, 2, [_report(["Old_C_0"]), _report()])
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 1, "ended": 1}, plugin)
    assert plugin.asked == [1]
    assert status == "success" and warned == [] and fields["actor_names_end"]["outcome"] == "clean"
    assert fields["actor_names_end"]["reports"] == [_report()]


def test_render_finished_report_mode_warns_and_the_success_result_says_which(monkeypatch):
    status, fields, warned = _finished_render(monkeypatch, "report", {"started": 4, "ended": 4},
                                              _Plugin(5, 5, [_report()] * 4 + [_report(["BP_Drone_C_1"])]))
    assert status == "success" and fields["frames_expected"] == 120
    end = fields["actor_names_end"]
    assert end["outcome"] == "problems" and end["reports"] == [_report(["BP_Drone_C_1"])]
    assert end["headline"] == warned[0] and "1 object(s)" in warned[0] and "BP_Drone_C_1" in warned[1]
    assert set(fields) == {"frames_expected", "actor_names_end"}, "ONE key for the judgement"


def test_render_finished_refuse_mode_fails_after_the_render_with_one_result_shape(monkeypatch):
    errors = []
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 0, "ended": 0},
                                              _Plugin(1, 1, [_report(placed=["ChildActor_CAT_0"])]), errors)
    assert status == "actor_names_error"
    # The judgement is under the same key a `report` success uses - and the pre-render refusal's
    # `actors` key (export names of the level's actors) is not written.
    assert set(fields) == {"outcome", "error", "frames_expected", "actor_names_end"}
    assert fields["outcome"] == "end_problems" and fields["error"] == warned[0]
    assert fields["actor_names_end"]["outcome"] == "problems"
    # ONE Error line after the Warnings, true of every finding.
    assert len(errors) == 1 and "the render has ENDED" in errors[0] and "one name for two objects" in errors[0]


def test_render_finished_not_judged_is_said_in_report_and_fails_in_refuse(monkeypatch):
    # The play world started with the render and is still up when the render finished.
    status, fields, warned = _finished_render(monkeypatch, "report", {"started": 4, "ended": 4}, _Plugin(5, 4))
    assert status == "success" and fields["actor_names_end"]["outcome"] == "unavailable"
    assert "one is still up as the render finishes" in fields["actor_names_end"]["headline"]
    assert warned == [fields["actor_names_end"]["headline"]]
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 4, "ended": 4}, _Plugin(5, 4))
    assert status == "actor_names_error" and fields["outcome"] == "end_unavailable" and fields["error"] == warned[0]
    assert "NOT judged" in fields["error"]
    # ...and so when the counters were never read before the render (an older plugin binary).
    status, fields, _ = _finished_render(monkeypatch, "refuse", {"error": "no such function"}, _Plugin(5, 5))
    assert status == "actor_names_error" and fields["outcome"] == "end_unavailable"
    status, fields, _ = _finished_render(monkeypatch, "refuse", None, _Plugin(5, 5))
    assert status == "actor_names_error" and fields["outcome"] == "end_unavailable"


def test_render_finished_a_judgement_that_raises_is_end_unavailable_and_still_finishes(monkeypatch):
    # end_summary is written never to raise; if it does, the run still writes its result and quits.
    def boom(*args):
        raise RuntimeError("boom")
    monkeypatch.setattr(seq._actor_names, "end_summary", boom)
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 0, "ended": 0}, _Plugin(1, 1, [_report()]))
    assert status == "actor_names_error" and fields["outcome"] == "end_unavailable"
    assert "judging them failed: RuntimeError('boom')" in fields["error"]
    assert fields["actor_names_end"]["outcome"] == "unavailable" and warned == [fields["error"]]
    status, fields, _ = _finished_render(monkeypatch, "report", {"started": 0, "ended": 0}, _Plugin(1, 1, [_report()]))
    assert status == "success" and fields["actor_names_end"]["outcome"] == "unavailable"


def test_render_failed_is_judged_for_names_and_stays_render_failed(monkeypatch):
    # A render the Movie Render Queue reports as FAILED can still have written frames, and names in
    # them: the result carries the judgement. The status stays render_failed and no `refuse` Error
    # is logged: the run fails on the render already.
    errors = []
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 0, "ended": 0},
                                              _Plugin(1, 1, [_report(["X"], ["Gate"])]), errors, success=False)
    assert status == "render_failed" and fields["error"] == "MRQ executor reported failure"
    assert fields["actor_names_end"]["outcome"] == "problems" and "outcome" not in fields
    assert errors == [] and len(warned) >= 1
    # Not judged: said in the result too.
    status, fields, warned = _finished_render(monkeypatch, "refuse", {"started": 0, "ended": 0}, _Plugin(1, 0),
                                              errors, success=False)
    assert status == "render_failed" and fields["actor_names_end"]["outcome"] == "unavailable" and errors == []
    # No game world ran (a render that never got going): the error, and the judgement that says so.
    status, fields, warned = _finished_render(monkeypatch, "report", {"started": 0, "ended": 0}, _Plugin(0, 0),
                                              errors, success=False)
    assert status == "render_failed" and warned == []
    assert fields == {"error": "MRQ executor reported failure",
                      "actor_names_end": {"outcome": "none", "headline": "", "worlds_started": 0, "worlds_ended": 0,
                                          "reports": []}}


def test_build_only_under_refuse_on_a_deferred_level_says_a_render_would_judge_them_at_its_end(monkeypatch):
    goes_on, warned, finished = _judge_level(monkeypatch, "refuse", [_CHILD_ROW])
    assert goes_on is True
    finished.clear()
    seq._finish_build_only("refuse", seq._actor_names.summarize({"rows": [_CHILD_ROW]}))
    assert finished == [("build_only", {"actor_names_deferred": 1})]
    assert any("a run that renders would render this level and judge them at the end of the render" in w for w in warned)
    # In report mode, or with nothing deferred: build_only as before.
    finished.clear()
    seq._finish_build_only("report", seq._actor_names.summarize({"rows": [_CHILD_ROW]}))
    seq._finish_build_only("refuse", seq._actor_names.summarize({"rows": []}))
    assert finished == [("build_only", {}), ("build_only", {})]


# --- fps: run_from_json refuses a fractional rate itself (run without validate_json, as `py sequence.py`) ---

import json
import pytest


def _run_from_json(monkeypatch, tmp_path, fps):
    """run_from_json, build only, on a config with this fps; the engine steps are stand-ins and
    create_sequence makes no sequence. Returns (_finish's calls, the fps create_sequence was given or None)."""
    cfg = tmp_path / "c.json"
    cfg.write_text(json.dumps({"sequence_settings": {"level_path": "/Game/M", "sequence_path": "/Game/S/Seq",
                                                     "fps": fps}}))
    finished, created = [], []
    monkeypatch.setattr(seq, "_finish", lambda status, **fields: finished.append((status, fields)))
    monkeypatch.setattr(seq, "load_level", lambda path: True)
    monkeypatch.setattr(seq, "_warn_if_dilation_exceeds_world_settings", lambda dilation: None)
    monkeypatch.setattr(seq, "create_sequence", lambda path, length, f, **kw: created.append(f))
    seq.run_from_json(str(cfg))
    return finished, (created[0] if created else None)


@pytest.mark.parametrize("fps", [29.97, 0.5, True, 0, "30"])
def test_run_from_json_refuses_an_fps_that_is_not_a_positive_whole_number(monkeypatch, tmp_path, fps):
    finished, created = _run_from_json(monkeypatch, tmp_path, fps)
    assert created is None
    assert len(finished) == 1 and finished[0][0] == "config_error"
    assert "fps" in finished[0][1]["error"] and "whole number" in finished[0][1]["error"]


def test_run_from_json_hands_the_engine_an_int_fps(monkeypatch, tmp_path):
    finished, created = _run_from_json(monkeypatch, tmp_path, 30.0)
    assert created == 30 and type(created) is int
    assert finished[0][0] == "build_error"      # create_sequence's stand-in made no sequence


# --- the WorldSettings clamp warning names the key's time on the timeline the render uses ---

def test_dilation_clamp_warning_gives_the_keys_time_on_the_render_timeline(monkeypatch):
    # (0 s, 0.5), (5 s, 50) over 10 s: 50 is above the default 20x clamp. The render's timeline is world time
    # (world_keys()), so the key is at 5 s; placed_keys(), the pre-compression model no render uses, said 10 s.
    warned = []

    def no_world(cls):
        raise RuntimeError("no editor world")

    monkeypatch.setattr(seq, "unreal", type("U", (), {"log": staticmethod(lambda m: None),
                                                      "log_warning": staticmethod(warned.append),
                                                      "UnrealEditorSubsystem": object,
                                                      "get_editor_subsystem": staticmethod(no_world)}))
    dilation = seq.DilationMap.from_config([{"time": 0.0, "value": 0.5}, {"time": 5.0, "value": 50.0}], 10.0)
    seq._warn_if_dilation_exceeds_world_settings(dilation)
    assert len(warned) == 1 and "50.0" in warned[0]
    assert "t=5.000s" in warned[0]
