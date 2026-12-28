// LandscapeGrassControl.cpp — see the header and RS ADR-0036.
//
// Ref: UE 5.8.2 (CL 56702186) engine source, the behaviour this relies on (5.9.0: the same code, up to 23 lines
// further down in LandscapeGrass.cpp):
//   Landscape/Private/LandscapeSubsystem.cpp  ~727-752  the grass tick's cameras = streaming views
//                                             ~895-901  tick → Proxy->UpdateGrass(Cameras), amortised
//   Engine/Private/UnrealClient.cpp           ~1771-1780 only a drawn VIEWPORT registers a view origin
//   Landscape/Private/LandscapeGrass.cpp      ~2856  UpdateGrass; ~3009 must-have = GuardBandMultiplier
//                                             x EndCull x CullScale; ~3116 create inside it, touch
//                                             (keep) inside GuardBandDiscardMultiplier x EndCull
//                                             ~3129  per-frame creation caps (skipped by bForceSync)
//                                             ~3153  instances seeded per (component, subsection, variety)
//                                             ~3290  trim: untouched for MinFramesToKeepGrass frames AND
//                                                    MinTimeToKeepGrass seconds (wall clock)
//                                             ~3350  one discard per frame (all of them with bForceSync)
//                                             ~3369/3399  bForceSync waits every task and recreates the
//                                                    render state, so the grass is drawable on return
//                                             ~2666  FlushGrassComponents(…, bFlushGrassMaps): must be
//                                                    false — a game world without runtime grass-map
//                                                    generation never rebuilds the maps
//                                             ~989   grass.TickInterval is clamped to 1..60: the tick
//                                                    cannot be switched off, only starved
// The freeze semantics are pinned by RealisticSensors.LandscapeGrass.EngineFreeze: it fails on any engine
// Major.Minor.Patch not on its re-verified list. Re-verified on 5.9.0 (2026-12-28).

#include "Control/LandscapeGrassControl.h"

#include "Core/LogCategories.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Landscape.h"
#include "LandscapeProxy.h"
#include "LandscapeComponent.h"
#include "LandscapeGrassType.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"

static TAutoConsoleVariable<int32> CVarRsLandscapeGrassDefault(
    TEXT("rs.Capture.LandscapeGrass"), 0,
    TEXT("The landscape_grass mode start_recording uses when the request does not name one (RS ADR-0036): ")
    TEXT("0 = engine (default), 1 = deterministic."),
    ECVF_Default);

// A diagnostic: what landscape grass is resident right now, in the world the command runs in. The
// frame metadata says what a CAPTURE drew; this answers between captures (a viewport's own grass).
static FAutoConsoleCommandWithWorld CmdRsLandscapeGrassDescribe(
    TEXT("rs.LandscapeGrass.Describe"),
    TEXT("Log the landscape grass resident in this world: components, instances, set hash (RS ADR-0036)."),
    FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
    {
        const FRSLandscapeGrassFrame F = FRSLandscapeGrassControl::Describe(World);
        UE_LOG(LogRealisticSensors, Display,
            TEXT("LandscapeGrass: resident present=%d components=%d instances=%lld set_hash=%016llx (world %s)"),
            F.bPresent ? 1 : 0, F.Components, F.Instances, F.SetHash, World ? *World->GetName() : TEXT("?"));
    }));

namespace
{
    // ONE process-wide holder: the grass cvars are process state, so two worlds (PIE + editor, two
    // PIE clients) must never both hold them — the second would save the first's held values as the
    // "originals" and a stop in the wrong order would leave the process frozen.
    FRSLandscapeGrassControl* GHolder = nullptr;
    FString GHolderWorld;

    // The FOUR cvars deterministic mode holds for its session. Between RS's own builds:
    //   GuardBandMultiplier        < 0  every must-have distance is negative → the engine creates nothing
    //   GuardBandDiscardMultiplier < 0  every discard distance is negative → the engine TOUCHES nothing
    //                                   (a touch would re-date a component to the engine's frame, and
    //                                   RS's trim keeps whatever was touched in the current frame)
    //   MinTimeToKeepGrass       ~ ∞    the trim's time condition (ANDed with frames) never holds →
    //                                   the engine discards nothing
    //   MinFramesToKeepGrass            as found
    // During RS's build: the create band as found, the discard band collapsed onto it, keep-alive 0.
    const TCHAR* const CVarCreateBand  = TEXT("grass.GuardBandMultiplier");
    const TCHAR* const CVarDiscardBand = TEXT("grass.GuardBandDiscardMultiplier");
    const TCHAR* const CVarKeepTime    = TEXT("grass.MinTimeToKeepGrass");
    const TCHAR* const CVarKeepFrames  = TEXT("grass.MinFramesToKeepGrass");
    const TCHAR* const HeldCVars[] = { CVarCreateBand, CVarDiscardBand, CVarKeepTime, CVarKeepFrames };

    float FindFloat(const TCHAR* Name, float Fallback)
    {
        IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(Name);
        return V ? V->GetFloat() : Fallback;
    }

    uint64 SplitMix(const FString& Id)
    {
        // splitmix64's finalizer over the name's CRC — the mixer ThermalRenderSet.h uses.
        uint64 z = uint64(FCrc::StrCrc32(*Id)) + 0x9E3779B97F4A7C15ULL;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
}

const TCHAR* FRSLandscapeGrassControl::EffectiveName(EEffective E)
{
    switch (E)
    {
        case EEffective::Engine:        return TEXT("engine");
        case EEffective::Deterministic: return TEXT("deterministic");
        default:                        return TEXT("none");
    }
}

const TCHAR* FRSLandscapeGrassControl::ModeName(ERSLandscapeGrassMode Mode)
{
    return Mode == ERSLandscapeGrassMode::Deterministic ? TEXT("deterministic") : TEXT("engine");
}

ERSLandscapeGrassMode FRSLandscapeGrassControl::DefaultMode()
{
    return CVarRsLandscapeGrassDefault.GetValueOnGameThread() == 1 ? ERSLandscapeGrassMode::Deterministic
                                                                   : ERSLandscapeGrassMode::Engine;
}

bool FRSLandscapeGrassControl::ParseMode(const FString& Wire, ERSLandscapeGrassMode& Out)
{
    // The schema's enum spellings, matched IGNORING CASE as the params check matches them
    // (RsJsonSchema.cpp EnumMatches, ADR-0044): a value the check accepts is the one this reads, never
    // a refusal after it ("Deterministic" passed the check and was then refused here, testbed 2.1d T2b).
    // Test: RealisticSensors.LandscapeGrass.ApiParamAndEcho.
    if (Wire.Equals(TEXT("engine"), ESearchCase::IgnoreCase))        { Out = ERSLandscapeGrassMode::Engine;        return true; }
    if (Wire.Equals(TEXT("deterministic"), ESearchCase::IgnoreCase)) { Out = ERSLandscapeGrassMode::Deterministic; return true; }
    return false;
}

bool FRSLandscapeGrassControl::WorldHasLandscapeGrass(const UWorld* World)
{
    if (!World) { return false; }
    for (TActorIterator<ALandscapeProxy> It(const_cast<UWorld*>(World)); It; ++It)
    {
        const ALandscapeProxy* P = *It;
        if (!IsValid(P)) { continue; }
        const ALandscape* L = P->GetLandscapeActor();
        if (L && !L->GetGrassEnabled()) { continue; }
        for (const ULandscapeComponent* C : P->LandscapeComponents)
        {
            if (C && C->GetNamedGrassTypes().Num() > 0) { return true; }
        }
    }
    return false;
}

bool FRSLandscapeGrassControl::CanOwnGrass(FString& OutWhy)
{
    OutWhy.Reset();
    for (const TCHAR* Name : HeldCVars)
    {
        IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(Name);
        if (!V)
        {
            OutWhy = FString::Printf(TEXT("the engine has no cvar %s (the grass system changed; ADR-0036)"), Name);
            return false;
        }
        // Only SetByTemp (0x0F) and SetByConsole (0x10) outrank SetByCode (0x0E); an ini, a device
        // profile or the command line (all below Code) cannot refuse RS's write.
        const uint32 SetBy = uint32(V->GetFlags()) & uint32(ECVF_SetByMask);
        if (SetBy > uint32(ECVF_SetByCode))
        {
            OutWhy = FString::Printf(
                TEXT("%s was set at a priority above SetByCode (%s, value %s): RS could not hold it, and "
                     "deterministic landscape grass would run half frozen. Unset it or record with "
                     "landscape_grass=engine (ADR-0036)"),
                Name, GetConsoleVariableSetByName(EConsoleVariableFlags(SetBy)), *V->GetString());
            return false;
        }
    }
    return true;
}

bool FRSLandscapeGrassControl::CanBegin(const UWorld* World, FString& OutWhy)
{
    OutWhy.Reset();
    if (!WorldHasLandscapeGrass(World)) { return true; }   // nothing to own: a strict no-op
    if (GHolder && GHolder->World.Get() != World)
    {
        OutWhy = FString::Printf(TEXT("another world (%s) already holds the process's landscape-grass cvars; "
                                      "one deterministic session per process (ADR-0036)"), *GHolderWorld);
        return false;
    }
    return CanOwnGrass(OutWhy);
}

FRSLandscapeGrassControl::~FRSLandscapeGrassControl()
{
    EndSession();   // a world torn down mid-session never leaves the process frozen
}

namespace
{
    /** Whether V reads Value (as a number, to Write's tolerance): what a write of Value that landed reads. */
    bool ReadsValue(const IConsoleVariable& V, const FString& Value)
    {
        const float Want = FCString::Atof(*Value);
        return FMath::IsNearlyEqual(V.GetFloat(), Want, 1.0e-3f * FMath::Max(1.0f, FMath::Abs(Want)));
    }
}

bool FRSLandscapeGrassControl::Write(const TCHAR* Name, const FString& Value, FString* OutError)
{
    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(Name);
    if (!V)
    {
        if (OutError) { *OutError = FString::Printf(TEXT("no cvar %s"), Name); }
        return false;
    }
    if (!Held.ContainsByPredicate([Name](const FHeld& H) { return H.Name == Name; }))
    {
        Held.Add({ Name, V->GetString(), uint32(V->GetFlags()) & uint32(ECVF_SetByMask) });
    }
    V->Set(*Value, ECVF_SetByCode);
    // A refused write (a higher SetBy priority got there first) leaves the old value: read it back.
    if (!ReadsValue(*V, Value))
    {
        if (OutError)
        {
            *OutError = FString::Printf(TEXT("the write %s=%s was refused (it reads %s; set by %s)"), Name, *Value,
                *V->GetString(), GetConsoleVariableSetByName(EConsoleVariableFlags(uint32(V->GetFlags()) & uint32(ECVF_SetByMask))));
        }
        return false;
    }
    return true;
}

bool FRSLandscapeGrassControl::Write(const TCHAR* Name, float Value, FString* OutError)
{
    return Write(Name, FString::SanitizeFloat(Value), OutError);
}

bool FRSLandscapeGrassControl::HoldFrozen(FString* OutError)
{
    return Write(CVarCreateBand, FrozenCreateBand, OutError)
        && Write(CVarDiscardBand, FrozenCreateBand, OutError)
        && Write(CVarKeepTime, FrozenKeepAliveS, OutError)
        && Write(CVarKeepFrames, KeepFrames, OutError);
}

bool FRSLandscapeGrassControl::HoldIsIntact() const
{
    // What HoldFrozen writes, read back without writing: each cvar at its held value, set at SetByCode.
    auto Holds = [](const TCHAR* Name, const FString& Value)
    {
        const IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(Name);
        return V && (uint32(V->GetFlags()) & uint32(ECVF_SetByMask)) == uint32(ECVF_SetByCode) && ReadsValue(*V, Value);
    };
    return Holds(CVarCreateBand, FString::SanitizeFloat(FrozenCreateBand))
        && Holds(CVarDiscardBand, FString::SanitizeFloat(FrozenCreateBand))
        && Holds(CVarKeepTime, FString::SanitizeFloat(FrozenKeepAliveS))
        && Holds(CVarKeepFrames, KeepFrames);
}

void FRSLandscapeGrassControl::Restore()
{
    // The ORIGINAL value AND priority. RS wrote at SetByCode; unsetting that level lets the cvar's
    // history fall back to what was there before (constructor, ini, device profile …) with its own
    // SetBy. Only a cvar that was itself last set at SetByCode is written back instead (unsetting
    // would drop that owner's value too). Read back; any residue is loud.
    for (int32 i = Held.Num() - 1; i >= 0; --i)
    {
        const FHeld& H = Held[i];
        IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(*H.Name);
        if (!V) { continue; }
        if (H.SetBy == uint32(ECVF_SetByCode)) { V->Set(*H.Value, ECVF_SetByCode); }
        else                                   { V->Unset(ECVF_SetByCode); }
        const uint32 NowSetBy = uint32(V->GetFlags()) & uint32(ECVF_SetByMask);
        if (V->GetString() != H.Value || NowSetBy != H.SetBy)
        {
            V->Set(*H.Value, ECVF_SetByCode);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("LandscapeGrass: %s could not be returned to its original priority (%s); its value %s is "
                     "restored at SetByCode instead (ADR-0036)"),
                *H.Name, GetConsoleVariableSetByName(EConsoleVariableFlags(H.SetBy)), *H.Value);
        }
    }
    Held.Reset();
    if (GHolder == this) { GHolder = nullptr; GHolderWorld.Reset(); }
}

bool FRSLandscapeGrassControl::BeginSession(UWorld* InWorld, ERSLandscapeGrassMode Requested, FString& OutError,
                                            FRSLandscapeGrassControl* Running)
{
    EndSession();
    OutError.Reset();
    World = InWorld;
    LastBuildFrame = MAX_uint64;
    LastBuildMs = 0.0;
    bLastBuildFlushed = false;
    bHoldErrorLogged = false;
    bNoCameraWarned = false;
    if (Running == this) { Running = nullptr; }   // ended just above: nothing to take over
    // The member seed is once per WORLD, and the control it was done by is this world's previous one.
    if (Running) { bMemberSeedDone = Running->bMemberSeedDone; }

    if (!WorldHasLandscapeGrass(InWorld))
    {
        // Nothing to own: both requests behave identically, and the record says so (strict no-op).
        Effective = EEffective::None;
        return true;
    }
    if (Requested == ERSLandscapeGrassMode::Engine)
    {
        Effective = EEffective::Engine;
        return true;
    }

    if (!CanBegin(InWorld, OutError)) { Effective = EEffective::None; return false; }

    // A running session that holds the cvars hands its hold over unbroken (testbed 2.1i): with it come
    // the ORIGINALS it saved and the bands it found, which the cvars no longer show (they read the
    // frozen values). Its own stop then has nothing to restore. An INTACT hold is taken as it is, with
    // no write, so the running session is untouched (a write can reach a cvar sink). A hold that is
    // no longer intact is re-held below, every write verified; refused, the hold goes back to the
    // running control, which keeps holding (testbed 2.1i review).
    const bool bTakeOver = Running && Running->Held.Num() > 0;
    if (bTakeOver)
    {
        Held = MoveTemp(Running->Held);
        Running->Held.Reset();
        CreateBand = Running->CreateBand;
        KeepFrames = Running->KeepFrames;
    }
    else
    {
        CreateBand  = FindFloat(CVarCreateBand, 1.3f);
        if (IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(CVarKeepFrames)) { KeepFrames = V->GetString(); }
    }

    GHolder = this;
    GHolderWorld = InWorld ? InWorld->GetName() : TEXT("?");
    FString WriteError;
    if (!(bTakeOver && HoldIsIntact()) && !HoldFrozen(&WriteError))
    {
        // Tests: RealisticSensors.LandscapeGrass.RefusedHandoverKeepsHold (taken over), and
        // .RefusedHoldKeepsRunningSession (not).
        if (bTakeOver)
        {
            Running->Held = MoveTemp(Held);
            Held.Reset();
            GHolder = Running;
            Effective = EEffective::None;
            OutError = FString::Printf(TEXT("deterministic landscape grass refused: %s; the running session keeps "
                                            "its hold (ADR-0036)"), *WriteError);
            return false;
        }
        Restore();
        Effective = EEffective::None;
        OutError = FString::Printf(TEXT("deterministic landscape grass refused: %s; nothing is held (ADR-0036)"), *WriteError);
        return false;
    }
    Effective = EEffective::Deterministic;
    UE_LOG(LogRealisticSensors, Log,
        TEXT("LandscapeGrass: deterministic — the engine's grass tick is held (create and discard bands -> %g, "
             "keep-alive -> %g s); RS builds grass around the session's camera sensors before every capture (ADR-0036)"),
        FrozenCreateBand, FrozenKeepAliveS);
    return true;
}

void FRSLandscapeGrassControl::EndSession()
{
    if (Held.Num() > 0)
    {
        Restore();
        UE_LOG(LogRealisticSensors, Log, TEXT("LandscapeGrass: session ended — the engine owns landscape grass again"));
    }
    if (GHolder == this) { GHolder = nullptr; GHolderWorld.Reset(); }
    Effective = EEffective::None;
}

void FRSLandscapeGrassControl::AddFrameMetadata(const FRSLandscapeGrassFrame& Frame, FSensorMetadataBuilder& Builder)
{
    if (!Frame.bPresent) { return; }
    TSharedPtr<FJsonObject> G = MakeShared<FJsonObject>();
    // A string: a uint64 does not survive a JSON double (the render_set_hash convention).
    G->SetStringField(TEXT("set_hash"), FString::Printf(TEXT("%016llx"), Frame.SetHash));
    G->SetNumberField(TEXT("components"), Frame.Components);
    G->SetNumberField(TEXT("instances"), static_cast<double>(Frame.Instances));
    // Deterministic frames only: whether RS's hold was intact for THIS capture. false = a grass cvar
    // was changed at a higher priority mid-session; the frame is NOT deterministic.
    if (Frame.bOwned) { G->SetBoolField(TEXT("held"), Frame.bHeld); }
    Builder.AddCustomObject(TEXT("landscape_grass"), G);
}

FRSLandscapeGrassFrame FRSLandscapeGrassControl::Describe(const UWorld* InWorld)
{
    FRSLandscapeGrassFrame F;
    F.bPresent = WorldHasLandscapeGrass(InWorld);
    if (!F.bPresent) { return F; }
    for (TActorIterator<ALandscapeProxy> It(const_cast<UWorld*>(InWorld)); It; ++It)
    {
        const ALandscapeProxy* P = *It;
        if (!IsValid(P)) { continue; }
        for (const TObjectPtr<UHierarchicalInstancedStaticMeshComponent>& C : P->FoliageComponents)
        {
            if (!C) { continue; }
            ++F.Components;
            F.Instances += C->GetNumRenderInstances();
        }
        // Proxy-qualified: two proxies can hold components of one name.
        for (const FCachedLandscapeFoliage::FGrassComp& G : P->FoliageCache.CachedGrassComps)
        {
            const ULandscapeComponent* LC = G.Key.BasedOn.Get();
            F.SetHash += SplitMix(FString::Printf(TEXT("%s|%s|%s|%d|%d|%d"), *P->GetName(),
                LC ? *LC->GetName() : TEXT("?"), *G.Key.GrassName.ToString(),
                G.Key.SubsectionX, G.Key.SubsectionY, G.Key.VarietyIndex));
        }
    }
    return F;
}

void FRSLandscapeGrassControl::SeedMemberLevel(UWorld* InWorld, const TArray<FVector>& Cameras)
{
    // The thermal walk is world-wide (not view-culled), so ANY resident grass component mints the
    // landscape's grass MEMBER level (ADR-0027 2b). Unseeded, that happens at the first capture that
    // sees grass — a moment set by the route ORDER — and the thermal sweep would remove it whenever no
    // grass was resident and re-create it cold later (0.031 K at the demo route's f29).
    // So on the world's first owned capture (a session's warm-up frame, before any spin-up) grass is
    // built around ONE landscape component — the one FARTHEST from every camera, on one proxy — and
    // the next build trims it; it is part of that first frame's grass record. ThermalSensor keeps a
    // landscape's member levels while grass is owned (UThermalSensor::SweepMemberMIDs).
    if (bMemberSeedDone) { return; }
    bMemberSeedDone = true;
    const float CullScale = FindFloat(TEXT("grass.CullDistanceScale"), 1.0f);
    ALandscapeProxy* Best = nullptr;
    const ULandscapeComponent* BestComp = nullptr;
    double BestSq = -1.0;
    for (TActorIterator<ALandscapeProxy> It(InWorld); It; ++It)
    {
        if (!IsValid(*It)) { continue; }
        for (ULandscapeComponent* LC : It->LandscapeComponents)
        {
            if (!LC || LC->GetNamedGrassTypes().Num() == 0) { continue; }
            double MinSq = TNumericLimits<double>::Max();
            for (const FVector& Cam : Cameras) { MinSq = FMath::Min(MinSq, FVector::DistSquared(LC->Bounds.Origin, Cam)); }
            if (MinSq > BestSq) { BestSq = MinSq; BestComp = LC; Best = *It; }
        }
    }
    if (!Best) { return; }

    // It must be DRAWN by nobody: every instance it builds lies within the create band of the component
    // (radius + must-have), and a camera draws instances up to the end cull distance. Refuse otherwise.
    float MaxEndCull = 0.0f;
    for (const TPair<FName, TObjectPtr<ULandscapeGrassType>>& GT : BestComp->GetNamedGrassTypes())
    {
        if (!GT.Value) { continue; }
        for (const FGrassVariety& V : GT.Value->GrassVarieties) { MaxEndCull = FMath::Max(MaxEndCull, float(V.GetEndCullDistance())); }
    }
    const double Reach = BestComp->Bounds.SphereRadius + double(MaxEndCull) * CullScale * (double(CreateBand) + 1.0);
    const double Nearest = FMath::Sqrt(BestSq);
    if (Nearest <= Reach)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("LandscapeGrass: no member-level seed — the landscape component farthest from the sensors is %.0f m away, "
                 "inside the %.0f m a seed's grass could be seen from; the grass member level will be minted at the first "
                 "capture that sees grass instead (ADR-0036)"), Nearest / 100.0, Reach / 100.0);
        return;
    }
    Best->UpdateGrass({ BestComp->Bounds.Origin }, /*bForceSync=*/true);
    UE_LOG(LogRealisticSensors, Log,
        TEXT("LandscapeGrass: member-level seed built around %s, %.0f m from the nearest sensor (> %.0f m reach)"),
        *BestComp->GetName(), Nearest / 100.0, Reach / 100.0);
}

FRSLandscapeGrassFrame FRSLandscapeGrassControl::PrepareCapture(UWorld* InWorld, const TArray<FVector>& Cameras)
{
    LastBuildMs = 0.0;
    bLastBuildFlushed = false;
    if (!InWorld || Effective == EEffective::None) { return FRSLandscapeGrassFrame(); }
    if (Effective == EEffective::Engine) { return Describe(InWorld); }

    const double T0 = FPlatformTime::Seconds();
    FString WriteError;
    bool bHeld = true;

    if (Cameras.Num() == 0)
    {
        // NO camera sensor in the session. UpdateGrass reads an empty camera list as distance 0 to
        // EVERYTHING and disables the per-instance cull (LandscapeGrass.cpp ~3222): the whole landscape
        // would be built and drawn at any distance. Nothing sees it, so nothing is built.
        if (!bNoCameraWarned)
        {
            bNoCameraWarned = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("LandscapeGrass: a deterministic capture with no camera sensor in the world session — no grass is "
                     "resident for it (ADR-0036)"));
        }
        for (TActorIterator<ALandscapeProxy> It(InWorld); It; ++It)
        {
            if (IsValid(*It)) { It->FlushGrassComponents(nullptr, /*bFlushGrassMaps=*/false); }
        }
        bHeld = HoldFrozen(&WriteError);
    }
    else
    {
        // The kept/stale split below reads LastUsedFrameNumber, so it needs the previous build on an
        // EARLIER engine frame; a second capture in the same frame flushes and rebuilds instead (the
        // same set, by construction — RealisticSensors.LandscapeGrass.SameFrameFallback).
        const bool bSameFrame = (uint64(GFrameNumber) == LastBuildFrame);
        bLastBuildFlushed = bSameFrame;

        // For THIS call: create band as found; discard band = create band (only the create band is
        // touched); keep-alive 0 frames / 0 s (every untouched subsection is stale and, with bForceSync,
        // destroyed in this call).
        bHeld = Write(CVarCreateBand, CreateBand, &WriteError)
             && Write(CVarDiscardBand, CreateBand, &WriteError)
             && Write(CVarKeepTime, 0.0f, &WriteError)
             && Write(CVarKeepFrames, TEXT("0"), &WriteError);
        for (TActorIterator<ALandscapeProxy> It(InWorld); It; ++It)
        {
            if (!IsValid(*It)) { continue; }
            if (bSameFrame) { It->FlushGrassComponents(nullptr, /*bFlushGrassMaps=*/false); }
            It->UpdateGrass(Cameras, /*bForceSync=*/true);
        }
        SeedMemberLevel(InWorld, Cameras);
        bHeld = HoldFrozen(bHeld ? &WriteError : nullptr) && bHeld;
    }
    if (!bHeld && !bHoldErrorLogged)
    {
        bHoldErrorLogged = true;
        UE_LOG(LogRealisticSensors, Error,
            TEXT("LandscapeGrass: the deterministic hold FAILED mid-session (%s) — frames record held=false and are NOT "
                 "deterministic (ADR-0036)"), *WriteError);
    }
    LastBuildFrame = uint64(GFrameNumber);
    LastBuildMs = (FPlatformTime::Seconds() - T0) * 1000.0;
    FRSLandscapeGrassFrame F = Describe(InWorld);
    F.bOwned = true;
    F.bHeld = bHeld;
    return F;
}
