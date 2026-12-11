"""actor_names.py — what a render should be told about the level's actor names (RS ADR-0024).

Every output names an actor by its `RS_Name` tag, else by its internal name — never by its
Outliner label. A level built by hand therefore exports `StaticMeshActor_4`, and a render made on
it carries that name into every folder, `TrackedActors` record and instance map.

sequence.py asks the plugin for its audit of the open level (`unreal.RsActorNameLibrary
.audit_actor_names(world, "exported", False)` — the plugin's own rules, which ask its writers
(`FRsNameRegistry`); the JSON is described at the top of `Public/Utilities/RsActorNames.h`) and hands the result here. This module only decides
what to SAY and whether, for a render, the level has a problem. It is pure: no `unreal` import,
unit-tested in `tests/test_actor_names.py`.

The actors a config SEQUENCES are named by render_api for the run (its `RS_Name:<config name>`
stamp), so they are never `untagged` here. The check is about the OTHER exported actors of the
level: sensor hosts, `RS_Track` actors, property trackers, actors a segmentation sensor labels
(`RS_Seg=`, or the prefix of a segmentation sensor of the level) and actors with a mesh that carry
a thermal tag (`RS_Thermal=` whatever the level holds - a Stencil-mode thermal sensor, the class
default, writes them in its sensor_config.json `stencil_allocations`, and it is often added at play
- or the prefix of a Stencil-mode thermal sensor of the level), that the config does not sequence.
Since 2026-10-14 (owner's decision) those thermal-tagged actors and the custom prefixes are in the
plugin's `exported` scope. Since 2026-10-19 (owner's decision, Q-B) the plugin's scope is what a
writer MIGHT write and its refusal what a writer of the level WILL write: a row only a sensor that
exists during play would write - the `RS_Seg` default with no segmentation sensor of the level that
writes instance maps, the default thermal tag on a mesh with no Stencil-mode sensor of the level that
writes its config - is listed with `play_time_only_route` (the plugin's tagger stamps it), is never
a problem here, and the end of the render judges it. A prefix of a sensor that exists only at play
time is not seen before the render; the audit says so in its `judged_at_end` line, which is said
under the headline.

`sequence_settings.actor_names`:
    "report" (default)  log what was found as warnings, and render.
    "refuse"            end the run before the render (status `actor_names_error`) when the
                        level has a problem for a render, or the audit could not be made at all
                        (it was refused, or the plugin binary has no such function). Not for a
                        row only the play world can name (below): that one is judged at the end.

An INCOMPLETE audit with no problem in what it saw — part of the level is not loaded in the
editor, or a sublevel's file is missing — is a warning in BOTH modes and never ends a run: a
partitioned level opened without its regions would otherwise be refused on every render. The
names of what is not loaded are unchecked; `-run=RsActorNames -Mode=check` is the complete check.

THE SECOND JUDGEMENT, AT THE END OF THE RENDER. The audit above judges the level as it is in the
EDITOR world, before play. What the PLAY world's outputs write can differ, two ways:
  - an actor a Blueprint CREATES while the level plays is in no audit: no level tagger reaches
    it, and unless the Blueprint names it with Set RS Name it is written under its internal name,
    whose number follows spawn order (`BP_Drone_C_1`) - or, with several RS_Name tags, under the
    first of them;
  - an actor OF THE LEVEL can be named in the editor world and not in the play world. The child
    actor of a placed parent is one: its parent's component creates it again for play, and a
    placed parent's Construction Script does not run again in a level duplicated for
    play-in-editor (what a Movie Render Queue render plays), so a name it was given in the editor
    world (by hand or by that script) is not there, and the audit above said clean. (A consuming
    project found, in a saved level, the child without the tag its placed parent's Construction
    Script gave it. No packaged build was run.)
Every output that writes an actor's name - the writers of RS ADR-0024's table (`## The writers`) -
records the write in its GAME WORLD's ledger of names written, whoever wrote it - the world
recorder, a Sensor Controller, a Manual sensor. When a game world ends it hands
its whole report (schema actor_names_report) to the process, and the plugin counts the game worlds
started and ended (`unreal.RsActorNameLibrary.get_worlds_started()` / `get_worlds_ended()` /
`get_ended_world_actor_names(since)`). sequence.py reads the two counters before the render starts
and again when it has finished (a render the Movie Render Queue reports as failed too), with every
report handed off since, and `end_summary` decides what to say:
    "report"            warnings, and the result file says what was found (`actor_names_end`).
    "refuse"            the run ends with status `actor_names_error` and outcome `end_problems`
                        (a report lists an object written under a name one usable RS_Name tag did
                        not give, or a name two live objects were written under in one namespace)
                        or `end_unavailable` (it could not be judged - a play world still up as the
                        render finishes among the causes). NOTE: unlike the refusal above, this
                        comes AFTER the render: what it wrote is on disk.
A render in which no game world started or ended is not judged, and nothing is said. The report's
Warnings (a written name live actors nothing wrote carry too, a property tracker beside an actor,
a thermal key, an object written under two names) are said in every outcome and never refuse.

ONLY THE PLAY WORLD CAN NAME IT (owner's decisions 2026-10-14, 2026-10-15 (b)). A CHILD actor whose
only problems are `untagged`, `refused` or `multi` is not a problem BEFORE the render: it is JUDGED
AT THE END, whatever sensors the level holds - every output is judged there. The plugin's audit
says which rows are (`play_world_only`). A child actor of a placed parent named only in the play
world (Set RS Name from its parent's BeginPlay) is untagged in the editor world, so it could
otherwise never pass `refuse`. Such rows are said in both modes and never refuse; under `refuse` the
end of the render fails the run - after the full render - if an output of the play world wrote one
unnamed. Other unnameable actors (a level instance's, a transient one) are refused as before;
`shared` is refused before the render, unnameable or not. One named ONLY in the editor world
passes the check before the render and fails at the end; one given a saved name - a tag in its
parent Blueprint's Child Actor Template (one name per parent class) or a name in the child class's
defaults (one name per child class) - passes both. The plugin's own checks (`-run=RsActorNames -Mode=check`, `rs.ActorNames.Check`) apply the
same rule - it is their audit's `play_world_only`: such a row is listed as its own kind and does not
fail the level.

A NAME SHARED ONLY WITH ACTORS NOTHING EXPORTS (owner's decisions 2026-10-14, 2026-10-19). The
plugin's audit calls a row `shared` only when a writer of the level WILL write its actor and another
under its name in ONE namespace - the world session's root, a controller's root, a Manual sensor's
own folder, a name-addressed sink - by writers that clash (trackers with trackers, all else with all
else). Not counted: a sharer only a play-time route reaches, an actor whose name only keys a thermal
level (no output carries it), one written only in another namespace (copies whose Group sensors
write under their own controller roots), and a property tracker beside an actor. Then - or when the
other is a marker tagged like it that nothing writes - the row is `shared_with_unexported` instead,
not a problem: the records of one namespace carry the name once, so the data is correct, but a
by-name lookup (find_sensor host_name, find_actors rs_name) cannot tell them apart. The recorder
says the same pair as a Warning when a running session holds the written one (both ask the
plugin's writers, `FRsNameRegistry`: the audit what they will write, the recorder what they wrote).
Here it is said in both modes, in lines of its own, and never refuses (outcome `ambiguous` when
nothing else is found); it does not keep a child from being judged at the end. A headline counts each actor once.

COVERED AT THE END: every output that writes an actor's name (RS ADR-0024's writers table), in
every game world that ended during the render. NOT SEEN: the `shared_with_unwritten` Warning is judged over the actors a
world still holds when its report is built, so an unwritten sharer destroyed before that is not said
(a Warning only; FRsNameReport::Build).
"""

from __future__ import annotations

from collections import namedtuple

MODES = ("report", "refuse")
DEFAULT_MODE = "report"

# How many actors of one kind a log names. A render log is long already.
MAX_LISTED = 3

# The kinds of problem a row can carry, in the order they are said.
_KINDS = ("untagged", "refused", "multi", "shared", "stale")

_KIND_TEXT = {
    "untagged": "untagged (exported under the internal name)",
    "refused": "refused (an RS_Name tag is there and is not usable)",
    "multi": "multi (several RS_Name tags; the first one decides)",
    "shared": "shared (one name for two or more actors written in one namespace by writers that clash)",
    "stale": "stale (the level is marked, and the name is no longer the label)",
}

REMEDY = ("fix: rs.ActorNames.Tag in the editor (rs.ActorNames.Preview shows what it would do), or "
          "Content/Python/tag_actor_names.py without the editor window; then save the level")

# For the rows no saved tag of THIS level can name (a child actor, the content of a level
# instance): a Tag does nothing for them, and the audit's own reason says what does.
REMEDY_UNNAMEABLE = ("an actor no saved tag of this level can name is NOT fixed by rs.ActorNames.Tag: the reason "
                     "given with it says where to name it")

# For the rows judged at the END of the render (summarize, `_judged_at_the_end`): what happens to
# them there, and what names them.
REMEDY_DEFERRED = ("the end of the render judges them, on what its recording wrote: under \"refuse\" the run fails at its "
                   "end, after the full render, unless the play world names them - Set RS Name before the plugin takes "
                   "them in: the parent's BeginPlay usually does, but not once the plugin holds the name, which a "
                   "recording that writes it or a segmentation sensor that registered it does, and Set RS Name says why "
                   "when it refuses - or a saved name gives them one, which passes the check before the render too: a "
                   "tag in the parent Blueprint's Child Actor Template (one name per parent class) or a name in the "
                   "child class's defaults (one name per child class)")

# The kind's name, in the plugin's own words: its command-line check and rs.ActorNames.Check list
# the same rows as "named in the play world or not at all; a recording judges them"
# (FRsActorNameRow::IsPlayWorldOnly).
DEFERRED_KIND = "named in the play world or not at all"

# The problems of an unnameable row that the end of the render judges (a report's `unnamed` holds
# exactly the objects written under a name one usable tag did not give: untagged, refused, multi).
_DEFERRED_KINDS = ("untagged", "refused", "multi")

# A row the plugin marks `shared_with_unexported` (FRsActorNameRow::bSharedWithUnexported, owner's
# decisions 2026-10-14, 2026-10-19): its name is another actor's too, and no two actors under it are
# written in one namespace by writers that clash - the plugin asks the level's writers what they WILL
# write and where (a sharer only a play-time route reaches, one whose name only keys a thermal level,
# one written in another namespace, a tracker beside an actor do not count). The records of one
# namespace carry the name once, so the data is correct; a by-name lookup is ambiguous. NOT a
# problem (the plugin puts no `shared` in its problems): warned, never refused. The recorder says
# the same pair as a Warning when a running session holds the written one.
SHARED_UNEXPORTED_KIND = ("shared with no clash (no two actors under the name are written in one namespace by writers "
                          "that clash)")

REMEDY_SHARED_UNEXPORTED = ("a name shared with no clash is not refused: give each actor "
                            "its own RS_Name so that a by-name lookup finds one (the usual cause: an actor "
                            "carrying an RS_Name tag was duplicated)")

# A row the plugin marks `play_time_only_route` (`_play_time_only`), in the plugin's own words: its
# console marks such a row "play-time route only: judged at the end".
PLAY_TIME_KIND = "play-time route only: judged at the end"

REMEDY_PLAY_TIME = ("a row only a sensor that exists during play writes is not refused before the render: "
                    "rs.ActorNames.Tag names a nameable one (the plugin's tagger stamps it), and the end of the render "
                    "then finds it named; one no saved tag of this level can name is named where its reason says")

# The one value of a level's mark the plugin knows: "every exported actor carries its label".
VALID_MARK = "exported"

# outcome: "clean" | "problems" | "deferred" | "ambiguous" | "incomplete" | "refused" | "unavailable"
#   ("deferred": no problem, and rows judged at the end of the render - only the play world can name
#   them, or only a play-time route reaches them;
#   "ambiguous": no problem and none of those, and rows that share their name with no clash
#   - a warning, never a refusal)
# headline: the one line that says it ("" when clean)
# lines: every warning line, the headline first (empty when clean)
# quiet: one informational line for a clean level ("" otherwise)
# actors: the export names the lines list as problems, for the result file (not the rows judged
#   at the end, nor the ambiguous ones: a refusal is not about them)
# deferred: how many rows only the play world can name are left to the end of the render
#   (`_judged_at_the_end`; the `play_time_only_route` rows are said, not counted here)
# ambiguous: how many rows are `shared_with_unexported` (said in every outcome that lists rows)
Summary = namedtuple("Summary", "outcome headline lines quiet actors deferred ambiguous")


def parse_mode(value: object):
    """Parse `sequence_settings.actor_names` into "report" or "refuse".

    None (the key is absent) is the default, "report". Anything else is a ValueError: there is no
    third value and no off switch.

    Parameters
    ----------
    value : object
        The config's value, or None.

    Returns
    -------
    str
        "report" or "refuse".

    Raises
    ------
    ValueError
        If `value` is neither None nor exactly one of the two strings.
    """
    if value is None:
        return DEFAULT_MODE
    if isinstance(value, str) and value in MODES:
        return value
    raise ValueError(
        "'sequence_settings.actor_names' must be \"report\" or \"refuse\", got %r" % (value,))


def _counts_for_a_render(row, marked):
    """Return the kinds of problem of one audit row that matter to a render.

    `shared` is the plugin's: a name two or more actors are written under in one namespace by writers that clash (its
    FRsNameRegistry::WillWrite and PredictNamespaces). A name shared with no clash is not
    in a row's problems (its `shared_with_unexported`), so it is not counted here: `summarize` says
    it in lines of its own (`_shares_only_with_unexported`).
    """
    kinds = [k for k in row.get("problems", ()) if k in ("untagged", "refused", "multi", "shared")]
    # `stale` — a name that is not the label — is a problem only where the level DECLARED that
    # names follow labels (its mark, with the one value the plugin knows). On any other level a
    # name pinned by hand that differs from the label is legitimate, and is not said.
    if marked and "stale" in row.get("problems", ()):
        kinds.append("stale")
    return kinds


def _describe(kind, row):
    name = row.get("export_name", "?")
    if row.get("unnameable"):
        # No stamp can reach it, so no "a stamp would name it": say why, which says the remedy.
        return "'%s' (%s)" % (name, row.get("unnameable_reason") or "no saved tag of this level can name it")
    if kind == "untagged" and row.get("wanted"):
        return "'%s' (a stamp would name it '%s')" % (name, row["wanted"])
    if kind == "refused":
        return "'%s' (its tag says %s)" % (name, ", ".join("'%s'" % v for v in row.get("rs_names", [])) or "nothing usable")
    if kind == "shared":
        # The plugin's `shared_with_count` counts EVERY other actor under the name, those whose
        # names reach no output included: the line says that, not a number of actors that reach one.
        return "'%s' (under one name with %d other actor(s))" % (name, int(row.get("shared_with_count", 1)))
    if kind == "shared_unexported":
        # Whom it shares with: the plugin's first path, and how many more.
        others = [p for p in (row.get("shared_with") or ()) if isinstance(p, str)]
        count = int(row.get("shared_with_count", len(others)) or 0)
        if not others:
            return "'%s' (with %d actor(s))" % (name, count)
        return "'%s' (with '%s'%s)" % (name, others[0], (" and %d more" % (count - 1)) if count > 1 else "")
    if kind == "stale":
        return "'%s' (label '%s', as a name '%s')" % (name, row.get("label", ""), row.get("wanted", ""))
    return "'%s'" % name


def _not_loaded_reason(audit):
    parts = []
    sublevels = int(audit.get("not_loaded_sublevels", 0) or 0)
    actors = int(audit.get("not_loaded_actors", 0) or 0)
    if sublevels or actors:
        parts.append("%d streaming sublevel(s) and %d actor(s) of the level are not loaded in this editor session, "
                     "so their names were not compared" % (sublevels, actors))
    dropped = list(audit.get("dropped_sublevels", ()) or ())
    if dropped:
        parts.append("the level lists streaming sublevel(s) whose map file was missing when it was opened (%s)" % ", ".join(dropped))
    return "; ".join(parts)


def _judged_at_the_end(row, kinds):
    """Tell whether the check BEFORE the render leaves this row to the END of the render.

    Exactly when the plugin says so: its `play_world_only` (FRsActorNameRow::IsPlayWorldOnly) — a CHILD actor whose
    only problems are `untagged`, `refused` or `multi`, whatever sensors the level holds (every
    output is judged at the end, S6). Only the play world can name it (Set RS Name from its parent's
    BeginPlay), so the editor world's audit can never see it named; the end-of-render judgement sees
    what the recording wrote. NOT another unnameable actor (a level instance's is named in its own
    level). NOT `shared` or `stale` (a `shared_with_unexported` row is neither, and can be judged at
    the end). A plugin binary that writes no `play_world_only` leaves nothing to the end.
    """
    return row.get("play_world_only") is True and bool(kinds) and all(k in _DEFERRED_KINDS for k in kinds)


def _play_time_only(row):
    """Tell whether the plugin marks this row `play_time_only_route`.

    FRsActorNameRow::bPlayTimeOnlyRoute (owner's decision 2026-10-19, Q-B): a writer might write it, none of the level will - only a sensor that exists
    during play writes it, and the end of the render judges that. Listed, never a problem.
    """
    return row.get("play_time_only_route") is True


def _shares_only_with_unexported(row):
    """Tell whether the plugin marks this row `shared_with_unexported`.

    FRsActorNameRow::bSharedWithUnexported: its name is another actor's too and no two under it are written in one namespace - not a problem, said. A
    plugin binary older than the split writes no such field (such a pair was `shared` there).
    """
    return row.get("shared_with_unexported") is True


def _describe_deferred(row, kinds):
    return "'%s' (%s; %s)" % (row.get("export_name", "?"), ", ".join(kinds),
                              row.get("unnameable_reason") or "no saved tag of this level can name it")


def _describe_play_time(row, kinds):
    # The tagger never stamps an unnameable row: its reason, not a stamp.
    if row.get("unnameable"):
        return "'%s' (%s; %s)" % (row.get("export_name", "?"), ", ".join(kinds),
                                  row.get("unnameable_reason") or "no saved tag of this level can name it")
    wanted = row.get("wanted") or ""
    return "'%s' (%s%s)" % (row.get("export_name", "?"), ", ".join(kinds),
                            ("; a stamp would name it '%s'" % wanted) if wanted else "")


def summarize(audit: dict):
    """Turn the plugin's audit of the open level into what a render log should say.

    The audit's `judged_at_end` sentence (S6: the audit sees the level's sensors, not what play
    adds) is said under the headline - or, on a clean level, at the end of its quiet line; a
    `refused` outcome is said without it. What counts as a problem, and each outcome: _summarize.

    Parameters
    ----------
    audit : dict
        The plugin's audit, parsed from `RsActorNameLibrary.audit_actor_names` (its JSON is
        described at the top of the plugin's `Public/Utilities/RsActorNames.h`).

    Returns
    -------
    Summary
        Its fields are described in the comment above `Summary`.
    """
    summary = _summarize(audit)
    at_end = audit.get("judged_at_end") if isinstance(audit.get("judged_at_end"), str) else ""
    if not at_end or summary.outcome == "refused":
        return summary
    if summary.lines:
        return summary._replace(lines=[summary.lines[0], "  " + at_end] + summary.lines[1:])
    if summary.quiet:
        return summary._replace(quiet="%s; %s" % (summary.quiet, at_end))
    return summary


def _summarize(audit):
    """Turn the plugin's audit into a Summary, without the audit's `judged_at_end` line.

    summarize adds that line.

    Counted as a problem for a render: rows that are `untagged`, `refused`, `multi` or `shared` (a
    name two or more actors are written under in one namespace), placed or spawned, and `stale` rows
    on a MARKED level only. The audit's own verdict is not used for that — it counts `stale`
    everywhere. EXCEPT (owner's decisions 2026-10-14) a row the plugin marks `play_world_only` (a
    child actor named in the play world or not at all, whatever sensors the level holds): it is
    JUDGED AT THE END of the render (`_judged_at_the_end`) — said here, in
    lines of its own, and not a problem. A level with such rows and no problem is outcome
    `deferred`: not clean, warned in both modes, never refused (should_refuse); under `refuse` the
    end of the render fails the run if the recording wrote one of them unnamed. A row the plugin
    marks `shared_with_unexported` (its name shared with no clash: no two actors under it are written
    in one namespace by writers that clash, a by-name lookup is ambiguous) is said in lines of its own in every outcome
    that lists rows, and is never a problem: with nothing else found the outcome is `ambiguous`,
    warned in both modes, never refused. A row the plugin marks `play_time_only_route` (owner's
    decision 2026-10-19, Q-B: only a sensor that exists during play writes it) is said, with its
    naming problems, in a line of its own and is never a problem: it is judged at the end too, so
    with nothing else found the outcome is `deferred`,
    warned in both modes, never refused. A headline counts each actor once: its "N more share(s)"
    clause is only of ambiguous rows no other clause counts. Two outcomes are the audit's alone and
    are said with its reason: `refused` (it could not run) and `incomplete` (part of the level is
    not loaded, or a sublevel's file was missing, and nothing counted or judged at the end was found
    in the rest; a warning, never a reason to end a run).
    """
    error = audit.get("error") or ""
    if error or audit.get("verdict") == "refused":
        headline = "actor names: the level's names were NOT audited - %s" % (error or "the audit was refused")
        return Summary("refused", headline, [headline], "", [], 0, 0)

    # Marked: the level carries THE mark, read as the plugin reads it (trimmed, without case:
    # FRsActorNameScope::Parse). Any other value is a mark the plugin cannot read (its audit then
    # is refused unless a scope was named): it declared nothing this code knows of.
    marked = str(audit.get("level_mark") or "").strip().lower() == VALID_MARK
    rows = audit.get("rows", ()) or ()
    by_kind = {k: [] for k in _KINDS}
    deferred = []
    play_time = []
    affected = 0
    # A row can be both judged at the end and ambiguous: its own lines for each.
    ambiguous = sorted((row for row in rows if _shares_only_with_unexported(row)),
                       key=lambda r: str(r.get("export_name", "")).lower())
    # ...but each ACTOR is counted once in a headline: `more` is the ambiguous rows that are neither
    # a counted problem nor judged at the end (one untagged and ambiguous row is one actor).
    more = 0
    for row in rows:
        kinds = _counts_for_a_render(row, marked)
        if _judged_at_the_end(row, kinds):
            deferred.append((row, kinds))
            continue
        if _play_time_only(row) and "shared" not in kinds:
            # Never a problem (the plugin never marks such a row `shared`): listed when it carries one.
            if kinds:
                play_time.append((row, kinds))
            else:
                more += 1 if _shares_only_with_unexported(row) else 0
            continue
        affected += 1 if kinds else 0
        more += 1 if (not kinds and _shares_only_with_unexported(row)) else 0
        for kind in kinds:
            by_kind[kind].append(row)
    not_loaded = _not_loaded_reason(audit)

    def more_clause():
        # Said only of the rows no other clause of the headline counts.
        return ("; %d more %s its name with no clash (not a problem)"
                % (more, "shares" if more == 1 else "share")) if more else ""

    # The rows that share their name with no clash (C1, owner's decisions 2026-10-14, 2026-10-19): one
    # line naming the first few with whom they share, and its remedy last. Never a refusal.
    def ambiguous_line():
        listed = ambiguous[:MAX_LISTED]
        more = len(ambiguous) - len(listed)
        return "  %s, %d actor(s): %s%s" % (SHARED_UNEXPORTED_KIND, len(ambiguous),
                                            "; ".join(_describe("shared_unexported", r) for r in listed),
                                            ("; and %d more" % more) if more > 0 else "")

    # The rows judged at the end: how many, the first few with their problems and reasons, and
    # what the end of the render does with them. Beside a counted problem the level may be refused
    # before any render ends, so the words there do not promise a judgement at the end.
    def deferred_line(when):
        listed = deferred[:MAX_LISTED]
        more = len(deferred) - len(listed)
        return "  %s%s, %d actor(s): %s%s" % (DEFERRED_KIND, when, len(deferred),
                                              "; ".join(_describe_deferred(r, k) for r, k in listed),
                                              ("; and %d more" % more) if more > 0 else "")
    deferred.sort(key=lambda found: str(found[0].get("export_name", "")).lower())

    # The rows only a play-time route reaches (`play_time_only_route`) that carry a naming problem:
    # how many, the first few, and that the end of the render judges them.
    def play_time_line():
        listed = play_time[:MAX_LISTED]
        more = len(play_time) - len(listed)
        return "  %s, %d actor(s): %s%s" % (PLAY_TIME_KIND, len(play_time),
                                            "; ".join(_describe_play_time(r, k) for r, k in listed),
                                            ("; and %d more" % more) if more > 0 else "")
    play_time.sort(key=lambda found: str(found[0].get("export_name", "")).lower())

    def play_time_clause():
        return ("; %d more %s reached only by a play-time route, judged at the end"
                % (len(play_time), "is" if len(play_time) == 1 else "are")) if play_time else ""

    if affected == 0:
        if deferred or play_time:
            if deferred:
                headline = ("actor names: %d of %d exported actor(s) of the level are not named by one usable RS_Name tag "
                            "in the editor world and no saved tag of this level can name them: they are %s, and the end "
                            "of the render judges them" % (len(deferred), len(rows), DEFERRED_KIND))
                headline += play_time_clause()
            else:
                headline = ("actor names: %d of %d exported actor(s) of the level have a naming problem that only a sensor "
                            "that exists during play would write: the end of the render judges them"
                            % (len(play_time), len(rows)))
            headline += more_clause()
            lines = [headline]
            if deferred:
                lines.append(deferred_line("; the end of the render judges them"))
            if play_time:
                lines.append(play_time_line())
            if ambiguous:
                lines.append(ambiguous_line())
            if not_loaded:
                lines.append("  also: %s. What is not loaded is unchecked; the complete check is UnrealEditor-Cmd.exe "
                             "<project> -run=RsActorNames -Map=<map> -Mode=check" % not_loaded)
            if deferred:
                lines.append("  " + REMEDY_DEFERRED)
            if play_time:
                lines.append("  " + REMEDY_PLAY_TIME)
            if ambiguous:
                lines.append("  " + REMEDY_SHARED_UNEXPORTED)
            return Summary("deferred", headline, lines, "", [], len(deferred), len(ambiguous))
        if not_loaded:
            headline = ("actor names: no problem among the %d exported actor(s) that are loaded, but the audit is "
                        "INCOMPLETE - %s. What is not loaded is unchecked; the complete check is "
                        "UnrealEditor-Cmd.exe <project> -run=RsActorNames -Map=<map> -Mode=check"
                        % (len(rows), not_loaded))
            lines = [headline]
            if ambiguous:
                lines += [ambiguous_line(), "  " + REMEDY_SHARED_UNEXPORTED]
            return Summary("incomplete", headline, lines, "", [], 0, len(ambiguous))
        if ambiguous:
            # NOTE: the plugin decides it from what the level's writers will write, and where.
            headline = ("actor names: %d of %d exported actor(s) of the level share their name with no clash: no two "
                        "actors under each such name are written in one namespace by writers that clash (a sharer only "
                        "another namespace or only a play-time route reaches, an actor beside a tracker, or a "
                        "thermal-level key is not a clash), so the data is correct, but a by-name lookup "
                        "(find_sensor host_name, find_actors rs_name) cannot tell them apart"
                        % (len(ambiguous), len(rows)))
            return Summary("ambiguous", headline, [headline, ambiguous_line(), "  " + REMEDY_SHARED_UNEXPORTED], "", [],
                           0, len(ambiguous))
        quiet = "actor names: %d exported actor(s) of the level, none with a naming problem for this render" % len(rows)
        return Summary("clean", "", [], quiet, [], 0, 0)

    said = ", ".join("%s %d" % (k, len(by_kind[k])) for k in _KINDS if by_kind[k])
    headline = ("actor names: %d of %d exported actor(s) of the level have a naming problem, and this render's "
                "outputs will carry it (%s)" % (affected, len(rows), said))
    if deferred:
        headline += ("; %d more that no saved tag of this level can name %s %s"
                     % (len(deferred), "is" if len(deferred) == 1 else "are", DEFERRED_KIND))
    headline += play_time_clause()
    headline += more_clause()
    lines, actors = [headline], []
    for kind in _KINDS:
        found = sorted(by_kind[kind], key=lambda r: str(r.get("export_name", "")).lower())
        if not found:
            continue
        if kind == "shared":
            # One entry per NAME: the rows of one shared name say the same thing.
            seen, unique = set(), []
            for row in found:
                key = str(row.get("export_name", "")).lower()
                if key not in seen:
                    seen.add(key)
                    unique.append(row)
            found = unique
        listed = found[:MAX_LISTED]
        more = len(found) - len(listed)
        lines.append("  %s: %s%s" % (_KIND_TEXT[kind], "; ".join(_describe(kind, r) for r in listed),
                                     ("; and %d more" % more) if more > 0 else ""))
        for row in listed:
            name = str(row.get("export_name", ""))
            if name and name not in actors:
                actors.append(name)
    if deferred:
        lines.append(deferred_line(" - the end of a render judges them only when nothing refuses it before"))
    if play_time:
        lines.append(play_time_line())
    if ambiguous:
        lines.append(ambiguous_line())
    if not_loaded:
        lines.append("  also: %s" % not_loaded)
    counted = [row for kind in _KINDS for row in by_kind[kind]]
    if any(not row.get("unnameable") for row in counted):
        lines.append("  " + REMEDY)
    if any(row.get("unnameable") for row in counted):
        lines.append("  " + REMEDY_UNNAMEABLE)
    if deferred:
        lines.append("  once the problems above are fixed, " + REMEDY_DEFERRED)
    if play_time:
        lines.append("  " + REMEDY_PLAY_TIME)
    if ambiguous:
        lines.append("  " + REMEDY_SHARED_UNEXPORTED)
    return Summary("problems", headline, lines, "", actors, len(deferred), len(ambiguous))


def unavailable(reason: str):
    """Build the Summary for an audit that could not be asked for.

    The plugin binary has no such function, or the call failed: one line, and an outcome a
    `refuse` run fails on.

    Parameters
    ----------
    reason : str
        Why, for the line.

    Returns
    -------
    Summary
        Outcome "unavailable", its headline the only line.
    """
    headline = "actor names: the level's names were NOT audited - %s" % reason
    return Summary("unavailable", headline, [headline], "", [], 0, 0)


# The outcomes a `refuse` run ends on: a problem in a row, or no audit at all. NOT "incomplete":
# a partitioned level opened without its regions is incomplete on every render, and what the
# audit did see had no problem — that one warns, in both modes. NOT "deferred": its rows can be
# named only in the play world, which the end of the render judges (owner's decision 2026-10-14).
# NOT "ambiguous": no two actors under each of its names are written in one namespace by writers that
# clash, so the data is correct (owner's decisions 2026-10-14, 2026-10-19).
_REFUSED_ON = ("problems", "refused", "unavailable")


def should_refuse(mode: str, summary: Summary):
    """Tell whether this run ends before the render.

    Only in `refuse` mode, and only when a row has a problem or the audit could not be made
    (refused, or unavailable) - never for a row judged at the end of the render alone
    ("deferred"), nor for a name shared only with actors nothing exports alone ("ambiguous"), nor
    for an audit that is only incomplete.

    Parameters
    ----------
    mode : str
        The run's mode, from parse_mode.
    summary : Summary
        What summarize (or unavailable) said.

    Returns
    -------
    bool
        True when the run ends before the render.
    """
    return mode == "refuse" and summary.outcome in _REFUSED_ON


# ── At the end of the render: what the play world's outputs wrote ────────────────────────────

REMEDY_RUNTIME = ("fix: name each with Set RS Name before the plugin writes it - in the Blueprint that creates it; a "
                  "child actor: from its parent (Get RS Name of the parent plus a suffix)")

# For the actors of the level (not created at runtime) that the play world wrote unnamed. The case
# this exists for: the child actor of a placed parent, named in the editor world (by hand, or by
# the parent's Construction Script) and not in the play world. The plugin's entry carries the
# reason no saved tag can name such an actor, and that reason says where to name it.
REMEDY_PLACED = ("fix, for an actor of the level: it was not named in the play world - its reason says where to name it "
                 "(a child actor of a placed parent: Set RS Name in the play world before the plugin takes it in - its "
                 "parent's BeginPlay usually does, but not once the plugin holds its name, which a recording that writes "
                 "it or a segmentation sensor that registered it does, and Set RS Name says why when it refuses - or a "
                 "saved name: a tag in the parent Blueprint's Child Actor Template, one name per parent class, or a name "
                 "in the child class's defaults, one name per child class); one given with no reason is fixed by "
                 "rs.ActorNames.Tag in the editor and saving the level")

# For a name two live objects were written under in one namespace (the report's `shared`). The usual
# cause at play time: copies of one Blueprint whose class defaults carry one RS_Name, recording to one
# root (or both to a name-addressed sink such as ros) - one after the other included (owner's
# decision 2026-10-19, Q-E: within a render one name means one object).
REMEDY_SHARED = ("fix, for a shared name: give each object its own RS_Name - copies of one Blueprint whose class defaults "
                 "carry one RS_Name share it; Set RS Name with make_unique, or a name built from the parent's, gives "
                 "each its own - or write them to separate output roots")

# What "not named by one usable RS_Name tag" means for the name in the data. True for all three
# problems: `untagged` and `refused` go out under the internal name, `multi` under its first tag.
NOT_NAMED = ("an untagged one, and one whose tag is not usable, goes out under its internal name - for one created at "
             "runtime a number that follows the order actors are created in; one with several tags under the first of them")

# How many entries the plugin lists per list (it counts all): FRsNameReport::MaxListed. Change the
# two together.
PLUGIN_LIST_CAP = 64

# The report's Warnings (FRsNameReport `warnings`, `warning_counts`), in the order said: (key, how a
# line names the kind). Said in every outcome, one line per kind, NEVER refused (S8).
_WARNING_KINDS = (
    ("shared_with_unwritten", "a written name that live actors nothing wrote carry too (a by-name lookup cannot tell "
                              "them apart)"),
    ("tracker_and_actor", "a property tracker and an actor written under one name (a Warning, never shared: the name "
                          "is how a consumer joins the tracker's values to the actor's pose)"),
    ("thermal_key", "a thermal level keyed by a written name that another live actor's thermal key also is (that "
                    "actor reads the level)"),
    ("renamed", "one object written under two or more names"),
)

# The fields of one report this code reads; a report without one is not judged.
_REPORT_COUNTS = ("unnamed_count", "shared_count")
_REPORT_LISTS = ("unnamed", "shared")

# outcome: "none" | "clean" | "problems" | "unavailable"
# headline: the one line that says it ("" for none and clean)
# lines: every warning line - for problems and unavailable the headline first; for clean only the
#   report's Warnings (empty for none, and for clean without Warnings)
# quiet: one informational line for a clean render ("" otherwise)
# worlds_started / worlds_ended: how many game worlds began and ended during the render (None when
#   the counters could not be read)
# reports: the plugin's reports of the worlds that ended during the render, as read (every outcome
#   that read them)
EndSummary = namedtuple("EndSummary", "outcome headline lines quiet worlds_started worlds_ended reports")


def _is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def end_unavailable(reason: str, started: int | None = None, ended: int | None = None, reports: list | tuple = (),
                    warnings: list | tuple = ()):
    """Build the EndSummary for an end-of-render judgement that could not be made.

    An outcome a `refuse` run fails on. sequence.py uses it too, when judging raised.

    Parameters
    ----------
    reason : str
        Why, for the headline.
    started : int | None
        Game worlds started during the render, or None when not known.
    ended : int | None
        Game worlds ended during the render, or None when not known.
    reports : list | tuple
        The plugin's reports as read, if any were.
    warnings : list | tuple
        Lines said after the headline (end_summary passes the reports' Warning lines).

    Returns
    -------
    EndSummary
        Outcome "unavailable"; its lines are the headline, then `warnings`.
    """
    headline = ("actor names: the names this render's outputs wrote were NOT judged - %s. It is not known whether this "
                "render's outputs carry an actor that no single usable RS_Name tag names, or one name for two objects"
                % reason)
    return EndSummary("unavailable", headline, [headline] + list(warnings), "", started, ended, list(reports))


def _shown(entries, describe, count):
    """Describe the first MAX_LISTED of `entries` (dicts only), and how many more `count` holds."""
    shown = [e for e in entries if isinstance(e, dict)][:MAX_LISTED]
    more = count - len(shown)
    return "; ".join(describe(e) for e in shown) + (("; and %d more" % more) if more > 0 and shown else "")


def _describe_unnamed(row):
    """One `unnamed` entry for a log line: 'name' (problems; created at runtime | its reason)."""
    reason = row.get("reason") if isinstance(row.get("reason"), str) else ""
    where = "; created at runtime" if row.get("spawned") is True else (("; " + reason) if reason else "")
    return "'%s' (%s%s)" % (row.get("name") or "?", row.get("problems") or "?", where)


def _describe_shared(row):
    """One `shared` entry: 'name' (N objects in <namespace>: the first paths)."""
    listed = row.get("actors") if isinstance(row.get("actors"), list) else []
    actors = [a.get("actor") for a in listed if isinstance(a, dict) and isinstance(a.get("actor"), str)]
    count = row.get("actor_count") if _is_count(row.get("actor_count")) else len(actors)
    spelled = (", spelled '%s' there" % row["spelled"]) if isinstance(row.get("spelled"), str) and row["spelled"] else ""
    return "'%s' (%d objects in %s%s: %s%s)" % (row.get("name") or "?", count, row.get("namespace") or "?", spelled,
                                               ", ".join(actors[:2]) or "?", ", ..." if count > 2 else "")


def _describe_warning(kind, row):
    name = row.get("name") or "?"
    if kind == "shared_with_unwritten":
        others = row.get("other_count") if _is_count(row.get("other_count")) else (
            len(row["others"]) if isinstance(row.get("others"), list) else 0)
        return "'%s' (written: %s; carried too by %d actor(s) nothing wrote)" % (name, row.get("actor") or "?", others)
    if kind == "tracker_and_actor":
        return "'%s' (tracker %s, actor %s)" % (name, row.get("tracker") or "?", row.get("actor") or "?")
    if kind == "thermal_key":
        return "'%s' (written: %s; %s keys a thermal level by it too)" % (name, row.get("actor") or "?",
                                                                          row.get("thermal_actor") or "?")
    names = [n for n in (row["names"] if isinstance(row.get("names"), list) else ()) if isinstance(n, str)]
    return "%s (as %s%s)" % (row.get("actor") or "?", ", ".join("'%s'" % n for n in names) or "?",
                             "; within one session" if row.get("during_session") is True else "")


def _warning_lines(reports):
    """Return one line per kind of Warning the reports carry.

    Each with its full count (`warning_counts`) and the first entries of its lists.
    """
    lines = []
    for kind, text in _WARNING_KINDS:
        count = sum(r["warning_counts"][kind] for r in reports)
        if count <= 0:
            continue
        entries = []
        for r in reports:
            found = r["warnings"].get(kind)
            entries += found if isinstance(found, list) else []
        listed = _shown(entries, lambda e, k=kind: _describe_warning(k, e), count)
        lines.append("  actor names, warning (never refused) - %s: %d%s" % (text, count, (": " + listed) if listed else ""))
    return lines


# The lists nested in a report's entries that this code reads: (the report's list, the entry's key).
_NESTED_LISTS = (("shared", "actors"), ("shared_with_unwritten", "others"), ("renamed", "names"))


def _nested_problem(report):
    """Name a list nested in a report that is not a list ("" when every one is).

    Checked: `warnings` and each of its kinds, and the entries' `actors` / `others` / `names`. A
    malformed one is not judged.
    """
    warnings = report.get("warnings")
    if not isinstance(warnings, dict):
        return "no usable `warnings`"
    for kind, _ in _WARNING_KINDS:
        if not isinstance(warnings.get(kind, []), list):
            return "a `warnings.%s` that is not a list" % kind
    for list_key, key in _NESTED_LISTS:
        entries = report[list_key] if list_key in _REPORT_LISTS else warnings.get(list_key, [])
        for entry in entries:
            if isinstance(entry, dict) and key in entry and not isinstance(entry[key], list):
                return "a `%s` entry whose `%s` is not a list" % (list_key, key)
    return ""


def _report_problem(index, report):
    """Say why one report cannot be judged, or "" when it can.

    It can when every field this code reads is there, of its type, and its lists fit their counts
    (the plugin lists exactly min(count, PLUGIN_LIST_CAP)).
    """
    if not isinstance(report, dict):
        return "report %d is not a JSON object" % index
    missing = [k for k in _REPORT_COUNTS if not _is_count(report.get(k))]
    missing += [k for k in _REPORT_LISTS if not isinstance(report.get(k), list)]
    counts = report.get("warning_counts")
    if not isinstance(counts, dict) or not all(_is_count(counts.get(k)) for k, _ in _WARNING_KINDS):
        missing.append("warning_counts")
    if missing:
        return "report %d has no usable %s" % (index, " / ".join("`%s`" % k for k in missing))
    nested = _nested_problem(report)
    if nested:
        return "report %d has %s" % (index, nested)
    for count_key, list_key in zip(_REPORT_COUNTS, _REPORT_LISTS):
        if len(report[list_key]) != min(report[count_key], PLUGIN_LIST_CAP):
            return ("report %d has %d entr(y/ies) in `%s` for a `%s` of %d (the plugin lists exactly the first %d): it "
                    "contradicts itself" % (index, len(report[list_key]), list_key, count_key, report[count_key],
                                            PLUGIN_LIST_CAP))
    return ""


def end_summary(before: dict | None, after: dict, read: dict):
    """Judge the names a render's play-world outputs wrote, from the plugin's reports.

    Every game world hands its whole report (schema actor_names_report: what every output wrote, any
    owner - the world recorder, a Sensor Controller, a Manual sensor) to the process when it ends, so
    the reports read here are exactly the worlds that ended during the render.
      none         no world started or ended during the render (both counters unchanged, no report,
                   none dropped): nothing ran that could write a name. Nothing is said.
      clean        every report has `unnamed_count` 0 and `shared_count` 0, and as many worlds ended
                   as started (and none is up as the render finishes).
      problems     a report has `unnamed_count` > 0 or `shared_count` > 0. Said even when the
                   judgement is also incomplete (a line says what was not judged): what was found is
                   in the data whatever else is.
      unavailable  the counters or the reports could not be read, a field is missing, a counter
                   went BACKWARDS (the reads are not of one process), the reads contradict each other
                   (the reports and the dropped ones are not the worlds that ended, a list does not fit
                   its count), `dropped` > 0 (a report of the render's is no longer kept), MORE worlds
                   started than ended during the render (a play world still up: the executor's
                   no-teardown exits, sequence.py), more ENDED than started (a world that was up as the
                   render started ended during it), or a world is up as the render finishes.
    The report's Warnings (`shared_with_unwritten`, `tracker_and_actor`, `thermal_key`, `renamed`) are
    said one line per kind, and never decide an outcome (S8): in `problems` and `clean`, and in an
    `unavailable` whose reports were sound but the judgement incomplete. An `unavailable` for
    counters or reports that could not be used says none.

    Parameters
    ----------
    before : dict | None
        The plugin's counts of game worlds, `{"started": get_worlds_started(), "ended":
        get_worlds_ended()}`, read just before the render started; or `{"error": reason}` when
        they could not be read (sequence.py builds that for a plugin binary without the functions,
        or a call that failed). None (or anything not a dict): they were not read.
    after : dict
        The same counts, read when the render has finished.
    read : dict
        What `get_ended_world_actor_names(<before's "ended">)` returned as a dict -
        `{"worlds_started", "worlds_ended", "since", "dropped", "reports"}` - or `{"error":
        reason}`.

    Returns
    -------
    EndSummary
        Its fields are described in the comment above `EndSummary`.
    """
    for when, snap in (("before the render", before), ("after the render", after)):
        if not isinstance(snap, dict):
            return end_unavailable("the plugin's counts of game worlds were not read %s" % when)
        if snap.get("error"):
            return end_unavailable("%s (asked %s)" % (snap["error"], when))
        missing = [key for key in ("started", "ended") if not _is_count(snap.get(key))]
        if missing:
            return end_unavailable("the plugin's counts of game worlds, read %s, have no usable %s"
                                    % (when, " / ".join("`%s`" % key for key in missing)))
    started, ended = after["started"] - before["started"], after["ended"] - before["ended"]
    if started < 0 or ended < 0:
        return end_unavailable(
            "the plugin's counts of game worlds went backwards between the read before the render and the read after "
            "it (started %+d, ended %+d): the two reads are not of one process" % (started, ended))

    if not isinstance(read, dict):
        return end_unavailable("the reports of the game worlds that ended during the render were not read",
                                started, ended)
    if read.get("error"):
        return end_unavailable(str(read["error"]), started, ended)
    missing = [key for key in ("worlds_started", "worlds_ended", "since", "dropped") if not _is_count(read.get(key))]
    if not isinstance(read.get("reports"), list):
        missing.append("reports")
    if missing:
        return end_unavailable("the plugin's reports of the ended game worlds have no usable %s"
                                % " / ".join("`%s`" % key for key in missing), started, ended)
    reports = read["reports"]
    for index, report in enumerate(reports):
        problem = _report_problem(index, report)
        if problem:
            return end_unavailable("the plugin's %s" % problem, started, ended, reports)
    # The reports and the counters are one account: read in one callback on the game thread, where
    # every world ends, so nothing can end between the reads.
    if (read["worlds_started"], read["worlds_ended"], read["since"]) != (after["started"], after["ended"], before["ended"]) \
            or len(reports) + read["dropped"] != ended:
        return end_unavailable(
            "the plugin's reports (%d world(s) started, %d ended, since %d, %d report(s), %d dropped) do not fit its "
            "counts (%d started, %d ended now; %d ended before the render): the reads contradict each other"
            % (read["worlds_started"], read["worlds_ended"], read["since"], len(reports), read["dropped"],
               after["started"], after["ended"], before["ended"]), started, ended, reports)

    warnings = _warning_lines(reports)
    # What keeps a judgement from being complete, though every report read is sound.
    incomplete = []
    if read["dropped"] > 0:
        incomplete.append("%d of the reports of the %d world(s) that ended during the render are no longer kept (the "
                          "plugin keeps the last 16)" % (read["dropped"], ended))
    if started > ended:
        incomplete.append("%d game world(s) started during the render and %d ended: one is still up as the render "
                          "finishes, so its report is not in" % (started, ended))
    elif ended > started:
        incomplete.append("%d game world(s) ended during the render and %d started: a world that was up as the render "
                          "started ended during it, so not every report is this render's" % (ended, started))
    elif (started or ended) and after["started"] > after["ended"]:
        incomplete.append("a game world is up as the render finishes (%d started and %d ended in this process so far), "
                          "so its report is not in" % (after["started"], after["ended"]))

    unnamed = sum(r["unnamed_count"] for r in reports)
    shared = sum(r["shared_count"] for r in reports)
    if unnamed or shared:
        found = []
        if unnamed:
            found.append("%d object(s) under a name that one usable RS_Name tag of its own did not give (%s)"
                         % (unnamed, NOT_NAMED))
        if shared:
            found.append("%d name(s) under which two objects that existed at the same time were written in one "
                         "namespace (their records cannot be told apart by name)" % shared)
        # More ended than started: a world that was up before the render ended during it, and what
        # it wrote may predate the render.
        carried = ("and this render's outputs carry it" if ended <= started else
                   "- but %d of those world(s) were up before the render started, so what was found may predate the "
                   "render and not be in its outputs" % (ended - started))
        headline = ("actor names: the %d game world(s) that ended during this render wrote %s, %s"
                    % (ended, " and ".join(found), carried))
        lines = [headline]
        unnamed_rows = [e for r in reports for e in r["unnamed"] if isinstance(e, dict)]
        if unnamed:
            lines.append("  unnamed: %s" % (_shown(unnamed_rows, _describe_unnamed, unnamed)
                                            or "%d, none of them listed" % unnamed))
        if shared:
            shared_rows = [e for r in reports for e in r["shared"]]
            lines.append("  shared: %s" % (_shown(shared_rows, _describe_shared, shared) or "%d, none of them listed" % shared))
        # Each remedy for the kind of actor that is there; both when no entry says which.
        spawned_any = any(e.get("spawned") is True for e in unnamed_rows)
        placed_any = any(e.get("spawned") is not True for e in unnamed_rows)
        if unnamed and (spawned_any or not unnamed_rows):
            lines.append("  " + REMEDY_RUNTIME)
        if unnamed and (placed_any or not unnamed_rows):
            lines.append("  " + REMEDY_PLACED)
        if shared:
            lines.append("  " + REMEDY_SHARED)
        lines += warnings
        lines += ["  also NOT judged: %s" % reason for reason in incomplete]
        return EndSummary("problems", headline, lines, "", started, ended, list(reports))
    if incomplete:
        return end_unavailable("; ".join(incomplete), started, ended, reports, warnings)
    if started == 0 and ended == 0:
        return EndSummary("none", "", [], "", 0, 0, [])
    quiet = ("actor names: the %d game world(s) that ended during this render wrote no object under a name that one "
             "usable RS_Name tag of its own did not give, and no name for two objects in one namespace" % ended)
    return EndSummary("clean", "", warnings, quiet, started, ended, list(reports))


# NOT "none" and not "clean": a render in which no world ran wrote no name, and a clean render is
# what a `refuse` run asks for. The Warnings never refuse: no outcome comes from them.
_END_REFUSED_ON = ("problems", "unavailable")


def should_refuse_end(mode: str, summary: EndSummary):
    """Tell whether a render that FINISHED ends as `actor_names_error`.

    Only in `refuse` mode, and only when its outputs wrote an object under a name one usable
    RS_Name tag did not give, or one name for two objects in one namespace ("problems"), or that
    could not be judged ("unavailable").

    Parameters
    ----------
    mode : str
        The run's mode, from parse_mode.
    summary : EndSummary
        What end_summary (or end_unavailable) said.

    Returns
    -------
    bool
        True when the finished render ends the run as `actor_names_error`.
    """
    return mode == "refuse" and summary.outcome in _END_REFUSED_ON


def end_result_fields(summary: EndSummary):
    """Build what the end-of-render judgement puts in the result file.

    Whichever status the run ends with (success, actor_names_error, render_failed), and in every
    outcome, "none" included (a render in which no game world ran).

    Parameters
    ----------
    summary : EndSummary
        What end_summary (or end_unavailable) said.

    Returns
    -------
    dict
        ONE key, `actor_names_end` = {"outcome", "headline", "worlds_started", "worlds_ended",
        "reports": [the plugin's reports as read]}.
    """
    return {"actor_names_end": {"outcome": summary.outcome, "headline": summary.headline,
                                "worlds_started": summary.worlds_started, "worlds_ended": summary.worlds_ended,
                                "reports": list(summary.reports)}}
