// WorldLabelsTests.cpp — the world owns the labels (RS ADR-0051).
//
//   A test whose class numbers or names are the default asset's (CARLA: Car 14, Truck 15, ...) gives its world that
//   asset first (FLabelsRig::UseTheDefaultList): a host project may set its own list, and these tests do not read it.
//
//   Labels.Definition.DefaultIsCarlaAndRsSeg
//       a game world's recorder labels with the CARLA data asset in the plugin's content and the tag prefix
//       "RS_Seg=" unless a project, a launch or SetLabelDefinition says otherwise. In a host whose config sets its
//       own LabelPalette or LabelTagPrefix only the code's constants are checked, and one Warning says so.
//   Labels.Definition.SensorAskingAnotherAssetRefused / .SensorAskingAnotherPrefixRefused
//       a segmentation, LiDAR or thermal sensor whose own asset (or segmentation's own prefix) is not the world's is
//       refused at its start: one Error each, not initialized, no mesh labelled. A prefix of the same key is accepted.
//   Labels.Definition.ListThatDoesNotLoadRefusesItsReaders
//       a world whose class list is named and does not load says so in ONE Error, however many meshes it holds and
//       however many sensors start; a segmentation sensor, a LiDAR with labels and thermal in either mode are refused
//       at their start (one Error each, not initialized, no mesh labelled); a LiDAR with labels off starts.
//   Labels.Definition.EmptyListRefusesNothing
//       a world with no class list (an empty path) refuses no sensor and logs no Error: a number in a tag still labels.
//   Labels.Definition.ListThatLoadsLaterLetsANewSensorStart
//       after a refusal for a class list that does not load, a good list set by the world's path (as a project's
//       config sets it) or by SetLabelDefinition lets a sensor started after it start and label.
//   Labels.Definition.ListThatFailedIsAskedAgainAtALaterStart
//       a path that failed to load is asked again at a later start: an asset made at the same path, the path left as
//       it was, lets the sensor start and label.
//   Labels.Definition.EmptyMeansTheWorlds
//       a sensor whose own settings are empty labels with the world's asset and prefix; one that states the world's
//       own asset is accepted.
//   Labels.Definition.ChangeRefusedWhileAReaderLives
//       SetLabelDefinition is refused while a sensor that reads labels lives, and for a prefix with no key; accepted
//       once the last one has gone.
//   Labels.Definition.ConfigStatesTheWorldsValues
//       segmentation's sensor_config states the world's values (palette, auto_label_tag_prefix) and no longer
//       writes auto_label_on_init (gone with the setting, RS ADR-0052); thermal's palette is the world's.
//   Labels.Definition.DuplicateClassNameLastEntryWins
//       a class name the data asset lists twice resolves to its last entry.
//   Labels.Definition.ChangeRefusedWhileAMaterialThermalLives
//       SetLabelDefinition is refused while a material-mode thermal sensor that built its class materials from the
//       world's asset lives (it is no label reader); accepted once it has gone.
//   Labels.Lifetime.NothingLabelledWithoutAReader
//       with no started reader, a segmentation sensor's rescans, AutoLabelActorsFromTags and the world's dispatch
//       label nothing.
//   Labels.Lifetime.FirstReaderLabelsFromTags
//       the first reader's start labels every mesh from its tags: an actor tag on every mesh (hiding the meshes' own),
//       a mesh's own tag, by number or by the asset's class name; an untagged mesh is left alone.
//   Labels.Lifetime.LastReaderRestoresOriginals
//       a reader leaving while another lives changes nothing; the last one puts each mesh's own stencil and custom
//       depth switch back.
//   Labels.Lifetime.UntagRestoresOriginalAtOnce
//       a mesh whose tag is taken off mid-session (NotifyActorMutated) gets its originals back at once.
//   Labels.Lifetime.LateSpawnIsLabelled
//       an actor spawned and tagged while a reader lives is labelled by the world's drain of late spawns.
//   Labels.Lifetime.LidarAloneLabels / .ThermalStencilAloneLabels
//       a LiDAR with semantic labels, or a thermal sensor in stencil mode, alone makes the world label; a LiDAR with
//       labels off, or thermal in material mode, does not.
//   Labels.Lifetime.SecondReaderDoesNotRelabel
//       a second LiDAR's start walks no actor: a value written on a labelled mesh after the first start stays.
//   Labels.Lifetime.SegmentationStartPicksUpChangedTags
//       a segmentation sensor's start labels the world from its tags again, though a reader is alive: a tag edited
//       without telling RS is picked up.
//   Labels.Lifetime.GroupSensorLeavesItsReader / .ManualSensorLeavesItsReader
//       a controller-driven sensor that ends play, and a Manual one shut down by its caller, each stop being a reader:
//       the meshes get their originals back.
//   Labels.Lifetime.WhollyInvalidComponentRetagUnlabels
//       a mesh labelled by its own tag, retagged to a value that is no class with no other component tag labelling,
//       gets its own values back and its segmentation record closes, as an invalid actor tag does.
//   Labels.Lifetime.DestroyedActorIsForgotten
//       a destroyed actor's records go, and only its: another actor's record stays.
//   Labels.HandStencilled.SwitchedOffWhileAReaderLives / .RestoredWhenTheLastReaderLeaves / .WarnsOnceWithTheCount
//   / .TaggedLaterBecomesALabel
//       a stencil typed by hand with no tag is not a label: its custom depth is off while a reader lives, its value
//       kept; it is put back when the last reader leaves; one Warning per world walk names the count; a tag added
//       later labels it, and the leave restores the hand-typed value.
//   Labels.HandStencilled.NonMeshPrimitiveIsSwitchedOff
//       the rule reaches every primitive the walk meets (RS ADR-0052, the owner's answer to the stage 2 design,
//       question 3): a box component with a stencil typed by hand goes off while a reader lives, its stencil kept, the
//       Warning names it; one that shows custom depth with stencil 0 is left alone; the last reader's leave switches
//       it on again.
//   Labels.HandStencilled.NonMeshPrimitiveSwitchedOnAgainIsSwitchedOffAtTheNextWalk
//       such a box its host switches on again is switched off again by the next walk that meets it (a world rescan),
//       as a mesh is, and not counted in a second Warning.
//   Labels.Numbers.SecondSensorReadsTheFirstsIds
//       a sensor with instances started after an actor lost its tag reads the numbers the world gave the meshes for the
//       first one: each mesh keeps its number, and both sensors' records name the same actor for it.
//   Labels.Numbers.TrackedComponentsGoWithTheLastInstanceReader
//       when the last sensor with instances leaves, the tracked components the world registered for numbers go at once,
//       and a component a host registered stays; a new sensor with instances registers the mesh again (RS ADR-0052
//       decision 14's sweep). The world writes no custom primitive data on a mesh it numbers.
//   Labels.Numbers.TrackedComponentsGoAtOnceInsideARecording
//       when the last sensor with instances leaves while a world recording runs, the world's tracked components go at
//       once too: TrackedActors lists them in its next frame, so nothing holds the sweep back to the recording's end.
//   Labels.Numbers.TrackedComponentsAHostRegisteredAreKept
//       a labelled mesh a host registers as a tracked component, before a sensor with instances starts or while its mesh
//       is numbered: the entry shows the number while the mesh carries one (a world rescan's renumbering included), and
//       the host's id once the last such sensor leaves; it is never removed.
//   Labels.Numbers.RelabelKeepsALiveNumber
//       the world's relabel of an actor (a tag edit) writes what rests on its meshes, never a bare class over a live
//       private number, also for a sensor that is not told of the edit (RescanPolicy Manual).
//   Labels.Numbers.PrivateNumberSurvivesASegmentationStart
//       a thermal override's private number stays on its mesh when a sensor with instances starts and rescans after thermal,
//       and reads as the mesh's class.
//   Labels.Lifetime.ThermalOnlyMeshTaggedLaterRestoresItsTrueOriginal
//       a mesh with only a thermal override tag, labelled later, gets the values it had before any sensor back when
//       every reader has left (not thermal's private number).
//
//   Labels.Numbers.TwoSensorsExportTheSameActorIds
//       two sensors with instances started at different times, an actor spawned between: both maps name every actor by the
//       same actor id, and the first sensor's ids are one sensor's own sequence (name order from 1, the spawn next).
//   Labels.Numbers.TwoSessionStartsNameAnActorByOneId
//       two sensors with instances whose sessions start at different times (two owners: a controller's and the world's), an
//       actor untagged in the first's session and retagged after the second's start: both maps name it by one actor id
//       and its mesh by one instance id.
//   Labels.Numbers.PrivateNumberFollowsAClassChange
//       a private number reads as its mesh's class in a frame's tables after every route a class changes by
//       (set_actor_tags, a silent edit and rescan_world, a silent edit and a segmentation start), also for a
//       thermal-only mesh tagged later; thermal's stencil_allocations says the same class.
//   Labels.Numbers.OverrideFallbackIsTheActorsClass
//       an override with no emissivity in its tag, on an actor of a tagged and an untagged mesh, takes on the tagged
//       mesh's private number the emissivity of the class it stands for, never of the last mesh's private slot.
//   Labels.Numbers.StencilOverrideReadsTheTagGrammar
//       stencil mode reads an RS_Thermal tag by the grammar material mode reads: named keys, bare numbers and preset
//       names each give what they say, a value the tag leaves out (the temperature too) is the class's, a tag with
//       nothing stencil mode can draw gives no override, and the keys it cannot draw are named once.
//   Labels.Numbers.PrivateNumberSkipsATaggedClassOutsideTheAsset
//       a private number is not a class a tagged mesh holds, also one outside the data asset that no stencil shows
//       while its mesh wears its own private number.
//   Labels.Numbers.PrivateNumberGivenBackGoesToAnotherOverride
//       an override removed by a told tag edit gives its private number back; the number goes to another actor's
//       override, which reads its own values, never the old override's.
//   Labels.Numbers.ThermalRescanReleasesAnUntoldOverride
//       a thermal override whose tag was removed without telling RS, then thermal's rescan: an unlabelled mesh shows its
//       own stencil and custom depth switch again, thermal holds no override for it and stencil_allocations no longer
//       lists it; a labelled mesh shows its class number and reads its class's values. The same for a tag edited to a
//       value the apply refuses (`RS_Thermal=`); an actor whose tag stays keeps its number and its override.
//   Labels.Numbers.StartRelabelReachesTheOtherSensorsMap
//       a segmentation start that relabels a silently retagged mesh tells the sensor already started: its map holds
//       the number the start minted.
//   Labels.Readers.ManualPolicySensorFollowsALateSpawn / .ManualPolicySensorFollowsARetag
//       a segmentation sensor with instances and RescanPolicy Manual follows a late spawn and a retag: its
//       frame tables read the actor's number as its class, and its map holds the actor's number.
//   Labels.Readers.ManualPolicySensorIsToldOfADestroyedActor
//       a started segmentation sensor that the world's dispatch does not reach (RescanPolicy Manual, or not in the
//       world's sensor list) closes a destroyed actor's record at once, as a sensor the dispatch reaches does.
//   Labels.Readers.LidarReadsClassOfAPrivateNumber
//       a LiDAR point on a mesh that rests on thermal's private number carries the mesh's class, and on a mesh with
//       only a thermal override tag class 0: never the private number.
//   Labels.Readers.LidarLabelsSwitchedOnLaterJoinsTheReaders
//       a started LiDAR whose labels configure_sensor switches on joins the world's label readers (the world labels, its
//       points carry the class) and, switched off, leaves them (the last reader's leave restores the mesh).
//   Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture
//       a started LiDAR whose labels switch is written plainly (no configure_sensor) follows it at its next capture:
//       switched on with no other reader, it joins and that capture's points carry the mesh's class; switched off, it
//       leaves and the mesh shows its own values again. A join the world refuses (a data asset of its own) is tried
//       once: one Error from the world and one Warning from the sensor over three captures and a configure_sensor of
//       another key; a new recording session tries it once more; the asset cleared by a plain write, the next capture
//       joins and its points carry the mesh's class.
//   Labels.Readers.LidarSwitchedOnUnderAListThatDoesNotLoadSaysWhy
//       a started LiDAR switched on by configure_sensor under a class list that does not load: the reply is success, the
//       join is refused (one Error), the sensor stays started, its points carry class 0, and its Warning names the
//       world's list and the cure; a list that loads, then a new recording session, makes it a reader (the next capture
//       alone does not).
//   Labels.Readers.ThermalOverrideFollowsItsActor
//       a thermal override is held by actor: its actor's private number reads it, beside a segmentation sensor with
//       instances, and still after rescan_world numbers the instances again with another actor untagged.
//   Labels.Readers.ThermalMaterialReadsComponentTagClass
//       thermal in material mode takes a mesh tagged on the component by that tag's class (each mesh its own; an actor
//       tag hides them), with no label reader alive and with one, and binds the class's material to it.
//   Labels.Readers.ThermalFrameExportsWithTheTableOfItsCapture
//       a stencil-mode frame exports with the values of its capture: a class change and an override removed between a
//       capture and its export reach the frames captured after, never the one in flight.
//   Labels.Tables.GenerationMovesWhenANumberChangesHands
//       the label generation moves when a private or instance number is handed out or given back, no class changing.
//
//   Labels.Loan.LendWritesEachHalfAndReturnPutsEveryRestingValueBack (RS ADR-0052)
//       a loan writes each numbered mesh's low byte, then its high byte (a number above 255 among them), 0 into a
//       thermal-only mesh, nothing into a hand-stencilled mesh switched off; the return puts back what rested: a class, a
//       private number, a thermal-only mesh's private number.
//   Labels.Loan.WorldWritesAreRefusedWhileLent
//       a loan is out from the first lend to the return (the flag the world's writes `check`; a failed check ends the
//       process, so the refusal itself is not run here); with no instance reader nothing is lent.
//   Labels.Loan.DeadMeshIsSkipped
//       a mesh destroyed without telling the world, still in the loan list, is skipped; the live one is lent and put back.
//   Labels.Instances.TablesAreBuiltOncePerGeneration
//       two reads at one generation, or after a relabel that changed nothing, are one block; a class change builds a new
//       one, and the block a frame holds is never written again.
//   Labels.Instances.OneDrawUnder256TwoFrom256
//       255 numbers draw once; the 256th labelled mesh takes 256 and the world draws twice (its high byte 1).
//   Labels.Instances.DrawsStayThroughARescanAndGoBackAtTheLastLeave
//       two draws stay through destroys and a sensor's own renumbering from 1; the last instance reader's leave goes back
//       to one, and the next reader over few meshes draws once. (A quiet session start is the other way back:
//       Labels.Numbers.QuietSessionStartPutsTheDrawsBackToOne.)
//   Labels.Instances.SettingStartsWithTwo
//       bStartInstancesInTwoDraws set when the numbering begins draws twice over one mesh; a change while an instance
//       reader lives does nothing until the numbering begins again.
//   Labels.Instances.PastTheLimitKeepsClassAndWarnsOnce
//       a labelled mesh past 65,279 gets no number and no record, rests on its class, and wears its class with high byte
//       255 during a loan; one Warning per numbering (the counter set by a test seam).
//   Labels.Instances.SecondSensorReadsTheSameNumbers
//       a second instance reader's start changes no label or number: the same tables, whose classes both sensors' maps
//       hold for the same numbers.
//   Labels.Instances.ALabelledMeshWithoutANumberMakesTheWorldDrawTwice
//       every number below 256 and one labelled mesh with none (the counter set by the seam): its class-only pair reads
//       only with two draws, so the world draws twice.
//   Labels.Loan.AMeshTaggedClassZeroIsLentZero
//       a mesh tagged class 0 (resting on a private number) is lent 0.
//
//   Labels.Records.PartTagIsReadUnderAnActorTag (RS ADR-0052)
//       under an actor tag a mesh's own tag is read: the record (the world's and the sensor's, and instance_map.json)
//       names the part's class and the owner's; the mesh still shows the actor's class; a mesh with no own tag names
//       the actor's class as its part class; an own tag that names no class gives the actor's, with one Warning.
//   Labels.Records.OwnerClassIsNullWithoutAnActorTag
//       a mesh tagged on itself only: its part class is its class, and its owner class is null in instance_map.json.
//   Labels.Records.PartRetagMintsANewNumber
//       a part tag edited under an actor tag changes no class the mesh shows, and gives it a new number: the sensor's
//       map keeps the old record (its part class kept) and holds a new one with the new part class; the actor's period
//       closes as "reclassified" though no shown class changed (a record itself has no close).
//   Labels.Records.PartTagEditedBackTakesItsFirstNumberAgain / .ActorTagAddedThenRemovedPutsPartsBackOnTheirOwnNumbers
//   / .OwnerChangeAloneTakesANewNumber
//       a mesh wears the number of what it is now: a part tag edited back, an actor tag added then removed, and an actor
//       tag of the part's own class added and removed each put it on the number first given to that key, and the
//       sensor's record of the number it wears is true (its actor's period closed and opened at each change).
//
//   Labels.Readers.ThermalMaterialClassFollowsATagEdit
//       thermal in material mode keeps each mesh's class, and a tag edit reaches it: through its rescan of the actor
//       with no reader alive, and through the world's label generation for a sensor that is not told of the edit,
//       with no reader alive and with one.
//
//   Labels.LidarClassLookup (its cost: RSPerf.Labels.LidarClassLookup)
//       two LiDARs, labels on and off, cast the same rays at a ring of boxes of five classes: they hit as often, every
//       labelled point carries the class of the box it hit, every unlabelled one class 0. The benchmark prints the
//       traces' and class reads' ms per 100,000 hits each way (about 1,000 boxes, 100,000 hits or more each way).
//   Labels.ThermalTableRebuild (its cost: RSPerf.Labels.ThermalTableRebuild)
//       a stencil-mode thermal sensor follows every move of the label generation (a retag each): after the last
//       rebuild its table gives each class its values and each override its temperature on its number, and an export's
//       per-pixel lookup of a synthetic picture reads them. The benchmark prints the us per rebuild (about 1,000
//       meshes) and the lookup's ms per 640x512 frame.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Labels;Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestRpcHelpers.h"
#include "../TestLiDARSensor.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** UThermalSensor's automation fence for these tests (its friend). */
struct FRSThermalLabelsTestAccess
{
    struct FValues
    {
        float Temperature;
        float Emissivity;
        bool bFixed;
        float SolarAbsorptivity;
    };

    /** What a stencil-mode frame captured now resolves Stencil to. */
    static FValues Next(UThermalSensor* Thermal, int32 Stencil)
    {
        const FThermalStencilTable& Table = *Thermal->RefreshStencilTable();
        return { Table.Temperature[Stencil], Table.Emissivity[Stencil], Table.Fixed[Stencil], Table.SolarAbsorptivity[Stencil] };
    }

    /** A frame's capture without a renderer: its copy, the values it will be computed with. */
    static void Capture(UThermalSensor* Thermal, int64 Frame)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Frame;
        Thermal->RecordFrameSettings(Frame);
        Thermal->PrepareCapture(Timing);
    }

    /** A captured frame's lookup (its copy taken, as its gather takes it), every pixel showing Stencil: (surface
     *  temperature, emissivity) of a pixel. */
    static TPair<float, float> Export(UThermalSensor* Thermal, int64 Frame, uint8 Stencil)
    {
        FThermalFrameSettings Copy;
        if (!Thermal->CapturedFrames.Take(Frame, Copy)) { return { -999.0f, -999.0f }; }
        TArray<FLinearColor> Picture;
        Picture.Init(FLinearColor(Stencil / 255.0f, 0.0f, 0.0f, 1.0f), 4);
        TArray<float> Eps, Surface, SkyView;
        TArray<bool> Background;
        RS::Thermal::PopulatePerPixelFromLUT(Picture, Copy, Eps, Surface, SkyView, Background);
        return { Surface[0], Eps[0] };
    }

    /** Does the sensor hold an override for Actor (what its next stencil table gives the actor's values)? */
    static bool HoldsOverride(const UThermalSensor* Thermal, const AActor* Actor)
    {
        return Thermal->ActorOverrides.Contains(FObjectKey(Actor));
    }

    static uint8 MaterialClassOf(UThermalSensor* Thermal, const UMeshComponent* Mesh)
    {
        Thermal->RefreshMaterialClasses();   // what each capture does first
        return Thermal->MaterialClassOf(Mesh);
    }

    /** The class material material mode binds Mesh to, and the one it holds for ClassID (null: none). */
    static TPair<const UMaterialInstanceDynamic*, const UMaterialInstanceDynamic*> ClassMaterial(UThermalSensor* Thermal,
        const UMeshComponent* Mesh, uint8 ClassID)
    {
        const TObjectPtr<UMaterialInstanceDynamic>* Held = Thermal->ClassFallbackMIDs.Find(ClassID);
        const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*> NoActorBindings;   // the mesh's actor binds no material of its own
        return { Thermal->ResolveMIDForMesh(Mesh, NoActorBindings), Held ? Held->Get() : nullptr };
    }

    /** The table rebuild a capture makes when the world's label generation moved (RSPerf.Labels.ThermalTableRebuild). */
    static void Rebuild(UThermalSensor* Thermal) { Thermal->RefreshStencilTable(); }

    /** A captured frame's per-pixel lookup of a whole stencil picture, in the calling thread's parallel ranges.
     *  @param OutSurface  The surface temperature of each pixel.
     *  @return The seconds the lookup (RS::Thermal::PopulatePerPixelFromLUT, the stencils read out of the landed colour
     *          included) took, the capture and the picture's making left out. */
    static double ExportPicture(UThermalSensor* Thermal, int64 Frame, const TArray<uint8>& Picture, TArray<float>& OutSurface)
    {
        Capture(Thermal, Frame);
        FThermalFrameSettings Copy;
        if (!Thermal->CapturedFrames.Take(Frame, Copy)) { OutSurface.Reset(); return 0.0; }
        TArray<FLinearColor> Landed;
        Landed.Reserve(Picture.Num());
        for (const uint8 Stencil : Picture) { Landed.Add(FLinearColor(Stencil / 255.0f, 0.0f, 0.0f, 1.0f)); }
        TArray<float> Eps, SkyView;
        TArray<bool> Background;
        const double T0 = FPlatformTime::Seconds();
        RS::Thermal::PopulatePerPixelFromLUT(Landed, Copy, Eps, OutSurface, SkyView, Background);
        return FPlatformTime::Seconds() - T0;
    }
};

/** ULiDARSensor's automation fence for these tests (its friend): the ray work of a capture, and its points. */
struct FRSLiDARLabelsTestAccess
{
    /** The points of the last Cast: a capture hands its own over (UTestLiDARSensor::HandedOver). */
    static const TArray<FLiDARPoint>& Points(const ULiDARSensor* Lidar) { return Lidar->FramePoints; }

    /** One whole revolution of Rays rays (Rotating mode's pattern, 0 to 360 degrees). */
    static void Revolution(const ULiDARSensor* Lidar, int32 Rays, TArray<FVector>& OutDirections, TArray<uint16>& OutChannels)
    {
        Lidar->ComputeBeamDirections_Rotating(0.0f, 360.0f, Rays, OutDirections, OutChannels);
    }

    /** A capture's traces and class reads (CastRays) along Directions from where the sensor is: its points replace the
     *  last frame's. */
    static void Cast(ULiDARSensor* Lidar, const TArray<FVector>& Directions, const TArray<uint16>& Channels, int64 FrameIndex)
    {
        Lidar->CastRays(Directions, Channels, Lidar->GetComponentTransform(), FrameIndex);
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* const HandText = TEXT("show a custom depth stencil that is not an RS label");

    /** A mesh's label state: its custom depth switch and stencil. */
    FString State(const UMeshComponent* Mesh)
    {
        return Mesh ? FString::Printf(TEXT("depth=%d stencil=%d"), Mesh->bRenderCustomDepth ? 1 : 0, Mesh->CustomDepthStencilValue)
                    : FString(TEXT("<no mesh>"));
    }

    FString StateOf(bool bDepth, int32 Stencil)
    {
        return FString::Printf(TEXT("depth=%d stencil=%d"), bDepth ? 1 : 0, Stencil);
    }

    /** Sensors and actors of one test, each sensor Manual with its own folder under
     *  Saved/RealisticSensorsTests/Labels/<Name>; every started sensor is shut down at the end. */
    struct FLabelsRig
    {
        RealisticSensorsTests::FControllerFixture& Fx;
        USensorWorldSubsystem* WS = nullptr;
        FString Root;
        TArray<UObject*> Sensors;

        FLabelsRig(RealisticSensorsTests::FControllerFixture& InFx, const TCHAR* Name) : Fx(InFx)
        {
            WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            Root = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                TEXT("RealisticSensorsTests"), TEXT("Labels"), Name);
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }

        ~FLabelsRig()
        {
            for (UObject* S : Sensors)
            {
                ISensorInterface* Life = Cast<ISensorInterface>(S);
                if (IsValid(S) && Life && Life->IsInitialized()) { Life->ShutdownSensor(); }
            }
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }

        /** A static mesh actor; ActorTag and MeshTag (each optional) go on the actor and on its mesh. */
        UStaticMeshComponent* Spawn(const TCHAR* ActorTag, const TCHAR* MeshTag = nullptr)
        {
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>();
            if (!A) { return nullptr; }
            if (ActorTag) { A->Tags.Add(FName(ActorTag)); }
            if (MeshTag) { A->GetStaticMeshComponent()->ComponentTags.Add(FName(MeshTag)); }
            return A->GetStaticMeshComponent();
        }

        /** Spawn, with the actor's name given (the world numbers actors in name order). */
        UStaticMeshComponent* SpawnNamed(const TCHAR* Name, const TCHAR* ActorTag, const TCHAR* MeshTag = nullptr)
        {
            FActorSpawnParameters Params;
            Params.Name = FName(Name);
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
            if (!A) { return nullptr; }
            if (ActorTag) { A->Tags.Add(FName(ActorTag)); }
            if (MeshTag) { A->GetStaticMeshComponent()->ComponentTags.Add(FName(MeshTag)); }
            return A->GetStaticMeshComponent();
        }

        /** A second static mesh on Mesh's actor (after it in GetComponents order), MeshTag (optional) on it. */
        UStaticMeshComponent* AddMesh(UStaticMeshComponent* Mesh, const TCHAR* Name, const TCHAR* MeshTag = nullptr)
        {
            AActor* A = Mesh ? Mesh->GetOwner() : nullptr;
            if (!A) { return nullptr; }
            UStaticMeshComponent* Second = NewObject<UStaticMeshComponent>(A, FName(Name));
            Second->SetupAttachment(A->GetRootComponent());
            if (MeshTag) { Second->ComponentTags.Add(FName(MeshTag)); }
            A->AddInstanceComponent(Second);
            Second->RegisterComponent();
            return Second;
        }

        /** An untagged mesh with a stencil typed by hand, custom depth on. */
        UStaticMeshComponent* SpawnHandStencilled(int32 Stencil)
        {
            UStaticMeshComponent* M = Spawn(nullptr);
            if (M) { M->SetRenderCustomDepth(true); M->SetCustomDepthStencilValue(Stencil); }
            return M;
        }

        template <typename T>
        T* Make(const TCHAR* Name, AActor* Host = nullptr, ESensorControlMode Mode = ESensorControlMode::Manual)
        {
            Host = Host ? Host : Fx.HostActor;
            T* S = NewObject<T>(Host, FName(Name));
            S->GetCommonSettings().ControlMode = Mode;
            S->GetCommonSettings().OutputPath = Root / Name;   // absolute: nothing lands in the recordings root
            Host->AddInstanceComponent(S);
            Sensors.Add(S);
            return S;
        }

        ULiDARSensor* AddLidar(const TCHAR* Name, AActor* Host = nullptr, ESensorControlMode Mode = ESensorControlMode::Manual)
        {
            ULiDARSensor* L = Make<UTestLiDARSensor>(Name, Host, Mode);   // keeps the points it hands over
            L->bShowScanPreview = false;
            L->LabelConfig.bEnableSemanticLabels = true;
            L->RegisterComponent();
            return L;
        }

        USemanticSegmentationSensor* AddSeg(const TCHAR* Name)
        {
            USemanticSegmentationSensor* S = Make<USemanticSegmentationSensor>(Name);
            S->Config.bEnableInstanceOutput = false;
            S->ImageWidth = 32;
            S->ImageHeight = 32;
            S->RegisterComponent();
            return S;
        }

        /** A segmentation sensor with instances (drawn by stencil draws, RS ADR-0052). */
        USemanticSegmentationSensor* AddWithInstances(const TCHAR* Name)
        {
            USemanticSegmentationSensor* S = Make<USemanticSegmentationSensor>(Name);
            S->Config.bEnableInstanceOutput = true;
            S->ImageWidth = 32;
            S->ImageHeight = 32;
            S->RegisterComponent();
            return S;
        }

        UThermalSensor* AddThermal(const TCHAR* Name, EThermalSourceMode Mode)
        {
            UThermalSensor* T = Make<UThermalSensor>(Name);
            T->Config.SourceMode = Mode;
            T->ImageWidth = 32;
            T->ImageHeight = 32;
            T->RegisterComponent();
            return T;
        }

        /** Give the world the plugin's default data asset and tag prefix (RS::Labels::DefaultPalettePath,
         *  RS::Labels::DefaultTagPrefix), so a test whose class numbers or names are that asset's does not read the
         *  host project's LabelPalette. Call before any label reader starts.
         *  @param Test  The test that gets the Error when the world does not take them.
         *  @return true when the world took them; false (one Error on Test) otherwise. */
        bool UseTheDefaultList(FAutomationTestBase& Test)
        {
            USemanticPaletteAsset* Default = LoadObject<USemanticPaletteAsset>(nullptr, RS::Labels::DefaultPalettePath);
            FString Why = !WS ? FString(TEXT("no USensorWorldSubsystem"))
                        : !Default ? FString::Printf(TEXT("'%s' does not load"), RS::Labels::DefaultPalettePath)
                        : FString();
            if (Why.IsEmpty() && WS->SetLabelDefinition(Default, RS::Labels::DefaultTagPrefix, Why)) { return true; }
            Test.AddError(FString::Printf(TEXT("the world did not take the plugin's default class list: %s"), *Why));
            return false;
        }

        static void Init(UObject* S) { Cast<ISensorInterface>(S)->InitializeSensor(); }
        static void Shutdown(UObject* S) { Cast<ISensorInterface>(S)->ShutdownSensor(); }
        static bool Started(UObject* S) { return Cast<ISensorInterface>(S)->IsInitialized(); }
    };

    /** A palette of one class, Seven = 7, that is not the world's. */
    USemanticPaletteAsset* SevenOnlyPalette()
    {
        USemanticPaletteAsset* P = NewObject<USemanticPaletteAsset>(GetTransientPackage());
        P->PaletteName = TEXT("SevenOnly");
        P->Classes.Reset();
        P->Classes.Add(FSemanticClassEntry(7, TEXT("Seven"), FColor::Red));
        return P;
    }

    /** A palette of three classes with distinct thermal values: 7 (10 C, e 0.50), 8 (30 C, e 0.70), 9 (50 C, e 0.80). */
    USemanticPaletteAsset* ThermalPalette()
    {
        USemanticPaletteAsset* P = NewObject<USemanticPaletteAsset>(GetTransientPackage());
        P->PaletteName = TEXT("ThreeClasses");
        P->Classes.Reset();
        const float Values[3][3] = { { 10.0f, 0.50f, 0.30f }, { 30.0f, 0.70f, 0.60f }, { 50.0f, 0.80f, 0.90f } };
        for (int32 i = 0; i < 3; ++i)
        {
            FSemanticClassEntry& E = P->Classes.Add_GetRef(FSemanticClassEntry(static_cast<uint8>(7 + i), FString::Printf(TEXT("C%d"), 7 + i), FColor::Red));
            E.Thermal.FixedTemperature_C = Values[i][0];
            E.Thermal.bFixedTemperature = true;
            E.Thermal.Emissivity = Values[i][1];
            E.Thermal.SolarAbsorptivity = Values[i][2];
        }
        return P;
    }

    /** A blocking box 5 m out from the origin in Direction (+X, +Y, -X or -Y; the engine's cube scaled to 1 x 6 x 6 m
     *  across it), ActorTag (optional) on its actor: what a LiDAR at the origin hits. */
    UStaticMeshComponent* SpawnBox(FLabelsRig& Rig, const FVector& Direction, const TCHAR* ActorTag)
    {
        UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));   // 100 cm, centred
        AStaticMeshActor* A = Cube ? Rig.Fx.World->SpawnActor<AStaticMeshActor>(Direction * 500.0, FRotator::ZeroRotator) : nullptr;
        if (!A) { return nullptr; }
        UStaticMeshComponent* Box = A->GetStaticMeshComponent();
        Box->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: a Static component refuses it
        Box->SetStaticMesh(Cube);
        Box->SetWorldScale3D(FMath::Abs(Direction.X) > 0.5 ? FVector(1, 6, 6) : FVector(6, 1, 6));
        Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
        Box->SetCollisionResponseToAllChannels(ECR_Block);
        if (ActorTag) { A->Tags.Add(FName(ActorTag)); }
        return Box;
    }

    /** A LiDAR with labels at the rig's host (the origin) whose one capture after the session's warm-up sweeps a
     *  whole revolution: 8 channels within 10 degrees of level, 16,000 rays. */
    ULiDARSensor* AddScanningLidar(FLabelsRig& Rig, const TCHAR* Name)
    {
        ULiDARSensor* L = Rig.AddLidar(Name);
        L->ScanConfig.ScanMode = EScanMode::Rotating;
        L->ScanConfig.Channels = 8;
        L->ScanConfig.UpperFOV = 10.0f;
        L->ScanConfig.LowerFOV = -10.0f;
        L->ScanConfig.HorizontalFOV = 360.0f;
        L->ScanConfig.RotationFrequency = 10.0f;
        L->ScanConfig.PointsPerSecond = 160000;
        return L;
    }

    /** One session of a started LiDAR: the warm-up capture, then one 0.1 s revolution.
     *  @return The classes of the revolution's points, each with its count. */
    TMap<int32, int32> ScanClasses(ULiDARSensor* Lidar)
    {
        static_cast<ISensorInterface*>(Lidar)->OnRecordingSessionStarted();
        const FSensorTimingInfo First = FSensorTimingInfo::AtCapture(0, 0.0, INDEX_NONE);
        Lidar->PerformCapture(First);
        Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, 0.1, First.CaptureEndNs));
        TMap<int32, int32> Classes;
        for (const FLiDARPoint& P : CastChecked<UTestLiDARSensor>(Lidar)->HandedOver) { ++Classes.FindOrAdd(P.ClassID); }
        return Classes;
    }

    /** The class each of a LiDAR's points carries on the box in Direction (5 m out from the origin), each with its count. */
    TMap<int32, int32> ClassesOnBox(const ULiDARSensor* Lidar, const FVector& Direction)
    {
        TMap<int32, int32> Classes;
        for (const FLiDARPoint& P : CastChecked<UTestLiDARSensor>(Lidar)->HandedOver)
        {
            if (FVector::DotProduct(P.Position.GetSafeNormal(), Direction) > 0.9) { ++Classes.FindOrAdd(P.ClassID); }
        }
        return Classes;
    }

    FString Hist(const TMap<int32, int32>& Classes)
    {
        TArray<FString> Bits;
        for (const TPair<int32, int32>& Pair : Classes) { Bits.Add(FString::Printf(TEXT("%d:%d"), Pair.Key, Pair.Value)); }
        Bits.Sort();
        return FString::Join(Bits, TEXT(" "));
    }

    /** A mesh's instance number, from its world's record (USensorWorldSubsystem::InstanceIDOfMesh); -1 with no world. */
    float Number(const UMeshComponent* Mesh)
    {
        const UWorld* World = Mesh ? Mesh->GetWorld() : nullptr;
        const USensorWorldSubsystem* WS = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        return WS ? static_cast<float>(WS->InstanceIDOfMesh(Mesh)) : -1.0f;
    }

    /** The sensor_config.json a camera sensor would write now. */
    TSharedPtr<FJsonObject> ConfigRootOf(const ISensorInterface& Sensor)
    {
        FSensorMetadataBuilder Builder;
        const UCameraSensorBase* Camera = Cast<UCameraSensorBase>(Cast<UObject>(&Sensor));
        if (Camera) { Camera->PopulateConfigMetadata(Builder); }
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root);
        return Root;
    }

    TSharedPtr<FJsonObject> ConfigObjectOf(const ISensorInterface& Sensor, const TCHAR* Key)
    {
        const TSharedPtr<FJsonObject> Root = ConfigRootOf(Sensor);
        const TSharedPtr<FJsonObject>* Obj = nullptr;
        return Root.IsValid() && Root->TryGetObjectField(Key, Obj) ? *Obj : nullptr;
    }

    /** The original_stencil_id thermal's sensor_config.json lists for an allocated number; -1 when it lists none. */
    int32 OriginalStencilOf(const UThermalSensor& Thermal, int32 Allocated)
    {
        const TSharedPtr<FJsonObject> Root = ConfigRootOf(Thermal);
        const TArray<TSharedPtr<FJsonValue>>* Allocations = nullptr;
        if (!Root.IsValid() || !Root->TryGetArrayField(TEXT("stencil_allocations"), Allocations)) { return -1; }
        for (const TSharedPtr<FJsonValue>& V : *Allocations)
        {
            const TSharedPtr<FJsonObject> A = V->AsObject();
            if (A.IsValid() && A->GetIntegerField(TEXT("allocated_stencil_id")) == Allocated)
            {
                return A->GetIntegerField(TEXT("original_stencil_id"));
            }
        }
        return -1;
    }
}

// ============================================================================
// Definition
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsDefaultDefinitionTest,
    "RealisticSensors.Labels.Definition.DefaultIsCarlaAndRsSeg", TestFlags)

bool FRSLabelsDefaultDefinitionTest::RunTest(const FString& Parameters)
{
    // Spelled out here, not read from the plugin's constants: this is the promise.
    const FString CarlaPath(TEXT("/RealisticSensors/SensorPresets/CameraSensors/Segmentation/DA_SEG_CARLA.DA_SEG_CARLA"));
    const FString RsSeg(TEXT("RS_Seg="));

    // The code's default: the constants the subsystem's property initializers use, whatever the host's config says.
    TestEqual(TEXT("the code's default data asset is the CARLA palette in the plugin's content"),
        FString(RS::Labels::DefaultPalettePath), CarlaPath);
    TestEqual(TEXT("the code's default tag prefix is RS_Seg="), FString(RS::Labels::DefaultTagPrefix), RsSeg);
    const USemanticPaletteAsset* Carla = LoadObject<USemanticPaletteAsset>(nullptr, *CarlaPath);
    if (!TestNotNull(TEXT("the asset loads"), Carla)) { return false; }
    TestEqual(TEXT("...and is the CARLA palette"), Carla->PaletteName, FString(TEXT("CARLA")));
    TestEqual(TEXT("...with class 7 named as CARLA names it"), Carla->GetClassNameForID(7), FString(TEXT("TrafficLight")));

    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    // A world starts with the class default's values, and the class default has read the host's config: a test
    // cannot make a world no config touched (a new object copies the class default). So the world's start values are
    // the code's default only when the host's config sets neither key; a host that sets one (its DefaultGame.ini, or
    // a launch's -ini:) hides the default from this check, and the Warning below says it was not made.
    const TCHAR* const Section = TEXT("/Script/RealisticSensors.SensorWorldSubsystem");
    TArray<FString> SetByHost;
    for (const TCHAR* Key : { TEXT("LabelPalette"), TEXT("LabelTagPrefix") })
    {
        FString Value;
        if (GConfig->GetString(Section, Key, Value, GGameIni)) { SetByHost.Add(FString::Printf(TEXT("%s=%s"), Key, *Value)); }
    }
    if (SetByHost.Num() > 0)
    {
        AddWarning(FString::Printf(TEXT("NOT CHECKED here: a world's start values are the code's default. The host's config "
            "sets %s under [%s], so this world starts with the host's list; only the code's constants were checked."),
            *FString::Join(SetByHost, TEXT(", ")), Section));
    }
    else
    {
        TestEqual(TEXT("the world's data asset is the CARLA palette in the plugin's content"), WS->LabelPalette.ToString(), CarlaPath);
        TestEqual(TEXT("the world's tag prefix is RS_Seg="), WS->GetLabelTagPrefix(), RsSeg);
        TestTrue(TEXT("...and the world loads that asset"), WS->GetLabelPalette() == Carla);
    }

    // Whatever list the host sets: one loaded object, and a world with no recorder (not a game world) reads what a
    // game world of this project starts with.
    const USemanticPaletteAsset* Palette = WS->GetLabelPalette();
    TestTrue(TEXT("a second read returns the same object"), WS->GetLabelPalette() == Palette);
    TestTrue(TEXT("no world: the class default's asset"), USensorWorldSubsystem::ResolveLabelPalette(nullptr) == Palette);
    TestEqual(TEXT("no world: the class default's prefix"), USensorWorldSubsystem::ResolveLabelTagPrefix(nullptr),
        WS->GetLabelTagPrefix());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsAnotherAssetRefusedTest,
    "RealisticSensors.Labels.Definition.SensorAskingAnotherAssetRefused", TestFlags)

bool FRSLabelsAnotherAssetRefusedTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("it asks for the data asset"), EAutomationExpectedErrorFlags::Contains, 4);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("AnotherAsset"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    USemanticPaletteAsset* Other = SevenOnlyPalette();

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    Seg->Config.PaletteAsset = Other;
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    Lidar->LabelConfig.PaletteAsset = Other;
    UThermalSensor* Stencil = Rig.AddThermal(TEXT("ThermalStencil"), EThermalSourceMode::Stencil);
    Stencil->Config.PaletteAsset = Other;
    UThermalSensor* Material = Rig.AddThermal(TEXT("ThermalMaterial"), EThermalSourceMode::Material);
    Material->Config.PaletteAsset = Other;
    for (UObject* S : TArray<UObject*>{ Seg, Lidar, Stencil, Material })
    {
        FLabelsRig::Init(S);
        TestFalse(FString::Printf(TEXT("%s is refused: not initialized"), *S->GetName()), FLabelsRig::Started(S));
        TestFalse(FString::Printf(TEXT("%s ...and is no reader"), *S->GetName()), Rig.WS->IsLabelReader(S));
    }
    TestEqual(TEXT("no mesh was labelled"), State(Mesh), StateOf(false, 0));

    // The positive control: the same sensor with the world's asset stated starts.
    Seg->Config.PaletteAsset = Rig.WS->GetLabelPalette();
    FLabelsRig::Init(Seg);
    TestTrue(TEXT("a sensor that states the world's own asset starts"), FLabelsRig::Started(Seg));
    TestEqual(TEXT("...and the world labels"), State(Mesh), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsAnotherPrefixRefusedTest,
    "RealisticSensors.Labels.Definition.SensorAskingAnotherPrefixRefused", TestFlags)

bool FRSLabelsAnotherPrefixRefusedTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("it asks for the label tag prefix 'Lab_Seg='"), EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("AnotherPrefix"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    Seg->Config.AutoLabelTagPrefix = TEXT("Lab_Seg=");
    FLabelsRig::Init(Seg);
    TestFalse(TEXT("a prefix of another key: refused"), FLabelsRig::Started(Seg));
    TestEqual(TEXT("...no mesh labelled"), State(Mesh), StateOf(false, 0));

    // The same key spelled otherwise (case, separator, spaces) is the world's prefix.
    Seg->Config.AutoLabelTagPrefix = TEXT(" rs_seg: ");
    FLabelsRig::Init(Seg);
    TestTrue(TEXT("the world's key spelled otherwise: accepted"), FLabelsRig::Started(Seg));
    TestEqual(TEXT("...and the world labels"), State(Mesh), StateOf(true, 7));
    return true;
}

namespace
{
    /** The world's once-per-world Error for a class list that does not load, and each refused sensor's. */
    const TCHAR* const ListDoesNotLoadText = TEXT("does not load as a SemanticPaletteAsset");
    const TCHAR* const ListRefusalText = TEXT("is REFUSED and not initialized: it reads the world's class list");

    /** Class list paths that name no asset, as a typing error or a package without the asset leaves them. */
    const TCHAR* const MissingListPath = TEXT("/Game/DoesNotExist/DA_NoSuchList.DA_NoSuchList");
    const TCHAR* const OtherMissingListPath = TEXT("/Game/DoesNotExist/DA_NoOtherList.DA_NoOtherList");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsListThatDoesNotLoadTest,
    "RealisticSensors.Labels.Definition.ListThatDoesNotLoadRefusesItsReaders", TestFlags)

bool FRSLabelsListThatDoesNotLoadTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(ListDoesNotLoadText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(ListRefusalText, EAutomationExpectedErrorFlags::Contains, 4);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ListDoesNotLoad"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    Rig.WS->LabelPalette = FSoftObjectPath(MissingListPath);   // as a project's config or a launch's -ini: names it

    // Many meshes, by class name and by number: one Error for the world, never one per mesh.
    TArray<UStaticMeshComponent*> Meshes;
    for (int32 i = 0; i < 12; ++i)
    {
        Meshes.Add(Rig.Spawn(i % 2 ? TEXT("RS_Seg=Car") : TEXT("RS_Seg=7")));
        if (!Meshes.Last()) { AddError(TEXT("rig setup failed")); return false; }
    }

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    UThermalSensor* Stencil = Rig.AddThermal(TEXT("ThermalStencil"), EThermalSourceMode::Stencil);
    UThermalSensor* Material = Rig.AddThermal(TEXT("ThermalMaterial"), EThermalSourceMode::Material);
    for (UObject* S : TArray<UObject*>{ Seg, Lidar, Stencil, Material })
    {
        FLabelsRig::Init(S);
        TestFalse(FString::Printf(TEXT("%s is refused: not initialized"), *S->GetName()), FLabelsRig::Started(S));
        TestFalse(FString::Printf(TEXT("%s ...and is no reader"), *S->GetName()), Rig.WS->IsLabelReader(S));
    }
    for (const UStaticMeshComponent* Mesh : Meshes)
    {
        TestEqual(FString::Printf(TEXT("%s: not labelled"), *Mesh->GetOwner()->GetName()), State(Mesh), StateOf(false, 0));
    }
    TestNull(TEXT("the world has no class list"), Rig.WS->GetLabelPalette());
    TestNull(TEXT("...asked again: still none, and no second Error"), Rig.WS->GetLabelPalette());

    // The positive control: a sensor that reads no class list starts.
    ULiDARSensor* Plain = Rig.AddLidar(TEXT("LidarNoLabels"));
    Plain->LabelConfig.bEnableSemanticLabels = false;
    FLabelsRig::Init(Plain);
    TestTrue(TEXT("a LiDAR with labels off starts"), FLabelsRig::Started(Plain));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsEmptyListRefusesNothingTest,
    "RealisticSensors.Labels.Definition.EmptyListRefusesNothing", TestFlags)

bool FRSLabelsEmptyListRefusesNothingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("EmptyList"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    FString Why;
    if (!TestTrue(TEXT("precondition: the world takes no class list"),
        Rig.WS->SetLabelDefinition(nullptr, RS::Labels::DefaultTagPrefix, Why)))
    {
        return false;
    }
    TestTrue(TEXT("...its path is empty"), Rig.WS->LabelPalette.IsNull());
    UStaticMeshComponent* ByNumber = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!ByNumber) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    UThermalSensor* Stencil = Rig.AddThermal(TEXT("ThermalStencil"), EThermalSourceMode::Stencil);
    UThermalSensor* Material = Rig.AddThermal(TEXT("ThermalMaterial"), EThermalSourceMode::Material);
    for (UObject* S : TArray<UObject*>{ Seg, Lidar, Stencil, Material })
    {
        FLabelsRig::Init(S);
        TestTrue(FString::Printf(TEXT("%s starts"), *S->GetName()), FLabelsRig::Started(S));
    }
    TestEqual(TEXT("a number in a tag still labels"), State(ByNumber), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsListThatLoadsLaterTest,
    "RealisticSensors.Labels.Definition.ListThatLoadsLaterLetsANewSensorStart", TestFlags)

bool FRSLabelsListThatLoadsLaterTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(ListDoesNotLoadText, EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedErrorPlain(ListRefusalText, EAutomationExpectedErrorFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ListLoadsLater"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    UStaticMeshComponent* Car = Rig.Spawn(TEXT("RS_Seg=Car"));
    if (!Car) { AddError(TEXT("rig setup failed")); return false; }

    // The world's path: a list that does not load, then the plugin's default list (a project's config route).
    Rig.WS->LabelPalette = FSoftObjectPath(MissingListPath);
    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestFalse(TEXT("a list that does not load: refused"), FLabelsRig::Started(Seg));
    Rig.WS->LabelPalette = FSoftObjectPath(RS::Labels::DefaultPalettePath);
    FLabelsRig::Init(Seg);
    TestTrue(TEXT("the path set to a list that loads: a sensor started after it starts"), FLabelsRig::Started(Seg));
    TestEqual(TEXT("...and the world labels by the list's class name (Car 14)"), State(Car), StateOf(true, 14));
    FLabelsRig::Shutdown(Seg);

    // SetLabelDefinition: another list that does not load, then the default list given as an asset.
    Rig.WS->LabelPalette = FSoftObjectPath(OtherMissingListPath);
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestFalse(TEXT("another list that does not load: refused"), FLabelsRig::Started(Lidar));
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    FLabelsRig::Init(Lidar);
    TestTrue(TEXT("SetLabelDefinition with a list that loads: a sensor started after it starts"), FLabelsRig::Started(Lidar));
    TestEqual(TEXT("...and the world labels"), State(Car), StateOf(true, 14));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsListThatFailedIsAskedAgainTest,
    "RealisticSensors.Labels.Definition.ListThatFailedIsAskedAgainAtALaterStart", TestFlags)

bool FRSLabelsListThatFailedIsAskedAgainTest::RunTest(const FString& Parameters)
{
    // A path that failed to load is not remembered as failed: a later start asks again, and once an asset is there (here
    // one made in memory at that path, as a list mounted later would be) the same path, unchanged, loads.
    AddExpectedErrorPlain(ListDoesNotLoadText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(ListRefusalText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ListAskedAgain"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    // A name of its own per run, so no earlier run's asset is in memory at the path.
    const FString Name = FString::Printf(TEXT("DA_LaterList_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString PackagePath = FString::Printf(TEXT("/Game/RealisticSensorsTests/%s"), *Name);
    const FSoftObjectPath Path(FString::Printf(TEXT("%s.%s"), *PackagePath, *Name));
    Rig.WS->LabelPalette = Path;
    UStaticMeshComponent* Seven = Rig.Spawn(TEXT("RS_Seg=Seven"));
    if (!Seven) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestFalse(TEXT("the path does not load: refused"), FLabelsRig::Started(Seg));

    UPackage* Package = CreatePackage(*PackagePath);
    USemanticPaletteAsset* Later = NewObject<USemanticPaletteAsset>(Package, FName(*Name), RF_Public | RF_Standalone);
    ON_SCOPE_EXIT { Later->ClearFlags(RF_Public | RF_Standalone); };   // collectable once the world has gone
    Later->PaletteName = TEXT("Later");
    Later->Classes.Reset();
    Later->Classes.Add(FSemanticClassEntry(7, TEXT("Seven"), FColor::Red));
    TestTrue(TEXT("precondition: the world's path is unchanged"), Rig.WS->LabelPalette == Path);

    FLabelsRig::Init(Seg);
    TestTrue(TEXT("the same path, an asset there now: a later start asks again and starts"), FLabelsRig::Started(Seg));
    TestTrue(TEXT("...the world's list is that asset"), Rig.WS->GetLabelPalette() == Later);
    TestEqual(TEXT("...and its class name labels"), State(Seven), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsEmptyMeansTheWorldsTest,
    "RealisticSensors.Labels.Definition.EmptyMeansTheWorlds", TestFlags)

bool FRSLabelsEmptyMeansTheWorldsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("EmptyMeansTheWorlds"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    USemanticPaletteAsset* Seven = SevenOnlyPalette();
    FString Why;
    if (!TestTrue(TEXT("precondition: the world takes another asset and prefix"), Rig.WS->SetLabelDefinition(Seven, TEXT("Lab_Seg:"), Why)))
    {
        return false;
    }
    UStaticMeshComponent* ByName = Rig.Spawn(TEXT("Lab_Seg=Seven"));
    UStaticMeshComponent* OldPrefix = Rig.Spawn(TEXT("RS_Seg=9"));

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    TestTrue(TEXT("precondition: the sensor's own settings are empty by default"),
        Seg->Config.PaletteAsset == nullptr && Seg->Config.AutoLabelTagPrefix.IsEmpty());
    FLabelsRig::Init(Seg);
    TestTrue(TEXT("a sensor with empty settings starts"), FLabelsRig::Started(Seg));
    TestEqual(TEXT("a class name of the world's asset under the world's prefix labels"), State(ByName), StateOf(true, 7));
    TestEqual(TEXT("a tag under another prefix does not"), State(OldPrefix), StateOf(false, 0));
    TestEqual(TEXT("the sensor's colours are the world's asset's"), Seg->GetClassColor(7), FColor(FColor::Red.R, FColor::Red.G, FColor::Red.B, 255));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsChangeRefusedWhileReaderTest,
    "RealisticSensors.Labels.Definition.ChangeRefusedWhileAReaderLives", TestFlags)

bool FRSLabelsChangeRefusedWhileReaderTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("SetLabelDefinition is REFUSED"), EAutomationExpectedErrorFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ChangeRefused"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    USemanticPaletteAsset* const Carla = Rig.WS->GetLabelPalette();
    USemanticPaletteAsset* Seven = SevenOnlyPalette();

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    FString Why;
    TestFalse(TEXT("while a reader lives: refused"), Rig.WS->SetLabelDefinition(Seven, TEXT("Lab_Seg="), Why));
    TestTrue(TEXT("...saying why"), Why.Contains(TEXT("is alive")));
    TestTrue(TEXT("...nothing changed"), Rig.WS->GetLabelPalette() == Carla && Rig.WS->GetLabelTagPrefix() == TEXT("RS_Seg="));

    FLabelsRig::Shutdown(Lidar);
    TestFalse(TEXT("a prefix with no key: refused"), Rig.WS->SetLabelDefinition(Seven, TEXT(" = "), Why));
    TestTrue(TEXT("with no reader: accepted"), Rig.WS->SetLabelDefinition(Seven, TEXT("Lab_Seg="), Why));
    TestTrue(TEXT("...the world has the new asset and prefix"),
        Rig.WS->GetLabelPalette() == Seven && Rig.WS->GetLabelTagPrefix() == TEXT("Lab_Seg="));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsChangeRefusedWhileMaterialThermalTest,
    "RealisticSensors.Labels.Definition.ChangeRefusedWhileAMaterialThermalLives", TestFlags)

bool FRSLabelsChangeRefusedWhileMaterialThermalTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("SetLabelDefinition is REFUSED"), EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ChangeRefusedMaterialThermal"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    USemanticPaletteAsset* const Carla = Rig.WS->GetLabelPalette();
    USemanticPaletteAsset* Seven = SevenOnlyPalette();

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Material);
    FLabelsRig::Init(Thermal);
    if (!TestTrue(TEXT("precondition: started, and no label reader"), FLabelsRig::Started(Thermal) && !Rig.WS->HasLabelReader()))
    {
        return false;
    }
    FString Why;
    TestFalse(TEXT("while a material-mode thermal sensor built from the asset lives: refused"),
        Rig.WS->SetLabelDefinition(Seven, TEXT("Lab_Seg="), Why));
    TestTrue(TEXT("...naming it"), Why.Contains(Thermal->GetName()));
    TestTrue(TEXT("...nothing changed"), Rig.WS->GetLabelPalette() == Carla && Rig.WS->GetLabelTagPrefix() == TEXT("RS_Seg="));

    FLabelsRig::Shutdown(Thermal);
    TestTrue(TEXT("once it has gone: accepted"), Rig.WS->SetLabelDefinition(Seven, TEXT("Lab_Seg="), Why));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsConfigStatesTheWorldsTest,
    "RealisticSensors.Labels.Definition.ConfigStatesTheWorldsValues", TestFlags)

bool FRSLabelsConfigStatesTheWorldsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ConfigStatesTheWorlds"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    if (!TestTrue(TEXT("precondition: the sensor started"), FLabelsRig::Started(Seg))) { return false; }
    const TSharedPtr<FJsonObject> Semantic = ConfigObjectOf(*Seg, TEXT("semantic_config"));
    if (!TestTrue(TEXT("semantic_config is written"), Semantic.IsValid())) { return false; }
    TestEqual(TEXT("palette: the world's asset's name"), Semantic->GetStringField(TEXT("palette")), FString(TEXT("CARLA")));
    TestEqual(TEXT("class_list: the world's asset's 29 classes"), Semantic->GetArrayField(TEXT("class_list")).Num(), 29);
    TestFalse(TEXT("auto_label_on_init: not written (the setting is deleted, RS ADR-0052)"), Semantic->HasField(TEXT("auto_label_on_init")));
    TestEqual(TEXT("auto_label_tag_prefix: the world's, as stored"), Semantic->GetStringField(TEXT("auto_label_tag_prefix")),
        FString(TEXT("RS_Seg=")));
    TestEqual(TEXT("the mesh is labelled"), State(Mesh), StateOf(true, 7));

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const TSharedPtr<FJsonObject> ThermalCfg = ConfigObjectOf(*Thermal, TEXT("thermal_config"));
    TestTrue(TEXT("thermal_config.palette: the world's asset's name"),
        ThermalCfg.IsValid() && ThermalCfg->GetStringField(TEXT("palette")) == TEXT("CARLA"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsDuplicateNameLastWinsTest,
    "RealisticSensors.Labels.Definition.DuplicateClassNameLastEntryWins", TestFlags)

bool FRSLabelsDuplicateNameLastWinsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("DuplicateName"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=Twin"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    USemanticPaletteAsset* Palette = NewObject<USemanticPaletteAsset>(GetTransientPackage());
    Palette->PaletteName = TEXT("Twins");
    Palette->Classes.Reset();
    Palette->Classes.Add(FSemanticClassEntry(7, TEXT("Twin"), FColor::Red));
    Palette->Classes.Add(FSemanticClassEntry(9, TEXT("twin"), FColor::Blue));
    FString Refusal;
    if (!TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(Palette, TEXT("RS_Seg="), Refusal)))
    {
        return false;
    }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("a name listed twice resolves to its last entry"), State(Mesh), StateOf(true, 9));
    return true;
}

// ============================================================================
// Lifetime
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsNothingWithoutReaderTest,
    "RealisticSensors.Labels.Lifetime.NothingLabelledWithoutAReader", TestFlags)

bool FRSLabelsNothingWithoutReaderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("NothingWithoutReader"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* NotYet = Rig.AddSeg(TEXT("Seg"));
    FSensorInterfaceUtils::RegisterSensorWithControllers(NotYet);
    NotYet->Rescan();
    NotYet->RescanActor(Mesh->GetOwner());
    NotYet->AutoLabelActorsFromTags();
    Rig.WS->DispatchActorRescan(Mesh->GetOwner());
    Rig.WS->RescanAllSensors();
    TestEqual(TEXT("with no started reader nothing labels the mesh"), State(Mesh), StateOf(false, 0));
    TestNull(TEXT("...and the world holds no record of it"), Rig.WS->FindMeshLabel(Mesh));

    // The positive control: the sensor's start labels it.
    FLabelsRig::Init(NotYet);
    TestEqual(TEXT("the start labels it"), State(Mesh), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsFirstReaderLabelsTest,
    "RealisticSensors.Labels.Lifetime.FirstReaderLabelsFromTags", TestFlags)

bool FRSLabelsFirstReaderLabelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("FirstReader"));
    UStaticMeshComponent* ActorTag = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* ActorHidesMesh = Rig.Spawn(TEXT("RS_Seg=7"), TEXT("RS_Seg=9"));
    UStaticMeshComponent* MeshTagByName = Rig.Spawn(nullptr, TEXT("RS_Seg=Car"));
    UStaticMeshComponent* Untagged = Rig.Spawn(nullptr);
    if (!Rig.WS || !ActorTag || !ActorHidesMesh || !MeshTagByName || !Untagged) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestTrue(TEXT("the LiDAR is a reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("an actor tag labels its mesh"), State(ActorTag), StateOf(true, 7));
    TestEqual(TEXT("an actor tag hides the mesh's own"), State(ActorHidesMesh), StateOf(true, 7));
    TestEqual(TEXT("a mesh's own tag, by class name of the world's asset (CARLA Car = 14)"), State(MeshTagByName), StateOf(true, 14));
    TestEqual(TEXT("an untagged mesh is left alone"), State(Untagged), StateOf(false, 0));
    TestEqual(TEXT("the record's class"), static_cast<int32>(Rig.WS->ClassOfMesh(MeshTagByName)), 14);
    TestNull(TEXT("no record for the untagged mesh"), Rig.WS->FindMeshLabel(Untagged));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLastReaderRestoresTest,
    "RealisticSensors.Labels.Lifetime.LastReaderRestoresOriginals", TestFlags)

bool FRSLabelsLastReaderRestoresTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LastReaderRestores"));
    UStaticMeshComponent* OffWithValue = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* OnWithZero = Rig.Spawn(nullptr, TEXT("RS_Seg=9"));
    if (!Rig.WS || !OffWithValue || !OnWithZero) { AddError(TEXT("rig setup failed")); return false; }
    OffWithValue->SetCustomDepthStencilValue(3);   // custom depth off: shows nothing, not a hand label
    OnWithZero->SetRenderCustomDepth(true);

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    FLabelsRig::Init(Lidar);
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("precondition: labelled"), State(OffWithValue) + TEXT(" ") + State(OnWithZero),
        StateOf(true, 7) + TEXT(" ") + StateOf(true, 9));

    FLabelsRig::Shutdown(Lidar);
    TestEqual(TEXT("a reader leaving while another lives changes nothing"),
        State(OffWithValue) + TEXT(" ") + State(OnWithZero), StateOf(true, 7) + TEXT(" ") + StateOf(true, 9));

    FLabelsRig::Shutdown(Seg);
    TestEqual(TEXT("the last reader leaving puts the first mesh's own values back"), State(OffWithValue), StateOf(false, 3));
    TestEqual(TEXT("...and the second's"), State(OnWithZero), StateOf(true, 0));
    TestFalse(TEXT("no reader is left"), Rig.WS->HasLabelReader());
    TestNull(TEXT("...and no record"), Rig.WS->FindMeshLabel(OffWithValue));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsUntagRestoresTest,
    "RealisticSensors.Labels.Lifetime.UntagRestoresOriginalAtOnce", TestFlags)

bool FRSLabelsUntagRestoresTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("UntagRestores"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    Mesh->SetCustomDepthStencilValue(4);

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("precondition: labelled"), State(Mesh), StateOf(true, 7));

    Mesh->GetOwner()->Tags.Remove(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(Mesh->GetOwner());   // what set_actor_tags does
    TestEqual(TEXT("untagged mid-session: its own values at once (not 0)"), State(Mesh), StateOf(false, 4));
    TestEqual(TEXT("...and the record says unlabelled"), static_cast<int32>(Rig.WS->ClassOfMesh(Mesh)), 0);
    TestTrue(TEXT("...while the reader lives"), Rig.WS->IsLabelReader(Lidar));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLateSpawnTest,
    "RealisticSensors.Labels.Lifetime.LateSpawnIsLabelled", TestFlags)

bool FRSLabelsLateSpawnTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LateSpawn"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);

    UStaticMeshComponent* Late = Rig.Spawn(nullptr);   // spawned, then tagged (as a construction script would)
    if (!Late) { AddError(TEXT("could not spawn")); return false; }
    Late->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=Car")));
    TestEqual(TEXT("precondition: not labelled before the drain"), State(Late), StateOf(false, 0));
    Rig.WS->DispatchPendingRescans();   // what every capture and tick start does first
    TestEqual(TEXT("the drain of late spawns labels it"), State(Late), StateOf(true, 14));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarAloneTest,
    "RealisticSensors.Labels.Lifetime.LidarAloneLabels", TestFlags)

bool FRSLabelsLidarAloneTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LidarAlone"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    ULiDARSensor* NoLabels = Rig.AddLidar(TEXT("LidarNoLabels"));
    NoLabels->LabelConfig.bEnableSemanticLabels = false;
    FLabelsRig::Init(NoLabels);
    TestTrue(TEXT("precondition: a LiDAR with labels off starts"), FLabelsRig::Started(NoLabels));
    TestFalse(TEXT("...and is no reader"), Rig.WS->IsLabelReader(NoLabels));
    TestEqual(TEXT("...so nothing is labelled"), State(Mesh), StateOf(false, 0));

    ULiDARSensor* Labels = Rig.AddLidar(TEXT("LidarLabels"));
    FLabelsRig::Init(Labels);
    TestEqual(TEXT("a LiDAR with semantic labels alone makes the world label"), State(Mesh), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalStencilAloneTest,
    "RealisticSensors.Labels.Lifetime.ThermalStencilAloneLabels", TestFlags)

bool FRSLabelsThermalStencilAloneTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalStencilAlone"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    UThermalSensor* Material = Rig.AddThermal(TEXT("ThermalMaterial"), EThermalSourceMode::Material);
    FLabelsRig::Init(Material);
    TestTrue(TEXT("precondition: thermal in material mode starts"), FLabelsRig::Started(Material));
    TestFalse(TEXT("...and is no reader"), Rig.WS->IsLabelReader(Material));
    TestEqual(TEXT("...so nothing is labelled (no custom depth pass is added)"), State(Mesh), StateOf(false, 0));

    UThermalSensor* Stencil = Rig.AddThermal(TEXT("ThermalStencil"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Stencil);
    TestTrue(TEXT("thermal in stencil mode is a reader"), Rig.WS->IsLabelReader(Stencil));
    TestEqual(TEXT("...and alone makes the world label"), State(Mesh), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSecondReaderNoRelabelTest,
    "RealisticSensors.Labels.Lifetime.SecondReaderDoesNotRelabel", TestFlags)

bool FRSLabelsSecondReaderNoRelabelTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SecondReader"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    ULiDARSensor* First = Rig.AddLidar(TEXT("LidarFirst"));
    FLabelsRig::Init(First);
    Mesh->SetCustomDepthStencilValue(250);   // a value written on a labelled mesh behind the world's back
    ULiDARSensor* Second = Rig.AddLidar(TEXT("LidarSecond"));
    UThermalSensor* Third = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Second);
    FLabelsRig::Init(Third);
    TestTrue(TEXT("precondition: both are readers"), Rig.WS->IsLabelReader(Second) && Rig.WS->IsLabelReader(Third));
    TestEqual(TEXT("a later LiDAR's or stencil thermal's start walks nothing: the value stays"), State(Mesh), StateOf(true, 250));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSegStartPicksUpTagsTest,
    "RealisticSensors.Labels.Lifetime.SegmentationStartPicksUpChangedTags", TestFlags)

bool FRSLabelsSegStartPicksUpTagsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SegStartPicksUp"));
    UStaticMeshComponent* Retagged = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Kept = Rig.Spawn(TEXT("RS_Seg=9"));
    if (!Rig.WS || !Retagged || !Kept) { AddError(TEXT("rig setup failed")); return false; }

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(Lidar);
    FLabelsRig::Init(First);
    const float KeptId = Number(Kept);
    // Edited behind RS's back: no NotifyActorMutated, no rescan.
    Retagged->GetOwner()->Tags.Reset();
    Retagged->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=8")));
    TestEqual(TEXT("precondition: nobody was told"), State(Retagged), StateOf(true, 7));

    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("SegSecond"));
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("a segmentation sensor's start picks the edited tag up"), State(Retagged), StateOf(true, 8));
    TestEqual(TEXT("...and the world's record says so"), static_cast<int32>(Rig.WS->ClassOfMesh(Retagged)), 8);
    TestEqual(TEXT("a mesh whose tag did not change keeps its instance number"), Number(Kept), KeptId);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsGroupSensorLeavesTest,
    "RealisticSensors.Labels.Lifetime.GroupSensorLeavesItsReader", TestFlags)

bool FRSLabelsGroupSensorLeavesTest::RunTest(const FString& Parameters)
{
    // A controller-driven (Group) sensor is started by its controller's session and shut down at its EndPlay
    // (UnregisterSensorFromControllers, then ShutdownSensor -> TeardownSensor): it is a reader in between.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("GroupLeaves"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    Fx.Controller->bAutoStart = false;
    Fx.Controller->OutputPath = Rig.Root;
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"), Fx.HostActor, ESensorControlMode::Group);
    Fx.HostActor->DispatchBeginPlay();
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller started the sensor"), Lidar->IsInitialized())) { return false; }
    TestTrue(TEXT("...a reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("...so the world labels"), State(Mesh), StateOf(true, 7));

    Fx.HostActor->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
    TestFalse(TEXT("precondition: EndPlay shut it down"), Lidar->IsInitialized());
    TestFalse(TEXT("it is no reader any more"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("...and the mesh has its own values back"), State(Mesh), StateOf(false, 0));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsManualSensorLeavesTest,
    "RealisticSensors.Labels.Lifetime.ManualSensorLeavesItsReader", TestFlags)

bool FRSLabelsManualSensorLeavesTest::RunTest(const FString& Parameters)
{
    // A Manual sensor is started and shut down by its caller (ISensorInterface::ShutdownSensor -> TeardownSensor).
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ManualLeaves"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    for (int32 Kind = 0; Kind < 3; ++Kind)
    {
        UObject* S = Kind == 0 ? static_cast<UObject*>(Rig.AddLidar(TEXT("Lidar")))
                   : Kind == 1 ? static_cast<UObject*>(Rig.AddSeg(TEXT("Seg")))
                               : static_cast<UObject*>(Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil));
        FLabelsRig::Init(S);
        TestTrue(FString::Printf(TEXT("%s: a reader once started"), *S->GetName()), Rig.WS->IsLabelReader(S));
        TestEqual(FString::Printf(TEXT("%s: ...the world labels"), *S->GetName()), State(Mesh), StateOf(true, 7));
        FLabelsRig::Shutdown(S);
        TestFalse(FString::Printf(TEXT("%s: no reader after its shutdown"), *S->GetName()), Rig.WS->IsLabelReader(S));
        TestEqual(FString::Printf(TEXT("%s: ...and the mesh has its own values back"), *S->GetName()), State(Mesh), StateOf(false, 0));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInvalidComponentRetagTest,
    "RealisticSensors.Labels.Lifetime.WhollyInvalidComponentRetagUnlabels", TestFlags)

bool FRSLabelsInvalidComponentRetagTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("InvalidComponentRetag"));
    UStaticMeshComponent* Mesh = Rig.Spawn(nullptr, TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Mesh->GetOwner();
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: labelled by its own tag and registered"),
            State(Mesh) == StateOf(true, 7) && Registered.Contains(Owner))) { return false; }

    Mesh->ComponentTags.Reset();
    Mesh->ComponentTags.Add(FName(TEXT("RS_Seg=NoSuchClass")));
    Rig.WS->NotifyActorMutated(Owner);
    Seg->RescanActor(Owner);
    TestEqual(TEXT("its only component tag is no class: its own values back"), State(Mesh), StateOf(false, 0));
    TestEqual(TEXT("...and no class in the world's record"), static_cast<int32>(Rig.WS->ClassOfMesh(Mesh)), 0);
    Registered.Reset();
    Seg->GetRegisteredActors(Registered);
    TestFalse(TEXT("...and the segmentation record is closed"), Registered.Contains(Owner));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsDestroyedForgottenTest,
    "RealisticSensors.Labels.Lifetime.DestroyedActorIsForgotten", TestFlags)

bool FRSLabelsDestroyedForgottenTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("DestroyedForgotten"));
    UStaticMeshComponent* Gone = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Stays = Rig.Spawn(TEXT("RS_Seg=9"));
    if (!Rig.WS || !Gone || !Stays) { AddError(TEXT("rig setup failed")); return false; }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    if (!TestTrue(TEXT("precondition: both recorded"), Rig.WS->FindMeshLabel(Gone) && Rig.WS->FindMeshLabel(Stays))) { return false; }

    Gone->GetOwner()->Destroy();   // OnDestroyed: the world forgets the actor
    TestNull(TEXT("the destroyed actor's record goes"), Rig.WS->FindMeshLabel(Gone));
    TestEqual(TEXT("...and the other actor's stays"), static_cast<int32>(Rig.WS->ClassOfMesh(Stays)), 9);
    return true;
}

// ============================================================================
// A stencil typed by hand
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandSwitchedOffTest,
    "RealisticSensors.Labels.HandStencilled.SwitchedOffWhileAReaderLives", TestFlags)

bool FRSLabelsHandSwitchedOffTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(HandText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandSwitchedOff"));
    UStaticMeshComponent* Hand = Rig.SpawnHandStencilled(5);
    UStaticMeshComponent* Tagged = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Hand || !Tagged) { AddError(TEXT("rig setup failed")); return false; }

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("a hand-typed stencil with no tag: custom depth off, the value kept"), State(Hand), StateOf(false, 5));
    TestEqual(TEXT("...it is no label"), static_cast<int32>(Rig.WS->ClassOfMesh(Hand)), 0);
    TestEqual(TEXT("a tagged mesh beside it is labelled"), State(Tagged), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandRestoredTest,
    "RealisticSensors.Labels.HandStencilled.RestoredWhenTheLastReaderLeaves", TestFlags)

bool FRSLabelsHandRestoredTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(HandText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandRestored"));
    UStaticMeshComponent* Hand = Rig.SpawnHandStencilled(5);
    if (!Rig.WS || !Hand) { AddError(TEXT("rig setup failed")); return false; }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    USemanticSegmentationSensor* Seg = Rig.AddSeg(TEXT("Seg"));
    FLabelsRig::Init(Lidar);
    FLabelsRig::Init(Seg);
    FLabelsRig::Shutdown(Lidar);
    TestEqual(TEXT("still off while one reader lives"), State(Hand), StateOf(false, 5));
    FLabelsRig::Shutdown(Seg);
    TestEqual(TEXT("the last reader leaving switches it back on"), State(Hand), StateOf(true, 5));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandWarnsOnceTest,
    "RealisticSensors.Labels.HandStencilled.WarnsOnceWithTheCount", TestFlags)

bool FRSLabelsHandWarnsOnceTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("2 component(s) show a custom depth stencil that is not an RS label"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandWarnsOnce"));
    UStaticMeshComponent* A = Rig.SpawnHandStencilled(5);
    UStaticMeshComponent* B = Rig.SpawnHandStencilled(6);
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    RealisticSensorsTests::FTextCapture Said(HandText);

    ULiDARSensor* First = Rig.AddLidar(TEXT("LidarFirst"));
    FLabelsRig::Init(First);
    TestEqual(TEXT("the first reader's walk: one line for both meshes"), Said.Num(), 1);
    ULiDARSensor* Second = Rig.AddLidar(TEXT("LidarSecond"));
    FLabelsRig::Init(Second);
    Rig.WS->RescanAllSensors();
    TestEqual(TEXT("a second reader and a world rescan say it no more (the meshes are off already)"), Said.Num(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandTaggedLaterTest,
    "RealisticSensors.Labels.HandStencilled.TaggedLaterBecomesALabel", TestFlags)

bool FRSLabelsHandTaggedLaterTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(HandText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandTaggedLater"));
    UStaticMeshComponent* Hand = Rig.SpawnHandStencilled(5);
    if (!Rig.WS || !Hand) { AddError(TEXT("rig setup failed")); return false; }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("precondition: switched off"), State(Hand), StateOf(false, 5));

    Hand->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(Hand->GetOwner());
    TestEqual(TEXT("a tag added later labels it"), State(Hand), StateOf(true, 7));

    FLabelsRig::Shutdown(Lidar);
    TestEqual(TEXT("the leave puts the hand-typed values back"), State(Hand), StateOf(true, 5));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandNonMeshTest,
    "RealisticSensors.Labels.HandStencilled.NonMeshPrimitiveIsSwitchedOff", TestFlags)

bool FRSLabelsHandNonMeshTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("1 component(s) show a custom depth stencil that is not an RS label (first: 'HandBox'"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandNonMesh"));
    AActor* Host = Fx.World->SpawnActor<AActor>();
    if (!Rig.WS || !Host) { AddError(TEXT("rig setup failed")); return false; }
    UBoxComponent* Box = NewObject<UBoxComponent>(Host, TEXT("HandBox"));
    Host->SetRootComponent(Box);
    Box->RegisterComponent();
    Box->SetRenderCustomDepth(true);
    Box->SetCustomDepthStencilValue(9);
    UBoxComponent* Zero = NewObject<UBoxComponent>(Host, TEXT("ZeroBox"));
    Zero->SetupAttachment(Box);
    Zero->RegisterComponent();
    Zero->SetRenderCustomDepth(true);   // shows custom depth with stencil 0: unlabelled in every picture already
    auto StateOfPrimitive = [](const UPrimitiveComponent* P)
    {
        return FString::Printf(TEXT("depth=%d stencil=%d"), P->bRenderCustomDepth ? 1 : 0, P->CustomDepthStencilValue);
    };

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("a box with a stencil typed by hand: custom depth off while a reader lives, the value kept"),
        StateOfPrimitive(Box), StateOf(false, 9));
    TestEqual(TEXT("a box that shows stencil 0 is left alone"), StateOfPrimitive(Zero), StateOf(true, 0));
    FLabelsRig::Shutdown(Lidar);
    TestEqual(TEXT("the last reader leaving switches it back on"), StateOfPrimitive(Box), StateOf(true, 9));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandNonMeshAgainTest,
    "RealisticSensors.Labels.HandStencilled.NonMeshPrimitiveSwitchedOnAgainIsSwitchedOffAtTheNextWalk", TestFlags)

bool FRSLabelsHandNonMeshAgainTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("custom depth stencil"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("HandNonMeshAgain"));
    AActor* Host = Fx.World->SpawnActor<AActor>();
    if (!Rig.WS || !Host) { AddError(TEXT("rig setup failed")); return false; }
    UBoxComponent* Box = NewObject<UBoxComponent>(Host, TEXT("HandBoxAgain"));
    Host->SetRootComponent(Box);
    Box->RegisterComponent();
    Box->SetRenderCustomDepth(true);
    Box->SetCustomDepthStencilValue(9);
    auto StateOfPrimitive = [](const UPrimitiveComponent* P)
    {
        return FString::Printf(TEXT("depth=%d stencil=%d"), P->bRenderCustomDepth ? 1 : 0, P->CustomDepthStencilValue);
    };

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestEqual(TEXT("precondition: switched off while a reader lives"), StateOfPrimitive(Box), StateOf(false, 9));
    Box->SetRenderCustomDepth(true);   // its host's own code (a highlight, say)
    Rig.WS->RescanAllSensors();        // a walk that meets it
    TestEqual(TEXT("the next walk switches it off again"), StateOfPrimitive(Box), StateOf(false, 9));
    FLabelsRig::Shutdown(Lidar);
    TestEqual(TEXT("the last reader leaving switches it back on"), StateOfPrimitive(Box), StateOf(true, 9));
    return true;
}

// ============================================================================
// Readers
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalMaterialFollowsTagEditTest,
    "RealisticSensors.Labels.Readers.ThermalMaterialClassFollowsATagEdit", TestFlags)

bool FRSLabelsThermalMaterialFollowsTagEditTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalMaterialTagEdit"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Mesh->GetOwner();
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Material);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);   // in the world's list: the dispatch reaches it
    FLabelsRig::Init(Thermal);
    TestEqual(TEXT("no reader: the class from the tag"), static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 7);

    Owner->Tags = { FName(TEXT("RS_Seg=9")) };
    Rig.WS->NotifyActorMutated(Owner);   // dispatched to the sensor's RescanActor
    TestEqual(TEXT("a tag edit reaches the kept class through the sensor's rescan"), static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 9);

    // A sensor not told of edits: the world's generation carries it, read once per capture. Each half reads the class
    // first at the generation of the moment (as a capture would), so only the edit can move it.
    Thermal->GetCommonSettings().RescanPolicy = ERescanPolicy::Manual;
    Thermal->RefreshMaterialClasses();   // what each capture does first
    if (!TestEqual(TEXT("precondition: the kept class before the edit"), static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 9)) { return false; }
    Owner->Tags = { FName(TEXT("RS_Seg=10")) };
    Rig.WS->NotifyActorMutated(Owner);   // no label reader lives: the world labels nothing
    Thermal->RefreshMaterialClasses();
    TestEqual(TEXT("...through the world's generation with no label reader alive, when the sensor is not told"),
        static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 10);

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    Thermal->RefreshMaterialClasses();
    if (!TestEqual(TEXT("precondition: the kept class after the reader's start"), static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 10)) { return false; }
    Owner->Tags = { FName(TEXT("RS_Seg=8")) };
    Rig.WS->NotifyActorMutated(Owner);
    Thermal->RefreshMaterialClasses();
    TestEqual(TEXT("...and through the world's labels while a reader lives, when the sensor is not told"),
        static_cast<int32>(Thermal->MaterialClassOf(Mesh)), 8);
    return true;
}

// ============================================================================
// Numbers
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSecondSensorReadsIdsTest,
    "RealisticSensors.Labels.Numbers.SecondSensorReadsTheFirstsIds", TestFlags)

bool FRSLabelsSecondSensorReadsIdsTest::RunTest(const FString& Parameters)
{
    // The testbed's L00_Labels second_sensor_agrees_with_first in small: an actor untagged, then a second sensor.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SecondSensor"));
    TArray<UStaticMeshComponent*> Meshes = { Rig.Spawn(TEXT("RS_Seg=7")), Rig.Spawn(TEXT("RS_Seg=7")), Rig.Spawn(TEXT("RS_Seg=9")) };
    if (!Rig.WS || Meshes.Contains(nullptr)) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(First);
    // The mesh numbered first loses its tag: a sensor that numbered by itself would give every later mesh another number.
    Meshes.Sort([](const UStaticMeshComponent& A, const UStaticMeshComponent& B) { return Number(&A) < Number(&B); });
    TArray<float> Ids;
    for (const UStaticMeshComponent* M : Meshes) { Ids.Add(Number(M)); }
    if (!TestTrue(FString::Printf(TEXT("precondition: the first sensor's start numbered the three meshes 1, 2, 3 (got %g %g %g)"),
            Ids[0], Ids[1], Ids[2]), Ids[0] == 1.0f && Ids[1] == 2.0f && Ids[2] == 3.0f)) { return false; }
    AActor* Untagged = Meshes[0]->GetOwner();
    Untagged->Tags.Reset();
    Rig.WS->NotifyActorMutated(Untagged);   // what set_actor_tags does; no world rescan

    USemanticSegmentationSensor* Second = Rig.AddWithInstances(TEXT("SegSecond"));
    FLabelsRig::Init(Second);
    TestEqual(TEXT("the second sensor records the two meshes still labelled"), Second->GetInstanceMap().Num(), 2);
    for (int32 i = 1; i < Meshes.Num(); ++i)
    {
        const UStaticMeshComponent* M = Meshes[i];
        const FString Who = M->GetOwner()->GetName();
        TestEqual(FString::Printf(TEXT("%s keeps its number after the second start"), *Who), Number(M), Ids[i]);
        const uint32 Id = static_cast<uint32>(Ids[i]);
        for (const USemanticSegmentationSensor* S : { First, Second })
        {
            const FInstanceInfo* Info = S->GetInstanceMap().Find(Id);
            const FSegActorInfo* Actor = Info ? S->ActorMap.Find(Info->ActorID) : nullptr;
            TestTrue(FString::Printf(TEXT("%s: %s's record of number %u names %s, class %d"), *S->GetName(), *Who, Id, *Who,
                    static_cast<int32>(Rig.WS->ClassOfMesh(M))),
                Actor && Actor->ActorName == Who && Info->ClassID == Rig.WS->ClassOfMesh(M));
        }
    }
    TestFalse(TEXT("the second sensor has no record of the untagged mesh's number"),
        Second->GetInstanceMap().Contains(static_cast<uint32>(Ids[0])));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsTrackedGoWithLastInstanceReaderTest,
    "RealisticSensors.Labels.Numbers.TrackedComponentsGoWithTheLastInstanceReader", TestFlags)

bool FRSLabelsTrackedGoWithLastInstanceReaderTest::RunTest(const FString& Parameters)
{
    // RS ADR-0052 decision 14's sweep: the world's registrations for numbers go at once (here with no recording running;
    // inside one: TrackedComponentsGoAtOnceInsideARecording); a host's own stays. The number is the world's record alone:
    // the mesh's custom primitive data is never written.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("TrackedGo"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Mesh->GetOwner();
    USceneComponent* HostPart = NewObject<USceneComponent>(Owner, TEXT("HostPart"));
    HostPart->SetupAttachment(Owner->GetRootComponent());
    Owner->AddInstanceComponent(HostPart);
    HostPart->RegisterComponent();
    Rig.WS->RegisterTrackedComponent(Owner, HostPart, 900);
    const auto TrackedId = [&Rig, Owner](const USceneComponent* Component) -> int64
    {
        const FTrackedComponentSet* Set = Rig.WS->TrackedComponents.Find(Owner);
        const FTrackedComponent* Found = Set ? Set->Components.FindByPredicate(
            [Component](const FTrackedComponent& C) { return C.Component.Get() == Component; }) : nullptr;
        return Found ? static_cast<int64>(Found->InstanceID) : -1;
    };

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const float Id = Number(Mesh);
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered (got %g) and tracked under it (got %lld)"), Id, TrackedId(Mesh)),
            Id > 0.0f && TrackedId(Mesh) == static_cast<int64>(Id))) { return false; }
    if (!TestFalse(TEXT("precondition: no recording runs"), Rig.WS->IsRecording())) { return false; }
    TestEqual(TEXT("the numbered mesh carries no custom primitive data (nothing reads it)"),
        Mesh->GetCustomPrimitiveData().Data.Num(), 0);

    FLabelsRig::Shutdown(Seg);
    TestFalse(TEXT("precondition: no reader is left"), Rig.WS->HasLabelReader());
    TestEqual(TEXT("the labels went back"), State(Mesh), StateOf(false, 0));
    TestEqual(TEXT("the world's registration of the mesh went at once"), TrackedId(Mesh), static_cast<int64>(-1));
    TestEqual(TEXT("the host's own registration stays, under its own id"), TrackedId(HostPart), static_cast<int64>(900));

    USemanticSegmentationSensor* Again = Rig.AddWithInstances(TEXT("SegAgain"));
    FLabelsRig::Init(Again);
    const float IdAgain = Number(Mesh);
    TestTrue(FString::Printf(TEXT("a new sensor with instances registers the mesh again under its number (%g; got %lld)"),
            IdAgain, TrackedId(Mesh)),
        IdAgain > 0.0f && TrackedId(Mesh) == static_cast<int64>(IdAgain));
    TestEqual(TEXT("...beside the host's"), TrackedId(HostPart), static_cast<int64>(900));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsTrackedGoInsideRecordingTest,
    "RealisticSensors.Labels.Numbers.TrackedComponentsGoAtOnceInsideARecording", TestFlags)

bool FRSLabelsTrackedGoInsideRecordingTest::RunTest(const FString& Parameters)
{
    // The sweep is made when the last instance reader leaves, inside the world recorder's recording too: TrackedActors
    // lists each written part in its next frame (RealisticSensors.TrackedActors.Removed.NumberingStoppedInsideARecordingIsListed),
    // so it is no longer held back to the recording's end as RS ADR-0052 decision 14 first had it.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("TrackedOwed"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Mesh->GetOwner();
    const auto TrackedId = [&Rig, Owner, Mesh]() -> int64
    {
        const FTrackedComponentSet* Set = Rig.WS->TrackedComponents.Find(Owner);
        const FTrackedComponent* Found = Set ? Set->Components.FindByPredicate(
            [Mesh](const FTrackedComponent& C) { return C.Component.Get() == Mesh; }) : nullptr;
        return Found ? static_cast<int64>(Found->InstanceID) : -1;
    };
    USensorWorldSubsystem* WS = Rig.WS;
    ON_SCOPE_EXIT { if (WS->IsRecording()) { WS->StopRecording(); } };
    if (!TestTrue(TEXT("precondition: the world's recording started"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("Owed"), Rig.Root))) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const float Id = Number(Mesh);
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered (got %g) and tracked under it (got %lld)"), Id, TrackedId()),
            Id > 0.0f && TrackedId() == static_cast<int64>(Id))) { return false; }

    FLabelsRig::Shutdown(Seg);
    TestFalse(TEXT("precondition: no reader is left"), WS->HasLabelReader());
    TestTrue(TEXT("precondition: the recording still runs"), WS->IsRecording());
    TestEqual(TEXT("the world's registration of the mesh went at once, while the recording runs"), TrackedId(),
        static_cast<int64>(-1));

    WS->StopRecording();
    TestEqual(TEXT("...and it does not come back when the recording ends"), TrackedId(), static_cast<int64>(-1));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsTrackedHostRegistrationKeptTest,
    "RealisticSensors.Labels.Numbers.TrackedComponentsAHostRegisteredAreKept", TestFlags)

bool FRSLabelsTrackedHostRegistrationKeptTest::RunTest(const FString& Parameters)
{
    // RS ADR-0052 decision 14: a component a host registered is the host's. The number shows while its mesh carries
    // one; when the number goes, the host's id comes back and the entry stays. Both orders: the host first (Early), the
    // numbering first (Late).
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("TrackedHost"));
    UStaticMeshComponent* Early = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Late = Rig.Spawn(TEXT("RS_Seg=8"));
    if (!Rig.WS || !Early || !Late) { AddError(TEXT("rig setup failed")); return false; }
    const auto IdOf = [&Rig](const UStaticMeshComponent* Mesh) -> int64
    {
        const FTrackedComponentSet* Set = Rig.WS->TrackedComponents.Find(Mesh->GetOwner());
        const FTrackedComponent* Found = Set ? Set->Components.FindByPredicate(
            [Mesh](const FTrackedComponent& C) { return C.Component.Get() == Mesh; }) : nullptr;
        return Found ? static_cast<int64>(Found->InstanceID) : -1;
    };
    const auto Number = [&Rig](const UStaticMeshComponent* Mesh) { return static_cast<int64>(Rig.WS->InstanceIDOfMesh(Mesh)); };

    Rig.WS->RegisterTrackedComponent(Early->GetOwner(), Early, 900);
    TestEqual(TEXT("Early: a host's registration before any reader holds the host's id"), IdOf(Early), static_cast<int64>(900));
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    if (!TestTrue(TEXT("precondition: both meshes numbered"), Number(Early) > 0 && Number(Late) > 0)) { return false; }
    TestEqual(TEXT("Early: numbered, the entry shows its number"), IdOf(Early), Number(Early));
    Rig.WS->RegisterTrackedComponent(Late->GetOwner(), Late, 901);
    TestEqual(TEXT("Late: a host's registration of a numbered mesh, the number still shows"), IdOf(Late), Number(Late));

    Rig.WS->RescanAllSensors();   // a world rescan: the world numbers again from 1
    TestTrue(TEXT("precondition: still numbered after the renumbering"), Number(Early) > 0 && Number(Late) > 0);
    TestEqual(TEXT("Early: after the renumbering, its number"), IdOf(Early), Number(Early));
    TestEqual(TEXT("Late: after the renumbering, its number"), IdOf(Late), Number(Late));

    FLabelsRig::Shutdown(Seg);
    if (!TestFalse(TEXT("precondition: no world recording runs"), Rig.WS->IsRecording())) { return false; }
    TestEqual(TEXT("Early: the last reader left, the entry is back on the host's id"), IdOf(Early), static_cast<int64>(900));
    TestEqual(TEXT("Late: the last reader left, the entry is back on the host's id"), IdOf(Late), static_cast<int64>(901));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRelabelKeepsLiveNumberTest,
    "RealisticSensors.Labels.Numbers.RelabelKeepsALiveNumber", TestFlags)

bool FRSLabelsRelabelKeepsLiveNumberTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("RelabelKeeps"));
    UStaticMeshComponent* Hot = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Hot) { AddError(TEXT("rig setup failed")); return false; }

    // A stencil thermal that is not told of tag edits: its private number survives the world's relabel. (Since the
    // one-draw kind went (RS ADR-0052) a private number is the only number that rests in a stencil.)
    Hot->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    Thermal->GetCommonSettings().RescanPolicy = ERescanPolicy::Manual;
    FLabelsRig::Init(Thermal);
    const int32 Private = Hot->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: a private number (%d)"), Private), Private > 28)) { return false; }
    Hot->GetOwner()->Tags.Add(FName(TEXT("Unrelated")));
    Rig.WS->NotifyActorMutated(Hot->GetOwner());
    TestEqual(TEXT("thermal: the world's relabel keeps the private number"), State(Hot), StateOf(true, Private));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPrivateSurvivesSegStartTest,
    "RealisticSensors.Labels.Numbers.PrivateNumberSurvivesASegmentationStart", TestFlags)

bool FRSLabelsPrivateSurvivesSegStartTest::RunTest(const FString& Parameters)
{
    // The testbed's L00_Labels thermal_same_whichever_started_first in small: thermal first, segmentation after.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PrivateSurvives"));
    UStaticMeshComponent* Hot = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Hot) { AddError(TEXT("rig setup failed")); return false; }
    Hot->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const int32 Private = Hot->CustomDepthStencilValue;
    const FRsMeshLabel* Rec = Rig.WS->FindMeshLabel(Hot);
    if (!TestTrue(FString::Printf(TEXT("precondition: the override took a private number from the world (%s)"), *State(Hot)),
            Hot->bRenderCustomDepth && Private > 28 && Rec && Rec->PrivateStencil == Private)) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("a start of a sensor with instances keeps the private number"), State(Hot), StateOf(true, Private));
    Seg->Rescan();   // relabels the whole world from tags
    TestEqual(TEXT("...and so does its rescan"), State(Hot), StateOf(true, Private));
    TestEqual(TEXT("the private number reads as the mesh's class"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[Private]), 7);

    FLabelsRig::Shutdown(Thermal);
    TestEqual(TEXT("thermal leaving puts the class back while the segmentation sensor stays"), State(Hot), StateOf(true, 7));
    TestEqual(TEXT("...and the number reads as itself again"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[Private]), Private);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalOnlyTaggedLaterTest,
    "RealisticSensors.Labels.Lifetime.ThermalOnlyMeshTaggedLaterRestoresItsTrueOriginal", TestFlags)

bool FRSLabelsThermalOnlyTaggedLaterTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalOnlyTaggedLater"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Thermal=45"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    Mesh->SetCustomDepthStencilValue(3);   // custom depth off: its own values, shown nowhere
    const FString Before = State(Mesh);

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const int32 Private = Mesh->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: a thermal-only mesh carries a private number (%s)"), *State(Mesh)),
            Mesh->bRenderCustomDepth && Private > 28)) { return false; }
    TestEqual(TEXT("...and is unlabelled"), static_cast<int32>(Rig.WS->ClassOfMesh(Mesh)), 0);

    Mesh->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(Mesh->GetOwner());
    Thermal->RescanActor(Mesh->GetOwner());
    TestEqual(TEXT("labelled later, the private number stays"), State(Mesh), StateOf(true, Private));
    TestEqual(TEXT("...and the mesh's class is the tag's"), static_cast<int32>(Rig.WS->ClassOfMesh(Mesh)), 7);

    FLabelsRig::Shutdown(Thermal);
    TestFalse(TEXT("precondition: no reader is left"), Rig.WS->HasLabelReader());
    TestEqual(TEXT("every reader gone: the values it had before any sensor"), State(Mesh), Before);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSameActorIdsTest,
    "RealisticSensors.Labels.Numbers.TwoSensorsExportTheSameActorIds", TestFlags)

bool FRSLabelsSameActorIdsTest::RunTest(const FString& Parameters)
{
    // The actor spawned between the two starts sorts first by name: a sensor that numbered actors by itself, in name
    // order, gave it 1 where the first sensor had given it the next id.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SameActorIds"));
    UStaticMeshComponent* B = Rig.SpawnNamed(TEXT("LabelsIdB"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* C = Rig.SpawnNamed(TEXT("LabelsIdC"), TEXT("RS_Seg=9"));
    if (!Rig.WS || !B || !C) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(First);
    UStaticMeshComponent* A = Rig.SpawnNamed(TEXT("LabelsIdA"), TEXT("RS_Seg=8"));
    if (!A) { AddError(TEXT("could not spawn")); return false; }
    First->RescanActor(A->GetOwner());   // the late spawn, as the world's dispatch hands it on
    USemanticSegmentationSensor* Second = Rig.AddWithInstances(TEXT("SegSecond"));
    FLabelsRig::Init(Second);

    const auto IdsOf = [](const USemanticSegmentationSensor* S)
    {
        TMap<FString, uint32> Ids;
        for (const TPair<uint32, FSegActorInfo>& Pair : S->ActorMap) { Ids.Add(Pair.Value.ActorName, Pair.Key); }
        return Ids;
    };
    const TMap<FString, uint32> FirstIds = IdsOf(First);
    const TMap<FString, uint32> SecondIds = IdsOf(Second);
    TestTrue(TEXT("one sensor's own sequence, as before: name order from 1, the late spawn next"),
        FirstIds.FindRef(TEXT("LabelsIdB")) == 1 && FirstIds.FindRef(TEXT("LabelsIdC")) == 2 && FirstIds.FindRef(TEXT("LabelsIdA")) == 3);
    TestEqual(TEXT("the second sensor records the three actors"), SecondIds.Num(), 3);
    for (const TCHAR* Who : { TEXT("LabelsIdA"), TEXT("LabelsIdB"), TEXT("LabelsIdC") })
    {
        TestEqual(FString::Printf(TEXT("%s: the same actor id in both maps"), Who),
            static_cast<int32>(SecondIds.FindRef(Who)), static_cast<int32>(FirstIds.FindRef(Who)));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsTwoSessionStartsOneIdTest,
    "RealisticSensors.Labels.Numbers.TwoSessionStartsNameAnActorByOneId", TestFlags)

bool FRSLabelsTwoSessionStartsOneIdTest::RunTest(const FString& Parameters)
{
    // The second sensor's session start made the world forget the untagged actor's numbers; the first sensor, whose
    // session runs on, kept its own record and reopened it under the id it held, while the second was handed a new one.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("TwoSessionStarts"));
    UStaticMeshComponent* X = Rig.SpawnNamed(TEXT("SessionsX"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* Y = Rig.SpawnNamed(TEXT("SessionsY"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !X || !Y) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = X->GetOwner();
    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(First);
    static_cast<ISensorInterface*>(First)->OnRecordingSessionStarted();   // the first owner's session
    const uint32 InstanceBefore = static_cast<uint32>(Number(X));

    Owner->Tags.Reset();
    Rig.WS->NotifyActorMutated(Owner);   // set_actor_tags: untagged in the first session
    USemanticSegmentationSensor* Second = Rig.AddWithInstances(TEXT("SegSecond"));
    FLabelsRig::Init(Second);
    static_cast<ISensorInterface*>(Second)->OnRecordingSessionStarted();   // the second owner's session, the first's runs on
    Owner->Tags = { FName(TEXT("RS_Seg=7")) };
    Rig.WS->NotifyActorMutated(Owner);   // retagged

    const auto IdOf = [](const USemanticSegmentationSensor* S, const TCHAR* Who)
    {
        for (const TPair<uint32, FSegActorInfo>& Pair : S->ActorMap)
        {
            if (Pair.Value.ActorName == Who && Pair.Value.bActive) { return Pair.Key; }
        }
        return 0u;
    };
    const uint32 FirstId = IdOf(First, TEXT("SessionsX")), SecondId = IdOf(Second, TEXT("SessionsX"));
    if (!TestTrue(FString::Printf(TEXT("precondition: both sensors hold the retagged actor (%u, %u)"), FirstId, SecondId), FirstId != 0 && SecondId != 0))
    {
        return false;
    }
    TestEqual(TEXT("both maps name the actor by one actor id"), static_cast<int32>(SecondId), static_cast<int32>(FirstId));
    TestEqual(TEXT("...the one the first sensor's session gave it"), static_cast<int32>(FirstId), 1);
    const uint32 Instance = static_cast<uint32>(Number(X));
    TestTrue(FString::Printf(TEXT("...and its mesh by one instance id, the one it had (%u, was %u), in both maps"), Instance, InstanceBefore),
        Instance == InstanceBefore && First->GetInstanceMap().Contains(Instance) && Second->GetInstanceMap().Contains(Instance));
    TestEqual(TEXT("the other actor too"), static_cast<int32>(IdOf(Second, TEXT("SessionsY"))), static_cast<int32>(IdOf(First, TEXT("SessionsY"))));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPrivateFollowsClassTest,
    "RealisticSensors.Labels.Numbers.PrivateNumberFollowsAClassChange", TestFlags)

bool FRSLabelsPrivateFollowsClassTest::RunTest(const FString& Parameters)
{
    // Read through what a frame copies at its capture (the class picture's tables), on every route a class changes by.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PrivateFollowsClass"));
    UStaticMeshComponent* Hot = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Cold = Rig.Spawn(TEXT("RS_Thermal=30"));   // a thermal override alone: unlabelled
    if (!Rig.WS || !Hot || !Cold) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Hot->GetOwner();
    Owner->Tags.Add(FName(TEXT("RS_Thermal=45")));

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const int32 P = Hot->CustomDepthStencilValue;
    const int32 Q = Cold->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: two private numbers (%d, %d)"), P, Q), P > 28 && Q > 28 && P != Q)) { return false; }
    const auto PictureClass = [Seg](int32 Stencil)
    {
        FSegFrameTables Tables;
        Seg->BuildFrameTables(Tables);
        return static_cast<int32>(Tables.ClassOfStencil[Stencil]);
    };
    const auto Retag = [Owner](const TCHAR* Label) { Owner->Tags = { FName(Label), FName(TEXT("RS_Thermal=45")) }; };
    TestEqual(TEXT("at the start the private number reads as the mesh's class"), PictureClass(P), 7);

    Retag(TEXT("RS_Seg=8"));
    Rig.WS->NotifyActorMutated(Owner);   // set_actor_tags' route
    TestEqual(TEXT("set_actor_tags: the mesh keeps its private number"), State(Hot), StateOf(true, P));
    TestEqual(TEXT("...which reads as the new class"), PictureClass(P), 8);

    Retag(TEXT("RS_Seg=9"));   // edited without telling RS
    Rig.WS->RescanAllSensors();
    TestEqual(TEXT("a silent edit and rescan_world: the new class"), PictureClass(P), 9);

    Retag(TEXT("RS_Seg=10"));
    USemanticSegmentationSensor* Later = Rig.AddSeg(TEXT("SegLater"));
    FLabelsRig::Init(Later);
    TestEqual(TEXT("a silent edit and a segmentation start: the new class"), PictureClass(P), 10);
    TestEqual(TEXT("...thermal's stencil_allocations says the mesh's class"), OriginalStencilOf(*Thermal, P), 10);

    Cold->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(Cold->GetOwner());
    TestEqual(TEXT("a thermal-only mesh tagged later: its private number reads as its class"), PictureClass(Q), 7);
    TestEqual(TEXT("...and thermal's stencil_allocations says so"), OriginalStencilOf(*Thermal, Q), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsOverrideFallbackTest,
    "RealisticSensors.Labels.Numbers.OverrideFallbackIsTheActorsClass", TestFlags)

bool FRSLabelsOverrideFallbackTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("OverrideFallback"));
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    // Meshes [tagged 7, untagged]; the override names a temperature only.
    UStaticMeshComponent* A = Rig.Spawn(TEXT("RS_Thermal=45"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* B = Rig.AddMesh(A, TEXT("Untagged"));
    if (!A || !B) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const FRsMeshLabel* Rec = Rig.WS->FindMeshLabel(A);
    const int32 Number = Rec ? Rec->PrivateStencil : 0;
    if (!TestTrue(FString::Printf(TEXT("precondition: the tagged mesh rests on its private number, class 7 (%s)"), *State(A)),
            Number != 0 && A->CustomDepthStencilValue == Number && Rig.WS->GetLabelTables().ClassOfStencil[Number] == 7))
    {
        return false;
    }
    const FRSThermalLabelsTestAccess::FValues Values = FRSThermalLabelsTestAccess::Next(Thermal, Number);
    TestEqual(TEXT("the number reads the override's temperature"), Values.Temperature, 45.0f);
    TestEqual(TEXT("...and, with none in the tag, the emissivity of its mesh's class (7)"), Values.Emissivity, 0.50f);
    TestEqual(TEXT("...and its absorptivity"), Values.SolarAbsorptivity, 0.30f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsStencilOverrideGrammarTest,
    "RealisticSensors.Labels.Numbers.StencilOverrideReadsTheTagGrammar", TestFlags)

bool FRSLabelsStencilOverrideGrammarTest::RunTest(const FString& Parameters)
{
    // Stencil mode had a parser of its own that took Atof of the first three parts: `temp=26`, `eps=0.5` and `abc` each
    // pinned the actor at 0 degC with no word in the log.
    AddExpectedErrorPlain(TEXT("is not a number"), EAutomationExpectedErrorFlags::Contains, 0);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("StencilOverrideGrammar"));
    USemanticPaletteAsset* Palette = ThermalPalette();   // class 8: fixed 30 C, e 0.70, a 0.60
    Palette->Classes[2].Thermal.bFixedTemperature = false;   // class 9: not fixed, e 0.80, a 0.90
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(Palette, TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    const FMaterialThermal Skin = GetThermalPresetProperties(EThermalMaterialPreset::Skin);
    const FMaterialThermal Concrete = GetThermalPresetProperties(EThermalMaterialPreset::Concrete);
    if (!TestTrue(TEXT("precondition: Skin fixes a temperature, Concrete does not"), Skin.bFixedTemperature && !Concrete.bFixedTemperature)) { return false; }

    // Undrawn: the keys the log names as ones stencil mode cannot draw.
    struct FCase { const TCHAR* Tag; int32 Class; bool bOverride; bool bFixed; float T; float Eps; float Alpha; const TCHAR* Undrawn; UStaticMeshComponent* Mesh = nullptr; };
    FCase Cases[] = {
        { TEXT("temp=26"), 8, true, true, 26.0f, 0.70f, 0.60f, nullptr },
        { TEXT("fixed=-20"), 9, true, true, -20.0f, 0.80f, 0.90f, nullptr },
        { TEXT("26"), 8, true, true, 26.0f, 0.70f, 0.60f, nullptr },
        { TEXT("-5"), 8, true, true, -5.0f, 0.70f, 0.60f, nullptr },
        { TEXT("45,0.9,0.8"), 8, true, true, 45.0f, 0.90f, 0.80f, nullptr },
        { TEXT("eps=0.5"), 8, true, true, 30.0f, 0.50f, 0.60f, nullptr },    // the class's temperature, fixed as the class is
        { TEXT("eps=0.5"), 9, true, false, 50.0f, 0.50f, 0.90f, nullptr },   // ...and not fixed as the class is not
        { TEXT("temp=26,eps=0.5"), 8, true, true, 26.0f, 0.50f, 0.60f, nullptr },
        { TEXT("temp=abc,eps=0.5"), 8, true, true, 30.0f, 0.50f, 0.60f, nullptr },
        { TEXT("Skin"), 8, true, true, Skin.FixedTemperature_C, Skin.Emissivity, Skin.SolarAbsorptivity, nullptr },
        { TEXT("Concrete"), 8, true, false, Concrete.FixedTemperature_C, Concrete.Emissivity, Concrete.SolarAbsorptivity, nullptr },
        { TEXT("Concrete,temp=26"), 8, true, true, 26.0f, Concrete.Emissivity, Concrete.SolarAbsorptivity, nullptr },
        { TEXT("26,1,0,curv=0,noiseamp=0"), 8, true, true, 26.0f, 1.0f, 0.0f, TEXT("`curv, noiseamp`") },
        { TEXT("26,tau=fast"), 8, true, true, 26.0f, 0.70f, 0.60f, TEXT("`tau`") },
        // nothing stencil mode can draw: as if untagged, the class's own values
        { TEXT("abc"), 8, false, true, 30.0f, 0.70f, 0.60f, nullptr },
        { TEXT("Concret"), 8, false, true, 30.0f, 0.70f, 0.60f, nullptr },
        { TEXT("offset=15"), 8, false, true, 30.0f, 0.70f, 0.60f, TEXT("`offset`") },
    };
    for (FCase& C : Cases)
    {
        C.Mesh = Rig.Spawn(*FString::Printf(TEXT("RS_Seg=%d"), C.Class));
        if (!C.Mesh) { AddError(TEXT("rig setup failed")); return false; }
        C.Mesh->GetOwner()->Tags.Add(FName(*(FString(TEXT("RS_Thermal=")) + C.Tag)));
    }
    RsNameTestHelpers::FLineCapture Told({ TEXT("stencil mode cannot draw") });
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    Thermal->Rescan();   // a second reading of the same tags says nothing again

    for (const FCase& C : Cases)
    {
        const FString What = FString::Printf(TEXT("RS_Thermal=%s on class %d"), C.Tag, C.Class);
        const AActor* Actor = C.Mesh->GetOwner();
        TestEqual(What + TEXT(": an override"), FRSThermalLabelsTestAccess::HoldsOverride(Thermal, Actor), C.bOverride);
        const FRsMeshLabel* Rec = Rig.WS->FindMeshLabel(C.Mesh);
        TestEqual(What + TEXT(": a private number"), Rec && Rec->PrivateStencil != 0, C.bOverride);
        const FRSThermalLabelsTestAccess::FValues V = FRSThermalLabelsTestAccess::Next(Thermal, C.Mesh->CustomDepthStencilValue);
        TestEqual(What + TEXT(": its temperature"), V.Temperature, C.T);
        TestEqual(What + TEXT(": fixed"), V.bFixed, C.bFixed);
        TestEqual(What + TEXT(": its emissivity"), V.Emissivity, C.Eps);
        TestEqual(What + TEXT(": its absorptivity"), V.SolarAbsorptivity, C.Alpha);
        TArray<FString> Lines = Told.Lines.FilterByPredicate([Actor](const FString& L) { return L.Contains(FString::Printf(TEXT("'%s'"), *Actor->GetName())); });
        TestEqual(What + TEXT(": lines that name a key stencil mode cannot draw"), Lines.Num(), C.Undrawn ? 1 : 0);
        if (C.Undrawn && Lines.Num() > 0)
        {
            TestTrue(FString::Printf(TEXT("%s: the line names %s (it says: %s)"), *What, C.Undrawn, *Lines[0]), Lines[0].Contains(C.Undrawn));
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPrivateSkipsTaggedClassTest,
    "RealisticSensors.Labels.Numbers.PrivateNumberSkipsATaggedClassOutsideTheAsset", TestFlags)

bool FRSLabelsPrivateSkipsTaggedClassTest::RunTest(const FString& Parameters)
{
    // A mesh tagged with a bare-number class outside the data asset (254) that wears its own private number shows no
    // 254 any more; the next private number handed out must still skip 254 (the class comes back when the override
    // goes). Read from the live stencils, 254 was free and handed out (RS ADR-0052 decision 11, the dated line).
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PrivateSkipsClass"));
    UStaticMeshComponent* Tagged = Rig.Spawn(TEXT("RS_Thermal=45"), TEXT("RS_Seg=254"));
    UStaticMeshComponent* Later = Rig.Spawn(nullptr);
    if (!Rig.WS || !Tagged || !Later) { AddError(TEXT("rig setup failed")); return false; }
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);   // in the world's list: the dispatch reaches it
    FLabelsRig::Init(Thermal);
    const FRsMeshLabel* TaggedRec = Rig.WS->FindMeshLabel(Tagged);
    if (!TestTrue(FString::Printf(TEXT("precondition: the tagged mesh, class 254, wears private number 255 (%s)"), *State(Tagged)),
            TaggedRec && TaggedRec->bTagged && TaggedRec->ClassID == 254 && TaggedRec->PrivateStencil == 255
            && Tagged->CustomDepthStencilValue == 255)) { return false; }

    Later->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=30")));
    Rig.WS->NotifyActorMutated(Later->GetOwner());   // set_actor_tags' route: thermal asks for a private number
    const FRsMeshLabel* LaterRec = Rig.WS->FindMeshLabel(Later);
    if (!TestTrue(FString::Printf(TEXT("precondition: the later mesh wears a private number (%s)"), *State(Later)),
            LaterRec && LaterRec->PrivateStencil != 0)) { return false; }
    TestNotEqual(TEXT("the later private number is not 254, the tagged mesh's class"), static_cast<int32>(LaterRec->PrivateStencil), 254);
    TestEqual(TEXT("...it is the first free one below: 253"), static_cast<int32>(LaterRec->PrivateStencil), 253);
    TestEqual(TEXT("...read as class 0 (a thermal-only mesh)"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[LaterRec->PrivateStencil]), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPrivateGivenBackTest,
    "RealisticSensors.Labels.Numbers.PrivateNumberGivenBackGoesToAnotherOverride", TestFlags)

bool FRSLabelsPrivateGivenBackTest::RunTest(const FString& Parameters)
{
    // Private numbers are reused (255 down, the first free): an override removed by a told tag edit gives its number
    // back, the number goes to another actor's override, and that actor reads its own override, never the old one.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PrivateGivenBack"));
    UStaticMeshComponent* X = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Y = Rig.Spawn(TEXT("RS_Seg=8"));
    if (!Rig.WS || !X || !Y) { AddError(TEXT("rig setup failed")); return false; }
    X->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);   // in the world's list: the dispatch reaches it
    FLabelsRig::Init(Thermal);
    const auto TempOf = [Thermal](int32 Stencil) { return FRSThermalLabelsTestAccess::Next(Thermal, Stencil).Temperature; };
    const FRsMeshLabel* XRec = Rig.WS->FindMeshLabel(X);
    const int32 P = XRec ? XRec->PrivateStencil : 0;
    if (!TestTrue(FString::Printf(TEXT("precondition: X wears a private number reading its override (%s)"), *State(X)),
            P != 0 && X->CustomDepthStencilValue == P && TempOf(P) == 45.0f)) { return false; }

    X->GetOwner()->Tags.Remove(FName(TEXT("RS_Thermal=45")));
    Rig.WS->NotifyActorMutated(X->GetOwner());   // a told tag edit: the override goes, its number with it
    XRec = Rig.WS->FindMeshLabel(X);
    TestTrue(FString::Printf(TEXT("X gave its number back and rests on its class (%s)"), *State(X)),
        XRec && XRec->PrivateStencil == 0 && X->CustomDepthStencilValue == 7);

    Y->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=60")));
    Rig.WS->NotifyActorMutated(Y->GetOwner());
    const FRsMeshLabel* YRec = Rig.WS->FindMeshLabel(Y);
    if (!TestTrue(FString::Printf(TEXT("precondition: Y takes the number X gave back (%s)"), *State(Y)),
            YRec && YRec->PrivateStencil == P && Y->CustomDepthStencilValue == P)) { return false; }
    TestEqual(TEXT("the number reads Y's override, not X's"), TempOf(P), 60.0f);
    TestEqual(TEXT("...and Y's class"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[P]), 8);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalRescanReleasesTest,
    "RealisticSensors.Labels.Numbers.ThermalRescanReleasesAnUntoldOverride", TestFlags)

bool FRSLabelsThermalRescanReleasesTest::RunTest(const FString& Parameters)
{
    // Thermal's rescan dropped an override whose tag went untold but left the mesh on its private number: an unlabelled
    // mesh then exported class 0's values where it is NaN, and stencil_allocations still listed it.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalRescanReleases"));
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    // (c)'s tag is one the apply refuses: its Warning, once, at the rescan.
    AddExpectedMessagePlain(TEXT("Could not parse RS_Thermal value"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    UStaticMeshComponent* Bare = Rig.Spawn(TEXT("RS_Thermal=45"));   // (a) an override, no label
    UStaticMeshComponent* Labelled = Rig.Spawn(TEXT("RS_Seg=7"));    // (b) a label and an override
    UStaticMeshComponent* Refused = Rig.Spawn(TEXT("RS_Thermal=45"));   // (c) an override, no label
    UStaticMeshComponent* Kept = Rig.Spawn(TEXT("RS_Thermal=30"));      // (d) an override whose tag stays
    if (!Bare || !Labelled || !Refused || !Kept) { AddError(TEXT("rig setup failed")); return false; }
    Labelled->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    const FString BareOriginal = State(Bare);
    const FString RefusedOriginal = State(Refused);
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const int32 P = Bare->CustomDepthStencilValue;
    const int32 Q = Labelled->CustomDepthStencilValue;
    const int32 R = Refused->CustomDepthStencilValue;
    const int32 K = Kept->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: four private numbers, listed (%s, %s, %s, %s)"),
                *State(Bare), *State(Labelled), *State(Refused), *State(Kept)),
            Bare->bRenderCustomDepth && Labelled->bRenderCustomDepth && Refused->bRenderCustomDepth && Kept->bRenderCustomDepth
            && P > 9 && Q > 9 && R > 9 && K > 9 && TSet<int32>({ P, Q, R, K }).Num() == 4
            && OriginalStencilOf(*Thermal, P) == 0 && OriginalStencilOf(*Thermal, Q) == 7
            && OriginalStencilOf(*Thermal, R) == 0 && OriginalStencilOf(*Thermal, K) == 0)) { return false; }
    if (!TestEqual(TEXT("precondition: the unlabelled mesh's number reads the override"), FRSThermalLabelsTestAccess::Next(Thermal, P).Temperature, 45.0f)) { return false; }

    Bare->GetOwner()->Tags.Reset();                                 // all three edited without telling RS
    Labelled->GetOwner()->Tags = { FName(TEXT("RS_Seg=7")) };
    Refused->GetOwner()->Tags = { FName(TEXT("RS_Thermal=")) };     // still a tag of the prefix, a value the apply refuses
    Thermal->Rescan();                                              // rescan_sensor's route

    TestEqual(TEXT("(a) no label: the mesh shows its own stencil and custom depth switch again"), State(Bare), BareOriginal);
    TestFalse(TEXT("(a) ...thermal holds no override for it"), FRSThermalLabelsTestAccess::HoldsOverride(Thermal, Bare->GetOwner()));
    TestEqual(TEXT("(a) ...and stencil_allocations no longer lists its number"), OriginalStencilOf(*Thermal, P), -1);
    TestEqual(TEXT("(b) a label: the mesh shows its class number"), State(Labelled), StateOf(true, 7));
    const FRSThermalLabelsTestAccess::FValues V = FRSThermalLabelsTestAccess::Next(Thermal, Labelled->CustomDepthStencilValue);
    TestTrue(FString::Printf(TEXT("(b) ...and reads class 7's values (T %.1f, e %.2f)"), V.Temperature, V.Emissivity),
        V.Temperature == 10.0f && V.Emissivity == 0.50f);
    TestEqual(TEXT("(b) ...and stencil_allocations no longer lists its number"), OriginalStencilOf(*Thermal, Q), -1);
    TestEqual(TEXT("(c) a refused tag: the mesh shows its own stencil and custom depth switch again"), State(Refused), RefusedOriginal);
    TestFalse(TEXT("(c) ...thermal holds no override for it"), FRSThermalLabelsTestAccess::HoldsOverride(Thermal, Refused->GetOwner()));
    TestEqual(TEXT("(c) ...and stencil_allocations no longer lists its number"), OriginalStencilOf(*Thermal, R), -1);
    TestEqual(TEXT("(d) a tag intact: the mesh keeps its number"), State(Kept), StateOf(true, K));
    TestEqual(TEXT("(d) ...which reads its override"), FRSThermalLabelsTestAccess::Next(Thermal, K).Temperature, 30.0f);
    TestEqual(TEXT("(d) ...and stencil_allocations still lists it"), OriginalStencilOf(*Thermal, K), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsStartRelabelReachesOtherTest,
    "RealisticSensors.Labels.Numbers.StartRelabelReachesTheOtherSensorsMap", TestFlags)

bool FRSLabelsStartRelabelReachesOtherTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("StartRelabelReaches"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(First);
    const float Before = Number(Mesh);

    Mesh->GetOwner()->Tags = { FName(TEXT("RS_Seg=8")) };   // edited without telling RS
    USemanticSegmentationSensor* Later = Rig.AddSeg(TEXT("SegClass"));
    FLabelsRig::Init(Later);   // its start labels the world from its tags again
    const uint32 Id = static_cast<uint32>(Number(Mesh));
    if (!TestTrue(FString::Printf(TEXT("precondition: the start minted a number for class 8 (%u, was %g)"), Id, Before),
            Id != 0 && static_cast<float>(Id) != Before)) { return false; }
    const FInstanceInfo* Info = First->GetInstanceMap().Find(Id);
    TestTrue(TEXT("the sensor started first holds the new number in its map, class 8"), Info && Info->ClassID == 8);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsManualFollowsLateSpawnTest,
    "RealisticSensors.Labels.Readers.ManualPolicySensorFollowsALateSpawn", TestFlags)

bool FRSLabelsManualFollowsLateSpawnTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ManualLateSpawn"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    Seg->GetCommonSettings().RescanPolicy = ERescanPolicy::Manual;
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);
    FLabelsRig::Init(Seg);
    UStaticMeshComponent* Late = Rig.Spawn(nullptr);
    if (!Late) { AddError(TEXT("could not spawn")); return false; }
    Late->GetOwner()->Tags.Add(FName(TEXT("RS_Seg=7")));
    Rig.WS->DispatchPendingRescans();   // the late spawn's dispatch, which the sensor's policy opts out of
    FSegFrameTables Tables;
    Seg->BuildFrameTables(Tables);
    TestEqual(TEXT("the class picture's table reads the new actor's stencil as its class"),
        static_cast<int32>(Tables.ClassOfStencil[Late->CustomDepthStencilValue]), 7);
    const uint32 Id = static_cast<uint32>(Number(Late));
    TestTrue(FString::Printf(TEXT("the map holds its number (%u)"), Id), Id != 0 && Seg->GetInstanceMap().Contains(Id));
    FLabelsRig::Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsManualFollowsRetagTest,
    "RealisticSensors.Labels.Readers.ManualPolicySensorFollowsARetag", TestFlags)

bool FRSLabelsManualFollowsRetagTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ManualRetag"));
    if (!Rig.WS) { AddError(TEXT("rig setup failed")); return false; }
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Mesh) { AddError(TEXT("could not spawn")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    Seg->GetCommonSettings().RescanPolicy = ERescanPolicy::Manual;
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);
    FLabelsRig::Init(Seg);
    Mesh->GetOwner()->Tags = { FName(TEXT("RS_Seg=8")) };
    Rig.WS->NotifyActorMutated(Mesh->GetOwner());   // set_actor_tags' route, which the sensor's policy opts out of
    FSegFrameTables Tables;
    Seg->BuildFrameTables(Tables);
    TestEqual(TEXT("the class picture's table reads the retagged mesh's stencil as class 8"),
        static_cast<int32>(Tables.ClassOfStencil[Mesh->CustomDepthStencilValue]), 8);
    const uint32 Id = static_cast<uint32>(Number(Mesh));
    const FInstanceInfo* Info = Seg->GetInstanceMap().Find(Id);
    TestTrue(FString::Printf(TEXT("the map holds its new number (%u), class 8"), Id), Info && Info->ClassID == 8);
    FLabelsRig::Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsManualToldOfDestroyTest,
    "RealisticSensors.Labels.Readers.ManualPolicySensorIsToldOfADestroyedActor", TestFlags)

bool FRSLabelsManualToldOfDestroyTest::RunTest(const FString& Parameters)
{
    // A destroyed actor reached the sensors of the world's list with the default policy only: another sensor's record
    // stayed open until its session's end marked it unresolved.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ManualToldOfDestroy"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    const FString Who = Mesh->GetOwner()->GetName();
    USemanticSegmentationSensor* ManualPolicy = Rig.AddWithInstances(TEXT("SegManualPolicy"));
    ManualPolicy->GetCommonSettings().RescanPolicy = ERescanPolicy::Manual;
    FSensorInterfaceUtils::RegisterSensorWithControllers(ManualPolicy);   // in the world's list, opted out of its dispatch
    USemanticSegmentationSensor* Unlisted = Rig.AddWithInstances(TEXT("SegUnlisted"));   // in no list: not dispatched to
    USemanticSegmentationSensor* Dispatched = Rig.AddWithInstances(TEXT("SegDispatched"));
    FSensorInterfaceUtils::RegisterSensorWithControllers(Dispatched);
    const TPair<const TCHAR*, USemanticSegmentationSensor*> Sensors[] = {
        { TEXT("RescanPolicy Manual"), ManualPolicy }, { TEXT("not in the world's list"), Unlisted }, { TEXT("the dispatch's"), Dispatched } };
    const auto RecordOf = [&Who](const USemanticSegmentationSensor* S) -> const FSegActorInfo*
    {
        for (const TPair<uint32, FSegActorInfo>& Pair : S->ActorMap)
        {
            if (Pair.Value.ActorName == Who) { return &Pair.Value; }
        }
        return nullptr;
    };
    for (const TPair<const TCHAR*, USemanticSegmentationSensor*>& S : Sensors)
    {
        FLabelsRig::Init(S.Value);
        const FSegActorInfo* Info = RecordOf(S.Value);
        if (!TestTrue(FString::Printf(TEXT("precondition [%s]: the actor's record is open"), S.Key), Info && Info->bActive)) { return false; }
    }

    Mesh->GetOwner()->Destroy();   // OnDestroyed: the world's dispatch, then the readers it did not reach
    for (const TPair<const TCHAR*, USemanticSegmentationSensor*>& S : Sensors)
    {
        const FSegActorInfo* Info = RecordOf(S.Value);
        TestTrue(FString::Printf(TEXT("[%s] the destroyed actor's record is closed as destroyed"), S.Key),
            Info && !Info->bActive && Info->Periods.Num() > 0 && Info->Periods.Last().EndReason == TEXT("destroyed"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarPrivateNumberTest,
    "RealisticSensors.Labels.Readers.LidarReadsClassOfAPrivateNumber", TestFlags)

bool FRSLabelsLidarPrivateNumberTest::RunTest(const FString& Parameters)
{
    // The testbed's L00_Labels lidar_on_thermal_override_reads_class in small. The LiDAR read the stencil a mesh shows.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LidarPrivate"));
    UStaticMeshComponent* Hot = SpawnBox(Rig, FVector(1, 0, 0), TEXT("RS_Seg=10"));
    UStaticMeshComponent* Cold = SpawnBox(Rig, FVector(0, 1, 0), TEXT("RS_Thermal=30"));   // an override alone: unlabelled
    UStaticMeshComponent* Plain = SpawnBox(Rig, FVector(-1, 0, 0), TEXT("RS_Seg=12"));
    if (!Rig.WS || !Hot || !Cold || !Plain) { AddError(TEXT("rig setup failed")); return false; }
    Hot->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    const int32 P = Hot->CustomDepthStencilValue, Q = Cold->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: two private numbers rest on the overridden boxes (%s; %s)"), *State(Hot), *State(Cold)),
            Hot->bRenderCustomDepth && Cold->bRenderCustomDepth && P > 28 && Q > 28 && P != Q)) { return false; }

    ULiDARSensor* Lidar = AddScanningLidar(Rig, TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    const TMap<int32, int32> All = ScanClasses(Lidar);
    const TMap<int32, int32> OnHot = ClassesOnBox(Lidar, FVector(1, 0, 0));
    const TMap<int32, int32> OnCold = ClassesOnBox(Lidar, FVector(0, 1, 0));
    const TMap<int32, int32> OnPlain = ClassesOnBox(Lidar, FVector(-1, 0, 0));
    if (!TestTrue(FString::Printf(TEXT("precondition: the scan reaches the three boxes (%s)"), *Hist(All)),
            OnHot.Num() > 0 && OnCold.Num() > 0 && OnPlain.Num() > 0)) { return false; }
    TestEqual(TEXT("every point on the box with a private number carries its class, 10"), Hist(OnHot), FString::Printf(TEXT("10:%d"), OnHot.FindRef(10)));
    TestEqual(TEXT("every point on the box with only an override tag carries class 0"), Hist(OnCold), FString::Printf(TEXT("0:%d"), OnCold.FindRef(0)));
    TestEqual(TEXT("...and on the plain box its class, 12"), Hist(OnPlain), FString::Printf(TEXT("12:%d"), OnPlain.FindRef(12)));
    TestFalse(FString::Printf(TEXT("no point carries a private number (%s)"), *Hist(All)), All.Contains(P) || All.Contains(Q));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarSwitchedOnLaterTest,
    "RealisticSensors.Labels.Readers.LidarLabelsSwitchedOnLaterJoinsTheReaders", TestFlags)

bool FRSLabelsLidarSwitchedOnLaterTest::RunTest(const FString& Parameters)
{
    // A LiDAR whose labels were switched on after its start was no label reader: every point silently carried class 0.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LidarSwitchedOnLater"));
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    UStaticMeshComponent* Box = Rig.WS && Api ? SpawnBox(Rig, FVector(1, 0, 0), TEXT("RS_Seg=7")) : nullptr;
    if (!Box) { AddError(TEXT("rig setup failed")); return false; }
    Api->ApiToken.Reset();
    ULiDARSensor* Lidar = AddScanningLidar(Rig, TEXT("Lidar"));
    Lidar->LabelConfig.bEnableSemanticLabels = false;
    FLabelsRig::Init(Lidar);
    if (!TestTrue(FString::Printf(TEXT("precondition: started with labels off, no reader, the box unlabelled (%s)"), *State(Box)),
            FLabelsRig::Started(Lidar) && !Rig.WS->IsLabelReader(Lidar) && State(Box) == StateOf(false, 0))) { return false; }
    const FString Id = FString::Printf(TEXT("%s::%s"), *Lidar->GetOwner()->GetName(), *Lidar->GetName());
    const auto Configure = [Api, &Id](const TCHAR* Value)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"LabelConfig.bEnableSemanticLabels":%s}}})"),
            *Id, Value)).ErrorCode();
    };
    const auto Only = [](const TMap<int32, int32>& Classes, int32 Class) { return Classes.Num() == 1 && Classes.Contains(Class); };

    TestEqual(TEXT("configure_sensor switches labels on: no error"), Configure(TEXT("true")), 0);
    TestTrue(TEXT("...the LiDAR is a label reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("...the world labelled the box"), State(Box), StateOf(true, 7));
    ScanClasses(Lidar);
    const TMap<int32, int32> On = ClassesOnBox(Lidar, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("...and the points on it carry class 7 (%s)"), *Hist(On)), Only(On, 7));

    TestEqual(TEXT("configure_sensor switches labels off: no error"), Configure(TEXT("false")), 0);
    TestFalse(TEXT("...the LiDAR left the readers"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("...and, the last reader gone, the box has its own values back"), State(Box), StateOf(false, 0));
    ScanClasses(Lidar);
    const TMap<int32, int32> Off = ClassesOnBox(Lidar, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("...and its points carry class 0 (%s)"), *Hist(Off)), Only(Off, 0));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarFollowsPlainWriteTest,
    "RealisticSensors.Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture", TestFlags)

bool FRSLabelsLidarFollowsPlainWriteTest::RunTest(const FString& Parameters)
{
    // A plain write of a started LiDAR's labels switch (Blueprint, C++, a sequencer track) reached no code of RS: switched
    // on, the sensor stayed no label reader and its points carried class 0 with no other reader; switched off, it stayed
    // a reader until its teardown and the world went on labelling.
    // A refused join latched until the switch was seen off: clearing the asset, or a new recording, did not ask again,
    // and a configure_sensor of any key asked again and repeated the refusal.
    // The world's refusal of the join, and the sensor's Warning, each exactly twice: once in (c) over its three captures
    // and a configure_sensor of another key, once in (d)'s new session.
    AddExpectedErrorPlain(TEXT("it asks for the data asset"), EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedMessage(TEXT("semantic labels are on but its join of the world's label readers was refused"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LidarFollowsPlainWrite"));
    UStaticMeshComponent* Box = Rig.WS ? SpawnBox(Rig, FVector(1, 0, 0), TEXT("RS_Seg=7")) : nullptr;
    if (!Box) { AddError(TEXT("rig setup failed")); return false; }

    // Captures 0.1 s apart in one session; a session's first capture is its warm-up (no points).
    struct FCaptures
    {
        ULiDARSensor* Lidar;
        int64 Frame = 0;
        int64 PreviousNs = INDEX_NONE;
        void Start() { static_cast<ISensorInterface*>(Lidar)->OnRecordingSessionStarted(); }
        void One()
        {
            const FSensorTimingInfo Info = FSensorTimingInfo::AtCapture(Frame, 0.1 * static_cast<double>(Frame), PreviousNs);
            ++Frame;
            PreviousNs = Info.CaptureEndNs;
            Lidar->PerformCapture(Info);
        }
    };

    // (a) Labels off at the start, no other label reader; written on plainly, one capture.
    ULiDARSensor* Lidar = AddScanningLidar(Rig, TEXT("Lidar"));
    Lidar->LabelConfig.bEnableSemanticLabels = false;
    FLabelsRig::Init(Lidar);
    FCaptures Captures{ Lidar };
    Captures.Start();
    Captures.One();
    if (!TestTrue(FString::Printf(TEXT("precondition: started with labels off, no reader, the box unlabelled (%s)"), *State(Box)),
            FLabelsRig::Started(Lidar) && !Rig.WS->IsLabelReader(Lidar) && State(Box) == StateOf(false, 0))) { return false; }
    const auto Only = [](const TMap<int32, int32>& Classes, int32 Class) { return Classes.Num() == 1 && Classes.Contains(Class); };

    Lidar->LabelConfig.bEnableSemanticLabels = true;
    Captures.One();
    TestTrue(TEXT("(a) written on plainly, one capture: the LiDAR is a label reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("(a) ...the world labelled the box"), State(Box), StateOf(true, 7));
    const TMap<int32, int32> On = ClassesOnBox(Lidar, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("(a) ...and that capture's points on it carry class 7 (%s)"), *Hist(On)), Only(On, 7));

    // (b) Written off plainly, one capture: it leaves, and the last reader's leave restores the box.
    Lidar->LabelConfig.bEnableSemanticLabels = false;
    Captures.One();
    TestFalse(TEXT("(b) written off plainly, one capture: the LiDAR is no label reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("(b) ...and the box shows its own stencil and custom depth switch again"), State(Box), StateOf(false, 0));

    // (c) A LiDAR whose own data asset is not the world's starts with labels off; written on plainly, three captures:
    // the world refuses the join once (one Error), the sensor says so once (one Warning), and it stays no reader.
    ULiDARSensor* Refused = AddScanningLidar(Rig, TEXT("LidarRefused"));
    Refused->LabelConfig.bEnableSemanticLabels = false;
    Refused->LabelConfig.PaletteAsset = SevenOnlyPalette();
    FLabelsRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: a LiDAR with labels off and an asset of its own starts"), FLabelsRig::Started(Refused))) { return false; }
    Refused->LabelConfig.bEnableSemanticLabels = true;
    FCaptures RefusedCaptures{ Refused };
    RefusedCaptures.Start();
    for (int32 i = 0; i < 3; ++i) { RefusedCaptures.One(); }
    TestFalse(TEXT("(c) the refused LiDAR is no label reader"), Rig.WS->IsLabelReader(Refused));
    TestEqual(TEXT("(c) ...and the box stays unlabelled"), State(Box), StateOf(false, 0));
    // ...and a configure_sensor of a key that is not LabelConfig's asks the world nothing: no second Error, and no
    // second Warning at the capture after it (the expected counts above).
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("no API subsystem")); return false; }
    Api->ApiToken.Reset();
    TestEqual(TEXT("(c) configure_sensor of another key on the refused LiDAR: no error"), RealisticSensorsTests::PostRpc(Api,
        FString::Printf(TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s::%s","config":{"NoiseConfig.DropOffRate":0}}})"),
            *Refused->GetOwner()->GetName(), *Refused->GetName())).ErrorCode(), 0);
    RefusedCaptures.One();
    TestFalse(TEXT("(c) ...and it stays no label reader"), Rig.WS->IsLabelReader(Refused));

    // (d) A new recording session asks the refused join again, once: one more Error and one more Warning over two
    // captures (the expected counts above), and still no reader.
    RefusedCaptures.Start();
    for (int32 i = 0; i < 2; ++i) { RefusedCaptures.One(); }
    TestFalse(TEXT("(d) a new session, two captures: asked again, refused again, no label reader"), Rig.WS->IsLabelReader(Refused));

    // (e) The asset cleared by a plain write, the switch left on, one capture: asked again, it joins, the world labels
    // the box, and that capture's points on it carry its class; no Error and no Warning.
    Refused->LabelConfig.PaletteAsset = nullptr;
    RefusedCaptures.One();
    TestTrue(TEXT("(e) the asset cleared plainly, one capture: the LiDAR is a label reader"), Rig.WS->IsLabelReader(Refused));
    TestEqual(TEXT("(e) ...the world labelled the box"), State(Box), StateOf(true, 7));
    const TMap<int32, int32> Cleared = ClassesOnBox(Refused, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("(e) ...and that capture's points on it carry class 7 (%s)"), *Hist(Cleared)), Only(Cleared, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarSwitchedOnUnderMissingListTest,
    "RealisticSensors.Labels.Readers.LidarSwitchedOnUnderAListThatDoesNotLoadSaysWhy", TestFlags)

bool FRSLabelsLidarSwitchedOnUnderMissingListTest::RunTest(const FString& Parameters)
{
    // A LiDAR switched on under a class list that does not load was refused the join and its points carried class 0,
    // while its Warning named the other cause (a data asset of its own) and a cure that does nothing here.
    AddExpectedErrorPlain(ListDoesNotLoadText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(ListRefusalText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(FString::Printf(TEXT("the world's class list (LabelPalette '%s') does not load"), MissingListPath),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LidarUnderMissingList"));
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Rig.WS || !Api) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    UStaticMeshComponent* Box = SpawnBox(Rig, FVector(1, 0, 0), TEXT("RS_Seg=Car"));
    if (!Box) { AddError(TEXT("rig setup failed")); return false; }
    Api->ApiToken.Reset();
    Rig.WS->LabelPalette = FSoftObjectPath(MissingListPath);   // as a project's config or a launch's -ini: names it

    // Captures 0.1 s apart; a session's first capture is its warm-up (no points).
    ULiDARSensor* Lidar = AddScanningLidar(Rig, TEXT("Lidar"));
    Lidar->LabelConfig.bEnableSemanticLabels = false;
    FLabelsRig::Init(Lidar);
    if (!TestTrue(TEXT("precondition: a LiDAR with labels off starts under a list that does not load"), FLabelsRig::Started(Lidar)))
    {
        return false;
    }
    int64 Frame = 0;
    int64 PreviousNs = INDEX_NONE;
    const auto Start = [Lidar]() { static_cast<ISensorInterface*>(Lidar)->OnRecordingSessionStarted(); };
    const auto One = [Lidar, &Frame, &PreviousNs]()
    {
        const FSensorTimingInfo Info = FSensorTimingInfo::AtCapture(Frame, 0.1 * static_cast<double>(Frame), PreviousNs);
        ++Frame;
        PreviousNs = Info.CaptureEndNs;
        Lidar->PerformCapture(Info);
    };
    const auto Only = [](const TMap<int32, int32>& Classes, int32 Class) { return Classes.Num() == 1 && Classes.Contains(Class); };
    Start();
    One();

    // Switched on by configure_sensor: the reply stays success, the join is refused, the sensor stays started.
    const FString Id = FString::Printf(TEXT("%s::%s"), *Lidar->GetOwner()->GetName(), *Lidar->GetName());
    TestEqual(TEXT("configure_sensor switches labels on: no error"), RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"LabelConfig.bEnableSemanticLabels":true}}})"),
        *Id)).ErrorCode(), 0);
    TestFalse(TEXT("...the join is refused: no label reader"), Rig.WS->IsLabelReader(Lidar));
    TestTrue(TEXT("...and the sensor stays started"), FLabelsRig::Started(Lidar));
    One();
    const TMap<int32, int32> Refused = ClassesOnBox(Lidar, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("...its points on the box carry class 0 (%s)"), *Hist(Refused)), Only(Refused, 0));

    // The cure the Warning names: a list that loads, then a new recording session. The next capture alone asks nothing.
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    One();
    TestFalse(TEXT("a list that loads, the next capture: still no label reader (no capture asks again)"), Rig.WS->IsLabelReader(Lidar));
    Start();
    One();
    One();
    TestTrue(TEXT("...a new recording session: the LiDAR is a label reader"), Rig.WS->IsLabelReader(Lidar));
    TestEqual(TEXT("...the world labelled the box"), State(Box), StateOf(true, 14));
    const TMap<int32, int32> Cured = ClassesOnBox(Lidar, FVector(1, 0, 0));
    TestTrue(FString::Printf(TEXT("...and its points on it carry class 14 (%s)"), *Hist(Cured)), Only(Cured, 14));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalOverrideFollowsActorTest,
    "RealisticSensors.Labels.Readers.ThermalOverrideFollowsItsActor", TestFlags)

bool FRSLabelsThermalOverrideFollowsActorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalOverrideFollows"));
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    // Name order: A, X, Z. X carries the override.
    UStaticMeshComponent* A = Rig.SpawnNamed(TEXT("FollowA"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* X = Rig.SpawnNamed(TEXT("FollowX"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* Z = Rig.SpawnNamed(TEXT("FollowZ"), TEXT("RS_Seg=8"));
    if (!A || !X || !Z) { AddError(TEXT("rig setup failed")); return false; }
    X->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);   // in the world's list: the dispatch reaches it
    FLabelsRig::Init(Thermal);
    const auto TempOf = [Thermal](int32 Stencil) { return FRSThermalLabelsTestAccess::Next(Thermal, Stencil).Temperature; };
    const FRsMeshLabel* Rec = Rig.WS->FindMeshLabel(X);
    if (!TestTrue(FString::Printf(TEXT("precondition: X rests on its private number (%s)"), *State(X)),
            Rec && Rec->PrivateStencil != 0 && X->CustomDepthStencilValue == Rec->PrivateStencil)) { return false; }
    const int32 PrivateOfX = Rec->PrivateStencil;
    TestEqual(TEXT("X's private number reads the override"), TempOf(PrivateOfX), 45.0f);
    TestEqual(TEXT("...and Z's class (8) its class's values"), TempOf(Z->CustomDepthStencilValue), 30.0f);

    // A loses its label; rescan_world numbers the instances again from 1: X's override stays on X's own number.
    A->GetOwner()->Tags.Reset();
    Rig.WS->NotifyActorMutated(A->GetOwner());   // set_actor_tags' route
    Rig.WS->RescanAllSensors();
    Rec = Rig.WS->FindMeshLabel(X);
    if (!TestTrue(FString::Printf(TEXT("precondition: X still rests on a private number (%s)"), *State(X)),
            Rec && Rec->PrivateStencil != 0 && X->CustomDepthStencilValue == Rec->PrivateStencil)) { return false; }
    TestEqual(TEXT("after rescan_world X's private number reads the override"), TempOf(Rec->PrivateStencil), 45.0f);
    TestEqual(TEXT("...Z its class"), TempOf(Z->CustomDepthStencilValue), 30.0f);
    TestTrue(TEXT("...and A, unlabelled, not the override"), TempOf(A->CustomDepthStencilValue) != 45.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalMaterialComponentTagTest,
    "RealisticSensors.Labels.Readers.ThermalMaterialReadsComponentTagClass", TestFlags)

bool FRSLabelsThermalMaterialComponentTagTest::RunTest(const FString& Parameters)
{
    // Material mode's fallback read the actor's tag only, else the raw stencil: a mesh tagged on the component had no class.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalMaterialComponentTag"));
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    UStaticMeshComponent* Eight = Rig.Spawn(nullptr, TEXT("RS_Seg=8"));
    UStaticMeshComponent* Nine = Rig.AddMesh(Eight, TEXT("PartNine"), TEXT("RS_Seg=9"));
    UStaticMeshComponent* Hidden = Rig.Spawn(TEXT("RS_Seg=7"), TEXT("RS_Seg=8"));   // the actor's tag hides the mesh's
    if (!Eight || !Nine || !Hidden) { AddError(TEXT("rig setup failed")); return false; }
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Material);
    FLabelsRig::Init(Thermal);

    for (const bool bReader : { false, true })
    {
        const TCHAR* When = bReader ? TEXT("a label reader alive") : TEXT("no label reader");
        if (bReader)
        {
            FLabelsRig::Init(Rig.AddLidar(TEXT("Lidar")));
        }
        TestEqual(FString::Printf(TEXT("[%s] a mesh tagged on the component takes its tag's class"), When),
            static_cast<int32>(FRSThermalLabelsTestAccess::MaterialClassOf(Thermal, Eight)), 8);
        TestEqual(FString::Printf(TEXT("[%s] ...and its sibling its own"), When),
            static_cast<int32>(FRSThermalLabelsTestAccess::MaterialClassOf(Thermal, Nine)), 9);
        TestEqual(FString::Printf(TEXT("[%s] an actor's tag hides its mesh's"), When),
            static_cast<int32>(FRSThermalLabelsTestAccess::MaterialClassOf(Thermal, Hidden)), 7);
        const TPair<const UMaterialInstanceDynamic*, const UMaterialInstanceDynamic*> Bound =
            FRSThermalLabelsTestAccess::ClassMaterial(Thermal, Nine, 9);
        TestTrue(FString::Printf(TEXT("[%s] the mesh tagged on the component is drawn with its class's material"), When),
            Bound.Value != nullptr && Bound.Key == Bound.Value);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalFrameKeepsItsTableTest,
    "RealisticSensors.Labels.Readers.ThermalFrameExportsWithTheTableOfItsCapture", TestFlags)

bool FRSLabelsThermalFrameKeepsItsTableTest::RunTest(const FString& Parameters)
{
    // A frame's pixels come back a few captures later; its values were read from the sensor's live LUT at export.
    // The capture resolves the environment at the sensor; a world with no climate says so. Not under test here.
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ThermalFrameTable"));
    FString Why;
    if (!Rig.WS || !TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
    {
        return false;
    }
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Mesh) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Owner = Mesh->GetOwner();
    Owner->Tags.Add(FName(TEXT("RS_Thermal=45")));   // no emissivity: the class's
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);   // in the world's list: the dispatch reaches it
    FLabelsRig::Init(Thermal);
    const uint8 At7 = static_cast<uint8>(Mesh->CustomDepthStencilValue);
    if (!TestTrue(FString::Printf(TEXT("precondition: a private number (%s)"), *State(Mesh)), At7 > 9)) { return false; }

    FRSThermalLabelsTestAccess::Capture(Thermal, 7);              // class 7 (e 0.50), override 45
    Owner->Tags = { FName(TEXT("RS_Seg=8")), FName(TEXT("RS_Thermal=45")) };
    Rig.WS->NotifyActorMutated(Owner);                            // set_actor_tags: class 8 (e 0.70)
    const uint8 At8 = static_cast<uint8>(Mesh->CustomDepthStencilValue);
    FRSThermalLabelsTestAccess::Capture(Thermal, 8);
    Owner->Tags = { FName(TEXT("RS_Seg=8")) };
    Rig.WS->NotifyActorMutated(Owner);                            // the override taken off
    if (!TestEqual(TEXT("precondition: the mesh rests on its class"), State(Mesh), StateOf(true, 8))) { return false; }
    FRSThermalLabelsTestAccess::Capture(Thermal, 9);

    // The exports, in capture order, all after the last change: what the readback rendezvous does.
    const TPair<float, float> F7 = FRSThermalLabelsTestAccess::Export(Thermal, 7, At7);
    const TPair<float, float> F8 = FRSThermalLabelsTestAccess::Export(Thermal, 8, At8);
    const TPair<float, float> F9 = FRSThermalLabelsTestAccess::Export(Thermal, 9, 8);
    TestTrue(FString::Printf(TEXT("frame 7 exports with its capture's values: 45 C, class 7's emissivity (got %.1f, %.2f)"), F7.Key, F7.Value),
        F7.Key == 45.0f && F7.Value == 0.50f);
    TestTrue(FString::Printf(TEXT("frame 8 with class 8's emissivity under the override (got %.1f, %.2f)"), F8.Key, F8.Value),
        F8.Key == 45.0f && F8.Value == 0.70f);
    TestTrue(FString::Printf(TEXT("frame 9, the override off: class 8's values (got %.1f, %.2f)"), F9.Key, F9.Value),
        F9.Key == 30.0f && F9.Value == 0.70f);
    return true;
}

// ============================================================================
// The stencil loan and the instance tables (RS ADR-0052)
// ============================================================================

namespace
{
    /** Spawn Count actors tagged ActorTag, named <Prefix>_000.., so name order is spawn order. */
    TArray<UStaticMeshComponent*> SpawnMany(FLabelsRig& Rig, const TCHAR* Prefix, int32 Count, const TCHAR* ActorTag)
    {
        TArray<UStaticMeshComponent*> Out;
        for (int32 i = 0; i < Count; ++i)
        {
            Out.Add(Rig.SpawnNamed(*FString::Printf(TEXT("%s_%03d"), Prefix, i), ActorTag));
        }
        return Out;
    }

    /** The low and high byte of Number, as a loan writes them. */
    int32 LowOf(uint32 Number) { return static_cast<int32>(Number & 0xFF); }
    int32 HighOf(uint32 Number) { return static_cast<int32>((Number >> 8) & 0xFF); }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLoanLendAndReturnTest,
    "RealisticSensors.Labels.Loan.LendWritesEachHalfAndReturnPutsEveryRestingValueBack", TestFlags)

bool FRSLabelsLoanLendAndReturnTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LoanLend"));
    UStaticMeshComponent* Class = Rig.SpawnNamed(TEXT("LoanA"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* Private = Rig.SpawnNamed(TEXT("LoanB"), TEXT("RS_Seg=8"));
    UStaticMeshComponent* ThermalOnly = Rig.SpawnNamed(TEXT("LoanC"), nullptr);
    UStaticMeshComponent* Hand = Rig.SpawnHandStencilled(50);
    if (!Rig.WS || !Class || !Private || !ThermalOnly || !Hand) { AddError(TEXT("rig setup failed")); return false; }
    AddExpectedErrorPlain(HandText, EAutomationExpectedErrorFlags::Contains, 0);
    Private->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    ThermalOnly->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=30")));

    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    // A late mesh past 255, so the high byte carries something too.
    FRsLabelTablesTestAccess::SetNextInstanceNumber(*Rig.WS, 0x1234);
    UStaticMeshComponent* High = Rig.SpawnNamed(TEXT("LoanD"), TEXT("RS_Seg=9"));
    if (!High) { AddError(TEXT("could not spawn")); return false; }
    Rig.WS->DispatchPendingRescans();

    const uint32 NA = Rig.WS->InstanceIDOfMesh(Class), NB = Rig.WS->InstanceIDOfMesh(Private), NH = Rig.WS->InstanceIDOfMesh(High);
    const int32 PB = Private->CustomDepthStencilValue, PC = ThermalOnly->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: numbers %u %u %u; private numbers %d %d; the hand-stencilled mesh off (%s)"),
            NA, NB, NH, PB, PC, *State(Hand)),
            NA >= 1 && NA <= 255 && NB >= 1 && NB <= 255 && NA != NB && NH == 0x1234 && PB > 28 && PC > 28 && PB != PC
            && State(Hand) == StateOf(false, 50) && State(ThermalOnly) == StateOf(true, PC)))
    {
        return false;
    }
    const TSharedPtr<const FRsInstanceTables> Tables = Rig.WS->GetInstanceTables();
    TestTrue(TEXT("the tables give each number its mesh's class, and two draws"),
        Tables.IsValid() && Tables->Draws == 2 && Tables->ClassOfInstance.Num() > 0x1234
        && Tables->ClassOfInstance[NA] == 7 && Tables->ClassOfInstance[NB] == 8 && Tables->ClassOfInstance[NH] == 9);

    const TArray<UStaticMeshComponent*> All = { Class, Private, ThermalOnly, Hand, High };
    TArray<FString> Resting;
    for (const UStaticMeshComponent* M : All) { Resting.Add(State(M)); }

    TestTrue(TEXT("the low byte is lent"), Rig.WS->LendInstanceStencils(ERsInstanceByte::Low));
    TestEqual(TEXT("low: a class mesh shows its number's low byte"), State(Class), StateOf(true, LowOf(NA)));
    TestEqual(TEXT("low: a mesh on a private number shows its number's low byte"), State(Private), StateOf(true, LowOf(NB)));
    TestEqual(TEXT("low: a thermal-only mesh shows 0"), State(ThermalOnly), StateOf(true, 0));
    TestEqual(TEXT("low: a mesh above 255 shows its low byte"), State(High), StateOf(true, 0x34));
    TestEqual(TEXT("low: a hand-stencilled mesh switched off is not touched"), State(Hand), StateOf(false, 50));

    TestTrue(TEXT("the high byte is lent"), Rig.WS->LendInstanceStencils(ERsInstanceByte::High));
    TestEqual(TEXT("high: a class mesh below 256 shows 0"), State(Class), StateOf(true, 0));
    TestEqual(TEXT("high: a mesh on a private number below 256 shows 0"), State(Private), StateOf(true, 0));
    TestEqual(TEXT("high: a thermal-only mesh shows 0"), State(ThermalOnly), StateOf(true, 0));
    TestEqual(TEXT("high: a mesh above 255 shows its high byte"), State(High), StateOf(true, 0x12));

    Rig.WS->ReturnLentStencils();
    for (int32 i = 0; i < All.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("the return puts back what rested in %s"), *All[i]->GetOwner()->GetName()), State(All[i]), Resting[i]);
    }
    TestEqual(TEXT("...the class"), State(Class), StateOf(true, 7));
    TestEqual(TEXT("...the private number"), State(Private), StateOf(true, PB));
    TestEqual(TEXT("...the thermal-only mesh's private number"), State(ThermalOnly), StateOf(true, PC));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLoanRefusesWritesTest,
    "RealisticSensors.Labels.Loan.WorldWritesAreRefusedWhileLent", TestFlags)

bool FRSLabelsLoanRefusesWritesTest::RunTest(const FString& Parameters)
{
    // NOTE: the refusal itself is a `check` at the top of every world write of label state (WriteRestingLabel,
    // AcquirePrivateStencil, RelabelWorld, RestoreAllLabels, TouchMeshLabel, RelabelActorMeshes); a failed check ends the
    // process, so this suite cannot run it. It pins the flag those checks read, and when a loan is out.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LoanRefuses"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }

    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);
    TestFalse(TEXT("with no instance reader nothing is lent"), Rig.WS->LendInstanceStencils(ERsInstanceByte::Low));
    TestFalse(TEXT("...no loan is out"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    TestEqual(TEXT("...and the mesh rests on its class"), State(Mesh), StateOf(true, 7));

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestFalse(TEXT("no loan is out before a lend"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    TestTrue(TEXT("a lend"), Rig.WS->LendInstanceStencils(ERsInstanceByte::Low));
    TestTrue(TEXT("...puts a loan out"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    Rig.WS->LendInstanceStencils(ERsInstanceByte::High);
    TestTrue(TEXT("the second lend of one capture keeps it out"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    Rig.WS->ReturnLentStencils();
    TestFalse(TEXT("the return ends it"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    Rig.WS->ReturnLentStencils();
    TestFalse(TEXT("a return with no loan out changes nothing"), FRsLabelTablesTestAccess::AreStencilsLent(*Rig.WS));
    TestEqual(TEXT("...and the mesh rests on its class"), State(Mesh), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLoanDeadMeshTest,
    "RealisticSensors.Labels.Loan.DeadMeshIsSkipped", TestFlags)

bool FRSLabelsLoanDeadMeshTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("LoanDead"));
    UStaticMeshComponent* Kept = Rig.Spawn(TEXT("RS_Seg=7"));
    UStaticMeshComponent* Gone = Rig.AddMesh(Kept, TEXT("Gone"));
    if (!Rig.WS || !Kept || !Gone) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const uint32 Number = Rig.WS->InstanceIDOfMesh(Kept);
    if (!TestTrue(TEXT("precondition: both meshes numbered"), Number != 0 && Rig.WS->InstanceIDOfMesh(Gone) != 0)) { return false; }
    Rig.WS->GetInstanceTables();   // the loan list is built, with both meshes in it
    const uint32 Generation = Rig.WS->GetLabelGeneration();
    Gone->DestroyComponent();      // the world is not told: its list still holds the mesh
    if (!TestTrue(TEXT("precondition: the mesh is dead and the generation did not move (the list is not built again)"),
            !IsValid(Gone) && Rig.WS->GetLabelGeneration() == Generation)) { return false; }

    TestTrue(TEXT("a lend beside a dead mesh"), Rig.WS->LendInstanceStencils(ERsInstanceByte::Low));
    TestEqual(TEXT("...writes the live mesh"), State(Kept), StateOf(true, LowOf(Number)));
    Rig.WS->ReturnLentStencils();
    TestEqual(TEXT("...and the return puts it back"), State(Kept), StateOf(true, 7));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesTablesOncePerGenerationTest,
    "RealisticSensors.Labels.Instances.TablesAreBuiltOncePerGeneration", TestFlags)

bool FRSLabelsInstancesTablesOncePerGenerationTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("TablesOnce"));
    UStaticMeshComponent* A = Rig.SpawnNamed(TEXT("TablesA"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* B = Rig.SpawnNamed(TEXT("TablesB"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);

    const uint32 NA = Rig.WS->InstanceIDOfMesh(A);
    const TSharedPtr<const FRsInstanceTables> First = Rig.WS->GetInstanceTables();
    if (!TestTrue(TEXT("precondition: tables with A's number"), First.IsValid() && First->ClassOfInstance.IsValidIndex(NA))) { return false; }
    TestTrue(TEXT("a second read at one generation is the same block"), Rig.WS->GetInstanceTables() == First);
    Rig.WS->NotifyActorMutated(B->GetOwner());   // a relabel that changes nothing
    TestTrue(TEXT("...and after a relabel that changed nothing"), Rig.WS->GetInstanceTables() == First);

    A->GetOwner()->Tags = { FName(TEXT("RS_Seg=9")) };
    Rig.WS->NotifyActorMutated(A->GetOwner());
    const uint32 NA2 = Rig.WS->InstanceIDOfMesh(A);
    const TSharedPtr<const FRsInstanceTables> Second = Rig.WS->GetInstanceTables();
    TestTrue(TEXT("a class change builds a new block"), Second.IsValid() && Second != First);
    TestTrue(FString::Printf(TEXT("...in which A's new number %u reads class 9 and its old one %u none"), NA2, NA),
        Second.IsValid() && NA2 != NA && Second->ClassOfInstance.IsValidIndex(NA2)
        && Second->ClassOfInstance[NA2] == 9 && Second->ClassOfInstance[NA] == 0);
    TestEqual(TEXT("the first block, held by a frame, is never written again"), static_cast<int32>(First->ClassOfInstance[NA]), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesDrawsAt256Test,
    "RealisticSensors.Labels.Instances.OneDrawUnder256TwoFrom256", TestFlags)

bool FRSLabelsInstancesDrawsAt256Test::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("DrawsAt256"));
    const TArray<UStaticMeshComponent*> Meshes = SpawnMany(Rig, TEXT("Draws"), 255, TEXT("RS_Seg=7"));
    if (!Rig.WS || Meshes.Contains(nullptr)) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("255 numbers: the last is 255"), Rig.WS->InstanceIDOfMesh(Meshes.Last()), 255u);
    TestEqual(TEXT("...one draw"), Rig.WS->InstanceDraws(), 1);
    TestEqual(TEXT("...in the tables too"), Rig.WS->GetInstanceTables()->Draws, 1);

    UStaticMeshComponent* Late = Rig.SpawnNamed(TEXT("Draws_255"), TEXT("RS_Seg=8"));
    if (!Late) { AddError(TEXT("could not spawn")); return false; }
    Rig.WS->DispatchPendingRescans();
    TestEqual(TEXT("the 256th labelled mesh takes 256"), Rig.WS->InstanceIDOfMesh(Late), 256u);
    TestEqual(TEXT("...and the world draws twice"), Rig.WS->InstanceDraws(), 2);
    const TSharedPtr<const FRsInstanceTables> Tables = Rig.WS->GetInstanceTables();
    TestTrue(TEXT("...in the tables too, which read 256 as its class"),
        Tables->Draws == 2 && Tables->ClassOfInstance.IsValidIndex(256) && Tables->ClassOfInstance[256] == 8);
    Rig.WS->LendInstanceStencils(ERsInstanceByte::High);
    TestEqual(TEXT("its high byte is 1"), State(Late), StateOf(true, 1));
    TestEqual(TEXT("...and 255's is 0"), State(Meshes.Last()), StateOf(true, 0));
    Rig.WS->ReturnLentStencils();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesDrawsStayTest,
    "RealisticSensors.Labels.Instances.DrawsStayThroughARescanAndGoBackAtTheLastLeave", TestFlags)

bool FRSLabelsInstancesDrawsStayTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("DrawsStay"));
    const TArray<UStaticMeshComponent*> Meshes = SpawnMany(Rig, TEXT("Stay"), 256, TEXT("RS_Seg=7"));
    if (!Rig.WS || Meshes.Contains(nullptr)) { AddError(TEXT("rig setup failed")); return false; }
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));   // keeps the world labelling when the sensor leaves
    FLabelsRig::Init(Lidar);
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    if (!TestEqual(TEXT("precondition: 256 meshes, two draws"), Rig.WS->InstanceDraws(), 2)) { return false; }

    for (int32 i = 6; i < Meshes.Num(); ++i)
    {
        Meshes[i]->GetOwner()->Destroy();
    }
    TestEqual(TEXT("six meshes left: still two draws"), Rig.WS->InstanceDraws(), 2);
    Seg->Rescan();   // alone: the world numbers again from 1
    uint32 Highest = 0;
    for (int32 i = 0; i < 6; ++i) { Highest = FMath::Max(Highest, Rig.WS->InstanceIDOfMesh(Meshes[i])); }
    TestEqual(TEXT("the sensor's own rescan numbered again from 1"), Highest, 6u);
    TestEqual(TEXT("...and the world still draws twice"), Rig.WS->InstanceDraws(), 2);
    TestEqual(TEXT("...in the tables too"), Rig.WS->GetInstanceTables()->Draws, 2);

    FLabelsRig::Shutdown(Seg);
    TestTrue(TEXT("precondition: the LiDAR keeps the world labelling"), Rig.WS->HasLabelReader());
    TestEqual(TEXT("the last instance reader's leave: one draw"), Rig.WS->InstanceDraws(), 1);
    USemanticSegmentationSensor* Next = Rig.AddWithInstances(TEXT("SegNext"));
    FLabelsRig::Init(Next);
    TestEqual(TEXT("the next instance reader over six meshes: one draw"), Rig.WS->InstanceDraws(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesSettingTest,
    "RealisticSensors.Labels.Instances.SettingStartsWithTwo", TestFlags)

bool FRSLabelsInstancesSettingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SettingTwo"));
    UStaticMeshComponent* Mesh = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    TestFalse(TEXT("the setting is off by default"), Rig.WS->bStartInstancesInTwoDraws);

    Rig.WS->bStartInstancesInTwoDraws = true;
    TestEqual(TEXT("no instance reader: one draw whatever the setting"), Rig.WS->InstanceDraws(), 1);
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("set when the numbering begins: two draws over one mesh"), Rig.WS->InstanceDraws(), 2);
    TestEqual(TEXT("...in the tables too"), Rig.WS->GetInstanceTables()->Draws, 2);
    Rig.WS->bStartInstancesInTwoDraws = false;
    TestEqual(TEXT("cleared while the reader lives: still two"), Rig.WS->InstanceDraws(), 2);

    FLabelsRig::Shutdown(Seg);
    USemanticSegmentationSensor* Next = Rig.AddWithInstances(TEXT("SegNext"));
    FLabelsRig::Init(Next);
    TestEqual(TEXT("clear when the numbering begins again: one draw"), Rig.WS->InstanceDraws(), 1);
    Rig.WS->bStartInstancesInTwoDraws = true;
    TestEqual(TEXT("set while the reader lives: still one"), Rig.WS->InstanceDraws(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesPastTheLimitTest,
    "RealisticSensors.Labels.Instances.PastTheLimitKeepsClassAndWarnsOnce", TestFlags)

bool FRSLabelsInstancesPastTheLimitTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("have no instance number: a world has 65,279"), EAutomationExpectedErrorFlags::Contains, 1);
    // The world's one Warning is the message (plan item 12): the sensor's registration says nothing per mesh.
    RealisticSensorsTests::FTextCapture SensorLines(TEXT("RegisterActorInstances:"));
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PastTheLimit"));
    UStaticMeshComponent* First = Rig.SpawnNamed(TEXT("Limit_A"), TEXT("RS_Seg=7"));
    if (!Rig.WS || !First) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);

    // The seam: as if 65,278 numbers had been handed out.
    FRsLabelTablesTestAccess::SetNextInstanceNumber(*Rig.WS, RS::Labels::MaxInstanceNumber);
    UStaticMeshComponent* B = Rig.SpawnNamed(TEXT("Limit_B"), TEXT("RS_Seg=8"));
    UStaticMeshComponent* C = Rig.SpawnNamed(TEXT("Limit_C"), TEXT("RS_Seg=9"));
    if (!B || !C) { AddError(TEXT("could not spawn")); return false; }
    Rig.WS->DispatchPendingRescans();
    const uint32 NB = Rig.WS->InstanceIDOfMesh(B), NC = Rig.WS->InstanceIDOfMesh(C);
    UStaticMeshComponent* Numbered = NB != 0 ? B : C;
    UStaticMeshComponent* Past = NB != 0 ? C : B;
    const int32 PastClass = Past == B ? 8 : 9;
    if (!TestTrue(FString::Printf(TEXT("the last number goes to one of them, none to the other (got %u %u)"), NB, NC),
            (NB == RS::Labels::MaxInstanceNumber && NC == 0) || (NC == RS::Labels::MaxInstanceNumber && NB == 0)))
    {
        return false;
    }
    TestEqual(TEXT("the mesh past the limit keeps its class at rest"), State(Past), StateOf(true, PastClass));
    TestEqual(TEXT("...and is in no instance map (the sensor's records: the first mesh and the last number)"),
        Seg->GetInstanceMap().Num(), 2);

    Rig.WS->LendInstanceStencils(ERsInstanceByte::Low);
    TestEqual(TEXT("low: the last number's low byte"), State(Numbered), StateOf(true, LowOf(RS::Labels::MaxInstanceNumber)));
    TestEqual(TEXT("low: the mesh past the limit wears its class"), State(Past), StateOf(true, PastClass));
    Rig.WS->LendInstanceStencils(ERsInstanceByte::High);
    TestEqual(TEXT("high: the last number's high byte, 254"), State(Numbered), StateOf(true, HighOf(RS::Labels::MaxInstanceNumber)));
    TestEqual(TEXT("high: the mesh past the limit wears 255, 'a class and no instance'"), State(Past),
        StateOf(true, RS::Labels::ClassOnlyHighByte));
    Rig.WS->ReturnLentStencils();
    TestEqual(TEXT("the return puts its class back"), State(Past), StateOf(true, PastClass));

    UStaticMeshComponent* D = Rig.SpawnNamed(TEXT("Limit_D"), TEXT("RS_Seg=10"));
    if (!D) { AddError(TEXT("could not spawn")); return false; }
    Rig.WS->DispatchPendingRescans();
    TestEqual(TEXT("a later mesh is past the limit too (and the Warning is not said again)"), Rig.WS->InstanceIDOfMesh(D), 0u);
    TestEqual(TEXT("the sensor's registration said nothing of them"), SensorLines.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesSecondSensorTest,
    "RealisticSensors.Labels.Instances.SecondSensorReadsTheSameNumbers", TestFlags)

bool FRSLabelsInstancesSecondSensorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("SecondSameNumbers"));
    UStaticMeshComponent* A = Rig.SpawnNamed(TEXT("Same_A"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* B = Rig.SpawnNamed(TEXT("Same_B"), nullptr, TEXT("RS_Seg=8"));
    UStaticMeshComponent* B2 = Rig.AddMesh(B, TEXT("Part"), TEXT("RS_Seg=9"));
    if (!Rig.WS || !A || !B || !B2) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* First = Rig.AddWithInstances(TEXT("SegFirst"));
    FLabelsRig::Init(First);
    const TSharedPtr<const FRsInstanceTables> Before = Rig.WS->GetInstanceTables();
    USemanticSegmentationSensor* Second = Rig.AddWithInstances(TEXT("SegSecond"));
    FLabelsRig::Init(Second);
    const TSharedPtr<const FRsInstanceTables> After = Rig.WS->GetInstanceTables();
    TestTrue(TEXT("the second start changed no label or number: the same block"), After == Before);
    for (const UStaticMeshComponent* M : { A, B, B2 })
    {
        const uint32 N = Rig.WS->InstanceIDOfMesh(M);
        const int32 Class = Rig.WS->ClassOfMesh(M);
        TestTrue(FString::Printf(TEXT("%s: number %u reads its class %d in the tables"), *M->GetName(), N, Class),
            N != 0 && After->ClassOfInstance.IsValidIndex(N) && After->ClassOfInstance[N] == Class);
        for (const USemanticSegmentationSensor* S : { First, Second })
        {
            const FInstanceInfo* Info = S->GetInstanceMap().Find(N);
            TestTrue(FString::Printf(TEXT("%s's map holds %u with class %d"), *S->GetName(), N, Class), Info && Info->ClassID == Class);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsInstancesNoNumberDrawsTwiceTest,
    "RealisticSensors.Labels.Instances.ALabelledMeshWithoutANumberMakesTheWorldDrawTwice", TestFlags)

bool FRSLabelsInstancesNoNumberDrawsTwiceTest::RunTest(const FString& Parameters)
{
    // Every number handed out is below 256, and one labelled mesh gets none: its class-only pair reads only with two
    // draws, so the world draws twice.
    AddExpectedErrorPlain(TEXT("have no instance number: a world has 65,279"), EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("NoNumberDrawsTwice"));
    UStaticMeshComponent* First = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !First) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    if (!TestEqual(TEXT("precondition: one number below 256, one draw"), Rig.WS->InstanceDraws(), 1)) { return false; }

    // The seam: the counter past the last number, as if every number had been handed out; none above 255 was.
    FRsLabelTablesTestAccess::SetNextInstanceNumber(*Rig.WS, RS::Labels::MaxInstanceNumber + 1);
    UStaticMeshComponent* Late = Rig.Spawn(TEXT("RS_Seg=8"));
    if (!Late) { AddError(TEXT("could not spawn")); return false; }
    Rig.WS->DispatchPendingRescans();
    if (!TestEqual(TEXT("precondition: the late mesh has no number"), Rig.WS->InstanceIDOfMesh(Late), 0u)) { return false; }
    TestEqual(TEXT("the world draws twice"), Rig.WS->InstanceDraws(), 2);
    TestEqual(TEXT("...in the tables too"), Rig.WS->GetInstanceTables()->Draws, 2);
    Rig.WS->LendInstanceStencils(ERsInstanceByte::High);
    TestEqual(TEXT("the second draw shows its 'no instance' byte"), State(Late), StateOf(true, RS::Labels::ClassOnlyHighByte));
    Rig.WS->ReturnLentStencils();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLoanClassZeroTest,
    "RealisticSensors.Labels.Loan.AMeshTaggedClassZeroIsLentZero", TestFlags)

bool FRSLabelsLoanClassZeroTest::RunTest(const FString& Parameters)
{
    // A mesh tagged class 0 has no number; with a thermal override it rests on a private number, so a lent 0 shows.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ClassZeroLent"));
    UStaticMeshComponent* Zero = Rig.Spawn(TEXT("RS_Seg=0"));
    UStaticMeshComponent* Seven = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Zero || !Seven) { AddError(TEXT("rig setup failed")); return false; }
    Zero->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const int32 Private = Zero->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: no number, a private number at rest (%s)"), *State(Zero)),
            Rig.WS->InstanceIDOfMesh(Zero) == 0 && Zero->bRenderCustomDepth && Private > 28)) { return false; }

    Rig.WS->LendInstanceStencils(ERsInstanceByte::Low);
    TestEqual(TEXT("low: a mesh tagged class 0 is lent 0"), State(Zero), StateOf(true, 0));
    Rig.WS->LendInstanceStencils(ERsInstanceByte::High);
    TestEqual(TEXT("high: 0"), State(Zero), StateOf(true, 0));
    Rig.WS->ReturnLentStencils();
    TestEqual(TEXT("the return puts its private number back"), State(Zero), StateOf(true, Private));
    return true;
}

// ============================================================================
// Records name the part's class and the owner's (RS ADR-0052)
// ============================================================================

namespace
{
    /** The instances[] entries of the instance_map.json a shut-down sensor of the rig wrote last, by component name. */
    TMap<FString, TSharedPtr<FJsonObject>> FinalMapEntries(const FLabelsRig& Rig, const TCHAR* SensorName)
    {
        TMap<FString, TSharedPtr<FJsonObject>> Out;
        TArray<FString> Maps;
        IFileManager::Get().FindFilesRecursive(Maps, *(Rig.Root / SensorName), TEXT("instance_map.json"), true, false);
        FString Text;
        TSharedPtr<FJsonObject> Root;
        if (Maps.Num() != 1 || !FFileHelper::LoadFileToString(Text, *Maps[0])
            || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
        {
            return Out;
        }
        const TArray<TSharedPtr<FJsonValue>>* Instances = nullptr;
        if (Root->TryGetArrayField(TEXT("instances"), Instances))
        {
            for (const TSharedPtr<FJsonValue>& V : *Instances)
            {
                const TSharedPtr<FJsonObject> E = V->AsObject();
                FString Component;
                if (E.IsValid() && E->TryGetStringField(TEXT("component_name"), Component))
                {
                    Out.Add(Component, E);
                }
            }
        }
        return Out;
    }

    /** "<id>/<name>" of a class key pair of an instance_map.json entry; "null/null" when both are null. */
    FString ClassPairOf(const TSharedPtr<FJsonObject>& Entry, const TCHAR* IdKey, const TCHAR* NameKey)
    {
        if (!Entry.IsValid() || !Entry->HasField(IdKey) || !Entry->HasField(NameKey)) { return TEXT("<missing>"); }
        const TSharedPtr<FJsonValue> Id = Entry->TryGetField(IdKey);
        const TSharedPtr<FJsonValue> Name = Entry->TryGetField(NameKey);
        const FString IdText = Id->IsNull() ? FString(TEXT("null")) : FString::Printf(TEXT("%d"), static_cast<int32>(Id->AsNumber()));
        const FString NameText = Name->IsNull() ? FString(TEXT("null")) : Name->AsString();
        return IdText + TEXT("/") + NameText;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsPartUnderActorTagTest,
    "RealisticSensors.Labels.Records.PartTagIsReadUnderAnActorTag", TestFlags)

bool FRSLabelsRecordsPartUnderActorTagTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("is not a valid integer or class name: the part takes its actor's class"),
        EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PartUnderActor"));
    // The CARLA palette: Car 14, Other 22, Dynamic 21 (as L00_Labels' car).
    UStaticMeshComponent* Body = Rig.Spawn(TEXT("RS_Seg=Car"));
    UStaticMeshComponent* Bumper = Rig.AddMesh(Body, TEXT("Bumper"), TEXT("RS_Seg=Other"));
    UStaticMeshComponent* Roof = Rig.AddMesh(Body, TEXT("Roof"), TEXT("RS_Seg=NoSuchClass"));
    if (!Rig.WS || !Body || !Bumper || !Roof) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestEqual(TEXT("the part shows its actor's class (the stencil at rest)"), State(Bumper), StateOf(true, 14));
    TestEqual(TEXT("...and so does the part whose own tag names no class"), State(Roof), StateOf(true, 14));
    uint8 Owner = 0;
    TestTrue(TEXT("the world's record: the part's class is its own tag's"), Rig.WS->PartClassOf(Bumper) == 22);
    TestTrue(TEXT("...its owner's class the actor tag's"), Rig.WS->OwnerClassOf(Bumper, Owner) && Owner == 14);
    TestTrue(TEXT("...a mesh with no own tag: the actor's class as its part class"), Rig.WS->PartClassOf(Body) == 14);
    TestTrue(TEXT("...an own tag that names no class: the actor's class"), Rig.WS->PartClassOf(Roof) == 14);

    const FInstanceInfo* Info = Seg->GetInstanceMap().Find(Rig.WS->InstanceIDOfMesh(Bumper));
    TestTrue(TEXT("the sensor's record of the part: class Car, part Other, owner Car"),
        Info && Info->ClassID == 14 && Info->PartClassID == 22 && Info->bOwnerTagged && Info->OwnerClassID == 14);

    FLabelsRig::Shutdown(Seg);   // writes its final map
    const TMap<FString, TSharedPtr<FJsonObject>> Map = FinalMapEntries(Rig, TEXT("Seg"));
    if (!TestEqual(TEXT("the final map holds the three meshes"), Map.Num(), 3)) { return false; }
    TestEqual(TEXT("instance_map.json: the bumper's class"), ClassPairOf(Map.FindRef(TEXT("Bumper")), TEXT("class_id"), TEXT("class_name")),
        FString(TEXT("14/Car")));
    TestEqual(TEXT("...its part class"), ClassPairOf(Map.FindRef(TEXT("Bumper")), TEXT("part_class_id"), TEXT("part_class_name")),
        FString(TEXT("22/Other")));
    TestEqual(TEXT("...its owner's class"), ClassPairOf(Map.FindRef(TEXT("Bumper")), TEXT("owner_class_id"), TEXT("owner_class_name")),
        FString(TEXT("14/Car")));
    TestEqual(TEXT("the body's part class is the actor's"),
        ClassPairOf(Map.FindRef(Body->GetName()), TEXT("part_class_id"), TEXT("part_class_name")), FString(TEXT("14/Car")));
    TestEqual(TEXT("the roof's part class is the actor's"),
        ClassPairOf(Map.FindRef(TEXT("Roof")), TEXT("part_class_id"), TEXT("part_class_name")), FString(TEXT("14/Car")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsOwnerNullTest,
    "RealisticSensors.Labels.Records.OwnerClassIsNullWithoutAnActorTag", TestFlags)

bool FRSLabelsRecordsOwnerNullTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("OwnerNull"));
    UStaticMeshComponent* Mesh = Rig.Spawn(nullptr, TEXT("RS_Seg=Truck"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    uint8 Owner = 0;
    TestTrue(TEXT("the world's record: its part class is its class"), Rig.WS->PartClassOf(Mesh) == Rig.WS->ClassOfMesh(Mesh)
        && Rig.WS->ClassOfMesh(Mesh) == 15);
    TestFalse(TEXT("...and it has no owner class"), Rig.WS->OwnerClassOf(Mesh, Owner));

    FLabelsRig::Shutdown(Seg);
    const TMap<FString, TSharedPtr<FJsonObject>> Map = FinalMapEntries(Rig, TEXT("Seg"));
    const TSharedPtr<FJsonObject> Entry = Map.FindRef(Mesh->GetName());
    TestEqual(TEXT("instance_map.json: its part class is its own"),
        ClassPairOf(Entry, TEXT("part_class_id"), TEXT("part_class_name")), FString(TEXT("15/Truck")));
    TestEqual(TEXT("...and its owner class is null"),
        ClassPairOf(Entry, TEXT("owner_class_id"), TEXT("owner_class_name")), FString(TEXT("null/null")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsPartRetagTest,
    "RealisticSensors.Labels.Records.PartRetagMintsANewNumber", TestFlags)

bool FRSLabelsRecordsPartRetagTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PartRetag"));
    UStaticMeshComponent* Body = Rig.Spawn(TEXT("RS_Seg=Car"));
    UStaticMeshComponent* Bumper = Rig.AddMesh(Body, TEXT("Bumper"), TEXT("RS_Seg=Other"));
    if (!Rig.WS || !Body || !Bumper) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }

    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const uint32 Before = Rig.WS->InstanceIDOfMesh(Bumper);
    const uint32 BodyNumber = Rig.WS->InstanceIDOfMesh(Body);
    if (!TestTrue(TEXT("precondition: the bumper is numbered and recorded with part class Other"),
            Before != 0 && Seg->GetInstanceMap().Contains(Before) && Seg->GetInstanceMap()[Before].PartClassID == 22)) { return false; }

    Bumper->ComponentTags = { FName(TEXT("RS_Seg=Dynamic")) };
    Rig.WS->NotifyActorMutated(Body->GetOwner());   // what set_actor_tags does
    const uint32 After = Rig.WS->InstanceIDOfMesh(Bumper);
    TestEqual(TEXT("the class it shows does not change"), State(Bumper), StateOf(true, 14));
    TestTrue(FString::Printf(TEXT("the world gives it a new number (%u, was %u)"), After, Before), After != 0 && After != Before);
    TestEqual(TEXT("the body keeps its number"), Rig.WS->InstanceIDOfMesh(Body), BodyNumber);
    const FInstanceInfo* Old = Seg->GetInstanceMap().Find(Before);
    const FInstanceInfo* New = Seg->GetInstanceMap().Find(After);
    TestTrue(TEXT("the sensor's map keeps the old record as it was (part class Other)"), Old && Old->PartClassID == 22);
    TestTrue(TEXT("...and holds the new number with part class Dynamic, class Car, owner Car"),
        New && New->PartClassID == 21 && New->ClassID == 14 && New->bOwnerTagged && New->OwnerClassID == 14);
    const FSegActorInfo* Actor = New ? Seg->ActorMap.Find(New->ActorID) : nullptr;
    TestTrue(TEXT("...on the same actor, whose earlier period closed"),
        Actor && Old && Old->ActorID == New->ActorID && Actor->Periods.Num() == 2 && Actor->Periods[0].EndFrame >= 0);
    return true;
}

namespace
{
    /** "class/part/owner" of the sensor's record of the number Mesh wears now ("owner" -1: none); "<no record>". */
    FString WornRecordOf(const USemanticSegmentationSensor* Seg, const USensorWorldSubsystem* WS, const UMeshComponent* Mesh)
    {
        const FInstanceInfo* Info = Seg->GetInstanceMap().Find(WS->InstanceIDOfMesh(Mesh));
        return Info ? FString::Printf(TEXT("%d/%d/%d"), Info->ClassID, Info->PartClassID, Info->bOwnerTagged ? Info->OwnerClassID : -1)
                    : FString(TEXT("<no record>"));
    }

    /** The end reasons of an actor's periods in the sensor's map, "open" for the one still open. */
    FString PeriodsOf(const TMap<uint32, FSegActorInfo>& ActorMap, uint32 ActorID)
    {
        const FSegActorInfo* Actor = ActorMap.Find(ActorID);
        if (!Actor) { return TEXT("<no actor>"); }
        TArray<FString> Bits;
        for (const FSegActorPeriod& P : Actor->Periods) { Bits.Add(P.EndFrame < 0 ? FString(TEXT("open")) : P.EndReason); }
        return FString::Join(Bits, TEXT(","));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsPartEditedBackTest,
    "RealisticSensors.Labels.Records.PartTagEditedBackTakesItsFirstNumberAgain", TestFlags)

bool FRSLabelsRecordsPartEditedBackTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("PartEditedBack"));
    UStaticMeshComponent* Body = Rig.Spawn(TEXT("RS_Seg=Car"));
    UStaticMeshComponent* Bumper = Rig.AddMesh(Body, TEXT("Bumper"), TEXT("RS_Seg=Other"));
    if (!Rig.WS || !Body || !Bumper) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const uint32 First = Rig.WS->InstanceIDOfMesh(Bumper);

    Bumper->ComponentTags = { FName(TEXT("RS_Seg=Dynamic")) };
    Rig.WS->NotifyActorMutated(Body->GetOwner());
    const uint32 Second = Rig.WS->InstanceIDOfMesh(Bumper);
    if (!TestTrue(FString::Printf(TEXT("precondition: the edit took a new number (%u, was %u)"), Second, First),
            First != 0 && Second != 0 && Second != First)) { return false; }

    Bumper->ComponentTags = { FName(TEXT("RS_Seg=Other")) };   // edited back
    Rig.WS->NotifyActorMutated(Body->GetOwner());
    TestEqual(TEXT("edited back: the world puts it on the number first given to that key"), Rig.WS->InstanceIDOfMesh(Bumper), First);
    TestEqual(TEXT("the sensor's record of the number it wears is true: class Car, part Other, owner Car"),
        WornRecordOf(Seg, Rig.WS, Bumper), FString(TEXT("14/22/14")));
    const FInstanceInfo* Other = Seg->GetInstanceMap().Find(Second);
    TestTrue(TEXT("...and the record of the other number still says Dynamic"), Other && Other->PartClassID == 21);
    const FInstanceInfo* Worn = Seg->GetInstanceMap().Find(First);
    TestEqual(TEXT("the actor's periods: one closed at each edit, one open from the edit back"),
        Worn ? PeriodsOf(Seg->ActorMap, Worn->ActorID) : FString(), FString(TEXT("reclassified,reclassified,open")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsActorTagAddedRemovedTest,
    "RealisticSensors.Labels.Records.ActorTagAddedThenRemovedPutsPartsBackOnTheirOwnNumbers", TestFlags)

bool FRSLabelsRecordsActorTagAddedRemovedTest::RunTest(const FString& Parameters)
{
    // A forklift tagged on its parts only (Truck, Pole, Fence), then an actor tag Car added and removed.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("ActorTagAddedRemoved"));
    UStaticMeshComponent* Body = Rig.Spawn(nullptr, TEXT("RS_Seg=Truck"));
    UStaticMeshComponent* Mast = Rig.AddMesh(Body, TEXT("Mast"), TEXT("RS_Seg=Pole"));
    UStaticMeshComponent* Pallet = Rig.AddMesh(Body, TEXT("Pallet"), TEXT("RS_Seg=Fence"));
    if (!Rig.WS || !Body || !Mast || !Pallet) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const TArray<UStaticMeshComponent*> Parts = { Body, Mast, Pallet };
    const TArray<FString> Own = { TEXT("15/15/-1"), TEXT("6/6/-1"), TEXT("5/5/-1") };
    const TArray<FString> UnderCar = { TEXT("14/15/14"), TEXT("14/6/14"), TEXT("14/5/14") };
    TArray<uint32> OwnNumbers;
    for (const UStaticMeshComponent* M : Parts) { OwnNumbers.Add(Rig.WS->InstanceIDOfMesh(M)); }

    AActor* Forklift = Body->GetOwner();
    Forklift->Tags.Add(FName(TEXT("RS_Seg=Car")));
    Rig.WS->NotifyActorMutated(Forklift);
    for (int32 i = 0; i < Parts.Num(); ++i)
    {
        TestTrue(FString::Printf(TEXT("%s under the actor tag: a new number"), *Parts[i]->GetName()),
            Rig.WS->InstanceIDOfMesh(Parts[i]) != 0 && Rig.WS->InstanceIDOfMesh(Parts[i]) != OwnNumbers[i]);
        TestEqual(FString::Printf(TEXT("%s under the actor tag: its record"), *Parts[i]->GetName()),
            WornRecordOf(Seg, Rig.WS, Parts[i]), UnderCar[i]);
    }

    Forklift->Tags.Reset();
    Rig.WS->NotifyActorMutated(Forklift);
    for (int32 i = 0; i < Parts.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("%s, the actor tag removed: back on its own number"), *Parts[i]->GetName()),
            Rig.WS->InstanceIDOfMesh(Parts[i]), OwnNumbers[i]);
        TestEqual(FString::Printf(TEXT("%s, the actor tag removed: its record is its own class, owner null"), *Parts[i]->GetName()),
            WornRecordOf(Seg, Rig.WS, Parts[i]), Own[i]);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsRecordsOwnerChangeAloneTest,
    "RealisticSensors.Labels.Records.OwnerChangeAloneTakesANewNumber", TestFlags)

bool FRSLabelsRecordsOwnerChangeAloneTest::RunTest(const FString& Parameters)
{
    // An actor tag of the class the part already has: class and part class do not change, the owner does.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("OwnerChangeAlone"));
    UStaticMeshComponent* Mesh = Rig.Spawn(nullptr, TEXT("RS_Seg=Truck"));
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    if (!Rig.UseTheDefaultList(*this)) { return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    const uint32 Untagged = Rig.WS->InstanceIDOfMesh(Mesh);
    if (!TestEqual(TEXT("precondition: a record with no owner"), WornRecordOf(Seg, Rig.WS, Mesh), FString(TEXT("15/15/-1")))) { return false; }

    AActor* Actor = Mesh->GetOwner();
    Actor->Tags.Add(FName(TEXT("RS_Seg=Truck")));
    Rig.WS->NotifyActorMutated(Actor);
    const uint32 Tagged = Rig.WS->InstanceIDOfMesh(Mesh);
    TestTrue(FString::Printf(TEXT("an actor tag of its own class added: a new number (%u, was %u)"), Tagged, Untagged),
        Tagged != 0 && Tagged != Untagged);
    TestEqual(TEXT("...whose record names the owner"), WornRecordOf(Seg, Rig.WS, Mesh), FString(TEXT("15/15/15")));
    const FInstanceInfo* Old = Seg->GetInstanceMap().Find(Untagged);
    TestTrue(TEXT("...and the first record still says no owner"), Old && !Old->bOwnerTagged);

    Actor->Tags.Reset();
    Rig.WS->NotifyActorMutated(Actor);
    TestEqual(TEXT("the actor tag removed: back on the number with no owner"), Rig.WS->InstanceIDOfMesh(Mesh), Untagged);
    TestEqual(TEXT("...whose record says no owner"), WornRecordOf(Seg, Rig.WS, Mesh), FString(TEXT("15/15/-1")));
    return true;
}

// ============================================================================
// Tables
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsGenerationNumbersTest,
    "RealisticSensors.Labels.Tables.GenerationMovesWhenANumberChangesHands", TestFlags)

bool FRSLabelsGenerationNumbersTest::RunTest(const FString& Parameters)
{
    // Every change here keeps every mesh's class: only a number changes hands.
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelsRig Rig(Fx, TEXT("GenerationNumbers"));
    UStaticMeshComponent* Hot = Rig.Spawn(TEXT("RS_Seg=7"));
    if (!Rig.WS || !Hot) { AddError(TEXT("rig setup failed")); return false; }
    Hot->GetOwner()->Tags.Add(FName(TEXT("RS_Thermal=45")));
    ULiDARSensor* Lidar = Rig.AddLidar(TEXT("Lidar"));
    FLabelsRig::Init(Lidar);

    const uint32 First = Rig.WS->GetLabelGeneration();
    uint32 Before = First;
    UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
    FLabelsRig::Init(Thermal);
    TestTrue(TEXT("a private number handed out moves the generation"), Rig.WS->GetLabelGeneration() != Before);
    Before = Rig.WS->GetLabelGeneration();
    FLabelsRig::Shutdown(Thermal);
    TestTrue(TEXT("...and one given back"), Rig.WS->GetLabelGeneration() != Before);

    Before = Rig.WS->GetLabelGeneration();
    USemanticSegmentationSensor* Seg = Rig.AddWithInstances(TEXT("Seg"));
    FLabelsRig::Init(Seg);
    TestTrue(TEXT("instance numbers handed out move it"), Rig.WS->GetLabelGeneration() != Before);
    Before = Rig.WS->GetLabelGeneration();
    FLabelsRig::Shutdown(Seg);
    TestTrue(TEXT("...and instance numbers given back (the last instance reader leaves)"), Rig.WS->GetLabelGeneration() != Before);
    TestEqual(TEXT("the mesh's class never changed"), static_cast<int32>(Rig.WS->ClassOfMesh(Hot)), 7);

    // Who keeps something per actor asks whose class changed: nobody's here, then the retagged one's, then anybody's.
    TSet<TObjectKey<AActor>> Relabelled;
    TestTrue(TEXT("no actor was relabelled by any of it"), Rig.WS->FindRelabelledSince(First, Relabelled) && Relabelled.Num() == 0);
    Before = Rig.WS->GetLabelGeneration();
    Hot->GetOwner()->Tags = { FName(TEXT("RS_Seg=9")) };
    Rig.WS->NotifyActorMutated(Hot->GetOwner());
    TestTrue(TEXT("a retag names its actor"), Rig.WS->FindRelabelledSince(Before, Relabelled) && Relabelled.Num() == 1
             && Relabelled.Contains(TObjectKey<AActor>(Hot->GetOwner())));
    Relabelled.Reset();
    TestTrue(TEXT("... to whoever looked before it alone"), Rig.WS->FindRelabelledSince(Rig.WS->GetLabelGeneration(), Relabelled) && Relabelled.Num() == 0);
    FLabelsRig::Shutdown(Lidar);
    TestFalse(TEXT("the last reader's leave may have changed any"), Rig.WS->FindRelabelledSince(Before, Relabelled));
    return true;
}

// ============================================================================
// Benchmarks
// ============================================================================

// The two benchmarks below run outside the fast lane, under RSPerf (the full lane's rsperf step,
// -ExecCmds="Automation RunTests RSPerf;Quit"). RunTests matches its filter anywhere in a test's path, so a path
// containing "RealisticSensors" would still run there. Each keeps a small twin in the RealisticSensors suite for what it
// asserts about behaviour; the numbers are the benchmark's alone, printed, never judged.

namespace
{
    /** LidarClassLookup: NumColumns x NumRows tagged boxes on a ring 20 m round the origin (column c of class 7 + c % 5),
     *  and two LiDARs there, one with labels (a label reader) and one without, each casting the same revolution of
     *  RaysPerScan rays, interleaved, until each has MinHits hits. Asserts the hit counts are equal, every labelled point
     *  carries the class of the box it hit (told by its bearing) and every unlabelled one class 0; prints the time of
     *  each per 100,000 hits. The traces and the class read are timed (CastRays), nothing of the export. */
    bool RunLidarClassLookup(FAutomationTestBase& Test, int32 NumColumns, int32 NumRows, int32 RaysPerScan, int64 MinHits)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        FLabelsRig Rig(Fx, TEXT("LidarClassLookup"));
        UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));   // 100 cm, centred
        if (!Rig.WS || !Cube) { Test.AddError(TEXT("rig setup failed")); return false; }

        const double Radius = 2000.0;
        const double Step = 360.0 / NumColumns;
        const double Width = 0.8 * 2.0 * UE_DOUBLE_PI * Radius / NumColumns;   // a gap of a fifth between columns
        const double RowPitch = 600.0 / NumRows;                                // rows span -3 m to +3 m
        const auto ClassOfColumn = [](int32 Column) { return 7 + Column % 5; };
        for (int32 Column = 0; Column < NumColumns; ++Column)
        {
            const double Azimuth = Step * Column;
            const FVector Out(FMath::Cos(FMath::DegreesToRadians(Azimuth)), FMath::Sin(FMath::DegreesToRadians(Azimuth)), 0.0);
            for (int32 Row = 0; Row < NumRows; ++Row)
            {
                const FVector At = Out * Radius + FVector(0.0, 0.0, -300.0 + RowPitch * (Row + 0.5));
                AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>(At, FRotator(0.0, Azimuth, 0.0));
                if (!A) { Test.AddError(TEXT("rig setup failed: a box did not spawn")); return false; }
                UStaticMeshComponent* Box = A->GetStaticMeshComponent();
                Box->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: a Static component refuses it
                Box->SetStaticMesh(Cube);
                Box->SetWorldScale3D(FVector(0.2, Width / 100.0, 0.8 * RowPitch / 100.0));
                Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
                Box->SetCollisionResponseToAllChannels(ECR_Block);
                A->Tags.Add(FName(*FString::Printf(TEXT("RS_Seg=%d"), ClassOfColumn(Column))));
            }
        }

        const auto AddRing = [&Rig](const TCHAR* Name, bool bLabels)
        {
            ULiDARSensor* L = Rig.AddLidar(Name);
            L->LabelConfig.bEnableSemanticLabels = bLabels;
            L->ScanConfig.ScanMode = EScanMode::Rotating;
            L->ScanConfig.Channels = 32;
            L->ScanConfig.UpperFOV = 10.0f;
            L->ScanConfig.LowerFOV = -10.0f;
            L->ScanConfig.HorizontalFOV = 360.0f;
            FLabelsRig::Init(L);
            return L;
        };
        ULiDARSensor* On = AddRing(TEXT("LidarLabelsOn"), true);
        ULiDARSensor* Off = AddRing(TEXT("LidarLabelsOff"), false);
        if (!Test.TestTrue(TEXT("precondition: both LiDARs started, the labelled one a label reader"),
                FLabelsRig::Started(On) && FLabelsRig::Started(Off) && Rig.WS->IsLabelReader(On) && !Rig.WS->IsLabelReader(Off)))
        {
            return false;
        }

        TArray<FVector> Directions;
        TArray<uint16> Channels;
        FRSLiDARLabelsTestAccess::Revolution(On, RaysPerScan, Directions, Channels);
        double Seconds[2] = { 0.0, 0.0 };   // [labels off, labels on]
        int64 Hits[2] = { 0, 0 };
        int64 WrongClass = 0;
        int64 OffClassed = 0;
        TSet<int32> Seen;
        int32 Scans = 0;
        // Interleaved, the order swapped every round (on, off, off, on, ...), whole rounds only.
        for (int32 Round = 0; (Hits[0] < MinHits || Hits[1] < MinHits || Round % 2 != 0) && Round < 64; ++Round)
        {
            for (int32 k = 0; k < 2; ++k)
            {
                const int32 Arm = (Round + k + 1) % 2;   // 1 (on) first in even rounds
                ULiDARSensor* L = Arm ? On : Off;
                const double T0 = FPlatformTime::Seconds();
                FRSLiDARLabelsTestAccess::Cast(L, Directions, Channels, Round);
                Seconds[Arm] += FPlatformTime::Seconds() - T0;
                const TArray<FLiDARPoint>& Points = FRSLiDARLabelsTestAccess::Points(L);
                Hits[Arm] += Points.Num();
                for (const FLiDARPoint& P : Points)
                {
                    if (!Arm) { OffClassed += P.ClassID != 0 ? 1 : 0; continue; }
                    double Bearing = FMath::RadiansToDegrees(FMath::Atan2(P.Position.Y, P.Position.X));
                    Bearing = Bearing < 0.0 ? Bearing + 360.0 : Bearing;
                    const int32 Column = FMath::RoundToInt32(Bearing / Step) % NumColumns;
                    WrongClass += P.ClassID != ClassOfColumn(Column) ? 1 : 0;
                    Seen.Add(P.ClassID);
                }
            }
            ++Scans;
        }

        Test.TestTrue(FString::Printf(TEXT("each way has at least %lld hits (on %lld, off %lld)"), MinHits, Hits[1], Hits[0]),
            Hits[0] >= MinHits && Hits[1] >= MinHits);
        Test.TestEqual(TEXT("labels on and off hit the same number of times"), Hits[1], Hits[0]);
        Test.TestEqual(TEXT("every labelled point carries the class of the box it hit"), WrongClass, static_cast<int64>(0));
        Test.TestEqual(TEXT("...the labelled points carry every class of the ring"), Seen.Num(), FMath::Min(5, NumColumns));
        Test.TestEqual(TEXT("every unlabelled point carries class 0"), OffClassed, static_cast<int64>(0));
        const auto MsPer100k = [](double S, int64 N) { return N > 0 ? S * 1e3 * 100000.0 / static_cast<double>(N) : 0.0; };
        Test.AddInfo(FString::Printf(TEXT("Labels: LiDAR class lookup over %d tagged boxes, %d rays a scan, %d interleaved scans each "
            "way, %lld hits each way: labels on %.3f ms per 100,000 hits, labels off %.3f ms, difference %.3f ms"),
            NumColumns * NumRows, Directions.Num(), Scans, Hits[1], MsPer100k(Seconds[1], Hits[1]), MsPer100k(Seconds[0], Hits[0]),
            MsPer100k(Seconds[1], Hits[1]) - MsPer100k(Seconds[0], Hits[0])));
        return true;
    }

    /** ThermalTableRebuild: NumMeshes meshes tagged 7, 8 and 9 in turn (ThermalPalette), every OverrideEvery-th with a
     *  thermal override of its own temperature, and a started stencil-mode thermal sensor. Rebuilds times one mesh is
     *  retagged (7 and 9 in turn, NotifyActorMutated), each a move of the label generation, and what thermal does to
     *  follow (RefreshStencilTable, which builds the world's tables first) is timed; then Frames lookups of a synthetic
     *  Width x Height stencil picture (RS::Thermal::PopulatePerPixelFromLUT). Asserts the generation
     *  moved at every retag, the table after the last rebuild (each class's values, each override on its number) and the
     *  last frame's pixels. */
    bool RunThermalTableRebuild(FAutomationTestBase& Test, int32 NumMeshes, int32 OverrideEvery, int32 Rebuilds,
        int32 Width, int32 Height, int32 Frames)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        FLabelsRig Rig(Fx, TEXT("ThermalTableRebuild"));
        FString Why;
        if (!Rig.WS || !Test.TestTrue(TEXT("precondition: the world takes the asset"), Rig.WS->SetLabelDefinition(ThermalPalette(), TEXT("RS_Seg="), Why)))
        {
            return false;
        }
        TArray<UStaticMeshComponent*> Meshes;
        TArray<TPair<UStaticMeshComponent*, float>> Overridden;
        for (int32 i = 0; i < NumMeshes; ++i)
        {
            UStaticMeshComponent* Mesh = Rig.Spawn(*FString::Printf(TEXT("RS_Seg=%d"), 7 + i % 3));
            if (!Mesh) { Test.AddError(TEXT("rig setup failed")); return false; }
            Meshes.Add(Mesh);
            if (i % OverrideEvery == 0)
            {
                const float Held = 60.0f + static_cast<float>(Overridden.Num());
                Mesh->GetOwner()->Tags.Add(FName(*FString::Printf(TEXT("RS_Thermal=%.0f"), Held)));
                Overridden.Add({ Mesh, Held });
            }
        }
        UThermalSensor* Thermal = Rig.AddThermal(TEXT("Thermal"), EThermalSourceMode::Stencil);
        FLabelsRig::Init(Thermal);
        const auto TempOf = [Thermal](int32 Stencil) { return FRSThermalLabelsTestAccess::Next(Thermal, Stencil).Temperature; };
        if (!Test.TestTrue(TEXT("precondition: the thermal sensor started, a label reader"), FLabelsRig::Started(Thermal) && Rig.WS->IsLabelReader(Thermal))
            || !Test.TestEqual(TEXT("precondition: the first override reads its temperature"), TempOf(Overridden[0].Key->CustomDepthStencilValue), Overridden[0].Value))
        {
            return false;
        }

        // The retagged mesh: the second, class 8 and no override.
        UStaticMeshComponent* Moved = Meshes[1];
        int32 NotMoved = 0;
        double Total = 0.0, Least = TNumericLimits<double>::Max(), Most = 0.0;
        for (int32 k = 0; k < Rebuilds; ++k)
        {
            const uint32 Before = Rig.WS->GetLabelGeneration();
            Moved->GetOwner()->Tags.Reset();
            Moved->GetOwner()->Tags.Add(FName(k % 2 == 0 ? TEXT("RS_Seg=7") : TEXT("RS_Seg=9")));
            Rig.WS->NotifyActorMutated(Moved->GetOwner());   // set_actor_tags' route
            NotMoved += Rig.WS->GetLabelGeneration() == Before ? 1 : 0;
            const double T0 = FPlatformTime::Seconds();
            FRSThermalLabelsTestAccess::Rebuild(Thermal);
            const double Us = (FPlatformTime::Seconds() - T0) * 1e6;
            Total += Us;
            Least = FMath::Min(Least, Us);
            Most = FMath::Max(Most, Us);
        }
        Test.TestEqual(TEXT("every retag moved the label generation"), NotMoved, 0);

        // The table after the last rebuild.
        const int32 LastClass = Rebuilds % 2 == 1 ? 7 : 9;
        Test.TestEqual(TEXT("the retagged mesh rests on its last class"), static_cast<int32>(Moved->CustomDepthStencilValue), LastClass);
        Test.TestEqual(TEXT("class 7 reads its values (10 C)"), TempOf(7), 10.0f);
        Test.TestEqual(TEXT("class 8 reads its values (30 C)"), TempOf(8), 30.0f);
        Test.TestEqual(TEXT("class 9 reads its values (50 C)"), TempOf(9), 50.0f);
        int32 OverridesWrong = 0;
        for (const TPair<UStaticMeshComponent*, float>& O : Overridden)
        {
            OverridesWrong += TempOf(O.Key->CustomDepthStencilValue) != O.Value ? 1 : 0;
        }
        Test.TestEqual(FString::Printf(TEXT("each of the %d overrides reads its temperature on its number"), Overridden.Num()), OverridesWrong, 0);

        // The export's per-pixel lookup of a synthetic picture: unlabelled, the three classes, each override's number.
        TArray<uint8> Values = { 0, 7, 8, 9 };
        TArray<float> Expected = { 0.0f, 10.0f, 30.0f, 50.0f };
        for (const TPair<UStaticMeshComponent*, float>& O : Overridden)
        {
            Values.Add(static_cast<uint8>(O.Key->CustomDepthStencilValue));
            Expected.Add(O.Value);
        }
        TArray<uint8> Picture;
        Picture.SetNumUninitialized(Width * Height);
        for (int32 i = 0; i < Picture.Num(); ++i) { Picture[i] = Values[i % Values.Num()]; }
        double LookupSeconds = 0.0;
        TArray<float> Surface;
        for (int32 f = 0; f < Frames; ++f)
        {
            LookupSeconds += FRSThermalLabelsTestAccess::ExportPicture(Thermal, f, Picture, Surface);
        }
        int32 PixelsWrong = 0;
        for (int32 i = 0; i < Values.Num() && i < Surface.Num(); ++i)
        {
            PixelsWrong += (Values[i] == 0 ? !FMath::IsNaN(Surface[i]) : Surface[i] != Expected[i]) ? 1 : 0;
        }
        Test.TestEqual(TEXT("the last frame's pixels read the table (NaN unlabelled, each class's and override's temperature)"), PixelsWrong, 0);
        Test.TestEqual(TEXT("...over the whole picture"), Surface.Num(), Picture.Num());

        Test.AddInfo(FString::Printf(TEXT("Labels: thermal table over %d meshes (%d overrides): %d rebuilds, %.2f us per rebuild "
            "(least %.2f, most %.2f); the export's per-pixel lookup of a %dx%d picture: %.3f ms per frame over %d frames"),
            NumMeshes, Overridden.Num(), Rebuilds, Rebuilds > 0 ? Total / Rebuilds : 0.0, Least, Most, Width, Height,
            Frames > 0 ? LookupSeconds * 1e3 / Frames : 0.0, Frames));
        return true;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPerfLidarClassLookupTest,
    "RSPerf.Labels.LidarClassLookup", TestFlags)

bool FRSLabelsPerfLidarClassLookupTest::RunTest(const FString& Parameters)
{
    return RunLidarClassLookup(*this, /*NumColumns*/ 100, /*NumRows*/ 10, /*RaysPerScan*/ 100000, /*MinHits*/ 100000);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLidarClassLookupTest,
    "RealisticSensors.Labels.LidarClassLookup", TestFlags)

bool FRSLabelsLidarClassLookupTest::RunTest(const FString& Parameters)
{
    // The benchmark's behaviour at a fast-lane size (RSPerf.Labels.LidarClassLookup).
    return RunLidarClassLookup(*this, /*NumColumns*/ 20, /*NumRows*/ 5, /*RaysPerScan*/ 8000, /*MinHits*/ 5000);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsPerfThermalTableRebuildTest,
    "RSPerf.Labels.ThermalTableRebuild", TestFlags)

bool FRSLabelsPerfThermalTableRebuildTest::RunTest(const FString& Parameters)
{
    return RunThermalTableRebuild(*this, /*NumMeshes*/ 1000, /*OverrideEvery*/ 50, /*Rebuilds*/ 200, /*Width*/ 640, /*Height*/ 512, /*Frames*/ 20);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsThermalTableRebuildTest,
    "RealisticSensors.Labels.ThermalTableRebuild", TestFlags)

bool FRSLabelsThermalTableRebuildTest::RunTest(const FString& Parameters)
{
    // The benchmark's behaviour at a fast-lane size (RSPerf.Labels.ThermalTableRebuild).
    return RunThermalTableRebuild(*this, /*NumMeshes*/ 100, /*OverrideEvery*/ 25, /*Rebuilds*/ 5, /*Width*/ 64, /*Height*/ 32, /*Frames*/ 2);
}

#endif // WITH_DEV_AUTOMATION_TESTS
