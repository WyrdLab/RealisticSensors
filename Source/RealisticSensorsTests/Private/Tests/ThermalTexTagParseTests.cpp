// ThermalTexTagParseTests.cpp — the thermal texture tags keep their empty fields (testbed 2.1i).
//
//   Thermal.TexTag.EmptyFieldsKeepTheirPlace   UThermalSensor::ResolveThermalDataTexture reads
//       `RS_ThermalTex=path[,offset_c]` and `RS_ThermalTexPattern=path,min_c,max_c[,offset_c]` with
//       empty fields KEPT in place. An empty required field (the path; the pattern's min_c or
//       max_c) makes the tag malformed: no texture from it, one Warning, and the other form is used
//       if present. An empty optional field (offset_c) reads its default, 0. The fields used to be
//       split with empty ones dropped, so `RS_ThermalTex=,5` read the path "5.5" and `path,0,,3`
//       read max 3. A well-formed tag parses as before.
//
// This is tag parsing, not the thermal model: a well-formed tag's numbers are unchanged.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.TexTag;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Engine/Texture.h"
#include "GameFramework/Actor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** An engine texture every install has, so a well-formed tag loads without a warning. */
    const TCHAR* EngineTexture = TEXT("/Engine/EngineResources/DefaultTexture");

    struct FResolved
    {
        UTexture* Texture = nullptr;
        FString Path;
        bool bHasTag = false;
        float Min = -999.f, Max = -999.f, Offset = -999.f;
        FString Describe() const
        {
            return FString::Printf(TEXT("tag=%d path='%s' min=%g max=%g offset=%g"), bHasTag, *Path, Min, Max, Offset);
        }
    };

    FResolved Resolve(UWorld* World, std::initializer_list<FString> Tags)
    {
        AActor* Actor = World->SpawnActor<AActor>();
        for (const FString& Tag : Tags) { Actor->Tags.Add(FName(*Tag)); }
        const UThermalSensor* Defaults = GetDefault<UThermalSensor>();
        FResolved R;
        R.Texture = UThermalSensor::ResolveThermalDataTexture(Actor, Defaults->Config.ThermalTexTagPrefix,
            Defaults->Config.ThermalTexPatternTagPrefix, /*bLogDiagnostics*/ true, R.Path, R.bHasTag, R.Min, R.Max, R.Offset);
        Actor->Destroy();
        return R;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTexTagEmptyFieldsTest,
    "RealisticSensors.Thermal.TexTag.EmptyFieldsKeepTheirPlace", TestFlags)

bool FRSThermalTexTagEmptyFieldsTest::RunTest(const FString& Parameters)
{
    // Three malformed tags below: each is one Warning.
    AddExpectedMessagePlain(TEXT("has an empty required field"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("no test world")); return false; }
    const FString Canonical = FString(EngineTexture) + TEXT(".DefaultTexture");

    // ---- well-formed: as before ----
    FResolved R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTex=%s,2.5"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("absolute path,offset (%s)"), *R.Describe()), R.bHasTag && R.Path == Canonical && R.Offset == 2.5f && R.Min == 0.f && R.Max == 1.f);
    TestNotNull(TEXT("...the texture loads"), R.Texture);
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTex=%s"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("absolute path alone (%s)"), *R.Describe()), R.bHasTag && R.Path == Canonical && R.Offset == 0.f);
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTexPattern=%s,5,25,1"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("pattern path,min,max,offset (%s)"), *R.Describe()), R.bHasTag && R.Path == Canonical && R.Min == 5.f && R.Max == 25.f && R.Offset == 1.f);
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTexPattern=%s,-3,40"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("pattern path,min,max (%s)"), *R.Describe()), R.bHasTag && R.Min == -3.f && R.Max == 40.f && R.Offset == 0.f);

    // ---- an empty optional field reads its default, in place ----
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTexPattern=%s,5,25,"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("pattern with an empty offset: offset 0 (%s)"), *R.Describe()), R.bHasTag && R.Min == 5.f && R.Max == 25.f && R.Offset == 0.f);
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTex=%s,"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("absolute with an empty offset: offset 0 (%s)"), *R.Describe()), R.bHasTag && R.Path == Canonical && R.Offset == 0.f);

    // ---- an empty required field: malformed, no texture, a Warning ----
    R = Resolve(Fx.World, { TEXT("RS_ThermalTex=,5") });
    TestFalse(FString::Printf(TEXT("RS_ThermalTex=,5 is an empty path: no texture tag (%s)"), *R.Describe()), R.bHasTag);
    TestTrue(TEXT("...no path, and the offset is not read as a path"), R.Path.IsEmpty() && R.Texture == nullptr);
    R = Resolve(Fx.World, { TEXT("RS_ThermalTexPattern=,10,20,1") });
    TestFalse(FString::Printf(TEXT("a pattern tag with an empty path: no texture tag (%s)"), *R.Describe()), R.bHasTag);
    R = Resolve(Fx.World, { FString::Printf(TEXT("RS_ThermalTexPattern=%s,0,,3"), EngineTexture),
                            FString::Printf(TEXT("RS_ThermalTex=%s,7"), EngineTexture) });
    TestTrue(FString::Printf(TEXT("a pattern tag with an empty max is malformed: the absolute tag is used (%s)"), *R.Describe()),
        R.bHasTag && R.Offset == 7.f && R.Min == 0.f && R.Max == 1.f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
