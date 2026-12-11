# 0024 — Actor identity by RS_Name tag (readable label, cook-safe via bake-time snapshot)

> **Amended 2026-10-19 — owner's decisions 2026-10-15 and 2026-10-19: one registry of the
> actor-name writers, a ledger per world of what they wrote, and the end of a render judges it.**
> The naming rule is unchanged (the `RS_Name` tag value, else the FName, path-sanitized); who reads
> it, what is recorded and who judges changed.
>
> - **One list of writers, two doors (S1–S3, S12).** "Data" is what a recording outputs, through
>   any sink; script (RPC) replies and thermal level keys are lookups, outside. Every output that
>   writes an actor's name is ONE writer of `ERsNameWriter` (`Core/RsNameRegistry.h`) and takes the
>   name from `FRsNameRegistry::NameForWriting`, which records the write; whatever finds, matches,
>   claims or logs asks `NameForLookup` — or, to judge OTHER actors' names without spending their
>   bad-tag Error, the silent `FRsActorNames::GetRsName` — and records nothing.
>   `FSensorExportUtils::GetActorExportName` is removed. The writers are the table under
>   `## The writers` below, the one hand-written table; every lookup caller is listed with its reason
>   in a test. Sinks are not writers; a host's folder and its records' host name are one writer.
> - **The ledger (S4, S5, S13).** One per game world (`FRsNameLedger`, `Core/RsNameLedger.h`), for
>   the world's life: per object — its path name, so a streamed level's actor that returns is the
>   same object — each (writer, owner, session, namespace, name) once. A repeat write builds no
>   path string, and a host's name is read once, when its session admits the sensor.
> - **Clashes (S7; Q-A, Q-C, Q-E).** Two objects written under one name in ONE namespace while
>   both exist: ONE Error per name for the world's life, `shared` in the report, and render_api's
>   `refuse` fails the render — also when their sessions ran one after the other (within a render
>   one name means one object). A namespace is a session's output root, a Manual sensor's own
>   folder, or a name-addressed sink's world-wide one, where names compare as that sink spells the
>   host (`Drone-1` and `Drone_1`: one topic token). A name passed on with no overlap is allowed. A
>   property tracker and an actor under one name are a Warning, never a clash.
> - **Warnings, never a failure (S8):** a written object beside a live one under its name that
>   nothing wrote; a thermal level keyed by another object's written name; one object written under
>   two names.
> - **The rename lock (S9).** A name is locked while a RUNNING World or Controller session has
>   written it, by any writer: `set_actor_tags` and `Set RS Name` refuse to change it, and say who
>   holds it. A Manual sensor's host is not locked. So a host's name cannot change during a session.
> - **The audit asks the writers (S6, Q-B).** Its scope — what the tagger stamps — is what a writer
>   MIGHT write: the level's sensors by their own settings, and the actor-alone routes, because
>   sensors are often added at play. Its refusal is what a writer the level holds WILL write: a
>   driven sensor with its own settings. A row in scope only by a might-route is
>   `play_time_only_route`, listed and not a problem, and ONE line (`judged_at_end`) says that
>   sensors existing only during play are judged at the end. Its routes, the deferral's exceptions
>   and their tests are deleted; `shared` in the audit is two actors in one predicted namespace.
> - **The end of the render is the authority (S4, S6, S10).** The replies' `shared_actor_names`,
>   `unnamed_spawned_*`, `unnamed_placed_*` and the last ended session's record are replaced by
>   ONE report built from the ledger (`actor_names`, schema `actor_names_report`); every `Game` or
>   `PIE` world that ends hands its report off (a preview world does not), and render_api judges every
>   report of a world that ended during the render — controller sessions and Manual sensors included
>   (outcomes `end_*`, which replace `runtime_*`).
> - **The editor label (S11).** It also reaches `find_actors`' `label` field and its `label` /
>   `label_contains` filters: an editor-only lookup aid, outside the registry. The 2026-10-13
>   amendment below said it reaches no output; that stays true of data.
> - *What the build changed in the plan*, each in the "Revision 2026-10-19" notes at the end of
>   `docs/plans/2026-10-19-actor-name-writer-registry-plan.md`: the host write is recorded when the
>   sensor JOINS its session, not at admission; a segmentation or thermal stencil name is recorded
>   only where its output is written (instance output on and the records open; the sensor writes
>   its `sensor_config.json`), and a stencil is re-recorded at every session start; "unnamed" is
>   kept per entry; worlds are counted for Game and PIE worlds only; the audit's WILL needs a driven
>   sensor and reads a game world's own recorder; in a sink's namespace names compare by the sink's
>   spelling; a session's reply pairs its writes against every object of the world.
> - *The cost* (S13; one run of the full automation, no budget — the owner judges): over 10,000
>   actors, end to end through `NameForWriting`, 82.2 µs per first write — a new entry pairs itself
>   with every object the ledger holds, so this grows with the ledger —, 1.21 µs per repeat write,
>   0.95 µs per `NameForLookup` (the read a write adds to); a world session's start over 2,000
>   tracked actors, three one after the other: 129.8, 212.3 and 270.1 ms (2,000, 4,000 and 6,000
>   entries). Tests `RSPerf.Names.*` (named `RealisticSensors.Names.Perf.*` until 2026-10-22; outside the fast lane since); an index by name is the change if these say so.
> - The additions below describe the code of their day and stay as written. Where one names a
>   function, field, outcome or test this amendment removed, a bracketed note says what replaced it.
>
> **Correction 2026-11-02:** the plan named above, `2026-10-19-actor-name-writer-registry-plan.md`, is archived and
> is not in the public repository; what the build changed is listed here.
>
>   Tests: `RealisticSensors.Names.*` — among them `.Guard.LookupCallersAreListed`,
>   `.Guard.NoTagReadsOutsideTheReaders`, `.Guard.AdrTableNamesEveryWriter`, `.Perf.*` —,
>   `RealisticSensors.ActorNames.SessionStart.SharedNameIsSaidAgainNextSession`;
>   `ExternalAssets/render_api/tests/test_actor_names.py`, `test_sequence_pure.py`;
>   `ExternalAssets/rs_client/tests/test_actor_names_report.py`.
> `<host-evidence>` stands for the thermal host project's evidence folder.

> **Added 2026-10-14, sixth — owner's decision: the `exported` scope holds two routes it missed:
> thermal stencils and custom segmentation prefixes.** On top of the fifth addition below; the
> naming rule is unchanged.
>
> *The finding.* A review confirmed two routes by which an actor's internal name reaches data
> while the check before the render does not see it. (1) A thermal sensor in Stencil source mode
> — the class default — writes `sensor_config.json` `stencil_allocations[].actor_name` for every
> actor that carries its thermal tag and has a mesh; the scope saw such an actor only if something
> else exported it, and no check after the render reads that file. (2) A segmentation sensor with
> its own `AutoLabelTagPrefix` labels the actors carrying that prefix into its instance map; the
> scope asked the default prefix only. After the render, a WORLD-mode such sensor that the world
> session records did reach the session's lists (its registrations go through `ListUnnamedActor`
> *[2026-10-19: removed with the lists; the segmentation sensor writes through the registry]*),
> so its actors were judged there; a Group or Manual one was judged by nothing. The per-name count
> of a shared name already asked the world's sensors for both; the rows did not.
>
> - **Thermal stencils, judged from the ACTOR ALONE.** An actor with a mesh component and a tag of
>   the DEFAULT thermal prefix (`FThermalConfig`'s `ThermalTagPrefix`, `RS_Thermal=`) is in the
>   scope whatever sensors the world holds — as the default `RS_Seg=` prefix always was. *Why the
>   actor and not the world's sensors*: sensors are often spawned or attached at play (a pawn
>   spawned at runtime, a tool attaching Stencil-mode thermal sensors at runtime), and a check of
>   the placed sensors would miss exactly those. It over-approximates where nothing allocates (no
>   thermal sensor at play, a Material-mode one, one that writes no `sensor_config.json`, a
>   Stencil-mode one with another prefix): the cost is a name the actor did not strictly need, on
>   the safe side. `FRsActorNames::IsExportedActor`, the actor-alone half of the scope, holds it.
>   *[2026-10-19: removed — `FRsNameRegistry::MightAnyWrite(Actor, FRsWorldSensors())`.]*
>   "A mesh" is any mesh component, editor-only ones included — the test the sensor allocates by.
> - **The world-aware routes.** When the audited world holds a Stencil-mode thermal sensor (any
>   control mode) with ANOTHER `ThermalTagPrefix`, actors with a mesh that carry that prefix are in
>   the scope; when it holds a segmentation sensor (any mode) with another `AutoLabelTagPrefix`,
>   actors that carry that prefix are. An actor cannot know a custom prefix on its own. *Their gap*:
>   a custom prefix of a sensor that exists only at play time is not seen before play (the `DEBT:`
>   at `IsExportedInWorld`, pointing at the play-time `DEBT:` at `FindUnjudgedOutput`); in a game
>   world the play world is the one audited and its sensors are seen. *[2026-10-19: both functions
>   and their DEBTs are gone — the end of a render judges what play time adds.]*
> - **One test for the rows and the count.** The audit's `exported` scope and the per-name count
>   of a shared name (`ReachesAnOutput`) ask ONE predicate, `IsExportedInWorld`, so a row and the
>   count cannot disagree about a route. Two differences are kept, each said at its code line: a
>   property tracker excluded from capture is a row and does not count (it writes no key); a
>   Material-mode thermal sensor keying a thermal LEVEL by a name counts (two actors share one
>   temperature) and does not make a row (no output's data carries the name). *[Rewritten
>   2026-10-19: the rows and `shared` both ask the writers (`FRsNameRegistry::MightWrite` /
>   `WillWrite`); `IsExportedInWorld` and `ReachesAnOutput` are gone, and a name that only keys a
>   thermal level no longer counts toward `shared` (a key is no write, S8).]*
> - *Consequences.* The command line's `-Mode=check`, `rs.ActorNames.Check`, render_api's check
>   before the render and a marked level's session-start Warning see such actors; an untagged one
>   is `untagged` (refused under `refuse`, exit 1), and `rs.ActorNames.Tag` stamps it. A level
>   marked `RS_ActorNames=exported` before this may hold untagged actors in scope.
> - **The deferral asks the same actor-alone test.** A CHILD actor with the default thermal tag on
>   a mesh is never left to the end of a render (the fifth addition's deferral), whatever else
>   exports it: its output is the `stencil_allocations` of a Stencil-mode thermal sensor, possibly
>   one added at play, and nothing judges that at the end. ONE helper
>   (`CarriesDefaultThermalTagOnAMesh`) answers for the scope and for the deferral, so they cannot
>   drift; the deferral asks it after the world's sensors, so a sensor of the level that writes
>   the child is the one its row names. *[2026-10-19: deleted with the deferral's exceptions — every
>   output is judged at the end of the render; the scope asks `FRsNameRegistry::MightWrite`.]* A custom prefix keeps the fifth addition's rule (a
>   Stencil-mode sensor of the level that writes its config, or a Group or Manual segmentation
>   sensor beside one that turns custom depth on). BREAKING against `4e005aa6`: its deferral had
>   no thermal route at all, so a child with a thermal tag on a mesh that another route exported
>   (`RS_Track`, say) was left to the end beside any thermal sensor, a Stencil-mode one of the
>   level included, and a child that only the thermal tag put into an output was no row at all.
>   With the default tag such a child is refused before the render now, whatever the level holds.
> - **The remedy is a SAVED name, in one of two places** (corrected the same day: an earlier text
>   of this addition said a saved tag cannot reach a child, which the engine source contradicts).
>   A tag in the parent Blueprint's Child Actor Template is saved with the parent, and every child
>   is spawned from that template, in the editor world and in the play world
>   (`ChildActorComponent.cpp:822-825`; a placed instance takes its archetype's template, :196,
>   :239, :260, :284; the template is duplicated for PIE, :122-124; the property is
>   `VisibleDefaultsOnly` + `ShowInnerProperties`, `ChildActorComponent.h:131-133` — binary 5.8.3):
>   one name per parent class, so it suits a parent placed once. A name in the child class's
>   defaults is one name per child class. Both are saved, so both pass the check before a render.
>   The spawn half is run (`.ChildActorTemplateTagNamesTheChild`); the Blueprint's archetype path is
>   read from the source, not run. Every text that gave the class defaults alone now gives both
>   (the child-actor reason, `Set RS Name`'s refusal, render_api's remedies). *The gap*: several
>   placed parents of one class need neither — they need an end-of-render judgement of
>   `stencil_allocations`, which does not exist yet. *[2026-10-19: closed — `thermal_stencil` is a writer the end
  of the render judges (see "The writers").]*
>
>   Tests: `RealisticSensors.ActorNames.ExportedScope.*`, `.ChildActorTemplateTagNamesTheChild`,
>   `.Unnameable`, `.SetRsName.HeldRefusalSaysWhereToName`,
>   `.PlayWorldOnly.ThermalStencilAllocationKeepsItAProblem`,
>   `.SharedWithUnexported.WorldRoutesCountAsExported` (c, g, g2), `.Scopes`,
>   `.SessionList.SegmentationLabelPrefixOfItsOwn`. *[2026-10-19: now
>   `.PlayWorldOnly.ThermalStencilAllocationDoesNotKeepItAProblem` and
>   `RealisticSensors.Names.Report.SegmentationLabelPrefixOfItsOwn`.]*

> **Added 2026-10-14, fifth — owner's decision: what only the play world can name is judged where
> the play world is; and a held name another live actor carries is said, on any level.**
> On top of the fourth addition below; the naming rule is unchanged.
>
> - **The checks of a level before play no longer fail what only the play world can name, where
>   the end of a render sees it.** A CHILD actor whose only problems are `untagged`, `refused` or
>   `multi`, audited before play (never in a game world: there the play world is the one audited),
>   and whose name reaches only outputs a world recording judges — TrackedActors, the folders of
>   World-mode sensors, the instance maps of World-mode segmentation sensors — is "named in the play
>   world or not at all" (`FRsActorNameRow::IsPlayWorldOnly`, decided in the audit for render_api
>   and the command line alike). Not another unnameable kind: a level instance's actor is named in
>   its own level; a transient or editor-preview actor never plays. Not a child hosting a Group or
>   Manual sensor, nor one a Group or Manual segmentation sensor registers — it registers every
>   actor whose mesh is labelled, whoever labelled it, so any route counts: the default prefix, any
>   segmentation sensor's own prefix, a labelled mesh, a Stencil-mode thermal sensor's custom depth
>   — nor one a Stencil-mode thermal sensor of the level (any control mode, writing its
>   `sensor_config.json`) allocates a stencil for (a mesh and that sensor's thermal tag *[and,
>   since the sixth addition, a mesh and the DEFAULT thermal tag whatever the level holds]*): the end of
>   a render sees no controller session, no Manual sensor (the controller `DEBT:`) and no
>   `sensor_config.json` `stencil_allocations`, so deferring it would pass an internal name — its
>   row names that output (`UnjudgedOutput`) and stays a problem. *[2026-10-19: no longer — the end
>   of the render judges every writer, controller sessions, Manual sensors and stencil allocations
>   included, so an unnamed child of a placed parent is `play_world_only` whatever sensors the level
>   holds; `UnjudgedOutput` and the `DEBT:` at `FindUnjudgedOutput` are gone.]* (The other
>   prefixes, the thermal custom depth and the stencil output were added the same day, from a
>   consuming project's findings on the first version.) Judged from the EDITOR world, the one audited before play: a
>   Group or Manual sensor, or a thermal sensor, that exists or changes only at play time (a pawn's, an
>   `attach_sensor` to the child, a `SetControlMode` or a tag added in BeginPlay) is not seen and can
>   write a deferred child's internal name where no end-of-render check looks (the `DEBT:` at
>   `FindUnjudgedOutput`; its proper version is the controller DEBT's: the shared capture driver keeps
>   the lists); the stencil rule errs towards refusing (the play world can allocate nothing for a
>   tag it cannot parse or a mesh whose stencil is already unique). A child actor of a placed parent is
>   named by `Set RS Name` from its parent's BeginPlay — a name the saved level does not carry (nor
>   the tag a placed parent's Construction Script gave the child: the corrected note in the fourth
>   addition) — so before, such a play-time name could never pass any check of the level.
>   Now: render_api's check before a render warns about such rows in lines of their own and renders,
>   and under `refuse` the end of the render judges them on what the recording wrote (a
>   `runtime_problems` failure after the full render, unless the play world named them —
>   *[2026-10-19: `end_problems`]*);
>   `-run=RsActorNames -Mode=check`, `rs.ActorNames.Check` and `AuditActorNames` list them as their
>   own kind and do not make the verdict `problems` (exit 0 when nothing else is wrong). Unchanged:
>   a nameable untagged actor fails; `shared` fails, unnameable or not (no recording's list judges a
>   shared name); `stale` on a marked level fails. This replaces the fourth addition's known gap
>   ("refused before the render"). It costs a full render before a still-unnamed child fails a
>   `refuse` run.
> - **A name shared only with actors nothing exports is not a problem of the level** (owner's
>   decision, the same day, from a consuming project's findings: `refuse` refused a tracked actor
>   because a marker that nothing exports carried its name). The audit's `shared` is now a name two
>   or more actors that REACH AN OUTPUT carry, asked of the level's sensors (a segmentation sensor's
>   own prefix, a thermal stencil, a thermal level keyed by the name count; a tracker excluded from
>   capture does not): a problem as before. Two actors whose thermal tag gives each its own level
>   (no thermal component, no loaded data texture) share that one level under one name, one
>   temperature — `shared` (as the editor world shows it: a member level and what play time adds
>   are not seen); a captured tracker and an actor under one name too, one address for every
>   by-name lookup. A name at most one such actor carries is the row's
>   own kind, `shared_with_unexported` (`FRsActorNameRow::bSharedWithUnexported`): at most one
>   actor's records carry the name, so the data is correct, and a by-name lookup is ambiguous — the
>   recorder's not-held Warning (below) says the same pair when a world session holds the one actor
>   that reaches an output; when that actor is reached only through `stencil_allocations`, as the
>   host of a Group or Manual sensor, or through a thermal level, the recorder says nothing.
>   *[Rewritten 2026-10-19: "reaches an output" is what a writer the level holds WILL write, and the
>   recorder's "held" is what a running session of any owner wrote (the ledger) — both ask the
>   writers (`FRsNameRegistry`). The not-held Warning now also says a name a controller session
>   holds; the report's `shared_with_unwritten` says every such pair the outputs wrote.]*
>   Which actors are rows is unchanged (the
>   sixth addition, above, widens them and makes the count ask the rows' own test). Listed
>   and warned by every check (render_api's outcome `ambiguous` when nothing else is
>   found), never refused, never exit 1, and it does not keep a child from the play world's kind.
> - **A held name that a live actor the recorder does not hold carries too is said** — through the
>   shared-name list (`shared_actor_names` *[2026-10-19: the report's `shared_with_unwritten`
>   Warning]*) and as a WARNING with its own cap (owner's decision: the
>   data is correct, only a by-name lookup is ambiguous; two HELD actors whose outputs collide stay
>   an Error), during a world session, on any level: at the start once per name, and at each arrival
>   (a held actor joining; a not-held actor spawned under a held name, one tick later; the actors of
>   a level streamed in; a rename into one through `set_actor_tags` — `Set RS Name` refuses a name
>   another actor is exported under). Not said for the host of a sensor a session refused for the
>   collision (a session that runs now): the refusal's Error says it. Each actor is said once per
>   session, also across its level's removal and return (marks by object path, cleared on destroy and
>   at a session start). An entry now counts its holders (`actor_count`, which may be 1) apart from the live
>   actors of their kind it does not hold (`not_held_actor_count`, `not_held_actors`; schema
>   `2026-10-14.1`), so a reader tells "two outputs collide" from "one output, an ambiguous lookup".
>   *[2026-10-19: gone with that list; schema `2026-10-19.1`'s report says it as `shared` against
>   `warnings.shared_with_unwritten`.]*
>   Before, only a marked level's session-start Warning said such a pair, for a placed row, at the
>   start; that Warning no longer repeats what the shared-name report says. *Why say it at all*: the data is
>   correct (one actor is written under the name), but every by-name lookup (`find_sensor
>   host_name`, `find_actors rs_name`, the plugin's own) cannot tell the two apart. Nothing is
>   refused. *Not judged*: an actor against a property tracker (a tracker named like the actor it
>   describes is a normal setup — kept from the 2026-10-13 amendment), two actors neither of which is
>   held, anything with no world session.
>   *How, and what it costs*: `FActorExportNameIndex` — ONE walk of the world's actors at the session
>   start (a silent tag read and two inserts per actor), kept true afterwards by a spawn handler and two
>   level handlers (`FWorldDelegates::LevelAddedToWorld` / `LevelRemovedFromWorld`) the session adds
>   and removes, by `NotifyActorMutated`, by each actor's `OnDestroyed` (it leaves the index; a
>   streamed level's actors through the index's own subscription, never the lifecycle one), and
>   by weak pointers checked — and names re-read — when a bucket is looked up. Measured on
>   10,007 actors: 28.33 ms to build (one run of the final build, on a loaded machine); 4.61 µs per
>   `Add`, two per spawned actor; a level
>   added during a session 3.72 µs per actor. It does not reuse the
>   marked level's audit walk: that audit runs after the shared names are reported (its "said once"
>   check reads the report), only on marked levels, and keeps its name map inside `FRsActorNames`.
>   A tag edit that tells nobody is not seen.
> - *Corrected the same day*: the child-actor reason and `Set RS Name`'s refusal said "its parent's
>   BeginPlay does that unless a recording is already running". Incomplete: the refusal asks whether
>   the plugin HOLDS the name, and a segmentation sensor of any owner holds the names of the actors
>   it registers with no session running; and `Set RS Name` has other refusals (a sensor of the
>   actor with its folder assigned, a thermal level under its name). Now: "its parent's BeginPlay
>   usually does, but not once the plugin holds its name ... and Set RS Name says why when it
>   refuses".
>
>   Tests: `RealisticSensors.ActorNames.PlayWorldOnly.*` (the command line's exit code included), `.Unnameable`,
>   `.SetRsName.HeldRefusalSaysWhereToName`, `.SharedNotHeld.*` (the cost one included),
>   `RealisticSensors.Controller.ExportName.StoppedControllerRefusalIsNotTrusted`,
>   `.SessionStart.SharedNameIsSaidOnce`, `.SessionStart.SpawnedUnnamedActorIsSaid`,
>   `RealisticSensors.Export.SharedActorName.WorldHostAndControllerHostAreSaidOnce`,
>   `.SensorHostJoinsMidSession`, `.HostOfASensorThatFailedToInitializeIsNotHeld`;
>   `ExternalAssets/render_api/tests/test_actor_names.py`, `test_sequence_pure.py`,
>   `test_result_sentinel.py`; `ExternalAssets/rs_client/tests/test_shared_actor_names.py`.
>   *[2026-10-19: the `Export.SharedActorName.*` tests are ported to `RealisticSensors.Names.Report.*`
>   (`.WorldHostAndControllerHostAreSeparateNamespaces`, `.SensorHostJoinsMidSession`,
>   `.HostOfASensorThatFailedToInitializeIsNotWritten`); `test_shared_actor_names.py` is now
>   `test_actor_names_report.py`.]*

> **Added 2026-10-13, fourth — a session keeps a SECOND list: the placed actors it wrote unnamed,
> on any level; "held by the session" is what makes an actor judged.**
> On top of the third addition below; the naming rule is unchanged.
>
> *The finding.* A consuming project ran real Movie Render Queue renders under render_api's
> `refuse` and found a hole in its promise ("this render's data carries no internal actor name").
> A CHILD ACTOR of a PLACED parent, on a marked level, whose parent's Construction Script named it
> with `Set RS Name`: in the editor world the child is named, so the check before the render said
> clean; in the play world it carries no RS_Name — the session-start Warning listed it under "no
> saved tag can name", and `instance_map` / TrackedActors carried its internal name. The end of the
> render counted only actors CREATED AT RUNTIME, and this child reads as placed
> (`FRsActorNames::IsSpawnedAtRuntime`, its NOTE (b)): `success`, exit 0, under `refuse`.
>
> *The cause*, read from the UE 5.8 source (not run by us; the effect was observed by the consuming
> project): the child actor component spawns its child `RF_TextExportTransient |
> RF_DuplicateTransient` (`ChildActorComponent.cpp:826`), so the editor world's child is not
> carried into the play world's copy of the level; the play world's component creates a new child
> as it registers (`:109`, `CreateChildActor();`), from `ChildActorTemplate` (`:822-825`). And a
> level duplicated for play-in-editor does not run its placed actors' Construction Scripts again
> (`World.cpp:5987`, `bRerunConstructionScript`). So in play-in-editor — what a Movie Render Queue
> render plays — a name a placed parent's Construction Script gave the child exists in the editor
> world only. (An uncooked game world loaded from disk does run them again — `:5987`, and `:3872`
> for a level added later — and a parent created at runtime runs its Construction Script in the
> play world, which is why that case works.) NOT established: a packaged build. *[Corrected
> 2026-10-14: this paragraph said, from the engine source, that the child is saved and cooked with
> the level "its tags included" and that a Construction Script's name "most likely DOES reach" a
> packaged build. The same consuming project then read its saved `.umap` files: the child actor is
> in them, the parent's own `RS_Name` tag is in them (an uncompressed file), and the tag the placed
> parent's Construction Script gave the child is NOT. No packaged build was run.]*
>
> - **The decision: a second list.** A world session keeps, beside the list of actors created at
>   runtime, every actor it writes that was NOT created at runtime (`!IsSpawnedAtRuntime`, "placed")
>   and that one usable RS_Name tag does not name (`untagged`, `refused`, `multi`). The two lists
>   together hold every actor, whatever created it, that the session writes under a name one usable
>   tag did not give into the outputs whose names it HOLDS: TrackedActors `name` and `properties`
>   keys, the folders of the sensors it records, the instance maps of the segmentation sensors it
>   records. Not other outputs that name actors (a thermal sensor's `stencil_allocations`, whose
>   writer now uses the export name too, as of this addition), nor the escapes below. Same rules as the first: once per session, the first 64 and a count of all,
>   kept after the stop until the next start, mid-session tag edits of an actor TrackedActors writes
>   re-judged. A placed entry also carries WHY no saved tag can name it
>   (`FRsActorNames::FindUnnameableReason`), which says where to name it; empty when a saved tag can.
>   Wire: `unnamed_placed_actor_count` / `unnamed_placed_actors` on the recording replies and
>   `previous_session`; the last-session record gains them with `unnamed_placed_actor_total`;
>   render_api's `refuse` fails at the end of the render when EITHER total moved, `report` warns and
>   writes both into the result file. *[2026-10-19: both lists, the record and these fields are
>   replaced by the report's `unnamed` (each entry with `spawned`), `actor_names` in the replies.]*
> - **On ANY level, marked or not.** On a level whose names were never declared this is every placed
>   actor the session writes untagged — expected there, and said so in the docs. No Warning is added:
>   a marked level's session-start Warning already names the placed actors its audit sees, and a
>   placed actor listed after the start is in the list only.
> - **Held = listed.** For BOTH lists, an actor the session takes in (`NoteExportedActor` from a
>   caller whose output is the WORLD session's, `NoteExportedTracker`, the re-judging in
>   `NotifyActorMutated`) IS exported by this session: the caller knows its name reaches an output.
>   *[2026-10-19: `NoteExportedActor` / `NoteExportedTracker` are removed; every writer records its
>   write itself (`FRsNameRegistry::NameForWriting`), and the report reads the ledger.]*
>   A segmentation sensor the world session does not hold (a controller's, a Manual one, a World one
>   refused for the session) still has its actors HELD for the shared names, and lists none of them:
>   its instance map is not the session's output. So the lists no longer ask the audit's tag-based scope
>   (`IsExportedActor` *[2026-10-19: removed]*) — they need the tag read, the export name and
>   `IsSpawnedAtRuntime`, with no walk of the components. The two can differ (a tracked actor whose RS_Track was taken off
>   mid-session is still written; a segmentation label by another sensor's prefix is not in the
>   scope until that sensor has labelled the mesh). `FRsActorNameStanding::bExported` and
>   `IsUnnamedSpawnedExport` had no caller left outside tests and are deleted.
> - **Known gap, under `refuse`.** The check BEFORE the render judges the editor world. A child
>   actor of a placed parent named ONLY in the play world (its parent's BeginPlay, before the plugin
>   takes it in: a recording a level actor starts in its own BeginPlay may run first) is untagged there,
>   so it is still refused before the render; one named ONLY in the editor world passes that check
>   and fails at the end. Named in both — or by a name in the child class's defaults — it passes
>   both. Not closed here: the check before the render cannot see what the play world will do.
>   *[Closed 2026-10-14 by the fifth addition, above: such a row is no longer refused before the
>   render; the end of the render judges it.]*
> - Known escapes, each a `DEBT:` at its code line: a Sensor Controller's own session keeps neither
>   list (`USensorWorldSubsystem::StartRecording`); an untracked sensor host renamed mid-session
>   under a name-addressed sink is in neither list until the next session
>   (`USensorWorldSubsystem::NotifyActorMutated`); a property tracker whose `bExcludeFromCapture` is
>   cleared mid-session is written and never noted (`USensorWorldSubsystem::ExportActorMetadata`).
>   *[2026-10-19: closed — a controller session's writes are in the ledger, a host's name cannot
>   change while a session holds it (S9), and every TrackedActors write is recorded where it is
>   written.]*
> - *Corrected the same day*: the child-actor reason now says WHEN — Set RS Name in the play world
>   before the plugin takes the child in; the parent's BeginPlay does that unless a recording is
>   already running (Set RS Name refuses an actor the recorder holds, and a recording started from a
>   level actor's own BeginPlay may run first) — and Set RS Name's own refusal for a held actor no
>   longer recommends a construction script to the child of a placed parent. *[Corrected again
>   2026-10-14, fifth addition: "unless a recording is already running" was incomplete.]*
>
>   Tests: `RealisticSensors.ActorNames.SessionList.PlacedActorIsListedAsPlaced`,
>   `.GroupSegmentationActorsAreNotListed`, `.ManualSegmentationActorsAreNotListed`,
>   `.RefusedWorldSegmentationSensorListsNothing`, `RealisticSensors.ActorNames.SetRsName.HeldRefusalSaysWhereToName`,
>   `RealisticSensors.ActorNames.ThermalStencilAllocationIsTheExportName`,
>   `.PlacedRefusedAndMultiAreListed`, `.ChildOfPlacedParentIsListedWithItsReason`,
>   `.PlacedListIsCappedCountIsNot`, `.HeldActorIsListedWhateverItsTagsSay`,
>   `.SegmentationLabelPrefixOfItsOwn`, and the placed halves of `.KeptAfterStopClearedAtNextStart`,
>   `.RepliesCarryIt`, `.LastSessionRecordOutlivesTheSession`, `.StartThatStopsARunningSession`,
>   `.NameRemovedMidSessionIsListed`; `RealisticSensors.ActorNames.Unnameable` (the child-actor
>   reason); `ExternalAssets/rs_client/tests/test_unnamed_placed_actors.py`
>   *[2026-10-19: the `SessionList.*` tests are ported to `RealisticSensors.Names.Report.*` or deleted
>   with the lists; the client test is `test_actor_names_report.py`]*;
>   `ExternalAssets/render_api/tests/test_actor_names.py`, `test_sequence_pure.py`,
>   `test_result_sentinel.py`, `test_timing.py`.

> **Added 2026-10-13, third — a session LISTS the runtime-created actors it exported unnamed, on any
> level, and the list reaches the replies, a caller that outlives the world, and render_api.**
> On top of the second addition below; the naming rule is unchanged.
>
> *Why, in the order it happened.* A consuming project's FIRST check found every gate green — the
> level's audit clean, the command-line check clean, render_api's `refuse` satisfied — over data
> that carried an internal name for an actor a Blueprint had created at runtime. All of those gates
> judge the level BEFORE play, where such an actor does not exist yet. The second addition (below)
> answered that: a MARKED level says so, in the log. The same project's SECOND check then found
> what that left open: the Warning is in the log only — and on an unmarked level there is none —
> so a consumer that does not read the log still learns nothing. This addition is the answer to
> the second check.
>
> - **The session keeps a list.** Every actor created at runtime that a world session holds an
>   export name for and that is `untagged`, `refused` or `multi` (the Warning's own rule,
>   `FRsActorNames::JudgeActor`) is listed once per session: as the session starts, and as the
>   session takes it in later. A tracked actor or property tracker whose tags are edited
>   mid-session so that one usable tag no longer names it is listed at the edit — TrackedActors
>   writes names live, so its records switch name; an actor held only by a segmentation sensor or
>   as a sensor's host keeps its old name in the instance map and the folder for the session and
>   is judged by the next one. Known gap: a sink that addresses records by host name (`ros`)
>   moves an untracked host's records to the new name at the edit, and that host is in no list
>   until the next session (`DEBT:` at `USensorWorldSubsystem::NotifyActorMutated`).
>   *[2026-10-19: closed — a session-held sensor's records keep the name the session admitted it under (a Manual
  sensor's records record each new name, judged `renamed`),
>   and the rename lock refuses the edit (S9).]* One that
>   gains a usable name after it was listed stays listed: the list is a record of what went out.
>   The first 64 by name, path and problem; the count of all. (An untagged or refused one is
>   written under its internal name; a multi one under its first tag: the entry carries the name
>   written.)
> - **The LIST does not depend on the level's mark; the WARNING does.** The mark is what a level
>   DECLARED about its names, and a level that declared nothing is not told off in its log: an
>   unmarked level logs exactly what it logged before. The list is what the session WROTE, and
>   that is a fact whatever the level declared. So the two are kept apart in the code as well: the
>   session-start Warning names every in-scope actor of the level, held by the session or not;
>   the list holds only what the session holds, and an actor the Warning named is listed when —
>   and only if — the session takes it in, without a second Warning.
> - **Where it is read.** The `start_recording`, `get_recording_status` and `stop_recording`
>   replies (`unnamed_spawned_actor_count`, `unnamed_spawned_actors`; complete at the stop; kept
>   until the next start; untouched by a refused start, as the shared names are), and
>   `start_recording`'s `previous_session` for a session that was taken over. `rs_client`
>   carries them and logs them without failing a stage. For a caller that outlives the world, the
>   process keeps the last ended session's list (`FRsActorNames::LastSessionNames`,
>   `URsActorNameLibrary::GetLastSessionActorNames` *[2026-10-19: replaced by the report each
>   ended game world hands off — `FRsNameReports`, `URsActorNameLibrary::GetWorldsStarted` /
>   `GetWorldsEnded` / `GetEndedWorldActorNames`; the reply fields by `actor_names`]*) with
>   counters of sessions started and ended
>   and a total of listings over every ended session, so that a caller can tell the sessions
>   it waited for from an earlier one, and see whether any of several listed such an actor (a
>   number of listings, not of actors: one alive in two sessions is listed by each).
> - **render_api judges a second time, when the render has finished.** It reads that record
>   before the render and after it, and judges the difference of the total. `report` warns and
>   puts the last session's count and entries, and the render's listings, in the result;
>   `refuse` ends the run with `actor_names_error`, outcome `runtime_problems` — or
>   `runtime_unavailable` when it could not be judged, which includes a world session running
>   as the render finishes — AFTER the render *[2026-10-19: `end_problems` / `end_unavailable`,
>   judged on the reports of every game world that ended during the render]*. A render in
>   which no world recording session ran is not judged. This rests on the play world being torn
>   down before the Movie Render Queue reports its finish, which is read from the engine source
>   (cited in `sequence.py`) and was not run in a render.
> - **Known gap: world sessions only.** A `USensorController`'s session writes its host's folder
>   by export name too and is neither listed nor counted; an actor it exports under an internal
>   name is reported nowhere, and render_api's `refuse` does not see it. Not built with this
>   addition; the `DEBT:` at `USensorWorldSubsystem::StartRecording` says what the proper
>   version is. *[2026-10-19: closed — controller sessions and Manual sensors write through the
>   registry, and the end of a render judges them.]*
> - *Considered and NOT done: failing the recording.* Nothing is refused: the actor is exported
>   as before, and whether such a name matters depends on what the caller joins on. A caller
>   that must not issue such data reads the count at the stop and fails itself; render_api's
>   `refuse` is that caller.
>
>   Tests: `RealisticSensors.ActorNames.SessionList.*` (fifteen: the list on an unmarked and a
>   marked level, what is and is not listed, the cap, its lifetime, each way a session takes an
>   actor in, a name removed mid-session, the replies, a takeover, the record that outlives the
>   session) *[2026-10-19: ported to `RealisticSensors.Names.Report.*` or deleted with the lists]*;
>   `ExternalAssets/rs_client/tests/test_unnamed_spawned_actors.py` *[2026-10-19: now
>   `test_actor_names_report.py`]*;
>   `ExternalAssets/render_api/tests/test_actor_names.py`, `test_sequence_pure.py`,
>   `test_result_sentinel.py`.

> **Added 2026-10-13, second — actors created at runtime: `Set RS Name` can number a taken name,
> `Get RS Name` reads a name, and a marked level says when such an actor is exported unnamed.**
> Three points on top of the amendment below; the naming rule is unchanged.
>
> - **A child actor's advice leads with `Set RS Name`.** The audit's reason for a child actor said
>   "name it in the child class's defaults, or with Set RS Name". A name in a class's defaults is
>   inherited by every actor of that class that carries no tag of its own, so it gives many actors
>   one name. The reason now says `Set RS Name` first, and that a class-default name suits only a
>   class with ONE exported actor.
> - **`Set RS Name` takes `Make Unique` and returns the name it gave; `Get RS Name` is new.** With
>   `Make Unique` off a taken name is refused, as before. With it on the actor gets a numbered
>   name — the first of `Name_2`, `Name_3`, ... no other actor has — and every other refusal is
>   judged against the name given. An actor that already carries a numbered form of the name, one
>   no other actor shares, KEEPS it: the same call again changes nothing, also after a lower
>   number has become free. (Without that rule the second call would hand the freed `Unit_2` to
>   the actor that was given `Unit_3`: a rename of an actor whose records are being written, which
>   is refused — the same call, two answers.) When the name asked is free the switch does nothing.
>   The number follows the ORDER of the calls, so it repeats from run
>   to run only as far as the caller's creation order does. `Get RS Name` returns the name every
>   output uses for an actor and whether a usable RS_Name gave it, so a Blueprint can name a child
>   actor from its parent (parent's name plus a suffix) — a name that does not depend on order,
>   and the better choice where there is a parent.
>   *Considered and NOT done: numbering a class-default or level tag automatically* (the plugin
>   making `Drone`, `Drone_2`, `Drone_3` out of three actors that all carry `RS_Name:Drone`). The
>   number would follow the order the actors load or are created in, which is not fixed between
>   runs or between builds, so the same actor would be exported under different names in two
>   captures with nothing saying so. A shared name stays REPORTED (the shared-name `Error`); a
>   number is given only where a caller asks for it, by a call whose order the caller owns.
> - **A marked level says when a runtime-created actor is exported without a usable RS_Name**
>   (`untagged`, `refused` or `multi`): as a kind of its own in the session-start Warning, and in
>   one Warning per such actor that the session takes in later (each actor once per session, 16
>   per session, then one line). The remedy named is `Set RS Name` at one of the three moments it
>   accepts a name — before the actor begins play, before a sensor is attached to it, or between
>   two sessions (the one moment there is for a host the caller does not spawn itself) — never
>   the level tagger, which cannot reach it. This
>   REVERSES the first amendment's session-start skip ("one Warning names the placed actors",
>   spawned actors left out as nothing the level declared), on the owner's decision of 2026-10-13:
>   in a level whose every other name is declared, such an actor is the one exported under an
>   internal name whose number follows spawn order, and nothing said so. An unmarked level still
>   logs nothing, at a session start or later. The later Warning judges an arrival by the audit's
>   own rules (`FRsActorNames::JudgeActor`). "Created at runtime" is the engine's level-load mark,
>   with the exceptions listed at the code line: a placed actor with `bNetLoadOnClient` off reads
>   as created at runtime, and is then told `Set RS Name` where the level tagger is its fix.
>   Tests: `RealisticSensors.ActorNames.SetRsName.MakeUnique`, `.SetRsName.MakeUniqueKeepsItsNumber`,
>   `.GetRsName`, `.Library.BlueprintSignatures`, `.JudgeActorIsTheAuditsRule`,
>   `.SessionStart.SpawnedUnnamedActorIsSaid`, `.LateArrival.*`.

> **Amended 2026-10-13 — the per-level utility this ADR deferred is built, a level can declare that
> it is named, shared names are reported, and segmentation's runtime stamp is deleted.** The naming
> rule itself is unchanged: `GetActorExportName` *[2026-10-19: removed — `FRsNameRegistry::NameForWriting`
> / `NameForLookup`]* is the `RS_Name` value, else the FName, and
> `SanitizePathName` is as it was. The label is read by this utility only, in an editor build only,
> to propose or verify a tag value; it reaches no output. *[2026-10-19 (S11): no recording's data —
> it also reaches `find_actors`' `label` field and filters, an editor-only lookup aid outside the
> registry.]*
>
> *Why it was needed.* Since the 2026-09-25 amendment an untagged actor exports under its FName in
> every build. That is correct and cook-safe, and it means a hand-built level that was exported by
> label before now exports as `StaticMeshActor_4` unless every actor that reaches an output carries
> an `RS_Name`. `setup_stage.py` covers stage maps only; nothing covered a level built by hand.
>
> *What was built* (`FRsActorNames`, `Utilities/RsActorNames.h` — ONE rules code, every entry point
> below calls it):
> - **The audit.** Per actor: `untagged`; `refused` (a tag the plugin does not use: unsafe or
>   malformed); `multi` (more than one RS_Name tag, so tag order chooses the name); `shared` (another
>   actor of the world is exported under the same name, ignoring case — *[narrowed 2026-10-14 by the
>   fifth addition: two or more actors whose names reach an output (`ReachesAnOutput`, which does
>   not count a tracker excluded from capture); a name at most one such actor carries is
>   `shared_with_unexported`, not a problem]* *[narrowed again 2026-10-19: two actors a writer the
>   level holds WILL write in one namespace, by writers that clash; `ReachesAnOutput` is gone]*);
>   `stale` (editor builds: the name is not the sanitized label). An actor no saved tag can name (a child actor, level-instance
>   content, a transient actor) and an actor spawned at runtime are marked as such: information, a
>   problem only together with one of the first four.
> - **The plan and the stamp.** `RS_Name:<label, path-sanitized>`, rebuild-never-append, one undo
>   step. A stamp that would put two actors under one name, or that the tag reader would not read
>   back as written, is BLOCKED and the actor is left as it is; the actor that already has a name
>   keeps it. Without `restamp` only untagged actors are stamped: a hand-pinned name that differs
>   from the label is legitimate, and the tool cannot tell it from a tag gone stale, so it reports.
> - **Scopes.** `exported` (the default: the actors whose name reaches an output — a sensor host, an
>   `RS_Track` actor, a property tracker, an actor a segmentation sensor would label *[widened
>   2026-10-14 by the sixth addition: a mesh with the default thermal tag, and the custom prefixes
>   of the audited world's Stencil-mode thermal and segmentation sensors]*); `all` (what
>   the Outliner lists) and `selection`, editor only; `class:<ClassName>`.
> - **The level mark.** Tagging scope `exported` writes ONE tag on the level's WorldSettings,
>   `RS_ActorNames=exported`: the level DECLARES that its exported actors carry their labels. A
>   marked level is audited at every `start_recording`, and one Warning names the placed actors that
>   no longer hold to it (added since, relabelled, duplicated). An unmarked level is never audited
>   and logs nothing. The mark has one value on purpose: a mark that could carry a class or a
>   selection would let one partial tagging run silently narrow what every later session checks.
>   The key is not `RS_Name…` because the RS_Name reader would call such a tag malformed.
> - **Entry points.** Editor console: `rs.ActorNames.Preview` / `Tag` / `Unmark`; every build:
>   `rs.ActorNames.Check`. Blueprint / Python: `URsActorNameLibrary`. Command line:
>   `-run=RsActorNames -Mode=preview|check`, which loads the WHOLE level from disk (every actor file
>   of a partitioned level, every sublevel), writes a report and exits 0 / 1 / 2 — the complete
>   check, where a console command sees only what an editor session has loaded.
>   `Content/Python/tag_actor_names.py` tags and saves without the editor window. render_api runs
>   the audit before a render (`sequence_settings.actor_names`: `report`, or `refuse`).
> - **The command line does not write.** A first version tagged and saved from the commandlet. A map
>   loaded there is never initialized as a world, and the engine's map save initializes it for the
>   save and tears it down again. Read in engine source, not run: that teardown destroys child
>   actors; actor files saved before any initialization have their streaming descriptor computed
>   from unregistered components; and the level judged afterwards is the one in memory, not the
>   files. Tagging therefore saves only inside a real editor process, through the editor's own
>   save: the console command plus the user's save, or the script.
> - **A missing sublevel file stops this utility's saves.** The engine drops a streaming entry whose
>   file is missing when it loads the map, in the editor as in the commandlet (observed), so ANY
>   save of that map afterwards writes it without the reference. `Tag` and `Unmark` are refused
>   for such a level, the script saves nothing, and the commandlet exits 2 naming the sublevel.
>
> *Two actors under one name are REPORTED, not refused* (this replaces nothing: two SENSORS on one
> folder are still refused, above). One `Error` per shared name at `start_recording` and per late
> arrival, and `shared_actor_names` in the recording replies. *[2026-10-19: ONE Error per name for
> the world's life, from the ledger, the moment a second live object is written under it in one
> namespace; `shared` in the report (`actor_names`); render_api's `refuse` now fails on it.]* Refusing would stop a recording over
> an authoring slip the files still record faithfully; silence left two TrackedActors records and
> two `instance_map` entries a reader cannot tell apart. Property trackers are compared among
> themselves there (their names are keys of `properties`, not actor names); the AUDIT compares every
> actor with every actor, because by-name lookups do not look at the class.
>
> *A name for an actor spawned at runtime:* `Set RS Name` (`URsActorNameLibrary::SetRsName`). No
> level tagger can reach an actor a Blueprint spawns, and a class-default `RS_Name` gives every
> instance the same name. The node refuses an unsafe or taken name and an actor the plugin already
> writes under another name; the reliable place to call it is before the actor begins play.
>
> *Segmentation's runtime `RS_Name:<FName>` stamp is deleted* (the "runtime stamping stays only as a
> fallback" sentence below no longer describes the code). Since 2026-09-25 it stamped the name the
> actor already exported under, so it changed no name, and it made an untagged actor read as tagged:
> the audit could not see it. Selection never relied on it.
>
> *Not covered, on purpose or not yet:* content of a level instance is named in the instance's own
> level, and two placements of one level share those names; a level streamed in after a session
> started is not audited by that session; World Composition tile levels are not audited; the
> placed-versus-spawned test is the engine's level-load mark, whose known exceptions are listed at
> the code line. Tests: `RealisticSensors.ActorNames.*`, `RealisticSensors.Export.SharedActorName.*`
> *[2026-10-19: ported to `RealisticSensors.Names.Report.*`]*,
> `RealisticSensors.Segmentation.RegistrationAddsNoRsNameTag`.

> **Amended 2026-09-28, second (the thermal host project's RS/Tempo plan step 0a-2, owner decision Q24):** every
> place RS matches an actor by a NAME uses this ADR's name — `UThermalSensor::MakeActorKeyName`
> (the `RS_Name` value, else the FName), trimmed and case-insensitively — never the label:
> `find_sensor` (its param is renamed `host_label` -> `host_name`), the `rs.Stage.ClearAll` keep-list
> (stage.json `skip_clear`), `rs.Thermal.SetSourceEnabled` and `rs.Thermal.ProbeFrontWeight`. A tagged
> actor answers to its `RS_Name` only. `find_actors` now reports that name as `addressable_name`, and
> `rs_client.find_sensor(<ActorHandle>)` sends it, so the client never re-derives the rule from `tags`.
> The stage actors these lists name that carry no `RS_Name` need one (inventory for that step: the thermal host
> project's `<host-evidence>\phase0\0a2_tag_inventory.json`). Tests: `RealisticSensors.Api.FindSensor.
> HostByAdr0024Name`, `RealisticSensors.Stage.ClearAllSkipByAdr0024Name`.
>
> **Amended 2026-09-28 (the thermal host project's RS/Tempo plan, phase 0a — the game target did not compile against
> `GetActorLabel`):** outside editor builds the label is not assumed to exist. `find_actors`' `label` /
> `label_contains` filters are REFUSED (-32602) in a non-editor build instead of quietly matching
> `GetName()`. `SetWeather` / `set_weather(volume_name=...)` addresses a weather volume by this ADR's name —
> its `RS_Name` value, else its FName (`UThermalSensor::MakeActorKeyName`) — never its label; the param was
> `volume_label`. Tests: `RealisticSensors.Thermal.SetWeather.*`.
>
> **Amended 2026-09-25 (owner decision, an idea of the thermal host project) — the EXPORTED name drops rung 2.**
> An actor's name in every output — the writers table, `## The writers` below *[the list that
> stood here, amended 2026-10-19]* — is ONE rule,
> `FSensorExportUtils::GetActorExportName` *[2026-10-19: removed — `FRsNameRegistry::NameForWriting`
> / `NameForLookup`]*: its `RS_Name` tag value (parsed by `ParseRsTag`), else
> its FULL FName, unstripped (`BP_Drone_C_1`), path-sanitized. Never `GetActorLabel()`: the label
> does not exist in a cooked build, so rung 2 made one level export under different host folders
> and names per build; and stripping the FName's `_C_<n>` / `_<n>` suffix made `BP_X_C_0` and
> `BP_X_C_1` share a folder. It therefore never differs between editor and cooked builds, and two
> hosts collide only by carrying one `RS_Name` value or sharing an FName across sublevels — an
> authoring error the world subsystem and the controller REFUSE (follow-up, same day): the second
> sensor on the folder is not recorded — judged against the sensors of THIS session, and (since
> 2026-10-05) against what the RUNNING sessions in the world hold — the other owners' and, for a
> sink address, its own: a sensor's resolved folder and, for a sink that addresses records by export
> name such as `ros`, the address that sink gives it (`FSensorExportClaims`) — with an
> Error naming both, and `start_recording.refused_sensors` / `attach_sensor.refused` name it
> (`FSensorInterfaceUtils::FindExportPathHolder`). An `RS_Name` value that is not a safe folder
> name (`IsSafePathName`, the attach-name rule) is refused as identity — the FName is used, with an
> Error — and `set_actor_tags` refuses to write one: it named the folder sanitized but selection and
> the level key used it raw, so one actor had two names — this includes the Windows device names in
> any case (`Aux`, `con`, `Nul.x`, `COM1`). render_api therefore stamps a label's SANITIZED form
> (`Main Camera` -> `RS_Name:Main_Camera`, one warning) and wires by it. A world session's refusals
> last until its next start (a refused sensor that is detached is dropped); a controller's until
> the sensor is unregistered; `get_recording_status.refused_sensors` and `list_sensors` /
> `find_sensor` `refused` report the current ones. Tests: `RealisticSensors.Export.
> FolderCollisionRefused`, `.ReusedSessionNameNoFalseCollision`, `.UnsafeRsNameRefused`,
> `RealisticSensors.Controller.FolderCollisionRefused`.
> This is the thermal level key's rule too (`UThermalSensor::MakeActorKeyName`, unsanitized).
> Rung 2 (`label=`) stays for SELECTION in the editor (find_actor), which is unchanged. A sensor's
> folder is likewise its full component name (never stripped), and `attach_sensor` defaults the
> name to the sensor type and refuses one in use or one that is not a safe folder name. Replaced
> `GetCleanActorName` / `GetTrackedActorName` (and the record's separate `HostRsName`, now
> redundant). Tests: `RealisticSensors.Export.ActorFolderIsRsNameOrFullName`,
> `.SensorFolderIsFullComponentName`, `.SanitizePathName`, `RealisticSensors.Api.AttachSensorNaming`.
>
> **Amended 2026-09-01 (owner decision):** every `RS_` tag is READ with either separator —
> `RS_Name=Foo` and `RS_Name:Foo` resolve identically, and the key is matched
> case-insensitively — through the one shared splitter `FSensorExportUtils::ParseRsTag`;
> the canonical WRITTEN spellings are unchanged (`RS_Name:` here, `RS_<Key>=` elsewhere).
>
> **Status (2026-07-10):** Accepted; bake-time stamp + selection wiring IMPLEMENTED in RS
> (`setup_stage.py` identity stamp, `testing.py` `_find_actor_by_key`) — **VERIFIED LIVE
> 2026-07-10**: `setup_stage.apply("S00_Static")` in a headless UE 5.7 editor stamped
> `RS_Name:S00_StaticCube` / `RS_Name:S00_Spectator`, dirtied + saved the map package, and a
> FRESH editor process read both tags back from the saved umap (one carrier each); a re-apply
> in that second process stamped nothing (zero `identity tag` log lines), confirming both
> persistence and idempotency. All 14 stage maps re-baked + saved the same day (S00 stamped
> nothing on its second pass — idempotency held in the sweep). The runtime SELECTION path is
> also live-verified (2026-07-10): S00_Static `--mode reattach` over HTTP resolved both actors
> via `find_actor(tag="RS_Name:<key>")` — 3/3 checks green, zero `fell back to label=`
> warnings. Mechanism proven on S00; the other stages' reattach runs are the standing
> staircase regression, not an open identity question.
> Still open: the `find_actor(rs_name=...)` convenience and the per-level editor utility.
> Amended 2026-07-09 — an earlier draft listed render_api as a caller of the *persistent*
> stamping primitive; it is not (its `apply_tags` never calls `Modify()`).
>
> **Status (2026-07-07):** Accepted (implementation pending). Decided by the Body (Scott)
> while scoping the label→tag work after the rs_client restructure (RS branch `5.7`). Makes
> explicit an identity model the code **already uses in several places** — `GetCleanActorName` +
> `SensorWorldSubsystem` resolution, the segmentation sensor's runtime `RS_Name` stamp, and
> **render_api, which already stamps `RS_Name:<name>` on every sequenced actor** — and records the
> open decision: the persistent snapshot is **bake-time only**, produced by a **shared stamping
> primitive** (render_api already; setup_stage next; a general per-level utility as the piece that
> unlocks non-thermal use). *[The parenthetical is WRONG — render_api's stamp is transient, not a
> caller of the persistent primitive. Left as written; corrected in the 2026-07-09 status above.]*
> Formalises the `label=` choice recorded ad hoc in `NOTES.md` G28 (M3.8).
> Unblocks review §5.2 packaged-build blocker #1.

## The writers

Every output that writes an actor's name into a recording's data, ONE row each: `ERsNameWriter`
(`Core/RsNameRegistry.h`), keyed as `FRsNameRegistry::WriterKey` spells it (the report's `writers`).
Each takes the name from `FRsNameRegistry::NameForWriting`, which records the write in the world's
ledger. This is the one hand-written table of them (the wire schema's enum repeats the keys): other docs point here, and
`RealisticSensors.Names.Guard.AdrTableNamesEveryWriter` fails when it names another set than the
code (as it does when the wire schema's enum of `actor_names_report` `unnamed[].writers` does).
*Might* is the audit's scope (what the tagger stamps); *will* is what it refuses (owner's decision
2026-10-19, Q-B) — a driven sensor is a World one, a Manual one, or a Group one whose controller the
level holds.

| Key | Output | Owners | Namespace (Q-C) | The audit stamps it (might) | The audit refuses it (will) | Locked by (S9) |
|---|---|---|---|---|---|---|
| `sensor_host` | a sensor's host folder `<root>/<host>/<sensor>/` and every record's `HostName`, which a name-addressed sink addresses (`ros`: topic `/rs/<host>/<sensor>/…`, `frame_id`); the records keep the name the session admitted the sensor under | world session, controller session, Manual sensor | the session's output root (World, Controller) while a running session holds the sensor; else (a Manual sensor, or a World or Group one between sessions) the sensor's own export base path (`GetExportBasePath`: after a session, the folder that session gave it); plus, for a session's write, `sink\|<sink>` for each name-addressed sink in the session's list, where names compare as that sink spells the host | any sensor component on the actor | a driven sensor component on it | the running World or Controller session the sensor joined (admitted AND initialized); a Manual sensor's host is not locked |
| `tracked_actor` | TrackedActors `actors[].name` | world session | the world session's output root | `RS_Track` | `RS_Track`, with the recorder's `bExportActorMetadata` (a game world's own `USensorWorldSubsystem`; in an editor world its class default) | the running world session that took it in |
| `property_tracker` | TrackedActors `properties.<key>` | world session | the world session's output root; clashes only with trackers (Q-A) | a property tracker, excluded from capture or not | a property tracker not excluded from capture, with the recorder's `bExportActorMetadata` (a game world's own `USensorWorldSubsystem`; in an editor world its class default) | the running world session that took it in |
| `segmentation_instance` | `instance_map.json` `actors[].actor_name` | world session, controller session, Manual sensor | that segmentation sensor's: its running session's root, else its own export base path | the default `RS_Seg=` prefix or a labelled mesh, whatever the level holds; the own prefix of a segmentation sensor of the level; a mesh a Stencil-mode thermal sensor of the level gives custom depth | a driven segmentation sensor of the level with `bEnableInstanceOutput` that registers it: by its own prefix (the default one when that is its prefix), by a labelled mesh, or by a mesh a Stencil-mode thermal sensor of the level gives custom depth | a running World or Controller session holding that sensor, only when the sensor records it (`bEnableInstanceOutput` with its records open; a `files` sink is not asked), from that write to the session's end: one with the flag off locks nothing |
| `thermal_stencil` | `sensor_config.json` `stencil_allocations[].actor_name` of a Stencil-mode thermal sensor | world session, controller session, Manual sensor | that thermal sensor's: its running session's root, else its own export base path | a mesh with the default `RS_Thermal=` prefix, whatever the level holds; a mesh with the own prefix of a Stencil-mode thermal sensor of the level | a driven Stencil-mode thermal sensor of the level with `bExportConfigMetadata` that allocates a stencil for it | a running World or Controller session holding that sensor, only when the sensor records it (`bExportConfigMetadata`, re-recorded at every session start; a `files` sink is not asked), from that write to the session's end: one with the flag off locks nothing |

- **Outside the registry (S1):** thermal level keys (`RS::Thermal::MakeActorKeyName`, unsanitized)
  and the RPC's ids (`actor_id`, `sensor_id`, `get_thermal_inputs`' `rs_name`) are lookups, not data.
  A thermal level keyed by another object's written name is a Warning (`thermal_key`).
- **Sinks are not writers (S3):** a sink (`files`, `ros`) takes the name from the record it is
  given — the `sensor_host` writer's `HostName`.
- **The ledger and the report (S4, S7, S8, S10):** every write lands in the world's `FRsNameLedger`
  for the world's life; two objects written under one name in one namespace while both exist are a
  clash — ONE Error per name, `shared` in the report, a `refuse` render fails — and the report
  (`actor_names`, schema `actor_names_report`; every ended `Game` or `PIE` world's is handed off
  for render_api) lists `unnamed` and the Warnings beside it.
- **A property tracker and an actor under one name** are a Warning (`tracker_and_actor`), never a
  clash (Q-A): the name sits in two lists of one TrackedActors file, and it is how a consumer joins
  the pose to the values.

## In plain terms

You author actors by the name you see in the World Outliner — `S00_StaticCube`, `Cam_Mobile`.
That name is `GetActorLabel()`, and it's **editor-only**: in a cooked/Shipping build it's gone,
collapsing to the internal `GetName()`, which is unreadable and *drifts* (rename or duplicate an
actor and the label says `TemplateCube_Rounded_48` while `GetName()` says `..._5` — G28's silent
mis-tagging bug). We want to keep authoring by the readable name **and** have selection resolve
reliably, including in cooked builds — without hand-maintaining an identity field on every actor.

The answer is already the shape of the code: an actor's identity is a **readable name carried in
a stable `RS_Name:<id>` tag**, resolved by a precedence chain, and **derived from the readable
name at author (bake) time** so nobody curates it by hand. Author by the name you see; the bake
snapshots it into a tag that survives cooking; selection prefers the tag.

**RS_Name is a convenience layer, not a gate.** It is opt-in, and it exists for **the actors you
know and care about a priori** — the ones you name in a config, a `stage.json`, or a render
sequence. An actor *without* an `RS_Name` tag is still fully selectable — by `name=` (matches
`GetName()`, which *is* cook-safe, just ugly and drift-prone) or by `label=` in the editor. So
nothing becomes unselectable; `RS_Name` simply upgrades the *handle* — a stable, readable,
cook-safe alias — for the named subset. The lower precedence rungs remain the universal fallback
for everything else.

## Decision

**Identity resolves by precedence (most-specific wins) — this already exists, keep it:**

| Rung | Source | Cook-safe? | Where |
|---|---|---|---|
| 1 | `RS_Name:<id>` tag (opt-in) | **yes** | `SensorWorldSubsystem` reads it first (`SensorWorldSubsystem.cpp:660`) |
| 2 | `GetActorLabel()` (outliner name) | no (editor-only) | `GetCleanActorName` under `#if WITH_EDITOR` (`SensorExportUtils.cpp:200`) |
| 3 | cleaned `GetName()` | yes (but drifts / unreadable) | `GetCleanActorName` fallback |

**The `RS_Name` tag is the canonical, cook-safe carrier of the readable name.** A *tag* — not a
`UPROPERTY` or a dedicated component — because it's the lightweight primitive the subsystem,
segmentation, tracking, and render_api already speak.

**This is not thermal-stage-specific — it's cross-cutting, and already in use:**
- **render_api** stamps `RS_Name:<name>` on every sequenced actor, spawned or found
  (`keyframes.py:976,1002`), and selects cameras by "label **or** RS_Name tag value"
  (`keyframes.py:103`). It runs in-editor (label always available), so it uses `RS_Name` for
  **stable config→actor reference**, not cook-safety — but it's the same tag and the same pattern.
  Its stamp is **transient**: `apply_tags` (`keyframes.py:287`) appends to `actor.tags` without
  `Modify()`, so the tag lives only for that editor session. Correct for render_api, which stamps
  and renders in one process — but it is prior art for the *tag + precedence pattern*, **not** for
  the persistent primitive below.
- **Actor tracking** exports any `RS_Track` actor's identity via `GetCleanActorName` (rungs 2/3)
  with `RS_Name` (rung 1) as the override (`SensorWorldSubsystem.cpp:195,213`).
- **Segmentation** auto-stamps `RS_Name` at runtime for instance identity
  (`SemanticSegmentationSensor.cpp:517,706`). *[Amended 2026-10-13: that stamp is deleted — see the
  amendment at the top. Segmentation names an actor by `GetActorExportName` and writes no tag.]*
  *[Amended 2026-10-19: by `FRsNameRegistry::NameForWriting`, the `segmentation_instance` writer.]*

**Generation is BAKE-TIME ONLY, via a shared stamping primitive.** The primitive is "stamp a
persistent `RS_Name:<readable name>` at author time." Persistence means `Modify()` before the tag
write — without it the tag is memory-only and the next Editor save drops it (the G60 bug; see the
`CRITICAL` note in `setup_stage.py`). It has **two** callers, ranked by readiness:
1. **setup_stage.py** — stamp persistent `RS_Name:<stage.json actor key>` per stage actor
   (extends the tag authoring it already does; `Modify()` + save). Zero extra manual work — the
   key is what you already write. **This is the piece the stage suite needs.**
   Two constraints found in implementation:
   - Stamp the **stage.json key**, not `GetActorLabel()` — `_find_actor_by_name_or_label()` may
     have matched the actor by `GetName()`, and the key is what selection looks up.
   - **Rebuild, don't append.** A renamed key would otherwise leave a stale `RS_Name` tag beside
     the new one, and rung-1 resolution takes the *first* match. `rs.Stage.ClearAll` strips only
     `RS_Thermal*` (`ThermalWorldSubsystem.cpp:2053`), so it will not clean this up. Dropping any
     existing `RS_Name:` tag before writing keeps it idempotent *and* rename-safe.
2. **A general per-level editor utility** — "stamp `RS_Name` from `GetActorLabel()` over a
   selection (or a whole level)." This is the piece that unlocks **general rs_client use in
   preconfigured, hand-authored levels** — where neither render_api nor setup_stage is involved.
   Same primitive, exposed as an editor action. **Deferred as implementation, but named as the
   general unlock — not a fringe save-hook.** *[Amended 2026-10-13: built — `FRsActorNames`, the
   amendment at the top.]*

**render_api is NOT a caller of this primitive** (an earlier draft listed it first). Its stamp is
transient by design and it never persists a tag; it needs no change and it does not contribute
bake-time coverage. Bake-time coverage is `setup_stage.py` alone until the per-level utility lands.

Runtime stamping stays only as a fallback for untagged actors that reach capture; it is not what
pre-runtime selection relies on (transient, and in a cooked build it snapshots `GetName()`).
*[Amended 2026-10-13: no runtime stamping is left. An untagged actor that reaches capture is
exported under its FName by the rule itself, with no tag written.]*

**Selection: prefer the tag where cook-safety or stability matters.** The stage harness reattach
path (`rs_client/testing.py:396,413`, `find_actor(label=...)`) switches to selecting by the
`RS_Name` tag. `label=` / `label_contains` stay on the API for interactive editor use. **API gap
to close:** `find_actor` today resolves `name` / `label` / `tag` filters, but has no dedicated
`rs_name=` that walks the rung 1→3 precedence — a client must pass `tag="RS_Name:<id>"` literally.
A small `rs_name=` convenience (server resolves the chain, mirroring `GetCleanActorName`) gives
clients one clean identity concept.

## Considered options

- **Force `GetName()` as identity.** Rejected. It drifts on rename/duplicate (G28) and is
  unreadable (`_C_UAID_…`, auto-suffixes). Kept only as the rung-3 last-resort fallback — which is
  fine precisely because `RS_Name` is opt-in over the top of it (untagged actors still resolve here).
- **Actor GUID (`FGuid`/`AActor::GetActorGuid`).** Rejected as the *author-facing* key: stable and
  rename-proof, but opaque — you can't type it or read it in a diff. Viable only as a *machine-side
  companion* for exact cross-frame matching; it does not replace a readable name.
- **A dedicated identity `UPROPERTY` / component.** Rejected: heavier than a tag, needs a component
  on every actor, no advantage over the `RS_Name` tag the system already resolves.
- **Runtime-only stamping as the primary mechanism** (the segmentation sensor's approach for the
  whole system). Rejected: transient (can't help selection that runs before/without the seg
  sensor), and in a cooked build it snapshots `GetName()` (no label at runtime), defeating
  readability. Bake-time — in the editor, where the label *does* exist — is the correct moment.
- **A single always-on editor save-hook that stamps every placed actor on every save.** Rejected in
  that form: too broad (tags actors nobody named, dirties packages on every save). The general
  per-level utility above is the deliberate, on-demand version — you run it over the actors you
  care about, consistent with `RS_Name` being opt-in.

## Consequences

- **render_api:** no change — prior art for the tag + precedence *pattern*, not for the persistent
  stamp (its `apply_tags` is transient; no `Modify()`). It contributes no bake-time coverage.
- **setup_stage.py:** gains one step — stamp persistent `RS_Name:<key>` per authored actor
  (idempotent; `Modify()` + save; rebuild-not-append so a rename cannot leave a stale tag).
- **rs_client harness:** reattach selection + sampling resolution switch from `label=` to the
  `RS_Name` tag; `label=` / `label_contains` remain for interactive use. The switch keeps a
  `label=` fallback with a warning, so stage maps not yet re-baked still resolve in-editor —
  the fallback is editor-only by construction, so it cannot mask the cooked-build case.
  Safe against the reattach sweep: `Stage.ClearAll` strips only `RS_Thermal*`, and
  `set_actor_tags(mode="set")` only strips KEYS present in its input — and the sweep never
  sends an `RS_Name` input. *[Amended 2026-09-01: "never `RS_Name:`" was true only while the
  strip keyed on the literal prefix. It now strips by key across BOTH separators, so any
  caller that sends an `RS_Name` input — `RS_Name=X`, `RS_Name:X`, or the bare `RS_Name` —
  DOES replace the bake stamp. The sweep's safety now rests on what it sends, not on an
  exemption. Capture `set_actor_tags`' returned list before mutating if you must restore.]*
- **Packaged-build gateway:** the stage suite stops depending on `GetActorLabel()` → runnable
  against cooked/Shipping builds (review §5.2 blocker #1).
- **Nothing becomes unselectable:** untagged actors still resolve via rungs 2/3 (`label=` /
  `name=`). `RS_Name` only adds a better handle for the named subset.
- **No new resolution code** for the core chain — `GetCleanActorName` / `SensorWorldSubsystem`
  already resolve it. This ADR adds *persistent generation at bake* + *selection wiring* + an
  optional `rs_name=` API convenience.
- **Bake-time coverage is `setup_stage.py` alone** until the per-level utility lands (an earlier
  draft said "render_api + setup_stage" — render_api's stamp does not persist).
- **Deferred, named (the general unlock):** the per-level "stamp `RS_Name` from labels" utility for
  hand-authored levels. General preconfigured-level users hand-pin `RS_Name` or use
  `label=`/`name=` in the meantime. *[Amended 2026-10-13: no longer deferred — the amendment at the
  top.]*
  *[Amended 2026-09-01: `find_actor(rs_name=...)` is no longer deferred — it LANDED as a
  `rs_name` filter on the `find_actors` RPC, matching the RS_Name VALUE through the shared
  splitter (trimmed, case-insensitive, either separator), and the rs_client harness'
  `_find_actor_by_key` now resolves through it. The exact `tag="RS_Name:<key>"` compare it
  replaced could only ever see the ':' spelling.]*
