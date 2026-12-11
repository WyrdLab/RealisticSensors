// ControllableActorRpcTests.cpp — set_actor_target / get_movement_state through the REAL handlers
// (USensorApiSubsystem::InvokeMethod) on a stub IRSControllableActor.
//
// What is fenced: the forwarded pose/speed/tolerance arrive at the actor unchanged; the returned
// target_seq is the actor's; an omitted rotation_pyr keeps the actor's rotation; every malformed
// param is -32602 with NOTHING forwarded (non-numbers, "5", true, values that do not survive the
// float cast, positions beyond the large-world bounds); a plain actor is REFUSED with -32009
// (RsErr_ActorNotControllable), an absent one is -32001; an implementation refusal is -32603; and
// get_movement_state reports the actor's state field for field, target fields only with a target.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -nop4 \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.ControllableActor;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestControllableActor.h"
#include "Api/SensorApiSubsystem.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EngineDefines.h"   // UE_LARGE_WORLD_MAX

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    TArray<TSharedPtr<FJsonValue>> Arr3(double A, double B, double C)
    {
        return { MakeShared<FJsonValueNumber>(A), MakeShared<FJsonValueNumber>(B), MakeShared<FJsonValueNumber>(C) };
    }

    TSharedPtr<FJsonObject> TargetParams(const FString& ActorId)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), ActorId);
        P->SetArrayField(TEXT("location"), Arr3(100.0, -250.5, 3000.0));
        P->SetArrayField(TEXT("rotation_pyr"), Arr3(-10.0, 45.0, 5.0));
        P->SetNumberField(TEXT("speed"), 500.0);
        P->SetNumberField(TEXT("tolerance"), 5.0);
        return P;
    }

    bool Read3(const TSharedPtr<FJsonObject>& R, const TCHAR* Key, FVector& Out)
    {
        const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
        if (!R.IsValid() || !R->TryGetArrayField(Key, A) || !A || A->Num() != 3) { return false; }
        Out = FVector((*A)[0]->AsNumber(), (*A)[1]->AsNumber(), (*A)[2]->AsNumber());
        return true;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllableActorSetTargetTest,
    "RealisticSensors.Api.ControllableActor.SetTarget",
    TestFlags)
bool FRSControllableActorSetTargetTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("USensorApiSubsystem absent on the test world: nothing can be invoked.")); return false; }

    ATestControllableActor* Stub = Fx.World->SpawnActor<ATestControllableActor>();
    if (!Stub) { AddError(TEXT("Failed to spawn ATestControllableActor.")); return false; }
    Stub->SetActorRotation(FRotator(0.0, 90.0, 0.0));

    // --- forwarded unchanged; the seq is the actor's -------------------------------------
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_target"), TargetParams(Stub->GetName()), Code, Msg);
        if (!TestTrue(TEXT("set_actor_target succeeds on a controllable actor"), R.IsValid()))
        {
            AddError(FString::Printf(TEXT("code %d: %s"), Code, *Msg));
            return false;
        }
        double Seq = 0.0;
        TestTrue(TEXT("reply carries target_seq"), R->TryGetNumberField(TEXT("target_seq"), Seq));
        TestEqual(TEXT("target_seq is the actor's first"), Seq, 1.0);
        TestEqual(TEXT("reply names the actor"), R->GetStringField(TEXT("actor_id")), Stub->GetName());
        TestEqual(TEXT("SetTarget called once"), Stub->SetTargetCalls, 1);
        TestTrue(TEXT("location forwarded"), Stub->LastPose.GetLocation().Equals(FVector(100.0, -250.5, 3000.0), 1e-9));
        TestTrue(TEXT("rotation forwarded as [pitch, yaw, roll]"),
            Stub->LastPose.GetRotation().Equals(FRotator(-10.0, 45.0, 5.0).Quaternion(), 1e-9));
        TestEqual(TEXT("speed forwarded"), Stub->LastSpeed, 500.0f);
        TestEqual(TEXT("tolerance forwarded"), Stub->LastTolerance, 5.0f);
    }

    // --- rotation_pyr omitted keeps the actor's current rotation; seq advances ---------------
    {
        TSharedPtr<FJsonObject> P = TargetParams(Stub->GetName());
        P->RemoveField(TEXT("rotation_pyr"));
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_target"), P, Code, Msg);
        TestTrue(TEXT("no rotation_pyr: accepted"), R.IsValid());
        TestEqual(TEXT("no rotation_pyr: seq 2"), R.IsValid() ? R->GetNumberField(TEXT("target_seq")) : 0.0, 2.0);
        TestTrue(TEXT("no rotation_pyr: target rotation = the actor's"),
            Stub->LastPose.GetRotation().Equals(FRotator(0.0, 90.0, 0.0).Quaternion(), 1e-9));
    }

    // --- every malformed param is -32602 and forwards NOTHING ---------------------------------
    struct FBad { const TCHAR* Why; TFunction<void(FJsonObject&)> Mutate; };
    const TArray<FBad> Bad = {
        { TEXT("location missing"),          [](FJsonObject& P) { P.RemoveField(TEXT("location")); } },
        { TEXT("location of two"),           [](FJsonObject& P) { P.SetArrayField(TEXT("location"), { MakeShared<FJsonValueNumber>(1.0), MakeShared<FJsonValueNumber>(2.0) }); } },
        { TEXT("location non-numeric"),      [](FJsonObject& P) { P.SetArrayField(TEXT("location"), { MakeShared<FJsonValueNumber>(1.0), MakeShared<FJsonValueString>(TEXT("x")), MakeShared<FJsonValueNumber>(2.0) }); } },
        { TEXT("rotation_pyr of two"),       [](FJsonObject& P) { P.SetArrayField(TEXT("rotation_pyr"), { MakeShared<FJsonValueNumber>(1.0), MakeShared<FJsonValueNumber>(2.0) }); } },
        { TEXT("speed missing"),             [](FJsonObject& P) { P.RemoveField(TEXT("speed")); } },
        { TEXT("speed zero"),                [](FJsonObject& P) { P.SetNumberField(TEXT("speed"), 0.0); } },
        { TEXT("speed negative"),            [](FJsonObject& P) { P.SetNumberField(TEXT("speed"), -1.0); } },
        { TEXT("speed 1e39 (inf as a float)"), [](FJsonObject& P) { P.SetNumberField(TEXT("speed"), 1e39); } },
        { TEXT("speed 1e-50 (0 as a float)"), [](FJsonObject& P) { P.SetNumberField(TEXT("speed"), 1e-50); } },
        { TEXT("speed true"),                [](FJsonObject& P) { P.SetBoolField(TEXT("speed"), true); } },
        { TEXT("speed \"5\""),             [](FJsonObject& P) { P.SetStringField(TEXT("speed"), TEXT("5")); } },
        { TEXT("tolerance missing"),         [](FJsonObject& P) { P.RemoveField(TEXT("tolerance")); } },
        { TEXT("tolerance 1e39"),            [](FJsonObject& P) { P.SetNumberField(TEXT("tolerance"), 1e39); } },
        { TEXT("tolerance true"),            [](FJsonObject& P) { P.SetBoolField(TEXT("tolerance"), true); } },
        { TEXT("tolerance \"5\""),         [](FJsonObject& P) { P.SetStringField(TEXT("tolerance"), TEXT("5")); } },
        { TEXT("location beyond the large-world bounds"), [](FJsonObject& P) { P.SetArrayField(TEXT("location"), Arr3(0.0, 0.0, UE_LARGE_WORLD_MAX * 1.01)); } },
        { TEXT("tolerance negative"),        [](FJsonObject& P) { P.SetNumberField(TEXT("tolerance"), -0.5); } },
        { TEXT("actor_id missing"),          [](FJsonObject& P) { P.RemoveField(TEXT("actor_id")); } },
    };
    for (const FBad& B : Bad)
    {
        TSharedPtr<FJsonObject> P = TargetParams(Stub->GetName());
        B.Mutate(*P);
        const int32 CallsBefore = Stub->SetTargetCalls;
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_target"), P, Code, Msg);
        TestFalse(FString::Printf(TEXT("%s: refused"), B.Why), R.IsValid());
        TestEqual(FString::Printf(TEXT("%s: -32602"), B.Why), Code, -32602);
        TestEqual(FString::Printf(TEXT("%s: nothing forwarded"), B.Why), Stub->SetTargetCalls, CallsBefore);
    }

    // --- a plain actor is REFUSED with -32009; an absent one is -32001 ------------------------
    {
        AActor* Plain = Fx.World->SpawnActor<AActor>();
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_target"), TargetParams(Plain->GetName()), Code, Msg);
        TestFalse(TEXT("plain actor: refused"), R.IsValid());
        TestEqual(TEXT("plain actor: -32009 ActorNotControllable"), Code, -32009);
        TestTrue(TEXT("plain actor: the refusal names the teleport that does work"), Msg.Contains(TEXT("set_actor_transform")));

        Code = 0;
        // get_movement_state takes ONLY actor_id: the dispatcher refuses set_actor_target's other
        // keys with -32602, which would mask the -32009 this checks.
        TSharedPtr<FJsonObject> StateParams = MakeShared<FJsonObject>();
        StateParams->SetStringField(TEXT("actor_id"), Plain->GetName());
        const TSharedPtr<FJsonObject> R2 = Api->InvokeMethod(TEXT("get_movement_state"), StateParams, Code, Msg);
        TestFalse(TEXT("plain actor state: refused"), R2.IsValid());
        TestEqual(TEXT("plain actor state: -32009"), Code, -32009);

        Code = 0;
        const TSharedPtr<FJsonObject> R3 = Api->InvokeMethod(TEXT("set_actor_target"), TargetParams(TEXT("NoSuchActor_Mover")), Code, Msg);
        TestFalse(TEXT("absent actor: refused"), R3.IsValid());
        TestEqual(TEXT("absent actor: -32001"), Code, -32001);
    }

    // --- an implementation refusal is -32603 ---------------------------------------------------
    {
        Stub->bRefuse = true;
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_target"), TargetParams(Stub->GetName()), Code, Msg);
        TestFalse(TEXT("implementation refusal: no result"), R.IsValid());
        TestEqual(TEXT("implementation refusal: -32603"), Code, -32603);
        Stub->bRefuse = false;
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllableActorMovementStateTest,
    "RealisticSensors.Api.ControllableActor.MovementState",
    TestFlags)
bool FRSControllableActorMovementStateTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("USensorApiSubsystem absent on the test world: nothing can be invoked.")); return false; }

    ATestControllableActor* Stub = Fx.World->SpawnActor<ATestControllableActor>();
    if (!Stub) { AddError(TEXT("Failed to spawn ATestControllableActor.")); return false; }

    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("actor_id"), Stub->GetName());

    // --- no target yet: no target fields ------------------------------------------------------
    {
        Stub->State = FRSMovementState();
        Stub->State.Current = FTransform(FRotator(0.0, 30.0, 0.0), FVector(1.0, 2.0, 3.0));
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("get_movement_state"), P, Code, Msg);
        if (!TestTrue(TEXT("state: succeeds"), R.IsValid())) { return false; }
        TestFalse(TEXT("state: has_target false"), R->GetBoolField(TEXT("has_target")));
        TestFalse(TEXT("state: reached false"), R->GetBoolField(TEXT("reached")));
        TestEqual(TEXT("state: target_seq 0"), R->GetNumberField(TEXT("target_seq")), 0.0);
        TestFalse(TEXT("state: no target_location without a target"), R->HasField(TEXT("target_location")));
        TestFalse(TEXT("state: no target_rotation_pyr without a target"), R->HasField(TEXT("target_rotation_pyr")));
        FVector Loc;
        TestTrue(TEXT("state: location present"), Read3(R, TEXT("location"), Loc));
        TestTrue(TEXT("state: location is Current"), Loc.Equals(FVector(1.0, 2.0, 3.0), 1e-9));
    }

    // --- with a reached target: every field, by value -----------------------------------------
    {
        FRSMovementState S;
        S.bHasTarget = true;
        S.bReached = true;
        S.TargetSeq = 7;
        S.Current = FTransform(FRotator(-10.0, 45.0, 5.0), FVector(10.0, 20.0, 30.0));
        S.Target = FTransform(FRotator(-20.0, -60.0, 0.0), FVector(40.0, 50.0, 60.0));
        S.VelocityCmPerSec = FVector(1.5, -2.5, 3.5);
        Stub->State = S;

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("get_movement_state"), P, Code, Msg);
        if (!TestTrue(TEXT("reached state: succeeds"), R.IsValid())) { return false; }
        TestTrue(TEXT("reached state: has_target"), R->GetBoolField(TEXT("has_target")));
        TestTrue(TEXT("reached state: reached"), R->GetBoolField(TEXT("reached")));
        TestEqual(TEXT("reached state: target_seq 7"), R->GetNumberField(TEXT("target_seq")), 7.0);
        FVector V;
        TestTrue(TEXT("location"), Read3(R, TEXT("location"), V) && V.Equals(FVector(10.0, 20.0, 30.0), 1e-9));
        TestTrue(TEXT("rotation_pyr"), Read3(R, TEXT("rotation_pyr"), V) && V.Equals(FVector(-10.0, 45.0, 5.0), 1e-4));
        TestTrue(TEXT("velocity"), Read3(R, TEXT("velocity"), V) && V.Equals(FVector(1.5, -2.5, 3.5), 1e-9));
        TestTrue(TEXT("target_location"), Read3(R, TEXT("target_location"), V) && V.Equals(FVector(40.0, 50.0, 60.0), 1e-9));
        TestTrue(TEXT("target_rotation_pyr"), Read3(R, TEXT("target_rotation_pyr"), V) && V.Equals(FVector(-20.0, -60.0, 0.0), 1e-4));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
