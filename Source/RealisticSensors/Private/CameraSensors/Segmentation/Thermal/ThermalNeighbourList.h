// ThermalNeighbourList.h — one sensor's list of what stands around, for the surfaces that mirror it
// (FThermalConfig::bMirrorNeighbours).
//
// The rules (what is joined, what is listed, what a side sends) are pure functions, Thermal/ThermalMirror.h. This is what keeps
// them fed: the world's drawn meshes as boxes. At every capture it looks at each of them again (is it drawn, where is it, which
// instances has it) and takes up what changed.
//
// What stands still is joined by pieces of ground, CellSize_cm on a side, and only ground whose pieces came, went or moved is
// joined again. A joined piece of ground depends on its pieces alone, not on the sensor, so the sensors of a world share it. What
// moves, or carries warm spots, is never joined. Everything is done within the capture that needs it, on as many threads as there
// are: nothing is "used when ready", or two recordings would differ. Game thread only.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "Components/MeshComponent.h"
#include "Thermal/MeshBoxes.h"
#include "Thermal/ThermalMirror.h"
#include "Thermal/ThermalUse.h"

class UInstancedStaticMeshComponent;
class USceneCaptureComponent;

namespace RS::Thermal::Mirror
{
    /** A line of the values picture with its share of a surface. */
    struct FLineShare
    {
        int32 Line = 0;
        float Share = 0.0f;
        /** The column of the material that is drawn with it, which a warm spot may be for alone; of what is in no use it is not
         *  asked, and 0. */
        int32 Column = 0;
        bool operator==(const FLineShare&) const = default;
    };

    /** The most a pixel may lose by not looking for what stands around, °C. */
    inline constexpr float LeastChange_C = 0.02f;

    /**
     * Move the surroundings onto the scale that takes in what a mirror can show, and work out what is worth looking for on it.
     * @param Shine     In: the surroundings as ResolveShine gave them. Out: the same on the new scale, with where its stored places
     *                  bend and the least change of a place that is worth it (ReflectedKnee, NeighbourLeast).
     * @param Radiance  The sensor's radiance model.
     * @param Air_C     The air.
     * @param Cold      The least radiance a mirror can show, the surroundings' own included.
     * @param Hottest   The greatest.
     */
    void FitScale(Branch::FShineValues& Shine, const FThermalRadianceModel& Radiance, float Air_C, float Cold, float Hottest);

    class REALISTICSENSORS_API FNeighbourList
    {
    public:
        FNeighbourList() = default;
        UE_NONCOPYABLE(FNeighbourList);

        /** One drawn mesh component, as the resolve walk left it. */
        struct FSource
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            /** The row its pixels carry. */
            int32 Row = 0;
            /** Its actor carries warm spots this sensor draws. */
            bool bInUse = false;
            /** Its material slots with the column of each one's material and the line of the values picture it draws with. */
            TArray<TPair<int32, Branch::FCell>, TInlineAllocator<4>> SlotLines;
        };

        /** What one capture's list is made from. */
        struct FCapture
        {
            FVector Camera = FVector::ZeroVector;
            /** The values picture's lines, packed: LineFloats floats a line. */
            TConstArrayView<float> Values;
            FSun Sun;
            float Air_C = 0.0f;
            /** The spots of each actor in use, at this capture's poses. */
            const TMap<const AActor*, TArray<Use::FDrawnSpot>>& Spots;
            /** The capture whose lists say what is drawn: its hidden lists and, when it draws a list, its show-only ones, as they are
             *  for this picture. None: everything that is visible is. */
            const USceneCaptureComponent* Capture = nullptr;
            /** The terrain's height under a point, cm; false where there is none. */
            TFunctionRef<bool(const FVector& From, double& OutTop)> Terrain;
            /** Another number once Terrain may answer differently (FTerrain::GetState). */
            uint64 TerrainState = 0;
        };

        /** Take the world's drawn meshes as the resolve left them; one that is as it was keeps its boxes.
         *  @param Sources  All of them, terrain excepted, in any order. */
        void Gather(TConstArrayView<FSource> Sources);

        /** The sensor's spectral band, before every Build. @param bRBand  False: radiance over all wavelengths, and the band is not
         *  read. @param Low_um, High_um  The band, micrometres. */
        void UseBand(bool bRBand, float Low_um, float High_um);

        /**
         * This capture's list.
         * @param In     What it is made from.
         * @param Shine  In: the surroundings as ResolveShine gave them. Out: the same on the scale that takes in the list, with the
         *               list named in them; unchanged when nothing is listed.
         * @return The list's lines, line i for Branch::FirstMirrorLine + i; empty when nothing is listed.
         */
        TArray<Branch::FLine> Build(const FCapture& In, Branch::FShineValues& Shine);

        /** One line about the first list, for the log, given once; else empty. */
        FString TakeReport();

        /** One line that says how many boxes are left out, given at the first capture that leaves any out; else empty. */
        FString TakeLeftOut();

        /** How often a piece of ground was joined, over all sensors: one found joined already does not count. For the tests. */
        static int64 GetNumJoined();

    private:
        /** Lines of the values picture, each with its share of a surface. */
        using FLines = TArray<FLineShare, TInlineAllocator<2>>;

        /** One thing: a component, or one instance of an instanced one. */
        struct FThing
        {
            FBoxShape Shape;
            uint64 Id = 0;
            /** Its place as the engine keeps it, as a hash: the same number, the same place. */
            uint64 Place = 0;
            FIntPoint Cell = FIntPoint::ZeroValue;
            /** Which of its component's instances it is now; an instance that goes hands its number on. */
            int32 Instance = INDEX_NONE;
            /** It moved, or changes its shape: never joined. */
            bool bAlone = false;
            /** It is of a size that shows in a mirror. */
            bool bFits = false;
            /** It stands in the world now: in its cell, or among those that stand alone. */
            bool bIn = false;
        };

        enum class EKind : uint8 { Single, Skinned, Instances, SkinnedInstances };

        struct FComponent
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            TObjectKey<UMeshComponent> Key;  // in ComponentOf, when the mesh is gone too
            const AActor* Owner = nullptr;   // compared, never read
            const UObject* Asset = nullptr;  // compared, never read
            EKind Kind = EKind::Single;
            int32 Row = 0;
            bool bInUse = false;
            bool bSeen = false;    // by the last Gather
            bool bShown = false;   // the capture draws it
            uint64 Name = 0;
            /** Its box in its own measure, before its place, turn and size in the world. */
            FBox Local = FBox(ForceInit);
            /** The boxes of its mesh, the whole one first (FitBoxes); null: Local alone. */
            TSharedPtr<const TArray<FRsMeshBox>> Boxes;
            float Filled = 1.0f;
            TArray<TPair<int32, Branch::FCell>, TInlineAllocator<4>> SlotLines;
            FLines Lines;
            /** The lines of each of Boxes but the first. */
            TArray<FLines> PartLines;
            /** Its lines' looks, as a place in Kinds. */
            int32 Looks = 0;
            FTransform World;
            uint64 InstancesHash = 0;
            /** One, or one an instance; a thing keeps its place here as long as it is there. */
            TArray<FThing> Things;
            /** The thing of each instance; the places whose things are gone, and those that went in this capture. */
            TArray<int32> ThingOf, Free, Freed;
        };

        /** A thing's place: its component's and its own. */
        struct FRef
        {
            int32 Component = 0;
            int32 Thing = 0;
        };

        /** The boxes of a piece of ground: a pure function of its pieces. */
        struct FGround
        {
            TArray<FJoined> Boxes;
            FBox Bounds = FBox(ForceInit);
            uint64 Check = 0;
        };

        /** One kind of piece in a joined box: a front's plates, its doors, its windows. */
        struct FMadeOf
        {
            int32 Kind = 0;        // as a place in Kinds
            float Share = 0.0f;    // of the box's surface
            double Area = 0.0;     // the same as Surface has it, of all its pieces, shown or not
            bool bLarge = false;   // it has a piece of a size to be seen
            /** Those of its pieces that show on each side of the box, once somebody asked. */
            TOptional<TArray<FInset>> On[NumSides];
        };

        struct FCell
        {
            TArray<FRef> Members;       // after a joining in the order of FGround's pieces
            TSharedPtr<const FGround> Ground;
            TArray<FLines> Lines;       // one a box
            TArray<TArray<FMadeOf>> MadeOf;   // one a box
            TArray<int32> Order;        // its boxes, the one with the largest sides first
            TArray<double> Sides;       // of each box, the most its shadow can be, cm2
            struct FOpen { bool bFlat = false, bKnown = false, bOpen = false; };
            TArray<FOpen> Open;         // of each box, whether it is flat; if so whether something is open under it, once that is known
            TArray<TPair<int32, FLooks>> Looks;   // what its pieces looked like when it was joined, by place in Kinds
            bool bJoin = false;         // its pieces changed: joined again in this capture
            bool bDrifted = false;      // its pieces' temperatures grew apart or together: joined again in its turn
        };

        /** What the list may hold: a box of a cell, or a thing that stands alone, or one box of that thing's mesh. */
        struct FOffered
        {
            FCell* Cell = nullptr;   // null: Ref is the thing
            int32 Box = INDEX_NONE;
            FRef Ref;
            int32 Part = INDEX_NONE;
            float Share = 1.0f;      // of one taken: how far it has faded in (FChooser::FTaken)
        };

        struct FLookKind
        {
            FLines Lines;
            FLooks Now;
        };

        /** What one look at a component found. */
        struct FSighting
        {
            bool bAlive = false, bShown = false, bMoved = false;
            uint64 InstancesHash = 0;
        };

        void TakeUp(FComponent& Component, const FSource& Source, UMeshComponent& Mesh);
        void FindLines(FComponent& Component, const UMeshComponent& Mesh);
        static bool PlaceOf(const FComponent& Component, int32 Instance, FTransform& Out);
        FSighting LookAt(const FComponent& Component) const;
        void FindListed(const USceneCaptureComponent* Capture);
        void LookAround(const FCapture& In);
        void Follow(int32 Component, const FSighting& Now);
        void TakePlace(int32 Component, int32 Thing, const FTransform& World);
        void FollowInstances(int32 Component, uint64 Hash);
        /** Into its cell, or among those that stand alone; nothing when it is there already or does not fit. */
        void Enter(int32 Component, int32 Thing);
        void Leave(int32 Component, int32 Thing);
        void Remove(int32 Component);
        int32 KindOf(const FLines& Lines);
        void LookAtLines(const FCapture& In);
        FLooks LooksOf(const FLines& Lines) const;
        void FindDrift(const FCapture& In);
        void JoinCells(const FCapture& In);
        void AddUpLines(FCell& Cell);
        /** Some ground, or a floor, changed: what is flat and lies over it asks again what is under it.
         *  @param Changed  Where it lay before and where it lies now. */
        void AskAgainOver(TConstArrayView<FBox> Changed);
        /** The flat ones of the things that stand alone: a road in use is still what lies under a canopy. */
        void FindFloorsAlone();
        bool IsGround(const FCapture& In, const FBoxShape& Shape, FCell::FOpen& Known) const;
        void Choose(const FCapture& In);
        void OfferThing(const FCapture& In, FChooser& Chooser, TArray<FOffered>& Offered, FRef Ref);
        void FindShade(TConstArrayView<FListed> List, const FSun& Sun);
        void AddSpots(const FCapture& In, const FSurroundings& Around, const AActor& Actor, TConstArrayView<int32> Boxes, TArray<FListed>& List) const;
        /** The doors and windows of the listed walls.
         *  @param Was      The boxes as they were joined, before their seams were closed.
         *  @param Reaches  What CloseSeams gave. */
        void AddInsets(const FCapture& In, const FSurroundings& Around, TConstArrayView<FBoxShape> Was, TConstArrayView<TPair<int32, int32>> Reaches, TArray<FListed>& List);
        /** What a side sends whose pixels are drawn with these lines, each that a spot of OnlyColumn warms (Warms) by Rise_C warmer. */
        static float RadianceOf(const FCapture& In, const FSurroundings& Around, const FLines& Lines, const FVector& Normal, float Lit, float Rise_C, int32 OnlyColumn = INDEX_NONE);
        const FLines& LinesOf(const FOffered& One) const;

        FThermalRadianceModel Radiance;
        FVector2f Band_um = FVector2f::ZeroVector;

        TSparseArray<FComponent> Components;
        TMap<TObjectKey<UMeshComponent>, int32> ComponentOf;
        TMap<FIntPoint, TUniquePtr<FCell>> Cells;
        /** The things in the world that are never joined, each as its FRef in one number. */
        TSet<uint64> Alone;

        TArray<FLookKind> Kinds;
        TMap<uint64, TArray<int32, TInlineAllocator<1>>> KindOfHash;
        /** Each line's looks, and as they were when the cells were last asked whether they grew apart. */
        TArray<FLooks> LooksOfLine, LooksAsked;

        /** The capture's hidden and show-only components and actors, and a hash of the lists they were read from. */
        TSet<const UObject*> Hidden, ShownOnly;
        bool bShowOnly = false;
        uint64 ListsHash = 0;

        /** The last list: what was offered and taken, and what it was found for. */
        TArray<FOffered> Taken;
        /** The things whose mesh's boxes were taken, not their one box: they stay so for a while (Holding). */
        TSet<uint64> HeldInParts;
        FVector ChosenFrom = FVector::ZeroVector;
        bool bChosen = false;
        /** Each cell with its bounds, side by side: every flat box asks all of them. */
        TArray<TPair<FBox, FCell*>> Rooms;
        TArray<FBoxShape> FloorsAlone;
        /** The terrain that what the cells know of their flat boxes was asked of. */
        uint64 TerrainAsked = 0;

        /** How much of the sun reaches each side of the listed boxes, empty without one, and what it was found from. */
        TArray<float> SunOnSide;
        TArray<TPair<FBoxShape, FVector3f>> ShadeBoxes;
        FVector ShadeSun = FVector::ZeroVector;

        FString Report, LeftOut;
        bool bReport = true, bSaidLeftOut = false;
        double GatherMs = 0.0;
        int32 NumInCrowds = 0;
    };
}
