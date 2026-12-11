// A sink that only counts its session notifications, registered under a name for a scope's
// lifetime: for tests of WHEN a session is opened and closed toward the sinks.
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorSink.h"

namespace RealisticSensorsTests
{
    class FSessionCountingSink : public ISensorSink
    {
    public:
        explicit FSessionCountingSink(FName InName) : Name(InName) {}

        virtual FName GetSinkName() const override { return Name; }
        virtual void OnSessionStarted(const FSensorSinkSession& Session) override { ++Started; }
        virtual void OnSessionEnded(const FSensorSinkSession& Session) override { ++Ended; }
        virtual bool Consume(const FSensorOutputRecord& Record) override { return true; }

        FName Name;
        int32 Started = 0;
        int32 Ended = 0;
    };

    /** An FSessionCountingSink registered under Name while in scope. */
    struct FScopedSessionCountingSink
    {
        TSharedRef<FSessionCountingSink, ESPMode::ThreadSafe> Sink;
        FName Name;

        explicit FScopedSessionCountingSink(const TCHAR* InName)
            : Sink(MakeShared<FSessionCountingSink, ESPMode::ThreadSafe>(FName(InName)))
            , Name(InName)
        {
            TSharedRef<FSessionCountingSink, ESPMode::ThreadSafe> Shared = Sink;
            FSensorSinkRegistry::Get().Register(Name, [Shared]() -> FSensorSinkRef { return Shared; });
        }
        ~FScopedSessionCountingSink() { FSensorSinkRegistry::Get().Unregister(Name); }

        FSessionCountingSink* operator->() const { return &Sink.Get(); }
    };
}
