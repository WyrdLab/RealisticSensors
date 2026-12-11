// ContextRpcTests.cpp — RS ADR-0047 "The control API, live": set_context and get_context on the wire
// (/rpc, so each reply is also checked against its `returns` schema in an editor build).
//
// PURPOSE
//   Context.Rpc.SetMergeRemove      set, merge, remove by null and by ""; the reply is the whole map, the
//                                   store's keys owned by "store", and get_context answers the same; two
//                                   spellings of one key in ONE call reach the handler as one key (the last
//                                   spelling, with the last value)
//   Context.Rpc.ClearKeepsActorKeys clear empties the store's keys and keeps an ARsContextKey's (listed
//                                   with its owner, "" when it has no value to write); entries sorted by key,
//                                   case-sensitive ordinal, whatever the declaration order
//   Context.Rpc.Refusals            each refusal (a number, a boolean, an object, an array, an empty key, a
//                                   bad key, a too-long value, a NUL in a value or in a key, a lone surrogate,
//                                   a case twin of a held key, an actor's key) is -32602 context_refused,
//                                   field "values", its message and refusals naming the key and why; nothing
//                                   changed, a good pair beside a refused one and a clear included
//
// Strings are compared WITH case (TestEqualSensitive): UE's TestEqual for strings ignores case.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Context.Rpc; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestRpcHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/RsContextKey.h"
#include "Control/SensorWorldSubsystem.h"
#include "Dom/JsonObject.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using namespace RsNameTestHelpers;
    using RealisticSensorsTests::FRpcReply;
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A game level that has begun play (an ARsContextKey spawned now registers at once), its store and
     *  its API server (no port is bound: the world's own BeginPlay never runs). */
    struct FContextRpcLevel
    {
        FGameLevel Lv;
        USensorWorldSubsystem* WS = nullptr;
        USensorApiSubsystem* Api = nullptr;

        FContextRpcLevel()
        {
            Lv.InitializeForPlay();
            Lv.BeginPlay();
            WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
            Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
            if (Api) { Api->ApiToken.Reset(); }
        }

        bool Ready(FAutomationTestBase& Test) const
        {
            if (!WS || !Api) { Test.AddError(TEXT("USensorWorldSubsystem or USensorApiSubsystem missing")); return false; }
            return true;
        }

        /** An ARsContextKey named Name for Key, holding Value, registered at its BeginPlay. */
        ARsContextKey* SpawnKey(const TCHAR* Name, const TCHAR* Key, const TCHAR* Value)
        {
            FActorSpawnParameters P;
            P.Name = FName(Name);
            P.bDeferConstruction = true;
            ARsContextKey* K = Lv.World->SpawnActor<ARsContextKey>(ARsContextKey::StaticClass(), FTransform::Identity, P);
            K->Key = Key;
            K->Value = Value;
            K->FinishSpawning(FTransform::Identity);
            return K;
        }

        /** One call on the wire: Method with params Params (a JSON object's text). */
        FRpcReply Call(const TCHAR* Method, const FString& Params = TEXT("{}")) const
        {
            return RealisticSensorsTests::PostRpc(Api, FString::Printf(
                TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, *Params));
        }

        /** set_context with these params. */
        FRpcReply Set(const FString& Params) const { return Call(TEXT("set_context"), Params); }
    };

    /** "owner=key=value,..." of a reply's entries, in the reply's order; "<no result: code reason field>"
     *  when it is not a success reply, "<bad entry>" for an entry not of the shape. */
    FString EntriesOf(const FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
        if (!(R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result) && (*Result)->TryGetArrayField(TEXT("entries"), Entries)))
        {
            return FString::Printf(TEXT("<no result: %d %s %s>"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field")));
        }
        TArray<FString> Out;
        for (const TSharedPtr<FJsonValue>& V : *Entries)
        {
            const TSharedPtr<FJsonObject>* E = nullptr;
            FString Key, Value, Owner;
            Out.Add(V->TryGetObject(E) && (*E)->TryGetStringField(TEXT("key"), Key) && (*E)->TryGetStringField(TEXT("value"), Value)
                    && (*E)->TryGetStringField(TEXT("owner"), Owner)
                ? Owner + TEXT("=") + Key + TEXT("=") + Value
                : FString(TEXT("<bad entry>")));
        }
        return FString::Join(Out, TEXT(","));
    }

    /** "k=v,..." of what a TrackedActors frame built now would write (GetContext), sorted by key. */
    FString HeldPairs(const USensorWorldSubsystem* WS)
    {
        TArray<FString> Out;
        for (const TPair<FString, FString>& Pair : WS->GetContext()) { Out.Add(Pair.Key + TEXT("=") + Pair.Value); }
        Out.Sort([](const FString& A, const FString& B) { return FCString::Strcmp(*A, *B) < 0; });
        return FString::Join(Out, TEXT(","));
    }

    /** "code reason field" of a reply's error. */
    FString RefusalOf(const FRpcReply& R)
    {
        return FString::Printf(TEXT("%d %s %s"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field")));
    }

    /** The error's data.refusals lines; empty when there are none. */
    TArray<FString> RefusalLinesOf(const FRpcReply& R)
    {
        TArray<FString> Lines;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData()) { Data->TryGetStringArrayField(TEXT("refusals"), Lines); }
        return Lines;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRpcSetMergeRemoveTest,
    "RealisticSensors.Context.Rpc.SetMergeRemove", TestFlags)

bool FRsContextRpcSetMergeRemoveTest::RunTest(const FString& Parameters)
{
    FContextRpcLevel L;
    if (!L.Ready(*this)) { return false; }

    FRpcReply R = L.Call(TEXT("get_context"));
    TestEqualSensitive(TEXT("nothing is held at first: an empty list"), EntriesOf(R), FString());
    R = L.Set(TEXT(R"({"values": {"trial": "t07", "phase": "warmup"}})"));
    TestEqualSensitive(TEXT("set: the reply is the whole map, sorted, owned by the store"), EntriesOf(R),
        FString(TEXT("store=phase=warmup,store=trial=t07")));
    R = L.Set(TEXT(R"({"values": {"run": "r1", "trial": "t08"}, "clear": false})"));
    TestEqualSensitive(TEXT("merge: a new key added, a held one replaced, the rest kept"), EntriesOf(R),
        FString(TEXT("store=phase=warmup,store=run=r1,store=trial=t08")));
    TestEqualSensitive(TEXT("the store holds what the reply says"), HeldPairs(L.WS), FString(TEXT("phase=warmup,run=r1,trial=t08")));
    R = L.Set(TEXT(R"({"values": {"trial": null}})"));
    TestEqualSensitive(TEXT("null removes a key"), EntriesOf(R), FString(TEXT("store=phase=warmup,store=run=r1")));
    R = L.Set(TEXT(R"({"values": {"phase": ""}})"));
    TestEqualSensitive(TEXT("\"\" removes a key"), EntriesOf(R), FString(TEXT("store=run=r1")));
    R = L.Set(TEXT(R"({"values": {"absent": null, "never": ""}})"));
    TestEqualSensitive(TEXT("removing keys nobody holds is nothing to refuse"), EntriesOf(R), FString(TEXT("store=run=r1")));
    R = L.Set(TEXT(R"({"values": {}})"));
    TestEqualSensitive(TEXT("no values: nothing changes"), EntriesOf(R), FString(TEXT("store=run=r1")));
    TestEqualSensitive(TEXT("get_context answers the same"), EntriesOf(L.Call(TEXT("get_context"))), FString(TEXT("store=run=r1")));

    // ADR-0044 decision 6: FJsonObject's keys ignore case, so two spellings in ONE call are one key by the
    // time the handler reads them (rs_client refuses such a call before sending it).
    R = L.Set(TEXT(R"({"values": {"dup": "a", "DUP": "b"}})"));
    TestEqualSensitive(TEXT("two spellings in one call: one key, the last spelling with the last value (UE 5.8's reader)"),
        EntriesOf(R), FString(TEXT("store=DUP=b,store=run=r1")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRpcClearKeepsActorKeysTest,
    "RealisticSensors.Context.Rpc.ClearKeepsActorKeys", TestFlags)

bool FRsContextRpcClearKeepsActorKeysTest::RunTest(const FString& Parameters)
{
    FContextRpcLevel L;
    if (!L.Ready(*this)) { return false; }
    const ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_RpcPhase"), TEXT("phase"), TEXT("warmup"));
    const ARsContextKey* Scene = L.SpawnKey(TEXT("Ctx_RpcScene"), TEXT("scene"), TEXT(""));   // the render route at time 0
    if (!TestNotNull(TEXT("the key actors"), Phase) || !TestNotNull(TEXT("the key actors"), Scene)) { return false; }
    const FString PhaseEntry = Phase->GetName() + TEXT("=phase=warmup");
    const FString SceneEntry = Scene->GetName() + TEXT("=scene=");

    // Declared out of order: the reply is sorted by key, case-sensitive ordinal ('-' < '9' < 'A' < '_' < 'b').
    FRpcReply R = L.Set(TEXT(R"({"values": {"beta": "1", "Alpha": "2", "_u": "3", "-d": "4", "9z": "5"}})"));
    TestEqualSensitive(TEXT("the store's keys and the actors', sorted by key"), EntriesOf(R),
        FString::Printf(TEXT("store=-d=4,store=9z=5,store=Alpha=2,store=_u=3,store=beta=1,%s,%s"), *PhaseEntry, *SceneEntry));
    TestEqualSensitive(TEXT("get_context lists the same, an actor's key with no value to write as \"\""),
        EntriesOf(L.Call(TEXT("get_context"))),
        FString::Printf(TEXT("store=-d=4,store=9z=5,store=Alpha=2,store=_u=3,store=beta=1,%s,%s"), *PhaseEntry, *SceneEntry));

    R = L.Set(TEXT(R"({"values": {"trial": "t07"}, "clear": true})"));
    TestEqualSensitive(TEXT("clear empties the store's keys first, then sets; the actors' keys stay"), EntriesOf(R),
        FString::Printf(TEXT("%s,%s,store=trial=t07"), *PhaseEntry, *SceneEntry));
    R = L.Set(TEXT(R"({"values": {}, "clear": true})"));
    TestEqualSensitive(TEXT("clear with no values: only the actors' keys"), EntriesOf(R), FString::Printf(TEXT("%s,%s"), *PhaseEntry, *SceneEntry));
    TestEqualSensitive(TEXT("...and a frame would write only the actor's value"), HeldPairs(L.WS), FString(TEXT("phase=warmup")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRpcRefusalsTest,
    "RealisticSensors.Context.Rpc.Refusals", TestFlags)

bool FRsContextRpcRefusalsTest::RunTest(const FString& Parameters)
{
    FContextRpcLevel L;
    if (!L.Ready(*this)) { return false; }
    const ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_RpcPhase"), TEXT("phase"), TEXT("warmup"));
    if (!TestNotNull(TEXT("the key actor"), Phase)) { return false; }
    const FString Held = FString::Printf(TEXT("%s=phase=warmup,store=trial=t07"), *Phase->GetName());
    TestEqualSensitive(TEXT("the store holds trial"), EntriesOf(L.Set(TEXT(R"({"values": {"trial": "t07"}})"))), Held);

    struct FRefused
    {
        const TCHAR* What;
        FString Values;        // the `values` object's text
        bool bClear;
        TArray<FString> Lines; // what each data.refusals line starts with and holds: "'<key>':" then a why fragment, '|' between
    };
    const FString TooLong = FString::ChrN(1025, TEXT('v'));
    const FRefused Cases[] = {
        { TEXT("a number"),        TEXT(R"({"n": 5})"), false, { TEXT("'n':|is a number") } },
        { TEXT("a boolean"),       TEXT(R"({"b": true})"), false, { TEXT("'b':|is a boolean") } },
        { TEXT("a nested object"), TEXT(R"({"o": {"x": "y"}})"), false, { TEXT("'o':|is an object") } },
        { TEXT("an array"),        TEXT(R"({"a": ["x"]})"), false, { TEXT("'a':|is an array") } },
        { TEXT("an empty key"),    TEXT(R"({"": "v"})"), false, { TEXT("'':|this one is empty") } },
        { TEXT("a bad key"),       TEXT(R"({"bad.key": "v"})"), false, { TEXT("'bad.key':|nesting") } },
        { TEXT("a 65-character key"), FString::Printf(TEXT(R"({"%s": "v"})"), *FString::ChrN(65, TEXT('k'))), false,
            { FString::Printf(TEXT("'%s':|this one has 65"), *FString::ChrN(65, TEXT('k'))) } },
        { TEXT("a 1025-character value"), FString::Printf(TEXT(R"({"long": "%s"})"), *TooLong), false, { TEXT("'long':|this one has 1025") } },
        { TEXT("a NUL in a value"), TEXT(R"({"nul": "a\u0000b"})"), false, { TEXT("'nul':|NUL character") } },
        { TEXT("a lone surrogate in a value"), TEXT(R"({"lone": "a\ud800b"})"), false, { TEXT("'lone':|lone surrogate") } },
        // UE 5.8's reader keeps a \u0000 inside an object key (the key holds its full length): the key is
        // judged whole, never cut to `trial` (the held key, so a cut key would be a silent no-op success).
        { TEXT("a NUL in a key"),  TEXT(R"({"trial\u0000junk": "t07"})"), false,
            { TEXT("'trial\\u0000junk':|the character U+0000 is not allowed in a key") } },
        { TEXT("a case twin of a held key"), TEXT(R"({"Trial": "t08"})"), false, { TEXT("'Trial':|differs only in case from the held key 'trial'") } },
        { TEXT("a case twin of an actor's key"), TEXT(R"({"PHASE": "x"})"), false, { TEXT("'PHASE':|differs only in case") } },
        { TEXT("an actor's key"),  TEXT(R"({"phase": "run"})"), false, { FString::Printf(TEXT("'phase':|'%s' holds it"), *Phase->GetName()) } },
        { TEXT("removing an actor's key"), TEXT(R"({"phase": null})"), false, { TEXT("'phase':|holds it") } },
        // All or nothing: a good pair beside a refused one is not applied; a clear beside one clears nothing.
        { TEXT("a good pair beside a bad key"), TEXT(R"({"ok": "fine", "bad.key": "v"})"), false, { TEXT("'bad.key':|nesting") } },
        { TEXT("clear beside a bad key"), TEXT(R"({"ok": "fine", "bad.key": "v"})"), true, { TEXT("'bad.key':|nesting") } },
        { TEXT("two refused pairs"), TEXT(R"({"x.y": "1", "ok": "fine", "Trial": "2"})"), false,
            { TEXT("'x.y':|nesting"), TEXT("'Trial':|differs only in case") } },
        // A value of the wrong type is refused before the store judges the rest (it has no dry run).
        { TEXT("a wrong type beside a bad key"), TEXT(R"({"n": 1, "bad.key": "v"})"), false, { TEXT("'n':|is a number") } },
    };
    for (const FRefused& C : Cases)
    {
        const FRpcReply R = L.Set(FString::Printf(TEXT(R"({"values": %s, "clear": %s})"), *C.Values, C.bClear ? TEXT("true") : TEXT("false")));
        TestEqualSensitive(FString::Printf(TEXT("%s: -32602 context_refused, field values"), C.What), RefusalOf(R),
            FString(TEXT("-32602 context_refused values")));
        const TArray<FString> Lines = RefusalLinesOf(R);
        TestEqual(FString::Printf(TEXT("%s: one refusals line per refused pair"), C.What), Lines.Num(), C.Lines.Num());
        for (int32 i = 0; i < FMath::Min(Lines.Num(), C.Lines.Num()); ++i)
        {
            FString Start, Why;
            C.Lines[i].Split(TEXT("|"), &Start, &Why);
            TestTrue(FString::Printf(TEXT("%s: line %d names the key and why (%s)"), C.What, i, *Lines[i]),
                Lines[i].StartsWith(Start, ESearchCase::CaseSensitive) && Lines[i].Contains(Why, ESearchCase::CaseSensitive));
            TestTrue(FString::Printf(TEXT("%s: the message carries line %d"), C.What, i), R.ErrorMessage().Contains(Lines[i], ESearchCase::CaseSensitive));
        }
        TestTrue(FString::Printf(TEXT("%s: the message says nothing changed (%s)"), C.What, *R.ErrorMessage()),
            R.ErrorMessage().Contains(TEXT("nothing changed"), ESearchCase::CaseSensitive));
        TestEqualSensitive(FString::Printf(TEXT("%s: nothing changed"), C.What), EntriesOf(L.Call(TEXT("get_context"))), Held);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
