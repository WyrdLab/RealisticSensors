// ThermalSourceModeTests.cpp — the thermal source modes after material mode took the scene's own materials as its way
// of drawing (RS ADR-0057).
//
// PURPOSE
// Two modes remain (Stencil, Material). The way that replaced material mode's material swap was a source mode of its
// own under a working name until it became material mode; that value was deleted. The one thing kept of it is DATA
// tolerance: an asset saved with it must load as Material, not as an unknown enumerator. That is one enum value
// redirect in Config/DefaultRealisticSensors.ini, a line nothing in C++ references, so this file is what fails if it is
// dropped or mistyped. A caller of the RPC gets no such tolerance: the old name is refused.
//
//   Thermal.SourceMode.StoredOldNameLoadsAsMaterial  the redirect, through the three ways a stored name is read: a
//                                                    name lookup, a text import, and the property's own load of a
//                                                    saved enumerator name (what a .uasset holds)
//   Thermal.SourceMode.RpcRefusesOldName             attach_sensor's config refuses the old name in each spelling
//                                                    the RPC takes for an enum (bare, "ThermalSourceMode.", the
//                                                    qualified one) and attaches nothing; the current names apply
//   Thermal.SourceMode.ConfigSaysHowItDraws          sensor_config.json's thermal_config carries
//                                                    "thermal_draw": "scene_materials" in material mode, and no such
//                                                    key in stencil mode
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.SourceMode; Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Misc/OutputDeviceNull.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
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

    /** The deleted value's name: the working name of the way that is now material mode. */
    const TCHAR* const OldName = TEXT("Branch");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSourceModeStoredOldNameTest,
    "RealisticSensors.Thermal.SourceMode.StoredOldNameLoadsAsMaterial",
    TestFlags)
bool FRSThermalSourceModeStoredOldNameTest::RunTest(const FString& Parameters)
{
    const UEnum* Enum = StaticEnum<EThermalSourceMode>();
    const int64 Material = static_cast<int64>(EThermalSourceMode::Material);
    TestEqual(TEXT("two values: Stencil and Material"), Enum->NumEnums() - 1, 2);   // NumEnums counts _MAX

    // A name lookup, qualified (how a saved property stores it) and bare.
    TestEqual(TEXT("the qualified old name resolves to Material"),
        Enum->GetValueByName(FName(*FString::Printf(TEXT("EThermalSourceMode::%s"), OldName))), Material);
    TestEqual(TEXT("the bare old name resolves to Material"), Enum->GetValueByNameString(OldName), Material);
    TestEqual(TEXT("a name that never existed still resolves to nothing"),
        Enum->GetValueByNameString(TEXT("NoSuchMode")), static_cast<int64>(INDEX_NONE));

    // A text import of the config struct (copy/paste, a config or Blueprint default written as text).
    {
        FThermalConfig Config;
        Config.SourceMode = EThermalSourceMode::Stencil;
        FOutputDeviceNull Errors;
        FThermalConfig::StaticStruct()->ImportText(*FString::Printf(TEXT("(SourceMode=%s)"), OldName), &Config,
            nullptr, PPF_None, &Errors, TEXT("FThermalConfig"));
        TestTrue(TEXT("a text import of the old name gives Material"), Config.SourceMode == EThermalSourceMode::Material);
    }

    // The property's own load of a saved enumerator NAME: what a .uasset written while the value existed holds.
    {
        const FEnumProperty* Property = FindFProperty<FEnumProperty>(FThermalConfig::StaticStruct(),
            GET_MEMBER_NAME_CHECKED(FThermalConfig, SourceMode));
        if (!TestNotNull(TEXT("precondition: SourceMode is an enum property"), Property)) { return false; }

        TArray<uint8> Bytes;
        {
            FMemoryWriter Writer(Bytes);
            FNameAsStringProxyArchive NameWriter(Writer);
            FName Stored(*FString::Printf(TEXT("EThermalSourceMode::%s"), OldName));
            NameWriter << Stored;
        }
        EThermalSourceMode Loaded = EThermalSourceMode::Stencil;
        FMemoryReader Reader(Bytes);
        FNameAsStringProxyArchive NameReader(Reader);
        FStructuredArchiveFromArchive Structured(NameReader);
        Property->SerializeItem(Structured.GetSlot(), &Loaded, nullptr);
        TestTrue(TEXT("a saved old name loads as Material"), Loaded == EThermalSourceMode::Material);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSourceModeRpcRefusesOldNameTest,
    "RealisticSensors.Thermal.SourceMode.RpcRefusesOldName",
    TestFlags)
bool FRSThermalSourceModeRpcRefusesOldNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    auto Find = [Host](const FString& Name) -> UThermalSensor*
    {
        for (UActorComponent* C : Host->GetComponents()) { if (C && C->GetName() == Name) { return Cast<UThermalSensor>(C); } }
        return nullptr;
    };
    auto Attach = [&](const FString& Name, const FString& Mode)
    {
        TSharedRef<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetStringField(TEXT("Config.SourceMode"), Mode);
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("ThermalSensor"));
        P->SetStringField(TEXT("name"), Name);
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), Config);
        TSharedRef<FJsonObject> Env = MakeShared<FJsonObject>();
        Env->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
        Env->SetNumberField(TEXT("id"), 1);
        Env->SetStringField(TEXT("method"), TEXT("attach_sensor"));
        Env->SetObjectField(TEXT("params"), P);
        FString Text;
        const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
        FJsonSerializer::Serialize(Env, Writer);
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, Text);
        return R.Body.IsValid() && R.Body->HasField(TEXT("result"));
    };

    int32 n = 0;
    for (const FString& Spelling : { FString(OldName), FString::Printf(TEXT("ThermalSourceMode.%s"), OldName),
                                     FString::Printf(TEXT("EThermalSourceMode::%s"), OldName) })
    {
        const FString Name = FString::Printf(TEXT("ThermalOld%d"), n++);
        TestFalse(FString::Printf(TEXT("'%s' is refused"), *Spelling), Attach(Name, Spelling));
        TestNull(FString::Printf(TEXT("'%s': nothing was attached"), *Spelling), Find(Name));
    }
    for (const TCHAR* Mode : { TEXT("Material"), TEXT("ThermalSourceMode.Material"), TEXT("Stencil") })
    {
        const FString Name = FString::Printf(TEXT("ThermalNow%d"), n++);
        TestTrue(FString::Printf(TEXT("'%s' applies"), Mode), Attach(Name, Mode));
        const UThermalSensor* S = Find(Name);
        if (TestNotNull(FString::Printf(TEXT("'%s': attached"), Mode), S))
        {
            const bool bMaterial = FString(Mode).EndsWith(TEXT("Material"));
            TestTrue(FString::Printf(TEXT("'%s': the sensor holds it"), Mode),
                S->Config.SourceMode == (bMaterial ? EThermalSourceMode::Material : EThermalSourceMode::Stencil));
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSourceModeConfigSaysHowItDrawsTest,
    "RealisticSensors.Thermal.SourceMode.ConfigSaysHowItDraws",
    TestFlags)
bool FRSThermalSourceModeConfigSaysHowItDrawsTest::RunTest(const FString& Parameters)
{
    // thermal_config.thermal_draw as the sensor's sensor_config.json would carry it, or "<absent>".
    auto ThermalDraw = [](const UThermalSensor* S) -> FString
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(S)->PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Thermal = nullptr;
        FString Value;
        if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root) && Root.IsValid()
            && Root->TryGetObjectField(TEXT("thermal_config"), Thermal) && Thermal
            && (*Thermal)->TryGetStringField(TEXT("thermal_draw"), Value))
        {
            return Value;
        }
        return TEXT("<absent>");
    };
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* S = NewObject<UThermalSensor>(Fx.HostActor, TEXT("ThermalDrawSays"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    S->Config.SourceMode = EThermalSourceMode::Material;
    TestEqual(TEXT("material mode: the scene's own materials"), ThermalDraw(S), FString(TEXT("scene_materials")));
    S->Config.SourceMode = EThermalSourceMode::Stencil;
    TestEqual(TEXT("stencil mode: no such key"), ThermalDraw(S), FString(TEXT("<absent>")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
