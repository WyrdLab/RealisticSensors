#include "Core/SensorFileSink.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/LogCategories.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

FName FFileSink::GetSinkName() const
{
    return FName(RS::FileSinkName);
}

FString FFileSink::GetFilePath(const FSensorOutputRecord& Record)
{
    return Record.HasFrame() && Record.Table == ESensorRowTable::None
        ? FSensorExportUtils::BuildExportFilePath(Record.ExportBasePath, Record.Channel, Record.FrameNumber, Record.Extension)
        : FPaths::Combine(Record.ExportBasePath, Record.FileStem + TEXT(".") + Record.Extension);
}

bool FFileSink::Consume(const FSensorOutputRecord& Record)
{
    if (!Record.Payload.IsValid())
    {
        return false;
    }
    const FSensorPayloadRef Payload = Record.Payload.ToSharedRef();
    if (Payload->GetKind() == ESensorRecordKind::Rows)
    {
        return ConsumeRows(Record);
    }
    const FString FilePath = GetFilePath(Record);

    switch (Payload->GetKind())
    {
        case ESensorRecordKind::LdrImage:
            return FSensorExportUtils::WriteImage(Payload, Record.Width, Record.Height, FilePath,
                Record.ImageFormat, Record.Quality, Record.bSynchronous);
        case ESensorRecordKind::HdrImage:
            return FSensorExportUtils::WriteImageHDR(Payload, Record.Width, Record.Height, FilePath, Record.bSynchronous);
        case ESensorRecordKind::Text:
            return FSensorExportUtils::WriteString(Payload, FilePath, Record.bSynchronous);
        case ESensorRecordKind::Binary:
            return FSensorExportUtils::WriteBinary(Payload, FilePath, Record.bSynchronous, Record.bAllowEmpty);
        case ESensorRecordKind::Rows:
            break;   // handled above
    }
    return false;
}

// ============================================================================
// Tables (Rows records)
// ============================================================================
//
// One piece of code keeps every table's file, from the record's columns and values (RS ADR-0040
// decision 4). It is the IMU's CSV handling, moved here whole — the sensors emit rows and write
// no file. Tests: RealisticSensors.Sink.RowsBecomeTheTableFile, .RowsFromIMU, .RowsFromDVSDiagnostic,
// and the IMU's file tests (RealisticSensors.WorldSubsystem.Takeover.Imu*).

FFileSink::~FFileSink()
{
    // Nothing writes these any more: say what is lost with the sink.
    for (const TPair<FString, FTableFile>& Open : OpenTables)
    {
        if (Open.Value.Rows.Num() > 0)
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("FileSink: going away with %d row(s) unwritten to %s after %d failed attempt(s)"),
                Open.Value.Rows.Num(), *Open.Value.Path, Open.Value.Write.Failures);
        }
    }
    for (const TPair<FString, FOrphanRows>& Orphan : Orphans)
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("FileSink: going away with a closed table's rows unwritten to %s after %d failed attempt(s)"),
            *Orphan.Value.Path, Orphan.Value.Write.Failures);
    }
}

FString FFileSink::PathKey(const FString& Path)
{
    FString Key = FPaths::ConvertRelativePathToFull(Path);
    FPaths::NormalizeFilename(Key);
    return Key.ToLower();
}

void FFileSink::OnSessionStarted(const FSensorSinkSession& Session)
{
    if (Session.SessionKey == 0)
    {
        return;   // a session nothing can be keyed on: its records carry no key either
    }
    // NOTE: keyed by the SESSION, not by its folder. Two sessions can share a folder — two
    // controllers do by default (USensorController::OutputPath) — and when the claims were kept
    // per folder, the second one starting wiped the first one's and its ending removed them: a
    // sensor replaced under the same name in the first then started its file again, over the
    // rows already written. Test: RealisticSensors.Sink.TableClaimsAreEachSessionsOwn.
    // An owner runs ONE session at a time, so a session of this owner that is still registered
    // here has ended without telling this sink (notifications are not guaranteed balanced):
    // end it now — its open tables are written out and closed, its claims go — instead of
    // leaving its buffered rows to wait for a row that may never come.
    // Test: RealisticSensors.Sink.TableLeftOpenDoesNotOutliveItsSession ("no end notification").
    if (Session.OwnerKey != 0)
    {
        TArray<uint64> Unended;
        for (const TPair<uint64, FRunningSession>& Other : RunningSessions)
        {
            if (Other.Key != Session.SessionKey && Other.Value.OwnerKey == Session.OwnerKey)
            {
                Unended.Add(Other.Key);
            }
        }
        for (const uint64 Key : Unended)
        {
            EndSession(Key);
        }
    }

    FRunningSession& Running = RunningSessions.Add(Session.SessionKey);
    Running.RootKey = PathKey(Session.OutputRoot) + TEXT("/");
    Running.OwnerKey = Session.OwnerKey;
    const FString RootKey = Running.RootKey;

    // Kept rows of an earlier session of the SAME owner in this folder: the folder starts again
    // (a fresh start may have deleted it), so they have no file left. Another owner's are beside
    // this session, not under it: they stay.
    // FIXME: this gives up rows whose file is NOT started again. A controller's kept rows for a
    // sensor that is absent from its next session in the folder (removed, or re-pointed) are
    // dropped here although nothing truncates their file and a later retry could still have
    // appended them. It takes an earlier failed final write to get there. The proper version
    // drops a kept row only when ITS file is started again (the open in ConsumeRows already
    // does), and decides what a folder-wide fresh start means for the rest.
    // FIXME: and the opposite for a sensor nothing drives: its kept rows carry owner 0, so NO
    // session start supersedes them — they are retried for the life of the process, and land in
    // a file a later session may have started again in the same folder (appended behind it).
    // Needs the owner an undriven sensor's files do not have (see ClaimTableFile).
    if (Session.OwnerKey != 0)
    {
        for (auto It = Orphans.CreateIterator(); It; ++It)
        {
            if (It.Value().OwnerKey == Session.OwnerKey && It.Key().StartsWith(RootKey, ESearchCase::CaseSensitive))
            {
                DropOrphan(It.Key(), It.Value(), TEXT("superseded by a new session in the same folder"));
                It.RemoveCurrent();
            }
        }
    }
}

void FFileSink::OnSessionEnded(const FSensorSinkSession& Session)
{
    if (Session.SessionKey == 0)
    {
        return;
    }
    EndSession(Session.SessionKey);
}

void FFileSink::EndSession(uint64 SessionKey)
{
    // A table belongs to the session it was opened in. One its emitter did not close (the IMU
    // and the DVS close theirs at their session end) is closed here, and the rows it still
    // BUFFERS are written now, to the ending session's file: nothing else would write them —
    // rows from a later session restart the file (ConsumeRows), so a buffered row would be set
    // aside as kept rows of a closed table at best.
    // Test: RealisticSensors.Sink.TableLeftOpenDoesNotOutliveItsSession ("a row still buffered
    // at the session's end is on disk when the end notification returns").
    TArray<FString> Left;
    for (const TPair<FString, FTableFile>& Open : OpenTables)
    {
        if (Open.Value.SessionKey == SessionKey)
        {
            Left.Add(Open.Key);
        }
    }
    for (const FString& Key : Left)
    {
        CloseTable(Key, OpenTables[Key]);
    }
    RunningSessions.Remove(SessionKey);
}

bool FFileSink::ClaimTableFile(const FString& Key, uint64 SessionKey)
{
    // NOTE: a claim set per RUNNING session, not file modification times: UE's stat reports whole
    // seconds on Windows (measured 2026-09-24: mtime 23:00:54.000 for a write at .53), so a file
    // written a moment ago in a session read as older than the session's own start. The set was
    // the capture driver's while the IMU wrote its own file; it is kept here per session, under
    // the key the driver gives the session and every record of its sensors (SessionKey).
    // Two LIVE sensors of one session never share a folder (the driver refuses the second); a
    // sensor REPLACED under the same name mid-session writes the same table, and appends.
    // Tests: RealisticSensors.WorldSubsystem.Takeover.ImuReplacedSameNameAppendsMidSession,
    // RealisticSensors.DrivenBy.ImuReplacedSameNameAppendsUnderController,
    // RealisticSensors.Sink.TableClaimsAreEachSessionsOwn.
    FRunningSession* Session = SessionKey != 0 ? RunningSessions.Find(SessionKey) : nullptr;
    if (!Session)
    {
        // FIXME: a table opened under NO running session — a sensor nothing drives (Manual, or
        // Group with no controller), or one whose session has ended — has no claim set, so every
        // open starts the file again: a Manual replacement under the same name truncates the
        // first one's rows, and a sensor switched to Manual after its session ended truncates
        // that session's file with its first row. Needs a notion of who owns an undriven
        // sensor's files (a "Manual owner"); a session is the only owner there is.
        return true;
    }
    bool bAlreadyStarted = false;
    Session->StartedTables.Add(Key, &bAlreadyStarted);
    return !bAlreadyStarted;
}

void FFileSink::DropOrphan(const FString& Key, const FOrphanRows& Orphan, const TCHAR* Why)
{
    UE_LOG(LogRealisticSensors, Error,
        TEXT("FileSink: %d row(s) of a closed table never written to %s (%d failed attempt(s)) are dropped: %s"),
        Orphan.NumRows, *Orphan.Path, Orphan.Write.Failures, Why);
    // Counted where a reader can find it: the account of the file's next open (its emitter's
    // rows_dropped). With no later open of the file the Error above is all there is.
    DroppedSinceClose.FindOrAdd(Key) += Orphan.NumRows;
}

bool FFileSink::GetTableAccount(const FSensorOutputRecord& RowsRecord, FSensorTableAccount& OutAccount) const
{
    if (RowsRecord.Table == ESensorRowTable::None || PathKey(GetFilePath(RowsRecord)) != LastTableKey)
    {
        return false;
    }
    OutAccount = LastTableAccount;
    return true;
}

bool FFileSink::ConsumeRows(const FSensorOutputRecord& Record)
{
    const FSensorRows& Rows = Record.Payload->GetRows();
    const int32 NumRows = Rows.NumRows();
    const FString Path = GetFilePath(Record);
    const FString Key = PathKey(Path);
    LastTableKey = Key;
    LastTableAccount = FSensorTableAccount();

    FTableFile* Table = OpenTables.Find(Key);
    const bool bOnlyCloses = Record.bClosesTable && NumRows == 0;
    if (Table && Table->SessionKey != Record.SessionKey && !bOnlyCloses)
    {
        // Rows for this file from ANOTHER session than the one the table was opened in (or from
        // none): the emitter moved on without closing it. The open table is that session's —
        // close it — and these rows open the file anew, under their own session's claims.
        // Test: RealisticSensors.Sink.TableLeftOpenDoesNotOutliveItsSession.
        CloseTable(Key, *Table);
        Table = nullptr;
        LastTableAccount = FSensorTableAccount();
    }
    if (!Table)
    {
        if (bOnlyCloses)
        {
            return true;   // nothing open, nothing to close
        }
        // The open. Whether it starts the file is decided NOW, not at the first write: by then
        // the emitter may be in another session.
        Table = &OpenTables.Add(Key);
        Table->Path = Path;
        Table->SessionKey = Record.SessionKey;
        if (const FRunningSession* Running = RunningSessions.Find(Record.SessionKey))
        {
            Table->OwnerKey = Running->OwnerKey;
        }
        Table->bStartsFile = ClaimTableFile(Key, Record.SessionKey);
        if (FOrphanRows* Orphan = Orphans.Find(Key))
        {
            if (Table->bStartsFile)
            {
                // The file is about to be started again: those rows have no file left.
                // Appending them later would splice them into the new file.
                DropOrphan(Key, *Orphan, TEXT("superseded: their file is started again"));
            }
            else
            {
                // This open APPENDS to the file those rows are still waiting for: they go first.
                // Written on their own they could land AFTER this open's rows (they wait out a
                // retry interval; a new open's first write does not).
                // Test: RealisticSensors.Sink.KeptRowsAreWrittenBeforeLaterRows.
                Table->Adopted = MoveTemp(Orphan->Content);
                Table->AdoptedRows = Orphan->NumRows;
                Table->bAdoptedTruncates = Orphan->bTruncates;
                Table->bAdoptedHasHeader = Orphan->bHasHeader;
                Table->Write = Orphan->Write;   // the same failure streak continues
            }
            Orphans.Remove(Key);
        }
        // Rows dropped for this file while no table was open (kept rows given up): this open's
        // emitter is the one reader they can reach.
        if (const int64* Dropped = DroppedSinceClose.Find(Key))
        {
            Table->Account.RowsDropped += *Dropped;
            DroppedSinceClose.Remove(Key);
        }
    }

    Table->Header = Rows.HeaderLine();
    for (int32 Row = 0; Row < NumRows; ++Row)
    {
        Table->Rows.Add(Rows.RowLine(Row));
    }
    if (NumRows == 0 && !Record.bClosesTable)
    {
        Table->bHeaderOwed = true;   // the record only opens the table: its header goes out now
    }

    // The cap bounds memory only while writes FAIL. A full buffer with nothing failing is just
    // a long FlushEveryRecords (or 0): write it out, lose nothing.
    const int32 MaxRows = Record.TableFile.MaxBufferedRows;
    if (MaxRows > 0 && Table->Rows.Num() >= MaxRows && Table->Write.Failures == 0)
    {
        FlushTable(*Table, /*bForce*/ true);
    }
    if (MaxRows > 0 && Table->Rows.Num() > MaxRows)
    {
        const int32 Excess = Table->Rows.Num() - MaxRows;
        if (Table->DroppedSinceWrite == 0)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("FileSink: %d rows buffered for %s and none can be written; dropping the oldest"),
                MaxRows, *Table->Path);
        }
        Table->Rows.RemoveAt(0, Excess);
        Table->DroppedSinceWrite += Excess;
        Table->Account.RowsDropped += Excess;
    }
    ++Table->RecordsSinceFlush;

    if (Record.bClosesTable)
    {
        CloseTable(Key, *Table);   // sets LastTableAccount; Table is gone after this
        return true;
    }
    // A synchronous record must LAND before Consume returns, with every row buffered before it.
    // Not forced: a file that is failing keeps its retry interval (WriteTableFile).
    if (Record.bSynchronous || (Table->bHeaderOwed && !Table->bHeaderWritten)
        || (Record.TableFile.FlushEveryRecords > 0 && Table->RecordsSinceFlush >= Record.TableFile.FlushEveryRecords))
    {
        FlushTable(*Table, /*bForce*/ false);
    }
    LastTableAccount = Table->Account;
    LastTableAccount.RowsPending = Table->Rows.Num();
    return true;
}

void FFileSink::ResolveFirstWrite(const FTableFile& Table, bool& bOutTruncate, bool& bOutWithHeader)
{
    // An open's first write to its file. It TRUNCATES — so a same-named session folder left by
    // an earlier run is not extended — unless the session already started the file: then it
    // appends, with a header only if the file is still empty.
    bOutTruncate = Table.bStartsFile;
    bOutWithHeader = Table.bStartsFile || IFileManager::Get().FileSize(*Table.Path) <= 0;
    if (!Table.Adopted.IsEmpty())
    {
        // Adopted rows carry what their own first write needed: a truncate, a header.
        bOutTruncate = bOutTruncate || Table.bAdoptedTruncates;
        bOutWithHeader = bOutWithHeader && !Table.bAdoptedHasHeader;
    }
}

FString FFileSink::BuildContent(const FTableFile& Table, bool bWithHeader)
{
    FString Content;
    if (bWithHeader)
    {
        Content += Table.Header + TEXT("\n");
    }
    Content += Table.Adopted;   // an earlier open's kept rows: before this open's
    for (const FString& Row : Table.Rows)
    {
        Content += Row + TEXT("\n");
    }
    return Content;
}

bool FFileSink::WriteTableFile(const FString& Path, const FString& Content, bool bTruncate, FTableWrite& State, bool bForce)
{
    // A failing file is retried at most once per interval (unless forced), however often its
    // table asks to be written.
    const double Now = RS::RetryNowSeconds();
    if (!bForce && State.Failures > 0 && Now < State.NextRetry_s)
    {
        return false;
    }
    // NOTE: ForceAnsi — a table's text is numbers and ASCII column names; the bytes are the ones
    // both tables were always written with.
    if (FFileHelper::SaveStringToFile(Content, *Path, FFileHelper::EEncodingOptions::ForceAnsi,
            &IFileManager::Get(), bTruncate ? EFileWrite::FILEWRITE_None : EFileWrite::FILEWRITE_Append))
    {
        if (State.Failures > 0)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("FileSink: %s written after %d failed attempt(s)"), *Path, State.Failures);
        }
        State = FTableWrite();
        return true;
    }
    // One Error per failure streak; the count is reported when a write lands.
    if (State.Failures == 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("FileSink: Failed to write %s; rows kept, retried at most once per %.0f s"),
            *Path, TableRetryInterval_s);
    }
    ++State.Failures;
    State.NextRetry_s = Now + TableRetryInterval_s;
    return false;
}

void FFileSink::RetryOrphans(bool bForce)
{
    // A closed table's unwritten rows are retried alongside every table write, to their own
    // file. (None of them is for a file with a table open: an open adopts or drops its file's.)
    for (auto It = Orphans.CreateIterator(); It; ++It)
    {
        FOrphanRows& Orphan = It.Value();
        if (WriteTableFile(Orphan.Path, Orphan.Content, Orphan.bTruncates, Orphan.Write, bForce))
        {
            It.RemoveCurrent();
        }
    }
}

void FFileSink::FlushTable(FTableFile& Table, bool bForce)
{
    RetryOrphans(bForce);

    // Counted from THIS attempt, landed or not: a failing write must not be retried with every
    // following record.
    Table.RecordsSinceFlush = 0;

    const bool bHeaderOnly = Table.Rows.Num() == 0 && Table.Adopted.IsEmpty() && Table.bHeaderOwed && !Table.bHeaderWritten;
    if (Table.Rows.Num() == 0 && Table.Adopted.IsEmpty() && !bHeaderOnly)
    {
        return;
    }

    bool bTruncate = false;
    bool bWithHeader = false;
    if (!Table.bHeaderWritten)
    {
        ResolveFirstWrite(Table, bTruncate, bWithHeader);
    }
    if (bHeaderOnly && !bWithHeader)
    {
        Table.bHeaderWritten = true;   // appending to a file that has its header: nothing to write yet
        return;
    }
    if (!WriteTableFile(Table.Path, BuildContent(Table, bWithHeader), bTruncate, Table.Write, bForce))
    {
        return;   // rows KEPT; they go out with a later flush
    }
    Table.bHeaderWritten = true;
    Table.Adopted.Empty();
    Table.AdoptedRows = 0;
    if (Table.DroppedSinceWrite > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("FileSink: %d row(s) for %s were dropped while it could not be written"),
            Table.DroppedSinceWrite, *Table.Path);
        Table.DroppedSinceWrite = 0;
    }

    UE_LOG(LogRealisticSensors, Verbose, TEXT("FileSink: Flushed %d rows to %s"), Table.Rows.Num(), *Table.Path);
    Table.Account.RowsWritten += Table.Rows.Num();
    Table.Rows.Empty();
}

void FFileSink::CloseTable(const FString& Key, FTableFile& Table)
{
    // The rows still buffered belong to the table being closed, and to its file: write them now.
    FlushTable(Table, /*bForce*/ true);

    LastTableAccount = Table.Account;
    LastTableAccount.RowsPending = Table.Rows.Num();

    if (Table.Rows.Num() > 0 || !Table.Adopted.IsEmpty())
    {
        // The final write failed. The rows belong to THAT file: set them aside — with the rows
        // this open had adopted, still first — retried by later writes until they land, or
        // until a later open of the file takes them over or gives them up.
        FOrphanRows& Orphan = Orphans.Add(Key);   // none was there: this table's open adopted or dropped it
        Orphan.Path = Table.Path;
        bool bWithHeader = false;
        if (!Table.bHeaderWritten)
        {
            ResolveFirstWrite(Table, Orphan.bTruncates, bWithHeader);
        }
        Orphan.Content = BuildContent(Table, bWithHeader);
        Orphan.bHasHeader = bWithHeader || (!Table.Adopted.IsEmpty() && Table.bAdoptedHasHeader);
        Orphan.NumRows = Table.Rows.Num() + Table.AdoptedRows;
        Orphan.Write = Table.Write;   // the same failure streak continues
        Orphan.OwnerKey = Table.OwnerKey;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("FileSink: table closed with %d row(s) not yet written to %s; kept and retried"),
            Orphan.NumRows, *Table.Path);
    }
    if (Table.DroppedSinceWrite > 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("FileSink: table closed; %d row(s) for %s were dropped while it could not be written"),
            Table.DroppedSinceWrite, *Table.Path);
    }
    OpenTables.Remove(Key);
}
