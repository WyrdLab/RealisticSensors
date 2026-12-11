// ThermalMotionHold.h — moving meshes held still for one render: the true-depth check's distance picture (RS ADR-0055).
//
// The thermal pass draws every mesh at its rest pose (its material has no World Position Offset), while the distance
// picture is drawn with the scene's own materials, wind included. A leaf the wind moved is then at another distance in
// the two, and the check drops it. So for the distance picture only, each moving mesh whose scene proxy can be told to
// stop is told to: its proxy's World Position Offset disable distance is set to HoldDistanceCm (the shader turns the
// movement off where the distance from the instance's bounds centre to the view is at least that), and its own value
// is given back when the hold ends. Only the Nanite and the skeletal proxies have that setter (the base one is empty),
// so any other moving mesh is counted as NOT held and keeps moving in the distance picture.
//
// NOTE: a proxy's setter sends its value to the render thread, so the hold acts on the renders enqueued between the
// hold and its end only: another sensor's render, enqueued before or after, sees the mesh move as before.
// NOTE: the Nanite proxy's setter re-caches the mesh's draw commands only when its value moves to or from 0
// (NaniteResources.cpp, UE 5.8). 0 is every component's default ("never disabled"), so a mesh at its default pays
// that re-cache twice per held render (on and back), and nothing of it stays after the hold.
#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UMeshComponent;
class UWorld;

namespace RS::Thermal
{
    /** What the hold can do with one mesh component. */
    enum class EMotionHoldKind : uint8
    {
        Still,      // no vertex movement to hold (its switch off, no material with movement, not drawn): left alone
        Nanite,     // moving, Nanite proxy: held
        Skeletal,   // moving, skinned proxy: held
        NotHeld,    // moving, and its proxy cannot be told to stop (not Nanite, not skinned; or a material that
                    //   always moves, which the disable distance does not reach): counted, left moving
    };

    /** How many meshes one hold held, by kind, and how many moving meshes it could not hold. */
    struct FMotionHoldCounts
    {
        int32 Nanite = 0;
        int32 Skeletal = 0;
        int32 NotHeld = 0;

        /** @param Other  The counts to compare with.
         *  @return True when every count is equal. */
        bool operator==(const FMotionHoldCounts& Other) const
        {
            return Nanite == Other.Nanite && Skeletal == Other.Skeletal && NotHeld == Other.NotHeld;
        }
    };

    /** The disable distance a held mesh gets, cm: every instance whose bounds centre is this far from the view or
     *  farther draws without its movement, so in practice every instance. */
    constexpr int32 MotionHoldDistanceCm = 1;

    /** What the hold reads and writes of a mesh; the engine's by default, a test's own in the tests. */
    struct FMotionHoldHooks
    {
        /** The mesh's kind. */
        TFunction<EMotionHoldKind(const UMeshComponent&)> Classify;
        /** Set the disable distance of the mesh's scene proxy, cm (the proxy's game-thread setter). */
        TFunction<void(UMeshComponent&, int32)> SetProxyDisableDistance;
        /** The component's own disable distance, cm: what its proxy gets back. */
        TFunction<int32(const UMeshComponent&)> OwnDisableDistance;

        /** @return The engine's hooks: a mesh is moving when it is registered, visible, has a scene proxy, its
         *  vertex movement switch is on and one of its materials moves vertices; a moving static or skinned mesh is
         *  Nanite / Skeletal by its proxy, a material that always moves makes it NotHeld; landscape components are
         *  left alone, as the swap walk leaves them. Read off the scene proxy as it stands: the caller sends the
         *  world's end-of-frame updates first, so each proxy shows the materials its mesh has now
         *  (UThermalSensor::RenderTrueDepthPicture). */
        static REALISTICSENSORS_API FMotionHoldHooks Engine();
    };

    /** Holds the moving meshes it is given still from its construction to its destruction, the render between
     *  them, and gives each held mesh's proxy its own disable distance back at its end, whatever the path out. */
    class REALISTICSENSORS_API FScopedMotionHold
    {
    public:
        /** Classify every mesh, hold the Nanite and skeletal ones (MotionHoldDistanceCm), count the rest.
         *  @param Meshes  The candidates; null entries are skipped.
         *  @param Hooks   How a mesh is read and set (FMotionHoldHooks::Engine in the plugin). */
        FScopedMotionHold(TConstArrayView<UMeshComponent*> Meshes, FMotionHoldHooks Hooks);

        /** Every held mesh that still exists gets its own disable distance back. */
        ~FScopedMotionHold();

        FScopedMotionHold(const FScopedMotionHold&) = delete;
        FScopedMotionHold& operator=(const FScopedMotionHold&) = delete;

        /** @return What this hold held and could not hold. */
        const FMotionHoldCounts& Counts() const { return HeldCounts; }

        /** Every mesh component of World's actors, the candidates of a hold.
         *  @param World  The world; null gives none.
         *  @return Every UMeshComponent of every actor of World. */
        static TArray<UMeshComponent*> MeshesOf(UWorld* World);

    private:
        FMotionHoldHooks Hooks;
        TArray<TWeakObjectPtr<UMeshComponent>> Held;
        FMotionHoldCounts HeldCounts;
    };
}
