// ThermalNeighbourList.h — one sensor's list of what stands around, for the surfaces that mirror it
// (FThermalConfig::bMirrorNeighbours).
//
// The rules (what is joined, what is listed, what a side sends) are pure functions, Thermal/ThermalMirror.h. This is what keeps
// them fed: the world's drawn meshes as boxes, gathered when the sensor's rows are resolved again, and at every capture the
// places of what moves, the temperatures and the list itself. Game thread only.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "Components/MeshComponent.h"
#include "Thermal/ThermalMirror.h"
#include "Thermal/ThermalUse.h"

namespace RS::Thermal::Mirror
{
    class FNeighbourList
    {
    public:
        /** One drawn mesh component, as the resolve walk left it. */
        struct FSource
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            /** The row its pixels carry. */
            int32 Row = 0;
            /** Its actor carries warm spots this sensor draws. */
            bool bInUse = false;
            /** Its material slots with the line of the values picture each draws with. */
            TArray<TPair<int32, int32>, TInlineAllocator<4>> SlotLines;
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
        };

        /** Take the world's drawn meshes anew. @param Sources  All of them, terrain excepted. */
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

        /** One line about the last gathering, for the log, given once; empty after that and before the first Build. */
        FString TakeReport();

        /** One line that says how many boxes are left out, given at the first capture that leaves any out; else empty. */
        FString TakeLeftOut();

    private:
        /** One thing: a component, or one instance of an instanced one. */
        struct FThing
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            const AActor* Owner = nullptr;   // compared, never read
            int32 Instance = INDEX_NONE;
            /** Its box in its own measure, before its place, turn and size in the world. */
            FBox Local = FBox(ForceInit);
            FTransform Last;
            /** It may move, so its place is looked at at every capture. */
            bool bMovable = false;
            /** Its shape changes too: a skinned mesh. */
            bool bSkinned = false;
            /** Lines, each with its share of the thing's triangles. */
            TArray<TPair<int32, float>, TInlineAllocator<2>> Lines;
        };
        /** What Joined says of a box, and what its sides are worked out from. */
        struct FBoxSource
        {
            /** Lines, each with its share of the box's surface. */
            TArray<TPair<int32, float>> Lines;
        };
        struct FLineLooks
        {
            FLooks Now;
            FLooks AtJoin;
        };

        static bool Place(const FThing& Thing, FTransform& Out);
        static FBoxShape ShapeOf(const FBox& Local, const FTransform& World);
        void FollowWhatMoves();
        void LookAtLines(const FCapture& In, const FSurroundings& Around);
        void JoinAgain();
        bool FindShade(TConstArrayView<FListed> List, const FSun& Sun);
        void AddSpots(const FCapture& In, const FSurroundings& Around, const FJoined& Box, const FBoxSource& Source, FListed& Out) const;

        FThermalRadianceModel Radiance;
        FVector2f Band_um = FVector2f::ZeroVector;

        TArray<FThing> Things;
        TArray<FPiece> Pieces;   // one a thing
        TMap<int32, FLineLooks> LooksOfLine;
        TArray<FJoined> Boxes;
        TArray<FBoxSource> BoxSources;   // one a box
        TMap<int32, int32> BoxOfAlone;   // the box of each piece that is never joined
        /** The things seen moving: never joined from then on, over the gatherings too. */
        TSet<uint64> Moved;
        bool bJoin = false;
        /** The last list, by the boxes' numbers: what holds a place. */
        TSet<uint64> Held;
        /** The shade of the listed boxes' sides, a bit a side, and what it was found from. */
        TArray<uint8> Shade;
        TArray<FBoxShape> ShadeShapes;
        FVector ShadeSun = FVector::ZeroVector;

        FString Report, LeftOut;
        bool bReport = false, bSaidLeftOut = false;
        double GatherMs = 0.0, JoinMs = 0.0;
        int32 NumTooSmall = 0, NumTooLarge = 0, NumInCrowds = 0;
    };
}
