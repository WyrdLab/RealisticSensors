// ThermalEnvFieldBakeTests.cpp — the env-field bake's skip-if-unchanged (testbed 2.1i).
//
// UThermalWorldSubsystem::BakeEnvironmentField skips the whole W·H resolve when the call's
// signature (EnvFieldBakeSignature) equals the one stored for ITS target (EnvFieldBakeSigs) — a
// friend of the subsystem reads both.
//
//   Thermal.EnvField.ChangedTargetRebakes   the signature changes with the target's size and the trace
//                                           span (TraceZTop / TraceZBottom), which it left out, so a
//                                           resized target or a new span over unchanged inputs was
//                                           skipped; another target has its own stored signature, so
//                                           it is baked too. On a GPU it is also run through the bake.
//   Thermal.EnvField.NoResourceDoesNotSkip  a call whose target has no render-target resource uploads
//                                           nothing and stores no signature, so a later identical call
//                                           is not skipped; the signature was stored before the
//                                           upload. On a GPU: the same call once the resource exists
//                                           bakes and stores it.
//   Thermal.EnvField.AlternatingTargetsSkip two targets baked alternately over unchanged inputs: the
//                                           second round skips both. With one stored signature (for
//                                           the last target baked) each re-baked the other's field on
//                                           every capture. GPU only (nothing is stored without a
//                                           render-target resource).
//
// NOTE: -nullrhi makes no render-target resource at all (FApp::CanEverRender is false, so
// UTexture::UpdateResource creates none): the halves that need one run only on a GPU (the full
// lane's C++ suite) and say so with an Info line here.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvField;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/TextureRenderTarget2D.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const FVector2D MinXY(-1000.0, -1000.0);
    const FVector2D SizeXY(2000.0, 2000.0);
    constexpr float SampleZ = 0.0f;
    constexpr float ZTop = 10000.0f;
    constexpr float ZBottom = -10000.0f;

    UTextureRenderTarget2D* MakeTarget(int32 Size)
    {
        UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
        // On a GPU the resource's render-thread init is queued ahead of the bake's upload, which the
        // bake itself flushes. Under -nullrhi no resource is made.
        RT->InitCustomFormat(Size, Size, PF_FloatRGBA, /*bInForceLinearGamma*/ false);
        return RT;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvFieldChangedTargetRebakesTest,
    "RealisticSensors.Thermal.EnvField.ChangedTargetRebakes", TestFlags)

bool FRSThermalEnvFieldChangedTargetRebakesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    UTextureRenderTarget2D* A = MakeTarget(4);
    UTextureRenderTarget2D* B = MakeTarget(4);
    auto Sig = [Subsys](const UTextureRenderTarget2D* RT, float Top, float Bottom)
    {
        return Subsys->EnvFieldBakeSignature(RT, MinXY, SizeXY, SampleZ, Top, Bottom);
    };

    const uint32 SigA = Sig(A, ZTop, ZBottom);
    TestEqual(TEXT("identical calls have one signature"), Sig(A, ZTop, ZBottom), SigA);
    TestEqual(TEXT("another target of the same size has the same signature (the target is the key)"),
              Sig(B, ZTop, ZBottom), SigA);
    TestNotEqual(TEXT("a new trace top has another signature"), Sig(A, 2.0f * ZTop, ZBottom), SigA);
    TestNotEqual(TEXT("a new trace bottom has another signature"), Sig(A, ZTop, 2.0f * ZBottom), SigA);
    A->InitCustomFormat(8, 8, PF_FloatRGBA, false);
    TestNotEqual(TEXT("the target resized has another signature"), Sig(A, ZTop, ZBottom), SigA);
    A->InitCustomFormat(4, 4, PF_FloatRGBA, false);
    TestEqual(TEXT("...and its old one back at its old size"), Sig(A, ZTop, ZBottom), SigA);

    if (!A->GameThread_GetRenderTargetResource())
    {
        AddInfo(TEXT("no render-target resource (-nullrhi): the bake half of this test runs only on a GPU"));
        return true;
    }
    auto Stored = [Subsys](const UTextureRenderTarget2D* RT)
    {
        const uint32* S = Subsys->EnvFieldBakeSigs.Find(TWeakObjectPtr<const UTextureRenderTarget2D>(RT));
        return S ? *S : 0u;
    };
    Subsys->BakeEnvironmentField(A, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestEqual(TEXT("GPU: a bake stores its target's signature"), Stored(A), SigA);
    Subsys->BakeEnvironmentField(B, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestEqual(TEXT("GPU: another target over unchanged inputs is baked"), Stored(B), SigA);
    Subsys->BakeEnvironmentField(B, MinXY, SizeXY, SampleZ, 2.0f * ZTop, ZBottom);
    TestEqual(TEXT("GPU: a new trace span is baked"), Stored(B), Sig(B, 2.0f * ZTop, ZBottom));
    TestEqual(TEXT("GPU: ...and the first target keeps its own"), Stored(A), SigA);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvFieldNoResourceDoesNotSkipTest,
    "RealisticSensors.Thermal.EnvField.NoResourceDoesNotSkip", TestFlags)

bool FRSThermalEnvFieldNoResourceDoesNotSkipTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    // A sized target whose resource was never made.
    UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
    RT->SizeX = 4;
    RT->SizeY = 4;
    TestNull(TEXT("PRECONDITION: the target has no render-target resource"), RT->GameThread_GetRenderTargetResource());

    const TWeakObjectPtr<const UTextureRenderTarget2D> Key(RT);
    Subsys->BakeEnvironmentField(RT, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestNull(TEXT("a call that found no resource stores no signature"), Subsys->EnvFieldBakeSigs.Find(Key));
    Subsys->BakeEnvironmentField(RT, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestNull(TEXT("...nor does the same call again"), Subsys->EnvFieldBakeSigs.Find(Key));

    RT->InitCustomFormat(4, 4, PF_FloatRGBA, false);
    if (!RT->GameThread_GetRenderTargetResource())
    {
        AddInfo(TEXT("no render-target resource (-nullrhi): the with-a-resource half of this test runs only on a GPU"));
        return true;
    }
    Subsys->BakeEnvironmentField(RT, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    const uint32* After = Subsys->EnvFieldBakeSigs.Find(Key);
    TestTrue(TEXT("GPU: the same call, once the resource exists, bakes and stores its signature"),
             After && *After == Subsys->EnvFieldBakeSignature(RT, MinXY, SizeXY, SampleZ, ZTop, ZBottom));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvFieldAlternatingTargetsSkipTest,
    "RealisticSensors.Thermal.EnvField.AlternatingTargetsSkip", TestFlags)

bool FRSThermalEnvFieldAlternatingTargetsSkipTest::RunTest(const FString& Parameters)
{
    // Two thermal sensors with their own targets bake alternately. Each target remembers its own
    // last bake, so over unchanged inputs the second round skips BOTH. A skipped call does no work;
    // a call that is not skipped rebuilds the ground-Z cache here, because the two targets differ in
    // size (the cache is keyed on the texel grid) and says so in a Log line, which is counted.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    UTextureRenderTarget2D* A = MakeTarget(4);
    UTextureRenderTarget2D* B = MakeTarget(8);
    if (!A->GameThread_GetRenderTargetResource())
    {
        AddInfo(TEXT("no render-target resource (-nullrhi): nothing is ever stored, so this test runs only on a GPU"));
        return true;
    }
    RealisticSensorsTests::FTextCapture Rebuilt(TEXT("[EnvField] ground-Z cache:"));
    Subsys->BakeEnvironmentField(A, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    Subsys->BakeEnvironmentField(B, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestEqual(TEXT("PRECONDITION: the first round bakes both (two ground-Z builds)"), Rebuilt.Num(), 2);
    Subsys->BakeEnvironmentField(A, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    Subsys->BakeEnvironmentField(B, MinXY, SizeXY, SampleZ, ZTop, ZBottom);
    TestEqual(TEXT("the second round over unchanged inputs skips both"), Rebuilt.Num(), 2);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
