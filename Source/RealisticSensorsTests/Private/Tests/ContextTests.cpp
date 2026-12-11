// ContextTests.cpp — RS ADR-0047: declared scene values ("context") in every TrackedActors frame.
//
// PURPOSE
//   Store.SetRemoveClear            set, overwrite, remove, clear; removing a key nobody holds is no refusal
//   Store.EmptyValueRemoves         "" removes a key (decision C), on every store route
//   Rules.KeyAndValue               the key and value rules, each refusal one Error and no change
//   Rules.CaseOnlyTwinRefused       a key that differs only in case from a held one is refused (B)
//   Rules.NulAndLoneSurrogate       a value holding a NUL or a lone UTF-16 surrogate is refused (what the
//                                   editor cannot carry; render_api refuses the same), a pair is not, each
//                                   refusal saying its rule; UE's JSON reader keeps both escapes, so the RPC
//                                   would hand them in; it keeps a NUL inside an object key too, and the key
//                                   rule refuses it
//   Rules.LargeBatchIsALookup       SetContextValues with 5,000 distinct keys is accepted, and a case twin
//                                   of one of them is refused naming the held spelling (the twin check is a
//                                   map lookup, not a scan of the store per pair)
//   Rules.BatchAllOrNothing         SetContextValues: one line per refused pair, nothing changed on any
//   Owner.StoreRefusedOnActorKey    set / remove on an actor's key refused; clear keeps it (A)
//   Owner.SecondActorRefused        a second actor for a key refused; the key is free after EndPlay
//   Owner.ActorRefusedOnStoreKey    an actor whose key the store holds, or whose key is bad, refused
//   Owner.EntriesListEveryHeldKey   GetContextEntries lists every held key with its owner, an actor's with
//                                   no value to write ("" or bad) as Value ""; GetContext and a frame do not
//   Frame.EmptyOnEveryFrame         `properties.rs.context` `{}` on every frame, delta-compressed ones too;
//                                   the file spells `"rs":` and `"context":` (matched with case)
//   Frame.KeysSorted                keys in case-sensitive ordinal order whatever the declaration order
//   Frame.Boundary                  declared before build N: in frame N; after it: in N+1 (decision 7)
//   Frame.ActorValueReadAtBuild     an ARsContextKey's Value as it is at each build; a bad one said once
//   Frame.SurvivesStopStart         values held before the start are in frame 0, and survive stop + start
//   Frame.WrittenAsUtf8             a frame whose context holds non-ASCII values (U+00E9, an emoji) is UTF-8
//                                   without a BOM, read from its raw bytes; an ASCII frame's bytes are its
//                                   characters one for one (what the goldens' frames always were)
//   Tracker.ReservedNameRefused     trackers named rs / RS refused once each per session, never written or
//                                   recorded; a project tracker written unchanged beside `rs`
//   NotWritten.WorldSessionWarnsOnce       decision 8, bExportActorMetadata off: one Warning per session; an
//                                          actor's Value no frame would write is not warned of
//   NotWritten.ControllerSessionWarnsOnce  decision 8, a controller-only recording: one per controller session;
//                                          beside a world session, said until it has built a TrackedActors frame
//
// Strings are compared WITH case (TestEqualSensitive, ESearchCase::CaseSensitive): UE's TestEqual for
// strings, FString == and Find, and FJsonObject's key lookup all ignore case, and Python readers do not
// (decision B; the spelling `rs` / `context`).
//
// The frames are read from disk: a Manual session on the file sink, CaptureManual (which waits for the
// files), the session's TrackedActors/<frame>.json.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Context; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestContextTracker.h"
#include "../TestSensor.h"
#include "../TestWorldHelpers.h"
#include "Control/RsContextKey.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameLedger.h"
#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using namespace RsNameTestHelpers;
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The texts of the context lines, and of no other line. */
    constexpr const TCHAR* SetRefusedText = TEXT("Set Context Value refused");
    constexpr const TCHAR* RemoveRefusedText = TEXT("Remove Context Value refused");
    constexpr const TCHAR* ActorRefusedText = TEXT("is refused the key");
    constexpr const TCHAR* BadActorValueText = TEXT("with a value that is not written");
    constexpr const TCHAR* ReservedTrackerText = TEXT("the plugin's own key in TrackedActors");
    constexpr const TCHAR* WorldNotWrittenText = TEXT("writes no TrackedActors (bExportActorMetadata is off)");
    constexpr const TCHAR* ControllerNotWrittenText = TEXT("(a controller session writes none)");

    /** A game level that has begun play (an actor spawned now begins play at once), and its recorder. */
    struct FContextLevel
    {
        FGameLevel Lv;
        USensorWorldSubsystem* WS = nullptr;

        FContextLevel()
        {
            Lv.InitializeForPlay();
            Lv.BeginPlay();
            WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        }

        /** An actor of type T, named Name, with Tags, given Setup before it begins play (deferred spawn). */
        template <typename T>
        T* SpawnBeforePlay(const TCHAR* Name, std::initializer_list<const TCHAR*> Tags, TFunctionRef<void(T&)> Setup)
        {
            FActorSpawnParameters P;
            P.Name = FName(Name);
            P.bDeferConstruction = true;
            T* A = Lv.World->SpawnActor<T>(T::StaticClass(), FTransform::Identity, P);
            for (const TCHAR* Tag : Tags) { A->Tags.Add(FName(Tag)); }
            Setup(*A);
            A->FinishSpawning(FTransform::Identity);
            return A;
        }

        /** An ARsContextKey for Key, holding Value, registered (or refused) at its BeginPlay. */
        ARsContextKey* SpawnKey(const TCHAR* Name, const TCHAR* Key, const TCHAR* Value = TEXT(""))
        {
            return SpawnBeforePlay<ARsContextKey>(Name, {}, [Key, Value](ARsContextKey& K) { K.Key = Key; K.Value = Value; });
        }
    };

    /** One Manual capture whose files are on disk; the frame number in OutFrame. */
    bool CaptureFrame(FAutomationTestBase& Test, USensorWorldSubsystem* WS, int64& OutFrame)
    {
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        if (!WS->CaptureManual(OutFrame, Report, bFlushed, FlushMs, Error))
        {
            Test.AddError(FString::Printf(TEXT("CaptureManual failed: %s"), *Error));
            return false;
        }
        return Test.TestTrue(TEXT("the capture's files are on disk"), bFlushed);
    }

    /** The text of a session's TrackedActors frame on disk; "" when it is not there. */
    FString FrameText(const TCHAR* Session, int64 Frame)
    {
        FString Text;
        FFileHelper::LoadFileToString(Text, *(SessionDir(Session) / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame)));
        return Text;
    }

    /** A frame's `properties` object; null when the frame or the block is not there. */
    TSharedPtr<FJsonObject> PropertiesOf(const TCHAR* Session, int64 Frame)
    {
        const TSharedPtr<FJsonObject> Root = ParseJson(FrameText(Session, Frame));
        const TSharedPtr<FJsonObject>* Properties = nullptr;
        return Root.IsValid() && Root->TryGetObjectField(TEXT("properties"), Properties) ? *Properties : nullptr;
    }

    /** A frame's `properties.rs.context`; null when any level of it is missing. */
    TSharedPtr<FJsonObject> ContextOf(const TCHAR* Session, int64 Frame)
    {
        const TSharedPtr<FJsonObject> Properties = PropertiesOf(Session, Frame);
        const TSharedPtr<FJsonObject>* Rs = nullptr;
        const TSharedPtr<FJsonObject>* Context = nullptr;
        if (Properties.IsValid() && Properties->TryGetObjectField(TEXT("rs"), Rs) && (*Rs)->TryGetObjectField(TEXT("context"), Context))
        {
            return *Context;
        }
        return nullptr;
    }

    /** "k=v,k=v" of a JSON object of strings, in the order its members were read (the file's); "<none>"
     *  for null. */
    FString Pairs(const TSharedPtr<FJsonObject>& Object)
    {
        if (!Object.IsValid()) { return TEXT("<none>"); }
        TArray<FString> Out;
        for (const auto& Pair : Object->Values)
        {
            FString Value;
            Out.Add(FString(*Pair.Key) + TEXT("=") + (Pair.Value->TryGetString(Value) ? Value : FString(TEXT("<not a string>"))));
        }
        return FString::Join(Out, TEXT(","));
    }

    /** "k=v,k=v" of GetContext, sorted by key. */
    FString Pairs(const TMap<FString, FString>& Map)
    {
        TArray<FString> Out;
        for (const TPair<FString, FString>& Pair : Map) { Out.Add(Pair.Key + TEXT("=") + Pair.Value); }
        Out.Sort();
        return FString::Join(Out, TEXT(","));
    }

    /** The keys of a JSON object, in the order its members were read. */
    FString KeysOf(const TSharedPtr<FJsonObject>& Object)
    {
        if (!Object.IsValid()) { return TEXT("<none>"); }
        TArray<FString> Keys;
        for (const auto& Pair : Object->Values) { Keys.Add(FString(*Pair.Key)); }   // UE 5.8: the keys are UE::FSharedString
        return FString::Join(Keys, TEXT(","));
    }
}

// ----------------------------------------------------------------------------
// The store
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextStoreSetRemoveClearTest,
    "RealisticSensors.Context.Store.SetRemoveClear", TestFlags)

bool FRsContextStoreSetRemoveClearTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    TestTrue(TEXT("nothing is held at first"), WS->GetContext().IsEmpty());
    TestTrue(TEXT("set trial"), WS->SetContextValue(TEXT("trial"), TEXT("t07")));
    TestTrue(TEXT("set phase"), WS->SetContextValue(TEXT("phase"), TEXT("warmup")));
    TestEqualSensitive(TEXT("both held"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup,trial=t07")));
    TestTrue(TEXT("set trial again"), WS->SetContextValue(TEXT("trial"), TEXT("t08")));
    TestEqualSensitive(TEXT("a set replaces the value"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup,trial=t08")));
    TestTrue(TEXT("remove phase"), WS->RemoveContextValue(TEXT("phase")));
    TestEqualSensitive(TEXT("phase is gone"), Pairs(WS->GetContext()), FString(TEXT("trial=t08")));
    TestTrue(TEXT("removing a key nobody holds is nothing to refuse"), WS->RemoveContextValue(TEXT("absent")));
    TestEqualSensitive(TEXT("...and changes nothing"), Pairs(WS->GetContext()), FString(TEXT("trial=t08")));
    const TArray<FRsContextEntry> Entries = WS->GetContextEntries();
    TestTrue(TEXT("the entry says the store holds it"), Entries.Num() == 1 && Entries[0].Key.Equals(TEXT("trial"), ESearchCase::CaseSensitive)
        && Entries[0].Value.Equals(TEXT("t08"), ESearchCase::CaseSensitive)
        && Entries[0].Owner.Equals(USensorWorldSubsystem::ContextStoreOwner, ESearchCase::CaseSensitive));
    WS->ClearContext();
    TestTrue(TEXT("clear empties the store"), WS->GetContext().IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextStoreEmptyValueTest,
    "RealisticSensors.Context.Store.EmptyValueRemoves", TestFlags)

bool FRsContextStoreEmptyValueTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    WS->SetContextValue(TEXT("phase"), TEXT("warmup"));
    TestTrue(TEXT("Set Context Value with \"\" is accepted"), WS->SetContextValue(TEXT("trial"), TEXT("")));
    TestEqualSensitive(TEXT("...and removes the key"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup")));
    TArray<FString> Refusals;
    TestTrue(TEXT("SetContextValues with \"\" is accepted"),
        WS->SetContextValues({ TPair<FString, FString>(TEXT("phase"), TEXT("")) }, false, Refusals));
    TestTrue(TEXT("...and removes the key"), WS->GetContext().IsEmpty() && Refusals.IsEmpty());
    TestTrue(TEXT("no entry has a value of \"\""), WS->GetContextEntries().IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------
// The rules
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRulesKeyValueTest,
    "RealisticSensors.Context.Rules.KeyAndValue", TestFlags)

bool FRsContextRulesKeyValueTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    // An emoji outside the Basic Multilingual Plane: one character, two UTF-16 units.
    FString Emoji;
    Emoji.AppendChar(static_cast<TCHAR>(0xD83D));
    Emoji.AppendChar(static_cast<TCHAR>(0xDE00));
    FString Emoji1024, Emoji1025;
    for (int32 i = 0; i < 1024; ++i) { Emoji1024 += Emoji; }
    Emoji1025 = Emoji1024 + Emoji;

    FString Cafe = TEXT("caf");
    Cafe.AppendChar(static_cast<TCHAR>(0x00E9));   // a letter outside ASCII

    FString Why;
    // The static rules, as render_api's copy must mirror them.
    TestTrue(TEXT("every allowed character: A-Z a-z 0-9 _ -"), USensorWorldSubsystem::CheckContextKey(TEXT("Az09_-"), Why));
    TestTrue(TEXT("a 64-character key"), USensorWorldSubsystem::CheckContextKey(FString::ChrN(64, TEXT('k')), Why));
    TestFalse(TEXT("an empty key"), USensorWorldSubsystem::CheckContextKey(TEXT(""), Why));
    TestFalse(TEXT("a 65-character key"), USensorWorldSubsystem::CheckContextKey(FString::ChrN(65, TEXT('k')), Why));
    TestFalse(TEXT("a '.' in a key"), USensorWorldSubsystem::CheckContextKey(TEXT("a.b"), Why));
    TestTrue(TEXT("...said as nesting"), Why.Contains(TEXT("nesting")));
    TestFalse(TEXT("a space in a key"), USensorWorldSubsystem::CheckContextKey(TEXT("a b"), Why));
    TestFalse(TEXT("a letter outside ASCII"), USensorWorldSubsystem::CheckContextKey(Cafe, Why));
    TestTrue(TEXT("a 1-character value"), USensorWorldSubsystem::CheckContextValue(TEXT("v"), Why));
    TestTrue(TEXT("a 1024-character value"), USensorWorldSubsystem::CheckContextValue(FString::ChrN(1024, TEXT('v')), Why));
    TestFalse(TEXT("a 1025-character value"), USensorWorldSubsystem::CheckContextValue(FString::ChrN(1025, TEXT('v')), Why));
    TestFalse(TEXT("an empty value is no value"), USensorWorldSubsystem::CheckContextValue(TEXT(""), Why));
    TestTrue(TEXT("1024 emoji are 1024 characters (code points, as Python counts)"), USensorWorldSubsystem::CheckContextValue(Emoji1024, Why));
    TestFalse(TEXT("1025 emoji are too many"), USensorWorldSubsystem::CheckContextValue(Emoji1025, Why));

    // Through Set Context Value: each refusal is ONE Error, and changes nothing.
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 7);
    FLineCapture Errors({ SetRefusedText });
    TestFalse(TEXT("an empty key is refused"), WS->SetContextValue(TEXT(""), TEXT("v")));
    TestFalse(TEXT("a 65-character key is refused"), WS->SetContextValue(FString::ChrN(65, TEXT('k')), TEXT("v")));
    TestFalse(TEXT("a '.' in a key is refused"), WS->SetContextValue(TEXT("a.b"), TEXT("v")));
    TestFalse(TEXT("a space in a key is refused"), WS->SetContextValue(TEXT("a b"), TEXT("v")));
    TestFalse(TEXT("a letter outside ASCII is refused"), WS->SetContextValue(Cafe, TEXT("v")));
    TestFalse(TEXT("a 1025-character value is refused"), WS->SetContextValue(TEXT("long"), FString::ChrN(1025, TEXT('v'))));
    TestFalse(TEXT("1025 emoji are refused"), WS->SetContextValue(TEXT("emoji"), Emoji1025));
    TestEqual(TEXT("one Error per refusal"), Errors.Lines.Num(), 7);
    TestTrue(TEXT("nothing refused is held"), WS->GetContext().IsEmpty());
    TestTrue(TEXT("a 64-character key and a 1024-character value are held"),
        WS->SetContextValue(FString::ChrN(64, TEXT('k')), FString::ChrN(1024, TEXT('v'))));
    TestTrue(TEXT("1024 emoji are held"), WS->SetContextValue(TEXT("emoji"), Emoji1024));
    TestEqual(TEXT("both held"), WS->GetContext().Num(), 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRulesCaseTwinTest,
    "RealisticSensors.Context.Rules.CaseOnlyTwinRefused", TestFlags)

bool FRsContextRulesCaseTwinTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedErrorPlain(RemoveRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(ActorRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ TEXT("differs only in case") });

    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    TestFalse(TEXT("Trial beside a held trial is refused"), WS->SetContextValue(TEXT("Trial"), TEXT("t08")));
    TestFalse(TEXT("removing TRIAL is refused too: it is not the held spelling"), WS->RemoveContextValue(TEXT("TRIAL")));
    TestEqualSensitive(TEXT("trial is held as it was"), Pairs(WS->GetContext()), FString(TEXT("trial=t07")));

    // An actor's key is held the same way.
    L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"), TEXT("warmup"));
    TestFalse(TEXT("Phase beside an actor's phase is refused"), WS->SetContextValue(TEXT("Phase"), TEXT("x")));
    const ARsContextKey* Twin = L.SpawnKey(TEXT("Ctx_TrialTwin"), TEXT("TRIAL"), TEXT("t09"));
    TestEqualSensitive(TEXT("an actor whose key is a case twin of the store's is refused"), Pairs(WS->GetContext()),
        FString(TEXT("phase=warmup,trial=t07")));
    TestEqual(TEXT("each refusal says the case twin"), Errors.Lines.Num(), 4);

    // Once the spelling is no longer held, the other one may be declared.
    TestTrue(TEXT("remove trial"), WS->RemoveContextValue(TEXT("trial")));
    TestTrue(TEXT("...then Trial is accepted"), WS->SetContextValue(TEXT("Trial"), TEXT("t10")));
    TestEqualSensitive(TEXT("Trial held"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup,Trial=t10")));
    TestNotNull(TEXT("the refused actor exists"), Twin);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRulesNulSurrogateTest,
    "RealisticSensors.Context.Rules.NulAndLoneSurrogate", TestFlags)

bool FRsContextRulesNulSurrogateTest::RunTest(const FString& Parameters)
{
    // An FString of these UTF-16 units, NULs kept (FString's AppendChar and InsertAt drop a NUL).
    auto Units = [](std::initializer_list<TCHAR> In)
    {
        FString S;
        S.GetCharArray().Append(In.begin(), static_cast<int32>(In.size()));
        S.GetCharArray().Add(0);   // the terminator
        return S;
    };
    // NOTE: why the rule is needed on the RPC route — what UE 5.8's JSON reader hands a handler for the
    // two escapes: it keeps both, a NUL inside the FString and a lone UTF-16 unit.
    auto ParsedValue = [](const TCHAR* Json)
    {
        FString V = TEXT("<unparsed>");
        if (const TSharedPtr<FJsonObject> Object = ParseJson(Json)) { Object->TryGetStringField(TEXT("v"), V); }
        return V;
    };
    const FString ReadNul = ParsedValue(TEXT(R"({"v": "a\u0000b"})"));
    TestTrue(FString::Printf(TEXT("the JSON reader keeps a \\u0000 escape as a NUL inside the string (length %d)"), ReadNul.Len()),
        ReadNul.Len() == 3 && ReadNul[1] == 0);
    const FString ReadLone = ParsedValue(TEXT(R"({"v": "\ud800"})"));
    TestTrue(FString::Printf(TEXT("the JSON reader keeps a lone \\ud800 escape as one lone unit (length %d)"), ReadLone.Len()),
        ReadLone.Len() == 1 && ReadLone[0] == 0xD800);

    // The same for an object KEY: the reader keeps a \u0000 inside it, at its full length (UE::FSharedString),
    // so a handler that cut it at the NUL (FString(*Key)) read `trial` (RS ADR-0047; RS::Json::KeyString).
    FString ReadKey = TEXT("<unparsed>");
    if (const TSharedPtr<FJsonObject> Object = ParseJson(TEXT(R"({"trial\u0000junk": "t07"})")))
    {
        for (const auto& Pair : Object->Values) { ReadKey = FString::ConstructFromPtrSize(*Pair.Key, Pair.Key.Len()); }
    }
    TestTrue(FString::Printf(TEXT("the JSON reader keeps a \\u0000 escape inside an object key (length %d)"), ReadKey.Len()),
        ReadKey.Len() == 10 && ReadKey[5] == 0);
    FString Why;
    TestFalse(TEXT("a NUL inside a key"), USensorWorldSubsystem::CheckContextKey(ReadKey, Why));
    TestTrue(FString::Printf(TEXT("...said as U+0000 (%s)"), *Why), Why.Contains(TEXT("U+0000 is not allowed in a key"), ESearchCase::CaseSensitive));

    // Each refusal says ITS rule: Why is reset first, so a reason left from an earlier case cannot pass.
    const TCHAR* const NulWhy = TEXT("may not contain a NUL character");
    const TCHAR* const LoneWhy = TEXT("may not contain a lone surrogate");
    auto Refused = [&](const TCHAR* What, const FString& Value, const TCHAR* Expected)
    {
        Why.Reset();
        TestFalse(What, USensorWorldSubsystem::CheckContextValue(Value, Why));
        TestTrue(FString::Printf(TEXT("%s: said as '%s' (%s)"), What, Expected, *Why), Why.Contains(Expected, ESearchCase::CaseSensitive));
    };
    Refused(TEXT("a NUL inside a value"), Units({ TEXT('a'), 0, TEXT('b') }), NulWhy);
    Refused(TEXT("a NUL alone"), Units({ 0 }), NulWhy);
    Refused(TEXT("a lone high surrogate"), Units({ TEXT('a'), 0xD800, TEXT('b') }), LoneWhy);
    Refused(TEXT("a high surrogate at the end"), Units({ TEXT('a'), 0xDBFF }), LoneWhy);
    Refused(TEXT("a lone low surrogate"), Units({ 0xDC00, TEXT('a') }), LoneWhy);
    Refused(TEXT("two high surrogates"), Units({ 0xD83D, 0xD83D, 0xDE00 }), LoneWhy);
    Refused(TEXT("a pair the wrong way round"), Units({ 0xDE00, 0xD83D }), LoneWhy);
    TestTrue(TEXT("a surrogate pair (an emoji) is a character"), USensorWorldSubsystem::CheckContextValue(Units({ 0xD83D, 0xDE00 }), Why));
    TestTrue(TEXT("...beside others"), USensorWorldSubsystem::CheckContextValue(Units({ TEXT('a'), 0xD83D, 0xDE00, TEXT('b') }), Why));
    TestTrue(TEXT("the last BMP character before the surrogates"), USensorWorldSubsystem::CheckContextValue(Units({ 0xD7FF }), Why));
    TestTrue(TEXT("the first after them"), USensorWorldSubsystem::CheckContextValue(Units({ 0xE000 }), Why));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRulesLargeBatchTest,
    "RealisticSensors.Context.Rules.LargeBatchIsALookup", TestFlags)

bool FRsContextRulesLargeBatchTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;
    constexpr int32 N = 5000;

    TArray<TPair<FString, FString>> Batch;
    Batch.Reserve(N);
    for (int32 i = 0; i < N; ++i) { Batch.Emplace(FString::Printf(TEXT("k%04d"), i), FString::Printf(TEXT("v%d"), i)); }
    TArray<FString> Refusals;
    const double Start = FPlatformTime::Seconds();
    TestTrue(TEXT("a batch of 5,000 distinct keys is accepted"), WS->SetContextValues(Batch, false, Refusals));
    const double Seconds = FPlatformTime::Seconds() - Start;
    AddInfo(FString::Printf(TEXT("SetContextValues with %d keys: %.3f s"), N, Seconds));
    // NOTE: a generous bound, not a measurement: the scan this replaced made about N^2/2 compares; a
    // lookup takes milliseconds. Only a return of the scan, or worse, would come near it.
    TestTrue(FString::Printf(TEXT("...in well under 5 s (%.3f s)"), Seconds), Seconds < 5.0);
    TestTrue(TEXT("...with no refusal"), Refusals.IsEmpty());
    const TMap<FString, FString> Held = WS->GetContext();
    TestEqual(TEXT("every key is held"), Held.Num(), N);
    const FString* Last = Held.Find(TEXT("k4999"));
    TestTrue(TEXT("...with its value"), Last && Last->Equals(TEXT("v4999"), ESearchCase::CaseSensitive));

    // The lookup still finds a case twin, and names the spelling the store holds.
    TestFalse(TEXT("K4999 beside a held k4999 is refused"), WS->SetContextValues({ TPair<FString, FString>(TEXT("K4999"), TEXT("x")) }, false, Refusals));
    TestTrue(FString::Printf(TEXT("...naming the held spelling (%s)"), Refusals.Num() == 1 ? *Refusals[0] : TEXT("<not one line>")),
        Refusals.Num() == 1 && Refusals[0].Contains(TEXT("differs only in case from the held key 'k4999'"), ESearchCase::CaseSensitive));
    TestEqual(TEXT("...and nothing changed"), WS->GetContext().Num(), N);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextRulesBatchTest,
    "RealisticSensors.Context.Rules.BatchAllOrNothing", TestFlags)

bool FRsContextRulesBatchTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;
    using FPair = TPair<FString, FString>;

    TArray<FString> Refusals;
    TestTrue(TEXT("a batch of two"), WS->SetContextValues({ FPair(TEXT("a"), TEXT("1")), FPair(TEXT("b"), TEXT("2")) }, false, Refusals));
    TestEqualSensitive(TEXT("both held"), Pairs(WS->GetContext()), FString(TEXT("a=1,b=2")));

    // A bad key and a case twin WITHIN the batch: both refused, nothing applied, the good pair included.
    TestFalse(TEXT("a batch with refusals is refused"), WS->SetContextValues(
        { FPair(TEXT("c"), TEXT("3")), FPair(TEXT("bad.key"), TEXT("4")), FPair(TEXT("C"), TEXT("5")) }, false, Refusals));
    TestEqual(TEXT("one line per refused pair"), Refusals.Num(), 2);
    TestTrue(TEXT("...each naming its key"), Refusals.Num() == 2 && Refusals[0].StartsWith(TEXT("'bad.key':"), ESearchCase::CaseSensitive)
        && Refusals[1].StartsWith(TEXT("'C':"), ESearchCase::CaseSensitive));
    TestEqualSensitive(TEXT("nothing changed"), Pairs(WS->GetContext()), FString(TEXT("a=1,b=2")));

    // Clear first: the store's keys go, an actor's stays.
    L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"), TEXT("warmup"));
    Refusals.Reset();
    TestTrue(TEXT("clear, then set d"), WS->SetContextValues({ FPair(TEXT("d"), TEXT("4")) }, true, Refusals));
    TestEqualSensitive(TEXT("only d and the actor's phase"), Pairs(WS->GetContext()), FString(TEXT("d=4,phase=warmup")));
    // A refused clear-and-set clears nothing.
    TestFalse(TEXT("clear, then set the actor's key: refused"), WS->SetContextValues({ FPair(TEXT("phase"), TEXT("x")) }, true, Refusals));
    TestEqualSensitive(TEXT("...and d is still held"), Pairs(WS->GetContext()), FString(TEXT("d=4,phase=warmup")));
    return true;
}

// ----------------------------------------------------------------------------
// One owner per key (decision A)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextOwnerStoreOnActorKeyTest,
    "RealisticSensors.Context.Owner.StoreRefusedOnActorKey", TestFlags)

bool FRsContextOwnerStoreOnActorKeyTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(RemoveRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    const ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"), TEXT("warmup"));
    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    TestFalse(TEXT("a store set on the actor's key is refused"), WS->SetContextValue(TEXT("phase"), TEXT("run")));
    TestFalse(TEXT("a store remove on the actor's key is refused"), WS->RemoveContextValue(TEXT("phase")));
    TestEqualSensitive(TEXT("the actor's value is untouched"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup,trial=t07")));

    const TArray<FRsContextEntry> Entries = WS->GetContextEntries();
    TestTrue(TEXT("entries name their owners, sorted"), Entries.Num() == 2
        && Entries[0].Key.Equals(TEXT("phase"), ESearchCase::CaseSensitive) && Entries[0].Owner.Equals(Phase->GetName(), ESearchCase::CaseSensitive)
        && Entries[1].Key.Equals(TEXT("trial"), ESearchCase::CaseSensitive)
        && Entries[1].Owner.Equals(USensorWorldSubsystem::ContextStoreOwner, ESearchCase::CaseSensitive));

    WS->ClearContext();
    TestEqualSensitive(TEXT("clear removes only the store's keys"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextOwnerSecondActorTest,
    "RealisticSensors.Context.Owner.SecondActorRefused", TestFlags)

bool FRsContextOwnerSecondActorTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    AddExpectedErrorPlain(ActorRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ActorRefusedText });
    ARsContextKey* First = L.SpawnKey(TEXT("Ctx_First"), TEXT("phase"), TEXT("warmup"));
    ARsContextKey* Second = L.SpawnKey(TEXT("Ctx_Second"), TEXT("phase"), TEXT("run"));
    TestEqual(TEXT("the second actor for the key: one Error"), Errors.Lines.Num(), 1);
    TestTrue(TEXT("...naming the holder"), Errors.Lines.Num() == 1 && Errors.Lines[0].Contains(First->GetName()));
    TestEqualSensitive(TEXT("the first claimant keeps the key"), Pairs(WS->GetContext()), FString(TEXT("phase=warmup")));

    // The holder ends play: the key is free; the refused actor stays out (it claims only at BeginPlay).
    L.Lv.World->DestroyActor(First);
    TestTrue(TEXT("nothing is held once the holder ended play"), WS->GetContext().IsEmpty());
    TestNotNull(TEXT("the refused actor still exists"), Second);
    const ARsContextKey* Third = L.SpawnKey(TEXT("Ctx_Third"), TEXT("phase"), TEXT("cooldown"));
    TestEqualSensitive(TEXT("a new actor for the freed key holds it"), Pairs(WS->GetContext()), FString(TEXT("phase=cooldown")));
    TestTrue(TEXT("...as its owner"), WS->GetContextEntries().Num() == 1
        && WS->GetContextEntries()[0].Owner.Equals(Third->GetName(), ESearchCase::CaseSensitive));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextOwnerActorOnStoreKeyTest,
    "RealisticSensors.Context.Owner.ActorRefusedOnStoreKey", TestFlags)

bool FRsContextOwnerActorOnStoreKeyTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;

    AddExpectedErrorPlain(ActorRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
    FLineCapture Errors({ ActorRefusedText });
    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    L.SpawnKey(TEXT("Ctx_Trial"), TEXT("trial"), TEXT("t99"));
    TestTrue(TEXT("an actor whose key the store holds is refused"), Errors.Lines.Num() == 1 && Errors.Lines[0].Contains(TEXT("the store holds it")));
    L.SpawnKey(TEXT("Ctx_Bad"), TEXT("bad.key"), TEXT("x"));
    TestTrue(TEXT("an actor with a bad key is refused"), Errors.Lines.Num() == 2 && Errors.Lines[1].Contains(TEXT("nesting")));
    TestEqualSensitive(TEXT("only the store's value is held"), Pairs(WS->GetContext()), FString(TEXT("trial=t07")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextOwnerEntriesEveryKeyTest,
    "RealisticSensors.Context.Owner.EntriesListEveryHeldKey", TestFlags)

bool FRsContextOwnerEntriesEveryKeyTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;
    // "owner=key=value" of every entry, in GetContextEntries' order.
    auto EntriesText = [WS]()
    {
        TArray<FString> Out;
        for (const FRsContextEntry& Entry : WS->GetContextEntries()) { Out.Add(Entry.Owner + TEXT("=") + Entry.Key + TEXT("=") + Entry.Value); }
        return FString::Join(Out, TEXT(","));
    };

    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(BadActorValueText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Refused({ SetRefusedText });
    FLineCapture BadValue({ BadActorValueText });
    // The render route at time 0: every key actor's Value is "".
    ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"));
    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    TestEqualSensitive(TEXT("an actor's key with Value \"\" is listed, with its owner and no value"), EntriesText(),
        FString::Printf(TEXT("Ctx_Phase=phase=,%s=trial=t07"), USensorWorldSubsystem::ContextStoreOwner));
    TestEqualSensitive(TEXT("...but GetContext holds only what a frame writes"), Pairs(WS->GetContext()), FString(TEXT("trial=t07")));
    TestFalse(TEXT("a store set on that key is refused"), WS->SetContextValue(TEXT("phase"), TEXT("run")));
    TestTrue(TEXT("...naming the actor the entries list"), Refused.Lines.Num() == 1 && Refused.Lines[0].Contains(Phase->GetName(), ESearchCase::CaseSensitive));

    // A Value that breaks the value rule: listed with no value, said once.
    Phase->Value = FString::ChrN(1025, TEXT('v'));
    TestEqualSensitive(TEXT("an actor's bad Value: listed with no value"), EntriesText(),
        FString::Printf(TEXT("Ctx_Phase=phase=,%s=trial=t07"), USensorWorldSubsystem::ContextStoreOwner));
    TestEqualSensitive(TEXT("...and not in GetContext"), Pairs(WS->GetContext()), FString(TEXT("trial=t07")));
    TestEqual(TEXT("...said once"), BadValue.Lines.Num(), 1);

    // A Value to write: listed with it.
    Phase->Value = TEXT("warmup");
    TestEqualSensitive(TEXT("an actor's Value: listed with it"), EntriesText(),
        FString::Printf(TEXT("Ctx_Phase=phase=warmup,%s=trial=t07"), USensorWorldSubsystem::ContextStoreOwner));
    return true;
}

// ----------------------------------------------------------------------------
// The frame (decisions 3 and 7)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameEmptyTest,
    "RealisticSensors.Context.Frame.EmptyOnEveryFrame", TestFlags)

bool FRsContextFrameEmptyTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_Empty");
    // A tracked actor that never moves: after frame 0 its record is delta-compressed away.
    SpawnActor(L.Lv.World, TEXT("Ctx_Still"), nullptr, { TEXT("RS_Track") });
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    for (int32 i = 0; i < 3; ++i)
    {
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        const TSharedPtr<FJsonObject> Root = ParseJson(FrameText(Session, Frame));
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!TestTrue(FString::Printf(TEXT("frame %lld is on disk"), Frame), Root.IsValid() && Root->TryGetArrayField(TEXT("actors"), Actors)))
        {
            break;
        }
        TestEqual(FString::Printf(TEXT("frame %lld: the still actor is written only in frame 0"), Frame), Actors->Num(), Frame == 0 ? 1 : 0);
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: properties holds rs alone"), Frame), KeysOf(PropertiesOf(Session, Frame)), FString(TEXT("rs")));
        const TSharedPtr<FJsonObject> Context = ContextOf(Session, Frame);
        TestTrue(FString::Printf(TEXT("frame %lld: properties.rs.context is {}"), Frame), Context.IsValid() && Context->Values.IsEmpty());
        // NOTE: the spelling Python readers look up, read from the file's text matched WITH case: the JSON
        // reader (TryGetObjectField, ContextOf) looks keys up ignoring case, so it cannot pin it.
        const FString Text = FrameText(Session, Frame);
        TestTrue(FString::Printf(TEXT("frame %lld: the file spells the keys \"rs\": and \"context\":"), Frame),
            Text.Contains(TEXT("\"rs\":"), ESearchCase::CaseSensitive) && Text.Contains(TEXT("\"context\":"), ESearchCase::CaseSensitive));
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameKeysSortedTest,
    "RealisticSensors.Context.Frame.KeysSorted", TestFlags)

bool FRsContextFrameKeysSortedTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_Sorted");
    // Declared out of order, an actor's key among them. Ordinal: '-' < '9' < 'Z' < '_' < 'a' < 'b' < 'g'.
    for (const TCHAR* Key : { TEXT("beta"), TEXT("Zeta"), TEXT("alpha"), TEXT("_x"), TEXT("9a"), TEXT("-m") })
    {
        L.WS->SetContextValue(Key, TEXT("v"));
    }
    L.SpawnKey(TEXT("Ctx_Gamma"), TEXT("gamma"), TEXT("v"));
    const FString Sorted = TEXT("-m,9a,Zeta,_x,alpha,beta,gamma");

    TArray<FString> EntryKeys;
    for (const FRsContextEntry& Entry : L.WS->GetContextEntries()) { EntryKeys.Add(Entry.Key); }
    TestEqualSensitive(TEXT("GetContextEntries is sorted"), FString::Join(EntryKeys, TEXT(",")), Sorted);

    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    int64 Frame = -1;
    if (CaptureFrame(*this, L.WS, Frame))
    {
        TestEqualSensitive(TEXT("the frame's context keys are in sorted order"), KeysOf(ContextOf(Session, Frame)), Sorted);
        // The bytes too: each key's text comes after the one before it.
        const FString Text = FrameText(Session, Frame);
        int32 Last = Text.Find(TEXT("\"context\""), ESearchCase::CaseSensitive);
        TestTrue(TEXT("the frame names the context block"), Last != INDEX_NONE);
        TArray<FString> Keys;
        Sorted.ParseIntoArray(Keys, TEXT(","));
        for (const FString& Key : Keys)
        {
            const int32 At = Text.Find(TEXT("\"") + Key + TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, FMath::Max(Last, 0));
            TestTrue(FString::Printf(TEXT("'%s' is written after the key before it"), *Key), At != INDEX_NONE && At > Last);
            Last = At;
        }
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameBoundaryTest,
    "RealisticSensors.Context.Frame.Boundary", TestFlags)

bool FRsContextFrameBoundaryTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_Boundary");
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }

    int64 Frame0 = -1, Frame1 = -1, Frame2 = -1;
    if (!CaptureFrame(*this, L.WS, Frame0)) { return false; }
    // Declared after build 0: not in frame 0, in frame 1.
    L.WS->SetContextValue(TEXT("trial"), TEXT("t01"));
    if (!CaptureFrame(*this, L.WS, Frame1)) { return false; }
    // Changed after build 1: frame 1 keeps t01, frame 2 has t02.
    L.WS->SetContextValue(TEXT("trial"), TEXT("t02"));
    if (!CaptureFrame(*this, L.WS, Frame2)) { return false; }
    TestTrue(TEXT("three consecutive frames"), Frame0 == 0 && Frame1 == 1 && Frame2 == 2);
    TestEqualSensitive(TEXT("frame 0, built before the declaration: {}"), Pairs(ContextOf(Session, Frame0)), FString());
    TestEqualSensitive(TEXT("frame 1, built after it: t01"), Pairs(ContextOf(Session, Frame1)), FString(TEXT("trial=t01")));
    TestEqualSensitive(TEXT("frame 2, built after the change: t02"), Pairs(ContextOf(Session, Frame2)), FString(TEXT("trial=t02")));
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameActorValueTest,
    "RealisticSensors.Context.Frame.ActorValueReadAtBuild", TestFlags)

bool FRsContextFrameActorValueTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_ActorValue");
    AddExpectedErrorPlain(BadActorValueText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ BadActorValueText });
    ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"));
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }

    // The Value at each build, "" writing nothing.
    const TCHAR* Values[] = { TEXT(""), TEXT("warmup"), TEXT("run"), TEXT("") };
    const TCHAR* Written[] = { TEXT(""), TEXT("phase=warmup"), TEXT("phase=run"), TEXT("") };
    constexpr int32 NumValues = UE_ARRAY_COUNT(Values);
    for (int32 i = 0; i < NumValues; ++i)
    {
        Phase->Value = Values[i];
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: Value '%s'"), Frame, Values[i]), Pairs(ContextOf(Session, Frame)), FString(Written[i]));
    }
    // A Value too long is not written, and said once for the actor, not every frame.
    Phase->Value = FString::ChrN(1025, TEXT('v'));
    for (int32 i = 0; i < 2; ++i)
    {
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: a bad Value is not written"), Frame), Pairs(ContextOf(Session, Frame)), FString());
    }
    TestEqual(TEXT("the bad Value said once"), Errors.Lines.Num(), 1);
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameStopStartTest,
    "RealisticSensors.Context.Frame.SurvivesStopStart", TestFlags)

bool FRsContextFrameStopStartTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* First = TEXT("Context_StopStart_A");
    const TCHAR* Second = TEXT("Context_StopStart_B");
    // Declared before start_recording: in frame 0 (decision 5).
    L.WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    if (!TestTrue(TEXT("the first session started"), StartManual(L.WS, First))) { return false; }
    int64 Frame = -1;
    if (CaptureFrame(*this, L.WS, Frame))
    {
        TestEqualSensitive(TEXT("the first session's frame 0 carries trial"), Pairs(ContextOf(First, Frame)), FString(TEXT("trial=t07")));
    }
    L.WS->StopRecording();
    TestEqualSensitive(TEXT("the value survives the stop"), Pairs(L.WS->GetContext()), FString(TEXT("trial=t07")));
    if (!TestTrue(TEXT("the second session started"), StartManual(L.WS, Second))) { return false; }
    if (CaptureFrame(*this, L.WS, Frame))
    {
        TestTrue(TEXT("the second session restarted its numbering"), Frame == 0);
        TestEqualSensitive(TEXT("...and its frame 0 carries trial"), Pairs(ContextOf(Second, Frame)), FString(TEXT("trial=t07")));
    }
    L.WS->StopRecording();
    DeleteSession(First);
    DeleteSession(Second);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextFrameUtf8Test,
    "RealisticSensors.Context.Frame.WrittenAsUtf8", TestFlags)

bool FRsContextFrameUtf8Test::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_Utf8");
    // The raw bytes of a frame file: the encoding is what is under test, so no reader decodes them first.
    auto FrameBytes = [Session](int64 Frame)
    {
        TArray<uint8> Bytes;
        FFileHelper::LoadFileToArray(Bytes, *(SessionDir(Session) / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame)));
        return Bytes;
    };
    auto Contains = [](const TArray<uint8>& Bytes, std::initializer_list<uint8> Needle)
    {
        const int32 N = static_cast<int32>(Needle.size());
        for (int32 i = 0; i + N <= Bytes.Num(); ++i)
        {
            if (FMemory::Memcmp(Bytes.GetData() + i, Needle.begin(), N) == 0) { return true; }
        }
        return false;
    };

    L.WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    int64 AsciiFrame = -1, Utf8Frame = -1;
    if (!CaptureFrame(*this, L.WS, AsciiFrame)) { return false; }
    // U+00E9 and U+1F600 (a UTF-16 surrogate pair in the FString).
    const FString Cafe = TEXT("caf\u00e9");
    const FString Emoji = TEXT("\U0001F600");
    L.WS->SetContextValue(TEXT("place"), Cafe);
    L.WS->SetContextValue(TEXT("mood"), Emoji);
    if (!CaptureFrame(*this, L.WS, Utf8Frame)) { return false; }

    // An ASCII frame: every byte is below 0x80 and the bytes are the file's characters one for one.
    const TArray<uint8> Ascii = FrameBytes(AsciiFrame);
    const FString AsciiText = FrameText(Session, AsciiFrame);
    if (TestTrue(TEXT("the ASCII frame is on disk"), Ascii.Num() > 0))
    {
        TestEqual(TEXT("the ASCII frame starts with '{'"), Ascii[0], static_cast<uint8>('{'));
        bool bOneForOne = Ascii.Num() == AsciiText.Len();
        for (int32 i = 0; bOneForOne && i < Ascii.Num(); ++i)
        {
            bOneForOne = Ascii[i] < 0x80 && Ascii[i] == AsciiText[i];
        }
        TestTrue(FString::Printf(TEXT("the ASCII frame's %d bytes are its %d characters one for one"), Ascii.Num(), AsciiText.Len()), bOneForOne);
    }

    // The non-ASCII frame: UTF-8 without a BOM — '{' first (not EF BB BF, not FF FE), U+00E9 as C3 A9, the
    // emoji as F0 9F 98 80 — and its values decode back from UTF-8 equal.
    const TArray<uint8> Utf8 = FrameBytes(Utf8Frame);
    if (TestTrue(TEXT("the non-ASCII frame is on disk"), Utf8.Num() > 0))
    {
        TestEqual(TEXT("the non-ASCII frame starts with '{' (no BOM, not UTF-16)"), Utf8[0], static_cast<uint8>('{'));
        TestTrue(TEXT("U+00E9 is written as its UTF-8 bytes C3 A9"), Contains(Utf8, { 0xC3, 0xA9 }));
        TestTrue(TEXT("the emoji is written as its UTF-8 bytes F0 9F 98 80"), Contains(Utf8, { 0xF0, 0x9F, 0x98, 0x80 }));
        const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(Utf8.GetData()), Utf8.Num());
        const TSharedPtr<FJsonObject> Root = ParseJson(FString(Decoded.Length(), Decoded.Get()));
        const TSharedPtr<FJsonObject>* Properties = nullptr;
        const TSharedPtr<FJsonObject>* Rs = nullptr;
        const TSharedPtr<FJsonObject>* Context = nullptr;
        const bool bContext = Root.IsValid() && Root->TryGetObjectField(TEXT("properties"), Properties)
            && (*Properties)->TryGetObjectField(TEXT("rs"), Rs) && (*Rs)->TryGetObjectField(TEXT("context"), Context);
        TestEqualSensitive(TEXT("the values decode from UTF-8 equal"), Pairs(bContext ? *Context : nullptr),
            FString(TEXT("mood=")) + Emoji + TEXT(",place=") + Cafe + TEXT(",trial=t07"));
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// A tracker named `rs` (decision 2)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextTrackerReservedNameTest,
    "RealisticSensors.Context.Tracker.ReservedNameRefused", TestFlags)

bool FRsContextTrackerReservedNameTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TCHAR* Session = TEXT("Context_Trackers");
    // Two sessions: rs and RS in both, a late rS that joins the first and is registered for the second.
    AddExpectedErrorPlain(ReservedTrackerText, EAutomationExpectedErrorFlags::Contains, 6);
    FLineCapture Errors({ ReservedTrackerText });
    auto SpawnTracker = [&L](const TCHAR* Name, const TCHAR* NameTag)
    {
        return L.SpawnBeforePlay<ATestContextTracker>(Name, { NameTag }, [](ATestContextTracker&) {});
    };
    ATestContextTracker* Lower = SpawnTracker(TEXT("Ctx_TrackerLower"), TEXT("RS_Name:rs"));
    ATestContextTracker* Upper = SpawnTracker(TEXT("Ctx_TrackerUpper"), TEXT("RS_Name:RS"));
    ATestContextTracker* Project = SpawnTracker(TEXT("Ctx_TrackerGauge"), TEXT("RS_Name:Gauge"));
    if (!TestEqual(TEXT("precondition: the three trackers registered at BeginPlay"), L.WS->GetPropertyTrackerCount(), 3)) { return false; }
    TestEqual(TEXT("no refusal before a session commits to writing them"), Errors.Lines.Num(), 0);
    L.WS->SetContextValue(TEXT("trial"), TEXT("t07"));

    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    TestEqual(TEXT("rs and RS refused at the start: one Error each"), Errors.Lines.Num(), 2);
    const FRsNameLedger& Ledger = L.WS->GetNameLedger();
    TestFalse(TEXT("rs is not recorded as written"), Ledger.IsHeldByRunningSession(Lower));
    TestFalse(TEXT("RS is not recorded as written"), Ledger.IsHeldByRunningSession(Upper));
    TestTrue(TEXT("the project tracker is"), Ledger.IsHeldByRunningSession(Project));

    // One that joins while the session runs is refused at its join, before any capture.
    ATestContextTracker* Late = SpawnTracker(TEXT("Ctx_TrackerLate"), TEXT("RS_Name:rS"));
    TestEqual(TEXT("rS refused as it joins"), Errors.Lines.Num(), 3);
    TestFalse(TEXT("...and not recorded"), Ledger.IsHeldByRunningSession(Late));

    for (int32 i = 0; i < 3; ++i)
    {
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        const TSharedPtr<FJsonObject> Properties = PropertiesOf(Session, Frame);
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: properties holds rs and the project tracker"), Frame), KeysOf(Properties), FString(TEXT("rs,Gauge")));
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: rs is the plugin's"), Frame), Pairs(ContextOf(Session, Frame)), FString(TEXT("trial=t07")));
        const TSharedPtr<FJsonObject>* Gauge = nullptr;
        double Speed = 0.0;
        TestTrue(FString::Printf(TEXT("frame %lld: the project tracker's values are written unchanged"), Frame),
            Properties.IsValid() && Properties->TryGetObjectField(TEXT("Gauge"), Gauge) && (*Gauge)->Values.Num() == 1
            && (*Gauge)->TryGetNumberField(TEXT("speed"), Speed) && Speed == 7.0);
    }
    TestEqual(TEXT("still one Error per refused tracker"), Errors.Lines.Num(), 3);
    TestEqual(TEXT("the refused trackers were never asked for values"), Lower->GatherCalls + Upper->GatherCalls + Late->GatherCalls, 0);
    TestEqual(TEXT("the project tracker was, once per frame"), Project->GatherCalls, 3);
    L.WS->StopRecording();

    // Per session: the next session says each refused tracker once again.
    if (TestTrue(TEXT("the second session started"), StartManual(L.WS, Session)))
    {
        TestEqual(TEXT("one more Error per refused tracker"), Errors.Lines.Num(), 6);
        L.WS->StopRecording();
    }
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// No silent loss (decision 8)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextNotWrittenWorldTest,
    "RealisticSensors.Context.NotWritten.WorldSessionWarnsOnce", TestFlags)

bool FRsContextNotWrittenWorldTest::RunTest(const FString& Parameters)
{
    FContextLevel L;
    if (!L.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    USensorWorldSubsystem* WS = L.WS;
    const TCHAR* Session = TEXT("Context_NotWritten");
    AddExpectedMessagePlain(WorldNotWrittenText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 4);
    FLineCapture Warnings({ WorldNotWrittenText });
    auto Capture = [this, WS]() { int64 Frame = -1; CaptureFrame(*this, WS, Frame); };

    // TrackedActors on: held values are written, nothing said.
    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    if (!TestTrue(TEXT("a session with TrackedActors started"), StartManual(WS, Session))) { return false; }
    Capture();
    WS->StopRecording();
    TestEqual(TEXT("TrackedActors on: no Warning"), Warnings.Lines.Num(), 0);

    WS->bExportActorMetadata = false;
    // (1) Held at the start: said at the start, once for the session.
    StartManual(WS, Session);
    TestEqual(TEXT("held as the session starts: one Warning"), Warnings.Lines.Num(), 1);
    Capture();
    Capture();
    WS->SetContextValue(TEXT("phase"), TEXT("warmup"));
    TestEqual(TEXT("...not again for captures or declarations"), Warnings.Lines.Num(), 1);
    TestFalse(TEXT("...and no TrackedActors written"), FPaths::DirectoryExists(SessionDir(Session) / TEXT("TrackedActors")));
    WS->StopRecording();
    // (2) The next session says it again.
    StartManual(WS, Session);
    TestEqual(TEXT("the next session: one more"), Warnings.Lines.Num(), 2);
    WS->StopRecording();
    // (3) Nothing held at the start, a store value declared during the session.
    WS->ClearContext();
    StartManual(WS, Session);
    Capture();
    TestEqual(TEXT("nothing held: nothing said"), Warnings.Lines.Num(), 2);
    WS->SetContextValue(TEXT("trial"), TEXT("t08"));
    TestEqual(TEXT("declared during the session: said"), Warnings.Lines.Num(), 3);
    WS->StopRecording();
    // (4) An actor's Value that becomes non-empty during the session: said at the next capture.
    WS->ClearContext();
    ARsContextKey* Phase = L.SpawnKey(TEXT("Ctx_Phase"), TEXT("phase"));
    StartManual(WS, Session);
    Capture();
    TestEqual(TEXT("an actor with no Value: nothing said"), Warnings.Lines.Num(), 3);
    // A Value no frame would write (it breaks the value rule) is nothing held: nothing said.
    Phase->Value = FString::ChrN(1025, TEXT('v'));
    Capture();
    TestEqual(TEXT("an actor with a bad Value: nothing said"), Warnings.Lines.Num(), 3);
    Phase->Value = TEXT("run");
    Capture();
    TestEqual(TEXT("its Value set: said at the capture"), Warnings.Lines.Num(), 4);
    WS->StopRecording();
    DeleteSession(Session);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsContextNotWrittenControllerTest,
    "RealisticSensors.Context.NotWritten.ControllerSessionWarnsOnce", TestFlags)

bool FRsContextNotWrittenControllerTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }
    const TCHAR* Session = TEXT("Context_ControllerBeside");
    AddExpectedMessagePlain(ControllerNotWrittenText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
    FLineCapture Warnings({ ControllerNotWrittenText });
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    Sensor->GetCommonSettings().bExportConfigMetadata = false;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    // Nothing held: nothing said.
    Fx.Controller->StartCapturing();
    Fx.Controller->CaptureNow();
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("nothing held: nothing said"), Warnings.Lines.Num(), 0);

    // Held, no world session: one Warning per controller session, at its first capture.
    WS->SetContextValue(TEXT("trial"), TEXT("t07"));
    Fx.Controller->StartCapturing();
    Fx.Controller->CaptureNow();
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("a controller-only recording: one Warning"), Warnings.Lines.Num(), 1);
    Fx.Controller->StopCapturing();
    Fx.Controller->StartCapturing();
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("the next controller session: one more"), Warnings.Lines.Num(), 2);
    Fx.Controller->StopCapturing();

    // A world session that writes TrackedActors beside it carries the values only once it has built a
    // frame: a Manual one with no capture yet has carried nothing, so the Warning is said; after one
    // world capture it is not.
    if (TestTrue(TEXT("the world session started"), StartManual(WS, Session)))
    {
        Fx.Controller->StartCapturing();
        Fx.Controller->CaptureNow();
        Fx.Controller->StopCapturing();
        TestEqual(TEXT("a world session that has built no TrackedActors frame: said"), Warnings.Lines.Num(), 3);
        int64 Frame = -1;
        if (CaptureFrame(*this, WS, Frame))
        {
            TestTrue(TEXT("precondition: the world session wrote a TrackedActors frame"), !FrameText(Session, Frame).IsEmpty());
            Fx.Controller->StartCapturing();
            Fx.Controller->CaptureNow();
            Fx.Controller->StopCapturing();
            TestEqual(TEXT("after one world capture its TrackedActors carries the values: nothing said"), Warnings.Lines.Num(), 3);
        }
        WS->StopRecording();
    }
    TestTrue(TEXT("precondition: the controller captured"), Sensor->CaptureCount >= 5);
    DeleteSession(Session);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
