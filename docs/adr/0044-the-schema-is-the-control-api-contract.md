# 0044 — The schema is the control API's contract, checked by the server on every call and every reply

> **Status: Accepted 2026-10-22 — the owner's answers D1 and D2 in the testbed's 2.1d plan** (a testbed
> record); decision 10 (bounds and timeouts) from the owner's D5 answer, with the advance limit chosen 2026-10-23. Built in testbed 2.1d T2a (the params check, RS `46d770bb`, `7ab8a1e0`) and T2b (the reply check, the
> every-method test, rs_client's schema copy). It amends ADR-0037 decision 4 and ADR-0039 decision 7, which froze the
> JSON-RPC surface ("no new methods").

## In plain terms

RS's JSON-RPC control API is described in one hand-written file, `Schema/rs_api.schema.json`. Until now the server
did not read it. Each handler checked its own parameters, or did not: a misspelled `tick_policy` ran as EveryFrame,
a `capture_rate_hz` of 0 ran as 0.1 Hz, and the schema and the handlers drifted apart because nothing held them
together. The replies were described in the file and checked by nobody.

Now the file is the contract, and the server enforces it:

- it **loads** the schema when it starts and refuses to listen without it;
- it **checks every call's params** against the method's `params` schema before the handler runs (-32602 with
  `data.field`);
- in every non-shipping build it **checks every reply** against the method's `returns` schema (and an error's
  `data` against `definitions.error_data`); in an editor build a mismatch becomes an error;
- `rs_client` **ships a byte-exact copy** and refuses, at `RsClient.connect`, a server whose `schema_version`
  differs.

## Decisions

1. **The schema is the contract.** `Schema/rs_api.schema.json` is the one description of every method's params,
   reply and errors. A handler does not re-check what the schema says (a check the schema makes first is deleted,
   testbed 2.1d T2b); it judges only what the schema cannot express (one of two params required, a bound after a
   float cast, the world's state).
2. **A change to the contract goes into the schema and its tests in the same commit** — the handler, the schema, the
   version (`version` and `USensorApiSubsystem::SchemaVersion`, equal), the rs_client copy, and a line in
   `docs/merge-to-5.8.md`. Allowed without further decision: **new methods, tighter checks** (a value the server
   used to accept is refused), and **structured errors** (more `error.data`). A change that loosens a check or
   changes what an accepted call does is a decision of its own. (That last rule was written in T2b without a
   decision; the owner adopted it on 2026-10-23.)
   Correction 2026-11-02: `docs/merge-to-5.8.md` (the RS merge notes) is archived and is not in the public repository.
3. **The one break happens at the fresh-history re-pin.** The amended freeze (ADR-0037 decision 4, ADR-0039
   decision 7) promised consumers an unchanged surface. Every consumer re-pins once when the repositories move to
   fresh history (testbed ADR-0043); the changes of testbed 2.1d — strict params, errors with `data`, the
   refused fallbacks, the new methods — reach them in that one re-pin, each listed in the RS merge notes.
4. **The checker implements exactly the keywords the schema uses, fourteen:** `type`, `properties`, `required`,
   `$ref`, `additionalProperties` (a boolean), `items` (one schema), `enum`, `minimum`, `maximum`,
   `exclusiveMinimum`, `minLength`, `minItems`, `maxItems`, `oneOf` (`Private/Api/RsJsonSchema.h`). It ignores only
   the annotations `description`, `default`, `examples`, `title` and `x-` keys. **Any other keyword, at any depth,
   fails the load**, and so does one of these in a shape the checker does not implement (a schema-valued
   `additionalProperties`, a tuple `items`). *Why:* a keyword the checker skipped would pass every value silently —
   a check the schema promises and the server does not make. No third-party library: the fourteen are a few hundred
   lines with a red test each (`RealisticSensors.Api.Schema.Checker.EachKeywordRefuses`).
5. **The version is checked at load.** A schema file whose `version` is not the build's `SchemaVersion` fails the
   load as a missing one does: the server logs an Error, does not listen, and dispatches nothing. A schema staged
   from another build would otherwise check calls against another contract.
6. **Property names and string enum values match ignoring case; numbers must be finite.** *Why:* `FJsonObject`'s
   field lookup ignores case, so a handler reading `tick_policy` reads a `Tick_Policy` key too; an exact match in the
   checker would let that key past its checks while the handler still read it. The checker checks what the handler
   reads. Enum values follow the same rule because the handlers' enum parsers ignore case (the stage tests send
   `set_weather` `type` `"Clear"`), and every parser must: `landscape_grass` did not, and was fixed (T2b). Finite:
   JSON has no NaN or infinity, but UE's reader turns `1e999` into one.
7. **The reply check's scope is fixed at compile time** (`USensorApiSubsystem::CheckReply`):
   - **Editor binaries** (`WITH_EDITOR`: the editor, `UnrealEditor.exe -game` as the stage runner launches it,
     `UnrealEditor-Cmd` automation): the reply is replaced by -32603 `data {reason: "reply_schema", field}` (the
     path in the reply, `result.<path>` or `error.data.<key>`) and an Error names the method and the field. Every
     staircase stage, stage test and golden run gets the strict check at no extra test cost.
   - **Packaged non-shipping builds:** the Error is logged and the reply is sent unchanged. *Why:* a packaged build
     is what a consumer runs; a missing line in the schema must not break a call that works for them.
   - **Shipping:** no check.
   A C++ test (`RealisticSensors.Api.Schema.Reply.EveryMethod`) calls every registered method once, through the
   real `/rpc` route, and fails for a method it has no call for — compared with the server's registered list, not a
   hand list — so a new method cannot skip the reply check.
8. **A method's `errors` lists exactly the codes its handler and the helpers it calls can return.** The envelope and
   dispatch-level codes — -32700, -32600, -32601, the params check's -32602, -32603 `schema_unavailable` and
   `reply_schema` — can come from any method and are left out (the schema's ERROR CONVENTIONS).
   `rs_client/tests/test_schema_contract.py` derives each handler's codes from the source and fails on any
   difference; a code a helper returns but a call site cannot reach is marked `errors-unreachable` at the call.
9. **rs_client carries the contract it was written against.** `rs_client/schema/rs_api.schema.json` is package
   data, equal to the plugin's file byte for byte (a fast-lane test); `RsClient.connect` calls `describe` and raises
   `RsSchemaMismatch` when the server's `schema_version` is not the copy's `version`.

10. **A call that can block past 5 s is bounded, and the client waits for it at least as long as its worst case
    times a margin** (testbed 2.1d D5, D-3; built in T3b, the max rule and the worded exclusions in T3c). Such a
    method carries `x-worst-case-seconds` and `x-worst-case-basis` in the schema; the top level carries
    `x-timeout-margin` (3) and `x-measured-on` (machine, date, stage, per-step cost, script, runs). rs_client's
    timeout for such a call is the LONGER of that worst case times the margin and the client's `timeout_s`
    (`rs_client.method_timeout_s`, used by `RsClient._call`); every other method waits `timeout_s` (default 30 s).
    - **What the number is:** the bound of the parts its basis lists — each measured, or set by design (a flush's
      own timeout) — on the measuring machine. It is not the longest the call can take. Each basis names what it
      leaves out, and a part with no bound stays named, not numbered: `capture` leaves out each sensor's GPU
      readback wait (5 s per required queue, `FSensorAsyncReadback::RequiredFlushTimeoutSeconds`; 0.25 s per
      companion) and, in an editor build, the session's first Material-mode thermal capture compiling its pass
      shaders (`UThermalSensor::CompletePassShadersOncePerSession`), which has no bound; `stop_recording` leaves out
      each sensor's tail drain; `start_recording` leaves out the take-over's embedded stop's tail drains and a fresh
      folder larger than the one measured; `detach_sensor` leaves out a GPU that does not complete its copies and
      an export-slot wait.
      - 2026-11-24: thermal's own step is gone (RS ADR-0053, decision 10). What `capture` leaves out in its place: in
        an editor build, the first capture of a recording by a segmentation or thermal sensor waiting for the engine
        to build missing shaders (ADR-0053's rounds), which has no bound of the sensor's own; the schema's basis says
        so.
    - **Why an explicit timeout only lengthens:** the caller knows things the schema cannot bound — that its first
      capture will compile shaders, that its disk is behind a recording backlog. The first form of this rule
      (T3b) made the schema's figure win for these methods whatever the caller passed, which cut the goldens'
      120 s and S09's 240 s to 18 s on `capture`, under a figure that does not cover the shader compile. That was
      wrong; the max keeps the schema's figure as the floor and the caller's as the ceiling it chose.
    - **Why the margin:** the worst case is the MEASURING machine's. A slower machine, or a busier one, would
      otherwise time out on a call that would have finished — the client would give up on work the server is still
      doing, and the caller would retry it. Three times leaves room for a machine about a third as fast.
    - **The sizing rule:** each step maximum is a round number at least 10x the largest value any RS caller sends
      (stage tests, goldens, scripts, rs_client defaults), and its worst case — the per-step cost times the
      maximum, plus 0.5 s for the round trip — may not pass 300 s; a maximum that would is the owner's call. The
      per-step cost is ONE figure for all three marches, 2.2 ms: the slowest single call measured, rounded up.
      They run the same step (`StepODE` and `AdvanceLevels`), and its cost depends on the hour (a spin-up's
      steps cost 1.14 ms to 13:23 and 1.30 ms to 16:10; one 10000-step advance took 2.16 ms a step), so a
      method's own median would undersize it.
    - **The figures** (S09_Outdoor, the heaviest stage for the solver: 11 dynamic components and 30 levels, 1.04
      ms per solve iteration against 0.15 ms or less on every other stage; AMD Ryzen Threadripper PRO 5995WX,
      128 logical processors, 95.9 GiB RAM, RTX 4090; 2026-10-23):

      | method | maximum | caller it covers | worst case | client waits |
      |---|---|---|---|---|
      | `solve_thermal_steady_state` | `max_iterations` 100000 | 10000 (S06, S09, S13, S14; `StageRunner`) | 221 s | 663 s |
      | `thermal_diurnal_spinup` | `max_steps` 20000 | 2000 (the rs_client default; S13) | 45 s | 135 s |
      | `advance_thermal_seconds` | 100000 steps | 7508 (S03: 250 s at the 0.0333 s step) | 221 s | 663 s |
      | `capture` | — | — | 6 s (5 s flush + 0.33 s) | 30 s (18 s, under the default `timeout_s`) |
      | `stop_recording` | — | — | 6 s (5 s flush + 0.71 s) | 30 s (18 s, under the default) |
      | `start_recording` | — | — | 20 s (three 5 s flushes + 1.35 s + 3.3 s fresh delete) | 60 s |
      | `detach_sensor` | — | — | 51 s (8 tail frames x 5 s + two 5 s flushes + 0.5 s; by design) | 153 s |

      "Client waits" is with the default `timeout_s` of 30 s; a longer `timeout_s` wins where it is longer. The
      fresh delete is about 3.3 s for a folder of about 4,000 files / 211 MB on S09_Outdoor (testbed 2.1d T3b
      review). `detach_sensor`'s tail is at most 8 frames because the session-end drain exports only frames the
      sensor's readback queues hold, and a queue holds at most `FSensorAsyncReadback::MaxPendingRequests` (8).

      Ref: `ExternalAssets/rs_client/scripts/measure_thermal_step_cost.py`; runs
      `<scratch>\2.1d\T3b\measure\S09_Outdoor-steps-20261023T064226Z.json`,
      `S09_Outdoor-capture-20261023T065143Z.json`, `census-all.txt` (all 15 stages).
    - **Above a maximum the call is refused, never clamped:** -32602 `param_invalid` with its field for
      `max_iterations` and `max_steps` (the schema's `maximum`). `advance_thermal_seconds`' step count is derived
      (seconds over the step, plus one short step for a remainder), so its handler refuses it: -32602
      `step_cap_exceeded`, field `seconds`, data `{steps, step_limit}`. The advance limit was 1e6 steps, whose
      worst case is about 2,200 s; the owner chose 100000 on 2026-10-23 (option A of three: 100000; keep 1e6;
      something between). The thermal subsystem's own `MaxAdvanceSteps` (1e6) guard for C++ callers is
      unchanged: thermal computation is frozen, and these are refusals at the door.
    - **Rejected: a wall-clock budget** (stop a march after N seconds, say). Its result would depend on the
      machine's speed — how far a solve got would differ run to run and machine to machine, which is the
      variation the goldens exist to catch. A step maximum keeps every accepted call's result machine-independent.
    - Tests: `RealisticSensors.Api.Schema.ThermalStepMaximums` (each maximum + 1 refused with its field; each
      maximum accepted; a step count that overflows a double is refused with no `steps` in data), rs_client `tests/test_call_timeouts.py` (the
      schema's worst cases written out; the max with a caller's timeout; a slow reply within it).

## Not in this decision

- A per-scene worst case: a scene heavier than S09_Outdoor costs more per step than 2.2 ms. Re-measure with the
  script above and re-size before relying on these figures for one.
- Generating the schema from code, or code from the schema: the file stays hand-written.
- A compatibility range between client and server versions: one version, equal or refused, while RS is pre-release.

## What would make it wrong

- A schema keyword the server needs that the checker lacks would be refused at load — that is the intended
  failure, and the fix is a checker keyword with its red test, never a skipped keyword.
- A consumer that runs packaged builds only would never see a reply mismatch fail; the Error in its log is the only
  signal. If such a consumer appears, its tests need the editor build or a log check.
- If a released rs_client must talk to servers of several RS commits, decision 9's equality becomes a range.
- Decision 10's worst cases are one machine's on one stage. A consumer machine more than three times slower, or
  a scene heavier than S09_Outdoor, times out on a call that would have finished: the signal is an
  `RsTransportError` timeout on a thermal march, and the fix is a re-measurement there, not a larger margin.
