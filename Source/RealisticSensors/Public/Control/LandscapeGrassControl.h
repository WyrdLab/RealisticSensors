// LandscapeGrassControl.h — RS owns the landscape's engine-spawned grass while a world recording
// session captures in `landscape_grass = deterministic` (RS ADR-0036).
//
// WHY. The engine builds landscape grass near the cameras the STREAMING MANAGER knows of — the game
// viewport, never RS's SceneCaptures — amortised over frames, and discards it by distance AND
// wall-clock time. What a capture's ground showed therefore depended on where the viewport had been
// a few frames earlier (up to 8.5 K by day; day/night pairs mismatched).
//
// HOW (ADR-0036 has the engine file:line). For the session, four grass cvars are held so the
// engine's own grass tick can neither create, touch nor discard; before every world capture RS calls
// ALandscapeProxy::UpdateGrass(camera-sensor positions, bForceSync) with the discard band collapsed onto
// the create band and the keep-alive timers at zero, so exactly the grass subsections inside the
// create band of some sensor are resident — created or kept, never anything else. A kept subsection
// is the one a rebuild would make: instances are seeded per (component, subsection, variety).
#pragma once

#include "CoreMinimal.h"
#include "Core/LandscapeGrassTypes.h"
#include "UObject/WeakObjectPtr.h"

class UWorld;
class FSensorMetadataBuilder;

class REALISTICSENSORS_API FRSLandscapeGrassControl
{
public:
    /** The value recorded per session: "engine", "deterministic", or "none" — the world has no
     *  landscape grass, so there is nothing to own and either request behaves identically. */
    enum class EEffective : uint8 { None, Engine, Deterministic };
    /** The recorded spelling of an EEffective.
     *  @param E  The value.
     *  @return "engine", "deterministic", or "none" (for None and any other value). */
    static const TCHAR* EffectiveName(EEffective E);
    /** Read a requested mode from its wire spelling (the schema's enum, start_recording's
     *  `landscape_grass`), matched ignoring case.
     *  @param Wire  "engine" or "deterministic", any case.
     *  @param Out   Set to the mode when true is returned; untouched otherwise.
     *  @return True when Wire names a mode. */
    static bool ParseMode(const FString& Wire, ERSLandscapeGrassMode& Out);
    /** The wire spelling of a requested mode.
     *  @param Mode  The mode.
     *  @return "deterministic" for Deterministic, "engine" otherwise. */
    static const TCHAR* ModeName(ERSLandscapeGrassMode Mode);
    /** The mode start_recording uses when the request names none: cvar rs.Capture.LandscapeGrass.
     *  @return Deterministic when the cvar is 1, Engine for any other value. */
    static ERSLandscapeGrassMode DefaultMode();

    /** True when a landscape component in the world carries a grass type (and grass is enabled).
     *  @param World  The world; null has none.
     *  @return True when a valid landscape proxy holds a component with a grass type, unless the
     *          proxy's landscape actor has grass disabled (a proxy with no landscape actor
     *          counts). */
    static bool WorldHasLandscapeGrass(const UWorld* World);

    /** Deterministic mode must be able to write the grass cvars it holds. A cvar last set at a
     *  priority above SetByCode — only SetByTemp and SetByConsole outrank it (an ini, a device profile
     *  and the command line are all below) — would REFUSE the write and leave the engine half frozen,
     *  so that is refused up front. Empty OutWhy = can own.
     *  @param OutWhy  Emptied, then set to the reason when false is returned.
     *  @return False when a held grass cvar is missing from the engine or was set above
     *          SetByCode; true otherwise. */
    static bool CanOwnGrass(FString& OutWhy);

    /** Can a deterministic session begin in this world? CanOwnGrass, and no OTHER world holds the
     *  process's grass cvars (one holder per process). A world without landscape grass always can.
     *  @param World   The world the session would run in.
     *  @param OutWhy  Emptied, then set to the reason when false is returned.
     *  @return True when it can begin. */
    static bool CanBegin(const UWorld* World, FString& OutWhy);

    FRSLandscapeGrassControl() = default;
    /** Ends any session: a world torn down while holding never leaves the process frozen. */
    ~FRSLandscapeGrassControl();

    /** Start of a session. Deterministic on a world with landscape grass: checks CanBegin, holds
     *  the cvars and verifies every write landed (false + OutError, nothing held, on any refusal).
     *  Engine, or no landscape grass: holds nothing.
     *  Ends any session this object already holds first.
     *  @param World      The session's world.
     *  @param Requested  The requested mode.
     *  @param OutError   Emptied, then set to the reason when false is returned.
     *  @param Running    Optional: this world's control whose session is still running and is about
     *                    to be stopped (USensorWorldSubsystem::StartRecording begins the next
     *                    session's grass BEFORE it stops the running one, so a refusal stops nothing).
     *                    When it holds the cvars and Deterministic is asked, its hold is taken over
     *                    unbroken, with the originals it saved (an intact hold without a write), and
     *                    its EndSession then restores nothing; when Deterministic is refused it keeps
     *                    its hold, and OutError says so. Its once-per-world member seed is carried
     *                    over too.
     *  @return True when the session began (holding the cvars only for Deterministic on a world
     *          with landscape grass); false when Deterministic was refused. */
    bool BeginSession(UWorld* World, ERSLandscapeGrassMode Requested, FString& OutError,
                      FRSLandscapeGrassControl* Running = nullptr);

    /** Restores every cvar BeginSession held — value AND original SetBy priority. The resident grass
     *  stays; the engine owns it again. */
    void EndSession();

    /** Before one world capture: deterministic → make the grass resident for these camera positions
     *  (none → nothing is resident); then describe the resident set (whenever the world has landscape
     *  grass, in either mode). A deterministic frame records whether the hold was intact (bHeld).
     *  @param World    The world to build in and describe; null returns an empty record.
     *  @param Cameras  World positions (cm) of the session's camera sensors; empty in
     *                  deterministic mode flushes all grass (a Warning, once per session).
     *  @return The frame's record; empty (bPresent false) with no world, or when the effective mode
     *          is None (no landscape grass, no session). */
    FRSLandscapeGrassFrame PrepareCapture(UWorld* World, const TArray<FVector>& Cameras);

    /** The current session's record.
     *  @return Engine or Deterministic during a session on a world with landscape grass; None
     *          otherwise (no grass, a refused start, no session, after EndSession). */
    EEffective GetEffective() const { return Effective; }
    /** GetEffective's recorded spelling (EffectiveName).
     *  @return "engine", "deterministic" or "none". */
    const TCHAR* GetEffectiveName() const { return EffectiveName(Effective); }
    /** Whether this object holds the grass cvars now.
     *  @return True while the effective mode is Deterministic. */
    bool IsOwning() const { return Effective == EEffective::Deterministic; }
    /** Wall ms of the last PrepareCapture's build (0 when not owning).
     *  @return Wall-clock milliseconds. */
    double GetLastBuildMs() const { return LastBuildMs; }
    /** True when the last build took the flush path (a second capture in the same engine frame).
     *  @return Whether it flushed and rebuilt. */
    bool LastBuildFlushed() const { return bLastBuildFlushed; }

    /** Writes a frame's record as `landscape_grass` {set_hash, components, instances} — only when the
     *  world has landscape grass (`bPresent`), so a world without it writes exactly what it did before.
     *  A deterministic frame (bOwned) also writes `held`.
     *  @param Frame    The frame's record (PrepareCapture).
     *  @param Builder  The per-frame metadata the object is added to. */
    static void AddFrameMetadata(const FRSLandscapeGrassFrame& Frame, FSensorMetadataBuilder& Builder);

    /** The resident grass, described (the per-frame record).
     *  @param World  The world; null, or one without landscape grass, gives an empty record.
     *  @return bPresent, the grass components and their render instances, and the set hash;
     *          bOwned and bHeld are left at their defaults. */
    static FRSLandscapeGrassFrame Describe(const UWorld* World);

    /** The values the create and discard bands, and the keep-alive time, take between RS's builds. */
    static constexpr float FrozenCreateBand = -1.0f;
    static constexpr float FrozenKeepAliveS = 1.0e9f;

private:
    struct FHeld { FString Name; FString Value; uint32 SetBy = 0; };

    EEffective Effective = EEffective::None;
    TWeakObjectPtr<UWorld> World;
    TArray<FHeld> Held;
    float CreateBand = 1.3f;          // grass.GuardBandMultiplier as the session found it
    FString KeepFrames = TEXT("30");  // grass.MinFramesToKeepGrass as the session found it
    bool bHoldErrorLogged = false;    // once per session
    bool bNoCameraWarned = false;     // once per session
    uint64 LastBuildFrame = MAX_uint64;
    bool bMemberSeedDone = false;     // once per world: carried to the world's next control (BeginSession)
    double LastBuildMs = 0.0;
    bool bLastBuildFlushed = false;

    bool Write(const TCHAR* Name, const FString& Value, FString* OutError);
    bool Write(const TCHAR* Name, float Value, FString* OutError);
    bool HoldFrozen(FString* OutError);
    /** Every held cvar reads what HoldFrozen writes, at SetByCode, read without writing. */
    bool HoldIsIntact() const;
    void Restore();
    void SeedMemberLevel(UWorld* World, const TArray<FVector>& Cameras);
};
