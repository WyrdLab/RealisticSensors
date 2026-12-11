#include "Core/SensorSink.h"
#include "Core/SensorExportUtils.h"
#include "Core/LogCategories.h"
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — an image's or a binary's array, given back (testbed perf 4 step 2)
#include "Misc/Paths.h"

// ============================================================================
// ISensorSink
// ============================================================================

FString ISensorSink::GetExportNameAddress(const FString& HostName, const FString& SensorName) const
{
    return HostName / SensorName;
}

// ============================================================================
// FSensorPayload
// ============================================================================

FSensorPayload::FSensorPayload(TArray<FColor>&& Pixels)
    : Kind(ESensorRecordKind::LdrImage)
    , Data(TInPlaceType<TArray<FColor>>(), MoveTemp(Pixels))
{
}

FSensorPayload::FSensorPayload(TArray<FLinearColor>&& Pixels)
    : Kind(ESensorRecordKind::HdrImage)
    , Data(TInPlaceType<TArray<FLinearColor>>(), MoveTemp(Pixels))
{
}

FSensorPayload::FSensorPayload(FString&& Text)
    : Kind(ESensorRecordKind::Text)
    , Data(TInPlaceType<FString>(), MoveTemp(Text))
{
}

FSensorPayload::FSensorPayload(TArray<uint8>&& Bytes)
    : Kind(ESensorRecordKind::Binary)
    , Data(TInPlaceType<TArray<uint8>>(), MoveTemp(Bytes))
{
}

FSensorPayload::FSensorPayload(FSensorRows&& Rows)
    : Kind(ESensorRecordKind::Rows)
    , Data(TInPlaceType<FSensorRows>(), MoveTemp(Rows))
{
}

FSensorPayload::FSensorPayload(TUniqueFunction<TArray<uint8>()>&& InProduceBytes)
    : Kind(ESensorRecordKind::Binary)
    , bDeferred(true)
    , Data(TInPlaceType<TArray<uint8>>())
    , ProduceBytes(MoveTemp(InProduceBytes))
    , bProduced(false)
{
    check(ProduceBytes);
}

FSensorPayload::FSensorPayload(TUniqueFunction<FString()>&& InProduceText)
    : Kind(ESensorRecordKind::Text)
    , bDeferred(true)
    , Data(TInPlaceType<FString>())
    , ProduceText(MoveTemp(InProduceText))
    , bProduced(false)
{
    check(ProduceText);
}

FSensorPayload::~FSensorPayload()
{
    if (TArray<FColor>* Ldr = Data.TryGet<TArray<FColor>>())
    {
        RS::RecycledArrays::Give(MoveTemp(*Ldr));
    }
    else if (TArray<FLinearColor>* Hdr = Data.TryGet<TArray<FLinearColor>>())
    {
        RS::RecycledArrays::Give(MoveTemp(*Hdr));
    }
    else if (TArray<uint8>* Bytes = Data.TryGet<TArray<uint8>>())
    {
        RS::RecycledArrays::Give(MoveTemp(*Bytes));   // empty for a deferred payload never produced
    }
}

void FSensorPayload::Resolve() const
{
    if (bProduced.load(std::memory_order_acquire))
    {
        return;
    }
    // The first reader produces; a reader that arrives meanwhile waits here and then finds it done.
    FScopeLock Guard(&ProduceLock);
    if (bProduced.load(std::memory_order_relaxed))
    {
        return;
    }
    if (Kind == ESensorRecordKind::Binary)
    {
        Data.Set<TArray<uint8>>(ProduceBytes());
        ProduceBytes.Reset();   // and what it captured (the inputs of the encode)
    }
    else
    {
        Data.Set<FString>(ProduceText());
        ProduceText.Reset();
    }
    bProduced.store(true, std::memory_order_release);
}

FSensorPayloadRef FSensorPayload::MakeRows(FSensorRows&& Rows)
{
    checkf(Rows.Columns.Num() > 0 && Rows.Values.Num() % Rows.Columns.Num() == 0,
        TEXT("FSensorPayload::MakeRows: %d value(s) for %d column(s)"), Rows.Values.Num(), Rows.Columns.Num());
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Rows));
}

FSensorPayloadRef FSensorPayload::MakeDeferredBinary(TUniqueFunction<TArray<uint8>()>&& Produce)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Produce));
}

FSensorPayloadRef FSensorPayload::MakeDeferredText(TUniqueFunction<FString()>&& Produce)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Produce));
}

FSensorPayloadRef FSensorPayload::MakeLdr(TArray<FColor>&& Pixels)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Pixels));
}

FSensorPayloadRef FSensorPayload::MakeHdr(TArray<FLinearColor>&& Pixels)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Pixels));
}

FSensorPayloadRef FSensorPayload::MakeText(FString&& Text)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Text));
}

FSensorPayloadRef FSensorPayload::MakeBinary(TArray<uint8>&& Bytes)
{
    return MakeShared<FSensorPayload, ESPMode::ThreadSafe>(MoveTemp(Bytes));
}

const TArray<FColor>& FSensorPayload::GetLdr() const { return Data.Get<TArray<FColor>>(); }
const TArray<FLinearColor>& FSensorPayload::GetHdr() const { return Data.Get<TArray<FLinearColor>>(); }
const FString& FSensorPayload::GetText() const { Resolve(); return Data.Get<FString>(); }
const TArray<uint8>& FSensorPayload::GetBinary() const { Resolve(); return Data.Get<TArray<uint8>>(); }
const FSensorRows& FSensorPayload::GetRows() const { return Data.Get<FSensorRows>(); }

int64 FSensorPayload::Num() const
{
    switch (Kind)
    {
        case ESensorRecordKind::LdrImage: return GetLdr().Num();
        case ESensorRecordKind::HdrImage: return GetHdr().Num();
        case ESensorRecordKind::Text:     return GetText().Len();
        case ESensorRecordKind::Binary:   return GetBinary().Num();
        case ESensorRecordKind::Rows:     return GetRows().NumRows();
    }
    return 0;
}

// ============================================================================
// FSensorRows
// ============================================================================

bool FSensorRows::AddRow(std::initializer_list<FSensorRowValue> Row)
{
    if (static_cast<int32>(Row.size()) != Columns.Num())
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("FSensorRows::AddRow: a row of %d value(s) for %d column(s) is refused"),
            static_cast<int32>(Row.size()), Columns.Num());
        return false;
    }
    int32 Col = 0;
    for (const FSensorRowValue& Value : Row)
    {
        // NOTE: checked, because RowLine reads the member its COLUMN names: a value of the other
        // type would print as 0 (or 0.000000) for every sink, and a wrong number is not an error
        // anyone sees.
        if (Value.Type != Columns[Col].Type)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("FSensorRows::AddRow: the row is refused: column %d ('%s') is %s and was given %s"),
                Col, *Columns[Col].Name,
                Columns[Col].Type == ESensorRowValueType::Integer ? TEXT("an Integer column") : TEXT("a Float column"),
                Value.Type == ESensorRowValueType::Integer ? TEXT("an integer") : TEXT("a floating-point value"));
            return false;
        }
        ++Col;
    }
    Values.Append(Row.begin(), static_cast<int32>(Row.size()));
    return true;
}

FString FSensorRows::HeaderLine() const
{
    return FString::JoinBy(Columns, TEXT(","), [](const FSensorRowColumn& Column) { return Column.Name; });
}

FString FSensorRows::RowLine(int32 Index) const
{
    // NOTE: THE text form of a row. An integer is "%lld"; a float is fixed-point with the
    // column's Decimals, as "%.6f" prints a double — the two tables' files were written with
    // those formats before they were records, and are held byte for byte
    // (the testbed's stages/scripts/golden_output.py --spec six_sensors: imu_data.csv, dvs_diagnostic.csv).
    // Test: RealisticSensors.Sink.RowsAsCsvText.
    check(Index >= 0 && Index < NumRows());
    FString Line;
    const int32 First = Index * Columns.Num();
    for (int32 Col = 0; Col < Columns.Num(); ++Col)
    {
        if (Col > 0)
        {
            Line += TEXT(",");
        }
        const FSensorRowValue& Value = Values[First + Col];
        if (Columns[Col].Type == ESensorRowValueType::Integer)
        {
            Line += FString::Printf(TEXT("%lld"), Value.Integer);
        }
        else
        {
            Line += FString::Printf(TEXT("%.*f"), Columns[Col].Decimals, Value.Float);
        }
    }
    return Line;
}

bool IsPixelEncodingOfKind(ESensorPixelEncoding Encoding, ESensorRecordKind Kind)
{
    switch (Encoding)
    {
        case ESensorPixelEncoding::None:
            return Kind == ESensorRecordKind::Text || Kind == ESensorRecordKind::Binary || Kind == ESensorRecordKind::Rows;
        case ESensorPixelEncoding::Bgra8Color:
        case ESensorPixelEncoding::Bgra8FalseColor:
        case ESensorPixelEncoding::Gray8:
        case ESensorPixelEncoding::Norm16RG:
        case ESensorPixelEncoding::SegClassId:
        case ESensorPixelEncoding::SegInstanceId:
            return Kind == ESensorRecordKind::LdrImage;
        case ESensorPixelEncoding::FloatCelsius:
        case ESensorPixelEncoding::FloatScalar:
        case ESensorPixelEncoding::FloatDepthCm:
        case ESensorPixelEncoding::FloatFlowPx:
        case ESensorPixelEncoding::FloatRgba:
            return Kind == ESensorRecordKind::HdrImage;
    }
    return false;
}

bool IsDataEncodingOfKind(ESensorDataEncoding Encoding, ESensorRecordKind Kind)
{
    switch (Encoding)
    {
        case ESensorDataEncoding::None:
            return true;
        case ESensorDataEncoding::LidarPointsCsv:
        case ESensorDataEncoding::DvsEventsCsv:
            return Kind == ESensorRecordKind::Text;
        case ESensorDataEncoding::LidarPointsKittiBin:
        case ESensorDataEncoding::LidarLabelsSemanticKitti:
        case ESensorDataEncoding::FlowMiddleburyFlo:
        case ESensorDataEncoding::DvsEventsDvs2:
        case ESensorDataEncoding::DvsEventsEvt2:
            return Kind == ESensorRecordKind::Binary;
    }
    return false;
}

// ============================================================================
// FSensorOutputRecord
// ============================================================================

ESensorRecordKind FSensorOutputRecord::GetKind() const
{
    check(Payload.IsValid());
    return Payload->GetKind();
}

FString FSensorOutputRecord::GetRelativeFilePath() const
{
    if (!HasFrame() || Table != ESensorRowTable::None)
    {
        // A sidecar, or a table: one file under the export folder whatever frame its rows are of.
        return FileStem + TEXT(".") + Extension;
    }
    // The same join FSensorExportUtils::BuildExportFilePath makes under the export folder, so
    // this is the string the pre-seam manifest held (the full path with the folder prefix and
    // its separator stripped) for any channel spelling — "/rgb", "rgb/", "" included.
    // NOTE: this strips ALL leading separators; the pre-seam code stripped ONE '/'. They differ
    // only for a channel starting with two or more separators (or a '\'), which no current
    // caller configures; ManifestEntryMatchesPreSeamPath pins the spellings that exist.
    FString Relative = FPaths::Combine(Channel, FSensorExportUtils::FormatFrameNumber(FrameNumber) + TEXT(".") + Extension);
    while (Relative.StartsWith(TEXT("/")) || Relative.StartsWith(TEXT("\\")))
    {
        Relative.RightChopInline(1);
    }
    return Relative;
}

// ============================================================================
// FSensorSinkRegistry
// ============================================================================

FSensorSinkRegistry& FSensorSinkRegistry::Get()
{
    static FSensorSinkRegistry Registry;
    return Registry;
}

bool FSensorSinkRegistry::Register(FName Name, FFactory Factory)
{
    FScopeLock Guard(&Lock);
    if (Entries.Contains(Name))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorSinkRegistry: a sink is already registered as '%s'; the second registration is refused"),
            *Name.ToString());
        return false;
    }
    FEntry& Entry = Entries.Add(Name);
    Entry.Factory = MoveTemp(Factory);
    UE_LOG(LogRealisticSensors, Log, TEXT("SensorSinkRegistry: registered sink '%s'"), *Name.ToString());
    return true;
}

void FSensorSinkRegistry::Unregister(FName Name)
{
    FScopeLock Guard(&Lock);
    Entries.Remove(Name);
}

bool FSensorSinkRegistry::IsRegistered(FName Name) const
{
    FScopeLock Guard(&Lock);
    return Entries.Contains(Name);
}

FSensorSinkPtr FSensorSinkRegistry::Find(FName Name)
{
    FScopeLock Guard(&Lock);
    FEntry* Entry = Entries.Find(Name);
    if (!Entry)
    {
        return nullptr;
    }
    if (!Entry->Instance.IsValid())
    {
        Entry->Instance = Entry->Factory();
    }
    return Entry->Instance;
}
