// ThermalColourMeasure.h — the mean of a material's own colour over the surfaces it is really on (RS ADR-0058), for the scene
// tool (editor builds only: it reads the material's graph and draws through the engine's material baking).
//
// The thermal camera turns a pixel's colour into its share of the sun against the material's MEAN colour, so the mean has to
// be that of the surfaces the pixels lie on. Many colours read the surface: which way it faces (dirt on top, moss below),
// where it stands, what object it is. So the mean is drawn on points spread over those surfaces, each with its own texture
// coordinates, normal, vertex colour and place in the world. What such a drawing does not have is a number of its own in the
// material (EColourRead::Assumed). Where the spread of that number is known, the mean is the average over it: an instance's
// random number, the custom data of the map's instances. Where it is not (how far and from which side a camera looks, data that
// only a running game gives), it is tried at several places, and a mean that hangs on it is no mean.
#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
struct FRandomStream;

namespace RS::Thermal::Colour
{
#if WITH_EDITORONLY_DATA
    /** What a colour's graph reads of the surface, by how well the measuring can show it. */
    enum class EColourRead : uint8
    {
        /** The made points carry it: place, normal, tangent, vertex colour; and that no decal lies on them. */
        Point,
        /** One value for a whole object: where it is, its bounds, its own space, its custom data. */
        Object,
        /** Not in a drawing, but it can be set for one: a view's side and distance, an instance's number and data. */
        Assumed,
        /** Where on the screen: the made picture's own places stand for every place of it. */
        Screen,
        /** Not to be had: a landscape's layers, a virtual texture, the scene's own pictures. */
        Refused
    };

    /** What a colour (and a masked material's cut-out) reads of the surface it is on. */
    struct REALISTICSENSORS_API FColourReads
    {
        /** The first read of each kind of expression ("WorldPosition"), with what it is. */
        TMap<FString, EColourRead> Kinds;
        /** Which numbers of an instance's custom data, and of an object's. */
        TSet<int32> InstanceData, ObjectData;
        /** The mesh's vertex colour, which a flat square has as white. */
        bool bVertexColour = false;
        /** True when the Refused one is in the cut-out alone. */
        bool bOfCutOut = false;

        /** @param Kind  One kind. @return Whether something of that kind is read. */
        bool Has(EColourRead Kind) const;
        /** @param Kind  One kind. @return The names read of that kind, sorted, with commas between; empty for none. */
        FString Names(EColourRead Kind) const;
    };

    /**
     * Read the graph behind a material's (or an instance's) own BaseColor, and behind its cut-out when it is masked: called
     * functions, material layers and the drawn side of its static switches included.
     * @param Material  A material the scene tool has edited, or an instance of one.
     * @return What it reads.
     */
    REALISTICSENSORS_API FColourReads ReadsOf(const UMaterialInterface& Material);
#endif

    /**
     * Spread points over pieces of surface by their area: every piece gets its share to one point, and a piece smaller than a
     * share its chance. The same areas and the same stream give the same answer.
     * @param Areas      The pieces' areas; one not above 0 gets none.
     * @param NumPoints  How many points.
     * @param Random     The stream; one number is taken.
     * @return For each point, its piece, ascending; empty when nothing has an area.
     */
    REALISTICSENSORS_API TArray<int32> SpreadByArea(TConstArrayView<double> Areas, int32 NumPoints, FRandomStream& Random);
}
