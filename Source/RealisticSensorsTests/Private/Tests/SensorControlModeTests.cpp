// SensorControlModeTests.cpp — the control modes after WorldPriority was deleted (RS ADR-0039,
// owner's decision 2).
//
// PURPOSE
// Three modes remain (Manual, Group, World) and World is the default. WorldPriority only ever
// behaved as World, so the one thing kept of it is DATA tolerance: an asset saved while the mode
// existed, with the value stored explicitly, must load as World and not as an unknown enumerator.
// That is one enum value redirect in Config/DefaultRealisticSensors.ini — a line nothing in C++
// references, so this file is what fails if it is dropped or mistyped.
//
//   Core.ControlMode.DefaultIsWorld                  three enumerators; a new sensor is World
//   Core.ControlMode.OneOwnerPerMode                 a sensor is a member of the ONE owner its
//                                                    mode names: a World sensor on an actor with
//                                                    a controller is not the controller's, and
//                                                    SetControlMode moves it from one owner to
//                                                    the other (the host has begun play here, so
//                                                    the real registration paths run)
//   Core.ControlMode.StoredWorldPriorityLoadsAsWorld the redirect, through the three ways a
//                                                    stored name is read: a name lookup, a text
//                                                    import, and the property's own load of a
//                                                    saved enumerator name (what a .uasset holds)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.ControlMode; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorCoreTypes.h"
#include "InertialSensors/IMUSensor.h"
#include "Misc/OutputDeviceNull.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/NameAsStringProxyArchive.h"
#include "Serialization/StructuredArchive.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControlModeDefaultTest,
    "RealisticSensors.Core.ControlMode.DefaultIsWorld",
    TestFlags)
bool FRSControlModeDefaultTest::RunTest(const FString& Parameters)
{
    const UEnum* Enum = StaticEnum<ESensorControlMode>();
    // NumEnums counts the generated _MAX entry.
    TestEqual(TEXT("three control modes"), Enum->NumEnums() - 1, 3);
    TestTrue(TEXT("a new sensor's mode is World"),
        FSensorCommonSettings().ControlMode == ESensorControlMode::World);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControlModeOneOwnerTest,
    "RealisticSensors.Core.ControlMode.OneOwnerPerMode",
    TestFlags)
bool FRSControlModeOneOwnerTest::RunTest(const FString& Parameters)
{
    // The deleted WorldPriority mode registered a sensor with BOTH owners. Membership is not only
    // "who captures": a controller rescans, counts and tick-flushes its members, and captures (and
    // broadcasts OnCaptureComplete) only when it has any. So it is pinned here, on the real paths:
    // the host begins play, the sensors register themselves, SetControlMode re-registers them.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS || !Fx.Controller) { AddError(TEXT("USensorWorldSubsystem / the fixture's controller missing")); return false; }
    Fx.Controller->bAutoStart = false;

    auto AddImu = [&Fx](ESensorControlMode Mode)
    {
        UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
        Imu->GetCommonSettings().ControlMode = Mode;
        Fx.HostActor->AddInstanceComponent(Imu);
        Imu->RegisterComponent();
        return Imu;
    };
    auto ControllerHolds = [&Fx](const UObject* Sensor)
    {
        for (const TScriptInterface<ISensorInterface>& Member : Fx.Controller->GetControlledSensors())
        {
            if (Member.GetObject() == Sensor) { return true; }
        }
        return false;
    };
    auto WorldHolds = [WS](const UObject* Sensor)
    {
        for (const TScriptInterface<ISensorInterface>& Member : WS->GetCaptureDriver().GetSensors())
        {
            if (Member.GetObject() == Sensor) { return true; }
        }
        return false;
    };

    UIMUSensor* A = AddImu(ESensorControlMode::World);
    UIMUSensor* B = AddImu(ESensorControlMode::Group);
    Fx.HostActor->DispatchBeginPlay();   // BeginPlay -> RegisterSensorWithControllers

    TestEqual(TEXT("begin play: the controller has one member"), Fx.Controller->GetSensorCount(), 1);
    TestEqual(TEXT("begin play: the world subsystem has one member"), WS->GetSensorCount(), 1);
    TestFalse(TEXT("a World sensor on an actor with a controller is NOT a controller member"), ControllerHolds(A));
    TestTrue(TEXT("...it is the world subsystem's"), WorldHolds(A));
    TestTrue(TEXT("a Group sensor is its controller's"), ControllerHolds(B));
    TestFalse(TEXT("...and not the world subsystem's"), WorldHolds(B));

    B->SetControlMode(ESensorControlMode::World);
    TestEqual(TEXT("Group -> World: it left the controller (1 -> 0)"), Fx.Controller->GetSensorCount(), 0);
    TestEqual(TEXT("Group -> World: it joined the world (1 -> 2)"), WS->GetSensorCount(), 2);
    TestTrue(TEXT("Group -> World: the world subsystem holds it, the controller does not"),
        WorldHolds(B) && !ControllerHolds(B));

    A->SetControlMode(ESensorControlMode::Group);
    TestEqual(TEXT("World -> Group: it joined the controller (0 -> 1)"), Fx.Controller->GetSensorCount(), 1);
    TestEqual(TEXT("World -> Group: it left the world (2 -> 1)"), WS->GetSensorCount(), 1);
    TestTrue(TEXT("World -> Group: the controller holds it, the world subsystem does not"),
        ControllerHolds(A) && !WorldHolds(A));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControlModeStoredWorldPriorityTest,
    "RealisticSensors.Core.ControlMode.StoredWorldPriorityLoadsAsWorld",
    TestFlags)
bool FRSControlModeStoredWorldPriorityTest::RunTest(const FString& Parameters)
{
    const UEnum* Enum = StaticEnum<ESensorControlMode>();
    const int64 World = static_cast<int64>(ESensorControlMode::World);

    // A name lookup, qualified (how a saved property stores it) and bare.
    TestEqual(TEXT("'ESensorControlMode::WorldPriority' resolves to World"),
        Enum->GetValueByName(FName(TEXT("ESensorControlMode::WorldPriority"))), World);
    TestEqual(TEXT("'WorldPriority' resolves to World"),
        Enum->GetValueByNameString(TEXT("WorldPriority")), World);
    TestEqual(TEXT("a name that never existed still resolves to nothing"),
        Enum->GetValueByNameString(TEXT("NoSuchMode")), static_cast<int64>(INDEX_NONE));

    // A text import of the settings struct (copy/paste, a config or Blueprint default written as text).
    {
        FSensorCommonSettings Settings;
        Settings.ControlMode = ESensorControlMode::Manual;
        FOutputDeviceNull Errors;
        FSensorCommonSettings::StaticStruct()->ImportText(TEXT("(ControlMode=WorldPriority)"), &Settings,
            nullptr, PPF_None, &Errors, TEXT("FSensorCommonSettings"));
        TestTrue(TEXT("text import of ControlMode=WorldPriority gives World"),
            Settings.ControlMode == ESensorControlMode::World);
    }

    // The property's own load of a saved enumerator NAME: what a .uasset written while the mode
    // existed holds for a sensor whose mode was set explicitly.
    {
        const FEnumProperty* Property = FindFProperty<FEnumProperty>(FSensorCommonSettings::StaticStruct(),
            GET_MEMBER_NAME_CHECKED(FSensorCommonSettings, ControlMode));
        if (!TestNotNull(TEXT("precondition: ControlMode is an enum property"), Property)) { return false; }

        TArray<uint8> Bytes;
        {
            FMemoryWriter Writer(Bytes);
            FNameAsStringProxyArchive NameWriter(Writer);
            FName Stored(TEXT("ESensorControlMode::WorldPriority"));
            NameWriter << Stored;
        }
        ESensorControlMode Loaded = ESensorControlMode::Manual;
        FMemoryReader Reader(Bytes);
        FNameAsStringProxyArchive NameReader(Reader);
        FStructuredArchiveFromArchive Structured(NameReader);
        Property->SerializeItem(Structured.GetSlot(), &Loaded, nullptr);
        TestTrue(TEXT("a saved 'ESensorControlMode::WorldPriority' loads as World"),
            Loaded == ESensorControlMode::World);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
