"""Pure-logic tests for actor_names.py: what a render is told about the level's actor names, and
when a `refuse` run ends — before the render (the level's audit) and when it has finished (the
reports of the game worlds that ended during it). The audit and the reports are the plugin's C++
and are tested there; the engine side (sequence.py asking for them) is covered by
tests/test_sequence_pure.py against a fake `unreal`, and by headless editor runs.

Run (from the plugin root):
    python3 -m pytest -q -p no:cacheprovider ExternalAssets/render_api/tests/test_actor_names.py
"""
import subprocess
import sys
from pathlib import Path

import pytest

import actor_names as an

_DIR = Path(__file__).resolve().parents[1]


def row(export_name, problems=(), **more):
    base = {"export_name": export_name, "name": export_name, "problems": list(problems), "label": "", "wanted": "",
            "rs_names": [], "spawned": False, "shared_with_count": 0}
    base.update(more)
    return base


def audit(rows=(), level_mark="", **more):
    base = {"verdict": "problems" if any(r["problems"] for r in rows) else "clean", "error": "", "level_mark": level_mark,
            "rows": list(rows), "not_loaded": 0, "not_loaded_sublevels": 0, "not_loaded_actors": 0, "dropped_sublevels": []}
    base.update(more)
    return base


def test_imports_without_unreal():
    code = ("import sys; sys.path.insert(0, %r); import actor_names; "
            "assert 'unreal' not in sys.modules" % str(_DIR))
    done = subprocess.run([sys.executable, "-I", "-c", code], capture_output=True, text=True)
    assert done.returncode == 0, done.stderr


# --- a clean level ---

def test_clean_level_has_no_warning_lines_and_one_quiet_line():
    s = an.summarize(audit([row("Truck"), row("Drone")]))
    assert s.outcome == "clean" and s.lines == [] and s.headline == "" and s.actors == []
    assert s.quiet == "actor names: 2 exported actor(s) of the level, none with a naming problem for this render"


def test_empty_level_is_clean():
    s = an.summarize(audit([]))
    assert s.outcome == "clean" and s.lines == [] and "0 exported actor(s)" in s.quiet


# --- each kind ---

def test_untagged_says_the_name_it_exports_under_and_the_name_a_stamp_would_give():
    s = an.summarize(audit([row("StaticMeshActor_4", ["untagged"], label="Main Crate", wanted="Main_Crate"), row("Truck")]))
    assert s.outcome == "problems"
    assert s.headline == ("actor names: 1 of 2 exported actor(s) of the level have a naming problem, and this render's "
                          "outputs will carry it (untagged 1)")
    assert s.lines[0] == s.headline
    assert s.lines[1] == "  untagged (exported under the internal name): 'StaticMeshActor_4' (a stamp would name it 'Main_Crate')"
    assert s.lines[-1] == "  " + an.REMEDY
    assert "rs.ActorNames.Tag" in an.REMEDY and "tag_actor_names.py" in an.REMEDY and "save" in an.REMEDY
    assert s.actors == ["StaticMeshActor_4"] and s.quiet == ""


def test_refused_says_what_the_tag_holds():
    s = an.summarize(audit([row("Actor_7", ["refused"], rs_names=["Truck 1"])]))
    assert s.lines[1] == "  refused (an RS_Name tag is there and is not usable): 'Actor_7' (its tag says 'Truck 1')"


def test_multi():
    s = an.summarize(audit([row("First", ["multi"], rs_names=["First", "Second"])]))
    assert s.lines[1] == "  multi (several RS_Name tags; the first one decides): 'First'"


def test_shared_is_said_once_per_name_with_how_many_actors():
    rows = [row("Truck", ["shared"], shared_with_count=2), row("truck", ["shared"], shared_with_count=2),
            row("Truck", ["shared"], shared_with_count=2), row("Crate", ["shared"], shared_with_count=1),
            row("Crate", ["shared"], shared_with_count=1)]
    s = an.summarize(audit(rows))
    assert "(shared 5)" in s.headline and "5 of 5" in s.headline            # the count is of ACTORS
    assert s.lines[1] == ("  shared (one name for two or more actors written in one namespace by writers that clash): "
                          "'Crate' (under one name with 1 other actor(s)); 'Truck' (under one name with 2 other actor(s))")
    assert s.actors == ["Crate", "Truck"]


def test_a_spawned_row_counts_like_a_placed_one():
    s = an.summarize(audit([row("BP_Drone_C_3", ["untagged"], spawned=True)]))
    assert s.outcome == "problems" and "(untagged 1)" in s.headline
    assert s.lines[1].endswith("'BP_Drone_C_3'")                             # nothing to stamp it with: no `wanted`


def test_one_actor_with_two_problems_is_one_actor_and_is_listed_under_each():
    s = an.summarize(audit([row("Crate", ["untagged", "shared"], wanted="Box", shared_with_count=1),
                            row("Crate", ["shared"], shared_with_count=1)]))
    assert "2 of 2" in s.headline and "(untagged 1, shared 2)" in s.headline
    assert [line.split(":")[0].strip() for line in s.lines[1:3]] == [
        "untagged (exported under the internal name)", "shared (one name for two or more actors written in one namespace by writers that clash)"]
    assert s.actors == ["Crate"]


# --- a name an exported actor shares only with actors nothing exports (C1): at most one output carries it,
# so the data is correct, and a by-name lookup is ambiguous. Warned, never refused ---
#
# The plugin's audit marks such a row `shared_with_unexported` and does NOT put `shared` in its
# problems (FRsActorNameRow::bSharedWithUnexported); a name two or more actors are written under in
# one namespace (the plugin's FRsNameRegistry::WillWrite / PredictNamespaces) is `shared` as before.

MARKER = "/Game/Maps/Yard.Yard:PersistentLevel.TargetPoint_3"


def _lone(name="Cylinder_9", problems=(), **more):
    more.setdefault("shared_with", [MARKER])
    return row(name, problems, shared_with_unexported=True, shared_with_count=len(more["shared_with"]), **more)


def test_a_name_shared_only_with_actors_nothing_exports_is_warned_and_not_refused():
    s = an.summarize(audit([_lone(), row("Truck")]))
    assert s.outcome == "ambiguous"
    assert an.should_refuse("refuse", s) is False and an.should_refuse("report", s) is False
    assert s.headline == ("actor names: 1 of 2 exported actor(s) of the level share their name with no clash: no two "
                          "actors under each such name are written in one namespace by writers that clash (a sharer only "
                          "another namespace or only a play-time route reaches, an actor beside a tracker, or a "
                          "thermal-level key is not a clash), so the data is correct, but a "
                          "by-name lookup (find_sensor host_name, find_actors rs_name) cannot tell them apart")
    assert s.lines == [s.headline,
                       "  %s, 1 actor(s): 'Cylinder_9' (with '%s')" % (an.SHARED_UNEXPORTED_KIND, MARKER),
                       "  " + an.REMEDY_SHARED_UNEXPORTED]
    # Warned: no quiet line; and a refusal is not about it.
    assert s.quiet == "" and s.actors == [] and s.deferred == 0 and s.ambiguous == 1


def test_the_unexported_share_line_says_how_many_others_and_caps_the_names():
    rows = [_lone("Lamp_%d" % i, shared_with=[MARKER, MARKER + "_b"]) for i in range(5)]
    s = an.summarize(audit(rows))
    assert s.outcome == "ambiguous" and "5 of 5" in s.headline
    assert s.lines[1] == ("  %s, 5 actor(s): 'Lamp_0' (with '%s' and 1 more); 'Lamp_1' (with '%s' and 1 more); "
                          "'Lamp_2' (with '%s' and 1 more); and 2 more" % (an.SHARED_UNEXPORTED_KIND, MARKER, MARKER, MARKER))


def test_an_unexported_share_beside_a_problem_is_said_and_the_problem_refuses():
    s = an.summarize(audit([_lone(), row("Actor_1", ["untagged"], wanted="Lamp")]))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True
    assert s.headline.endswith("(untagged 1); 1 more shares its name with no clash (not a problem)")
    assert "  %s, 1 actor(s): 'Cylinder_9' (with '%s')" % (an.SHARED_UNEXPORTED_KIND, MARKER) in s.lines
    assert s.lines[-2:] == ["  " + an.REMEDY, "  " + an.REMEDY_SHARED_UNEXPORTED]
    assert s.actors == ["Actor_1"]                                            # what the refusal is about


def test_an_unexported_share_beside_rows_judged_at_the_end_stays_deferred():
    s = an.summarize(audit([CHILD, _lone()]))
    assert s.outcome == "deferred" and an.should_refuse("refuse", s) is False and s.ambiguous == 1
    assert "  %s, 1 actor(s): 'Cylinder_9' (with '%s')" % (an.SHARED_UNEXPORTED_KIND, MARKER) in s.lines


def test_a_child_judged_at_the_end_whose_name_an_unexported_actor_carries_is_still_judged_at_the_end():
    # The plugin does not let an unexported share keep a child from play_world_only; the row says both.
    child = dict(CHILD, shared_with_unexported=True, shared_with_count=1, shared_with=[MARKER])
    s = an.summarize(audit([child]))
    assert s.outcome == "deferred" and an.should_refuse("refuse", s) is False
    assert s.deferred == 1 and s.ambiguous == 1


def test_a_name_two_exported_actors_share_is_still_refused():
    rows = [row("Cylinder_9", ["shared"], shared_with_count=2), row("Cylinder_9", ["shared"], shared_with_count=2)]
    s = an.summarize(audit(rows))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True and "(shared 2)" in s.headline
    assert s.ambiguous == 0


def test_an_incomplete_audit_beside_an_unexported_share_stays_incomplete_and_says_both():
    s = an.summarize(audit([_lone()], verdict="incomplete", not_loaded=2, not_loaded_actors=2))
    assert s.outcome == "incomplete" and an.should_refuse("refuse", s) is False
    assert "INCOMPLETE" in s.lines[0] and "  " + an.REMEDY_SHARED_UNEXPORTED in s.lines


def test_a_row_from_a_plugin_older_than_the_split_is_refused_as_before():
    # A plugin binary older than the split writes no `shared_with_unexported`: it put `shared` in the
    # problems of every row whose name another actor carried, exported or not. Read as it is: refused.
    old = [row("Truck", ["shared"], shared_with_count=1), row("Truck", ["shared"], shared_with_count=1)]
    s = an.summarize(audit(old))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True and "(shared 2)" in s.headline
    assert s.ambiguous == 0


# --- one row carrying two kinds is one actor (F3) ---

def test_an_untagged_row_that_is_also_ambiguous_is_counted_once():
    both = _lone("Actor_1", problems=["untagged"], wanted="Lamp")
    s = an.summarize(audit([both]))
    assert s.outcome == "problems"
    assert s.headline == ("actor names: 1 of 1 exported actor(s) of the level have a naming problem, and this render's "
                          "outputs will carry it (untagged 1)")                # no "1 more": it is the same actor
    assert "  %s, 1 actor(s): 'Actor_1' (with '%s')" % (an.SHARED_UNEXPORTED_KIND, MARKER) in s.lines
    assert s.ambiguous == 1


def test_a_problem_row_that_is_also_ambiguous_beside_an_ambiguous_only_row_says_one_more():
    s = an.summarize(audit([_lone("Actor_1", problems=["untagged"]), _lone("Cylinder_9")]))
    assert s.headline.endswith("(untagged 1); 1 more shares its name with no clash (not a problem)")
    assert "2 of 2" not in s.headline and "1 of 2" in s.headline


def test_a_row_judged_at_the_end_that_is_also_ambiguous_is_counted_once():
    child = dict(CHILD, shared_with_unexported=True, shared_with_count=1, shared_with=[MARKER])
    s = an.summarize(audit([child]))
    assert s.outcome == "deferred" and "more" not in s.headline
    s2 = an.summarize(audit([child, _lone("Cylinder_9")]))
    assert s2.headline.endswith("; 1 more shares its name with no clash (not a problem)")
    assert "1 of 2 exported actor(s)" in s2.headline


# --- an actor no saved tag of the level can name: its own reason, never the Tag remedy ---

# `play_world_only`: the plugin's per-row fact (FRsActorNameRow::IsPlayWorldOnly) — a child actor,
# audited before play, whose name reaches only outputs a world recording judges.
CHILD = row("ChildActor_GEN_1", ["untagged"], wanted="StaticMeshActor0", unnameable=True, play_world_only=True,
            unnameable_reason="a child actor: its parent's component creates it again from its template whenever the "
                              "parent's Construction Script runs and when the level is duplicated for play-in-editor, "
                              "so a tag set on it by hand does not last (in a level duplicated for play-in-editor - what "
                              "a Movie Render Queue render plays - the child is created again from its template and a "
                              "placed parent's Construction Script does not run again, so a tag set on it in the editor "
                              "world, by hand or by that script, is not in the play world; name it in the play world with "
                              "Set RS Name before the plugin takes it in: its parent's BeginPlay usually does, but not "
                              "once the plugin holds its name, which a recording that writes it or a segmentation sensor "
                              "that registered it does, and Set RS Name says why when it refuses; or give it a saved "
                              "name, which passes the check before a render too: a tag in its parent Blueprint's Child "
                              "Actor Template, one name per parent class, which suits a parent placed once, or a name "
                              "in the child class's defaults, one name per child class)")


def _unnameable(name, problems, **more):
    # As the plugin sets it: play_world_only only when the problems are untagged / refused / multi.
    more.setdefault("play_world_only", all(k in ("untagged", "refused", "multi") for k in problems))
    return row(name, problems, unnameable=True, unnameable_reason=CHILD["unnameable_reason"], **more)


# A shared unnameable row is still a problem BEFORE the render (the end-of-render lists do not
# judge shared names), so it is listed with its reason - never with a stamp.
SHARED_CHILD = _unnameable("ChildActor_GEN_1", ["untagged", "shared"], shared_with_count=1)
SHARED_CHILD_TWIN = _unnameable("ChildActor_GEN_1", ["shared"], shared_with_count=1)


def test_an_unnameable_actor_is_listed_with_its_reason_not_with_a_stamp():
    s = an.summarize(audit([SHARED_CHILD, SHARED_CHILD_TWIN]))
    assert s.outcome == "problems" and "(untagged 1, shared 2)" in s.headline
    assert "a stamp would name it" not in " ".join(s.lines)
    assert s.lines[1] == ("  untagged (exported under the internal name): 'ChildActor_GEN_1' (%s)" % CHILD["unnameable_reason"])
    assert "name it in the play world with Set RS Name" in s.lines[1]
    # Only the remedy that can work: a Tag cannot.
    assert s.lines[-1] == "  " + an.REMEDY_UNNAMEABLE and "  " + an.REMEDY not in s.lines
    assert "NOT fixed by rs.ActorNames.Tag" in an.REMEDY_UNNAMEABLE


def test_nameable_and_unnameable_actors_each_get_their_remedy():
    s = an.summarize(audit([SHARED_CHILD, SHARED_CHILD_TWIN,
                            row("Actor_1", ["untagged"], wanted="Lamp")]))
    assert s.lines[-2:] == ["  " + an.REMEDY, "  " + an.REMEDY_UNNAMEABLE]
    assert "'Actor_1' (a stamp would name it 'Lamp')" in s.lines[1]


# --- an unnameable row whose only problems are untagged / refused / multi: only the play world
# can name it, so the check before the render warns, and the end of the render judges it ---
#
# Owner's decision 2026-10-14: such a row (a child actor of a placed parent, untagged in the
# editor world and named from its parent's BeginPlay) can never pass the check before the
# render, whatever the play world does - so that check no longer refuses it.

def test_an_unnameable_untagged_row_alone_is_judged_at_the_end_not_refused():
    s = an.summarize(audit([CHILD, row("Truck")]))
    assert s.outcome == "deferred"
    assert an.should_refuse("refuse", s) is False and an.should_refuse("report", s) is False
    # Warned (it is not clean: no quiet line, warning lines), and it is not a refusal's actor.
    assert s.lines and s.lines[0] == s.headline and s.quiet == "" and s.actors == []


def test_the_judged_at_the_end_lines():
    s = an.summarize(audit([CHILD, row("Truck")]))
    # NOTE: "not named by ONE usable tag": a `multi` row carries usable tags, several of them.
    assert s.headline == ("actor names: 1 of 2 exported actor(s) of the level are not named by one usable RS_Name tag "
                          "in the editor world and no saved tag of this level can name them: they are named in the play "
                          "world or not at all, and the end of the render judges them")
    # The kind in the plugin's own words (its command-line check lists such rows as "named in the
    # play world or not at all; a recording judges them").
    assert s.lines[1] == ("  named in the play world or not at all; the end of the render judges them, 1 actor(s): "
                          "'ChildActor_GEN_1' (untagged; %s)" % CHILD["unnameable_reason"])
    assert s.lines[2] == "  " + an.REMEDY_DEFERRED and len(s.lines) == 3
    assert an.REMEDY_DEFERRED == (
        "the end of the render judges them, on what its recording wrote: under \"refuse\" the run fails at its end, "
        "after the full render, unless the play world names them - Set RS Name before the plugin takes them in: the "
        "parent's BeginPlay usually does, but not once the plugin holds the name, which a recording that writes it or "
        "a segmentation sensor that registered it does, and Set RS Name says why when it refuses - or a saved name "
        "gives them one, which passes the check before the render too: a tag in the parent Blueprint's Child Actor "
        "Template (one name per parent class) or a name in the child class's defaults (one name per child class)")
    # Neither of the before-the-render remedies: a Tag cannot reach them, and they are not refused.
    assert "  " + an.REMEDY not in s.lines and "  " + an.REMEDY_UNNAMEABLE not in s.lines


def test_judged_at_the_end_names_the_first_three_and_counts_the_rest():
    rows = [_unnameable("ChildActor_GEN_%d" % i, ["untagged"]) for i in range(5)]
    s = an.summarize(audit(rows))
    assert s.outcome == "deferred" and "5 of 5" in s.headline
    assert s.lines[1].startswith("  named in the play world or not at all; the end of the render judges them, 5 actor(s): "
                                 "'ChildActor_GEN_0' (untagged; ")
    assert s.lines[1].count("(untagged; ") == 3 and s.lines[1].endswith("; and 2 more")


def test_refused_and_multi_unnameable_rows_are_judged_at_the_end():
    s = an.summarize(audit([_unnameable("ChildActor_GEN_1", ["refused"], rs_names=["A B"]),
                            _unnameable("Lamp", ["multi"], rs_names=["Lamp", "Light"]),
                            _unnameable("ChildActor_GEN_2", ["untagged", "multi"])]))
    assert s.outcome == "deferred" and an.should_refuse("refuse", s) is False
    assert "'ChildActor_GEN_1' (refused; " in s.lines[1] and "'Lamp' (multi; " in s.lines[1]
    assert "'ChildActor_GEN_2' (untagged, multi; " in s.lines[1]


def test_a_judged_at_the_end_row_beside_a_nameable_untagged_row_is_refused():
    s = an.summarize(audit([CHILD, row("Actor_1", ["untagged"], wanted="Lamp")]))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True
    # The problem rows are counted and listed as before; the other is said as judged at the end.
    # A refused run never reaches the end of a render: nothing here says the end judges them.
    assert s.headline == ("actor names: 1 of 2 exported actor(s) of the level have a naming problem, and this render's "
                          "outputs will carry it (untagged 1); 1 more that no saved tag of this level can name is "
                          "named in the play world or not at all")
    assert "judged at the end" not in s.headline
    assert s.lines[2].startswith("  named in the play world or not at all - the end of a render judges them only when "
                                 "nothing refuses it before, 1 actor(s): 'ChildActor_GEN_1' (untagged; ")
    assert s.lines[1] == "  untagged (exported under the internal name): 'Actor_1' (a stamp would name it 'Lamp')"
    assert s.lines[-2:] == ["  " + an.REMEDY, "  once the problems above are fixed, " + an.REMEDY_DEFERRED]
    assert s.actors == ["Actor_1"]                                            # what the refusal is about


def test_an_unnameable_shared_row_is_refused():
    # shared, alone or beside untagged: the end-of-render lists do not judge shared names.
    for problems in (["shared"], ["untagged", "shared"], ["multi", "shared"]):
        s = an.summarize(audit([_unnameable("Unit", problems, shared_with_count=1),
                                _unnameable("Unit", ["shared"], shared_with_count=1)]))
        assert s.outcome == "problems" and an.should_refuse("refuse", s) is True, problems
        assert "the end of the render judges them" not in " ".join(s.lines), problems


def test_an_unnameable_stale_row_on_a_marked_level_is_refused():
    # The audit never marks an unnameable row stale; if a row ever carried it, it is not one of the
    # three problems the end of the render judges.
    s = an.summarize(audit([_unnameable("Unit", ["untagged", "stale"])], level_mark="exported"))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True


def test_judged_at_the_end_and_not_loaded_content_are_both_said():
    s = an.summarize(audit([CHILD], not_loaded=3, not_loaded_actors=3))
    assert s.outcome == "deferred" and an.should_refuse("refuse", s) is False
    assert any(line.startswith("  also: 0 streaming sublevel(s) and 3 actor(s)") for line in s.lines)
    # ...with where the complete check is, as an incomplete audit says it.
    assert any("-run=RsActorNames -Map=<map> -Mode=check" in line for line in s.lines)


def test_the_summary_counts_the_rows_judged_at_the_end():
    assert an.summarize(audit([CHILD, row("Truck")])).deferred == 1
    assert an.summarize(audit([CHILD, row("Actor_1", ["untagged"])])).deferred == 1
    assert an.summarize(audit([row("Truck")])).deferred == 0


# --- every output is judged at the end of the render (S6): a child is left there by the plugin's
# `play_world_only` alone, and no output keeps it before the render ---

def test_an_unnameable_row_the_plugin_does_not_leave_to_the_end_is_refused_with_its_reason_alone():
    # The plugin writes no `unjudged_output` any more; one from an older binary is not read.
    li = _unnameable("Lamp_LI", ["untagged"], play_world_only=False,
                     unjudged_output="it hosts sensor 'Cam' in Group mode, whose folder carries its name and which no "
                                     "world recording judges")
    s = an.summarize(audit([li]))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True
    assert s.lines[1] == ("  untagged (exported under the internal name): 'Lamp_LI' (%s)" % CHILD["unnameable_reason"])
    assert "not left to the end" not in " ".join(s.lines) and "Group mode" not in " ".join(s.lines)


# --- what only a play-time sensor writes (owner's decision 2026-10-19, Q-B): the plugin's
# `play_time_only_route` row is listed, never a problem; the audit's `judged_at_end` is said ---

JUDGED_AT_END = "sensors that exist only during play are judged at the end of the render"


def test_the_audit_s_judged_at_end_line_is_said_under_the_headline():
    s = an.summarize(audit([row("Actor_1", ["untagged"], wanted="Lamp")], judged_at_end=JUDGED_AT_END))
    assert s.outcome == "problems" and s.lines[0] == s.headline and s.lines[1] == "  " + JUDGED_AT_END
    assert s.lines[2] == "  untagged (exported under the internal name): 'Actor_1' (a stamp would name it 'Lamp')"
    # A clean level says it at the end of its one quiet line; an audit without the field says nothing of it.
    clean = an.summarize(audit([row("Truck")], judged_at_end=JUDGED_AT_END))
    assert clean.outcome == "clean" and clean.lines == [] and clean.quiet.endswith("; " + JUDGED_AT_END)
    assert JUDGED_AT_END not in " ".join(an.summarize(audit([row("Actor_1", ["untagged"])])).lines)


def test_a_play_time_only_row_is_listed_and_does_not_refuse():
    crate = row("StaticMeshActor_4", ["untagged"], wanted="Crate", play_time_only_route=True)
    s = an.summarize(audit([crate, row("Truck")]))
    assert s.outcome == "deferred" and an.should_refuse("refuse", s) is False and an.should_refuse("report", s) is False
    assert s.actors == [] and s.quiet == ""
    assert s.headline == ("actor names: 1 of 2 exported actor(s) of the level have a naming problem that only a sensor "
                          "that exists during play would write: the end of the render judges them")
    assert s.lines[1] == ("  play-time route only: judged at the end, 1 actor(s): 'StaticMeshActor_4' (untagged; a "
                          "stamp would name it 'Crate')")
    assert s.lines[-1] == "  " + an.REMEDY_PLAY_TIME
    # Beside a counted problem it is still not one: the refusal is about the other row only.
    both = an.summarize(audit([crate, row("Actor_1", ["untagged"], wanted="Lamp")]))
    assert both.outcome == "problems" and both.actors == ["Actor_1"]
    assert "(untagged 1); 1 more is reached only by a play-time route, judged at the end" in both.headline
    # An unnameable one is told its reason, never a stamp.
    li = row("Lamp_LI", ["untagged"], wanted="Lamp", unnameable=True, unnameable_reason="an actor of a level instance: ...",
             play_time_only_route=True)
    told = an.summarize(audit([li]))
    assert told.outcome == "deferred" and "'Lamp_LI' (untagged; an actor of a level instance: ...)" in told.lines[1]
    assert "a stamp would name it" not in " ".join(told.lines)
    # A named play-time row has nothing to say.
    assert an.summarize(audit([row("Crate", play_time_only_route=True)])).outcome == "clean"


def test_a_row_without_the_plugin_s_fact_is_refused_as_before():
    # A plugin binary older than the check writes no `play_world_only`: nothing is left to the end.
    old = row("ChildActor_GEN_1", ["untagged"], unnameable=True, unnameable_reason=CHILD["unnameable_reason"])
    s = an.summarize(audit([old]))
    assert s.outcome == "problems" and an.should_refuse("refuse", s) is True


def test_a_level_instance_actor_is_refused_as_before():
    # Only a child actor is left to the end (the plugin says so with play_world_only); an actor of a
    # level instance, unnameable here, is named in the instance's own level.
    li = row("Lamp_LI", ["untagged"], unnameable=True, unnameable_reason="an actor of a level instance: ...",
             play_world_only=False)
    assert an.summarize(audit([li])).outcome == "problems"


# --- stale: only where the level declared that names follow labels ---

STALE = row("Main_Camera", ["stale"], label="Front Camera", wanted="Front_Camera")


def test_stale_on_an_unmarked_level_is_not_a_problem_and_is_not_said():
    s = an.summarize(audit([STALE, row("Truck")], level_mark=""))
    assert s.outcome == "clean" and s.lines == [] and s.actors == []


def test_stale_on_a_marked_level_is_a_problem():
    s = an.summarize(audit([STALE, row("Truck")], level_mark="exported"))
    assert s.outcome == "problems" and "(stale 1)" in s.headline
    assert s.lines[1] == ("  stale (the level is marked, and the name is no longer the label): "
                          "'Main_Camera' (label 'Front Camera', as a name 'Front_Camera')")


def test_stale_under_a_mark_the_plugin_does_not_know_is_not_a_problem():
    # A mark with another value declared nothing this code knows of: not "named from labels".
    for mark in ("all", "class:Actor", "selection", "exported_"):
        s = an.summarize(audit([STALE, row("Truck")], level_mark=mark))
        assert s.outcome == "clean" and s.lines == [], mark


def test_the_mark_is_read_as_the_plugin_reads_it():
    # The plugin trims the mark's value and matches it without case, so a hand-written
    # `RS_ActorNames:Exported` is the mark there: it must be the mark here too.
    for mark in ("Exported", "EXPORTED", " exported "):
        s = an.summarize(audit([STALE, row("Truck")], level_mark=mark))
        assert s.outcome == "problems" and "(stale 1)" in s.headline, mark


def test_stale_beside_another_problem_on_an_unmarked_level_is_still_not_said():
    s = an.summarize(audit([STALE, row("Actor_1", ["untagged"], wanted="Lamp")], level_mark=""))
    assert "1 of 2" in s.headline and "stale" not in " ".join(s.lines)


# --- the cap ---

def test_at_most_three_actors_of_a_kind_are_named_and_the_rest_counted():
    rows = [row("Actor_%02d" % i, ["untagged"], wanted="Thing %d" % i) for i in range(7)]
    s = an.summarize(audit(rows))
    assert an.MAX_LISTED == 3
    assert s.lines[1].count("a stamp would name it") == 3 and s.lines[1].endswith("; and 4 more")
    assert s.actors == ["Actor_00", "Actor_01", "Actor_02"]
    assert "7 of 7" in s.headline and "(untagged 7)" in s.headline            # the count is not capped
    assert len(s.lines) == 3                                                  # headline, one kind, the remedy


def test_exactly_three_says_no_more():
    rows = [row("Actor_%d" % i, ["untagged"]) for i in range(3)]
    assert "more" not in an.summarize(audit(rows)).lines[1]


# --- the audit's own outcomes ---

def test_refused_audit_is_said_with_its_reason():
    s = an.summarize(audit([], verdict="refused", error="the level's mark 'RS_ActorNames=all' is not the one mark this build knows"))
    assert s.outcome == "refused" and len(s.lines) == 1
    assert s.headline == ("actor names: the level's names were NOT audited - the level's mark 'RS_ActorNames=all' is "
                          "not the one mark this build knows")


def test_incomplete_audit_says_what_is_not_loaded():
    s = an.summarize(audit([row("Truck")], verdict="incomplete", not_loaded=65, not_loaded_actors=65))
    assert s.outcome == "incomplete" and len(s.lines) == 1 and s.actors == []
    assert "INCOMPLETE - 0 streaming sublevel(s) and 65 actor(s) of the level are not loaded" in s.headline
    assert "no problem among the 1 exported actor(s) that are loaded" in s.headline
    # ...and it says what that means and where the complete check is.
    assert "What is not loaded is unchecked" in s.headline and "-run=RsActorNames" in s.headline and "-Mode=check" in s.headline


def test_incomplete_audit_names_a_sublevel_whose_file_is_missing():
    s = an.summarize(audit([], verdict="incomplete", not_loaded=1, dropped_sublevels=["/Game/Maps/Sub"]))
    assert s.outcome == "incomplete"
    assert "the level lists streaming sublevel(s) whose map file was missing when it was opened (/Game/Maps/Sub)" in s.headline
    assert "0 streaming sublevel(s) and 0 actor(s)" not in s.headline         # only what is true is said


def test_problems_and_not_loaded_content_are_both_said():
    s = an.summarize(audit([row("Actor_1", ["untagged"])], not_loaded=3, not_loaded_actors=3))
    assert s.outcome == "problems"
    assert any(line.startswith("  also: 0 streaming sublevel(s) and 3 actor(s)") for line in s.lines)
    assert s.lines[-1] == "  " + an.REMEDY


def test_unavailable_is_one_line():
    s = an.unavailable("this plugin binary has no RsActorNameLibrary.audit_actor_names (an older build)")
    assert s.outcome == "unavailable" and len(s.lines) == 1 and "NOT audited" in s.headline and "older build" in s.headline


# --- the mode ---

def test_parse_mode():
    assert an.parse_mode(None) == "report" == an.DEFAULT_MODE
    assert an.parse_mode("report") == "report" and an.parse_mode("refuse") == "refuse"
    for bad in ("off", "Refuse", "", True, False, 0, ["refuse"]):
        with pytest.raises(ValueError) as said:
            an.parse_mode(bad)
        assert "must be \"report\" or \"refuse\"" in str(said.value)
    assert an.MODES == ("report", "refuse")                                   # no third value, no off switch


CLEAN = an.summarize(audit([row("Truck")]))
PROBLEMS = an.summarize(audit([row("Actor_1", ["untagged"])]))
INCOMPLETE = an.summarize(audit([], verdict="incomplete", not_loaded=1, not_loaded_sublevels=1))
REFUSED = an.summarize(audit([], verdict="refused", error="why"))
UNAVAILABLE = an.unavailable("why")


PROBLEMS_AND_NOT_LOADED = an.summarize(audit([row("Actor_1", ["untagged"])], not_loaded=3, not_loaded_actors=3))
DEFERRED = an.summarize(audit([CHILD]))
DEFERRED_AND_PROBLEMS = an.summarize(audit([CHILD, row("Actor_1", ["untagged"])]))
AMBIGUOUS = an.summarize(audit([_lone()]))
AMBIGUOUS_AND_PROBLEMS = an.summarize(audit([_lone(), row("Actor_1", ["untagged"])]))


@pytest.mark.parametrize("summary, refused_in_refuse_mode", [
    (CLEAN, False), (PROBLEMS, True), (REFUSED, True), (UNAVAILABLE, True),
    # INCOMPLETE with no row problem warns and renders, in BOTH modes: a partitioned level opened
    # without its regions would otherwise be refused on every render.
    (INCOMPLETE, False),
    # ...but a row problem refuses, whatever else is not loaded.
    (PROBLEMS_AND_NOT_LOADED, True),
    # Only rows the play world alone can name: warned, rendered, judged at the end...
    (DEFERRED, False),
    # ...and beside a row problem, refused on that.
    (DEFERRED_AND_PROBLEMS, True),
    # A name shared only with actors nothing exports: warned, rendered (C1)...
    (AMBIGUOUS, False),
    # ...and beside a row problem, refused on that.
    (AMBIGUOUS_AND_PROBLEMS, True)])
def test_should_refuse(summary, refused_in_refuse_mode):
    assert an.should_refuse("report", summary) is False                       # report never ends a run
    assert an.should_refuse("refuse", summary) is refused_in_refuse_mode


def test_incomplete_is_still_said_in_both_modes():
    assert INCOMPLETE.outcome == "incomplete" and len(INCOMPLETE.lines) == 1 and INCOMPLETE.quiet == ""


# --- at the end of the render: what the play world's outputs wrote --------------------------
#
# The plugin's counts of game worlds started and ended, read before the render and after it
# (`RsActorNameLibrary.get_worlds_started()` / `get_worlds_ended()`), and the reports of the worlds
# that ended since (`get_ended_world_actor_names(since)`): each an actor_names_report
# (Schema/rs_api.schema.json), the world's whole ledger of names written.

WARNING_KINDS = ("shared_with_unwritten", "tracker_and_actor", "thermal_key", "renamed")


def unnamed(name, problems="untagged", spawned=True, reason=""):
    return {"actor": "/L.L:PersistentLevel." + name, "name": name, "writers": ["tracked_actor"], "owners": ["world"],
            "spawned": spawned, "problems": problems, "reason": reason}


def shared(name, namespace="folder|D:/Saved/RS/Render_1", count=2):
    return {"name": name, "namespace": namespace, "actor_count": count,
            "actors": [{"actor": "/L.L:PersistentLevel.%s_%d" % (name, i), "writers": ["sensor_host"],
                        "owners": ["controller"]} for i in range(min(count, 16))]}


def report(unnamed_rows=(), shared_rows=(), unnamed_count=None, shared_count=None, warnings=None, world="/L.L"):
    """A world's report. Counts default to the lists' lengths; `warnings` maps a kind to its entries."""
    warnings = warnings or {}
    lists = {k: list(warnings.get(k, ())) for k in WARNING_KINDS}
    counts = {k: len(v) for k, v in lists.items()}
    return {"schema": "2026-10-19.1", "world": world, "since_seq": 0, "objects": 3,
            "unnamed_count": len(unnamed_rows) if unnamed_count is None else unnamed_count, "unnamed": list(unnamed_rows),
            "shared_count": len(shared_rows) if shared_count is None else shared_count, "shared": list(shared_rows),
            "warning_count": sum(counts.values()), "warning_counts": counts, "warnings": lists,
            "thermal_keys_judged": True}


def counters(started, ended):
    return {"started": started, "ended": ended}


def read(reports=(), started=5, ended=5, since=4, dropped=0):
    return {"worlds_started": started, "worlds_ended": ended, "since": since, "dropped": dropped, "reports": list(reports)}


# Before the render: four game worlds have begun and ended in this process.
BEFORE = counters(4, 4)
CHILD_REASON = "a child actor: its parent's component creates it again (name it in the play world with Set RS Name)"


def end(reports=(), started=5, ended=5, dropped=0):
    """end_summary for a render during which (started - 4) worlds began and (ended - 4) ended."""
    return an.end_summary(BEFORE, counters(started, ended), read(reports, started, ended, 4, dropped))


def test_end_none_when_no_game_world_ran_during_the_render():
    # No counter moved: no game world played, so nothing wrote a name and nothing is said.
    s = an.end_summary(BEFORE, dict(BEFORE), read((), 4, 4, 4))
    assert s.outcome == "none" and s.headline == "" and s.lines == [] and s.quiet == "" and s.reports == []
    assert an.should_refuse_end("refuse", s) is False
    # The result file says so too: ONE key, in every outcome.
    assert an.end_result_fields(s) == {"actor_names_end": {"outcome": "none", "headline": "", "worlds_started": 0,
                                                           "worlds_ended": 0, "reports": []}}


def test_end_clean_is_one_quiet_line():
    rep = report()
    s = end([rep])
    assert s.outcome == "clean" and s.headline == "" and s.lines == []
    assert s.quiet == ("actor names: the 1 game world(s) that ended during this render wrote no object under a name "
                       "that one usable RS_Name tag of its own did not give, and no name for two objects in one namespace")
    assert an.should_refuse_end("refuse", s) is False
    assert an.end_result_fields(s) == {"actor_names_end": {"outcome": "clean", "headline": "", "worlds_started": 1,
                                                           "worlds_ended": 1, "reports": [rep]}}


def test_end_problems_says_how_many_which_and_the_remedy():
    rep = report([unnamed("BP_Drone_C_1"), unnamed("Crate", "multi")])
    s = end([rep])
    assert s.outcome == "problems" and s.quiet == ""
    assert s.headline.startswith("actor names: the 1 game world(s) that ended during this render wrote 2 object(s) "
                                 "under a name that one usable RS_Name tag of its own did not give (")
    assert an.NOT_NAMED in s.headline and "this render's outputs carry it" in s.headline
    assert s.lines == [s.headline, "  unnamed: 'BP_Drone_C_1' (untagged; created at runtime); 'Crate' (multi; created at runtime)",
                       "  " + an.REMEDY_RUNTIME]
    assert an.should_refuse_end("refuse", s) is True and an.should_refuse_end("report", s) is False
    # The result carries the plugin's report as it was read.
    assert an.end_result_fields(s)["actor_names_end"] == {"outcome": "problems", "headline": s.headline,
                                                          "worlds_started": 1, "worlds_ended": 1, "reports": [rep]}


def test_end_problems_an_actor_of_the_level_gets_its_reason_and_its_own_remedy():
    s = end([report([unnamed("ChildActor_GEN_VARIABLE_Payload_CAT_0", spawned=False, reason=CHILD_REASON),
                     unnamed("Mike", "multi", spawned=False)])])
    assert s.outcome == "problems"
    # The reason rides with the entry that has one; an entry without one is not given an empty one.
    assert s.lines[1] == ("  unnamed: 'ChildActor_GEN_VARIABLE_Payload_CAT_0' (untagged; %s); 'Mike' (multi)" % CHILD_REASON)
    assert s.lines[2:] == ["  " + an.REMEDY_PLACED]
    assert "before the plugin takes it in" in an.REMEDY_PLACED and "but not once the plugin holds its name" in an.REMEDY_PLACED
    # The remedy for actors created at runtime is not offered: none was.
    assert an.REMEDY_RUNTIME not in s.lines


def test_end_problems_a_shared_name_is_a_problem_with_its_namespace_and_remedy():
    # Two Drone controllers recording to one root one after the other (Q-E): an Error, and refused.
    s = end([report(shared_rows=[shared("Drone")])])
    assert s.outcome == "problems"
    assert "1 name(s) under which two objects that existed at the same time were written in one namespace" in s.headline
    assert "under a name that one usable RS_Name tag" not in s.headline
    assert s.lines[1] == ("  shared: 'Drone' (2 objects in folder|D:/Saved/RS/Render_1: /L.L:PersistentLevel.Drone_0, "
                          "/L.L:PersistentLevel.Drone_1)")
    assert s.lines[2:] == ["  " + an.REMEDY_SHARED]
    assert an.should_refuse_end("refuse", s) is True
    # A name-addressed sink's namespace says how the sink spells it.
    row = dict(shared("Drone-1", "sink|ros", 3), spelled="Drone_1")
    s = end([report(shared_rows=[row])])
    assert s.lines[1].startswith("  shared: 'Drone-1' (3 objects in sink|ros, spelled 'Drone_1' there: ")
    assert s.lines[1].endswith(", ...)")


def test_end_problems_across_worlds_counts_every_report_and_lists_the_first_three():
    reports = [report([unnamed("U%d" % i) for i in range(2)]), report([unnamed("V%d" % i) for i in range(64)], unnamed_count=500)]
    s = end(reports, started=6, ended=6)
    assert s.outcome == "problems" and "the 2 game world(s)" in s.headline and "wrote 502 object(s)" in s.headline
    assert s.lines[1] == "  unnamed: 'U0' (untagged; created at runtime); 'U1' (untagged; created at runtime); 'V0' (untagged; created at runtime); and 499 more"


def test_end_unavailable_when_a_report_was_dropped():
    # Two worlds ended during the render; the plugin keeps the last 16, and one of the render's is
    # gone: not "clean", whatever the one kept says.
    s = end([report()], started=6, ended=6, dropped=1)
    assert s.outcome == "unavailable"
    assert s.headline.startswith("actor names: the names this render's outputs wrote were NOT judged - ")
    assert "1 of the reports of the 2 world(s) that ended during the render are no longer kept" in s.headline
    assert s.lines == [s.headline] and an.should_refuse_end("refuse", s) is True
    assert an.end_result_fields(s)["actor_names_end"]["reports"] == [report()]


def test_end_unavailable_when_one_more_world_started_than_ended():
    # The executor's no-teardown exit: the play world is still up and its report is not in.
    s = end([], started=5, ended=4)
    assert s.outcome == "unavailable"
    assert "1 game world(s) started during the render and 0 ended: one is still up as the render finishes" in s.headline
    assert an.should_refuse_end("refuse", s) is True and an.should_refuse_end("report", s) is False
    fields = an.end_result_fields(s)["actor_names_end"]
    assert fields["outcome"] == "unavailable" and fields["headline"] == s.headline
    assert (fields["worlds_started"], fields["worlds_ended"]) == (1, 0)
    # ...and so when one of two ended clean.
    assert end([report()], started=6, ended=5).outcome == "unavailable"


def test_end_unavailable_when_a_world_was_up_as_the_render_started_or_is_up_as_it_finishes():
    # More ended than started: a world that was up before the render ended during it.
    s = an.end_summary(counters(5, 4), counters(6, 6), read([report(), report()], 6, 6, 4))
    assert s.outcome == "unavailable" and "2 game world(s) ended during the render and 1 started" in s.headline
    # As many started as ended, and one up all the same: the one up before ended, the render's is up.
    s = an.end_summary(counters(5, 4), counters(6, 5), read([report()], 6, 5, 4))
    assert s.outcome == "unavailable" and "a game world is up as the render finishes (6 started and 5 ended" in s.headline


def test_end_none_when_nothing_moved_though_a_world_is_up():
    # A world up before the render and still up after it (a PIE session the render never touched),
    # with no counter moved: no world of the render ran - the plan's `none`, not refused.
    s = an.end_summary(counters(1, 0), counters(1, 0), read((), 1, 0, 0))
    assert s.outcome == "none" and s.lines == [] and an.should_refuse_end("refuse", s) is False


def test_end_problems_when_more_ended_than_started_do_not_claim_the_render_s_outputs_carry_them():
    # A world up before the render ended during it, beside the render's own: what was found may be
    # the earlier world's.
    s = an.end_summary(counters(5, 4), counters(6, 6), read([report([unnamed("X")]), report()], 6, 6, 4))
    assert s.outcome == "problems" and an.should_refuse_end("refuse", s) is True
    assert "this render's outputs carry it" not in s.headline
    assert "1 of those world(s) were up before the render started, so what was found may predate the render" in s.headline
    # As many ended as started: the render's outputs carry it.
    assert "and this render's outputs carry it" in end([report([unnamed("X")])]).headline


@pytest.mark.parametrize("bad, needle", [
    (report(shared_rows=[{"name": "Van", "namespace": "folder|D:/S", "actor_count": 2, "actors": 5}]),
     "a `shared` entry whose `actors` is not a list"),
    (report(warnings={"renamed": [{"actor": "/L.L:PersistentLevel.Rover", "names": 5, "during_session": False}]}),
     "a `renamed` entry whose `names` is not a list"),
    (report(warnings={"shared_with_unwritten": [{"name": "Van", "actor": "A", "others": "B", "other_count": 1}]}),
     "a `shared_with_unwritten` entry whose `others` is not a list"),
    (dict(report(), warnings=None), "no usable `warnings`"),
    (dict(report(), warnings=dict(report()["warnings"], thermal_key=5)), "a `warnings.thermal_key` that is not a list"),
])
def test_end_a_malformed_nested_list_is_unavailable_never_a_crash(bad, needle):
    s = end([bad])
    assert s.outcome == "unavailable" and needle in s.headline, s.headline
    assert an.should_refuse_end("refuse", s) is True


@pytest.mark.parametrize("after", [counters(3, 4), counters(4, 3)])
def test_end_unavailable_when_a_counter_went_backwards(after):
    s = an.end_summary(BEFORE, after, read((), after["started"], after["ended"], 4))
    assert s.outcome == "unavailable" and "went backwards" in s.headline and s.worlds_started is None


@pytest.mark.parametrize("before, after, got, needle", [
    (None, counters(5, 5), read(), "counts of game worlds were not read before the render"),
    ({"error": "this plugin binary has no RsActorNameLibrary.get_worlds_started / get_worlds_ended"}, counters(5, 5), read(),
     "no RsActorNameLibrary.get_worlds_started / get_worlds_ended (asked before the render)"),
    (BEFORE, {"error": "reading the plugin's counts of game worlds failed: boom"}, read(), "failed: boom (asked after the render)"),
    (BEFORE, {"started": 5}, read(), "read after the render, have no usable `ended`"),
    (BEFORE, {"started": True, "ended": 5}, read(), "have no usable `started`"),
    (BEFORE, counters(5, 5), None, "the reports of the game worlds that ended during the render were not read"),
    (BEFORE, counters(5, 5), {"error": "this plugin binary has no RsActorNameLibrary.get_ended_world_actor_names"},
     "no RsActorNameLibrary.get_ended_world_actor_names"),
    (BEFORE, counters(5, 5), {"worlds_started": 5, "worlds_ended": 5, "since": 4, "reports": []}, "no usable `dropped`"),
    (BEFORE, counters(5, 5), {"worlds_started": 5, "worlds_ended": 5, "since": 4, "dropped": 0, "reports": "x"},
     "no usable `reports`"),
    # A report without a field this code reads.
    (BEFORE, counters(5, 5), read([{k: v for k, v in report().items() if k != "shared_count"}]),
     "report 0 has no usable `shared_count`"),
    (BEFORE, counters(5, 5), read([dict(report(), warning_counts={"renamed": 0})]), "report 0 has no usable `warning_counts`"),
    (BEFORE, counters(5, 5), read(["not a report"]), "report 0 is not a JSON object"),
    # A list that does not fit its count (the plugin lists exactly min(count, 64)).
    (BEFORE, counters(5, 5), read([report([unnamed("A")], unnamed_count=2)]), "it contradicts itself"),
    (BEFORE, counters(5, 5), read([report(shared_rows=[shared("A")], shared_count=0)]), "it contradicts itself"),
    # The reports do not fit the counters.
    (BEFORE, counters(5, 5), read([], 5, 5, 4), "the reads contradict each other"),
    (BEFORE, counters(5, 5), read([report()], 5, 6, 4), "the reads contradict each other"),
    (BEFORE, counters(5, 5), read([report()], 5, 5, 3), "the reads contradict each other"),
])
def test_end_unavailable_says_exactly_which(before, after, got, needle):
    s = an.end_summary(before, after, got)
    assert s.outcome == "unavailable", s
    assert needle in s.headline, s.headline
    assert s.headline.startswith("actor names: the names this render's outputs wrote were NOT judged - ")
    assert an.should_refuse_end("refuse", s) is True


def test_the_plugin_s_list_cap_is_named_once():
    # FRsNameReport::MaxListed.
    assert an.PLUGIN_LIST_CAP == 64
    # 64 entries for a count of 1000 is what the plugin writes: judged.
    assert end([report([unnamed("U%d" % i) for i in range(64)], unnamed_count=1000)]).outcome == "problems"


# --- the report's Warnings: said in every outcome, never refused ---

WARNINGS = {
    "shared_with_unwritten": [{"name": "Van", "actor": "/L.L:PersistentLevel.Van", "others": ["/L.L:PersistentLevel.VanSign"],
                               "other_count": 1}],
    "tracker_and_actor": [{"name": "Pump", "namespace": "folder|D:/S", "tracker": "/L.L:PersistentLevel.PumpMeter",
                           "actor": "/L.L:PersistentLevel.Pump"}],
    "thermal_key": [{"name": "Shed", "actor": "/L.L:PersistentLevel.Shed", "thermal_actor": "/L.L:PersistentLevel.Shed2"}],
    "renamed": [{"actor": "/L.L:PersistentLevel.Rover", "names": ["Rover1", "Rover2"], "during_session": False}],
}


def test_warnings_never_refuse_and_are_said_one_line_per_kind():
    s = end([report(warnings=WARNINGS)])
    # Clean: no problem, so nothing refuses - in either mode.
    assert s.outcome == "clean" and s.quiet and s.headline == ""
    assert an.should_refuse_end("refuse", s) is False and an.should_refuse_end("report", s) is False
    assert len(s.lines) == 4, s.lines
    assert all(line.startswith("  actor names, warning (never refused) - ") for line in s.lines)
    assert "carry too" in s.lines[0] and ": 1: 'Van' (written: /L.L:PersistentLevel.Van; carried too by 1 actor(s) nothing wrote)" in s.lines[0]
    assert "'Pump' (tracker /L.L:PersistentLevel.PumpMeter, actor /L.L:PersistentLevel.Pump)" in s.lines[1]
    assert "'Shed' (written: /L.L:PersistentLevel.Shed; /L.L:PersistentLevel.Shed2 keys a thermal level by it too)" in s.lines[2]
    assert "/L.L:PersistentLevel.Rover (as 'Rover1', 'Rover2')" in s.lines[3]


def test_warnings_use_the_full_counts_and_are_said_beside_problems_and_unavailable():
    many = report(warnings={"renamed": WARNINGS["renamed"] * 4})
    many["warning_counts"]["renamed"] = 100
    many["warnings"]["renamed"][0] = dict(WARNINGS["renamed"][0], during_session=True)
    s = end([many])
    (line,) = s.lines
    assert ": 100: " in line and "; within one session" in line and line.endswith("; and 97 more")
    # Beside a problem: the problem refuses, the Warning is a line after the remedy.
    s = end([report([unnamed("X")], warnings=WARNINGS)])
    assert s.outcome == "problems" and len(s.lines) == 3 + 4 and s.lines[3].startswith("  actor names, warning")
    # Beside an incomplete judgement: said under the headline.
    s = end([report(warnings=WARNINGS)], started=6, ended=6, dropped=1)
    assert s.outcome == "unavailable" and len(s.lines) == 1 + 4


def test_problems_beside_an_incomplete_judgement_are_problems_and_say_what_was_not_judged():
    s = end([report([unnamed("X")])], started=7, ended=6, dropped=1)
    assert s.outcome == "problems" and an.should_refuse_end("refuse", s) is True
    assert s.lines[-2:] == [
        "  also NOT judged: 1 of the reports of the 2 world(s) that ended during the render are no longer kept (the "
        "plugin keeps the last 16)",
        "  also NOT judged: 3 game world(s) started during the render and 2 ended: one is still up as the render "
        "finishes, so its report is not in"]


END_NONE = an.end_summary(BEFORE, dict(BEFORE), read((), 4, 4, 4))
END_CLEAN = end([report()])
END_PROBLEMS = end([report([unnamed("BP_Drone_C_1")])])
END_SHARED = end([report(shared_rows=[shared("Van")])])
END_UNAVAILABLE = an.end_summary(BEFORE, None, None)


def test_the_end_fixtures_are_what_they_are_named():
    assert [s.outcome for s in (END_NONE, END_CLEAN, END_PROBLEMS, END_SHARED, END_UNAVAILABLE)] == [
        "none", "clean", "problems", "problems", "unavailable"]


@pytest.mark.parametrize("summary, refused_in_refuse_mode", [
    (END_NONE, False), (END_CLEAN, False), (END_PROBLEMS, True),
    # One name for two live objects in one namespace (owner's (a), 2026-10-15; Q-E).
    (END_SHARED, True),
    # Not judged: a `refuse` run asked for the judgement, and did not get it.
    (END_UNAVAILABLE, True)])
def test_should_refuse_end(summary, refused_in_refuse_mode):
    assert an.should_refuse_end("report", summary) is False                # report never fails a run
    assert an.should_refuse_end("refuse", summary) is refused_in_refuse_mode
