// SensorApiBindTests.cpp — where the RPC listener binds, and when it refuses to listen (testbed 2.3;
// 1.5 review F10, F12, F23).
//
// EffectiveAddress: the bind is computed once, from the inputs the engine's
// FHttpServerConfig::GetListenerConfig(Port) reads, and it is the one the log line and MayListen use. A
// ListenerOverrides entry the project (or the command line) already has for the port wins over RS's
// HttpBindAddress, and the entry's own BindAddress wins over DefaultBindAddress. Before 2.3 the log line
// replaced an entry's "localhost" with DefaultBindAddress (F23: the listener stayed on loopback while the
// log said "any"), and the exec gate once read only HttpBindAddress (F12).
//
// FailClosed: a bind other machines can reach does not listen without an ApiToken. Before 2.3 it
// listened and logged a Warning (F10). A pure function, so it is tested without opening a port.
//
// EngineReadsTheOverride: the engine's listener really binds EffectiveBindAddress. The engine reads
// [HTTPServer.Listeners] once into a cache and re-reads it only when FCoreDelegates::
// TSOnConfigSectionsChanged names that section (HttpServerConfig.cpp); RS's GConfig->SetArray does not, so
// once any HTTP listener had started (another plugin's can), RS's entry was never read and the listener bound
// the engine default while RS judged and logged its own (the 2.3 step 1 fix round). Seen from outside, by a
// TCP connect: the listener bound to 127.0.0.2 answers there and not on 127.0.0.1.
#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"   // LoadTestSchema
#include "Api/SensorApiSubsystem.h"
#include "HttpServerModule.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags BindTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiBindEffectiveAddressTest,
    "RealisticSensors.Api.Bind.EffectiveAddress",
    BindTestFlags)
bool FRsApiBindEffectiveAddressTest::RunTest(const FString& Parameters)
{
    const TOptional<FString> NoDefault;
    const TOptional<FString> DefaultAny(FString(TEXT("any")));
    struct FCase
    {
        const TCHAR* What;
        const TCHAR* HttpBind;
        TArray<FString> Overrides;
        TOptional<FString> Default;
        const TCHAR* Want;
    };
    const FCase Cases[] = {
        { TEXT("no override for the port: RS's own entry, HttpBindAddress"),
          TEXT("localhost"), {}, NoDefault, TEXT("localhost") },
        { TEXT("no override for the port, HttpBindAddress=any"),
          TEXT("any"), {}, NoDefault, TEXT("any") },
        { TEXT("a pre-existing override BindAddress=any beats HttpBindAddress=localhost (F12)"),
          TEXT("localhost"), { TEXT("(Port=8991, BindAddress=any)") }, NoDefault, TEXT("any") },
        { TEXT("a pre-existing override BindAddress=localhost beats HttpBindAddress=any"),
          TEXT("any"), { TEXT("(Port=8991, BindAddress=localhost)") }, NoDefault, TEXT("localhost") },
        { TEXT("the override's own localhost beats DefaultBindAddress=any (F23)"),
          TEXT("any"), { TEXT("(Port=8991, BindAddress=localhost)") }, DefaultAny, TEXT("localhost") },
        { TEXT("RS's own entry (HttpBindAddress=localhost) beats DefaultBindAddress=any (F23)"),
          TEXT("localhost"), {}, DefaultAny, TEXT("localhost") },
        { TEXT("an override for the port with no BindAddress: DefaultBindAddress"),
          TEXT("localhost"), { TEXT("(Port=8991, BufferSize=1024)") }, DefaultAny, TEXT("any") },
        { TEXT("an override for the port with no BindAddress and no default: the engine's localhost"),
          TEXT("any"), { TEXT("(Port=8991, BufferSize=1024)") }, NoDefault, TEXT("localhost") },
        { TEXT("an override for another port does not apply"),
          TEXT("localhost"), { TEXT("(Port=30010, BindAddress=any)") }, NoDefault, TEXT("localhost") },
        { TEXT("the FIRST entry for the port wins, as in the engine"),
          TEXT("localhost"), { TEXT("(Port=8991, BindAddress=192.168.1.5)"), TEXT("(Port=8991, BindAddress=localhost)") },
          NoDefault, TEXT("192.168.1.5") },
        { TEXT("an entry with spaces around it, as an ini line can have"),
          TEXT("localhost"), { TEXT("  ( Port=8991 , BindAddress=any )  ") }, NoDefault, TEXT("any") },
    };
    for (const FCase& C : Cases)
    {
        TestEqual(C.What, USensorApiSubsystem::EffectiveBindAddress(8991, C.HttpBind, C.Overrides, C.Default),
                  FString(C.Want));
    }

    // The brief's case, end to end: the effective bind is not loopback, so without a token there is no listener.
    const FString Bind = USensorApiSubsystem::EffectiveBindAddress(8991, TEXT("localhost"),
        { TEXT("(Port=8991, BindAddress=any)") }, NoDefault);
    TestFalse(TEXT("override any + HttpBindAddress localhost + no token: not allowed to listen"),
              USensorApiSubsystem::MayListen(Bind, FString()));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiBindFailClosedTest,
    "RealisticSensors.Api.Bind.FailClosed",
    BindTestFlags)
bool FRsApiBindFailClosedTest::RunTest(const FString& Parameters)
{
    for (const TCHAR* Loopback : { TEXT("localhost"), TEXT("LocalHost"), TEXT("127.0.0.1"), TEXT("127.5.6.7"), TEXT("::1") })
    {
        TestTrue(FString::Printf(TEXT("'%s' is loopback: listens with no token"), Loopback),
                 USensorApiSubsystem::MayListen(Loopback, FString()));
        TestTrue(FString::Printf(TEXT("'%s' with a token: listens"), Loopback),
                 USensorApiSubsystem::MayListen(Loopback, TEXT("s3cret")));
    }
    for (const TCHAR* Open : { TEXT("any"), TEXT("ANY"), TEXT("0.0.0.0"), TEXT("192.168.1.5"), TEXT("172.16.5.1"),
                               TEXT("10.0.0.1"), TEXT(""), TEXT("128.0.0.1"), TEXT("127.0.0"), TEXT("127.0.0.1.5"),
                               TEXT("127.0.0.256"), TEXT("localhost.example.com") })
    {
        TestFalse(FString::Printf(TEXT("'%s' is not loopback: no token, no listener"), Open),
                  USensorApiSubsystem::MayListen(Open, FString()));
        TestTrue(FString::Printf(TEXT("'%s' with a token: listens"), Open),
                 USensorApiSubsystem::MayListen(Open, TEXT("s3cret")));
    }
    return true;
}

namespace
{
    /** True when a TCP connect to Ip:Port is accepted. */
    bool CanConnect(const TCHAR* Ip, int32 Port)
    {
        ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
        const TSharedRef<FInternetAddr> Addr = Sockets->CreateInternetAddr();
        bool bValid = false;
        Addr->SetIp(Ip, bValid);
        Addr->SetPort(Port);
        FSocket* Socket = bValid ? Sockets->CreateSocket(NAME_Stream, TEXT("RsBindProbe"), Addr->GetProtocolType()) : nullptr;
        const bool bConnected = Socket && Socket->Connect(*Addr);
        if (Socket)
        {
            Socket->Close();
            Sockets->DestroySocket(Socket);
        }
        return bConnected;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiBindEngineReadsTheOverrideTest,
    "RealisticSensors.Api.Bind.EngineReadsTheOverride",
    BindTestFlags)
bool FRsApiBindEngineReadsTheOverrideTest::RunTest(const FString& Parameters)
{
    // NOTE: ports chosen, not probed; free on this machine (2026-11-02). The listeners stay registered for the
    // process (the engine has no call that removes one); the routes are unbound.
    constexpr int32 PortA = 28991;
    constexpr int32 PrimePort = 28992;
    constexpr int32 PortB = 28993;
    static const TCHAR* Section = TEXT("HTTPServer.Listeners");
    TArray<FString> SavedOverrides;
    GConfig->GetArray(Section, TEXT("ListenerOverrides"), SavedOverrides, GEngineIni);

    // A listener on Port for HttpBindAddress 127.0.0.2 (loopback, so no token is needed); where the engine bound it.
    auto ListenAndProbe = [this](const TCHAR* What, int32 Port)
    {
        USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
        Sub->HttpPort = Port;
        Sub->HttpBindAddress = TEXT("127.0.0.2");
        Sub->ApiToken.Reset();
        if (!TestTrue(FString::Printf(TEXT("%s: the test schema loads"), What), RealisticSensorsTests::LoadTestSchema(Sub, TEXT(""))))
        {
            return;
        }
        TArray<FString> Overrides;
        GConfig->GetArray(Section, TEXT("ListenerOverrides"), Overrides, GEngineIni);
        TOptional<FString> Default;
        if (FString D; GConfig->GetString(Section, TEXT("DefaultBindAddress"), D, GEngineIni)) { Default = D; }
        TestEqual(FString::Printf(TEXT("%s: precondition: RS judges the bind 127.0.0.2"), What),
                  USensorApiSubsystem::EffectiveBindAddress(Port, Sub->HttpBindAddress, Overrides, Default), FString(TEXT("127.0.0.2")));
        if (TestTrue(FString::Printf(TEXT("%s: listening"), What), Sub->StartListening()))
        {
            TestTrue(FString::Printf(TEXT("%s: the engine's listener answers on 127.0.0.2:%d"), What, Port), CanConnect(TEXT("127.0.0.2"), Port));
            TestFalse(FString::Printf(TEXT("%s: ...and not on 127.0.0.1:%d (the engine default, 'localhost')"), What, Port),
                      CanConnect(TEXT("127.0.0.1"), Port));
        }
        Sub->Deinitialize();
    };

    ListenAndProbe(TEXT("as the process stands"), PortA);

    // Prime the engine's cache: a listener on another port reads [HTTPServer.Listeners] now, before RS's entry exists.
    FHttpServerModule::Get().GetHttpRouter(static_cast<uint32>(PrimePort));
    FHttpServerModule::Get().StartAllListeners();
    ListenAndProbe(TEXT("the engine's cache primed by another listener first"), PortB);

    GConfig->SetArray(Section, TEXT("ListenerOverrides"), SavedOverrides, GEngineIni);
    FCoreDelegates::TSOnConfigSectionsChanged().Broadcast(GEngineIni, TSet<FString>{ FString(Section) });
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
