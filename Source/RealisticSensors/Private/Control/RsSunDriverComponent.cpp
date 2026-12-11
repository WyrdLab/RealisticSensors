#include "Control/RsSunDriverComponent.h"

#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"

#include "Components/DirectionalLightComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

DEFINE_LOG_CATEGORY_STATIC(LogRsSunDriver, Log, All);

URsSunDriverComponent::URsSunDriverComponent()
{
    // The clock delegate is the ONLY path in a game world; BeginPlay disables this tick
    // there. The tick exists purely for the EDITOR preview, where nothing calls
    // SetTimeOfDayHours and the viewport still has to show the rig at the authored hour.
    // It must never run in game: a tick that also applied the hour would converge one
    // frame after any writer that bypassed the setter, hiding the bypass instead of
    // leaving it visible — and that one-frame stale-sun window is the whole defect this
    // component closes.
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = true;
    PrimaryComponentTick.TickGroup = TG_PrePhysics;
    bTickInEditor = true;
}

float URsSunDriverComponent::ElevationDegAtHour(float Hours) const
{
    // Ref: BP_ThermalSun's measured light pitches (2026-08-26) + the S07 engine log (2026-09-08):
    // elev(h) = MaxElevationDeg * sin(pi * (h - Sunrise) / (Sunset - Sunrise)).
    // At the defaults (70 / 6 / 18): 70 deg at 12:00 (sin(elev) = 0.9397, matches
    // the log), 60.62 deg at 14:00 (0.8714, matches), 0 at 06:00/18:00.
    // That is the DAY arc, inside [Sunrise, Sunset]. The night has its own half-sine over the
    // night span, t hours after sunset: elev = -MaxElevationDeg * sin(pi * t / (24 - Span)) —
    // 0 at sunset and at sunrise, below the horizon in between, lowest at solar midnight. For a
    // 12 h day it IS the day sinusoid continued (the two formulas agree at every hour), which is
    // what every shipped map uses; for any other span the continuation came back above the
    // horizon before dawn (a 09:00-15:00 day read +70 deg at midnight), and the ADR-0028 T_d
    // seed, which samples all 24 hours, credited those hours with solar gain.
    // NOTE: not held AT zero at night: a sun held ON the horizon is a light grazing the scene,
    // and RS clamps sin(elev) <= 0 to zero solar itself (GetSolarElevationFactor). The night arc
    // is only kept from reading a hair ABOVE zero at its two ends (float PI: sin(PI) is not 0).
    // Sunrise AFTER sunset is a day that wraps midnight: the daylight is the Span hours that
    // start at Sunrise, the night arc covers the rest. Equal hours are no day at all: 0, said
    // once per component.
    // NOTE: the day value is the old expression on the old operands — for Sunrise < Sunset the
    // span is the plain difference and an hour already inside [0, 24) is used as given — so a
    // daytime value is bit-identical to what every shipped capture was made with.
    // Tests: RealisticSensors.Thermal.SunDriver.TwelveHourDayUnchanged, .ShortDayNightBelowHorizon,
    // .DayWrapsMidnight.
    float Span = SunsetHour - SunriseHour;
    if (Span < 0.0f)
    {
        Span = FMath::Fmod(Span, 24.0f);          // (-24, 0]
        if (Span < 0.0f) { Span += 24.0f; }       // (0, 24): the day wraps midnight
    }
    if (FMath::IsNearlyZero(Span))
    {
        if (!bWarnedNoDay)
        {
            bWarnedNoDay = true;
            UE_LOG(LogRsSunDriver, Warning,
                TEXT("[SunDriver] %s: SunriseHour equals SunsetHour (%.3f): a day of no length has no arc, the ")
                TEXT("elevation is 0 at every hour. Said once per component."),
                *GetPathNameSafe(this), SunriseHour);
        }
        return 0.0f;
    }
    const float Hour = (Hours >= 0.0f && Hours < 24.0f)
        ? Hours
        : FMath::Fmod(FMath::Fmod(Hours, 24.0f) + 24.0f, 24.0f);   // into [0, 24)
    float SinceSunrise = Hour - SunriseHour;
    if (SinceSunrise < 0.0f) { SinceSunrise += 24.0f; }
    if (Span >= 24.0f || SinceSunrise <= Span)
    {
        return MaxElevationDeg * FMath::Sin(PI * SinceSunrise / Span);
    }
    const float NightSpan = 24.0f - Span;
    return FMath::Min(0.0f, -MaxElevationDeg * FMath::Sin(PI * (SinceSunrise - Span) / NightSpan));
}

float URsSunDriverComponent::YawDegAtHour(float Hours) const
{
    // DEBT: crude constant-rate sweep, no latitude/declination. See the header.
    // The hours from solar noon, into [-12, 12): the sweep's one seam sits at solar MIDNIGHT, not
    // at clock midnight — on a day that wraps midnight (noon near 00:00) the unwrapped difference
    // stepped by 24 * AzimuthDegPerHour in the middle of the day.
    // NOTE: a difference already in range is used as computed (no arithmetic on it), so for a day
    // whose noon is 12:00 — the default 6 / 18 — every hour in [0, 24) reads bit for bit what it
    // did. Tests: RealisticSensors.Thermal.SunDriver.DayWrapsMidnight and .TwelveHourDayUnchanged.
    float SinceNoon = Hours - SolarNoonHour();
    if (SinceNoon < -12.0f || SinceNoon >= 12.0f)
    {
        SinceNoon = FMath::Fmod(FMath::Fmod(SinceNoon + 12.0f, 24.0f) + 24.0f, 24.0f) - 12.0f;
    }
    return YawAtSolarNoonDeg + AzimuthDegPerHour * SinceNoon;
}

FRotator URsSunDriverComponent::RotationAtHour(float Hours) const
{
    // Pitch = -elevation. RS reads sin(elev) = (-forward).Z and forward.Z = sin(pitch),
    // so a sun 70 deg up is a light pitched 70 deg DOWN.
    return FRotator(-ElevationDegAtHour(Hours), YawDegAtHour(Hours), 0.0f);
}

/** Depth of `Comp` in its attach chain — 0 for a root. */
static int32 AttachDepthOf(const USceneComponent* Comp)
{
    int32 Depth = 0;
    for (const USceneComponent* P = Comp ? Comp->GetAttachParent() : nullptr; P; P = P->GetAttachParent())
    {
        ++Depth;
    }
    return Depth;
}

void URsSunDriverComponent::CollectDrivenComponents(TArray<USceneComponent*>& OutDriven) const
{
    OutDriven.Reset();
    const AActor* Owner = GetOwner();
    if (!Owner) { return; }

    // What RENDERS: every directional light under this actor.
    TArray<UDirectionalLightComponent*> Lights;
    Owner->GetComponents<UDirectionalLightComponent>(Lights);
    for (UDirectionalLightComponent* L : Lights) { OutDriven.Add(L); }

    // What RS READS: every directional UThermalObjectComponent under this actor
    // (GetSolarElevationFactor takes the FIRST registered one, but a rig with two
    // must not be left half-aimed — RS would then read whichever registered first).
    TArray<UThermalObjectComponent*> Sources;
    Owner->GetComponents<UThermalObjectComponent>(Sources);
    for (UThermalObjectComponent* Src : Sources)
    {
        if (Src->IsDirectional()) { OutDriven.Add(Src); }
    }

    // PARENTS FIRST. ApplyHour sets each component's WORLD rotation, and a world-space
    // set on a parent DRAGS its children: aiming a child before its parent leaves the
    // child at (new parent rotation) * (relative it was given against the OLD parent),
    // i.e. wrong. Sorting by attach depth makes the sequence order-independent — and
    // the post-loop verification in ApplyHour is what would catch it if this sort ever
    // stopped holding. Both halves are needed; neither alone is enough.
    OutDriven.Sort([](const USceneComponent& A, const USceneComponent& B)
    {
        return AttachDepthOf(&A) < AttachDepthOf(&B);
    });
}

void URsSunDriverComponent::ApplyHour(float Hours)
{
    if (!bEnabled) { return; }

    // A NaN or infinite hour makes a NaN rotation for every driven component (testbed 2.1i): refused,
    // the rig keeps its last aim. Warned once until a finite hour is applied (a Blueprint that feeds
    // one per tick says it once). Test: RealisticSensors.Thermal.SunDriver.NonFiniteHourRefused.
    if (!FMath::IsFinite(Hours))
    {
        if (!bWarnedNonFiniteHour)
        {
            bWarnedNonFiniteHour = true;
            UE_LOG(LogRsSunDriver, Warning,
                TEXT("RsSunDriver on '%s': ApplyHour refused: the hour %f is not finite; the rig keeps its aim. ")
                TEXT("(Once until a finite hour is applied.)"),
                *GetNameSafe(GetOwner()), Hours);
        }
        return;
    }
    bWarnedNonFiniteHour = false;

    // An outside owner of the time of day (ADR-0037) aims the sun it names; a second aimer here
    // would be a second sun rig moving on a second arc. Inert — and LOUD once, because a map
    // authored with this driver silently stopping would read as a sun that froze.
    const UWorld* World = GetWorld();
    const UThermalWorldSubsystem* Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (const IThermalTimeSource* Owner = Subsys ? Subsys->GetTimeSource() : nullptr)
    {
        // Once per OWNER: owner A, then RS, then owner B with no hour written between (no
        // broadcast re-arms this) must still report B.
        if (InertReportedFor != Owner)
        {
            InertReportedFor = Owner;
            UE_LOG(LogRsSunDriver, Error,
                TEXT("%s owns the time of day and aims the sun; this RsSunDriver on '%s' is inert — it rotates ")
                TEXT("nothing while that owner is set. Remove the driver (or its whole sun rig) from a scene ")
                TEXT("whose time comes from %s."),
                *Owner->GetSourceName(), *GetNameSafe(GetOwner()), *Owner->GetSourceName());
        }
        return;
    }
    InertReportedFor = nullptr;   // RS owns the clock (again): a later owner is news

    // Drive the WORLD rotation of the components that are actually read — the light
    // (what renders) and the directional UThermalObjectComponent (what RS reads via
    // GetEffectiveDirectionOrPosition) — and NEVER the actor root.
    //
    // Measured 2026-09-08 on S07 (`rs.Thermal.SunDriver.Attach: BEFORE` log, evidence
    // in the thermal host project's evidence folder, SunDriverYawProbe_p4r1_engine.log): BP_ThermalSun's ACTOR
    // rotation is identity at every hour while its light + thermal components carry a
    // non-identity RELATIVE rotation the Blueprint animates — (P=-70 Y=90 R=0) at noon.
    // Writing the ACTOR rotation there COMPOSES with that relative rotation instead of
    // replacing it (h=12 gave light worldRot (P=-18.75 Y=158.83 R=-82.90), elevFac
    // 0.9339 -> 0.2869), and leaves the root rotated after Detach — the Blueprint then
    // resumes writing only the children, so the rig never returns to where it was.
    // Setting the read components' world rotation is hierarchy-independent and exactly
    // reversible: Detach restores the Blueprint's authority with nothing left behind.
    const FRotator R = RotationAtHour(Hours);

    TArray<USceneComponent*> Driven;
    CollectDrivenComponents(Driven);   // parents first

    for (USceneComponent* Comp : Driven)
    {
        Comp->SetWorldRotation(R);
    }

    // VERIFY AFTER THE WHOLE PASS, never inside it. A component set early can still be
    // dragged by a later set on an ancestor (a driven light attached under a driven
    // source is a legal rig), so a mid-loop check reads a rotation that is not yet final
    // and would report a defect that does not exist — or, with the opposite ordering,
    // miss one that does.
    //
    // NOTE: USceneComponent::SetWorldRotation returns void — it forwards to MoveComponent
    // and DISCARDS the bool. A refused move is therefore invisible at the call site, so
    // the achieved rotation is what gets checked. See the mobility Error in
    // BindToThermalClock for the usual cause.
    for (const USceneComponent* Comp : Driven)
    {
        if (Comp->GetComponentRotation().Equals(R, 0.05f)) { continue; }

        // Latch PER COMPONENT: a single driver-wide flag would report the first refusal
        // and then hide every other one, so a rig with two bad components would look
        // like a rig with one.
        const FName Key = Comp->GetFName();
        if (LoggedMoveRefusals.Contains(Key)) { continue; }
        LoggedMoveRefusals.Add(Key);

        UE_LOG(LogRsSunDriver, Error,
            TEXT("RsSunDriver on '%s': SetWorldRotation on '%s' did not take — asked for ")
            TEXT("(P=%.3f Y=%.3f R=%.3f), component reads (P=%.3f Y=%.3f R=%.3f). Mobility=%d ")
            TEXT("(2 = Movable). The sun is NOT following the clock; RS will read the saved sun."),
            *GetNameSafe(GetOwner()), *Comp->GetName(),
            R.Pitch, R.Yaw, R.Roll,
            Comp->GetComponentRotation().Pitch, Comp->GetComponentRotation().Yaw,
            Comp->GetComponentRotation().Roll,
            (int32)Comp->Mobility.GetValue());
    }
}

void URsSunDriverComponent::BindToThermalClock()
{
    if (!bEnabled || TimeOfDayHandle.IsValid()) { return; }

    UWorld* World = GetWorld();
    UThermalWorldSubsystem* Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        UE_LOG(LogRsSunDriver, Warning,
            TEXT("[SunDriver] RsSunDriver on '%s': no UThermalWorldSubsystem in this world — the sun will not follow the clock."),
            *GetNameSafe(GetOwner()));
        return;
    }

    TimeOfDayHandle = Subsys->OnTimeOfDayChanged.AddWeakLambda(this,
        [this](float NewHours) { ApplyHour(NewHours); });

    // ---- the attach trap, made loud -------------------------------------
    // Two different situations, and only ONE of them is a defect (owner's decision,
    // 2026-09-09):
    //
    //   NO directional component anywhere -> WARNING. A light-only rig is LEGITIMATE: an
    //   RGB-only scene, or a visual preview with no thermal content, wants the sun to move
    //   and has nothing to solve. The driver keeps aiming the lights either way, so this is
    //   information, not a fault. If the scene IS thermal, the subsystem says so from where
    //   it can actually tell — UThermalWorldSubsystem's `[NoSun]` Warning fires when a
    //   component or level really resolves a solar term with no source registered. A
    //   component cannot see that; only the world can.
    //
    //   Directional component on a DIFFERENT actor -> ERROR, unchanged. That is the real
    //   attach trap: RS reads THAT transform, so the render moves and the solve does not,
    //   and the scene produces plausible-looking output from the wrong sun.
    //
    // Neither is asked under an outside owner of the time of day (ADR-0037): the sun is the
    // owner's then and this driver is inert — the ApplyHour at the end of this function says so,
    // and these checks would only add a false "lives on a DIFFERENT actor" Error about the
    // owner's own sun.
    const UThermalObjectComponent* Source = Subsys->FindDirectionalSource();
    const bool bSunOwnedElsewhere = Subsys->GetTimeSource() != nullptr;
    if (!bSunOwnedElsewhere && !Source)
    {
        UE_LOG(LogRsSunDriver, Warning,
            TEXT("[SunDriver] RsSunDriver on '%s': no directional UThermalObjectComponent is registered in ")
            TEXT("this world. The lights on this rig are still driven, so a light-only or RGB-only scene is ")
            TEXT("fine as it is. A THERMAL scene is NOT: RS reads solar elevation from that component's ")
            TEXT("transform, so the sun this driver aims would be invisible to the solver ")
            TEXT("(GetSolarElevationFactor returns 0) — add a directional UThermalObjectComponent to THIS ")
            TEXT("actor. The driver does NOT create one — see the header."),
            *GetNameSafe(GetOwner()));
    }
    else if (!bSunOwnedElsewhere && Source->GetOwner() != GetOwner())
    {
        UE_LOG(LogRsSunDriver, Error,
            TEXT("RsSunDriver on '%s': the registered directional UThermalObjectComponent lives on a DIFFERENT ")
            TEXT("actor ('%s'). RS reads THAT component's transform, not this one's, so driving this actor's ")
            TEXT("rotation changes the render but not the solve (the solve then uses a sun direction nothing drives). Put the ")
            TEXT("directional component on the light rig this driver is on."),
            *GetNameSafe(GetOwner()),
            *GetNameSafe(Source->GetOwner()));
    }

    // ---- mobility, the OTHER silent-wrong-sun trap ---------------------------
    // NOTE: USceneComponent::MoveComponentImpl REFUSES a move on a non-Movable
    // component in a game world — it emits a PIE message-log warning and returns
    // false, and SetWorldRotation discards that bool. A placed ADirectionalLight
    // defaults to STATIONARY, which is exactly what a placed rig will carry this driver on:
    // the editor preview would move (editor worlds are exempt) while PIE and cooked
    // silently do not, and RS reads the map's saved sun for the whole run. That is
    // the plausible-wrong class, so it is an Error at bind time, before any
    // capture has been taken against it.
    TArray<USceneComponent*> Driven;
    CollectDrivenComponents(Driven);
    for (const USceneComponent* Comp : Driven)
    {
        if (Comp->Mobility != EComponentMobility::Movable)
        {
            UE_LOG(LogRsSunDriver, Error,
                TEXT("RsSunDriver on '%s': driven component '%s' has Mobility=%d (2 = Movable). ")
                TEXT("A non-Movable component REFUSES rotation in a game world, so the sun will ")
                TEXT("hold the map's saved direction in PIE and in a cooked build while the editor ")
                TEXT("preview appears to work. Set it Movable."),
                *GetNameSafe(GetOwner()),
                *Comp->GetName(), (int32)Comp->Mobility.GetValue());
        }
    }

    const UDirectionalLightComponent* Light =
        GetOwner() ? GetOwner()->FindComponentByClass<UDirectionalLightComponent>() : nullptr;

    UE_LOG(LogRsSunDriver, Log,
        TEXT("RsSunDriver bound on '%s' (light='%s', thermal source='%s'): arc elev(h)=%.1f*sin(pi*(h-%.2f)/%.2f), ")
        TEXT("yaw(h)=%.2f + %.3f*(h-%.2f); clock now %.3f h"),
        *GetNameSafe(GetOwner()),
        Light ? *Light->GetName() : TEXT("(none)"),
        Source ? *Source->GetName() : TEXT("(none)"),
        MaxElevationDeg, SunriseHour, SunsetHour - SunriseHour,
        YawAtSolarNoonDeg, AzimuthDegPerHour, SolarNoonHour(),
        Subsys->GetTimeOfDayHours());

    // Aim once now: binding must not leave the rig a tick behind the clock it just
    // subscribed to — that one-tick window IS the defect this component fixes.
    ApplyHour(Subsys->GetTimeOfDayHours());
}

void URsSunDriverComponent::UnbindFromThermalClock()
{
    if (!TimeOfDayHandle.IsValid()) { return; }
    UWorld* World = GetWorld();
    if (UThermalWorldSubsystem* Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr)
    {
        Subsys->OnTimeOfDayChanged.Remove(TimeOfDayHandle);
    }
    TimeOfDayHandle.Reset();
}

void URsSunDriverComponent::BeginPlay()
{
    Super::BeginPlay();

    // The game-world tick is a guaranteed no-op (TickComponent early-returns on
    // IsGameWorld), so unregister it rather than paying for a registered tick function
    // every frame for the life of the world.
    PrimaryComponentTick.SetTickFunctionEnable(false);

    BindToThermalClock();

    // AFTER the bind, never before: the seed goes through SetTimeOfDayHours, whose
    // broadcast is what re-aims this rig. Seeding first would move the clock with nobody
    // listening, and the sun would sit at the map's saved hour until the next writer.
    SeedThermalClockFromPreviewHour();
}

void URsSunDriverComponent::SeedThermalClockFromPreviewHour()
{
    if (!bSeedThermalClockAtBeginPlay) { return; }

    // bEnabled: "disabled = the driver touches NOTHING" has to include the world's clock.
    // A disabled driver is not bound either, so a seed here would move the clock and leave
    // this rig pointing somewhere else entirely. SAY SO rather than doing it silently —
    // two settings that contradict each other look, from the details panel, exactly like
    // a seed that works. Latched: BeginPlay is not once per world (see below).
    if (!bEnabled)
    {
        if (!bLoggedDisabledSeedIgnored)
        {
            bLoggedDisabledSeedIgnored = true;
            UE_LOG(LogRsSunDriver, Warning,
                TEXT("[SunDriver] RsSunDriver on '%s': seed flag ignored: driver disabled. ")
                TEXT("bSeedThermalClockAtBeginPlay is set but bEnabled is false, so the clock keeps ")
                TEXT("the map's authored hour and this rig is not driven at all. Enable the driver, ")
                TEXT("or clear the seed flag."),
                *GetNameSafe(GetOwner()));
        }
        return;
    }

    UWorld* World = GetWorld();
    if (!World || !World->IsGameWorld())
    {
        // The editor preview moves the LIGHT, never the clock — see bPreviewInEditor's
        // note. An editor-tick seed would write a UPROPERTY the map then saves.
        return;
    }

    UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { return; }   // BindToThermalClock already warned about the missing subsystem

    // An outside owner of the time of day (ADR-0037) refuses every RS clock write, and the seed
    // is one. Asked BEFORE the claim, so a refused seed leaves no claim to hand back, and with
    // this driver named — "SetTimeOfDayHours refused" alone would not say which rig asked.
    if (Subsys->RefuseClockWriteIfOwned(*FString::Printf(
            TEXT("RsSunDriver on '%s': the BeginPlay seed of the clock to %.3f h (bSeedThermalClockAtBeginPlay)"),
            *GetNameSafe(GetOwner()), UThermalWorldSubsystem::WrapHours24(PreviewHour))))
    {
        return;   // nothing moved, so nothing is re-seeded
    }

    // A NaN or infinite PreviewHour has no hour to seed: SetTimeOfDayHours would refuse it, and the
    // claim, the "seeded" line and the level re-seed below would all describe a seed that did not
    // happen (testbed 2.1i review). Refused BEFORE the claim, so nothing is recorded.
    // Test: RealisticSensors.Thermal.SunDriver.NonFiniteSeedHourNotSeeded.
    if (!FMath::IsFinite(PreviewHour))
    {
        UE_LOG(LogRsSunDriver, Warning,
            TEXT("RsSunDriver on '%s': not seeding a non-finite PreviewHour (%f) into the thermal clock at BeginPlay; ")
            TEXT("the clock keeps %.3f h."),
            *GetNameSafe(GetOwner()), PreviewHour, Subsys->GetTimeOfDayHours());
        return;
    }

    // The hour the clock will actually hold: SetTimeOfDayHours wraps to [0,24), so a
    // Blueprint write of 30 lands on 6. Wrapped HERE too so the log says what happened.
    const float SeedHour = UThermalWorldSubsystem::WrapHours24(PreviewHour);

    switch (Subsys->TryClaimClockSeed(this))
    {
    case EThermalClockSeedResult::RefusedOtherSeeder:
    {
        // Refuse rather than merge: with two seeders the surviving hour would be actor
        // initialisation order, i.e. a silent choice between two plausible hours.
        const UActorComponent* First = Subsys->ClockSeededBy.Get();
        UE_LOG(LogRsSunDriver, Error,
            TEXT("RsSunDriver on '%s': bSeedThermalClockAtBeginPlay is set, but the thermal clock ")
            TEXT("was already seeded by the driver on '%s'. REFUSING to seed — two seeders would ")
            TEXT("make the surviving hour depend on actor initialisation order. The clock keeps ")
            TEXT("%.3f h; this driver wanted %.3f h. Clear the flag on one of the two rigs."),
            *GetNameSafe(GetOwner()),
            *GetNameSafe(First ? First->GetOwner() : nullptr),
            Subsys->GetTimeOfDayHours(), SeedHour);
        return;
    }

    case EThermalClockSeedResult::RefusedAlreadyWritten:
        // NOT an Error: nothing is misconfigured, this rig simply arrived after the hour
        // was chosen — a streamed sublevel's AddToWorld re-BeginPlays the SAME driver, a
        // cell reload builds a new one, and the harness sets the hour by RPC well before
        // either. Seeding now would drag the clock back to PreviewHour while every level
        // already cold-started at the real hour keeps that hour's T_eq: the clock is
        // frozen, so dt is 0 in AdvanceLevels and nothing would ever correct it.
        // A seed is a START hour, not a writer.
        //
        // Latched, like the disabled-driver Warning: this is the STREAMING case by
        // construction, so a cell that cycles in and out would log it on every AddToWorld
        // — the same true statement, once per pass, drowning the log it belongs in.
        if (!bLoggedSeedAfterRuntimeWrite)
        {
            bLoggedSeedAfterRuntimeWrite = true;
            UE_LOG(LogRsSunDriver, Warning,
                TEXT("[SunDriver] RsSunDriver on '%s': bSeedThermalClockAtBeginPlay is set, but the thermal clock ")
                TEXT("has already been written at runtime and now reads %.3f h. NOT seeding %.3f h — a ")
                TEXT("seed is a start hour, not a runtime writer, and levels cold-started against the ")
                TEXT("current hour would be left holding it. Use set_time_of_day / ")
                TEXT("rs.Thermal.SetTimeOfDay to move the clock after BeginPlay. (Reported once ")
                TEXT("per driver — a cycling streamed cell re-runs BeginPlay on this same one.)"),
                *GetNameSafe(GetOwner()),
                Subsys->GetTimeOfDayHours(), SeedHour);
        }
        return;

    case EThermalClockSeedResult::Granted:
        break;
    }

    // Read BEFORE the write: whether the seed is actually moving the clock decides whether
    // the levels need re-seeding at all.
    const float PreSeedHour = Subsys->GetTimeOfDayHours();
    const bool bHourChanged = !FMath::IsNearlyEqual(SeedHour, PreSeedHour, 1e-4f);

    // THE public runtime writer, so the sun re-aims in this same call and every listener
    // sees the move. Called even when the hour is unchanged: the WRITE is what records
    // bClockWrittenAtRuntime, and a seed that skipped it would leave the clock looking
    // unchosen to the next rig that streams in.
    Subsys->SetTimeOfDayHours(SeedHour);   // cannot refuse: the owner and non-finite tests above came first

    UE_LOG(LogRsSunDriver, Log,
        TEXT("RsSunDriver on '%s': seeded the thermal clock to %.3f h at BeginPlay (was %.3f h). ")
        TEXT("The RATE is untouched — a map that starts frozen stays frozen."),
        *GetNameSafe(GetOwner()),
        SeedHour, PreSeedHour);

    // ...and then re-seed the levels that already exist. BeginPlay ordering is not ours to
    // choose: a thermal sensor can be initialized inside another actor's BeginPlay — a
    // USensorController starts its session there (bAutoStart) and initializes its sensors, and a
    // sensor that registers with a session already running is initialized as it joins
    // (FSensorCaptureDriver::AddSensor) — and when that BeginPlay runs BEFORE this rig's, every
    // level is already cold-started at the map's authored hour (the cold-start deferral defers a
    // level's cold start to InitializeSensor's scope exit, which is still inside that earlier
    // BeginPlay, not "later than this one"). Under a frozen clock dt is 0 in AdvanceLevels, so those levels would
    // hold the pre-seed T_eq for the whole run while the sun rode the seeded hour:
    // plausible-wrong output. Pins are kept, exactly as rs.Thermal.ColdStartLevels does —
    // declared state is not a transient.
    //
    // ...but ONLY when the hour actually moved. A seed that changes nothing must move
    // nothing — the registry is world state and a redundant write to it is a lie about
    // when it was last decided.
    //
    // This guard was born stronger than that: before the path-free seed the cold start was NOT idempotent
    // (ComputeEquilibrium_C linearises h_r = 4·ε·σ·T_m³ about the level's CURRENT
    // temperature and both seed sites evaluated it ONCE, so re-seeding at the SAME hour
    // shifted every released level — measured 2026-09-09: 3.383 -> 2.893 °C on a second
    // pass). The seed now iterates to a path-free fixed point, so a redundant re-seed would
    // be harmless. Keeping the guard anyway: it is cheaper than N level solves and it is the
    // honest statement about what this call means.
    const int32 ReSeeded = bHourChanged ? Subsys->ColdStartLevels() : 0;
    if (ReSeeded > 0)
    {
        UE_LOG(LogRsSunDriver, Log,
            TEXT("RsSunDriver on '%s': cold-started %d released thermal level(s) at the seeded ")
            TEXT("%.3f h — they had been seeded against the pre-seed hour and a frozen clock ")
            TEXT("would never have moved them (pinned levels kept their pins)."),
            *GetNameSafe(GetOwner()), ReSeeded, SeedHour);
    }
}

void URsSunDriverComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    UnbindFromThermalClock();
    Super::EndPlay(EndPlayReason);
}

void URsSunDriverComponent::TickComponent(float DeltaTime, ELevelTick TickType,
                                          FActorComponentTickFunction* ThisTickFunction)
{
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

    if (!bEnabled) { return; }
    UWorld* World = GetWorld();
    if (!World || World->IsGameWorld()) { return; }

    // EDITOR PREVIEW ONLY. In a game world the delegate is the whole path: a tick that
    // also applied the hour would converge one tick after ANY writer that bypassed
    // SetTimeOfDayHours, hiding the bypass instead of leaving it visible. The one-tick
    // stale-sun window is the defect this component exists to close, so nothing may
    // quietly paper over it.
    //
    // NOTE (for whoever places this driver in a map): this tick rewrites the driven components' rotation
    // EVERY editor frame. Two consequences, both by design and neither obvious: the
    // viewport gizmo cannot hold a manually dragged sun — it snaps straight back to the
    // arc — and saving the map persists the driver's output as the components' authored
    // rotation. To hand-author a sun direction, uncheck bEnabled first (disabled = the
    // driver touches nothing), set PreviewHour to the hour you want, or set the arc
    // parameters instead of dragging.
    if (bPreviewInEditor)
    {
        // The PREVIEW hour, wrapped exactly as SetTimeOfDayHours wraps it, so a Blueprint
        // write of 30 previews the 06:00 arc the seed would actually land on rather than an
        // hour the clock can never hold. (The ClampMin/ClampMax metadata only binds the
        // details panel.) This branch deliberately does not consult the subsystem at all:
        // an editor world's clock is never written (nothing calls SetTimeOfDayHours there),
        // so reading it can only ever return the authored TimeOfDay_Hours — the pinned noon
        // this flag exists to escape.
        //
        // NOTE: "non-game world" is EVERY non-game world, not just the level-editor
        // viewport — EditorPreview worlds included, i.e. the Blueprint editor's viewport and
        // asset-thumbnail scenes, and worlds with no UThermalWorldSubsystem at all (this
        // branch needs none). That is deliberate and harmless: those actors are transient
        // copies, so aiming their light at PreviewHour affects a preview image and nothing
        // that is ever saved or captured. It also means a BP-authored rig LOOKS in its own
        // editor the way it will look placed, which is the point of the flag.
        ApplyHour(UThermalWorldSubsystem::WrapHours24(PreviewHour));
        return;
    }

    UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { return; }   // no subsystem in this preview world — leave the saved rotation alone
    ApplyHour(Subsys->GetTimeOfDayHours());
}
