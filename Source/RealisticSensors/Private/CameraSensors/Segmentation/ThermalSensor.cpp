#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Serialization/ObjectWriter.h"   // BranchSettingsHash
#include "Hash/CityHash.h"
#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"   // one frame's computing, on the frame worker
#include "CameraSensors/Segmentation/Thermal/ThermalMirrorRays.h"     // the same by rays (RS ADR-0067)
#include "CameraSensors/Segmentation/Thermal/ThermalNeighbourList.h"  // what stands around, for the surfaces that mirror it
#include "CameraSensors/Segmentation/Thermal/ThermalTerrain.h"        // the terrain it stands on
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalShadowHistory.h"
#include "Control/ThermalUseComponent.h"   // heat from use (RS ADR-0061)
#include "Control/ThermalWorldSubsystem.h"
#include "Control/SensorWorldSubsystem.h"   // the world hands out the private numbers and holds the labels (RS ADR-0051)
#include "Control/LandscapeGrassControl.h"  // ADR-0036: the frame's landscape-grass record
#include "Control/VertexMotionHoldSubsystem.h"  // ADR-0057: Config.bDisableWorldPositionOffset, the world's hold
#include "LandscapeProxy.h"                  // ADR-0036: a landscape keeps its member levels while grass is owned
#include "Landscape.h"                       // material mode: a streaming proxy's main landscape actor
#include "LandscapeComponent.h"              // material mode: a landscape component's materials, its Nanite switch
#include "Materials/MaterialInstanceConstant.h"
#include "Thermal/SlotKeyResolve.h"     // ResolveOverrideSlotIndices — per-slot override keying (ADR-0022)
#include "Thermal/MaterialTypeId.h"     // debug_material_type A-channel codec (ADR-0023)
#include "Thermal/ThermalEquilibrium.h" // RS::Thermal::IsotropicPatternMean
#include "Thermal/ThermalLevelKeys.h"   // the level-key vocabulary (MakeClassKey … MakeLandscapeKey)
#include "Thermal/ThermalRenderSet.h"  // the per-capture render-set accumulator
#include "Thermal/ThermalBranchTable.h"     // material mode's table
#include "Thermal/ThermalWetPixel.h"        // a wet level as a line has it (RS ADR-0066)
#include "Thermal/ThermalBranchSettings.h"  // material mode's row slot and view bit
#include "Thermal/ThermalBranchPins.h"     // material mode: a switched pin that still compiles its constant
#include "Thermal/ThermalNonSurface.h"     // effects, sprites, the sky: never drawn as a surface
#include "Interfaces/Interface_PostProcessVolume.h"   // material mode: the view's user flags from the volumes
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/LogCategories.h"
#include "UObject/ConstructorHelpers.h"
#include "EngineUtils.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"   // material mode: the left-out list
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
#include "MaterialShared.h"                          // material mode: IsTranslucentBlendMode
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Algo/Count.h"
#include "HAL/IConsoleManager.h"
#include "RenderingThread.h"   // StageTiming mode 2: drain the render thread
#include "RHICommandList.h"    // StageTiming mode 2: block until the GPU is idle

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
        TEXT("per PerformCapture (game-thread ms per stage); 2 = also drain the render thread + ")
        TEXT("GPU after each render pass and book the wait to gpu_<pass> (serialises CPU and GPU: its other ")
        TEXT("numbers are not representative)."),
        ECVF_Default);

    /** Whether a scene capture could draw this component at all as things stand: registered, rendered in a game world
     *  (visible, not hidden in game, its actor not hidden: USceneComponent::ShouldRender), not editor-only, not hidden
     *  from scene captures, and not on the capture's own hidden lists. A sensor's proxy mesh, a volume's brush and an
     *  editor-only component are not. Material mode counts and names only these when it leaves surfaces out.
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

    /** The thermal pictures' show flags: the pass draws only emissive (the unlit pass material, or a scene material's
     *  thermal side), so lighting, shadows, anti-aliasing, post-processing and every lighting feature are off. One
     *  list for the thermal picture, the id picture and the sun's depth.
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
        // NOTE: and none of the lighting the pass never uses: the thermal look is unlit, and the thermal picture was the
        // same on every pixel with these features on and off (measured; RS ADR-0055, ADR-0057).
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
    FrameMemory = MakeShared<RS::Thermal::FFrameMemory, ESPMode::ThreadSafe>();
    FrameMemory->Noise.Initialize(FPlatformTime::Cycles());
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
    // NOTE: FIRST, before the base writes sensor_config.json and before any stencil is written, so a refused start has
    // nothing to undo (RS ADR-0051).
    if (!bIsInitialized && !JoinWorldLabels())
    {
        return;
    }

    // ADR-0057: Config.bDisableWorldPositionOffset as it stands now, in force until the sensor shuts down; taken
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
        if (IsValid(Actor)) { RescanActor(Actor); }   // material mode: the next capture resolves these actors' rows
    }
    bBranchUnvisitedStale = true;
}

void UThermalSensor::HandleLevelRemoved(ULevel* Level, UWorld* InWorld)
{
    if (!InWorld || InWorld != GetWorld()) { return; }
    // Its actors are found gone by the next capture's check of the world (NoteBranchSceneChanges).
    bBranchUnvisitedStale = true;
    if (!Level || !RS::Thermal::UsesPassInstances(Config.SourceMode)) { return; }
    for (AActor* Actor : Level->Actors)
    {
        if (ALandscape* const Main = Cast<ALandscape>(Actor)) { NoteBranchActorChanged(Main); }   // its proxies stay, without its values
    }
}

void UThermalSensor::TeardownSensor()
{
    // The frames still in the worker first (Super flushes too, but after the lines below): their computings use FrameMemory.
    FlushFrameWorker();
    FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
    FWorldDelegates::LevelRemovedFromWorld.Remove(LevelRemovedHandle);
    LevelAddedHandle.Reset();
    LevelRemovedHandle.Reset();
    RestoreOriginalStencils();
    ShutdownMaterialMode();

    FrameMemory->ForgetPicture();   // the next session's first frame has no "previous"; the read noise's stream runs on
    CapturedFrames.Empty();         // the readback queues go with this teardown: no frame is left to gather
    bLoggedIdPassSize = false;
    StencilTable.Reset();
    ForgetMaterialClasses(nullptr);
    // Material mode: the world's rows no longer count this sensor's keys (its next material-mode capture hands them out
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
    // ADR-0057: the setting held until the sensor shuts down; the last holder gives every mesh its movement back.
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
    const uint8 ClassID = Subsystem ? Subsystem->ClassOfMeshNow(Mesh) : 0;
    MaterialClassCache.Add(Mesh, ClassID);
    return ClassID;
}

void UThermalSensor::RefreshMaterialClasses()
{
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const uint32 Generation = Subsystem ? Subsystem->GetLabelGeneration() : 0;
    if (Generation == MaterialClassGeneration) { return; }
    TSet<TObjectKey<AActor>> Relabelled;
    if (Subsystem && Subsystem->FindRelabelledSince(MaterialClassGeneration, Relabelled))
    {
        for (const TObjectKey<AActor>& Key : Relabelled)
        {
            if (const AActor* const Actor = Key.ResolveObjectPtr()) { ForgetMaterialClasses(Actor); }
        }
    }
    else
    {
        ForgetMaterialClasses(nullptr);
    }
    MaterialClassGeneration = Generation;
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

const TSharedPtr<const FThermalStencilTable>& UThermalSensor::RefreshStencilTable()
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
        // walk (`ColdStartScopesHeld > 0`), which wants the capture's resolve walk; a
        // deferral fixture would fence it.
        float Dilution = 1.0f;
        float Slope_C = 0.0f;
        SetPassScalar(P.Key, TEXT("BaseT_C"), ResolveLevelT_C(P.Value, AirT_C, &Dilution, &Slope_C));
        PushAbsorptionSlope(P.Key, Slope_C);
        SetPassScalar(P.Key, TEXT("SolarGain_C"), CachedPushSolar_C * Dilution);
        SetPassScalar(P.Key, TEXT("SkyOpenness"), CachedPushSkyOpen);
        SetPassScalar(P.Key, TEXT("PatternMean"), SharedSetPatternMean(ThermalSubsys, P.Value, bSunSource));
    }
    MIDsMintedDuringWalk.Reset();
}

float UThermalSensor::ResolveLevelT_C(const FThermalLevelKey& Key, float FallbackAirT_C,
                                      float* OutSolarDilution /*=nullptr*/,
                                      float* OutAbsorptionSlope_C /*=nullptr*/)
{
    if (OutAbsorptionSlope_C) { *OutAbsorptionSlope_C = 0.0f; }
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
        // A pin is a temperature given for the whole surface: its pixels keep it.
        // NOTE: the slope is the level's, the multiplier is not: two materials that differ only in AbsorptionDetail
        // share a level, so each value set keeps the multiplier it was made with (StampAbsorptionDetail).
        if (OutAbsorptionSlope_C && !Level->bPinned) { *OutAbsorptionSlope_C = Level->AbsorptionSlope_C; }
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

void UThermalSensor::PushAbsorptionSlope(UMaterialInstanceDynamic* MID, const float Slope_C) const
{
    if (!(Config.AbsorptionDetailStrength > 0.0f)) { return; }
    // NOTE: M_ThermalPass has no parameters of this name or of StampAbsorptionDetail's; the instance keeps them all the
    // same, for its line of the table (EnqueueBranchTableWrite), as it keeps every other value of its set.
    SetPassScalar(MID, TEXT("AbsorptionSlope_C"), Slope_C);
}

void UThermalSensor::StampAbsorptionDetail(UMaterialInstanceDynamic* MID, const FMaterialThermal& M) const
{
    // Not a number reads as no detail, and equal to itself (EnsureMemberMID compares it).
    SetPassScalar(MID, TEXT("AbsorptionDetail"), FMath::IsFinite(M.AbsorptionDetail) ? M.AbsorptionDetail : 0.0f);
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

    // ADR-0023: second RT for the gated material-id pass (the same capture rendered a
    // second time). Only captured to when a material_type output is requested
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

    PushSceneScalarsToMPC();
    BuildAmbientFallbackMID();

    if (Config.UntaggedFallback == EUntaggedFallback::StencilClass)
    {
        BuildClassFallbackMIDs();
    }

    BuildMaterialTypeMIDs();   // ADR-0020 per-slot material-type MID pool

    // The landscape's level (contract section 2). Exactly one, and only when the world
    // actually has a Landscape-class actor — the landscape's material reads its values from
    // the table's scene line, not from a value set (a MID), so nothing else would create it.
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
            // THE SAME `Level->T_C` `ComputeLandscapePassValues` puts in the table as `LandBaseT_C`, via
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
    // The table's scene line carries it to the landscape's material (MF_ThermalScene), whose pattern is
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
    // The landscape is an AREA consumer: one value set cannot hold weather that varies over it, and
    // weather must not be one scene-wide value either (ADR-0011). So each capture we bake
    // GetEnvironmentAt + the per-texel surface-condition resolve onto Config.EnvFieldRT (a
    // persistent RGBA16f asset a landscape material samples by world XY), and hand on only the
    // world→UV transform, in the table's scene line (geometry, not weather state). ONE resolver;
    // per-texel overlap by Priority; snow & rain & any future kind fall out of the same bake.
    // No landscape, no bake: the field's only reader is a landscape material that samples it at the
    // rectangle MF_ThermalScene gives it (Land_EnvField*; RS's own M_ThermalLandscape does not read
    // it), so a world without a landscape has nothing to bake it for.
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
    // function. Resolved HERE from the same two calls ComputeLandscapePassValues
    // makes (FindDirectionalSource + GetEffectiveDirectionOrPosition), rather than kept in a
    // member that function sets: it runs later in the capture than this push, so a shared member
    // would hand this loop the previous capture's direction. One registry scan per capture.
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
        // minted DURING the capture's resolve walk, which no fixture drives to a mint of
        // those two kinds.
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
        // warm, sunlit or shaded (too cool below 14.5 degrees of sun). Every actor the bind path does
        // not own renders through its own member MID instead (the loop at the bottom of this function),
        // with its own level and its own m. What draws through a pooled set is what has no actor (a world
        // packed by FastGeo), a bound actor's typed slots, a terrain's own line of the set, and the
        // untagged surfaces on the ambient one.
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
                    PushAbsorptionSlope(MID, 0.0f);
                    continue;
                }
                const FMaterialThermal Mat = (*EntryPtr)->GetEffectiveMaterialThermal();

                float Dilution = 1.0f;
                float Slope_C = 0.0f;
                const float BaseT_C = ResolveLevelT_C(RS::Thermal::MakeClassKey(Pair.Key),
                                                      Env.AirTemperature_C, &Dilution, &Slope_C);

                SetPassScalar(MID, TEXT("BaseT_C"), BaseT_C);
                PushAbsorptionSlope(MID, Slope_C);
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
                    PushAbsorptionSlope(MID, 0.0f);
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
            float Slope_C = 0.0f;
            SetPassScalar(AmbientFallbackMID, TEXT("BaseT_C"),
                ResolveLevelT_C(RS::Thermal::MakeAmbientKey(), Env.AirTemperature_C, &AmbientDilution, &Slope_C));
            PushAbsorptionSlope(AmbientFallbackMID, Slope_C);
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
                float Slope_C = 0.0f;
                SetPassScalar(MID, TEXT("BaseT_C"),
                    ResolveLevelT_C(RS::Thermal::MakeTypeKey(Pair.Key), Env.AirTemperature_C, &TypeDilution, &Slope_C));
                PushAbsorptionSlope(MID, Slope_C);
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
        for (const TPair<FThermalInlineSetKey, TObjectPtr<UMaterialInstanceDynamic>>& Pair : InlineOverrideMIDs)
        {
            if (UMaterialInstanceDynamic* MID = Pair.Value)
            {
                float InlineDilution = 1.0f;
                float Slope_C = 0.0f;
                SetPassScalar(MID, TEXT("BaseT_C"),
                    ResolveLevelT_C(RS::Thermal::MakeInlineKey(Pair.Key.LevelHash), Env.AirTemperature_C, &InlineDilution, &Slope_C));
                PushAbsorptionSlope(MID, Slope_C);
                SetPassScalar(MID, TEXT("SolarGain_C"), CachedPushSolar_C * InlineDilution);
                SetPassScalar(MID, TEXT("SkyOpenness"), CachedPushSkyOpen);
                SetPassScalar(MID, TEXT("PatternMean"),
                    SharedSetPatternMean(ThermalSubsys, RS::Thermal::MakeInlineKey(Pair.Key.LevelHash), bSunSource));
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
        float Slope_C = 0.0f;   // none: a source (held at its temperature), or a surface that reads the air
        if (Binding.bUsesTier1)
        {
            Tier1BaseT_C = ResolveLevelT_C(RS::Thermal::MakeActorOverrideKey(Actor), Env.AirTemperature_C,
                                           &BindingDilution, &Slope_C);
        }
        else if (Comp && !Comp->bSkipDynamics && !Comp->IsDirectional())
        {
            Slope_C = Comp->AbsorptionSlope_C;
        }
        PushAbsorptionSlope(Binding.MID, Slope_C);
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
    // The same per-actor push the bindings above get, for every member of a pooled class/type key:
    // its own level's BaseT_C, the environment at its own location, and its own `m`, measured or the
    // isotropic 0.25. Minted by the capture's resolve walk, so on the frame a member first appears this
    // loop has not run for it yet — FlushMIDsMintedDuringWalk performs the identical push then.
    // An entry whose actor died since the last sweep is skipped and the sweep takes it.
    //
    // One measurement per ACTOR per push: the sun and the geometry cannot change inside
    // this loop, and each ComputeActorSunPatternMean call re-hashes the actor's whole component set
    // (every instance, at stride) just to find its cached table — ~6 ms for M1's foliage actor,
    // which has a member key per foliage type. Test: RealisticSensors.Thermal.SolarShape.MemberPushMeasuresOnce.
    TMap<const AActor*, FActorPatternMean> PatternMeanMemo;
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
        const bool bMeasured = PushMemberMIDScalars(P.Key, P.Value, AtmFac, SunDirToward, bHaveSun, &PatternMeanMemo);
        if (bMeasured) { ++NumMeanMeasured; } else { ++NumMeanIsotropic; }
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
        enum class EField { Temp, Eps, Alpha, SkyView, Offset, Curv, NoiseScale, NoiseAmp, Rho, Cp, K, Thickness, Unknown };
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
            : (K == TEXT("thickness"))                           ? EField::Thickness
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
            case EField::Thickness:  InOut.Thickness_mm           = Number; break;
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
    TMap<TObjectKey<UMaterialInstanceDynamic>, TArray<FLinearColor>>& OutBranchTexels) const
{
    UWorld* World = GetWorld();
    if (!World) { return; }

    UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>();
    if (!ThermalSubsys) { return; }

    const int32 MaxN = UThermalWorldSubsystem::MaxHeatSourceSlots;

    TArray<FLinearColor> PosTempK;   // MaxN entries (row 0)
    TArray<FLinearColor> VisRows;    // MaxN entries (row 1)

    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (!Binding.MID || !Binding.HeatSrcTex) { continue; }
        AActor* Actor = Binding.Actor.Get();
        if (!Actor) { continue; }

        const FVector ActorLoc = Actor->GetActorLocation();

        const int32 N = ThermalSubsys->CollectTopHeatSources(Actor, ActorLoc, MaxN, PosTempK, VisRows);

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

        // The sources' texels, for the instance's line of the table (EnqueueBranchTableWrite).
        TArray<FLinearColor>& Texels = OutBranchTexels.FindOrAdd(Binding.MID.Get());
        Texels.SetNumZeroed(MaxN * 2);
        for (int32 i = 0; i < MaxN; ++i)
        {
            if (PosTempK.IsValidIndex(i)) { Texels[i] = PosTempK[i]; }
            if (VisRows.IsValidIndex(i))  { Texels[MaxN + i] = VisRows[i]; }
        }
    }
}

void UThermalSensor::SetPassScalar(UMaterialInstanceDynamic* MID, FName Name, float Value) const
{
    if (MID) { MID->SetScalarParameterValue(Name, Value); }
}

void UThermalSensor::SetPassTexture(UMaterialInstanceDynamic* MID, FName Name, UTexture* Texture) const
{
    if (MID) { MID->SetTextureParameterValue(Name, Texture); }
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
    // It reaches the picture through this set's line of the table (PackSurfaceLine): the thermal
    // side of the scene's materials subtracts it (ThermalSide.ush).
    SetPassScalar(MID, TEXT("PatternMean"), RS::Thermal::IsotropicPatternMean);

    if (ThermalDataTex)
    {
        SetPassTexture(MID, TEXT("ThermalDataTex"), ThermalDataTex);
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
    StampAbsorptionDetail(AmbientFallbackMID, M);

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
            StampAbsorptionDetail(MID, Eff);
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
            StampAbsorptionDetail(MID, M);
            MaterialTypeMIDs.Add(Entry.TypeName, MID);
            // Probe = this sensor's location (contract section 4, "env at sensor").
            RegisterLevelKey(RS::Thermal::MakeTypeKey(Entry.TypeName), M, GetComponentLocation());
        }
    }
}

void UThermalSensor::RefreshMaterialTypeReverseMap()
{
    // Rebuilt at init and at the top of every resolve walk (ResolveBranchRows), not once:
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
    // (a float round-trip through tag parsing is not an edit). AbsorptionDetail is the one field the
    // MID draws with that the level never reads (RS ADR-0058): it is in the set's key and not in the
    // level's, so two overrides that differ only there are two MIDs on ONE level. The rest of the
    // micro-variation (CurvatureGain, the noise pair) stays out of both because the inline pool does
    // not push it.
    const FThermalInlineSetKey Key(M);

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
        StampAbsorptionDetail(MID, M);
        InlineOverrideMIDs.Add(Key, MID);
        // Register + cold-start this key immediately so the MID reads a real level on
        // the very frame it is minted, not the 25 C struct default.
        const FThermalLevelKey LevelKey = RS::Thermal::MakeInlineKey(Key.LevelHash);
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
            float Slope_C = 0.0f;
            SetPassScalar(MID, TEXT("BaseT_C"),
                ResolveLevelT_C(LevelKey,
                                ResolveThermalEnvironmentAt(GetComponentLocation()).AirTemperature_C,
                                &Dilution, &Slope_C));
            PushAbsorptionSlope(MID, Slope_C);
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
            // through to the StencilClass / Ambient fallback at the resolve walk.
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

    StampAbsorptionDetail(MID, Resolved);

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
    // the resolve walk's map — keyed by ActorName — silently takes the LAST one written, so which
    // MID's values are drawn depends on array order. (What it does NOT do is disturb the level:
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
    // of MemberMIDs per bound actor per rescan — the map holds one entry per (member,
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
    // The resolve walk (EnsureMemberMID) runs only on a change, and a move is none (the rows do not change), so the
    // capture follows its members here.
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
    // Ref: ADR-0027 2b. THE mint site — the capture's resolve walk is the only place that knows which
    // actor renders through which pooled MID (the per-actor bind path mints ActorOverride keys
    // only), so it is also the only place that can say "this actor is a member of that key".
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
        // RegisterLevel drops a measured key's LevelShapeCache entry, and doing that every capture would
        // cost every member an O(actors) name lookup and a re-measure per frame for nothing.
        //
        // DEBT(perf/accuracy): a MEASURED member that moves more than the threshold EVERY capture — any
        // driving vehicle — drops its shape-cache entry every capture and pays that O(actors) lookup plus a
        // re-measure per frame (one that cannot be measured, a walking person, keeps it: RegisterLevel). And the drop is also papering over a gap: the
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
        // Two inline overrides that differ only in AbsorptionDetail are one member level and two value sets.
        const float Detail = BranchLineScalar(*PooledMID, TEXT("AbsorptionDetail"));
        auto DrawsWith = [this, Detail](const UMaterialInstanceDynamic* Set)
        {
            return Set && BranchLineScalar(*Set, TEXT("AbsorptionDetail")) == Detail;
        };
        if (DrawsWith(Existing->MID)) { return Existing->MID; }
        for (const TObjectPtr<UMaterialInstanceDynamic>& Set : Existing->OtherDetailMIDs)
        {
            if (DrawsWith(Set)) { return Set; }
        }
        // This member's own values, all but the one: its level, its sun share and its environment as last pushed.
        UMaterialInstanceDynamic* const Other = UMaterialInstanceDynamic::Create(Config.ThermalPassMaterial, this);
        if (!Other) { return nullptr; }
        Other->CopyParameterOverrides(Existing->MID);
        SetPassScalar(Other, TEXT("AbsorptionDetail"), Detail);
        Existing->OtherDetailMIDs.Add(Other);
        return Other;
    }

    // MEASURED IF IT CAN BE, A BALL IF IT CANNOT (ADR-0027 2b, amended 2026-12-24): a skeletal body, or a
    // mesh with no baked sun table (ADR-0038), gets its member level too, and both halves of it take the
    // isotropic 0.25 (ComputeLevelSolarShapeFactor for the level, PushMemberMIDScalars for the pattern), as
    // the same actor does with a thermal component. On the pooled key it took a flat sheet's share, and on
    // a level held from another hour it read too cold by alpha*Gain*(sin(elev) - its own mean).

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
             "name=%s class_id=%d): it owns its own level instead of reading the pool's. "
             "Ref: ADR-0027 2b."),
        *MemberKey.Actor.ToString(),
        (Pooled.Key.Scope == EThermalLevelScope::Class) ? TEXT("class") : TEXT("type"),
        (int32)Pooled.Key.Scope, *Pooled.Key.Name.ToString(), (int32)Pooled.Key.ClassId);
    return MID;
}

bool UThermalSensor::PushMemberMIDScalars(const FThermalLevelKey& Key,
                                          const FThermalMemberMID& Entry,
                                          float AtmFac, const FVector& SunDirToward,
                                          bool bHaveSun, TMap<const AActor*, FActorPatternMean>* PatternMeanMemo)
{
    UMaterialInstanceDynamic* MID = Entry.MID;
    AActor* Actor = Entry.Actor.Get();
    if (!MID || !Actor) { return false; }
    // Into every value set of the member: its own, and those that differ from it only in AbsorptionDetail.
    auto Set = [this, &Entry](const TCHAR* Name, const float Value)
    {
        SetPassScalar(Entry.MID, Name, Value);
        for (UMaterialInstanceDynamic* Other : Entry.OtherDetailMIDs) { SetPassScalar(Other, Name, Value); }
    };

    UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys =
        World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;

    // AT THE ACTOR, like a bound per-actor MID and unlike the pools (which take the sensor's
    // environment): the member level's own probe is the actor's location, and the render has to
    // be about the same environment the level was solved in.
    const FThermalEnvironment Env = ResolveThermalEnvironmentAt(Actor->GetActorLocation());
    float Dilution = 1.0f;
    float Slope_C = 0.0f;
    Set(TEXT("BaseT_C"), ResolveLevelT_C(Key, Env.AirTemperature_C, &Dilution, &Slope_C));
    PushAbsorptionSlope(MID, Slope_C);
    for (UMaterialInstanceDynamic* Other : Entry.OtherDetailMIDs) { PushAbsorptionSlope(Other, Slope_C); }
    // The ATMOSPHERIC half, for the reason stated in full at PushPerActorEnvironmentToMIDs: the
    // pattern's own `sat(N·Sun)` is the shape half per pixel (ADR-0027 decision 1), so a gain of
    // sin^k would count sin(elev) twice. For a MEMBER MID the identity is at its sharpest —
    // `PatternMean` below is this actor's own `m` and its level was solved with the same `m`, so
    // the shaded end of this mesh is exactly its own `T − DeltaSolar_C · dilution`.
    // No SunVis factor: a member key is a LEVEL, and levels resolve SunVis = 1 (contract §3).
    // The DILUTION is the level's own `W_env/H` (ADR-0029 decision 3), read from the same
    // lookup as `BaseT_C` above: a member of a `Vegetation` type inherits the pooled material,
    // so its level carries the same air coupling and the same shrunken solar rise.
    Set(TEXT("SolarGain_C"), Env.SolarSurfaceGain_C * AtmFac * Dilution);
    Set(TEXT("SkyOpenness"),
        FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f));

    // THE point of 2b: this MID's pattern is zero-mean about THIS ACTOR's level, because both
    // halves use the actor's own mean, measured or the isotropic 0.25 of a body that cannot be. The
    // pooled MID and the pooled level both use the flat sheet's `m` (SharedSetPatternMean) — neither
    // is this actor's any more.
    // With no directional source the mean is undefined and 0.25 is a placeholder that cannot be
    // read: SunVis is 0 at night, so the shader's whole pattern term is 0.
    FActorPatternMean M;
    if (ThermalSubsys && bHaveSun)
    {
        if (const FActorPatternMean* Memo = PatternMeanMemo ? PatternMeanMemo->Find(Actor) : nullptr)
        {
            M = *Memo;
        }
        else
        {
            M.Mean = ThermalSubsys->ComputeActorSunPatternMean(Actor, SunDirToward, &M.bMeasured);
            if (PatternMeanMemo) { PatternMeanMemo->Add(Actor, M); }
        }
        // The level keeps its share until the sun moves; an actor that became measurable since, or stopped being
        // so (its mesh swapped, its instances added), would otherwise solve with one share and draw with another.
        ThermalSubsys->NoteActorMeasurability(Key, *Actor, M.bMeasured);
    }
    Set(TEXT("PatternMean"), M.Mean);
    return M.bMeasured;
}

int32 UThermalSensor::SweepMemberMIDs(bool bAfterFullWalk)
{
    // HIDDEN IS NOT GONE. The resolve walk skips a mesh component that is not visible, so an actor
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
            if (M->IsVisible()) { return false; }   // the resolve walk's own predicate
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
    MarkBranchRowsDirty(TEXT("a rescan"));   // material mode: the rows are resolved again at the next capture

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
    // is no membership map to feed, and a member key is minted by the capture's resolve walk, the only
    // site that knows which actor renders through which pooled MID. What a rescan still does for
    // member levels it did a hundred lines above: ReleaseOrphanedActorMIDBindings sweeps the
    // member MIDs whose ACTOR is gone, alongside the per-actor bindings (H9).
}

void UThermalSensor::RescanActor(AActor* Actor)
{
    if (!Actor) { return; }

    if (RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        NoteBranchActorChanged(Actor);   // material mode: the actor's rows are resolved again at the next capture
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
    NoteBranchActorChanged(Actor);   // material mode: its rows are resolved again at the next capture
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
// The capture (material and stencil mode)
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
                 "a game or play-in-editor world does): the world keeps its movement (ADR-0057)"),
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
                 "stays %s for this sensor, and its sensor_config.json says so (ADR-0057)"),
            *GetNameSafe(GetOwner()), *GetName(), Config.bDisableWorldPositionOffset ? TEXT("true") : TEXT("false"),
            bVertexMotionHeld ? TEXT("held off") : TEXT("on"));
    }
    else
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[%s.%s]: Config.bDisableWorldPositionOffset is back to %s, the value in force (ADR-0057)"),
            *GetNameSafe(GetOwner()), *GetName(), Config.bDisableWorldPositionOffset ? TEXT("true") : TEXT("false"));
    }
}

bool UThermalSensor::PerformCapture(const FSensorTimingInfo& TimingInfo)
{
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
    // rendezvous bookkeeping, the capture-state save/restore, a delivery's emits and live-view upload, a wait for the frame worker, ...).
    // The stages of a frame's computing are those of the frames DELIVERED in this capture; they ran on the frame
    // worker, so they are printed and named (`off_game_thread`) but never claimed from this capture's total.
    if (CVarThermalStageTiming.GetValueOnGameThread() > 0)
    {
        double Claimed = 0.0;
        FString Stages;
        FString OffGameThread;
        for (int32 i = 0; i < static_cast<int32>(RS::Thermal::EStage::Num); ++i)
        {
            const RS::Thermal::EStage Stage = static_cast<RS::Thermal::EStage>(i);
            const double Ms = StageClock.Get(Stage);
            if (RS::Thermal::RunsOnFrameWorker(Stage))
            {
                OffGameThread += FString::Printf(TEXT("%s%s"), OffGameThread.IsEmpty() ? TEXT("") : TEXT(","),
                    RS::Thermal::StageName(Stage));
            }
            else
            {
                Claimed += Ms;   // the Gpu* drains (mode 2) run inside the capture, so they are claimed too
            }
            Stages += FString::Printf(TEXT(" %s=%.3f"), RS::Thermal::StageName(Stage), Ms);
        }
        TSet<const AActor*> MemberActors;
        for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : MemberMIDs)
        {
            MemberActors.Add(P.Value.Actor.Get());
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalStageTiming: sensor=%s frame=%lld mode=%s total=%.3f other=%.3f exported=%d ")
            TEXT("members=%d member_actors=%d pm_ms=%.3f pm_calls=%d pm_rebuilds=%d%s off_game_thread=%s"),
            *GetSensorName(), TimingInfo.FrameNumber,
            Config.SourceMode == EThermalSourceMode::Material ? TEXT("material") : TEXT("stencil"),
            TotalMs, TotalMs - Claimed, StageClock.ExportedFrames, MemberMIDs.Num(), MemberActors.Num(),
            StageClock.PatternMeanMs, StageClock.PatternMeanCalls, StageClock.PatternMeanRebuilds, *Stages, *OffGameThread);
    }
    return bCaptured;
}

void UThermalSensor::DrainGpuIntoStage(RS::Thermal::EStage Stage)
{
    if (CVarThermalStageTiming.GetValueOnGameThread() < 2)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_DrainGpu);
    const double Start = FPlatformTime::Seconds();
    ENQUEUE_RENDER_COMMAND(RSThermalStageTimingDrain)([](FRHICommandListImmediate& RHICmdList)
    {
        RHICmdList.SubmitAndBlockUntilGPUIdle();
    });
    FlushRenderingCommands();
    StageClock.Add(Stage, (FPlatformTime::Seconds() - Start) * 1000.0);
}

/** What a sun shadow map is rendered with, the live one and the past ones. */
static void SunShadowShowFlags(FEngineShowFlags& Flags)
{
    SetThermalPassShowFlags(Flags);
    Flags.SetTranslucency(false);
}

void UThermalSensor::RenderSunShadowDepthMap(UThermalWorldSubsystem& ThermalSubsys)
{
    ThermalSubsys.RenderSunShadowDepthForView(this, Config.ThermalSceneMPC, SunShadowShowFlags);
}

FThermalDetectorSettings FThermalDetectorSettings::FromConfig(const FThermalConfig& InConfig)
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

void FThermalDetectorSettings::WriteStageKeys(FJsonObject& Out) const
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

void UThermalSensor::RecordFrameSettings(int64 Frame)
{
    Super::RecordFrameSettings(Frame);
    // Everything the frame's computing and metadata read of the sensor: they run a few ticks after this capture, and a
    // configure_sensor landing in between must reach the next capture, not this one (RS ADR-0049 decision 3; ADR-0048
    // decision 13. Tests: RealisticSensors.Thermal.OnWorker.Material.SettingsAreTheCaptures, RealisticSensors.Thermal.DetectorPerFrame.*).
    FThermalFrameSettings& Captured = CapturedFrames.Capture(Frame);
    Captured.SourceMode = Config.SourceMode;
    Captured.SpectralMode = Config.SpectralMode;
    Captured.BandLowMicrons = Config.BandLowMicrons;
    Captured.BandHighMicrons = Config.BandHighMicrons;
    Captured.DisplayMode = Config.DisplayMode;
    Captured.AGCLowPercentile = Config.AGCLowPercentile;
    Captured.AGCHighPercentile = Config.AGCHighPercentile;
    Captured.AGCMinSpanC = Config.AGCMinSpanC;
    Captured.ColorPalette = Config.ColorPalette;
    Captured.bInvertPolarity = Config.bInvertPolarity;
    Captured.Outputs = Outputs;
    Captured.bExportAllDebugChannels = Config.bExportAllDebugChannels;
    Captured.NumMaterialTypes = Config.MaterialLibrary ? Config.MaterialLibrary->Types.Num() : 0;
    Captured.Detector = FThermalDetectorSettings::FromConfig(Config);
}

void UThermalSensor::ReleaseFrameSettings(int64 Frame)
{
    FThermalFrameSettings Dropped;
    CapturedFrames.Take(Frame, Dropped);
    Super::ReleaseFrameSettings(Frame);
}

void UThermalSensor::EditCapturedFrame(int64 Frame, TFunctionRef<void(FThermalFrameSettings&)> Edit)
{
    FThermalFrameSettings Captured;
    if (CapturedFrames.Take(Frame, Captured))
    {
        Edit(Captured);
        CapturedFrames.Capture(Frame) = MoveTemp(Captured);
    }
}

void UThermalSensor::PrepareCapture(const FSensorTimingInfo& TimingInfo)
{
    RS_THERMAL_STAGE_SCOPE(StageClock, Prepare);
    // M3.10.7: snapshot the world thermal environment at the sensor's location for
    // this capture. The mode-agnostic CPU passes (PopulatePerPixelFromLUT in stencil
    // mode, ComputeTemperatureField's reflected-sky term in both modes) read the frame's
    // copy of it, and the shared untagged-fallback MIDs read it here. Per-actor bindings
    // resolve their own at the actor centroid in PushPerActorEnvironmentToMIDs.
    CapturedEnvironment = ResolveThermalEnvironmentAt(GetComponentLocation());

    // ADR-0032 decision 2: the ground half of a tilted surface's hemisphere. Resolved HERE, with
    // the rest of the view, because the landscape level integrates while this frame's pixels are
    // in flight — reading it at readback time would reflect a later ground off these pixels.
    bool bHaveLandscapeLevel = false;
    const float GroundTemperature_C = ResolveLandscapeGroundTemperature_C(bHaveLandscapeLevel);
    if (!bHaveLandscapeLevel && !bLoggedNoLandscapeGround)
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

    // NOTE: into the frame's copy, not just the live value. This capture's pixels come back
    // 1-2 frames later, by which time CapturedEnvironment has been overwritten for a
    // newer capture — decoding frame N against frame N+1's air/sky temperature is exactly
    // the freshness-vs-identity error ADR-0025 exists to prevent. Keyed by the
    // capture's frame number and taken by GatherFrame.
    const UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    EditCapturedFrame(TimingInfo.FrameNumber, [&](FThermalFrameSettings& Captured)
    {
        Captured.Env = CapturedEnvironment;
        Captured.ElevFac = ThermalSubsys ? ThermalSubsys->GetSolarElevationFactor() : 1.0f;
        Captured.TimeOfDay_H = ThermalSubsys ? ThermalSubsys->GetTimeOfDayHours() : 12.0f;
        Captured.ThermalSeconds = ThermalSubsys ? ThermalSubsys->GetThermalSeconds() : 0.0;
        Captured.OwnerPhysicsClock = ThermalSubsys ? ThermalSubsys->GetOwnerPhysicsClock()
                                                   : EThermalOwnerPhysicsClock::FollowOwner;
        Captured.GroundTemperature_C = GroundTemperature_C;
        Captured.bHaveLandscapeLevel = bHaveLandscapeLevel;
        // Stencil mode: the table this capture's pixels are resolved by in its computing (RS ADR-0051): a pointer to the
        // block in force, built again only when a label or an override changed.
        if (!RS::Thermal::UsesPassInstances(Captured.SourceMode))
        {
            Captured.StencilTable = RefreshStencilTable();
        }
        // ADR-0060: from this very copy, so the pass draws with the surroundings the frame is decoded with.
        const bool bMaterial = Captured.SourceMode == EThermalSourceMode::Material;
        if (!RS::Thermal::ResolveShine(Captured, bMaterial ? Config.ShineStrength : 0.0f, BranchShine) && !bSaidNoSkyToMirror)
        {
            bSaidNoSkyToMirror = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: ShineStrength is %.2f, but the environment here has no resolved sky, so no ")
                TEXT("surface mirrors (ADR-0060). Give the world a climate."), *GetName(), Config.ShineStrength);
        }
        // The render set is not known yet — the resolve walk runs inside CapturePasses, which
        // the base calls right after this. `CapturePasses` writes it into this same copy afterwards.
    });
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
    // plates scene was the settled image; that step is now the camera base's first-frame shader
    // rounds, RS ADR-0053). The landscape scene's frame 0 has not been measured again since, and the
    // way material mode draws changed (RS ADR-0057), so the declaration stays.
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
        CaptureBranchPass(CaptureTimingInfo);
    }

    // Stamp the RENDER SET the last resolve walk produced into this frame's copy, so
    // two captures at the same pose whose residency differed are DISTINGUISHABLE on disk rather
    // than only in their pixels. `CaptureBranchPass` runs the walk when the rows are stale; `RecordFrameSettings` made the
    // copy, so a frame without one was not captured by this path and there is nothing to stamp.
    //
    // THIS CHANGES NO RESIDENCY BEHAVIOUR. It records what was drawn; it does not wait for,
    // force, or reorder anything. The grass-residency race stays exactly as it is — it
    // just stops being invisible.
    // ADR-0038: the meshes this world has had to leave OUT of a PatternMean (no baked sun
    // table). Read after the walk, which is where they are discovered.
    const UWorld* World = GetWorld();
    const UThermalWorldSubsystem* ThermalSubsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    EditCapturedFrame(CaptureTimingInfo.FrameNumber, [&](FThermalFrameSettings& Captured)
    {
        Captured.RenderSetHash = PendingRenderSetHash;
        Captured.RenderSetCount = PendingRenderSetCount;
        Captured.RenderSetComponentCount = PendingRenderSetComponentCount;
        Captured.PatternMeanUnmeasuredMeshes = ThermalSubsys ? ThermalSubsys->GetPatternMeanUnmeasuredMeshCount() : 0;
        RecordHeatFromUse(Captured.HeatFromUse);
    });
    if (Config.SourceMode != EThermalSourceMode::Material && !bSaidHeatNotDrawn && ThermalSubsys)
    {
        // Those somebody asked for: a car that is warm by its label alone was asked of nobody (RS ADR-0064).
        const int32 Asked = Algo::CountIf(ThermalSubsys->GetThermalUses(),
            [](const TWeakObjectPtr<UThermalUseComponent>& Use) { return Use.IsValid() && !Use->IsByLabel() && Use->HoldsAnything(); });
        bSaidHeatNotDrawn = Asked > 0;
        if (Asked > 0)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor %s: %d object(s) of this world carry heat from use, and stencil mode draws none of it (one ")
                TEXT("temperature a class); set Config.SourceMode to Material."), *GetName(), Asked);
        }
    }
}

void UThermalSensor::RecordHeatFromUse(TArray<FThermalUseRecord>& Out)
{
    if (Config.SourceMode != EThermalSourceMode::Material)
    {
        // configure_sensor and code can change the mode while the sensor runs. It draws no heat then, so its frames name
        // none; back in material mode the slots are given out again, and the rows that named one are resolved again.
        // Test: RealisticSensors.Thermal.Use.Rows.
        for (const FBranchHeatSlot& Slot : BranchHeatSlots)
        {
            if (AActor* const Actor = Slot.Actor.Get()) { NoteBranchActorChanged(Actor); }
        }
        BranchHeatSlots.Reset();
        RS::Thermal::Pictures::SetUsesPictures(*this, false);
        return;
    }
    for (const FBranchHeatSlot& Slot : BranchHeatSlots)
    {
        UThermalUseComponent* const Use = Slot.Use.Get();
        const AActor* const Actor = Slot.Actor.Get();
        if (!Use || !Actor) { continue; }
        TArray<FThermalUseReading> Drawn = Use->GetSpotRises();
        float Warmest_C = 0.0f;
        int32 Kept = 0;
        for (int32 i = 0, Left = 0; i < Drawn.Num(); ++i)   // Slot.LeftOut is in rising order
        {
            const bool bLeftOut = Slot.LeftOut.IsValidIndex(Left) && Slot.LeftOut[Left] == i;
            Left += bLeftOut;
            if (bLeftOut || !Drawn[i].bOnItsPart) { continue; }
            Warmest_C = FMath::Max(Warmest_C, Drawn[i].Rise_C);
            Drawn[Kept++] = Drawn[i];
        }
        Drawn.SetNum(Kept);
        if (Kept == 0 && Slot.NumPrints == 0) { continue; }   // nothing of it is drawn: no mesh, one without a size, or pictures without a tile
        FThermalUseRecord& Record = Out.AddDefaulted_GetRef();
        Record.Actor = FRsNameRegistry::NameForLookup(Actor);   // the name TrackedActors writes it under
        Record.bEngineOn = Use->bEngineOn;
        Record.Speed_kmh = Use->GetSpeed_kmh();
        Record.NumSpots = Kept;
        Record.Warmest_C = Warmest_C;
        Record.NumPrints = Slot.NumPrints;
        Record.LargestShare = Slot.LargestShare;
        if (Kept <= RS::Thermal::Use::MaxSpotsPerLine) { Record.Spots = MoveTemp(Drawn); }
    }
}

void UThermalSensor::WaitForAssetsAtRecordingStart()
{
    Super::WaitForAssetsAtRecordingStart();
    const UThermalWorldSubsystem* const Subsystem = GetWorld() ? GetWorld()->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (Config.SourceMode != EThermalSourceMode::Material || !Subsystem) { return; }
    TArray<UTexture*> Pictures;
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : Subsystem->GetThermalUses())
    {
        if (Use.IsValid()) { Use->AddPictures(Pictures); }
    }
    if (Pictures.Num() == 0) { return; }
    const TArray<UTexture*> Missing = RS::Thermal::Pictures::WaitFor(Pictures);
    if (Missing.Num() == 0) { return; }
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("ThermalSensor[material] %s: %d of the %d pictures of warm spots are not ready at the recording's start ('%s' is the first); ")
        TEXT("the frames are recorded without their spots until they are. A picture is waited for %.0f s, and one that was late is not ")
        TEXT("waited for again until it has been ready."), *GetName(), Missing.Num(), Pictures.Num(), *Missing[0]->GetName(),
        RS::Thermal::Pictures::WaitAtStart_s);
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
    const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*>& SetOfActor,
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
        if (UMaterialInstanceDynamic* const* Found = SetOfActor.Find(TObjectKey<AActor>(Owner)))
        {
            return *Found;
        }
    }

    // 2. Hide mode: no per-actor binding → skip this mesh entirely.
    //    The capture draws only its drawn list in hide mode (CaptureBranchPass), so the pixel comes back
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
    const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*>& SetOfActor, TOptional<FThermalLevelKey>& OutSharedKey) const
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
        // One whose level has gone has no world, though it lives until the next garbage collection.
        if (Main && Main != Owner && Main->GetWorld() && !SetOfActor.Contains(TObjectKey<AActor>(Owner)) && ClassOf(Owner) == 0)
        {
            From = Main;
        }
    }
    if (UMaterialInstanceDynamic* const* Found = From ? SetOfActor.Find(TObjectKey<AActor>(From)) : nullptr)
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
                        // members exactly like a library type: two actors sharing one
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

// ============================================================================
// Material mode's capture: the scene's own materials draw (RS ADR-0057)
// ============================================================================

namespace
{
    /** One world's material mode: the rows every material-mode sensor of it shares (an object carries one number for the
     *  world), and every component a sensor's resolve walked, so a number that is not the world's is put right. */
    struct FBranchWorld
    {
        RS::Thermal::Branch::TWorldRows<TObjectKey<UPrimitiveComponent>, TObjectKey<UThermalSensor>> Rows;
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> Components;
        /** Those of them whose row carries a mark (RS::Thermal::Branch::MovedMark, MovedUnderRainMark), and what it adds. */
        TMap<TObjectKey<UPrimitiveComponent>, float> Marked;
        /** The components with a see-through slot whose custom depth material mode switched on (it was off), so the
         *  world's last material-mode sensor to leave switches each off again. */
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> CustomDepthOn;
        /** The private copies material mode set on slots (EnsureBranchPrivateCopy), with the material each replaced, so
         *  the world's last material-mode sensor to leave puts each slot's own material back and lets the copy go. */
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

    /** Put the number an object reads its row by: its row, with the marks it has.
     *  @return True when it was not that already. */
    bool WriteBranchRow(UPrimitiveComponent& Prim, const int32 RowSlot, const float Want)
    {
        const TArray<float>& Data = Prim.GetCustomPrimitiveData().Data;
        if ((Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f) == Want) { return false; }
        Prim.SetCustomPrimitiveDataFloat(RowSlot, Want);
        return true;
    }

    /** Bring the marks of a world's moved objects up to date; History null takes every one off. */
    void UpdateMovedMarks(FBranchWorld& Shared, const URsThermalShadowHistory* History)
    {
        using namespace RS::Thermal::Branch;
        if (!History && Shared.Marked.IsEmpty()) { return; }
        const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
        for (const auto& Pair : Shared.Components)
        {
            UPrimitiveComponent* const Prim = Pair.Value.Get();
            if (!Prim) { continue; }
            const float Want = (History && History->IsMovedReceiver(*Prim) ? MovedMark : 0.0f)
                             + (History && History->HasMovedSinceCover(*Prim) ? MovedUnderRainMark : 0.0f);
            if (Want == Shared.Marked.FindRef(Pair.Key)) { continue; }
            if (Want != 0.0f) { Shared.Marked.Add(Pair.Key, Want); } else { Shared.Marked.Remove(Pair.Key); }
            WriteBranchRow(*Prim, RowSlot, Shared.Rows.RowOfObject(Pair.Key) + Want);
        }
        if (!History) { Shared.Marked.Reset(); }
    }

    FBranchWorld& BranchWorldOf(UWorld& World)
    {
        // A world that has gone without its sensors leaving (a crash path, a test's torn-down world) is dropped here.
        for (auto It = GBranchWorlds.CreateIterator(); It; ++It)
        {
            if (!It.Key().ResolveObjectPtr()) { It.RemoveCurrent(); }
        }
        return GBranchWorlds.FindOrAdd(&World);
    }

    /** The sensor whose index and values the table holds now: the table is one asset of the plugin, so it serves every
     *  sensor of the process, and each writes its own before its own capture. */
    TWeakObjectPtr<UThermalSensor> GBranchTableWriter;

    static_assert(RS::Thermal::Branch::HeatSourceSlots == UThermalWorldSubsystem::MaxHeatSourceSlots,
                  "a line holds as many heat sources as material mode's heat-source texture");

    /** Every private copy material mode made (EnsureBranchPrivateCopy), so its log line tells its own copy from a dynamic
     *  instance the game put on the slot. */
    TSet<TObjectKey<UMaterialInstanceDynamic>> GBranchPrivateCopies;

    /** The texture parameter of a heat-pattern texture: M_ThermalPass's, and MF_ThermalSide's. */
    const FName BranchTextureParameter(TEXT("ThermalDataTex"));

    const TCHAR* const PictureSheetPath = TEXT("/RealisticSensors/Rendering/RT_ThermalPictures.RT_ThermalPictures");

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
            || Sensor->GetWorld() != &World || Sensor->Config.SourceMode != EThermalSourceMode::Material)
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
    BranchHeatSlots.Reset();
    Neighbours.Reset();
    MirrorRays.Reset();
    RS::Thermal::Pictures::SetUsesPictures(*this, false);
    BranchStates.Reset();
    BranchActorStates.Reset();
    BranchActorHashes.Reset();
    bBranchStatesValid = false;
    BranchTouchedActors.Reset();
    MarkBranchRowsDirty(TEXT("the rows were reset"));
}

void UThermalSensor::ForgetBranchTable()
{
    GBranchTableWriter.Reset();
}

void UThermalSensor::LeaveBranchWorld()
{
    // Out of the world's rows: its components' states describe rows it no longer holds, so the next resolve is a full
    // one (it hands every component to the world again).
    bBranchStatesValid = false;
    MarkBranchRowsDirty(TEXT("the sensor left the world's rows"));
    if (GBranchTableWriter.Get() == this) { GBranchTableWriter.Reset(); }
    LeaveShadowMemory();
    LeaveRainCover();
    UWorld* World = GetWorld();
    FBranchWorld* Shared = World ? GBranchWorlds.Find(World) : nullptr;
    if (!Shared) { return; }
    Shared->Rows.RemoveSensor(this);
    // The last one out: the world's rows go. Its objects keep their numbers until the next sensor's resolve puts each
    // one it walks right (every component of the world), and its index picture reads the defaults on every row it
    // gives no key. The custom depth it switched on goes off again, and each slot it gave a private copy gets its own
    // material back (the copy, which no one holds then, goes with the next garbage collection), so a world with no
    // material-mode sensor draws as it did before one came. A slot that holds another material by then (the game set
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
                TEXT("ThermalSensor[material] %s: the world's last material-mode sensor left: %d of %d private copies let go, ")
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
            const float Row = static_cast<float>(Shared.Rows.RowOfObject(It.Key()));
            if (WriteBranchRow(*Prim, RowSlot, Row + Shared.Marked.FindRef(It.Key()))) { ++Rewritten; }
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("ThermalSensor[material] %s: the world's rows handed out: %d rows, %d component(s) rewritten (row slot %d)."),
            *GetName(), Shared.Rows.NumRows() - 1, Rewritten, RowSlot);
        if (Full > 0)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("ThermalSensor[material] %s: the table has no row left (%d rows) for %d component(s); they draw their ")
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
            TEXT("ThermalSensor[material] %s: made a private copy of '%s' for %s.%s[%d], for its heat-pattern texture '%s' ")
            TEXT("(once: the copy stays on the slot while a material-mode sensor is in the world)."), *GetName(),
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
                TEXT("ThermalSensor[material] %s: set the heat-pattern texture '%s' on the dynamic instance %s.%s[%d] already ")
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
    BranchValuesRT = LoadObject<UTextureRenderTarget2D>(nullptr, ValuesPath);
    PictureSheetRT = LoadObject<UTextureRenderTarget2D>(nullptr, PictureSheetPath);
    // NOTE: the size is read back, never assumed: an unattended editor clamped a render target above 2048 silently when
    // it was made, so a wrong one is refused here. Only shadow memory and wet surfaces resize the table, and only the
    // part of their maps, which the thermal side reads by texel (URsThermalShadowHistory::EnsureRoom).
    FString Why;
    if (!BranchValuesRT || !PictureSheetRT)
    {
        Why = TEXT("a table asset is missing (run Content/Python/thermal_scene_build.py)");
    }
    else if ((BranchValuesRT->SizeX != TableColumns && BranchValuesRT->SizeX != URsThermalShadowHistory::WideColumns)
             || BranchValuesRT->SizeY != TableRows || BranchValuesRT->GetFormat() != PF_A32B32G32R32F)
    {
        Why = FString::Printf(TEXT("the table is %dx%d %s, not %dx%d RGBA32F"), BranchValuesRT->SizeX,
                              BranchValuesRT->SizeY, GetPixelFormatString(BranchValuesRT->GetFormat()), TableColumns,
                              TableRows);
    }
    else if (PictureSheetRT->SizeX != RS::Thermal::Pictures::SheetTexels || PictureSheetRT->SizeY != RS::Thermal::Pictures::SheetTexels
             || PictureSheetRT->GetFormat() != PF_G8 || !PictureSheetRT->bAutoGenerateMips)
    {
        Why = FString::Printf(TEXT("the picture sheet is %dx%d %s with%s mips, not %dx%d G8 with mips"), PictureSheetRT->SizeX,
                              PictureSheetRT->SizeY, GetPixelFormatString(PictureSheetRT->GetFormat()), PictureSheetRT->bAutoGenerateMips ? TEXT("") : TEXT("out"),
                              RS::Thermal::Pictures::SheetTexels, RS::Thermal::Pictures::SheetTexels);
    }
    else if (!BranchValuesRT->GameThread_GetRenderTargetResource() || !PictureSheetRT->GameThread_GetRenderTargetResource())
    {
        Why = TEXT("a table has no render resource");
    }
    if (!Why.IsEmpty())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material] %s: %s. This sensor draws NO thermal picture until it is fixed: a table it cannot ")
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
    // By actor, never by name: two levels of one world may each hold an actor of the same name.
    TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*> SetOfActor;
    SetOfActor.Reserve(ActorMIDBindings.Num());
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        if (const AActor* const Bound = Binding.MID ? Binding.Actor.Get() : nullptr) { SetOfActor.Add(TObjectKey<AActor>(Bound), Binding.MID); }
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
        if (BranchFreeLines.Num() == 0 && 1 + BranchLineMIDs.Num() >= FirstMirrorLine)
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
            if (Column > MaxLibraryTypes) { continue; }
            const TObjectPtr<UMaterialInstanceDynamic>* M = MaterialTypeMIDs.Find(E.TypeName);
            Index.SetDefault(Column, (M && *M) ? LineFor(*M) : (bHide ? 0 : LineFor(AmbientFallbackMID)));
        }
        if (ColumnTypes.Num() - 1 > MaxLibraryTypes && !BranchReported.Contains(TEXT("columns")))
        {
            BranchReported.Add(TEXT("columns"));
            UE_LOG(LogRealisticSensors, Error,
                TEXT("ThermalSensor[material] %s: the library has %d types, the table holds %d: a material of type %d or ")
                TEXT("later draws as background."), *GetName(), ColumnTypes.Num() - 1, MaxLibraryTypes, MaxLibraryTypes + 1);
        }
    }

    // The walk: the per-slot decision (ResolveMIDForMesh, ResolvePerSlotMID, EnsureMemberMID), written as each
    // object's row. Its member mints are deferred until the walk ends (FLevelColdStartDeferral).
    const double ResolveStart = FPlatformTime::Seconds();
    // The members whose actor is gone go before the walk, not only after it: an actor spawned under the RS_Name of one that
    // is gone has its key, would be given its entry, and lose it to the sweep at the end of this walk.
    // Test: RealisticSensors.Thermal.BranchMode.RespawnedUnderItsName.
    SweepMemberMIDs(/*bAfterFullWalk=*/false);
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
    TMap<const UMaterial*, bool> TakesOwnColour;                       // asked only while the absorption detail is on
    TMap<const UMaterial*, bool> TakesOwnRoughness;                    // asked only while the shine is on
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
            const bool bActorBound = SetOfActor.Contains(ActorKey);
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
                // (ComputeLandscapePassValues), not from MPC_ThermalScene, which material mode does not write for it.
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
                        // Hide: the drawn list never holds the landscape.
                        if (bHide)
                        {
                            LeaveOut(Prim, bLandDrawable, LandMats[0], TEXT("hide mode: the landscape is not drawn"),
                                     false);
                            HideUntagged += bLandDrawable ? 1 : 0;
                            continue;
                        }
#if WITH_EDITORONLY_DATA
                        // Every value of MPC_ThermalScene its thermal look reads must come through MF_ThermalScene: the
                        // collection is shared by every sensor of the world and nothing writes its terrain values, so a
                        // direct read would draw values that are not this capture's.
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
                        // Content/Python/thermal_scene_prepare.py) is the gate for that.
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
                            // Drawn all the same: a material edited before its thermal side took its colour keeps one
                            // absorptivity (ADR-0058).
                            if (bDrawable && Config.AbsorptionDetailStrength > 0.0f && !TakesOwnColour.Contains(BaseMat)
                                && !RS::Thermal::IsLightLikeMaterial(*SlotMat))
                            {
                                TakesOwnColour.Add(BaseMat, RS::Thermal::Branch::SideTakesOwnColour(*BaseMat));
                            }
                            // Likewise one edited before its thermal side took its roughness mirrors nothing (ADR-0060).
                            if (bDrawable && Config.ShineStrength > 0.0f && !TakesOwnRoughness.Contains(BaseMat)
                                && !RS::Thermal::IsLightLikeMaterial(*SlotMat))
                            {
                                TakesOwnRoughness.Add(BaseMat, RS::Thermal::Branch::SideTakesOwnRoughness(*BaseMat));
                            }
                        }
#else
                        // NOTE: a cooked build carries no editor-only data, so this walk cannot see a switched pin that
                        // still compiles its constant (it draws 0.018 grey, read as a wrong number), nor one the switch
                        // does not feed, nor thin glass whose transmittance it does not route: it judges a material by
                        // its column parameter alone. The scene tool's check (check_edit in
                        // Content/Python/thermal_scene_prepare.py) is the gate for all three: it puts back a material it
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
                    // material-mode sensor leaves (LeaveBranchWorld).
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
                            UMaterialInstanceDynamic* ValueSet = ResolveTerrainMID(Prim->GetOwner(), M, SetOfActor, SharedKey);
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
                            const int32 Column = FMath::RoundToInt(ColumnValue);
                            if (Column >= HeatColumn) { continue; }   // a type past the table's: background
                            const int32 Line = LineFor(ValueSet);
                            if (Line == INDEX_NONE)   // no line left: the column's default
                            {
                                State->bLineLost = true;
                                continue;
                            }
                            Cells.Add(FCell{ Column, Line });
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
                    else if (bHide)   // row 0 is no value set of its own: not drawn in hide mode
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

                // A hidden mesh mints no member level. It keeps the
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
                UMaterialInstanceDynamic* ActorMID = ResolveMIDForMesh(Mesh, SetOfActor, &ActorPooled);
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
                    const int32 Column = FMath::RoundToInt(ColumnValue);
                    if (Column >= HeatColumn) { continue; }   // a type past the table's: background
                    const int32 Line = LineFor(SlotMID);
                    if (Line == INDEX_NONE)   // no line left: the column's default, the kind's values
                    {
                        State->bLineLost = true;
                        continue;
                    }
                    Cells.Add(FCell{ Column, Line });
                    if (Line > 0) { State->SlotLines.Emplace(i, FCell{ Column, Line }); }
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

                // An object in use: one cell more, its heat line. It makes a row of its own by the rules every other cell
                // follows, and no other object's key changes.
                if (const int32 HeatSlot = BranchHeatSlotOf(**It); HeatSlot != INDEX_NONE)
                {
                    Cells.Add(FCell{ HeatColumn, HeatLine(BranchHeatSlots[HeatSlot].Lines[0]) });
                }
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
        // those of an actor in a level the actor iterator skips. Found here at a full resolve and at the first one after
        // a level came or went, by one pass over the primitive components in memory (not at every capture: in a large
        // world that pass costs milliseconds); kept across the other resolves, a component walked since excepted.
        // NOTE: one registered after the last such pass on no actor (game code's own NewObject in the world) is not
        // on the list until the next, and is drawn with its own look until then: no capture-time check
        // sees it (SceneComponentsHash counts the actors' components). The actors of a level added or removed since
        // are hidden by the capture itself (AppendActorsOfUnwalkedLevels).
        if (!bPartial || bBranchUnvisitedStale)
        {
            const double SweepStart = FPlatformTime::Seconds();
            bBranchUnvisitedStale = false;
            BranchUnvisited.Reset();
            // What is kept of components that are gone goes too.
            for (auto It = MaterialClassCache.CreateIterator(); It; ++It) { if (!It.Key().ResolveObjectPtr()) { It.RemoveCurrent(); } }
            for (auto It = Shared.CustomDepthOn.CreateIterator(); It; ++It) { if (!It.Value().IsValid()) { It.RemoveCurrent(); } }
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
                    TEXT("ThermalSensor[material] %s: %d registered component(s) of this world belong to no walked actor and ")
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
    ++BranchResolves;
    BranchTouchedActors.Reset();
    if (BranchFreeLines.Num() > 0)
    {
        // Lines are free again: whoever found none is walked once more by the next capture.
        for (const TPair<TObjectKey<UPrimitiveComponent>, FBranchComponentState>& Pair : BranchStates)
        {
            if (Pair.Value.bLineLost) { BranchTouchedActors.Add(Pair.Value.Owner); }
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("ThermalSensor[material] %s: rows resolved %s: %d components, %d numbered (%d value keys), %d hidden (keys kept), ")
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
            TEXT("ThermalSensor[material] %s: now %d component(s) left out of the thermal picture (the list: ")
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
                TEXT("ThermalSensor[material] %s: %d component(s) left out of the thermal picture: a material they draw has ")
                TEXT("no thermal switch (no '%s' parameter) or a switched pin that compiles its constant, or a usage flag it lacks would draw them with ")
                TEXT("the engine's default material. They are not drawn (what is behind them shows), never decoded as numbers. Run the ")
                TEXT("scene tool (Content/Python/thermal_scene_prepare.py) on them. First components: %s. First ")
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
                TEXT("ThermalSensor[material] %s: %d component(s) are not surfaces and are kept out of the thermal picture ")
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
                TEXT("ThermalSensor[material] %s: %d component(s) of tagged or labelled actors are not surfaces and are ")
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
                TEXT("ThermalSensor[material] %s: %d light-like slot(s) of surfaces draw nothing through their switch; the ")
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
                TEXT("ThermalSensor[material] %s: UntaggedFallback=Hide: %d component(s) with no value set of their own are not ")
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
                TEXT("ThermalSensor[material] %s: the landscape (%d component(s)) draws its thermal look through the switch ")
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
                TEXT("ThermalSensor[material] %s: %d terrain component(s) draw through the switch of an ordinary material, ")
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
                TEXT("ThermalSensor[material] %s: %d see-through slot(s) are drawn solid through their switch, as glass is ")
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
                TEXT("ThermalSensor[material] %s: see-through materials that cannot be drawn solid leave their components ")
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
                TEXT("ThermalSensor[material] %s: '%s' carries the thermal switch, but its %s are not fed by the switch's ")
                TEXT("outputs of their names, so the thermal view would draw its own value there. Its components are ")
                TEXT("left out. Run the scene tool (Content/Python/thermal_scene_prepare.py) on it."),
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
                TEXT("ThermalSensor[material] %s: '%s' feeds %s from its thermal switch, but those pins keep their \"use ")
                TEXT("constant\" flag, so they compile their old constants and the thermal view would draw a wrong number. ")
                TEXT("Its components are left out. Run the scene tool (Content/Python/thermal_scene_prepare.py) again: it ")
                TEXT("clears the flag."), *GetName(), *Pair.Key->GetPathName(), *Joined);
        }
    }
    // NOTE: a cooked build carries no graph to ask, so a packaged game says neither of these.
    auto SayUnwired = [this](const TMap<const UMaterial*, bool>& Takes, const TCHAR* Key, const TCHAR* Effect, const TCHAR* Own)
    {
        TArray<FString> Without;
        for (const TPair<const UMaterial*, bool>& Pair : Takes)
        {
            const FString Path = Pair.Key->GetPathName();
            if (Pair.Value || BranchReported.Contains(Key + Path)) { continue; }
            BranchReported.Add(Key + Path);
            Without.Add(Path);
        }
        if (Without.Num() == 0) { return; }
        Without.Sort();
        const int32 Count = Without.Num();
        Without.SetNum(FMath::Min(Count, 8));
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: %s is on, and %d material(s) were prepared before their ")
            TEXT("thermal side took their own %s: they are drawn without it. Run the scene tool ")
            TEXT("(Content/Python/thermal_scene_prepare.py) again. The first ones: %s"), *GetName(), Effect, Count, Own,
            *FString::Join(Without, TEXT(", ")));
    };
    SayUnwired(TakesOwnColour, TEXT("owncolour:"), TEXT("the absorption detail"), TEXT("colour"));
    SayUnwired(TakesOwnRoughness, TEXT("ownroughness:"), TEXT("the shine"), TEXT("roughness"));
#endif
    // A table saved before AbsorptionDetail existed reads 1 for every type (ADR-0058).
    auto SayMisleading = [this](const UObject* Table, const TArray<FString>& Names)
    {
        const FString Path = Table->GetOutermost()->GetName();
        if (Names.Num() == 0 || BranchReported.Contains(TEXT("misleading:") + Path)) { return; }
        BranchReported.Add(TEXT("misleading:") + Path);
        FString Sets;
        for (const FString& Name : Names) { Sets += FString::Printf(TEXT(" --set %s.AbsorptionDetail=0"), *Name); }
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: the absorption detail is on, and '%s' has it on for %s, whose colour says ")
            TEXT("little about the sun they take up (leaves, skin, glass, water): the table was probably saved before the ")
            TEXT("setting existed. Set it to 0 there: UnrealEditor-Cmd.exe <project> -run=pythonscript ")
            TEXT("-script=\"<plugin>/ExternalAssets/rs_client/scripts/edit_thermal_library.py --asset %s%s\""),
            *GetName(), *Path, *FString::Join(Names, TEXT(", ")), *Path, *Sets);
    };
    if (Config.AbsorptionDetailStrength > 0.0f)
    {
        if (Config.MaterialLibrary)
        {
            SayMisleading(Config.MaterialLibrary, RS::Thermal::TypesWithMisleadingDetail(Config.MaterialLibrary->Types));
        }
        if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
        {
            SayMisleading(Palette, RS::Thermal::TypesWithMisleadingDetail(Palette->Classes));
        }
    }
    if (Conflicts > 0)
    {
        // DEBT: a per-slot override (ADR-0022 rungs 1 and 2) between two slots whose materials name the same
        // column cannot be told apart by one row: the first slot's value set is drawn on both.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: %d component(s) give two slots of one column different value sets; the ")
            TEXT("first slot's is drawn on both."), *GetName(), Conflicts);
    }
    for (const TPair<FString, int32>& Pair : MissingUsage)
    {
        if (BranchReported.Contains(TEXT("usage:") + Pair.Key)) { continue; }
        BranchReported.Add(TEXT("usage:") + Pair.Key);
        FString MaterialPath, UsageName;
        Pair.Key.Split(TEXT("|"), &MaterialPath, &UsageName);
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: %d component(s) need material usage '%s', which '%s' does not ")
            TEXT("declare. UE draws those with the DEFAULT material, which carries no thermal switch, so they are left out ")
            TEXT("of the thermal picture. Enable that usage on the material and save it (the scene tool, ")
            TEXT("Content/Python/thermal_scene_prepare.py, sets the flags a map needs); the permutation is cook-time, so ")
            TEXT("a runtime fix is not possible."), *GetName(), Pair.Value, *UsageName, *MaterialPath);
    }
    if (LinesLost > 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor[material] %s: the table has %d value lines and %d value set(s) found none left; the ")
            TEXT("surfaces of those sets draw their kind's values instead of their own."), *GetName(), FirstMirrorLine - 1,
            LinesLost);
    }
}

void UThermalSensor::LeaveShadowMemory()
{
    ShadowHistory.Reset();
    MemorySources.Reset();
    LineSuns.Reset();
    UWorld* const World = GetWorld();
    UThermalWorldSubsystem* const Subsystem = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (Subsystem) { Subsystem->LeaveShadowHistory(*this); }
    FBranchWorld* const Shared = World ? GBranchWorlds.Find(World) : nullptr;
    if (Shared) { UpdateMovedMarks(*Shared, Subsystem ? Subsystem->GetShadowHistory() : nullptr); }
}

void UThermalSensor::LeaveRainCover()
{
    RainCover.Reset();
    UWorld* const World = GetWorld();
    UThermalWorldSubsystem* const Subsystem = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (Subsystem) { Subsystem->LeaveRainCover(*this); }
    FBranchWorld* const Shared = World ? GBranchWorlds.Find(World) : nullptr;
    if (Shared) { UpdateMovedMarks(*Shared, Subsystem ? Subsystem->GetShadowHistory() : nullptr); }
}

void UThermalSensor::UpdateShadowMemory(UWorld& World)
{
    UThermalWorldSubsystem* const Subsystem = World.GetSubsystem<UThermalWorldSubsystem>();
    if (Config.bShadowMemory && !CanRememberShadows() && !bSaidNoShadowMap)
    {
        bSaidNoShadowMap = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: shadow memory is on and the sun's shadow map is off ")
            TEXT("(bThermalUsesSunShadowDepthMap, Config.ThermalSceneMPC): there are no shadows to remember."), *GetName());
    }
    const bool bSuns = Subsystem && CanRememberShadows();
    const bool bRain = Subsystem && Config.bWetSurfaces && Subsystem->HasWetLevels();
    // Joined before the other is left, so the room the two share is not given back in between.
    if (bSuns) { ShadowHistory = Subsystem->JoinShadowHistory(*this); }
    if (bRain) { RainCover = Subsystem->JoinRainCover(*this); }
    if (!bSuns && ShadowHistory.IsValid()) { LeaveShadowMemory(); }
    if (!bRain && RainCover.IsValid()) { LeaveRainCover(); }
    if (!bSuns && !bRain) { return; }
    URsThermalShadowHistory* const Maps = Subsystem->GetShadowHistory();
    FBranchWorld& Shared = BranchWorldOf(World);
    Maps->Follow(*Subsystem, Shared.Components);
    UpdateMovedMarks(Shared, Maps);
    if (bSuns) { CollectMemorySources(); }
}

void UThermalSensor::ForEachLevelSet(TFunctionRef<void(UMaterialInstanceDynamic&, const FThermalLevelKey&, const AActor*)> Do)
{
    auto Give = [&Do](UMaterialInstanceDynamic* MID, const FThermalLevelKey& Key, const AActor* Actor)
    {
        if (MID) { Do(*MID, Key, Actor); }
    };
    for (const auto& Pair : ClassFallbackMIDs) { Give(Pair.Value, RS::Thermal::MakeClassKey(Pair.Key), nullptr); }
    for (const auto& Pair : MaterialTypeMIDs)  { Give(Pair.Value, RS::Thermal::MakeTypeKey(Pair.Key), nullptr); }
    for (const auto& Pair : InlineOverrideMIDs) { Give(Pair.Value, RS::Thermal::MakeInlineKey(Pair.Key.LevelHash), nullptr); }
    Give(AmbientFallbackMID, RS::Thermal::MakeAmbientKey(), nullptr);
    for (const TPair<FThermalLevelKey, FThermalMemberMID>& Pair : MemberMIDs)
    {
        const AActor* const Actor = Pair.Value.Actor.Get();
        if (!Actor) { continue; }
        Give(Pair.Value.MID, Pair.Key, Actor);
        for (UMaterialInstanceDynamic* const Other : Pair.Value.OtherDetailMIDs) { Give(Other, Pair.Key, Actor); }
    }
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        AActor* const Actor = Binding.Actor.Get();
        if (Binding.bUsesTier1 && Actor) { Give(Binding.MID, RS::Thermal::MakeActorOverrideKey(Actor), Actor); }
    }
}

void UThermalSensor::CollectMemorySources()
{
    MemorySources.Reset();
    const UWorld* const World = GetWorld();
    const UThermalWorldSubsystem* const Subsystem = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsystem) { return; }
    // The gain is the one the value set's own push uses (PushPerActorEnvironmentToMIDs, PushMemberMIDScalars), but for the
    // sun's height, which each kept time has its own of. A pinned level holds its temperature whatever the sun did, so
    // it takes the sun of this instant, as a surface that reads the air does.
    const AActor* GainOf = nullptr;   // one object's instances come one after another: its environment is asked once
    float GainThere_C = 0.0f;
    ForEachLevelSet([&](UMaterialInstanceDynamic& MID, const FThermalLevelKey& Key, const AActor* Shape)
    {
        const FThermalLevel* const Level = Subsystem->GetLevel(Key);
        if (!Level || Level->bPinned || !(Level->LastSolvedTau_s > 0.0f)) { return; }
        if (Shape && Shape != GainOf)
        {
            GainOf = Shape;
            GainThere_C = ResolveThermalEnvironmentAt(Shape->GetActorLocation()).SolarSurfaceGain_C;
        }
        FMemorySource& Source = MemorySources.Add(&MID);
        Source.Answer = { Level->LastSolvedTau_s, RS::Thermal::HasGroundTerm(Level->Mat.GroundThermalInertia_tiu) };
        Source.Gain_C = (Shape ? GainThere_C : CapturedEnvironment.SolarSurfaceGain_C) * Level->LastSolvedSolarDilution;
        Source.Shape = Shape;
    });
    for (const FThermalMaterialModeBinding& Binding : ActorMIDBindings)
    {
        AActor* const Actor = Binding.Actor.Get();
        if (!Binding.MID || !Actor || Binding.bUsesTier1) { continue; }
        const float Gain_C = ResolveThermalEnvironmentAt(Actor->GetActorLocation()).SolarSurfaceGain_C;
        const UThermalObjectComponent* const Comp = FindTemperatureOwningComponent(Actor);
        if (!Comp || Comp->bSkipDynamics || Comp->IsDirectional()) { continue; }
        FMemorySource& Source = MemorySources.Add(Binding.MID);
        Source.Answer.Tau_s = Comp->LastSolvedTau_s > 0.0f ? Comp->LastSolvedTau_s : Comp->GetThermalTimeConstant_s();
        // What of the sun reached the body in the past is not known; the solve's last answer stands for it. It is 0 while
        // the sun is down, which says nothing about the day: then the whole.
        const UThermalObjectComponent* const Sun = Subsystem->FindDirectionalSource();
        const bool bUp = Sun && Sun->GetEffectiveDirectionOrPosition().GetSafeNormal().Z > 0.0;
        Source.Gain_C = Gain_C * (bUp ? FMath::Clamp(Comp->LastSolvedSunVisibility, 0.0f, 1.0f) : 1.0f);
        Source.Shape = Actor;
    }
    for (const TPair<TObjectKey<UMaterialInstanceDynamic>, FBranchTerrainSet>& Pair : BranchTerrainSets)
    {
        if (const FMemorySource* const Set = MemorySources.Find(Pair.Value.Set.Get()))
        {
            const FMemorySource Copy = *Set;   // the map may move under Add
            MemorySources.Add(Pair.Key, Copy);
        }
    }
}

void UThermalSensor::PackShadowMemory(TArray<float>& Values, const int32 NumLines)
{
    using namespace RS::Thermal;
    using namespace RS::Thermal::Branch;
    static_assert(MaxSuns == ShadowMemory::MaxMaps, "a line holds a gain for every kept time");
    const URsThermalShadowHistory* const History = ShadowHistory.Get();
    const UThermalWorldSubsystem* const Subsystem = GetWorld()->GetSubsystem<UThermalWorldSubsystem>();
    if (!History || !Subsystem || History->GetMaps().Num() == 0) { return; }
    const TArray<FThermalPastMap>& Maps = History->GetMaps();
    auto LineOf = [&Values](int32 k) { return reinterpret_cast<FLine*>(Values.GetData() + k * LineFloats); };

    const FVector SunNow(LineOf(0)->V[0], LineOf(0)->V[1], LineOf(0)->V[2]);
    const float SunVisNow = LineOf(0)->V[3];
    const UThermalObjectComponent* const Sun = Subsystem->FindDirectionalSource();
    const float SourceVisibility = Sun ? FMath::Clamp(Sun->SourceVisibility, 0.0f, 1.0f) : 0.0f;
    const double Now_s = Subsystem->GetThermalSeconds();
    TArray<double, TInlineAllocator<MaxSuns>> Ages = { 0.0 }, Weights;
    TArray<bool, TInlineAllocator<MaxSuns>> Live = { true };
    TArray<FPastSun, TInlineAllocator<MaxSuns>> Suns;
    for (const FThermalPastMap& Map : Maps)
    {
        Ages.Add(FMath::Max(Now_s - Map.Seconds, 0.0));
        Live.Add(History->IsLive(Map, SunNow));
        const int32 Slot = !Map.HadSun() ? NoSunSlot : Live.Last() || Map.Slot < 0 ? LiveSlot : Map.Slot;
        Suns.Add({ Map.SunToward, Slot, Map.Center, Map.Right, Map.Up, Map.Forward });
    }
    const bool bStill = !Live.Contains(false);   // the live map stands for all of the past
    Weights.SetNum(Ages.Num());
    double Tail = 0.0;   // the weight of the time before the oldest map, its sun counted in
    // The sun on level ground, before the oldest map and at it (SunBeforeOldest).
    auto OnLevelGround = [Subsystem](double SinElev)
    {
        return FMath::Max(SinElev, 0.0) * Subsystem->SolarAtmosphericFactorAt(static_cast<float>(SinElev));
    };
    TArray<double, TInlineAllocator<24>> SunBefore = History->SunHeightsBefore(*Subsystem, Maps.Last());
    for (double& S : SunBefore) { S = OnLevelGround(S); }
    PackPastSuns(*LineOf(0), Suns, UThermalWorldSubsystem::SunShadowOrthoWidth, UThermalWorldSubsystem::SunShadowReach,
                 URsThermalShadowHistory::TileTexels);

    const UThermalWorldSubsystem::FPatternMeanBatch Batch(Subsystem);
    TMap<TObjectKey<UMaterialInstanceDynamic>, TArray<FLineSun>> Kept = MoveTemp(LineSuns);
    LineSuns.Reset();
    TMap<TPair<const AActor*, uint32>, float> ShapeMeans;   // an actor may stand on several lines
    ShadowMemory::FAnswer WeightsOf;
    for (int32 k = 1; k < NumLines; ++k)
    {
        UMaterialInstanceDynamic* const MID = BranchLineMIDs[k - 1].Get();
        const FMemorySource* const Source = MID ? MemorySources.Find(MID) : nullptr;
        if (!Source) { continue; }
        FLine& Line = *LineOf(k);
        const float LiveGain_C = Line.V[5] * SunVisNow, LiveMean = Line.V[7];   // SolarGain_C, PatternMean
        TArray<FLineSun> Before;
        Kept.RemoveAndCopyValue(MID, Before);
        TArray<FLineSun>& Past = LineSuns.Add(MID);
        Past.Reserve(Maps.Num());
        for (const FThermalPastMap& Map : Maps)
        {
            if (const FLineSun* const Known = Before.FindByPredicate([&Map](const FLineSun& S) { return S.MapId == Map.Id; }))
            {
                Past.Add(*Known);
                continue;
            }
            FLineSun& S = Past.AddDefaulted_GetRef();
            S.MapId = Map.Id;
            // The present, and a sun that stood still since: this instant's own numbers.
            if (Map.SunToward.Equals(SunNow, 1.0e-6)) { S.Gain_C = LiveGain_C; S.Mean = LiveMean; continue; }
            S.Gain_C = Source->Gain_C * SourceVisibility * Subsystem->SolarAtmosphericFactorAt(Map.SunToward.Z);
            if (!(S.Gain_C > 0.0f)) { continue; }
            if (!Source->Shape) { S.Mean = FMath::Max(0.0f, static_cast<float>(Map.SunToward.Z)); continue; }
            const TPair<const AActor*, uint32> ShapeKey(Source->Shape, Map.Id);
            const float* Mean = ShapeMeans.Find(ShapeKey);
            if (!Mean)
            {
                Mean = &ShapeMeans.Add(ShapeKey, Subsystem->ComputeActorSunPatternMean(Source->Shape, Map.SunToward, nullptr));
            }
            S.Mean = *Mean;
        }
        if (k == 1 || Source->Answer.Tau_s != WeightsOf.Tau_s || Source->Answer.bGround != WeightsOf.bGround
            || WeightsOf.Tau_s <= 0.0)
        {
            WeightsOf = Source->Answer;
            Tail = ShadowMemory::MapWeights(WeightsOf, Ages, Weights);
            if (!bStill)
            {
                Tail *= ShadowMemory::SunBeforeOldest(WeightsOf, Ages.Last(), OnLevelGround(Maps.Last().SunToward.Z), SunBefore);
            }
        }
        float Gains[MaxSuns] = {};
        const float TailGain = bStill ? 0.0f : static_cast<float>(Tail * Past.Last().Gain_C);
        double Now = Weights[0] + (bStill ? Tail : 0.0), MeanSum = static_cast<double>(TailGain) * Past.Last().Mean;
        for (int32 m = 0; m < Past.Num(); ++m)
        {
            if (Live[m + 1]) { Now += Weights[m + 1]; continue; }
            Gains[m + 1] = static_cast<float>(Weights[m + 1] * Past[m].Gain_C);
            MeanSum += static_cast<double>(Gains[m + 1]) * Past[m].Mean;
        }
        Gains[0] = static_cast<float>(Now * LiveGain_C);
        PackSunMemory(Line, MakeArrayView(Gains, Ages.Num()), TailGain,
                      static_cast<float>(MeanSum + static_cast<double>(Gains[0]) * LiveMean));
    }
}

void UThermalSensor::PackWetSurfaces(TArray<float>& Values, const int32 NumLines)
{
    using namespace RS::Thermal::Branch;
    const URsThermalShadowHistory* const History = RainCover.Get();
    const UWorld* const World = GetWorld();
    const UThermalWorldSubsystem* const Subsystem = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!History || !Subsystem) { return; }
    auto LineOf = [&Values](int32 k) { return reinterpret_cast<FLine*>(Values.GetData() + k * LineFloats); };
    if (const FThermalPastMap* const Cover = History->GetCover())
    {
        PackRainCover(*LineOf(0), Cover->Center, Cover->Right, Cover->Up, Cover->Forward, UThermalWorldSubsystem::SunShadowOrthoWidth,
                      UThermalWorldSubsystem::SunShadowReach, URsThermalShadowHistory::TileTexels);
    }
    // Read from the levels at each capture and kept nowhere: a level that is gone, or dry again, leaves its lines dry.
    // NOTE: a surface with a thermal component of its own has no level, and its weather is the component's (RS_SurfaceCondition).
    TMap<TObjectKey<UMaterialInstanceDynamic>, FWetSurface> Wet;
    ForEachLevelSet([&Wet, Subsystem](UMaterialInstanceDynamic& MID, const FThermalLevelKey& Key, const AActor*)
    {
        const FThermalLevel* const Level = Subsystem->GetLevel(Key);
        if (Level && Level->WetTwin.IsSet()) { Wet.Add(&MID, RS::Thermal::Wet::SurfaceOf(*Level)); }
    });
    if (Wet.IsEmpty()) { return; }
    for (int32 k = 1; k < NumLines; ++k)
    {
        UMaterialInstanceDynamic* const MID = BranchLineMIDs[k - 1].Get();
        if (!MID) { continue; }
        const FBranchTerrainSet* const Terrain = BranchTerrainSets.Find(MID);
        if (const FWetSurface* const Surface = Wet.Find(Terrain ? Terrain->Set.Get() : MID)) { PackWetSurface(*LineOf(k), *Surface); }
    }
}

void UThermalSensor::EnqueueBranchTableWrite(const float EmitMaterialId, const int64 Frame)
{
    using namespace RS::Thermal::Branch;
    UWorld* World = GetWorld();

    // The scene line: the sun's values, read back from the collection they were just written to, and the
    // terrain's values of this capture (CaptureBranchPass).
    FSceneValues Scene = BranchLand;
    Scene.Shine = BranchShine;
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
    const int32 NumLines = FMath::Min(1 + BranchLineMIDs.Num(), FirstMirrorLine);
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
        if (Config.AbsorptionDetailStrength > 0.0f)
        {
            PackAbsorptionDetail(Line, BranchLineScalar(*MID, TEXT("AbsorptionSlope_C")),
                Config.AbsorptionDetailStrength * BranchLineScalar(*MID, TEXT("AbsorptionDetail")),
                Config.AbsorptionDetailLimit);
        }
        FMemory::Memcpy(Values.GetData() + k * LineFloats, Line.V, sizeof(float) * LineFloats);
    }

    if (EmitMaterialId == 0.0f && ShadowHistory.IsValid()) { PackShadowMemory(Values, NumLines); }   // the id picture has no temperature
    if (EmitMaterialId == 0.0f && RainCover.IsValid()) { PackWetSurfaces(Values, NumLines); }

    // The heat lines (RS ADR-0061), at this capture's poses: they lie from the picture's last line down, so the region
    // starts at the highest place in use. The id picture has no temperature and reads none.
    TArray<float> Heat;
    bool bPictures = false;
    const bool bNeighbours = EmitMaterialId == 0.0f && Config.bMirrorNeighbours && Scene.Shine.Strength > 0.0f;   // the id picture mirrors nothing
    TMap<const AActor*, TArray<RS::Thermal::Use::FDrawnSpot>> SpotsOf;
    if (EmitMaterialId == 0.0f && BranchHeatSlots.Num() > 0)
    {
        int32 HeatLines = 0;
        for (const FBranchHeatSlot& Slot : BranchHeatSlots) { for (const int32 Place : Slot.Lines) { HeatLines = FMath::Max(HeatLines, Place + 1); } }
        Heat.SetNumZeroed(HeatLines * LineFloats);   // one that no object holds: a line of no spots, which no row names
        RS::Thermal::Pictures::Book().BeginCapture();
        TArray<RS::Thermal::Pictures::FTileDraw> Pictures;
        for (FBranchHeatSlot& Slot : BranchHeatSlots)
        {
            UThermalUseComponent* const Use = Slot.Use.Get();
            const AActor* const Actor = Slot.Actor.Get();
            if (!Use || !Actor) { continue; }
            TArray<RS::Thermal::Use::FDrawnSpot> Spots = Use->DrawnSpots([this, Use](FName Type) { return BranchColumnOfType(Type, *Use); });
            bPictures |= PlaceBranchPictures(Slot, Spots, Pictures);
            TArray<int32, TInlineAllocator<RS::Thermal::Use::MaxLinesPerObject>> Numbers;
            for (const int32 Place : Slot.Lines) { Numbers.Add(HeatLine(Place)); }
            const TArray<FLine> Lines = RS::Thermal::Use::PackHeatLines(Spots, Actor->GetActorLocation(), Numbers);
            for (int32 i = 0; i < Lines.Num(); ++i)
            {
                FMemory::Memcpy(Heat.GetData() + (HeatLines - 1 - Slot.Lines[i]) * LineFloats, Lines[i].V, sizeof(float) * LineFloats);
            }
            if (bNeighbours) { SpotsOf.Add(Actor, MoveTemp(Spots)); }
        }
        RS::Thermal::Pictures::EnqueueDraws(*PictureSheetRT, MoveTemp(Pictures));
    }
    if (EmitMaterialId == 0.0f) { RS::Thermal::Pictures::SetUsesPictures(*this, bPictures); }

    // What stands around, for the surfaces that mirror it: last, for it reads the value lines and the spots just packed.
    TArray<float> Around;
    if (bNeighbours && MirrorRays) { AimMirrorRays(Values, Scene, SpotsOf, Frame); }
    else if (bNeighbours) { Around = ListNeighbours(Values, Scene, SpotsOf, Frame); }
    else if (!Config.bMirrorNeighbours) { Neighbours.Reset(); }

    // The index picture: when it was built again, or when another sensor's went in since this sensor's last write.
    TArray<FLinearColor> IndexTexels;
    if (bBranchIndexUnwritten || GBranchTableWriter.Get() != this)
    {
        IndexTexels.Reserve(BranchIndexTexels.Num());
        for (const float Line : BranchIndexTexels) { IndexTexels.Emplace(Line, 0.0f, 0.0f, 0.0f); }
        bBranchIndexUnwritten = false;
    }
    GBranchTableWriter = this;
    FTextureRenderTargetResource* ValuesRes = BranchValuesRT->GameThread_GetRenderTargetResource();
    // Queued BEFORE this capture's render (RenderCapturePass queues it later, on the same queue), so the capture reads
    // exactly this table, whatever another sensor wrote before.
    ENQUEUE_RENDER_COMMAND(RsThermalBranchTable)(
        [ValuesRes, NumLines, Values = MoveTemp(Values), Heat = MoveTemp(Heat), Around = MoveTemp(Around), IndexTexels = MoveTemp(IndexTexels)]
        (FRHICommandListImmediate& RHICmdList)
        {
            // NOTE: a table just made (or made wider or narrower for shadow memory) is cleared by the first scene render after,
            // which is the capture this write is for: it would wipe it. So that clear is done now.
            if (ValuesRes) { ValuesRes->FlushDeferredResourceUpdate(RHICmdList); }
            if (FRHITexture* Tex = ValuesRes ? ValuesRes->GetTextureRHI() : nullptr)
            {
                RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(0, 0, 0, 0, LineTexels, NumLines),
                    LineTexels * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Values.GetData()));
                if (Heat.Num() > 0)
                {
                    const int32 HeatLines = Heat.Num() / LineFloats;
                    RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(0, TableRows - HeatLines, 0, 0, LineTexels, HeatLines),
                        LineTexels * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Heat.GetData()));
                }
                if (Around.Num() > 0)
                {
                    RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(0, FirstMirrorLine, 0, 0, LineTexels, Around.Num() / LineFloats),
                        LineTexels * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Around.GetData()));
                }
                if (IndexTexels.Num() == IndexColumns * TableRows)
                {
                    RHICmdList.UpdateTexture2D(Tex, 0, FUpdateTextureRegion2D(FirstIndexTexel, 0, 0, 0, IndexColumns, TableRows),
                        IndexColumns * sizeof(FLinearColor), reinterpret_cast<const uint8*>(IndexTexels.GetData()));
                }
            }
        });
}

void UThermalSensor::ForEachMirroredMesh(TFunctionRef<void(const TObjectKey<UPrimitiveComponent>& Key, UMeshComponent& Mesh,
                                                           const AActor& Owner, const FBranchComponentState& State)> Visit) const
{
    for (const TPair<TObjectKey<UPrimitiveComponent>, FBranchComponentState>& Pair : BranchStates)
    {
        const FBranchComponentState& State = Pair.Value;
        UMeshComponent* const Mesh = Cast<UMeshComponent>(State.Prim.Get());
        const AActor* const Owner = Mesh ? Mesh->GetOwner() : nullptr;
        // A landscape's grass is the ground's, and a mirror shows the ground already.
        if (!Owner || !State.bDrawn || State.bHidden || State.SlotLines.Num() == 0 || Owner->IsA<ALandscapeProxy>()) { continue; }
        Visit(Pair.Key, *Mesh, *Owner, State);
    }
}

TArray<float> UThermalSensor::ListNeighbours(TArrayView<float> Values, const RS::Thermal::Branch::FSceneValues& Scene,
                                             const TMap<const AActor*, TArray<RS::Thermal::Use::FDrawnSpot>>& Spots, const int64 Frame)
{
    using namespace RS::Thermal::Branch;
    using namespace RS::Thermal::Mirror;
    UWorld* const World = GetWorld();
    if (!World) { return {}; }
    const FBranchWorld& Shared = BranchWorldOf(*World);
    if (!Neighbours || NeighboursResolve != BranchResolves || NeighboursGeneration != Shared.Rows.GetGeneration())
    {
        if (!Neighbours) { Neighbours = MakeShared<FNeighbourList>(); }
        NeighboursResolve = BranchResolves;
        NeighboursGeneration = Shared.Rows.GetGeneration();
        TArray<FNeighbourList::FSource> Sources;
        ForEachMirroredMesh([&](const TObjectKey<UPrimitiveComponent>& Key, UMeshComponent& Mesh, const AActor& Owner, const FBranchComponentState& State)
        {
            FNeighbourList::FSource& Source = Sources.AddDefaulted_GetRef();
            Source.Mesh = &Mesh;
            Source.Row = Shared.Rows.RowOfObject(Key);
            Source.bInUse = BranchHeatSlotOf(Owner) != INDEX_NONE;
            Source.SlotLines.Append(State.SlotLines);
        });
        Neighbours->Gather(Sources);
    }

    FSun Sun;
    Sun.Toward = FVector(Scene.SunDirectionToward.R, Scene.SunDirectionToward.G, Scene.SunDirectionToward.B).GetSafeNormal();
    Sun.Visibility = Scene.SunVisibility;
    FShineValues Shine = Scene.Shine;   // a copy: the sensor's own stay on their own scale, for the next capture
    Neighbours->UseBand(Config.SpectralMode == EThermalSpectralMode::RBand, Config.BandLowMicrons, Config.BandHighMicrons);
    const FTerrain Terrain(*World);
    auto TerrainUnder = [&Terrain](const FVector& From, double& OutTop) { return Terrain.HeightUnder(From, OutTop); };
    // This runs inside the pass: the capture's lists are the ones the pass draws with (CaptureBranchPass).
    const TArray<FLine> Lines = Neighbours->Build({ GetComponentLocation(), Values, Sun, CapturedEnvironment.AirTemperature_C, Spots, this, TerrainUnder, Terrain.GetState() }, Shine);
    if (const FString Report = Neighbours->TakeReport(); !Report.IsEmpty())
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("ThermalSensor[material] %s: for the mirrors, %s."), *GetName(), *Report);
    }
    if (const FString LeftOut = Neighbours->TakeLeftOut(); !LeftOut.IsEmpty())
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("ThermalSensor[material] %s: no mirror shows %s (said once)."), *GetName(), *LeftOut);
    }
    if (Lines.Num() == 0) { return {}; }

    PackSurroundings(Values.Left(LineFloats), Shine);
    // The pixels of this pass travel as places on the scale that takes in what stands around: the frame is decoded on it too.
    EditCapturedFrame(Frame, [&Shine](FThermalFrameSettings& Captured)
    {
        Captured.ReflectedCold = Shine.ReflectedCold;
        Captured.ReflectedWarm = Shine.ReflectedWarm;
        Captured.ReflectedKnee = Shine.ReflectedKnee;
    });
    TArray<float> Out;
    Out.Append(Lines[0].V, Lines.Num() * LineFloats);
    return Out;
}

float UThermalSensor::ShineInForce() const
{
    return FMath::IsFinite(Config.ShineStrength) ? FMath::Clamp(Config.ShineStrength, 0.0f, 1.0f) : 0.0f;
}

const TCHAR* UThermalSensor::MirrorsFrom() const
{
    if (ShineInForce() <= 0.0f) { return TEXT("nothing"); }
    if (!Config.bMirrorNeighbours) { return TEXT("sky_and_ground"); }
    if (!Config.bMirrorRays) { return TEXT("boxes"); }
    if (!RS::Thermal::Mirror::CanTraceRays()) { return TEXT("boxes_no_ray_tracing"); }
    return RS::Thermal::Mirror::FiltersGrain() ? TEXT("rays") : TEXT("rays_no_filter");
}

bool UThermalSensor::ReadyMirrorRays()
{
    using namespace RS::Thermal::Mirror;
    if (!CanTraceRays())
    {
        if (!bSaidNoRays)
        {
            bSaidNoRays = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: Config.bMirrorRays is on, but rays cannot be traced here (no Direct3D 12, as on "
                     "Linux; the graphics card; a project without r.RayTracing; a switch that has it off, r.RayTracing.SceneCaptures 0 "
                     "too; or r.RayTracing.Nanite.Mode other than 0); its mirrors show boxes (said once)."), *GetName());
        }
        return false;
    }
    if (!MirrorRaysShadowRT) { MirrorRaysShadowRT = LoadObject<UTextureRenderTarget2D>(nullptr, UThermalWorldSubsystem::SunShadowRTPath); }
    if (!MirrorRaysShadowRT)
    {
        if (!bSaidNoRaysShadow)
        {
            bSaidNoRaysShadow = true;
            UE_LOG(LogRealisticSensors, Error, TEXT("ThermalSensor[material] %s: %s is missing; its mirrors show boxes (said once)."), *GetName(), UThermalWorldSubsystem::SunShadowRTPath);
        }
        return false;
    }
    if (!bSaidNoAnimated)
    {
        const IConsoleVariable* const Animated = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RayTracing.Geometry.SkeletalMeshes"));
        if (Animated && Animated->GetInt() == 0)
        {
            bSaidNoAnimated = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: r.RayTracing.Geometry.SkeletalMeshes is 0 (the engine's Global Illumination quality Medium "
                     "sets it so), so no ray meets a person or another animated mesh: its mirrors do not show them (said once)."), *GetName());
        }
    }
    if (!MirrorRays)
    {
        MirrorRays = MakeShared<FMirrorRays>();
        MirrorRaysResolve = BranchResolves - 1;   // not gathered yet
    }
    Neighbours.Reset();
    return true;
}

void UThermalSensor::AimMirrorRays(TArrayView<float> Values, const RS::Thermal::Branch::FSceneValues& Scene,
                                   const TMap<const AActor*, TArray<RS::Thermal::Use::FDrawnSpot>>& Spots, const int64 Frame)
{
    using namespace RS::Thermal::Branch;
    using namespace RS::Thermal::Mirror;
    if (MirrorRaysResolve != BranchResolves)
    {
        MirrorRaysResolve = BranchResolves;
        TArray<FMirrorRays::FSource> Sources;
        ForEachMirroredMesh([&Sources](const TObjectKey<UPrimitiveComponent>&, UMeshComponent& Mesh, const AActor&, const FBranchComponentState& State)
        {
            FMirrorRays::FSource& Source = Sources.AddDefaulted_GetRef();
            Source.Mesh = &Mesh;
            Source.SlotLines.Append(State.SlotLines);
        });
        MirrorRays->Gather(Sources);
    }

    // The scale: a ray can meet anything that is drawn, so it takes in every value set, and the warm spots and prints on their objects.
    FThermalRadianceModel Radiance;
    if (Config.SpectralMode == EThermalSpectralMode::RBand) { Radiance.InitRBand(Config.BandLowMicrons, Config.BandHighMicrons); }
    else { Radiance.InitRGrey(); }
    const FShineValues& Own = Scene.Shine;
    const int32 NumLines = Values.Num() / LineFloats;
    TArray<FReach> Reaches;
    Reaches.SetNum(NumLines);
    float Least = FMath::Lerp(Own.ReflectedCold, Own.ReflectedWarm, Own.Ground), Most = Least;   // of what a ray may bring back: a ray that meets terrain brings the ground
    auto Take = [&](const FLine& Line, const FReach& Reach)
    {
        for (const float Eps : { FMath::Clamp(Line.V[0], 0.0f, 1.0f), WetEmissivityOf(Line) })
        {
            Least = FMath::Min(Least, FMath::Lerp(Own.ReflectedCold, Radiance.EnvEndpoint(FMath::Max(Reach.Coldest_C, FMirrorRays::PlaceFirst_C)), Eps));
            Most = FMath::Max(Most, FMath::Lerp(Own.ReflectedWarm, Radiance.EnvEndpoint(Reach.Hottest_C), Eps));
        }
    };
    auto LineAt = [&Values](const int32 Line) -> const FLine& { return *reinterpret_cast<const FLine*>(&Values[Line * LineFloats]); };
    for (int32 k = 1; k < NumLines; ++k)
    {
        if (LineAt(k).V[LineWrittenFloat] <= 0.5f) { continue; }
        Reaches[k] = ReachOf(LineAt(k), Scene.SunVisibility);
        Take(LineAt(k), Reaches[k]);
    }
    for (const TPair<const AActor*, TArray<RS::Thermal::Use::FDrawnSpot>>& Pair : Spots)
    {
        const TArray<TObjectKey<UPrimitiveComponent>>* const Keys = BranchActorStates.Find(Pair.Key);
        for (const TObjectKey<UPrimitiveComponent>& Key : Keys ? *Keys : TArray<TObjectKey<UPrimitiveComponent>>())
        {
            const FBranchComponentState* const State = BranchStates.Find(Key);
            if (!State) { continue; }
            for (const TPair<int32, FCell>& Slot : State->SlotLines)
            {
                if (Slot.Value.Line < 1 || Slot.Value.Line >= NumLines || LineAt(Slot.Value.Line).V[LineWrittenFloat] <= 0.5f) { continue; }
                FReach Reach = Reaches[Slot.Value.Line];
                float Rise_C = 0.0f;
                for (const RS::Thermal::Use::FDrawnSpot& Spot : Pair.Value) { if (!Spot.bPrint) { Rise_C = FMath::Max(Rise_C, Spot.Rise_C); } }
                Reach.Hottest_C += Rise_C;
                for (const RS::Thermal::Use::FDrawnSpot& Spot : Pair.Value)
                {
                    if (Spot.bPrint) { Reach = { FMath::Min(Reach.Coldest_C, Spot.Touch_C), FMath::Max(Reach.Hottest_C, Spot.Touch_C) }; }
                }
                Take(LineAt(Slot.Value.Line), Reach);
            }
        }
    }
    FShineValues Shine = Own;   // a copy: the sensor's own stay on their own scale, for the next capture
    FitScale(Shine, Radiance, CapturedEnvironment.AirTemperature_C, FMath::Min(Own.ReflectedCold, Least), FMath::Max(Own.ReflectedWarm, Most));
    Shine.NeighbourLine = RaysLine;
    PackSurroundings(Values.Left(LineFloats), Shine);
    EditCapturedFrame(Frame, [&Shine](FThermalFrameSettings& Captured)
    {
        Captured.ReflectedCold = Shine.ReflectedCold;
        Captured.ReflectedWarm = Shine.ReflectedWarm;
        Captured.ReflectedKnee = Shine.ReflectedKnee;
    });

    auto PlaceOf = [&Shine](const float Sends) { return (Sends - Shine.ReflectedCold) / FMath::Max(Shine.ReflectedWarm - Shine.ReflectedCold, UE_SMALL_NUMBER); };
    FMirrorRays::FPicture Picture;
    Picture.Values = BranchValuesRT->GameThread_GetRenderTargetResource();
    Picture.Shadow = MirrorRaysShadowRT->GameThread_GetRenderTargetResource();
    Picture.Pictures = PictureSheetRT->GameThread_GetRenderTargetResource();
    Picture.RaysPerPixel = FMath::Clamp(Config.MirrorRaysPerPixel, 1, MaxRaysPerPixel);
    Picture.bFilter = FiltersGrain();
    Picture.Frame = Frame;
    Picture.Knee = Shine.ReflectedKnee;
    Picture.Ends = FVector2f(PlaceOf(Least), PlaceOf(Most));
    Picture.PlaceOfT.SetNumUninitialized(FMirrorRays::PlaceEntries);
    for (int32 i = 0; i < FMirrorRays::PlaceEntries; ++i) { Picture.PlaceOfT[i] = PlaceOf(Radiance.EnvEndpoint(FMirrorRays::PlaceFirst_C + i)); }
    MirrorRays->Aim(MoveTemp(Picture));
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
    // unless the slot was freed too); whether it is visible and whether it is drawn at all, its actor's hidden switch
    // included (a mesh shown again is resolved before the picture); and its custom depth, which the labels switch too and a
    // see-through slot needs on.
    uint64 H = Mix(UPTRINT(&Prim) ^ (uint64(uint32(Prim.GetUniqueID())) << 48));
    H = Mix(H ^ ((Prim.IsVisible() ? 1u : 0u) | (Prim.ShouldRender() ? 2u : 0u) | (Prim.bHiddenInSceneCapture ? 4u : 0u)
                 | (Prim.bRenderCustomDepth ? 8u : 0u)));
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

void UThermalSensor::FindBranchChangedActors(const TArray<TPair<TObjectKey<AActor>, uint64>>& PerActor)
{
    // Each actor whose components' hash is not the one the last resolve left it (a component came, went, or changed
    // its mesh or a material), and each actor the resolve left a hash for that has none now (it went, or lost every
    // registered component).
    int32 Met = 0;
    for (const TPair<TObjectKey<AActor>, uint64>& Pair : PerActor)
    {
        const uint64* Was = BranchActorHashes.Find(Pair.Key);
        Met += Was ? 1 : 0;
        if (!Was || *Was != Pair.Value) { BranchTouchedActors.Add(Pair.Key); }
    }
    if (Met < BranchActorHashes.Num())
    {
        TSet<TObjectKey<AActor>> Now;
        Now.Reserve(PerActor.Num());
        for (const TPair<TObjectKey<AActor>, uint64>& Pair : PerActor) { Now.Add(Pair.Key); }
        for (const TPair<TObjectKey<AActor>, uint64>& Pair : BranchActorHashes)
        {
            if (!Now.Contains(Pair.Key)) { BranchTouchedActors.Add(Pair.Key); }
        }
    }
}

void UThermalSensor::ResolveStaleBranchRows(UWorld& World)
{
    if (bBranchRowsDirty)
    {
        ResolveBranchRows(World);
        return;
    }
    if (BranchTouchedActors.Num() == 0 && !bBranchUnvisitedStale) { return; }
    const TSet<TObjectKey<AActor>> Touched = MoveTemp(BranchTouchedActors);
    BranchTouchedActors.Reset();
    ResolveBranchRows(World, &Touched);
}

int32 UThermalSensor::BranchHeatSlotOf(const AActor& Actor) const
{
    return BranchHeatSlots.IndexOfByPredicate([&Actor](const FBranchHeatSlot& Slot) { return Slot.Actor.Get() == &Actor; });
}

int32 UThermalSensor::BranchColumnOfType(const FName Type, const UThermalUseComponent& Use)
{
    const int32 Index = Config.MaterialLibrary
        ? Config.MaterialLibrary->Types.IndexOfByPredicate([Type](const FMaterialTypeEntry& E) { return E.TypeName == Type; }) : INDEX_NONE;
    if (Index != INDEX_NONE && Index < RS::Thermal::Branch::MaxLibraryTypes) { return 1 + Index; }
    const FString Key = TEXT("heattype:") + Type.ToString();
    if (!BranchReported.Contains(Key))
    {
        BranchReported.Add(Key);
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor[material] %s: a warm spot of '%s' is for the type '%s' alone, which the sensor's material library ")
            TEXT("does not have; it warms every slot."), *GetName(), *GetNameSafe(Use.GetOwner()), *Type.ToString());
    }
    return INDEX_NONE;
}

void UThermalSensor::UpdateBranchHeatSlots(UWorld& World)
{
    using namespace RS::Thermal::Branch;
    const UThermalWorldSubsystem* const Subsystem = World.GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsystem || (Subsystem->GetThermalUses().Num() == 0 && BranchHeatSlots.Num() == 0)) { return; }

    // The objects in use, one component an actor (the first registered); where they need more lines than there are, the
    // nearest. One that has a slot keeps it unless another is at least a tenth nearer, or two cars at one distance would take
    // turns and blink; so its distance counts nine tenths here.
    constexpr double Holding = 0.9 * 0.9;
    TArray<TPair<double, UThermalUseComponent*>> Wanted;
    TSet<const AActor*> Seen;
    for (const TWeakObjectPtr<UThermalUseComponent>& Weak : Subsystem->GetThermalUses())
    {
        UThermalUseComponent* const Use = Weak.Get();
        const AActor* const Actor = Use ? Use->GetOwner() : nullptr;
        if (!Actor || Seen.Contains(Actor)) { continue; }
        Seen.Add(Actor);
        if (!Use->HoldsAnything()) { continue; }   // switched off by its tag
        const bool bHolds = BranchHeatSlots.ContainsByPredicate([Use](const FBranchHeatSlot& Slot) { return Slot.Use.Get() == Use; });
        Wanted.Emplace(FVector::DistSquared(Actor->GetActorLocation(), GetComponentLocation()) * (bHolds ? Holding : 1.0), Use);
    }
    auto LinesOf = [](UThermalUseComponent& Use) { return Use.NumLines(); };
    int32 Needed = 0;
    for (const TPair<double, UThermalUseComponent*>& W : Wanted) { Needed += LinesOf(*W.Value); }
    if (Needed > MaxHeatLines)
    {
        Wanted.StableSort([](const TPair<double, UThermalUseComponent*>& A, const TPair<double, UThermalUseComponent*>& B) { return A.Key < B.Key; });
        // The first that does not fit ends it: a farther one with fewer spots does not go before it.
        int32 Fit = 0;
        for (int32 Taken = 0; Taken + LinesOf(*Wanted[Fit].Value) <= MaxHeatLines; ++Fit) { Taken += LinesOf(*Wanted[Fit].Value); }
        if (!BranchReported.Contains(TEXT("heatlines")))
        {
            BranchReported.Add(TEXT("heatlines"));
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: %d objects carry heat from use and need %d heat lines (one for every %d spots); one ")
                TEXT("sensor has %d: it draws the %d objects nearest to the camera. The others are drawn as unused."),
                *GetName(), Wanted.Num(), Needed, RS::Thermal::Use::MaxSpotsPerLine, MaxHeatLines, Fit);
        }
        Wanted.SetNum(Fit);
    }

    // A slot and its first line stay with the object while that one is drawn, so its row stands; an object that comes or goes
    // is resolved again before this picture. Lines are given back before any is taken: then there are enough.
    TSet<const UThermalUseComponent*> Placed;
    for (FBranchHeatSlot& Slot : BranchHeatSlots)
    {
        UThermalUseComponent* const Use = Slot.Use.Get();
        if (Use && Wanted.ContainsByPredicate([Use](const TPair<double, UThermalUseComponent*>& W) { return W.Value == Use; }))
        {
            Placed.Add(Use);
            Slot.Lines.SetNum(FMath::Min(Slot.Lines.Num(), LinesOf(*Use)));
            continue;
        }
        if (AActor* const Actor = Slot.Actor.Get()) { NoteBranchActorChanged(Actor); }
        Slot = FBranchHeatSlot();
    }
    for (const TPair<double, UThermalUseComponent*>& W : Wanted)
    {
        if (Placed.Contains(W.Value)) { continue; }
        int32 Free = BranchHeatSlots.IndexOfByPredicate([](const FBranchHeatSlot& Slot) { return !Slot.Actor.IsValid(); });
        if (Free == INDEX_NONE) { Free = BranchHeatSlots.AddDefaulted(); }
        AActor* const Actor = W.Value->GetOwner();
        BranchHeatSlots[Free] = FBranchHeatSlot{ W.Value, Actor };
        NoteBranchActorChanged(Actor);
    }
    TBitArray<> Taken(false, MaxHeatLines);
    for (const FBranchHeatSlot& Slot : BranchHeatSlots) { for (const int32 Place : Slot.Lines) { Taken[Place] = true; } }
    for (FBranchHeatSlot& Slot : BranchHeatSlots)
    {
        UThermalUseComponent* const Use = Slot.Use.Get();
        while (Use && Slot.Lines.Num() < LinesOf(*Use)) { Slot.Lines.Add(Taken.FindAndSetFirstZeroBit()); }
    }
    while (BranchHeatSlots.Num() > 0 && !BranchHeatSlots.Last().Actor.IsValid()) { BranchHeatSlots.Pop(); }
}

bool UThermalSensor::PlaceBranchPictures(FBranchHeatSlot& Slot, TArray<RS::Thermal::Use::FDrawnSpot>& Spots,
                                         TArray<RS::Thermal::Pictures::FTileDraw>& Draws)
{
    using namespace RS::Thermal::Pictures;
    bool bPictures = false;
    Slot.LeftOut.Reset();
    Slot.NumPrints = 0;
    Slot.LargestShare = 0.0f;
    auto LeaveOut = [&Slot](const RS::Thermal::Use::FDrawnSpot& Spot) { if (!Spot.bPrint) { Slot.LeftOut.Add(Spot.Place); } };
    ON_SCOPE_EXIT
    {
        for (const RS::Thermal::Use::FDrawnSpot& Spot : Spots)
        {
            if (!Spot.bPrint || (Spot.Shape == EThermalUseShape::Picture && Spot.Tile == INDEX_NONE)) { continue; }
            ++Slot.NumPrints;
            Slot.LargestShare = FMath::Max3(Slot.LargestShare, Spot.Share, Spot.OldShare);
        }
    };
    for (RS::Thermal::Use::FDrawnSpot& Spot : Spots)
    {
        if (Spot.Shape != EThermalUseShape::Picture) { continue; }
        const TCHAR* const What = Spot.bPrint ? TEXT("print") : TEXT("warm spot");
        if (RS::Thermal::Use::HasEmptyLayout(Spot))
        {
            LeaveOut(Spot);
            const FString Object = GetNameSafe(Slot.Actor.Get()), Key = TEXT("heatlayout:") + Object;
            if (BranchReported.Contains(Key)) { continue; }
            BranchReported.Add(Key);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: a %s of '%s' lays the picture '%s' by the texture layout into a rectangle that ")
                TEXT("holds nothing (LayoutFrom %s, LayoutTo %s); it is not drawn. LayoutTo must be the larger both ways, within 0 to 1."),
                *GetName(), What, *Object, *GetNameSafe(Spot.Picture), *Spot.LayoutFrom.ToString(), *Spot.LayoutTo.ToString());
            continue;
        }
        bPictures = true;
        ENoTile Why = ENoTile::NotReady;
        Spot.Tile = TileToDraw(Spot.Picture, PictureSheetRT, Draws, Why);
        if (Spot.Tile != INDEX_NONE) { continue; }
        LeaveOut(Spot);
        if (Why == ENoTile::NotReady) { continue; }
        const bool bFull = Why == ENoTile::SheetFull;
        const FString Key = bFull ? FString(TEXT("heatpictures")) : TEXT("heatpicture:") + GetPathNameSafe(Spot.Picture);
        const FString Owner = GetNameSafe(Slot.Actor.Get());
        if (BranchReported.Contains(Key)) { continue; }
        BranchReported.Add(Key);
        if (bFull)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: its warm spots and prints use more than %d pictures; those with the others are not drawn ")
                TEXT("('%s' of '%s' is the first)."), *GetName(), NumTiles, *GetNameSafe(Spot.Picture), *Owner);
        }
        else if (Why == ENoTile::StillNotReady)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: the picture '%s' of a %s of '%s' is not ready after %d captures, so it is not ")
                TEXT("drawn until it is. The texture may have failed to build, be a render target without a size, or never be streamed in ")
                TEXT("at full size (the texture pool is too small for it, or its largest mips are not there: set Never Stream on it)."),
                *GetName(), *Spot.Picture->GetName(), What, *Owner, MaxWaits);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ThermalSensor[material] %s: a %s of '%s' has the shape of a picture and its picture is %s; it is not drawn."),
                *GetName(), What, *Owner, !Spot.Picture ? TEXT("not given") : *FString::Printf(TEXT("'%s', which is %s"), *Spot.Picture->GetName(),
                    Spot.Picture == PictureSheetRT ? TEXT("the picture sheet itself") : TEXT("no plain 2D texture")));
        }
    }
    return bPictures;
}

void UThermalSensor::NoteBranchActorChanged(AActor* Actor)
{
    if (bBranchStatesValid && Actor)
    {
        BranchTouchedActors.Add(TObjectKey<AActor>(Actor));
        // The streaming proxies of a landscape take its value set and its class (ResolveTerrainMID).
        if (const ALandscape* const Main = Cast<ALandscape>(Actor))
        {
            // The sensor's world: a landscape whose level has just gone has none.
            for (TActorIterator<ALandscapeProxy> It(GetWorld()); It; ++It)
            {
                if (It->GetLandscapeActor() == Main) { BranchTouchedActors.Add(TObjectKey<AActor>(*It)); }
            }
        }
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
    TSet<TObjectKey<AActor>> Relabelled;
    return !bBranchRowsDirty && BranchTouchedActors.Num() == 0 && !bBranchUnvisitedStale
        && BranchSettingsHash() == BranchSettingsHashAtResolve
        && (!Labels || (Labels->FindRelabelledSince(BranchRowsLabelGeneration, Relabelled) && Relabelled.Num() == 0))
        && SceneComponentsHash(World) == BranchSceneHash;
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
        // A row takes an object's class alone, never a number: the actors relabelled since (none when only numbers moved).
        TSet<TObjectKey<AActor>> Relabelled;
        if (Labels && Labels->FindRelabelledSince(BranchRowsLabelGeneration, Relabelled))
        {
            for (const TObjectKey<AActor>& Key : Relabelled)
            {
                // One that is gone is found by the check below.
                if (AActor* const Actor = Key.ResolveObjectPtr()) { NoteBranchActorChanged(Actor); }
            }
        }
        else
        {
            MarkBranchRowsDirty(TEXT("every label of the world may have changed"));
        }
        BranchRowsLabelGeneration = Generation;
    }
    // NOTE: a hash of the whole world per capture, not an event: the engine has none for a component registered on an
    // actor already in the world in a game (MarkRenderStateDirtyEvent fires for a component that already has a render
    // state; FStaticLightingSystemInterface::OnPrimitiveComponentRegistered is editor-only; GlobalCreatePhysicsDelegate
    // fires for a component with physics only), nor for SetMaterial, SetStaticMesh or SetVisibility as such. Its cost
    // is one pass over the actors' components that reads, per component, its visibility, its mesh, its own materials
    // and its Nanite switches (ComponentHash; no GetMaterial, which audits every slot of a Nanite mesh per call): the
    // scene_check stage of rs.Thermal.StageTiming. When it moved, the actors whose components changed are found from
    // the same pass (FindBranchChangedActors), and the next resolve walks those alone, however many they are: a level
    // streamed in or out, the landscape's grass built or dropped around a camera (its components are its proxy's).
    // With no states to compare, every actor.
    TArray<TPair<TObjectKey<AActor>, uint64>> PerActor;
    PerActor.Reserve(BranchActorHashes.Num() + 16);
    if (SceneActorHashes(World, &PerActor) == BranchSceneHash || bBranchRowsDirty) { return; }
    if (bBranchStatesValid) { FindBranchChangedActors(PerActor); }
    else { MarkBranchRowsDirty(TEXT("the world's components changed with no states to compare")); }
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
        PushPerActorHeatSourcesToMIDs(BranchHeatTexels);
    }

    // The rows: once, and again only when something told RS of a change.
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchScene);
        NoteBranchSceneChanges(*World);
        FollowBranchMembers();
        UpdateBranchHeatSlots(*World);
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchRows);
        RefreshMaterialClasses();
        ResolveStaleBranchRows(*World);
        UpdateBranchWorldRows(*World);   // the world's rows, shared with its other material-mode sensors
        UpdateShadowMemory(*World);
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
    PostProcessSettings.UserFlags = RS::Thermal::Branch::BranchViewUserFlags(
        VolumeUserFlagsAt(*World, GetComponentLocation()), SavedOverrideUserFlags != 0, SavedUserFlags,
        SavedBlendWeight, Bit);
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
                RenderSunShadowDepthMap(*ThermalSubsys);
                if (URsThermalShadowHistory* const History = ShadowHistory.Get())
                {
                    const USceneCaptureComponent2D* const View = History->Users[0].Get();
                    History->Keep(*ThermalSubsys, View ? *View : *this, SunShadowShowFlags);
                }
            }
            DrainGpuIntoStage(RS::Thermal::EStage::GpuShadow);
        }
    }
    // What the rain does not reach. It is needed at night too, and by a sensor that asks for no shadow of the sun.
    if (URsThermalShadowHistory* const History = RainCover.Get())
    {
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, ShadowDepth);
            const USceneCaptureComponent2D* const View = History->RainUsers[0].Get();
            History->KeepCover(*World->GetSubsystem<UThermalWorldSubsystem>(), View ? *View : *this, SunShadowShowFlags);
        }
        DrainGpuIntoStage(RS::Thermal::EStage::GpuShadow);
    }
    // Rays or boxes for this picture's mirrors. NOTE: the ray tracing scene of a capture hangs on its view state, which is then kept from
    // one picture to the next; the id pass below keeps it too, or the engine would throw it away there.
    const bool bSavedPersist = bAlwaysPersistRenderingState;
    if (Config.bMirrorNeighbours && Config.bMirrorRays && BranchShine.Strength > 0.0f && ReadyMirrorRays())
    {
        bAlwaysPersistRenderingState = true;
        // Every render is a camera cut (RenderCapturePass), which ignores what an earlier one found hidden: do not wait for the card to say it.
        ShowFlags.SetDisableOcclusionQueries(true);
    }
    else { MirrorRays.Reset(); }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, BranchTable);
        EnqueueBranchTableWrite(0.0f, TimingInfo.FrameNumber);   // after the shadow map: it sets the SunShadow_* values the scene line reads
    }
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, CaptureThermal);
        if (MirrorRays) { MirrorRays->Draw(*this, [this] { RenderCapturePass(); }); }
        else { RenderCapturePass(); }
    }
    DrainGpuIntoStage(RS::Thermal::EStage::GpuThermal);

    // ADR-0023's material-type picture: the same render with the scene line's switch on, so each pixel carries its
    // line's MaterialTypeId, then the switch off again for the next capture.
    if (ThermalIdRT && ThermalIdAsyncReadback && WantsMaterialIdPass())
    {
        {
            RS_THERMAL_STAGE_SCOPE(StageClock, IdPass);
            EnqueueBranchTableWrite(1.0f, TimingInfo.FrameNumber);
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

    bAlwaysPersistRenderingState = bSavedPersist;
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

void UThermalSensor::GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const
{
    if (!RS::Thermal::UsesPassInstances(Config.SourceMode))
    {
        Super::GatherReadbackSlots(Out);   // stencil: the base image is the frame
        return;
    }
    if (ThermalDataAsyncReadback && ThermalDataAsyncReadback->IsInitialized())
    {
        Out.Add(FReadbackQueueSlot{ThermalDataAsyncReadback.Get(), TEXT("thermal"), true});
    }
    // The same gate CaptureBranchPass enqueues the id pass under.
    if (ThermalIdRT && ThermalIdAsyncReadback && ThermalIdAsyncReadback->IsInitialized() && WantsMaterialIdPass())
    {
        Out.Add(FReadbackQueueSlot{ThermalIdAsyncReadback.Get(), TEXT("material_type"), false});
    }
}

bool UThermalSensor::DrawsPostProcessMaterialData() const
{
    // Material mode keeps the stencil blendable on the component but strips it for its own passes
    // (CaptureBranchPass) and never reads the base image, so it must not change that sensor's view
    // state: its render path is unchanged by the post-process view-state rule.
    return !RS::Thermal::UsesPassInstances(Config.SourceMode) && Super::DrawsPostProcessMaterialData();
}

bool UThermalSensor::CutsCameraOnEveryRender() const
{
    // Both modes, every render. What the cut restarts is not in either image:
    //  - material mode: the first render is the (eps, T) pass — unlit, no anti-aliasing, no
    //    post-processing (SetThermalPassShowFlags); the id pass that follows is a cut too,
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
    return Config.SourceMode == EThermalSourceMode::Material ? RS::PackedWorld::ESensorKind::ThermalBranch
        : RS::PackedWorld::ESensorKind::ThermalLookup;
}

bool UThermalSensor::EnqueuesBaseReadback() const
{
    // Material mode decodes its own (eps, T) pass; the base stencil image was read back and
    // thrown away every frame. Not reading it back keeps an unread queue from filling.
    return !RS::Thermal::UsesPassInstances(Config.SourceMode);
}

bool UThermalSensor::PollThermalPassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo)
{
    return ThermalDataAsyncReadback && ThermalDataAsyncReadback->PollRawForFrame(Frame, OutFrame, OutTimingInfo) ==
        FSensorAsyncReadback::EFramePollVerdict::Matched;
}

bool UThermalSensor::PollMaterialIdPassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo)
{
    return ThermalIdAsyncReadback && ThermalIdAsyncReadback->PollRawForFrame(Frame, OutFrame, OutTimingInfo) ==
        FSensorAsyncReadback::EFramePollVerdict::Matched;
}

bool UThermalSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    // What the frame was captured with (RecordFrameSettings, PrepareCapture, CapturePasses). A frame with no copy is not
    // exported, as one with no base copy: decoded with the values now, it could take another frame's environment, labels
    // or outputs.
    RS::Thermal::FFrameInput In;
    if (!CapturedFrames.Take(Frame.Frame, In.Settings))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor %s: frame %lld has no capture-time settings and environment; not exported"),
            *GetSensorName(), Frame.Frame);
        return false;   // lost, not exported (RealisticSensors.Thermal.OnWorker.*.NoCopyIsLost)
    }
    // The frame's own source mode: it says which passes were drawn for it.
    const bool bMaterial = RS::Thermal::UsesPassInstances(In.Settings.SourceMode);
    if (!bMaterial && !In.Settings.StencilTable.IsValid())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("ThermalSensor %s: frame %lld has no capture-time stencil table; not exported"), *GetSensorName(), Frame.Frame);
        return false;
    }

    // NOTE: a poll issues render commands, so the polls stay on the game thread; they hand the landed bytes over
    // unconverted, and the worker widens them (ComputeFrame).
    bool bHaveData = false;
    if (IsAsyncReadbackEnabled())
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Poll);
        bHaveData = bMaterial ? PollThermalPassForFrame(Frame.Frame, In.Pixels, In.Timing)
                              : PollAsyncRawFrameForFrame(Frame.Frame, In.Pixels, In.Timing);
    }
    if (bHaveData && !In.Pixels.IsHDR())
    {
        // The converting poll refused such a payload (its size is the other kind's), so the frame counts as one that did
        // not land.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("ThermalSensor %s: frame %lld came back as LDR pixels, which hold no temperature - not delivered"),
            *GetSensorName(), Frame.Frame);
        bHaveData = false;
    }
    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    // ADR-0023: the gated id pass, paired to this frame by the readback rendezvous
    // (the "material_type" slot when it is on — GatherReadbackSlots). A slip would decode one frame's
    // id mask against another frame's temperatures — plausible, and wrong — so it
    // is polled for exactly this frame; when the rendezvous exported the frame
    // without it (missed, timed out, failed) the frame has no mask, never an earlier one's.
    if (bMaterial && Frame.Has(TEXT("material_type")))
    {
        RS_THERMAL_STAGE_SCOPE(StageClock, Poll);
        FSensorTimingInfo IdTiming;
        FSensorReadbackFrame IdPixels;
        if (PollMaterialIdPassForFrame(Frame.Frame, IdPixels, IdTiming) && IdPixels.IsHDR())
        {
            if (IdPixels.Width == In.Pixels.Width && IdPixels.Height == In.Pixels.Height)
            {
                In.IdPixels = MoveTemp(IdPixels);
            }
            else if (!bLoggedIdPassSize)
            {
                // A mask of another size names no pixel of this picture, so it counts as one that did not arrive.
                bLoggedIdPassSize = true;
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("ThermalSensor %s: frame %lld's material-id pass is %dx%d and its thermal pass %dx%d; its material-type ")
                    TEXT("outputs are not written (further such frames are silent)"),
                    *GetSensorName(), Frame.Frame, IdPixels.Width, IdPixels.Height, In.Pixels.Width, In.Pixels.Height);
            }
        }
    }

    // NOTE: the live view (the switch and the target as they are now), read here on the game thread: it decides
    // only whether the computing makes the live view's pixels, never what the images hold.
    In.bVisualize = bEnableVisualizationRT && VisualizationRT;
    In.Memory = FrameMemory;
    OutCompute = [In = MoveTemp(In)]() mutable { return RS::Thermal::ComputeFrame(MoveTemp(In)); };
    return true;
}

// ============================================================================
// Delivery (game thread, a capture later)
// ============================================================================

void UThermalSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    RS_THERMAL_STAGE_SCOPE(StageClock, Metadata);
    DeliveringResult = static_cast<const RS::Thermal::FFrameResult*>(Output.Extension.Get());
    Super::DeliverFrameMetadata(Output, MoveTemp(OutputFiles));
    DeliveringResult = nullptr;
}

void UThermalSensor::OnFrameDelivered(const FSensorFrameOutput& Output)
{
    const RS::Thermal::FFrameResult* Result = static_cast<const RS::Thermal::FFrameResult*>(Output.Extension.Get());
    checkf(Result, TEXT("UThermalSensor: a delivered frame without its result"));
    LastMinTemperature = Result->MinTemperature;
    LastMaxTemperature = Result->MaxTemperature;
    FramesExported++;

    ++StageClock.ExportedFrames;
    for (int32 i = 0; i < static_cast<int32>(RS::Thermal::EStage::Num); ++i)
    {
        const RS::Thermal::EStage Stage = static_cast<RS::Thermal::EStage>(i);
        StageClock.Add(Stage, Result->Stages.Get(Stage));   // the worker's own times (RunsOnFrameWorker), 0 elsewhere
    }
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
    // ADR-0057: this sensor holds the world's vertex movement off (every sensor's picture shows the meshes at rest).
    // The value IN FORCE, taken at the sensor's initialization, not the live Config field: a change on a started sensor
    // acts from its next initialization. Written always, on or off (false while not initialized).
    ThermalObj->SetBoolField(TEXT("world_position_offset_disabled"), bVertexMotionHeld);
    // ADR-0057: how material mode draws its picture: the scene's own materials, with their thermal side switched on.
    // Written in material mode only, so a reader can tell a recording made this way from one made before it (which
    // has no such key); stencil mode's file is unchanged. Test: RealisticSensors.Thermal.SourceMode.ConfigSaysHowItDraws.
    if (Config.SourceMode == EThermalSourceMode::Material)
    {
        ThermalObj->SetStringField(TEXT("thermal_draw"), TEXT("scene_materials"));
        // ADR-0058: each pixel's own colour shifts the sun it takes up. Written always, 0 = off.
        ThermalObj->SetNumberField(TEXT("absorption_detail_strength"), Config.AbsorptionDetailStrength);
        ThermalObj->SetNumberField(TEXT("absorption_detail_limit"), Config.AbsorptionDetailLimit);
        // ADR-0059: shadows fade with the surface's own lag. As the vertex movement above, what is IN FORCE, not the live
        // Config field: without the sun's shadow map, or without room for the past ones, the shadows of the instant are drawn.
        ThermalObj->SetBoolField(TEXT("shadow_memory"),
            CanRememberShadows() && GetWorld() && URsThermalShadowHistory::HasRoomFor(*GetWorld()));
        // ADR-0060: smooth surfaces mirror, at the strength ResolveShine uses. Written always, 0 = off.
        ThermalObj->SetNumberField(TEXT("shine_strength"), ShineInForce());
        // Those mirrors show what stands around them too. Written always.
        ThermalObj->SetBoolField(TEXT("mirror_neighbours"), Config.bMirrorNeighbours);
        // ADR-0067: by rays, or as boxes. Both what was asked for and, as with the shadow memory above, what is in force. Written always.
        ThermalObj->SetBoolField(TEXT("mirror_rays"), Config.bMirrorRays);
        ThermalObj->SetNumberField(TEXT("mirror_rays_per_pixel"), FMath::Clamp(Config.MirrorRaysPerPixel, 1, RS::Thermal::Mirror::MaxRaysPerPixel));
        ThermalObj->SetStringField(TEXT("mirrors_from"), MirrorsFrom());
        // ADR-0066: rain wets what the sensor draws. Written always.
        ThermalObj->SetBoolField(TEXT("wet_surfaces"), Config.bWetSurfaces);
    }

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
    // The frame's own result, never LastMinTemperature / LastMaxTemperature (the last DELIVERED frame's) or the live
    // environment (a later capture's).
    checkf(DeliveringResult, TEXT("UThermalSensor::PopulateFrameMetadata outside a frame's delivery"));
    const RS::Thermal::FFrameResult& Result = *DeliveringResult;
    const FThermalFrameSettings& Captured = Result.Settings;

    Super::PopulateFrameMetadata(TimingInfo, Builder);
    FRSLandscapeGrassControl::AddFrameMetadata(TimingInfo.LandscapeGrass, Builder);   // ADR-0036

    TSharedPtr<FJsonObject> ThermalStats = MakeShared<FJsonObject>();
    ThermalStats->SetNumberField(TEXT("detected_min_temp_c"), Result.MinTemperature);
    ThermalStats->SetNumberField(TEXT("detected_max_temp_c"), Result.MaxTemperature);
    // M3.10.7: the capture-time environment at the sensor's location (the per-actor
    // values vary; this is the frame-level summary), plus the time of day driving it.
    ThermalStats->SetNumberField(TEXT("air_temp_c"), Captured.Env.AirTemperature_C);
    ThermalStats->SetNumberField(TEXT("sky_temp_c"), Captured.Env.SkyTemperature_C);
    // ADR-0030 — how that sky was arrived at, so a frame's metadata is self-describing.
    ThermalStats->SetStringField(TEXT("sky_model"),
        Captured.Env.ClearSkyModel == EClearSkyModel::Fixed ? TEXT("fixed") : TEXT("humidity"));
    ThermalStats->SetNumberField(TEXT("sky_emissivity"), Captured.Env.SkyEmissivity);
    // ADR-0031 — `sky_temp_c` above STAYS the broadband balance sky (the label a reader already
    // has); these are the 8-14 µm sky the reflected term and the background pixel of THIS frame
    // were rendered against. A radiance-closure check (S13) reproduces the image from
    // `sky_inband_c`; reading `sky_temp_c` there is a 24-37 K error that still decodes.
    ThermalStats->SetNumberField(TEXT("sky_inband_c"), Captured.Env.SkyTemperatureInband_C);
    ThermalStats->SetNumberField(TEXT("sky_inband_emissivity"), Captured.Env.SkyInbandEmissivity);
    ThermalStats->SetNumberField(TEXT("cloud_fraction_effective"), Captured.Env.CloudFractionEffective);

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
    // which is exactly what S13's `_closure` predictor does. A mirroring pixel (ADR-0060) has no sky view (NaN):
    // there L = eps·B(T_surf) + (1−eps)·B(debug_reflected_env_temp), which holds at every other pixel too, but for a matt
    // one of emissivity 0.99 or more: it reads T_surf (FThermalRadianceModel::Evaluate). The table is on the wire rather
    // than the two angular coefficients because the integral behind it is not a closed form,
    // and a consumer re-deriving it would be re-implementing the physics rather than reading it.
    {
        TArray<TSharedPtr<FJsonValue>> TiltJson;      // eps_w(β)
        TArray<TSharedPtr<FJsonValue>> TiltCJson;     // the same rows as reflected sky TEMPERATURES
        TiltJson.Reserve(RS::Thermal::TiltTableEntries);
        TiltCJson.Reserve(RS::Thermal::TiltTableEntries);
        for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
        {
            const float Ew = Result.SkyTilt.WindowEmissivity[j];
            TiltJson.Add(MakeShared<FJsonValueNumber>(Ew));
            TiltCJson.Add(MakeShared<FJsonValueNumber>(
                RS::Thermal::SkyTemperatureInbandFromEmissivity(
                    Ew, Captured.Env.AirTemperature_C)));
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
    ThermalStats->SetNumberField(TEXT("t_ground_reflected_c"), Captured.GroundTemperature_C);
    ThermalStats->SetBoolField(TEXT("t_ground_is_landscape"), Captured.bHaveLandscapeLevel);

    // ---- WHAT WAS ACTUALLY DRAWN ------------------------------------------------------
    //
    // Two captures at the same pose, the same hour and the same config can still differ because
    // the grass/foliage residency race dropped or added actors between them.
    // Before this, nothing on disk said so and the difference read as physics.
    // `render_set_count` is how many actor bindings the resolve walk resolved to; `render_set_hash` is
    // an order-independent sum over their NAMES, so it also separates a same-size set that
    // traded one actor for another. Equal hash + equal count ⇒ the same set was drawn.
    //
    // It is an INSTRUMENT, not a fix: nothing here waits for residency or changes it.
    // The hash is written as a string — a uint64 does not survive a JSON double.
    ThermalStats->SetStringField(TEXT("render_set_hash"),
                                 FString::Printf(TEXT("%016llx"), Captured.RenderSetHash));
    ThermalStats->SetNumberField(TEXT("render_set_count"), Captured.RenderSetCount);
    // Render set: how many COMPONENTS drew through the thermal pass. `render_set_count` counts
    // member KEYS, which are per (actor, material type) — every grass HISM on one landscape actor
    // is ONE key — so the key count is blind to partial residency inside a key. This is the number
    // that moves when a grass HISM drops out, and it is folded into the hash as well as reported.
    ThermalStats->SetNumberField(TEXT("render_set_component_count"), Captured.RenderSetComponentCount);
    // ADR-0038 — how many static-mesh ASSETS this world has so far EXCLUDED from a PatternMean
    // because they had no baked sun-exposure table (a packaged build whose bake missed them; each
    // was also logged as an Error). Monotone over the world's life. Anything but 0 means some
    // mesh's sun pattern is not zero-mean about its level: the frame is still written, and this
    // is how the data says so.
    ThermalStats->SetNumberField(TEXT("pattern_mean_unmeasured_meshes"), Captured.PatternMeanUnmeasuredMeshes);
    // How much of this frame is sky. The only tell outside the channels themselves, and
    // the cheap way to notice a framing or drawing regression (a frame that went all-background).
    ThermalStats->SetNumberField(TEXT("background_px"), Result.BackgroundPixels);
    // The hour THIS FRAME was captured at, from the same snapshot air_temp_c / sky_temp_c
    // came from — never the live clock. A stage's diurnal rung polls this field to decide
    // a frame is "at" a setpoint (rung_diurnal.py); read live, a frame captured at 05:00
    // would advertise 14.0 because set_time_of_day landed while its pixels were in flight,
    // and the rung would accept 05:00 pixels as the 14:00 sample.
    ThermalStats->SetNumberField(TEXT("time_of_day_h"), Captured.TimeOfDay_H);
    // What thermal physics advanced by under an outside time owner when THIS frame was
    // captured (snapshot, like the hour). sensor_config.json has only the session-open value.
    // Written always, even with no owner (where it has no effect). NOTE: FString-wrapped — a bare
    // `const TCHAR*` must not meet an overload set that has a bool.
    ThermalStats->SetStringField(TEXT("owner_physics_clock"),
        FString(UThermalWorldSubsystem::OwnerPhysicsClockName(Captured.OwnerPhysicsClock)));
    // ADR-0048 decision 13 (amended 2026-11-12): the detector settings THIS frame's
    // debug_measured_temp got — the snapshot ComputeTemperatureField filled the stack from, taken
    // at capture. thermal_config's ten keys and names, plus the display window, because a stuck
    // dead pixel reads min_display_temp_c (StuckCold) or max_display_temp_c (StuckHot) and both can
    // be changed mid-session. Written on every frame, stage on or off (ADR-0047's reading rule:
    // read each frame as written). sensor_config.json thermal_config is how the session opened.
    {
        TSharedPtr<FJsonObject> DetectorObj = MakeShared<FJsonObject>();
        Captured.Detector.WriteStageKeys(*DetectorObj);
        DetectorObj->SetNumberField(TEXT("min_display_temp_c"), Captured.Detector.MinDisplayTemp_C);
        DetectorObj->SetNumberField(TEXT("max_display_temp_c"), Captured.Detector.MaxDisplayTemp_C);
        ThermalStats->SetObjectField(TEXT("detector"), DetectorObj);
    }
    // RS ADR-0061: the objects in use this picture drew warm, and those with prints. Not written where there is none.
    if (Captured.HeatFromUse.Num() > 0)
    {
        TArray<TSharedPtr<FJsonValue>> Objects;
        for (const FThermalUseRecord& Record : Captured.HeatFromUse)
        {
            TSharedPtr<FJsonObject> Object = MakeShared<FJsonObject>();
            Object->SetStringField(TEXT("actor"), Record.Actor);
            Objects.Add(MakeShared<FJsonValueObject>(Object));
            if (Record.NumPrints > 0)   // RS ADR-0063
            {
                TSharedPtr<FJsonObject> Prints = MakeShared<FJsonObject>();
                Prints->SetNumberField(TEXT("count"), Record.NumPrints);
                Prints->SetNumberField(TEXT("largest_share"), Record.LargestShare);
                Object->SetObjectField(TEXT("prints"), Prints);
            }
            if (Record.NumSpots == 0) { continue; }   // prints alone: it is not in use
            Object->SetBoolField(TEXT("engine"), Record.bEngineOn);
            Object->SetNumberField(TEXT("speed_kmh"), Record.Speed_kmh);
            if (Record.Spots.Num() == 0)   // too many to name: 240 of them took 0.6 ms a frame to write
            {
                Object->SetNumberField(TEXT("spots"), Record.NumSpots);
                Object->SetNumberField(TEXT("largest_rise_c"), Record.Warmest_C);
                continue;
            }
            // One number a spot, not one object: a frame of eight cars spent more time writing them than drawing them. Two
            // spots of one name give the larger, as the picture does.
            TMap<FName, float> Rises;
            for (const FThermalUseReading& Reading : Record.Spots)
            {
                float& Rise_C = Rises.FindOrAdd(Reading.Name, Reading.Rise_C);
                Rise_C = FMath::Max(Rise_C, Reading.Rise_C);
            }
            TSharedPtr<FJsonObject> Spots = MakeShared<FJsonObject>();
            for (const TPair<FName, float>& Rise : Rises) { Spots->SetNumberField(RS::Thermal::Use::WrittenName(Rise.Key), Rise.Value); }
            Object->SetObjectField(TEXT("spots_rise_c"), Spots);
        }
        ThermalStats->SetArrayField(TEXT("heat_from_use"), Objects);
    }
    Builder.AddCustomObject(TEXT("thermal_stats"), ThermalStats);
}
