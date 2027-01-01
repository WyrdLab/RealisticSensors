// ThermalMirrorRays.h — what a smooth surface mirrors, found by rays through the engine's ray tracing scene
// (FThermalConfig::bMirrorRays; RS ADR-0067).
//
// The list of boxes (ThermalNeighbourList.h) is not made then. The thermal pass draws as ever, but a pixel that mirrors hands over
// its roughness, and four compute passes in the same capture put in what the rays from there bring back
// (Shaders/Private/ThermalMirrorRays.usf).
//
// A ray reads the surface it meets with the thermal pixel's own function. The engine knows the triangle and the object's row; the
// column is the material's, and the engine tells a ray only which section of the mesh it met. So this keeps a table: a component's
// slots with their columns, and each mesh's sections with their slots and its vertex buffers, for the normals. It is made again when
// the sensor's resolve ran or a mesh was built anew, never by a walk of the world at each capture, and it counts components, not
// their instances.
//
// What the engine needs for it is switched on around the one render and put back: ray tracing for the capture, and a view
// extension that asks for the ray tracing scene and queues the passes. The capture must keep its view state from one picture to the
// next (bAlwaysPersistRenderingState): without one the engine's ray tracing scene is there and empty. Game thread, except where it says.
#pragma once

#include "CoreMinimal.h"
#include "Components/MeshComponent.h"
#include "Thermal/ThermalBranchTable.h"

class FTextureRenderTargetResource;
class USceneCaptureComponent2D;

namespace RS::Thermal::Mirror
{
    /** The most rays a pixel sends (FThermalConfig::MirrorRaysPerPixel). */
    inline constexpr int32 MaxRaysPerPixel = 64;

    /** Whether the engine can trace rays for a capture now: the computer can, the project is built for it (r.RayTracing), no switch of
     *  the command line or the console has it off, and Nanite meshes are in the rays' scene as their fallback meshes
     *  (r.RayTracing.Nanite.Mode 0), the only triangles that FRayTable knows. */
    REALISTICSENSORS_API bool CanTraceRays();

    /** Whether the filter takes the grain out of the rays' picture: always, but for a test (rs.Debug.MirrorFilter). Game thread. */
    bool FiltersGrain();

    /** What a ray looks up of what it met. The shader reads the arrays as they are (ThermalMirrorRays.usf). */
    struct FRayTable
    {
        struct FObject
        {
            /** Its component's number, as the engine's scene data of the primitive has it. */
            uint32 Component = 0;
            uint32 FirstSlot = 0, NumSlots = 0;
            uint32 FirstLod = 0, NumLods = 0;
            /** Its place among the animated ones, which say at each capture which level of detail they are drawn with; -1: none. */
            int32 Skinned = INDEX_NONE;
            /** The column of its first slot that is drawn: for a mesh whose sections are not known. */
            float FirstColumn = -1.0f;
        };
        struct FLod
        {
            uint32 FirstSection = 0, NumSections = 0;
            uint32 NumUVs = 0;
            uint32 NumVertices = 0;
        };
        /** 1 + the object of a component, found by the component's number; 0: none. A power of two of them. */
        TArray<uint32> Buckets;
        TArray<FObject> Objects;
        /** The column of each slot of each object; -1: a material the thermal side does not draw. */
        TArray<float> Columns;
        TArray<FLod> Lods;
        /** The material slot of each section. */
        TArray<uint32> Sections;

        /** The object of a component's number, or null. */
        REALISTICSENSORS_API const FObject* Find(uint32 Component) const;
    };

    class REALISTICSENSORS_API FMirrorRays
    {
    public:
        FMirrorRays();
        ~FMirrorRays();
        UE_NONCOPYABLE(FMirrorRays);

        /** One drawn mesh component, as the resolve walk left it. */
        struct FSource
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            /** Its material slots with the column of each one's material. */
            TArray<TPair<int32, Branch::FCell>, TInlineAllocator<4>> SlotLines;
        };

        /** Take the world's drawn meshes as the resolve left them. @param Sources  All of them, terrain excepted. */
        void Gather(TConstArrayView<FSource> Sources);

        /** What one picture's rays are traced with. */
        struct FPicture
        {
            /** The table's textures, written for this capture; the sun's shadow map; the picture sheet. */
            FTextureRenderTargetResource* Values = nullptr;
            FTextureRenderTargetResource* Shadow = nullptr;
            FTextureRenderTargetResource* Pictures = nullptr;
            int32 RaysPerPixel = 1;
            /** FiltersGrain(), as sensor_config.json says it. */
            bool bFilter = true;
            /** The recorded frame's number: it alone, with the pixel, says where the rays go. */
            int64 Frame = 0;
            /** The place where the stored one bends (Branch::FShineValues::ReflectedKnee). */
            float Knee = 1.0f;
            /** The least and the greatest place anything drawn may send. */
            FVector2f Ends = FVector2f(0.0f, 1.0f);
            /** The place of a black surface's radiance at PlaceFirst_C + i, °C. */
            TArray<float> PlaceOfT;
        };
        static constexpr float PlaceFirst_C = -150.0f;
        static constexpr int32 PlaceEntries = 2048;

        /** What the next picture's rays are traced with. */
        void Aim(FPicture In) { Next = MoveTemp(In); }

        /** Render the capture with rays for its mirrors.
         *  @param Capture  The sensor.
         *  @param Render   Draws the thermal picture into the capture's target; the passes are queued in it. */
        void Draw(USceneCaptureComponent2D& Capture, TFunctionRef<void()> Render);

        /** The table as the last Gather or Draw left it. */
        const FRayTable& GetTable() const;

    private:
        class FPasses;
        struct FMeshes;

        void Rebuild();
        /** Whether a mesh has other render data than the table was made from: built anew since. */
        bool IsStale() const;

        FPicture Next;
        TArray<FSource> Drawn;
        TSharedRef<FMeshes, ESPMode::ThreadSafe> Meshes;
        TSharedPtr<FPasses, ESPMode::ThreadSafe> Passes;
    };
}
