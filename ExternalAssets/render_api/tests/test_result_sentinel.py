import importlib.util, json, pathlib, pytest

_MOD = pathlib.Path(__file__).resolve().parents[1] / "run_workflow.py"
spec = importlib.util.spec_from_file_location("run_workflow", _MOD)
rw = importlib.util.module_from_spec(spec); spec.loader.exec_module(rw)


def test_missing_sentinel_is_failure(tmp_path):
    # Editor crashed/hung without writing a result.
    rc, msg = rw.evaluate_result(tmp_path / "nope.json", editor_returncode=0)
    assert rc != 0 and "no result" in msg.lower()


def test_status_success_is_zero(tmp_path):
    # The REAL success sentinel carries only frames_expected — sequence.py
    # finishes inside the editor and cannot know what landed on disk. The old
    # fixture here also carried a frames_written key no writer has ever
    # emitted, so this file kept passing while every real run printed
    # "None/318 frames" (fixed 2026-08-17).
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 120}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc == 0


def test_success_message_numerator_is_the_callers_disk_count(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 318}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=318)
    assert rc == 0
    assert "(318/318 frames)" in msg
    assert "None" not in msg


def test_success_without_a_count_says_unknown_not_none(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 318}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc == 0
    assert "(?/318 frames)" in msg
    assert "None" not in msg


def test_success_with_every_expected_frame_on_disk_passes(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 120}))
    assert rw.evaluate_result(p, editor_returncode=0, frames_rendered=120) == (0, "status=success (120/120 frames)")


@pytest.mark.parametrize("on_disk", [0, 119, 121])
def test_success_with_a_different_frame_count_on_disk_fails_naming_both(tmp_path, on_disk):
    # The sentinel is written inside the editor, which cannot see the output tree: a success whose
    # frames are not all there (or are not the only ones there) is not a success.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 120}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=on_disk)
    assert rc == 1
    assert f"{on_disk} frame(s) are on disk where the result file expects 120" in msg


def test_success_with_a_nonzero_exit_and_every_frame_on_disk_passes(tmp_path):
    # Result first: the result file and the frames on disk decide, not the exit status.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 120}))
    rc, msg = rw.evaluate_result(p, editor_returncode=5, frames_rendered=120)
    assert rc == 0 and msg.startswith("status=success (120/120 frames)")
    rc, msg = rw.evaluate_result(p, editor_returncode=5, frames_rendered=7)
    assert rc == 1 and "7 frame(s) are on disk where the result file expects 120" in msg
    assert "the editor then exited 5" in msg


def test_status_failure_is_nonzero_and_reports_error(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "render_failed", "error": "MRQ executor reported failure"}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc != 0 and "MRQ executor reported failure" in msg


def test_actor_names_error_is_failure_and_says_what_and_how(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({
        "status": "actor_names_error",
        "error": "actor names: 2 of 9 exported actor(s) of the level have a naming problem, and this "
                 "render's outputs will carry it (untagged 2)",
        "actors": ["StaticMeshActor_4", "BP_Truck_C_1"], "outcome": "problems"}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc != 0
    assert "NOT rendered" in msg and '"refuse"' in msg and "untagged 2" in msg
    assert "StaticMeshActor_4, BP_Truck_C_1" in msg
    assert "rs.ActorNames.Tag" in msg and "tag_actor_names.py" in msg and '"report"' in msg
    assert "render did not succeed" not in msg          # its own message, not the generic one
    # NOT AUDITED (the audit was refused, the call failed, an older plugin binary): naming the
    # level's actors would not help, and the message must not say it would.
    for outcome in ("refused", "unavailable"):
        p.write_text(json.dumps({"status": "actor_names_error", "outcome": outcome,
                                 "error": "actor names: the level's names were NOT audited - why"}))
        rc, msg = rw.evaluate_result(p, editor_returncode=0)
        assert rc != 0 and "Listed" not in msg and "NOT audited - why" in msg
        assert "could not be audited at all" in msg and "older than the check" in msg
        assert "Name the level's actors" not in msg and "rs.ActorNames.Tag" not in msg and '"report"' in msg


def _unnamed(name, problems="untagged", spawned=True, reason=""):
    return {"actor": "/L.L:PersistentLevel." + name, "name": name, "writers": ["tracked_actor"], "owners": ["world"],
            "spawned": spawned, "problems": problems, "reason": reason}


def _shared(name, namespace="folder|D:/Saved/RS/Render_1"):
    return {"name": name, "namespace": namespace, "actor_count": 2,
            "actors": [{"actor": "/L.L:PersistentLevel.%s_%d" % (name, i), "writers": ["sensor_host"],
                        "owners": ["controller"]} for i in range(2)]}


def _end(outcome, headline="", unnamed=(), shared=()):
    """A result file's `actor_names_end` (actor_names.end_result_fields) with one report."""
    report = {"unnamed_count": len(unnamed), "unnamed": list(unnamed), "shared_count": len(shared),
              "shared": list(shared)}
    return {"actor_names_end": {"outcome": outcome, "headline": headline, "worlds_started": 1, "worlds_ended": 1,
                                "reports": [report] if outcome in ("clean", "problems") else []}}


_CHILD_REASON = "a child actor: name it in the play world with Set RS Name"


def test_end_problems_is_failure_and_says_the_level_was_rendered(tmp_path):
    # sequence_settings.actor_names = "refuse", judged when the render had FINISHED: actors the
    # level created while it played were written while one usable RS_Name tag did not name them.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({
        "status": "actor_names_error", "outcome": "end_problems", "frames_expected": 120,
        "error": "actor names: the 1 game world(s) that ended during this render wrote 2 object(s) under a name that "
                 "one usable RS_Name tag of its own did not give",
        **_end("problems", "h", [_unnamed("BP_Drone_C_1"), _unnamed("Crate", "multi")])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 1
    assert "the level WAS rendered (120/120 frames are on disk)" in msg and "NOT rendered" not in msg
    assert '"refuse"' in msg and "wrote 2 object(s)" in msg
    assert "Listed: 'BP_Drone_C_1' (untagged; created at runtime), 'Crate' (multi; created at runtime)." in msg
    assert "Set RS Name" in msg and "in the Blueprint that creates them" in msg
    assert "from its parent (Get RS Name of the parent plus a suffix)" in msg
    assert 'set actor_names to "report"' in msg
    # A level tagger does not reach these actors: the level's remedy must not be offered.
    assert "rs.ActorNames.Tag" not in msg and "tag_actor_names.py" not in msg
    assert "render did not succeed" not in msg
    # Without the caller's disk count the message does not invent one.
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc == 1 and "(?/120 frames are on disk)" in msg and "None" not in msg


def test_end_problems_lists_ten_names_and_counts_the_rest(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "actor_names_error", "outcome": "end_problems", "frames_expected": 5,
                             "error": "actor names: 64 object(s)", **_end("problems", "h", [_unnamed(f"U{i}") for i in range(64)])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=5)
    assert rc == 1 and "Listed: 'U0' (untagged; created at runtime), " in msg
    assert "'U9' (untagged; created at runtime), and 54 more listed." in msg and "U10" not in msg


def test_end_problems_with_a_misshapen_judgement_still_fails_and_invents_no_name(tmp_path):
    p = tmp_path / "r.json"
    for end in (None, "x", {"outcome": "problems"}, {"outcome": "problems", "reports": "x"},
                {"outcome": "problems", "reports": ["x", {"unnamed": "x"}, {"unnamed": ["y"]}]}):
        p.write_text(json.dumps({"status": "actor_names_error", "outcome": "end_problems", "frames_expected": 5,
                                 "error": "actor names: 3 object(s)", "actor_names_end": end}))
        rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=5)
        assert rc == 1 and "Listed" not in msg and "None" not in msg and "3 object(s)" in msg
        # Nothing says which kind: both actor remedies.
        assert "in the Blueprint that creates them" in msg and "rs.ActorNames.Tag" in msg
    # An entry without a name is not listed; one not created at runtime gets the level's remedy.
    p.write_text(json.dumps({"status": "actor_names_error", "outcome": "end_problems", "frames_expected": 5,
                             "error": "actor names: 1 object(s)",
                             "actor_names_end": {"outcome": "problems", "reports": [{"unnamed": [{"problems": "untagged"}]}]}}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=5)
    assert rc == 1 and "Listed" not in msg and "rs.ActorNames.Tag" in msg and "in the Blueprint that creates them" not in msg


def test_end_unavailable_is_failure_and_does_not_say_naming_would_help_or_that_frames_exist(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({
        "status": "actor_names_error", "outcome": "end_unavailable", "frames_expected": 120,
        "error": "actor names: the names this render's outputs wrote were NOT judged - 1 game world(s) started during "
                 "the render and 0 ended: one is still up as the render finishes",
        **_end("unavailable", "h")}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=0)
    assert rc == 1
    # The Movie Render Queue can report a finished render that never ran: no claim of frames.
    assert "the render has ENDED (0/120 frames counted; what it wrote, if anything, is on disk)" in msg
    assert "WAS rendered" not in msg and "frames are on disk" not in msg
    assert "NOT judged - 1 game world(s)" in msg
    assert "could not be judged at all" in msg and "see the reason above" in msg and '"report"' in msg
    assert "Listed" not in msg and "Set RS Name" not in msg and "rs.ActorNames.Tag" not in msg


def test_end_problems_of_the_level_and_shared_names_say_where_to_name_them(tmp_path):
    # `refuse`, judged at the end: the play world wrote a PLACED actor under a name no usable tag
    # gave — a child actor of a placed parent, named only in the editor world — and nothing
    # created at runtime. The message lists it with its reason and the level's remedies.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({
        "status": "actor_names_error", "outcome": "end_problems", "frames_expected": 120, "error": "actor names: 2",
        **_end("problems", "h", [_unnamed("ChildActor_CAT_0", spawned=False, reason=_CHILD_REASON),
                                 _unnamed("Gate", spawned=False)])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 1 and "the level WAS rendered (120/120 frames are on disk)" in msg
    assert ("Listed: 'ChildActor_CAT_0' (untagged; %s), 'Gate' (untagged)." % _CHILD_REASON) in msg
    assert "in the play world" in msg and "the reason listed with" in msg
    assert "before the plugin takes it in" in msg and "but not once the plugin holds its name" in msg
    assert "rs.ActorNames.Tag" in msg and "save the level" in msg
    assert "in the Blueprint that creates them" not in msg and "Shared:" not in msg
    # A shared name alone: listed with its namespace, its remedy only.
    p.write_text(json.dumps({
        "status": "actor_names_error", "outcome": "end_problems", "frames_expected": 120, "error": "actor names: shared",
        **_end("problems", "h", shared=[_shared("Drone")])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 1 and "Shared: 'Drone' (2 objects in folder|D:/Saved/RS/Render_1)." in msg and "Listed" not in msg
    assert "its own RS_Name" in msg and "Set RS Name with make_unique" in msg
    assert "in the Blueprint that creates them" not in msg and "rs.ActorNames.Tag" not in msg
    # All three: all listed, all remedies.
    p.write_text(json.dumps({
        "status": "actor_names_error", "outcome": "end_problems", "frames_expected": 120, "error": "actor names: all",
        **_end("problems", "h", [_unnamed("BP_Drone_C_1"), _unnamed("Gate", spawned=False)], [_shared("Van")])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 1 and "Listed: 'BP_Drone_C_1' (untagged; created at runtime), 'Gate' (untagged)." in msg
    assert "Shared: 'Van' (2 objects" in msg
    assert "in the Blueprint that creates them" in msg and "rs.ActorNames.Tag" in msg and "its own RS_Name" in msg


def test_success_in_report_mode_says_what_the_end_of_the_render_found(tmp_path):
    # "report": the render is a success, and the message carries what the end of the render found.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 120,
                             **_end("problems", "actor names: found", [_unnamed("BP_Drone_C_1"), _unnamed("Crate", "multi")])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 0 and msg.startswith("status=success (120/120 frames); actor names: found: ")
    assert "'BP_Drone_C_1' (untagged; created at runtime), 'Crate' (multi; created at runtime)" in msg
    assert "Set RS Name" in msg and '"refuse"' in msg and "rs.ActorNames.Tag" not in msg
    # Actors of the level and a shared name, each with its remedy.
    p.write_text(json.dumps({"status": "success", "frames_expected": 120,
                             **_end("problems", "actor names: found",
                                    [_unnamed("ChildActor_CAT_0", spawned=False, reason=_CHILD_REASON)], [_shared("Van")])}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 0 and ("'ChildActor_CAT_0' (untagged; %s)" % _CHILD_REASON) in msg and "; shared: 'Van' (2 objects" in msg
    assert "in the play world" in msg and "its own RS_Name" in msg and "in the Blueprint that creates them" not in msg
    # Not judged: said too, and still a success.
    p.write_text(json.dumps({"status": "success", "frames_expected": 120,
                             **_end("unavailable", "actor names: the names this render's outputs wrote were NOT judged - why")}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
    assert rc == 0 and msg == ("status=success (120/120 frames); actor names: the names this render's outputs wrote "
                               "were NOT judged - why")
    # Nothing found (clean), no game world ran (none), or no judgement at all: the message is as it always was.
    for extra in ({}, _end("clean"), _end("none"), {"actor_names_end": "x"}):
        p.write_text(json.dumps({"status": "success", "frames_expected": 120, **extra}))
        rc, msg = rw.evaluate_result(p, editor_returncode=0, frames_rendered=120)
        assert rc == 0 and msg == "status=success (120/120 frames)"


def test_build_only_status_is_success(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "build_only"}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc == 0


@pytest.mark.parametrize("editor_rc", [5, -1073741819])
def test_success_sentinel_decides_over_a_nonzero_editor_exit(tmp_path, editor_rc):
    # An editor can exit nonzero after a clean render and a clean shutdown: the
    # result file decides, and the message states the exit status.
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "success", "frames_expected": 5}))
    rc, msg = rw.evaluate_result(p, editor_returncode=editor_rc, frames_rendered=5)
    assert rc == 0
    assert msg.startswith("status=success (5/5 frames)")
    assert f"the editor then exited {editor_rc}" in msg


def test_failed_sentinel_with_a_nonzero_editor_exit_is_judged_on_the_sentinel(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "error", "error": "boom"}))
    rc, msg = rw.evaluate_result(p, editor_returncode=3)
    assert rc == 1 and "status='error'" in msg and "the editor then exited 3" in msg


@pytest.mark.parametrize("editor_rc", [3, 125])
def test_no_sentinel_with_a_nonzero_editor_exit_fails_with_that_status(tmp_path, editor_rc):
    rc, msg = rw.evaluate_result(tmp_path / "nope.json", editor_returncode=editor_rc)
    assert rc == editor_rc
    assert "no result file" in msg and f"exited nonzero ({editor_rc})" in msg


def test_unreadable_sentinel_keeps_the_editors_nonzero_status(tmp_path):
    p = tmp_path / "r.json"
    p.write_text("{not json")
    assert rw.evaluate_result(p, editor_returncode=125)[0] == 125
    assert rw.evaluate_result(p, editor_returncode=0)[0] == 1


def test_build_only_with_rows_left_to_the_end_says_so(tmp_path):
    p = tmp_path / "r.json"
    p.write_text(json.dumps({"status": "build_only", "actor_names_deferred": 2}))
    rc, msg = rw.evaluate_result(p, editor_returncode=0)
    assert rc == 0
    assert ("2 actor(s) are named in the play world or not at all: under \"refuse\" a run that renders would render "
            "this level and judge them at the end of the render; --no-render judged nothing of them") in msg
    p.write_text(json.dumps({"status": "build_only"}))
    assert rw.evaluate_result(p, editor_returncode=0) == (0, "status=build_only ")
