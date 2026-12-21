// ThermalMotionHoldTests.cpp — vertex movement (World Position Offset) held off on every mesh of a world while a
// thermal sensor asks for it (RS ADR-0055).
//
// PURPOSE
// A thermal sensor setting, Config.bDisableWorldPositionOffset: from the start of a sensor started with it on to its
// shutdown, vertex movement is off on every static and skinned mesh of the world, in every sensor
// (UVertexMotionHoldSubsystem; game and play-in-editor worlds only), so leaves and grass stand still in every camera.
//
// WHAT IS DRIVEN (all under -nullrhi)
//   .VertexMotionHold.TwoHoldersLastRestores: the first holder turns every mesh's movement off; the hold lives
//     until the LAST holder leaves; then each mesh it turned off gets its movement back, and one that was off before
//     stays off.
//   .VertexMotionHold.LaterComponentsAreHeld: a mesh made while held is turned off by the end-of-frame updates
//     the engine sends before every render (a scene capture and every frame), and gets its movement back at the end.
//   .VertexMotionHold.AcquireAfterADeadHolderBindsOnce: a holder that comes while the only holder before it was
//     destroyed without a Release takes the hold over, and no pre-render binding outlives the hold's end.
//   .VertexMotionHold.GameWorldsOnly: it exists in game and play-in-editor worlds, not in editor worlds (a level saved
//     there would keep a switch the hold turned off).
//   .VertexMotionHold.ThermalSensorSetting: through the sensor, the setting as it stands at the sensor's start
//     holds until its shutdown (the hold taken or not, and sensor_config.json saying which); a change on the started
//     sensor has no effect and gives one Warning; a start after it takes the new value; a sensor destroyed while
//     holding stops holding at the next sweep.
//
// WHAT THIS IS NOT
// The picture: that with the setting every sensor sees the meshes at rest. That needs a real GPU.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.VertexMotionHold; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestNullRhiReadback.h"
#include "../TestRenderNotingThermalSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/VertexMotionHoldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A Movable engine cube in World (its component's movement switch on, the engine's default). */
    UStaticMeshComponent* SpawnCube(UWorld* World)
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>();
        if (!Mesh || !Actor)
        {
            return nullptr;
        }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        return SMC;
    }

    bool Moves(const UStaticMeshComponent* SMC) { return SMC && SMC->bEvaluateWorldPositionOffset != 0; }

    /** A Manual material-mode test sensor of 16 x 16 on the fixture's host, registered, not started. */
    UTestRenderNotingThermalSensor* AddSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name)
    {
        UTestRenderNotingThermalSensor* S = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        S->Config.SourceMode = EThermalSourceMode::Material;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    bool Start(FAutomationTestBase& Test, UTestRenderNotingThermalSensor* S)
    {
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return Test.TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized());
    }

    bool CaptureOnce(UThermalSensor* S, int64 Frame, int64& PreviousNs)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        return S->PerformCapture(Timing);
    }

    /** `thermal_config.world_position_offset_disabled` of the sensor's sensor_config.json, as "true", "false" or
     *  "<absent>". */
    FString ConfigSays(const UThermalSensor* S)
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(S)->PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Thermal = nullptr;
        bool bValue = false;
        if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root) && Root.IsValid()
            && Root->TryGetObjectField(TEXT("thermal_config"), Thermal) && Thermal
            && (*Thermal)->TryGetBoolField(TEXT("world_position_offset_disabled"), bValue))
        {
            return bValue ? TEXT("true") : TEXT("false");
        }
        return TEXT("<absent>");
    }

    /** Collects the log lines that contain Needle while it is registered with GLog. */
    struct FLineCounter : public FOutputDevice
    {
        FString Needle;
        TArray<FString> Lines;
        explicit FLineCounter(const FString& InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FLineCounter() override { GLog->RemoveOutputDevice(this); }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, *Needle))
            {
                Lines.Add(V);
            }
        }
        int32 Num() const
        {
            GLog->Flush();
            return Lines.Num();
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSVertexMotionHoldTwoHoldersTest,
    "RealisticSensors.VertexMotionHold.TwoHoldersLastRestores", TestFlags)

bool FRSVertexMotionHoldTwoHoldersTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UVertexMotionHoldSubsystem* Hold = Fx.World->GetSubsystem<UVertexMotionHoldSubsystem>();
    UStaticMeshComponent* Moving = SpawnCube(Fx.World);
    UStaticMeshComponent* OffBefore = SpawnCube(Fx.World);
    if (!TestNotNull(TEXT("precondition: the hold"), Hold) || !TestNotNull(TEXT("precondition: a cube"), Moving)
        || !TestNotNull(TEXT("precondition: another cube"), OffBefore))
    {
        return false;
    }
    OffBefore->SetEvaluateWorldPositionOffset(false);
    TestTrue(TEXT("precondition: the cube's movement is on"), Moves(Moving));
    UObject* A = Fx.World->SpawnActor<AActor>();
    UObject* B = Fx.World->SpawnActor<AActor>();

    Hold->Acquire(A);
    TestTrue(TEXT("held after the first holder"), Hold->IsHeld());
    TestFalse(TEXT("the moving cube is turned off"), Moves(Moving));
    TestEqual(TEXT("one component turned off (the other was off already)"), Hold->NumHeldComponents(), 1);
    Hold->Acquire(B);
    Hold->Acquire(B);   // twice: still one holder
    Hold->Release(A);
    TestTrue(TEXT("still held while the second holder is there"), Hold->IsHeld());
    TestFalse(TEXT("the cube stays off while a holder is there"), Moves(Moving));
    Hold->Release(B);
    TestFalse(TEXT("not held after the last holder left"), Hold->IsHeld());
    TestTrue(TEXT("the cube's movement is back"), Moves(Moving));
    TestFalse(TEXT("the cube that was off before stays off"), Moves(OffBefore));
    Hold->Release(B);   // not a holder: nothing
    TestTrue(TEXT("a release by no holder changes nothing"), Moves(Moving));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSVertexMotionHoldDeadHolderTest,
    "RealisticSensors.VertexMotionHold.AcquireAfterADeadHolderBindsOnce", TestFlags)

bool FRSVertexMotionHoldDeadHolderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UVertexMotionHoldSubsystem* Hold = Fx.World->GetSubsystem<UVertexMotionHoldSubsystem>();
    UStaticMeshComponent* Cube = SpawnCube(Fx.World);
    if (!TestNotNull(TEXT("precondition: the hold"), Hold) || !TestNotNull(TEXT("precondition: a cube"), Cube))
    {
        return false;
    }
    AActor* Dead = Fx.World->SpawnActor<AActor>();
    UObject* Next = Fx.World->SpawnActor<AActor>();
    Hold->Acquire(Dead);
    TestFalse(TEXT("precondition: held by the first holder"), Moves(Cube));
    // Destroyed without a Release: no sweep has run since, so the hold is still bound.
    Dead->Destroy();
    TestFalse(TEXT("precondition: the destroyed holder holds nothing"), Hold->IsHeld());
    Hold->Acquire(Next);
    TestTrue(TEXT("the new holder holds"), Hold->IsHolder(Next));
    TestFalse(TEXT("the cube stays off"), Moves(Cube));
    Hold->Release(Next);
    TestTrue(TEXT("the hold ended: the cube moves again"), Moves(Cube));
    // Before the fix the first binding's handle was lost: the hold's end removed one binding, and the other stayed.
    TestFalse(TEXT("no binding outlives the hold"),
        FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.IsBoundToObject(Hold));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSVertexMotionHoldGameWorldsOnlyTest,
    "RealisticSensors.VertexMotionHold.GameWorldsOnly", TestFlags)

bool FRSVertexMotionHoldGameWorldsOnlyTest::RunTest(const FString& Parameters)
{
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TestNotNull(TEXT("a game world has the hold"), Fx.World->GetSubsystem<UVertexMotionHoldSubsystem>());
    }
    // An editor world: a level saved there would keep a switch the hold turned off.
    for (const EWorldType::Type Type : { EWorldType::Editor, EWorldType::EditorPreview, EWorldType::PIE })
    {
        FWorldContext& Context = GEngine->CreateNewWorldContext(Type);
        UWorld* World = UWorld::CreateWorld(Type, /*bInformEngineOfWorld*/ false);
        Context.SetCurrentWorld(World);
        const bool bHas = World && World->GetSubsystem<UVertexMotionHoldSubsystem>() != nullptr;
        const bool bWant = Type == EWorldType::PIE;
        TestEqual(FString::Printf(TEXT("world type %d (%s): the hold exists only in a game or play-in-editor world"),
            static_cast<int32>(Type), bWant ? TEXT("play-in-editor") : TEXT("editor")), bHas, bWant);
        if (World)
        {
            World->BeginTearingDown();
            World->DestroyWorld(false);
        }
        GEngine->DestroyWorldContext(World);
        RealisticSensorsTests::FreeDestroyedTestWorlds();
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSVertexMotionHoldLaterComponentsTest,
    "RealisticSensors.VertexMotionHold.LaterComponentsAreHeld", TestFlags)

bool FRSVertexMotionHoldLaterComponentsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UVertexMotionHoldSubsystem* Hold = Fx.World->GetSubsystem<UVertexMotionHoldSubsystem>();
    if (!TestNotNull(TEXT("precondition: the hold"), Hold))
    {
        return false;
    }
    UObject* A = Fx.World->SpawnActor<AActor>();
    Hold->Acquire(A);
    UStaticMeshComponent* Later = SpawnCube(Fx.World);
    if (!TestNotNull(TEXT("precondition: a cube made while held"), Later))
    {
        return false;
    }
    TestTrue(TEXT("precondition: made with its movement on"), Moves(Later));
    // What every scene capture and the end of every frame send before the world is drawn.
    Fx.World->SendAllEndOfFrameUpdates();
    TestFalse(TEXT("turned off before the next render"), Moves(Later));
    Hold->Release(A);
    TestTrue(TEXT("its movement is back at the end"), Moves(Later));
    UStaticMeshComponent* After = SpawnCube(Fx.World);
    Fx.World->SendAllEndOfFrameUpdates();
    TestTrue(TEXT("not held: a mesh made after the end keeps its movement"), Moves(After));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSVertexMotionHoldThermalSettingTest,
    "RealisticSensors.VertexMotionHold.ThermalSensorSetting", TestFlags)

bool FRSVertexMotionHoldThermalSettingTest::RunTest(const FString& Parameters)
{
    // What this test judges (the hold, the config, the Warning) needs no GPU; under NullRHI the capture draws nothing.
    RealisticSensorsTests::ExpectNullRhiThermalTableRefusal(*this, /*Sensors*/ 0);
    RealisticSensorsTests::FControllerFixture Fx;
    UVertexMotionHoldSubsystem* Hold = Fx.World->GetSubsystem<UVertexMotionHoldSubsystem>();
    UStaticMeshComponent* Cube = SpawnCube(Fx.World);
    UTestRenderNotingThermalSensor* S = AddSensor(Fx, TEXT("MotionHoldSetting"));
    if (!TestNotNull(TEXT("precondition: the hold"), Hold) || !TestNotNull(TEXT("precondition: a cube"), Cube))
    {
        return false;
    }
    TestFalse(TEXT("default: the setting is off"), S->Config.bDisableWorldPositionOffset);
    FLineCounter Warned(TEXT("MotionHoldSetting]: Config.bDisableWorldPositionOffset changed to"));
    int64 PreviousNs = 0;

    // On at the start: held from the start, before any capture, and the config says so.
    S->Config.bDisableWorldPositionOffset = true;
    if (!Start(*this, S))
    {
        return false;
    }
    TestTrue(TEXT("on at the start: the sensor holds"), Hold->IsHolder(S));
    TestFalse(TEXT("on at the start: the cube is still"), Moves(Cube));
    TestEqual(TEXT("on at the start: sensor_config.json says true"), ConfigSays(S), FString(TEXT("true")));

    // Switched off on the started sensor (as configure_sensor writes it): no effect, one Warning.
    S->Config.bDisableWorldPositionOffset = false;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestTrue(TEXT("switched off while started: still held"), Hold->IsHolder(S));
    TestFalse(TEXT("switched off while started: the cube stays still"), Moves(Cube));
    TestEqual(TEXT("switched off while started: sensor_config.json still says true"), ConfigSays(S),
              FString(TEXT("true")));
    TestEqual(TEXT("one Warning for the change, not one per capture"), Warned.Num(), 1);

    // Shut down: the hold is given up. Started again with the setting off: nothing held.
    static_cast<ISensorInterface*>(S)->ShutdownSensor();
    TestFalse(TEXT("shut down: no hold"), Hold->IsHeld());
    TestTrue(TEXT("shut down: the cube moves"), Moves(Cube));
    TestEqual(TEXT("shut down: sensor_config.json says false"), ConfigSays(S), FString(TEXT("false")));
    if (!Start(*this, S))
    {
        return false;
    }
    TestFalse(TEXT("off at the start: no hold"), Hold->IsHeld());

    // Switched on on the started sensor: no effect until the next start, one more Warning.
    S->Config.bDisableWorldPositionOffset = true;
    TestTrue(TEXT("capture 2 ran"), CaptureOnce(S, 2, PreviousNs));
    TestFalse(TEXT("switched on while started: no hold"), Hold->IsHeld());
    TestTrue(TEXT("switched on while started: the cube moves"), Moves(Cube));
    TestEqual(TEXT("switched on while started: sensor_config.json says false"), ConfigSays(S), FString(TEXT("false")));
    TestEqual(TEXT("a Warning for the second change"), Warned.Num(), 2);
    static_cast<ISensorInterface*>(S)->ShutdownSensor();
    if (!Start(*this, S))
    {
        return false;
    }
    TestTrue(TEXT("started again with it on: held"), Hold->IsHolder(S));
    TestFalse(TEXT("started again with it on: the cube is still"), Moves(Cube));
    TestEqual(TEXT("started again with it on: sensor_config.json says true"), ConfigSays(S), FString(TEXT("true")));

    // Destroyed while holding (a world that has not begun play calls no EndPlay): the weak holder is gone at the
    // next sweep, which ends the hold.
    S->DestroyComponent();
    Fx.World->SendAllEndOfFrameUpdates();
    TestFalse(TEXT("a destroyed holder holds nothing"), Hold->IsHeld());
    TestTrue(TEXT("and the cube moves again"), Moves(Cube));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
