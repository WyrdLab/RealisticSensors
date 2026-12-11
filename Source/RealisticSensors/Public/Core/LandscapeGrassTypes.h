// LandscapeGrassTypes.h — the landscape-grass session option and the per-frame record of the grass
// that was resident when a frame was captured (RS ADR-0036).
#pragma once

#include "CoreMinimal.h"
#include "LandscapeGrassTypes.generated.h"

/** Who decides which landscape grass (the "Landscape Grass Output" node's spawned HISMs) is resident
 *  while a world recording session captures. The start_recording option `landscape_grass`. */
UENUM(BlueprintType)
enum class ERSLandscapeGrassMode : uint8
{
    /** The engine, as always: grass follows the game viewport's streaming views and is kept or
     *  discarded by distance AND wall-clock time, so what a capture shows depends on where the
     *  viewport was a few frames earlier. */
    Engine          UMETA(DisplayName = "Engine"),
    /** RS: before every world capture the grass is built synchronously around the session's CAMERA
     *  sensor positions and nothing else is kept, so the resident set is a function of those positions
     *  alone. Covers world recording sessions only (ADR-0036). */
    Deterministic   UMETA(DisplayName = "Deterministic"),
};

/** The grass resident when one frame was captured. Travels with the frame in FSensorTimingInfo, so
 *  an async readback exports the set its own capture drew. Written into thermal and segmentation
 *  frame metadata as `landscape_grass` only when `bPresent` — a world without landscape grass writes
 *  nothing, in either mode. */
struct FRSLandscapeGrassFrame
{
    /** The world has at least one landscape component with a grass type. */
    bool bPresent = false;
    /** Order-independent hash of the resident grass subsections (landscape proxy and component NAMES,
     *  grass name, subsection, variety — names are the level's, stable across processes). Session-wide:
     *  the set is built around every camera sensor of the session at once, so every sensor of a frame
     *  reports the same hash. */
    uint64 SetHash = 0;
    /** Resident grass HISM components, and the instances they hold for rendering. */
    int32 Components = 0;
    int64 Instances = 0;
    /** The session owned the grass (deterministic) for this capture. */
    bool bOwned = false;
    /** Deterministic only: RS's hold of the grass cvars was intact for this capture. false = a cvar was
     *  changed at a higher priority mid-session, and the frame is NOT deterministic (`held: false`). */
    bool bHeld = true;
};
