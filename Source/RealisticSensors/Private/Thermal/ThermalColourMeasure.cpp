// ThermalColourMeasure.cpp — see Thermal/ThermalColourMeasure.h.
#include "Thermal/ThermalColourMeasure.h"

#include "Math/RandomStream.h"
#include "Thermal/ThermalBranchPins.h"
#if WITH_EDITOR
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/SkinnedAssetCommon.h"   // FSkeletalMeshLODInfo
#include "Engine/StaticMesh.h"
#include "IMaterialBakingModule.h"
#include "MaterialBakingStructures.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionBlendMaterialAttributes.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionCameraPositionWS.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionComposite.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionGetMaterialAttributes.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionPerInstanceCustomData.h"
#include "Materials/MaterialExpressionPerInstanceRandom.h"
#include "Materials/MaterialExpressionPinBase.h"
#include "Materials/MaterialExpressionPixelDepth.h"
#include "Materials/MaterialExpressionReflectionVectorWS.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialExpressionStaticBool.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionVertexNormalWS.h"
#include "Materials/MaterialExpressionVertexTangentWS.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MeshDescription.h"
#include "Misc/App.h"
#include "Modules/ModuleManager.h"
#include "RHIShaderPlatform.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshComponentLODInfo.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#endif

TArray<int32> RS::Thermal::Colour::SpreadByArea(TConstArrayView<double> Areas, const int32 NumPoints, FRandomStream& Random)
{
    double Total = 0.0;
    for (const double Area : Areas) { Total += FMath::Max(Area, 0.0); }
    TArray<int32> Out;
    if (Total <= 0.0 || NumPoints < 1) { return Out; }
    Out.Reserve(NumPoints);
    // Even steps through the summed areas from one random start: no piece is off its share by a whole point.
    const double Start = Random.FRand();
    double Sum = 0.0;
    int32 Last = INDEX_NONE;   // the last piece with an area: rounding may leave a point past the sum
    for (int32 Piece = 0; Piece < Areas.Num(); ++Piece)
    {
        if (Areas[Piece] <= 0.0) { continue; }
        Last = Piece;
        Sum += Areas[Piece];
        while (Out.Num() < NumPoints && (Out.Num() + Start) * Total < Sum * NumPoints) { Out.Add(Piece); }
    }
    while (Out.Num() < NumPoints) { Out.Add(Last); }
    return Out;
}

#if WITH_EDITORONLY_DATA
namespace RS::Thermal::Colour
{
    bool FColourReads::Has(const EColourRead Kind) const
    {
        for (const TPair<FString, EColourRead>& Read : Kinds) { if (Read.Value == Kind) { return true; } }
        return false;
    }

    FString FColourReads::Names(const EColourRead Kind) const
    {
        TArray<FString> Out;
        for (const TPair<FString, EColourRead>& Read : Kinds) { if (Read.Value == Kind) { Out.Add(Read.Key); } }
        Out.Sort();
        return FString::Join(Out, TEXT(", "));
    }

    namespace
    {
        /** Where an expression is worked out: in the vertex shader (a vertex interpolator, a customized texture coordinate)
         *  the baking puts the picture's place for the mesh's. */
        enum class EVia : uint8 { Pixel, Vertex };

        FString ShortName(const UMaterialExpression& Expression)
        {
            FString Name = Expression.GetClass()->GetName();
            Name.RemoveFromStart(TEXT("MaterialExpression"));
            return Name;
        }

        /** The engine's decal buffer, by the name its expression has. */
        const TCHAR* const NoDecal = TEXT("DBufferTexture");
        /** A turn between the world and the camera, by the name it is noted under. */
        const TCHAR* const CameraTurn = TEXT("Transform to or from the camera");

        /** The place in the mesh's own space, an instance's of many, and in the component's, by the names they are noted under. */
        const TCHAR* const PlaceInMesh = TEXT("LocalPosition");
        const TCHAR* const PlaceInComponent = TEXT("LocalPosition in the component");

        /** What stands behind the name of a parameter that takes its value from the object's custom primitive data. */
        const TCHAR* const FromObjectData = TEXT(" from custom primitive data");
        /** The note on such a parameter in the measure's own copy of a material, where it is drawn at both ends (FCopy). */
        const TCHAR* const AtBothEnds = TEXT("RS measure: at both ends");

        /** Whether a node turns a direction between the world and the camera, and nothing else. */
        bool TurnsToCamera(const UMaterialExpression& Expression)
        {
            const UMaterialExpressionTransform* const Turn = Cast<UMaterialExpressionTransform>(&Expression);
            if (!Turn) { return false; }
            const int32 From = Turn->TransformSourceType, To = Turn->TransformType;
            static_assert(int32(TRANSFORM_View) == TRANSFORMSOURCE_View && int32(TRANSFORM_Camera) == TRANSFORMSOURCE_Camera);
            auto Camera = [](const int32 Space) { return Space == TRANSFORMSOURCE_View || Space == TRANSFORMSOURCE_Camera; };
            return (Camera(From) && To == TRANSFORMSOURCE_World) || (From == TRANSFORMSOURCE_World && Camera(To));
        }

        /** What one expression reads of the surface, itself, not through its inputs. Unset for nothing. */
        TOptional<EColourRead> ReadOf(const UMaterialExpression& Expression, const EVia Via)
        {
            const bool bVertex = Via == EVia::Vertex;
            // A parameter that takes its value from the object's custom primitive data: a tint of each object's own.
            if (const UMaterialExpressionScalarParameter* Scalar = Cast<UMaterialExpressionScalarParameter>(&Expression))
            {
                return Scalar->bUseCustomPrimitiveData ? EColourRead::Object : TOptional<EColourRead>();
            }
            if (const UMaterialExpressionVectorParameter* Vector = Cast<UMaterialExpressionVectorParameter>(&Expression))
            {
                return Vector->bUseCustomPrimitiveData ? EColourRead::Object : TOptional<EColourRead>();
            }
            // Written shader code reads the surface through the pixel's own parameters: which of them is not looked into.
            if (const UMaterialExpressionCustom* Custom = Cast<UMaterialExpressionCustom>(&Expression))
            {
                return Custom->Code.Contains(TEXT("Parameters.")) ? EColourRead::Refused : TOptional<EColourRead>();
            }
            if (const UMaterialExpressionWorldPosition* Position = Cast<UMaterialExpressionWorldPosition>(&Expression))
            {
                const bool bFromCamera = Position->WorldPositionShaderOffset == WPT_CameraRelative
                    || Position->WorldPositionShaderOffset == WPT_CameraRelativeNoOffsets;
                return bVertex || bFromCamera ? EColourRead::Refused : EColourRead::Point;
            }
            if (Expression.IsA<UMaterialExpressionLocalPosition>()) { return bVertex ? EColourRead::Refused : EColourRead::Object; }
            auto OfSpaces = [](const bool bLocal, const bool bOther)
            {
                return bOther ? EColourRead::Refused : bLocal ? EColourRead::Object : EColourRead::Point;
            };
            if (const UMaterialExpressionTransform* Turn = Cast<UMaterialExpressionTransform>(&Expression))
            {
                if (TurnsToCamera(Expression)) { return bVertex ? EColourRead::Refused : EColourRead::Assumed; }
                const int32 From = Turn->TransformSourceType, To = Turn->TransformType;
                auto Known = [](const int32 Space) { return Space == TRANSFORMSOURCE_Tangent || Space == TRANSFORMSOURCE_Local || Space == TRANSFORMSOURCE_World; };
                static_assert(int32(TRANSFORM_Tangent) == TRANSFORMSOURCE_Tangent && int32(TRANSFORM_Local) == TRANSFORMSOURCE_Local
                    && int32(TRANSFORM_World) == TRANSFORMSOURCE_World);
                return OfSpaces(From == TRANSFORMSOURCE_Local || To == TRANSFORMSOURCE_Local, !Known(From) || !Known(To));
            }
            if (const UMaterialExpressionTransformPosition* Move = Cast<UMaterialExpressionTransformPosition>(&Expression))
            {
                const int32 From = Move->TransformSourceType, To = Move->TransformType;
                auto Known = [](const int32 Space) { return Space == TRANSFORMPOSSOURCE_Local || Space == TRANSFORMPOSSOURCE_World; };
                return OfSpaces(From == TRANSFORMPOSSOURCE_Local || To == TRANSFORMPOSSOURCE_Local, !Known(From) || !Known(To));
            }
            static const TMap<FString, EColourRead> Kinds = {
                // which way it faces. The pixel's own normal is drawn as the mesh's: the baking has no other.
                { TEXT("VertexNormalWS"), EColourRead::Point }, { TEXT("VertexTangentWS"), EColourRead::Point },
                { TEXT("PixelNormalWS"), EColourRead::Point }, { TEXT("PreSkinnedNormal"), EColourRead::Object },
                // what it is
                { TEXT("ActorPositionWS"), EColourRead::Object }, { TEXT("ObjectPositionWS"), EColourRead::Object },
                { TEXT("ObjectBounds"), EColourRead::Object }, { TEXT("ObjectLocalBounds"), EColourRead::Object },
                { TEXT("ObjectRadius"), EColourRead::Object }, { TEXT("ObjectOrientation"), EColourRead::Object },
                { TEXT("Bounds"), EColourRead::Object }, { TEXT("PreSkinnedLocalBounds"), EColourRead::Object },
                // how far it has faded out: 1, for what is drawn at all
                { TEXT("PerInstanceFadeAmount"), EColourRead::Point }, { TEXT("DistanceCullFade"), EColourRead::Point },
                // the decals that lie on it: none, as for a material that does not ask and has them laid over it all the same.
                // The baking's surface takes no decal, and the engine's lookup then answers "none" (MaterialTemplate.ush).
                { NoDecal, EColourRead::Point },
                // which one of many it is, and how it is looked at
                { TEXT("PerInstanceRandom"), EColourRead::Assumed }, { TEXT("PerInstanceCustomData"), EColourRead::Assumed },
                { TEXT("PerInstanceCustomData3Vector"), EColourRead::Assumed }, { TEXT("Fresnel"), EColourRead::Assumed },
                { TEXT("CameraVectorWS"), EColourRead::Assumed }, { TEXT("ReflectionVectorWS"), EColourRead::Assumed },
                { TEXT("CameraPositionWS"), EColourRead::Assumed }, { TEXT("PixelDepth"), EColourRead::Assumed },
                { TEXT("ScreenPosition"), EColourRead::Screen } };
            static const TSet<FString> Refused = {
                TEXT("PreSkinnedPosition"), TEXT("DynamicParameter"), TEXT("MaterialCache"), TEXT("SpeedTree"),
                TEXT("LightVector"), TEXT("DepthFade"), TEXT("SceneTexture"), TEXT("UserSceneTexture"), TEXT("SceneColor"),
                TEXT("SceneDepth"), TEXT("SceneDepthWithoutWater"), TEXT("DistanceToNearestSurface"),
                TEXT("DistanceFieldGradient"), TEXT("DistanceFieldApproxAO"), TEXT("PrecomputedAOMask"), TEXT("LightmapUVs") };
            // Whole families: a landscape's layers, a runtime virtual texture (what lies there in the world), the mesh's own
            // painted texture, a particle's values.
            static const TCHAR* const Families[] = { TEXT("Landscape"), TEXT("RuntimeVirtualTextureSample"),
                TEXT("MeshPaintTexture"), TEXT("Particle") };
            const FString Name = ShortName(Expression);
            for (const TCHAR* Family : Families)
            {
                if (Name.StartsWith(Family)) { return EColourRead::Refused; }
            }
            if (Refused.Contains(Name)) { return EColourRead::Refused; }
            const EColourRead* const Kind = Kinds.Find(Name);
            if (!Kind) { return {}; }
            // Under a vertex shader the place, the screen and the camera are the baking's own.
            if (bVertex && (*Kind == EColourRead::Screen || Name == TEXT("CameraPositionWS"))) { return EColourRead::Refused; }
            return *Kind;
        }

        /** Walks a graph and notes what it reads of the surface. */
        struct FWalk
        {
            FColourReads Reads;

            /** Walk everything upstream of an input into this. Of material attributes only the one asked for is followed: a
             *  car's glass bends what lies behind it by the camera, and its colour does not. Of a called function only what feeds the output in use counts,
             *  and only the inputs of the call that it reads (the body of an imported glTF material makes the normal beside
             *  the colour, and takes the camera's direction for it); of a static switch, the side in use; of a layer stack,
             *  every layer and blend the material (or instance) has.
             *  @param Material  Whose graph it is, the instance when one is asked about: it can have layers of its own.
             *  @param Start     The input.
             *  @param Wanted    Of an input that carries material attributes, the one to follow. */
            void Walk(const UMaterialInterface& Material, const FExpressionInput& Start, const FGuid& Wanted)
            {
                // Inside a called function: the call it was entered by, and the place that call itself is in (-1: the material).
                struct FCall
                {
                    const UMaterialExpressionMaterialFunctionCall* Node = nullptr;
                    int32 In = INDEX_NONE;
                    bool operator==(const FCall& Other) const = default;
                };
                using FAt = TTuple<UMaterialExpression*, int32 /*output*/, int32 /*into Calls*/, EVia, FGuid /*attribute*/>;
                TArray<FCall> Calls;
                TArray<FAt> Open = { FAt(Start.Expression, Start.OutputIndex, INDEX_NONE, EVia::Pixel, Wanted) };
                TSet<FAt> Seen;
                bool bInLayers = false;
                const UMaterial* const Base = Material.GetMaterial();
                while (Open.Num() > 0)
                {
                    const FAt At = Open.Pop();
                    auto [E, Output, In, Via, Attribute] = At;
                    bool bSeen = false;
                    Seen.Add(At, &bSeen);
                    if (!E || bSeen) { continue; }
                    if (const TOptional<EColourRead> Read = ReadOf(*E, Via); Read && E->Desc != AtBothEnds)
                    {
                        FString Name = TurnsToCamera(*E) ? CameraTurn : ShortName(*E);
                        const UMaterialExpressionLocalPosition* const Local = Cast<UMaterialExpressionLocalPosition>(E);
                        if (Local && Local->LocalOrigin == ELocalPositionOrigin::Primitive) { Name = PlaceInComponent; }
                        if (E->IsA<UMaterialExpressionScalarParameter>() || E->IsA<UMaterialExpressionVectorParameter>())
                        {
                            Name += FromObjectData;
                        }
                        if (*Read == EColourRead::Refused && Via == EVia::Vertex) { Name += TEXT(" in the vertex shader"); }
                        Reads.Kinds.Add(Name, *Read);
                    }
                    Reads.bVertexColour |= E->IsA<UMaterialExpressionVertexColor>();
                    if (E->IsA<UMaterialExpressionVertexInterpolator>()) { Via = EVia::Vertex; }
                    WalkCustomizedUV(*Base, *E, Via, Open);
                    if (WalkAttribute(*E, Output, In, Via, Attribute, Open)) { continue; }

                    if (const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(E))
                    {
                        UMaterialExpression* const Gives = Call->FunctionOutputs.IsValidIndex(Output)
                            ? Call->FunctionOutputs[Output].ExpressionOutput : nullptr;
                        if (Gives)
                        {
                            const int32 Inside = Calls.AddUnique(FCall{ Call, In });
                            Open.Add(FAt(Gives, 0, Inside, Via, Attribute));
                            continue;   // its inputs: from the function's own input nodes, below
                        }
                    }
                    if (E->IsA<UMaterialExpressionFunctionInput>() && Calls.IsValidIndex(In))
                    {
                        const FCall Entered = Calls[In];
                        const FFunctionExpressionInput* const Given = Entered.Node->FunctionInputs.FindByPredicate(
                            [E = E](const FFunctionExpressionInput& Input) { return Input.ExpressionInput == E; });
                        if (Given && Given->Input.Expression)
                        {
                            Open.Add(FAt(Given->Input.Expression, Given->Input.OutputIndex, Entered.In, Via, Attribute));
                            continue;   // wired: not its own preview, which GetInput gives
                        }
                    }
                    // Of a static switch, the side the material draws. Both sides where that is not known, and of every switch
                    // met once a layer is entered: a layer's parameters go by its place in the stack, not by name alone.
                    auto SideOf = [&](const FExpressionInput& A, const FExpressionInput& B, const bool bOn)
                    {
                        const FExpressionInput& Side = bOn ? A : B;
                        Open.Add(FAt(Side.Expression, Side.OutputIndex, In, Via, Attribute));
                    };
                    bool bOn = false;
                    FGuid Unused;
                    const UMaterialExpressionStaticSwitchParameter* const Switch = Cast<UMaterialExpressionStaticSwitchParameter>(E);
                    if (Switch && !Switch->DynamicBranch && !bInLayers &&
                        Material.GetStaticSwitchParameterValue(FHashedMaterialParameterInfo(Switch->ParameterName), bOn, Unused))
                    {
                        SideOf(Switch->A, Switch->B, bOn);
                        continue;
                    }
                    if (const UMaterialExpressionStaticSwitch* const Fixed = Cast<UMaterialExpressionStaticSwitch>(E); Fixed && !bInLayers)
                    {
                        // Its own tick, or what is wired to it, through the inputs of the functions around it.
                        TOptional<bool> Value;
                        const UMaterialExpression* From = Fixed->Value.Expression;
                        if (!From) { Value = Fixed->DefaultValue; }
                        for (int32 Call = In, Steps = 0; From && !Value && Steps < 32; ++Steps)
                        {
                            if (const UMaterialExpressionStaticBool* Bool = Cast<UMaterialExpressionStaticBool>(From)) { Value = Bool->Value; }
                            else if (const UMaterialExpressionStaticBoolParameter* Named = Cast<UMaterialExpressionStaticBoolParameter>(From))
                            {
                                if (!Material.GetStaticSwitchParameterValue(FHashedMaterialParameterInfo(Named->ParameterName), bOn, Unused)) { break; }
                                Value = bOn;
                            }
                            else if (const UMaterialExpressionFunctionInput* Pin = Cast<UMaterialExpressionFunctionInput>(From))
                            {
                                const FFunctionExpressionInput* const Given = !Calls.IsValidIndex(Call) ? nullptr : Calls[Call].Node->FunctionInputs.FindByPredicate(
                                    [Pin](const FFunctionExpressionInput& Input) { return Input.ExpressionInput == Pin; });
                                if (Given && Given->Input.Expression)
                                {
                                    From = Given->Input.Expression;
                                    Call = Calls[Call].In;
                                }
                                else { From = Pin->Preview.Expression; }
                            }
                            else { break; }
                        }
                        if (Value)
                        {
                            SideOf(Fixed->A, Fixed->B, *Value);
                            continue;
                        }
                    }
                    // How sharp a texture is read (a mip level, the coordinates' derivatives) moves no mean.
                    const UMaterialExpressionTextureSample* const Sample = Cast<UMaterialExpressionTextureSample>(E);
                    for (int32 i = 0; FExpressionInput* Input = E->GetInput(i); ++i)
                    {
                        if (Sample && (Input == &Sample->MipValue || Input == &Sample->CoordinatesDX || Input == &Sample->CoordinatesDY
                            || Input == &Sample->AutomaticViewMipBiasValue)) { continue; }
                        Open.Add(FAt(Input->Expression, Input->OutputIndex, In, Via, Attribute));
                    }
                    if (const UMaterialExpressionNamedRerouteUsage* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(E))
                    {
                        Open.Add(FAt(Usage->Declaration, 0, In, Via, Attribute));
                    }
                    else if (const UMaterialExpressionComposite* Composite = Cast<UMaterialExpressionComposite>(E))
                    {
                        Open.Add(FAt(Composite->OutputExpressions, 0, In, Via, Attribute));   // collapsed nodes: all they give out
                    }
                    else if (const UMaterialExpressionMaterialAttributeLayers* Stack = Cast<UMaterialExpressionMaterialAttributeLayers>(E))
                    {
                        bInLayers = true;
                        FMaterialLayersFunctions Own;
                        TArray<UMaterialFunctionInterface*> Functions = Stack->DefaultLayers.Layers;
                        Functions.Append(Stack->DefaultLayers.Blends);
                        if (Material.GetMaterialLayers(Own))
                        {
                            Functions = Own.Layers;
                            Functions.Append(Own.Blends);
                        }
                        for (UMaterialFunctionInterface* Function : Functions)
                        {
                            const UMaterialFunction* const Body = Function ? Function->GetBaseFunction() : nullptr;
                            if (!Body) { continue; }
                            for (UMaterialExpression* Inner : Body->GetExpressions())
                            {
                                if (Inner && Inner->IsA<UMaterialExpressionFunctionOutput>()) { Open.Add(FAt(Inner, 0, INDEX_NONE, Via, Attribute)); }
                            }
                        }
                    }
                }
            }

        private:
            /** The attribute a pin of that name carries ("BaseColor"); not valid for none. */
            static FGuid AttributeNamed(FString Name)
            {
                Name.RemoveSpacesInline();
                for (const EMaterialProperty Property : { MP_BaseColor, MP_OpacityMask, MP_Normal, MP_Roughness, MP_Metallic, MP_Specular, MP_Opacity,
                    MP_EmissiveColor, MP_AmbientOcclusion, MP_SubsurfaceColor })
                {
                    if (FMaterialAttributeDefinitionMap::GetAttributeName(Property) == Name) { return FMaterialAttributeDefinitionMap::GetID(Property); }
                }
                return FGuid();
            }

            /** Go on from a node that makes, changes, mixes or takes apart material attributes, along the one asked for.
             *  @return False for any other node, and where it is not known which is asked for: all its inputs then. */
            template <class FOpen>
            static bool WalkAttribute(UMaterialExpression& E, const int32 Output, const int32 In, const EVia Via, const FGuid& Attribute, FOpen& Open)
            {
                auto Go = [&](const FExpressionInput& Input, const FGuid& Of) { Open.Emplace(Input.Expression, Input.OutputIndex, In, Via, Of); };
                if (const UMaterialExpressionGetMaterialAttributes* Get = Cast<UMaterialExpressionGetMaterialAttributes>(&E))
                {
                    Go(Get->MaterialAttributes, Get->AttributeGetTypes.IsValidIndex(Output - 1) ? Get->AttributeGetTypes[Output - 1] : Attribute);
                    return true;
                }
                if (const UMaterialExpressionBreakMaterialAttributes* Break = Cast<UMaterialExpressionBreakMaterialAttributes>(&E))
                {
                    Go(Break->MaterialAttributes, E.Outputs.IsValidIndex(Output) ? AttributeNamed(E.Outputs[Output].OutputName.ToString()) : FGuid());
                    return true;
                }
                if (!Attribute.IsValid()) { return false; }
                if (const UMaterialExpressionSetMaterialAttributes* Set = Cast<UMaterialExpressionSetMaterialAttributes>(&E))
                {
                    const int32 Pin = Set->AttributeSetTypes.IndexOfByKey(Attribute) + 1;   // 0: the attributes it changes
                    if (Set->Inputs.IsValidIndex(Pin) && Pin > 0 && Set->Inputs[Pin].Expression) { Go(Set->Inputs[Pin], FGuid()); }
                    else if (Set->Inputs.Num() > 0) { Go(Set->Inputs[0], Attribute); }
                    return true;
                }
                if (const UMaterialExpressionBlendMaterialAttributes* Blend = Cast<UMaterialExpressionBlendMaterialAttributes>(&E))
                {
                    Go(Blend->A, Attribute);
                    Go(Blend->B, Attribute);
                    Go(Blend->Alpha, FGuid());
                    return true;
                }
                if (E.IsA<UMaterialExpressionMakeMaterialAttributes>())
                {
                    for (int32 i = 0; const FExpressionInput* Input = E.GetInput(i); ++i)
                    {
                        if (AttributeNamed(E.GetInputName(i).ToString()) != Attribute) { continue; }
                        Go(*Input, FGuid());
                        return true;
                    }
                }
                return false;
            }

            /** A texture coordinate the material makes in its vertex shader is read by every node that names it. */
            template <class FOpen>
            static void WalkCustomizedUV(const UMaterial& Base, const UMaterialExpression& E, const EVia Via, FOpen& Open)
            {
                int32 Index = INDEX_NONE;
                if (const UMaterialExpressionTextureCoordinate* UV = Cast<UMaterialExpressionTextureCoordinate>(&E)) { Index = UV->CoordinateIndex; }
                else if (const UMaterialExpressionTextureSample* Sample = Cast<UMaterialExpressionTextureSample>(&E))
                {
                    if (!Sample->Coordinates.Expression) { Index = Sample->ConstCoordinate; }
                }
                if (Index < 0 || Index >= FMath::Min(Base.NumCustomizedUVs, 8) || Via == EVia::Vertex) { return; }
                UMaterialEditorOnlyData* const Data = const_cast<UMaterial&>(Base).GetEditorOnlyData();
                const FExpressionInput* Input = &Data->CustomizedUVs[Index];
                if (Base.bUseMaterialAttributes)
                {
                    const UMaterialExpressionMakeMaterialAttributes* const Make =
                        Cast<UMaterialExpressionMakeMaterialAttributes>(Data->MaterialAttributes.Expression);
                    Input = Make ? &Make->CustomizedUVs[Index] : nullptr;
                }
                if (Input && Input->Expression) { Open.Emplace(Input->Expression, Input->OutputIndex, INDEX_NONE, EVia::Vertex, FGuid()); }
            }
        };

        /** What feeds a material's cut-out (Opacity Mask), the material's attributes when it has those. */
        const FExpressionInput& CutOutOf(const UMaterial& Material)
        {
            UMaterialEditorOnlyData* const Data = const_cast<UMaterial&>(Material).GetEditorOnlyData();
            return Material.bUseMaterialAttributes ? static_cast<const FExpressionInput&>(Data->MaterialAttributes) : Data->OpacityMask;
        }
    }

    FColourReads ReadsOf(const UMaterialInterface& Material)
    {
        FWalk Walk;
        const UMaterial* const Base = Material.GetMaterial();
        if (const FExpressionInput* const Own = Base ? Branch::SwitchInputOf(*Base, TEXT("OwnBaseColor")) : nullptr)
        {
            Walk.Walk(Material, *Own, FGuid());
        }
        if (Base && Material.GetBlendMode() == BLEND_Masked && !Walk.Reads.Has(EColourRead::Refused))
        {
            Walk.Walk(Material, CutOutOf(*Base), FMaterialAttributeDefinitionMap::GetID(MP_OpacityMask));
            Walk.Reads.bOfCutOut = Walk.Reads.Has(EColourRead::Refused);
        }
        return MoveTemp(Walk.Reads);
    }
}
#endif

#if WITH_EDITOR
namespace RS::Thermal::Colour
{
    namespace
    {
        constexpr int32 GridSide = 128;                     // points along one side of the picture
        constexpr int32 NumPoints = GridSide * GridSide;
        constexpr int32 PictureSide = 2 * GridSide;         // a point fills 2 x 2 texels
        constexpr int32 MostPlaces = 1024;                  // instances the points are spread over; of more, a fair choice
        constexpr int32 MostPlacesOfObjects = 256;          // the same where each component needs a draw of its own
        constexpr float MostMoved = 0.05f;                  // a mean that hangs on something not known by more is none
        constexpr double StepCm = 0.2;                      // from pixel to pixel on a point: well above what a float holds of a place
        constexpr int32 Channels = 6;                       // texture coordinates the baking hands on

        /** One slot's triangles in one mesh, at the finest level of detail that is loaded. */
        struct FSurface
        {
            const FStaticMeshVertexBuffers* Buffers = nullptr;
            const FColorVertexBuffer* Colours = nullptr;
            TArray<uint32> Corners;                         // three a triangle
            FVector FacingArea = FVector::ZeroVector;       // the area it shows along each axis, both ways, unscaled
            TArray<TPair<FVector, TArray<double>>> Areas;   // each triangle's, by the scales met

            FVector Corner(const int32 Triangle, const int32 Which) const
            {
                return FVector(Buffers->PositionVertexBuffer.VertexPosition(Corners[3 * Triangle + Which]));
            }

            const TArray<double>& AreasAt(const FVector& Scale)
            {
                for (const TPair<FVector, TArray<double>>& Known : Areas) { if (Known.Key == Scale) { return Known.Value; } }
                if (Areas.Num() == 8) { Areas.RemoveAt(0); }
                TArray<double>& Out = Areas.Emplace_GetRef(Scale, TArray<double>()).Value;
                Out.SetNumUninitialized(Corners.Num() / 3);
                for (int32 i = 0; i < Out.Num(); ++i)
                {
                    const FVector A = Corner(i, 0) * Scale;
                    Out[i] = 0.5 * FVector::CrossProduct(Corner(i, 1) * Scale - A, Corner(i, 2) * Scale - A).Size();
                }
                return Out;
            }
        };

        /** One mesh in the world with the slot, one instance of it. */
        struct FPlace
        {
            const UMeshComponent* Component = nullptr;
            FSurface* Surface = nullptr;
            FTransform ToWorld;
        };

        /** Everything the material is on. */
        struct FPlaces
        {
            TArray<FPlace> All;
            TArray<TUniquePtr<FSurface>> Surfaces;
            bool bInstances = false;
            /** Of each custom number of the instances: the least, the mean and the most. */
            TArray<FVector3f> InstanceData;
        };

        TUniquePtr<FSurface> SurfaceOf(const UMeshComponent& Component, const int32 Slot)
        {
            TUniquePtr<FSurface> Out = MakeUnique<FSurface>();
            if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(&Component))
            {
                const UStaticMesh* const Mesh = Static->GetStaticMesh();
                const FStaticMeshRenderData* const Data = Mesh && !Mesh->IsCompiling() ? Mesh->GetRenderData() : nullptr;
                const int32 Level = Data ? Data->GetCurrentFirstLODIdx(0) : INDEX_NONE;
                if (!Data || !Data->LODResources.IsValidIndex(Level)) { return nullptr; }
                const FStaticMeshLODResources& LOD = Data->LODResources[Level];
                const FIndexArrayView Index = LOD.IndexBuffer.GetArrayView();
                Out->Buffers = &LOD.VertexBuffers;
                Out->Colours = Static->LODData.IsValidIndex(Level) && Static->LODData[Level].OverrideVertexColors
                    ? Static->LODData[Level].OverrideVertexColors : &LOD.VertexBuffers.ColorVertexBuffer;
                for (const FStaticMeshSection& Section : LOD.Sections)
                {
                    if (Section.MaterialIndex != Slot) { continue; }
                    const uint32 End = FMath::Min<uint32>(Section.FirstIndex + 3 * Section.NumTriangles, Index.Num());
                    for (uint32 i = Section.FirstIndex; i < End; ++i) { Out->Corners.Add(Index[i]); }
                }
            }
            else if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(&Component))
            {
                const USkinnedAsset* const Mesh = Skinned->GetSkinnedAsset();
                const FSkeletalMeshRenderData* const Data = Mesh && !Mesh->IsCompiling() ? Mesh->GetResourceForRendering() : nullptr;
                const int32 Level = Data ? Data->CurrentFirstLODIdx : INDEX_NONE;
                if (!Data || !Data->LODRenderData.IsValidIndex(Level)) { return nullptr; }
                const FSkeletalMeshLODRenderData& LOD = Data->LODRenderData[Level];
                const FRawStaticIndexBuffer16or32Interface* const Index = LOD.MultiSizeIndexContainer.IsIndexBufferValid()
                    ? LOD.MultiSizeIndexContainer.GetIndexBuffer() : nullptr;
                if (!Index) { return nullptr; }
                Out->Buffers = &LOD.StaticVertexBuffers;
                Out->Colours = &LOD.StaticVertexBuffers.ColorVertexBuffer;
                const FSkeletalMeshLODInfo* const Info = Mesh->GetLODInfo(Level);
                for (int32 s = 0; s < LOD.RenderSections.Num(); ++s)
                {
                    const FSkelMeshRenderSection& Section = LOD.RenderSections[s];
                    const bool bMapped = Info && Info->LODMaterialMap.IsValidIndex(s) && Info->LODMaterialMap[s] != INDEX_NONE;
                    if ((bMapped ? Info->LODMaterialMap[s] : Section.MaterialIndex) != Slot) { continue; }
                    const uint32 End = FMath::Min<uint32>(Section.BaseIndex + 3 * Section.NumTriangles, Index->Num());
                    for (uint32 i = Section.BaseIndex; i < End; ++i) { Out->Corners.Add(Index->Get(i)); }
                }
            }
            const FPositionVertexBuffer* const Positions = Out->Buffers ? &Out->Buffers->PositionVertexBuffer : nullptr;
            if (!Positions || !Positions->GetVertexData() || !Out->Buffers->StaticMeshVertexBuffer.GetTangentData() || Out->Corners.Num() < 3) { return nullptr; }
            if (Out->Colours && (Out->Colours->GetNumVertices() < Positions->GetNumVertices() || !Out->Colours->GetVertexData())) { Out->Colours = nullptr; }
            for (int32 i = 0; i < Out->Corners.Num() / 3; ++i)
            {
                const FVector A = Out->Corner(i, 0);
                Out->FacingArea += 0.5 * FVector::CrossProduct(Out->Corner(i, 1) - A, Out->Corner(i, 2) - A).GetAbs();
            }
            return Out;
        }

        FPlaces PlacesOf(const TArray<UMeshComponent*>& Components, const TArray<int32>& Slots)
        {
            FPlaces Out;
            // In the order of their names: the editor lists a partitioned world's actors in the order it loaded them.
            TArray<TPair<FString, int32>> Order;
            for (int32 i = 0; i < FMath::Min(Components.Num(), Slots.Num()); ++i)
            {
                if (Components[i]) { Order.Emplace(Components[i]->GetPathName() + FString::Printf(TEXT(":%d"), Slots[i]), i); }
            }
            Order.Sort();
            TMap<TTuple<const UObject*, int32, const void*>, FSurface*> Known;
            TArray<double> Sums;
            int64 Counted = 0;
            for (const TPair<FString, int32>& Next : Order)
            {
                const UMeshComponent* const Component = Components[Next.Value];
                const int32 Slot = Slots[Next.Value];
                const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Component);
                const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(Component);
                const UObject* const Mesh = Static ? static_cast<const UObject*>(Static->GetStaticMesh()) : Skinned ? Skinned->GetSkinnedAsset() : nullptr;
                if (!Mesh) { continue; }
                const void* const Painted = Static && Static->LODData.Num() > 0 ? Static->LODData[0].OverrideVertexColors : nullptr;
                const TTuple<const UObject*, int32, const void*> Key(Mesh, Slot, Painted);
                FSurface* Surface = nullptr;
                if (FSurface** const Found = Known.Find(Key)) { Surface = *Found; }
                else
                {
                    TUniquePtr<FSurface> Made = SurfaceOf(*Component, Slot);
                    Surface = Made.Get();
                    if (Made) { Out.Surfaces.Add(MoveTemp(Made)); }
                    Known.Add(Key, Surface);
                }
                if (!Surface) { continue; }
                const UInstancedStaticMeshComponent* const Many = Cast<UInstancedStaticMeshComponent>(Component);
                if (!Many)
                {
                    Out.All.Add({ Component, Surface, Component->GetComponentTransform() });
                    continue;
                }
                Out.bInstances = true;
                for (int32 i = 0; i < Many->GetInstanceCount(); ++i)
                {
                    FTransform ToWorld;
                    if (Many->GetInstanceTransform(i, ToWorld, /*bWorldSpace*/ true)) { Out.All.Add({ Component, Surface, ToWorld }); }
                }
                const int32 Floats = Many->NumCustomDataFloats;
                if (Floats < 1 || Many->PerInstanceSMCustomData.Num() < Floats * Many->GetInstanceCount()) { continue; }
                while (Out.InstanceData.Num() < Floats)
                {
                    Out.InstanceData.Emplace(MAX_flt, 0.0f, -MAX_flt);
                    Sums.Add(0.0);
                }
                for (int32 i = 0; i < Floats * Many->GetInstanceCount(); ++i)
                {
                    const float Value = Many->PerInstanceSMCustomData[i];
                    FVector3f& Range = Out.InstanceData[i % Floats];
                    Range.X = FMath::Min(Range.X, Value);
                    Range.Z = FMath::Max(Range.Z, Value);
                    Sums[i % Floats] += Value;
                }
                Counted += Many->GetInstanceCount();
            }
            // Its own sum would do for each; one count serves all where every component has as many numbers, which is the rule.
            for (int32 i = 0; i < Sums.Num(); ++i)
            {
                FVector3f& Range = Out.InstanceData[i];
                Range.Y = Counted > 0 ? FMath::Clamp(static_cast<float>(Sums[i] / Counted), Range.X, Range.Z) : Range.X;
            }
            return Out;
        }

        /** A point on a surface, as the material sees it there. */
        struct FPoint
        {
            const FPlace* On = nullptr;
            FVector Place = FVector::ZeroVector;
            FVector Normal = FVector::UpVector, Tangent = FVector::ForwardVector;
            float BinormalSign = 1.0f;
            FVector2f UV[Channels];
            /** From a pixel to the next, across and down the picture: a small real step on the surface, so that what a graph
             *  works out from screen derivatives (a normal from the place and the coordinates) comes out as on the mesh. */
            FVector Step[2];
            FVector2f StepUV[Channels][2];
            FLinearColor Colour = FLinearColor::White;
        };

        TArray<FPoint> PointsOn(FPlaces& Places, const int32 Most)
        {
            FRandomStream Random(20260619);   // the same scene gives the same number
            // Of more places than are drawn, a choice by each one's area. NOTE: that area is estimated from what the mesh shows
            // along its axes, exact for a box; the points below go by the real one, so the estimate moves no mean.
            struct FChosen { int32 Place; double Weight; };
            TArray<FChosen> Chosen;
            if (Places.All.Num() <= Most)
            {
                for (int32 i = 0; i < Places.All.Num(); ++i) { Chosen.Add({ i, 1.0 }); }
            }
            else
            {
                TArray<double> Guess;
                Guess.Reserve(Places.All.Num());
                double Sum = 0.0;
                for (const FPlace& Place : Places.All)
                {
                    const FVector S = Place.ToWorld.GetScale3D().GetAbs();
                    Guess.Add(FVector::DotProduct(Place.Surface->FacingArea, FVector(S.Y * S.Z, S.X * S.Z, S.X * S.Y)));
                    Sum += Guess.Last();
                }
                for (const int32 i : SpreadByArea(Guess, Most, Random)) { Chosen.Add({ i, Sum / (Most * Guess[i]) }); }
            }
            TArray<double> Areas;
            for (const FChosen& One : Chosen)
            {
                const FPlace& Place = Places.All[One.Place];
                double Sum = 0.0;
                for (const double Area : Place.Surface->AreasAt(Place.ToWorld.GetScale3D())) { Sum += Area; }
                Areas.Add(Sum * One.Weight);
            }
            TArray<FPoint> Out;
            Out.Reserve(NumPoints);
            const TArray<int32> Of = SpreadByArea(Areas, NumPoints, Random);
            for (int32 First = 0; First < Of.Num();)
            {
                int32 End = First;
                while (End < Of.Num() && Of[End] == Of[First]) { ++End; }
                const FPlace& Place = Places.All[Chosen[Of[First]].Place];
                const FSurface& Surface = *Place.Surface;
                const FStaticMeshVertexBuffer& Vertices = Surface.Buffers->StaticMeshVertexBuffer;
                const int32 UVs = FMath::Clamp<int32>(Vertices.GetNumTexCoords(), 0, Channels);
                const FVector Scale = Place.ToWorld.GetScale3D();
                const USplineMeshComponent* const Spline = Cast<USplineMeshComponent>(Place.Component);
                // A place on the mesh as the world has it, bent along a spline first.
                auto ToWorld = [&Place, Spline](FVector At)
                {
                    if (Spline)
                    {
                        const int32 Axis = Spline->GetForwardAxis();
                        const FTransform Slice = Spline->CalcSliceTransform(At[Axis]);
                        At[Axis] = 0.0;
                        At = Slice.TransformPosition(At);
                    }
                    return Place.ToWorld.TransformPosition(At);
                };
                for (const int32 Triangle : SpreadByArea(Place.Surface->AreasAt(Scale), End - First, Random))
                {
                    const float Root = FMath::Sqrt(Random.FRand()), Along = Random.FRand();
                    const float Share[3] = { 1.0f - Root, Root * (1.0f - Along), Root * Along };
                    FPoint& P = Out.AddDefaulted_GetRef();
                    P.On = &Place;
                    FVector At = FVector::ZeroVector, Normal = FVector::ZeroVector, Tangent = FVector::ZeroVector;
                    FVector2f UV[Channels] = {};
                    FVector4f Colour(0.0f, 0.0f, 0.0f, 0.0f);
                    for (int32 c = 0; c < 3; ++c)
                    {
                        const uint32 V = Surface.Corners[3 * Triangle + c];
                        const FVector4f Z = Vertices.VertexTangentZ(V);
                        At += Surface.Corner(Triangle, c) * Share[c];
                        Normal += FVector(FVector3f(Z)) * Share[c];
                        Tangent += FVector(FVector3f(Vertices.VertexTangentX(V))) * Share[c];
                        if (c == 0) { P.BinormalSign = Z.W < 0.0f ? -1.0f : 1.0f; }
                        for (int32 k = 0; k < UVs; ++k) { UV[k] += Vertices.GetVertexUV(V, k) * Share[c]; }
                        if (Surface.Colours)
                        {
                            const FColor Raw = Surface.Colours->VertexColor(V);
                            Colour += FVector4f(Raw.R, Raw.G, Raw.B, Raw.A) * Share[c];
                        }
                    }
                    // A mesh with fewer coordinates than the material reads gives its last for the rest, as the engine does.
                    for (int32 k = 0; k < Channels; ++k) { P.UV[k] = UVs > 0 ? UV[FMath::Min(k, UVs - 1)] : FVector2f::ZeroVector; }
                    if (Surface.Colours)
                    {
                        // NOTE: the baking packs a colour as sRGB and the shader reads the bytes as they are: decoded here, they
                        // come out as the mesh has them.
                        P.Colour = FLinearColor(FColor(FMath::RoundToInt32(Colour.X), FMath::RoundToInt32(Colour.Y),
                                                       FMath::RoundToInt32(Colour.Z), FMath::RoundToInt32(Colour.W)));
                    }
                    if (Spline)
                    {
                        const FTransform Slice = Spline->CalcSliceTransform(At[Spline->GetForwardAxis()]);
                        Normal = Slice.TransformVectorNoScale(Normal);
                        Tangent = Slice.TransformVectorNoScale(Tangent);
                    }
                    // Turned, not stretched: the engine's vertex shader does no more to a normal (GetTangentToLocal, the
                    // matrix without its scale).
                    const FVector Signs = Scale.GetSignVector();
                    P.Place = ToWorld(At);
                    P.Normal = Place.ToWorld.TransformVectorNoScale(Normal * Signs).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
                    P.Tangent = Place.ToWorld.TransformVectorNoScale(Tangent * Signs).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
                    // The steps to the next pixels, in the triangle's own plane, as seen from its lit side: across and then down
                    // make up its normal. And how far the texture coordinates go with them.
                    const FVector Corner = ToWorld(Surface.Corner(Triangle, 0));
                    const FVector E1 = ToWorld(Surface.Corner(Triangle, 1)) - Corner, E2 = ToWorld(Surface.Corner(Triangle, 2)) - Corner;
                    const FVector Plane = FVector::CrossProduct(E1, E2);
                    const FVector Up = (FVector::DotProduct(Plane, P.Normal) < 0.0 ? -Plane : Plane).GetSafeNormal(UE_SMALL_NUMBER, P.Normal);
                    P.Step[0] = StepCm * E1.GetSafeNormal(UE_SMALL_NUMBER, P.Tangent);
                    P.Step[1] = FVector::CrossProduct(Up, P.Step[0]);
                    for (int32 d = 0; d < 2; ++d)
                    {
                        const double Whole = FMath::Max(Plane.SizeSquared(), UE_DOUBLE_SMALL_NUMBER);
                        const float A = static_cast<float>(FVector::DotProduct(FVector::CrossProduct(P.Step[d], E2), Plane) / Whole);
                        const float B = static_cast<float>(FVector::DotProduct(FVector::CrossProduct(E1, P.Step[d]), Plane) / Whole);
                        for (int32 k = 0; k < Channels; ++k)
                        {
                            const int32 Own = FMath::Min(k, UVs - 1);
                            auto At0 = [&](const int32 c) { return Vertices.GetVertexUV(Surface.Corners[3 * Triangle + c], Own); };
                            P.StepUV[k][d] = UVs > 0 ? A * (At0(1) - At0(0)) + B * (At0(2) - At0(0)) : FVector2f::ZeroVector;
                        }
                    }
                }
                First = End;
            }
            // Which point lies where in the picture is chance: its places stand for the places of a screen.
            for (int32 i = Out.Num() - 1; i > 0; --i) { Out.Swap(i, Random.RandRange(0, i)); }
            return Out;
        }

        /** What counts as one object for the graph: nothing (it asks no such thing), a component, or each instance of one. */
        enum class EObjects : uint8 { None, Components, Instances };

        /** What the baking draws on: one mesh, or one for each object. */
        struct FMadeMeshes
        {
            TArray<TUniquePtr<FMeshDescription>> Meshes;
            TArray<TUniquePtr<FMeshData>> Settings;
        };

        FMadeMeshes MadeMeshesOf(const TArray<FPoint>& Points, const EObjects By)
        {
            FMadeMeshes Out;
            TMap<const void*, TArray<int32>> Groups;
            for (int32 i = 0; i < Points.Num(); ++i)
            {
                const FPlace* const On = Points[i].On;
                Groups.FindOrAdd(By == EObjects::None ? nullptr : By == EObjects::Components ? static_cast<const void*>(On->Component) : On).Add(i);
            }
            for (const TPair<const void*, TArray<int32>>& Group : Groups)
            {
                const FPlace& On = *Points[Group.Value[0]].On;
                FMeshDescription& Mesh = *Out.Meshes.Add_GetRef(MakeUnique<FMeshDescription>());
                FMeshData& Data = *Out.Settings.Add_GetRef(MakeUnique<FMeshData>());
                if (By != EObjects::None) { Data.PrimitiveData.Emplace(On.Component); }
                if (By == EObjects::Instances) { Data.PrimitiveData->LocalToWorld = On.ToWorld.ToMatrixWithScale(); }
                const FMatrix ToWorld = By != EObjects::None ? Data.PrimitiveData->LocalToWorld : FMatrix::Identity;
                const FMatrix ToLocal = ToWorld.Inverse(), TurnBack = ToWorld.GetMatrixWithoutScale().GetTransposed();
                FStaticMeshAttributes Attributes(Mesh);
                Attributes.Register();
                TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
                UVs.SetNumChannels(Channels);
                TVertexAttributesRef<FVector3f> Places = Attributes.GetVertexPositions();
                TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals(), Tangents = Attributes.GetVertexInstanceTangents();
                TVertexInstanceAttributesRef<float> Signs = Attributes.GetVertexInstanceBinormalSigns();
                TVertexInstanceAttributesRef<FVector4f> Colours = Attributes.GetVertexInstanceColors();
                const int32 Num = Group.Value.Num();
                Mesh.ReserveNewVertices(4 * Num);
                Mesh.ReserveNewVertexInstances(6 * Num);
                Mesh.ReserveNewTriangles(2 * Num);
                const FPolygonGroupID Polygons = Mesh.CreatePolygonGroup();
                Data.MeshDescription = &Mesh;
                Data.MaterialIndices = { Polygons.GetValue() };
                Data.CustomTextureCoordinates.Reserve(6 * Num);
                for (const int32 i : Group.Value)
                {
                    const FPoint& P = Points[i];
                    // Two pixels a side with the point in the middle: a corner is one step off it each way.
                    auto Side = [](const int32 Corner, const int32 d) { return (d == 0 ? Corner & 1 : Corner >> 1) == 0 ? -1.0f : 1.0f; };
                    FVertexID Corner[4];
                    for (int32 c = 0; c < 4; ++c)
                    {
                        Corner[c] = Mesh.CreateVertex();
                        Places[Corner[c]] = FVector3f(FVector(ToLocal.TransformPosition(P.Place + Side(c, 0) * P.Step[0] + Side(c, 1) * P.Step[1])));
                    }
                    // NOTE: the baking takes a normal through the inverse of the whole matrix, scale and all, and the shader back
                    // through the turn alone. What it is given makes up for that.
                    const FVector3f Normal(FVector(ToWorld.TransformVector(FVector(TurnBack.TransformVector(P.Normal)))));
                    const FVector3f Tangent(FVector(ToWorld.TransformVector(FVector(TurnBack.TransformVector(P.Tangent)))));
                    const FVector2D At(i % GridSide, i / GridSide);
                    static constexpr int32 Quad[6] = { 0, 2, 1, 2, 3, 1 };   // the order of the baking's own square
                    TArray<FVertexInstanceID, TInlineAllocator<3>> Triangle;
                    for (const int32 q : Quad)
                    {
                        const FVertexInstanceID V = Mesh.CreateVertexInstance(Corner[q]);
                        Normals[V] = Normal;
                        Tangents[V] = Tangent;
                        Signs[V] = P.BinormalSign;
                        Colours[V] = FVector4f(P.Colour);
                        for (int32 k = 0; k < Channels; ++k) { UVs.Set(V, k, P.UV[k] + Side(q, 0) * P.StepUV[k][0] + Side(q, 1) * P.StepUV[k][1]); }
                        Data.CustomTextureCoordinates.Add((At + FVector2D(q & 1, q >> 1)) / GridSide);
                        Triangle.Add(V);
                        if (Triangle.Num() == 3)
                        {
                            Mesh.CreateTriangle(Polygons, Triangle);
                            Triangle.Reset();
                        }
                    }
                }
            }
            return Out;
        }

        /** What the baking gave. */
        struct FPicture
        {
            TArray<FColor> Colours, CutOut;
            bool bLinear = false;

            float Mean(const float ClipValue) const { return Branch::MeanVisibleLuminance(Colours, bLinear, CutOut, ClipValue); }

            /** How far the means of its halves are apart, left and right or top and bottom, whichever is more. */
            float HalvesApart(const float ClipValue) const
            {
                float Out = 0.0f;
                for (const bool bAcross : { true, false })
                {
                    FPicture Half[2];
                    for (int32 i = 0; i < Colours.Num(); ++i)
                    {
                        FPicture& H = Half[(bAcross ? i % PictureSide : i / PictureSide) * 2 / PictureSide];
                        H.Colours.Add(Colours[i]);
                        if (CutOut.Num() > 0) { H.CutOut.Add(CutOut[i]); }
                    }
                    Half[0].bLinear = Half[1].bLinear = bLinear;
                    const float A = Half[0].Mean(ClipValue), B = Half[1].Mean(ClipValue);
                    Out = FMath::Max(Out, A < 0.0f || B < 0.0f ? 1.0f : FMath::Abs(A - B));
                }
                return Out;
            }
        };

        /** Draw a material's colour (and its cut-out) on a canvas, or on the baking's own flat square, one tile of the texture
         *  coordinates. The switch's flag is off in this view, so the colour is the material's own. The cut-out is drawn beside
         *  the colour, not applied to it: the module's own masked draw cuts at 0.5, whatever the material's clip value.
         *  @return False when it baked nothing. */
        bool Draw(UMaterialInterface& Material, const bool bMasked, const FMadeMeshes* Canvas, FPicture& Out)
        {
            IMaterialBakingModule* const Baking = FModuleManager::Get().LoadModulePtr<IMaterialBakingModule>(TEXT("MaterialBaking"));
            if (!Baking) { return false; }
            // The square is small, so each texture is read at a low mip, which is a mean already; a cut-out's shape needs finer
            // texels than a mean does.
            const FIntPoint Size = Canvas ? FIntPoint(PictureSide, PictureSide) : bMasked ? FIntPoint(512, 512) : FIntPoint(128, 128);
            FMaterialData Settings;
            Settings.Material = &Material;
            Settings.PropertySizes.Add(MP_BaseColor, Size);
            if (bMasked) { Settings.PropertySizes.Add(MP_OpacityMask, Size); }
            Settings.bPerformBorderSmear = false;
            Settings.bPerformShrinking = false;
            FMeshData Square;
            TArray<FMeshData*> Meshes;
            if (Canvas) { for (const TUniquePtr<FMeshData>& Mesh : Canvas->Settings) { Meshes.Add(Mesh.Get()); } }
            else { Meshes.Add(&Square); }
            TArray<FMaterialData*> Materials;
            Materials.Init(&Settings, Meshes.Num());
            FBakeOutput Output;   // one for all: every mesh is drawn into the same picture
            Baking->BakeMaterials(Materials, Meshes, Output);
            Out.Colours = Output.PropertyData.FindRef(MP_BaseColor);
            Out.CutOut = Output.PropertyData.FindRef(MP_OpacityMask);
            Out.bLinear = Output.PropertyIsLinearColor.FindRef(MP_BaseColor);
            return Out.Colours.Num() == Size.X * Size.Y && (!bMasked || Out.CutOut.Num() == Out.Colours.Num());
        }

        /** Draw until the picture has come to rest: a virtual texture is read from the tiles that are there, coarse ones until the
         *  finer that a draw asks for have come in. */
        bool DrawSettled(UMaterialInterface& Material, const bool bMasked, const FMadeMeshes* Canvas, const float ClipValue, FPicture& Out)
        {
            if (!Draw(Material, bMasked, Canvas, Out)) { return false; }
            const FMaterialResource* const Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
            const bool bTiles = Resource && Resource->GetUniformVirtualTextureExpressions().Num() > 0;
            for (int32 i = 0; bTiles && i < 12; ++i)
            {
                const float Before = Out.Mean(ClipValue);
                if (!Draw(Material, bMasked, Canvas, Out)) { return false; }
                if (FMath::Abs(Out.Mean(ClipValue) - Before) < 0.0005f) { break; }
            }
            return true;
        }

        const FName AngleParameter(TEXT("RsMeasureAngle")), DistanceParameter(TEXT("RsMeasureDistance")), RandomParameter(TEXT("RsMeasureRandom")),
            ObjectDataParameter(TEXT("RsMeasureObjectData")), ObjectDataUseParameter(TEXT("RsMeasureObjectDataUse"));
        FName DataParameter(const int32 Index, const bool bVector) { return FName(*FString::Printf(TEXT("RsMeasureData%d%s"), Index, bVector ? TEXT("V") : TEXT(""))); }

        /** A copy of a material in which what no drawing knows (EColourRead::Assumed) is a parameter, so that it can be drawn at
         *  both ends, and the place in the mesh is worked out from the place in the world: the baking gives its picture's for it. Only its own graph and the plain functions it calls are rewritten, not a function instance or a layer. */
        class FCopy
        {
        public:
            TStrongObjectPtr<UMaterial> Material;
            /** The parameters that stand for an instance's custom data: which number, and what it is where an instance has none. */
            TMap<FName, TPair<int32, FLinearColor>> InstanceData;

            explicit FCopy(const UMaterial& Original)
            {
                UMaterial* const Copy = DuplicateObject<UMaterial>(&Original, GetTransientPackage());
                Copy->ClearFlags(RF_Public | RF_Standalone);
                Material.Reset(Copy);
                TArray<FExpressionInput*> Pins;
                for (int32 p = 0; p < MP_MAX; ++p)
                {
                    if (FExpressionInput* const Pin = Copy->GetExpressionInputForProperty(static_cast<EMaterialProperty>(p))) { Pins.Add(Pin); }
                }
                Rewrite(Copy, Copy->GetExpressionCollection(), Pins);
                Copy->UpdateCachedExpressionData();
                Copy->CacheShaders(EMaterialShaderPrecompileMode::None);   // the baking compiles what it draws with, no other pass is
            }

            /** The copy with an instance's own switches, blend mode and values, its parameters to be set.
             *  @return Null for a kind of instance that cannot be copied. */
            UMaterialInstanceDynamic* InstanceOf(UMaterialInterface& Drawn) const
            {
                UMaterialInterface* Parent = Material.Get();
                if (Drawn.IsA<UMaterialInstance>())
                {
                    UMaterialInstanceConstant* const Own = NewObject<UMaterialInstanceConstant>(GetTransientPackage());
                    Own->SetParentEditorOnly(Material.Get(), /*RecacheShader*/ false);
                    FStaticParameterSet Switches;
                    const FMaterialResource* const Resource = Drawn.GetMaterialResource(GMaxRHIShaderPlatform);
                    if (!Resource) { return nullptr; }
                    Resource->GetStaticParameterSet(Switches);
                    FMaterialInstanceBasePropertyOverrides Overrides;
                    Overrides.bOverride_BlendMode = Drawn.GetBlendMode() != Material->GetBlendMode();
                    Overrides.BlendMode = Drawn.GetBlendMode();
                    // Its own context: the default one makes every render state of the level again, and nothing there draws this.
                    FMaterialUpdateContext Nothing(static_cast<FMaterialUpdateContext::EOptions::Type>(0));
                    Own->UpdateStaticPermutation(Switches, Overrides, /*bForceStaticPermutationUpdate*/ false, &Nothing);
                    Parent = Own;
                }
                UMaterialInstanceDynamic* const Out = UMaterialInstanceDynamic::Create(Parent, GetTransientPackage());
                if (Out && Drawn.IsA<UMaterialInstance>()) { Out->K2_CopyMaterialInstanceParameters(&Drawn, /*bQuickParametersOnly*/ false); }
                return Out;
            }

        private:
            TMap<const UMaterialFunctionInterface*, UMaterialFunction*> Functions;   // null: used as it is

            static bool IsReplaced(const UMaterialExpression* E)
            {
                const TOptional<EColourRead> Read = E ? ReadOf(*E, EVia::Pixel) : TOptional<EColourRead>();
                return Read && (*Read == EColourRead::Assumed || (*Read == EColourRead::Object && (E->IsA<UMaterialExpressionLocalPosition>()
                    || E->IsA<UMaterialExpressionScalarParameter>() || E->IsA<UMaterialExpressionVectorParameter>())));
            }

            /** A called function rewritten, or null when nothing in it has to be. */
            UMaterialFunction* FunctionFor(UMaterialFunctionInterface* Called)
            {
                if (!Called || Called->GetClass() != UMaterialFunction::StaticClass()) { return nullptr; }
                if (UMaterialFunction** const Known = Functions.Find(Called)) { return *Known; }
                Functions.Add(Called, nullptr);
                UMaterialFunction* const Original = CastChecked<UMaterialFunction>(Called);
                bool bRewrite = false;
                for (UMaterialExpression* E : Original->GetExpressions())
                {
                    const UMaterialExpressionMaterialFunctionCall* const Call = Cast<UMaterialExpressionMaterialFunctionCall>(E);
                    bRewrite |= IsReplaced(E) || (Call && FunctionFor(Call->MaterialFunction));
                }
                if (!bRewrite) { return nullptr; }
                UMaterialFunction* const Copy = DuplicateObject<UMaterialFunction>(Original, GetTransientPackage());
                Copy->ClearFlags(RF_Public | RF_Standalone);
                Rewrite(Copy, Copy->GetExpressionCollection(), {});
                Functions[Called] = Copy;
                return Copy;
            }

            void Rewrite(UObject* Graph, FMaterialExpressionCollection& Collection, const TArray<FExpressionInput*>& Pins)
            {
                const TArray<UMaterialExpression*> Before(Collection.Expressions);
                auto Add = [Graph, &Collection]<class T>(T*)
                {
                    T* const E = NewObject<T>(Graph);
                    E->Material = Cast<UMaterial>(Graph);
                    E->Function = Cast<UMaterialFunction>(Graph);
                    E->UpdateMaterialExpressionGuid(true, false);
                    Collection.AddExpression(E);
                    return E;
                };
                auto Number = [&Add](const FName Name, const float Default)
                {
                    UMaterialExpressionScalarParameter* const E = Add((UMaterialExpressionScalarParameter*)nullptr);
                    E->ParameterName = Name;
                    E->DefaultValue = Default;
                    E->UpdateParameterGuid(true, false);
                    return E;
                };
                auto Code = [&Add](const TCHAR* Text, const ECustomMaterialOutputType Gives, const TArray<TPair<const TCHAR*, FExpressionInput>>& Inputs)
                {
                    UMaterialExpressionCustom* const E = Add((UMaterialExpressionCustom*)nullptr);
                    E->Code = Text;
                    E->OutputType = Gives;
                    E->Inputs.Reset();
                    for (const TPair<const TCHAR*, FExpressionInput>& Input : Inputs)
                    {
                        FCustomInput& In = E->Inputs.AddDefaulted_GetRef();
                        In.InputName = Input.Key;
                        In.Input = Input.Value;
                    }
                    return E;
                };
                auto From = [](UMaterialExpression* E) { FExpressionInput In; In.Connect(0, E); return In; };
                auto Or = [&From](const FExpressionInput& Own, UMaterialExpression* Else) { return Own.Expression ? Own : From(Else); };
                UMaterialExpression* Normal = nullptr;
                UMaterialExpression* ToCamera = nullptr;
                // Toward the camera: the normal leant toward the tangent by the angle.
                auto NeedView = [&]()
                {
                    if (ToCamera) { return; }
                    Normal = Add((UMaterialExpressionVertexNormalWS*)nullptr);
                    ToCamera = Code(TEXT("float3 Side = T - N * dot(T, N);\n")
                        TEXT("Side = dot(Side, Side) > 1.0e-6 ? normalize(Side) : normalize(cross(N, abs(N.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0)));\n")
                        TEXT("return N * cos(radians(Angle)) + Side * sin(radians(Angle));"), CMOT_Float3,
                        { { TEXT("N"), From(Normal) }, { TEXT("T"), From(Add((UMaterialExpressionVertexTangentWS*)nullptr)) },
                          { TEXT("Angle"), From(Number(AngleParameter, 0.0f)) } });
                };
                for (UMaterialExpression* E : Before)
                {
                    if (UMaterialExpressionMaterialFunctionCall* const Call = Cast<UMaterialExpressionMaterialFunctionCall>(E))
                    {
                        if (UMaterialFunction* const Function = FunctionFor(Call->MaterialFunction)) { Call->SetMaterialFunction(Function); }
                        continue;
                    }
                    if (!IsReplaced(E)) { continue; }
                    UMaterialExpression* Instead = nullptr;
                    if (E->IsA<UMaterialExpressionLocalPosition>())
                    {
                        UMaterialExpressionTransformPosition* const ToMesh = Add((UMaterialExpressionTransformPosition*)nullptr);
                        ToMesh->Input.Connect(0, Add((UMaterialExpressionWorldPosition*)nullptr));
                        ToMesh->TransformSourceType = TRANSFORMPOSSOURCE_World;
                        ToMesh->TransformType = TRANSFORMPOSSOURCE_Local;
                        Instead = ToMesh;
                    }
                    else if (E->IsA<UMaterialExpressionScalarParameter>() || E->IsA<UMaterialExpressionVectorParameter>())
                    {
                        // The object's own number as the map has it, or an end in its place.
                        E->Desc = AtBothEnds;
                        FExpressionInput Own;
                        Own.Expression = E;   // no mask: all four numbers of a vector
                        Instead = Code(TEXT("return Use > 0.5 ? End : Own;"), E->IsA<UMaterialExpressionVectorParameter>() ? CMOT_Float4 : CMOT_Float1,
                            { { TEXT("Own"), Own }, { TEXT("End"), From(Number(ObjectDataParameter, 0.0f)) }, { TEXT("Use"), From(Number(ObjectDataUseParameter, 0.0f)) } });
                    }
                    else if (E->IsA<UMaterialExpressionPerInstanceRandom>()) { Instead = Number(RandomParameter, 0.0f); }
                    else if (E->IsA<UMaterialExpressionPixelDepth>()) { Instead = Number(DistanceParameter, 1000.0f); }
                    else if (const UMaterialExpressionPerInstanceCustomData* One = Cast<UMaterialExpressionPerInstanceCustomData>(E))
                    {
                        if (!One->DefaultValue.Expression)
                        {
                            const FName Name = DataParameter(One->DataIndex, false);
                            Instead = Number(Name, One->ConstDefaultValue);
                            InstanceData.Add(Name, { One->DataIndex, FLinearColor(One->ConstDefaultValue, 0.0f, 0.0f) });
                        }
                    }
                    else if (const UMaterialExpressionPerInstanceCustomData3Vector* Three = Cast<UMaterialExpressionPerInstanceCustomData3Vector>(E))
                    {
                        if (!Three->DefaultValue.Expression)
                        {
                            UMaterialExpressionVectorParameter* const V = Add((UMaterialExpressionVectorParameter*)nullptr);
                            V->ParameterName = DataParameter(Three->DataIndex, true);
                            V->DefaultValue = Three->ConstDefaultValue;
                            V->UpdateParameterGuid(true, false);
                            InstanceData.Add(V->ParameterName, { static_cast<int32>(Three->DataIndex), Three->ConstDefaultValue });
                            Instead = V;
                        }
                    }
                    else if (E->IsA<UMaterialExpressionCameraVectorWS>())
                    {
                        NeedView();
                        Instead = ToCamera;
                    }
                    else if (E->IsA<UMaterialExpressionCameraPositionWS>())
                    {
                        NeedView();
                        UMaterialExpressionMultiply* const Off = Add((UMaterialExpressionMultiply*)nullptr);
                        Off->A.Connect(0, ToCamera);
                        Off->B.Connect(0, Number(DistanceParameter, 1000.0f));
                        UMaterialExpressionAdd* const At = Add((UMaterialExpressionAdd*)nullptr);
                        At->A.Connect(0, Add((UMaterialExpressionWorldPosition*)nullptr));
                        At->B.Connect(0, Off);
                        Instead = At;
                    }
                    else if (const UMaterialExpressionReflectionVectorWS* Mirror = Cast<UMaterialExpressionReflectionVectorWS>(E))
                    {
                        NeedView();
                        Instead = Code(TEXT("float3 M = normalize(N); return 2.0 * dot(M, V) * M - V;"), CMOT_Float3,
                            { { TEXT("N"), Or(Mirror->CustomWorldNormal, Normal) }, { TEXT("V"), From(ToCamera) } });
                    }
                    else if (const UMaterialExpressionFresnel* Fresnel = Cast<UMaterialExpressionFresnel>(E))
                    {
                        NeedView();
                        auto Constant = [&](const FExpressionInput& Own, const float Value)
                        {
                            return Own.Expression ? Own : From(Code(*FString::Printf(TEXT("return %f;"), Value), CMOT_Float1, {}));
                        };
                        Instead = Code(TEXT("return lerp(pow(max(abs(1.0 - max(0.0, dot(N, V))), 0.0001), Exponent), 1.0, Base);"), CMOT_Float1,
                            { { TEXT("N"), Or(Fresnel->Normal, Normal) }, { TEXT("V"), From(ToCamera) },
                              { TEXT("Exponent"), Constant(Fresnel->ExponentIn, Fresnel->Exponent) },
                              { TEXT("Base"), Constant(Fresnel->BaseReflectFractionIn, Fresnel->BaseReflectFraction) } });
                    }
                    else if (const UMaterialExpressionTransform* Turn = Cast<UMaterialExpressionTransform>(E))
                    {
                        // The camera's own axes, right, up and forward, of one that looks straight at the point.
                        NeedView();
                        const bool bToWorld = Turn->TransformType == TRANSFORM_World;
                        Instead = Code(bToWorld
                            ? TEXT("float3 F = -V, R = normalize(cross(abs(F.z) < 0.99 ? float3(0, 0, 1) : float3(1, 0, 0), F)), U = cross(F, R);\nreturn D.x * R + D.y * U + D.z * F;")
                            : TEXT("float3 F = -V, R = normalize(cross(abs(F.z) < 0.99 ? float3(0, 0, 1) : float3(1, 0, 0), F)), U = cross(F, R);\nreturn float3(dot(D, R), dot(D, U), dot(D, F));"),
                            CMOT_Float3, { { TEXT("D"), Turn->Input }, { TEXT("V"), From(ToCamera) } });
                    }
                    if (!Instead) { continue; }
                    // Every wire from it, its channel mask kept.
                    auto Move = [E, Instead](FExpressionInput& Input)
                    {
                        if (Input.Expression == E) { Input.Expression = Instead; Input.OutputIndex = 0; }
                    };
                    for (UMaterialExpression* Reader : TArray<UMaterialExpression*>(Collection.Expressions))
                    {
                        if (Reader == Instead) { continue; }   // it may read the one it stands for
                        for (int32 i = 0; FExpressionInput* Input = Reader->GetInput(i); ++i) { Move(*Input); }
                    }
                    for (FExpressionInput* Pin : Pins) { Move(*Pin); }
                }
            }
        };

        /** The last base material's copy: the scene tool asks about a base and then about its instances. */
        const FCopy& CopyOf(const UMaterial& Base)
        {
            static TUniquePtr<FCopy> Last;
            static TWeakObjectPtr<const UMaterial> LastOf;
            static FGuid LastState;
            if (!Last || LastOf.Get() != &Base || LastState != Base.StateId)
            {
                Last.Reset();
                Last = MakeUnique<FCopy>(Base);
                LastOf = &Base;
                LastState = Base.StateId;
            }
            return *Last;
        }

        /** One thing that is not known: how it is called, which reads hang on it, and how to set it to its place 0, 1 or 2: the
         *  one it is taken at, and the ends (or an end and a place between). */
        struct FUnknown
        {
            FString Called;
            TArray<FString> Reads;
            TFunction<void(UMaterialInstanceDynamic&, int32)> Set;
        };

        TArray<FUnknown> UnknownsOf(const FColourReads& Reads, const FPlaces& Places, const FCopy& Copy)
        {
            TArray<FUnknown> Out;
            auto One = [&Out](const TCHAR* Called, TArray<FString>&& Of, const FName Parameter, const float Taken, const float A, const float B)
            {
                Out.Add({ Called, MoveTemp(Of), [=](UMaterialInstanceDynamic& M, const int32 Place)
                    { M.SetScalarParameterValue(Parameter, Place == 0 ? Taken : Place == 1 ? A : B); } });
            };
            auto Reads1 = [&Reads](TArray<FString> Names)
            {
                Names.RemoveAll([&Reads](const FString& Name) { return !Reads.Kinds.Contains(Name); });
                return Names;
            };
            // One that is no instance of many has the number 0 and no data, and the baking gives it both.
            if (TArray<FString> R = Reads1({ TEXT("PerInstanceRandom") }); R.Num() > 0 && Places.bInstances)
            {
                One(TEXT("an instance's random number, 0 to 1"), MoveTemp(R), RandomParameter, 0.0f, 0.37f, 1.0f);
            }
            // NOTE: from 0 to 1 whatever the map's instances have, and further where they do: a crowd's or a traffic's numbers are
            // given while the game runs (a car's paint), and the map's own copies of it have none.
            if (TArray<FString> R = Reads1({ TEXT("PerInstanceCustomData"), TEXT("PerInstanceCustomData3Vector") }); R.Num() > 0 && Places.bInstances)
            {
                Out.Add({ TEXT("the instances' custom data, 0 to 1 at least"), MoveTemp(R), [Data = Places.InstanceData, Of = Copy.InstanceData](UMaterialInstanceDynamic& M, const int32 Place)
                {
                    for (const TPair<FName, TPair<int32, FLinearColor>>& Parameter : Of)
                    {
                        FLinearColor Value;
                        for (int32 c = 0; c < 4; ++c)
                        {
                            const int32 i = Parameter.Value.Key + c;
                            const bool bHas = Data.IsValidIndex(i);
                            Value.Component(c) = Place == 0 ? (bHas ? Data[i].Y : Parameter.Value.Value.Component(c))
                                : Place == 1 ? FMath::Min(bHas ? Data[i].X : 0.0f, 0.0f) : FMath::Max(bHas ? Data[i].Z : 1.0f, 1.0f);
                        }
                        if (Parameter.Key.ToString().EndsWith(TEXT("V"))) { M.SetVectorParameterValue(Parameter.Key, Value); }
                        else { M.SetScalarParameterValue(Parameter.Key, Value.R); }
                    }
                } });
            }
            if (Reads1({ FString(TEXT("ScalarParameter")) + FromObjectData, FString(TEXT("VectorParameter")) + FromObjectData }).Num() > 0)
            {
                // Taken as each object has it. The parameter stays in the copy's graph; the note on it says that it is dealt with (FWalk).
                Out.Add({ TEXT("the object's custom data, 0 to 1"), { FString(TEXT("ScalarParameter")) + FromObjectData, FString(TEXT("VectorParameter")) + FromObjectData },
                    [](UMaterialInstanceDynamic& M, const int32 Place)
                    {
                        M.SetScalarParameterValue(ObjectDataUseParameter, Place == 0 ? 0.0f : 1.0f);
                        M.SetScalarParameterValue(ObjectDataParameter, Place == 2 ? 1.0f : 0.0f);
                    } });
            }
            if (TArray<FString> R = Reads1({ TEXT("Fresnel"), TEXT("CameraVectorWS"), TEXT("ReflectionVectorWS"), TEXT("CameraPositionWS"), CameraTurn }); R.Num() > 0)
            {
                One(TEXT("the side it is looked at from, face on to 60 degrees"), MoveTemp(R), AngleParameter, 0.0f, 40.0f, 60.0f);
            }
            if (TArray<FString> R = Reads1({ TEXT("PixelDepth"), TEXT("CameraPositionWS") }); R.Num() > 0)
            {
                One(TEXT("the camera's distance, 1 to 100 m"), MoveTemp(R), DistanceParameter, 1000.0f, 100.0f, 10000.0f);
            }
            return Out;
        }
    }
}
#endif

float RS::Thermal::Branch::MeanVisibleLuminance(TConstArrayView<FColor> Colours, const bool bLinear,
                                                TConstArrayView<FColor> CutOut, const float ClipValue)
{
    double Sum = 0.0;
    int64 Visible = 0;
    for (int32 i = 0; i < Colours.Num(); ++i)
    {
        if (CutOut.IsValidIndex(i) && CutOut[i].R / 255.0f < ClipValue) { continue; }
        const FLinearColor L = bLinear ? Colours[i].ReinterpretAsLinear() : FLinearColor(Colours[i]);
        Sum += 0.2126 * L.R + 0.7152 * L.G + 0.0722 * L.B;   // the shader's weights (ThermalSide.ush)
        ++Visible;
    }
    return Visible > 0 ? static_cast<float>(Sum / Visible) : -1.0f;
}

#if WITH_EDITOR
ERsColourMeasure URsThermalBranchPinLibrary::MeanOwnColour(UMaterialInterface* Material, const TArray<UMeshComponent*>& Components,
                                                           const TArray<int32>& Slots, float& OutMean, FString& OutAssumed, FString& OutWhy)
{
    using namespace RS::Thermal::Colour;
    OutMean = -1.0f;
    OutAssumed.Reset();
    OutWhy.Reset();
    auto Say = [&](const ERsColourMeasure Answer, FString&& Why) { OutMean = -1.0f; OutWhy = MoveTemp(Why); return Answer; };
    const UMaterial* const Base = Material ? Material->GetMaterial() : nullptr;
    if (!Base) { return Say(ERsColourMeasure::Failed, TEXT("no material")); }
    if (!RS::Thermal::Branch::SwitchInputOf(*Base, TEXT("OwnBaseColor")))
    {
        return Say(ERsColourMeasure::Failed, TEXT("no MF_SensorSwitch call with its OwnBaseColor wired"));
    }
    // The graph first: what it says of the colour holds whether or not this editor can draw it.
    const FColourReads Reads = ReadsOf(*Material);
    if (Reads.Has(EColourRead::Refused))
    {
        return Say(ERsColourMeasure::NotMeasurable, FString::Printf(TEXT("its %s reads what cannot be drawn on made points (%s)"),
            Reads.bOfCutOut ? TEXT("cut-out") : TEXT("colour"), *Reads.Names(EColourRead::Refused)));
    }
    FPlaces Places = PlacesOf(Components, Slots);
    const bool bOnSurfaces = Places.All.Num() > 0;
    if (!bOnSurfaces && Reads.Kinds.Num() > 0)
    {
        TArray<FString> Names;
        Reads.Kinds.GetKeys(Names);
        Names.Sort();
        return Say(ERsColourMeasure::NotMeasurable, FString::Printf(TEXT("its colour depends on the surface it is on (%s), and it was given none"),
            *FString::Join(Names, TEXT(", "))));
    }
    if (!FApp::CanEverRender()) { return Say(ERsColourMeasure::Failed, TEXT("this editor draws nothing (-nullrhi)")); }
    // NOTE: the baking module reads the material's compiled resource without asking whether there is one (engine
    // ExportMaterialProxy.h, FExportMaterialProxy): a material made in memory and never compiled crashed the editor there.
    if (!Material->GetMaterialResource(GMaxRHIShaderPlatform)) { return Say(ERsColourMeasure::Failed, TEXT("it was never compiled")); }

    const bool bMasked = Material->GetBlendMode() == BLEND_Masked;
    const float ClipValue = Material->GetOpacityMaskClipValue();
    FPicture Picture;
    if (!bOnSurfaces)
    {
        if (!DrawSettled(*Material, bMasked, nullptr, ClipValue, Picture)) { return Say(ERsColourMeasure::Failed, TEXT("the engine baked no colour")); }
        OutMean = Picture.Mean(ClipValue);
        if (OutMean < 0.0f) { return Say(ERsColourMeasure::NotMeasurable, TEXT("its cut-out leaves nothing of one texture tile")); }
        if (Reads.bVertexColour) { OutAssumed = TEXT("the vertex colour, taken as white: it was given no surface"); }
        return ERsColourMeasure::Measured;
    }

    // NOTE: a graph that asks for an instance's own space gets each as an object by itself, one that asks what the object is gets
    // the component, as the pixel shader does: not both at once where one component has many.
    const bool bInMesh = Reads.Kinds.Contains(PlaceInMesh), bPlaceInside = bInMesh || Reads.Kinds.Contains(PlaceInComponent);
    int32 OfObjects = 0;
    for (const TPair<FString, EColourRead>& Read : Reads.Kinds) { OfObjects += Read.Value == EColourRead::Object ? 1 : 0; }
    if (bInMesh && OfObjects > 1 && Places.bInstances)
    {
        return Say(ERsColourMeasure::NotMeasurable, FString::Printf(TEXT("its colour reads an instance's own space and its component's (%s)"),
            *Reads.Names(EColourRead::Object)));
    }
    const EObjects By = bInMesh ? EObjects::Instances : OfObjects > 0 ? EObjects::Components : EObjects::None;
    const TArray<FPoint> Points = PointsOn(Places, By != EObjects::None ? MostPlacesOfObjects : MostPlaces);
    if (Points.Num() != NumPoints) { return Say(ERsColourMeasure::NotMeasurable, TEXT("the surfaces it is on have no area")); }
    const FMadeMeshes Canvas = MadeMeshesOf(Points, By);
    const bool bCopy = bPlaceInside || Reads.Has(EColourRead::Assumed) || Reads.Names(EColourRead::Object).Contains(FromObjectData);
    if (!bCopy)
    {
        if (!DrawSettled(*Material, bMasked, &Canvas, ClipValue, Picture)) { return Say(ERsColourMeasure::Failed, TEXT("the engine baked no colour")); }
        OutMean = Picture.Mean(ClipValue);
        if (OutMean < 0.0f) { return Say(ERsColourMeasure::NotMeasurable, TEXT("its cut-out leaves nothing of its surfaces")); }
    }
    // What is not known, at the place it is taken at and then each by itself at two more: how far the mean moves.
    float Moved = 0.0f;
    TArray<FString> Said;
    if (Reads.Kinds.Contains(NoDecal)) { Said.Add(TEXT("no decal lies on it")); }
    if (bCopy)
    {
        const FCopy& Rewritten = CopyOf(*Base);
        const TArray<FUnknown> Unknowns = UnknownsOf(Reads, Places, Rewritten);
        UMaterialInstanceDynamic* const Copy = Rewritten.InstanceOf(*Material);
        const TStrongObjectPtr<UMaterialInstanceDynamic> Held(Copy);
        if (!Copy || !Copy->GetMaterialResource(GMaxRHIShaderPlatform)) { return Say(ERsColourMeasure::Failed, TEXT("no copy of it could be made")); }
        const FColourReads Left = ReadsOf(*Copy);
        TArray<FString> Gone;
        if (bPlaceInside) { Gone = { PlaceInMesh, PlaceInComponent }; }
        for (const FUnknown& Unknown : Unknowns)
        {
            Gone.Append(Unknown.Reads);
            Unknown.Set(*Copy, 0);
        }
        for (const FString& Name : Gone)
        {
            if (Left.Kinds.Contains(Name))
            {
                return Say(ERsColourMeasure::NotMeasurable, FString::Printf(
                    TEXT("its colour reads %s where it cannot be replaced (a function instance, a layer, a computed default)"), *Name));
            }
        }
        if (!DrawSettled(*Copy, bMasked, &Canvas, ClipValue, Picture)) { return Say(ERsColourMeasure::Failed, TEXT("the engine baked no colour")); }
        const float Taken = Picture.Mean(ClipValue);
        for (const FUnknown& Unknown : Unknowns)
        {
            float Least = Taken, Most = Taken;
            for (const int32 Place : { 1, 2 })
            {
                FPicture Other;
                Unknown.Set(*Copy, Place);
                if (!DrawSettled(*Copy, bMasked, &Canvas, ClipValue, Other)) { return Say(ERsColourMeasure::Failed, TEXT("the engine baked no colour")); }
                const float Mean = Other.Mean(ClipValue);
                Least = FMath::Min(Least, Mean);
                Most = FMath::Max(Most, Mean);
            }
            Unknown.Set(*Copy, 0);
            Moved += Least < 0.0f ? 1.0f : Most - Least;
            Said.Add(FString::Printf(TEXT("%s: %.3f"), *Unknown.Called, Most - Least));
        }
        OutMean = Taken;
        if (OutMean < 0.0f) { return Say(ERsColourMeasure::NotMeasurable, TEXT("its cut-out leaves nothing of its surfaces")); }
    }
    if (Reads.Has(EColourRead::Screen))
    {
        const float Apart = Picture.HalvesApart(ClipValue);
        Moved += Apart;
        Said.Add(FString::Printf(TEXT("the place on the screen, one half and the other: %.3f"), Apart));
    }
    if (Moved > MostMoved)
    {
        return Say(ERsColourMeasure::NotMeasurable, FString::Printf(TEXT("its mean colour (%.3f) hangs on what is not known here (%s)"),
            OutMean, *FString::Join(Said, TEXT("; "))));
    }
    OutAssumed = FString::Join(Said, TEXT("; "));
    return ERsColourMeasure::Measured;
}
#endif
