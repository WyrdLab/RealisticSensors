// The ISensorSink fakes the tests share (Phase 1 review 1.2-F21), and the scope that registers one:
//   FRecordingSink         keeps every record and session notification, in arrival order
//   FConfigRecordingSink   keeps the text of every sensor_config record, per sensor name
//   TScopedSink<TSink>     a sink registered under its name for the scope's lifetime
// A fake whose Consume does something only its test needs stays in that test (DVSSynchronousCaptureTests'
// FGeneratorAtConfigSink reads the DVS's generator at the moment a config is emitted); FSessionCountingSink
// (TestSessionSink.h) and the actor-name sinks (ActorNameTestHelpers.h) were already shared.
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorInterface.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace RealisticSensorsTests
{
    /** Records every call in memory. Consume answers bAccept. */
    class FRecordingSink : public ISensorSink
    {
    public:
        explicit FRecordingSink(FName InName) : Name(InName) {}

        virtual FName GetSinkName() const override { return Name; }
        virtual void OnSessionStarted(const FSensorSinkSession& Session) override { Started.Add(Session); }
        virtual void OnSessionEnded(const FSensorSinkSession& Session) override { Ended.Add(Session); }
        virtual bool Consume(const FSensorOutputRecord& Record) override
        {
            Records.Add(Record);
            return bAccept;
        }
        virtual void DescribeSession(FJsonObject& Out) const override
        {
            if (!Described.IsEmpty())
            {
                Out.SetStringField(TEXT("described"), Described);
            }
        }

        /** The per-frame records of Channel, in arrival order. */
        TArray<const FSensorOutputRecord*> Frames(const FString& Channel) const
        {
            TArray<const FSensorOutputRecord*> Out;
            for (const FSensorOutputRecord& R : Records)
            {
                if (R.HasFrame() && R.Channel == Channel) { Out.Add(&R); }
            }
            return Out;
        }

        /** The rows of Table, in arrival order, as the text a CSV file holds for each
         *  (FSensorRows::RowLine); OutHeader is the column names' line. */
        TArray<FString> RowLines(ESensorRowTable Table, FString* OutHeader = nullptr) const
        {
            TArray<FString> Out;
            for (const FSensorOutputRecord& R : Records)
            {
                if (R.Table != Table) { continue; }
                const FSensorRows& Rows = R.Payload->GetRows();
                if (OutHeader) { *OutHeader = Rows.HeaderLine(); }
                for (int32 i = 0; i < Rows.NumRows(); ++i) { Out.Add(Rows.RowLine(i)); }
            }
            return Out;
        }

        FName Name;
        bool bAccept = true;
        FString Described;   // DescribeSession's one field when set
        TArray<FSensorOutputRecord> Records;
        TArray<FSensorSinkSession> Started;
        TArray<FSensorSinkSession> Ended;
    };

    /** Keeps the text of every sensor_config record it is handed, per sensor name, in order. */
    class FConfigRecordingSink : public ISensorSink
    {
    public:
        explicit FConfigRecordingSink(FName InName) : Name(InName) {}

        virtual FName GetSinkName() const override { return Name; }
        virtual bool Consume(const FSensorOutputRecord& Record) override
        {
            if (!Record.HasFrame() && Record.FileStem == TEXT("sensor_config"))
            {
                Configs.FindOrAdd(Record.SensorName).Add(Record.Payload->GetText());
            }
            return true;
        }

        /** The configs Sensor emitted, in order (empty: none). */
        TArray<FString> ConfigsOf(ISensorInterface& Sensor) const
        {
            const TArray<FString>* Texts = Configs.Find(Sensor.GetSensorName());
            return Texts ? *Texts : TArray<FString>();
        }

        /** Configs Sensor emitted. */
        int32 NumConfigsOf(ISensorInterface& Sensor) const { return ConfigsOf(Sensor).Num(); }

        /** `capture_point` of every config Sensor emitted, in order ("<unreadable>" / "<no field>"
         *  for one without it), joined with ",": "<no config>" when it emitted none. */
        FString CapturePointsOf(ISensorInterface& Sensor) const
        {
            const TArray<FString> Texts = ConfigsOf(Sensor);
            if (Texts.Num() == 0)
            {
                return TEXT("<no config>");
            }
            TArray<FString> Points;
            for (const FString& Text : Texts)
            {
                TSharedPtr<FJsonObject> Root;
                FString Point;
                const bool bRead = FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid();
                Points.Add(!bRead ? FString(TEXT("<unreadable>"))
                    : Root->TryGetStringField(TEXT("capture_point"), Point) ? Point : FString(TEXT("<no field>")));
            }
            return FString::Join(Points, TEXT(","));
        }

        /** "X,X,...": N emissions that all say Point. */
        static FString Repeated(const TCHAR* Point, int32 N)
        {
            TArray<FString> Points;
            Points.Init(FString(Point), N);
            return FString::Join(Points, TEXT(","));
        }

        FName Name;
        TMap<FString, TArray<FString>> Configs;
    };

    /** A TSink, made from Args, registered under its sink name while in scope. */
    template <typename TSink>
    struct TScopedSink
    {
        TSharedRef<TSink, ESPMode::ThreadSafe> Sink;
        FName Name;

        template <typename... ArgTypes>
        explicit TScopedSink(ArgTypes&&... Args)
            : Sink(MakeShared<TSink, ESPMode::ThreadSafe>(Forward<ArgTypes>(Args)...))
            , Name(Sink->GetSinkName())
        {
            TSharedRef<TSink, ESPMode::ThreadSafe> Shared = Sink;
            FSensorSinkRegistry::Get().Register(Name, [Shared]() -> FSensorSinkRef { return Shared; });
        }
        ~TScopedSink() { FSensorSinkRegistry::Get().Unregister(Name); }
        TScopedSink(const TScopedSink&) = delete;
        TScopedSink& operator=(const TScopedSink&) = delete;

        TSink& operator*() const { return *Sink; }
        TSink* operator->() const { return &Sink.Get(); }
    };
}
