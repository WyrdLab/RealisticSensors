// ThermalBindingProvenanceTests.cpp -- the fence for alpha/eps provenance (H8 / H8b): who owns
// what on a per-actor MID.
//
// alpha and eps have exactly ONE owner each, named by the binding's PROVENANCE:
//   1. the RS_Thermal= tag, when the patch SET that field (`eps=` / `alpha=`);
//   2. else the actor's non-directional UThermalObjectComponent, read live per capture;
//   3. else the binding's resolved FMaterialThermal (palette / stencil / defaults).
//
// The rendered TEMPERATURE has one owner too, and H8b settled it: a non-directional
// UThermalObjectComponent on the actor owns it whenever one exists, TAG OR NO TAG --
// dynamic component => rung 2 (BaseT_C = CurrentT_bulk_C), source/sink => the fixed
// push. Such an actor therefore has NO ActorOverride level and `bUsesTier1` is false;
// the RS_Thermal= tag is a SPARSE OVERLAY on the MID (its eps/alpha/micro-variation
// win, and an explicit `temp=`/`fixed` makes the binding fixed at the tag's number).
// Before H8b the tagged bind path never looked a component up, so such an actor carried
// TWO temperatures: a level solved with the palette's alpha, and a component bulk that
// never reached a pixel. `bUsesTier1` is asserted in every case below because it is the
// single bit that says which of the two happened.
//
// Why this is worth a test rather than a comment. The shader writes
//   T = BaseT_C + alpha_s * SolarGain_C * (sat(N.Sun)*ShadowVis - PatternMean)
// and encodes eps into the apparent-temperature path, about a BaseT_C that IS the
// component's solver-evolved bulk. If the MID's numbers are not the numbers the
// solver used, the render and the level it renders about describe two different
// surfaces -- wrong in a way nothing else notices. Faces of it, all measured:
//   * the S09 pond (alpha 0.15) rendered 31.8 C about a solved 18.9 C while alpha_s
//     was pinned at 0.5;
//   * `RS_Thermal=eps=0.5` on a bare mesh rendered 0.95 -- a hard-coded push baseline;
//   * `RS_Thermal=eps=0.5` on an actor WITH a component bound at 0.5 and was 0.96 one
//     push later, which is why S12 authors eps on the SOURCE tag instead.
//
// H8c added the two cases where OWNERSHIP CHANGES rather than being decided once:
//   (g) an actor bound tag-only owns a level, then a component appears and a rescan
//       re-binds it -- the level it used to own must be REMOVED, not merely unread;
//   (h) an RS_ThermalTex= path that does not resolve -- there are no texels, so the
//       component owns T exactly as if no texture tag had been written. The gate is
//       the LOADED texture, not the tag.
//
// H8d added the OTHER half of (g) -- ownership released to NOBODY:
//   (i) an actor bound tag-only owns a level, then the tag is REMOVED and a rescan
//       finds neither a tag nor a component -- the bind refuses the actor, so the
//       level it used to own must go with the binding. H8c removed the level only on
//       the !bOwnsLevel branch, which the `!ThermalComp && !bHasThermalTag` early-out
//       above it never reaches.
//
// H8e added the case that early-out then BROKE, because "no tag and no component" is
// also what an actor that was NEVER bound looks like:
//   (j) a client pins an `actor_override` level for an actor that carries no tag and no
//       component -- legal and deliberate (contract section 5: a pin-created key keeps
//       its pin and gains its material the moment the sensor registers the same key) --
//       and the very next Rescan() deleted it as an orphan, so the set_actor_tags that
//       followed minted a COLD level in place of the client's 90 C. The removal now
//       needs a binding to have been actually RELEASED (ReleaseActorMIDBinding's return
//       value) and not replaced, which only RescanActor can see.
// (g) and (i) also fence the removal's own LOG LINE: their levels are PINNED first, so
// the removal must warn and must name the reason -- see AddExpectedMessagePlain there.
//
// H9 added the three the FULL rescan owns. Rescan() used to call the bind directly, with no
// release, while the bind APPENDS unconditionally:
//   (k) two Rescan() calls must leave exactly ONE binding per bound actor, and must not
//       re-seed its level. Every rescan_world duplicated each bound actor's binding
//       instead -- S07 calls it 6x and its six rocks reached 22 entries: a second MID and
//       a second HeatSrcTex per stale entry, a per-capture push (and its "PatternMean
//       pushed for N" count) running over all of them, and a walk map keyed by ActorName
//       that takes whichever was written last. The LEVEL is not disturbed by a duplicate
//       -- RegisterLevel re-seeds only on a LevelEquals difference and AdvanceLevels
//       cold-starts only the sentinel -- which is why (k) asserts T_C / LastThermalSeconds
//       as a STANDING invariant rather than as the defect.
//   (l) a tag removed by editing Actor->Tags DIRECTLY (an editor edit, a Tags.Remove in
//       code -- anything that does not go through set_actor_tags / rescan_actor) followed
//       by a full Rescan(): the stale binding and its MID kept rendering, because only a
//       RELEASE can notice and the full rescan never released. Its orphan level is
//       UNPINNED here deliberately -- (g)/(i) both pin first, so the Log-verbosity half of
//       the removal had never been executed by any test.
//   (n) TWO ACTORS WITH THE SAME GetName() -- ordinary across streaming sublevels, where
//       each holds its own StaticMeshActor_0 -- one tagged, bound and PINNED, the other
//       untagged. ReleaseActorMIDBinding matched on the NAME, and H9 made a full rescan
//       call it for every actor in the world, so the untagged twin's visit released the
//       tagged one's binding, reported "a binding was released", bound nothing back, and
//       took the H8e branch: the other actor's level and pin deleted. Before H9 that visit
//       was a no-op. (The LEVEL key collides too -- two actors sharing an RS_Name address
//       one actor_override level by ADR-0024's identity rule -- which is what makes the
//       damage reach the pin here. That is pre-existing and deliberate, and is NOT what
//       this case fixes.)
//   (o) the FAILED path: a bind that could not run took nothing away, so the level and its
//       pin must survive. Nulling Config.ThermalPassMaterial is the only reachable way to
//       make CreateThermalMID fail, and since H9's release-then-apply it also empties every
//       binding -- so the refusal is loud, once per sensor.
//   (p) an actor that went away WITHOUT notice -- a streamed-out sublevel raises no
//       OnDestroyed, so OnActorRemoved never fires and TActorIterator never visits it
//       again. Its binding, MID, HeatSrcTex and LEVEL outlived it, with AdvanceLevels still
//       solving the level and get_levels() still reporting it. Rescan() now sweeps them.
//   (m) an actor carrying a DIRECTIONAL source listed first and a dynamic body: the
//       per-capture SVF clamp and the heat-source reference term took
//       FindComponentByClass<UThermalObjectComponent>(), i.e. whichever the actor's set
//       yields first, so the SUN's sky-view override (and its 5500 C bulk) could be read
//       as the body's. Both now take FindTemperatureOwningComponent, the same predicate
//       the bind path and the pin guard use.
//
// Cases (a-j below) run through the REAL bind + push, and each asserts the two
// provenance flags explicitly so a parser regression fails loudly rather than
// leaving a value assertion to explain itself.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoSplash \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/StaticMeshActor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Thermal/ThermalLevelRegistry.h"   // FThermalLevel — case (j) reads bPinned / T_C

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Every log line containing Needle while in scope, whatever its verbosity.
     *  NOTE: by TEXT, not by verbosity: the automation framework hands a message the test declared
     *  as expected on to the log demoted to Verbose (FAutomationTestMessageFilter).
     *  CanBeUsedOnMultipleThreads: GLog serializes to such a device inside the logging call. */
    struct FLineCapture : public FOutputDevice
    {
        explicit FLineCapture(const TCHAR* InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FLineCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, *Needle))
            {
                FScopeLock Guard(&Lock);
                Lines.Add(V);
            }
        }
        FString Needle;
        FCriticalSection Lock;
        TArray<FString> Lines;
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBindingProvenanceTest,
    "RealisticSensors.Thermal.BindingProvenance",
    TestFlags)
bool FRSThermalBindingProvenanceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World)
    {
        AddError(TEXT("Test fixture provided no UWorld."));
        return false;
    }

    // The level registry the ActorOverride-key assertions read. A missing subsystem
    // must never read as a pass (a green check is a claim about the check).
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world "
                      "-- the level-ownership assertions cannot run."));
        return false;
    }

    // The sensor. Config.ThermalPassMaterial comes from the CDO's asset finder;
    // without it ApplyMaterialModeBindingToActor early-outs and the test would
    // read as a pass for the wrong reason -- so fail loudly instead.
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) "
                      "-- the binding path cannot run, so this test proves nothing."));
        return false;
    }
    // SourceMode defaults to STENCIL. Every case below calls ApplyMaterialModeBindingToActor
    // directly, which does not read it -- but case (g) goes through RescanActor, whose
    // material branch (release -> apply) is gated on it; left at the default the rescan
    // would silently take the stencil path, leave the old binding standing, and the case
    // would "fail" for a reason that has nothing to do with what it fences.
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    // Spawn an actor, optionally tag it, optionally give it a component, bind it,
    // and hand back the binding's MID + its provenance flags. Returns false (with
    // the error already added) if any step the test depends on did not happen.
    struct FCase
    {
        AStaticMeshActor* Actor = nullptr;
        UThermalObjectComponent* Comp = nullptr;
        UMaterialInstanceDynamic* MID = nullptr;
        bool bTagSetsEps = false;
        bool bTagSetsAlpha = false;
        bool bUsesTier1 = false;
    };

    auto MakeCase = [this, &Fx, Sensor](const TCHAR* Label, const TCHAR* Tag,
                                        bool bWithComp, float CompEps, float CompAlpha,
                                        bool bCompSkipDynamics, float CompBulk_C, FCase& Out) -> bool
    {
        Out.Actor = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Out.Actor)
        {
            AddError(FString::Printf(TEXT("[%s] Failed to spawn the subject AStaticMeshActor."), Label));
            return false;
        }
        if (Tag) { Out.Actor->Tags.Add(FName(Tag)); }
        if (bWithComp)
        {
            Out.Comp = NewObject<UThermalObjectComponent>(Out.Actor);
            Out.Comp->Emissivity        = CompEps;
            Out.Comp->SolarAbsorptivity = CompAlpha;
            Out.Comp->bSkipDynamics     = bCompSkipDynamics;
            Out.Comp->Temperature_C     = 40.0f;
            Out.Actor->AddInstanceComponent(Out.Comp);
            Out.Comp->RegisterComponent();
            // AFTER RegisterComponent: registration seeds CurrentT_bulk_C from
            // Temperature_C, so a bulk set before it would be overwritten.
            Out.Comp->CurrentT_bulk_C   = CompBulk_C;
        }
        if (Sensor->ApplyMaterialModeBindingToActor(Out.Actor) != EThermalBindOutcome::Bound)
        {
            AddError(FString::Printf(TEXT("[%s] ApplyMaterialModeBindingToActor refused the actor."), Label));
            return false;
        }
        for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
        {
            if (Binding.Actor.Get() == Out.Actor)
            {
                Out.MID           = Binding.MID;
                Out.bTagSetsEps   = Binding.bTagSetsEmissivity;
                Out.bTagSetsAlpha = Binding.bTagSetsAbsorptivity;
                Out.bUsesTier1    = Binding.bUsesTier1;
                break;
            }
        }
        if (!Out.MID)
        {
            AddError(FString::Printf(TEXT("[%s] No ActorMIDBindings entry for the actor."), Label));
            return false;
        }
        return true;
    };

    auto CheckMID = [this](const TCHAR* What, UMaterialInstanceDynamic* MID,
                           float ExpectEps, float ExpectAlpha)
    {
        TestNearlyEqual(*FString::Printf(TEXT("%s: MID Emissivity"), What),
                        MID->K2_GetScalarParameterValue(TEXT("Emissivity")), ExpectEps, 1e-4f);
        TestNearlyEqual(*FString::Printf(TEXT("%s: MID SolarAbsorptivity"), What),
                        MID->K2_GetScalarParameterValue(TEXT("SolarAbsorptivity")), ExpectAlpha, 1e-4f);
    };

    // Does this actor own an ActorOverride LEVEL in the registry? The H8b rule says
    // only an actor with NO component (and no data texture) may.
    auto HasOwnLevel = [Subsys](AActor* Actor) -> bool
    {
        return Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(Actor)) != nullptr;
    };

    // (a) TAG ONLY, no component -- rung 1 for both fields, and the ONE shape that still
    //     owns an ActorOverride level (nothing else solves its temperature). The push used
    //     to write a hard-coded 0.95 here because there was no component to read.
    FCase A;
    if (!MakeCase(TEXT("a: tag-only"), TEXT("RS_Thermal=eps=0.5,alpha=0.6"),
                  false, 0.0f, 0.0f, false, 0.0f, A)) { return false; }
    TestTrue(TEXT("a: tag SET eps"),   A.bTagSetsEps);
    TestTrue(TEXT("a: tag SET alpha"), A.bTagSetsAlpha);
    TestTrue(TEXT("a: dynamic tag with no component uses Tier-1"), A.bUsesTier1);
    // Positive control for the level assertions below: the key lookup DOES find a level
    // when one was registered, so an ABSENT level in (d)/(f) means absent, not mis-keyed.
    TestTrue(TEXT("a: owns an ActorOverride level"), HasOwnLevel(A.Actor));
    CheckMID(TEXT("a: tag-only at bind"), A.MID, 0.5f, 0.6f);

    // (b) TAG (temp only) + SOURCE component -- the S12_Radiometry authoring. The tag
    //     sets neither eps nor alpha, so the SOURCE component owns them: eps 0.10.
    //     This case must be green BEFORE and AFTER the provenance rule (H8) -- it is what S12 renders.
    FCase B;
    if (!MakeCase(TEXT("b: temp tag + source comp"), TEXT("RS_Thermal=temp=40"),
                  true, 0.10f, 0.25f, /*bSkipDynamics=*/true, 40.0f, B)) { return false; }
    TestFalse(TEXT("b: tag did NOT set eps"),   B.bTagSetsEps);
    TestFalse(TEXT("b: tag did NOT set alpha"), B.bTagSetsAlpha);
    TestFalse(TEXT("b: fixed binding never uses Tier-1"), B.bUsesTier1);
    // At BIND, before any push: frame 0 must already render the surface frame 1 will.
    CheckMID(TEXT("b: source component owns eps/alpha at bind"), B.MID, 0.10f, 0.25f);

    // (c) TAG (eps+alpha) + DYNAMIC component -- rung 1 wins over a live component for
    //     the SURFACE, while the component still owns the TEMPERATURE (H8b): no Tier-1,
    //     no level. Before the provenance rule (H8) the push composed eps from Comp->Emissivity and the tag's
    //     0.5 became 0.96 one frame in; before H8b this actor also owned a second
    //     temperature nothing rendered.
    FCase C;
    if (!MakeCase(TEXT("c: eps/alpha tag + dynamic comp"), TEXT("RS_Thermal=eps=0.5,alpha=0.6"),
                  true, 0.96f, 0.15f, false, 20.0f, C)) { return false; }
    TestTrue(TEXT("c: tag SET eps"),   C.bTagSetsEps);
    TestTrue(TEXT("c: tag SET alpha"), C.bTagSetsAlpha);
    TestFalse(TEXT("c: the component owns the temperature, so no Tier-1"), C.bUsesTier1);
    CheckMID(TEXT("c: tag over component at bind"), C.MID, 0.5f, 0.6f);

    // (d) TAG that sets NEITHER field + dynamic component -- rung 2 for both. A
    //     micro-variation-only patch must not strand the actor on palette numbers
    //     while the solver evolves its bulk from the component's, and it must not
    //     mint an ActorOverride level that competes with that bulk (H8b). The
    //     recognisable bulk (21.5) is what BaseT_C must read after the push.
    FCase D;
    if (!MakeCase(TEXT("d: curv-only tag + dynamic comp"), TEXT("RS_Thermal=curv=2.0"),
                  true, 0.96f, 0.15f, false, 21.5f, D)) { return false; }
    TestFalse(TEXT("d: tag did NOT set eps"),   D.bTagSetsEps);
    TestFalse(TEXT("d: tag did NOT set alpha"), D.bTagSetsAlpha);
    TestFalse(TEXT("d: the component owns the temperature, so no Tier-1"), D.bUsesTier1);
    TestFalse(TEXT("d: no ActorOverride level (the component's bulk is the temperature)"),
              HasOwnLevel(D.Actor));
    CheckMID(TEXT("d: unset fields follow the component at bind"), D.MID, 0.96f, 0.15f);

    // (e) COMPONENT ONLY, no tag -- rung 2, the S09 pond's shape.
    FCase E;
    if (!MakeCase(TEXT("e: component only"), nullptr,
                  true, 0.96f, 0.15f, false, 20.0f, E)) { return false; }
    TestFalse(TEXT("e: no tag, so no tag-set eps"),   E.bTagSetsEps);
    TestFalse(TEXT("e: no tag, so no tag-set alpha"), E.bTagSetsAlpha);
    TestFalse(TEXT("e: component-driven bindings never use Tier-1"), E.bUsesTier1);
    CheckMID(TEXT("e: component at bind"), E.MID, 0.96f, 0.15f);

    // (f) TAG (temp=) + DYNAMIC component -- the explicit patch beats the evolving bulk:
    //     the binding renders FIXED at the tag's 33, the component's bulk (28) reaches no
    //     pixel, and no level is minted. This is the one read of the parser's
    //     bFixedTemperature SET flag: a palette class default and a `temp=` patch are the
    //     same float once merged into the resolved FMaterialThermal.
    FCase F;
    if (!MakeCase(TEXT("f: temp tag + dynamic comp"), TEXT("RS_Thermal=temp=33"),
                  true, 0.96f, 0.15f, false, 28.0f, F)) { return false; }
    TestFalse(TEXT("f: tag did NOT set eps"),   F.bTagSetsEps);
    TestFalse(TEXT("f: tag did NOT set alpha"), F.bTagSetsAlpha);
    TestFalse(TEXT("f: fixed binding never uses Tier-1"), F.bUsesTier1);
    TestFalse(TEXT("f: no ActorOverride level (the tag's temperature is the temperature)"),
              HasOwnLevel(F.Actor));
    TestNearlyEqual(TEXT("f: IsFixed at bind"),
                    F.MID->K2_GetScalarParameterValue(TEXT("IsFixed")), 1.0f, 1e-4f);
    CheckMID(TEXT("f: unset fields follow the component at bind"), F.MID, 0.96f, 0.15f);

    // (g) OWNERSHIP FLIP through the REAL rescan path (H8c). Bind tag-only first, so the
    //     actor owns an ActorOverride level; then give it a component and rescan the way
    //     rescan_actor / set_actor_tags / DispatchActorRescan do (RescanActor = release ->
    //     apply). ReleaseActorMIDBinding deliberately KEEPS levels, so before H8c the old
    //     level survived the flip: `bUsesTier1` went false and nothing rendered it, while
    //     AdvanceLevels kept solving it and get_levels() kept reporting an actor_override
    //     temperature no pixel showed. The level must be GONE, not merely unread.
    FCase G;
    if (!MakeCase(TEXT("g: tag-only, then a component appears"), TEXT("RS_Thermal=eps=0.5,alpha=0.6"),
                  false, 0.0f, 0.0f, false, 0.0f, G)) { return false; }
    TestTrue(TEXT("g: tag-only owns a level BEFORE the component appears"), HasOwnLevel(G.Actor));
    TestTrue(TEXT("g: tag-only uses Tier-1 BEFORE the component appears"), G.bUsesTier1);
    // PIN it before the flip. Two things ride on the pin (H8e): the removal must still
    // take a PINNED level -- declared state does not survive its key ceasing to name a
    // rendered temperature -- and the removal logs at Warning only when a pin went with
    // it, so declaring the message here fences BOTH the level going and the reason text
    // the line carries. Occurrences==1: exactly one removal on this actor.
    Subsys->PinLevel(RS::Thermal::MakeActorOverrideKey(G.Actor), 90.0f);
    AddExpectedMessagePlain(
        TEXT("no longer owns an ActorOverride level (a thermal component or a data texture "
             "now owns its temperature)"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    {
        UThermalObjectComponent* LateComp = NewObject<UThermalObjectComponent>(G.Actor);
        LateComp->Emissivity        = 0.96f;
        LateComp->SolarAbsorptivity = 0.15f;
        LateComp->bSkipDynamics     = false;
        LateComp->Temperature_C     = 40.0f;
        G.Actor->AddInstanceComponent(LateComp);
        LateComp->RegisterComponent();
        LateComp->CurrentT_bulk_C   = 19.25f;   // recognisable, and not 40
        G.Comp = LateComp;
    }
    Sensor->RescanActor(G.Actor);
    G.MID = nullptr;
    for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
    {
        if (Binding.Actor.Get() == G.Actor)
        {
            G.MID        = Binding.MID;
            G.bUsesTier1 = Binding.bUsesTier1;
            break;
        }
    }
    if (!G.MID)
    {
        AddError(TEXT("[g] No ActorMIDBindings entry after RescanActor."));
        return false;
    }
    TestFalse(TEXT("g: after the rescan the component owns the temperature, so no Tier-1"),
              G.bUsesTier1);
    TestFalse(TEXT("g: the ActorOverride level the tag-only bind owned is REMOVED"),
              HasOwnLevel(G.Actor));
    // The tag still owns eps/alpha (it SET them) — the flip is about the temperature only.
    CheckMID(TEXT("g: tag still owns eps/alpha after the flip"), G.MID, 0.5f, 0.6f);

    // (h) A texture tag whose path DOES NOT RESOLVE + a dynamic component (H8c). The load
    //     fails, the binding falls back to scalars (ThermalDataTex == nullptr), and there
    //     are no texels to own T — so the component does, exactly as if no texture tag had
    //     been written. Gating the component lookup on the TAG instead of the loaded
    //     texture skipped it here and handed this actor the double temperature H8b
    //     removed: bUsesTier1 true, a level solved with the palette's alpha, and the
    //     component's eps/alpha on no MID. The bad path is deliberate; the Warning it logs
    //     is the intended behaviour, not a test failure.
    //
    // The two Warnings the deliberate bad path emits are DECLARED (H8d), so they leave the
    // report as expected traffic instead of noise a reader has to re-diagnose every run --
    // and, because Occurrences==0 means "one or more, required", the declaration is itself a
    // fence: silently stop attempting the load, or stop warning about the failure, and this
    // test goes red. The engine's own load failure comes first (LogUObjectGlobals), then the
    // binding's. The substrings deliberately exclude the actor name (a spawn-order FName) and
    // stop before the fallback clause, which names a different fallback per case (H8d #4).
    AddExpectedMessagePlain(TEXT("Failed to find object 'Object /Game/DoesNotExist.DoesNotExist'"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
    AddExpectedMessagePlain(TEXT("texture path '/Game/DoesNotExist.DoesNotExist' did not resolve to a UTexture"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
    FCase H;
    if (!MakeCase(TEXT("h: unresolvable texture tag + dynamic comp"),
                  TEXT("RS_ThermalTex=/Game/DoesNotExist.DoesNotExist"),
                  true, 0.96f, 0.15f, false, 22.5f, H)) { return false; }
    TestFalse(TEXT("h: tag did NOT set eps"),   H.bTagSetsEps);
    TestFalse(TEXT("h: tag did NOT set alpha"), H.bTagSetsAlpha);
    TestFalse(TEXT("h: a failed texture load leaves the component owning the temperature"),
              H.bUsesTier1);
    TestFalse(TEXT("h: no ActorOverride level (the component's bulk is the temperature)"),
              HasOwnLevel(H.Actor));
    CheckMID(TEXT("h: component owns eps/alpha at bind"), H.MID, 0.96f, 0.15f);

    // (i) OWNERSHIP RELEASED TO NOBODY, through the REAL rescan path (H8d). Bind tag-only
    //     (the actor owns an ActorOverride level), then REMOVE the tag the way a client
    //     does — set_actor_tags mode "remove" / "replace" — and rescan. The re-apply half
    //     now finds no tag and no component and REFUSES the actor at the
    //     `!ThermalComp && !bHasThermalTag` early-out, which sits ABOVE the !bOwnsLevel
    //     branch H8c added: before H8d nothing removed the level, so AdvanceLevels kept
    //     solving it and get_levels() kept reporting an actor_override temperature while
    //     the actor rendered through the StencilClass / Ambient fallback. Same failure as
    //     (g), reached by the other door — which is why the removal belongs at the
    //     early-out, not only on the branch below it.
    FCase I;
    if (!MakeCase(TEXT("i: tag-only, then the tag is removed"), TEXT("RS_Thermal=eps=0.5,alpha=0.6"),
                  false, 0.0f, 0.0f, false, 0.0f, I)) { return false; }
    TestTrue(TEXT("i: tag-only owns a level BEFORE the tag is removed"), HasOwnLevel(I.Actor));
    TestTrue(TEXT("i: tag-only uses Tier-1 BEFORE the tag is removed"), I.bUsesTier1);
    // Pinned for the same two reasons as (g), and declared with the OTHER reason clause:
    // this removal comes from RescanActor's released-and-not-replaced pair, not from the
    // ownership flip, and the two must not be able to trade log lines.
    Subsys->PinLevel(RS::Thermal::MakeActorOverrideKey(I.Actor), 90.0f);
    AddExpectedMessagePlain(
        TEXT("no longer owns an ActorOverride level (nothing binds it any more"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    I.Actor->Tags.Remove(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    TestEqual(TEXT("i: the tag really is gone before the rescan"), I.Actor->Tags.Num(), 0);
    Sensor->RescanActor(I.Actor);
    {
        bool bStillBound = false;
        for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
        {
            if (Binding.Actor.Get() == I.Actor) { bStillBound = true; break; }
        }
        TestFalse(TEXT("i: the rescan left no per-actor binding (the bind refused the actor)"),
                  bStillBound);
    }
    TestFalse(TEXT("i: the ActorOverride level the tag-only bind owned is REMOVED"),
              HasOwnLevel(I.Actor));

    // One capture-time push over the whole mixed binding set. (e)'s component is
    // moved first: the solver reads it live, so the MID must follow.
    E.Comp->Emissivity        = 0.55f;
    E.Comp->SolarAbsorptivity = 0.30f;
    Sensor->PushPerActorEnvironmentToMIDs();

    CheckMID(TEXT("a: tag-only after push (no hard-coded 0.95)"), A.MID, 0.5f, 0.6f);
    CheckMID(TEXT("b: source component owns eps after push"),     B.MID, 0.10f, 0.25f);
    CheckMID(TEXT("c: tag survives the push"),                    C.MID, 0.5f, 0.6f);
    CheckMID(TEXT("d: unset fields follow the component"),        D.MID, 0.96f, 0.15f);
    CheckMID(TEXT("e: component change follows into the MID"),    E.MID, 0.55f, 0.30f);
    CheckMID(TEXT("f: unset fields follow the component"),        F.MID, 0.96f, 0.15f);
    CheckMID(TEXT("g: tag survives the flip and the push"),       G.MID, 0.5f,  0.6f);
    CheckMID(TEXT("h: component owns eps/alpha after push"),      H.MID, 0.96f, 0.15f);

    // The rendered TEMPERATURE, after the push that would have overwritten it.
    TestNearlyEqual(TEXT("d: BaseT_C is the component's CurrentT_bulk_C"),
                    D.MID->K2_GetScalarParameterValue(TEXT("BaseT_C")),
                    D.Comp->CurrentT_bulk_C, 1e-4f);
    TestNearlyEqual(TEXT("f: IsFixed after push"),
                    F.MID->K2_GetScalarParameterValue(TEXT("IsFixed")), 1.0f, 1e-4f);
    TestNearlyEqual(TEXT("f: FixedTemperature_C is the tag's, not the bulk"),
                    F.MID->K2_GetScalarParameterValue(TEXT("FixedTemperature_C")), 33.0f, 1e-4f);
    // (g)/(h): the level is gone, so the push must read the component's bulk — not a
    // level lookup (which would report the removed key missing and fall back to air).
    TestNearlyEqual(TEXT("g: BaseT_C is the late component's CurrentT_bulk_C"),
                    G.MID->K2_GetScalarParameterValue(TEXT("BaseT_C")),
                    G.Comp->CurrentT_bulk_C, 1e-4f);
    TestNearlyEqual(TEXT("h: BaseT_C is the component's CurrentT_bulk_C"),
                    H.MID->K2_GetScalarParameterValue(TEXT("BaseT_C")),
                    H.Comp->CurrentT_bulk_C, 1e-4f);

    // (j) A PIN PLACED AHEAD OF THE TAG (H8e). The client declares a temperature for an
    //     actor that is not tagged yet -- legal by contract section 5, and the only way to
    //     stage a scene whose tags arrive after its levels. Under H8d the FIRST rescan
    //     that walked past this actor deleted the level: `ApplyMaterialModeBindingToActor`
    //     reached its `!ThermalComp && !bHasThermalTag` early-out, which is where the
    //     "released to nobody" removal sat, and that early-out is reached by EVERY untagged
    //     actor on every Rescan() and by every actor a deferred DispatchActorRescan visits.
    //     The set_actor_tags that followed then minted a cold level in place of the 90 C.
    //     Run LAST: Rescan() rebinds every actor in the world, so it must not sit between
    //     the cases above and their push assertions.
    AStaticMeshActor* JActor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!JActor)
    {
        AddError(TEXT("[j] Failed to spawn the untagged AStaticMeshActor."));
        return false;
    }
    const FThermalLevelKey JKey = RS::Thermal::MakeActorOverrideKey(JActor);
    Subsys->PinLevel(JKey, 90.0f);
    if (!Subsys->GetLevel(JKey))
    {
        AddError(TEXT("[j] PinLevel created no level -- the case proves nothing."));
        return false;
    }

    Sensor->Rescan();
    TestTrue(TEXT("j: the pin survives a full Rescan()"), Subsys->GetLevel(JKey) != nullptr);
    Sensor->RescanActor(JActor);
    if (const FThermalLevel* JL = Subsys->GetLevel(JKey))
    {
        TestTrue(TEXT("j: it survives a RescanActor on the still-untagged actor"), true);
        TestTrue(TEXT("j: still PINNED"), JL->bPinned);
        TestEqual(TEXT("j: still holding the declared 90 C"), JL->T_C, 90.0f);
    }
    else
    {
        AddError(TEXT("[j] a rescan deleted a level pinned ahead of the actor's tag."));
    }

    // Now the tag arrives. The sensor registers the SAME key: the level gains its material
    // and probe and the actor gains its binding, while T_C and the pin -- world state the
    // client declared -- are re-stamped, never re-seeded (contract section 5).
    JActor->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    Sensor->RescanActor(JActor);
    {
        bool bJBound = false;
        for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
        {
            if (Binding.Actor.Get() == JActor) { bJBound = true; break; }
        }
        TestTrue(TEXT("j: the tag binds the actor"), bJBound);
    }
    if (const FThermalLevel* JL = Subsys->GetLevel(JKey))
    {
        TestTrue(TEXT("j: the level is still there once the tag adopts it"), true);
        TestTrue(TEXT("j: and still PINNED"), JL->bPinned);
        TestEqual(TEXT("j: still the client's 90 C, not a cold re-mint"), JL->T_C, 90.0f);
        TestNotEqual(TEXT("j: not re-seeded (no cold-start sentinel)"),
                     JL->LastThermalSeconds, -1.0);
    }
    else
    {
        AddError(TEXT("[j] the level went away when the tag arrived."));
    }

    // Count the bindings this sensor holds for one actor. ONE is the invariant H9 added
    // (checkf'd at the append); the count is what says whether a rescan reconciled or
    // merely appended.
    auto CountBindings = [Sensor](const AActor* Actor) -> int32
    {
        int32 N = 0;
        for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
        {
            if (Binding.Actor.Get() == Actor) { ++N; }
        }
        return N;
    };

    // (k) TWO FULL RESCANS, ONE BINDING (H9). Rescan() called the bind straight, with no
    //     release, and the bind appends unconditionally -- so a second rescan_world gave
    //     every already-bound actor a SECOND binding, a second MID and a second HeatSrcTex,
    //     with the walk's map (keyed by ActorName) free to pick whichever was written last.
    //     The level assertions are NOT the defect -- a duplicate never disturbed T_C or
    //     LastThermalSeconds, and both were green on 711a3fe -- they are the standing
    //     contract-section-5 invariant: a rescan re-stamps Mat and the probe and must
    //     never re-seed, so the second rescan has to leave both exactly where the first
    //     left them.
    AStaticMeshActor* KActor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!KActor)
    {
        AddError(TEXT("[k] Failed to spawn the subject AStaticMeshActor."));
        return false;
    }
    KActor->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    const FThermalLevelKey KKey = RS::Thermal::MakeActorOverrideKey(KActor);

    Sensor->Rescan();
    TestEqual(TEXT("k: one binding after the first Rescan()"), CountBindings(KActor), 1);
    float  KT_C   = 0.0f;
    double KLastS = 0.0;
    if (const FThermalLevel* KL = Subsys->GetLevel(KKey))
    {
        KT_C   = KL->T_C;
        KLastS = KL->LastThermalSeconds;
    }
    else
    {
        AddError(TEXT("[k] the tag-only actor owns no level after the first Rescan() "
                      "-- the cold-start assertions below would prove nothing."));
        return false;
    }

    Sensor->Rescan();
    TestEqual(TEXT("k: STILL one binding after the second Rescan()"), CountBindings(KActor), 1);
    if (const FThermalLevel* KL = Subsys->GetLevel(KKey))
    {
        TestEqual(TEXT("k: the second rescan did not re-seed T_C"), KL->T_C, KT_C);
        TestEqual(TEXT("k: nor re-cold-started the level (LastThermalSeconds)"),
                  KL->LastThermalSeconds, KLastS);
    }
    else
    {
        AddError(TEXT("[k] the second Rescan() removed the level of an actor it re-bound."));
    }
    // Every OTHER actor the two rescans walked past is bound at most once too -- the world
    // is the population the duplicate actually hit (S07's rocks), not just the subject.
    TestEqual(TEXT("k: (a)'s actor still has exactly one binding after two rescans"),
              CountBindings(A.Actor), 1);
    TestEqual(TEXT("k: (e)'s component-only actor too"), CountBindings(E.Actor), 1);

    // (l) A TAG REMOVED BEHIND THE RPC's BACK, then a FULL rescan (H9). set_actor_tags and
    //     rescan_actor go through RescanActor, which has always released first; an editor
    //     edit, a Tags.Remove in code, or any other route leaves the change to be found by
    //     the next full Rescan() -- which never released, so the actor kept its binding and
    //     its MID and went on rendering the tag's surface after the tag was gone. The level
    //     is deliberately NOT pinned: (g) and (i) both pin first, so the unpinned (Log, not
    //     Warning) half of RemoveActorOverrideLevel had never run in a test.
    AStaticMeshActor* LActor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!LActor)
    {
        AddError(TEXT("[l] Failed to spawn the subject AStaticMeshActor."));
        return false;
    }
    LActor->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    const FThermalLevelKey LKey = RS::Thermal::MakeActorOverrideKey(LActor);
    Sensor->Rescan();
    TestEqual(TEXT("l: the tag binds the actor on a full rescan"), CountBindings(LActor), 1);
    if (const FThermalLevel* LL = Subsys->GetLevel(LKey))
    {
        TestFalse(TEXT("l: and its level is UNPINNED (the branch (g)/(i) never reach)"),
                  LL->bPinned);
    }
    else
    {
        AddError(TEXT("[l] the tag-only actor owns no level -- nothing to orphan."));
        return false;
    }

    LActor->Tags.Empty();   // NOT set_actor_tags: the route only a full rescan can catch
    Sensor->Rescan();
    TestEqual(TEXT("l: the full rescan RELEASED the stale binding"), CountBindings(LActor), 0);
    TestNull(TEXT("l: and removed the orphaned UNPINNED level"),
             Subsys->GetLevel(LKey));

    // (m) A DIRECTIONAL SOURCE LISTED FIRST must not be read as the body (H9). The
    //     per-capture SVF clamp (and the heat-source reference term beside it) took
    //     FindComponentByClass<UThermalObjectComponent>() -- whichever component the
    //     actor's OwnedComponents set yields first -- so an actor carrying the sun's shape
    //     AND a body could have the SUN's SkyViewFactorOverride clamp its sky exposure
    //     (and, in the heat-source term, the sun's bulk and emissivity stand in for the
    //     body's). Which order the set yields is not controllable, which is exactly why
    //     the old form was a bug and not a choice: spawn until it yields the directional
    //     one, so the case actually exercises the order that used to be wrong.
    //     OBSERVABLE: the MID's SkyOpenness after the real push -- that is where the SVF
    //     clamp lands. The heat-source term has no MID observable without heat sources in
    //     the world, so it is fenced through the shared predicate directly.
    constexpr float MBodySvf = 0.25f;
    AStaticMeshActor* MActor = nullptr;
    UThermalObjectComponent* MBody = nullptr;
    bool bMDirectionalFirst = false;
    for (int32 Try = 0; Try < 16 && !MActor; ++Try)
    {
        AStaticMeshActor* Candidate = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Candidate)
        {
            AddError(TEXT("[m] Failed to spawn the mixed-component AStaticMeshActor."));
            return false;
        }
        UThermalObjectComponent* Sunlike = NewObject<UThermalObjectComponent>(Candidate);
        Sunlike->Shape                 = EThermalSourceShape::Directional;
        Sunlike->Temperature_C         = 5500.0f;
        Sunlike->SkyViewFactorOverride = 1.0f;   // the sun sees the whole sky; the body does not
        Candidate->AddInstanceComponent(Sunlike);
        Sunlike->RegisterComponent();

        UThermalObjectComponent* Body = NewObject<UThermalObjectComponent>(Candidate);
        Body->bSkipDynamics           = false;
        Body->Emissivity              = 0.90f;
        Body->SolarAbsorptivity       = 0.20f;
        Body->Temperature_C           = 30.0f;
        Body->SkyViewFactorOverride   = MBodySvf;
        Candidate->AddInstanceComponent(Body);
        Body->RegisterComponent();
        Body->CurrentT_bulk_C         = 30.0f;

        const bool bYieldsDirectional =
            (Candidate->FindComponentByClass<UThermalObjectComponent>() == Sunlike);
        if (bYieldsDirectional || Try == 15)
        {
            MActor              = Candidate;
            MBody               = Body;
            bMDirectionalFirst  = bYieldsDirectional;
        }
    }
    if (!bMDirectionalFirst)
    {
        // Honest about what the run proved: the contract below still holds, but this
        // execution did not put the directional component first, so it did not exercise
        // the order the bug needed. Not an error -- a note, so a green here is not read as
        // more than it is.
        AddInfo(TEXT("[m] the component set never yielded the directional component first "
                     "in 16 tries -- the assertions below hold, but this run did not "
                     "exercise the ordering the defect needed."));
    }
    TestEqual(TEXT("m: the owner lookup finds the BODY, not the directional source"),
              UThermalSensor::FindTemperatureOwningComponent(MActor),
              static_cast<UThermalObjectComponent*>(MBody));

    // The clamp is min(env sky openness, the actor's override), so the case only proves
    // something while the env is the LOOSER of the two.
    const FThermalEnvironment MEnv = Subsys->GetEnvironmentAt(MActor->GetActorLocation());
    if (MEnv.SkyOpenness <= MBodySvf)
    {
        AddError(FString::Printf(
            TEXT("[m] the world's SkyOpenness (%.3f) is not above the body's override (%.3f) "
                 "-- min() would return the same number either way and the case proves nothing."),
            MEnv.SkyOpenness, MBodySvf));
        return false;
    }

    Sensor->RescanActor(MActor);
    TestEqual(TEXT("m: the mixed actor is bound exactly once"), CountBindings(MActor), 1);
    Sensor->PushPerActorEnvironmentToMIDs();
    UMaterialInstanceDynamic* MMID = nullptr;
    for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
    {
        if (Binding.Actor.Get() == MActor) { MMID = Binding.MID; break; }
    }
    if (!MMID)
    {
        AddError(TEXT("[m] no binding for the mixed actor -- the push assertion cannot run."));
        return false;
    }
    TestNearlyEqual(TEXT("m: the SVF clamp used the BODY's sky-view override, not the sun's"),
                    MMID->K2_GetScalarParameterValue(TEXT("SkyOpenness")), MBodySvf, 1e-4f);

    // (n) TWO ACTORS, ONE NAME (H9b). The world this fences is a streamed one: sublevel 1
    //     and sublevel 2 each hold a `StaticMeshActor_0`, and a full rescan visits both.
    //     A transient test world holds one ULevel and will not mint two actors of the same
    //     FName, so the collision is staged the only way it can be -- by writing the other
    //     actor's name into the binding, which is EXACTLY the state streaming produces (a
    //     binding whose ActorName matches a different live actor). The shared RS_Name makes
    //     both address one level key, which is what carries the damage as far as the pin.
    AStaticMeshActor* NBound = Fx.World->SpawnActor<AStaticMeshActor>();
    AStaticMeshActor* NTwin  = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!NBound || !NTwin)
    {
        AddError(TEXT("[n] Failed to spawn the two same-name AStaticMeshActors."));
        return false;
    }
    NBound->Tags.Add(FName(TEXT("RS_Name=H9Twin")));
    NBound->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    NTwin->Tags.Add(FName(TEXT("RS_Name=H9Twin")));   // same identity, no thermal tag

    Sensor->RescanActor(NBound);
    if (CountBindings(NBound) != 1)
    {
        AddError(TEXT("[n] the tagged actor did not bind -- nothing to take away."));
        return false;
    }
    const FThermalLevelKey NKey = RS::Thermal::MakeActorOverrideKey(NBound);
    Subsys->PinLevel(NKey, 90.0f);
    TestTrue(TEXT("n: the tagged actor's level is pinned before the twin is rescanned"),
             Subsys->GetLevel(NKey) != nullptr);

    // Stage the name collision on the BINDING, then let the untagged twin be reconciled.
    for (FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
    {
        if (Binding.Actor.Get() == NBound) { Binding.ActorName = NTwin->GetName(); }
    }
    Sensor->RescanActor(NTwin);
    TestEqual(TEXT("n: the twin's rescan did NOT release the other actor's binding"),
              CountBindings(NBound), 1);
    if (const FThermalLevel* NL = Subsys->GetLevel(NKey))
    {
        TestTrue(TEXT("n: nor delete its level"), true);
        TestTrue(TEXT("n: which is still PINNED"), NL->bPinned);
        TestEqual(TEXT("n: at the declared 90 C"), NL->T_C, 90.0f);
    }
    else
    {
        AddError(TEXT("[n] the untagged twin's rescan deleted the OTHER actor's level."));
    }
    // And through the door H9 actually opened: a FULL rescan visits both of them.
    Sensor->Rescan();
    TestEqual(TEXT("n: still bound after a full Rescan() that visits both twins"),
              CountBindings(NBound), 1);
    if (const FThermalLevel* NL = Subsys->GetLevel(NKey))
    {
        TestTrue(TEXT("n: level survives the full rescan, still pinned"), NL->bPinned);
        TestEqual(TEXT("n: still 90 C"), NL->T_C, 90.0f);
    }
    else
    {
        AddError(TEXT("[n] a full Rescan() deleted the pinned level of a bound actor."));
    }

    // (o) THE FAILED PATH (H9b). A bind that could not RUN is not ownership released to
    //     nobody: nothing gave the temperature up, so the level -- and a client's pin on it
    //     -- must survive untouched. Nulling ThermalPassMaterial is the only reachable way
    //     to make the bind fail (CreateThermalMID's other null return needs
    //     UMaterialInstanceDynamic::Create to fail on a valid parent), and it is exactly the
    //     misconfiguration that got dangerous at H9: the rescan RELEASES first, so every
    //     per-actor MID in the scene goes and none comes back. Hence the one-shot Warning,
    //     declared here -- it is the fence for that half.
    AStaticMeshActor* OActor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!OActor)
    {
        AddError(TEXT("[o] Failed to spawn the subject AStaticMeshActor."));
        return false;
    }
    OActor->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    Sensor->RescanActor(OActor);
    const FThermalLevelKey OKey = RS::Thermal::MakeActorOverrideKey(OActor);
    if (CountBindings(OActor) != 1 || !Subsys->GetLevel(OKey))
    {
        AddError(TEXT("[o] the actor did not bind and own a level -- nothing to lose."));
        return false;
    }
    Subsys->PinLevel(OKey, 90.0f);

    AddExpectedMessagePlain(TEXT("no ThermalPassMaterial is set"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    UMaterialInterface* const SavedPassMaterial = Sensor->Config.ThermalPassMaterial;
    Sensor->Config.ThermalPassMaterial = nullptr;
    Sensor->RescanActor(OActor);
    TestEqual(TEXT("o: the failed bind left no binding"), CountBindings(OActor), 0);
    if (const FThermalLevel* OL = Subsys->GetLevel(OKey))
    {
        TestTrue(TEXT("o: the level SURVIVES a failed bind"), true);
        TestTrue(TEXT("o: and is still PINNED"), OL->bPinned);
        TestEqual(TEXT("o: still holding the declared 90 C"), OL->T_C, 90.0f);
    }
    else
    {
        AddError(TEXT("[o] a bind that merely FAILED deleted the actor's pinned level."));
    }
    Sensor->Config.ThermalPassMaterial = SavedPassMaterial;
    Sensor->RescanActor(OActor);
    TestEqual(TEXT("o: and it re-binds once the material is back"), CountBindings(OActor), 1);

    // (p) AN ACTOR THAT LEFT WITHOUT NOTICE (H9b) -- what a streamed-out sublevel looks
    //     like from here: the weak pointer dies, no OnDestroyed fires (the test sensor is
    //     not registered for the world subsystem's dispatch, which is the same position a
    //     sublevel unload leaves every sensor in), and TActorIterator never visits the actor
    //     again. Nothing released the binding, so its MID, its transient HeatSrcTex and its
    //     LEVEL outlived the actor -- AdvanceLevels still solving it, get_levels() still
    //     reporting a temperature no pixel shows.
    auto CountBindingsByName = [Sensor](const FString& Name) -> int32
    {
        int32 N = 0;
        for (const FThermalMaterialModeBinding& Binding : Sensor->ActorMIDBindings)
        {
            if (Binding.ActorName == Name) { ++N; }
        }
        return N;
    };
    AStaticMeshActor* PActor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!PActor)
    {
        AddError(TEXT("[p] Failed to spawn the subject AStaticMeshActor."));
        return false;
    }
    PActor->Tags.Add(FName(TEXT("RS_Thermal=eps=0.5,alpha=0.6")));
    const FString          PName = PActor->GetName();
    const FThermalLevelKey PKey  = RS::Thermal::MakeActorOverrideKey(PActor);
    Sensor->RescanActor(PActor);
    if (CountBindingsByName(PName) != 1 || !Subsys->GetLevel(PKey))
    {
        AddError(TEXT("[p] the actor did not bind and own a level -- nothing to orphan."));
        return false;
    }

    PActor->Destroy();   // no OnActorRemoved reaches this sensor
    PActor = nullptr;
    Sensor->Rescan();
    TestEqual(TEXT("p: the rescan swept the binding of an actor that is gone"),
              CountBindingsByName(PName), 0);
    TestNull(TEXT("p: and removed the level it owned"), Subsys->GetLevel(PKey));

    return true;
}

// ----------------------------------------------------------------------------
// The RS_Thermal= grammar's `skyview=` key
// ----------------------------------------------------------------------------
//
// FMaterialThermal::SkyViewFactor is an authored input of a level's balance (contract section 4:
// FThermalEqInputs::FSky), and the tag grammar had no key for it, so a tagged actor always took
// the base's 0.5. `skyview=` sets it: named only, clamped 0..1 like eps and alpha, and a tag
// without it leaves the base's value bit for bit.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalTagGrammarSkyViewTest,
    "RealisticSensors.Thermal.TagGrammar.SkyView",
    TestFlags)
bool FRSThermalTagGrammarSkyViewTest::RunTest(const FString& Parameters)
{
    const UThermalSensor* Parser = GetDefault<UThermalSensor>();
    auto Bits = [](float F) { uint32 U; FMemory::Memcpy(&U, &F, sizeof(U)); return U; };

    // ---- the parser ----------------------------------------------------------------------
    {
        // Without the key the base's value stands, bit for bit — the default and an authored one.
        for (const float BaseValue : { FMaterialThermal().SkyViewFactor, 0.37f })
        {
            FMaterialThermal M;
            M.SkyViewFactor = BaseValue;
            FThermalOverrideSetFlags Set;
            TestTrue(TEXT("a tag without skyview applies"), Parser->ParseMaterialThermalOverride(TEXT("eps=0.5,alpha=0.6,offset=3"), M, Set));
            TestTrue(FString::Printf(TEXT("no skyview key: the base's %g is untouched"), BaseValue), Bits(M.SkyViewFactor) == Bits(BaseValue));
        }
        TestEqual(TEXT("the struct default is 0.5"), FMaterialThermal().SkyViewFactor, 0.5f);

        // The key sets it, and nothing else.
        FMaterialThermal M;
        FThermalOverrideSetFlags Set;
        TestTrue(TEXT("skyview=0.9 applies"), Parser->ParseMaterialThermalOverride(TEXT("skyview=0.9"), M, Set));
        TestEqual(TEXT("skyview=0.9"), M.SkyViewFactor, 0.9f);
        TestTrue(TEXT("...emissivity untouched"), Bits(M.Emissivity) == Bits(FMaterialThermal().Emissivity));
        TestTrue(TEXT("...absorptivity untouched"), Bits(M.SolarAbsorptivity) == Bits(FMaterialThermal().SolarAbsorptivity));
        TestFalse(TEXT("...the temperature stays dynamic"), M.bFixedTemperature);
        TestFalse(TEXT("...and no eps / alpha / temp provenance is claimed"), Set.bEmissivity || Set.bAbsorptivity || Set.bFixedTemperature);

        // Beside positional values and other keys; the key is case-insensitive like the others.
        M = FMaterialThermal();
        TestTrue(TEXT("positional + named applies"), Parser->ParseMaterialThermalOverride(TEXT("40,0.5,SkyView=1,curv=2"), M, Set));
        TestEqual(TEXT("40,0.5,SkyView=1: skyview"), M.SkyViewFactor, 1.0f);
        TestTrue(TEXT("...temp 40 fixed"), M.bFixedTemperature && M.FixedTemperature_C == 40.0f);
        TestEqual(TEXT("...eps 0.5"), M.Emissivity, 0.5f);
        TestEqual(TEXT("...curv 2"), M.CurvatureGain, 2.0f);

        // After a preset name: the preset stamps the struct, the key overwrites its field.
        M = FMaterialThermal();
        TestTrue(TEXT("preset + skyview applies"), Parser->ParseMaterialThermalOverride(TEXT("Concrete,skyview=0.8"), M, Set));
        TestEqual(TEXT("Concrete,skyview=0.8: skyview"), M.SkyViewFactor, 0.8f);

        // Out of range: the rule of the other 0..1 keys (eps, alpha) — clamped. (A value that is
        // not a number is rejected: RealisticSensors.Thermal.TagGrammar.BareTokenMustBeANumber.)
        struct FEdge { const TCHAR* Value; float Want; };
        for (const FEdge& E : { FEdge{TEXT("1.7"), 1.0f}, FEdge{TEXT("-3"), 0.0f}, FEdge{TEXT("0"), 0.0f} })
        {
            FMaterialThermal Sky, Eps;
            Parser->ParseMaterialThermalOverride(FString::Printf(TEXT("skyview=%s"), E.Value), Sky, Set);
            Parser->ParseMaterialThermalOverride(FString::Printf(TEXT("eps=%s"), E.Value), Eps, Set);
            TestEqual(FString::Printf(TEXT("skyview=%s"), E.Value), Sky.SkyViewFactor, E.Want);
            TestEqual(FString::Printf(TEXT("skyview=%s is what eps=%s gives"), E.Value, E.Value), Sky.SkyViewFactor, Eps.Emissivity);
        }
    }

    // ---- through a tag, to the level the actor owns ----------------------------------------
    // (No sun in this world: the levels solve their no-sun balance, which is the one the sky-view
    // factor acts on, and the world says so once.)
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, 0);
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        return false;
    }
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- the binding path cannot run."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    // A tag-only actor owns an ActorOverride level whose material is the parsed patch.
    // (Keys, not level pointers: registering the next level may move the registry's storage.)
    auto BindTagged = [&](const TCHAR* Tag, FThermalLevelKey& OutKey) -> bool
    {
        AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Actor) { AddError(TEXT("Failed to spawn the subject AStaticMeshActor.")); return false; }
        Actor->Tags.Add(FName(Tag));
        if (Sensor->ApplyMaterialModeBindingToActor(Actor) != EThermalBindOutcome::Bound)
        {
            AddError(FString::Printf(TEXT("[%s] ApplyMaterialModeBindingToActor refused the actor."), Tag));
            return false;
        }
        OutKey = RS::Thermal::MakeActorOverrideKey(Actor);
        if (!Subsys->GetLevel(OutKey))
        {
            AddError(FString::Printf(TEXT("[%s] the actor owns no ActorOverride level."), Tag));
            return false;
        }
        return true;
    };
    FThermalLevelKey NoKey, Open, Sheltered;
    if (!BindTagged(TEXT("RS_Thermal=eps=0.9"), NoKey)
        || !BindTagged(TEXT("RS_Thermal=eps=0.9,skyview=1.0"), Open)
        || !BindTagged(TEXT("RS_Thermal:eps=0.9,skyview=0.2"), Sheltered))   // the ':' tag form
    {
        return false;
    }

    TestTrue(TEXT("a tag without skyview: the level keeps the base's 0.5, bit for bit"),
        Bits(Subsys->GetLevel(NoKey)->Mat.SkyViewFactor) == Bits(0.5f));
    TestEqual(TEXT("RS_Thermal=...,skyview=1.0 reaches the level"), Subsys->GetLevel(Open)->Mat.SkyViewFactor, 1.0f);
    TestEqual(TEXT("RS_Thermal:...,skyview=0.2 reaches the level"), Subsys->GetLevel(Sheltered)->Mat.SkyViewFactor, 0.2f);

    // ...and the balance reads it: under a sky colder than the air, more sky is colder.
    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    if (TestTrue(FString::Printf(TEXT("the fixture's sky is colder than its air (sky %.1f, air %.1f)"),
            Env.SkyTemperature_C, Env.AirTemperature_C), Env.SkyTemperature_C < Env.AirTemperature_C - 1.0f))
    {
        Subsys->AdvanceLevels(100.0);
        const float TOpen = Subsys->GetLevel(Open)->T_C;
        const float TNoKey = Subsys->GetLevel(NoKey)->T_C;
        const float TSheltered = Subsys->GetLevel(Sheltered)->T_C;
        TestTrue(FString::Printf(TEXT("skyview orders the solved levels: 1.0 (%.3f) < default 0.5 (%.3f) < 0.2 (%.3f)"),
                TOpen, TNoKey, TSheltered),
            TOpen < TNoKey - 0.1f && TNoKey < TSheltered - 0.1f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// `skyview=` where it has no effect is said, and names the key that applies
// ----------------------------------------------------------------------------
//
// Two keys, two properties, and the model keeps them apart: `skyview=` (RS_Thermal=) sets
// FMaterialThermal::SkyViewFactor, read by an actor's OWN level; `svf=` (RS_ThermalDynamic= /
// RS_ThermalPhysics= / RS_ThermalSource=) sets UThermalObjectComponent::SkyViewFactorOverride,
// read by a component's balance. On an actor whose temperature a component owns, `skyview=`
// changed nothing and nothing said so.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalTagGrammarSkyViewInertTest,
    "RealisticSensors.Thermal.TagGrammar.SkyViewInertIsSaid",
    TestFlags)
bool FRSThermalTagGrammarSkyViewInertTest::RunTest(const FString& Parameters)
{
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, 0);
    // Counted exactly by the capture below; declared here so the Warnings do not fail the test.
    AddExpectedMessagePlain(TEXT("`skyview=` has no effect here"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- the binding path cannot run."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    FLineCapture Said(TEXT("`skyview=` has no effect here"));
    auto Tagged = [&](const TCHAR* Tag) -> AStaticMeshActor*
    {
        AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>();
        if (Actor) { Actor->Tags.Add(FName(Tag)); }
        return Actor;
    };

    // (a) A dynamic thermal component owns the temperature: `skyview=` reaches nothing.
    AStaticMeshActor* WithComp = Tagged(TEXT("RS_Thermal=eps=0.9,skyview=0.2"));
    if (!WithComp) { AddError(TEXT("spawn failed")); return false; }
    UThermalObjectComponent* Comp = NewObject<UThermalObjectComponent>(WithComp);
    Comp->Temperature_C = 30.0f;
    WithComp->AddInstanceComponent(Comp);
    Comp->RegisterComponent();
    TestTrue(TEXT("a: bound"), Sensor->ApplyMaterialModeBindingToActor(WithComp) == EThermalBindOutcome::Bound);
    TestNull(TEXT("a: an actor with a component owns no level for `skyview=` to act on"),
        Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(WithComp)));
    TestEqual(TEXT("a: the component's own sky-view cap is untouched (its default 1.0)"), Comp->SkyViewFactorOverride, 1.0f);
    if (TestEqual(TEXT("a: said once"), Said.Lines.Num(), 1))
    {
        const FString& W = Said.Lines[0];
        const FString ActorName = WithComp->GetName();
        for (const TCHAR* Needle : { *ActorName, TEXT("eps=0.9,skyview=0.2"), TEXT("a thermal component owns"),
                                     TEXT("`svf=`"), TEXT("RS_ThermalDynamic=") })
        {
            TestTrue(FString::Printf(TEXT("a: the Warning says \"%s\" (it says: %s)"), Needle, *W), W.Contains(Needle));
        }
    }
    // A rebind (every rescan runs one) does not say it again...
    Sensor->RescanActor(WithComp);
    Sensor->RescanActor(WithComp);
    TestEqual(TEXT("a: a rebind of the same tag is not said again"), Said.Lines.Num(), 1);
    // ...a changed tag is news.
    WithComp->Tags.Reset();
    WithComp->Tags.Add(FName(TEXT("RS_Thermal=eps=0.9,skyview=0.4")));
    Sensor->RescanActor(WithComp);
    TestEqual(TEXT("a: a changed tag value is said"), Said.Lines.Num(), 2);

    // (b) A fixed temperature is not solved: `skyview=` reaches nothing there either.
    AStaticMeshActor* Fixed = Tagged(TEXT("RS_Thermal=temp=40,skyview=0.2"));
    TestTrue(TEXT("b: bound"), Fixed && Sensor->ApplyMaterialModeBindingToActor(Fixed) == EThermalBindOutcome::Bound);
    TestTrue(TEXT("b: said, with the reason"), Said.Lines.Num() == 3 && Said.Lines[2].Contains(TEXT("the temperature is fixed")));

    // (c) Where it DOES apply — a tag-only, dynamic actor — nothing is said.
    AStaticMeshActor* Own = Tagged(TEXT("RS_Thermal=eps=0.9,skyview=0.2"));
    TestTrue(TEXT("c: bound"), Own && Sensor->ApplyMaterialModeBindingToActor(Own) == EThermalBindOutcome::Bound);
    const FThermalLevel* OwnLevel = Own ? Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(Own)) : nullptr;
    TestTrue(TEXT("c: its own level carries the factor"), OwnLevel && OwnLevel->Mat.SkyViewFactor == 0.2f);
    TestEqual(TEXT("c: nothing is said where the key applies"), Said.Lines.Num(), 3);

    // (d) The other direction does not exist: `svf=` is a key of the tags that CREATE the
    //     component, so wherever it is written there is a component for it to set — and that
    //     component's balance reads it.
    AStaticMeshActor* Dynamic = Tagged(TEXT("RS_ThermalDynamic=15,fast,svf=0.3"));
    Subsys->RescanWorldForThermalTags();
    UThermalObjectComponent* Synth = Dynamic ? Dynamic->FindComponentByClass<UThermalObjectComponent>() : nullptr;
    if (TestNotNull(TEXT("d: the tag that carries `svf=` made the component"), Synth))
    {
        TestEqual(TEXT("d: svf=0.3 is its SkyViewFactorOverride"), Synth->SkyViewFactorOverride, 0.3f);
        const FThermalEnvironment Env = Subsys->GetEnvironmentAt(Synth->GetComponentLocation());
        TestEqual(TEXT("d: and its balance's F_sky is min(environment openness, 0.3)"),
            Subsys->ResolveComponentInputs(Synth, Env).FSky, FMath::Min(FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f), 0.3f), 1e-6f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// A bare token that is not a number is not a temperature
// ----------------------------------------------------------------------------
//
// `RS_Thermal:skyview:1.0` — the TAG takes ':' or '=', a key inside it only '=' — reached the
// parser as the bare token "skyview:1.0", which filled the first positional slot (`temp`) through
// Atof: 0. The actor was pinned at 0 degC, silently; true for every key written with an inner
// colon and for a mistyped preset name — and for a NAMED key whose value is not a number
// (`temp=abc`, `temp=`). Such a value now applies nothing, and the bind path logs an Error naming
// the tag value, the actor and the token.
//
// "Is a number" is decided as the grammar has always READ one — Atof, with the one answer Atof
// cannot give (was there a number at all): every form that was read as a number is read as the
// same number ("1e-3", "45C", ".5"), and a token with none in it ("-", "abc", "nan") is rejected.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalTagGrammarBareTokenTest,
    "RealisticSensors.Thermal.TagGrammar.BareTokenMustBeANumber",
    TestFlags)
bool FRSThermalTagGrammarBareTokenTest::RunTest(const FString& Parameters)
{
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, 0);
    // Counted exactly by the capture below; declared here so the Errors do not fail the test.
    AddExpectedErrorPlain(TEXT("is not a number"), EAutomationExpectedErrorFlags::Contains, 0);
    FLineCapture Rejected(TEXT("is not a number"));

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }
    const UThermalSensor* Parser = GetDefault<UThermalSensor>();
    const AActor* Named = Fx.HostActor;
    auto Bits = [](float F) { uint32 U; FMemory::Memcpy(&U, &F, sizeof(U)); return U; };

    // ---- the parser ----------------------------------------------------------------------
    // Two named keys written with an inner colon: nothing applied, nothing pinned.
    for (const TCHAR* Value : { TEXT("skyview:1.0"), TEXT("eps:0.5") })
    {
        const int32 Before = Rejected.Lines.Num();
        FMaterialThermal M;
        FThermalOverrideSetFlags Set;
        TestFalse(FString::Printf(TEXT("'%s' applies nothing"), Value), Parser->ParseMaterialThermalOverride(Value, M, Set, Named));
        TestFalse(FString::Printf(TEXT("'%s' does not fix the temperature"), Value), M.bFixedTemperature || Set.bFixedTemperature);
        TestTrue(FString::Printf(TEXT("'%s' leaves the material as it was"), Value),
            Bits(M.FixedTemperature_C) == Bits(FMaterialThermal().FixedTemperature_C)
            && Bits(M.Emissivity) == Bits(FMaterialThermal().Emissivity)
            && Bits(M.SkyViewFactor) == Bits(FMaterialThermal().SkyViewFactor));
        if (TestEqual(FString::Printf(TEXT("'%s' is one Error"), Value), Rejected.Lines.Num(), Before + 1))
        {
            const FString& E = Rejected.Lines.Last();
            TestTrue(FString::Printf(TEXT("...naming the tag value, the actor and the token (it says: %s)"), *E),
                E.Contains(FString::Printf(TEXT("tag value '%s'"), Value)) && E.Contains(Named->GetName())
                && E.Contains(FString::Printf(TEXT("'%s' is not a number"), Value)));
        }
    }
    {
        // The rest of the tag still applies, and a rejected token keeps its slot.
        FMaterialThermal M;
        FThermalOverrideSetFlags Set;
        TestTrue(TEXT("'skyview:1.0,eps=0.7': the key=value pair applies"), Parser->ParseMaterialThermalOverride(TEXT("skyview:1.0,eps=0.7"), M, Set, Named));
        TestTrue(TEXT("...eps 0.7, not fixed"), M.Emissivity == 0.7f && !M.bFixedTemperature);

        M = FMaterialThermal();
        TestTrue(TEXT("'Concret,0.5' (a mistyped preset): the number after it applies"), Parser->ParseMaterialThermalOverride(TEXT("Concret,0.5"), M, Set, Named));
        TestTrue(TEXT("...as eps, the slot it stands in — not as a temperature"), M.Emissivity == 0.5f && !M.bFixedTemperature);
    }
    {
        // The asking form (no actor: ActorHasThermalBinding) applies the same rule and says nothing.
        const int32 Before = Rejected.Lines.Num();
        FMaterialThermal M;
        FThermalOverrideSetFlags Set;
        TestFalse(TEXT("asking form: 'skyview:1.0' applies nothing"), Parser->ParseMaterialThermalOverride(TEXT("skyview:1.0"), M, Set));
        TestFalse(TEXT("asking form: ...and does not read as a fixed temperature"), Set.bFixedTemperature);
        TestEqual(TEXT("asking form: no Error (the bind path is the one that reports)"), Rejected.Lines.Num(), Before);
    }

    // ---- every form that WAS read as a number is read as the same number ----------------------
    {
        const int32 Before = Rejected.Lines.Num();
        // Bare, in the first slot (temp): the value is what Atof always made of the token.
        for (const TCHAR* Tok : { TEXT("45"), TEXT("45.0"), TEXT("-5.5"), TEXT(".5"), TEXT("+3"), TEXT("1e1"), TEXT("2.5e-1"),
                                  TEXT("45C"), TEXT("0"), TEXT("-0.0"), TEXT("0C"), TEXT("007") })
        {
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            TestTrue(FString::Printf(TEXT("bare '%s' applies"), Tok), Parser->ParseMaterialThermalOverride(Tok, M, Set, Named));
            TestTrue(FString::Printf(TEXT("bare '%s' fixes the temperature at Atof's %g (got %g)"), Tok, FCString::Atof(Tok), M.FixedTemperature_C),
                M.bFixedTemperature && Set.bFixedTemperature && Bits(M.FixedTemperature_C) == Bits(FCString::Atof(Tok)));
        }
        // Named, same values, same reading.
        for (const TCHAR* Tok : { TEXT("45"), TEXT(".5"), TEXT("1e-3"), TEXT("45C"), TEXT("0"), TEXT("-12.25") })
        {
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            TestTrue(FString::Printf(TEXT("'offset=%s' applies"), Tok), Parser->ParseMaterialThermalOverride(FString::Printf(TEXT("offset=%s"), Tok), M, Set, Named));
            TestTrue(FString::Printf(TEXT("'offset=%s' is Atof's %g (got %g)"), Tok, FCString::Atof(Tok), M.BulkTempOffset_C),
                Bits(M.BulkTempOffset_C) == Bits(FCString::Atof(Tok)));
        }
        {
            // A full positional tag with an exponent in its seventh slot, as a stage authors it.
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            TestTrue(TEXT("'45,0.9,0.8,medium,0,0,1e-3' applies"), Parser->ParseMaterialThermalOverride(TEXT("45,0.9,0.8,medium,0,0,1e-3"), M, Set, Named));
            TestTrue(TEXT("...temp 45 fixed, eps 0.9, alpha 0.8, the inertia WORD, offset 0, curv 0, noisescale 1e-3"),
                M.bFixedTemperature && M.FixedTemperature_C == 45.0f && M.Emissivity == 0.9f && M.SolarAbsorptivity == 0.8f
                && M.ThermalInertia == EThermalInertia::Medium && M.BulkTempOffset_C == 0.0f && M.CurvatureGain == 0.0f
                && Bits(M.NoiseScale) == Bits(FCString::Atof(TEXT("1e-3"))));
        }
        {
            // The words that are values: the inertia word, bare in its slot and named; a preset name.
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            Parser->ParseMaterialThermalOverride(TEXT("-5.5,0.3,0.8,slow"), M, Set, Named);
            TestTrue(TEXT("'-5.5,0.3,0.8,slow': temp, eps, alpha and the tau word"), M.FixedTemperature_C == -5.5f && M.Emissivity == 0.3f
                && M.SolarAbsorptivity == 0.8f && M.ThermalInertia == EThermalInertia::Slow);
            M = FMaterialThermal();
            TestTrue(TEXT("'tau=fast' applies"), Parser->ParseMaterialThermalOverride(TEXT("tau=fast"), M, Set, Named) && M.ThermalInertia == EThermalInertia::Fast);
            M = FMaterialThermal();
            TestTrue(TEXT("'inertia=slow' applies"), Parser->ParseMaterialThermalOverride(TEXT("inertia=slow"), M, Set, Named) && M.ThermalInertia == EThermalInertia::Slow);
            M = FMaterialThermal();
            TestTrue(TEXT("'Concrete' is a preset"), Parser->ParseMaterialThermalOverride(TEXT("Concrete"), M, Set, Named) && !M.bFixedTemperature);
            M = FMaterialThermal();
            TestTrue(TEXT("'concrete,eps=0.5': the preset, then the key"), Parser->ParseMaterialThermalOverride(TEXT("concrete,eps=0.5"), M, Set, Named)
                && M.Emissivity == 0.5f);
        }
        TestEqual(FString::Printf(TEXT("none of them is rejected (got: %s)"),
            *FString::Join(TArray<FString>(Rejected.Lines.GetData() + Before, Rejected.Lines.Num() - Before), TEXT(" | "))),
            Rejected.Lines.Num(), Before);
    }

    // ---- a value with no number in it applies nothing, bare or named ---------------------------
    {
        // The field each value would have written, read back: it must still be the default.
        struct FBad { const TCHAR* Value; TFunction<bool(const FMaterialThermal&)> Untouched; };
        const FMaterialThermal Default;
        auto TempUntouched   = [&](const FMaterialThermal& M) { return !M.bFixedTemperature && Bits(M.FixedTemperature_C) == Bits(Default.FixedTemperature_C); };
        auto EpsUntouched    = [&](const FMaterialThermal& M) { return Bits(M.Emissivity) == Bits(Default.Emissivity); };
        auto SkyUntouched    = [&](const FMaterialThermal& M) { return Bits(M.SkyViewFactor) == Bits(Default.SkyViewFactor); };
        auto OffsetUntouched = [&](const FMaterialThermal& M) { return Bits(M.BulkTempOffset_C) == Bits(Default.BulkTempOffset_C); };
        auto KUntouched      = [&](const FMaterialThermal& M) { return Bits(M.Conductivity_W_per_mK) == Bits(Default.Conductivity_W_per_mK); };
        const FBad Bad[] = {
            // bare, in the temp slot: each of these pinned 0 degC (or NaN / Inf)
            { TEXT("-"), TempUntouched }, { TEXT("+"), TempUntouched }, { TEXT("."), TempUntouched }, { TEXT("abc"), TempUntouched },
            { TEXT("C45"), TempUntouched }, { TEXT("nan"), TempUntouched }, { TEXT("inf"), TempUntouched }, { TEXT("-inf"), TempUntouched },
            // named
            { TEXT("temp=abc"), TempUntouched }, { TEXT("temp="), TempUntouched }, { TEXT("fixed=-"), TempUntouched },
            { TEXT("temp=nan"), TempUntouched }, { TEXT("eps=abc"), EpsUntouched }, { TEXT("skyview="), SkyUntouched },
            { TEXT("offset=."), OffsetUntouched }, { TEXT("k=inf"), KUntouched },
        };
        for (const FBad& B : Bad)
        {
            const int32 Before = Rejected.Lines.Num();
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            TestFalse(FString::Printf(TEXT("'%s' applies nothing"), B.Value), Parser->ParseMaterialThermalOverride(B.Value, M, Set, Named));
            TestTrue(FString::Printf(TEXT("'%s' leaves its field as it was"), B.Value), B.Untouched(M));
            TestFalse(FString::Printf(TEXT("'%s' claims no provenance"), B.Value), Set.bFixedTemperature || Set.bEmissivity || Set.bAbsorptivity || Set.bSkyView);
            TestTrue(FString::Printf(TEXT("'%s' is one Error naming the tag value"), B.Value),
                Rejected.Lines.Num() == Before + 1 && Rejected.Lines.Last().Contains(FString::Printf(TEXT("tag value '%s'"), B.Value)));
        }
        {
            // One bad key takes nothing else with it.
            FMaterialThermal M;
            FThermalOverrideSetFlags Set;
            TestTrue(TEXT("'temp=abc,eps=0.7': eps applies"), Parser->ParseMaterialThermalOverride(TEXT("temp=abc,eps=0.7"), M, Set, Named));
            TestTrue(TEXT("...and the temperature is not pinned"), M.Emissivity == 0.7f && !M.bFixedTemperature && !Set.bFixedTemperature);
        }
    }

    // ---- through the tag ---------------------------------------------------------------------
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- the binding path cannot run."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    for (const TCHAR* Tag : { TEXT("RS_Thermal:skyview:1.0"), TEXT("RS_Thermal:eps:0.5") })
    {
        const int32 Before = Rejected.Lines.Num();
        AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Actor) { AddError(TEXT("spawn failed")); return false; }
        Actor->Tags.Add(FName(Tag));
        TestTrue(FString::Printf(TEXT("[%s] the actor still binds"), Tag), Sensor->ApplyMaterialModeBindingToActor(Actor) == EThermalBindOutcome::Bound);
        TestTrue(FString::Printf(TEXT("[%s] the bind says so, naming the actor"), Tag),
            Rejected.Lines.Num() == Before + 1 && Rejected.Lines.Last().Contains(Actor->GetName()));

        const FThermalLevelKey Key = RS::Thermal::MakeActorOverrideKey(Actor);
        if (TestNotNull(FString::Printf(TEXT("[%s] it owns a level"), Tag), Subsys->GetLevel(Key)))
        {
            TestFalse(FString::Printf(TEXT("[%s] the level is NOT a fixed temperature"), Tag), Subsys->GetLevel(Key)->Mat.bFixedTemperature);
            Subsys->AdvanceLevels(100.0);
            const float Air = Subsys->GetEnvironmentAt(FVector::ZeroVector).AirTemperature_C;
            TestTrue(FString::Printf(TEXT("[%s] it solves its balance (%.2f degC near the air's %.2f), not a pin at 0 degC"),
                    Tag, Subsys->GetLevel(Key)->T_C, Air),
                Air > 10.0f && FMath::Abs(Subsys->GetLevel(Key)->T_C - Air) < 10.0f);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// A rejected value is said once per actor and tag value
// ----------------------------------------------------------------------------
//
// The bind runs on every rescan and for every thermal sensor in the world, so an Error with no
// guard repeats for as long as the tag stands. Once per (actor, tag value), for the process: a
// rebind and a second sensor say nothing more; a changed tag is news.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalTagGrammarRejectedSaidOnceTest,
    "RealisticSensors.Thermal.TagGrammar.RejectedValueIsSaidOnce",
    TestFlags)
bool FRSThermalTagGrammarRejectedSaidOnceTest::RunTest(const FString& Parameters)
{
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, 0);
    AddExpectedErrorPlain(TEXT("is not a number"), EAutomationExpectedErrorFlags::Contains, 0);
    FLineCapture Rejected(TEXT("is not a number"));

    RealisticSensorsTests::FControllerFixture Fx;
    auto MakeSensor = [&]() -> UThermalSensor*
    {
        UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
        Fx.HostActor->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        Sensor->Config.SourceMode = EThermalSourceMode::Material;
        return Sensor;
    };
    UThermalSensor* Sensor = MakeSensor();
    UThermalSensor* Other = MakeSensor();
    if (!Sensor->Config.ThermalPassMaterial || !Other->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- the binding path cannot run."));
        return false;
    }

    AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!Actor) { AddError(TEXT("spawn failed")); return false; }
    // Two bad values in one tag: both are said, that first time.
    Actor->Tags.Add(FName(TEXT("RS_Thermal=temp=abc,eps=xyz,alpha=0.6")));

    TestTrue(TEXT("the actor binds"), Sensor->ApplyMaterialModeBindingToActor(Actor) == EThermalBindOutcome::Bound);
    TestEqual(TEXT("the first bind says both bad values"), Rejected.Lines.Num(), 2);

    Sensor->RescanActor(Actor);
    Sensor->RescanActor(Actor);
    TestEqual(TEXT("two rescans say nothing more"), Rejected.Lines.Num(), 2);

    TestTrue(TEXT("a second thermal sensor binds the actor"), Other->ApplyMaterialModeBindingToActor(Actor) == EThermalBindOutcome::Bound);
    Other->RescanActor(Actor);
    TestEqual(TEXT("...and says nothing more either"), Rejected.Lines.Num(), 2);

    // The rule is applied every time, said or not: the temperature is never pinned.
    for (UThermalSensor* S : { Sensor, Other })
    {
        for (const FThermalMaterialModeBinding& Binding : S->ActorMIDBindings)
        {
            if (Binding.Actor.Get() == Actor)
            {
                TestTrue(TEXT("the unsaid rebind still applies the rule: a dynamic binding, the tag's alpha"),
                    Binding.bUsesTier1 && Binding.bTagSetsAbsorptivity && !Binding.bTagSetsEmissivity);
            }
        }
    }

    // A changed tag is news; put back, the old value is news again (the guard remembers the last).
    Actor->Tags.Reset();
    Actor->Tags.Add(FName(TEXT("RS_Thermal=temp=abc")));
    Sensor->RescanActor(Actor);
    TestEqual(TEXT("a changed tag value is said"), Rejected.Lines.Num(), 3);
    Sensor->RescanActor(Actor);
    TestEqual(TEXT("...once"), Rejected.Lines.Num(), 3);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
