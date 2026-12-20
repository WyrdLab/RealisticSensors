#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorSink.h"
#include "Control/RsWorldLabels.h"   // FRsInstanceTables
#include "SemanticSegmentationSensor.generated.h"

// ============================================================================
// Instance Info (internal bookkeeping - not a USTRUCT)
//
// Identity is TWO levels, because labeling and grouping are two different
// questions. RS_Seg= tags sit on COMPONENTS (one actor can deliberately carry
// several classes — a forklift is ForkLift + ForkLiftForks + Pallet), while
// "which object is this" is usually an ACTOR question. Collapsing the two is
// what produced a whole-recording corruption: every mesh on an actor was
// stamped with the FIRST labeled mesh's class, so a cylinder resting on wooden
// blocks reported one class for both. A sensor now makes one instance per
// labeled mesh component (each record names that mesh's own class), every mesh an
// actor-level tag labels included. The files a
// consumer reads (instance_map.json schema 2, the raw_instance raster) are
// described in ExternalAssets/docs/README_Segmentation.md.
//
// The two ID spaces are SEPARATE and do not share a counter: every instance_id
// appears in the raster, every actor_id does not. An ID that resolves in the
// map but can never appear in a pixel would be a trap for consumers.
// ============================================================================

/**
 * One interval during which an actor's instance IDs are valid — it is registered with this
 * sensor and the world holds a number for each of its labelled meshes.
 *
 * Usually there is exactly one. An actor untagged and later re-tagged has two, and keeps its
 * actor_id across the gap: actor_name is the join key between TrackedActors and
 * instance_map.json, so minting a second record under the same name would make that join
 * ambiguous with no way for a consumer to notice.
 */
struct FSegActorPeriod
{
    int64 StartFrame = 0;
    int64 EndFrame = -1;      // -1 = still active
    /** Why the period closed (null in the JSON when empty):
     *  - "destroyed"  — the actor left the world (OnActorRemoved).
     *  - "untagged"   — its RS_Seg tag was removed; it may come back (same actor_id).
     *  - "reclassified" — it was retagged to another class while registered; a new period with
     *                   the new class opens at the same frame (same actor_id).
     *  - "unlabeled"  — it was retagged while registered to a value that resolves to NO class
     *                   (an unknown class name, a number outside 0-255): it renders as class 0
     *                   from this frame. It may come back (same actor_id) when a valid tag
     *                   returns. Unlike "untagged", its RS_Seg tag is still there.
     *  - "unresolved" — at a session end the actor no longer resolved, and no destroy
     *                   notification ever reached the sensor (e.g. unloaded with its level);
     *                   end_frame is then only an upper bound.
     *  - empty        — still active; or, with an end_frame, the recording ended (or this
     *                   sensor left it at EndPlay) with the actor still present. */
    FString EndReason;
};

/** Actor-level record: grouping, plus the geometry of the whole object. */
struct FSegActorInfo
{
    uint32 ActorID = 0;
    FString ActorName;
    int64 RegisteredFrame = 0;
    FTransform InitialTransform;
    FVector BoundingBoxExtent = FVector::ZeroVector;   // world AABB half-extent at registration
    FBox BoundingBoxLocal = FBox(ForceInit);           // local (unscaled) box of ALL components
    TArray<uint32> InstanceIDs;                        // the instances this actor owns
    /** The numbers its labelled meshes wore when its current period opened. A rescan that finds them
     *  wearing others (a tag edited, or edited back) closes the period and opens another (LabelsMatchRegistration;
     *  RS ADR-0052). Runtime, never exported. */
    TArray<uint32> WornIDs;

    TArray<FSegActorPeriod> Periods;
    bool bActive = true;
};

/**
 * What a pixel's instance ID resolves to: ONE LABELED COMPONENT (instance_unit "component").
 */
struct FInstanceInfo
{
    uint32 InstanceID = 0;
    uint32 ActorID = 0;
    uint8 ClassID = 0;
    FString ComponentName;
    FString ClassName;
    // The part's class and its owner's (RS ADR-0052), as the world's record of the mesh said at registration: the
    // part's own tag's class (its actor's when it has none), and the actor's tag's class (none: bOwnerTagged false).
    uint8 PartClassID = 0;
    FString PartClassName;
    bool bOwnerTagged = false;
    uint8 OwnerClassID = 0;
    FString OwnerClassName;
    int64 RegisteredFrame = 0;
    FBox BoundingBoxLocal = FBox(ForceInit);  // the COMPONENT's own local box
    FTransform RelativeTransform;             // component relative to its actor, at registration
};

/**
 * The lookup tables that turn one class-pass frame's raw stencils into its images, as they were when
 * the frame was CAPTURED (USemanticSegmentationSensor::RecordFrameSettings). The frame is exported ticks
 * later, after its readback lands; a tracked actor released or registered in between changes the live
 * tables, and decoding with those gave the frame the later meanings (a released actor's pixels read as
 * a raw class with no instance). Test: RealisticSensors.Segmentation.FrameTables.*.
 * 1,280 bytes and a pointer, built once at capture, then moved with the frame to its gather and its computing.
 */
struct FSegFrameTables
{
    /** The class each raw stencil value denotes (the world's tables, USensorWorldSubsystem::GetLabelTables). */
    uint8 ClassOfStencil[256] = {};
    /** The palette colour of each CLASS id (USemanticSegmentationSensor's ClassColorLUT). */
    FColor ClassColor[256];
    /** A frame drawn with instances (FSegFrameSettings::InstanceDraws above 0): the world's instance tables of its
     *  capture (USensorWorldSubsystem::GetInstanceTables, RS ADR-0052), a block never written again, so a frame in
     *  flight when the labels change decodes with its own. Null for a frame drawn at rest. */
    TSharedPtr<const FRsInstanceTables> InstanceTables;
};

/**
 * What one segmentation frame's export reads of the sensor's settings, besides its tables and the base's
 * FCameraFrameSettings (record identity, sink list, raster, metadata switch), as they were when the frame
 * was CAPTURED: a setting changed while the frame is in flight applies from the frame captured after it
 * (testbed perf 3d, decision 3). Plain values. Test: RealisticSensors.Segmentation.CaptureTimeSettings.*.
 */
struct FSegFrameSettings
{
    /** USemanticSegmentationSensor::Outputs: which images the frame writes, under which channel and format. */
    TArray<FSemanticOutputConfig> Outputs;
    /** Config.bEnableInstanceOutput. */
    bool bEnableInstanceOutput = false;
    /** The stencil draws of the frame (RS ADR-0052): 0, the class read at rest through FSegFrameTables::ClassOfStencil
     *  (no loan, no instance image from the draws: a class-only capture, a capture with the live instance switch off,
     *  a sensor that is not one of the world's instance readers); 1, the stencils lent the low
     *  byte of each mesh's instance number for the class render; 2, also the high byte for a second render (the
     *  "instance" readback, a required part of the frame). With 1 or 2 the class is looked up from the number. */
    int32 InstanceDraws = 0;
    /** The frame's two draws are checked against each other at the join (RS ADR-0052 decision 15): InstanceDraws is 2
     *  AND the stencil material DRAWN (the one applied at the start) carries the token's marker
     *  (USemanticSegmentationSensor::StencilMaterialWritesDepthToken) AND its compiled shaders read only depth and
     *  stencil (StencilMaterialShaders: not its debug view, which writes no token). False for every other frame, which
     *  is joined as before. */
    bool bDrawsChecked = false;
};

/** What the drawn stencil material's compiled shaders on this platform tell (USemanticSegmentationSensor::
 *  StencilMaterialShaders; RS ADR-0052 decision 15). */
enum class ESegStencilShaders : uint8
{
    /** No game-thread shader map yet (under -nullrhi, or a compile pending or failed): what it writes cannot be told. */
    NotCompiled,
    /** It reads nothing but depth and stencil (USemanticSegmentationSensor::ReadsOnlyDepthAndStencil). */
    ReadsOnlyDepthAndStencil,
    /** It reads more, as the shipped material's debug view (bEnableSceneView) reads the scene's colour. */
    ReadsMore,
};

/** One captured segmentation frame, as USemanticSegmentationSensor keeps it from its capture
 *  (RecordFrameSettings) to its export: its tables and its settings, one store entry. */
struct FSegCapturedFrame
{
    FSegFrameTables Tables;
    FSegFrameSettings Settings;
};

// ============================================================================
// Semantic Segmentation Config
// ============================================================================

/** A segmentation sensor's labeling and instance settings: the stencil material, the
 *  class palette, how actors are labeled from RS_Seg tags, and whether instance output is made
 *  (by stencil draws, RS ADR-0052). */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FSemanticSegConfig
{
    GENERATED_BODY()

    /**
     * Post-process material that reads CustomStencil and outputs value/255.
     * Defaults to plugin's MI_SemanticStencil. Override for custom behavior.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    TObjectPtr<UMaterialInterface> StencilMaterial;

    /**
     * The data asset (class list: IDs, names, colours) this sensor asks for. Empty (the default) means its world's,
     * USensorWorldSubsystem::LabelPalette (RS ADR-0051 decision 2); a world has one, so a set value that is not the
     * world's asset refuses the sensor's start, and one equal to it is accepted.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    TObjectPtr<USemanticPaletteAsset> PaletteAsset;

    /**
     * The label tag prefix this sensor asks for. Empty (the default) means its world's,
     * USensorWorldSubsystem::LabelTagPrefix ("RS_Seg=" unless set; RS ADR-0051 decision 2). A set value whose key is
     * not the world's refuses the sensor's start. Read through FSensorExportUtils::ParseRsTag: either '=' or ':'
     * separates key from value, the key is case-insensitive, and the trailing separator is optional.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FString AutoLabelTagPrefix;

    /**
     * Enable instance segmentation output: one instance per labelled mesh, numbered by the world, drawn by stencil draws
     * (RS ADR-0052; 65,279 instances per world). Inside this sensor's capture the world lends each labelled mesh's
     * instance number to its stencil: one draw while the world's numbers fit a byte, a second draw (the high byte) once
     * they do not. Read at the start: a sensor started with it off writes no instance picture until started again.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bEnableInstanceOutput = false;

    /**
     * Auto-tag Movable instance actors with RS_Track for per-frame transform export.
     * Static actors are skipped (their initial_transform in instance_map.json suffices).
     * Only applies when bEnableInstanceOutput is true.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite,
        meta = (EditCondition = "bEnableInstanceOutput"))
    bool bAutoTrackInstances = true;
};

/**
 * USemanticSegmentationSensor
 *
 * Camera sensor that outputs per-pixel semantic class labels using
 * Unreal's Custom Stencil buffer.
 *
 * PIPELINE:
 *   The world writes each labelled mesh's CustomDepthStencilValue (0-255) into the stencil buffer (RS ADR-0051).
 *   A post-process material reads CustomStencil and outputs stencilValue/255 to
 *   Emissive Color. The sensor captures via SCS_FinalColorHDR into RGBA16f,
 *   preserving exact float values without gamma corruption.
 *   C++ extracts class IDs via round(R * 255).
 *
 * INSTANCE SEGMENTATION (opt-in, Config.bEnableInstanceOutput), by stencil draws (RS ADR-0052):
 *     One instance per labelled mesh. Inside the capture the world lends each labelled mesh's instance number to its
 *     stencil: the low byte for the class render, and in a world with numbers above 255 the high byte for a second
 *     render; then it puts the resting values back. The class picture is looked up from the number (the world's
 *     instance tables, frozen with the frame); the instance image is (class, high, low). Limit: 65,279 instances per
 *     world.
 *
 * SETUP:
 *   1. Project Settings > Rendering > Custom Depth-Stencil Pass = "Enabled with Stencil"
 *   2. Label actors with tags of the world's label prefix (default "RS_Seg=ClassName", on the actor or a mesh):
 *      the world labels every mesh from its tags while a sensor that reads labels lives (RS ADR-0051). A stencil
 *      typed by hand is no label.
 *   3. Assign a Post-Process Material or let the sensor auto-load from:
 *      /RealisticSensors/Materials/MI_SemanticStencil
 *   4. The classes are the world's data asset (USensorWorldSubsystem::SetLabelDefinition, the project's
 *      settings or a launch; DA_SEG_CARLA in plugin Content by default). A sensor's PaletteAsset is empty or the
 *      world's: another one refuses its start.
 *   5. (Optional) Set Config.bEnableInstanceOutput = true and add an
 *      InstanceID output config for per-mesh instance masks.
 *
 * FRAME WORKER (perf 3d step 5): the per-pixel work runs off the game thread. The rendezvous's export of a frame
 * GATHERS it on the game thread (GatherFrame: the class pass polled raw, the second draw polled for a frame drawn
 * twice, the frame's capture-time tables and settings taken out of their store), a pool thread COMPUTES its images
 * (ComputeFrame: class-id resolve or lookup, colorize, instance image, packing), and the game thread DELIVERS them
 * one capture later (UCameraSensorBase::ComputesFramesOnWorker). Every write of instance_map.json first delivers what the worker
 * holds, so the map comes out between the same frames as before.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USemanticSegmentationSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    USemanticSegmentationSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::SemanticCamera; }
    /** The frame's draws (RS ADR-0052): with instances, the world's stencil loan around them, its second render
     *  included. NOTE: the second render belongs HERE, not after Super::PerformCapture: every pass of a frame must be
     *  enqueued before the base drains and polls, or a synchronous capture would poll the second queue one frame early.
     *  @param CaptureTimingInfo  The capture's timing record. */
    virtual void CapturePasses(const FSensorTimingInfo& CaptureTimingInfo) override;

    /** Sets CaptureSource to SCS_FinalColorHDR (exact stencil values, no gamma). */
    virtual void ApplyRecommendedDefaults() override;

    // ========================================================================
    // ISensorInterface — Lifecycle / Rescan
    // ========================================================================

    virtual void Rescan() override;
    virtual void RescanActor(AActor* Actor) override;
    virtual void OnActorRemoved(AActor* Actor) override;

    //~ ========================================================================
    //~ Configuration
    //~ ========================================================================

    // FIXME: a sensor started with instances off and switched on never asks the world for its numbers: whether it is
    // one of the world's instance readers is decided at its start and nowhere else, a rescan included
    // (bInstancesAtStart). It has no second render target either: it draws at rest, its class picture right, and writes
    // no instance image until it is started again (RS ADR-0052). The proper version: what a switch needs is asked for
    // when it is set.
    /** The labeling and instance settings (FSemanticSegConfig). Read at InitializeSensor: the stencil material, the
     *  asset and prefix it asks for (judged against its world's, RS ADR-0051), the second render target. The colours
     *  and class names are the world's data asset's, which does not change while a sensor that reads labels is alive.
     *  Every capture: bEnableInstanceOutput; a frame is exported with the switch, and its draws, as they were at its
     *  capture (FSegFrameSettings). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FSemanticSegConfig Config;

    /** Get visualization color for a class ID.
     *  @param ClassID  The class ID, 0..255.
     *  @return The palette's color for that class as of the sensor's last initialization (before
     *          the first one, the default palette's, not the assigned palette's), opaque; black when
     *          the palette has no such class or no palette is assigned. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Semantic")
    FColor GetClassColor(uint8 ClassID) const;

    // ========================================================================
    // Auto-Labeling
    // ========================================================================

    /**
     * Ask the world to label every mesh from its tags again, with its data asset and tag prefix (RS ADR-0051: the
     * world is the one writer, USensorWorldSubsystem). Honoured while this sensor is started (a label reader); a
     * sensor that is not changes nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Semantic")
    void AutoLabelActorsFromTags();

    /** Does Actor, or one of its mesh components, carry a tag of the key TagPrefix (its world's label tag prefix,
     *  trimmed: FSensorExportUtils::ParseRsTag's key rule)? False for
     *  an empty prefix. The gate RescanActor labels by; static so a caller that has no sensor —
     *  the actor-name audit's "exported" scope (FRsNameRegistry::MightWrite) — asks the same
     *  question instead of deriving it again.
     *  @param Actor      The actor; null gives false.
     *  @param TagPrefix  The key, with or without one trailing '=' or ':'.
     *  @return true when one of Actor's tags, or a ComponentTags entry of one of its mesh
     *          components, is the key followed by '=' or ':' (compared ignoring case, the tag
     *          trimmed; the value may be empty); false for a null Actor, and for a TagPrefix that
     *          is empty or only a separator. */
    static bool ActorCarriesLabelTag(const AActor* Actor, const FString& TagPrefix);

    /** A mesh this sensor registers an instance for: its world labels it with a class above 0 (RS ADR-0051: labels
     *  come only from tags; a stencil typed by hand is none).
     *  @param Mesh  The mesh component; null gives false.
     *  @return true when the world's record of the mesh holds a class above 0 (LabelClassOf). */
    static bool IsLabeledMesh(const UMeshComponent* Mesh);

    /** Turn off, for both renders of a capture (CapturePasses), the lighting work neither image
     *  reads -- applied only when the stencil material reads nothing else
     *  (ReadsOnlyDepthAndStencil). The class image is then the stencil material's output, a
     *  function of the custom stencil, the custom depth and the scene depth only; the instance
     *  image is an unlit material's. So lighting,
     *  shadows, every global-illumination, reflection and ambient-occlusion method (Lumen
     *  included, through the post-process settings too), fog, atmosphere, clouds and sky light go
     *  off. Left as they are: post-processing and the post-process material (the class image IS
     *  that material's output), translucency (a translucent material that writes velocity writes
     *  scene depth too: VelocityRendering.cpp, FTranslucentVelocityMeshProcessor) and everything
     *  that decides which primitives draw. Only turns things off: a flag already off stays off.
     *  @param Flags     The capture's show flags, changed in place.
     *  @param Settings  The capture's post-process settings: the global-illumination and
     *                   reflection methods are overridden to None. */
    static void ApplyLightingOffCaptureState(FEngineShowFlags& Flags, FPostProcessSettings& Settings);

    /** Whether a post-process material, as compiled for this platform, reads no scene texture
     *  but the custom stencil, the custom depth and the scene depth. The shipped
     *  M_SemanticStencil does with its static switch "Allow non-labeled world to be colored" at
     *  its default (off); with the switch on it also reads PPI_PostProcessInput0, the lit scene
     *  colour, for visual checking, and a user's StencilMaterial may read anything. The compiled
     *  shader map knows which (FMaterialShaderMap::UsesSceneTexture: a static switch's unused
     *  branch is not compiled), at run time and in a packaged build alike.
     *  @param Material  The material; null gives false.
     *  @return true when its game-thread shader map exists and reads only those three scene
     *          textures and no user scene texture; false otherwise (no shader map yet included). */
    static bool ReadsOnlyDepthAndStencil(const UMaterialInterface* Material);

    // ========================================================================
    // Instance Segmentation
    // ========================================================================

    /**
     * Discover all labeled actors (a tag gives a mesh a class, RS ADR-0051) and read the world's instance numbers
     * (USensorWorldSubsystem::NumberInstances, which keeps them in its own records). Rebuilds the instance
     * map from scratch each call.
     * Called automatically at init when bEnableInstanceOutput is true. A sensor that is not started changes nothing:
     * it is no label reader, and would write an instance map outside any start.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Semantic")
    void AssignInstanceIDs();

    /**
     * Register a dynamically spawned actor for instance segmentation.
     * If the actor has an RS_Seg= tag, auto-labels it (sets stencil).
     * Assigns instance IDs (the world's numbers), and re-exports instance_map.json.
     * No-op if the actor is already registered or has no labeled meshes.
     * @param Actor  The actor to register; nullptr, or a call on a sensor that is not started or that was started
     *               with instance output off (it reads no instances), does nothing. The live switch does not matter.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Semantic")
    void RegisterInstanceActor(AActor* Actor);

    /** Get the current instance map (instanceID -> info).
     *  @return The sensor's own map, by reference: rebuilt by AssignInstanceIDs, added to by a
     *          registration, pruned at a session start (RebaseRecordsToSession drops the records
     *          of actors gone, inactive or left with no instance, and a live actor's instance
     *          whose mesh component is gone) and emptied at teardown. */
    const TMap<uint32, FInstanceInfo>& GetInstanceMap() const { return InstanceMap; }

    /** Test seam: compute Frame as its frame worker does (ComputeFrame), from ClassPass (the class pass's bytes as
     *  they land) and the tables and settings Frame's capture recorded (taken out of their store, as the gather takes
     *  them), at Timing's raster (its camera's; the sensor's for a timing no capture stamped), the live view off and
     *  no second picture: what a gather of a frame drawn at rest or drawn once hands over. Never called by RS itself.
     *  @param Frame      The frame; its capture recorded the copies (RecordFrameSettingsForTest).
     *  @param Timing     The frame's timing.
     *  @param ClassPass  The class pass's landed bytes (an HDR frame).
     *  @param Out        Receives the computed output, for DeliverCapturedFrameForTest.
     *  @return false (an Error logged, Out untouched) when no capture recorded Frame's tables and settings. */
    bool ComputeCapturedFrameForTest(int64 Frame, const FSensorTimingInfo& Timing, FSensorReadbackFrame&& ClassPass,
                                     FCameraFrameOutput& Out);

    /** The live actors this sensor has registered and whose record is active — the actors
     *  instance_map.json names by `actor_name` right now — appended to OutActors; none when the
     *  sensor is not initialized. Read-only.
     *  @param OutActors  Receives the actors, appended after what it holds, in no set order (the
     *                    sensor's actor-to-record map's order). */
    void GetRegisteredActors(TArray<AActor*>& OutActors) const;

    /** The live actors this sensor holds a record of now, open or closed (untagged, unlabelled; a destroyed actor's is
     *  no longer its actor's): the actors a retag reopens under the ids this sensor holds (RS ADR-0051,
     *  USensorWorldSubsystem::RebaseInstanceNumbers). Read-only.
     *  @param OutActors  Receives the actors, appended after what it holds, in no set order. */
    void GetRecordedActors(TArray<AActor*>& OutActors) const;

    /** The world numbered its instances again at a quiet session start (USensorWorldSubsystem::
     *  NumberInstancesAgainAtSessionStart, RS ADR-0052 decision 12): this sensor builds its records from the new numbers,
     *  as after a full rescan (AssignInstanceIDs). Nothing for a sensor not started, or started with instance output
     *  off. A sensor the starting session does not take in (its records closed, its folder still its last session's)
     *  writes its map again at its next capture, with one Warning (bMapOwedAfterRenumbering). */
    void RebuildInstanceRecords();

    /** Are this sensor's instance records open: written into instance_map.json as they change? From its start and a
     *  session's start to that session's end; a sensor driven outside any session (Manual) keeps them open until its
     *  shutdown. Read-only.
     *  @return true while started with its records open. */
    bool AreInstanceRecordsOpen() const { return bIsInitialized && bSessionRecordsOpen; }

    // ========================================================================
    // Output Configuration
    // ========================================================================

    /** Unified output configurations for semantic data. A frame is written with the Outputs in force when
     *  it was CAPTURED (FSegFrameSettings): a change applies from the next capture. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FSemanticOutputConfig> Outputs;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    /** Frames this sensor exported (the class pass's readback landed and its outputs were handed to
     *  the sinks) since InitializeSensor; not reset by a session start. Counted when a frame is delivered,
     *  one capture after its gather (OnFrameDelivered). Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual void OnRenderTargetCreated() override;
    virtual ETextureRenderTargetFormat GetRenderTargetFormat() const override;

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;

    // Palette colour per CLASS id (0-255), live; a frame is coloured from its capture-time copy
    // (FSegFrameTables::ClassColor).
    FColor ClassColorLUT[256];

    /** The rendezvous keeps every readback queue below FSensorAsyncReadback::MaxPendingRequests, so a
     *  frame still in flight is one of that many latest captures; twice that leaves room for frames
     *  that were dropped and never exported. */
    static constexpr int32 MaxCapturedFrames = 2 * FSensorAsyncReadback::MaxPendingRequests;

    /** Each frame captured and not yet exported, with its tables and settings (CaptureFrame), oldest
     *  first. A frame dropped before export leaves its entry until it is the oldest of more than
     *  MaxCapturedFrames. */
    TCapturedFrameStore<FSegCapturedFrame> CapturedFrames{MaxCapturedFrames};

    // Instance segmentation state
    TMap<uint32, FInstanceInfo> InstanceMap;
    TMap<uint32, FSegActorInfo> ActorMap;
    /** Weak keys: an actor that stops resolving without a destroy notification must read
     *  as gone, never as a live record under a dangling pointer (or a reused address). */
    TMap<TWeakObjectPtr<AActor>, uint32, FDefaultSetAllocator,
         TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<AActor>, uint32>> ActorToActorID;

    // The second stencil draw (RS ADR-0052)
    /** Instance output on at the start only: the RGBA16f render target the
     *  second draw (the high byte of each instance number) renders into, ImageWidth x ImageHeight, with the class
     *  render's state. Made at InitializeSensor for every such sensor, used only in a world that draws twice; released
     *  at shutdown; null otherwise. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> InstanceRT;

    /** The stencil material the renders draw with: Config.StencilMaterial as ApplyStencilMaterial applied it at the
     *  start (null when none was). Config.StencilMaterial written later, without a restart, is not drawn; the two-draw
     *  check asks this one (RS ADR-0052 decision 15). */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> AppliedStencilMaterial;

    /** InstanceRT's readback queue: the "instance" slot, a REQUIRED part of a frame drawn twice (the owner's answer
     *  to the stage 2 design, question 4), listed while the world draws twice for this sensor. */
    TUniquePtr<FSensorAsyncReadback> InstanceAsyncReadback;

    bool bInstanceOutputWarningLogged = false;

    /** Segmentation frames are computed on the frame worker. */
    virtual bool ComputesFramesOnWorker() const override { return true; }

    /** Gather one decided frame on the game thread, inside its export: poll the class pass raw; take the frame's
     *  capture-time tables and settings out of CapturedFrames (a frame with none is refused, an Error logged); when
     *  the frame was drawn twice, poll its second picture (a required part: the rendezvous decided the frame only with
     *  it landed; a frame without it is refused, an Error logged: half a number names another mesh); note whether the
     *  live view needs the colorized image; and hand back ComputeFrame over all of it, by value. */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute) override;

    /** A delivered frame is counted (FramesExported), after its images and its metadata went out; a frame whose two draws
     *  were checked (its timing's InstanceMismatchPixels 0 or more) is added to the session's mismatch account, and the
     *  first one with a pixel the draws disagree on is named in one Warning per session (RS ADR-0052 decision 15). */
    virtual void OnFrameDelivered(const FCameraFrameOutput& Output) override;

    /** The base's session_stats; when the session delivered at least one frame whose two draws were checked, also
     *  `instance_mismatch_pixels` (the pixels such frames wrote unlabelled) and `instance_mismatch_frames` (the frames
     *  with any). Nothing more otherwise (RS ADR-0052 decision 15: no key where no frame was checked).
     *  Test: RealisticSensors.Segmentation.Lookup.SessionStatsTotalTheMismatches. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson(bool bFinal) const override;
    /** The mismatch account and its Warnings start again with the base's session account. */
    virtual void OnSessionStatsReset() override;

    /** Does the stencil material DRAWN (AppliedStencilMaterial: applied at the start, not Config.StencilMaterial,
     *  which can be written later without a restart) carry the two-draw depth token's marker: does it answer the scalar
     *  parameter `DepthTokenScale` with a value above 0 (RS ADR-0052 decision 15)? Asked once per material object and
     *  kept with it (DepthTokenAskedOf). A runtime material query, so it holds in a packaged build.
     *  Test: RealisticSensors.Segmentation.Lookup.MaterialAskedIsTheOneDrawn.
     *  @return true when the drawn material carries the marker; false for none drawn or one without it. */
    bool StencilMaterialWritesDepthToken();

    /** What the DRAWN stencil material's compiled shaders on this platform tell, asked now (a shader map can arrive
     *  later): none yet, reads only depth and stencil (ReadsOnlyDepthAndStencil), or reads more (its debug view). A
     *  frame drawn twice is checked only on ReadsOnlyDepthAndStencil (RS ADR-0052 decision 15).
     *  NOTE: virtual for the tests alone: under -nullrhi no material has a shader map, so a test sensor says it.
     *  @return The answer for AppliedStencilMaterial; NotCompiled when none is applied. */
    virtual ESegStencilShaders StencilMaterialShaders() const;

    /** The frame's second-draw readback for exactly Frame, unconverted (FSensorAsyncReadback::PollRawForFrame).
     *  NOTE: virtual for the tests alone, as the base's raw poll (under -nullrhi a test sensor makes the landed
     *  bytes up). Test: RealisticSensors.Segmentation.OnWorker.*.
     *  @param Frame          The frame sought.
     *  @param OutFrame       On a match, the second draw's bytes, format and raster.
     *  @param OutTimingInfo  On a match, its timing.
     *  @return true when it landed and was handed over; false otherwise (no instance queue included). */
    virtual bool PollInstancePassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo);

    /** Fill Out from the live state: ClassOfStencil copied from the world's tables
     *  (USensorWorldSubsystem::GetLabelTables, RS ADR-0051; every value itself outside a game world), ClassColor from
     *  ClassColorLUT.
     *  @param Out  The tables to fill; every entry is written. */
    void BuildFrameTables(FSegFrameTables& Out) const;

    /** Record Frame's tables (BuildFrameTables) and settings (Outputs, Config's instance switch, the draws) as they
     *  are now in CapturedFrames, replacing an earlier capture of the same frame number, and drop the
     *  oldest entry beyond MaxCapturedFrames. RecordFrameSettings calls it for every capture.
     *  @param Frame  The captured frame's number (FSensorTimingInfo::FrameNumber), the key its export
     *                looks the entry up by. */
    void CaptureFrame(int64 Frame);

    /** This frame's tables and settings, after the base's settings, before its passes render (CaptureFrame).
     *  @param Frame  The frame about to render; its number keys the entry. */
    virtual void RecordFrameSettings(int64 Frame) override;
    /** A frame dropped by the session's backlog policy: its tables and settings copy goes with the base's. */
    virtual void ReleaseFrameSettings(int64 Frame) override;

    /** The class pass is the frame; with instances in a world that draws twice, the second draw is its "instance"
     *  part, required for a frame drawn twice and no part of one drawn once (MakeSecondDrawSlot). */
    virtual void GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const override;

    /** Is this sensor one of its world's instance readers, in a world that draws twice (RS ADR-0052)? Its frames
     *  captured with instances on then record two draws (FrameDrawsTwice). NOTE: while the sensor lives it goes back
     *  only at a quiet session start, when the world numbers again and no instance reader holds a frame in flight
     *  (USensorWorldSubsystem::NumberInstancesAgainAtSessionStart), so no frame drawn twice waits for a slot no longer
     *  listed; and it does not follow the live instance switch (a frame drawn twice may still be in flight after it
     *  goes off).
     *  @return true when the second-draw slot is listed. */
    bool DrawsTwiceNow() const;

    /** Was Frame drawn twice, as its capture recorded it (FSegFrameSettings::InstanceDraws)?
     *  @param Frame  A frame still held in CapturedFrames (one not yet gathered).
     *  @return true when its entry says two draws; false for one drawn once or at rest, and for one not held. */
    bool FrameDrawsTwice(int64 Frame) const;

    /** The "instance" slot over Queue (the real second-draw queue, or a test's fake): required, and part only of a
     *  frame drawn twice (FrameDrawsTwice), so frames in flight when the world switches from one draw to two export
     *  whole and are not counted as missing it (RS ADR-0052).
     *  @param Queue  The second draw's readback queue.
     *  @return The slot. */
    FCameraReadbackSlot MakeSecondDrawSlot(IReadbackRendezvousQueue* Queue) const;

    virtual void OnRecordingSessionStarted() override;
    virtual void OnRecordingSessionEnded() override;
    /** True: the class image is a per-pixel function of what is drawn (the definition says why,
     *  and what the cut means for a second draw). */
    virtual bool CutsCameraOnEveryRender() const override;
    /** Labels: its label and instance pictures leave packed objects unlabelled. */
    virtual RS::PackedWorld::ESensorKind GetPackedWorldKind() const override { return RS::PackedWorld::ESensorKind::Labels; }
    virtual void FlushDeferredMetadata() override;

private:
    /** Automation fence for the sink seam (RealisticSensors.Sink.RefusingSinkIsNotAFileFailure): the test drives
     *  ExportInstanceMap and reads its retry state. A friend is the narrower change than a test-only accessor per
     *  member. */
    friend class FRSSinkRefusingSinkNotAFileFailureTest;
    /** Read the stencil tables to assert what a frame would decode. */
    friend class FRSSegRescanKeepsInstanceNumberTest;
    friend class FRSSegTickFlushFollowsOwnerTest;
    friend class FRSSegUntagRetagRescanTest;
    friend class FRSSegRetagActiveToNewClassTest;
    friend class FRSSegInvalidRetagUnlabeledTest;
    /** Pin the per-pixel class resolve (RealisticSensors.Segmentation.PixelResolve.*): seed the remap
     *  tables and the colour LUT, then gather and compute a frame. */
    friend class FRSSegPixelResolveEveryStencilTest;
    /** Compute a frame from an input the test builds: the passes read in place against the old computation
     *  (RealisticSensors.Segmentation.InPlace.*). */
    friend struct FRSSegInPlaceTestAccess;
    /** Read and change the live tables around frames on the worker (RealisticSensors.Segmentation.OnWorker.*). */
    friend class FRSSegOnWorkerSameImagesTest;
    friend class FRSSegOnWorkerTablesAfterGatherTest;
    friend class FRSSegOnWorkerReleaseBetweenFramesTest;
    /** Read the live tables and change the colour table while a frame is in flight
     *  (RealisticSensors.Segmentation.FrameTables.*). */
    friend class FRSSegFrameTablesReleaseInFlightTest;
    friend class FRSSegFrameTablesSpawnInFlightTest;
    /** Read ActorMap to compare the ids two spawn orders get (RealisticSensors.ActorOrder.SegIdsIgnoreSpawnOrder). */
    friend class FRSActorOrderSegIdsTest;
    /** Read ActorMap to compare two sensors' numbers of one actor (RealisticSensors.Labels.Numbers.*). */
    friend class FRSLabelsSecondSensorReadsIdsTest;
    friend class FRSLabelsSameActorIdsTest;
    friend class FRSLabelsTwoSessionStartsOneIdTest;
    friend class FRSLabelsRecordsPartRetagTest;
    friend class FRSLabelsRecordsPartEditedBackTest;
    /** Build a frame's tables to read what a class picture decodes (RealisticSensors.Labels.*). */
    friend class FRSLabelsPrivateFollowsClassTest;
    friend class FRSLabelTablesPrivateReadsClassTest;
    friend class FRSLabelsManualFollowsLateSpawnTest;
    friend class FRSLabelsManualFollowsRetagTest;
    friend class FRSLabelsManualToldOfDestroyTest;
    /** Read InstanceRT and the readback queues' sizes after a resize (testbed 2.1c C3). */
    friend class FRSSessionFixedConfigureRefusedTest;
    friend class FRSSessionFixedBetweenSessionsTest;
    friend class FRSSessionFixedManualInPlaceTest;
    friend class FRSSessionFixedOutOfRangeTest;

    // Per-actor rescan helpers
    /** Ask the world to label the actor from its tags (USensorWorldSubsystem::RequestRelabelActor), then read what it
     *  labelled. True if a tag labels any mesh. */
    bool AutoLabelActor(AActor* Actor);

    /**
     * The single registration path: build the actor record and one instance record per
     * labeled component (the world's numbers), and register for pose tracking. Both the init sweep and the per-actor spawn path go
     * through here so their rules cannot drift apart — a divergence between two copies of
     * the labeling rule is exactly how component-tagged actors silently lost their labels
     * on the spawn path (commit a4a2d13).
     *
     * Returns false when the actor has no labeled mesh. Does not check for prior
     * registration; callers do.
     */
    bool RegisterActorInstances(AActor* Actor, int64 RegisteredFrame);

    /** The name Actor is registered under in the instance map (FSegActorInfo::ActorName): recorded as
     *  written (FRsNameRegistry::NameForWriting) while the map's records are open — the map can reach
     *  a file — else a lookup. The file carries the value stored here (ExportInstanceMap). */
    FString RegisteredName(const AActor* Actor) const;

    /**
     * Close an actor's open period and mark it inactive — WITHOUT deleting its records.
     *
     * Deleting was the original behaviour and it was wrong: frames already exported still
     * reference that actor's instance IDs, so removing the records leaves a raster whose IDs
     * resolve to nothing, which is indistinguishable from a corrupt capture. It never fired
     * in practice only because nothing was destroyed mid-recording.
     */
    void CloseActorPeriod(AActor* Actor, const TCHAR* EndReason);

    /** Re-open a previously-closed actor, reusing its actor_id and matching instance IDs. */
    bool ReactivateActorInstances(AActor* Actor, int64 Frame);

    /** After AutoLabelActor: do the actor's labels still match what it is registered as (each labelled mesh wears the
     *  number it wore when the period opened, and the record of that number says what the mesh is now)? */
    bool LabelsMatchRegistration(AActor* Actor) const;

    /**
     * At a session start: restate the records in the new session's frame numbering (live
     * actors open at its first frame, geometry re-read) and drop every record closed in the
     * previous session or whose actor / component no longer resolves.
     */
    void RebaseRecordsToSession();

    /** Close every open period at the current recording frame (end_reason empty = ran to
     *  completion); an actor that no longer resolves closes as "unresolved". */
    void CloseSessionRecords();

    /** A lifecycle event changed the records: write the map at the next flush. No-op
     *  between a session end and the next start. */
    void MarkInstanceMapDirty();

    /** Emit PendingMap (a synchronous sidecar record). False (Error logged, kept for retry)
     *  when the FILE sink refused it; otherwise done, and *bOutWroteFile says whether the
     *  file sink wrote it (false when "files" is not in the resolved list). */
    bool TryWritePendingMap(bool* bOutWroteFile = nullptr);

    /** "instance_map.json in <folder>" — how the map is named in log lines. */
    static FString DescribeMap(const FSensorOutputRecord& MapRecord);

    /** instance_map.json is written at the next FlushDeferredMetadata. */
    bool bInstanceMapDirty = false;

    /** False between OnRecordingSessionEnded and the next start: the closed session's
     *  folder is final, so events update the records in memory only. */
    bool bSessionRecordsOpen = true;

    /** A serialized map the file sink has not written (it refused it); the record carries the
     *  folder it belongs to (ExportBasePath). */
    TOptional<FSensorOutputRecord> PendingMap;

    /** Write-failure backoff: a failing write is retried at most once per
     *  MapWriteRetryInterval_s by the flush (forced writes — session start / end, init,
     *  shutdown — always try), its Error logged once, and the attempt count reported when
     *  it finally lands or is given up. */
    static constexpr double MapWriteRetryInterval_s = 1.0;
    int32 MapWriteFailures = 0;
    double NextMapWriteRetry_s = 0.0;

    /** World mode in a world with a USensorWorldSubsystem: it calls FlushDeferredMetadata each tick.
     *  Otherwise nothing is guaranteed to, so a changed map is written at once. */
    bool HasTickFlush() const;

    /** The recording frame number: the frame counter of the driver that drives this sensor
     *  (FSensorInterfaceUtils::FindCaptureDriver) — the world recorder's (the base TrackedActors
     *  stamps) or its controller's. When nothing drives it (Manual, Group with no controller):
     *  the caller's numbering, UCameraSensorBase::GetNextFrameNumberLowerBound. */
    int64 GetRecordingFrameNumber() const;

    void ApplyStencilMaterial();
    void BuildColorLUT();

    /** Join the world's label readers with this sensor's use (instances or class only) and its own asset and prefix
     *  (USensorWorldSubsystem::AddLabelReader), at the start of InitializeSensor, before anything is written. A
     *  refusal (another asset or prefix than the world's, ADR-0051) is one Error, logged by the world. A world with no
     *  USensorWorldSubsystem (not a game world) has no readers: granted.
     *  @return true when granted (the instance switch recorded); false when refused. */
    bool JoinWorldLabels();

    /** Config.bEnableInstanceOutput as the sensor last recorded it while it is started (its start, each capture's
     *  RecordFrameSettings, a session's start and end); Config's otherwise. sensor_config.json's instance_output_enabled
     *  is this AND bInstancesAtStart.
     *  @return The switch, as recorded. */
    bool RecordedEnableInstanceOutput() const { return bIsInitialized ? bRecordedEnableInstanceOutput : Config.bEnableInstanceOutput; }

    /** Leave the world's label readers, when this sensor is one (USensorWorldSubsystem::RemoveLabelReader). */
    void LeaveWorldLabels();

    /** The world's data asset (USensorWorldSubsystem::ResolveLabelPalette): what the colours, the class names and the
     *  config read. */
    USemanticPaletteAsset* WorldLabelPalette() const;

    /** A mesh's class, from its world's record (USensorWorldSubsystem::ClassOfMesh); 0 with no world. */
    static uint8 LabelClassOf(const UMeshComponent* Mesh);

    /** NoteUnlistedClass for every class the world labels a mesh with now (the start, AutoLabelActorsFromTags). */
    void NoteUnlistedClassesOfTheWorld();

    /** The world labelled (the start, AutoLabelActorsFromTags; the per-actor rescan, AutoLabelActor) with class
     *  ClassID on a mesh of Actor: when the sensor is started and has a palette that does not list it, log one Warning
     *  per class number per start (WarnedUnlistedClasses), naming the sensor, the class, Actor and the palette, and
     *  that the colourised output paints it black. Class 0 never warns. RS ADR-0050 decision 6.
     *  @param ClassID  The class written, 0..255.
     *  @param Actor    The actor whose mesh carries it. */
    void NoteUnlistedClass(int32 ClassID, const AActor* Actor);

    /** The class numbers NoteUnlistedClass has warned about since this sensor's last InitializeSensor. */
    TSet<int32> WarnedUnlistedClasses;

    /** This sensor is one of its world's label readers (from a granted JoinWorldLabels to its teardown). */
    bool bIsWorldLabelReader = false;
    /** See RecordedEnableInstanceOutput. */
    bool bRecordedEnableInstanceOutput = false;
    /** Instance output was on when this sensor started (RS ADR-0052): only such a sensor asks the world for its
     *  numbers (AssignInstanceIDs: at its start, and again at a rescan), registers instance records (a spawn, a retag,
     *  a destroy: whatever its live switch says, so a frame drawn after the switch goes on again finds its ids in the
     *  map) and writes instance_map.json. Decided at InitializeSensor and nowhere else, whatever the live switch says
     *  later; false while not started. The live switch decides only whether a frame is drawn with instances. */
    bool bInstancesAtStart = false;
    /** The Warning that this start's frames are drawn at rest for want of the second target was said. */
    bool bSaidNoSecondTarget = false;

    // The two-draw check (RS ADR-0052 decision 15)
    /** The material StencilMaterialWritesDepthToken last asked, and its answer (bDepthTokenAnswer). */
    TWeakObjectPtr<const UMaterialInterface> DepthTokenAskedOf;
    bool bDepthTokenAnswer = false;
    /** Since the account's last reset (OnSessionStatsReset: the start, a session's start, a folder change): the
     *  delivered frames whose two draws were checked, those among them with a pixel the draws disagree on, and those
     *  pixels in total. Game thread (OnFrameDelivered). */
    int64 SessionCheckedFrames = 0;
    int64 SessionMismatchFrames = 0;
    int64 SessionMismatchPixels = 0;
    /** The Warnings said since the account's last reset: a frame drawn twice and joined unchecked (CaptureFrame), and
     *  a delivered frame with disagreeing pixels (OnFrameDelivered). */
    bool bSaidDrawsUnchecked = false;
    bool bSaidDrawsDisagree = false;
    /** The world numbered again (RebuildInstanceRecords) while this sensor's records were closed: its folder's map
     *  names the old numbers. Its next capture writes the map again, with one Warning; its next session start (which
     *  writes the map) or its start or shutdown clears it (RS ADR-0052 decision 12). */
    bool bMapOwedAfterRenumbering = false;

    /** What one frame's computing owns: everything GatherFrame read for it, by value (the frame worker's rule). */
    struct FSegFrameInput
    {
        /** The frame's own timing (its class pass's). */
        FSensorTimingInfo Timing;
        /** Its capture-time tables and settings. */
        FSegCapturedFrame Captured;
        /** The raster it was captured at (GetFrameRaster of Timing). */
        FIntPoint Raster = FIntPoint::ZeroValue;
        /** The live view was on at its gather: make the colorized image for it. */
        bool bVisualize = false;
        /** The class pass as it landed (RGBA16f bytes): with instances, the low byte of each pixel's number. */
        FSensorReadbackFrame ClassPass;
        /** A frame drawn twice: its second picture as it landed, the high byte of each pixel's number; unset for any
         *  other frame. */
        TOptional<FSensorReadbackFrame> InstancePass;
    };

    /** One frame's computing, on any thread (reads In alone): a frame drawn at rest has its class pass read in place
     *  and resolved through its capture-time tables (MakeClassPassImages: class-id image, colorized image); a frame
     *  drawn with instances has its class looked up from each pixel's number (MakeLookupImages: the same two images and
     *  the instance image); then the images are packed in the order of its capture-time Outputs (one payload per output
     *  type, shared by every output of that type and by the live view).
     *  The arithmetic of the in-tick export, moved: Test: RealisticSensors.Segmentation.PixelResolve.*,
     *  RealisticSensors.Segmentation.OnWorker.*. */
    static FCameraFrameOutput ComputeFrame(FSegFrameInput&& In);

    /** One walk of the class pass, read from the landed bytes where they are (no widened copy), that makes every
     *  image of the frame the class pass alone decides: each pixel's raw stencil s = RoundToInt(Clamp(R * 255, 0,
     *  255)) (R the float FSensorAsyncReadback::ConvertToLinear would have put there), then each asked-for image's
     *  pixel from s through its per-stencil table. An image not asked for (a null pointer) is not made.
     *  @param ClassPass     The class pass as it landed (Hdr16f or Hdr32f).
     *  @param Tables        The frame's capture-time tables.
     *  @param OutColorized  When not null, receives the colorized image (BuildColorizedTable).
     *  @param OutClassID    When not null, receives the class-id image (BuildClassIDTable).
     *  @return false (each asked-for array emptied) when ClassPass is not an HDR frame of Width * Height pixels
     *          (ConvertToLinear's checks). */
    static bool MakeClassPassImages(const FSensorReadbackFrame& ClassPass, const FSegFrameTables& Tables,
        TArray<FColor>* OutColorized, TArray<FColor>* OutClassID);
    /** The colorized pixel of each stencil: the palette colour of its resolved class.
     *  @param Tables  The frame's capture-time tables.
     *  @param Out     Receives Tables.ClassColor[Tables.ClassOfStencil[s]] for each stencil s. */
    static void BuildColorizedTable(const FSegFrameTables& Tables, FColor (&Out)[256]);
    /** The class-id pixel of each stencil: (c, c, c, 255) for its resolved class c.
     *  @param Tables  The frame's capture-time tables.
     *  @param Out     Receives one pixel per stencil. */
    static void BuildClassIDTable(const FSegFrameTables& Tables, FColor (&Out)[256]);

    /** One walk of a frame drawn with instances (RS ADR-0052), read from the landed bytes where they are, that makes
     *  every asked-for image: each pixel's number is low + 256 x high (low: the class pass's stencil decode; high: the
     *  second picture's, 0 when it is null); a high byte of 255 (RS::Labels::ClassOnlyHighByte) means the low byte is a
     *  class and there is no instance; else the class is the instance tables' class of the number, 0 for a number with
     *  no entry. Class-id (c, c, c), colorized (the palette colour of c), instance (c, high, low), black where there
     *  is no instance (c 0, or the class-only pair). An image not asked for (a null pointer) is not made.
     *  A checked frame (bCheckDraws, with a second picture; RS ADR-0052 decision 15): a pixel whose green or blue (the
     *  depth token) differs in its BITS between the two pictures is written with no label (class 0, its colour, no
     *  instance) whatever its bytes say, and counted; the walk then runs even when no image is asked for, so the count
     *  is the frame's. Every pixel's images come from one decode of its two bytes, which both walks call.
     *  @param ClassPass          The class pass as it landed (Hdr16f or Hdr32f): the low bytes.
     *  @param SecondPass         The second picture as it landed, a frame drawn twice; null for a frame drawn once.
     *  @param bCheckDraws        The frame's FSegFrameSettings::bDrawsChecked; ignored without a second picture.
     *  @param Tables             The frame's capture-time tables: the colours and the instance tables.
     *  @param OutColorized       When not null, receives the colorized image.
     *  @param OutClassID         When not null, receives the class-id image.
     *  @param OutInstance        When not null, receives the instance image.
     *  @param OutMismatchPixels  Receives the pixels written unlabelled because the draws disagree, 0 or more, for a
     *                            frame checked and walked; -1 for any other.
     *  @return false (each asked-for array emptied) when a pass is not an HDR frame of Width * Height pixels, when the
     *          second picture's pixel count is not the class pass's, or when the frame has no instance tables. */
    static bool MakeLookupImages(const FSensorReadbackFrame& ClassPass, const FSensorReadbackFrame* SecondPass,
        bool bCheckDraws, const FSegFrameTables& Tables, TArray<FColor>* OutColorized, TArray<FColor>* OutClassID,
        TArray<FColor>* OutInstance, int32& OutMismatchPixels);

    void ExportInstanceMap();
};
