#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Serialization/ObjectWriter.h"   // BranchSettingsHash
#include "Hash/CityHash.h"
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "CameraSensors/Segmentation/Thermal/ThermalPictureLoops.h"   // the decode, radiance and heating-rate loops
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/SensorWorldSubsystem.h"   // the world hands out the private numbers and holds the labels (RS ADR-0051)
#include "Control/LandscapeGrassControl.h"  // ADR-0036: the frame's landscape-grass record
#include "Control/VertexMotionHoldSubsystem.h"  // ADR-0055: Config.bDisableWorldPositionOffset, the world's hold
#include "LandscapeProxy.h"                  // ADR-0036: a landscape keeps its member levels while grass is owned
#include "Landscape.h"                       // branch mode: a streaming proxy's main landscape actor
#include "LandscapeComponent.h"              // branch mode: a landscape component's materials, its Nanite switch
#include "Components/HierarchicalInstancedStaticMeshComponent.h"   // branch mode: the landscape grass components
#include "Materials/MaterialInstanceConstant.h"
#include "Thermal/SlotKeyResolve.h"     // ResolveOverrideSlotIndices — per-slot override keying (ADR-0022)
#include "Thermal/MaterialTypeId.h"     // debug_material_type A-channel codec (ADR-0023)
#include "Thermal/ThermalEquilibrium.h" // RS::Thermal::IsotropicPatternMean
#include "Thermal/ThermalLevelKeys.h"   // the level-key vocabulary (MakeClassKey … MakeLandscapeKey)
#include "Thermal/ThermalRenderSet.h"  // the per-capture render-set accumulator
#include "Thermal/ThermalBranchTable.h"     // branch mode's table
#include "Thermal/ThermalBranchSettings.h"  // branch mode's row slot and view bit
#include "Thermal/ThermalBranchPins.h"     // branch mode: a switched pin that still compiles its constant
#include "Thermal/ThermalNonSurface.h"     // effects, sprites, the sky: never drawn as a surface
#include "Interfaces/Interface_PostProcessVolume.h"   // branch mode: the view's user flags from the volumes
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/LogCategories.h"
#include "UObject/ConstructorHelpers.h"
#include "EngineUtils.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"   // branch mode: the left-out list
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/UObjectIterator.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Components/StaticMeshComponent.h"   // ResolveMeshAsset — static mesh asset (ADR-0022 rung 2)
#include "Components/SkeletalMeshComponent.h" // ResolveMeshAsset — skeletal mesh asset (ADR-0022 rung 2)
#include "Components/InstancedStaticMeshComponent.h" // usage-flag guard
#include "Components/SplineMeshComponent.h"          // usage-flag guard
#include "Components/MaterialBillboardComponent.h"   // a sprite: hidden from the thermal pass
#include "Materials/MaterialInterface.h"             // usage-flag guard
#include "Materials/Material.h"                      // GetUsageByFlag — pure read, no auto-fixup
#include "Materials/MaterialInstanceDynamic.h"
#include "MaterialCachedData.h"                      // ADR-0055: a slot that shifts its depth (IsDepthShifting)
#include "MaterialShared.h"                          // branch mode: IsTranslucentBlendMode
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "HAL/IConsoleManager.h"
#include "Core/PixelParallel.h"     // RS::ForEachPixelParallel — the per-pixel export loops
#include "RenderingThread.h"   // StageTiming mode 2: drain the render thread
#include "RHICommandList.h"    // StageTiming mode 2: block until the GPU is idle
#include <limits>

namespace
{
    /** The material usage UE demands before it will render this component type with a
     *  given material, or false when no special usage applies (a plain static mesh).
     *
     *  Mirrors the engine's own gate rather than approximating it — see the Ref at the
     *  call site. Order matters: USplineMeshComponent and UInstancedStaticMeshComponent
     *  both derive from UStaticMeshComponent, and HISM derives from ISM, so the most
     *  derived test must come first.
     *
     *  NOTE: geometry collections, Niagara and cloth have their own MATUSAGE_* flags and
     *  are NOT covered here — each lives behind a module RS does not depend on. They will
     *  fail the same silent way if a scene ever puts them in front of a thermal sensor.
     */
    bool RequiredThermalPassUsage(const UMeshComponent* Mesh, EMaterialUsage& OutUsage)
    {
        if (!Mesh) { return false; }
        if (Mesh->IsA<USkeletalMeshComponent>())        { OutUsage = MATUSAGE_SkeletalMesh;          return true; }
        if (Mesh->IsA<USplineMeshComponent>())          { OutUsage = MATUSAGE_SplineMesh;            return true; }
        if (Mesh->IsA<UInstancedStaticMeshComponent>()) { OutUsage = MATUSAGE_InstancedStaticMeshes; return true; }
        return false;
    }

    // NOTE: the thermal stage report. See ThermalStageTiming.h for what each
    // stage covers and why mode 2 is for the Gpu* stages only.
    TAutoConsoleVariable<int32> CVarThermalStageTiming(
        TEXT("rs.Thermal.StageTiming"),
        0,
        TEXT("Thermal capture stage report. 0 = off; 1 = one 'ThermalStageTiming:' log line ")
        TEXT("per PerformCapture (game-thread ms per stage + swap counts); 2 = also drain the render thread + ")
        TEXT("GPU after each render pass and book the wait to gpu_<pass> (serialises CPU and GPU: its other ")
        TEXT("numbers are not representative)."),
        ECVF_Default);

    // ADR-0055: the true-depth check of the material pass (RenderTrueDepthPicture). Read at every capture.
    TAutoConsoleVariable<int32> CVarThermalTrueDepth(
        TEXT("rs.Thermal.TrueDepth"),
        1,
        TEXT("Material-mode thermal: 1 = before the material swap each thermal sensor renders a distance picture with ")
        TEXT("the scene's own materials, and the pass drops a pixel whose distance does not match it (leaf cards keep ")
        TEXT("their holes, see-through slots exempt); 0 = no distance picture and no check (the pass stays two-sided)."),
        ECVF_Default);
    TAutoConsoleVariable<int32> CVarThermalBranchSwitch(
        TEXT("rs.Thermal.Branch.Switch"),
        1,
        TEXT("Branch mode: 1 = the thermal capture adds its bit to its view's user flags, which turns the scene ")
        TEXT("materials' thermal side on (the default); 0 = it does not, so the picture is the materials' own unlit look. ")
        TEXT("0 is a negative control for tests: such a picture holds no thermal value."),
        ECVF_Default);
    // TODO(thermal-branch): a test switch; delete it when branch mode replaces material mode.
    TAutoConsoleVariable<int32> CVarThermalBranchReplacesMaterial(
        TEXT("rs.Thermal.Branch.ReplacesMaterialMode"),
        0,
        TEXT("A test switch for branch mode: 1 = every thermal sensor that asks for material mode runs in branch mode ")
        TEXT("instead, at its start and whenever its source mode is set to material later, with one line in the log each ")
        TEXT("time; 0 = off (the default). For running scenes saved in material mode in branch mode from the engine's start: ")
        TEXT("-ini:Engine:[ConsoleVariables]:rs.Thermal.Branch.ReplacesMaterialMode=1 on the launch line."),
        ECVF_Default);
    TAutoConsoleVariable<float> CVarThermalTrueDepthAbsTolCm(
        TEXT("rs.Thermal.TrueDepth.AbsTolCm"),
        0.5f,
        TEXT("The true-depth check's absolute tolerance, cm: a pixel is dropped where |its depth - the distance ")
        TEXT("picture| > max(AbsTolCm, RelTol * its depth)."),
        ECVF_Default);
    TAutoConsoleVariable<float> CVarThermalTrueDepthRelTol(
        TEXT("rs.Thermal.TrueDepth.RelTol"),
        0.0005f,
        TEXT("The true-depth check's relative tolerance (times the pixel's depth); see rs.Thermal.TrueDepth.AbsTolCm."),
        ECVF_Default);
    TAutoConsoleVariable<int32> CVarThermalTrueDepthHold(
        TEXT("rs.Thermal.TrueDepth.HoldMovingMeshes"),
        1,
        TEXT("With the true-depth check on: 1 = every moving Nanite and skeletal mesh is held still for the distance ")
        TEXT("picture (its proxy's World Position Offset disable distance, its own value back after), so a leaf the ")
        TEXT("wind moves is at the distance the thermal pass draws it at; 0 = not held (the check drops what moved)."),
        ECVF_Default);
    // NOTE: the default is 0 (no allowance), so a depth-shifting slot is checked exactly as every other slot; the
    // owner decides the default from the stage's measurements (ADR-0055, "Known limits": what an allowance costs).
    TAutoConsoleVariable<float> CVarThermalTrueDepthDepthShiftAllowanceCm(
        TEXT("rs.Thermal.TrueDepth.DepthShiftAllowanceCm"),
        0.0f,
        TEXT("The true-depth check's allowance, cm, for a slot whose own material shifts its depth (a Pixel Depth ")
        TEXT("Offset, which only moves a surface away from the camera): such a pixel passes while the distance picture ")
        TEXT("is farther than it by no more than the tolerance plus this, and nearer by no more than the tolerance. ")
        TEXT("Every other slot keeps the two-sided tolerance. 0 (default) = no allowance; below 0 counts as 0."),
        ECVF_Default);

    /** ADR-0055: is a slot whose own material is Original left out of the distance picture? Only opaque and masked
     *  materials write depth there; every other blend mode (translucent, additive, modulate, ...) does not, so its
     *  swapped surface would always fail the check. No material is the engine's default one, which is opaque. */
    bool IsSeeThrough(const UMaterialInterface* Original)
    {
        if (!Original) { return false; }
        const EBlendMode Blend = Original->GetBlendMode();
        return Blend != BLEND_Opaque && Blend != BLEND_Masked;
    }

    /** ADR-0055: does a slot whose own material is Original shift its depth (a Pixel Depth Offset), so the distance
     *  picture holds the shifted depth while the pass draws the unshifted one? Asked of the material's graph analysis,
     *  the one the engine's own Nanite path asks (UMaterial::HasPixelDepthOffsetConnected, NaniteResourcesHelper.h):
     *  an instance answers with its parent's, down to the base material, unless it has graph data of its own (layer
     *  overrides).
     *  NOTE: what it cannot see. The analysis walks every node of the graph and its functions without following a
     *  static switch, so it says yes for an offset that is connected but zero (a parameter at 0, a switch that leaves
     *  it out, a node left unused); such a slot gets the allowance though it needs none. It says no for a surface that
     *  moves by anything else: vertex movement (World Position Offset) and displacement are not a Pixel Depth Offset.
     *  No material is the engine's default one, which has none. */
    bool IsDepthShifting(const UMaterialInterface* Original)
    {
        return Original && Original->GetCachedExpressionData().IsPropertyConnected(MP_PixelDepthOffset);
    }

    /** Whether a scene capture could draw this component at all as things stand: registered, rendered in a game world
     *  (visible, not hidden in game, its actor not hidden: USceneComponent::ShouldRender), not editor-only, not hidden
     *  from scene captures, and not on the capture's own hidden lists. A sensor's proxy mesh, a volume's brush and an
     *  editor-only component are not. Branch mode counts and names only these when it leaves surfaces out.
     *  @param Prim     The component.
     *  @param Capture  The capture that would draw it.
     *  @return true when the capture could draw it. */
    bool CouldBeDrawnBy(const UPrimitiveComponent& Prim, const USceneCaptureComponent& Capture)
    {
        if (!Prim.IsRegistered() || Prim.IsEditorOnly() || !Prim.ShouldRender() || Prim.bHiddenInSceneCapture)
        {
            return false;
        }
        const AActor* const Owner = Prim.GetOwner();
        if (Owner && Capture.HiddenActors.ContainsByPredicate([Owner](const TObjectPtr<AActor>& A) { return A == Owner; }))
        {
            return false;
        }
        return !Capture.HiddenComponents.ContainsByPredicate(
            [&Prim](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == &Prim; });
    }

    /** Whether a material instance has material layers of its own: its layers differ from its parent's (or its parent
     *  has none). Such an instance's shader is built from its own layer functions, which its base material's texture
     *  list does not cover.
     *  @param Instance  The instance.
     *  @return true when it has layers its parent does not give it. */
    bool HasOwnLayers(const UMaterialInstance& Instance)
    {
        FMaterialLayersFunctions Own;
        if (!Instance.GetMaterialLayers(Own)) { return false; }
        FMaterialLayersFunctions Inherited;
        if (!Instance.Parent || !Instance.Parent->GetMaterialLayers(Inherited)) { return true; }
        return Own.GetRuntime().Layers != Inherited.GetRuntime().Layers || Own.GetRuntime().Blends != Inherited.GetRuntime().Blends;
    }

    /** The first material that does not reference a texture (a texture object of its graph or of a function it calls,
     *  as its cached expression data lists them; an instance lists its parent's).
     *  @param Mats     The materials (none null).
     *  @param Texture  The texture; null: no material references it.
     *  @return that material, or null when every one references Texture. */
    UMaterialInterface* FirstNotReferencing(const TArray<UMaterialInterface*>& Mats, const UTexture* Texture)
    {
        for (UMaterialInterface* M : Mats)
        {
            if (!Texture) { return M; }
            if (M->GetReferencedTextures().Contains(Texture)) { continue; }
            // NOTE: a cooked material instance keeps no list of its own (the cook empties it: "all textures will be
            // kept in Base materials", UMaterialInstance::Serialize). So the base material's list answers for an
            // instance only when the instance's own list is empty and it has no layers of its own (an instance's own
            // layers are functions its base never calls, whose textures the base's list does not hold); an instance
            // with a list of its own is judged by that list alone.
            const UMaterialInstance* const Instance = Cast<UMaterialInstance>(M);
            const UMaterial* const Base = M->GetMaterial();
            const bool bBaseAnswers = Instance && Instance->GetReferencedTextures().Num() == 0 && !HasOwnLayers(*Instance);
            if (!(bBaseAnswers && Base && Base->GetReferencedTextures().Contains(Texture)))
            {
                return M;
            }
        }
        return nullptr;
    }

    /** A mesh component's slots' materials as it draws them (UMeshComponent::GetMaterial): a static mesh's Nanite
     *  override where it draws through Nanite, decided ONCE per component. GetMaterial decides that per slot, by an
     *  audit of every slot (UStaticMeshComponent::UseNaniteOverrideMaterials), so asking each slot grows with the slots
     *  squared on a Nanite mesh.
     *  @param Mesh  The component.
     *  @param Out   Set to one material per slot (GetNumMaterials), null where a slot has none. */
    void SlotMaterials(const UMeshComponent& Mesh, TArray<UMaterialInterface*>& Out)
    {
        const int32 Num = Mesh.GetNumMaterials();
        Out.Reset(Num);
        const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(&Mesh);
        if (!Static)
        {
            for (int32 i = 0; i < Num; ++i) { Out.Add(Mesh.GetMaterial(i)); }
            return;
        }
        const UStaticMesh* Asset = Static->GetStaticMesh();
        const bool bNaniteOverride = Static->UseNaniteOverrideMaterials();
        for (int32 i = 0; i < Num; ++i)
        {
            UMaterialInterface* M = Static->OverrideMaterials.IsValidIndex(i) && Static->OverrideMaterials[i]
                ? Static->OverrideMaterials[i].Get() : (Asset ? Asset->GetMaterial(i) : nullptr);
            if (M && bNaniteOverride)
            {
                if (UMaterialInterface* Nanite = M->GetNaniteOverride()) { M = Nanite; }
            }
            Out.Add(M);
        }
    }

    /** The landscape grass components a world holds now, as an order-independent hash of their identities: the
     *  engine builds and drops them around the cameras without an event, so branch mode compares this per capture.
     *  @param World  The world.
     *  @return The hash; 0 with no grass component. */
    uint64 GrassComponentsHash(const UWorld& World)
    {
        uint64 Hash = 0;
        for (TActorIterator<ALandscapeProxy> It(const_cast<UWorld*>(&World)); It; ++It)
        {
            for (const TObjectPtr<UHierarchicalInstancedStaticMeshComponent>& C : It->FoliageComponents)
            {
                if (C) { Hash += (uint64(GetTypeHash(C.Get())) + 1) * 0x9E3779B97F4A7C15ull; }
            }
        }
        return Hash;
    }

    /** The thermal pictures' show flags: the pass draws only emissive (the unlit pass material, or a scene material's
     *  thermal side), so lighting, shadows, anti-aliasing, post-processing and every lighting feature are off. One
     *  list for material mode and branch mode.
     *  @param Flags  The capture's show flags, changed in place. */
    void SetThermalPassShowFlags(FEngineShowFlags& Flags)
    {
        Flags.SetLighting(false);
        Flags.SetTemporalAA(false);
        Flags.SetAntiAliasing(false);
        Flags.SetPostProcessing(false);
        Flags.SetDynamicShadows(false);
        Flags.SetFog(false);
        Flags.SetVolumetricFog(false);
        Flags.SetAtmosphere(false);
        // The sky, clouds and particle effects are not surfaces: where the pass draws nothing the sky model fills the
        // pixel, and an effect's own colour would decode as a temperature (Thermal/ThermalNonSurface.h). With
        // Atmosphere off a sky material draws nothing either (the engine draws it in the sky pass only with the
        // atmosphere on); Particles off keeps every particle effect out, one the walk never saw included (Niagara draws
        // only with both Particles and Niagara on).
        Flags.SetCloud(false);
        Flags.SetParticles(false);
        // A decal is not a surface either: drawn in the pass, its colour (base colour, emissive) lands on the surface
        // under it, where it decodes as a temperature (seen: an emissive decal moved a tagged cube's pixels by 3.9 C in
        // both modes). Off, the surface under it shows its own value.
        Flags.SetDecals(false);
        Flags.SetBloom(false);
        Flags.SetToneCurve(false);
        Flags.SetEyeAdaptation(false);
        Flags.SetColorGrading(false);
        Flags.SetMotionBlur(false);
        Flags.SetVignette(false);
        // NOTE: and none of the lighting the pass never uses (ADR-0055). The pass material is unlit; with these features
        // on, the two-sided pass material changed the COLOUR camera's picture of the same world: 440,745 of 1,048,576
        // pixels differed from a run without thermal, where two runs of one build differ on 86,362; with them off, 125,540,
        // the level of the thermal camera before the change. The thermal picture itself was the same on every pixel either
        // way. Which flag matters was not separated (a lighting cache both renders share is a guess, not measured).
        // Measured since (2026-12-13): the swap's SetMaterial calls are the cause, not these flags (the FIXME at the swap).
        Flags.SetDeferredLighting(false);
        Flags.SetGlobalIllumination(false);
        Flags.SetLumenGlobalIllumination(false);
        Flags.SetLumenReflections(false);
        Flags.SetReflectionEnvironment(false);
        Flags.SetScreenSpaceReflections(false);
        Flags.SetAmbientOcclusion(false);
        Flags.SetScreenSpaceAO(false);
        Flags.SetDistanceFieldAO(false);
        Flags.SetContactShadows(false);
        Flags.SetCapsuleShadows(false);
        Flags.SetRayTracedDistanceFieldShadows(false);
        Flags.SetSkyLighting(false);
        Flags.SetLightFunctions(false);
        Flags.SetMegaLights(false);
    }

    FString ThermalUsageName(EMaterialUsage Usage)
    {
        if (const UEnum* En = StaticEnum<EMaterialUsage>())
        {
            return En->GetNameStringByValue(static_cast<int64>(Usage));
        }
        return FString::Printf(TEXT("MATUSAGE_%d"), static_cast<int32>(Usage));
    }
}

// ============================================================================
// Construction
// ============================================================================

UThermalSensor::UThermalSensor()
{
    ApplyRecommendedDefaults();

    static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultMaterial(
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    if (DefaultMaterial.Succeeded())
    {
        Config.StencilMaterial = DefaultMaterial.Object;
    }

    // The LUT before the first start: the default data asset's. Config.PaletteAsset stays empty (it means the world's,
    // RS ADR-0051 decision 2); InitializeSensor builds the LUT from the world's asset.
    static ConstructorHelpers::FObjectFinder<USemanticPaletteAsset> DefaultPalette(RS::Labels::DefaultPalettePath);

    // M3.10 material-mode default assets. Optional — sensor stays valid in
    // stencil mode if these are missing or renamed.
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> ThermalPassMat(
        TEXT("/RealisticSensors/Materials/M_ThermalPass.M_ThermalPass"));
    if (ThermalPassMat.Succeeded())
    {
        Config.ThermalPassMaterial = ThermalPassMat.Object;
    }

    static ConstructorHelpers::FObjectFinder<UMaterialParameterCollection> ThermalSceneMPCFinder(
        TEXT("/RealisticSensors/Materials/MPC_ThermalScene.MPC_ThermalScene"));
    if (ThermalSceneMPCFinder.Succeeded())
    {
        Config.ThermalSceneMPC = ThermalSceneMPCFinder.Object;
    }

    // ADR-0017 — default to the SHARED env-field RT (one scratch buffer, like RT_SunShadowDepth;
    // not stage-specific). Any landscape stage inherits it with zero config; a stage can override.
    static ConstructorHelpers::FObjectFinder<UTextureRenderTarget2D> EnvFieldRTFinder(
        TEXT("/RealisticSensors/Rendering/RT_EnvField.RT_EnvField"));
    if (EnvFieldRTFinder.Succeeded())
    {
        Config.EnvFieldRT = EnvFieldRTFinder.Object;
    }

    BuildThermalLUT(DefaultPalette.Succeeded() ? DefaultPalette.Object : nullptr);
    NoiseRNG.Initialize(FPlatformTime::Cycles());
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void UThermalSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    CaptureSource = ESceneCaptureSource::SCS_FinalColorHDR;

    Outputs.Empty();
    Outputs.Add(FThermalOutputConfig(true, TEXT("raw"), EThermalOutputType::TemperatureRawEXR));
    Outputs.Add(FThermalOutputConfig(true, TEXT("raw_colorized"), EThermalOutputType::Colorized));
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void UThermalSensor::InitializeSensor()
{
    ApplyBranchLaunchSwitch();   // before anything reads the mode, sensor_config.json included

    // NOTE: FIRST, before the base writes sensor_config.json and before any stencil is written, so a refused start has
    // nothing to undo (RS ADR-0051).
    if (!bIsInitialized && !JoinWorldLabels())
    {
        return;
    }

    // ADR-0055: Config.bDisableWorldPositionOffset as it stands now, in force until the sensor shuts down; taken
    // before the base writes sensor_config.json, which states it.
    if (!bIsInitialized)
    {
        TakeVertexMotionSetting();
    }

    Super::InitializeSensor();

    BuildThermalLUT(WorldLabelPalette());
    if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
    {
        Palette->LogDuplicateClassIDs(GetSensorName());   // loud, not refused (testbed 2.1i)
    }
    ApplyStencilMaterial();

    {
        // ONE seed for the whole bring-up, taken last (review fix 4). InitializeMaterialMode
        // registers the keys and publishes a first membership; Rescan() then creates the per-actor
        // bindings and re-publishes, which is the membership that will actually hold. Seeding
        // between the two froze every shared key against the pre-binding set, and a cold start is
        // once per key, so nothing downstream could correct it.
        FLevelColdStartDeferral ColdStartDeferral(this);

        if (RS::Thermal::UsesPassInstances(Config.SourceMode))
        {
            InitializeMaterialMode();
        }

        if (Config.bAutoLabelOnInit)
        {
            Rescan();
        }
    }   // <- the one cold start happens here, against the final membership

#if WITH_EDITOR
    // Material mode: the pass material is on no mesh until the first capture's swap, so the early ask (the base's, in
    // Super::InitializeSensor) never reaches it. Ask for its map now, in the background, no wait: with the wait off
    // the first recording's frame 0 would otherwise always be drawn with the fallback, however long the level ran
    // first (RS ADR-0053, decision 11). The landscape's thermal material needs no request here: it is the landscape's
    // own material (M_ThermalLandscape, PushLandscapePassScalarsToMPC), so the early ask's walk takes it.
    // Test: RealisticSensors.Thermal.FirstFrameShaders.MaterialModeAsksForThePassMaterialAtStart.
    if (Config.SourceMode == EThermalSourceMode::Material && Config.ThermalPassMaterial)
    {
        GetFirstFrameShaderCalls().AskFor(Config.ThermalPassMaterial);
    }
#endif

    if (Config.bAutoLabelOnInit)
    {

        // Config metadata was exported by Super::InitializeSensor() before
        // tag scanning. Re-export now that stencil allocations are populated.
        if (StencilAllocations.Num() > 0 && CommonSettings.bExportConfigMetadata)
        {
            ExportConfigMetadata();
        }
    }

    FramesExported = 0;

    if (!LevelAddedHandle.IsValid())
    {
        LevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddUObject(this, &UThermalSensor::HandleLevelAdded);
        LevelRemovedHandle = FWorldDelegates::LevelRemovedFromWorld.AddUObject(this, &UThermalSensor::HandleLevelRemoved);
    }

    const USemanticPaletteAsset* Palette = WorldLabelPalette();
    FString PaletteName = Palette ? Palette->PaletteName : TEXT("(none)");
    int32 ClassCount = Palette ? Palette->Classes.Num() : 0;

    const FThermalEnvironment InitEnv = ResolveThermalEnvironmentAt(GetComponentLocation());
    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor: Initialized %dx%d HDR, palette='%s' (%d classes), "
            // ADR-0031: BOTH skies. `sky` is the broadband balance number the log has always
            // carried; `sky_inband` is what this sensor's reflected term and background pixel
            // actually use, and the two are tens of K apart — printing only one would make a
            // reader check the render against a number no render reads.
            "env@sensor: air=%.1f°C, sky=%.1f°C, sky_inband=%.1f°C, solar_surf_gain=%.1f°C, "
            "sky_open=%.2f, NETD=%.3f°C"),
        ImageWidth, ImageHeight, *PaletteName, ClassCount,
        InitEnv.AirTemperature_C, InitEnv.SkyTemperature_C, InitEnv.SkyTemperatureInband_C,
        InitEnv.SolarSurfaceGain_C, InitEnv.SkyOpenness, Config.NETD_C);
}

void UThermalSensor::OnRecordingSessionStarted()
{
    // NOTE: the base's restatement of sensor_config.json carries the names as they were taken at
    // allocation (or at the previous session's start) for that moment; the second write below is
    // this session's.
    Super::OnRecordingSessionStarted();
    if (!bIsInitialized)
    {
        return;
    }

    // An allocation made between sessions, or in the previous one, is not redone here (only a rescan
    // redoes it), yet this session's sensor_config.json restates it: its name is written by THIS
    // session — recorded with its key and namespace, and locked while it runs — as segmentation's
    // RebaseRecordsToSession does for its registered actors. Refreshed without a config too
    // (AllocationName: a lookup then), so a config turned on later carries today's name.
    bool bNameChanged = false;
    for (FStencilAllocation& Alloc : StencilAllocations)
    {
        const UMeshComponent* Mesh = Alloc.MeshComponent.Get();
        const AActor* Actor = Mesh ? Mesh->GetOwner() : nullptr;
        if (!Actor)
        {
            continue;
        }
        const FString Name = AllocationName(Actor);
        bNameChanged |= !Name.Equals(Alloc.ActorExportName, ESearchCase::CaseSensitive);
        Alloc.ActorExportName = Name;
    }
    if (bNameChanged && CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }
}

FString UThermalSensor::AllocationName(const AActor* Actor) const
{
    // NOTE: sensor_config.json is the only output `stencil_allocations[].actor_name` reaches, so the
    // name is a WRITE only when this sensor writes that file (record what is written); otherwise a
    // lookup, and the actor is not held for it.
    // Test: RealisticSensors.Names.Ledger.StencilActorHeldInEachSession.
    if (CommonSettings.bExportConfigMetadata)
    {
        return FRsNameRegistry::NameForWriting(Actor,
            FRsNameRegistry::WriteBySensor(ERsNameWriter::ThermalStencil, this));
    }
    return FRsNameRegistry::NameForLookup(Actor);
}

void UThermalSensor::HandleLevelAdded(ULevel* Level, UWorld* InWorld)
{
    if (!Level || !InWorld || InWorld != GetWorld()) { return; }
    // NOTE: broadcast at the end of UWorld::AddToWorld, after the level's actors were initialized (and, in a world
    // that has begun play, have begun play): their tags are read now, as a spawned actor's are a tick after its spawn
    // (USensorWorldSubsystem::HandleActorSpawned).
    for (AActor* Actor : Level->Actors)
    {
        if (IsValid(Actor)) { RescanActor(Actor); }
    }
    MarkBranchRowsDirty(TEXT("a level was added to the world"));
}

void UThermalSensor::HandleLevelRemoved(ULevel* /*Level*/, UWorld* InWorld)
{
    if (!InWorld || InWorld != GetWorld()) { return; }
    MarkBranchRowsDirty(TEXT("a level was removed from the world"));
}

void UThermalSensor::TeardownSensor()
{
    FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
    FWorldDelegates::LevelRemovedFromWorld.Remove(LevelRemovedHandle);
    LevelAddedHandle.Reset();
    LevelRemovedHandle.Reset();
    RestoreOriginalStencils();
    ShutdownMaterialMode();

    CachedStencilValues.Empty();
    CachedTemperature.Empty();
    CachedMeasured.Empty();
    CachedEps.Empty();
    CachedT_surface.Empty();
    CachedSkyView.Empty();
    CachedApparentMinusSurface.Empty();
    CachedHeatingRate.Empty();
    CachedTemperaturePrev.Empty();
    CachedMaterialType.Empty();
    CachedBackground.Empty();
    PrevThermalSeconds = -1.0;
    // In-flight capture snapshots belong to captures whose readbacks are being torn down
    // with the sensor; nothing will ever adopt them.
    CaptureViewByFrame.Empty();
    bLoggedMissingCaptureView = false;
    StencilTable.Reset();
    CapturedStencilTable.Reset();
    ForgetMaterialClasses(nullptr);
    // Branch mode: the world's rows no longer count this sensor's keys (its next branch-mode capture hands them out
    // again), and its own lines and index picture are forgotten.
    LeaveBranchWorld();
    ResetBranchRows();

    Super::TeardownSensor();

    // Last, however the sensor leaves: it stops being one of the world's label readers; when it was the last one, every
    // mesh gets its own stencil and custom depth back (RS ADR-0051 decision 6).
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->RemoveLabelReader(this);
        Subsystem->RemoveLabelDefinitionUser(this);
    }
    // ADR-0055: the setting held until the sensor shuts down; the last holder gives every mesh its movement back.
    GiveUpVertexMotionSetting();
}

bool UThermalSensor::JoinWorldLabels()
{
    USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!Subsystem)
    {
        return true;   // not a game world: no readers, nothing judged
    }
    FString Refusal;
    if (Config.SourceMode == EThermalSourceMode::Stencil)
    {
        // Stencil mode reads each pixel's stencil: a label reader, so the world labels while it lives.
        return Subsystem->AddLabelReader(this, ERsLabelReaderUse::Thermal, Config.PaletteAsset, FString(), Refusal);
    }
    // Material mode is NO reader (RS ADR-0051, decision 5): it would make the world switch custom depth on
    // for every tagged mesh, a custom depth pass in every view, for nothing it reads. It takes a mesh's class through
    // the world (MaterialClassOf); its asset is judged all the same.
    // NOTE: it needs the class list as much as a reader does: each class's thermal values (BuildClassFallbackMIDs,
    // FillPooledClassSlot, an override's class fallback) and a class name in a tag come from it. So a world whose list is
    // named and does not load refuses it here too; a world with no list (an empty path) does not (RS ADR-0051, 2026-11-20).
    if (!Subsystem->JudgeLabelDefinition(this, Config.PaletteAsset, FString(), Refusal))
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *Refusal);
        return false;
    }
    // It builds its class materials from the world's asset: the world refuses a new definition while it lives.
    Subsystem->AddLabelDefinitionUser(this);
    return true;
}

USemanticPaletteAsset* UThermalSensor::WorldLabelPalette() const
{
    return USensorWorldSubsystem::ResolveLabelPalette(this);
}

uint8 UThermalSensor::MaterialClassOf(const UMeshComponent* Mesh) const
{
    // Labels come only from tags (RS ADR-0051): the world's record while it labels, else its tag resolution of the
    // mesh now (no write, no record). Never the raw stencil. Read per mesh per capture, so read once and kept: the tag
    // resolution parses strings (component tags included), and every mesh without a record (every untagged mesh,
    // EVERY mesh while no reader lives) took it each capture.
    if (!Mesh)
    {
        return 0;
    }
    if (const uint8* Kept = MaterialClassCache.Find(Mesh))
    {
        return *Kept;
    }
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    uint8 ClassID = 0;
    if (const FRsMeshLabel* Rec = Subsystem ? Subsystem->FindMeshLabel(Mesh) : nullptr)
    {
        ClassID = Rec->bTagged ? Rec->ClassID : 0;
    }
    else if (Subsystem)
    {
        ClassID = static_cast<uint8>(Subsystem->ResolveTagClass(Mesh->GetOwner(), Mesh));
    }
    MaterialClassCache.Add(Mesh, ClassID);
    return ClassID;
}

void UThermalSensor::RefreshMaterialClasses()
{
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const uint32 Generation = Subsystem ? Subsystem->GetLabelGeneration() : 0;
    if (Generation != MaterialClassGeneration)
    {
        ForgetMaterialClasses(nullptr);
        MaterialClassGeneration = Generation;
    }
}

void UThermalSensor::ForgetMaterialClasses(const AActor* Actor)
{
    if (!Actor)
    {
        MaterialClassCache.Reset();
        PooledClassSlotCache.Reset();   // a new data asset bumps the world's generation too
        return;
    }
    TArray<UMeshComponent*> Meshes;
    Actor->GetComponents<UMeshComponent>(Meshes);
    for (const UMeshComponent* Mesh : Meshes)
    {
        MaterialClassCache.Remove(Mesh);
    }
}

void UThermalSensor::SetFrameCounter(int64 NewValue)
{
    // The base drops the per-sensor frame counter and the managed async-readback queues.
    // Those queued captures will never land, so their view snapshots are orphaned — and
    // CaptureViewByFrame is evicted by frame NUMBER, which is not monotonic across a
    // reset: a stale snapshot could otherwise be adopted by a same-numbered later frame
    // and stamp it with a previous session's hour and environment.
    //
    // This is NOT the old thermal-cache reset (that one is gone; bulk temperature is
    // world state now — `rs.Thermal.ColdStartLevels` is how you ask for a thermal reset).
    Super::SetFrameCounter(NewValue);
    CaptureViewByFrame.Empty();
}

ETextureRenderTargetFormat UThermalSensor::GetRenderTargetFormat() const
{
    return ETextureRenderTargetFormat::RTF_RGBA16f;
}

// ============================================================================
// Stencil Material
// ============================================================================

void UThermalSensor::ApplyStencilMaterial()
{
    PostProcessSettings.WeightedBlendables.Array.Empty();

    if (Config.StencilMaterial)
    {
        AddPostProcessingMaterial(Config.StencilMaterial, 1.0f);
    }
    else
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor: No StencilMaterial assigned! "
                "Ensure MI_SemanticStencil exists at /RealisticSensors/Materials/"));
    }
}

// ============================================================================
// Thermal LUT
// ============================================================================

void UThermalSensor::BuildThermalLUT(const USemanticPaletteAsset* Palette)
{
    if (Palette)
    {
        Palette->BuildThermalLUT(
            ClassValues.Temperature, ClassValues.Emissivity,
            ClassValues.Fixed, ClassValues.SolarAbsorptivity);
    }
    else
    {
        for (int32 i = 0; i < 256; i++)
        {
            ClassValues.Temperature[i] = 20.0f;
            ClassValues.Emissivity[i] = 0.95f;
            ClassValues.Fixed[i] = false;
            ClassValues.SolarAbsorptivity[i] = 0.5f;
        }
    }
    bStencilTableStale = true;
}

const TSharedPtr<const UThermalSensor::FThermalStencilTable>& UThermalSensor::RefreshStencilTable()
{
    // What a value stands for is the world's (RS ADR-0051): its class, and for a value that is not a class (a private
    // number) its owner. The table is built from that, the class values and the overrides
    // held by actor, only when one of them changed: the world's label generation moves on every change of a class or of
    // a number, and an override changes only at this sensor's apply, release and rescan. Built in a block of its own,
    // never written after, so a frame in flight keeps reading the table it was captured with.
    // Tests: RealisticSensors.Labels.Readers.ThermalOverrideFollowsItsActor, .ThermalFrameExportsWithTheTableOfItsCapture.
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const uint32 Generation = Subsystem ? Subsystem->GetLabelGeneration() : 0;
    if (StencilTable.IsValid() && !bStencilTableStale && Generation == StencilTableGeneration)
    {
        return StencilTable;
    }
    const FRsLabelTables* Tables = Subsystem ? &Subsystem->GetLabelTables() : nullptr;
    TSharedRef<FThermalStencilTable> Table = MakeShared<FThermalStencilTable>();
    for (int32 Stencil = 0; Stencil < 256; ++Stencil)
    {
        const uint8 ClassID = Tables ? Tables->ClassOfStencil[Stencil] : static_cast<uint8>(Stencil);
        const FThermalActorOverride* Override =
            Tables && ActorOverrides.Num() > 0 ? ActorOverrides.Find(Tables->OwnerOfStencil[Stencil]) : nullptr;
        if (!Override)
        {
            Table->Temperature[Stencil] = ClassValues.Temperature[ClassID];
            Table->Emissivity[Stencil] = ClassValues.Emissivity[ClassID];
            Table->Fixed[Stencil] = ClassValues.Fixed[ClassID];
            Table->SolarAbsorptivity[Stencil] = ClassValues.SolarAbsorptivity[ClassID];
            continue;
        }
        // NOTE: the values a tag leaves out come from the class the value stands for, and for an unlabelled mesh's
        // private number from the data asset's entry at that number, as before the world held the labels.
        const uint8 Fallback = ClassID != 0 ? ClassID : static_cast<uint8>(Stencil);
        Table->Temperature[Stencil] = Override->bHasTemperature ? Override->Temperature : ClassValues.Temperature[Fallback];
        Table->Fixed[Stencil] = Override->bHasTemperature ? Override->bFixed : ClassValues.Fixed[Fallback];
        Table->Emissivity[Stencil] = Override->Emissivity >= 0.0f ? Override->Emissivity : ClassValues.Emissivity[Fallback];
        Table->SolarAbsorptivity[Stencil] = Override->SolarAbsorptivity >= 0.0f
            ? Override->SolarAbsorptivity : ClassValues.SolarAbsorptivity[Fallback];
    }
    StencilTable = Table;
    StencilTableGeneration = Generation;
    bStencilTableStale = false;
    return StencilTable;
}

// ============================================================================
// Preset Name Lookup for Tag Parsing
// ============================================================================

bool UThermalSensor::TryParsePresetName(const FString& Name, EThermalMaterialPreset& OutPreset)
{
    // Map display-friendly names to enum values.
    // Case-insensitive matching for tag ergonomics.
    static const TMap<FString, EThermalMaterialPreset> PresetMap = []()
        {
            TMap<FString, EThermalMaterialPreset> Map;
            Map.Add(TEXT("blackbody"), EThermalMaterialPreset::Blackbody);
            Map.Add(TEXT("skin"), EThermalMaterialPreset::Skin);
            Map.Add(TEXT("vegetation"), EThermalMaterialPreset::Vegetation);
            Map.Add(TEXT("water"), EThermalMaterialPreset::Water);
            Map.Add(TEXT("ice"), EThermalMaterialPreset::Ice);
            Map.Add(TEXT("soil"), EThermalMaterialPreset::Soil);
            Map.Add(TEXT("stone"), EThermalMaterialPreset::Stone);
            Map.Add(TEXT("asphalt"), EThermalMaterialPreset::Asphalt);
            Map.Add(TEXT("concrete"), EThermalMaterialPreset::Concrete);
            Map.Add(TEXT("brick"), EThermalMaterialPreset::Brick);
            Map.Add(TEXT("plaster"), EThermalMaterialPreset::Plaster);
            Map.Add(TEXT("wood"), EThermalMaterialPreset::Wood);
            Map.Add(TEXT("glass"), EThermalMaterialPreset::Glass);
            Map.Add(TEXT("plastic"), EThermalMaterialPreset::Plastic);
            Map.Add(TEXT("rubber"), EThermalMaterialPreset::Rubber);
            Map.Add(TEXT("fabric"), EThermalMaterialPreset::Fabric);
            Map.Add(TEXT("paintblack"), EThermalMaterialPreset::PaintBlack);
            Map.Add(TEXT("paintwhite"), EThermalMaterialPreset::PaintWhite);
            Map.Add(TEXT("aluminumpolished"), EThermalMaterialPreset::AluminumPolished);
            Map.Add(TEXT("aluminumoxidized"), EThermalMaterialPreset::AluminumOxidized);
            Map.Add(TEXT("steelpolished"), EThermalMaterialPreset::SteelPolished);
            Map.Add(TEXT("steeloxidized"), EThermalMaterialPreset::SteelOxidized);
            Map.Add(TEXT("copperpolished"), EThermalMaterialPreset::CopperPolished);
            Map.Add(TEXT("ironcast"), EThermalMaterialPreset::IronCast);
            Map.Add(TEXT("skylwir"), EThermalMaterialPreset::SkyLWIR);
            return Map;
        }();

    const EThermalMaterialPreset* Found = PresetMap.Find(Name.ToLower());
    if (Found)
    {
        OutPreset = *Found;
        return true;
    }
    return false;
}

// ============================================================================
// Stencil Auto-Allocation
// ============================================================================

void UThermalSensor::RestoreOriginalStencils()
{
    // The world gives each mesh its class (or its own values) back and withdraws the declarations (RS ADR-0051).
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->ReleasePrivateStencils(nullptr, this);
    }

    if (StencilAllocations.Num() > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor: Restored %d original stencil values"),
            StencilAllocations.Num());
    }

    StencilAllocations.Empty();
    ActorOverrides.Empty();
    bStencilTableStale = true;
}

// ============================================================================
// Material Mode (M3.10) — Init / Shutdown / MID Construction
// ============================================================================

// ============================================================================
// Thermal LEVEL plumbing (surface-state contract sections 2/4/5)
// ============================================================================

// The landscape scan that WAS here moved onto UThermalWorldSubsystem (ADR-0027): the landscape
// LEVEL's solar shape factor is world state and must be computable with no sensor in the world, so
// the definition of "where the landscape is" cannot live in a sensor. Its three consumers — the
// ADR-0017 env-field rectangle, the landscape level's environment probe, and now the level's own
// pattern-mean trace — still read ONE scan, so they cannot describe different terrain.

UThermalObjectComponent* UThermalSensor::FindTemperatureOwningComponent(const AActor* Actor)
{
    if (!Actor) { return nullptr; }
    // Directional sources (the sun) contribute via axis 3 only — no per-actor MID, and
    // no surface here to own. Non-directional components become per-actor MIDs and take
    // the temperature (H8b).
    //
    // H8e: the FIRST NON-DIRECTIONAL component, not "the first component, if it happens
    // to be non-directional". FindComponentByClass returns whichever component the
    // actor's OwnedComponents set yields first, so an actor carrying a directional
    // source AND a dynamic body answered "no owner" whenever the directional one came
    // out first — and an ActorOverride level and the component's bulk would then both
    // claim the surface, the exact double temperature H8b removed.
    TInlineComponentArray<UThermalObjectComponent*> Comps(Actor);
    for (UThermalObjectComponent* C : Comps)
    {
        if (C && !C->IsDirectional()) { return C; }
    }
    return nullptr;
}

UTexture* UThermalSensor::ResolveThermalDataTexture(
    const AActor* Actor,
    const FString& TexTagPrefix, const FString& TexPatternTagPrefix,
    bool bLogDiagnostics,
    FString& OutTexturePath, bool& bOutHasTextureTag,
    float& OutMin_C, float& OutMax_C, float& OutOffset_C)
{
    OutTexturePath.Reset();
    bOutHasTextureTag = false;
    OutMin_C    = 0.0f;
    OutMax_C    = 1.0f;
    OutOffset_C = 0.0f;
    if (!Actor) { return nullptr; }

    FString PatternPath;
    float PatMin = 0.0f, PatMax = 1.0f, PatOffset = 0.0f;
    const bool bHasPatternTag = ParseThermalTexPatternTag(
        Actor, TexPatternTagPrefix, PatternPath, PatMin, PatMax, PatOffset, bLogDiagnostics);

    FString AbsolutePath;
    float AbsOffset = 0.0f;
    const bool bHasAbsoluteTag = ParseThermalTexTag(Actor, TexTagPrefix, AbsolutePath, AbsOffset, bLogDiagnostics);

    if (bHasPatternTag && bHasAbsoluteTag && bLogDiagnostics)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material]: Actor '%s' has BOTH RS_ThermalTexPattern= "
                 "and RS_ThermalTex= tags. Using Pattern (more specific). Remove one to "
                 "silence this warning."),
            *Actor->GetName());
    }

    if (bHasPatternTag)
    {
        OutTexturePath    = PatternPath;
        OutMin_C          = PatMin;
        OutMax_C          = PatMax;
        OutOffset_C       = PatOffset;
        bOutHasTextureTag = true;
    }
    else if (bHasAbsoluteTag)
    {
        OutTexturePath = AbsolutePath;
        // Absolute mode: leave Min=0, Max=1 (lerp identity) so Sample.R reads as direct
        // °C. Apply the optional additive offset.
        OutOffset_C       = AbsOffset;
        bOutHasTextureTag = true;
    }

    if (!bOutHasTextureTag) { return nullptr; }

    const FSoftObjectPath SoftPath(OutTexturePath);
    return Cast<UTexture>(SoftPath.TryLoad());
}

bool UThermalSensor::FindThermalOverrideTag(const AActor* Actor, const FString& ThermalTagPrefix,
                                            FString& OutValue)
{
    OutValue.Reset();
    if (!Actor) { return false; }
    for (const FName& Tag : Actor->Tags)
    {
        // ParseRsTag, not a hand-rolled prefix compare: `=` and `:` are both legal
        // separators and there is ONE parser for that.
        if (FSensorExportUtils::ParseRsTag(Tag, ThermalTagPrefix, OutValue)) { return true; }
    }
    return false;
}

bool UThermalSensor::ActorHasThermalBinding(
    const AActor* Actor,
    const FString& ThermalTagPrefix,
    const FString& TexTagPrefix, const FString& TexPatternTagPrefix,
    UThermalObjectComponent*& OutComp, UTexture*& OutDataTexture, bool& bOutHasThermalTag,
    bool& bOutTagFixesTemperature)
{
    bOutTagFixesTemperature = false;
    OutComp = FindTemperatureOwningComponent(Actor);

    FString Path;
    bool  bHasTexTag = false;
    float Mn = 0.0f, Mx = 1.0f, Off = 0.0f;
    // bLogDiagnostics=false, for the same reason the ownership form passes false: this is
    // the ASKING form, and the bind path is the one authoritative reader of those tags.
    OutDataTexture = ResolveThermalDataTexture(
        Actor, TexTagPrefix, TexPatternTagPrefix, /*bLogDiagnostics*/ false,
        Path, bHasTexTag, Mn, Mx, Off);

    FString TagValue;
    bOutHasThermalTag = FindThermalOverrideTag(Actor, ThermalTagPrefix, TagValue);

    // Does that tag FIX the temperature? Answered by running the bind path's OWN parser over
    // the same string — `FThermalOverrideSetFlags::bFixedTemperature` is precisely the flag
    // ApplyMaterialModeBindingToActor reads, and re-deriving "does it contain temp=" here is
    // how a grammar change (the positional form, `fixed=`, a leading bare number) would come
    // to mean two different things in two places.
    //
    // KNOWN LIMITATION, and since 2026-09-20 it gates ACCEPT vs REFUSE, not just the wording of
    // a refusal: this sees RUNG 1 only. A palette class default can fix the temperature too
    // (`RS_Seg=Person` stamps the Skin preset into `Resolved`, and the bind path takes
    // `bFixed = Resolved.bFixedTemperature`), and this caller has no palette to consult -- the
    // RPC has no sensor to ask. Such an actor reads here as "dynamic tag", so its actor_override
    // pin is ACCEPTED and then rendered by nothing. DEBT(correctness) with the two proper fixes
    // is stated at the guard that reads this (Api/Handlers/ThermalHandlers.cpp, MakePinThermalLevel).
    if (bOutHasThermalTag)
    {
        FMaterialThermal Scratch;
        FThermalOverrideSetFlags TagSet;
        GetDefault<UThermalSensor>()->ParseMaterialThermalOverride(TagValue, Scratch, TagSet);
        bOutTagFixesTemperature = TagSet.bFixedTemperature;
    }

    return ActorHasThermalBinding(OutComp, OutDataTexture, bOutHasThermalTag);
}

void UThermalSensor::RegisterLevelKey(const FThermalLevelKey& Key, const FMaterialThermal& Mat,
                                      const FVector& ProbeLocation) const
{
    UWorld* World = GetWorld();
    UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys) { return; }

    // The registry owns the policy — creation, the unconditional Mat/probe stamp, and
    // the re-seed rule for a material change that a level actually reads (contract
    // section 5). One implementation, so the sensor and the automation tests agree.
    ThermalSubsys->RegisterLevel(Key, Mat, ProbeLocation);
}

void UThermalSensor::RemoveActorOverrideLevel(const AActor* Actor, const TCHAR* Reason) const
{
    if (!Actor) { return; }
    // The actor is here, so its key is derivable; the KEY form below is for the caller
    // whose actor is already gone (the streaming sweep, H9b).
    const FString ActorLabel = Actor->GetName();
    RemoveActorOverrideLevel(RS::Thermal::MakeActorOverrideKey(Actor), *ActorLabel, Reason);
}

void UThermalSensor::RemoveActorOverrideLevel(const FThermalLevelKey& Key,
                                              const TCHAR* ActorLabel,
                                              const TCHAR* Reason) const
{
    UWorld* World = GetWorld();
    UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys) { return; }

    const FThermalLevel* Existing = ThermalSubsys->GetLevel(Key);
    if (!Existing) { return; }   // the ordinary case — nothing was ever registered

    // Copy before the remove: RemoveLevel invalidates the pointer.
    const float LastT_C   = Existing->T_C;
    const bool  bWasPinned = Existing->bPinned;

    ThermalSubsys->RemoveLevel(Key);

    // WARNING iff a PIN went with it, else Log (H8e). A pin is a promise about a rendered
    // temperature and this key no longer names one (the component's bulk, the texels, or
    // the class/ambient fallback does now), so a LOST PIN is the case the reader must not
    // miss: a declared temperature silently stopped being honoured. H8d warned on every
    // removal, which put a Warning on each legitimate unpinned tag->component flip — the
    // ordinary bookkeeping S12-shaped scenes do at every rescan — and a log whose warnings
    // are mostly routine trains its reader to skim the one that is not. Unpinned is still
    // logged at Log: a level disappearing is a change in what `get_levels()` reports.
    const FString Line = FString::Printf(
        TEXT("ThermalSensor[material]: Actor '%s' no longer owns an ActorOverride level "
             "(%s) — removed the stale level at %.2f°C%s."),
        ActorLabel, Reason, LastT_C,
        bWasPinned ? TEXT(" (it was PINNED; the pin went with it)") : TEXT(""));
    if (bWasPinned) { UE_LOG(LogRealisticSensors, Warning, TEXT("%s"), *Line); }
    else            { UE_LOG(LogRealisticSensors, Log,     TEXT("%s"), *Line); }
}

UThermalSensor::FLevelColdStartDeferral::FLevelColdStartDeferral(UThermalSensor* InOwner)
    : Owner(InOwner)
{
    if (!Owner) { return; }
    // This sensor's OWN world: a scope never reaches another world's subsystem (two-world fixtures).
    UWorld* World = Owner->GetWorld();
    UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    WorldScope.Emplace(ThermalSubsys);
    ++Owner->ColdStartScopesHeld;
}

UThermalSensor::FLevelColdStartDeferral::~FLevelColdStartDeferral()
{
    if (!Owner) { return; }
    // Today's order, kept: the SEED (the world scope's close, when it is the world's outermost),
    // THEN this sensor's replay onto what it minted — which reads the level the seed just wrote.
    WorldScope.Reset();
    if (--Owner->ColdStartScopesHeld > 0) { return; }   // nested: the OUTERMOST close owns the flush
    Owner->ColdStartScopesHeld = FMath::Max(Owner->ColdStartScopesHeld, 0);
    Owner->FlushMIDsMintedDuringWalk();
}

void UThermalSensor::FlushMIDsMintedDuringWalk()
{
    if (MIDsMintedDuringWalk.Num() == 0) { return; }

    // The sun, for the member replay below — resolved once here rather than per entry, the same
    // two calls PushPerActorEnvironmentToMIDs makes.
    UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    const float AtmFac = ThermalSubsys ? ThermalSubsys->GetSolarAtmosphericFactor() : 1.0f;
    FVector SunDirToward = FVector::ZeroVector;
    bool    bHaveSun     = false;
    bool    bSunSource   = false;   // a directional source at all: the shared sets' PatternMean (SharedSetPatternMean)
    if (ThermalSubsys)
    {
        if (const UThermalObjectComponent* Sun = ThermalSubsys->FindDirectionalSource())
        {
            bSunSource   = true;
            SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
            bHaveSun     = !SunDirToward.IsNearlyZero();
        }
    }

    const float AirT_C = ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C;
    for (const TPair<TObjectPtr<UMaterialInstanceDynamic>, FThermalLevelKey>& P : MIDsMintedDuringWalk)
    {
        if (!P.Key) { continue; }

        // ADR-0027 2b: a MEMBER MID replays through the SAME push the per-capture loop gives it —
        // its own level's BaseT_C, the environment AT ITS ACTOR, and its own `m`. Without this it
        // would render the pooled creation default (the isotropic 0.25) about a level seeded at
        // its measured mean, on exactly the frame the object first appears.
        if (const FThermalMemberMID* Member = MemberMIDs.Find(P.Value))
        {
            PushMemberMIDScalars(P.Value, *Member, AtmFac, SunDirToward, bHaveSun);
            continue;
        }

        // The replay GetOrCreateInlineMID could not do at mint time: its level had not been seeded
        // yet, so BaseT_C would have been the 25 C struct default on the frame the MID appears.
        // PatternMean with it, from the same key: a shared set subtracts the `m` its level is solved
        // with (SharedSetPatternMean; ADR-0027 2b as amended 2026-12-21), not the creation default.
        // `CachedPushSolar_C` is the undiluted ENVIRONMENT gain; the per-level factor is this
        // key's own, from the same lookup as its base (ADR-0029 decision 3).
        // TODO(test): UNFENCED. Reaching this replay needs a MID minted DURING a membership
        // walk (`ColdStartScopesHeld > 0`), which wants the capture swap loop and a
        // render target; a deferral fixture would fence it.
        float Dilution = 1.0f;
        SetPassScalar(P.Key, TEXT("BaseT_C"), ResolveLevelT_C(P.Value, AirT_C, &Dilution));
        SetPassScalar(P.Key, TEXT("SolarGain_C"), CachedPushSolar_C * Dilution);
        SetPassScalar(P.Key, TEXT("SkyOpenness"), CachedPushSkyOpen);
        SetPassScalar(P.Key, TEXT("PatternMean"), SharedSetPatternMean(ThermalSubsys, P.Value, bSunSource));
    }
    MIDsMintedDuringWalk.Reset();
}

float UThermalSensor::ResolveLevelT_C(const FThermalLevelKey& Key, float FallbackAirT_C,
                                      float* OutSolarDilution /*=nullptr*/)
{
    // ADR-0029 decision 3: 1 is the honest answer on every path that does NOT find a level —
    // those push AIR as the base, and air carries no solar rise for a pattern to be diluted
    // against. Set first so no early return can leave it uninitialised.
    if (OutSolarDilution) { *OutSolarDilution = 1.0f; }
    UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys)
    {
        if (!bLoggedMissingLevel)
        {
            bLoggedMissingLevel = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material]: no UThermalWorldSubsystem — every MID falls back to "
                     "air temperature; no thermal levels exist in this world."));
        }
        return FallbackAirT_C;
    }
    if (const FThermalLevel* Level = ThermalSubsys->GetLevel(Key))
    {
        // ONE source and ONE lookup: the dilution the MID's gain carries is read off the
        // same level its base came from, never re-derived and never from a second GetLevel
        // that a sweep could have invalidated in between.
        if (OutSolarDilution) { *OutSolarDilution = Level->LastSolvedSolarDilution; }
        return Level->T_C;
    }
    // Every MID's creator registers its key, so this is a programming error, not a
    // scene-authoring one. Report once, then fall back to air rather than render a
    // sentinel that decodes as data.
    if (!bLoggedMissingLevel)
    {
        bLoggedMissingLevel = true;
        ensureMsgf(false,
            TEXT("ThermalSensor: no thermal level for key (scope=%d, name=%s, class=%u) — ")
            TEXT("a MID pool created a MID without registering its key. Falling back to air."),
            (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId);
    }
    return FallbackAirT_C;
}

float UThermalSensor::SharedSetPatternMean(const UThermalWorldSubsystem* ThermalSubsys, const FThermalLevelKey& Key,
                                           bool bSunSource)
{
    // ADR-0027 2b, amended 2026-12-21: a shared set's level is solved with `m` =
    // ComputeLevelSolarShapeFactor(Key) (the flat sheet's sin(elev) for every pooled, inline and ambient key), so
    // its pattern subtracts that same number, read from the same call AT THIS CAPTURE'S SUN. It used to keep the
    // isotropic 0.25, a sphere's mean, and once its level had settled every surface on such a set read
    // `alpha*Gain*SunVis*(m - 0.25)` too warm, sunlit or shaded. Level and pattern now cancel at equilibrium for
    // every shape. NOTE: a level that is NOT in equilibrium with this sun (held from another hour under a frozen
    // clock, or pinned) holds another sun share than the one subtracted here, so a body that is not a flat sheet
    // facing up then reads too cold by `alpha*Gain*SunVis*(m - its own mean)`; a flat sheet stays right.
    // No directional source: the solve's own answer is 0 and the shader multiplies the whole pattern by a sun
    // visibility of 0, so any number renders the same. The isotropic 0.25 is kept there because it is the value
    // these sets held before, so a sunless world's scalars, and its bytes, stay as they were by construction.
    if (!ThermalSubsys || !bSunSource) { return RS::Thermal::IsotropicPatternMean; }
    return ThermalSubsys->ComputeLevelSolarShapeFactor(Key);
}

void UThermalSensor::InitializeMaterialMode()
{
    if (!Config.ThermalPassMaterial)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material]: SourceMode=Material but no ThermalPassMaterial "
                 "assigned. Expected M_ThermalPass at /RealisticSensors/Materials/. "
                 "Material mode will produce no output until this is set."));
        return;
    }

    // RT for the material pass. Same dimensions as the primary stencil RT;
    // RGBA16f to preserve per-pixel ε / T_surface precision.
    ThermalDataRT = NewObject<UTextureRenderTarget2D>(this, TEXT("ThermalDataRT"));
    ThermalDataRT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA16f;
    ThermalDataRT->InitAutoFormat(ImageWidth, ImageHeight);
    ThermalDataRT->UpdateResourceImmediate(true);

    ThermalDataAsyncReadback = MakeUnique<FSensorAsyncReadback>();
    if (!ThermalDataAsyncReadback->Initialize(ImageWidth, ImageHeight, ESensorReadbackFormat::Hdr16f))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material]: Failed to initialize ThermalDataAsyncReadback"));
        ThermalDataAsyncReadback.Reset();
    }
    else
    {
        // Register so the base class's session-lifecycle hooks reset this
        // readback's queue on session takeover (avoids the "frame N from old
        // session lands in new dir" race).
        RegisterManagedReadback(ThermalDataAsyncReadback.Get());
    }

    // ADR-0023: second RT for the gated material-id pass (seg-style dual-pass,
    // mirrors InstanceRT). Only captured to when a material_type output is requested
    // (WantsMaterialIdPass) — allocated unconditionally here since Outputs can be
    // reconfigured at runtime; an idle RGBA16f RT is cheap.
    ThermalIdRT = NewObject<UTextureRenderTarget2D>(this, TEXT("ThermalIdRT"));
    ThermalIdRT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA16f;
    ThermalIdRT->InitAutoFormat(ImageWidth, ImageHeight);
    ThermalIdRT->UpdateResourceImmediate(true);

    ThermalIdAsyncReadback = MakeUnique<FSensorAsyncReadback>();
    if (!ThermalIdAsyncReadback->Initialize(ImageWidth, ImageHeight, ESensorReadbackFormat::Hdr16f))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material]: Failed to initialize ThermalIdAsyncReadback"));
        ThermalIdAsyncReadback.Reset();
    }
    else
    {
        RegisterManagedReadback(ThermalIdAsyncReadback.Get());
        ThermalIdAsyncReadback->SetCompanionRole(true);   // a companion channel
    }

    // ADR-0055: the sensor's own distance picture, BEFORE the first pass instance below (CreateThermalMID binds it to
    // each). R32f scene depth in cm; cleared to 0, which the pass reads as "no distance here" and keeps the pixel.
    TrueDepthRT = NewObject<UTextureRenderTarget2D>(this, TEXT("TrueDepthRT"));
    TrueDepthRT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_R32f;
    TrueDepthRT->ClearColor = FLinearColor::Transparent;
    TrueDepthRT->Filter = TF_Nearest;
    TrueDepthRT->InitAutoFormat(ImageWidth, ImageHeight);
    TrueDepthRT->UpdateResourceImmediate(true);

    PushSceneScalarsToMPC();
    BuildAmbientFallbackMID();

    if (Config.UntaggedFallback == EUntaggedFallback::StencilClass)
    {
        BuildClassFallbackMIDs();
    }

    BuildMaterialTypeMIDs();   // ADR-0020 per-slot material-type MID pool

    // The landscape's level (contract section 2). Exactly one, and only when the world
    // actually has a Landscape-class actor — the landscape carries a permanent
    // M_ThermalLandscape rather than a swapped MID, so nothing else would create it.
    // Its environment probe is the terrain's bounds centre, not the sensor's location:
    // the landscape IS the region.
    LandscapeLevelKey.Reset();
    {
        FBox LandscapeBounds(ForceInit);
        UWorld* InitWorld = GetWorld();
        UThermalWorldSubsystem* InitSubsys =
            InitWorld ? InitWorld->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (InitSubsys && InitSubsys->FindLandscapeBounds(LandscapeBounds))
        {
            LandscapeLevelKey = RS::Thermal::MakeLandscapeKey();
            RegisterLevelKey(*LandscapeLevelKey, Config.LandscapeThermal, LandscapeBounds.GetCenter());
        }
    }

    // The pooled keys are registered above; they are seeded here, and nothing else is created yet.
    //
    // ADR-0027 2b: MEMBER levels are NOT minted here, and no pre-capture walk exists to mint them.
    // They appear on the first capture and cold-start at their own fixed-point equilibrium,
    // which is path-free — so a member renders its correct level on the very frame it appears,
    // even though a `solve_steady_state` that ran before that capture never saw the key. What a
    // client DOES see is that `get_levels` carries no member level until one capture has run.
    // (The class-mean predecessor had to walk before the first solve, because a class key with no
    // membership relaxed to a FLAT level and the first frame rendered it. A member key has no such
    // half-state: it either exists, measured, or does not exist at all.)
    {
        UWorld* SeedWorld = GetWorld();
        if (UThermalWorldSubsystem* SeedSubsys = SeedWorld ? SeedWorld->GetSubsystem<UThermalWorldSubsystem>() : nullptr)
        {
            SeedSubsys->RequestColdStart();
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[material]: Initialized %dx%d RGBA16f, parent='%s', MPC='%s', "
             "fallback=%s (%d class MIDs, ambient MID=%s)"),
        ImageWidth, ImageHeight,
        *Config.ThermalPassMaterial->GetName(),
        Config.ThermalSceneMPC ? *Config.ThermalSceneMPC->GetName() : TEXT("(none)"),
        *UEnum::GetValueAsString(Config.UntaggedFallback),
        ClassFallbackMIDs.Num(),
        AmbientFallbackMID ? TEXT("yes") : TEXT("no"));

    // (M3.10.7: the old multi-sensor MPC footgun warning is gone — air temperature
    //  / solar gain / sky-view are per-actor MID scalars now, resolved per capture
    //  from the world environment; the only thing still pushed to the shared MPC is
    //  the directional sun, which is genuinely one-per-world, so multiple
    //  material-mode thermal sensors coexisting in a world is fine.)
}

void UThermalSensor::ShutdownMaterialMode()
{
    if (ThermalDataAsyncReadback)
    {
        UnregisterManagedReadback(ThermalDataAsyncReadback.Get());
        ThermalDataAsyncReadback->Shutdown();
        ThermalDataAsyncReadback.Reset();
    }

    if (ThermalDataRT)
    {
        ThermalDataRT->ReleaseResource();
        ThermalDataRT = nullptr;
    }

    // ADR-0023: tear down the material-id pass RT + readback (mirror ThermalDataRT).
    if (ThermalIdAsyncReadback)
    {
        UnregisterManagedReadback(ThermalIdAsyncReadback.Get());
        ThermalIdAsyncReadback->Shutdown();
        ThermalIdAsyncReadback.Reset();
    }

    if (ThermalIdRT)
    {
        ThermalIdRT->ReleaseResource();
        ThermalIdRT = nullptr;
    }

    // ADR-0055: the distance picture and the twins go with the pass instances.
    if (TrueDepthRT)
    {
        TrueDepthRT->ReleaseResource();
        TrueDepthRT = nullptr;
    }
    UncheckedTwins.Empty();
    DepthShiftTwins.Empty();
    LastTrueDepthState.Reset();
    LastDepthShiftSlots.Reset();

    ClassFallbackMIDs.Empty();
    AmbientFallbackMID = nullptr;

    // Shutdown is the last moment a stuck deferral of THIS sensor can be reported. It should be
    // impossible (every holder is RAII), and if it ever is not, the symptom downstream is silent: no
    // level created after the stick would ever seed, so under a frozen clock they render 25 C struct
    // defaults. The fence and the reset are this sensor's own — its count and its replay list. The
    // WORLD's depth and owed seed are left alone: another sensor may hold a world scope, and the seed
    // it owes is world state, reset only when the world subsystem deinitializes (testbed 2.1f B).
    // NOTE: no shutdown runs inside this sensor's own scope — ShutdownSensor is reached only from
    // EndPlay and a session-fixed change (configure / SetResolution / editor edit), and neither
    // scope destroys a component or reconfigures a sensor (testbed 2.1f "Reading").
    ensureMsgf(ColdStartScopesHeld == 0,
        TEXT("ThermalSensor[material]: shutting down with %d cold-start deferral(s) of its own still "
             "open — a walk did not release."),
        ColdStartScopesHeld);
    ColdStartScopesHeld = 0;
    MIDsMintedDuringWalk.Reset();

    // ADR-0027 2b: the member MIDs go, the member LEVELS stay. Deliberate, and the same rule the
    // pooled class/type/landscape keys have always had: a level is WORLD state (contract §2) and a
    // sensor ending play is not a statement about the world's temperatures. It also keeps reattach
    // mode honest — the re-attached sensor re-mints the same member keys on its first capture and
    // finds the levels still holding their history, exactly as it finds the pooled ones.
    MemberMIDs.Empty();
}

FThermalEnvironment UThermalSensor::ResolveThermalEnvironmentAt(const FVector& WorldLocation) const
{
    if (UWorld* World = GetWorld())
    {
        if (const UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            return ThermalSubsys->GetEnvironmentAt(WorldLocation);
        }
    }
    // No world subsystem (e.g. an editor preview world). The values are a default climate
    // profile's, as for a world with no profile (ADR-0048 decision 12: one set of defaults), at
    // noon: there is no subsystem clock here. Then the same pure sky resolve the subsystem runs at
    // the end of GetEnvironmentAt, because the struct's own sky fields are UNRESOLVED (since
    // ADR-0030 a −40 °C sky no model produced, `SkyEmissivity` 0 as the "never went through the
    // resolve" marker). So this path differs from a world with no profile only in having no
    // volumes and a fixed hour.
    // TODO(test): no automation covers this branch. Reaching it needs a UThermalSensor in a world
    // with NO UThermalWorldSubsystem, and the test fixture's world always has one (it is a
    // UWorldSubsystem, created with the world) — short of a null-subsystem seam there is nothing
    // cheap to construct. The pure resolve it calls IS covered (Sky.* tests); what is unverified
    // is only that this path reaches it.
    FThermalEnvironment Fallback;
    UThermalWorldSubsystem::ApplyClimateProfile(*GetDefault<UThermalClimateProfile>(), /*TimeOfDay_Hours=*/12.0f, Fallback);
    Fallback.SkyPrecipitationIntensity_mm_per_h = Fallback.PrecipitationIntensity;
    const RS::Thermal::FSkyResolveResult Sky = RS::Thermal::ResolveSky(
        { Fallback.AirTemperature_C, Fallback.Humidity_pct, Fallback.CloudCover,
          Fallback.SkyPrecipitationIntensity_mm_per_h,
          Fallback.ClearSkyModel, Fallback.SkyTemperature_C,
          Fallback.ClearSkyReferenceAir_C });
    Fallback.SkyTemperature_C       = Sky.SkyTemperature_C;
    Fallback.SkyEmissivity          = Sky.Emissivity;
    Fallback.VapourPressure_hPa     = Sky.VapourPressure_hPa;
    Fallback.CloudFractionEffective = Sky.CloudFractionEffective;
    // ADR-0031 — the reflected term reads this, so a fallback environment that left it at 0
    // would render every low-ε surface against a 0 °C sky. Filled from the same resolve.
    Fallback.SkyTemperatureInband_C = Sky.SkyTemperatureInband_C;
    Fallback.SkyInbandEmissivity    = Sky.InbandEmissivity;
    // ADR-0032 — for the same reason: a fallback environment that left these at 0 would build an
    // INVALID tilt table and silently drop every pixel back to the hemispherical sky.
    Fallback.SkyInbandClearEmissivity    = Sky.InbandClearEmissivity;
    Fallback.SkyInbandTotalEmissivityLBL = Sky.InbandTotalEmissivityLBL;
    return Fallback;
}

float UThermalSensor::ResolveLandscapeGroundTemperature_C(bool& bOutHaveLandscapeLevel) const
{
    bOutHaveLandscapeLevel = false;
    const UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (ThermalSubsys && LandscapeLevelKey.IsSet())
    {
        if (const FThermalLevel* Level = ThermalSubsys->GetLevel(*LandscapeLevelKey))
        {
            bOutHaveLandscapeLevel = true;
            // THE SAME `Level->T_C` `PushLandscapePassScalarsToMPC` pushes as `Land_BaseT_C`, via
            // the same key. One number: the ground a tilted surface reflects and the ground the
            // landscape material renders cannot drift apart, because there is only one read.
            //
            // NOTE what this is NOT: it is the landscape LEVEL's bulk temperature — one
            // bounds-centre environment probe for the whole terrain — not the terrain
            // temperature under THIS pixel. A surface leaning over sunlit asphalt beside shaded
            // grass reflects the terrain's single level either way. Sharpening that means a
            // per-pixel ground lookup, which needs the ground the surface FACES, which needs the
            // normal's azimuth — the same missing quantity ADR-0032 decision 4 defers the
            // specular model for.
            return Level->T_C;
        }
    }
    // No landscape level: the air, which is what ADR-0031's reflected term used for the whole
    // (1 − F_sky) partner. The caller logs it once.
    return CapturedEnvironment.AirTemperature_C;
}

void UThermalSensor::PushSceneScalarsToMPC() const
{
    UWorld* World = GetWorld();
    if (!World || !Config.ThermalSceneMPC) { return; }

    // M3.10.7: the only genuinely scene-global thermal state still pushed to the
    // MPC is the directional sun (Sun_Direction_Toward / Sun_Temperature_K /
    // Sun_Visibility). The former AmbientTemperature_C / SolarGain_C / SunExposureFactor
    // CollectionParameters are gone — air temperature and solar gain are spatially
    // varying now (and diurnal), so they go to per-actor MID scalars in
    // PushPerActorEnvironmentToMIDs. (Editor TODO: M_ThermalPass reads SolarGain_C
    // as a ScalarParameter, not a CollectionParameter; the per-pixel sun-shade
    // dot(WorldNormal, Sun_Direction_Toward.xyz)·SunVisibility is the sun mask.)
    if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
    {
        ThermalSubsys->PushSceneThermalScalars(Config.ThermalSceneMPC);
    }
}

void UThermalSensor::PushLandscapePassScalarsToMPC(bool bActive) const
{
    // #96: a landscape renders its own material rather than a per-component swap.
    //
    // CORRECTED 2026-08-13. This comment used to claim the swap "cannot
    // reach a landscape" for BOTH paths: legacy gated by FLandscapeVertexFactory on
    // bIsUsedWithLandscape, and Nanite baking its material instance at build time. The
    // Nanite half is FALSE on UE 5.8 — ULandscapeNaniteComponent derives from
    // UStaticMeshComponent, so the swap loop finds it and SetMaterial sticks (measured:
    // 'LandscapeNaniteComponent_0, slots=64' in the swap list, terrain rendering its SEMANTIC
    // class ε instead of this material's output — S07's landscape carries RS_Seg=Road, and Road
    // maps to the Asphalt preset at ε 0.93). The swap loop now skips components
    // whose class name contains "Landscape"; that skip is what makes this design work,
    // NOT the engine's indifference. The legacy claim is untested here — do not rely on
    // it either.
    //
    // The landscape carries a PERMANENT M_ThermalLandscape. Instead the
    // landscape carries a PERMANENT M_ThermalLandscape that gates its output on the MPC
    // scalar ThermalPassActive: 0 → its normal visible look; 1 → thermal-encoded
    // emissive (the layout of Thermal/ThermalPixelDecode.h, through MF_ThermalEncode),
    // sourcing the flat terrain state from the MPC scalars set here. See ADR-0010
    // (2026-05-21 landscape addendum) and task #96.
    UWorld* World = GetWorld();
    if (!World || !Config.ThermalSceneMPC) { return; }
    UMaterialParameterCollectionInstance* MPCI = World->GetParameterCollectionInstance(Config.ThermalSceneMPC);
    if (!MPCI) { return; }

    MPCI->SetScalarParameterValue(TEXT("ThermalPassActive"), bActive ? 1.0f : 0.0f);
    if (!bActive) { return; }

    RS::Thermal::Branch::FSceneValues Land;
    ComputeLandscapePassValues(Land);
    MPCI->SetScalarParameterValue(TEXT("Land_BaseT_C"),     Land.LandBaseT_C);
    MPCI->SetScalarParameterValue(TEXT("Land_SolarGain_C"), Land.LandSolarGain_C);
    MPCI->SetScalarParameterValue(TEXT("Land_SkyView"),     Land.LandSkyView);
    MPCI->SetScalarParameterValue(TEXT("Land_PatternMean"), Land.LandPatternMean);
    if (Land.LandEnvFieldActive > 0.5f)
    {
        MPCI->SetVectorParameterValue(TEXT("Land_EnvFieldMin"),
                                      FLinearColor(Land.LandEnvFieldMin.X, Land.LandEnvFieldMin.Y, 0.f, 0.f));
        MPCI->SetVectorParameterValue(TEXT("Land_EnvFieldSize"),
                                      FLinearColor(Land.LandEnvFieldSize.X, Land.LandEnvFieldSize.Y, 0.f, 0.f));
    }
    MPCI->SetScalarParameterValue(TEXT("Land_EnvFieldActive"), Land.LandEnvFieldActive);
}

void UThermalSensor::ComputeLandscapePassValues(RS::Thermal::Branch::FSceneValues& Out) const
{
    UWorld* World = GetWorld();
    if (!World) { return; }

    // Flat single-class terrain: mirror the ambient-fallback MID (BaseT = air temp,
    // solar = surface-gain·α·atmospheric, sky-view = clamped openness) at the sensor
    // location. The material applies the per-pixel sun-shade itself from WorldNormal +
    // the Sun_* MPC params (already pushed by PushSceneScalarsToMPC). Diurnal-tracking
    // because CapturedEnvironment is refreshed each capture.
    const UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>();
    // The ATMOSPHERIC half, not sin(elev)^k — see PushPerActorEnvironmentToMIDs for the full
    // reason. The landscape material's pattern is `Land_SolarGain_C·(sat(N·Sun)·ShadowVis −
    // Land_PatternMean)`, so its per-pixel term carries the geometric sin(elev) exactly as a
    // mesh MID's does.
    const float AtmFac = ThermalSubsys ? ThermalSubsys->GetSolarAtmosphericFactor() : 1.0f;
    const FThermalEnvironment& Env = CapturedEnvironment;

    // The landscape's bulk temperature is its LEVEL (contract section 2), probed at the
    // terrain's bounds centre. Air only when this world has no landscape at all.
    //
    // ITS α COMES FROM THE SAME PLACE (M1 r2 finding F1, 2026-09-20). A mesh MID is pushed a
    // `SolarAbsorptivity` scalar the shader multiplies into the pattern per pixel; the landscape
    // material is pushed NO such scalar, so nothing carried α into its render and it drew its
    // pattern at an effective α of 1 while its LEVEL used `Config.LandscapeThermal`'s 0.8.
    // Measured on M1 at 14:00: pushed gain 34.38 against a required 31.56, and a shaded terrain
    // pixel 2.2 °C below its own no-sun equilibrium. So α rides in the pushed GAIN instead —
    // read off the LEVEL that was registered, which is the one authority for what this key's
    // physics was solved with. Reading `Config.LandscapeThermal` here instead would be a second
    // reading of a value another sensor's registration may have won.
    //
    // AND ITS SOLAR DILUTION, FOR THE SAME REASON (ADR-0028 decision 6). Adding the ground
    // conductance shrinks what the LEVEL gained from the sun, from `S/(h_c + F·h_r)` to
    // `S/H`. A pattern is zero-mean about that level, so its gain has to shrink by the same
    // factor or the shaded end lands below the no-sun equilibrium the solver just computed —
    // the identical defect ADR-0027 decision 6b found on the bound-actor path, reached by a
    // different route. ONE source: the solver publishes the ratio it used; this reads it.
    float LandBaseT_C = Env.AirTemperature_C;
    float LandAlpha   = FMath::Clamp(Config.LandscapeThermal.SolarAbsorptivity, 0.0f, 1.0f);
    float LandDilution = 1.0f;
    if (ThermalSubsys && LandscapeLevelKey.IsSet())
    {
        if (const FThermalLevel* Level = ThermalSubsys->GetLevel(*LandscapeLevelKey))
        {
            LandBaseT_C  = Level->T_C;
            LandAlpha    = FMath::Clamp(Level->Mat.SolarAbsorptivity, 0.0f, 1.0f);
            LandDilution = Level->LastSolvedSolarDilution;
        }
    }

    // ONE landscape scan per capture, here, serving BOTH consumers below: the Land_PatternMean
    // grid and the env-field region. One actor iteration, and the subsystem's own trace cache
    // self-invalidates on the bounds, so re-scanning costs nothing and removes the way the two
    // could disagree — an init-time member would describe the world as it was when this sensor
    // was initialised, not the world this capture renders.
    FBox LandscapeBounds(ForceInit);
    const bool bHaveLandscape =
        ThermalSubsys ? ThermalSubsys->FindLandscapeBounds(LandscapeBounds) : false;

    // Mean of the material's sun pattern `saturate(N.Sun)*ShadowVis` over the landscape — MEASURED
    // over the actual terrain surface, not assumed flat, and carrying the shadow term
    // exactly when this sensor renders the sun depth map. 0 with no directional source.
    // `SunDirToward` is the unit vector toward the sun; it is the SAME vector the MPC's
    // `Sun_Direction_Toward` carries, because FindDirectionalSource only returns Directional-shape
    // components and GetEffectiveDirectionOrPosition returns `-GetForwardVector()` for those —
    // already unit, so PushSceneThermalScalars' unnormalised read and this GetSafeNormal() agree.
    float SinElev     = 0.0f;
    float PatternMean = 0.0f;
    bool  bMeanUsedOcclusion  = false;
    float MeanShadowedFrac    = 0.0f;
    // ADR-0027: the LEVEL's own m, for the log line below. The level always asks for occlusion and
    // lets the world cvar decide, while THIS push asks for it only when this sensor renders the sun
    // depth map — so when the two differ, the terrain pixels sit above the level by
    // Land_SolarGain_C·(LevelMean − PatternMean) and the gap has to be readable rather than
    // re-derived. S07 is that sensor today.
    float LevelPatternMean = 0.0f;
    if (ThermalSubsys)
    {
        if (const UThermalObjectComponent* Sun = ThermalSubsys->FindDirectionalSource())
        {
            const FVector SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
            SinElev     = (float)SunDirToward.Z;
            if (bHaveLandscape && LandscapeBounds.IsValid)
            {
                // The sensor's OWN flag decides whether ShadowVis is a real factor: it is a
                // top-level UPROPERTY (CameraSensorBase), NOT inside Config.
                PatternMean = ThermalSubsys->ComputeLandscapeSunPatternMean(
                    LandscapeBounds, SunDirToward, bThermalUsesSunShadowDepthMap);
                bMeanUsedOcclusion = ThermalSubsys->DidLastPatternMeanUseOcclusion();
                MeanShadowedFrac   = ThermalSubsys->GetLastPatternMeanShadowedFraction();
                // Read through the SAME accessor the level solve uses, not a second call with
                // occlusion forced on: one spelling of "what the level thinks the terrain's mean
                // incidence is", so the printed gap cannot drift from the real one.
                LevelPatternMean = ThermalSubsys->ComputeLevelSolarShapeFactor(
                    RS::Thermal::MakeLandscapeKey());
            }
            else
            {
                PatternMean      = FMath::Max(0.0f, SinElev);
                LevelPatternMean = PatternMean;
            }
        }
    }

    Out.LandBaseT_C = LandBaseT_C;
    // DEBT(stage): S09's landscape material feeds `region_alpha / REF_ALPHA` (REF_ALPHA = 0.90,
    // a graph constant in the testbed's stages/S09_Outdoor/source/ue_build_material.py) into
    // `MF_ThermalEnvT.GainScale`, which since Task 9 IS the shadow-visibility input — so it
    // multiplies the per-pixel `sat(N·Sun)·Vis` term ONLY, not the `− PatternMean` term. Two
    // consequences, and the second is the one easy to miss: each region's lit-to-shadow STEP
    // scales by `region_α/0.90`, AND each region's OFFSET from the shared landscape level scales
    // with it too, so the regions' spreads about the level all move when this pushed number
    // moves. The pushed gain now carries the landscape's own α (0.8 by default) while the graph
    // still divides by 0.90, so S09's regions render 0.8/0.9 of what they were authored against.
    // The proper version is one of two: the stage sets `Config.LandscapeThermal.SolarAbsorptivity`
    // to its material's REF_ALPHA, or the material reads a pushed reference instead of a graph
    // constant. Not fixed here — it is a stage/material edit, and this commit touches neither.
    // NOTE: `Env` here is `CapturedEnvironment`, resolved at the SENSOR, while the landscape
    // LEVEL probes at the terrain's bounds CENTRE (RegisterLevelKey, above). On a map whose
    // climate varies spatially — a weather volume over part of the terrain — the gain and the
    // level it is a pattern about are read from two different environments, and the shaded-end
    // identity drifts by α·atm·(G_sensor − G_centre)·m. Every stage today has one bedrock
    // profile, so the two agree exactly; stated because nothing would report it if they stopped.
    Out.LandSolarGain_C = Env.SolarSurfaceGain_C * LandAlpha * AtmFac * LandDilution;
    Out.LandSkyView     = FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f);
    Out.LandPatternMean = PatternMean;
    // Report the pushed number against the flat form so a stage log carries what relief bought.
    // Throttled to CHANGES: the mean only moves when the sun does, so a capture burst logs once.
    if (!FMath::IsNearlyEqual(PatternMean, LastLoggedPatternMean, 1.e-4f))
    {
        LastLoggedPatternMean = PatternMean;
        // BOTH means (ADR-0027): what this sensor PUSHES, and what the LEVEL solved against.
        // `level_delta` is the terrain's pixel offset above its own level in units of
        // Land_SolarGain_C·α — 0 when this sensor renders the depth map, and the size of S07's
        // unshadowed-pattern limitation when it does not.
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor %s: Land_PatternMean=%.4f (flat sin(elev)=%.4f, delta %+.4f, "
                 "occlusion %s, shadowed %.3f); level m=%.4f, level_delta %+.4f"),
            *GetName(), PatternMean, FMath::Max(0.0f, SinElev), PatternMean - FMath::Max(0.0f, SinElev),
            bMeanUsedOcclusion ? TEXT("on") : TEXT("off"), MeanShadowedFrac,
            LevelPatternMean, PatternMean - LevelPatternMean);
    }
    // Consumed since Task 9: MPC_ThermalScene carries the Land_PatternMean scalar and
    // MF_ThermalEnvT feeds it to MF_ThermalCore, so the landscape pattern is
    // Land_SolarGain_C·Vis·(saturate(N·Sun)·ShadowVis − Land_PatternMean). For that to be zero-mean
    // about the LEVEL, Land_PatternMean must be E[saturate(N·Sun)] over the terrain that is actually
    // there — which is what ComputeLandscapeSunPatternMean measures (owner decision
    // 2026-09-01; contract §12 item 1). sin(elev) is only its FLAT special case, and over relief it
    // is wrong by Land_SolarGain_C·(E[saturate(N·Sun)] − sin(elev)), signed by the sun: at HIGH sun
    // the spread of normals pulls the true mean BELOW sin(elevation) (E[N] of unit normals about up
    // has magnitude < 1) and the ground read cold; at LOW sun the saturate() clips every away-facing
    // slope to 0, lifting it ABOVE sin(elevation) (elev 10° with ±30° slopes: 0.32 vs 0.17) and the
    // ground read warm. That is the datum this replaced: S14 measured residual −0.940 °C at a
    // 4.93 °C spread over a Z-scaled mound, and S07's terrain sat 44.3 °C against a 49.16 °C level
    // (−4.8 °C) under the sin(elev) form. A truly flat landscape measures back to sin(elev)
    // exactly, so S14's plane invariant is unaffected.
    // The mean carries ShadowVis too, exactly when this sensor renders the sun-POV depth map: with
    // the map ON and an unshadowed mean the terrain sat gain·(shadowed fraction)·(mean lit value)
    // below its level everywhere. `rs.Thermal.LandscapePatternMeanOcclusion 0` forces the old,
    // unshadowed form — a referee probe, never a capture setting.

    // --- Spatial weather for the landscape: bake the env-field texture (ADR-0017) -----
    // The landscape is an AREA consumer — it can't take a per-object MID (#96: it ignores runtime
    // material/MID swaps), and weather must not live on the MPC (ADR-0011). So each capture we bake
    // GetEnvironmentAt + the per-texel surface-condition resolve onto Config.EnvFieldTexture (a
    // persistent PF_FloatRGBA asset M_ThermalLandscape samples by world XY), and push only the
    // world→UV transform to the MPC (geometry, not weather state). ONE resolver; per-texel overlap
    // by Priority; snow & rain & any future kind fall out of the same bake. Supersedes the slice-5
    // Land_Rain* OBB transport.
    // No landscape, no bake: the field's only reader is a landscape material that samples it through
    // MPC_ThermalScene's Land_EnvField* (today the testbed's M_ThermalLandscape_S09; RS's own
    // M_ThermalLandscape does not read it), so a world without a landscape has nothing to bake it for.
    // Test: RealisticSensors.Thermal.SolarShape.PatternGain, section (d).
    // NOTE: the cost (measured 2026-11-06 with a timing probe, testbed S06 and S11, 128² target): a
    // bake that runs is ~35 ms, ~72 ms on S11's first (that one also fills the ground-Z cache), not
    // the ~1.4 ms once measured. It includes the upload's FlushRenderingCommands; how the 35 ms splits
    // between the texel loop and that flush is not measured. The bake skips itself only while its
    // signature holds, and the signature folds the time of day, so with the clock running it bakes on
    // EVERY capture: a consumer's no-landscape world spent 35.6 ms of a 36 ms thermal pass on it.
    // A landscape scene with a running clock still pays it; making that cheaper is an open decision.
    if (ThermalSubsys && Config.EnvFieldRT && bHaveLandscape)
    {
        // World rectangle the field covers = the landscape's XY bounds, from the ONE scan above —
        // literally the same FBox the Land_PatternMean grid traced, so the two cannot describe
        // different terrain.
        const FVector2D MinXY(LandscapeBounds.Min.X, LandscapeBounds.Min.Y);
        const FVector2D SizeXY(LandscapeBounds.Max.X - LandscapeBounds.Min.X,
                               LandscapeBounds.Max.Y - LandscapeBounds.Min.Y);
        // Fallback ground Z for a texel whose down-trace finds no terrain.
        const float SampleZ = static_cast<float>(LandscapeBounds.GetCenter().Z);
        // Trace span for the per-texel ground-Z (ADR-0017): a margin above the highest terrain down to
        // below the lowest so every column's true surface is found.
        const float kZMargin  = 1000.0f;    // 10 m headroom above peaks / below valleys
        const float TraceZTop = static_cast<float>(LandscapeBounds.Max.Z) + kZMargin;
        const float TraceZBot = static_cast<float>(LandscapeBounds.Min.Z) - kZMargin;
        ThermalSubsys->BakeEnvironmentField(Config.EnvFieldRT, MinXY, SizeXY, SampleZ, TraceZTop, TraceZBot);
        // Material UV = (AbsWorldPos.xy - Min) / Size — identical mapping to the bake (auto-consistent).
        Out.LandEnvFieldMin    = FVector2f(MinXY);
        Out.LandEnvFieldSize   = FVector2f(SizeXY);
        Out.LandEnvFieldActive = 1.0f;
    }
    else
    {
        // No field texture wired, or no landscape → material no-ops the weather term (dry terrain).
        Out.LandEnvFieldActive = 0.0f;
    }
}

// ----------------------------------------------------------------------------
// M3.10.3 + M3.10.7 — per-actor environment push to MIDs (BaseT_C / SolarGain_C)
// ----------------------------------------------------------------------------

void UThermalSensor::FoldRenderSetAfterWalk()
{
    // THE render set of the capture that just walked. See the header for why this cannot
    // live in `PushPerActorEnvironmentToMIDs`.
    PendingRenderSetHash           = 0;
    PendingRenderSetCount          = 0;
    PendingRenderSetComponentCount = 0;

    // Tagged per-actor bindings: one MID per actor, no sub-granularity to lose, so they fold with
    // a component count of 1. (M1 has none of these; the staircase stages are mostly these.)
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (!Binding.MID || !Binding.Actor.IsValid()) { continue; }
        RS::Thermal::AccumulateRenderSet(PendingRenderSetHash, PendingRenderSetCount,
                                         PendingRenderSetComponentCount, Binding.ActorName, 1);
    }

    // Member MIDs: the auto-realism tier, and on M1 the ONLY tier — the foliage and grass the
    // residency race adds and drops. The count is how many COMPONENTS resolved to that member in
    // THIS walk, so partial residency inside one key is visible.
    for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : MemberMIDs)
    {
        if (!P.Value.MID || !P.Value.Actor.IsValid()) { continue; }
        const int32* Resolved = MemberComponentsThisWalk.Find(P.Key);
        RS::Thermal::AccumulateRenderSet(
            PendingRenderSetHash, PendingRenderSetCount, PendingRenderSetComponentCount,
            P.Key.Actor.ToString() + TEXT("/") + P.Key.Name.ToString(),
            Resolved ? *Resolved : 0);
    }
}

void UThermalSensor::PushPerActorEnvironmentToMIDs()
{
    UWorld* World = GetWorld();
    if (!World) { return; }

    // M3.10.7 R12: the per-pixel solar gain is scaled by the sun's current ATMOSPHERIC factor
    // (0 at night) so the diurnal cycle is visible; the material then further scales it
    // per-pixel by α_s · max(0, normal·sunDir) · Sun_Visibility.
    //
    // WHY THE ATMOSPHERIC HALF AND NOT `GetSolarElevationFactor` (M1 r2 finding F1, 2026-09-20).
    // The shader writes `T = BaseT_C + α_s·SolarGain_C·SunVis·(sat(N·Sun)·Vis − PatternMean)`, so
    // the per-pixel term ALREADY carries the geometric sin(elev) inside `N·Sun`. ADR-0027
    // decision 1 split the level's solar rise into a SHAPE half `m` and an ATMOSPHERIC half
    // `sin(elev)^(k−1)`; the pattern's `sat(N·Sun)` IS the shape half, per pixel, so the gain
    // beside it can only be the atmospheric one. `sin(elev)^k` counted the geometry twice.
    // Until this line was fixed, the pattern push predated that split and still used sin^k.
    //
    // WHAT THAT BUYS, stated so it can be refereed: a SHADED pixel (sat(N·Sun)·Vis = 0) then
    // renders exactly `level − α·gain·m` == the key's own no-sun equilibrium `T − DeltaSolar_C`
    // — one solar model read at its two ends, instead of two that agree nowhere. S14's
    // `SPHERE AMPLITUDE` / `SPHERE SHADED END` checks assert both ends; they were RED here and
    // are the reason this line reads as it does.
    //
    // THAT IDENTITY NEEDS THE KEY'S OWN SunVis IN THE GAIN, and this `AtmFac` alone does not
    // carry it — `DeltaSolar_C` is `G·α·SunVis·m·atm`. It holds here because every key this
    // block pushes (pooled class / type / ambient / inline) resolves `SunVis = 1` by contract
    // section 3: a LEVEL has no trace of its own, and occlusion is the material's per-pixel
    // `ShadowVis`. The BOUND per-actor push below is the one whose base can carry a traced
    // SunVis < 1, and it multiplies it in explicitly — see the block there for the S09
    // measurement that found it.
    //
    // NOTE: that identity holds only while the climate profile's BULK and SURFACE gains are
    // EQUAL — the level uses `SolarBulkGain_C` and this pattern `SolarSurfaceGain_C`, two
    // authored numbers. Every shipped ClimateProfile preset sets them equal (40/40 temperate,
    // 20/20 winter, 50/50 desert, 50/50 indoor, 10/10 overcast) and `UThermalClimateProfile`'s
    // own defaults are 35/35, but the bare `FThermalEnvironment` fallback is 20 vs 15, so a
    // world with NO profile renders a shaded end 5 °C·α·m off its level. Deliberately NOT
    // unified here (that is `FThermalEnvironment`'s standing TODO(refactor)); S14 asserts the
    // equality as a precondition rather than assuming it.
    const UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>();
    const float AtmFac = ThermalSubsys ? ThermalSubsys->GetSolarAtmosphericFactor() : 1.0f;

    // The unit vector TOWARD the sun, for the per-actor PatternMean push at the bottom of this
    // function. Resolved HERE from the same two calls PushLandscapePassScalarsToMPC
    // makes (FindDirectionalSource + GetEffectiveDirectionOrPosition, ~890), rather than kept in a
    // member that function sets: it early-outs when the sensor has no Config.ThermalSceneMPC, and
    // nothing orders the two pushes, so a shared member would silently hand this loop a stale or
    // zero direction on exactly the sensors that have no landscape. One registry scan per capture.
    // No directional source at all => bHaveSun false => the isotropic 0.25 is pushed and the term
    // vanishes anyway, because the material multiplies the whole pattern by SunVis, which is 0.
    FVector SunDirToward = FVector::ZeroVector;
    bool    bHaveSun     = false;
    // Kept, not scoped away: the per-binding branch below tests whether a directional source
    // exists at all before trusting a component's stored sun visibility.
    const UThermalObjectComponent* SunComp =
        ThermalSubsys ? ThermalSubsys->FindDirectionalSource() : nullptr;
    if (SunComp)
    {
        SunDirToward = SunComp->GetEffectiveDirectionOrPosition().GetSafeNormal();
        bHaveSun     = !SunDirToward.IsNearlyZero();
    }
    int32 NumMeanMeasured  = 0;
    int32 NumMeanIsotropic = 0;

    // The sensor steps NOTHING here (surface-state contract section 2): every MID's
    // BaseT_C is READ from its key's level on UThermalWorldSubsystem, which the one
    // thermal clock advances. There is no dt, no cache and no physics copy left in this
    // file — a frozen clock freezes these temperatures because the LEVELS are frozen.

    // ADR-0010: shared untagged-fallback class MIDs render at their class LEVEL against
    // the sensor-location environment, not a flat air-temp. Each class carries an
    // FMaterialThermal in its palette entry (ε, α, τ-preset, T-offset, plus
    // micro-variation gains). Per-pixel sun-shade and sky-view continue to render via
    // the existing axis-3 shader layers.
    {
        const FThermalEnvironment& Env = CapturedEnvironment;
        // ADR-0029 decision 3 (which replaced ADR-0028's `NOTE:` here): EVERY level-backed
        // pattern gain carries its own level's `W_env/H`, not just the landscape's. A mesh
        // key now has two ways to get an extra weight — a ground term under a road or a
        // boulder (ADR-0028's stated follow-up, now allowed on any level) and an air
        // coupling above 1 on foliage — so "the ratio is exactly 1 for every mesh key" has
        // stopped being true and the multiply cannot be skipped anywhere.
        //
        // `FallbackSolar` stays the UNDILUTED environment gain, because these pools are
        // several DIFFERENT levels (one per class, one per type, one per inline hash, plus
        // the ambient key) and the dilution is per level — it is applied at each push from
        // the same `ResolveLevelT_C` lookup that produced that MID's base, so a gain and the
        // base it is a pattern about can never come from two different levels. It is also
        // what `CachedPushSolar_C` has to hold for the lazily-minted replays below, which
        // reach their own keys at a different time.
        //
        // WHAT IS FENCED, EXACTLY — there are EIGHT level-backed push sites, not seven.
        // `RealisticSensors.Thermal.SolarShape.PatternGain` reads the pushed scalar back off
        // the MID for FIVE of them: the INLINE pool and the MEMBER push (block (e)), and the
        // TYPE, CLASS and bound-`bUsesTier1` pushes (block (f)). Deleting any of those five
        // multiplies is red.
        // THREE ARE UNFENCED, each carrying its own `TODO(test):` at the line rather than
        // only here: the AMBIENT pool's dilution multiply (below — its pushed gain IS read
        // back, by the same test's block (c), but at a dilution of 1, so the multiply alone is
        // unfenced), and the two lazily-minted replays
        // (`FlushMIDsMintedDuringWalk`, `GetOrCreateInlineMID`). The replays need a MID
        // minted DURING a membership walk, which wants the capture swap loop and a render
        // target a NullRHI test world has not got.
        //
        // TODO(stage): and NO RENDER REFEREES ANY OF IT. Every mesh key in every shipped stage
        // still has a dilution of 1 — S14's sphere is `Stone` at scale 1 with no ground — so
        // reverting a multiply moves no stage's PIXELS. A render-level referee needs a stage
        // object authored with `AirCouplingScale > 1` or `GroundThermalInertia_tiu > 0` and a
        // shaded-end check on its pixels, the way S14 refereed the landscape's. M1's own
        // canopy numbers are the first measurement, and they are not a gate.
        const float FallbackSolar   = Env.SolarSurfaceGain_C * AtmFac;
        const float FallbackSkyOpen = FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f);

        // ADR-0027 2b, amended 2026-12-21: a POOLED class/type/inline/ambient MID subtracts the
        // `m` its own LEVEL is solved with, read from the solve for the same key
        // (SharedSetPatternMean), pushed every capture beside its `BaseT_C` because it follows the
        // sun. For these keys that `m` is the flat sheet's sin(elev) (`bShapeMeasured=false`). The
        // isotropic 0.25 these sets kept until then is a sphere's mean: about a level solved for a
        // flat sheet it put every surface on the set `alpha*Gain*SunVis*(sin(elev) - 0.25)` too
        // warm, sunlit or shaded (too cool below 14.5 degrees of sun). Every MEASURABLE member
        // renders through its own member MID instead (the loop at the bottom of this function),
        // with its own level and its own m.
        //
        // NOT the class's area-weighted member mean: that predecessor is what S14 killed: one
        // 30 x 24 m wall dominated the Stone type's mean and the sphere rendered its pattern about
        // the WALL's number, +0.74 C off its own level.
        const bool bSunSource = (SunComp != nullptr);   // SharedSetPatternMean's no-sun case

        if (WorldLabelPalette())
        {
            // Build a quick ClassID → palette entry lookup so we don't walk
            // Classes per MID. Palettes are small (~20-30 entries); the cost
            // is dominated by the SetScalarParameterValue calls anyway, but
            // the map keeps the loop O(N) instead of O(N²).
            TMap<uint8, const FSemanticClassEntry*> EntryByID;
            EntryByID.Reserve(WorldLabelPalette()->Classes.Num());
            for (const FSemanticClassEntry& E : WorldLabelPalette()->Classes)
            {
                EntryByID.Add(E.ClassID, &E);
            }

            for (const TPair<uint8, TObjectPtr<UMaterialInstanceDynamic>>& Pair : ClassFallbackMIDs)
            {
                UMaterialInstanceDynamic* MID = Pair.Value;
                if (!MID) { continue; }

                const FSemanticClassEntry* const* EntryPtr = EntryByID.Find(Pair.Key);
                if (!EntryPtr || !*EntryPtr)
                {
                    // No palette entry for this MID's class: BuildClassFallbackMIDs constructed the MIDs
                    // from the palette, so this takes a palette that lost the entry afterwards. Keep the
                    // legacy flat-T behaviour rather than NaN. The set draws about air here, with no level,
                    // so it takes the isotropic pattern mean: an earlier capture may have pushed a level's
                    // sun share (SharedSetPatternMean), which no longer belongs to anything.
                    SetPassScalar(MID, TEXT("BaseT_C"), Env.AirTemperature_C);
                    SetPassScalar(MID, TEXT("SolarGain_C"), FallbackSolar);
                    SetPassScalar(MID, TEXT("SkyOpenness"), FallbackSkyOpen);
                    SetPassScalar(MID, TEXT("PatternMean"), RS::Thermal::IsotropicPatternMean);
                    continue;
                }
                const FMaterialThermal Mat = (*EntryPtr)->GetEffectiveMaterialThermal();

                float Dilution = 1.0f;
                const float BaseT_C = ResolveLevelT_C(RS::Thermal::MakeClassKey(Pair.Key),
                                                      Env.AirTemperature_C, &Dilution);

                SetPassScalar(MID, TEXT("BaseT_C"), BaseT_C);
                SetPassScalar(MID, TEXT("SolarGain_C"), FallbackSolar * Dilution);
                SetPassScalar(MID, TEXT("SkyOpenness"), FallbackSkyOpen);
                SetPassScalar(MID, TEXT("PatternMean"),
                    SharedSetPatternMean(ThermalSubsys, RS::Thermal::MakeClassKey(Pair.Key), bSunSource));
                // ADR-0010 micro-variation params (consumed by shader in P3;
                // pushed in P2 so the material has them populated and the next
                // shader update needs no additional C++ wiring).
                SetPassScalar(MID, TEXT("CurvatureGain"),    Mat.CurvatureGain);
                SetPassScalar(MID, TEXT("NoiseScale"),       Mat.NoiseScale);
                SetPassScalar(MID, TEXT("NoiseAmplitude_C"), Mat.NoiseAmplitude_C);
            }
        }
        else
        {
            // No palette → no FMaterialThermal source; fall back to flat air-T
            // for any pre-existing class MIDs, with the isotropic pattern mean (no level, so no
            // level's sun share: see the branch above).
            for (const TPair<uint8, TObjectPtr<UMaterialInstanceDynamic>>& Pair : ClassFallbackMIDs)
            {
                if (UMaterialInstanceDynamic* MID = Pair.Value)
                {
                    SetPassScalar(MID, TEXT("BaseT_C"), Env.AirTemperature_C);
                    SetPassScalar(MID, TEXT("SolarGain_C"), FallbackSolar);
                    SetPassScalar(MID, TEXT("SkyOpenness"), FallbackSkyOpen);
                    SetPassScalar(MID, TEXT("PatternMean"), RS::Thermal::IsotropicPatternMean);
                }
            }
        }

        // Ambient fallback MID — used when UntaggedFallback==Ambient OR for meshes with
        // no stencil under StencilClass. It has no palette class, so its material bundle
        // is authored on Config.AmbientThermal and it reads the ambient key's level like
        // every other pool.
        if (AmbientFallbackMID)
        {
            // TODO(test): the `* AmbientDilution` below is UNFENCED (ADR-0029 decision 3).
            // `RealisticSensors.Thermal.SolarShape.PatternGain` block (c) does read this MID's
            // `SolarGain_C` back, but with an ambient dilution of 1, so deleting the multiply is
            // green. The ambient key's dilution is 1 in every shipped scene too
            // (`Config.AmbientThermal` authors no coupling and no ground), which is exactly why
            // it would go unnoticed. The fence needs an ambient key whose dilution is not 1.
            float AmbientDilution = 1.0f;
            SetPassScalar(AmbientFallbackMID, TEXT("BaseT_C"),
                ResolveLevelT_C(RS::Thermal::MakeAmbientKey(), Env.AirTemperature_C, &AmbientDilution));
            SetPassScalar(AmbientFallbackMID, TEXT("SolarGain_C"), FallbackSolar * AmbientDilution);
            SetPassScalar(AmbientFallbackMID, TEXT("SkyOpenness"), FallbackSkyOpen);
            SetPassScalar(AmbientFallbackMID, TEXT("PatternMean"),
                SharedSetPatternMean(ThermalSubsys, RS::Thermal::MakeAmbientKey(), bSunSource));
        }

        // ADR-0020: push env to the per-material-type MIDs (mirror of the
        // ClassFallbackMIDs push above). Each type reads its own LEVEL, so a library
        // type now carries stored heat and its own τ across the diurnal sweep.
        for (const TPair<FName, TObjectPtr<UMaterialInstanceDynamic>>& Pair : MaterialTypeMIDs)
        {
            if (UMaterialInstanceDynamic* MID = Pair.Value)
            {
                // The site ADR-0029 exists for: a library TYPE is where `Vegetation` gets its
                // air coupling and `Road` its ground term, so this is the mesh push whose
                // dilution is first not 1.
                float TypeDilution = 1.0f;
                SetPassScalar(MID, TEXT("BaseT_C"),
                    ResolveLevelT_C(RS::Thermal::MakeTypeKey(Pair.Key), Env.AirTemperature_C, &TypeDilution));
                SetPassScalar(MID, TEXT("SolarGain_C"), FallbackSolar * TypeDilution);
                SetPassScalar(MID, TEXT("SkyOpenness"), FallbackSkyOpen);
                SetPassScalar(MID, TEXT("PatternMean"),
                    SharedSetPatternMean(ThermalSubsys, RS::Thermal::MakeTypeKey(Pair.Key), bSunSource));
            }
        }

        // ADR-0022: cache the ENVIRONMENT scalars so a lazily-minted inline MID can
        // replay them (GetOrCreateInlineMID), then push them to the inline-override
        // pool. BaseT_C is not cached — each inline MID reads its own level.
        CachedPushSolar_C = FallbackSolar;
        CachedPushSkyOpen = FallbackSkyOpen;
        for (const TPair<uint32, TObjectPtr<UMaterialInstanceDynamic>>& Pair : InlineOverrideMIDs)
        {
            if (UMaterialInstanceDynamic* MID = Pair.Value)
            {
                float InlineDilution = 1.0f;
                SetPassScalar(MID, TEXT("BaseT_C"),
                    ResolveLevelT_C(RS::Thermal::MakeInlineKey(Pair.Key), Env.AirTemperature_C, &InlineDilution));
                SetPassScalar(MID, TEXT("SolarGain_C"), CachedPushSolar_C * InlineDilution);
                SetPassScalar(MID, TEXT("SkyOpenness"), CachedPushSkyOpen);
                SetPassScalar(MID, TEXT("PatternMean"),
                    SharedSetPatternMean(ThermalSubsys, RS::Thermal::MakeInlineKey(Pair.Key), bSunSource));
            }
        }

    }

    for (FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (!Binding.MID) { continue; }
        AActor* Actor = Binding.Actor.Get();
        if (!Actor) { continue; }


        const FThermalEnvironment Env = ResolveThermalEnvironmentAt(Actor->GetActorLocation());

        // THE BODY's component (H9). Hoisted here from its old site below because the solar
        // gain now depends on it — see the sun-visibility block immediately following.
        const UThermalObjectComponent* Comp = FindTemperatureOwningComponent(Actor);

        // ---- SUN VISIBILITY: the gain must carry the SAME SunVis the BASE did ---------------
        // (ADR-0027 decision 6b, 2026-09-20. Found by S09's `L2 boulder_shade` going out of band
        // after the atmospheric-factor fix made the error 1/sin(elev) bigger and visible.)
        //
        // The material multiplies the pattern by the MPC's `Sun_Visibility`, which is the SUN
        // COMPONENT's own `SourceVisibility` — a scene-global "is the sun out" scalar
        // (PushSceneThermalScalars), NOT this receiver's occlusion. The receiver's occlusion is
        // traced per key and folded into its BULK temperature instead. So for a CAST-SHADED body
        // the two halves disagreed: its base carried `SunVis = 0` (no solar rise at all) while
        // its pattern still subtracted a full `alpha*Gain*PatternMean`, putting the rendered
        // surface BELOW the no-sun equilibrium its own solver had computed.
        //
        // MEASURED, S09 8am, the controlled pair (same alpha 0.8, same m 0.223, same gain, the
        // ONLY difference being the trace): S09_Boulder_Sun sun_visibility=1, delta_solar 6.749,
        // t_now 23.27, rendered 30.61 — correct. S09_Boulder_Shade sun_visibility=0, delta_solar
        // 0, t_now 16.65, rendered 11.62 — 5.03 C BELOW its own no-sun value. The implied pixel
        // geometry `(c_bar - m)` came out identical (-0.1662 / -0.1664) under the old gain and
        // the new, which is how we know it is the GAIN that is wrong and not the geometry.
        //
        // So: push the SunVis the base was computed with, READ FROM THE SOLVE rather than
        // re-derived. `LastSolvedSunVisibility` is what ResolveComponentInputs traced and folded
        // into this component's DeltaSolar_C. The sensor used to call
        // `ComputeDirectionalVisibility` here itself, which was a SECOND independent trace (that
        // function has no cache — up to 32 sub-rays per bound actor per sensor per capture, and
        // it ran at night too) and two traces of the same geometry can disagree. Corrected
        // 2026-09-20 in review; the function is private again.
        //
        // The branches mirror the BaseT_C precedence below exactly:
        //   1. `bUsesTier1` -> an ActorOverride LEVEL. Level keys resolve SunVis = 1 by contract
        //      section 3 (occlusion is the material's per-pixel ShadowVis for them), so 1.
        //      VERIFIED in review: ResolveLevelInputs folds no SunVis at all, so there is no
        //      double-count on that path.
        //   2. a dynamic COMPONENT -> the visibility its own solve used. This is the branch that
        //      moves, and the only one that can be < 1.
        //   3. the AIR fallback, left at 1. NOT "any plain tag": `bUsesTier1` is
        //      `!bFixed && ThermalComp == nullptr && !bHasTexture` (~2831), so a tag-only actor
        //      with no component DOES get a real ActorOverride level and lands in branch 1. What
        //      actually reaches air is narrower — a TEXTURE-bound binding with no component, or
        //      an actor whose only component is `bSkipDynamics` / directional. (A FIXED binding
        //      also sets `bUsesTier1` false but returns above, rendering `FixedTemperature_C`.)
        //      DEBT(thermal): for those, the push is INCOHERENT rather than merely unshaded, and
        //      the old comment here ("solar rides on top per-pixel") described half of it.
        //      `PatternMean` is pushed for this binding like any other, so the pattern is
        //      zero-mean about AIR — and air carries no solar rise to be zero-mean about. A
        //      sun-facing face renders air + α·G·atm·(c − m), but a SHADED face renders
        //      α·G·atm·m BELOW AIR (≈6.7 °C at α 0.8, m 0.223, G 40, 08:00 sun; larger at low
        //      sun now the gain is the atmospheric half). Nothing referees it because these
        //      bindings have no level to be compared against — which is the defect, not an
        //      excuse. Proper version, either: give the binding a real LEVEL (as `bUsesTier1`
        //      already does) so there is a solved base to be zero-mean about; or push a ONE-SIDED
        //      pattern (`PatternMean` 0) so air means the SHADED end rather than the mean. Not
        //      fixed here — both change what every such object renders, a scene-wide move that
        //      wants its own before/after, and this commit is about the gain.
        //
        // NOTE: a value strictly between 0 and 1 can only come from a TRANSMISSIVE occluder
        // (`ComputeDirectionalVisibility` fires ONE centre ray and attenuates through tagged
        // occluders; an untagged one blocks outright). Scaling the WHOLE pattern by it — so a
        // body under 50%-transmissive shade gets half the lit-to-shaded contrast as well as half
        // the solar rise — is the intended rendering, not an approximation: both halves of the
        // one solar model are attenuated by the same factor.
        //
        // NOTE: the gain follows the INSTANTANEOUS visibility while `CurrentT_bulk_C` relaxes
        // with τ. See the DEBT at `UThermalObjectComponent::LastSolvedSunVisibility` — an actor
        // crossing a shadow edge renders off-equilibrium for ~τ. Invisible on a frozen clock,
        // which every stage uses.
        //
        // DEBT(thermal): this push carries no SOLAR DILUTION either (ADR-0028 decision 6).
        // A COMPONENT's equilibrium blend gains a weight for every visible coupled source
        // (`SourceCouplingSumM2`), so its realised solar rise is `DeltaSolar_C · W_env/H`
        // with H > W_env — and this gain is a pattern about that diluted base, so a coupled
        // body's shaded face renders below its own no-sun equilibrium by `α·Gain·m·(1 − W_env/H)`.
        // It is the SAME defect 6b fixed for SunVis, on the other extra weight, and it is
        // pre-existing rather than introduced here: ADR-0028 gives the ground term only to
        // LEVELS, and a level resolves coupling to zero. Not fixed now because the proper
        // version subsumes it and the DEBT below: push the REALISED solar rise
        // (`FThermalEqDetail::SolarRiseC`, now computed and on the wire as `solar_rise_c`)
        // as the gain, which carries the dilution AND lags with τ by construction. Unexercised
        // today — S03/S05 are the only staged coupled sources and neither renders a pattern.
        float BindingSunVis = 1.0f;
        if (!Binding.bUsesTier1 && SunComp
            && Comp && !Comp->bSkipDynamics && !Comp->IsDirectional())
        {
            BindingSunVis = FMath::Clamp(Comp->LastSolvedSunVisibility, 0.0f, 1.0f);
        }

        // ADR-0029 decision 3 on the ONE branch of this push that IS level-backed. Branch 1
        // below (`bUsesTier1`) renders an ActorOverride LEVEL's temperature, and a level can
        // carry an extra weight — so the gain must carry that level's dilution or the shaded
        // face renders `alpha*Gain*m` below the no-sun equilibrium its own solver computed,
        // the ADR-0027 6b defect by a third route.
        //
        // LIVE FROM AN AUTHORED ROUTE, not defensive. `ParseMaterialThermalOverride` still
        // parses no `AirCouplingScale` key, but its FIRST positional token may be a PRESET
        // NAME, and that stamps the whole struct (`InOut = GetThermalPresetProperties(P)`).
        // Since ADR-0029 decision 5 the `Vegetation` preset ships scale 4, so
        // `RS_Thermal=vegetation` on an actor with no thermal component and no data texture
        // is `bUsesTier1`, owns an ActorOverride LEVEL carrying that 4, and its solved
        // dilution is below 1 — drop this multiply and that actor's shaded face renders
        // `alpha*Gain*m` under its own no-sun equilibrium. Fenced twice by
        // `RealisticSensors.Thermal.SolarShape.PatternGain`: block (f) registers such a
        // level directly (the C++/Blueprint route), block (g) drives it through the TAG.
        //
        // The DEBT above stands unchanged for the COMPONENT branch, whose dilution comes
        // from source coupling and whose proper fix is to push the realised rise.
        //
        // ONE lookup, consumed by BaseT_C below as well: the gain and the base it is a
        // pattern about are the same level's, by construction rather than by two reads.
        // Hoisted here rather than taken at the base — the gain push has to precede the
        // skip-dynamics `continue`, which a `bUsesTier1` binding (no component, by
        // definition) can never take.
        float BindingDilution = 1.0f;
        float Tier1BaseT_C    = 0.0f;
        if (Binding.bUsesTier1)
        {
            Tier1BaseT_C = ResolveLevelT_C(RS::Thermal::MakeActorOverrideKey(Actor), Env.AirTemperature_C,
                                           &BindingDilution);
        }
        SetPassScalar(Binding.MID, TEXT("SolarGain_C"),
            Env.SolarSurfaceGain_C * AtmFac * BindingSunVis * BindingDilution);

        // ---- PatternMean: this MESH's own measured mean ------------
        // The shader writes
        //   T = BaseT_C + alpha_s*SolarGain_C*SunVis*(sat(N.Sun)*ShadowVis - PatternMean),
        // so the pattern is zero-mean about the level -- which is the whole point (contract
        // section 3 item 2) -- only when PatternMean is THIS geometry's true area mean of
        // sat(N.Sun). The isotropic 0.25 is that mean for a SPHERE and for nothing else: the S09
        // pond, a horizontal plane whose true mean is sin(elev) = 0.9339, rendered +3.8 C above
        // its own solved bulk on the 0.25 alone, after the alpha fix removed the other 9.
        // Pushed per capture because the mean follows the SUN; the geometry table behind it is
        // built once per actor and cached on its rotation/scale (ComputeActorSunPatternMean).
        // With no directional source the mean is undefined and 0.25 is a placeholder that cannot
        // be read: SunVis is 0 at night, so the shader's whole pattern term is 0.
        float ActorPatternMean = RS::Thermal::IsotropicPatternMean;
        bool  bMeanMeasured    = false;
        if (ThermalSubsys && bHaveSun)
        {
            ActorPatternMean = ThermalSubsys->ComputeActorSunPatternMean(
                Actor, SunDirToward, &bMeanMeasured);
        }
        SetPassScalar(Binding.MID, TEXT("PatternMean"), ActorPatternMean);
        if (bMeanMeasured) { ++NumMeanMeasured; } else { ++NumMeanIsotropic; }
        if (!Binding.bLoggedPatternMean && bMeanMeasured)
        {
            Binding.bLoggedPatternMean = true;
            UE_LOG(LogRealisticSensors, Verbose,
                TEXT("ThermalSensor[material]: %s PatternMean=%.4f measured (was the isotropic "
                     "%.2f), sun toward (%.3f, %.3f, %.3f)."),
                *Binding.ActorName, ActorPatternMean, RS::Thermal::IsotropicPatternMean,
                SunDirToward.X, SunDirToward.Y, SunDirToward.Z);
        }

        // The BODY's component (H9), not "whichever component the set yields first":
        // FindComponentByClass hands back a DIRECTIONAL source when the actor carries one
        // and it comes out first, and the sun's SkyViewFactorOverride is not the parked
        // truck's. Same lookup, same reason, as the bind path's — one spelling of "the
        // component that owns this surface" (FindTemperatureOwningComponent, H8e).
        // `Comp` is now resolved at the TOP of this loop body — the solar gain needs it too.
        // Effective sky-view exposure: min(env baseline, actor's tag/UPROPERTY clamp).
        // Mirrors what the bulk-T physics solver uses (see ThermalObjectComponent.h
        // ::SkyViewFactorOverride). Without the actor-side min, the per-pixel SVF
        // channel and the (1-ε)-reflected term in apparent T both ignore the
        // ``svf=`` tag — visualisation/apparent T then disagree with the bulk T
        // the solver actually evolves (R7 sky-view-side, S06 carport case).
        const float ActorSvfOverride = Comp
            ? FMath::Clamp(Comp->SkyViewFactorOverride, 0.0f, 1.0f)
            : 1.0f;
        const float EffectiveSkyOpenness = FMath::Min(
            FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f), ActorSvfOverride);
        SetPassScalar(Binding.MID, TEXT("SkyOpenness"), EffectiveSkyOpenness);

        // ADR-0010 micro-variation: push the binding's resolved FMaterialThermal
        // gains for every per-actor MID (per-instance override or class default),
        // mirroring what the per-class MIDs above receive. Zero gains = no-op.
        SetPassScalar(Binding.MID, TEXT("CurvatureGain"),    Binding.Thermal.CurvatureGain);
        SetPassScalar(Binding.MID, TEXT("NoiseScale"),       Binding.Thermal.NoiseScale);
        SetPassScalar(Binding.MID, TEXT("NoiseAmplitude_C"), Binding.Thermal.NoiseAmplitude_C);

        // ---- eps / alpha PROVENANCE ------------------------
        // Each of the two has exactly one owner (FThermalMaterialModeBinding):
        //   1. the RS_Thermal= tag, when the patch SET that field — `Binding.Thermal`
        //      already carries the tag's number and nothing may overwrite it;
        //   2. else the actor's non-directional component, read LIVE here — the
        //      solver reads Comp->Emissivity / Comp->SolarAbsorptivity every step
        //      (a retag or a Python set changes them mid-run), so the MID has to
        //      follow or the render and the level it renders about describe two
        //      different surfaces;
        //   3. else `Binding.Thermal` again — the palette class / stencil class /
        //      generic defaults resolved at bind.
        // There is NO hard-coded baseline any more: the 0.95f that used to stand in
        // for a missing component rendered `RS_Thermal=eps=0.5` on a bare mesh at
        // 0.95, every frame, silently.
        // A directional component (the sun) is not a surface — it never owns a
        // rung; such an actor falls through to rung 3.
        //
        // THE temperature-owner test (H8e) — and since H9 it is the ONLY component lookup
        // in this function. `Comp` above (the SVF clamp) used to be the actor's first
        // thermal component of ANY kind, on the argument that sky-view exposure is a
        // geometry property the sun's own component would still carry. H9 REVERSED that:
        // a DIRECTIONAL source is not a surface and has no sky-view of its own to speak
        // for, so on an actor carrying both, that lookup read the sun's
        // SkyViewFactorOverride (1.0, its default) as the parked truck's and the clamp
        // silently did nothing. Both lookups are now FindTemperatureOwningComponent, so
        // the whole per-capture push speaks about one component: the body.
        const UThermalObjectComponent* ProvenanceComp = FindTemperatureOwningComponent(Actor);

        const float BaselineEps = (!Binding.bTagSetsEmissivity && ProvenanceComp)
            ? FMath::Clamp(ProvenanceComp->Emissivity, 0.0f, 1.0f)
            : FMath::Clamp(Binding.Thermal.Emissivity, 0.0f, 1.0f);

        const float BaselineAlpha = (!Binding.bTagSetsAbsorptivity && ProvenanceComp)
            ? FMath::Clamp(ProvenanceComp->SolarAbsorptivity, 0.0f, 1.0f)
            : FMath::Clamp(Binding.Thermal.SolarAbsorptivity, 0.0f, 1.0f);

        // Pushed unconditionally: for rungs 1 and 3 this is exactly what
        // CreateThermalMID already set, so it is a no-op that costs one setter and
        // removes the "which paths get refreshed" question from the reader.
        SetPassScalar(Binding.MID, TEXT("SolarAbsorptivity"), BaselineAlpha);

        // R14 slice 7 — shader-side surface-condition scalars. The weather-composed ε
        // is the ACTOR's surface condition (wet sheen) applied ON TOP of whichever
        // baseline ε the provenance rule above picked, and it is what the shader's
        // `Emissivity` parameter carries (already wired into ThermalHeatSourceAccum +
        // MF_ThermalEncode in M_ThermalPass). When weather=Clear the composed value
        // equals that baseline — no regression. `Wetness_eff` is pushed too
        // as a hook for future wet-sheen / surface-darkening logic (see slice 7 AL §A1);
        // no thermal-shader consumer in v1.
        // Crucially: this push happens BEFORE the bSkipDynamics short-circuit below —
        // a wet engine block still LOOKS wet (visual ≠ physics bypass per PLAN's
        // documented split). h_c_eff=0 because the shader doesn't read Q_evap (the
        // producer's Lewis-analogy result is ignored here). Comp can be null for
        // unlabelled bindings; in that case there are no FSurfaceConditions to compose.
        if (ThermalSubsys && Comp)
        {
            const TArray<FSurfaceCondition> Conds = ThermalSubsys->EvaluateSurfaceConditions(Comp, Env, 0.0f);
            const UThermalWorldSubsystem::FSurfaceShaderScalars Shader =
                UThermalWorldSubsystem::ResolveSurfaceShaderScalars(Conds, BaselineEps);
            SetPassScalar(Binding.MID, TEXT("Wetness_eff"), Shader.Wetness_eff);
            SetPassScalar(Binding.MID, TEXT("Emissivity"),  Shader.Eps_eff);
        }
        else
        {
            // No subsystem or component — no FSurfaceConditions to compose, so the
            // baseline ε goes through unmodified; no wetness.
            SetPassScalar(Binding.MID, TEXT("Wetness_eff"), 0.0f);
            SetPassScalar(Binding.MID, TEXT("Emissivity"),  BaselineEps);
        }

        // NOTE(rung, H8b): the temperature has ONE owner too, decided at bind — a
        // non-directional component on the actor owns it whether or not the actor also
        // carries an RS_Thermal= tag, so `bUsesTier1` below is false for every such
        // binding and no ActorOverride level competes with the component's bulk. The
        // one exception is an explicit tag `temp=`/`fixed`, which binds IsFixed at the
        // tag's number; on a SOURCE component the short-circuit right below then
        // overwrites FixedTemperature_C with the live bulk each capture — that
        // precedence is deliberate (the warmup ramp is the thing worth seeing).
        if (Comp && Comp->bSkipDynamics && !Comp->IsDirectional())
        {
            // Source/sink binding: renders IsFixed at FixedTemperature_C. Under
            // M3.10.8 R11, the source's CurrentT_bulk_C evolves from its initial
            // state toward Temperature_C with τ_warmup (or back down with
            // τ_cooldown when bSourceEnabled toggles off). Push the live bulk
            // each frame so warmup is visible in the rendered image instead of
            // appearing snap-to-setpoint. For non-warmup sources, CurrentT_bulk_C
            // == Temperature_C and the behaviour is unchanged.
            SetPassScalar(Binding.MID, TEXT("FixedTemperature_C"), Comp->CurrentT_bulk_C);
            continue;
        }

        // BaseT_C source, in precedence order:
        //   1. ADR-0010 per-instance dynamic override (bUsesTier1) → this actor's own
        //      ActorOverride LEVEL, probed at the actor, so the override rides the
        //      diurnal sweep with its own τ.
        //   2. dynamic component receiver → its physics-evolved bulk.
        //   3. plain tag/static binding → local air temperature (the diurnal
        //      curve still moves it; solar rides on top per-pixel in the shader).
        //      DEBT(thermal): texture supplies T_base; its level/diurnal drift is
        //      deferred (ADR-0010) — a texture-bound binding with no component takes
        //      this branch and rides flat air rather than a level.
        float BaseT_C;
        if (Binding.bUsesTier1)
        {
            // Resolved with this binding's solar DILUTION, above — one read of one level.
            BaseT_C = Tier1BaseT_C;
        }
        else
        {
            BaseT_C = (Comp && !Comp->bSkipDynamics && !Comp->IsDirectional())
                ? Comp->CurrentT_bulk_C
                : Env.AirTemperature_C;
        }
        SetPassScalar(Binding.MID, TEXT("BaseT_C"), BaseT_C);
    }

    // ---- MEMBER MIDs (ADR-0027 2b) --------------------------------------------------------
    // The same per-actor push the bindings above get, for every measurable member of a pooled
    // class/type key: its own level's BaseT_C, the environment at its own location, and its own
    // measured `m`. Minted by the capture swap loop, so on the frame a member first appears this
    // loop has not run for it yet — FlushMIDsMintedDuringWalk performs the identical push then.
    // A member is measurable BY CONSTRUCTION (that is the mint's condition), so every one of these
    // counts as measured; an entry whose actor died since the last sweep is skipped and the sweep
    // takes it.
    //
    // One measurement per ACTOR per push: the sun and the geometry cannot change inside
    // this loop, and each ComputeActorSunPatternMean call re-hashes the actor's whole component set
    // (every instance, at stride) just to find its cached table — ~6 ms for M1's foliage actor,
    // which has a member key per foliage type. Test: RealisticSensors.Thermal.SolarShape.MemberPushMeasuresOnce.
    TMap<const AActor*, float> PatternMeanMemo;
    // For the same reason the loop is one batch of the subsystem's: each mesh's kept signature part is checked once
    // in it, not once per actor, and the actors' table signatures are made first, on several threads.
    const UThermalWorldSubsystem::FPatternMeanBatch PatternMeanBatch(ThermalSubsys);
    if (ThermalSubsys && bHaveSun)
    {
        TSet<const AActor*> SignatureActors;
        for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : MemberMIDs)
        {
            if (P.Value.MID && P.Value.Actor.IsValid()) { SignatureActors.Add(P.Value.Actor.Get()); }
        }
        ThermalSubsys->PrepareActorSignatures(SignatureActors.Array());
    }
    for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : MemberMIDs)
    {
        if (!P.Value.MID || !P.Value.Actor.IsValid()) { continue; }
        PushMemberMIDScalars(P.Key, P.Value, AtmFac, SunDirToward, bHaveSun, &PatternMeanMemo);
        if (bHaveSun) { ++NumMeanMeasured; } else { ++NumMeanIsotropic; }
    }

    // The measured/isotropic SPLIT, once per capture, so a stage log says how many per-actor MIDs
    // (bindings and members alike) actually carry their own mean and how many fell back (skeletal
    // bodies, CPU-inaccessible meshes, or no sun at all). A silent fallback would be
    // indistinguishable from a measurement that happened to come out at 0.25 -- which is exactly
    // what a sphere measures.
    if (NumMeanMeasured + NumMeanIsotropic > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[material]: PatternMean pushed for %d per-actor MIDs (%d of them "
                 "ADR-0027 2b member MIDs) -- %d measured, %d isotropic %.2f."),
            NumMeanMeasured + NumMeanIsotropic, MemberMIDs.Num(),
            NumMeanMeasured, NumMeanIsotropic, RS::Thermal::IsotropicPatternMean);
    }
}

// ============================================================================
// ADR-0010 — Per-instance override grammar (RS_Thermal=)
// ============================================================================

namespace
{
    // A diagnostic about an actor's RS_Thermal tag is said once per actor and tag VALUE, for the
    // whole process: the bind runs on every rescan and for every thermal sensor, so an unguarded
    // one repeats without end, and a changed tag is news. Each map holds the value its actors were
    // last told about. Game thread only.
    using FTagValueToldPerActor = TMap<TWeakObjectPtr<const AActor>, FString>;
    FTagValueToldPerActor GSkyViewInertWarned;   // `skyview=` where it has no effect
    FTagValueToldPerActor GTagValueRejected;     // a value that is not a number
    FTagValueToldPerActor GStencilTagTold;       // stencil mode: a key it cannot draw, or nothing it can

    /** True the first time for this actor and tag value, and again when the value has changed. */
    bool FirstTimeForActorTag(FTagValueToldPerActor& Told, const AActor* Actor, const FString& TagValue)
    {
        FString& Last = Told.FindOrAdd(Actor);
        if (!Last.IsEmpty() && Last.Equals(TagValue, ESearchCase::CaseSensitive))
        {
            return false;
        }
        Last = TagValue;
        // Entries of actors that are gone would only grow the map.
        for (auto It = Told.CreateIterator(); It; ++It)
        {
            if (!It.Key().IsValid()) { It.RemoveCurrent(); }
        }
        return true;
    }

    /**
     * The number a tag token spells, the way this grammar has always read one — Atof, so "45",
     * "-5.5", ".5", "1e-3" and a number with a unit after it ("45C") keep the value they had —
     * with the one thing Atof cannot say: whether there was a number at all. LexTryParseString is
     * Atof plus that answer; FString::IsNumeric is the wrong test here in both directions (it
     * refuses "1e-3" and "45C", and accepts "-", "+" and ".", which Atof turns into 0 — the note
     * at rs.Thermal.SunDriver.Attach in ThermalConsoleCommands.cpp). A value that is not finite
     * ("nan", "inf": Atof reads those words) is not a number either.
     * Test: RealisticSensors.Thermal.TagGrammar.BareTokenMustBeANumber.
     */
    bool TryParseTagNumber(const FString& Token, float& OutNumber)
    {
        return LexTryParseString<float>(OutNumber, *Token) && FMath::IsFinite(OutNumber);
    }
}

void UThermalSensor::WarnOnceSkyViewInert(const AActor* Actor, const FString& TagValue, const TCHAR* Why)
{
    if (!FirstTimeForActorTag(GSkyViewInertWarned, Actor, TagValue))
    {
        return;
    }
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("RS_Thermal: tag value '%s' on actor '%s': `skyview=` has no effect here — %s. `skyview=` sets the "
             "sky-view factor of the actor's OWN thermal level, which exists only for a tagged actor with no thermal "
             "component, no loaded data texture and no fixed temperature. Said once per actor and tag value."),
        *TagValue, *GetNameSafe(Actor), Why);
}

bool UThermalSensor::ParseMaterialThermalOverride(const FString& Value,
                                                  FMaterialThermal& InOut,
                                                  FThermalOverrideSetFlags& OutSet,
                                                  const AActor* DiagnosticsActor) const
{
    OutSet = FThermalOverrideSetFlags();

    TArray<FString> Tokens;
    Value.ParseIntoArray(Tokens, TEXT(","), true);
    if (Tokens.Num() == 0) { return false; }

    // Positional signature (legacy-preserving): temp, eps, alpha, tau, offset,
    // curv, noisescale, noiseamp. A leading preset name stamps the base and
    // consumes no positional slot. The first key=value switches to named mode.
    static const TCHAR* PositionalKeys[] = {
        TEXT("temp"), TEXT("eps"), TEXT("alpha"), TEXT("tau"),
        TEXT("offset"), TEXT("curv"), TEXT("noisescale"), TEXT("noiseamp")
    };
    constexpr int32 NumPositional = UE_ARRAY_COUNT(PositionalKeys);

    // A value that is not a number is said ONCE per actor and tag value (FirstTimeForActorTag) —
    // every bad value of the tag on that first parse — and only by the bind path, which names
    // the actor; the asking form (ActorHasThermalBinding) applies the same rule silently.
    TOptional<bool> bReportRejected;
    auto ShouldReportRejected = [&bReportRejected, DiagnosticsActor, &Value]() -> bool
    {
        if (!bReportRejected.IsSet())
        {
            bReportRejected = DiagnosticsActor != nullptr && FirstTimeForActorTag(GTagValueRejected, DiagnosticsActor, Value);
        }
        return bReportRejected.GetValue();
    };

    // Apply one (key,value) pair. `tau` takes fast|medium|slow; every other key takes a NUMBER
    // (TryParseTagNumber), and a value that is not one applies NOTHING from that key — named
    // (`temp=abc`, `temp=`) or bare (bBareToken: a token filling a positional slot). It used to
    // go through Atof and read as 0: `temp=abc`, and a bare "skyview:1.0" or a mistyped preset
    // in the first slot, pinned the actor at 0 degC with no log line.
    // Returns true if the pair was applied.
    // NOTE: the SET flags are raised here, not at the call sites, so the positional
    // form ("40,0.5,0.6") reports exactly what the named form does — both funnel
    // through this lambda.
    // Test: RealisticSensors.Thermal.TagGrammar.BareTokenMustBeANumber.
    auto ApplyKV = [&InOut, &OutSet, &ShouldReportRejected, DiagnosticsActor, &Value](const FString& Key, const FString& Val, bool bBareToken) -> bool
    {
        const FString K = Key.ToLower();
        if (K == TEXT("tau") || K == TEXT("inertia"))
        {
            const FString V = Val.ToLower();
            if      (V == TEXT("fast"))   { InOut.ThermalInertia = EThermalInertia::Fast; }
            else if (V == TEXT("slow"))   { InOut.ThermalInertia = EThermalInertia::Slow; }
            else if (V == TEXT("medium")) { InOut.ThermalInertia = EThermalInertia::Medium; }
            else
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("RS_Thermal: tau='%s' not understood — use fast|medium|slow. Ignoring."),
                    *Val);
                return false;
            }
            OutSet.OtherKeys.AddUnique(TEXT("tau"));
            OutSet.bOtherKeysAct = true;
            return true;
        }

        // Every other key is numeric: which field it writes.
        enum class EField { Temp, Eps, Alpha, SkyView, Offset, Curv, NoiseScale, NoiseAmp, Rho, Cp, K, Unknown };
        const EField Field =
              (K == TEXT("temp") || K == TEXT("fixed"))          ? EField::Temp
            : (K == TEXT("eps") || K == TEXT("emissivity"))      ? EField::Eps
            : (K == TEXT("alpha") || K == TEXT("absorptivity"))  ? EField::Alpha
            : (K == TEXT("skyview"))                             ? EField::SkyView
            : (K == TEXT("offset"))                              ? EField::Offset
            : (K == TEXT("curv"))                                ? EField::Curv
            : (K == TEXT("noisescale"))                          ? EField::NoiseScale
            : (K == TEXT("noiseamp"))                            ? EField::NoiseAmp
            : (K == TEXT("rho"))                                 ? EField::Rho
            : (K == TEXT("cp"))                                  ? EField::Cp
            : (K == TEXT("k"))                                   ? EField::K
            :                                                      EField::Unknown;
        if (Field == EField::Unknown)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("RS_Thermal: unknown key '%s' (val '%s') — ignoring."), *Key, *Val);
            return false;
        }

        float Number = 0.0f;
        if (!TryParseTagNumber(Val, Number))
        {
            if (ShouldReportRejected())
            {
                if (bBareToken)
                {
                    UE_LOG(LogRealisticSensors, Error,
                        TEXT("RS_Thermal: tag value '%s' on actor '%s': '%s' is not a number, a preset name or a "
                             "key=value pair — nothing is applied from it (it stands where `%s` goes, and would have "
                             "been read as 0). A key takes '=' inside the tag: write `skyview=1.0`, not `skyview:1.0`. "
                             "Said once per actor and tag value."),
                        *Value, *DiagnosticsActor->GetName(), *Val, *Key);
                }
                else
                {
                    UE_LOG(LogRealisticSensors, Error,
                        TEXT("RS_Thermal: tag value '%s' on actor '%s': `%s=%s` — '%s' is not a number, so nothing is "
                             "applied from `%s` (it would have been read as 0). Said once per actor and tag value."),
                        *Value, *DiagnosticsActor->GetName(), *Key, *Val, *Val, *Key);
                }
            }
            return false;
        }

        switch (Field)
        {
            case EField::Temp:
                InOut.bFixedTemperature = true;
                InOut.FixedTemperature_C = Number;
                OutSet.bFixedTemperature = true;
                break;
            case EField::Eps:
                InOut.Emissivity = FMath::Clamp(Number, 0.0f, 1.0f);
                OutSet.bEmissivity = true;
                break;
            case EField::Alpha:
                InOut.SolarAbsorptivity = FMath::Clamp(Number, 0.0f, 1.0f);
                OutSet.bAbsorptivity = true;
                break;
            case EField::SkyView:
                // FMaterialThermal::SkyViewFactor (contract section 4): the F_sky the level's balance
                // uses. Without the key the base stands — the struct default 0.5, or a preset's /
                // palette's value. Named only; clamped like eps and alpha.
                // Test: RealisticSensors.Thermal.TagGrammar.SkyView.
                InOut.SkyViewFactor = FMath::Clamp(Number, 0.0f, 1.0f);
                OutSet.bSkyView = true;
                break;
            case EField::Offset:     InOut.BulkTempOffset_C       = Number; break;
            case EField::Curv:       InOut.CurvatureGain          = Number; break;
            case EField::NoiseScale: InOut.NoiseScale             = Number; break;
            case EField::NoiseAmp:   InOut.NoiseAmplitude_C       = Number; break;
            case EField::Rho:        InOut.Density_kg_per_m3      = Number; break;
            case EField::Cp:         InOut.SpecificHeat_J_per_kgK = Number; break;
            case EField::K:          InOut.Conductivity_W_per_mK  = Number; break;
            case EField::Unknown:    break;   // returned above
        }
        if (Field != EField::Temp && Field != EField::Eps && Field != EField::Alpha)
        {
            const bool bZeroIsNone = Field == EField::Offset || Field == EField::Curv || Field == EField::NoiseAmp;
            OutSet.OtherKeys.AddUnique(K);
            OutSet.bOtherKeysAct |= !(bZeroIsNone && Number == 0.0f);
        }
        return true;
    };

    bool bAnyApplied = false;
    bool bNamedMode  = false;
    int32 PosIdx     = 0;

    for (int32 i = 0; i < Tokens.Num(); ++i)
    {
        const FString Tok = Tokens[i].TrimStartAndEnd();
        if (Tok.IsEmpty())
        {
            // Empty positional slot ("45,,0.8") skips that field — keep base.
            if (!bNamedMode) { ++PosIdx; }
            continue;
        }

        FString Key, Val;
        if (Tok.Split(TEXT("="), &Key, &Val))
        {
            // Named arg — switches to named mode for the remainder.
            bNamedMode = true;
            bAnyApplied |= ApplyKV(Key.TrimStartAndEnd(), Val.TrimStartAndEnd(), /*bBareToken*/ false);
            continue;
        }

        // Bare positional token.
        if (bNamedMode)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("RS_Thermal: positional token '%s' after a named key — ignoring "
                     "(positional args must precede key=value)."), *Tok);
            continue;
        }

        // First positional token may be a preset name (base stamp).
        EThermalMaterialPreset Preset;
        if (i == 0 && TryParsePresetName(Tok, Preset))
        {
            InOut = GetThermalPresetProperties(Preset);
            OutSet.bPreset = true;
            OutSet.bFixedTemperature = InOut.bFixedTemperature;
            // A preset name REPLACES the whole struct, so it authored eps and alpha
            // as deliberately as `eps=`/`alpha=` would have — the tag owns them
            // (provenance rule, FThermalMaterialModeBinding). A later `eps=` in the
            // same tag just overwrites the stamp; the flag is already true.
            OutSet.bEmissivity   = true;
            OutSet.bAbsorptivity = true;
            bAnyApplied = true;
            continue;  // does not consume a positional slot
        }

        if (PosIdx < NumPositional)
        {
            // A bare token fills a positional slot: the inertia WORD in the `tau` slot, a NUMBER in
            // every other — ApplyKV refuses one that is not (a key written with ':' for '=', as in
            // "skyview:1.0": the TAG takes either separator, a key inside it only '='; a mistyped
            // preset name; "-"). The slot is consumed either way: what follows keeps the position
            // its author gave it.
            bAnyApplied |= ApplyKV(PositionalKeys[PosIdx], Tok, /*bBareToken*/ true);
            ++PosIdx;
        }
        else
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("RS_Thermal: too many positional args (extra '%s' past noiseamp) — ignoring."),
                *Tok);
        }
    }

    return bAnyApplied;
}

void UThermalSensor::PushPerActorHeatSourcesToMIDs(
    TMap<TObjectKey<UMaterialInstanceDynamic>, TArray<FLinearColor>>* OutBranchTexels) const
{
    UWorld* World = GetWorld();
    if (!World) { return; }

    UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>();
    if (!ThermalSubsys) { return; }

    const int32 MaxN = UThermalWorldSubsystem::MaxHeatSourceSlots;

    // Periodic debug: dump the selected sources for the first valid binding
    // (once every ~30 captures) so the selection can be eyeballed in the log.
    static int32 PushCounter = 0;
    const bool bLogThisPush = ((++PushCounter) % 30) == 1;
    bool bLoggedOne = false;

    TArray<FLinearColor> PosTempK;   // MaxN entries (row 0)
    TArray<FLinearColor> VisRows;    // MaxN entries (row 1)

    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (!Binding.MID || !Binding.HeatSrcTex) { continue; }
        AActor* Actor = Binding.Actor.Get();
        if (!Actor) { continue; }

        const FVector ActorLoc = Actor->GetActorLocation();

        FString DebugSummary;
        const int32 N = ThermalSubsys->CollectTopHeatSources(
            Actor, ActorLoc, MaxN, PosTempK, VisRows,
            (bLogThisPush && !bLoggedOne) ? &DebugSummary : nullptr);

        SetPassScalar(Binding.MID, TEXT("NumHeatSources"), static_cast<float>(N));

        // M3.10.6c: HeatSrcRefContribution_C = the OBJECT-AVERAGED per-pixel
        // heat-source term, so the material can subtract it and leave axis 3 a
        // zero-mean deviation about BaseT_C (the bulk owns the level; the per-
        // pixel layer is purely the spatial pattern — kills the additive
        // double-count `SurfaceVariationStrength` used to band-aid). Mirrors
        // the shader's `Sum eps*sigma*KGain*cos*vis*(Ts^4 - Tp^4)/d^2 * Strength`
        // with cos -> 1/4 (the mean of max(0, n.L) over a convex body's normals)
        // and Tp -> the bulk temp. Approximate (the shader's Tp also carries the
        // sun-shade / texture), but it removes the bulk of the double-count.
        {
            constexpr double SIGMA = 5.670374419e-8;
            // The BODY's component (H9) — a directional source listed first would put the
            // SUN's 5500 C bulk and its emissivity into this actor's reference term.
            const UThermalObjectComponent* Comp = FindTemperatureOwningComponent(Actor);
            const float TbulkC = Comp ? Comp->CurrentT_bulk_C
                                      : ResolveThermalEnvironmentAt(ActorLoc).AirTemperature_C;
            const double TbK   = (double)TbulkC + 273.15;
            const double Tb4   = TbK * TbK * TbK * TbK;
            const double Eps   = Comp ? (double)FMath::Clamp(Comp->Emissivity, 0.0f, 1.0f) : 0.95;
            const double Gain  = (double)FMath::Max(Config.HeatSourceGain, 0.0f);
            const double DMin  = (double)FMath::Max(Config.HeatSourceMinDistance_cm, 1.0f);
            double Acc = 0.0;
            for (int32 i = 0; i < N && PosTempK.IsValidIndex(i) && VisRows.IsValidIndex(i); ++i)
            {
                const double TsK = (double)PosTempK[i].A;
                if (TsK < 1.0) { continue; }
                const FVector SrcPos((double)PosTempK[i].R, (double)PosTempK[i].G, (double)PosTempK[i].B);
                const double  d_cm = FMath::Max((double)FVector::Dist(SrcPos, ActorLoc), DMin);
                const double  Vis  = (double)VisRows[i].R;
                const double  Ts4  = TsK * TsK * TsK * TsK;
                Acc += Eps * SIGMA * Gain * 0.25 * Vis * (Ts4 - Tb4) / (d_cm * d_cm);
            }
            const float RefContrib_C = (float)(Acc * (double)Config.SurfaceVariationStrength);
            SetPassScalar(Binding.MID, TEXT("HeatSrcRefContribution_C"), RefContrib_C);
        }

        if (OutBranchTexels)
        {
            // Branch mode: the same texels, for the instance's line of the table (EnqueueBranchTableWrite); the binding's
            // own texture is read by nothing there, so it is not written.
            TArray<FLinearColor>& Texels = OutBranchTexels->FindOrAdd(Binding.MID.Get());
            Texels.SetNumZeroed(MaxN * 2);
            for (int32 i = 0; i < MaxN; ++i)
            {
                if (PosTempK.IsValidIndex(i)) { Texels[i] = PosTempK[i]; }
                if (VisRows.IsValidIndex(i))  { Texels[MaxN + i] = VisRows[i]; }
            }
            continue;
        }

        // Build the texel buffer: row 0 = PosTempK[0..MaxN-1], row 1 = VisRows.
        // Heap-allocated + a cleanup lambda so it outlives the render-thread
        // upload (UpdateTextureRegions consumes it asynchronously).
        const int32 NumTexels = MaxN * 2;
        uint8* SrcData = static_cast<uint8*>(FMemory::Malloc(NumTexels * sizeof(FLinearColor)));
        FLinearColor* AsColors = reinterpret_cast<FLinearColor*>(SrcData);
        for (int32 i = 0; i < MaxN; ++i)
        {
            AsColors[i]        = PosTempK.IsValidIndex(i) ? PosTempK[i] : FLinearColor(0.f, 0.f, 0.f, 0.f);
            AsColors[MaxN + i] = VisRows.IsValidIndex(i)  ? VisRows[i]  : FLinearColor(0.f, 0.f, 0.f, 0.f);
        }

        FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, MaxN, 2);
        Binding.HeatSrcTex->UpdateTextureRegions(
            /*MipIndex*/ 0, /*NumRegions*/ 1, Region,
            /*SrcPitch*/ static_cast<uint32>(MaxN * sizeof(FLinearColor)),
            /*SrcBpp*/   static_cast<uint32>(sizeof(FLinearColor)),
            SrcData,
            [](uint8* Data, const FUpdateTextureRegion2D* Regions)
            {
                FMemory::Free(Data);
                delete Regions;
            });

        if (bLogThisPush && !bLoggedOne)
        {
            bLoggedOne = true;
            UE_LOG(LogRealisticSensors, Log,
                TEXT("[ThermalSensor %s] per-pixel heat sources for '%s' (N=%d):%s"),
                *GetName(), *Actor->GetName(), N, *DebugSummary);
        }
    }
}

// NOTE: the ONE door for a write to a pass instance (ADR-0055). A see-through slot draws through the unchecked twin of
// the instance its walk resolved (UncheckedTwinOf), and a depth-shifting slot through its depth-shift twin
// (DepthShiftTwinOf); a twin copies that instance's values once, when it is made, and every later value reaches it only
// because it is written here. A direct Set*ParameterValue on a pass instance anywhere else leaves its twins stale: the
// slot then draws an older temperature, with nothing to say so. A twin's own kind (`bTrueDepthCheck` 0, or
// `bTrueDepthShift` 1) is the one value written to it directly, at its making.
// Tests: RealisticSensors.Thermal.TrueDepth.TwinTakesLaterWrites, .DepthShiftTwinTakesLaterWrites.
void UThermalSensor::SetPassScalar(UMaterialInstanceDynamic* MID, FName Name, float Value) const
{
    if (!MID) { return; }
    MID->SetScalarParameterValue(Name, Value);
    for (const TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>>* Twins :
         { &UncheckedTwins, &DepthShiftTwins })
    {
        if (const TObjectPtr<UMaterialInstanceDynamic>* Twin = Twins->Find(MID))
        {
            (*Twin)->SetScalarParameterValue(Name, Value);
        }
    }
}

void UThermalSensor::SetPassTexture(UMaterialInstanceDynamic* MID, FName Name, UTexture* Texture) const
{
    if (!MID) { return; }
    MID->SetTextureParameterValue(Name, Texture);
    for (const TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>>* Twins :
         { &UncheckedTwins, &DepthShiftTwins })
    {
        if (const TObjectPtr<UMaterialInstanceDynamic>* Twin = Twins->Find(MID))
        {
            (*Twin)->SetTextureParameterValue(Name, Texture);
        }
    }
}

UMaterialInstanceDynamic* UThermalSensor::UncheckedTwinOf(UMaterialInstanceDynamic* Checked)
{
    return TwinOf(Checked, UncheckedTwins, TEXT("bTrueDepthCheck"), 0.0f);
}

UMaterialInstanceDynamic* UThermalSensor::DepthShiftTwinOf(UMaterialInstanceDynamic* Checked)
{
    return TwinOf(Checked, DepthShiftTwins, TEXT("bTrueDepthShift"), 1.0f);
}

UMaterialInstanceDynamic* UThermalSensor::TwinOf(UMaterialInstanceDynamic* Checked,
    TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>>& Twins, FName KindName,
    float KindValue)
{
    if (!Checked) { return nullptr; }
    if (const TObjectPtr<UMaterialInstanceDynamic>* Found = Twins.Find(Checked))
    {
        return *Found;
    }
    // A sibling of the checked instance (its parent, M_ThermalPass), not a child of it: a child MID did not see the
    // values later set on its parent MID in the throw-away prototype (it drew as background).
    UMaterialInstanceDynamic* Twin = UMaterialInstanceDynamic::Create(Checked->Parent, this);
    if (!Twin) { return nullptr; }
    Twin->CopyParameterOverrides(Checked);
    Twin->SetScalarParameterValue(KindName, KindValue);
    Twins.Add(Checked, Twin);
    return Twin;
}

UMaterialInstanceDynamic* UThermalSensor::CreateThermalMID(
    float Emissivity, float SolarAbsorptivity,
    float FixedTemperature_C, bool bIsFixed,
    UTexture* ThermalDataTex,
    float ThermalTexMin_C,
    float ThermalTexMax_C,
    float ThermalTexOffset_C,
    float BaseT_C,
    float SurfaceVariationStrength)
{
    if (!Config.ThermalPassMaterial) { return nullptr; }

    UMaterialInstanceDynamic* MID =
        UMaterialInstanceDynamic::Create(Config.ThermalPassMaterial, this);
    if (!MID) { return nullptr; }

    SetPassScalar(MID, TEXT("Emissivity"), Emissivity);
    SetPassScalar(MID, TEXT("SolarAbsorptivity"), SolarAbsorptivity);
    SetPassScalar(MID, TEXT("FixedTemperature_C"), FixedTemperature_C);
    SetPassScalar(MID, TEXT("IsFixed"), bIsFixed ? 1.0f : 0.0f);
    SetPassScalar(MID, TEXT("bUseThermalTexture"),
        ThermalDataTex != nullptr ? 1.0f : 0.0f);

    // Texture range-remap params (M3.10.1). Defaults (0,1,0) make the
    // material's `lerp(Min, Max, Sample.R) + Offset` an identity — Sample.R
    // is read as raw °C ("absolute" mode). Pattern mode passes Min/Max to
    // remap a normalized [0,1] texture to the desired °C range.
    SetPassScalar(MID, TEXT("ThermalTexMin_C"), ThermalTexMin_C);
    SetPassScalar(MID, TEXT("ThermalTexMax_C"), ThermalTexMax_C);
    SetPassScalar(MID, TEXT("ThermalTexOffset_C"), ThermalTexOffset_C);

    // M3.10.3 (Phase B): per-MID base temperature for the IsFixed=false branch.
    // The material reads BaseT_C instead of the old MPC AmbientTemperature_C so
    // each actor has its own surface-temp base. The value passed here is just the
    // seed — PushPerActorEnvironmentToMIDs overwrites it before every capture
    // (local air temperature for static/tag bindings; the physics-evolved
    // CurrentT_bulk_C for actors with a dynamic UThermalObjectComponent).
    SetPassScalar(MID, TEXT("BaseT_C"), BaseT_C);

    // M3.10.5: per-sensor strength for the per-pixel heat-source accumulator
    // (axis 3). The accumulator reads a per-binding data texture (HeatSrcData)
    // — created and bound by ApplyMaterialModeBindingToActor, texels refreshed
    // each capture by PushPerActorHeatSourcesToMIDs. Default NumHeatSources=0 so
    // a MID that never gets a binding (the shared fallback MIDs) skips the loop.
    SetPassScalar(MID, TEXT("SurfaceVariationStrength"), SurfaceVariationStrength);
    SetPassScalar(MID, TEXT("NumHeatSources"), 0.0f);

    // M3.10.6c: KGain / DMin are now scalar params (were Constant nodes in
    // M_ThermalPass) so they're runtime-tunable, and HeatSrcRefContribution_C
    // is the per-actor mean of the per-pixel heat-source term — the material
    // subtracts it from the accumulator output so axis 3 is a zero-mean
    // deviation about BaseT_C (the ODE/relaxation owns the level; the per-pixel
    // layer is purely the spatial pattern). Refreshed each capture by
    // PushPerActorHeatSourcesToMIDs; 0 here is harmless for fallback MIDs.
    SetPassScalar(MID, TEXT("KGain"), Config.HeatSourceGain);
    SetPassScalar(MID, TEXT("DMin"),  FMath::Max(Config.HeatSourceMinDistance_cm, 1.0f));
    SetPassScalar(MID, TEXT("HeatSrcRefContribution_C"), 0.0f);

    // ADR-0023: material-type id defaults. bEmitMaterialId=0 → normal thermal emissive
    // (the gated id pass flips it to 1). MaterialTypeId=1 = untyped; BuildMaterialTypeMIDs
    // overrides it to 2+libraryIndex for library-type MIDs. Every pool inherits these,
    // so all non-library MIDs (class-fallback / ambient / inline / per-actor) emit id=1.
    SetPassScalar(MID, TEXT("bEmitMaterialId"), 0.0f);
    SetPassScalar(MID, TEXT("MaterialTypeId"), (float)RS::MaterialTypeId::Untyped);

    // The mean of this MID's sun pattern, so the material can make that pattern
    // ZERO-MEAN about the level (the level already carries the mean solar share —
    // contract section 3 item 2).
    // A CREATION default only, the isotropic (sphere) value. Every MID is pushed its own number
    // before it draws: a SHARED set (class-fallback / material-type / ambient / inline) the `m`
    // its level is solved with (SharedSetPatternMean: the flat sheet's sin(elev) with a sun, this
    // same 0.25 without one), and a per-actor or member MID the mean measured over that actor's
    // own geometry (UThermalWorldSubsystem::ComputeActorSunPatternMean), every capture in
    // PushPerActorEnvironmentToMIDs, so frame 0 never renders a mesh about a mean that is not
    // its level's.
    // Consumed by MF_ThermalCore, which subtracts this value — and by the LIVE `M_ThermalPass`,
    // because the Task 9 swap already happened: RS `77a8aef` ("swap M_ThermalPass_T9 into place")
    // renamed the `_T9` graph over `M_ThermalPass` and kept the original as
    // `M_ThermalPass_pre_T9`. The comment that stood here until RS 2c397ae said the live
    // material still carried the mean as an inline `Subtract ConstB=0.25` and ignored this
    // parameter; that was written before the swap and was already wrong when RS 2c397ae was written.
    // CHECKED, not inferred: `Content/Materials/M_ThermalPass.uasset` carries the string
    // `PatternMean` (and `T9:PatternMean`), `M_ThermalPass_pre_T9.uasset` carries neither.
    // It matters here because RS 2c397ae makes the two spellings DIFFERENT for a per-actor MID —
    // an inline 0.25 would have silently discarded every measured mean (and, since ADR-0027 2b's
    // amendment of 2026-12-21, every shared set's `m`).
    SetPassScalar(MID, TEXT("PatternMean"), RS::Thermal::IsotropicPatternMean);

    if (ThermalDataTex)
    {
        SetPassTexture(MID, TEXT("ThermalDataTex"), ThermalDataTex);
    }

    // ADR-0055: this sensor's own distance picture. Every pass instance comes from here, or is a copy of one that
    // did (a member instance, an unchecked twin), so each sensor's instances read its own picture and never another's.
    // NOTE: an instance kept across a re-init in place (InlineOverrideMIDs, and the actor bindings when
    // Config.bAutoLabelOnInit is off: shutdown empties neither) is not written again, and still reads the CURRENT
    // picture: it holds the picture object, which stays alive through it, and InitializeMaterialMode's NewObject
    // with the same outer and name reuses that object. Rename the picture or give it another outer and those
    // instances read a released one. Test: RealisticSensors.Thermal.TrueDepth.HeldInstancesReadTheNewPicture.
    if (TrueDepthRT)
    {
        SetPassTexture(MID, TEXT("TrueDepthTex"), TrueDepthRT);
    }

    return MID;
}

void UThermalSensor::BuildAmbientFallbackMID()
{
    // Used when UntaggedFallback==Ambient, OR when fallback is StencilClass
    // but a mesh has no stencil (deeper fallback). Its eps/alpha are authored on
    // Config.AmbientThermal, which is also the level's material bundle (ADR-0004).
    const FMaterialThermal& M = Config.AmbientThermal;
    AmbientFallbackMID = CreateThermalMID(
        /*Emissivity*/         FMath::Clamp(M.Emissivity, 0.0f, 1.0f),
        /*SolarAbsorptivity*/  M.SolarAbsorptivity,
        /*FixedTemperature_C*/ 0.0f,
        /*bIsFixed*/           false,
        /*ThermalDataTex*/     nullptr,
        /*ThermalTexMin_C*/    0.0f,
        /*ThermalTexMax_C*/    1.0f,
        /*ThermalTexOffset_C*/ 0.0f,
        /*BaseT_C*/            ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C,
        /*SurfaceVariationStrength*/ Config.SurfaceVariationStrength);

    // NOTE: the material the ambient key's level is registered with (MakeAmbientKey() IS MakeClassKey(0)) —
    // testbed 2.1e. BOTH builders register this key when BuildClassFallbackMIDs runs and the palette has a
    // ClassID-0 entry (StencilClass fallback; the default palette has one), and the class builder registers
    // it last, with that entry's material. Before 2.1e this builder registered Config.AmbientThermal first;
    // the two are not LevelEquals, so EVERY init — a re-init with nothing changed too — armed the key's cold
    // start, and the re-seed moved an already-seeded level (8.58e-6 °C, 9 ulps: the seed stops at a residual
    // under 1e-3 °C, so a seeded value is not a fixed point of another seed). So this builder registers the
    // material that wins — the class entry's when the class fallback owns the key (FindAmbientKeyClassEntry),
    // else Config.AmbientThermal — and the class builder's registration is then LevelEquals and arms nothing.
    // Why this builder still registers rather than leaving the key to the class builder: the key keeps its
    // place in the level map (it is created first, as before, for any palette order), and a caller that
    // builds only the ambient pool (RealisticSensors.Thermal.SolarShape.PatternGain) still gets its level.
    // The level ends every init holding what it held before — the class entry won — and a re-init no longer
    // re-seeds it (test RealisticSensors.Thermal.ReinitUnchangedConfigDoesNotReseed). The FIRST init is
    // byte-identical only in a world where nothing created key 0 before it (proven by full level dumps on the
    // test and on S12). Two paths behave differently, by the owner's decision of 2026-10-26: a
    // `pin_thermal_level` of class 0 before the first start_recording, and a SECOND thermal sensor's first init
    // while the clock runs. There the old code re-seeded key 0 at this sensor's probe (Config.AmbientThermal
    // differed from the level's material); now the level keeps relaxing from its value, as every other class
    // key does and as ReleaseLevel promises (it relaxes, never teleports to T_eq). The RS merge notes name both.
    // A pre-existing inconsistency, left for when the thermal freeze lifts: when the class fallback owns the
    // key, this MID renders Config.AmbientThermal's ε and α while the level it reads carries class 0's material.
    // NOTE: the probe is the CREATING sensor's location — "env at sensor" (contract
    // section 4). With two thermal sensors in one world the last creator's probe wins;
    // recorded, not solved (M1 is single-sensor).
    const FSemanticClassEntry* OwningEntry = FindAmbientKeyClassEntry();
    RegisterLevelKey(RS::Thermal::MakeAmbientKey(), OwningEntry ? OwningEntry->GetEffectiveMaterialThermal() : M,
                     GetComponentLocation());
}

const FSemanticClassEntry* UThermalSensor::FindAmbientKeyClassEntry() const
{
    // The conditions under which BuildClassFallbackMIDs registers MakeClassKey(0): it runs only in
    // StencilClass mode, registers an entry only when its MID was built, and CreateThermalMID builds one
    // exactly when there is a pass material (UMaterialInstanceDynamic::Create does not fail on a parent).
    // The LAST ClassID-0 entry: the class builder walks the palette in order, so the last one registers last.
    if (Config.UntaggedFallback != EUntaggedFallback::StencilClass
        || !WorldLabelPalette() || !Config.ThermalPassMaterial)
    {
        return nullptr;
    }
    const TArray<FSemanticClassEntry>& Classes = WorldLabelPalette()->Classes;
    for (int32 i = Classes.Num() - 1; i >= 0; --i)
    {
        if (Classes[i].ClassID == 0) { return &Classes[i]; }
    }
    return nullptr;
}

void UThermalSensor::BuildClassFallbackMIDs()
{
    ClassFallbackMIDs.Empty();
    if (!WorldLabelPalette()) { return; }

    // Build a MID per class entry in the palette. Index keyed by ClassID byte
    // so the capture pass can resolve mesh stencil → MID directly.
    for (const FSemanticClassEntry& Entry : WorldLabelPalette()->Classes)
    {
        const FMaterialThermal Eff = Entry.GetEffectiveMaterialThermal();

        UMaterialInstanceDynamic* MID = CreateThermalMID(
            Eff.Emissivity, Eff.SolarAbsorptivity, Eff.FixedTemperature_C, Eff.bFixedTemperature,
            /*ThermalDataTex*/     nullptr,
            /*ThermalTexMin_C*/    0.0f,
            /*ThermalTexMax_C*/    1.0f,
            /*ThermalTexOffset_C*/ 0.0f,
            /*BaseT_C*/            ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C);
        if (MID)
        {
            ClassFallbackMIDs.Add(Entry.ClassID, MID);
            // The class's level carries the SAME FMaterialThermal the MID renders with.
            // Probe = this sensor's location (contract section 4, "env at sensor").
            RegisterLevelKey(RS::Thermal::MakeClassKey(Entry.ClassID), Eff, GetComponentLocation());
        }
    }
    // The ambient builder registered the ambient key with the material this loop gives it, on this
    // prediction (its NOTE): if it was wrong, the two registrations differ again and re-arm the cold start.
    ensure(ClassFallbackMIDs.Contains(0) == (FindAmbientKeyClassEntry() != nullptr));
}

void UThermalSensor::BuildMaterialTypeMIDs()
{
    // ADR-0020: shared MID per material TYPE (glass / steel / rubber / car-paint),
    // mirroring BuildClassFallbackMIDs (which is per semantic class). Built from the
    // optional Config.MaterialLibrary; null library = per-slot resolution off.
    MaterialTypeMIDs.Empty();
    RefreshMaterialTypeReverseMap();
    if (!Config.MaterialLibrary) { return; }

    const float BaseT_C = ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C;
    for (int32 TypeIdx = 0; TypeIdx < Config.MaterialLibrary->Types.Num(); ++TypeIdx)
    {
        const FMaterialTypeEntry& Entry = Config.MaterialLibrary->Types[TypeIdx];
        if (Entry.TypeName.IsNone()) { continue; }
        const FMaterialThermal& M = Entry.Thermal;
        UMaterialInstanceDynamic* MID = CreateThermalMID(
            FMath::Clamp(M.Emissivity, 0.0f, 1.0f),
            M.SolarAbsorptivity,
            /*FixedTemperature_C*/ 0.0f, /*bIsFixed*/ false,
            /*ThermalDataTex*/     nullptr,
            /*ThermalTexMin_C*/    0.0f,
            /*ThermalTexMax_C*/    1.0f,
            /*ThermalTexOffset_C*/ 0.0f,
            /*BaseT_C*/            BaseT_C);
        if (MID)
        {
            // ADR-0023: stamp this type's categorical id (2 + raw Types index).
            // Constant per type → set once here (not per-frame). Consumed only in the
            // gated id pass: with bEmitMaterialId=1, M_ThermalPass writes MaterialTypeId
            // to emissive in place of the result of MF_ThermalEncode.
            SetPassScalar(MID, TEXT("MaterialTypeId"),
                (float)RS::MaterialTypeId::EncodeLibraryIndex(TypeIdx));
            MaterialTypeMIDs.Add(Entry.TypeName, MID);
            // Probe = this sensor's location (contract section 4, "env at sensor").
            RegisterLevelKey(RS::Thermal::MakeTypeKey(Entry.TypeName), M, GetComponentLocation());
        }
    }
}

void UThermalSensor::RefreshMaterialTypeReverseMap()
{
    // Rebuilt at init and at the top of every capture's slot walk (CaptureThermalPass), not once:
    // the map holds only the bound materials loaded when it is built, so a bound material that
    // loads later (an actor spawned mid-run) would read untyped — or, as an instance of a bound
    // parent, the PARENT's type — for the rest of the session. A rebuild
    // on a rung-3 MISS is not enough: that instance never misses. A full rebuild also drops the
    // keys of materials garbage-collected since: the map is pointer-keyed and not a UPROPERTY,
    // so a stale key could otherwise match a new material at a reused address.
    // NOTE: cost is one pass over MaterialBindings per capture per sensor; each UNLOADED binding
    // costs a FindObject per capture (UE 5.8 re-resolves a null soft pointer every Get). Fine for
    // hundreds of bindings; unmeasured for thousands.
    MaterialTypeReverseMap.Reset();
    if (Config.MaterialLibrary)
    {
        Config.MaterialLibrary->BuildReverseMap(MaterialTypeReverseMap);
    }
}

UMaterialInstanceDynamic* UThermalSensor::GetOrCreateInlineMID(const FMaterialThermal& M)
{
    // Content hash — identical inline values share one MID (O(distinct values), ADR-0022).
    // The hash must cover every field ANY consumer of the pooled key reads. Two slots
    // share one MID *and therefore one LEVEL*, so it is not enough to cover what the MID
    // renders with: FMaterialThermal::LevelHash carries the level-consumed set (eps,
    // alpha, inertia, offset, the fixed-temperature pair, sky-view) and is the SAME set
    // the re-seed rule and AdvanceLevels use — extend the three together. The MID renders
    // with eps, alpha and the fixed-temperature pair, and is built from the FIRST caller's
    // material, so it must read only what the key carries: FixedTemperature_C only when
    // fixed (GetLevelTuple counts DefaultFixedTemperature_C otherwise), or a NaN or ±Inf in
    // that unused field of one non-fixed override would render NaN on every peer sharing the
    // key (`Lerp(a, NaN, 0)` is NaN). Eps and alpha go in raw, so two values that round to
    // the same thousandth share the first one's — below the key's resolution, on purpose
    // (a float round-trip through tag parsing is not an edit). Micro-variation stays out
    // because the inline pool does not push it.
    uint32 Key = M.LevelHash();

    if (const TObjectPtr<UMaterialInstanceDynamic>* Found = InlineOverrideMIDs.Find(Key))
    {
        return *Found;
    }

    // Mirror BuildMaterialTypeMIDs' CreateThermalMID call (D1), but honour the
    // inline fixed-temperature escape hatch (D1's per-type call passed bIsFixed=false).
    UMaterialInstanceDynamic* MID = CreateThermalMID(
        FMath::Clamp(M.Emissivity, 0.0f, 1.0f),
        M.SolarAbsorptivity,
        /*FixedTemperature_C*/ M.bFixedTemperature ? M.FixedTemperature_C : FMaterialThermal::DefaultFixedTemperature_C,
        /*bIsFixed*/           M.bFixedTemperature,
        /*ThermalDataTex*/     nullptr,
        /*ThermalTexMin_C*/    0.0f,
        /*ThermalTexMax_C*/    1.0f,
        /*ThermalTexOffset_C*/ 0.0f,
        /*BaseT_C*/            ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C);
    if (MID)
    {
        InlineOverrideMIDs.Add(Key, MID);
        // Register + cold-start this key immediately so the MID reads a real level on
        // the very frame it is minted, not the 25 C struct default.
        const FThermalLevelKey LevelKey = RS::Thermal::MakeInlineKey(Key);
        RegisterLevelKey(LevelKey, M, GetComponentLocation());
        UWorld* World = GetWorld();
        UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (ColdStartScopesHeld > 0)
        {
            // Minted DURING a membership walk — ResolvePerSlotMID reaches here. Seeding now would
            // seed every OTHER un-seeded key too (a cold start is world-wide and once-per-key),
            // against membership the walk has not published yet: one authored inline SlotOverride
            // anywhere in the scene was enough to flat-seed the whole registry. Both the seed and
            // the BaseT_C replay wait for FLevelColdStartDeferral.
            if (ThermalSubsys) { ThermalSubsys->RequestColdStart(); }   // records the debt, does not seed
            MIDsMintedDuringWalk.Emplace(MID, LevelKey);
        }
        else
        {
            if (ThermalSubsys) { ThermalSubsys->RequestColdStart(); }
            // Replay the last env push + this key's level so a same-frame-created MID isn't stale.
            // TODO(test): UNFENCED, same reason as the replay in FlushMIDsMintedDuringWalk —
            // this branch runs only when an inline MID is minted OUTSIDE a walk, and no
            // automation reads the scalar back.
            float Dilution = 1.0f;
            SetPassScalar(MID, TEXT("BaseT_C"),
                ResolveLevelT_C(LevelKey,
                                ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C,
                                &Dilution));
            SetPassScalar(MID, TEXT("SolarGain_C"), CachedPushSolar_C * Dilution);
            SetPassScalar(MID, TEXT("SkyOpenness"), CachedPushSkyOpen);
            // The pattern mean its level is solved with, as the per-capture push gives it (SharedSetPatternMean).
            SetPassScalar(MID, TEXT("PatternMean"), SharedSetPatternMean(ThermalSubsys, LevelKey,
                ThermalSubsys && ThermalSubsys->FindDirectionalSource() != nullptr));
        }
    }
    return MID;
}

// ----------------------------------------------------------------------------
// Material Mode — Per-Actor MID Binding
// ----------------------------------------------------------------------------

namespace
{
    /** UE asset references canonically take the form `<package_path>.<object_name>`
     *  where the two are typically identical (e.g. `/Game/Thermal/T_Test.T_Test`).
     *  The doubled-name suffix exists because a `.uasset` package can technically
     *  hold multiple objects, but in practice it's near-always 1:1.
     *
     *  Accept either form in tag values so users can write the natural
     *  `/Game/Thermal/T_Test` and the canonicalizer appends `.T_Test`. The
     *  full form `/Game/Thermal/T_Test.T_Test` round-trips unchanged.
     */
    FString CanonicalizeAssetPath(const FString& Path)
    {
        if (Path.IsEmpty()) { return Path; }

        int32 LastSlash = INDEX_NONE;
        Path.FindLastChar(TEXT('/'), LastSlash);

        int32 LastDot = INDEX_NONE;
        Path.FindLastChar(TEXT('.'), LastDot);

        // If a dot exists AFTER the last slash, the object-name suffix is
        // already present (`/Game/Foo/Bar.Bar` → LastDot > LastSlash).
        if (LastDot != INDEX_NONE && LastDot > LastSlash)
        {
            return Path;
        }

        // Otherwise treat the path as package-only and append `.<lastSegment>`.
        const FString LastSegment = (LastSlash != INDEX_NONE)
            ? Path.Mid(LastSlash + 1)
            : Path;
        return Path + TEXT(".") + LastSegment;
    }
}

namespace
{
    /** A thermal texture tag's fields, split at ',' with empty fields KEPT (testbed 2.1i): dropping
     *  them shifted the later fields left, so `RS_ThermalTex=,5` read the path "5.5". */
    TArray<FString> SplitThermalTexFields(const FString& Body)
    {
        TArray<FString> Parts;
        Body.ParseIntoArray(Parts, TEXT(","), /*InCullEmpty*/ false);
        return Parts;
    }

    /** Whether the tag's required fields [0, RequiredCount) are all there and not blank; Warning
     *  (when bLog) naming the first that is. A blank required field makes the tag no tag. */
    bool HasRequiredThermalTexFields(const AActor* Actor, const FString& Tag, const TArray<FString>& Parts,
        std::initializer_list<const TCHAR*> RequiredNames, const TCHAR* Form, bool bLog)
    {
        int32 Index = 0;
        for (const TCHAR* Name : RequiredNames)
        {
            if (!Parts.IsValidIndex(Index) || Parts[Index].TrimStartAndEnd().IsEmpty())
            {
                if (bLog)
                {
                    UE_LOG(LogRealisticSensors, Warning,
                        TEXT("ThermalSensor[material]: Actor '%s' tag '%s' has an empty required field (%s): it gives no "
                             "texture. Form: '%s'."),
                        *Actor->GetName(), *Tag, Name, Form);
                }
                return false;
            }
            ++Index;
        }
        return true;
    }

    /** An optional number field: Atof of it, or Default when it is absent or blank. */
    float OptionalThermalTexNumber(const TArray<FString>& Parts, int32 Index, float Default)
    {
        return Parts.IsValidIndex(Index) && !Parts[Index].TrimStartAndEnd().IsEmpty() ? FCString::Atof(*Parts[Index]) : Default;
    }
}

bool UThermalSensor::ParseThermalTexTag(const AActor* Actor, const FString& TagPrefix,
    FString& OutTexturePath, float& OutOffset_C, bool bLogMalformed)
{
    OutTexturePath.Reset();
    OutOffset_C = 0.0f;

    if (!Actor || TagPrefix.IsEmpty()) { return false; }

    for (const FName& Tag : Actor->Tags)
    {
        FString Body;
        if (!FSensorExportUtils::ParseRsTag(Tag, TagPrefix, Body)) { continue; }

        // Absolute-mode: path[,offset_c]. Strip optional offset for
        // OutTexturePath so the asset loader gets just the path.
        const TArray<FString> Parts = SplitThermalTexFields(Body);
        if (!HasRequiredThermalTexFields(Actor, Tag.ToString(), Parts, { TEXT("path") }, TEXT("path[,offset_c]"), bLogMalformed))
        {
            return false;
        }
        OutTexturePath = CanonicalizeAssetPath(Parts[0].TrimStartAndEnd());
        OutOffset_C = OptionalThermalTexNumber(Parts, 1, 0.0f);
        return !OutTexturePath.IsEmpty();
    }
    return false;
}

bool UThermalSensor::ParseThermalTexPatternTag(const AActor* Actor, const FString& TagPrefix,
    FString& OutTexturePath, float& OutMin_C, float& OutMax_C, float& OutOffset_C,
    bool bLogMalformed)
{
    OutMin_C = 0.0f;
    OutMax_C = 1.0f;
    OutOffset_C = 0.0f;
    OutTexturePath.Reset();

    if (!Actor || TagPrefix.IsEmpty()) { return false; }

    for (const FName& Tag : Actor->Tags)
    {
        const FString TagStr = Tag.ToString();
        FString Body;
        if (!FSensorExportUtils::ParseRsTag(TagStr, TagPrefix, Body)) { continue; }
        const TArray<FString> Parts = SplitThermalTexFields(Body);

        // Pattern tag requires path,min,max[,offset] — at least 3 fields.
        if (Parts.Num() < 3)
        {
            if (bLogMalformed)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("ThermalSensor[material]: Actor '%s' tag '%s' is malformed. "
                         "Pattern form requires 'path,min_c,max_c[,offset_c]' (got %d fields)."),
                    *Actor->GetName(), *TagStr, Parts.Num());
            }
            return false;
        }

        if (!HasRequiredThermalTexFields(Actor, TagStr, Parts, { TEXT("path"), TEXT("min_c"), TEXT("max_c") },
                TEXT("path,min_c,max_c[,offset_c]"), bLogMalformed))
        {
            return false;
        }
        OutTexturePath = CanonicalizeAssetPath(Parts[0].TrimStartAndEnd());
        OutMin_C = FCString::Atof(*Parts[1]);
        OutMax_C = FCString::Atof(*Parts[2]);
        OutOffset_C = OptionalThermalTexNumber(Parts, 3, 0.0f);
        return !OutTexturePath.IsEmpty();
    }
    return false;
}

bool UThermalSensor::ReleaseActorMIDBinding(AActor* Actor)
{
    if (!Actor) { return false; }
    const FString ActorName = Actor->GetName();

    int32 NumReleased = 0;
    for (int32 i = ActorMIDBindings.Num() - 1; i >= 0; --i)
    {
        // IDENTITY IS THE POINTER (H9b). ActorName is `GetName()`, which is unique only
        // within one ULevel: two streaming sublevels each hold a `StaticMeshActor_0`, and
        // since H9 a full rescan calls this for EVERY actor in the world. Matching on the
        // name alone therefore had the untagged twin's visit release the TAGGED one's
        // binding, and — because the release then reports "a binding was released" while
        // its own Apply binds nothing — take the H8e branch and delete a level the other
        // actor owned, pin included. Before H9 the twin's visit was a no-op, so nothing
        // could reach this.
        //
        // The name stays as the FALLBACK for a binding whose actor is already gone (the
        // OnActorRemoved path, and any binding the streaming sweep has not reached yet):
        // there is no pointer left to compare, and a stale entry must still be droppable.
        //
        // NOTE: the LEVEL key has the same collision and is NOT fixed here — two actors
        // sharing an RS_Name (or, untagged, a GetName()) address ONE actor_override level
        // by ADR-0024's identity rule, deliberately (FindActorByKeyName returns the first
        // match and says so; since ADR-0027 2b a MEMBER key collides the same way). That is a
        // pre-existing property of the addressing scheme, not of this function.
        const AActor* Bound = ActorMIDBindings[i].Actor.Get();
        const bool bIsThisActor = Bound
            ? (Bound == Actor)
            : (ActorMIDBindings[i].ActorName == ActorName);
        if (bIsThisActor)
        {
            ActorMIDBindings.RemoveAt(i);
            ++NumReleased;
        }
    }

    // The LEVEL deliberately survives this. Releasing a binding is the first half of
    // ReconcileActorMIDBinding (release -> apply), which any cosmetic tag edit triggers through
    // rescan_actor / set_actor_tags / DispatchActorRescan — dropping the level here
    // would delete a pinned 90 C engine, or an object's accumulated stored heat, and
    // re-mint it cold. The level is WORLD state and outlives the sensor's binding
    // (contract section 2); RegisterLevelKey re-stamps Mat and the probe on re-apply
    // without touching T_C or the pin.
    //
    // Three places DO remove it, all of them outside this function:
    //   * OnActorRemoved — the actor is gone, so the key can never be addressed again;
    //   * ApplyMaterialModeBindingToActor's !bOwnsLevel branch — the OWNERSHIP FLIP, a
    //     component or a texture took the temperature (H8c);
    //   * ReconcileActorMIDBinding, when this function RELEASED a binding and the re-apply bound
    //     nothing back — ownership released to NOBODY (H8d, moved here from the Apply
    //     early-out by H8e).
    // The RETURN VALUE is what makes the third one possible: "a binding was released"
    // is the only thing separating an un-tagged actor from an actor that was never bound
    // at all, and the early-out inside Apply cannot tell them apart — which is why it
    // used to delete the level of every untagged actor a Rescan() walked past, including
    // a key pinned ahead of the tag that would have created it.
    return NumReleased > 0;
}

EThermalBindOutcome UThermalSensor::ApplyMaterialModeBindingToActor(AActor* Actor)
{
    // Failed, not NothingBinds (H9): no actor and no thermal pass material are facts
    // about this CALL, not about who owns the actor's surface. Returning "nothing binds
    // it" here would have a misconfigured sensor (ThermalPassMaterial unset) delete the
    // ActorOverride level of every actor a rescan walked past, pins included.
    if (!Actor) { return EThermalBindOutcome::Failed; }
    if (!Config.ThermalPassMaterial)
    {
        // ONE-SHOT WARNING (H9b). Silence was survivable while a rescan only skipped the
        // bind; since H9 the rescan RELEASES first, so a null pass material empties
        // ActorMIDBindings on the next rescan_world and re-binds nothing — every per-actor
        // MID gone, the whole scene on the StencilClass / Ambient fallback, and no line in
        // the log connecting that to an unset asset. Levels and pins survive it (that is
        // what Failed buys), so this is recoverable: set the material and rescan.
        // Once per sensor: the alternative is one line per actor per rescan.
        if (!bLoggedMissingPassMaterial)
        {
            bLoggedMissingPassMaterial = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material]: no ThermalPassMaterial is set — no per-actor "
                     "MID can be bound, and since H9 a rescan RELEASES every existing "
                     "binding before re-binding, so the scene renders through the "
                     "StencilClass / Ambient fallback. Thermal LEVELS and pins are left "
                     "untouched. Logged once per sensor."));
        }
        return EThermalBindOutcome::Failed;
    }

    // ADR-0010 per-instance override: resolve a base FMaterialThermal for this
    // actor, then apply the RS_Thermal= tag as a sparse patch on top. Base
    // precedence:
    //   1. the class of the actor's first labelled mesh, from its tags through the world
    //      (MaterialClassOf, like ResolveMIDForMesh — thermal-only scenes stay self-contained).
    //   2. else generic FMaterialThermal defaults (ε=0.95, α=0.7, τ=Medium, dynamic).
    // The patch overrides only the named fields and leaves the temperature
    // dynamic unless temp/fixed= was given — so a micro-var-only override
    // (e.g. RS_Thermal=curv=3.0) still rides the diurnal sweep via per-actor
    // Tier-1 relaxation (see PushPerActorEnvironmentToMIDs, bUsesTier1).
    FMaterialThermal Resolved;   // generic defaults

    auto ResolveClassEntry = [this](int32 ClassID) -> const FSemanticClassEntry*
    {
        const USemanticPaletteAsset* Palette = WorldLabelPalette();
        if (!Palette || ClassID < 0 || ClassID > 255) { return nullptr; }
        for (const FSemanticClassEntry& E : Palette->Classes)
        {
            if (static_cast<int32>(E.ClassID) == ClassID) { return &E; }
        }
        return nullptr;
    };

    // The class of the actor's first labelled mesh, through the world (MaterialClassOf: an actor tag labels every
    // mesh, else each mesh's own tag; RS ADR-0051). A mesh tagged on the component gets its class here too.
    {
        TArray<UMeshComponent*> Meshes;
        Actor->GetComponents<UMeshComponent>(Meshes);
        for (const UMeshComponent* Mesh : Meshes)
        {
            const uint8 ClassID = MaterialClassOf(Mesh);
            if (ClassID > 0)
            {
                if (const FSemanticClassEntry* E = ResolveClassEntry(ClassID))
                {
                    Resolved = E->GetEffectiveMaterialThermal();
                }
                break;
            }
        }
    }

    // RS_Thermal= patch (if present). Read through the shared helper so that "this actor
    // has a thermal override tag" has ONE spelling — pin_thermal_level's member guard asks
    // the same question through ActorHasThermalBinding, and a second copy of the loop here
    // is how the two would come to disagree about a tag grammar.
    FString ThermalValue;
    const bool bHasThermalTag =
        FindThermalOverrideTag(Actor, Config.ThermalTagPrefix, ThermalValue);
    FThermalOverrideSetFlags TagSet;
    if (bHasThermalTag)
    {
        // The bind path is the one authoritative reader of the tag: it names the actor in the
        // parser's Error for a token it cannot read (the asking form, ActorHasThermalBinding, does not).
        ParseMaterialThermalOverride(ThermalValue, Resolved, TagSet, Actor);
    }

    // Derive the CreateThermalMID scalars from the resolved struct. (The
    // component branch below may overwrite these for synthesized source/receiver
    // bindings, which drive BaseT_C from the component ODE instead of Tier-1.)
    //
    // eps/alpha are CLAMPED here, not just in the per-capture push: the tag grammar
    // clamps its own numbers, but a hand-authored palette class entry can carry an
    // eps of 1.4 and nothing between the asset and CreateThermalMID would catch it —
    // frame 0 would then render 1.4 and every frame after it 1.0 (the push clamps).
    float Eps       = FMath::Clamp(Resolved.Emissivity, 0.0f, 1.0f);
    float Alpha     = FMath::Clamp(Resolved.SolarAbsorptivity, 0.0f, 1.0f);
    float FixedTemp = Resolved.FixedTemperature_C;
    bool  bFixed    = Resolved.bFixedTemperature;

    // Resolve the texture binding — the tag forms, the decode remap and the
    // Pattern-beats-absolute rule are all documented on ResolveThermalDataTexture, which
    // is where they live since H8e so that the pin RPC's ownership guard reads the exact
    // same tags this bind does. bLogDiagnostics=true: THIS is the authoritative reader,
    // so the authoring warnings (both tag forms, a malformed pattern tag) are logged here.
    FString TexturePath;
    bool  bHasTextureTag = false;
    float TexMin_C = 0.0f;
    float TexMax_C = 1.0f;
    float TexOffset_C = 0.0f;
    UTexture* ThermalDataTex = ResolveThermalDataTexture(
        Actor, Config.ThermalTexTagPrefix, Config.ThermalTexPatternTagPrefix,
        /*bLogDiagnostics*/ true,
        TexturePath, bHasTextureTag, TexMin_C, TexMax_C, TexOffset_C);
    // H8d: the failed-load Warning is NOT logged here. "Falling back to scalar
    // parameters" was true of one of the three outcomes: since H8c a bad path with no
    // component and no RS_Thermal= tag mints no binding at all and leaves the actor to
    // the StencilClass / Ambient fallback, and a bad path WITH a component hands the
    // temperature to that component. Which one applies is only known after the lookup
    // below, so the message is built there — a warning that names the wrong fallback
    // sends its reader looking for scalars that were never written.
    const bool bTextureLoadFailed = bHasTextureTag && !ThermalDataTex;

    // M3.10.3 (Phase B): find the actor's UThermalObjectComponent. The world
    // subsystem synthesizes these from RS_ThermalSource= and RS_ThermalDynamic=
    // tags; this is how network sources/sinks (Sphere_PointSource, Cube_Sink) get
    // visible MIDs and how dynamic receivers (Cube_HighCapacity, Cube_LowCapacity)
    // get bound for per-frame BaseT_C updates from the ODE.
    //
    // H8b — WHOEVER SOLVES THE RENDERED TEMPERATURE ALSO OWNS THE MID'S SURFACE.
    // The lookup is deliberately NOT gated on `!bHasThermalTag` any more. Before
    // H8b an actor carrying BOTH an RS_Thermal= tag and a non-directional component
    // had TWO temperatures: bUsesTier1 was true, an ActorOverride LEVEL was
    // registered and solved with the palette's alpha, and the component's evolved
    // bulk — with its surface conditions, its network sources, its tau — never
    // reached a pixel. A component on the actor now owns the temperature, tag or no
    // tag (dynamic => rung 2, source/sink => the fixed push), and the RS_Thermal=
    // patch is a SPARSE OVERLAY on the MID: its eps/alpha (provenance block below)
    // and micro-variation gains win, and an explicit temp=/fixed wins the
    // temperature too (see the TagSet.bFixedTemperature branch).
    //
    // The TEXTURE path stays exempt: a data texture supplies T per texel, so no
    // component and no level owns the temperature there (the DEBT at the BaseT_C
    // precedence list in PushPerActorEnvironmentToMIDs). Such an actor's component
    // still supplies eps/alpha through the provenance block below.
    //
    // H8c: the gate is the LOADED texture (`ThermalDataTex`), not the presence of an
    // `RS_ThermalTex=` tag. A tag whose path does not resolve logs the Warning above
    // and falls back to SCALAR parameters — there are no texels, so nothing there owns
    // T. Gating on the tag skipped the lookup anyway, which handed such an actor the
    // exact double temperature H8b removed (bUsesTier1 true, an ActorOverride level
    // solved with the palette's alpha, and the component's bulk on no pixel). A failed
    // load now behaves EXACTLY like "no texture tag", down to the early-out below: a
    // bad path with no component and no RS_Thermal= tag leaves the actor to the
    // StencilClass / Ambient fallback rather than minting a scalar binding.
    UThermalObjectComponent* ThermalComp = nullptr;
    if (!ThermalDataTex)
    {
        // eps/alpha are NOT taken here: the shared provenance block below owns them for
        // this path and the tagged one alike. FindTemperatureOwningComponent
        // is the SAME test pin_thermal_level's guard makes, so the bind path and the RPC
        // that refuses a pin cannot disagree about who owns the temperature (H8d).
        ThermalComp = FindTemperatureOwningComponent(Actor);

        // H8d: now — and only now — the real fallback is known, so the failed load can
        // name it. See the bTextureLoadFailed comment above.
        if (bTextureLoadFailed)
        {
            const TCHAR* Fallback =
                ThermalComp    ? TEXT("the actor's thermal component owns the temperature, "
                                      "and supplies the MID's ε/α")
              : bHasThermalTag ? TEXT("falling back to the RS_Thermal= tag's scalar parameters")
                               : TEXT("no per-actor MID is bound at all — the actor renders "
                                      "through the StencilClass / Ambient fallback");
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material]: Actor '%s' texture path '%s' did not "
                     "resolve to a UTexture: %s."),
                *Actor->GetName(), *TexturePath, Fallback);
        }

        // THE binding predicate, in the one place both this path and pin_thermal_level's
        // MEMBER guard read it (ADR-0027 2b). `ThermalDataTex` is null in this branch, so
        // this is exactly the old `!ThermalComp && !bHasThermalTag` — written through the
        // shared form so the RPC cannot come to a different answer about the same actor.
        if (!ActorHasThermalBinding(ThermalComp, ThermalDataTex, bHasThermalTag))
        {
            // No tag, no component (or only a directional component) — fall
            // through to the StencilClass / Ambient fallback at swap time.
            //
            // NOTHING IS REMOVED HERE (H8e). H8d put the "released to NOBODY" removal at
            // this line, and it fired for the wrong population: this early-out is reached
            // by EVERY untagged actor in the world on every Rescan(), and by every actor a
            // deferred DispatchActorRescan visits after an untagged spawn — not just by the
            // one whose tag a client just deleted. A level created by
            // pin_thermal_level(actor_override, ...) for an actor that is not tagged YET is
            // legal and deliberate (contract section 5: "a pin-created key keeps its pin and
            // gains its material the moment the sensor registers the same key"), and the
            // first rescan after it deleted the pin as an orphan; the later set_actor_tags
            // then minted a cold level in its place.
            //
            // The removal now lives in ReconcileActorMIDBinding, gated on ReleaseActorMIDBinding having
            // ACTUALLY released a binding that the re-apply did not replace — the signal
            // this site does not have, because "no tag and no component" is the same
            // observation for an actor just un-tagged and for one that was never bound.
            //
            // H9: this is THE ownership answer — "nothing in the world binds this
            // actor's surface" — and it is the only return that may cost a level.
            return EThermalBindOutcome::NothingBinds;
        }
    }

    if (ThermalComp)
    {
        if (TagSet.bFixedTemperature)
        {
            // The tag's explicit `temp=`/`fixed=` beats the evolving bulk — it is the
            // most specific thing anyone said about this actor's temperature — and it
            // is already in FixedTemp/bFixed from `Resolved`, so this branch only has
            // to NOT overwrite it. On a DYNAMIC component the binding therefore renders
            // fixed at the tag's number and the component's bulk reaches no pixel.
            // On a SOURCE/sink component this bind value is overwritten every capture
            // by the `FixedTemperature_C = Comp->CurrentT_bulk_C` push in
            // PushPerActorEnvironmentToMIDs — the warmup ramp wins there, deliberately
            // (S12_Radiometry authors the tag and the source at 40, so its plates see
            // no difference).
            //
            // Read from FThermalOverrideSetFlags::bFixedTemperature, because
            // `Resolved.bFixedTemperature` cannot answer it: an RS_Seg=Person palette class
            // default and a `temp=` patch are the same bool once merged, and a palette
            // default must NOT beat a live component.
        }
        else if (ThermalComp->bSkipDynamics)
        {
            // Source/sink: render fixed at the authored temperature.
            FixedTemp = ThermalComp->Temperature_C;
            bFixed = true;
        }
        else
        {
            // Dynamic: rung 2. IsFixed=false, BaseT_C will track CurrentT_bulk_C
            // each capture (set below + refreshed by
            // PushPerActorEnvironmentToMIDs).
            FixedTemp = 0.0f;
            bFixed = false;
        }
    }

    // ---- eps / alpha PROVENANCE ----------------------------
    // Rung 1 (the tag SET the field) is already in `Resolved`, so only rung 2 has to
    // be applied here: an unset field follows the actor's non-directional component.
    // Since H8b `ThermalComp` already IS that component on every path but the texture
    // one, so the extra lookup below only ever fires for an actor whose data texture
    // actually LOADED (H8c) — a component there supplies the MID's eps/alpha while the
    // texels supply T.
    //
    // The MID's alpha must be the SAME number the solver used for this actor's level:
    // the shader's pattern amplitude is
    //   alpha_s * SolarGain_C * (sat(N.Sun)*ShadowVis - PatternMean)
    // about a BaseT_C that IS the component's solved bulk. A hard-coded alpha (0.5
    // until RS 9b0735c) made the pattern's amplitude and the level's solar share come
    // from two different surfaces -- the S09 pond (alpha 0.15) rendered 31.8 C about
    // a solved 18.9 C.
    // Since RS 2c397ae the OTHER half of that amplitude is honest too: PatternMean is no longer
    // the isotropic 0.25 on a per-actor MID but this actor's own measured area mean of sat(N.Sun)
    // (pushed per capture in PushPerActorEnvironmentToMIDs). A flat plane measures sin(elev).
    //
    // This block touches eps/alpha ONLY; FixedTemp/bFixed were settled above.
    // The temperature-owner test, not a second spelling of it (H8e) — it is the same
    // question ("a non-directional component on this actor?"), and the inline copy did
    // not skip a leading directional component.
    const UThermalObjectComponent* ProvenanceComp = ThermalComp;
    if (!ProvenanceComp) { ProvenanceComp = FindTemperatureOwningComponent(Actor); }
    if (ProvenanceComp)
    {
        if (!TagSet.bEmissivity)
        {
            Eps = FMath::Clamp(ProvenanceComp->Emissivity, 0.0f, 1.0f);
        }
        if (!TagSet.bAbsorptivity)
        {
            Alpha = FMath::Clamp(ProvenanceComp->SolarAbsorptivity, 0.0f, 1.0f);
        }
    }

    // BaseT_C seed: a dynamic component drives it from CurrentT_bulk_C; a tag-only
    // binding seeds from the local air temperature. Either way it's refreshed each
    // capture by PushPerActorEnvironmentToMIDs (so the diurnal curve moves it).
    const float BaseT_C_Initial = ThermalComp
        ? (ThermalComp->bSkipDynamics ? ThermalComp->Temperature_C
                                      : ThermalComp->CurrentT_bulk_C)
        : ResolveThermalEnvironmentAt(Actor->GetActorLocation()).AirTemperature_C;

    UMaterialInstanceDynamic* MID = CreateThermalMID(
        Eps, Alpha, FixedTemp, bFixed, ThermalDataTex,
        TexMin_C, TexMax_C, TexOffset_C, BaseT_C_Initial,
        Config.SurfaceVariationStrength);
    if (!MID)
    {
        // H9: Failed, NOT NothingBinds. A null MID is this call failing (the material
        // could not be instanced), not the world taking the actor's temperature away —
        // NOTE (H9b): effectively UNREACHABLE. CreateThermalMID returns null on exactly
        // two conditions — a null Config.ThermalPassMaterial, which the early-out at the
        // top of this function already refused, and UMaterialInstanceDynamic::Create
        // failing on a valid parent, which does not happen. Kept because the two
        // conditions are in different functions and either could move; the branch is
        // fenced through the reachable one (test case (o) nulls the pass material).
        // the tag and the component that would have owned it are still there. Returning
        // the ownership answer here made ReconcileActorMIDBinding drop the actor's level
        // with the "nothing binds it any more — neither a tag nor a component" reason,
        // which was a lie, and took a pin with it. Logged because a silent false left
        // the actor rendering the fallback with nothing in the log saying why.
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material]: Actor '%s' — CreateThermalMID returned null; "
                 "no per-actor MID is bound and the actor renders through the "
                 "StencilClass / Ambient fallback. Its thermal level is left alone: "
                 "nothing gave up ownership."),
            *Actor->GetName());
        return EThermalBindOutcome::Failed;
    }

    FThermalMaterialModeBinding Binding;
    Binding.Actor = Actor;
    Binding.MID = MID;
    Binding.ActorName = Actor->GetName();
    Binding.bHasTexture = (ThermalDataTex != nullptr);
    Binding.Thermal = Resolved;
    // Provenance for the per-capture push: which of eps/alpha the tag itself SET
    // (see FThermalMaterialModeBinding). `Resolved` cannot answer that — a class
    // default and an `eps=` patch are the same float once merged.
    Binding.bTagSetsEmissivity   = TagSet.bEmissivity;
    Binding.bTagSetsAbsorptivity = TagSet.bAbsorptivity;
    // Per-actor Tier-1 drives BaseT_C only for a *dynamic* override: not fixed,
    // not a component-driven binding (the component ODE owns BaseT_C), and not
    // texture-driven (the texture supplies T_base; its diurnal drift is a
    // separately-deferred wrinkle — ADR-0010). This is what lets a micro-var or
    // ε/α/τ-only override ride the diurnal sweep.
    //
    // H8b widened the middle clause without touching this line: `ThermalComp` is now
    // non-null for a TAGGED actor with a component too, so such an actor is no longer
    // Tier-1 and no longer gets a second temperature. A `RS_Thermal=curv=2.0` patch on
    // an actor WITH a component now rides the component's bulk, not its own level.
    Binding.bUsesTier1 = !bFixed && (ThermalComp == nullptr) && !Binding.bHasTexture;

    // M3.10.5: per-binding data texture for the per-pixel heat-source
    // accumulator (MaxHeatSourceSlots wide x 2 rows, RGBA32F — row 0 holds
    // (pos.xyz cm, T_K) per source, row 1 holds (visibility, 0, 0, 0)).
    // Created here, bound to the MID's HeatSrcData texture-object param;
    // texels are written each capture by PushPerActorHeatSourcesToMIDs. Lives
    // as long as the binding (GC'd when removed from ActorMIDBindings).
    if (UTexture2D* HeatTex = UTexture2D::CreateTransient(
            UThermalWorldSubsystem::MaxHeatSourceSlots, 2, PF_A32B32G32R32F))
    {
        HeatTex->SRGB           = false;
        HeatTex->NeverStream    = true;
        HeatTex->Filter         = TF_Nearest;
        HeatTex->AddressX       = TA_Clamp;
        HeatTex->AddressY       = TA_Clamp;
        // NOTE: no MipGenSettings — it is texture-BUILD metadata (and not compiled into a game
        // build), with no effect on a transient texture: CreateTransient allocates exactly one
        // mip, so there is nothing to generate and the editor's LOD bias still resolves to mip 0.
        HeatTex->UpdateResource();
        Binding.HeatSrcTex = HeatTex;
        SetPassTexture(MID, TEXT("HeatSrcData"), HeatTex);
    }

    // A per-instance override owns a level whenever nothing ELSE owns its temperature:
    // no UThermalObjectComponent (the ODE owns that one) and no data texture (the texels
    // do — see the DEBT at the BaseT_C precedence list). That includes the FIXED case:
    // contract section 5 puts a held temperature at the DECLARED end of one spectrum, not
    // on a separate path, so a `RS_Thermal=50` actor gets a level whose Mat carries
    // bFixedTemperature and AdvanceLevels holds it at 50 — and LevelEquals then catches a
    // dynamic->fixed re-tag and re-seeds. Without this the actor would keep a stale
    // dynamic level that nothing reads and nothing corrects, and `get_levels()` would
    // report a temperature the image does not show.
    //
    // The MID push is unchanged for fixed bindings: they render from the
    // FixedTemperature_C parameter, not from BaseT_C.
    //
    // H8b: `ThermalComp` is now found on the tagged path too, so an actor with a
    // component never owns a level — that is the whole point (one temperature per
    // actor). S12_Radiometry's plates (`RS_ThermalSource=40,eps=…` + `RS_Thermal=temp=40`)
    // therefore stop appearing as `actor_override` scopes in `get_levels()`; the levels
    // they used to mint were solved but never rendered. Removal stays safe: OnActorRemoved
    // calls RemoveLevel unconditionally and a key that was never registered is a no-op.
    // THE level-ownership rule, in the one place both this path and pin_thermal_level's
    // guard read it (H8e): a level here iff neither a component nor a LOADED data texture
    // owns the temperature. `ThermalDataTex` is what Binding.bHasTexture was set from.
    const bool bOwnsLevel = ActorOverrideLevelOwnsTemperature(ThermalComp, ThermalDataTex);

    // `skyview=` sets FMaterialThermal::SkyViewFactor, which only an ActorOverride LEVEL's balance
    // reads. Where something else owns the temperature the key is inert, and silently so: a
    // thermal component's balance takes min(environment SkyOpenness, its SkyViewFactorOverride),
    // which is set by a DIFFERENT key — `svf=` on the component's own tag (RS_ThermalDynamic= /
    // RS_ThermalPhysics= / RS_ThermalSource=) — a data texture's texels ARE the temperature, and a
    // fixed temperature is not solved at all. The two keys are not merged (two properties, two
    // defaults: 0.5 and 1.0); the author is told which one applies here, once per actor and tag.
    // Test: RealisticSensors.Thermal.TagGrammar.SkyViewInertIsSaid.
    if (TagSet.bSkyView && (!bOwnsLevel || bFixed))
    {
        const TCHAR* Why = ThermalComp
            ? TEXT("a thermal component owns this actor's temperature, and the sky-view factor that applies to a "
                   "component is its SkyViewFactorOverride: set it with `svf=` on the component's tag "
                   "(RS_ThermalDynamic= / RS_ThermalPhysics= / RS_ThermalSource=, default 1.0)")
            : ThermalDataTex
            ? TEXT("a data texture owns this actor's temperature (its texels are the temperature: no balance is solved)")
            : TEXT("the temperature is fixed (no balance is solved)");
        WarnOnceSkyViewInert(Actor, ThermalValue, Why);
    }

    // H9 — ONE binding per actor, enforced at the append rather than trusted. The append
    // is unconditional, so a second bind without a release does not overwrite: the actor
    // gets a SECOND MID and a second transient HeatSrcTex (the first pair is now
    // unreachable and waits for GC), every per-capture push runs over both, the
    // "PatternMean pushed for N per-actor MIDs" count inflates by one per stale entry, and
    // the swap map — keyed by ActorName — silently takes the LAST one written, so which
    // MID renders depends on array order. (What it does NOT do is disturb the level:
    // RegisterLevel re-seeds only when LevelEquals differs and AdvanceLevels cold-starts
    // only a key whose LastThermalSeconds is still the sentinel, both measured on 711a3fe.)
    // That is exactly what Rescan() did on every `rescan_world` before H9 (S07's six rocks
    // reached 22 entries). The only legal caller
    // is ReconcileActorMIDBinding, which releases first; a duplicate here is a programming
    // error, so it must be impossible, not merely unlikely.
    for (const FThermalMaterialModeBinding& Existing : ActorMIDBindings)
    {
        if (Existing.Actor.Get() != Actor) { continue; }
        // ensure, not check (H9b): a duplicate is a programming error and must be LOUD —
        // an ensure fails the automation case that provoked it and prints the callstack —
        // but taking the whole editor down over it would turn one wrong call site into a
        // lost run. Refusing to append is the safe half: no silent second MID, and Failed
        // (not NothingBinds) so the caller does not read this as ownership being released.
        // Compared by POINTER for the same reason the release is (H9b): two sublevels may
        // hold actors of the same name, and they are two actors with two surfaces.
        ensureMsgf(false,
            TEXT("ThermalSensor[material]: a binding for actor '%s' already exists — "
                 "ApplyMaterialModeBindingToActor was called without a preceding "
                 "ReleaseActorMIDBinding (go through ReconcileActorMIDBinding)."),
            *Binding.ActorName);
        return EThermalBindOutcome::Failed;
    }

    // What this binding owns in the level registry, recorded ON the binding (H9b): the
    // streaming sweep in Rescan() has only a dead weak pointer to work from, and cannot
    // re-derive the key — MakeActorOverrideKey reads the actor's RS_Name tag, which is
    // gone with the actor. Stored unconditionally; read only under bOwnsLevel.
    Binding.bOwnsLevel    = bOwnsLevel;
    Binding.OwnedLevelKey = RS::Thermal::MakeActorOverrideKey(Actor);

    ActorMIDBindings.Add(MoveTemp(Binding));

    // ADR-0027 2b: this actor is now BOUND, and a bound actor never has a member level — the bind
    // path wins, and from the next walk on EnsureMemberMID refuses to mint one for it. So a member
    // level it had before the bind is stale from THIS MOMENT, not from the end of the next capture
    // walk: an actor that gains a UThermalObjectComponent (or a data texture, or an RS_Thermal=
    // tag) would otherwise be reported by get_levels() at two temperatures at once — the binding's
    // and the member key's — which is the double temperature H8b removed, reached through the door
    // 2b opened. Removed HERE rather than only in the !bOwnsLevel branch below, because BOTH
    // branches bind the actor: the branch below is about who owns the ActorOverride level, and
    // ownership of a MEMBER level is settled by the binding existing at all. Cost: a linear scan
    // of MemberMIDs per bound actor per rescan — the map holds one entry per (measurable member,
    // type) this sensor has walked, and a bound actor is never in it, so the scan normally falls
    // through. It is a scan and not a lookup because an actor's member keys are one per TYPE and
    // the type is not known here.
    RemoveMemberLevelsForActor(Actor,
        TEXT("its actor gained a per-actor binding — the bind path owns its temperature now"));

    if (bOwnsLevel)
    {
        // Probed at the ACTOR (contract section 4) rather than at the sensor — this key is
        // about that actor's place in the world. Cold-start it now so the very first
        // capture after a rescan renders its T_eq and not the 25 C struct default (the
        // clock is frozen in every stage test, so the world Tick would never do it).
        RegisterLevelKey(RS::Thermal::MakeActorOverrideKey(Actor), Resolved, Actor->GetActorLocation());
        UWorld* World = GetWorld();
        if (UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr)
        {
            ThermalSubsys->RequestColdStart();
        }
    }
    else
    {
        // H8c: ownership can FLIP on a rebind. An actor bound tag-only owns a level;
        // add an RS_ThermalDynamic= tag (or any code that adds a UThermalObjectComponent,
        // or a data texture) and the next reconciliation — release then apply — produces a
        // binding that owns none. ReleaseActorMIDBinding deliberately KEEPS levels (a
        // cosmetic re-tag must not re-mint a pinned 90 C engine cold), so without this
        // the old level survives with nothing rendering it: AdvanceLevels keeps solving
        // it and `get_levels()` keeps reporting an actor_override temperature the image
        // does not show. This is the one place that knows the actor's temperature just
        // moved to a component or to texels, so it is where the stale level goes.
        RemoveActorOverrideLevel(Actor,
            TEXT("a thermal component or a data texture now owns its temperature"));
    }

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("ThermalSensor[material]: Bound actor '%s' (ε=%.2f, α_s=%.2f, T=%.1f°C, "
             "fixed=%d, tex=%s, tex_remap=[%.1f..%.1f]+%.1f°C)"),
        *Actor->GetName(), Eps, Alpha, FixedTemp, bFixed,
        ThermalDataTex ? *ThermalDataTex->GetName() : TEXT("none"),
        TexMin_C, TexMax_C, TexOffset_C);

    return EThermalBindOutcome::Bound;
}

// ============================================================================
// Per-Actor Thermal Overrides — Lifecycle / Rescan
// ============================================================================

void UThermalSensor::ReleaseActorAllocations(AActor* Actor)
{
    if (!Actor) { return; }
    const FString ActorName = Actor->GetName();

    // The world puts the meshes back (RS ADR-0051), and the override goes with the actor: no value the actor owns reads
    // it from the next stencil table on.
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->ReleasePrivateStencils(Actor, this);
    }
    if (ActorOverrides.Remove(FObjectKey(Actor)) > 0)
    {
        bStencilTableStale = true;
    }
    const int32 ReleasedCount = StencilAllocations.RemoveAll(
        [&ActorName](const FStencilAllocation& Alloc) { return Alloc.ActorInternalName == ActorName; });

    if (ReleasedCount > 0)
    {
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("ThermalSensor: Released %d allocations for actor '%s'"),
            ReleasedCount, *ActorName);
    }
}

bool UThermalSensor::ApplyThermalOverrideToActor(AActor* Actor)
{
    if (!Actor) { return false; }

    // Find a matching RS_Thermal= tag on this actor.
    FString ValueStr;
    bool bHasThermalTag = false;
    for (const FName& Tag : Actor->Tags)
    {
        if (FSensorExportUtils::ParseRsTag(Tag, Config.ThermalTagPrefix, ValueStr))
        {
            bHasThermalTag = true;
            break;
        }
    }
    if (!bHasThermalTag) { return false; }

    if (!GetWorld() || !GetWorld()->GetSubsystem<USensorWorldSubsystem>())
    {
        return false;   // not a game world: no labels, no private numbers
    }
    TArray<UMeshComponent*> MeshComponents;
    Actor->GetComponents<UMeshComponent>(MeshComponents);
    if (MeshComponents.Num() == 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor: Actor '%s' has RS_Thermal tag but no mesh components."),
            *Actor->GetName());
        return false;
    }

    // The one tag grammar (ADR-0010), read as material mode reads it. Stencil mode draws three of its values: the
    // temperature, the emissivity and the absorptivity. The others need a surface normal or a thermal level of the
    // actor's own, which a value per stencil number has no place for.
    // Test: RealisticSensors.Labels.Numbers.StencilOverrideReadsTheTagGrammar.
    FMaterialThermal Resolved;
    FThermalOverrideSetFlags TagSet;
    ParseMaterialThermalOverride(ValueStr, Resolved, TagSet, Actor);
    const bool bTagGivesTemperature = TagSet.bFixedTemperature || TagSet.bPreset;
    const bool bDrawn = bTagGivesTemperature || TagSet.bEmissivity || TagSet.bAbsorptivity;
    if ((TagSet.OtherKeys.Num() > 0 || !bDrawn) && FirstTimeForActorTag(GStencilTagTold, Actor, ValueStr))
    {
        if (TagSet.OtherKeys.Num() > 0)
        {
            const FString Line = FString::Printf(
                TEXT("RS_Thermal: tag value '%s' on actor '%s': stencil mode cannot draw `%s` — it draws `temp`, `eps` and "
                     "`alpha` only; material mode draws the rest. Said once per actor and tag value."),
                *ValueStr, *Actor->GetName(), *FString::Join(TagSet.OtherKeys, TEXT(", ")));
            if (TagSet.bOtherKeysAct) { UE_LOG(LogRealisticSensors, Warning, TEXT("%s"), *Line); }
            else                      { UE_LOG(LogRealisticSensors, Log, TEXT("%s"), *Line); }
        }
        if (!bDrawn)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor: Could not parse RS_Thermal value '%s' on actor '%s' into a temperature, an emissivity or "
                     "an absorptivity: the actor is drawn as if it had no such tag. Expected a preset name (Concrete), "
                     "numbers (45.0,0.9) or keys (temp=45,eps=0.9)."),
                *ValueStr, *Actor->GetName());
        }
    }
    if (!bDrawn) { return false; }

    // The override is held by actor (RS ADR-0051): the stencil table gives it to every value the world says the actor
    // owns, each mesh's private number. A value the tag leaves out is the class's that value stands for, and on an
    // unlabelled mesh's private number the data asset's entry at that number (RefreshStencilTable).
    // Test: RealisticSensors.Labels.Numbers.OverrideFallbackIsTheActorsClass.
    // FIXME: the entry is recorded before the refusal below, so a sensor that is not started still records an override
    // entry when a dispatched RescanActor reaches it; with its own bAutoLabelOnInit false the entry is not cleared at
    // start.
    FThermalActorOverride& Override = ActorOverrides.FindOrAdd(FObjectKey(Actor));
    Override.bHasTemperature = bTagGivesTemperature;
    Override.Temperature = Resolved.FixedTemperature_C;
    Override.bFixed = Resolved.bFixedTemperature;
    Override.Emissivity = TagSet.bEmissivity ? Resolved.Emissivity : -1.0f;
    Override.SolarAbsorptivity = TagSet.bAbsorptivity ? Resolved.SolarAbsorptivity : -1.0f;
    bStencilTableStale = true;

    // Every mesh takes a private number from the world (RS ADR-0051, commit 5: also where its class number was
    // alone, which depended on start order and leaked the override to a later mesh of that class). The world writes it
    // and its tables say the mesh's class and the actor for it.
    USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    bool bAppliedAny = false;
    for (UMeshComponent* Mesh : MeshComponents)
    {
        if (!Mesh) { continue; }

        const uint8 ClassID = Subsystem->ClassOfMesh(Mesh);
        const uint8 EffectiveStencil = Subsystem->AcquirePrivateStencil(Mesh, this);
        if (EffectiveStencil == 0) { break; }   // the pool is dry (the world said so)

        // One allocation per mesh: a rescan that finds the mesh holding its number already lists it once.
        if (!StencilAllocations.ContainsByPredicate([Mesh](const FStencilAllocation& A) { return A.MeshComponent.Get() == Mesh; }))
        {
            FStencilAllocation Alloc;
            Alloc.MeshComponent = Mesh;
            Alloc.AllocatedStencilID = EffectiveStencil;
            Alloc.OriginalStencilID = ClassID;
            Alloc.ActorInternalName = Actor->GetName();
            // The name sensor_config.json `stencil_allocations[].actor_name` writes: the export
            // rule, as every output (RS ADR-0024). Read at allocation — and the allocation is
            // redone on every RescanActor (Stencil mode: release, then apply again), which
            // NotifyActorMutated (set_actor_tags) and Set RS Name trigger: so, unlike an instance
            // map's registration-time name, this follows a rename mid-session. After a tag edit
            // nobody tells the plugin about it is stale until the next session start re-reads it
            // (OnRecordingSessionStarted).
            // Test: RealisticSensors.ActorNames.ThermalStencilAllocationIsTheExportName.
            // The name is TAKEN here (and recorded when the config is written: AllocationName);
            // the file carries the value stored here (PopulateConfigMetadata).
            Alloc.ActorExportName = AllocationName(Actor);
            StencilAllocations.Add(Alloc);
        }

        bAppliedAny = true;

        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("ThermalSensor: '%s' stencil=%d (override: %s)"),
            *Actor->GetName(), EffectiveStencil, *ValueStr);
    }
    return bAppliedAny;
}

int32 UThermalSensor::ReleaseOrphanedActorMIDBindings()
{
    int32 NumSwept = 0;
    for (int32 i = ActorMIDBindings.Num() - 1; i >= 0; --i)
    {
        if (ActorMIDBindings[i].Actor.IsValid()) { continue; }

        // Copy what the removal needs BEFORE the entry goes.
        const FString          Label    = ActorMIDBindings[i].ActorName;
        const bool             bOwned   = ActorMIDBindings[i].bOwnsLevel;
        const FThermalLevelKey OwnedKey = ActorMIDBindings[i].OwnedLevelKey;

        ActorMIDBindings.RemoveAt(i);
        ++NumSwept;

        if (bOwned)
        {
            RemoveActorOverrideLevel(OwnedKey, *Label,
                TEXT("actor gone: streamed out or destroyed without notification"));
        }
    }

    // ADR-0027 2b: the same sweep, over the member MIDs. GONE only — this caller walks no meshes,
    // so it cannot tell "stopped resolving to that type" from "not looked at", and reading its own
    // silence as the former would delete every member level on every rescan. That half is the
    // post-walk sweep's (SweepMemberMIDs(true), at the end of the capture walk).
    const int32 NumMembersSwept = SweepMemberMIDs(/*bAfterFullWalk=*/false);

    if (NumSwept > 0 || NumMembersSwept > 0)
    {
        // Log, not Warning: a sublevel unloading is ordinary. The count matters because it
        // is the only place these bindings are ever accounted for.
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[material]: swept %d per-actor binding(s) and %d member MID(s) "
                 "whose actor is gone (streamed out, or destroyed without an OnActorRemoved)."),
            NumSwept, NumMembersSwept);
    }
    return NumSwept;
}

void UThermalSensor::RestampMemberIfMoved(const FThermalLevelKey& MemberKey, FThermalMemberMID& Entry, AActor& Owner)
{
    UWorld* World = GetWorld();
    UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys) { return; }
    const FThermalLevel* Live = ThermalSubsys->GetLevel(MemberKey);
    const FVector Here = Owner.GetActorLocation();
    // 1 m: under the scale anything in the environment field varies on, and far enough above
    // the jitter of a nominally static actor to keep a rock's cache entry for the whole run.
    constexpr double ProbeRestampToleranceSq = 100.0 * 100.0;
    const bool bNeedsRegister =
        !Live || !Live->bHasProbe
        || FVector::DistSquared(Live->EnvProbeLocation, Here) > ProbeRestampToleranceSq;
    if (bNeedsRegister)
    {
        const bool bRecreated = (Live == nullptr);
        RegisterLevelKey(MemberKey, Entry.Mat, Here);

        // WHO SEEDS IT is the registry's answer, not "did I just create it". RegisterLevel
        // arms the cold-start sentinel (LastThermalSeconds < 0) in TWO cases: a level it
        // created, and an existing UNPINNED level whose level-consumed material changed —
        // which is exactly what a pin-created member level looks like the moment this call
        // hands it its type's FMaterialThermal. Seeding only on re-create left that second
        // one armed and never fired: `Tick` advances levels only while the clock RUNS, every
        // stage pins its hour at rate 0, and the level would render the stale pinned number
        // for the rest of the run. A key created or re-seeded under a frozen clock must be
        // cold-started by whoever did it.
        const FThermalLevel* After = ThermalSubsys->GetLevel(MemberKey);
        // NOT a level that is holding a non-finite value (the non-finite hold's latches): a held
        // seed KEEPS the cold-start sentinel on purpose, so it is retried at the next advance. Taken
        // as "armed" here it logged a false "cold-started at its equilibrium" and ran a world-wide
        // RequestColdStart on every probe move over 1 m, all to be held again (review fix,
        // 2026-11-01). Test: RealisticSensors.Thermal.SolarShape.HeldMemberNotReseededOnMove.
        // The DEEP latch counts only for a level whose surface reads its ground: a no-ground level's
        // held ground holds nothing it renders, and its surface seeds. A material change clears both
        // latches (RegisterLevel: a new episode), so a stale latch cannot swallow the seed it is owed.
        const bool bHoldingNonFinite = After
            && (After->bHoldingNonFinite
                || (After->bDeepHoldingNonFinite && RS::Thermal::HasGroundTerm(After->Mat.GroundThermalInertia_tiu)));
        if (After && After->LastThermalSeconds < 0.0 && !bHoldingNonFinite)
        {
            // LOUD for the re-create, because the number the actor renders after it is NOT
            // its history: the level comes back at its equilibrium for the current hour and
            // everything it had integrated is gone. Silent, that is a level which "just looks
            // a bit different" between two frames of the same run. The re-seed of a
            // pin-created level is ordinary adoption, so it goes at Log.
            if (bRecreated)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("ThermalSensor[material]: MEMBER level (scope=%d name=%s class_id=%d "
                         "actor=%s) had gone while its MID was still live — another "
                         "material-mode sensor's sweep removed it — so it is re-created COLD "
                         "at its equilibrium and its accumulated history is lost. "
                         "Ref: ADR-0027 2b."),
                    (int32)MemberKey.Scope, *MemberKey.Name.ToString(), (int32)MemberKey.ClassId,
                    *MemberKey.Actor.ToString());
            }
            else
            {
                UE_LOG(LogRealisticSensors, Log,
                    TEXT("ThermalSensor[material]: MEMBER level (scope=%d name=%s class_id=%d "
                         "actor=%s) took its type's material and probe (it had a client's pin "
                         "and nothing else) — cold-started at its equilibrium. "
                         "Ref: ADR-0027 2b."),
                    (int32)MemberKey.Scope, *MemberKey.Name.ToString(), (int32)MemberKey.ClassId,
                    *MemberKey.Actor.ToString());
            }
            // Seeded — and its MID re-pushed — through the SAME deferral the mint below uses,
            // because a level created mid-walk cannot be seeded during it.
            ThermalSubsys->RequestColdStart();
            if (ColdStartScopesHeld > 0)
            {
                MIDsMintedDuringWalk.Emplace(Entry.MID, MemberKey);
            }
        }
    }
}

void UThermalSensor::FollowBranchMembers()
{
    // Material mode re-stamps a moved member's probe at every capture, through its swap walk (EnsureMemberMID); branch
    // mode walks only on a change, and a move is none (the rows do not change), so it follows its members here.
    for (TPair<FThermalLevelKey, FThermalMemberMID>& Pair : MemberMIDs)
    {
        if (AActor* Owner = Pair.Value.Actor.Get()) { RestampMemberIfMoved(Pair.Key, Pair.Value, *Owner); }
    }
}

UMaterialInstanceDynamic* UThermalSensor::EnsureMemberMID(const FThermalPooledSlot& Pooled,
                                                          AActor* Owner,
                                                          UMaterialInstanceDynamic* PooledMID,
                                                          const FVector& SunDirToward,
                                                          bool bActorBound,
                                                          FThermalLevelKey* OutMemberKey)
{
    // Ref: ADR-0027 2b. THE mint site — the capture swap loop is the only place that knows which
    // actor renders through which pooled MID (the per-actor bind path mints ActorOverride keys
    // only), so it is also the only place that can say "this actor is a measurable member".
    if (!Pooled.bPooled || !Owner || !PooledMID) { return nullptr; }

    // A member key must NEVER coexist with an ActorOverride key on the same actor: the bind path
    // wins. Such an actor already has its own per-actor MID and its own level (or its component's
    // bulk), and a second level for the same surface is the double-temperature H8b removed. Its
    // slots can still resolve to a library TYPE through rungs 2/3 — that is S13's multi-material
    // body — and they keep the pooled MID, exactly as before 2b.
    if (bActorBound) { return nullptr; }

    UWorld* World = GetWorld();
    UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys || !Config.ThermalPassMaterial) { return nullptr; }

    const FThermalLevelKey MemberKey = RS::Thermal::MakeMemberKey(Pooled.Key, Owner);
    // Render set: tell the caller WHICH member this slot resolved to, so the walk can count components
    // per member. Reported as soon as the key exists — every `return` below this line either
    // hands back a member MID for this key or refuses, and the caller only counts on a non-null
    // return, so an early refusal cannot inflate the tally.
    if (OutMemberKey) { *OutMemberKey = MemberKey; }
    if (FThermalMemberMID* Existing = MemberMIDs.Find(MemberKey))
    {
        // ONE MID per (actor, type): an actor with two slots of the same type shares this one, and
        // marking it here is what tells the post-walk sweep the actor still resolves to this key.
        Existing->bSeenThisWalk = true;

        // The MID surviving does NOT mean its LEVEL survived, and the level is what it renders.
        // How it can be gone, or wrong, under a live MID — both ordinary, neither an error:
        //   * ANOTHER material-mode sensor swept it. That is the ONLY way the level goes while
        //     this entry lives: every removal THIS sensor makes takes the MemberMIDs entry with
        //     the level (SweepMemberMIDs and RemoveMemberLevelsForActor both RemoveCurrent), so
        //     it could never find itself here. MemberMIDs is per sensor and the level registry is
        //     the world's, so sensor B completing a walk that did not resolve this actor — a
        //     different MaterialLibrary or palette, so the actor resolves to a different key
        //     there — removes the level A is still rendering from. A's Find hit above would then
        //     push BaseT_C from a key that no longer exists, and ResolveLevelT_C falls back to
        //     air: the actor silently renders ambient.
        //   * It exists but carries NO PROBE and a default FMaterialThermal, because a CLIENT
        //     created it with `pin_thermal_level` (PinLevel → GetOrCreateLevel) and nothing has
        //     registered it since. Such a level solves the wrong physics the moment it is
        //     released, which is why `bHasProbe` is part of the test and not just the distance.
        // Re-registering is also how a MOVED member's probe follows it: a level's probe is stamped
        // at mint, so a vehicle that drove a kilometre would keep sampling the weather, air and
        // sky openness of its SPAWN point for the rest of the run (zone-aware env fields make that
        // a real difference, not a rounding one). Re-stamped only past a threshold because
        // RegisterLevel drops the key's LevelShapeCache entry, and doing that every capture would
        // cost every member an O(actors) name lookup and a re-measure per frame for nothing.
        //
        // DEBT(perf/accuracy): a member that moves more than the threshold EVERY capture — any
        // driving vehicle — drops its shape-cache entry every capture and pays that O(actors)
        // lookup plus a re-measure per frame. And the drop is also papering over a gap: the
        // cache's signature is the SUN alone (ThermalWorldSubsystem.cpp, ComputeLevelSolarShapeFactor),
        // so a member that ROTATES IN PLACE — turning, not travelling — moves no further than the
        // threshold, keeps its entry, and keeps a stale level `m` while the MID's PatternMean is
        // recomputed live in PushMemberMIDScalars: the two halves of ADR-0026 §2 come apart for as
        // long as the sun holds still. The proper version is to put the actor's ROTATION in the
        // cache signature and give the registry a probe-only update that does not drop the entry;
        // then neither case needs a re-registration. Pay it when a moving object's absolute
        // matters — M1's vehicles are the first that could.
        Existing->Mat = Pooled.Mat;
        RestampMemberIfMoved(MemberKey, *Existing, *Owner);
        return Existing->MID;
    }

    // MEASURABLE or nothing. The table behind this is cached per actor on its component set,
    // rotation and scale, and the capture's per-actor push asks for the same number a few lines
    // later — so this is a cache lookup after the first call, not a second measurement.
    bool bMeasured = false;
    ThermalSubsys->ComputeActorSunPatternMean(Owner, SunDirToward, &bMeasured);
    if (!bMeasured)
    {
        // Skeletal, or no baked sun table (ADR-0038). It keeps the POOLED MID and the pooled key's FLAT
        // level — decision 2's fallback rule, unchanged by 2b, and the stated asymmetry S13 rides.
        return nullptr;
    }

    // A per-actor INSTANCE of the same material: cloned from the pooled MID rather than rebuilt
    // from `Pooled.Mat`, so every parameter the pool was created with — eps, alpha, the
    // MaterialTypeId stamp, KGain/DMin, the micro-variation gains — is carried across by
    // construction and cannot drift from a second reading of the palette/library entry.
    UMaterialInstanceDynamic* MID =
        UMaterialInstanceDynamic::Create(Config.ThermalPassMaterial, this);
    if (!MID) { return nullptr; }
    MID->CopyParameterOverrides(PooledMID);

    // The TYPE's material bundle (so the member's physics IS its type's), probed AT THE ACTOR
    // (so it takes its own weather / air, as an ActorOverride level does — the pooled key probes
    // at the sensor).
    //
    // DEBT(accuracy): `m` is the WHOLE ACTOR's area-weighted mean incidence, and an actor spanning
    // two material types gets one member key per type — each of them shaped by the whole surface,
    // not by the slots that actually render through it. (Carried over from the class-mean version,
    // where the same actor weighted both class means with its whole area.) The per-slot area split
    // is not measurable from the per-actor normal table, which is built per component and knows
    // nothing about material slots; the proper version is a per-slot normal table. Stated rather
    // than approximated — S13's multi-material body is the case that would move.
    //
    // NOTE: a member level's history starts HERE, at the first capture that resolves the actor,
    // while every pooled key's starts at sensor init. Both cold-start at their own equilibrium, so
    // on a FROZEN clock (rate 0 — every stage pins its hour) the two are indistinguishable: no
    // thermal time passes between init and the first capture, and the seed is path-free. With the
    // clock RUNNING they are not: the pooled keys will have integrated the interval and the member
    // will not, so a member's first frame is its equilibrium while its pool's is its history.
    RegisterLevelKey(MemberKey, Pooled.Mat, Owner->GetActorLocation());

    FThermalMemberMID Entry;
    Entry.MID            = MID;
    Entry.Actor          = Owner;
    Entry.Mat            = Pooled.Mat;
    Entry.bSeenThisWalk  = true;
    MemberMIDs.Add(MemberKey, Entry);

    // Same rule as GetOrCreateInlineMID's mint: inside a walk the seed is OWED, not taken, and the
    // scalar push is replayed after it (FlushMIDsMintedDuringWalk). Seeding here would seed every
    // other un-seeded key in the registry at this moment too — a cold start is world-wide.
    ThermalSubsys->RequestColdStart();
    if (ColdStartScopesHeld > 0)
    {
        MIDsMintedDuringWalk.Emplace(MID, MemberKey);
    }
    else
    {
        const float AtmFac = ThermalSubsys->GetSolarAtmosphericFactor();
        PushMemberMIDScalars(MemberKey, Entry, AtmFac, SunDirToward,
                             !SunDirToward.IsNearlyZero());
    }

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("ThermalSensor[material]: minted a MEMBER level for '%s' of %s key (scope=%d "
             "name=%s class_id=%d) — its geometry is measurable, so it owns its own level instead "
             "of reading the pool's. Ref: ADR-0027 2b."),
        *MemberKey.Actor.ToString(),
        (Pooled.Key.Scope == EThermalLevelScope::Class) ? TEXT("class") : TEXT("type"),
        (int32)Pooled.Key.Scope, *Pooled.Key.Name.ToString(), (int32)Pooled.Key.ClassId);
    return MID;
}

void UThermalSensor::PushMemberMIDScalars(const FThermalLevelKey& Key,
                                          const FThermalMemberMID& Entry,
                                          float AtmFac, const FVector& SunDirToward,
                                          bool bHaveSun, TMap<const AActor*, float>* PatternMeanMemo)
{
    UMaterialInstanceDynamic* MID = Entry.MID;
    AActor* Actor = Entry.Actor.Get();
    if (!MID || !Actor) { return; }

    UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;

    // AT THE ACTOR, like a bound per-actor MID and unlike the pools (which take the sensor's
    // environment): the member level's own probe is the actor's location, and the render has to
    // be about the same environment the level was solved in.
    const FThermalEnvironment Env = ResolveThermalEnvironmentAt(Actor->GetActorLocation());
    float Dilution = 1.0f;
    SetPassScalar(MID, TEXT("BaseT_C"), ResolveLevelT_C(Key, Env.AirTemperature_C, &Dilution));
    // The ATMOSPHERIC half, for the reason stated in full at PushPerActorEnvironmentToMIDs: the
    // pattern's own `sat(N·Sun)` is the shape half per pixel (ADR-0027 decision 1), so a gain of
    // sin^k would count sin(elev) twice. For a MEMBER MID the identity is at its sharpest —
    // `PatternMean` below is this actor's own `m` and its level was solved with the same `m`, so
    // the shaded end of this mesh is exactly its own `T − DeltaSolar_C · dilution`.
    // No SunVis factor: a member key is a LEVEL, and levels resolve SunVis = 1 (contract §3).
    // The DILUTION is the level's own `W_env/H` (ADR-0029 decision 3), read from the same
    // lookup as `BaseT_C` above: a member of a `Vegetation` type inherits the pooled material,
    // so its level carries the same air coupling and the same shrunken solar rise.
    SetPassScalar(MID, TEXT("SolarGain_C"), Env.SolarSurfaceGain_C * AtmFac * Dilution);
    SetPassScalar(MID, TEXT("SkyOpenness"),
        FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f));

    // THE point of 2b: this MID's pattern is zero-mean about THIS ACTOR's level, because both
    // halves use the actor's own measured mean. The pooled MID and the pooled level both use the
    // flat sheet's `m` (SharedSetPatternMean) — neither is this actor's any more.
    // With no directional source the mean is undefined and 0.25 is a placeholder that cannot be
    // read: SunVis is 0 at night, so the shader's whole pattern term is 0.
    float M = RS::Thermal::IsotropicPatternMean;
    if (ThermalSubsys && bHaveSun)
    {
        if (const float* Memo = PatternMeanMemo ? PatternMeanMemo->Find(Actor) : nullptr)
        {
            M = *Memo;
        }
        else
        {
            M = ThermalSubsys->ComputeActorSunPatternMean(Actor, SunDirToward);
            if (PatternMeanMemo) { PatternMeanMemo->Add(Actor, M); }
        }
    }
    SetPassScalar(MID, TEXT("PatternMean"), M);
}

int32 UThermalSensor::SweepMemberMIDs(bool bAfterFullWalk)
{
    // HIDDEN IS NOT GONE. The swap loop skips a mesh component that is not visible, so an actor
    // hidden between two captures is never marked seen and reads here as "stopped resolving to
    // that class/type" — and the sweep would take its level, and with it everything that level
    // had integrated. Hiding an object says nothing about what it is made of or how warm it is;
    // unhiding it would then re-mint the key and cold-start it at equilibrium, silently replacing
    // its history with a number that merely looks plausible. So a member that is still
    // PRESENT but wholly invisible counts as seen.
    //
    // The cost is bounded and stated: an actor hidden and retagged in the same interval keeps a
    // stale member level until it is shown again (the next complete walk then resolves it to its
    // new key and sweeps the old one). Wholly invisible, deliberately — an actor with one visible
    // mesh and one hidden one IS walked, so a member key minted from the hidden slot alone is
    // still swept; that half needs per-slot bookkeeping this map does not have.
    auto IsPresentButHidden = [](const AActor* A)
    {
        if (!A) { return false; }
        TInlineComponentArray<UMeshComponent*> Meshes(A);
        bool bAnyMesh = false;
        for (const UMeshComponent* M : Meshes)
        {
            if (!M) { continue; }
            bAnyMesh = true;
            if (M->IsVisible()) { return false; }   // the swap loop's own predicate
        }
        return bAnyMesh;
    };

    // RS ADR-0036: while a world session owns landscape grass, a LANDSCAPE's member levels are kept
    // when no component resolves them. Its grass components come and go with the sensor poses by
    // design, and the level is minted once, on the world's first owned capture (the control's
    // member seed); sweeping it would re-create it cold at whichever capture next sees grass — a
    // moment set by the route ORDER (0.031 K on the demo route's f29 before this).
    const USensorWorldSubsystem* SensorWS = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const bool bGrassOwned = SensorWS && SensorWS->IsLandscapeGrassOwned();
    auto IsOwnedGrassLandscape = [bGrassOwned](const AActor* A)
    {
        return bGrassOwned && A && A->IsA<ALandscapeProxy>();
    };

    int32 NumSwept = 0;
    for (auto It = MemberMIDs.CreateIterator(); It; ++It)
    {
        const bool bGone    = !It.Value().Actor.IsValid();
        const bool bStopped = bAfterFullWalk && !It.Value().bSeenThisWalk
                              && !IsPresentButHidden(It.Value().Actor.Get())
                              && !IsOwnedGrassLandscape(It.Value().Actor.Get());
        if (!bGone && !bStopped)
        {
            // Armed again for the next walk. Only a COMPLETE walk clears it — the orphan sweep
            // (Rescan) walks no meshes, so it must not read its own silence as "stopped".
            if (bAfterFullWalk) { It.Value().bSeenThisWalk = false; }
            continue;
        }

        RemoveMemberLevel(It.Key(), bGone
            ? TEXT("its actor is gone: destroyed, or streamed out")
            : TEXT("its actor no longer renders through that class/type"));
        It.RemoveCurrent();
        ++NumSwept;
    }
    return NumSwept;
}

int32 UThermalSensor::RemoveMemberLevelsForActor(const AActor* Actor, const TCHAR* Reason)
{
    if (!Actor) { return 0; }

    // By POINTER, for the same reason the binding release compares by pointer (H9b): two sublevels
    // may hold actors of the same name, and they are two actors with two surfaces. An actor with
    // slots of two types has one entry per type and loses both.
    int32 NumRemoved = 0;
    for (auto It = MemberMIDs.CreateIterator(); It; ++It)
    {
        if (It.Value().Actor.Get() != Actor) { continue; }
        RemoveMemberLevel(It.Key(), Reason);   // a PINNED level still outranks this
        It.RemoveCurrent();
        ++NumRemoved;
    }
    return NumRemoved;
}

void UThermalSensor::RemoveMemberLevel(const FThermalLevelKey& Key, const TCHAR* Reason) const
{
    UWorld* World = GetWorld();
    UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!ThermalSubsys) { return; }

    const FThermalLevel* Existing = ThermalSubsys->GetLevel(Key);
    if (!Existing) { return; }

    // NEVER REMOVED PINNED (ADR-0027 2b lifetime, the ActorOverride rule): a pin is declared state
    // and outranks a sweep. The MID goes either way — the level stays addressable and a later walk
    // that re-mints the member finds it still holding its pin.
    if (Existing->bPinned)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material]: MEMBER level (scope=%d name=%s class_id=%d actor=%s) "
                 "would have been removed (%s) but is PINNED at %.2f°C — the pin outranks the "
                 "sweep and the level stays. Ref: ADR-0027 2b."),
            (int32)Key.Scope, *Key.Name.ToString(), (int32)Key.ClassId, *Key.Actor.ToString(),
            Reason, Existing->PinnedT_C);
        return;
    }

    const float LastT_C = Existing->T_C;
    ThermalSubsys->RemoveLevel(Key);
    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[material]: removed the MEMBER level (scope=%d name=%s class_id=%d "
             "actor=%s) at %.2f°C — %s."),
        (int32)Key.Scope, *Key.Name.ToString(), (int32)Key.ClassId, *Key.Actor.ToString(),
        LastT_C, Reason);
}

bool UThermalSensor::ReconcileActorMIDBinding(AActor* Actor)
{
    if (!Actor) { return false; }

    // Reconciliation: release any prior MID, then rebuild from current tags. THE only
    // legal way to bind an actor in material mode (H9) — see the header for what calling
    // Apply without this did to a full rescan.
    const bool bReleased = ReleaseActorMIDBinding(Actor);
    const EThermalBindOutcome Outcome = ApplyMaterialModeBindingToActor(Actor);

    // H8e — the ActorOverride level goes ONLY here, and only on this exact pair: a
    // binding WAS released and the re-apply replaced it with nothing. That is
    // ownership released to NOBODY (the client removed the RS_Thermal= tag; or an
    // RS_ThermalTex= path stopped loading on an actor with no component and no tag,
    // H8c's declared consequence), and it leaves a level AdvanceLevels keeps solving
    // and get_levels() keeps reporting while the actor renders through the
    // StencilClass / Ambient fallback.
    //
    // `bReleased` is the whole point. Without it the removal sat inside Apply, where
    // "no tag and no component" is also what every never-bound actor looks like — so
    // a full Rescan(), or a deferred rescan after an unrelated spawn, deleted a level
    // pinned AHEAD of the tag that would have adopted it. A pin is client-declared
    // state; only an event that actually took something away may remove it.
    // The OWNERSHIP FLIP (a component or a texture takes over) is removed inside
    // Apply instead, on its !bOwnsLevel branch: there a binding WAS applied, so it
    // cannot be seen from here.
    //
    // H9 narrowed the second half from `!bApplied` to the OWNERSHIP answer: a bind that
    // merely FAILED (no ThermalPassMaterial, a null MID) took nothing away, and deleting
    // a level — a client's pin included — on a material-instancing failure is the same
    // class of mistake H8e fixed, reached by a different door.
    if (bReleased && Outcome == EThermalBindOutcome::NothingBinds)
    {
        RemoveActorOverrideLevel(Actor,
            TEXT("nothing binds it any more — neither a tag nor a component, so it "
                 "renders through the StencilClass / Ambient fallback"));
    }

    return Outcome == EThermalBindOutcome::Bound;
}

void UThermalSensor::Rescan()
{
    UWorld* World = GetWorld();
    if (!World) { return; }

    const bool bMaterial = RS::Thermal::UsesPassInstances(Config.SourceMode);
    ForgetMaterialClasses(nullptr);   // a rescan reads every class again
    MarkBranchRowsDirty(TEXT("a rescan"));   // branch mode: the rows are resolved again at the next capture

    // H9b — the bindings the per-actor loop below can never reach. A binding is released
    // by RescanActor (a retag) or by OnActorRemoved (an explicit Destroy, dispatched off
    // the actor's OnDestroyed delegate). Level STREAMING fires NEITHER: unloading a
    // sublevel does not raise OnDestroyed, and the actors are gone from TActorIterator, so
    // the binding, its MID, its transient HeatSrcTex and its ActorOverride level survived
    // the actor indefinitely — the level still solved by AdvanceLevels and still reported
    // by get_levels(). A rescan is the one moment the sensor re-reads the world, so it is
    // where they go.
    if (bMaterial) { ReleaseOrphanedActorMIDBindings(); }

    // Stencil-mode allocations only run when ThermalTagPrefix is configured.
    // Material mode skips stencil allocation entirely — per-pixel ε/T comes
    // from the material pass, not the stencil LUT. The private numbers are the world's (RS ADR-0051).

    int32 StencilOverrideCount = 0;
    int32 MaterialBindingCount = 0;
    if (!bMaterial)
    {
        // Every override is read again below from the tags as they are now: one whose tag went, or no longer parses,
        // is gone (and its private numbers with it, after the loop).
        ActorOverrides.Reset();
        bStencilTableStale = true;
    }
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        if (bMaterial)
        {
            // H9: the SAME per-actor reconciliation RescanActor takes — release, apply,
            // and the H8e level rule. Calling Apply straight from here appended a second
            // binding for every already-bound actor on every rescan_world, and could
            // never notice a tag removed by a route that does not go through
            // rescan_actor (an editor edit, a Tags.Remove in code).
            if (ReconcileActorMIDBinding(*It)) { MaterialBindingCount++; }
        }
        else if (!Config.ThermalTagPrefix.IsEmpty())
        {
            if (ApplyThermalOverrideToActor(*It))
            {
                StencilOverrideCount++;
            }
        }
    }

    if (!bMaterial)
    {
        // A private number is held only while an override is held (RS ADR-0051): an actor the loop above gave no
        // override (its tag went, or was edited to one the apply refuses, without RS being told) gives its numbers back
        // through the world, as RescanActor does. Kept, an unlabelled mesh showed its number and read class 0's values,
        // not NaN, and its stencil_allocations entry stayed. An actor still overridden is never released, so it keeps
        // its numbers and its place in the list.
        // Test: RealisticSensors.Labels.Numbers.ThermalRescanReleasesAnUntoldOverride.
        TArray<AActor*> NoOverride;
        for (const FStencilAllocation& Alloc : StencilAllocations)
        {
            const UMeshComponent* Mesh = Alloc.MeshComponent.Get();
            AActor* Holder = Mesh ? Mesh->GetOwner() : nullptr;
            if (!Holder || NoOverride.Contains(Holder) || ActorOverrides.Contains(FObjectKey(Holder))) { continue; }
            NoOverride.Add(Holder);
        }
        for (AActor* Holder : NoOverride) { ReleaseActorAllocations(Holder); }
    }

    if (bMaterial)
    {
        if (MaterialBindingCount > 0)
        {
            // NOTE: since H9 this counts bindings that EXIST after the rescan, not
            // appends — one per actor the reconciliation left bound, because a duplicate
            // is now impossible (the checkf at the append). Before H9 the same number was
            // printed while ActorMIDBindings grew by it on every call.
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[material]: Bound %d per-actor MIDs"),
                MaterialBindingCount);
        }
    }
    else if (StencilOverrideCount > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor: Applied %d per-actor thermal overrides (%d stencil IDs allocated)"),
            StencilOverrideCount, StencilAllocations.Num());
    }

    // ADR-0027 2b: a rescan no longer REPORTS anything about which key owns which surface — there
    // is no membership map to feed, and a member key is minted by the capture swap loop, the only
    // site that knows which actor renders through which pooled MID. What a rescan still does for
    // member levels it did a hundred lines above: ReleaseOrphanedActorMIDBindings sweeps the
    // member MIDs whose ACTOR is gone, alongside the per-actor bindings (H9).
}

void UThermalSensor::RescanActor(AActor* Actor)
{
    if (!Actor) { return; }

    if (RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        NoteBranchActorChanged(Actor);   // branch mode: the actor's rows are resolved again at the next capture
        // A tag edit reaches the kept classes here (and through the world's generation for a sensor not told).
        RefreshMaterialClasses();
        ForgetMaterialClasses(Actor);
        // One actor, the shared reconciliation (H9). Rescan() walks every actor through
        // the same call, so "what a rescan does to an actor" has exactly one spelling.
        ReconcileActorMIDBinding(Actor);
        return;
    }

    if (Config.ThermalTagPrefix.IsEmpty()) { return; }

    // Stencil mode: release any prior stencil allocations for this actor,
    // then re-apply if the actor currently has a tag (the world hands out the numbers: no world walk).
    ReleaseActorAllocations(Actor);
    ApplyThermalOverrideToActor(Actor);
}

void UThermalSensor::OnActorRemoved(AActor* Actor)
{
    // The actor is GONE, so its level can never be addressed again. One of the THREE
    // places a level is removed (contract section 5), and the only unconditional one —
    // the other two are ApplyMaterialModeBindingToActor's !bOwnsLevel branch (the
    // ownership FLIP) and ReconcileActorMIDBinding's released-and-not-replaced pair (H8e). A rescan's
    // release on its own does NOT come here; see ReleaseActorMIDBinding.
    NoteBranchActorChanged(Actor);   // branch mode: its rows are resolved again at the next capture
    if (Actor)
    {
        ForgetMaterialClasses(Actor);   // its meshes' kept classes go with it

        if (UWorld* World = GetWorld())
        {
            if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
            {
                ThermalSubsys->RemoveLevel(RS::Thermal::MakeActorOverrideKey(Actor));
            }
        }
    }
    ReleaseActorAllocations(Actor);
    ReleaseActorMIDBinding(Actor);
}

// ============================================================================
// Material-Mode Dual-Pass Capture (M3.10)
// ============================================================================

void UThermalSensor::TakeVertexMotionSetting()
{
    // NOTE: the owner's decision, "for the whole recording": the setting acts as it stands at the sensor's
    // initialization and holds until it shuts down, so every frame of a recording was drawn the same way and the
    // recorded sensor_config.json (written from bVertexMotionHeld) says how. A change on a live sensor waits for the
    // next initialization (WarnOnLiveVertexMotionChange). Test: RealisticSensors.VertexMotionHold.ThermalSensorSetting.
    UWorld* World = GetWorld();
    UVertexMotionHoldSubsystem* Hold = World ? World->GetSubsystem<UVertexMotionHoldSubsystem>() : nullptr;
    bLastSeenVertexMotionSetting = Config.bDisableWorldPositionOffset;
    bVertexMotionHeld = Config.bDisableWorldPositionOffset && Hold;
    if (Config.bDisableWorldPositionOffset && !Hold)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[%s.%s]: Config.bDisableWorldPositionOffset is on, but %s holds no vertex movement (only "
                 "a game or play-in-editor world does): the world keeps its movement (ADR-0055)"),
            *GetNameSafe(GetOwner()), *GetName(), *GetNameSafe(World));
    }
    if (!Hold)
    {
        return;
    }
    if (bVertexMotionHeld)
    {
        Hold->Acquire(this);
    }
    else
    {
        Hold->Release(this);
    }
}

void UThermalSensor::GiveUpVertexMotionSetting()
{
    bVertexMotionHeld = false;
    UWorld* World = GetWorld();
    if (UVertexMotionHoldSubsystem* Hold = World ? World->GetSubsystem<UVertexMotionHoldSubsystem>() : nullptr)
    {
        Hold->Release(this);
    }
}

void UThermalSensor::WarnOnLiveVertexMotionChange()
{
    if (Config.bDisableWorldPositionOffset == bLastSeenVertexMotionSetting)
    {
        return;
    }
    bLastSeenVertexMotionSetting = Config.bDisableWorldPositionOffset;
    if (Config.bDisableWorldPositionOffset != bVertexMotionHeld)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[%s.%s]: Config.bDisableWorldPositionOffset changed to %s on a started sensor: no effect "
                 "until the sensor is initialized again (it holds for the whole recording); the world's vertex movement "
                 "stays %s for this sensor, and its sensor_config.json says so (ADR-0055)"),
            *GetNameSafe(GetOwner()), *GetName(), Config.bDisableWorldPositionOffset ? TEXT("true") : TEXT("false"),
            bVertexMotionHeld ? TEXT("held off") : TEXT("on"));
    }
    else
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[%s.%s]: Config.bDisableWorldPositionOffset is back to %s, the value in force (ADR-0055)"),
            *GetNameSafe(GetOwner()), *GetName(), Config.bDisableWorldPositionOffset ? TEXT("true") : TEXT("false"));
    }
}

bool UThermalSensor::PerformCapture(const FSensorTimingInfo& TimingInfo)
{
    ApplyBranchLaunchSwitch();   // a source mode set to material on a started sensor (configure_sensor)
    WarnOnLiveVertexMotionChange();
    StageClock.Reset();
    const UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (ThermalSubsys) { ThermalSubsys->ConsumePatternMeanCost(); }   // the solve's own calls are not this capture's
    const double Start = FPlatformTime::Seconds();
    const bool bCaptured = Super::PerformCapture(TimingInfo);
    const double TotalMs = (FPlatformTime::Seconds() - Start) * 1000.0;
    StageClock.Add(RS::Thermal::EStage::ReadbackFlush, LastReadbackFlushMs);
    if (ThermalSubsys)
    {
        const UThermalWorldSubsystem::FPatternMeanCost PM = ThermalSubsys->ConsumePatternMeanCost();
        StageClock.PatternMeanMs       = PM.WallMs;
        StageClock.PatternMeanCalls    = PM.Calls;
        StageClock.PatternMeanRebuilds = PM.Rebuilds;
    }

    // NOTE: the report, when asked for. One line per capture so a run's log can be
    // parsed into per-stage p50/p99; `other` is the capture's time no stage claims (the base's
    // rendezvous bookkeeping, the capture-state save/restore, ...).
    if (CVarThermalStageTiming.GetValueOnGameThread() > 0)
    {
        double Claimed = 0.0;
        FString Stages;
        for (int32 i = 0; i < static_cast<int32>(RS::Thermal::EStage::Num); ++i)
        {
            const RS::Thermal::EStage Stage = static_cast<RS::Thermal::EStage>(i);
            const double Ms = StageClock.Get(Stage);
            Claimed += Ms;   // the Gpu* drains (mode 2) run inside the capture, so they are claimed too
            Stages += FString::Printf(TEXT(" %s=%.3f"), RS::Thermal::StageName(Stage), Ms);
        }
        TSet<const AActor*> MemberActors;
        for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : MemberMIDs)
        {
            MemberActors.Add(P.Value.Actor.Get());
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalStageTiming: sensor=%s frame=%lld mode=%s total=%.3f other=%.3f exported=%d walked=%d ")
            TEXT("swapped=%d setmat=%d members=%d member_actors=%d pm_ms=%.3f pm_calls=%d pm_rebuilds=%d%s"),
            *GetSensorName(), TimingInfo.FrameNumber,
            Config.SourceMode == EThermalSourceMode::Material ? TEXT("material")
                : Config.SourceMode == EThermalSourceMode::Branch ? TEXT("branch") : TEXT("stencil"),
            TotalMs, TotalMs - Claimed, StageClock.ExportedFrames, StageClock.WalkedMeshes,
            StageClock.SwappedMeshes, StageClock.SetMaterials, MemberMIDs.Num(), MemberActors.Num(),
            StageClock.PatternMeanMs, StageClock.PatternMeanCalls, StageClock.PatternMeanRebuilds, *Stages);
    }
    return bCaptured;
}

void UThermalSensor::DrainGpuIntoStage(RS::Thermal::EStage Stage, bool bSendEndOfFrameUpdatesFirst)
{
    if (CVarThermalStageTiming.GetValueOnGameThread() < 2)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_DrainGpu);
    const double Start = FPlatformTime::Seconds();
    // The render-state recreation a SetMaterial marks is otherwise flushed inside the next
    // CaptureScene (swap-in) or at the frame's end (swap-out); flushing it here isolates its cost.
    if (bSendEndOfFrameUpdatesFirst)
    {
        if (UWorld* World = GetWorld()) { World->SendAllEndOfFrameUpdates(); }
    }
    ENQUEUE_RENDER_COMMAND(RSThermalStageTimingDrain)([](FRHICommandListImmediate& RHICmdList)
    {
        RHICmdList.SubmitAndBlockUntilGPUIdle();
    });
    FlushRenderingCommands();
    StageClock.Add(Stage, (FPlatformTime::Seconds() - Start) * 1000.0);
}

void UThermalSensor::RenderSunShadowDepthMap(UThermalWorldSubsystem& ThermalSubsys, const bool bDepthOnlyShowFlags)
{
    if (!bDepthOnlyShowFlags)
    {
        ThermalSubsys.RenderSunShadowDepthForView(this, Config.ThermalSceneMPC);
        return;
    }
    ThermalSubsys.RenderSunShadowDepthForView(this, Config.ThermalSceneMPC, [](FEngineShowFlags& Flags)
    {
        SetThermalPassShowFlags(Flags);
        Flags.SetTranslucency(false);
    });
}

bool UThermalSensor::PushTrueDepthParams(bool bCheckOn) const
{
    UWorld* World = GetWorld();
    UMaterialParameterCollectionInstance* MPCI =
        (World && Config.ThermalSceneMPC) ? World->GetParameterCollectionInstance(Config.ThermalSceneMPC) : nullptr;
    return MPCI && MPCI->SetVectorParameterValue(TEXT("TrueDepth_Params"),
        FLinearColor(bCheckOn ? 1.0f : 0.0f, CVarThermalTrueDepthAbsTolCm.GetValueOnGameThread(),
                     CVarThermalTrueDepthRelTol.GetValueOnGameThread(), DepthShiftAllowanceCm()));
}

float UThermalSensor::DepthShiftAllowanceCm()
{
    // Below 0 counts as 0: a negative allowance would make a depth-shifting slot stricter than every other slot. So does
    // a NaN, which in the material would fail the far-side comparison and so pass every farther picture.
    const float Value = CVarThermalTrueDepthDepthShiftAllowanceCm.GetValueOnGameThread();
    return Value > 0.0f ? Value : 0.0f;
}

bool UThermalSensor::RenderTrueDepthPicture(const FSensorTimingInfo& TimingInfo)
{
    // ADR-0055. The pass material drops a pixel where |its depth - the distance picture| > max(AbsTol, RelTol * its
    // depth): pushed far away by Pixel Depth Offset, writing the background value, so what is really behind it shows.
    // NOTE: not an opacity mask. A mask on M_ThermalPass had no effect in three rounds of a throw-away prototype,
    // cause not found; the depth push did. The material is opaque and two-sided (its node TrueDepthFail).
    // A depth-shifting slot (DepthShiftTwinOf) passes while the distance picture lies farther than its pixel by up to
    // the tolerance plus the allowance (TrueDepth_Params.w); with the allowance 0 it is checked as every other slot.
    const bool bSwitchOn = CVarThermalTrueDepth.GetValueOnGameThread() != 0;
    const float AbsTolCm = CVarThermalTrueDepthAbsTolCm.GetValueOnGameThread();
    const float RelTol   = CVarThermalTrueDepthRelTol.GetValueOnGameThread();
    const float AllowanceCm = DepthShiftAllowanceCm();
    const bool bRender = bSwitchOn && TrueDepthRT;

    // The switch reaches the material through the world's collection, so it is this sensor's value for its own passes:
    // each sensor writes it before its renders, and a world's sensors capture one after the other.
    const bool bPushed = PushTrueDepthParams(bRender);

    // NOTE: said once, and again at every change: whether the check is on, with which tolerances and depth-shift
    // allowance, and when it is
    // asked for and cannot act, why (no distance picture; no collection to carry the switch). The pass keeps a
    // pixel whose distance value is 0 or less, so a sensor without a picture would otherwise be silently unchecked.
    // A change is judged on the values, and they are printed in full (%.9g), so every line that follows a change
    // shows it. Test: RealisticSensors.Thermal.TrueDepth.LogLineAtEveryChange.
    using EKind = FTrueDepthLogState::EKind;
    FTrueDepthLogState Now;
    Now.Kind = !bSwitchOn ? EKind::Off : !TrueDepthRT ? EKind::NoPicture : !bPushed ? EKind::NoCollection : EKind::On;
    if (Now.Kind == EKind::On)
    {
        Now.AbsTolCm = AbsTolCm;
        Now.RelTol = RelTol;
        Now.AllowanceCm = AllowanceCm;
    }
    if (!LastTrueDepthState.IsSet() || !(*LastTrueDepthState == Now))
    {
        LastTrueDepthState = Now;
        const FString State =
            Now.Kind == EKind::Off ? FString(TEXT("off (rs.Thermal.TrueDepth 0)"))
            : Now.Kind == EKind::NoPicture ? FString(TEXT("asked for but OFF for this sensor: it has no distance picture"))
            : Now.Kind == EKind::NoCollection
                ? FString(TEXT("asked for but OFF for this sensor: MPC_ThermalScene has no TrueDepth_Params to carry "
                               "the switch"))
            : FString::Printf(TEXT("on (abs %.9g cm, rel %.9g, depth-shift allowance %.9g cm)"), AbsTolCm, RelTol,
                              AllowanceCm);
        // Named by owner actor and component, so two cameras of a world (often both "ThermalSensor") are told apart.
        if (bSwitchOn && !(bRender && bPushed))
        {
            UE_LOG(LogRealisticSensors, Warning, TEXT("ThermalSensor[%s.%s]: true-depth check %s (ADR-0055)"),
                *GetNameSafe(GetOwner()), *GetName(), *State);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Log, TEXT("ThermalSensor[%s.%s]: true-depth check %s (ADR-0055)"),
                *GetNameSafe(GetOwner()), *GetName(), *State);
        }
    }
    if (!bRender || !bPushed)
    {
        return false;
    }

#if WITH_EDITOR
    // RS ADR-0053 for the distance picture: it draws the scene's OWN materials, and the rounds that wait for the pass
    // run after the swap, when the meshes hold the pass instances; the early ask at the sensor's start only asks. So at
    // a recording's first capture the rounds run here too, with every mesh still in its own material (a cut-out
    // material not yet built is drawn solid, and the check would then drop what really shows through its holes). The
    // rounds after the swap still run: the flag is theirs. With nothing left to build, this ask finds nothing and
    // writes no line. Test: RealisticSensors.Thermal.FirstFrameShaders.OwnMaterialsBeforeTheDistancePicture.
    if (AreFirstFrameShaderRoundsPending())
    {
        MakeFirstFrameShaderRoundsFor(TimingInfo, TEXT("its distance picture, before the swap"));
    }
#endif

    // The capture as the thermal pass will make it (pose, field of view, render mode, show-only and hidden lists, a
    // camera cut): only the source, the target and the show flags below change, and every mesh has its own material.
    const ESceneCaptureSource SavedSource = CaptureSource;
    UTextureRenderTarget2D* const SavedTarget = TextureTarget;
    const FEngineShowFlags SavedFlags = ShowFlags;
    CaptureSource = ESceneCaptureSource::SCS_SceneDepth;
    TextureTarget = TrueDepthRT;
    // A depth-only render: nothing it draws is lit or post-processed. Measured with the throw-away prototype: the
    // distance picture equal on every pixel with and without these flags, and the colour camera's picture moved less.
    ShowFlags.SetLighting(false);
    ShowFlags.SetDeferredLighting(false);
    ShowFlags.SetGlobalIllumination(false);
    ShowFlags.SetLumenGlobalIllumination(false);
    ShowFlags.SetLumenReflections(false);
    ShowFlags.SetReflectionEnvironment(false);
    ShowFlags.SetScreenSpaceReflections(false);
    ShowFlags.SetAmbientOcclusion(false);
    ShowFlags.SetScreenSpaceAO(false);
    ShowFlags.SetDistanceFieldAO(false);
    ShowFlags.SetAmbientCubemap(false);
    ShowFlags.SetSkyLighting(false);
    ShowFlags.SetDynamicShadows(false);
    ShowFlags.SetContactShadows(false);
    ShowFlags.SetCapsuleShadows(false);
    ShowFlags.SetRayTracedDistanceFieldShadows(false);
    ShowFlags.SetLightFunctions(false);
    ShowFlags.SetLightShafts(false);
    ShowFlags.SetMegaLights(false);
    ShowFlags.SetVolumetricLightmap(false);
    ShowFlags.SetIndirectLightingCache(false);
    ShowFlags.SetFog(false);
    ShowFlags.SetVolumetricFog(false);
    ShowFlags.SetAtmosphere(false);
    ShowFlags.SetCloud(false);
    ShowFlags.SetTranslucency(false);
    ShowFlags.SetSeparateTranslucency(false);
    ShowFlags.SetParticles(false);
    ShowFlags.SetDecals(false);
    ShowFlags.SetPostProcessing(false);
    ShowFlags.SetAntiAliasing(false);
    ShowFlags.SetTemporalAA(false);
    ShowFlags.SetMotionBlur(false);
    ShowFlags.SetBloom(false);
    ShowFlags.SetEyeAdaptation(false);
    ShowFlags.SetLocalExposure(false);
    ShowFlags.SetDepthOfField(false);

    // The moving meshes the thermal pass draws at rest are held still for this render only (ThermalMotionHold.h):
    // the hold's end, the destructor, gives each its own value back on every path out of this scope.
    TOptional<RS::Thermal::FScopedMotionHold> Hold;
    const bool bHoldMovingMeshes = CVarThermalTrueDepthHold.GetValueOnGameThread() != 0;
    if (bHoldMovingMeshes)
    {
        // NOTE: the hold reads each mesh's kind off its scene proxy, so the proxies must show the meshes' own
        // materials first. Right after another thermal sensor's capture they do not: its restore (SetMaterial) only
        // marks render state dirty, and the proxies keep the pass materials, which never move, until the next
        // end-of-frame updates. A second thermal camera captured right after the first then held nothing and lost
        // the moved leaves (seen on a GPU: every leaf pixel of the stage's wind-moved Nanite tree, in every frame
        // read, while the first camera kept them all). The scene capture sends these same updates before it renders
        // (USceneCaptureComponent2D::CaptureScene), so sending them here first adds no work.
        // Its time is booked in true_depth, outside the hold's own span (true_depth_hold times the hold alone).
        // Test: the testbed's S15_TrueDepth, "two thermal cameras back to back".
        if (UWorld* World = GetWorld())
        {
            World->SendAllEndOfFrameUpdates();
        }
    }
    {
        const double HoldStart = FPlatformTime::Seconds();
        if (bHoldMovingMeshes)
        {
            Hold.Emplace(RS::Thermal::FScopedMotionHold::MeshesOf(GetWorld()), RS::Thermal::FMotionHoldHooks::Engine());
        }
        StageClock.Add(RS::Thermal::EStage::TrueDepthHold, (FPlatformTime::Seconds() - HoldStart) * 1000.0);
    }
    LogMotionHold(Hold ? &Hold->Counts() : nullptr);
    RenderCapturePass();
    {
        const double HoldStart = FPlatformTime::Seconds();
        Hold.Reset();
        StageClock.Add(RS::Thermal::EStage::TrueDepthHold, (FPlatformTime::Seconds() - HoldStart) * 1000.0);
    }
    ShowFlags = SavedFlags;
    CaptureSource = SavedSource;
    TextureTarget = SavedTarget;
    return true;
}

void UThermalSensor::LogDepthShiftSlots(int32 Slots)
{
    // NOTE: said once, and again at every change: how many slots of the walk draw through a depth-shift twin (their
    // own material has a Pixel Depth Offset, IsDepthShifting), so a run's log says which slots the allowance can reach.
    // Test: RealisticSensors.Thermal.TrueDepth.DepthShiftingSlots.
    if (LastDepthShiftSlots.IsSet() && *LastDepthShiftSlots == Slots)
    {
        return;
    }
    LastDepthShiftSlots = Slots;
    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[%s.%s]: %d depth-shifting slot(s): their own material has a Pixel Depth Offset; the check ")
        TEXT("gives them rs.Thermal.TrueDepth.DepthShiftAllowanceCm (ADR-0055)"),
        *GetNameSafe(GetOwner()), *GetName(), Slots);
}

void UThermalSensor::LogMotionHold(const RS::Thermal::FMotionHoldCounts* Counts)
{
    // NOTE: said once, and again at every change: how many moving meshes were held still for the distance picture,
    // by kind, and how many moving meshes could NOT be held (they keep moving there, and the check drops what moved
    // of them). With the world's vertex movement held off (Config.bDisableWorldPositionOffset) no mesh moves, so the
    // counts are 0 and the line says why. Test: RealisticSensors.Thermal.MotionHold.LogLineAtEveryChange.
    const UWorld* World = GetWorld();
    const UVertexMotionHoldSubsystem* WorldHold = World ? World->GetSubsystem<UVertexMotionHoldSubsystem>() : nullptr;
    FMotionHoldLogState Now;
    Now.bOn = Counts != nullptr;
    Now.bWorldHeld = WorldHold && WorldHold->IsHeld();
    if (Counts)
    {
        Now.Counts = *Counts;
    }
    if (LastMotionHoldState.IsSet() && *LastMotionHoldState == Now)
    {
        return;
    }
    LastMotionHoldState = Now;
    const TCHAR* const WorldNote = Now.bWorldHeld
        ? TEXT("; the world's vertex movement is held off (a thermal sensor's bDisableWorldPositionOffset)")
        : TEXT("");
    if (!Now.bOn)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[%s.%s]: moving meshes NOT held still for the distance picture "
                 "(rs.Thermal.TrueDepth.HoldMovingMeshes 0)%s (ADR-0055)"),
            *GetNameSafe(GetOwner()), *GetName(), WorldNote);
        return;
    }
    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[%s.%s]: moving meshes held still for the distance picture: %d Nanite, %d skeletal; %d moving "
             "meshes NOT held (not Nanite or skeletal, or a material that always moves)%s (ADR-0055)"),
        *GetNameSafe(GetOwner()), *GetName(), Now.Counts.Nanite, Now.Counts.Skeletal, Now.Counts.NotHeld, WorldNote);
}

UThermalSensor::FThermalDetectorSettings UThermalSensor::FThermalDetectorSettings::FromConfig(const FThermalConfig& InConfig)
{
    FThermalDetectorSettings S;
    S.bEnableMTF         = InConfig.bEnableMTF;
    S.MTFBlurSigmaPixels = InConfig.MTFBlurSigmaPixels;
    S.bEnableFPN         = InConfig.bEnableFPN;
    S.FPNGainSigma       = InConfig.FPNGainSigma;
    S.FPNOffsetSigmaC    = InConfig.FPNOffsetSigmaC;
    S.NETD_C             = InConfig.NETD_C;
    S.bEnableDeadPixels  = InConfig.bEnableDeadPixels;
    S.DeadPixelFraction  = InConfig.DeadPixelFraction;
    S.DeadPixelMode      = InConfig.DeadPixelMode;
    S.FixedPatternSeed   = InConfig.FixedPatternSeed;
    S.MinDisplayTemp_C   = InConfig.MinDisplayTemp_C;
    S.MaxDisplayTemp_C   = InConfig.MaxDisplayTemp_C;
    return S;
}

void UThermalSensor::FThermalDetectorSettings::WriteStageKeys(FJsonObject& Out) const
{
    // One writer for sensor_config.json thermal_config and the per-frame thermal_stats.detector,
    // so the two can never name a setting differently. The order is thermal_config's own.
    Out.SetNumberField(TEXT("netd_c"), NETD_C);
    Out.SetBoolField(TEXT("mtf_enabled"), bEnableMTF);
    Out.SetNumberField(TEXT("mtf_blur_sigma_pixels"), MTFBlurSigmaPixels);
    Out.SetBoolField(TEXT("fpn_enabled"), bEnableFPN);
    Out.SetNumberField(TEXT("fpn_gain_sigma"), FPNGainSigma);
    Out.SetNumberField(TEXT("fpn_offset_sigma_c"), FPNOffsetSigmaC);
    Out.SetBoolField(TEXT("dead_pixels_enabled"), bEnableDeadPixels);
    Out.SetNumberField(TEXT("dead_pixel_fraction"), DeadPixelFraction);
    Out.SetStringField(TEXT("dead_pixel_mode"),
        StaticEnum<EThermalDeadPixelMode>()->GetNameStringByValue((int64)DeadPixelMode));
    Out.SetNumberField(TEXT("fixed_pattern_seed"), FixedPatternSeed);
}

void UThermalSensor::PrepareCapture(const FSensorTimingInfo& TimingInfo)
{
    RS_THERMAL_STAGE_SCOPE(StageClock, Prepare);
    // NOTE: here, not in a PerformCapture override before Super:
    // the base makes room in the readback queues FIRST, and that may export an older frame K,
    // whose AdoptCaptureViewForFrame(K) restores K's environment into the Captured* members.
    // Snapshotting after that is what makes this frame's passes render with THIS frame's
    // environment (Test: RealisticSensors.CameraSensor.PrepareCaptureAfterRoomMaking).

    // M3.10.7: snapshot the world thermal environment at the sensor's location for
    // this capture. The mode-agnostic CPU passes (PopulatePerPixelFromLUT in stencil
    // mode, ComputeTemperatureField's reflected-sky term in both modes) and the
    // shared untagged-fallback MIDs read it. Per-actor bindings resolve their own at
    // the actor centroid in PushPerActorEnvironmentToMIDs.
    CapturedEnvironment = ResolveThermalEnvironmentAt(GetComponentLocation());
    {
        const UWorld* World = GetWorld();
        const UThermalWorldSubsystem* ThermalSubsys =
            World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        CapturedElevFac        = ThermalSubsys ? ThermalSubsys->GetSolarElevationFactor() : 1.0f;
        CapturedTimeOfDay_H    = ThermalSubsys ? ThermalSubsys->GetTimeOfDayHours() : 12.0f;
        CapturedThermalSeconds = ThermalSubsys ? ThermalSubsys->GetThermalSeconds() : 0.0;
        CapturedOwnerPhysicsClock = ThermalSubsys ? ThermalSubsys->GetOwnerPhysicsClock()
                                                  : EThermalOwnerPhysicsClock::FollowOwner;
    }
    // ADR-0048 decision 13 (amended 2026-11-12): the detector settings THIS capture gets. The
    // stack runs at export, a few ticks on; a configure_sensor landing in between must reach the
    // next capture, not this one (Test: RealisticSensors.Thermal.DetectorPerFrame.CaptureTimeSettings).
    CapturedDetector = FThermalDetectorSettings::FromConfig(Config);

    // ADR-0032 decision 2: the ground half of a tilted surface's hemisphere. Resolved HERE, with
    // the rest of the view, because the landscape level integrates while this frame's pixels are
    // in flight — reading it at readback time would reflect a later ground off these pixels.
    CapturedGroundTemperature_C = ResolveLandscapeGroundTemperature_C(bCapturedHaveLandscapeLevel);
    if (!bCapturedHaveLandscapeLevel && !bLoggedNoLandscapeGround)
    {
        bLoggedNoLandscapeGround = true;
        // ONCE, and at Log not Warning: a world with no terrain (S00's cube, S12's plates in
        // their void) is a legitimate scene, not a misconfiguration. What it is NOT is silent —
        // the reflected ground is then the air, which is ADR-0031's behaviour, and a reader
        // comparing two scenes needs to know which of the two they are looking at.
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[%s]: no landscape level in this world - the reflected term's ")
            TEXT("(1-F_sky) ground partner falls back to the AIR temperature (ADR-0032 decision 2). ")
            TEXT("A tilted low-eps surface therefore reflects air, not ground, from below."),
            *GetName());
    }

    // NOTE: keep the snapshot, not just the live value. This capture's pixels come back
    // 1-2 frames later, by which time CapturedEnvironment has been overwritten for a
    // newer capture — decoding frame N against frame N+1's air/sky temperature is exactly
    // the freshness-vs-identity error ADR-0025 exists to prevent. Keyed by the
    // capture's frame number and consumed in ExportReadbackFrame.
    FThermalCaptureView& View = CaptureViewByFrame.FindOrAdd(TimingInfo.FrameNumber);
    View.Env            = CapturedEnvironment;
    View.ElevFac        = CapturedElevFac;
    View.TimeOfDay_H    = CapturedTimeOfDay_H;
    View.ThermalSeconds = CapturedThermalSeconds;
    View.OwnerPhysicsClock = CapturedOwnerPhysicsClock;
    View.Detector       = CapturedDetector;
    View.GroundTemperature_C = CapturedGroundTemperature_C;
    View.bHaveLandscapeLevel = bCapturedHaveLandscapeLevel;
    // Stencil mode: the table this capture's pixels are resolved by at its export (RS ADR-0051): a pointer to the block
    // in force, built again only when a label or an override changed.
    View.StencilTable.Reset();
    if (!RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        View.StencilTable = RefreshStencilTable();
    }
    // The render set is not known yet — the swap walk runs inside CapturePasses, which
    // the base calls right after this. `CapturePasses` stamps it into this same entry afterwards.

    // A readback that never lands must not leak: drop the oldest snapshots past a depth no
    // queue reaches (FSensorAsyncReadback::MaxPendingRequests is 8).
    constexpr int32 kMaxPendingViews = 16;
    while (CaptureViewByFrame.Num() > kMaxPendingViews)
    {
        int64 Oldest = TNumericLimits<int64>::Max();
        for (const TPair<int64, FThermalCaptureView>& Pair : CaptureViewByFrame)
        {
            Oldest = FMath::Min(Oldest, Pair.Key);
        }
        CaptureViewByFrame.Remove(Oldest);
    }
}

void UThermalSensor::AdoptCaptureViewForFrame(int64 FrameNumber)
{
    if (const FThermalCaptureView* View = CaptureViewByFrame.Find(FrameNumber))
    {
        CapturedEnvironment    = View->Env;
        CapturedElevFac        = View->ElevFac;
        CapturedTimeOfDay_H    = View->TimeOfDay_H;
        CapturedThermalSeconds = View->ThermalSeconds;
        CapturedOwnerPhysicsClock = View->OwnerPhysicsClock;
        CapturedDetector       = View->Detector;
        CapturedGroundTemperature_C = View->GroundTemperature_C;
        bCapturedHaveLandscapeLevel = View->bHaveLandscapeLevel;
        CapturedRenderSetHash  = View->RenderSetHash;
        CapturedRenderSetCount = View->RenderSetCount;
        CapturedRenderSetComponentCount = View->RenderSetComponentCount;
        CapturedPatternMeanUnmeasuredMeshes = View->PatternMeanUnmeasuredMeshes;
        CapturedStencilTable = View->StencilTable;
        CaptureViewByFrame.Remove(FrameNumber);
        return;
    }
    CapturedStencilTable.Reset();   // no snapshot: the stencil table in force
    // No snapshot: keep the latest values rather than fabricating one. Report once — a
    // miss means a readback outlived its capture record (queue deeper than the cap, or a
    // frame counter reset mid-flight), and every channel of that frame is then stamped
    // with a neighbouring capture's environment.
    if (!bLoggedMissingCaptureView)
    {
        bLoggedMissingCaptureView = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor: no capture-view snapshot for frame %lld — decoding it against ")
            TEXT("the most recent environment instead (further misses are silent)."),
            FrameNumber);
    }
}

FSensorWarmup UThermalSensor::ComputeWarmup() const
{
    FSensorWarmup Warmup;
    if (!RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        // NOTE: no warm-up in stencil mode. Measured on M1 (2026-09-26,
        // runs m1c/m1d): with the stencil material's shaders completed at init
        // (UCameraSensorBase::AddPostProcessingMaterial), stencil frame 0's raw / emissivity /
        // surface-temperature EXRs are bit-identical to frame 1 at the same pose, Fixed and Manual.
        // Before that fix frame 0 of a fresh process was the lit scene decoded as class ids.
        return Warmup;
    }

    // NOTE: frame 0's temperature field is a warm-up transient: the owner inspected a Material
    // capture in rsviewer and found frames 1-4 settled and frame 0 the outlier (65% cold).
    // Ref: a Manual capture, 2026-08-26; the testbed's stages/scripts/m1_thermal_frame.py
    // discards frame 0 for that reason. Measured 2026-09-25 on S12_Radiometry, FixedTimestep:
    // frame 0's raw mean/std/cold-fraction matched frames 1-3 within
    // 0.02 C / 0.03 / 0.000 — no transient on that static plates scene, which does not
    // contradict that Manual capture's landscape scene; declared in every mode.
    // NOTE: one cause of a wrong first frame is known and removed — in a fresh EDITOR process the
    // pass drew the engine's fallback material until its own shaders had compiled, for up to three
    // frames (measured with thermal's own shader step of 2026-10-08, and with it frame 0 of that
    // plates scene was the settled image; that step is now the first-frame shader rounds after the
    // swap, CaptureThermalPass, RS ADR-0053 decision 10). The landscape scene's frame 0 has not been
    // measured again since, so the declaration stays.
    Warmup.Frames = 1;

    // NOTE: no material_type warm-up. Frame 0 used to lack the id mask when free-running: its
    // id copy landed a tick after the thermal copy and the pairing read that as Missed
    // ("id pass is ahead of thermal frame 0" in every session). The readback
    // rendezvous now waits for it; a mask that still fails to arrive is
    // counted in session_stats.channels.material_type, not declared.
    return Warmup;
}

void UThermalSensor::CapturePasses(const FSensorTimingInfo& CaptureTimingInfo)
{
    // Material mode decodes only its own passes: the base stencil image is neither read back
    // (EnqueuesBaseReadback) nor rendered.
    if (!RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, CaptureThermal);
            Super::CapturePasses(CaptureTimingInfo);
        }
        DrainGpuIntoStage(RS::Thermal::EStage::GpuThermal);
    }

    // The old `bResult &&` gate is preserved by construction: CapturePasses only
    // runs once the base's initialization / render-target checks have passed.
    // CaptureTimingInfo.CaptureTransform is already set by the base.
    if (Config.SourceMode == EThermalSourceMode::Material)
    {
        CaptureThermalPass(CaptureTimingInfo);
    }
    else if (Config.SourceMode == EThermalSourceMode::Branch)
    {
        CaptureBranchPass(CaptureTimingInfo);
    }

    // Stamp the RENDER SET the swap walk just produced into this frame's view snapshot, so
    // two captures at the same pose whose residency differed are DISTINGUISHABLE on disk rather
    // than only in their pixels. `CaptureThermalPass` runs the walk; `PrepareCapture` created the
    // entry above us, so `Find` (not `FindOrAdd`) is the honest lookup — a missing entry means the
    // capture path did not run and there is nothing to stamp.
    //
    // THIS CHANGES NO RESIDENCY BEHAVIOUR. It records what was drawn; it does not wait for,
    // force, or reorder anything. The grass-residency race stays exactly as it is — it
    // just stops being invisible.
    if (FThermalCaptureView* View = CaptureViewByFrame.Find(CaptureTimingInfo.FrameNumber))
    {
        View->RenderSetHash  = PendingRenderSetHash;
        View->RenderSetCount = PendingRenderSetCount;
        View->RenderSetComponentCount = PendingRenderSetComponentCount;
        // ADR-0038: the meshes this world has had to leave OUT of a PatternMean (no baked sun
        // table). Read after the walk, which is where they are discovered.
        const UWorld* World = GetWorld();
        const UThermalWorldSubsystem* ThermalSubsys =
            World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        View->PatternMeanUnmeasuredMeshes = ThermalSubsys ? ThermalSubsys->GetPatternMeanUnmeasuredMeshCount() : 0;
    }
}

void UThermalSensor::FillPooledClassSlot(uint8 ClassID, FThermalPooledSlot* OutPooled) const
{
    // ADR-0027 2b. ClassID 0 IS the ambient key (MakeAmbientKey) and is left NOT pooled: it is flat
    // by design and mints no members (its membership is every untagged mesh in the world — see the
    // DEBT in ComputeLevelSolarShapeFactor). Per mesh per capture, so kept per class (PooledClassSlotCache, dropped with
    // the kept classes): the world's asset is looked up once per class, not per mesh.
    if (!OutPooled || ClassID == 0) { return; }
    if (const FThermalPooledSlot* Kept = PooledClassSlotCache.Find(ClassID))
    {
        *OutPooled = *Kept;
        return;
    }
    FThermalPooledSlot Slot;
    if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
    {
        for (const FSemanticClassEntry& E : Palette->Classes)
        {
            if (E.ClassID != ClassID) { continue; }
            // The SAME bundle BuildClassFallbackMIDs registered the pooled key with, so a member level
            // of this class is registered with the class's own physics and not a second reading of it.
            Slot.Key     = RS::Thermal::MakeClassKey(ClassID);
            Slot.Mat     = E.GetEffectiveMaterialThermal();
            Slot.bPooled = true;
            break;
        }
    }
    PooledClassSlotCache.Add(ClassID, Slot);
    if (Slot.bPooled)
    {
        *OutPooled = Slot;
    }
}

void UThermalSensor::FillPooledTypeSlot(FName TypeName, FThermalPooledSlot* OutPooled) const
{
    if (!OutPooled || TypeName.IsNone() || !Config.MaterialLibrary) { return; }
    for (const FMaterialTypeEntry& E : Config.MaterialLibrary->Types)
    {
        if (E.TypeName != TypeName) { continue; }
        // The SAME bundle BuildMaterialTypeMIDs registered the pooled key with (ADR-0020).
        OutPooled->Key     = RS::Thermal::MakeTypeKey(TypeName);
        OutPooled->Mat     = E.Thermal;
        OutPooled->bPooled = true;
        return;
    }
}

UMaterialInstanceDynamic* UThermalSensor::ResolveMIDForMesh(const UMeshComponent* Mesh,
    const TMap<FString, UMaterialInstanceDynamic*>& ActorNameToMID,
    FThermalPooledSlot* OutPooled) const
{
    // ADR-0027 2b: every `return` below says whether the MID it hands back is a POOLED class MID,
    // and with which key + material bundle. Only this function knows — a MID pointer alone cannot
    // be traced back to its key, and the member mint needs the class's own FMaterialThermal.
    if (OutPooled) { *OutPooled = FThermalPooledSlot(); }
    if (!Mesh) { return nullptr; }

    // 1. Per-actor binding wins.
    if (const AActor* Owner = Mesh->GetOwner())
    {
        if (UMaterialInstanceDynamic* const* Found = ActorNameToMID.Find(Owner->GetName()))
        {
            return *Found;
        }
    }

    // 2. Hide mode: no per-actor binding → skip this mesh entirely.
    //    CaptureThermalPass excludes it from ShowOnlyComponents, so the pixel comes back
    //    as RT clear colour and decodes as BACKGROUND: the surface channels read
    //    no-surface (eps 0, T NaN, F_sky 0) and the apparent-T image reads the sky
    //    temperature. A hidden mesh is indistinguishable from empty sky by construction —
    //    that is what Hide means.
    if (Config.UntaggedFallback == EUntaggedFallback::Hide)
    {
        return nullptr;
    }

    if (Config.UntaggedFallback == EUntaggedFallback::StencilClass)
    {
        // 3. The mesh's class from its tags, through the world (MaterialClassOf: the world's record while it labels,
        //    else its tag resolution now; never the raw stencil, RS ADR-0051) → the per-class MID. Kept per mesh and read
        //    again when RS is told of a change (set_actor_tags, rescan_actor, rescan_world: the sensor's rescan, or the
        //    world's label generation, checked once per capture), not at each capture: a tag edited without telling
        //    RS is not seen. A mesh tagged on the component gets its class here too.
        const uint8 ClassID = MaterialClassOf(Mesh);
        if (ClassID > 0)
        {
            if (const TObjectPtr<UMaterialInstanceDynamic>* FoundMID = ClassFallbackMIDs.Find(ClassID))
            {
                FillPooledClassSlot(ClassID, OutPooled);
                return FoundMID->Get();
            }
        }
    }

    // 4. Ambient fallback (UntaggedFallback==Ambient, or StencilClass with no
    //    class from any tag).
    return AmbientFallbackMID;
}

UMaterialInstanceDynamic* UThermalSensor::ResolveTerrainMID(const AActor* Owner, const UMaterialInterface* Material,
    const TMap<FString, UMaterialInstanceDynamic*>& ActorNameToMID, TOptional<FThermalLevelKey>& OutSharedKey) const
{
    // As a mesh slot: the material's binding (ResolvePerSlotMID's rung 3, through the parent chain), then the actor's
    // value set (ResolveMIDForMesh, with the class of the actor's own tag: a terrain carries no mesh tag).
    OutSharedKey.Reset();
    if (Config.MaterialLibrary)
    {
        const FName Type = ResolveTypeForMaterial(Material, MaterialTypeReverseMap);
        if (const TObjectPtr<UMaterialInstanceDynamic>* M = Type.IsNone() ? nullptr : MaterialTypeMIDs.Find(Type))
        {
            OutSharedKey = RS::Thermal::MakeTypeKey(Type);
            return *M;
        }
    }
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    auto ClassOf = [Subsystem](const AActor* A) -> uint8
    {
        return (Subsystem && A) ? static_cast<uint8>(Subsystem->ResolveTagClass(A, nullptr)) : 0;
    };
    // A partitioned terrain is cut into streaming proxies, each an actor of its own that its author never tags: one
    // with neither a value set nor a label class of its own takes its main landscape actor's, where the terrain's
    // tag is put.
    const AActor* From = Owner;
    if (const ALandscapeProxy* Proxy = Cast<ALandscapeProxy>(Owner))
    {
        const AActor* Main = Proxy->GetLandscapeActor();
        if (Main && Main != Owner && !ActorNameToMID.Contains(Owner->GetName()) && ClassOf(Owner) == 0)
        {
            From = Main;
        }
    }
    if (UMaterialInstanceDynamic* const* Found = From ? ActorNameToMID.Find(From->GetName()) : nullptr)
    {
        return *Found;
    }
    if (Config.UntaggedFallback == EUntaggedFallback::Hide)
    {
        return nullptr;
    }
    if (Config.UntaggedFallback == EUntaggedFallback::StencilClass)
    {
        const uint8 ClassID = ClassOf(From);
        if (const TObjectPtr<UMaterialInstanceDynamic>* M = ClassID > 0 ? ClassFallbackMIDs.Find(ClassID) : nullptr)
        {
            OutSharedKey = RS::Thermal::MakeClassKey(ClassID);
            return *M;
        }
    }
    OutSharedKey = RS::Thermal::MakeAmbientKey();
    return AmbientFallbackMID;
}

UMaterialInstanceDynamic* UThermalSensor::BranchTerrainSet(UMaterialInstanceDynamic& Set, const FThermalLevelKey& Key)
{
    for (auto It = BranchTerrainSets.CreateIterator(); It; ++It)
    {
        if (It.Value().Set == &Set) { return It.Key().ResolveObjectPtr(); }
        if (!It.Value().Set.IsValid())   // its set was made anew (a library or palette rebuilt): forgotten
        {
            BranchTerrainSetMIDs.Remove(It.Key().ResolveObjectPtr());
            It.RemoveCurrent();
        }
    }
    // Only its identity is used: its values are read from Set when the table is written (BranchLineScalar).
    UMaterialInstanceDynamic* const Line = UMaterialInstanceDynamic::Create(Set.Parent, this);
    BranchTerrainSetMIDs.Add(Line);
    BranchTerrainSets.Add(Line, FBranchTerrainSet{ &Set, Key });
    return Line;
}

float UThermalSensor::BranchLineScalar(const UMaterialInstanceDynamic& LineMID, const FName Name) const
{
    const FBranchTerrainSet* const Terrain = BranchTerrainSets.Find(&LineMID);
    const UMaterialInstanceDynamic* const Source = Terrain ? Terrain->Set.Get() : &LineMID;
    if (!Source) { return 0.0f; }
    // NOTE: a shared value set's level is solved for a flat sheet in the sun (its shape factor `m`, the sun's height
    // in the sky: ComputeLevelSolarShapeFactor), and with a sun its own line subtracts that same `m`
    // (SharedSetPatternMean pushes it every capture). A terrain's line reads `m` from its own key at every table write
    // (the sun moves) rather than from the set: the two agree whenever a sun is up, and with no directional source the
    // set keeps the isotropic 0.25 while the terrain's line reads the solve's 0, as it always has (the pattern term is
    // multiplied by a sun visibility of 0 there, and keeping both numbers keeps a sunless world's table as it was).
    if (Terrain && Name == FName(TEXT("PatternMean")))
    {
        const UWorld* World = GetWorld();
        const UThermalWorldSubsystem* Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        return Subsys ? Subsys->ComputeLevelSolarShapeFactor(Terrain->Key) : 0.0f;
    }
    float Value = 0.0f;
    Source->GetScalarParameterValue(FHashedMaterialParameterInfo(Name), Value);
    return Value;
}

// Resolve the slot's owning mesh ASSET from a UMeshComponent — static or skeletal.
// Shared by every placed instance of that asset (the key that distinguishes a mesh
// binding [rung 2] from a per-instance override [rung 1]). (ADR-0022.)
static const UObject* ResolveMeshAsset(const UMeshComponent* Mesh)
{
    if (const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Mesh))
    {
        return SMC->GetStaticMesh();
    }
    if (const USkeletalMeshComponent* SKC = Cast<USkeletalMeshComponent>(Mesh))
    {
        return SKC->GetSkeletalMeshAsset();   // UE 5.7 accessor (replaces the deprecated SkeletalMesh)
    }
    return nullptr;
}

// Resolve the MID for ONE material slot. 4-rung precedence (ADR-0022, most-specific first):
//   (1) explicit per-slot instance override [T7]
//   (2) MESH binding — this slot on this mesh asset [ADR-0022 rung 2]
//   (3) MATERIAL binding — reverse-map on the slot's source material [was (2)]
//   (4) actor-level MID.
// Returns the actor-level fallback (ActorMID) when nothing matches — so single-slot
// meshes and untagged content are byte-for-byte unchanged (all binding rungs are inert
// when Config.MaterialLibrary is null).
UMaterialInstanceDynamic* UThermalSensor::ResolvePerSlotMID(
    const UMeshComponent* Mesh, int32 SlotIndex,
    UMaterialInstanceDynamic* ActorMID,
    const FThermalPooledSlot& ActorPooled,
    FThermalPooledSlot* OutPooled)
{
    // ADR-0027 2b, as in ResolveMIDForMesh: each rung reports which POOLED key its answer reads.
    // Rung 4 hands back the actor-level MID, so it hands back that MID's pooled answer unchanged.
    if (OutPooled) { *OutPooled = FThermalPooledSlot(); }
    // (1) explicit per-slot override on the actor's thermal component (highest precedence).
    //     Key = SlotName (group: every slot with that MaterialSlotName) or SlotIndex
    //     (single). Value = library TypeName, else an inline one-off FMaterialThermal.
    if (const AActor* Owner = Mesh ? Mesh->GetOwner() : nullptr)
    {
        // H9: the same class of bug as the SVF / heat-source lookups — a directional
        // component listed first hides the body's SlotOverrides — so the BODY is asked
        // first: a directional source has no surface, so no material slot of its own.
        //
        // NOTE (H9b): asked first, not exclusively. SlotOverrides are an AUTHORING property
        // of the render, not a statement about who owns the temperature, and any
        // UThermalObjectComponent may legally carry them — so an actor whose ONLY thermal
        // component is directional keeps the overrides authored there instead of losing
        // them silently to a lookup that answers "no body".
        const UThermalObjectComponent* OwnerTC = FindTemperatureOwningComponent(Owner);
        if (!OwnerTC) { OwnerTC = Owner->FindComponentByClass<UThermalObjectComponent>(); }
        if (const UThermalObjectComponent* TC = OwnerTC)
        {
            const TArray<FName> SlotNames = Mesh->GetMaterialSlotNames();
            for (const FThermalSlotOverride& Ov : TC->SlotOverrides)
            {
                const TArray<int32> Targets = ResolveOverrideSlotIndices(SlotNames, Ov.SlotName, Ov.SlotIndex);
                if (!Targets.Contains(SlotIndex)) { continue; }

                if (!Ov.TypeName.IsNone())                       // value: library type …
                {
                    if (const TObjectPtr<UMaterialInstanceDynamic>* M = MaterialTypeMIDs.Find(Ov.TypeName))
                    {
                        FillPooledTypeSlot(Ov.TypeName, OutPooled);
                        return *M;
                    }
                }
                else                                             // … or inline one-off
                {
                    if (UMaterialInstanceDynamic* M = GetOrCreateInlineMID(Ov.InlineThermal))
                    {
                        // An inline key is a per-material-VALUE type key (ADR-0022), so it mints
                        // members exactly like a library type: two measurable actors sharing one
                        // authored inline override each get their own level.
                        if (OutPooled)
                        {
                            OutPooled->Key      = RS::Thermal::MakeInlineKey(Ov.InlineThermal.LevelHash());
                            OutPooled->Mat      = Ov.InlineThermal;
                            OutPooled->bPooled  = true;
                        }
                        return M;
                    }
                }
            }
        }
    }
    // (2) MESH binding — this slot on this mesh asset (ADR-0022 rung 2). Resolved
    //     against the slot's owning mesh asset (shared by every instance), which is
    //     what distinguishes it from the per-instance override at rung 1.
    if (Config.MaterialLibrary && Mesh)
    {
        if (const UObject* MeshAsset = ResolveMeshAsset(Mesh))
        {
            const TArray<FName> SlotNames = Mesh->GetMaterialSlotNames();
            const FName Type = Config.MaterialLibrary->ResolveMeshSlotType(MeshAsset, SlotNames, SlotIndex);
            if (!Type.IsNone())
            {
                if (const TObjectPtr<UMaterialInstanceDynamic>* M = MaterialTypeMIDs.Find(Type))
                {
                    FillPooledTypeSlot(Type, OutPooled);
                    return *M;
                }
            }
        }
    }
    // (3) MATERIAL binding — reverse-map on the slot's source material (ADR-0022 rung 3).
    if (Config.MaterialLibrary && Mesh)
    {
        const UMaterialInterface* SlotMat = Mesh->GetMaterial(SlotIndex);
        const FName Type = ResolveTypeForMaterial(SlotMat, MaterialTypeReverseMap);
        if (!Type.IsNone())
        {
            if (const TObjectPtr<UMaterialInstanceDynamic>* M = MaterialTypeMIDs.Find(Type))
            {
                FillPooledTypeSlot(Type, OutPooled);
                return *M;
            }
        }
    }
    // (4) legacy actor-level MID — no regression. Its pooled answer is whatever
    // ResolveMIDForMesh said about it (a class MID's key, or nothing for a per-actor
    // binding / the ambient pool).
    if (OutPooled) { *OutPooled = ActorPooled; }
    return ActorMID;
}

// ADR-0023: is a per-pixel material-type id mask requested this frame? (Any valid
// output on the MaterialType channel, or the export-all dump.) Gates the second pass.
bool UThermalSensor::WantsMaterialIdPass() const
{
    if (Config.bExportAllDebugChannels) { return true; }
    for (const FThermalOutputConfig& O : Outputs)
    {
        if (O.IsValid() && O.DebugChannel == EThermalDebugChannel::MaterialType)
        {
            return true;
        }
    }
    return false;
}

// ADR-0023: flip bEmitMaterialId across ALL five material-mode MID pools (there is no
// unified list) so the id pass renders MaterialTypeId into emissive, and back to 0
// after. Both scalars are M_ThermalPass's own; on a pass material that lacks them
// setting one is a harmless no-op.
void UThermalSensor::SetEmitMaterialIdOnAllMIDs(float Value)
{
    for (const TPair<uint8, TObjectPtr<UMaterialInstanceDynamic>>& Pair : ClassFallbackMIDs)
    {
        if (Pair.Value) { SetPassScalar(Pair.Value, TEXT("bEmitMaterialId"), Value); }
    }
    if (AmbientFallbackMID) { SetPassScalar(AmbientFallbackMID, TEXT("bEmitMaterialId"), Value); }
    for (const TPair<FName, TObjectPtr<UMaterialInstanceDynamic>>& Pair : MaterialTypeMIDs)
    {
        if (Pair.Value) { SetPassScalar(Pair.Value, TEXT("bEmitMaterialId"), Value); }
    }
    for (const TPair<uint32, TObjectPtr<UMaterialInstanceDynamic>>& Pair : InlineOverrideMIDs)
    {
        if (Pair.Value) { SetPassScalar(Pair.Value, TEXT("bEmitMaterialId"), Value); }
    }
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (Binding.MID) { SetPassScalar(Binding.MID, TEXT("bEmitMaterialId"), Value); }
    }
    // ADR-0027 2b: and the member MIDs, which is the pool the id mask CANNOT afford to miss — a
    // member MID is what a measurable library-type object renders through, so leaving it out would
    // blank exactly the objects `debug_material_type` is read for (S14's sphere is one).
    for (const TPair<FThermalLevelKey, FThermalMemberMID>& Pair : MemberMIDs)
    {
        if (Pair.Value.MID) { SetPassScalar(Pair.Value.MID, TEXT("bEmitMaterialId"), Value); }
    }
}

void UThermalSensor::CaptureThermalPass(const FSensorTimingInfo& TimingInfo)
{
    if (!ThermalDataRT || !ThermalDataAsyncReadback || !Config.ThermalPassMaterial)
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World) { return; }

    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_CaptureThermalPass);

    // Refresh the scene-global sun parameters in the MPC.
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushScalars);
        PushSceneScalarsToMPC();
    }

    // M3.10.3 + M3.10.7: refresh per-actor BaseT_C / SolarGain_C from
    // GetEnvironmentAt(actor centroid) — dynamic receivers render at their
    // physics-evolved bulk; static/tag bindings track the local (diurnal) air
    // temperature; the shared untagged-fallback MIDs get the sensor-location env.
    // Render set: this walk's per-member component tally starts empty — it is a statement about THIS
    // capture, and a stale entry would report a component that is no longer resident.
    MemberComponentsThisWalk.Reset();

    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushEnv);
        PushPerActorEnvironmentToMIDs();
    }

    // M3.10.5: refresh each actor's 16-slot per-pixel heat-source array
    // (HeatSrc*_PosTemp / HeatSrcVis*) from the world subsystem's top-N
    // visible-source selection. The material accumulates per-pixel
    // contributions from these using WorldPosition / WorldNormal.
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushHeat);
        PushPerActorHeatSourcesToMIDs();
    }

    const bool bHideUntagged = (Config.UntaggedFallback == EUntaggedFallback::Hide);

    // Save current state
    FEngineShowFlags SavedShowFlags = ShowFlags;
    ESceneCapturePrimitiveRenderMode SavedPRM = PrimitiveRenderMode;
    UTextureRenderTarget2D* SavedTarget = TextureTarget;
    TArray<FWeightedBlendable> SavedBlendables = PostProcessSettings.WeightedBlendables.Array;
    TArray<TWeakObjectPtr<UPrimitiveComponent>> SavedShowOnly = ShowOnlyComponents;
    TArray<TWeakObjectPtr<UPrimitiveComponent>> SavedHidden = HiddenComponents;

    // Configure for thermal pass: same flags as instance pass — Unlit material,
    // no lighting/shadows/AA/PP. Hide mode swaps to PRM_UseShowOnlyList so
    // untagged meshes are excluded from rendering entirely.
    SetThermalPassShowFlags(ShowFlags);

    PrimitiveRenderMode = bHideUntagged
        ? ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList
        : ESceneCapturePrimitiveRenderMode::PRM_LegacySceneCapture;
    TextureTarget = ThermalDataRT;
    PostProcessSettings.WeightedBlendables.Array.Empty();
    if (bHideUntagged)
    {
        ShowOnlyComponents.Reset();
    }

    // The library's material→type map as of THIS capture, before the walk's first per-slot
    // resolve (the material-id pass re-renders the same swapped slots; it resolves nothing).
    RefreshMaterialTypeReverseMap();

    // Build name→MID lookup for O(1) per-mesh resolution.
    RefreshMaterialClasses();   // once per capture: the kept classes go when the world's labels changed
    TMap<FString, UMaterialInstanceDynamic*> ActorNameToMID;
    ActorNameToMID.Reserve(ActorMIDBindings.Num());
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (Binding.MID && Binding.Actor.IsValid())
        {
            ActorNameToMID.Add(Binding.ActorName, Binding.MID);
        }
    }

    // ---- MEMBER LEVELS (ADR-0027 2b) --------------------------------------------------------
    // THE mint site. This walk is the only place that knows which actor renders through which
    // pooled class/type MID, so it is the only place that can give a MEASURABLE one its own level
    // and its own MID (`EnsureMemberMID`, called per slot below).
    //
    // WORLD-WIDE, not view-culled: the actor iteration below walks every AActor in the world and
    // every visible UMeshComponent on it, regardless of the capture frustum, so which actors own
    // member levels does not depend on what happens to be on screen this frame. (Hide mode narrows
    // what RENDERS, via ShowOnlyComponents, but not what this loop resolves.)
    //
    // The sun direction the measurability test and the mint's first push need. Resolved once here
    // from the same two calls PushPerActorEnvironmentToMIDs makes; measurability itself is a
    // property of the GEOMETRY, not of the sun, so a night capture mints the same members a noon
    // one does and a member level does not blink in and out over a diurnal sweep.
    FVector WalkSunDirToward = FVector::ZeroVector;
    const UThermalWorldSubsystem* WalkSubsys = World->GetSubsystem<UThermalWorldSubsystem>();
    if (WalkSubsys)
    {
        if (const UThermalObjectComponent* WalkSun = WalkSubsys->FindDirectionalSource())
        {
            WalkSunDirToward = WalkSun->GetEffectiveDirectionOrPosition().GetSafeNormal();
        }
    }

    // DECLARED OUT HERE so the deferral below can be a real RAII guard. These three outlive the
    // walk — the material-RESTORE pass at the end of the capture reads MaterialSwaps, and the
    // usage report reads UnsupportedUsageCounts — but only their DECLARATIONS need to; the guard's
    // scope only has to cover the walk and the publish. The earlier version used explicit
    // Begin/Release calls and justified it by "MaterialSwaps is read after the capture", which
    // confused declaration placement with lifetime and left the depth counter exposed to any early
    // return added later.
    struct FMaterialSwap
    {
        TWeakObjectPtr<UMeshComponent> Mesh;
        TArray<UMaterialInterface*> OriginalMaterials;
        TArray<UMaterialInstanceDynamic*> PassMaterials;   // per slot; null = the slot keeps its own material
    };
    TArray<FMaterialSwap> MaterialSwaps;
    MaterialSwaps.Reserve(256);

    // Count components the thermal pass material is not legal on. See the
    // guard inside the loop for why this cannot be repaired here, only reported.
    TMap<EMaterialUsage, int32> UnsupportedUsageCounts;
    UMaterialInterface* const ThermalPassMat = Config.ThermalPassMaterial;

    // NOTE: stage clock — the walk is booked as swap_walk (iteration + resolve + mint) and
    // swap_set (its SetMaterial calls), the sweep/fold and the deferral's release as sweep_fold.
    double SweepFoldStart = 0.0;
    bool bTrueDepthCheckOn = false;   // ADR-0055: the distance picture was rendered (in the walk), the check is on for this capture
    {
    // ResolvePerSlotMID may mint an inline override MID below, and EnsureMemberMID a member one
    // (ADR-0027 2b); both their cold starts must wait for the walk to finish. RAII, so an early
    // return added to this block in future cannot leave the depth counter stuck.
    //
    // A STUCK DEPTH IS SILENT AND SEVERE, which is why the fence below is an ensure and not a
    // comment: RequestColdStart would record the debt for ever and seed nothing, so under a
    // frozen clock (every stage pins its hour) every newly created level keeps FThermalLevel's
    // 25 C struct default and RENDERS it, with no warning anywhere in the log.
    //
    // NOTE: the fence is on the WORLD's depth (testbed 2.1f B), and per world is valid because no
    // sensor's walk or init can run inside another sensor's scope. The two scopes (InitializeSensor,
    // this walk) reach no other sensor. The routes in RS from one sensor into another all go
    // through USensorWorldSubsystem::ForEachWorldSensor: DispatchActorRescan (-> RescanActor;
    // from NotifyOwnerMutated / NotifyActorMutated / the pending-rescan drain), RescanAllSensors
    // (-> Rescan; the world's and USensorController's, from the RPC) and HandleActorDestroyed
    // (-> OnActorRemoved; an actor's OnDestroyed). Neither scope calls any of them or destroys an
    // actor; ShutdownSensor is reached only from EndPlay and a session-fixed change (testbed 2.1f
    // "Reading", `.ai/plans/2026-10-27-2.1f-log.md`). So "depth 0 here" still means "no walk of
    // anyone's is open". Test: RealisticSensors.Thermal.ColdStartScope.TwoSensorsOneWorld.
    const int32 WorldColdStartDepth = WalkSubsys ? WalkSubsys->GetColdStartScopeDepth() : 0;
    ensureMsgf(WorldColdStartDepth == 0,
        TEXT("ThermalSensor[material]: entering the capture walk with a cold-start scope "
             "already open in this world (depth %d) — a previous walk or init did not release. Every "
             "level created from now on would keep its 25 C struct default and render it silently."),
        WorldColdStartDepth);
    FLevelColdStartDeferral ColdStartDeferral(this);

    const double WalkStart = FPlatformTime::Seconds();
    double WalkSetMs = 0.0;
    double TrueDepthMs = 0.0;
    // ADR-0055: the checked instances whose unchecked twin a see-through slot of THIS walk drew through, and whose
    // depth-shift twin a depth-shifting slot did; and how many depth-shifting slots it found.
    TSet<UMaterialInstanceDynamic*> TwinsUsedThisWalk;
    TSet<UMaterialInstanceDynamic*> DepthShiftTwinsUsedThisWalk;
    int32 DepthShiftSlotsThisWalk = 0;

    // Swap materials on every visible mesh in the world.
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        // A sprite is no mesh, so the swap never reaches it: hidden for the pass, as an effect, the sky and a light-like
        // mesh are below (Thermal/ThermalNonSurface.h); particle effects the pass's show flags keep out.
        TArray<UMaterialBillboardComponent*> Sprites;
        (*It)->GetComponents<UMaterialBillboardComponent>(Sprites);
        for (UMaterialBillboardComponent* Sprite : Sprites)
        {
            if (Sprite) { HiddenComponents.Add(Sprite); }
        }
        TArray<UMeshComponent*> Meshes;
        (*It)->GetComponents<UMeshComponent>(Meshes);
        for (UMeshComponent* Mesh : Meshes)
        {
            if (!Mesh || !Mesh->IsVisible()) { continue; }
            // Not a surface (the sky, a light-like material): hidden for the pass, never swapped, so what is behind it
            // shows, or the sky model where nothing is. A sky dome swapped to the pass material would draw as a surface
            // around the world; an additive or modulated slot has no colour of its own to stand for.
            if (RS::Thermal::NonSurfaceReason(*Mesh))
            {
                HiddenComponents.Add(Mesh);
                continue;
            }

            // #96: a landscape must NOT be swapped — it carries a permanent
            // M_ThermalLandscape that renders the thermal encoding itself, gated on the
            // MPC's ThermalPassActive (PushLandscapePassScalarsToMPC). Swapping it
            // replaces that with a per-class MID, so the terrain silently reports the
            // class ε for whatever RS_Seg class it carries, instead of its own thermal state.
            //
            // This skip is REQUIRED, not belt-and-braces. #96 assumed the swap "cannot
            // reach a landscape" — that a Nanite landscape bakes its material at build
            // time. MEASURED FALSE on UE 5.8: ULandscapeNaniteComponent
            // derives from UStaticMeshComponent, so GetComponents<UMeshComponent>() finds
            // it and SetMaterial sticks. The instrumented S07 run logged
            // 'LandscapeNaniteComponent_0, slots=64' entering the swap list, and the
            // terrain rendered its RS_Seg class ε (Road -> Asphalt, 0.93) instead of
            // M_ThermalLandscape's output, whose Eps input is unconnected and defaults to 0.95.
            // The tag is NOT in conflict: RS_Seg labels the SEGMENTATION mask (untouched here);
            // the landscape's thermal state comes from its own material because it is an AREA
            // consumer that a flat per-object MID cannot represent. Proof it was never intended:
            // pre-fix, the 612 px where the swap did NOT stick (legacy component, gated by
            // bIsUsedWithLandscape) rendered 0.95 under the SAME tag.
            //
            // Matched by class NAME so RS keeps no Landscape-module dependency — the same
            // idiom PushLandscapePassScalarsToMPC already uses to find the landscape bounds.
            if (Mesh->GetClass()->GetName().Contains(TEXT("Landscape"))) { continue; }
            ++StageClock.WalkedMeshes;

            // UE renders a component with the DEFAULT material — silently —
            // when the assigned material does not declare that component type's usage
            // flag. The substitution site for instanced meshes, UE 5.8:
            //     InstancedStaticMesh.cpp:1488
            //     if (!Section.Material->CheckMaterialUsage_Concurrent(MATUSAGE_InstancedStaticMeshes))
            //         Section.Material = UMaterial::GetDefaultMaterial(MD_Surface);
            // No log, no error, and SetMaterial() still reports success — so the swap
            // below "works" and the capture then decodes the DEFAULT material's output as
            // (eps, T, skyView). The result is a PLAUSIBLE thermal frame carrying
            // meaningless numbers, which is the dangerous shape for a dataset generator.
            //
            // MEASURED 2026-08-24, Mediterranean_Coasts_Thermal: M_ThermalPass had
            // bUsedWithInstancedStaticMeshes=false, every tree and rock being foliage
            // instances. 300,407 of 307,200 px resolved no material type, and the
            // vegetation read eps 0.046-0.089 where the library says 0.96 — i.e. the
            // substituted material's albedo decoded as emissivity. The image looked right.
            //
            // Usage is a COOK-TIME shader permutation: a runtime SetMaterialUsage cannot
            // fix it (same rule as skeletal meshes). So this can only be
            // REPORTED. Do not "fix" it by calling SetMaterialUsage here.
            {
                EMaterialUsage NeededUsage = MATUSAGE_SkeletalMesh;
                // Read the flag, do NOT call CheckMaterialUsage[_Concurrent]: that call has
                // a side effect in an editor build — it enables the missing usage and kicks
                // off a compile (the auto-fixup that makes PIE work where -game substitutes).
                // GetUsageByFlag is a pure read on the base UMaterial.
                //
                // KNOWN LIMITATION, measured 2026-08-24 — this guard is NOT reliable in an
                // editor build, which is what run_stage_headless.sh launches today.
                // Forced control: M_ThermalPass's ISM usage was set false and confirmed false
                // by a fresh process reading the asset back; the in-game guard nonetheless saw
                // it satisfied and stayed silent, twice, with both CheckMaterialUsage_Concurrent
                // and this pure read. Best model (NOT isolated): the engine's own ISM render
                // path auto-enables the usage on the in-memory UMaterial before any capture
                // runs, while the shader permutation is still compiling — so the renderer keeps
                // substituting the default material even though the flag now reads true. That
                // would make the DEFECT visible in the output while being INVISIBLE to any
                // in-process flag read.
                //
                // So: a warning here is trustworthy (it fired for MATUSAGE_SplineMesh on 807
                // real components, same run), but SILENCE HERE IS NOT EVIDENCE OF CORRECTNESS
                // in an editor build. The authoritative check is the asset on disk, read from
                // a separate process, or debug_material_type showing untyped pixels where the
                // library says otherwise. Do not promote this to a gate until it has been shown
                // to go red in a cooked build.
                UMaterial* const BaseMat = ThermalPassMat ? ThermalPassMat->GetMaterial() : nullptr;
                if (BaseMat
                    && RequiredThermalPassUsage(Mesh, NeededUsage)
                    && !BaseMat->GetUsageByFlag(NeededUsage))
                {
                    UnsupportedUsageCounts.FindOrAdd(NeededUsage)++;
                }
            }

            FThermalPooledSlot ActorPooled;
            UMaterialInstanceDynamic* ActorMID = ResolveMIDForMesh(Mesh, ActorNameToMID, &ActorPooled);
            // ActorMID may be null for untagged meshes; per-slot library types can
            // still apply, so don't early-out on null unless there's also no library.
            if (!ActorMID && !Config.MaterialLibrary) { continue; }

            // ADR-0027 2b: an actor the BIND path owns never gets a member key — its temperature
            // and its ActorOverride level are the binding's, and a second level for the same
            // surface is the double temperature H8b removed. Asked once per mesh off the map the
            // walk already built.
            const bool bActorBound = ActorNameToMID.Contains(It->GetName());

            FMaterialSwap Swap;
            Swap.Mesh = Mesh;
            // Render set: the member keys THIS component resolved to (deduped across its slots).
            TSet<FThermalLevelKey> MemberKeysThisMesh;
            const int32 NumMats = Mesh->GetNumMaterials();
            Swap.OriginalMaterials.SetNum(NumMats);
            Swap.PassMaterials.SetNumZeroed(NumMats);
            bool bAnySwapped = false;
            for (int32 i = 0; i < NumMats; i++)
            {
                FThermalPooledSlot SlotPooled;
                UMaterialInstanceDynamic* SlotMID =
                    ResolvePerSlotMID(Mesh, i, ActorMID, ActorPooled, &SlotPooled);
                // ADR-0027 2b: if that slot resolved to a POOLED class/type MID and this actor's
                // geometry is measurable, it renders through its OWN member MID instead — one per
                // (actor, type), so an actor's several slots of the same type share it. Null means
                // "not eligible" (not pooled, bound, or unmeasurable), and the pooled MID stands.
                if (SlotMID)
                {
                    FThermalLevelKey SlotMemberKey;
                    if (UMaterialInstanceDynamic* MemberMID =
                            EnsureMemberMID(SlotPooled, *It, SlotMID, WalkSunDirToward, bActorBound,
                                            &SlotMemberKey))
                    {
                        SlotMID = MemberMID;
                        // Render set: this COMPONENT resolved to that member. Deduped per mesh below —
                        // several SLOTS of one mesh share a member key, and counting slots would
                        // make a two-material mesh look like two resident components.
                        MemberKeysThisMesh.Add(SlotMemberKey);
                    }
                }
                Swap.OriginalMaterials[i] = Mesh->GetMaterial(i);
                // ADR-0055: a see-through slot is not in the distance picture, so its surface would always fail the
                // check: it draws through the unchecked twin of its instance, never through the instance itself. A
                // slot whose own material shifts its depth is in the picture, shifted away from the camera: it draws
                // through the depth-shift twin, which the check gives the allowance (rs.Thermal.TrueDepth.
                // DepthShiftAllowanceCm; at 0 it is checked as the instance itself). See-through wins: such a slot
                // is not in the picture at all.
                if (SlotMID && IsSeeThrough(Swap.OriginalMaterials[i]))
                {
                    TwinsUsedThisWalk.Add(SlotMID);
                    SlotMID = UncheckedTwinOf(SlotMID);
                }
                else if (SlotMID && IsDepthShifting(Swap.OriginalMaterials[i]))
                {
                    DepthShiftTwinsUsedThisWalk.Add(SlotMID);
                    SlotMID = DepthShiftTwinOf(SlotMID);
                    ++DepthShiftSlotsThisWalk;
                }
                Swap.PassMaterials[i] = SlotMID;
                bAnySwapped |= SlotMID != nullptr;
            }
            if (!bAnySwapped) { continue; }   // nothing thermal here; leave untouched
            // Render set: one component, counted once per member it resolved to. Placed AFTER the
            // `bAnySwapped` refusal so a component that rendered nothing thermal is not counted
            // as resident — the tally has to mean "drew through the thermal pass".
            for (const FThermalLevelKey& K : MemberKeysThisMesh)
            {
                ++MemberComponentsThisWalk.FindOrAdd(K);
            }
            MaterialSwaps.Add(MoveTemp(Swap));
            ++StageClock.SwappedMeshes;

            // Hide mode: only swapped (per-actor-bound) meshes render.
            if (bHideUntagged)
            {
                ShowOnlyComponents.Add(Mesh);
            }
        }
    }

    // The walk above DECIDES every slot and sets no material; the materials go on here, after it. Until the loop
    // below every mesh still has its own materials, and the walk's show-only list (Hide) is complete.
    //
    // So the distance picture is rendered HERE (ADR-0055): with the scene's own materials, and hiding and showing
    // exactly what the thermal pass will. In Hide mode that is the walk's show-only list: a mesh the pass does not
    // draw must not stand in the distance picture either, or a drawn mesh behind it would fail the check there.
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_TrueDepth);
        const double TrueDepthStart = FPlatformTime::Seconds();
        const double HoldMsBefore = StageClock.Get(RS::Thermal::EStage::TrueDepthHold);
        bTrueDepthCheckOn = RenderTrueDepthPicture(TimingInfo);
        TrueDepthMs = (FPlatformTime::Seconds() - TrueDepthStart) * 1000.0;
        // true_depth_hold books its own (inside this span)
        StageClock.Add(RS::Thermal::EStage::TrueDepth,
                       TrueDepthMs - (StageClock.Get(RS::Thermal::EStage::TrueDepthHold) - HoldMsBefore));
    }
    {
        const double SetStart = FPlatformTime::Seconds();
        for (const FMaterialSwap& Swap : MaterialSwaps)
        {
            UMeshComponent* Mesh = Swap.Mesh.Get();
            if (!Mesh) { continue; }
            for (int32 i = 0; i < Swap.PassMaterials.Num(); i++)
            {
                if (Swap.PassMaterials[i])
                {
                    // FIXME: every SetMaterial here and in the restore re-creates the mesh's render state, and Lumen then
                    // frees the mesh's cards: a colour camera in the same world loses its bounce light while this sensor
                    // captures (measured 2026-12-13; README_Thermal.md, "Known fault"; ADR-0055, addendum). The remedy is
                    // to stop swapping.
                    Mesh->SetMaterial(i, Swap.PassMaterials[i]);
                    ++StageClock.SetMaterials;
                }
            }
        }
        WalkSetMs = (FPlatformTime::Seconds() - SetStart) * 1000.0;
    }

    // ADR-0027 2b: this walk is this sensor's COMPLETE answer about who renders through what, so
    // an entry it did not touch is an actor that STOPPED resolving to that class/type — retagged,
    // or its library binding changed — and its unpinned member level goes with its MID. (An actor
    // merely HIDDEN is not one of them: the sweep treats present-but-invisible as seen, because
    // the loop above skips invisible meshes and a hide is not a statement about temperature.)
    // There is no "stopped being a member" event to drive an incremental removal, which is why the
    // sweep is the complement of a full walk rather than a notification.
    {
        const double WalkMs = (FPlatformTime::Seconds() - WalkStart) * 1000.0;
        StageClock.Add(RS::Thermal::EStage::SwapWalk, WalkMs - WalkSetMs - TrueDepthMs);   // true_depth books its own
        StageClock.Add(RS::Thermal::EStage::SwapSet, WalkSetMs);
        SweepFoldStart = FPlatformTime::Seconds();
    }
    //
    // ORDERING. A member MID minted above got its BaseT_C from a level created DURING this walk,
    // which the deferral below has not seeded yet; FlushMIDsMintedDuringWalk performs that push
    // after the seed. Everything already standing was pushed by PushPerActorEnvironmentToMIDs at
    // the TOP of this function, i.e. from levels advanced before this walk — one capture of lag on
    // a change, as for every other MID pool.
    SweepMemberMIDs(/*bAfterFullWalk=*/true);

    // ADR-0055: a twin this walk did not use goes, as a member instance does (the walk is world-wide, so a twin in
    // use stays from capture to capture). One made again later copies its checked instance's values afresh.
    for (auto It = UncheckedTwins.CreateIterator(); It; ++It)
    {
        if (!TwinsUsedThisWalk.Contains(It->Key.Get())) { It.RemoveCurrent(); }
    }
    for (auto It = DepthShiftTwins.CreateIterator(); It; ++It)
    {
        if (!DepthShiftTwinsUsedThisWalk.Contains(It->Key.Get())) { It.RemoveCurrent(); }
    }
    LogDepthShiftSlots(DepthShiftSlotsThisWalk);

    // Fold the render set HERE: the walk above has minted every member this frame resolves
    // and the sweep has just dropped every one it does not, so `MemberMIDs` is now exactly this
    // capture's set. Folding at the top of this function (where it was) described the PREVIOUS
    // frame — the instrument reported a residency that was one capture stale, which is worse than
    // reporting none because it looks right.
    FoldRenderSetAfterWalk();
    }   // <- the deferral releases HERE, after the walk: a deferred cold start (an inline or member
        //    MID minted in the swap loop above) seeds, and those MIDs then get their
        //    BaseT_C / PatternMean replay.
    StageClock.Add(RS::Thermal::EStage::SweepFold, (FPlatformTime::Seconds() - SweepFoldStart) * 1000.0);

    // Report what the swap could not legally paint. Warned once per
    // (material, usage) pair rather than per component — a foliage scene has thousands
    // of them, and the defect is a property of the ASSET, not of any one component.
    if (UnsupportedUsageCounts.Num() > 0 && ThermalPassMat)
    {
        static TSet<FString> ReportedOnce;
        for (const TPair<EMaterialUsage, int32>& Pair : UnsupportedUsageCounts)
        {
            const FString UsageName = ThermalUsageName(Pair.Key);
            const FString Key = FString::Printf(TEXT("%s|%s"), *GetNameSafe(ThermalPassMat), *UsageName);
            if (ReportedOnce.Contains(Key)) { continue; }
            ReportedOnce.Add(Key);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material]: %d visible component(s) need material usage '%s', which "
                     "'%s' does not declare. UE renders those with the DEFAULT material, so this "
                     "capture's values for them are MEANINGLESS (they decode the default material's "
                     "output as thermal). Enable that usage on the material and re-save it — the "
                     "permutation is cook-time, so a runtime fix is not possible."),
                Pair.Value, *UsageName, *GetNameSafe(ThermalPassMat));
        }
    }

    // The swap is in place and the component is set up for the pass: what it would draw now is what
    // the pass draws. THE FIRST-FRAME SHADER ROUNDS (RS ADR-0053, decision 10), once per recording,
    // here and not before the passes (MakesFirstFrameShaderRoundsItself): the swapped-in MIDs are on
    // the meshes only from this point, and the ask takes the materials the world's primitives
    // hold NOW (their own maps: the pass draws only dynamic instances of its material, which the
    // engine's call alone skips, RS ADR-0053 decision 9). The base skips its own rounds for this mode, so the wait is paid once;
    // the early ask at the sensor's start is unchanged. Editor builds only. With the true-depth check on, rounds for the
    // scene's own materials ran before the distance picture too (RenderTrueDepthPicture, RS ADR-0055).
    // NOTE: why the pass needs them: its output is DECODED AS DATA. Measured 2026-10-08 on
    // S12_Radiometry (512x512, a static plates scene, the map recording by itself from BeginPlay,
    // every tick) in a freshly started editor process, before thermal had any shader step: at the
    // captures of frames 0 and 1 the pass material's shader map held 0 shaders, and those frames
    // differed from the settled image on 38,988 px by up to 34.47 K (debug_material_type 0
    // everywhere, debug_emissivity at most 0.159 against 0.95: the fallback's output decoded as
    // emissivity and temperature). How many frames it takes is a race with the compile (two in that
    // run, three in others). With thermal's own step of then (a gather of what the pass draws and a
    // blocking EnsureIsComplete per incomplete material, here, which these rounds replace) frames
    // 0..5 were the settled image, 0 px. Not measured again with the rounds: the real-GPU test
    // below proves the pass material's shader map complete after the first capture, not the
    // pixels. A packaged build has every shader, and was right from frame 0 before either.
    // NOTE: what that old step's wait cost (not the rounds'; theirs is at
    // MakeFirstFrameShaderRoundsIfPending): on S12, 1.3 s the first time (the pass material's whole
    // map, 28 shaders, where on-demand drawing had only ever compiled 5) and 43 ms in the processes
    // after it (the shader cache had them; 2026-10-08), an empty shader cache not measured; on a
    // large outdoor map, 8 of the 431 materials the pass drew were
    // incomplete and the wait was 169 ms (date and shader cache state not recorded).
    // DEBT: a material that first renders LATER in a recording (the instances of a landscape proxy
    // streamed in, a scene material on a primitive spawned later) is drawn as the fallback until it
    // compiles: the rounds run at a recording's first frame only (RS ADR-0053, "What it does not
    // do"). The proper version asks when such a material first appears.
    // DEBT: a component that needs a usage flag M_ThermalPass lacks (the Warning above) is not
    // covered: in an editor the engine can add the flag at the draw and recompile the pass material
    // AFTER the rounds, and the fallback is drawn meanwhile. Plausible from the engine's usage-flag
    // path, NOT tested. The proper version has no such component: every usage flag a scene's
    // components need is saved on M_ThermalPass (the flags are cook-time), or the swap refuses the
    // component instead of warning.
    // Tests: RealisticSensors.Thermal.FirstFrameShaders.* (the real-GPU one names its command).
#if WITH_EDITOR
    MakeFirstFrameShaderRoundsIfPending(TimingInfo);
#endif

    // #96: landscapes can't be swapped per-capture — drive their permanent
    // M_ThermalLandscape for this pass via the MPC switch, then turn it off after.
    PushLandscapePassScalarsToMPC(/*bActive=*/true);

    // ADR-0014 (S09 slice-2): render the sun-POV depth shadow-map BEFORE our
    // capture, so the thermal material can sample it for per-pixel cast-shadow
    // Vis. Geometry-only and into a separate RT, so it's safely orderable here
    // (after ThermalPassActive=1, before CaptureScene). Opt-in per sensor.
    DrainGpuIntoStage(RS::Thermal::EStage::GpuPre);
    DrainGpuIntoStage(RS::Thermal::EStage::GpuSwap, /*bSendEndOfFrameUpdatesFirst=*/true);
    if (bThermalUsesSunShadowDepthMap && Config.ThermalSceneMPC && World)
    {
        if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            {
                RS_THERMAL_STAGE_SCOPE(StageClock, ShadowDepth);
                // ADR-0055: the check is off for the sun's view and on again after it, whatever path the render
                // takes. Every swapped mesh holds the pass material here, and the distance picture is THIS camera's:
                // with the check on, the sun's view would compare its own pixels with this camera's distances at the
                // same screen position and push them away, so swapped meshes would cast no shadow.
                // Test: RealisticSensors.Thermal.TrueDepth.OffForTheSunShadowMap.
                if (bTrueDepthCheckOn) { PushTrueDepthParams(false); }
                RenderSunShadowDepthMap(*ThermalSubsys, /*bDepthOnlyShowFlags=*/false);
                if (bTrueDepthCheckOn) { PushTrueDepthParams(true); }
            }
            DrainGpuIntoStage(RS::Thermal::EStage::GpuShadow);
        }
    }

    {
        RS_THERMAL_STAGE_SCOPE(StageClock, CaptureThermal);
        RenderCapturePass();
    }
    DrainGpuIntoStage(RS::Thermal::EStage::GpuThermal);

    // ADR-0023: gated material-id pass. Materials are still swapped and the landscape
    // pass still active, so re-capturing with bEmitMaterialId=1 renders each slot's
    // MaterialTypeId (flat emissive) into a second RT. Off by default → zero extra
    // pass.
    // NOTE: the id is written by M_ThermalPass, not by MF_ThermalEncode: its scalar
    // bEmitMaterialId puts MaterialTypeId in place of that function's result, and only
    // the swapped MIDs carry it. A landscape (M_ThermalLandscape) goes through
    // MF_ThermalEncode too but has neither scalar, so it draws its normal thermal R=ε in
    // this pass: untyped (1) where ε is 0.5 or more, else background (0). Acceptable (it
    // has no library material type), but not a true "untyped" tag. Give its material the
    // two scalars if a scene needs it id-tagged.
    if (ThermalIdRT && ThermalIdAsyncReadback && WantsMaterialIdPass())
    {
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, IdPass);
            SetEmitMaterialIdOnAllMIDs(1.0f);
            TextureTarget = ThermalIdRT;
            // A camera cut, as the temperature picture's render is (every render of a sensor that asks is one:
            // CutsCameraOnEveryRender), so both pictures of the frame are made under the same conditions. Until
            // 2026-11-23 this render was not a cut and culled on the occlusion results the first had just issued:
            // the arrangement a two-draw segmentation capture's second draw had when a consumer's scene showed it
            // reading another surface than its first (RS ADR-0023, 2026-11-23; ADR-0052 decision 9). Test:
            // RealisticSensors.CameraSensor.FirstRenderCut.ThermalBothModes.
            RenderCapturePass();
        }
        DrainGpuIntoStage(RS::Thermal::EStage::GpuId);
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, IdPass);
            // NOTE: accounting only — a refused enqueue is told to the rendezvous (EnqueueSlotReadback);
            // what is rendered, encoded and written when it queues is unchanged.
            EnqueueSlotReadback(*ThermalIdAsyncReadback, ThermalIdRT, TimingInfo);
            SetEmitMaterialIdOnAllMIDs(0.0f);
            TextureTarget = ThermalDataRT;
        }
    }

    PushLandscapePassScalarsToMPC(/*bActive=*/false);

    // Restore materials
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, SwapRestore);
        for (const FMaterialSwap& Swap : MaterialSwaps)
        {
            if (UMeshComponent* Mesh = Swap.Mesh.Get())
            {
                for (int32 i = 0; i < Swap.OriginalMaterials.Num(); i++)
                {
                    Mesh->SetMaterial(i, Swap.OriginalMaterials[i]);
                    ++StageClock.SetMaterials;
                }
            }
        }
    }

    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Enqueue);
        // NOTE: accounting only — a refused enqueue is told to the rendezvous (EnqueueSlotReadback);
        // what is rendered, encoded and written when it queues is unchanged.
        EnqueueSlotReadback(*ThermalDataAsyncReadback, ThermalDataRT, TimingInfo);
    }
    DrainGpuIntoStage(RS::Thermal::EStage::GpuRestore, /*bSendEndOfFrameUpdatesFirst=*/true);

    // Restore capture state
    ShowFlags = SavedShowFlags;
    PrimitiveRenderMode = SavedPRM;
    TextureTarget = SavedTarget;
    PostProcessSettings.WeightedBlendables.Array = MoveTemp(SavedBlendables);
    ShowOnlyComponents = MoveTemp(SavedShowOnly);
    HiddenComponents = MoveTemp(SavedHidden);

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("ThermalSensor[material]: Captured pass (%d mesh swaps, fallback=%s)"),
        MaterialSwaps.Num(),
        *UEnum::GetValueAsString(Config.UntaggedFallback));
}

// ============================================================================
// Branch mode (EThermalSourceMode::Branch)
// ============================================================================

namespace
{
    /** One world's branch mode: the rows every branch-mode sensor of it shares (an object carries one number for the
     *  world), and every component a sensor's resolve walked, so a number that is not the world's is put right. */
    struct FBranchWorld
    {
        RS::Thermal::Branch::TWorldRows<TObjectKey<UPrimitiveComponent>, TObjectKey<UThermalSensor>> Rows;
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> Components;
        /** The components with a see-through slot whose custom depth branch mode switched on (it was off), so the
         *  world's last branch-mode sensor to leave switches each off again. */
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> CustomDepthOn;
        /** The private copies branch mode set on slots (EnsureBranchPrivateCopy), with the material each replaced, so
         *  the world's last branch-mode sensor to leave puts each slot's own material back and lets the copy go. */
        struct FPrivateCopy
        {
            TWeakObjectPtr<UMeshComponent> Mesh;
            int32 Slot = 0;
            TWeakObjectPtr<UMaterialInterface> Original;
            TWeakObjectPtr<UMaterialInstanceDynamic> Copy;
        };
        TArray<FPrivateCopy> PrivateCopies;
    };
    TMap<TObjectKey<UWorld>, FBranchWorld> GBranchWorlds;

    FBranchWorld& BranchWorldOf(UWorld& World)
    {
        // A world that has gone without its sensors leaving (a crash path, a test's torn-down world) is dropped here.
        for (auto It = GBranchWorlds.CreateIterator(); It; ++It)
        {
            if (!It.Key().ResolveObjectPtr()) { It.RemoveCurrent(); }
        }
        return GBranchWorlds.FindOrAdd(&World);
    }

    /** The sensor whose index and values the tables hold now: the tables are two assets of the plugin, so one pair
     *  serves every sensor of the process, and each writes its own before its own capture. */
    TWeakObjectPtr<UThermalSensor> GBranchTableWriter;

    static_assert(RS::Thermal::Branch::HeatSourceSlots == UThermalWorldSubsystem::MaxHeatSourceSlots,
                  "a line holds as many heat sources as material mode's heat-source texture");

    /** Every private copy branch mode made (EnsureBranchPrivateCopy), so its log line tells its own copy from a dynamic
     *  instance the game put on the slot. */
    TSet<TObjectKey<UMaterialInstanceDynamic>> GBranchPrivateCopies;

    /** The texture parameter of a heat-pattern texture: M_ThermalPass's, and MF_ThermalSide's. */
    const FName BranchTextureParameter(TEXT("ThermalDataTex"));

    const TCHAR* const BranchIndexPath  = TEXT("/RealisticSensors/Rendering/RT_ThermalBranchIndex.RT_ThermalBranchIndex");
    const TCHAR* const BranchValuesPath = TEXT("/RealisticSensors/Rendering/RT_ThermalBranchValues.RT_ThermalBranchValues");

    /** The user flags a view at At takes from the world's post-process volumes, before a capture's own settings:
     *  the engine's blend sets the field from each volume whose weight at the view is above 0 and that overrides it, in
     *  ascending priority order (the order the world keeps them in), so the last such one wins (UWorld.cpp,
     *  DoPostProcessVolume; FSceneView::OverridePostProcessSettings, SET_PP). A bound volume counts inside and within
     *  its blend radius outside, as in the engine (RS::Thermal::Branch::VolumeWeightAt).
     *  @param World  The capture's world.
     *  @param At     The capture's location.
     *  @return The user flags the volumes give a view there (0 with none). */
    int32 VolumeUserFlagsAt(const UWorld& World, const FVector& At)
    {
        int32 Flags = 0;
        for (IInterface_PostProcessVolume& Volume : World.GetPostProcessVolumeIterator())
        {
            const FPostProcessVolumeProperties P = Volume.GetProperties();
            if (!P.Settings || !P.Settings->bOverride_UserFlags) { continue; }
            float Distance = 0.0f;
            if (P.bIsEnabled && !P.bIsUnbound) { Volume.EncompassesPoint(At, 0.0f, &Distance); }
            if (RS::Thermal::Branch::VolumeWeightAt(P.bIsEnabled, P.bIsUnbound, P.BlendWeight, P.BlendRadius, Distance)
                <= 0.0f)
            {
                continue;
            }
            Flags = P.Settings->UserFlags;
        }
        return Flags;
    }
}

TSharedRef<FJsonObject> UThermalSensor::BranchLeftOutJson(const UWorld& World)
{
    TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    TArray<TSharedPtr<FJsonValue>> Sensors;
    for (TObjectIterator<UThermalSensor> It; It; ++It)
    {
        const UThermalSensor* Sensor = *It;
        if (Sensor->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) || !Sensor->IsRegistered()
            || Sensor->GetWorld() != &World || Sensor->Config.SourceMode != EThermalSourceMode::Branch)
        {
            continue;
        }
        TSharedRef<FJsonObject> One = MakeShared<FJsonObject>();
        One->SetStringField(TEXT("sensor"), FString::Printf(TEXT("%s.%s"), *GetNameSafe(Sensor->GetOwner()), *Sensor->GetName()));
        One->SetBoolField(TEXT("resolved"), Sensor->BranchRowsMatchWorld(World));
        TArray<TSharedPtr<FJsonValue>> List;
        for (const FBranchLeftOutEntry& E : Sensor->BranchLeftOutList)
        {
            TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("object"), E.Object);
            Entry->SetStringField(TEXT("material"), E.Material);
            Entry->SetStringField(TEXT("reason"), E.Reason);
            List.Add(MakeShared<FJsonValueObject>(Entry));
        }
        One->SetArrayField(TEXT("left_out"), List);
        Sensors.Add(MakeShared<FJsonValueObject>(One));
    }
    Root->SetArrayField(TEXT("sensors"), Sensors);
    return Root;
}

bool UThermalSensor::ApplyBranchLaunchSwitch()
{
    if (Config.SourceMode != EThermalSourceMode::Material || CVarThermalBranchReplacesMaterial.GetValueOnGameThread() == 0)
    {
        return false;
    }
    Config.SourceMode = EThermalSourceMode::Branch;
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("ThermalSensor[branch] %s: asked for material mode; rs.Thermal.Branch.ReplacesMaterialMode=1 runs it in ")
        TEXT("branch mode instead (a test switch)."), *GetName());
    return true;
}

void UThermalSensor::ResetBranchRows()
{
    BranchCells = RS::Thermal::Branch::FSensorCells();
    BranchIndexTexels.Reset();
    BranchIndexGeneration.Reset();
    bBranchIndexUnwritten = true;
    BranchLineMIDs.Reset();
    BranchLineKeys.Reset();
    BranchLineOf.Reset();
    BranchFreeLines.Reset();
    BranchLeftOut.Reset();
    BranchDrawn.Reset();
    BranchHidden.Reset();
    BranchUnvisited.Reset();
    BranchLeftOutList.Reset();
    BranchHeatTexels.Reset();
    BranchStates.Reset();
    BranchActorStates.Reset();
    BranchActorHashes.Reset();
    bBranchStatesValid = false;
    BranchTouchedActors.Reset();
    MarkBranchRowsDirty(TEXT("the rows were reset"));
}

void UThermalSensor::LeaveBranchWorld()
{
    // Out of the world's rows: its components' states describe rows it no longer holds, so the next resolve is a full
    // one (it hands every component to the world again).
    bBranchStatesValid = false;
    MarkBranchRowsDirty(TEXT("the sensor left the world's rows"));
    if (GBranchTableWriter.Get() == this) { GBranchTableWriter.Reset(); }
    UWorld* World = GetWorld();
    FBranchWorld* Shared = World ? GBranchWorlds.Find(World) : nullptr;
    if (!Shared) { return; }
    Shared->Rows.RemoveSensor(this);
    // The last one out: the world's rows go. Its objects keep their numbers until the next sensor's resolve puts each
    // one it walks right (every component of the world), and its index picture reads the defaults on every row it
    // gives no key. The custom depth it switched on goes off again, and each slot it gave a private copy gets its own
    // material back (the copy, which no one holds then, goes with the next garbage collection), so a world with no
    // branch-mode sensor draws as it did before one came. A slot that holds another material by then (the game set
    // one) is left as it is.
    if (Shared->Rows.IsEmpty())
    {
        for (const auto& Pair : Shared->CustomDepthOn)
        {
            if (UPrimitiveComponent* Prim = Pair.Value.Get()) { Prim->SetRenderCustomDepth(false); }
        }
        int32 Restored = 0;
        for (const FBranchWorld::FPrivateCopy& P : Shared->PrivateCopies)
        {
            UMeshComponent* const Mesh = P.Mesh.Get();
            UMaterialInstanceDynamic* const Copy = P.Copy.Get();
            if (Copy) { GBranchPrivateCopies.Remove(Copy); }
            if (Mesh && Copy && Mesh->GetMaterial(P.Slot) == Copy)
            {
                Mesh->SetMaterial(P.Slot, P.Original.Get());
                ++Restored;
            }
        }
        if (Shared->PrivateCopies.Num() > 0)
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: the world's last branch-mode sensor left: %d of %d private copies let go, ")
                TEXT("their slots' own materials back."), *GetName(), Restored, Shared->PrivateCopies.Num());
        }
        GBranchWorlds.Remove(World);
    }
}

void UThermalSensor::UpdateBranchWorldRows(UWorld& World)
{
    using namespace RS::Thermal::Branch;
    FBranchWorld& Shared = BranchWorldOf(World);
    if (Shared.Rows.IsDirty())
    {
        TArray<TPair<TObjectKey<UPrimitiveComponent>, int32>> Changed;
        const int32 Full = Shared.Rows.Recompute(Changed);
        // Written only where a component's number is not the world's: SetCustomPrimitiveDataFloat updates the
        // primitive's data on the render thread (no render state is made again). Every component a resolve walked is
        // checked, so a number left from an earlier set of rows (a sensor gone, a planted one) is put right too.
        const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
        int32 Rewritten = 0;
        for (auto It = Shared.Components.CreateIterator(); It; ++It)
        {
            UPrimitiveComponent* Prim = It.Value().Get();
            if (!Prim)
            {
                It.RemoveCurrent();
                continue;
            }
            const int32 Row = Shared.Rows.RowOfObject(It.Key());
            const TArray<float>& Data = Prim->GetCustomPrimitiveData().Data;
            const float Current = Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f;
            if (Current != static_cast<float>(Row))
            {
                Prim->SetCustomPrimitiveDataFloat(RowSlot, static_cast<float>(Row));
                ++Rewritten;
            }
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[branch] %s: the world's rows handed out: %d rows, %d component(s) rewritten (row slot %d)."),
            *GetName(), Shared.Rows.NumRows() - 1, Rewritten, RowSlot);
        if (Full > 0)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("ThermalSensor[branch] %s: the table has no row left (%d rows) for %d component(s); they draw their ")
                TEXT("kind's values."), *GetName(), TableRows, Full);
        }
    }
    if (!BranchIndexGeneration.IsSet() || BranchIndexGeneration.GetValue() != Shared.Rows.GetGeneration())
    {
        BranchIndexTexels = BranchCells.BuildTexels([&Shared, this](int32 Row)
        {
            return Shared.Rows.SensorKeyOfRow(Row, this);
        });
        BranchIndexGeneration = Shared.Rows.GetGeneration();
        bBranchIndexUnwritten = true;
    }
}

UMaterialInstanceDynamic* UThermalSensor::EnsureBranchPrivateCopy(UMeshComponent& Mesh, int32 Slot, UTexture& Texture)
{
    UMaterialInterface* Current = Mesh.GetMaterial(Slot);
    if (!Current) { return nullptr; }
    UMaterialInstanceDynamic* Copy = Cast<UMaterialInstanceDynamic>(Current);
    // A dynamic instance on the slot already (this sensor's copy, or one the game made) takes the texture itself: the
    // engine refuses a dynamic instance as a parent (MaterialInstance.cpp, SetParentInternal), so a copy of it would
    // have none and draw the default material in every view, and the game's own parameters would be lost with it. The
    // texture parameter belongs to the switch's thermal side, so no other view draws it.
    if (!Copy)
    {
        Copy = UMaterialInstanceDynamic::Create(Current, &Mesh);
        if (!Copy) { return nullptr; }
        Copy->SetFlags(RF_Transient);
        GBranchPrivateCopies.Add(Copy);
        Mesh.SetMaterial(Slot, Copy);
        if (UWorld* const World = Mesh.GetWorld())
        {
            BranchWorldOf(*World).PrivateCopies.Add({ &Mesh, Slot, Current, Copy });
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[branch] %s: made a private copy of '%s' for %s.%s[%d], for its heat-pattern texture '%s' ")
            TEXT("(once: the copy stays on the slot while a branch-mode sensor is in the world)."), *GetName(),
            *Current->GetPathName(),
            *GetNameSafe(Mesh.GetOwner()), *Mesh.GetName(), Slot, *Texture.GetName());
    }
    UTexture* Has = nullptr;
    if (!Copy->GetTextureParameterValue(FHashedMaterialParameterInfo(BranchTextureParameter), Has) || Has != &Texture)
    {
        Copy->SetTextureParameterValue(BranchTextureParameter, &Texture);
        if (!GBranchPrivateCopies.Contains(Copy))
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: set the heat-pattern texture '%s' on the dynamic instance %s.%s[%d] already ")
                TEXT("holds ('%s'), its parameters kept."), *GetName(), *Texture.GetName(), *GetNameSafe(Mesh.GetOwner()),
                *Mesh.GetName(), Slot, *GetPathNameSafe(Copy->Parent));
        }
    }
    return Copy;
}

bool UThermalSensor::LoadBranchTables()
{
    if (BranchTablesState != 0) { return BranchTablesState > 0; }
    using namespace RS::Thermal::Branch;
    BranchIndexRT  = LoadObject<UTextureRenderTarget2D>(nullptr, BranchIndexPath);
    BranchValuesRT = LoadObject<UTextureRenderTarget2D>(nullptr, BranchValuesPath);
    // NOTE: the size is read back, never assumed: an unattended editor clamped a render target above 2048 silently when
    // it was made, and a table resized at runtime read zero everywhere (the material keeps the old
    // size), so a wrong one is refused here and the tables are never resized.
    FString Why;
    if (!BranchIndexRT || !BranchValuesRT)
    {
        Why = TEXT("a table asset is missing (run Content/Python/thermal_branch_build.py)");
    }
    else if (BranchIndexRT->SizeX != IndexColumns || BranchIndexRT->SizeY != TableRows
             || BranchIndexRT->GetFormat() != PF_R32_FLOAT)
    {
        Why = FString::Printf(TEXT("the index is %dx%d %s, not %dx%d R32F"), BranchIndexRT->SizeX, BranchIndexRT->SizeY,
                              GetPixelFormatString(BranchIndexRT->GetFormat()), IndexColumns, TableRows);
    }
    else if (BranchValuesRT->SizeX != LineTexels || BranchValuesRT->SizeY != TableRows
             || BranchValuesRT->GetFormat() != PF_A32B32G32R32F)
    {
        Why = FString::Printf(TEXT("the values are %dx%d %s, not %dx%d RGBA32F"), BranchValuesRT->SizeX,
                              BranchValuesRT->SizeY, GetPixelFormatString(BranchValuesRT->GetFormat()), LineTexels,
                              TableRows);
    }
    else if (!BranchIndexRT->GameThread_GetRenderTargetResource() || !BranchValuesRT->GameThread_GetRenderTargetResource())
    {
        Why = TEXT("a table has no render resource");
    }
    if (!Why.IsEmpty())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[branch] %s: %s. This sensor draws NO thermal picture until it is fixed: a table it cannot ")
            TEXT("write reads 0 everywhere, which decodes as 0 C and emissivity 0."), *GetName(), *Why);
        BranchTablesState = -1;
        return false;
    }
    BranchTablesState = 1;
    return true;
}

void UThermalSensor::ResolveBranchRows(UWorld& World, const TSet<TObjectKey<AActor>>* OnlyActors)
{
    using namespace RS::Thermal::Branch;
    FBranchWorld& Shared = BranchWorldOf(World);
    // Walk only the actors told of a change (OnlyActors), every other component kept as the last resolve left it
    // (BranchStates): the result is a full resolve's, at the cost of those actors' components alone
    // (RealisticSensors.Thermal.BranchMode.ChangedActorsOnly). Without states to keep, every actor is walked.
    const bool bPartial = OnlyActors && bBranchStatesValid;
    TMap<TObjectKey<UPrimitiveComponent>, FString> KeyOf;   // this resolve's view of the objects, for the world's rows

    RefreshMaterialTypeReverseMap();
    TMap<FString, UMaterialInstanceDynamic*> ActorNameToMID;
    ActorNameToMID.Reserve(ActorMIDBindings.Num());
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (Binding.MID && Binding.Actor.IsValid()) { ActorNameToMID.Add(Binding.ActorName, Binding.MID); }
    }
    FVector SunDirToward = FVector::ZeroVector;
    const UThermalWorldSubsystem* Subsys = World.GetSubsystem<UThermalWorldSubsystem>();
    if (Subsys)
    {
        if (const UThermalObjectComponent* Sun = Subsys->FindDirectionalSource())
        {
            SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
        }
    }

    // Lines: one per pass instance an object or a default reads. A pass instance keeps its line across resolves, and a
    // line is freed only when no row reads it any more (the end of this function), so a row a hidden component keeps
    // still reads its own value set. A new instance takes the lowest free line, else the next one; with none left it
    // gets INDEX_NONE (counted in LinesLost): its surfaces then draw their kind's values.
    int32 LinesLost = 0;
    auto LineFor = [this, &LinesLost](UMaterialInstanceDynamic* MID) -> int32
    {
        if (!MID) { return 0; }
        const TObjectKey<UMaterialInstanceDynamic> Key(MID);
        if (const int32* Found = BranchLineOf.Find(Key)) { return *Found; }
        if (BranchFreeLines.Num() == 0 && 1 + BranchLineMIDs.Num() >= TableRows)
        {
            ++LinesLost;
            return INDEX_NONE;
        }
        int32 Line;
        if (BranchFreeLines.Num() > 0)
        {
            Line = BranchFreeLines[0];
            BranchFreeLines.RemoveAt(0);
            BranchLineMIDs[Line - 1] = MID;
            BranchLineKeys[Line - 1] = Key;
        }
        else
        {
            BranchLineMIDs.Add(MID);
            BranchLineKeys.Add(Key);
            Line = BranchLineMIDs.Num();   // line 0 is the scene line
        }
        BranchLineOf.Add(Key, Line);
        return Line;
    };

    // Row 0, per column: what a slot resolves to with no actor-level value set: the library type's instance (rung 3),
    // else the ambient one (Ambient, and StencilClass with no class). Column 1 + i is library type i (the scene tool
    // writes it the same way). Hide: a mesh none of whose slots has a value set is not drawn at all (it is off the drawn
    // list, which the capture draws alone in hide mode, as material mode's show-only list leaves it out), so what is
    // behind it shows; an untagged slot of a
    // mesh that is drawn reads line 0 and draws background (material mode draws such a slot with its own material).
    FSensorCells& Index = BranchCells;
    Index.BeginResolve();
    const bool bHide = Config.UntaggedFallback == EUntaggedFallback::Hide;
    // A default with no line left draws background (SetDefault keeps 0 for INDEX_NONE): there is no kind to fall to.
    Index.SetDefault(0, bHide ? 0 : LineFor(AmbientFallbackMID));
    TArray<FName> ColumnTypes;
    ColumnTypes.Add(NAME_None);
    if (Config.MaterialLibrary)
    {
        for (const FMaterialTypeEntry& E : Config.MaterialLibrary->Types)
        {
            const int32 Column = ColumnTypes.Num();
            ColumnTypes.Add(E.TypeName);
            if (Column >= IndexColumns) { continue; }
            const TObjectPtr<UMaterialInstanceDynamic>* M = MaterialTypeMIDs.Find(E.TypeName);
            Index.SetDefault(Column, (M && *M) ? LineFor(*M) : (bHide ? 0 : LineFor(AmbientFallbackMID)));
        }
        if (ColumnTypes.Num() > IndexColumns && !BranchReported.Contains(TEXT("columns")))
        {
            BranchReported.Add(TEXT("columns"));
            UE_LOG(LogRealisticSensors, Error,
                TEXT("ThermalSensor[branch] %s: the library has %d types, the table %d columns: a material of type %d or ")
                TEXT("later draws as background."), *GetName(), ColumnTypes.Num() - 1, IndexColumns, IndexColumns - 1);
        }
    }

    // The walk: material mode's per-slot decision (ResolveMIDForMesh, ResolvePerSlotMID, EnsureMemberMID), written as
    // a row instead of a material. Its member mints are deferred exactly as the swap walk's are.
    const double ResolveStart = FPlatformTime::Seconds();
    MemberComponentsThisWalk.Reset();
    BranchLeftOut.Reset();
    BranchLeftOutList.Reset();
    BranchDrawn.Reset();
    BranchHidden.Reset();
    // The components' states: a full resolve walks every actor afresh; a partial one forgets the states of the actors'
    // components it walks (a component an actor lost goes with them) and keeps every other.
    if (!bPartial)
    {
        BranchStates.Reset();
        BranchActorStates.Reset();
    }
    else
    {
        for (const TObjectKey<AActor>& Actor : *OnlyActors)
        {
            if (const TArray<TObjectKey<UPrimitiveComponent>>* Keys = BranchActorStates.Find(Actor))
            {
                for (const TObjectKey<UPrimitiveComponent>& K : *Keys) { BranchStates.Remove(K); }
                BranchActorStates.Remove(Actor);
            }
        }
    }
    FBranchComponentState* State = nullptr;                   // the walked component's state
    TArray<TObjectKey<UPrimitiveComponent>> WalkedNow;        // the components this resolve walked, in walk order
    int32 ActorsWalked = 0;
    int32 Components = 0, Numbered = 0, Hidden = 0, Conflicts = 0;
    TArray<FString> NonSurfaceNames;     // the first components kept out as no surface, as actor.component (why)
    int32 NonSurfaces = 0, HideUntagged = 0;
    TArray<FString> TaggedNonSurfaceNames;   // the first of them whose actor is tagged or labelled
    int32 TaggedNonSurfaces = 0;
    int32 LightLikeSlots = 0;            // light-like slots of drawn surfaces, drawing nothing through their switch
    TArray<FString> LightLikeNames;      // the first of them, as actor.component[slot]
    const FString LabelPrefix = USensorWorldSubsystem::ResolveLabelTagPrefix(this).TrimStartAndEnd();
    TArray<FString> UnswitchedNames;     // the first materials with no switch, by path
    TArray<FString> LeftOutNames;        // the first components left out, as actor.component
    TArray<FString> SeeThroughNames;     // the first see-through slots drawn solid, as actor.component[slot] (material)
    int32 SeeThroughSlots = 0;
    TArray<FString> SeeThroughLeftOut;   // the first see-through materials that cannot be drawn solid, and why
    TArray<FString> LandscapeMaterials;  // the landscape's own thermal materials, by path
    int32 LandscapeThermal = 0;          // landscape components drawn with them
    int32 TerrainDrawn = 0;              // components of terrains drawn through the switch of an ordinary material
    TMap<FString, int32> MissingUsage;   // "material path|usage" -> components that need it
#if WITH_EDITORONLY_DATA
    TMap<const UMaterial*, TArray<EMaterialProperty>> ConstantPins;   // switched pins that still compile a constant
    TMap<const UMaterial*, TArray<EMaterialProperty>> UnfedPins;      // switched pins the switch does not feed
    TMap<const UMaterial*, FString> LandscapeDirectReads;              // a landscape material's direct collection read
#endif
    // A left-out component is off the drawn list (BranchDrawn), so on the capture's hidden list (BranchHidden), and on
    // the left-out list with its material and why
    // (BranchLeftOutList, read on request: BranchLeftOutJson). One the capture would not draw anyway
    // (CouldBeDrawnBy) is neither counted nor named in the Warning: it names real surfaces only. Nor is one kept out on
    // purpose (bFault false: not a surface, or untagged in hide mode): those are told in a Log line of their own.
    int32 LeftOutCounted = 0, LeftOutNotDrawn = 0;
    auto LeaveOut = [&State, &LeftOutNames, &LeftOutCounted, &LeftOutNotDrawn](UPrimitiveComponent* Prim, const bool bDrawable,
                                                                             const UMaterialInterface* Material,
                                                                             const FString& Why, const bool bFault)
    {
        State->bLeftOut = true;
        State->LeftOut = FBranchLeftOutEntry{
            FString::Printf(TEXT("%s.%s"), *GetNameSafe(Prim->GetOwner()), *Prim->GetName()), GetPathNameSafe(Material),
            bDrawable ? Why : Why + TEXT(" (and the capture would not draw it anyway)") };
        if (!bFault) { return; }
        if (!bDrawable)
        {
            ++LeftOutNotDrawn;
            State->bLeftOutNotDrawn = true;
        }
        else
        {
            State->bLeftOutCounted = true;
            if (++LeftOutCounted <= 8)
            {
                LeftOutNames.Add(FString::Printf(TEXT("%s.%s"), *GetNameSafe(Prim->GetOwner()), *Prim->GetName()));
            }
        }
        // A left-out component gets no key from this sensor: it is not drawn here, and a row it kept would block that
        // row's reuse (the world gives it row 0 unless another sensor draws it).
    };
    {
        FLevelColdStartDeferral ColdStartDeferral(this);
        for (TActorIterator<AActor> It(&World); It; ++It)
        {
            const TObjectKey<AActor> ActorKey(*It);
            if (bPartial && !OnlyActors->Contains(ActorKey)) { continue; }
            ++ActorsWalked;
            TArray<UPrimitiveComponent*> Prims;
            (*It)->GetComponents<UPrimitiveComponent>(Prims);
            const bool bActorBound = ActorNameToMID.Contains(It->GetName());
            for (UPrimitiveComponent* Prim : Prims)
            {
                if (!Prim) { continue; }
                // Its state, which everything the walk decides for it goes into (a pointer into BranchStates, valid
                // until the next component's is added).
                const TObjectKey<UPrimitiveComponent> PrimKey(Prim);
                State = &BranchStates.Add(PrimKey);
                State->Prim = Prim;
                State->Owner = ActorKey;
                BranchActorStates.FindOrAdd(ActorKey).Add(PrimKey);
                WalkedNow.Add(PrimKey);
                bool bDrawable = CouldBeDrawnBy(*Prim, *this);
                // Not a surface (an effect, a sprite, the sky, a light-like material: Thermal/ThermalNonSurface.h): kept
                // out whatever its material carries, so what is behind it shows, or the sky model.
                if (const TCHAR* const NotSurface = RS::Thermal::NonSurfaceReason(*Prim))
                {
                    TArray<UMaterialInterface*> Used;
                    Prim->GetUsedMaterials(Used);
                    Used.Remove(nullptr);
                    LeaveOut(Prim, bDrawable, Used.Num() > 0 ? Used[0] : nullptr, NotSurface, false);
                    // One whose actor carries a thermal value set or a label was meant as an object: its tag does not
                    // make it a surface, and that is told in a Warning. Marked not a surface on purpose, or a pure
                    // effect, sprite or sky: a Log line.
                    const bool bMarked = Prim->ComponentHasTag(RS::Thermal::NotSurfaceTag)
                                      || It->ActorHasTag(RS::Thermal::NotSurfaceTag);
                    bool bTaggedOrLabelled = bActorBound;
                    for (const FName& Tag : It->Tags)
                    {
                        bTaggedOrLabelled |= !LabelPrefix.IsEmpty() && Tag.ToString().StartsWith(LabelPrefix);
                    }
                    if (!bDrawable) { continue; }
                    const FString Named = FString::Printf(TEXT("%s.%s (%s)"), *GetNameSafe(Prim->GetOwner()),
                                                          *Prim->GetName(), NotSurface);
                    if (bTaggedOrLabelled && !bMarked)
                    {
                        if (++TaggedNonSurfaces <= 8) { TaggedNonSurfaceNames.Add(Named); }
                    }
                    else if (++NonSurfaces <= 8)
                    {
                        NonSurfaceNames.Add(Named);
                    }
                    continue;
                }
                // A landscape draws its thermal look through the switch when its material is built on the plugin's
                // landscape functions (MF_Thermalize, MF_ThermalEnvT) and reads every value of the scene through
                // MF_ThermalScene (the scene tool routes a landscape material's own reads there): the view's flag turns
                // the thermal look on, and the terrain's values come from the table's scene line
                // (ComputeLandscapePassValues), not from MPC_ThermalScene, which branch mode does not write for it.
                // Such a material references the values table. A terrain whose ordinary material the scene tool gave the
                // switch (it carries the column parameter, which none of the plugin's landscape materials does) is drawn
                // below as any switched surface is, with a value set of its own (ResolveTerrainMID). One that is
                // neither would draw its own look, decoded as numbers: it is left out and counted with the other
                // left-out surfaces. (A landscape's Nanite component is drawn the same way as its landscape components;
                // its collision draws nothing.)
                bool bTerrain = false;               // a switched terrain: drawn below with TerrainMats
                TArray<UMaterialInterface*> TerrainMats;
                if (Prim->GetClass()->GetName().Contains(TEXT("Landscape")))
                {
                    // The materials it draws with: a landscape component's are its material instances (the engine's
                    // GetUsedMaterials adds its mobile ones, never drawn here); any other's, all it uses. A landscape
                    // component whose Nanite mesh is active is not drawn at all (the Nanite component is; the engine
                    // takes it out of the main pass, FLandscapeComponentSceneProxy::GetViewRelevance), so it is
                    // neither counted nor named.
                    TArray<UMaterialInterface*> LandMats;
                    bool bLandDrawable = bDrawable;
                    if (const ULandscapeComponent* Land = Cast<ULandscapeComponent>(Prim))
                    {
                        for (UMaterialInstanceConstant* MI : Land->MaterialInstances) { if (MI) { LandMats.Add(MI); } }
                        bLandDrawable = bDrawable && !Land->IsNaniteActive();
                    }
                    else
                    {
                        Prim->GetUsedMaterials(LandMats);
                        LandMats.Remove(nullptr);
                    }
                    if (LandMats.Num() == 0) { continue; }
                    float Ignored = 0.0f;
                    bTerrain = LandMats.ContainsByPredicate([&Ignored](const UMaterialInterface* M)
                        { return M->GetScalarParameterValue(FHashedMaterialParameterInfo(ColumnParameterName()), Ignored); });
                    UMaterialInterface* const NotThermal = bTerrain ? nullptr : FirstNotReferencing(LandMats, BranchValuesRT);
                    if (bTerrain)
                    {
                        // Judged and drawn below; one of its materials without the switch leaves it out there, named.
                        TerrainMats = MoveTemp(LandMats);
                        bDrawable = bLandDrawable;
                    }
                    else if (!NotThermal)
                    {
                        // Hide: material mode's show-only list never holds the landscape (its swap walk skips it).
                        if (bHide)
                        {
                            LeaveOut(Prim, bLandDrawable, LandMats[0], TEXT("hide mode: the landscape is not drawn"),
                                     false);
                            HideUntagged += bLandDrawable ? 1 : 0;
                            continue;
                        }
#if WITH_EDITORONLY_DATA
                        // Every value of MPC_ThermalScene its thermal look reads must come through MF_ThermalScene: the
                        // collection is not written for one capture's view (another sensor's capture, or material
                        // mode, writes it), so a direct read would draw values that are not this capture's.
                        FString DirectRead;
                        const UMaterialInterface* DirectMaterial = nullptr;
                        for (UMaterialInterface* M : LandMats)
                        {
                            const UMaterial* const Base = M->GetMaterial();
                            if (!Base) { continue; }
                            const FString* Found = LandscapeDirectReads.Find(Base);
                            if (!Found)
                            {
                                Found = &LandscapeDirectReads.Add(Base,
                                    RS::Thermal::Branch::DirectCollectionRead(*Base, Config.ThermalSceneMPC));
                            }
                            if (!Found->IsEmpty()) { DirectRead = *Found; DirectMaterial = M; break; }
                        }
                        if (!DirectRead.IsEmpty())
                        {
                            if (bLandDrawable && UnswitchedNames.Num() < 8) { UnswitchedNames.AddUnique(GetPathNameSafe(DirectMaterial)); }
                            LeaveOut(Prim, bLandDrawable, DirectMaterial, FString::Printf(
                                TEXT("a landscape whose thermal look reads '%s' from MPC_ThermalScene directly, not ")
                                TEXT("through MF_ThermalScene (run the scene tool)"), *DirectRead), true);
                            continue;
                        }
#else
                        // NOTE: a cooked build carries no material graph, so this walk cannot see a landscape material
                        // that reads MPC_ThermalScene directly; the scene tool's routing (route_landscapes in
                        // Content/Python/thermal_branch_scene.py) is the gate for that.
#endif
                        LandscapeThermal += bLandDrawable ? 1 : 0;
                        LandscapeMaterials.AddUnique(GetPathNameSafe(LandMats[0]->GetMaterial()));
                        State->bDrawn = true;
                        continue;
                    }
                    else
                    {
                        if (bLandDrawable && UnswitchedNames.Num() < 8) { UnswitchedNames.AddUnique(GetPathNameSafe(NotThermal)); }
                        LeaveOut(Prim, bLandDrawable, NotThermal,
                                 TEXT("a landscape whose material carries no thermal switch and does not read the scene's ")
                                 TEXT("values through MF_ThermalScene (run the scene tool)"), true);
                        continue;
                    }
                }
                // Every other component is the world's to number: one this sensor leaves out or gives no key reads
                // row 0, unless another sensor of the world gives it one (UpdateBranchWorldRows).
                Shared.Components.Add(Prim, Prim);

                // An unswitched surface is left out of the thermal picture, never drawn as numbers: a material with no
                // switch draws its own look there, which decodes as a plausible temperature. So is a component drawn
                // with the engine's default material for a usage flag its material lacks (that one has no switch
                // either), and a slot with no material at all. Checked whether the component is visible or not, so one
                // shown again before the next resolve is still left out. One slot is enough: a component is drawn
                // whole or not at all.
                // The capture draws everything but what this walk kept off its drawn list (BranchHidden; CaptureBranchPass
                // says why), so a component must be resolved before the picture that would draw it: a spawned actor
                // (USensorWorldSubsystem::HandleActorSpawned, then RescanActor) and a level streamed in or out
                // (HandleLevelAdded, HandleLevelRemoved) make the next capture resolve again; so does each capture's
                // check of the world before its picture (NoteBranchSceneChanges): the landscape's grass, a component
                // added to an actor already in the world, a mesh or a material replaced on one (a material with no
                // switch put on a drawn component would otherwise be drawn, its own look decoded as a temperature).
                // DEBT: a left-out surface shows what is behind it, not background; the proper version draws it as one
                // look-up value where a labelled mesh is under it.
                UMeshComponent* Mesh = bTerrain ? nullptr : Cast<UMeshComponent>(Prim);
                bool bNoMaterial = false;   // a component of another kind that names no material (a brush, a frustum)
                // A mesh's slots that some section draws (RS::Thermal::Branch::DrawnSlots): a slot no section draws never
                // reaches the picture, so it is neither judged nor given a cell. Every slot when that cannot be told.
                TBitArray<> DrawnSlots;
                TArray<UMaterialInterface*> MeshMats;   // a mesh's slots' materials, as it draws them
                if (Mesh)
                {
                    RS::Thermal::Branch::DrawnSlots(*Mesh, DrawnSlots);
                    SlotMaterials(*Mesh, MeshMats);
                }
                {
                    TArray<UMaterialInterface*> Mats;
                    // NOTE: a component's overlay material (UMeshComponent::OverlayMaterial, and its slots') is not
                    // judged: measured on two test scenes, a see-through overlay put on a live drawn mesh changed about
                    // 53,000 pixels of the colour camera's picture and none of the thermal picture, in both modes, so
                    // leaving such a component out would lose a surface the thermal view draws right. Why the thermal
                    // captures do not draw it is not known.
                    if (Mesh)
                    {
                        Mats = MeshMats;
                    }
                    else if (bTerrain)
                    {
                        Mats = TerrainMats;
                    }
                    else
                    {
                        Prim->GetUsedMaterials(Mats);
                        bNoMaterial = Mats.Num() == 0;
                    }
                    bool bUnswitched = false;
                    const UMaterialInterface* WhyMaterial = nullptr;   // the first slot's material that leaves it out
                    FString Why;                                       // and why
                    auto Unswitched = [&bUnswitched, &WhyMaterial, &Why](const UMaterialInterface* M, FString W)
                    {
                        if (!bUnswitched) { WhyMaterial = M; Why = MoveTemp(W); }
                        bUnswitched = true;
                    };
                    for (int32 SlotIndex = 0; SlotIndex < Mats.Num(); ++SlotIndex)
                    {
                        if (Mesh && !DrawnSlots[SlotIndex]) { continue; }   // drawn by no section
                        UMaterialInterface* const SlotMat = Mats[SlotIndex];
                        // A component reaches here with at least one surface slot (NonSurfaceReason). A sky slot among
                        // them has no thermal look to switch to, and an alpha holdout cuts what is behind it: either
                        // leaves the component out, the slot named. A light-like slot (additive, modulated) draws
                        // through its switch, which the scene tool makes draw nothing in the thermal view (0 added, or a
                        // factor of 1): the surface slots are drawn and it adds nothing. It must carry the switch, as
                        // any slot must; it takes no row cell and no custom depth.
                        if (SlotMat && RS::Thermal::IsSkyMaterial(*SlotMat))
                        {
                            Unswitched(SlotMat, FString::Printf(TEXT("slot %d is the sky among surface slots"), SlotIndex));
                            continue;
                        }
                        const bool bLightLike = SlotMat && RS::Thermal::IsLightLikeMaterial(*SlotMat);
                        if (bLightLike && SlotMat->GetBlendMode() == BLEND_AlphaHoldout)
                        {
                            Unswitched(SlotMat, FString::Printf(TEXT("slot %d is an alpha holdout among surface slots"),
                                                                SlotIndex));
                            continue;
                        }
                        // A see-through slot (its own blend mode, or an instance's override) draws in the branch capture's
                        // translucency, solid: its switch gives Opacity 1 in the thermal view (glass is opaque to a
                        // thermal camera), so its pixel replaces what is behind it, unmixed. Thin glass (coloured
                        // transmittance: a thin translucent shading model under Substrate) also scales what is behind it
                        // by its transmittance colour and coverage: drawn solid when the scene tool routed both through
                        // the thermal side's flag (black and 1 in the thermal view: ThinTranslucentBypassesSwitch below).
                        const bool bSeeThrough = !bLightLike && SlotMat && IsTranslucentBlendMode(SlotMat->GetBlendMode());
                        const bool bThinGlass = bSeeThrough && SlotMat->GetBlendMode() == BLEND_TranslucentColoredTransmittance;
                        if (bSeeThrough)
                        {
                            const EBlendMode Blend = SlotMat->GetBlendMode();
                            if (Blend != BLEND_Translucent && Blend != BLEND_AlphaComposite && !bThinGlass)
                            {
                                Unswitched(SlotMat, FString::Printf(TEXT("a see-through blend that cannot be drawn solid (%s)"),
                                    *StaticEnum<EBlendMode>()->GetNameStringByValue(Blend)));
                                if (bDrawable && SeeThroughLeftOut.Num() < 8)
                                {
                                    SeeThroughLeftOut.AddUnique(FString::Printf(TEXT("%s (blend mode %s)"),
                                        *SlotMat->GetPathName(), *StaticEnum<EBlendMode>()->GetNameStringByValue(Blend)));
                                }
                                continue;
                            }
                        }
                        float Ignored = 0.0f;
                        if (!SlotMat || !SlotMat->GetScalarParameterValue(FHashedMaterialParameterInfo(ColumnParameterName()),
                                                                          Ignored))
                        {
                            Unswitched(SlotMat, !SlotMat ? FString(TEXT("a slot with no material"))
                                : bLightLike ? FString::Printf(TEXT("slot %d is light-like and its material has no thermal ")
                                                               TEXT("switch (run the scene tool)"), SlotIndex)
                                : FString(TEXT("its material has no thermal switch (run the scene tool)")));
                            if (bDrawable && UnswitchedNames.Num() < 8) { UnswitchedNames.AddUnique(GetPathNameSafe(SlotMat)); }
                            continue;
                        }
                        const UMaterial* const BaseMat = SlotMat->GetMaterial();
#if WITH_EDITORONLY_DATA
                        // A material that carries the switch but whose switched pins still compile their old constants
                        // draws a wrong number (Thermal/ThermalBranchPins.h): left out as an unswitched one is. Read
                        // once per material and resolve, from its editor-only data.
                        if (BaseMat)
                        {
                            const TArray<EMaterialProperty>* Stuck = ConstantPins.Find(BaseMat);
                            if (!Stuck) { Stuck = &ConstantPins.Add(BaseMat, SwitchedPinsDrawingTheirConstant(*BaseMat)); }
                            if (Stuck->Num() > 0)
                            {
                                Unswitched(SlotMat, TEXT("a switched pin still compiles its constant (run the scene tool)"));
                                continue;
                            }
                            // A material whose switched pins are not all fed by the switch's outputs of their names
                            // (a pin wired around the switch, two outputs swapped) draws its own value on those pins
                            // in the thermal view: left out as an unswitched one is, named once per material.
                            const TArray<EMaterialProperty>* Unfed = UnfedPins.Find(BaseMat);
                            if (!Unfed) { Unfed = &UnfedPins.Add(BaseMat, RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*BaseMat)); }
                            if (Unfed->Num() > 0)
                            {
                                Unswitched(SlotMat, TEXT("a switched pin is not fed by the thermal switch (run the scene tool)"));
                                continue;
                            }
                            // A see-through slot whose Opacity reaches the thermal view past the switch (a material
                            // edited before the switch carried Opacity) would mix with what is behind it.
                            if (bSeeThrough && RS::Thermal::Branch::OpacityBypassesSwitch(*BaseMat))
                            {
                                Unswitched(SlotMat, TEXT("its Opacity does not pass the switch (run the scene tool again)"));
                                if (bDrawable && SeeThroughLeftOut.Num() < 8)
                                {
                                    SeeThroughLeftOut.AddUnique(FString::Printf(
                                        TEXT("%s (its Opacity does not pass the switch: run the scene tool again)"),
                                        *BaseMat->GetPathName()));
                                }
                                continue;
                            }
                            if (bThinGlass && RS::Thermal::Branch::ThinTranslucentBypassesSwitch(*BaseMat))
                            {
                                Unswitched(SlotMat, TEXT("thin glass whose transmittance does not pass the switch (run the scene ")
                                                    TEXT("tool again)"));
                                if (bDrawable && SeeThroughLeftOut.Num() < 8)
                                {
                                    SeeThroughLeftOut.AddUnique(FString::Printf(
                                        TEXT("%s (thin glass: its transmittance does not pass the switch, run the scene tool again)"),
                                        *BaseMat->GetPathName()));
                                }
                                continue;
                            }
                        }
#else
                        // NOTE: a cooked build carries no editor-only data, so this walk cannot see a switched pin that
                        // still compiles its constant (it draws 0.018 grey, read as a wrong number), nor one the switch
                        // does not feed, nor thin glass whose transmittance it does not route: it judges a material by
                        // its column parameter alone. The scene tool's check (check_edit in
                        // Content/Python/thermal_branch_scene.py) is the gate for all three: it puts back a material it
                        // cannot edit whole.
#endif
                        // As material mode warns for M_ThermalPass (the NOTE at its walk): a component type whose usage
                        // flag the slot's own material lacks is drawn with the engine's DEFAULT material. A pure read of
                        // the flag (GetUsageByFlag), never CheckMaterialUsage, which edits it in an editor. An editor may
                        // set the flag at the draw, but a left-out component is never drawn: the scene tool sets it.
                        EMaterialUsage NeededUsage = MATUSAGE_SkeletalMesh;
                        if (Mesh && BaseMat && RequiredThermalPassUsage(Mesh, NeededUsage) && !BaseMat->GetUsageByFlag(NeededUsage))
                        {
                            Unswitched(SlotMat, FString::Printf(TEXT("its material lacks the usage flag %s: the engine ")
                                TEXT("would draw its default material"), *ThermalUsageName(NeededUsage)));
                            if (bDrawable)
                            {
                                ++MissingUsage.FindOrAdd(FString::Printf(TEXT("%s|%s"), *BaseMat->GetPathName(),
                                                                         *ThermalUsageName(NeededUsage)));
                            }
                        }
                    }
                    if (bUnswitched)
                    {
                        LeaveOut(Prim, bDrawable, WhyMaterial, Why, true);
                        continue;
                    }
                    bool bHasSeeThrough = false;
                    for (int32 SlotIndex = 0; SlotIndex < Mats.Num(); ++SlotIndex)
                    {
                        UMaterialInterface* const SlotMat = Mats[SlotIndex];
                        if (!bDrawable || !SlotMat || (Mesh && !DrawnSlots[SlotIndex])) { continue; }
                        if (RS::Thermal::IsLightLikeMaterial(*SlotMat))
                        {
                            if (++LightLikeSlots <= 8)
                            {
                                LightLikeNames.Add(FString::Printf(TEXT("%s.%s[%d] (%s)"), *GetNameSafe(Prim->GetOwner()),
                                                                   *Prim->GetName(), SlotIndex, *SlotMat->GetPathName()));
                            }
                            continue;
                        }
                        if (!IsTranslucentBlendMode(SlotMat->GetBlendMode())) { continue; }
                        bHasSeeThrough = true;
                        if (++SeeThroughSlots <= 8)
                        {
                            SeeThroughNames.Add(FString::Printf(TEXT("%s.%s[%d] (%s)"), *GetNameSafe(Prim->GetOwner()),
                                                                *Prim->GetName(), SlotIndex, *SlotMat->GetPathName()));
                        }
                    }
                    // A see-through slot keeps only its nearest surface in the thermal view: the translucency pass
                    // keeps no depth between its surfaces, so the switch's thermal side drops a see-through pixel that
                    // lies behind the custom depth at its place (MF_ThermalSide; the material writes custom depth only
                    // where its opacity is 1, which is the thermal view alone: the scene tool sets that up). The
                    // component must render custom depth for it: switched on here where it was off (a mesh the labels
                    // already switched on keeps its flag and stencil as they are), and off again when the world's last
                    // branch-mode sensor leaves (LeaveBranchWorld).
                    // DEBT: a label written after this (the world's resting labels, ADR-0051) may switch it off until
                    // the next resolve, or take it as the mesh's own, and the last sensor's leave then switches off a
                    // flag a label wants; the proper version has the world own the flag for both.
                    if (bHasSeeThrough && !Prim->bRenderCustomDepth)
                    {
                        Prim->SetRenderCustomDepth(true);
                        Shared.CustomDepthOn.Add(Prim, Prim);
                    }
                }
                if (!Mesh)   // every material it draws carries the switch: it draws row 0, its kind's
                {
                    // One that names no material has no surface the switch could reach: what it draws (lines, a
                    // brush) would be its own colour.
                    if (bNoMaterial)
                    {
                        LeaveOut(Prim, bDrawable, nullptr, TEXT("a component with no material: no surface to draw"), false);
                    }
                    else if (bTerrain)
                    {
                        // A terrain draws one value set per material it draws (its paint layers alike: DEBT, a value set
                        // per painted layer is the proper version), each a cell (column, line) as a mesh slot's is. No
                        // member level: the switch's thermal side reads the sun at each pixel, about the level of the
                        // flat sheet a shared set is solved for (BranchLineScalar).
                        TArray<FCell> Cells;
                        bool bAnyValueSet = false;
                        const UMaterialInterface* Textured = nullptr;
                        for (UMaterialInterface* const M : TerrainMats)
                        {
                            TOptional<FThermalLevelKey> SharedKey;
                            UMaterialInstanceDynamic* ValueSet = ResolveTerrainMID(Prim->GetOwner(), M, ActorNameToMID, SharedKey);
                            if (!ValueSet) { continue; }
                            bAnyValueSet = true;
                            float UsesTexture = 0.0f;
                            UTexture* Texture = nullptr;
                            if (ValueSet->GetScalarParameterValue(FHashedMaterialParameterInfo(FName(TEXT("bUseThermalTexture"))), UsesTexture)
                                && UsesTexture > 0.5f
                                && ValueSet->GetTextureParameterValue(FHashedMaterialParameterInfo(BranchTextureParameter), Texture)
                                && Texture)
                            {
                                Textured = M;
                                break;
                            }
                            // A shared set: the terrain's own line of it (BranchLineScalar says why it differs).
                            if (SharedKey.IsSet()) { ValueSet = BranchTerrainSet(*ValueSet, SharedKey.GetValue()); }
                            float ColumnValue = 0.0f;
                            M->GetScalarParameterValue(FHashedMaterialParameterInfo(ColumnParameterName()), ColumnValue);   // checked above
                            const int32 Line = LineFor(ValueSet);
                            if (Line == INDEX_NONE) { continue; }   // no line left: the column's default
                            Cells.Add(FCell{ FMath::RoundToInt(ColumnValue), Line });
                        }
                        if (Textured)
                        {
                            LeaveOut(Prim, bDrawable, Textured, TEXT("a terrain whose value set has a heat-pattern texture: ")
                                     TEXT("the table holds numbers, and a terrain's material has no private copy"), true);
                            continue;
                        }
                        if (bHide && !bAnyValueSet)
                        {
                            LeaveOut(Prim, bDrawable, TerrainMats[0], TEXT("hide mode: an untagged surface"), false);
                            HideUntagged += bDrawable ? 1 : 0;
                            continue;
                        }
                        State->bDrawn = true;
                        TerrainDrawn += bDrawable ? 1 : 0;
                        bool bConflict = false;
                        FString Key = Index.KeyFor(Cells, bConflict);
                        Conflicts += bConflict ? 1 : 0;
                        if (!Key.IsEmpty())
                        {
                            State->bNumbered = true;
                            State->Key = MoveTemp(Key);
                        }
                    }
                    else if (bHide)   // row 0 is no value set in hide mode: not drawn, as material mode never swaps it
                    {
                        LeaveOut(Prim, bDrawable, nullptr, TEXT("hide mode: no value set of its own"), false);
                        HideUntagged += bDrawable ? 1 : 0;
                    }
                    else
                    {
                        State->bDrawn = true;
                    }
                    continue;
                }

                // The swap walk's own skip: a hidden mesh mints no member level, as in material mode. It keeps the
                // key it holds, unchanged (FSensorCells::KeepKey); a row no other row holds goes back to 0, its kind's.
                // Its visibility is part of the capture's check of the world (ComponentHash), so the capture after it
                // is shown again resolves it afresh, before the picture.
                if (!Mesh->IsVisible())
                {
                    const FString* HeldKey = Shared.Rows.SensorKeyOf(this, Mesh);
                    const bool bKept = HeldKey && Index.KeepKey(*HeldKey);
                    if (bKept) { State->Key = *HeldKey; }
                    if (!bHide || bKept) { State->bDrawn = true; }   // drawn when it is shown again
                    ++Hidden;
                    State->bHidden = true;
                    continue;
                }
                ++Components;
                State->bCounted = true;
                FThermalPooledSlot ActorPooled;
                UMaterialInstanceDynamic* ActorMID = ResolveMIDForMesh(Mesh, ActorNameToMID, &ActorPooled);
                TSet<FThermalLevelKey> MemberKeysThisMesh;
                TArray<FCell> Cells;
                bool bAnyValueSet = false;   // hide mode draws a mesh one of whose slots has a value set, as material mode
                const int32 NumMats = MeshMats.Num();
                for (int32 i = 0; i < NumMats; ++i)
                {
                    if (!DrawnSlots[i]) { continue; }   // drawn by no section: no cell
                    UMaterialInterface* SlotMat = MeshMats[i];
                    if (RS::Thermal::IsLightLikeMaterial(*SlotMat)) { continue; }   // draws nothing: no value set, no cell
                    float ColumnValue = 0.0f;
                    SlotMat->GetScalarParameterValue(FHashedMaterialParameterInfo(ColumnParameterName()), ColumnValue);   // checked above
                    FThermalPooledSlot SlotPooled;
                    UMaterialInstanceDynamic* SlotMID = (ActorMID || Config.MaterialLibrary)
                        ? ResolvePerSlotMID(Mesh, i, ActorMID, ActorPooled, &SlotPooled) : nullptr;
                    if (SlotMID)
                    {
                        bAnyValueSet = true;
                        FThermalLevelKey SlotMemberKey;
                        if (UMaterialInstanceDynamic* MemberMID =
                                EnsureMemberMID(SlotPooled, *It, SlotMID, SunDirToward, bActorBound, &SlotMemberKey))
                        {
                            SlotMID = MemberMID;
                            MemberKeysThisMesh.Add(SlotMemberKey);
                        }
                        // A value set with a heat-pattern texture: the table holds scalars, so the slot draws through
                        // a private copy of its own material that carries the texture (made once).
                        float UsesTexture = 0.0f;
                        UTexture* Texture = nullptr;
                        if (SlotMID->GetScalarParameterValue(FHashedMaterialParameterInfo(FName(TEXT("bUseThermalTexture"))), UsesTexture)
                            && UsesTexture > 0.5f
                            && SlotMID->GetTextureParameterValue(FHashedMaterialParameterInfo(BranchTextureParameter), Texture)
                            && Texture)
                        {
                            EnsureBranchPrivateCopy(*Mesh, i, *Texture);
                        }
                    }
                    const int32 Line = LineFor(SlotMID);
                    if (Line == INDEX_NONE) { continue; }   // no line left: the column's default, the kind's values
                    Cells.Add(FCell{ FMath::RoundToInt(ColumnValue), Line });
                }
                State->Members.Append(MemberKeysThisMesh.Array());
                if (bHide && !bAnyValueSet)
                {
                    LeaveOut(Mesh, bDrawable, NumMats > 0 ? MeshMats[0] : nullptr,
                             TEXT("hide mode: an untagged surface"), false);
                    HideUntagged += bDrawable ? 1 : 0;
                    continue;
                }
                State->bDrawn = true;

                bool bConflict = false;
                FString Key = Index.KeyFor(Cells, bConflict);
                Conflicts += bConflict ? 1 : 0;
                if (!Key.IsEmpty())
                {
                    ++Numbered;
                    State->bNumbered = true;
                    State->Key = MoveTemp(Key);
                }
            }
        }
        State = nullptr;
        // The capture's lists, this sensor's keys and the member counts, from every component's state: first those a
        // partial resolve kept (each kept key held again), then those walked now, in walk order (the world's rows hand
        // a new key its row in the order objects arrive: so a partial resolve gives the rows a full one gives).
        LeftOutCounted = LeftOutNotDrawn = Components = Numbered = Hidden = 0;
        auto Gather = [&](FBranchComponentState& S)
        {
            UPrimitiveComponent* const P = S.Prim.Get();
            if (!P) { return; }
            if (S.bDrawn) { BranchDrawn.Add(P); }
            else { BranchHidden.Add(P); }
            if (S.bLeftOut)
            {
                BranchLeftOut.Add(P);
                BranchLeftOutList.Add(S.LeftOut);
            }
            if (!S.Key.IsEmpty()) { KeyOf.Add(P, S.Key); }
            for (const FThermalLevelKey& K : S.Members) { ++MemberComponentsThisWalk.FindOrAdd(K); }
            LeftOutCounted += S.bLeftOutCounted ? 1 : 0;
            LeftOutNotDrawn += S.bLeftOutNotDrawn ? 1 : 0;
            Components += S.bCounted ? 1 : 0;
            Numbered += S.bNumbered ? 1 : 0;
            Hidden += S.bHidden ? 1 : 0;
        };
        if (bPartial)
        {
            for (auto It = BranchStates.CreateIterator(); It; ++It)
            {
                FBranchComponentState& S = It.Value();
                if (OnlyActors->Contains(S.Owner)) { continue; }
                if (!S.Prim.IsValid())   // gone without its actor being told: forgotten
                {
                    It.RemoveCurrent();
                    continue;
                }
                if (!S.Key.IsEmpty()) { Index.KeepKey(S.Key); }
                Gather(S);
            }
            // A member of an actor not walked resolves as before: seen, so the sweep below takes only what the walked
            // actors no longer resolve to (and the members of actors that are gone).
            for (TPair<FThermalLevelKey, FThermalMemberMID>& Member : MemberMIDs)
            {
                if (!OnlyActors->Contains(TObjectKey<AActor>(Member.Value.Actor.Get()))) { Member.Value.bSeenThisWalk = true; }
            }
        }
        for (const TObjectKey<UPrimitiveComponent>& K : WalkedNow)
        {
            if (FBranchComponentState* S = BranchStates.Find(K)) { Gather(*S); }
        }
        // The world's registered components the walk never visits, which the capture would otherwise draw with their
        // own look: those of no actor (the world's debug-line batchers, ULevel::ModelComponents' brush geometry) and
        // those of an actor in a level the actor iterator skips. Found here at a full resolve, by one pass over the
        // primitive components in memory (not at every capture: in a large world that pass costs milliseconds); kept
        // across the partial resolves, a component walked since excepted.
        // NOTE: one registered after the last full resolve on no actor (game code's own NewObject in the world) is not
        // on the list until the next full resolve, and is drawn with its own look until then: no capture-time check
        // sees it (SceneComponentsHash counts the actors' components). The actors of a level added or removed since
        // are hidden by the capture itself (AppendActorsOfUnwalkedLevels).
        if (!bPartial)
        {
            const double SweepStart = FPlatformTime::Seconds();
            BranchUnvisited.Reset();
            TArray<FString> UnvisitedNames;
            ForEachObjectOfClass(UPrimitiveComponent::StaticClass(), [this, &World, &UnvisitedNames](UObject* Object)
            {
                UPrimitiveComponent* const Prim = static_cast<UPrimitiveComponent*>(Object);
                if (Prim->IsRegistered() && Prim->GetWorld() == &World
                    && !BranchStates.Contains(TObjectKey<UPrimitiveComponent>(Prim)))
                {
                    BranchUnvisited.Add(Prim);
                    if (UnvisitedNames.Num() < 8)
                    {
                        UnvisitedNames.Add(FString::Printf(TEXT("%s (%s, in %s)"), *Prim->GetName(),
                            *Prim->GetClass()->GetName(), *GetNameSafe(Prim->GetOuter())));
                    }
                }
            }, /*bIncludeDerivedClasses=*/true, RF_ClassDefaultObject | RF_ArchetypeObject, EInternalObjectFlags::Garbage);
            const FString Key = FString::Printf(TEXT("unvisited:%d:%s"), BranchUnvisited.Num(),
                                                *FString::Join(UnvisitedNames, TEXT(",")));
            if (!BranchReported.Contains(Key))
            {
                BranchReported.Add(Key);
                UE_LOG(LogRealisticSensors, Log,
                    TEXT("ThermalSensor[branch] %s: %d registered component(s) of this world belong to no walked actor and ")
                    TEXT("are hidden from the thermal picture (found in %.2f ms). First: %s"), *GetName(),
                    BranchUnvisited.Num(), 1000.0 * (FPlatformTime::Seconds() - SweepStart),
                    *FString::Join(UnvisitedNames, TEXT(", ")));
            }
        }
        for (const TWeakObjectPtr<UPrimitiveComponent>& W : BranchUnvisited)
        {
            UPrimitiveComponent* const P = W.Get();
            if (P && !BranchStates.Contains(TObjectKey<UPrimitiveComponent>(P))) { BranchHidden.Add(P); }
        }
        SweepMemberMIDs(/*bAfterFullWalk=*/true);
        FoldRenderSetAfterWalk();
    }   // the deferral releases here: a member minted above seeds, then gets its values

    Index.EndResolve();
    // A line no key reads any more is freed (a hidden component's key still reads its own).
    const TArray<bool> LinesRead = Index.LinesRead();
    for (int32 Line = 1; Line <= BranchLineMIDs.Num(); ++Line)
    {
        TObjectKey<UMaterialInstanceDynamic>& Key = BranchLineKeys[Line - 1];
        if (LinesRead[Line] || Key == TObjectKey<UMaterialInstanceDynamic>()) { continue; }   // read, or free already
        BranchLineOf.Remove(Key);
        Key = TObjectKey<UMaterialInstanceDynamic>();
        BranchLineMIDs[Line - 1].Reset();
        BranchFreeLines.Add(Line);
    }
    BranchFreeLines.Sort();
    // The rows are the world's: this view goes in, and the next UpdateBranchWorldRows hands them out and builds this
    // sensor's index picture from them.
    Shared.Rows.SetSensor(this, MoveTemp(KeyOf));
    BranchIndexGeneration.Reset();
    // Why this resolve walked what it walked, for the line below: in part, the actors told of a change; in full, every
    // reason recorded since the last resolve (none: it was asked for directly, or a partial one had no states to keep).
    FString ResolvedHow;
    if (bPartial)
    {
        ResolvedHow = FString::Printf(TEXT("in part, for the %d actor(s) told of a change (%d of their components walked)"),
                                      ActorsWalked, WalkedNow.Num());
    }
    else
    {
        TArray<FString> Why;
        for (const TCHAR* Reason : BranchRowsDirtyReasons) { Why.Add(Reason); }
        if (OnlyActors) { Why.Add(TEXT("actors were told of a change, with no states to keep")); }
        if (Why.Num() == 0) { Why.Add(TEXT("asked for directly")); }
        ResolvedHow = TEXT("in full: ") + FString::Join(Why, TEXT("; "));
    }
    BranchRowsDirtyReasons.Reset();
    bBranchRowsDirty = false;
    // After the walk (the private copies it put on slots are part of the world it resolved): each walked actor's hash
    // (SceneActorHashes's), and the world's as their sum, which is SceneComponentsHash's.
    if (!bPartial)
    {
        BranchActorHashes.Reset();
        BranchSettingsHashAtResolve = BranchSettingsHash();
    }
    else
    {
        for (const TObjectKey<AActor>& Actor : *OnlyActors) { BranchActorHashes.Remove(Actor); }
    }
    for (const TObjectKey<UPrimitiveComponent>& K : WalkedNow)
    {
        const FBranchComponentState* S = BranchStates.Find(K);
        const UPrimitiveComponent* const P = S ? S->Prim.Get() : nullptr;
        if (P && P->IsRegistered()) { BranchActorHashes.FindOrAdd(S->Owner) += ComponentHash(*P); }
    }
    uint64 SumHash = 0;
    for (auto It = BranchActorHashes.CreateIterator(); It; ++It)
    {
        if (It.Value() == 0) { It.RemoveCurrent(); continue; }   // as SceneActorHashes leaves such an actor out
        SumHash += It.Value();
    }
    BranchSceneHash = SumHash;
    bBranchStatesValid = true;
    BranchTouchedActors.Reset();

    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[branch] %s: rows resolved %s: %d components, %d numbered (%d value keys), %d hidden (keys kept), ")
        TEXT("%d left out (and %d more the capture would not draw anyway), %d lines, in %.2f ms."),
        *GetName(), *ResolvedHow,
        Components, Numbered, Index.NumKeys(), Hidden, LeftOutCounted, LeftOutNotDrawn,
        BranchLineMIDs.Num() - BranchFreeLines.Num(), 1000.0 * (FPlatformTime::Seconds() - ResolveStart));
    // The left-out Warning once per sensor; after it, a changed count in a Log line at most every 10 s (objects that
    // arrive one after another, as cars of a traffic do, are not a Warning each), the materials not named before with it.
    constexpr double BranchLeftOutLogSeconds = 10.0;
    if (LeftOutCounted > 0 && bBranchLeftOutWarned && LeftOutCounted != BranchLeftOutLoggedCount
        && FPlatformTime::Seconds() - BranchLeftOutLoggedAt >= BranchLeftOutLogSeconds)
    {
        TArray<FString> NewMaterials;
        for (const FString& M : UnswitchedNames)
        {
            if (!BranchReported.Contains(TEXT("leftoutmat:") + M)) { NewMaterials.Add(M); }
        }
        for (const FString& M : NewMaterials) { BranchReported.Add(TEXT("leftoutmat:") + M); }
        BranchLeftOutLoggedAt = FPlatformTime::Seconds();
        BranchLeftOutLoggedCount = LeftOutCounted;
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[branch] %s: now %d component(s) left out of the thermal picture (the list: ")
            TEXT("get_thermal_left_out)%s%s"), *GetName(), LeftOutCounted,
            NewMaterials.Num() > 0 ? TEXT("; materials not named before: ") : TEXT(""), *FString::Join(NewMaterials, TEXT(", ")));
    }
    if (LeftOutCounted > 0 && !bBranchLeftOutWarned)
    {
        bBranchLeftOutWarned = true;
        BranchLeftOutLoggedAt = FPlatformTime::Seconds();
        BranchLeftOutLoggedCount = LeftOutCounted;
        for (const FString& M : UnswitchedNames) { BranchReported.Add(TEXT("leftoutmat:") + M); }
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: %d component(s) left out of the thermal picture: a material they draw has ")
                TEXT("no thermal switch (no '%s' parameter) or a switched pin that compiles its constant, or a usage flag it lacks would draw them with ")
                TEXT("the engine's default material. They are not drawn (what is behind them shows), never decoded as numbers. Run the ")
                TEXT("scene tool (Content/Python/thermal_branch_scene.py) on them. First components: %s. First ")
                TEXT("materials: %s"),
                *GetName(), LeftOutCounted, *ColumnParameterName().ToString(),
                *FString::Join(LeftOutNames, TEXT(", ")), *FString::Join(UnswitchedNames, TEXT(", ")));
        }
    }
    if (NonSurfaces > 0)
    {
        const FString Key = FString::Printf(TEXT("nonsurface:%d:%s"), NonSurfaces, *FString::Join(NonSurfaceNames, TEXT(",")));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: %d component(s) are not surfaces and are kept out of the thermal picture ")
                TEXT("(what is behind them shows, or the sky model). First: %s"),
                *GetName(), NonSurfaces, *FString::Join(NonSurfaceNames, TEXT(", ")));
        }
    }
    if (TaggedNonSurfaces > 0)
    {
        const FString Key = FString::Printf(TEXT("taggednonsurface:%d:%s"), TaggedNonSurfaces,
                                            *FString::Join(TaggedNonSurfaceNames, TEXT(",")));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: %d component(s) of tagged or labelled actors are not surfaces and are ")
                TEXT("kept out of the thermal picture (what is behind them shows, or the sky model): a tag does not make ")
                TEXT("one a surface. First: %s"),
                *GetName(), TaggedNonSurfaces, *FString::Join(TaggedNonSurfaceNames, TEXT(", ")));
        }
    }
    if (LightLikeSlots > 0)
    {
        const FString Key = FString::Printf(TEXT("lightlike:%d:%s"), LightLikeSlots, *FString::Join(LightLikeNames, TEXT(",")));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: %d light-like slot(s) of surfaces draw nothing through their switch; the ")
                TEXT("surface slots are drawn. First slots: %s"),
                *GetName(), LightLikeSlots, *FString::Join(LightLikeNames, TEXT(", ")));
        }
    }
    if (bHide)
    {
        const FString Key = FString::Printf(TEXT("hide:%d"), HideUntagged);
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: UntaggedFallback=Hide: %d component(s) with no value set of their own are not ")
                TEXT("drawn (what is behind them shows)."), *GetName(), HideUntagged);
        }
    }
    if (LandscapeThermal > 0)
    {
        const FString Key = FString::Printf(TEXT("landscape:%d:%s"), LandscapeThermal,
                                            *FString::Join(LandscapeMaterials, TEXT(",")));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: the landscape (%d component(s)) draws its thermal look through the switch ")
                TEXT("(%s); its values come from the table's scene line, MPC_ThermalScene is not written for it."),
                *GetName(), LandscapeThermal, *FString::Join(LandscapeMaterials, TEXT(", ")));
        }
    }
    if (TerrainDrawn > 0)
    {
        const FString Key = FString::Printf(TEXT("terrain:%d"), TerrainDrawn);
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: %d terrain component(s) draw through the switch of an ordinary material, ")
                TEXT("with one value set per material (its library binding, else its actor's, else the general ones); ")
                TEXT("a value set per painted layer is not in this version."), *GetName(), TerrainDrawn);
        }
    }
    if (SeeThroughSlots > 0)
    {
        const FString Key = FString::Printf(TEXT("seethrough:%d:%s"), SeeThroughSlots, *FString::Join(SeeThroughNames, TEXT(",")));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Log,
                TEXT("ThermalSensor[branch] %s: %d see-through slot(s) are drawn solid through their switch, as glass is ")
                TEXT("to a thermal camera. First slots: %s"),
                *GetName(), SeeThroughSlots, *FString::Join(SeeThroughNames, TEXT(", ")));
        }
    }
    if (SeeThroughLeftOut.Num() > 0)
    {
        const FString Key = TEXT("seethroughout:") + FString::Join(SeeThroughLeftOut, TEXT(","));
        if (!BranchReported.Contains(Key))
        {
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: see-through materials that cannot be drawn solid leave their components ")
                TEXT("out of the thermal picture (what is behind them shows): %s"),
                *GetName(), *FString::Join(SeeThroughLeftOut, TEXT(", ")));
        }
    }
#if WITH_EDITORONLY_DATA
    for (const TPair<const UMaterial*, TArray<EMaterialProperty>>& Pair : UnfedPins)
    {
        if (Pair.Value.Num() == 0) { continue; }
        TArray<FString> PinNames;
        for (const EMaterialProperty Pin : Pair.Value) { PinNames.Add(PinName(Pin)); }
        const FString Joined = FString::Join(PinNames, TEXT(", "));
        if (!BranchReported.Contains(TEXT("unfedpins:") + Pair.Key->GetPathName() + Joined))
        {
            BranchReported.Add(TEXT("unfedpins:") + Pair.Key->GetPathName() + Joined);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: '%s' carries the thermal switch, but its %s are not fed by the switch's ")
                TEXT("outputs of their names, so the thermal view would draw its own value there. Its components are ")
                TEXT("left out. Run the scene tool (Content/Python/thermal_branch_scene.py) on it."),
                *GetName(), *Pair.Key->GetPathName(), *Joined);
        }
    }
    for (const TPair<const UMaterial*, TArray<EMaterialProperty>>& Pair : ConstantPins)
    {
        if (Pair.Value.Num() == 0) { continue; }
        TArray<FString> PinNames;
        for (const EMaterialProperty Pin : Pair.Value) { PinNames.Add(PinName(Pin)); }
        const FString Joined = FString::Join(PinNames, TEXT(", "));
        if (!BranchReported.Contains(TEXT("constpins:") + Pair.Key->GetPathName() + Joined))
        {
            BranchReported.Add(TEXT("constpins:") + Pair.Key->GetPathName() + Joined);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: '%s' feeds %s from its thermal switch, but those pins keep their \"use ")
                TEXT("constant\" flag, so they compile their old constants and the thermal view would draw a wrong number. ")
                TEXT("Its components are left out. Run the scene tool (Content/Python/thermal_branch_scene.py) again: it ")
                TEXT("clears the flag."), *GetName(), *Pair.Key->GetPathName(), *Joined);
        }
    }
#endif
    if (Conflicts > 0)
    {
        // DEBT: a per-slot override (ADR-0022 rungs 1 and 2) between two slots whose materials name the same
        // column cannot be told apart by one row: the first slot's value set is drawn on both.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[branch] %s: %d component(s) give two slots of one column different value sets; the ")
            TEXT("first slot's is drawn on both."), *GetName(), Conflicts);
    }
    for (const TPair<FString, int32>& Pair : MissingUsage)
    {
        if (BranchReported.Contains(TEXT("usage:") + Pair.Key)) { continue; }
        BranchReported.Add(TEXT("usage:") + Pair.Key);
        FString MaterialPath, UsageName;
        Pair.Key.Split(TEXT("|"), &MaterialPath, &UsageName);
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[branch] %s: %d component(s) need material usage '%s', which '%s' does not ")
            TEXT("declare. UE draws those with the DEFAULT material, which carries no thermal switch, so they are left out ")
            TEXT("of the thermal picture. Enable that usage on the material and save it (the scene tool, ")
            TEXT("Content/Python/thermal_branch_scene.py, sets the flags a map needs); the permutation is cook-time, so ")
            TEXT("a runtime fix is not possible."), *GetName(), Pair.Value, *UsageName, *MaterialPath);
    }
    if (LinesLost > 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[branch] %s: the table has %d value lines and %d value set(s) found none left; the ")
            TEXT("surfaces of those sets draw their kind's values instead of their own."), *GetName(), TableRows - 1,
            LinesLost);
    }
}

void UThermalSensor::EnqueueBranchTableWrite(float EmitMaterialId)
{
    using namespace RS::Thermal::Branch;
    UWorld* World = GetWorld();

    // The scene line: what M_ThermalPass reads from MPC_ThermalScene, read back from the same collection now, and the
    // terrain's values of this capture (CaptureBranchPass).
    FSceneValues Scene = BranchLand;
    Scene.EmitMaterialId = EmitMaterialId;
    if (UMaterialParameterCollectionInstance* MPCI =
            (World && Config.ThermalSceneMPC) ? World->GetParameterCollectionInstance(Config.ThermalSceneMPC) : nullptr)
    {
        MPCI->GetVectorParameterValue(TEXT("Sun_Direction_Toward"), Scene.SunDirectionToward);
        MPCI->GetScalarParameterValue(TEXT("Sun_Visibility"), Scene.SunVisibility);
        MPCI->GetScalarParameterValue(TEXT("SunShadow_Enabled"), Scene.SunShadowEnabled);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Center"), Scene.SunShadowCenter);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Right"), Scene.SunShadowRight);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Up"), Scene.SunShadowUp);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Forward"), Scene.SunShadowForward);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Params"), Scene.SunShadowParams);
        MPCI->GetVectorParameterValue(TEXT("SunShadow_Bias"), Scene.SunShadowBias);
    }

    // Every line this sensor's index reads, each capture (the values move every capture); lines past them are read by
    // no row of this sensor's index picture, which is written whole whenever another sensor wrote the tables since.
    const int32 NumLines = FMath::Min(1 + BranchLineMIDs.Num(), TableRows);
    TArray<float> Values;
    Values.SetNumZeroed(NumLines * LineFloats);
    FMemory::Memcpy(Values.GetData(), PackSceneLine(Scene).V, sizeof(float) * LineFloats);
    for (int32 k = 1; k < NumLines; ++k)
    {
        UMaterialInstanceDynamic* MID = BranchLineMIDs[k - 1].Get();
        if (!MID) { continue; }   // gone since the resolve: its line reads as never written (background)
        FLine Line = PackSurfaceLine([this, MID](FName Name) { return BranchLineScalar(*MID, Name); });
        const FBranchTerrainSet* const Terrain = BranchTerrainSets.Find(MID);
        if (const TArray<FLinearColor>* Heat = BranchHeatTexels.Find(Terrain ? Terrain->Set.Get() : MID))
        {
            const int32 N = Heat->Num() / 2;
            PackHeatSources(Line, TConstArrayView<FLinearColor>(Heat->GetData(), N),
                            TConstArrayView<FLinearColor>(Heat->GetData() + N, N));
        }
        FMemory::Memcpy(Values.GetData() + k * LineFloats, Line.V, sizeof(float) * LineFloats);
    }

    // The index picture: when it was built again, or when another sensor's went in since this sensor's last write.
    TArray<float> IndexTexels;
    if (bBranchIndexUnwritten || GBranchTableWriter.Get() != this)
    {
        IndexTexels = BranchIndexTexels;
        bBranchIndexUnwritten = false;
    }
    GBranchTableWriter = this;
    FTextureRenderTargetResource* ValuesRes = BranchValuesRT->GameThread_GetRenderTargetResource();
    FTextureRenderTargetResource* IndexRes = BranchIndexRT->GameThread_GetRenderTargetResource();
    // Queued BEFORE this capture's render (RenderCapturePass queues it later, on the same queue), so the capture reads
    // exactly this table, whatever another sensor wrote before.
    ENQUEUE_RENDER_COMMAND(RsThermalBranchTable)(
        [ValuesRes, IndexRes, NumLines, Values = MoveTemp(Values), IndexTexels = MoveTemp(IndexTexels)]
        (FRHICommandListImmediate& RHICmdList)
        {
            if (FRHITexture* Tex = ValuesRes ? ValuesRes->GetTextureRHI() : nullptr)
            {
                RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(0, 0, 0, 0, LineTexels, NumLines),
                    LineTexels * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Values.GetData()));
            }
            if (FRHITexture* Tex = (IndexRes && IndexTexels.Num() == IndexColumns * TableRows) ? IndexRes->GetTextureRHI()
                                                                                                : nullptr)
            {
                RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(0, 0, 0, 0, IndexColumns, TableRows),
                    IndexColumns * sizeof(float), reinterpret_cast<const uint8*>(IndexTexels.GetData()));
            }
        });
}

uint64 UThermalSensor::ComponentHash(const UPrimitiveComponent& Prim)
{
    // splitmix64's finaliser: every input bit moves every output bit, so the hash changes when the component's
    // identity, mesh or any slot changes.
    auto Mix = [](uint64 X)
    {
        X ^= X >> 30; X *= 0xbf58476d1ce4e5b9ull;
        X ^= X >> 27; X *= 0x94d049bb133111ebull;
        return X ^ (X >> 31);
    };
    // Identity: the address and the object's index (a component made again at a freed address takes a new index
    // unless the slot was freed too); and whether it is visible (a mesh shown again is resolved before the picture).
    uint64 H = Mix(UPTRINT(&Prim) ^ (uint64(uint32(Prim.GetUniqueID())) << 48));
    H = Mix(H ^ (Prim.IsVisible() ? 0x5bd1e995ull : 0ull));
    if (const UMeshComponent* Mesh = Cast<UMeshComponent>(&Prim))
    {
        // What decides a slot's material, read directly: the mesh, the component's own materials (SetMaterial writes
        // them) and, for a static mesh, the switches that decide whether it draws through Nanite. Not GetMaterial: on a
        // Nanite mesh each call audits every slot, so the check grew with the slots squared (77 ms at 47,000
        // components of a city). NOTE: two changes this does not see: the mesh asset's own materials, and a material's
        // Nanite override material, exchanged while the world runs (neither is done by a game; a rescan resolves them).
        const UObject* Asset = nullptr;
        if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Mesh))
        {
            Asset = Static->GetStaticMesh();
            uint64 Nanite = (Static->IsDisallowNanite() ? 1u : 0u) | (Static->IsForceDisableNanite() ? 2u : 0u)
                          | (Static->IsForceNaniteForMasked() ? 4u : 0u);
#if WITH_EDITORONLY_DATA
            Nanite |= Static->IsDisplayNaniteFallbackMesh() ? 8u : 0u;
#endif
            H = Mix(H ^ (Nanite << 56));
        }
        else if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Mesh)) { Asset = Skinned->GetSkinnedAsset(); }
        H = Mix(H ^ UPTRINT(Asset));
        const TArray<TObjectPtr<UMaterialInterface>>& Own = Mesh->OverrideMaterials;
        for (int32 i = 0; i < Own.Num(); ++i)
        {
            H = Mix(H ^ (UPTRINT(Own[i].Get()) + uint64(i)));
        }
    }
    return H;
}

void UThermalSensor::AppendActorsOfUnwalkedLevels(const UWorld& World, TArray<TObjectPtr<AActor>>& Out)
{
    // The engine adds and removes a streamed level over several frames (UWorld::AddToWorld, RemoveFromWorld). Through
    // those frames the level's components are registered, so a capture that draws everything but a hidden list draws
    // them, while the actor iterator skips the level's actors (it walks a level that is visible and not being removed;
    // the engine's own flag for "being added" is set only inside its add call). So neither the resolve nor the hash of
    // the world's components (SceneActorHashes) has seen them, and one with no thermal switch, or an effect, would be
    // drawn with its own look. Each such level's actors are hidden for the pass instead, as the drawn list alone kept
    // them out; once the level is visible the hash changes and the resolve runs before the next picture. An object
    // of such a level that has no component (a level packed by FastGeo) is drawn from its first frame, as it is later.
    for (ULevel* const Level : World.GetLevels())
    {
        if (!Level || (Level->bIsVisible && !Level->bIsBeingRemoved)) { continue; }
        for (AActor* const Actor : Level->Actors)
        {
            if (Actor) { Out.Add(Actor); }
        }
    }
}

uint64 UThermalSensor::SceneComponentsHash(const UWorld& World)
{
    return SceneActorHashes(World, nullptr);
}

uint64 UThermalSensor::SceneActorHashes(const UWorld& World, TArray<TPair<TObjectKey<AActor>, uint64>>* OutPerActor)
{
    uint64 Sum = 0;
    for (TActorIterator<AActor> It(const_cast<UWorld*>(&World)); It; ++It)
    {
        uint64 ActorSum = 0;
        It->ForEachComponent<UPrimitiveComponent>(/*bIncludeFromChildActors=*/false, [&ActorSum](UPrimitiveComponent* Prim)
        {
            if (Prim->IsRegistered()) { ActorSum += ComponentHash(*Prim); }
        });
        Sum += ActorSum;
        if (OutPerActor && ActorSum != 0) { OutPerActor->Emplace(TObjectKey<AActor>(*It), ActorSum); }
    }
    return Sum;
}

bool UThermalSensor::FindBranchChangedActors(const TArray<TPair<TObjectKey<AActor>, uint64>>& PerActor)
{
    if (!bBranchStatesValid) { return false; }
    // Each actor whose components' hash is not the one the last resolve left it (a component came, went, or changed
    // its mesh or a material), and each actor the resolve left a hash for that has none now (it went, or lost every
    // registered component).
    TSet<TObjectKey<AActor>> Changed;
    int32 Met = 0;
    for (const TPair<TObjectKey<AActor>, uint64>& Pair : PerActor)
    {
        const uint64* Was = BranchActorHashes.Find(Pair.Key);
        Met += Was ? 1 : 0;
        if (!Was || *Was != Pair.Value) { Changed.Add(Pair.Key); }
    }
    if (Met < BranchActorHashes.Num())
    {
        TSet<TObjectKey<AActor>> Now;
        Now.Reserve(PerActor.Num());
        for (const TPair<TObjectKey<AActor>, uint64>& Pair : PerActor) { Now.Add(Pair.Key); }
        for (const TPair<TObjectKey<AActor>, uint64>& Pair : BranchActorHashes)
        {
            if (!Now.Contains(Pair.Key)) { Changed.Add(Pair.Key); }
        }
    }
    // Many actors changed at once (a level streamed in): one walk of every actor is as cheap, and simpler.
    if (Changed.Num() > FMath::Max(64, PerActor.Num() / 8)) { return false; }
    BranchTouchedActors.Append(Changed);
    return true;
}

void UThermalSensor::ResolveStaleBranchRows(UWorld& World)
{
    if (bBranchRowsDirty)
    {
        ResolveBranchRows(World);
        return;
    }
    if (BranchTouchedActors.Num() == 0) { return; }
    const TSet<TObjectKey<AActor>> Touched = MoveTemp(BranchTouchedActors);
    BranchTouchedActors.Reset();
    ResolveBranchRows(World, &Touched);
}

void UThermalSensor::NoteBranchActorChanged(AActor* Actor)
{
    if (bBranchStatesValid && Actor)
    {
        BranchTouchedActors.Add(TObjectKey<AActor>(Actor));
    }
    else if (!bBranchStatesValid)
    {
        MarkBranchRowsDirty(TEXT("an actor changed with no states to compare"));
    }
    else
    {
        MarkBranchRowsDirty(TEXT("a change was told with no actor"));
    }
}

void UThermalSensor::MarkBranchRowsDirty(const TCHAR* Reason)
{
    bBranchRowsDirty = true;
    BranchRowsDirtyReasons.AddUnique(Reason);
}

bool UThermalSensor::BranchRowsMatchWorld(const UWorld& World) const
{
    const USensorWorldSubsystem* Labels = World.GetSubsystem<USensorWorldSubsystem>();
    return !bBranchRowsDirty && BranchTouchedActors.Num() == 0 && BranchSettingsHash() == BranchSettingsHashAtResolve
        && (Labels ? Labels->GetLabelGeneration() : 0) == BranchRowsLabelGeneration
        && GrassComponentsHash(World) == BranchGrassHash && SceneComponentsHash(World) == BranchSceneHash;
}

uint64 UThermalSensor::BranchSettingsHash() const
{
    // The settings' bytes as the engine serializes them, object references by address (FObjectWriter): any setting
    // changed, a library or palette given or taken, a type or a binding added to one, moves it.
    // NOTE: one array per writer: a memory writer starts at the array's first byte, so a second writer on the same array
    // writes over the first one's bytes.
    TArray<uint8> Bytes;
    {
        FObjectWriter Ar(Bytes);
        FThermalConfig::StaticStruct()->SerializeBin(Ar, const_cast<FThermalConfig*>(&Config));
    }
    uint64 Hash = CityHash64(reinterpret_cast<const char*>(Bytes.GetData()), Bytes.Num());
    for (UObject* Asset : { static_cast<UObject*>(Config.MaterialLibrary.Get()), static_cast<UObject*>(Config.PaletteAsset.Get()) })
    {
        TArray<uint8> AssetBytes;
        if (Asset) { FObjectWriter Ar(Asset, AssetBytes); }
        Hash = CityHash128to64(Uint128_64(Hash, CityHash64(reinterpret_cast<const char*>(AssetBytes.GetData()), AssetBytes.Num())));
    }
    return Hash;
}

void UThermalSensor::NoteBranchSceneChanges(UWorld& World)
{
    // A setting of the sensor or of its library changed while it runs: every row.
    if (bBranchStatesValid && BranchSettingsHash() != BranchSettingsHashAtResolve)
    {
        MarkBranchRowsDirty(TEXT("a setting of the sensor or its library changed"));
    }
    const USensorWorldSubsystem* Labels = World.GetSubsystem<USensorWorldSubsystem>();
    const uint32 Generation = Labels ? Labels->GetLabelGeneration() : 0;
    if (Generation != BranchRowsLabelGeneration)
    {
        BranchRowsLabelGeneration = Generation;
        MarkBranchRowsDirty(TEXT("the label numbering changed"));
    }
    const uint64 GrassHash = GrassComponentsHash(World);
    if (GrassHash != BranchGrassHash)
    {
        BranchGrassHash = GrassHash;
        MarkBranchRowsDirty(TEXT("the landscape's grass components changed"));
    }
    // NOTE: a hash of the whole world per capture, not an event: the engine has none for a component registered on an
    // actor already in the world in a game (MarkRenderStateDirtyEvent fires for a component that already has a render
    // state; FStaticLightingSystemInterface::OnPrimitiveComponentRegistered is editor-only; GlobalCreatePhysicsDelegate
    // fires for a component with physics only), nor for SetMaterial, SetStaticMesh or SetVisibility as such. Its cost
    // is one pass over the actors' components that reads, per component, its visibility, its mesh, its own materials
    // and its Nanite switches (ComponentHash; no GetMaterial, which audits every slot of a Nanite mesh per call): the
    // branch_scene stage of rs.Thermal.StageTiming. When it moved, the actors whose components changed are found from
    // the same pass (FindBranchChangedActors), and the next resolve walks those alone; with no states to compare, or
    // many actors changed, every actor.
    TArray<TPair<TObjectKey<AActor>, uint64>> PerActor;
    PerActor.Reserve(BranchActorHashes.Num() + 16);
    if (SceneActorHashes(World, &PerActor) != BranchSceneHash && !bBranchRowsDirty && !FindBranchChangedActors(PerActor))
    {
        // FindBranchChangedActors gives up without states to compare, or when many actors changed at once.
        MarkBranchRowsDirty(bBranchStatesValid ? TEXT("many actors changed at once")
                                               : TEXT("the world's components changed with no states to compare"));
    }
}

void UThermalSensor::CaptureBranchPass(const FSensorTimingInfo& TimingInfo)
{
    if (!ThermalDataRT || !ThermalDataAsyncReadback) { return; }
    UWorld* World = GetWorld();
    if (!World || !LoadBranchTables()) { return; }
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_CaptureBranchPass);

    // The value sets: material mode's own pushes into its pass instances, unchanged.
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushScalars);
        PushSceneScalarsToMPC();
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushEnv);
        PushPerActorEnvironmentToMIDs();
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, PushHeat);
        BranchHeatTexels.Reset();
        PushPerActorHeatSourcesToMIDs(&BranchHeatTexels);
    }

    // The rows: once, and again only when something told RS of a change.
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchScene);
        NoteBranchSceneChanges(*World);
        FollowBranchMembers();
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchRows);
        RefreshMaterialClasses();
        ResolveStaleBranchRows(*World);
        UpdateBranchWorldRows(*World);   // the world's rows, shared with its other branch-mode sensors
    }

    const FEngineShowFlags SavedShowFlags = ShowFlags;
    const ESceneCapturePrimitiveRenderMode SavedPRM = PrimitiveRenderMode;
    UTextureRenderTarget2D* const SavedTarget = TextureTarget;
    TArray<FWeightedBlendable> SavedBlendables = PostProcessSettings.WeightedBlendables.Array;
    const uint32 SavedOverrideUserFlags = PostProcessSettings.bOverride_UserFlags;
    const int32 SavedUserFlags = PostProcessSettings.UserFlags;
    const float SavedBlendWeight = PostProcessBlendWeight;
    TArray<TWeakObjectPtr<UPrimitiveComponent>> SavedShowOnly = ShowOnlyComponents;
    TArray<TObjectPtr<AActor>> SavedShowOnlyActors = ShowOnlyActors;
    TArray<TWeakObjectPtr<UPrimitiveComponent>> SavedHidden = HiddenComponents;
    TArray<TObjectPtr<AActor>> SavedHiddenActors = HiddenActors;

    SetThermalPassShowFlags(ShowFlags);
    // A see-through slot draws in the translucency pass, solid: its switch gives Opacity 1 in this view, so its pixel
    // replaces what is behind it unmixed (the encoding does not survive a mix), as material mode's pass material draws
    // it. One whose material cannot do that is left out (ResolveBranchRows). Refraction would move what is behind a
    // see-through slot: the solid slot covers it here, so it is switched off.
    // NOTE: the Refraction flag is fixed on in a shipping build (ShowFlagsValues.inl); there a refracting see-through
    // slot can still shift the pixels around it.
    ShowFlags.SetTranslucency(true);
    ShowFlags.SetRefraction(false);
    // The capture draws every primitive of the world except the ones the resolve kept off its drawn list, for whatever
    // reason (BranchHidden: a surface with no switch, not a surface, an effect, a sprite, the sky, no material, and the
    // registered components the walk never visits), added to the capture's own hidden list for this pass. Why a
    // hidden list and not the drawn list alone: an object that has no component, as a level packed by FastGeo makes
    // them, cannot be listed, and only the hidden list draws it; it has no row of its own, so it draws row 0, its
    // material's kind. The limit: such an object's material cannot be checked while the game runs, so one with no
    // switch is drawn with its own look, read as a temperature; the scene tool's check in the editor, where the world
    // is not packed, is the gate (its dry run's "unswitched" list). A component added since the resolve is resolved
    // before this picture (NoteBranchSceneChanges, above), with one exception, hidden here: the actors of a level
    // the engine is still adding or removing, which the walk cannot see yet (AppendActorsOfUnwalkedLevels).
    // NOTE: the testbed holds no packed world, so no lane test shows a packed object drawn; the evidence is a large
    // packed city's runs against the same city unpacked (README, "Known limits").
    // With untagged objects hidden, an object with no component is untagged and must not be drawn: the capture then
    // draws the drawn list alone, as does a show-only list of the capture's own, narrowed to it (an actor of
    // ShowOnlyActors stands for its components). The capture's own hidden lists hide in every case.
    using RS::Thermal::Branch::ECaptureList;
    const ECaptureList List = RS::Thermal::Branch::BranchCaptureList(
        SavedShowOnly.Num() > 0 || SavedShowOnlyActors.Num() > 0, Config.UntaggedFallback == EUntaggedFallback::Hide);
    if (List == ECaptureList::HideKeptOff)
    {
        PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_LegacySceneCapture;
        HiddenComponents.Append(BranchHidden);
        AppendActorsOfUnwalkedLevels(*World, HiddenActors);
    }
    else
    {
        PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
        if (List == ECaptureList::OwnShowOnlyNarrowed)
        {
            ShowOnlyComponents.Reset();
            for (const TWeakObjectPtr<UPrimitiveComponent>& W : BranchDrawn)
            {
                const UPrimitiveComponent* const Prim = W.Get();
                if (Prim && (SavedShowOnly.Contains(W) || SavedShowOnlyActors.Contains(Prim->GetOwner())))
                {
                    ShowOnlyComponents.Add(W);
                }
            }
        }
        else
        {
            ShowOnlyComponents = BranchDrawn;
        }
        ShowOnlyActors.Reset();
    }
    TextureTarget = ThermalDataRT;
    PostProcessSettings.WeightedBlendables.Array.Empty();
    // The switch: this view's own user flags with the thermal bit ADDED, never replaced, so a level's own bits stay as
    // they are. The capture's own setting wins over the volumes' when it has one at a weight above 0, as in the
    // engine's blend.
    const int32 Bit = GetDefault<URsThermalBranchSettings>()->ViewUserFlagBit;
    const bool bSwitchOn = CVarThermalBranchSwitch.GetValueOnGameThread() != 0;
    if (bSwitchOn == bBranchSwitchOffLogged)   // the switch changed since the last line
    {
        bBranchSwitchOffLogged = !bSwitchOn;
        if (bSwitchOn)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: rs.Thermal.Branch.Switch is 1 again: the thermal side is drawn."), *GetName());
        }
        else
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[branch] %s: rs.Thermal.Branch.Switch is 0: the capture leaves its thermal bit off, so ")
                TEXT("its pictures are the scene materials' own unlit look and hold no thermal value (a negative ")
                TEXT("control)."), *GetName());
        }
    }
    PostProcessSettings.UserFlags = RS::Thermal::Branch::BranchViewUserFlags(
        VolumeUserFlagsAt(*World, GetComponentLocation()), SavedOverrideUserFlags != 0, SavedUserFlags,
        SavedBlendWeight, Bit, bSwitchOn);
    PostProcessSettings.bOverride_UserFlags = true;
    // NOTE: the engine drops a capture's own post-process settings at a blend weight of 0, the thermal bit with them
    // (SceneCaptureRendering.cpp: OverridePostProcessSettings(..., PostProcessBlendWeight), which returns at 0). At 0
    // the pass takes the smallest weight the engine applies: the user flags are set whole at any weight above 0, and
    // the blended settings move by a ten-thousandth.
    if (PostProcessBlendWeight <= 0.0f) { PostProcessBlendWeight = KINDA_SMALL_NUMBER; }

    // The terrain's values for the scene line (and the weather picture, baked here): the landscape's material reads them
    // from the table in this view; MPC_ThermalScene is not written for it.
    BranchLand = RS::Thermal::Branch::FSceneValues();
    ComputeLandscapePassValues(BranchLand);
    DrainGpuIntoStage(RS::Thermal::EStage::GpuPre);
    if (bThermalUsesSunShadowDepthMap && Config.ThermalSceneMPC)
    {
        if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            {
                RS_THERMAL_STAGE_SCOPE(StageClock, ShadowDepth);
                // The scene's own materials cast the shadows here, so the capture runs their full base pass: what its
                // depth does not need (lighting, post-processing, see-through work) is switched off for it.
                RenderSunShadowDepthMap(*ThermalSubsys, /*bDepthOnlyShowFlags=*/true);
            }
            DrainGpuIntoStage(RS::Thermal::EStage::GpuShadow);
        }
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchTable);
        EnqueueBranchTableWrite(0.0f);   // after the shadow map: it sets the SunShadow_* values the scene line reads
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, CaptureThermal);
        RenderCapturePass();
    }
    DrainGpuIntoStage(RS::Thermal::EStage::GpuThermal);

    // ADR-0023's material-type picture: the same render with the scene line's switch on, so each pixel carries its
    // line's MaterialTypeId, then the switch off again for the next capture.
    if (ThermalIdRT && ThermalIdAsyncReadback && WantsMaterialIdPass())
    {
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, IdPass);
            EnqueueBranchTableWrite(1.0f);
            TextureTarget = ThermalIdRT;
            RenderCapturePass();
        }
        DrainGpuIntoStage(RS::Thermal::EStage::GpuId);
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, IdPass);
            EnqueueSlotReadback(*ThermalIdAsyncReadback, ThermalIdRT, TimingInfo);
            TextureTarget = ThermalDataRT;
        }
    }

    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Enqueue);
        EnqueueSlotReadback(*ThermalDataAsyncReadback, ThermalDataRT, TimingInfo);
    }

    ShowFlags = SavedShowFlags;
    PrimitiveRenderMode = SavedPRM;
    TextureTarget = SavedTarget;
    PostProcessSettings.WeightedBlendables.Array = MoveTemp(SavedBlendables);
    PostProcessSettings.bOverride_UserFlags = SavedOverrideUserFlags;
    PostProcessSettings.UserFlags = SavedUserFlags;
    PostProcessBlendWeight = SavedBlendWeight;
    ShowOnlyComponents = MoveTemp(SavedShowOnly);
    ShowOnlyActors = MoveTemp(SavedShowOnlyActors);
    HiddenComponents = MoveTemp(SavedHidden);
    HiddenActors = MoveTemp(SavedHiddenActors);
}

// ============================================================================
// Capture Processing
// ============================================================================

void UThermalSensor::GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const
{
    if (!RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        Super::GatherReadbackSlots(Out);   // stencil: the base image is the frame
        return;
    }
    if (ThermalDataAsyncReadback && ThermalDataAsyncReadback->IsInitialized())
    {
        Out.Add(FCameraReadbackSlot{ThermalDataAsyncReadback.Get(), TEXT("thermal"), true});
    }
    // The same gate CaptureThermalPass enqueues the id pass under.
    if (ThermalIdRT && ThermalIdAsyncReadback && ThermalIdAsyncReadback->IsInitialized() && WantsMaterialIdPass())
    {
        Out.Add(FCameraReadbackSlot{ThermalIdAsyncReadback.Get(), TEXT("material_type"), false});
    }
}

bool UThermalSensor::DrawsPostProcessMaterialData() const
{
    // Material mode keeps the stencil blendable on the component but strips it for its own passes
    // (CaptureThermalPass) and never reads the base image, so it must not change that sensor's view
    // state: its render path is unchanged by the post-process view-state rule.
    return !RS::Thermal::UsesPassInstances(Config.SourceMode) && Super::DrawsPostProcessMaterialData();
}

bool UThermalSensor::CutsCameraOnEveryRender() const
{
    // Both modes, every render. What the cut restarts is not in either image:
    //  - material mode: the first render is the (eps, T) pass — unlit, no anti-aliasing, no
    //    post-processing (CaptureThermalPass's show flags); the id pass that follows is a cut too,
    //    so both pictures are made under the same conditions (RS ADR-0023, 2026-11-23).
    //  - stencil mode: the one render is the lit scene, but the image is the stencil post-process
    //    material's — a per-pixel lookup of the class the custom stencil holds. The lit history a
    //    cut restarts (Lumen, temporal AA, exposure) never reaches it. Measured against a twin
    //    made to cut: the same pixels in every settled frame, 56 to 807 fewer wrong ones in the
    //    first frame after a move (UCameraSensorBase::RenderCapturePass).
    return true;
}

RS::PackedWorld::ESensorKind UThermalSensor::GetPackedWorldKind() const
{
    switch (Config.SourceMode)
    {
    case EThermalSourceMode::Branch:   return RS::PackedWorld::ESensorKind::ThermalBranch;
    case EThermalSourceMode::Material: return RS::PackedWorld::ESensorKind::ThermalMaterial;
    default:                           return RS::PackedWorld::ESensorKind::ThermalLookup;
    }
}

#if WITH_EDITOR
bool UThermalSensor::MakesFirstFrameShaderRoundsItself() const
{
    // Material mode: after the swap, in CaptureThermalPass (the NOTE there). Stencil mode draws the
    // scene's own materials and its post-process material: the base's rounds, before the passes.
    // Test: RealisticSensors.Thermal.FirstFrameShaders.*.
    return Config.SourceMode == EThermalSourceMode::Material;
}
#endif

bool UThermalSensor::EnqueuesBaseReadback() const
{
    // Material mode decodes its own (eps, T) pass; the base stencil image was read back and
    // thrown away every frame. Not reading it back keeps an unread queue from filling.
    return !RS::Thermal::UsesPassInstances(Config.SourceMode);
}

bool UThermalSensor::ExportReadbackFrame(const FReadbackFrame& Frame)
{
    bool bHaveData = false;
    FSensorTimingInfo EffectiveTimingInfo = Frame.TimingInfo;
    const bool bMaterial = RS::Thermal::UsesPassInstances(Config.SourceMode);
    // A readback poll (the copy-out of a landed pass) booked to the `poll` stage.
    auto TimedPoll = [this](TFunctionRef<FSensorAsyncReadback::EFramePollVerdict()> Poll)
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Poll);
        return Poll();
    };

    if (IsAsyncReadbackEnabled())
    {
        if (bMaterial)
        {
            // Material mode: per-pixel (eps, T_surface) come from the dual-pass RGBA readback.
            TArray<FLinearColor> ThermalRGBA;
            FSensorTimingInfo ThermalTimingInfo;
            if (ThermalDataAsyncReadback &&
                TimedPoll([&] { return ThermalDataAsyncReadback->PollResultForFrameHDR(Frame.Frame, ThermalRGBA, ThermalTimingInfo); }) ==
                    FSensorAsyncReadback::EFramePollVerdict::Matched)
            {
                bHaveData = true;
                EffectiveTimingInfo = ThermalTimingInfo;
                CachedTimingInfo = ThermalTimingInfo;
                // Rendezvous the ENVIRONMENT with these pixels by frame number, before
                // anything reads CapturedEnvironment (ADR-0025).
                AdoptCaptureViewForFrame(ThermalTimingInfo.FrameNumber);
                {
                    RS_THERMAL_STAGE_SCOPE(StageClock, Decode);
                    DecodeMaterialPassPixels(ThermalRGBA);
                }

                // ADR-0023: the gated id pass, paired to this frame by the readback rendezvous
                // (the "material_type" slot when it is on — GatherReadbackSlots). A slip would decode one frame's
                // id mask against another frame's temperatures — plausible, and wrong — so it
                // is polled for exactly this frame; when the rendezvous exported the frame
                // without it (missed, timed out, failed) the mask is cleared, never reused.
                TArray<FLinearColor> IdRGBA;
                FSensorTimingInfo IdTimingInfo;
                if (Frame.Has(TEXT("material_type")) && ThermalIdAsyncReadback &&
                    TimedPoll([&] { return ThermalIdAsyncReadback->PollResultForFrameHDR(Frame.Frame, IdRGBA, IdTimingInfo); }) ==
                        FSensorAsyncReadback::EFramePollVerdict::Matched)
                {
                    RS_THERMAL_STAGE_SCOPE(StageClock, Decode);
                    DecodeIdPassPixels(IdRGBA);
                }
                else
                {
                    CachedMaterialType.Empty();
                }
            }
        }
        else
        {
            TArray<FLinearColor> HDRPixels;
            FSensorTimingInfo AsyncTimingInfo;
            bool bPolled = false;
            {
                RS_THERMAL_STAGE_SCOPE(StageClock, Poll);
                bPolled = PollAsyncPixelsHDRForFrame(Frame.Frame, HDRPixels, AsyncTimingInfo);
            }
            if (bPolled)
            {
                bHaveData = true;
                EffectiveTimingInfo = AsyncTimingInfo;
                CachedTimingInfo = AsyncTimingInfo;
                AdoptCaptureViewForFrame(AsyncTimingInfo.FrameNumber);

                RS_THERMAL_STAGE_SCOPE(StageClock, Decode);
                ExtractClassIDs(HDRPixels);
                // Stencil mode: derive per-pixel (Eps, T_surface) from LUT.
                PopulatePerPixelFromLUT();
            }
        }
    }

    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    {
        RS_THERMAL_STAGE_SCOPE(StageClock, TempField);
        ComputeTemperatureField();
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Range);
        DetectTemperatureRange();
    }

    TArray<FString> OutputFiles;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Thermal_ExportOutputs);
        OutputFiles = ExportOutputs(EffectiveTimingInfo);
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Metadata);
        ExportFrameMetadata(EffectiveTimingInfo, OutputFiles);
    }

    if (bEnableVisualizationRT && VisualizationRT)
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Visualization);
        TArray<FColor> VisualizationPixels;
        GenerateVisualizationPixels(VisualizationPixels);
        UploadVisualizationPixels(VisualizationPixels);
    }

    FramesExported++;
    ++StageClock.ExportedFrames;
    return true;
}

// ============================================================================
// Stencil Extraction
// ============================================================================

void UThermalSensor::ExtractClassIDs(const TArray<FLinearColor>& HDRPixels)
{
    CachedStencilValues.SetNumUninitialized(HDRPixels.Num());

    for (int32 i = 0; i < HDRPixels.Num(); i++)
    {
        CachedStencilValues[i] = static_cast<uint8>(
            FMath::RoundToInt(FMath::Clamp(HDRPixels[i].R * 255.0f, 0.0f, 255.0f)));
    }
}

// ============================================================================
// Per-Pixel Population (stencil mode → LUT lookup)
// ============================================================================

void UThermalSensor::PopulatePerPixelFromLUT()
{
    // Each pixel's stencil indexes the stencil table of the frame's capture (AdoptCaptureViewForFrame; RS ADR-0051): what
    // each value stood for when it was drawn, whatever changed since. A frame with no snapshot reads the table in force.
    // Test: RealisticSensors.Labels.Readers.ThermalFrameExportsWithTheTableOfItsCapture.
    const FThermalStencilTable& Table = CapturedStencilTable.IsValid() ? *CapturedStencilTable : *RefreshStencilTable();
    const int32 PixelCount = CachedStencilValues.Num();
    CachedEps.SetNumUninitialized(PixelCount);
    CachedT_surface.SetNumUninitialized(PixelCount);

    // M3.10.7: stencil mode has no per-pixel actor or normal, so the whole frame
    // shares the environment resolved at the sensor's location (CapturedEnvironment),
    // a flat sun mask of 1.0, and the global sun-elevation factor (0 at night, so
    // no daytime solar bump after dark). "No sun" can also mean SolarSurfaceGain_C
    // == 0 in the climate profile (overcast).
    const float AirT = CapturedEnvironment.AirTemperature_C;
    // The CAPTURE's sun elevation, not the current one: this runs on a readback that is
    // 1-2 frames old (ADR-0025).
    //
    // NOTE: `sin(elev)^k` is CORRECT HERE, and is deliberately not the atmospheric-only factor
    // the MATERIAL-mode pushes moved to in 2026-09-20's F1 fix. That fix exists because a
    // material pattern multiplies the gain by a per-pixel `sat(N·Sun)`, which already carries
    // the geometric sin(elev) — so the gain beside it may only be the atmospheric remainder.
    // Stencil mode has no per-pixel normal and no such factor (the comment above: "a flat sun
    // mask of 1.0"): `T = air + α·gain` is the face-up-sheet form, whose whole solar factor IS
    // `m·sin^(k−1)` with `m = sin(elev)`, i.e. `sin^k`. Changing this line would make a stencil
    // frame 1/sin(elev) too warm. This is now the ONLY remaining per-pixel consumer of the
    // elevation factor: the other candidate, `ComputeEnvFieldTexel`'s representative flat-terrain
    // `T_surf`, turned out to be DEAD and was deleted with its ElevFac parameter (2026-09-20)
    // rather than annotated as a second flat-sheet site.
    const float SolarSurfGain = CapturedEnvironment.SolarSurfaceGain_C * CapturedElevFac;
    // Stencil mode has no per-pixel normal, so the sky-view factor is uniform =
    // the environment's SkyOpenness (the per-pixel isotropic SVF is a material-mode
    // refinement — Task C). Filled for all pixels; ComputeTemperatureField only
    // uses it on the low-emissivity ones.
    const float UniformSkyView = FMath::Clamp(CapturedEnvironment.SkyOpenness, 0.0f, 1.0f);
    CachedSkyView.SetNumUninitialized(PixelCount);
    // Stencil mode cannot tell sky from an unlabeled mesh — an unlabeled pixel is NOT a
    // sky pixel, so nothing here is background and the NaN/invalid path handles it.
    CachedBackground.Init(false, PixelCount);

    for (int32 i = 0; i < PixelCount; i++)
    {
        const uint8 Stencil = CachedStencilValues[i];

        // Unlabeled pixels (stencil 0) → NaN sentinel, ComputeTemperatureField skips
        if (Stencil == 0)
        {
            CachedT_surface[i] = std::numeric_limits<float>::quiet_NaN();
            CachedEps[i] = 0.0f;
            CachedSkyView[i] = 0.0f;
            continue;
        }

        CachedEps[i] = Table.Emissivity[Stencil];
        CachedSkyView[i] = UniformSkyView;
        if (Table.Fixed[Stencil])
        {
            CachedT_surface[i] = Table.Temperature[Stencil];
        }
        else
        {
            CachedT_surface[i] = AirT + Table.SolarAbsorptivity[Stencil] * SolarSurfGain;
        }
    }
}

// ============================================================================
// Per-Pixel Population (material mode → RGBA decode)
// ============================================================================
//
// What M_ThermalPass renders (how the four channels carry it, the sign of T_surface in
// particular: Thermal/ThermalPixelDecode.h):
//   Emissivity (0–1), in R
//   T_surface  (°C; computed in shader via texture sample or
//                   Lerp(BaseT_C + α_s·SolarGain_C·sunShade, FixedTemperature_C, IsFixed),
//                   where BaseT_C / SolarGain_C are per-actor MID scalars set from
//                   GetEnvironmentAt(actor centroid) and sunShade = max(0, n·SunDir)·SunVisibility)
//   F_sky      (M3.10.7 Task C: the per-pixel sky-view factor
//               min(saturate((1 + n·up)/2), SkyOpenness) — drives the (1-ε) reflected
//               term in ComputeTemperatureField below. If the material hasn't been
//               updated yet it writes 0 in B, in which case low-emissivity surfaces
//               reflect at air temperature rather than the cold sky — see EDITOR_TODO Task C.)
//   validity, in A (1 = a pixel M_ThermalPass rendered; 0 = nothing rendered here)
//
// BACKGROUND IS NOT "A == 0". Measured on the M1 map (probe session
// `BgProbe_1788219251`, frame 1): all 72,105 sky pixels arrive VALID and ALL-ZERO —
// A >= 0.5 with R = G = B = 0, i.e. eps 0, T 0.0 (not NaN), F_sky 0. Decoded as a
// surface those produce `Evaluate(T=0, eps=0, F_sky=0)` = the pure reflected
// environment = the air temperature exactly, day and night: plausible output standing
// in for the sky. So the all-zero test below is required, and the decode is shared with
// the automation tests through RS::Thermal::DecodeMaterialPassPixel
// (Thermal/ThermalPixelDecode.h).
//
// WHAT A BACKGROUND PIXEL WRITES TO EACH CHANNEL. The debug channels describe a
// SURFACE, and a background pixel has none, so they carry the sentinel every consumer
// already skips; the apparent-temperature images carry what the CAMERA sees, which is
// a blackbody sky (contract section 9, "empty pixels encode sky"):
//     debug_surface_temp           NaN     (no surface)
//     debug_emissivity             0       (no surface)
//     debug_sky_view_factor        0       (no surface)
//     debug_apparent_minus_surface NaN     (no surface to take a difference against)
//     debug_material_type          0       (unchanged — the id pass clears to 0)
//     raw / debug_measured_temp    T_sky   (CapturedEnvironment.SkyTemperatureInband_C —
//                                           the 8-14 µm sky since ADR-0031, because this is
//                                           what the CAMERA sees, not what the balance uses)
// The stage harness reduces crops with nanmean/nanmin/nanmax and drops exact-zero
// pixels (`mask_zero`), so this is the encoding it is already built to skip.
//   (The per-pixel material-type id is NOT in this pass — it comes from the gated
//    second id pass; see DecodeIdPassPixels / ADR-0023.)

void UThermalSensor::DecodeMaterialPassPixels(const TArray<FLinearColor>& RGBA)
{
    RS::Thermal::DecodeMaterialPassPicture(RGBA, CachedEps, CachedT_surface, CachedSkyView, CachedBackground);
}

// ADR-0023: decode the gated material-id pass. In that pass the swapped MIDs flood
// emissive with their MaterialTypeId (bEmitMaterialId=1), so every channel carries
// the id; read R. Background clears to 0 (the id itself encodes validity, so no A
// test is needed here). Only called when the id pass actually ran this frame.
void UThermalSensor::DecodeIdPassPixels(const TArray<FLinearColor>& RGBA)
{
    RS::Thermal::DecodeIdPassPicture(RGBA, CachedMaterialType);
}

// ============================================================================
// Temperature Field Computation
// ============================================================================
//
// Mode-agnostic: reads CachedEps + CachedT_surface (populated by either the
// stencil-mode LUT lookup or the material-mode RGBA decode), runs the
// Stefan-Boltzmann radiance balance into the clean CachedTemperature, then the detector stack
// (MTF, FPN, NETD, dead pixels) into the CachedMeasured copy only (RS ADR-0048 decision 13).

void UThermalSensor::ComputeTemperatureField()
{
    const int32 PixelCount = CachedT_surface.Num();
    CachedTemperature.SetNumUninitialized(PixelCount);            // CLEAN apparent-T (ground truth)
    CachedApparentMinusSurface.SetNumUninitialized(PixelCount);   // debug channel (from the clean channel)

    // The per-pixel loop is three named stages —
    // RadianceModel (physics) → DetectorStack (hardware) → Display (view) —
    // see ThermalRadiancePipeline.h. R-grey behaviour is bit-identical to the
    // pre-refactor fused loop.
    //
    // Slice 2 channel split: the per-pixel loop fills the CLEAN apparent-T
    // (CachedTemperature, no detector effects) + a ValidMask; the DetectorStack
    // then runs as a whole-image pass into CachedMeasured (the measured_temp
    // channel). MTF needs neighbours, so it cannot live in the per-pixel loop.
    FThermalRadianceModel Radiance;
    if (Config.SpectralMode == EThermalSpectralMode::RBand)
    {
        Radiance.InitRBand(Config.BandLowMicrons, Config.BandHighMicrons);
    }
    else
    {
        Radiance.InitRGrey();
    }

    // Resolve the frame's detector settings into the stack. Dead-pixel stuck value
    // is resolved here (the struct stays UE-Config-free so it g++-compiles offline).
    // ADR-0048 decision 13 (amended 2026-11-12): from CapturedDetector, the settings this frame
    // was CAPTURED under (PrepareCapture's snapshot), never the live Config — the export runs a
    // few ticks after the capture, and a configure_sensor in between belongs to later frames.
    const FThermalDetectorSettings& Settings = CapturedDetector;
    FThermalDetectorStack Detector;
    Detector.bEnableMTF        = Settings.bEnableMTF;
    Detector.MTFSigmaPixels    = Settings.MTFBlurSigmaPixels;
    Detector.bEnableFPN        = Settings.bEnableFPN;
    Detector.FPNGainSigma      = Settings.FPNGainSigma;
    Detector.FPNOffsetSigmaC   = Settings.FPNOffsetSigmaC;
    Detector.NETD_C            = Settings.NETD_C;
    Detector.bEnableDeadPixels = Settings.bEnableDeadPixels;
    Detector.DeadPixelFraction = Settings.DeadPixelFraction;
    Detector.FixedPatternSeed  = Settings.FixedPatternSeed;
    switch (Settings.DeadPixelMode)
    {
        case EThermalDeadPixelMode::StuckHot:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::StuckHot;
            Detector.DeadStuckValueC = Settings.MaxDisplayTemp_C;
            break;
        case EThermalDeadPixelMode::Dead:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::Dead;
            Detector.DeadStuckValueC = std::numeric_limits<float>::quiet_NaN();
            break;
        case EThermalDeadPixelMode::StuckCold:
        default:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::StuckCold;
            Detector.DeadStuckValueC = Settings.MinDisplayTemp_C;
            break;
    }

    // ValidMask[i] = pixel carries thermal data (not the NaN "unlabeled" sentinel).
    // Threaded into the detector so a dead site on an unlabeled pixel stays NaN.
    TArray<bool> ValidMask;
    ValidMask.SetNumUninitialized(PixelCount);

    // Uniform endpoints for the (1-ε) reflected term: the sky-open fraction sees
    // the cold sky (T_sky), the remainder sees air-temperature surroundings
    // (buildings, ground, atmosphere). M3.10.7: T_sky / T_air from the capture-time
    // environment at the sensor's location; the *mix* is per-pixel — CachedSkyView[i]
    // is the per-pixel sky-view factor F_sky (material mode: min(isotropic SVF from
    // the surface normal, env SkyOpenness); stencil mode: uniform = env SkyOpenness).
    // Endpoints are in the radiance model's native units (Kelvin⁴ for R-grey, in-band
    // radiance for R-band); precomputed once, the per-pixel F_sky mix is in Evaluate.
    //
    // ADR-0031: the sky endpoint is the IN-BAND (8-14 µm) sky, not the broadband one. What the
    // camera sees reflected is window radiance; what a surface loses heat to is the broadband
    // hemisphere. `ComputeEquilibrium_C` keeps `SkyTemperature_C` and this keeps
    // `SkyTemperatureInband_C` — one resolve, two numbers, each read where it is the right
    // quantity. The difference is 24-37 K of sky, which on ε = 0.05 is 17-30 K of picture.
    //
    // ADR-0032: the hemispherical sky above is now only the beta = 0 ROW. Each pixel reflects the
    // sky ITS OWN TILT sees, recovered from the same F_sky channel, and the `(1 − F_sky)` partner
    // is the GROUND rather than the air. What ADR-0031 left as a DEBT here — "right only for a
    // HORIZONTAL DIFFUSE reflector", a vertical surface ~28-39 K too cold — is what the table
    // below pays. SPECULAR is still deferred (decision 4): the reflected direction needs the
    // normal's AZIMUTH and no channel carries it.
    //
    // TODO(test): NO UNIT TEST GUARDS THIS LINE. The automation suite's
    // `Sky.Inband.ApparentTemperatureError` proves the SIZE of the change by running the same
    // `FThermalRadianceModel` directly on both skies — it does not read a sensor, and reverting
    // this line to `SkyTemperature_C` leaves the whole suite GREEN (measured 2026-09-21). What
    // actually catches it is the stage staircase: S13's "background reads the in-band T_sky"
    // check separates the two skies by 22.8 K at a 0.1 °C tolerance, and S12's radiometric ladder
    // moves with it. The cheap missing fence is a NullRHI capture that drives one frame and reads
    // `CachedTemperature` at a background pixel; it needs a world, a sensor and a render target,
    // which is why it is a TODO and not a line of this commit. Until it exists, a change here is
    // only verified by running the stages.
    const float SkyEndpoint = Radiance.EnvEndpoint(CapturedEnvironment.SkyTemperatureInband_C);
    const float AirEndpoint = Radiance.EnvEndpoint(CapturedEnvironment.AirTemperature_C);

    // ---- ADR-0032: the per-tilt sky, and the ground under it ---------------------------------
    //
    // ONE table per capture, 37 entries over beta = 0…180° in 5° steps. Built from the environment's own
    // resolve outputs, so it cannot disagree with the hemispherical sky beside it: entry 0 IS
    // `SkyInbandEmissivity` by construction (see `BuildSkyTiltTable`), which is what makes a
    // FACE-UP pixel bit-unchanged against ADR-0031 and is why S12's horizontal plates do not move.
    //
    // A hand-built environment (one that never went through the resolve — every field 0) yields
    // an invalid table, and the code below falls back to the single hemispherical endpoint, i.e.
    // to ADR-0031 exactly. That is the honest degenerate: with no resolve there is no eps_s and
    // therefore no angular law to apply.
    CapturedSkyTiltTable = RS::Thermal::BuildSkyTiltTable(
        CapturedEnvironment.SkyInbandTotalEmissivityLBL,
        CapturedEnvironment.SkyInbandClearEmissivity,
        CapturedEnvironment.CloudFractionEffective,
        CapturedEnvironment.AirTemperature_C);
    const bool bHaveTiltTable = CapturedSkyTiltTable.IsValid();

    // The table in the RADIANCE MODEL's own units, resolved once here rather than per pixel.
    // Per-pixel we would need `B⁻¹(eps_w·B(T_air))` and then `EnvEndpoint` of that — a bisection
    // per pixel, ~260k of them at 512². Precomputing 19 of them and interpolating the ENDPOINTS
    // is exact for R-band (the endpoint is linear in eps_w there, because `EnvEndpoint` of the
    // band inverse of `eps_w·B(T_air)` IS `eps_w·B(T_air)` up to the LUT round-trip — the
    // structure ADR-0031's reviewer verified and this deliberately keeps) and second-order in
    // R-grey, the degenerate rung.
    RS::Thermal::FTemperatureFieldSetup Setup;
    Setup.Radiance = &Radiance;
    Setup.bHaveTiltTable = bHaveTiltTable;
    Setup.SkyEndpoint = SkyEndpoint;
    Setup.AirEndpoint = AirEndpoint;
    Setup.BackgroundTemperatureC = CapturedEnvironment.SkyTemperatureInband_C;
    Setup.FallbackSkyView = FMath::Clamp(CapturedEnvironment.SkyOpenness, 0.0f, 1.0f);
    for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
    {
        Setup.SkyEndpointByTilt[j] = Radiance.EnvEndpoint(
            RS::Thermal::SkyTemperatureInbandFromEmissivity(
                CapturedSkyTiltTable.WindowEmissivity[j], CapturedEnvironment.AirTemperature_C));
    }

    // ADR-0032 decision 2. The `(1 − F_sky)` partner is the GROUND the surface faces, not the air
    // — by day the landscape level runs well above air and by night below it, and that half of a
    // leaning surface's hemisphere is the larger term of the two in daylight. Falls back to air
    // where there is no landscape level (logged once, in PrepareCapture).
    //
    // DEBT(physics): the BALANCE still uses `T_ground ≡ T_air` — see the DEBT at
    // `ComputeEquilibrium_C`. That is ADR-0026's domain and changing it moves every level, so
    // ADR-0032 deliberately moved only the RENDER. The two therefore disagree about what is under
    // a surface, and the render is the one that is right.
    Setup.GroundEndpoint = Radiance.EnvEndpoint(CapturedGroundTemperature_C);

    // The per-pixel balance (background, no data, or a surface): RS::Thermal::TemperatureFieldPixel.
    RS::Thermal::TemperatureFieldPixels(Setup, RS::Thermal::FTemperatureFieldArrays{
        CachedT_surface, CachedEps, CachedSkyView, CachedBackground,
        CachedTemperature, CachedApparentMinusSurface, ValidMask});

    // DetectorStack (Plan 2 Slice 2): measured_temp = clean apparent-T + the ordered
    // hardware stages (MTF → gain/offset → NETD → dead pixels). When no stage is
    // enabled, CachedMeasured is a verbatim copy of the clean channel (zero drift) —
    // this is the no-regression gate (staircase asserts on the clean CachedTemperature).
    CachedMeasured = CachedTemperature;
    if (Detector.AnyStageEnabled())
    {
        Detector.ApplyImage(CachedMeasured, ValidMask, ImageWidth, ImageHeight, NoiseRNG);
    }

    // Heating-rate debug channel (M3.10.7): d(apparent temp)/dt in °C per *simulated*
    // minute, using the subsystem's one thermal clock (so it's physically meaningful
    // regardless of the clock rate; the counter is advanced by Tick AND by one-shot
    // solves, so a spin-up's span counts too). NaN while the clock is frozen, on the
    // first frame, or where either frame is NaN. Then snapshot for next frame.
    //
    // Per-pixel behaviour at near-equilibrium / mult=1: when ΔT for a given pixel falls
    // below the float32 representable step (~1e-5 °C around 30 °C), the subtraction
    // rounds to exactly 0 and the rate prints as 0 °C/min — a *correct* answer for
    // "this pixel didn't measurably change since the last capture". The CARLA palette
    // happens to map 0 to bg-green; pixels near equilibrium therefore visually merge
    // into the background. That's a colormap quirk, not a math bug.
    {
        // The CAPTURE's thermal seconds, not the live clock: both ends of this difference
        // have to belong to the frames being differenced, or a solve that lands between a
        // capture and its readback is attributed to the wrong frame (ADR-0025).
        const double NowSim = CapturedThermalSeconds;
        const bool   bHavePrev = (CachedTemperaturePrev.Num() == PixelCount && PrevThermalSeconds >= 0.0 && NowSim > PrevThermalSeconds);
        const float  DtMin = bHavePrev ? (float)((NowSim - PrevThermalSeconds) / 60.0) : 0.0f;

        CachedHeatingRate.SetNumUninitialized(PixelCount);
        RS::Thermal::HeatingRatePixels(CachedTemperature, CachedTemperaturePrev, bHavePrev, DtMin, CachedHeatingRate);
        CachedTemperaturePrev = CachedTemperature;   // snapshot (cheap: ~one memcpy per frame)
        PrevThermalSeconds = NowSim;
    }
}

// ============================================================================
// Temperature Statistics
// ============================================================================

void UThermalSensor::DetectTemperatureRange()
{
    if (CachedTemperature.Num() == 0)
    {
        return;
    }

    float DetectedMin = TNumericLimits<float>::Max();
    float DetectedMax = TNumericLimits<float>::Lowest();

    for (float T : CachedTemperature)
    {
        if (FMath::IsNaN(T)) { continue; }
        DetectedMin = FMath::Min(DetectedMin, T);
        DetectedMax = FMath::Max(DetectedMax, T);
    }

    LastMinTemperature = DetectedMin;
    LastMaxTemperature = DetectedMax;
}

// ============================================================================
// Temperature Normalization & Colorization
// ============================================================================

float UThermalSensor::NormalizeValue(float V, float MinV, float MaxV)
{
    const float Range = FMath::Max(MaxV - MinV, (float)KINDA_SMALL_NUMBER);
    return FMath::Clamp((V - MinV) / Range, 0.0f, 1.0f);
}

// Debug-channel plumbing (M3.10.7): every debug channel is just one of the
// per-pixel arrays already computed each frame + a channel-appropriate range.
const TArray<float>* UThermalSensor::GetDebugChannelArray(EThermalDebugChannel Channel) const
{
    switch (Channel)
    {
        case EThermalDebugChannel::SurfaceTemperature:   return CachedT_surface.Num()            ? &CachedT_surface            : nullptr;
        case EThermalDebugChannel::Emissivity:           return CachedEps.Num()                  ? &CachedEps                  : nullptr;
        case EThermalDebugChannel::SkyViewFactor:        return CachedSkyView.Num()              ? &CachedSkyView              : nullptr;
        case EThermalDebugChannel::ApparentMinusSurface: return CachedApparentMinusSurface.Num() ? &CachedApparentMinusSurface : nullptr;
        case EThermalDebugChannel::HeatingRate:          return CachedHeatingRate.Num()          ? &CachedHeatingRate          : nullptr;
        case EThermalDebugChannel::MeasuredTemperature:  return CachedMeasured.Num()             ? &CachedMeasured             : nullptr;
        case EThermalDebugChannel::MaterialType:         return CachedMaterialType.Num()         ? &CachedMaterialType         : nullptr;
        case EThermalDebugChannel::ApparentTemperature:
        default:                                         return CachedTemperature.Num()          ? &CachedTemperature          : nullptr;
    }
}

void UThermalSensor::GetDebugChannelDisplayRange(EThermalDebugChannel Channel, const TArray<float>& Field, float& OutMin, float& OutMax) const
{
    switch (Channel)
    {
        // Semantic channels carry their own fixed, physically-meaningful ranges —
        // the Display window (Manual/AGC) applies only to TEMPERATURE channels.
        case EThermalDebugChannel::Emissivity:
        case EThermalDebugChannel::SkyViewFactor:        OutMin = 0.0f;  OutMax = 1.0f;  return;
        case EThermalDebugChannel::ApparentMinusSurface: OutMin = -5.0f; OutMax = 5.0f;  return;   // °C
        case EThermalDebugChannel::HeatingRate:          OutMin = -2.0f; OutMax = 2.0f;  return;   // °C / simulated minute
        case EThermalDebugChannel::MaterialType:                                                   // ADR-0023: categorical id
        {                                                                                          //   0..Types+2, not a Display quantity
            const int32 NumTypes = Config.MaterialLibrary ? Config.MaterialLibrary->Types.Num() : 0;
            OutMin = 0.0f; OutMax = (float)(NumTypes + RS::MaterialTypeId::FirstType); return;
        }
        case EThermalDebugChannel::SurfaceTemperature:                                             // temperature channels →
        case EThermalDebugChannel::MeasuredTemperature:                                            //   Display leg (rung b):
        case EThermalDebugChannel::ApparentTemperature:                                            //   Manual window or AGC.
        default:                                         break;
    }

    // Plan 2 rung (b): the Display leg resolves the temperature-channel window —
    // Manual returns the static knobs; AGC percentile-clips the actual field.
    FThermalDisplay Display;
    Display.WindowMode = (Config.DisplayMode == EThermalDisplayMode::AGC)
                             ? FThermalDisplay::EWindowMode::AGC
                             : FThermalDisplay::EWindowMode::Manual;
    Display.ManualMinC        = Config.MinDisplayTemp_C;
    Display.ManualMaxC        = Config.MaxDisplayTemp_C;
    Display.AGCLowPercentile  = Config.AGCLowPercentile;
    Display.AGCHighPercentile = Config.AGCHighPercentile;
    Display.AGCMinSpanC       = Config.AGCMinSpanC;
    Display.ResolveWindow(Field, OutMin, OutMax);
}

FColor UThermalSensor::ValueToColor(float Value, float MinV, float MaxV) const
{
    // NaN / no-data pixels render as black
    if (FMath::IsNaN(Value)) { return FColor(0, 0, 0, 255); }

    float T = NormalizeValue(Value, MinV, MaxV);

    // Plan 2 rung (b): polarity flips the normalized value before the palette, so a
    // single toggle gives white-hot ↔ black-hot for EVERY palette (grayscale, Ironbow,
    // Rainbow). View-only — the raw EXR field is untouched.
    if (Config.bInvertPolarity) { T = 1.0f - T; }

    switch (Config.ColorPalette)
    {
    case EThermalColorPalette::WhiteHot:
    {
        uint8 V = static_cast<uint8>(T * 255.0f);
        return FColor(V, V, V, 255);
    }

    case EThermalColorPalette::BlackHot:
    {
        uint8 V = static_cast<uint8>((1.0f - T) * 255.0f);
        return FColor(V, V, V, 255);
    }

    case EThermalColorPalette::Ironbow:
    {
        float R, G, B;
        if (T < 0.25f)
        {
            float S = T / 0.25f;
            R = 0.0f; G = 0.0f; B = 0.5f + 0.5f * S;
        }
        else if (T < 0.5f)
        {
            float S = (T - 0.25f) / 0.25f;
            R = S; G = 0.0f; B = 1.0f - S;
        }
        else if (T < 0.75f)
        {
            float S = (T - 0.5f) / 0.25f;
            R = 1.0f; G = S; B = 0.0f;
        }
        else
        {
            float S = (T - 0.75f) / 0.25f;
            R = 1.0f; G = 1.0f; B = S;
        }
        return FColor(
            static_cast<uint8>(R * 255.0f),
            static_cast<uint8>(G * 255.0f),
            static_cast<uint8>(B * 255.0f), 255);
    }

    case EThermalColorPalette::Rainbow:
    {
        float Hue = (1.0f - T) * 240.0f;
        return FLinearColor::MakeFromHSV8(
            static_cast<uint8>(Hue / 360.0f * 255.0f), 230, 230).ToFColor(false);
    }

    default:
    {
        uint8 V = static_cast<uint8>(T * 255.0f);
        return FColor(V, V, V, 255);
    }
    }
}

FColor UThermalSensor::TemperatureToColor(float T_C) const
{
    return ValueToColor(T_C, Config.MinDisplayTemp_C, Config.MaxDisplayTemp_C);
}

// ============================================================================
// Visualization
// ============================================================================

void UThermalSensor::GenerateVisualizationPixels(TArray<FColor>& OutPixels)
{
    if (CachedTemperature.Num() == 0)
    {
        return;
    }

    OutPixels.SetNumUninitialized(CachedTemperature.Num());

    RS::ForEachPixelParallel(CachedTemperature.Num(), [this, &OutPixels](int32 i)
    {
        OutPixels[i] = TemperatureToColor(CachedTemperature[i]);
    });
}

// ============================================================================
// Export Processing
// ============================================================================

TArray<FString> UThermalSensor::ExportOutputs(const FSensorTimingInfo& TimingInfo)
{
    TArray<FString> ExportedPaths;

    auto ExportOne = [&](const FThermalOutputConfig& Cfg)
    {
        // Raw EXR channels and image (PNG) channels are booked to separate stages.
        const bool bRawExr = (Cfg.OutputType == EThermalOutputType::TemperatureRawEXR);
        RS::Thermal::FScopedStage ChannelStage(StageClock,
            bRawExr ? RS::Thermal::EStage::OutRaw : RS::Thermal::EStage::OutPng);
        const TArray<float>* Field = GetDebugChannelArray(Cfg.DebugChannel);
        if (!Field || Field->Num() == 0) { return; }
        // The display window is read only by the 8/16-bit and colorized encodings; a raw EXR writes
        // the field as-is, so it is not resolved for one (under AGC that is a full sort of the field
        // per temperature channel).
        float MinV = 0.0f, MaxV = 1.0f;
        if (!bRawExr)
        {
            GetDebugChannelDisplayRange(Cfg.DebugChannel, *Field, MinV, MaxV);
        }

        FString FilePath;
        switch (Cfg.OutputType)
        {
        case EThermalOutputType::TemperatureRawEXR:
            FilePath = ExportFieldRawEXR(Cfg.Subfolder, TimingInfo, *Field,
                FThermalOutputConfig::IsCelsiusChannel(Cfg.DebugChannel)
                    ? ESensorPixelEncoding::FloatCelsius : ESensorPixelEncoding::FloatScalar);
            break;
        case EThermalOutputType::TemperatureNorm16: FilePath = ExportFieldNorm16PNG(Cfg.Subfolder, TimingInfo, *Field, MinV, MaxV); break;
        case EThermalOutputType::Grayscale8:        FilePath = ExportFieldGrayscale8PNG(Cfg.Subfolder, TimingInfo, *Field, MinV, MaxV); break;
        case EThermalOutputType::Colorized:         FilePath = ExportFieldColorizedPNG(Cfg, TimingInfo, *Field, MinV, MaxV); break;
        }
        if (!FilePath.IsEmpty()) { ExportedPaths.Add(FilePath); }
    };

    for (const FThermalOutputConfig& OutputConfig : Outputs)
    {
        if (OutputConfig.IsValid()) { ExportOne(OutputConfig); }
    }

    // M3.10.7: one-shot dump of every debug channel (default off — pure extra I/O; the
    // channels are computed every frame regardless). Writes EXR (raw °C / unitless float)
    // *and* a sibling colorized PNG, mirroring the `raw/` + `raw_colorized/` pattern so test
    // scripts can read precise per-pixel values while authors keep the visualization.
    if (Config.bExportAllDebugChannels)
    {
        static const EThermalDebugChannel AllDebugChannels[] = {
            EThermalDebugChannel::SurfaceTemperature,
            EThermalDebugChannel::Emissivity,
            EThermalDebugChannel::SkyViewFactor,
            EThermalDebugChannel::ApparentMinusSurface,
            EThermalDebugChannel::HeatingRate,
            EThermalDebugChannel::MeasuredTemperature,   // Plan 2 Slice 2 — measured_temp
            EThermalDebugChannel::MaterialType,          // ADR-0023 — material_type (categorical GT mask)
        };
        for (EThermalDebugChannel Ch : AllDebugChannels)
        {
            const FString Label = FThermalOutputConfig::GetDebugChannelLabel(Ch);
            const FString DebugSub = FString::Printf(TEXT("debug_%s"), *Label);

            // EXR: raw float field, deterministic, what test.py asserts against.
            FThermalOutputConfig ExrCfg(true, DebugSub, EThermalOutputType::TemperatureRawEXR);
            ExrCfg.DebugChannel = Ch;
            ExportOne(ExrCfg);

            // Colorized PNG sibling: matches the `raw/` ↔ `raw_colorized/` convention.
            FThermalOutputConfig PngCfg(true, DebugSub + TEXT("_colorized"), EThermalOutputType::Colorized);
            PngCfg.DebugChannel = Ch;
            ExportOne(PngCfg);
        }
    }

    return ExportedPaths;
}

FString UThermalSensor::ExportFieldRawEXR(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field,
    ESensorPixelEncoding Encoding)
{
    TArray<FLinearColor> Pixels;
    Pixels.SetNumUninitialized(Field.Num());
    RS::ForEachPixelParallel(Field.Num(), [&Field, &Pixels](int32 i)
    {
        const float V = Field[i];   // NaN passes through to EXR (standard "no data" for float images)
        Pixels[i] = FLinearColor(V, V, V, 1.0f);
    });

    return EmitHdrChannel(TimingInfo, Subfolder, MoveTemp(Pixels), Encoding);
}

FString UThermalSensor::ExportFieldNorm16PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV)
{
    TArray<FColor> Pixels;
    Pixels.SetNumUninitialized(Field.Num());
    RS::ForEachPixelParallel(Field.Num(), [&Field, &Pixels, MinV, MaxV](int32 i)
    {
        if (FMath::IsNaN(Field[i])) { Pixels[i] = FColor(0, 0, 0, 255); return; }
        const uint16 V16 = static_cast<uint16>(NormalizeValue(Field[i], MinV, MaxV) * 65535.0f);
        Pixels[i] = FColor((V16 >> 8) & 0xFF, V16 & 0xFF, 0, 255);
    });

    return EmitImageChannel(TimingInfo, Subfolder, TEXT("png"), MoveTemp(Pixels), ESensorPixelEncoding::Norm16RG,
        EImageExportFormat::PNG, 0);
}

FString UThermalSensor::ExportFieldGrayscale8PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV)
{
    TArray<FColor> Pixels;
    Pixels.SetNumUninitialized(Field.Num());
    RS::ForEachPixelParallel(Field.Num(), [&Field, &Pixels, MinV, MaxV](int32 i)
    {
        if (FMath::IsNaN(Field[i])) { Pixels[i] = FColor(0, 0, 0, 255); return; }
        const uint8 V8 = static_cast<uint8>(NormalizeValue(Field[i], MinV, MaxV) * 255.0f);
        Pixels[i] = FColor(V8, V8, V8, 255);
    });

    return EmitImageChannel(TimingInfo, Subfolder, TEXT("png"), MoveTemp(Pixels), ESensorPixelEncoding::Gray8,
        EImageExportFormat::PNG, 0);
}

// ADR-0023: fixed qualitative palette for the categorical material_type channel — a
// continuous ramp would blur adjacent ids, so eyeball it with a discrete LUT (mirrors
// the seg sensor's ClassColorLUT). 0 = background (black), 1 = untyped (grey),
// 2+ = library type (tab10-style, cycled).
static FColor MaterialTypeIdToColor(int32 Id)
{
    if (Id <= RS::MaterialTypeId::Background) { return FColor(0, 0, 0, 255); }
    if (Id == RS::MaterialTypeId::Untyped)   { return FColor(128, 128, 128, 255); }
    static const FColor Palette[] = {
        FColor(31, 119, 180, 255),  FColor(255, 127, 14, 255),
        FColor(44, 160, 44, 255),   FColor(214, 39, 40, 255),
        FColor(148, 103, 189, 255), FColor(140, 86, 75, 255),
        FColor(227, 119, 194, 255), FColor(188, 189, 34, 255),
        FColor(23, 190, 207, 255),  FColor(120, 120, 120, 255),
    };
    return Palette[(Id - RS::MaterialTypeId::FirstType) % UE_ARRAY_COUNT(Palette)];
}

FString UThermalSensor::ExportFieldColorizedPNG(const FThermalOutputConfig& OutputConfig, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV)
{
    if (Field.Num() == 0) { return FString(); }
    // ADR-0023: the material_type channel is categorical — colorize it with the discrete
    // qualitative LUT; every other channel keeps the continuous ValueToColor ramp.
    const bool bCategorical = (OutputConfig.DebugChannel == EThermalDebugChannel::MaterialType);
    TArray<FColor> Pixels;
    Pixels.SetNumUninitialized(Field.Num());
    RS::ForEachPixelParallel(Field.Num(), [this, &Field, &Pixels, bCategorical, MinV, MaxV](int32 i)
    {
        Pixels[i] = bCategorical
            ? MaterialTypeIdToColor(FMath::RoundToInt(Field[i]))
            : ValueToColor(Field[i], MinV, MaxV);
    });

    return EmitImageChannel(TimingInfo, OutputConfig.Subfolder, OutputConfig.GetExtension(), MoveTemp(Pixels),
        ESensorPixelEncoding::Bgra8FalseColor, OutputConfig.ImageFormat, OutputConfig.Quality);
}

// ============================================================================
// Metadata
// ============================================================================

void UThermalSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    TSharedPtr<FJsonObject> ThermalObj = MakeShared<FJsonObject>();

    if (WorldLabelPalette())
    {
        ThermalObj->SetStringField(TEXT("palette"), WorldLabelPalette()->PaletteName);

        TArray<TSharedPtr<FJsonValue>> ClassArray;
        for (const FSemanticClassEntry& Entry : WorldLabelPalette()->Classes)
        {
            TSharedPtr<FJsonObject> EntryObj = MakeShared<FJsonObject>();
            EntryObj->SetNumberField(TEXT("class_id"), Entry.ClassID);
            EntryObj->SetStringField(TEXT("class_name"), Entry.ClassName);

            const FMaterialThermal Eff = Entry.GetEffectiveMaterialThermal();
            EntryObj->SetNumberField(TEXT("emissivity"), Eff.Emissivity);
            EntryObj->SetBoolField(TEXT("fixed_temperature"), Eff.bFixedTemperature);
            if (Eff.bFixedTemperature)
            {
                EntryObj->SetNumberField(TEXT("temperature_c"), Eff.FixedTemperature_C);
            }
            EntryObj->SetNumberField(TEXT("solar_absorptivity"), Eff.SolarAbsorptivity);

            if (Entry.ThermalPreset != EThermalMaterialPreset::Custom)
            {
                EntryObj->SetStringField(TEXT("thermal_preset"),
                    UEnum::GetValueAsString(Entry.ThermalPreset));
            }

            ClassArray.Add(MakeShared<FJsonValueObject>(EntryObj));
        }
        ThermalObj->SetArrayField(TEXT("class_list"), ClassArray);
    }

    // ADR-0023: the legend that makes debug_material_type decodable — id -> type name,
    // id = 2 + raw index in the library's Types (Background=0 / Untyped=1 need no entry).
    // Mirrors class_list above (the seg-palette legend).
    if (Config.MaterialLibrary)
    {
        TArray<TSharedPtr<FJsonValue>> TypeArray;
        for (int32 TypeIdx = 0; TypeIdx < Config.MaterialLibrary->Types.Num(); ++TypeIdx)
        {
            const FMaterialTypeEntry& Entry = Config.MaterialLibrary->Types[TypeIdx];
            if (Entry.TypeName.IsNone()) { continue; }
            TSharedPtr<FJsonObject> EntryObj = MakeShared<FJsonObject>();
            EntryObj->SetNumberField(TEXT("id"), RS::MaterialTypeId::EncodeLibraryIndex(TypeIdx));
            EntryObj->SetStringField(TEXT("type_name"), Entry.TypeName.ToString());
            TypeArray.Add(MakeShared<FJsonValueObject>(EntryObj));
        }
        ThermalObj->SetArrayField(TEXT("material_type_list"), TypeArray);
    }

    // M3.10.7: the environment is the world's now, not the sensor's. Report a
    // snapshot resolved at the sensor location at init time; it varies per-capture
    // (diurnal) and per-actor at runtime — see thermal_stats in frame metadata.
    {
        const FThermalEnvironment Env = ResolveThermalEnvironmentAt(GetComponentLocation());
        TSharedPtr<FJsonObject> EnvObj = MakeShared<FJsonObject>();
        EnvObj->SetNumberField(TEXT("air_temperature_c"), Env.AirTemperature_C);
        EnvObj->SetNumberField(TEXT("sky_temperature_c"), Env.SkyTemperature_C);
        // ADR-0030: the sky is DERIVED, so the number above is not self-explanatory — say which
        // model made it and what cloud fraction the cloud term used (which precipitation can
        // raise above `cloud_cover` below).
        EnvObj->SetStringField(TEXT("sky_model"),
            Env.ClearSkyModel == EClearSkyModel::Fixed ? TEXT("fixed") : TEXT("humidity"));
        EnvObj->SetNumberField(TEXT("sky_emissivity"), Env.SkyEmissivity);
        // ADR-0031: `sky_temperature_c` above stays the BROADBAND balance sky — that is what the
        // name has always meant and renaming it would silently change an existing reader's
        // quantity. These two are the 8-14 µm sky this sensor renders against, so a consumer
        // reproducing an apparent temperature from the channels uses `sky_inband_c`, and one
        // reproducing a surface temperature uses `sky_temperature_c`.
        EnvObj->SetNumberField(TEXT("sky_inband_c"), Env.SkyTemperatureInband_C);
        EnvObj->SetNumberField(TEXT("sky_inband_emissivity"), Env.SkyInbandEmissivity);
        EnvObj->SetNumberField(TEXT("cloud_fraction_effective"), Env.CloudFractionEffective);
        EnvObj->SetNumberField(TEXT("solar_surface_gain_c"), Env.SolarSurfaceGain_C);
        EnvObj->SetNumberField(TEXT("solar_bulk_gain_c"), Env.SolarBulkGain_C);
        EnvObj->SetNumberField(TEXT("sky_openness"), Env.SkyOpenness);
        EnvObj->SetNumberField(TEXT("cloud_cover"), Env.CloudCover);
        EnvObj->SetNumberField(TEXT("convection_coeff_w_m2k"), Env.ConvectionCoefficient_W_per_m2K);
        EnvObj->SetStringField(TEXT("note"),
            TEXT("resolved from UThermalWorldSubsystem (volume stack -> DefaultClimateProfile) at sensor location at init"));
        ThermalObj->SetObjectField(TEXT("environment_at_init"), EnvObj);
    }

    ThermalObj->SetNumberField(TEXT("min_display_temp_c"), Config.MinDisplayTemp_C);
    ThermalObj->SetNumberField(TEXT("max_display_temp_c"), Config.MaxDisplayTemp_C);
    ThermalObj->SetStringField(TEXT("color_palette"), UEnum::GetValueAsString(Config.ColorPalette));
    // ADR-0048 decision 13: netd_c and the nine keys after it are the detector stages (MTF -> FPN
    // gain/offset -> NETD -> dead pixels) that debug_measured_temp gets and raw/ never does. Written
    // always, stage on or off.
    // NOTE: this is how the SESSION OPENED. What each frame got is that frame's
    // `thermal_stats.detector` (the same keys, plus the display window a stuck pixel reads), taken
    // at its capture: a configure_sensor during the session reaches those, not this.
    FThermalDetectorSettings::FromConfig(Config).WriteStageKeys(*ThermalObj);
    // The radiance fidelity rung in force (EThermalSpectralMode). Exported as the enum's SHORT name
    // ("RGrey" / "RBand") because it is a model declaration downstream analysis reads:
    // S13's radiance-closure group asserts the R-grey balance and FAILS rather than
    // skipping if this says anything else.
    ThermalObj->SetStringField(TEXT("spectral_mode"),
        StaticEnum<EThermalSpectralMode>()->GetNameStringByValue((int64)Config.SpectralMode));
    // ADR-0055: this sensor holds the world's vertex movement off (every sensor's picture shows the meshes at rest).
    // The value IN FORCE, taken at the sensor's initialization, not the live Config field: a change on a started sensor
    // acts from its next initialization. Written always, on or off (false while not initialized).
    ThermalObj->SetBoolField(TEXT("world_position_offset_disabled"), bVertexMotionHeld);

    Builder.AddCustomObject(TEXT("thermal_config"), ThermalObj);

    // Outputs
    TArray<TSharedPtr<FJsonValue>> OutputsArray;
    for (const FThermalOutputConfig& OutputConfig : Outputs)
    {
        TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
        OutputObj->SetBoolField(TEXT("enabled"), OutputConfig.bEnabled);
        OutputObj->SetStringField(TEXT("subfolder"), OutputConfig.Subfolder);
        OutputObj->SetStringField(TEXT("output_type"), UEnum::GetValueAsString(OutputConfig.OutputType));
        if (OutputConfig.OutputType == EThermalOutputType::Colorized)
        {
            OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(OutputConfig.ImageFormat));
            if (OutputConfig.ImageFormat == EImageExportFormat::JPG)
            {
                OutputObj->SetNumberField(TEXT("quality"), OutputConfig.Quality);
            }
        }
        OutputsArray.Add(MakeShared<FJsonValueObject>(OutputObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("outputs"), OutputsArray);

    Builder.AddCustomField(TEXT("realtime_rt_enabled"), bEnableVisualizationRT);

    TArray<FString> Subfolders = SensorOutputHelpers::GetOutputSubfolders(
        Outputs,
        CommonSettings.bExportFrameMetadata ? CommonSettings.MetadataSubfolder : FString());
    Builder.AddCustomArray(TEXT("output_subfolders"), Subfolders);

    // Stencil allocation mapping (for downstream tools to remap to parent class)
    if (StencilAllocations.Num() > 0)
    {
        const UWorld* World = GetWorld();
        const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        TArray<TSharedPtr<FJsonValue>> AllocArray;
        for (const FStencilAllocation& Alloc : StencilAllocations)
        {
            TSharedPtr<FJsonObject> AllocObj = MakeShared<FJsonObject>();
            // The mesh's class as the world's record says it NOW (RS ADR-0051): a class edited under the private number
            // after the allocation is the class the number reads as. A mesh that is gone keeps the class it had.
            // Test: RealisticSensors.Labels.Numbers.PrivateNumberFollowsAClassChange.
            const UMeshComponent* AllocMesh = Alloc.MeshComponent.Get();
            const int32 OriginalStencilID = AllocMesh && Subsystem ? Subsystem->ClassOfMesh(AllocMesh) : Alloc.OriginalStencilID;
            AllocObj->SetNumberField(TEXT("allocated_stencil_id"), Alloc.AllocatedStencilID);
            AllocObj->SetNumberField(TEXT("original_stencil_id"), OriginalStencilID);
            AllocObj->SetStringField(TEXT("actor_name"), Alloc.ActorExportName);

            // Include original class name if palette is available
            if (WorldLabelPalette())
            {
                AllocObj->SetStringField(TEXT("original_class"),
                    WorldLabelPalette()->GetClassNameForID(static_cast<uint8>(OriginalStencilID)));
            }

            AllocArray.Add(MakeShared<FJsonValueObject>(AllocObj));
        }
        Builder.GetJsonObject()->SetArrayField(TEXT("stencil_allocations"), AllocArray);
    }
}

void UThermalSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Super::PopulateFrameMetadata(TimingInfo, Builder);
    FRSLandscapeGrassControl::AddFrameMetadata(TimingInfo.LandscapeGrass, Builder);   // ADR-0036

    TSharedPtr<FJsonObject> ThermalStats = MakeShared<FJsonObject>();
    ThermalStats->SetNumberField(TEXT("detected_min_temp_c"), LastMinTemperature);
    ThermalStats->SetNumberField(TEXT("detected_max_temp_c"), LastMaxTemperature);
    // M3.10.7: the capture-time environment at the sensor's location (the per-actor
    // values vary; this is the frame-level summary), plus the time of day driving it.
    ThermalStats->SetNumberField(TEXT("air_temp_c"), CapturedEnvironment.AirTemperature_C);
    ThermalStats->SetNumberField(TEXT("sky_temp_c"), CapturedEnvironment.SkyTemperature_C);
    // ADR-0030 — how that sky was arrived at, so a frame's metadata is self-describing.
    ThermalStats->SetStringField(TEXT("sky_model"),
        CapturedEnvironment.ClearSkyModel == EClearSkyModel::Fixed ? TEXT("fixed") : TEXT("humidity"));
    ThermalStats->SetNumberField(TEXT("sky_emissivity"), CapturedEnvironment.SkyEmissivity);
    // ADR-0031 — `sky_temp_c` above STAYS the broadband balance sky (the label a reader already
    // has); these are the 8-14 µm sky the reflected term and the background pixel of THIS frame
    // were rendered against. A radiance-closure check (S13) reproduces the image from
    // `sky_inband_c`; reading `sky_temp_c` there is a 24-37 K error that still decodes.
    ThermalStats->SetNumberField(TEXT("sky_inband_c"), CapturedEnvironment.SkyTemperatureInband_C);
    ThermalStats->SetNumberField(TEXT("sky_inband_emissivity"), CapturedEnvironment.SkyInbandEmissivity);
    ThermalStats->SetNumberField(TEXT("cloud_fraction_effective"), CapturedEnvironment.CloudFractionEffective);

    // ---- ADR-0032 decision 5 — the TILT wire ------------------------------------------------
    //
    // `sky_inband_tilt_table` is the 19 `eps_w(β)` values THIS FRAME's pixels reflected against,
    // at β = 0, 5, …, 90°. Entry 0 is `sky_inband_emissivity` above, by construction — that
    // identity is what lets a reader check the table is the frame's own and not a stale one.
    //
    // A consumer reproduces a pixel as:
    //     cos β   = clamp(2·debug_sky_view_factor − 1, −1, 1)
    //     eps_w   = lerp of this table at β = acos(cos β), 5° cells
    //     T_sky   = B⁻¹(eps_w·B(air_temp_c))                 [8-14 µm band Planck]
    //     L       = eps·B(T_surf) + (1−eps)·[F·B(T_sky) + (1−F)·B(t_ground_reflected_c)]
    // which is exactly what S13's `_closure` predictor does. The table is on the wire rather
    // than the two angular coefficients because the integral behind it is not a closed form,
    // and a consumer re-deriving it would be re-implementing the physics rather than reading it.
    {
        TArray<TSharedPtr<FJsonValue>> TiltJson;      // eps_w(β)
        TArray<TSharedPtr<FJsonValue>> TiltCJson;     // the same rows as reflected sky TEMPERATURES
        TiltJson.Reserve(RS::Thermal::TiltTableEntries);
        TiltCJson.Reserve(RS::Thermal::TiltTableEntries);
        for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
        {
            const float Ew = CapturedSkyTiltTable.WindowEmissivity[j];
            TiltJson.Add(MakeShared<FJsonValueNumber>(Ew));
            TiltCJson.Add(MakeShared<FJsonValueNumber>(
                RS::Thermal::SkyTemperatureInbandFromEmissivity(
                    Ew, CapturedEnvironment.AirTemperature_C)));
        }
        ThermalStats->SetArrayField(TEXT("sky_inband_tilt_table"), TiltJson);
        // BOTH forms, deliberately. `sky_inband_tilt_table` is the emissivity the ADR specifies —
        // the model's own quantity, and the one whose entry 0 must equal `sky_inband_emissivity`.
        // `sky_inband_tilt_c` is the same 37 rows already run through the 8-14 µm band-Planck
        // inverse, which is what a consumer reproducing a PIXEL actually needs.
        //
        // Emitting only the emissivities would force every consumer to re-implement that inverse,
        // and a consumer whose quadrature differs slightly produces a residual that looks like a
        // physics disagreement rather than an arithmetic one — the S13 closure predictor is
        // exactly such a consumer, and its whole value is that its residual means something.
        // These are the numbers the render itself used.
        ThermalStats->SetArrayField(TEXT("sky_inband_tilt_c"), TiltCJson);
        ThermalStats->SetNumberField(TEXT("sky_inband_tilt_step_deg"), RS::Thermal::TiltTableStepDeg);
    }
    // ADR-0032 decision 2 — the ground the `(1 − F_sky)` partner reflects. Equals `air_temp_c`
    // exactly when `t_ground_is_landscape` is false (no landscape level in the world), which is
    // ADR-0031's behaviour and the reason the flag is on the wire beside the number: a reader
    // comparing two scenes must be able to tell "ground == air because there is no ground" from
    // "ground == air because the terrain happens to sit at air temperature".
    ThermalStats->SetNumberField(TEXT("t_ground_reflected_c"), CapturedGroundTemperature_C);
    ThermalStats->SetBoolField(TEXT("t_ground_is_landscape"), bCapturedHaveLandscapeLevel);

    // ---- WHAT WAS ACTUALLY DRAWN ------------------------------------------------------
    //
    // Two captures at the same pose, the same hour and the same config can still differ because
    // the grass/foliage residency race dropped or added actors between them.
    // Before this, nothing on disk said so and the difference read as physics.
    // `render_set_count` is how many actor bindings the swap walk pushed to; `render_set_hash` is
    // an order-independent sum over their NAMES, so it also separates a same-size set that
    // swapped one actor for another. Equal hash + equal count ⇒ the same set was drawn.
    //
    // It is an INSTRUMENT, not a fix: nothing here waits for residency or changes it.
    // The hash is written as a string — a uint64 does not survive a JSON double.
    ThermalStats->SetStringField(TEXT("render_set_hash"),
                                 FString::Printf(TEXT("%016llx"), CapturedRenderSetHash));
    ThermalStats->SetNumberField(TEXT("render_set_count"), CapturedRenderSetCount);
    // Render set: how many COMPONENTS drew through the thermal pass. `render_set_count` counts
    // member KEYS, which are per (actor, material type) — every grass HISM on one landscape actor
    // is ONE key — so the key count is blind to partial residency inside a key. This is the number
    // that moves when a grass HISM drops out, and it is folded into the hash as well as reported.
    ThermalStats->SetNumberField(TEXT("render_set_component_count"), CapturedRenderSetComponentCount);
    // ADR-0038 — how many static-mesh ASSETS this world has so far EXCLUDED from a PatternMean
    // because they had no baked sun-exposure table (a packaged build whose bake missed them; each
    // was also logged as an Error). Monotone over the world's life. Anything but 0 means some
    // mesh's sun pattern is not zero-mean about its level: the frame is still written, and this
    // is how the data says so.
    ThermalStats->SetNumberField(TEXT("pattern_mean_unmeasured_meshes"), CapturedPatternMeanUnmeasuredMeshes);
    // How much of this frame is sky. The only tell outside the channels themselves, and
    // the cheap way to notice a framing or swap regression (a frame that went all-background).
    int32 BackgroundPx = 0;
    for (bool bBg : CachedBackground) { BackgroundPx += bBg ? 1 : 0; }
    ThermalStats->SetNumberField(TEXT("background_px"), BackgroundPx);
    // The hour THIS FRAME was captured at, from the same snapshot air_temp_c / sky_temp_c
    // came from — never the live clock. A stage's diurnal rung polls this field to decide
    // a frame is "at" a setpoint (rung_diurnal.py); read live, a frame captured at 05:00
    // would advertise 14.0 because set_time_of_day landed while its pixels were in flight,
    // and the rung would accept 05:00 pixels as the 14:00 sample.
    ThermalStats->SetNumberField(TEXT("time_of_day_h"), CapturedTimeOfDay_H);
    // What thermal physics advanced by under an outside time owner when THIS frame was
    // captured (snapshot, like the hour). sensor_config.json has only the session-open value.
    // Written always, even with no owner (where it has no effect). NOTE: FString-wrapped — a bare
    // `const TCHAR*` must not meet an overload set that has a bool.
    ThermalStats->SetStringField(TEXT("owner_physics_clock"),
        FString(UThermalWorldSubsystem::OwnerPhysicsClockName(CapturedOwnerPhysicsClock)));
    // ADR-0048 decision 13 (amended 2026-11-12): the detector settings THIS frame's
    // debug_measured_temp got — the snapshot ComputeTemperatureField filled the stack from, taken
    // at capture. thermal_config's ten keys and names, plus the display window, because a stuck
    // dead pixel reads min_display_temp_c (StuckCold) or max_display_temp_c (StuckHot) and both can
    // be changed mid-session. Written on every frame, stage on or off (ADR-0047's reading rule:
    // read each frame as written). sensor_config.json thermal_config is how the session opened.
    {
        TSharedPtr<FJsonObject> DetectorObj = MakeShared<FJsonObject>();
        CapturedDetector.WriteStageKeys(*DetectorObj);
        DetectorObj->SetNumberField(TEXT("min_display_temp_c"), CapturedDetector.MinDisplayTemp_C);
        DetectorObj->SetNumberField(TEXT("max_display_temp_c"), CapturedDetector.MaxDisplayTemp_C);
        ThermalStats->SetObjectField(TEXT("detector"), DetectorObj);
    }
    Builder.AddCustomObject(TEXT("thermal_stats"), ThermalStats);
}
