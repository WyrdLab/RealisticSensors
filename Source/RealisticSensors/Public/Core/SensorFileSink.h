// ==========================================================================
// RealisticSensors Plugin - File Sink
// ==========================================================================
//
// PURPOSE:
//   The sink that writes the session tree (<session>/<host>/<sensor>/<channel>/NNNNNN.<ext>
//   plus the sidecars and the session-root FrameCosts / TrackedActors). That tree is a
//   contract — rsforge, the staircase tests and results_viewer read it — and the golden-output
//   test (the testbed's stages/scripts/golden_output.py) holds it byte-identical.
//
//   The ONLY caller of FSensorExportUtils' writers for a record-routed sensor: path building
//   and encoding happen here and nowhere upstream — an image is encoded by the writer, a data
//   file's bytes are the record's (produced on the write's thread when the payload is deferred).
//   Registered as RS::FileSinkName ("files") at module startup.
//
// ORDERING:
//   Writes to one file land in submission order (FSensorExportUtils serializes per path), so
//   a file rewritten in place can be queued twice without the older content winning.
//
// TABLES (Rows records; RS ADR-0040 step 5):
//   A table — imu_data.csv, dvs_diagnostic.csv — is a file that grows by rows, and everything
//   about keeping it is here, for every table alike, from the record's columns and values:
//     - the text: a header line of the column names, then FSensorRows::RowLine per row;
//     - buffering: rows are written every TableFile.FlushEveryRecords records, at a
//       synchronous record, and when the emitter closes the table (bClosesTable);
//     - a write that fails keeps its rows and is retried — at most once per
//       TableRetryInterval_s unless forced (a close) — with one Error per failure streak and
//       the count said when a write lands; while it fails the buffer is capped
//       (TableFile.MaxBufferedRows: the oldest rows are dropped, and counted);
//     - a closed table's rows that never landed (an "orphan") are kept for their file and
//       retried with every later table write. A later open that APPENDS to that file writes
//       them first, in order, in the same write as its own rows; one that STARTS the file
//       again, and a new session of the same owner in that folder, drop them — said once and
//       counted (RowsDropped of the file's next open);
//     - whether an opened table STARTS its file (truncate, header) or appends to it: it starts
//       it, unless the running SESSION it is opened in already started that file — a sensor
//       replaced under the same name mid-session appends (ClaimTableFile). The claims are each
//       session's own (FSensorSinkSession::SessionKey): two sessions in one folder — two
//       controllers share one by default — neither clear nor end each other's;
//     - a table belongs to the session it was opened in. It is closed when its emitter closes
//       it, when that session ends, and when rows for its file arrive from another session (or
//       from none): a table left open cannot swallow a later session's rows — they start the
//       file again;
//     - the account the emitter states as its own (FSensorTableAccount, GetTableAccount).
//   Written on the game thread, at once, as these two files always were: not through the
//   export queue.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorSink.h"

class REALISTICSENSORS_API FFileSink : public ISensorSink
{
public:
    virtual ~FFileSink() override;

    virtual FName GetSinkName() const override;
    virtual bool Consume(const FSensorOutputRecord& Record) override;
    /** Empty: a file is addressed by its path (ExportBasePath), never by the export name alone —
     *  two same-named hosts under two session roots are two trees. */
    virtual FString GetExportNameAddress(const FString& HostName, const FString& SensorName) const override { return FString(); }

    /** A session begins: its own claim set (ClaimTableFile). An earlier session of the same owner
     *  that never said it ended is ended first (its open tables written out and closed), and kept
     *  rows of that owner's earlier session in this folder are dropped. */
    virtual void OnSessionStarted(const FSensorSinkSession& Session) override;
    /** A session ends: the tables it left open are closed (written out), and its claims go. */
    virtual void OnSessionEnded(const FSensorSinkSession& Session) override;
    /** The account of the table a Rows record was just consumed for. */
    virtual bool GetTableAccount(const FSensorOutputRecord& RowsRecord, FSensorTableAccount& OutAccount) const override;

    /** The file a record is written to. A name only: the directory is made by the write. A
     *  table's file is "<ExportBasePath>/<FileStem>.<Extension>", like a sidecar's.
     *  @param Record  The record.
     *  @return For a per-frame record (a frame, no Table), FSensorExportUtils::BuildExportFilePath of
     *          ExportBasePath, Channel, FrameNumber and Extension; otherwise the path above. */
    static FString GetFilePath(const FSensorOutputRecord& Record);

    /** A table file that fails to write is retried at most this often, unless forced. */
    static constexpr double TableRetryInterval_s = 1.0;

private:
    /** One destination's failure streak: one Error per streak, the count reported (naming the
     *  file) when a write lands, and no retry before NextRetry_s. */
    struct FTableWrite
    {
        int32 Failures = 0;
        double NextRetry_s = 0.0;
    };

    /** A table an emitter has open: from its first Rows record to its closing one. */
    struct FTableFile
    {
        FString Path;
        /** The header line (the column names), from the records. */
        FString Header;
        /** Rows not yet in the file, as text lines. */
        TArray<FString> Rows;
        /** Decided at the open (ClaimTableFile): this table STARTS the file (truncate + header)
         *  rather than appending to one a running session already started. */
        bool bStartsFile = true;
        /** The first write of this open has landed. */
        bool bHeaderWritten = false;
        /** A record with no rows opened the table: its header goes out without waiting for a row. */
        bool bHeaderOwed = false;
        FTableWrite Write;
        int32 RecordsSinceFlush = 0;
        /** Rows dropped by the cap since the last write that landed. */
        int32 DroppedSinceWrite = 0;
        /** RowsWritten / RowsDropped since the open (RowsPending is Rows.Num()). */
        FSensorTableAccount Account;
        /** The session the table was opened in (the opening record's SessionKey; 0 = none), and
         *  that session's owner. */
        uint64 SessionKey = 0;
        uint64 OwnerKey = 0;
        /** An earlier open's rows that never landed, adopted at this open (it appends to the same
         *  file): written FIRST, in the same write as this open's rows — never behind them. */
        FString Adopted;
        int32 AdoptedRows = 0;
        bool bAdoptedTruncates = false;
        bool bAdoptedHasHeader = false;
    };

    /** The rows of a CLOSED table whose final write failed: content (with the header if the
     *  file never got one), how to write it, and whose it was. */
    struct FOrphanRows
    {
        FString Path;
        FString Content;
        int32 NumRows = 0;
        bool bTruncates = false;
        bool bHasHeader = false;
        FTableWrite Write;
        uint64 OwnerKey = 0;
    };

    /** A session this sink was told began and not yet that it ended. */
    struct FRunningSession
    {
        FString RootKey;                // PathKey of its folder + "/"
        uint64 OwnerKey = 0;
        TSet<FString> StartedTables;    // PathKey of the table files it started
    };

    bool ConsumeRows(const FSensorOutputRecord& Record);
    /** bForce: attempt even inside a failing file's retry interval (a close). */
    void FlushTable(FTableFile& Table, bool bForce);
    void CloseTable(const FString& Key, FTableFile& Table);
    void RetryOrphans(bool bForce);
    bool WriteTableFile(const FString& Path, const FString& Content, bool bTruncate, FTableWrite& State, bool bForce);
    /** How an open's first write goes: truncate + header, or append (header only if the file is
     *  empty) — with the rows it adopted taken into account. */
    static void ResolveFirstWrite(const FTableFile& Table, bool& bOutTruncate, bool& bOutWithHeader);
    static FString BuildContent(const FTableFile& Table, bool bWithHeader);
    /** True: the table being opened in session SessionKey starts its file. False: that session,
     *  still running, already started it, so this open appends. */
    bool ClaimTableFile(const FString& Key, uint64 SessionKey);
    /** Close the tables opened in the session (their buffered rows are written) and drop its claims. */
    void EndSession(uint64 SessionKey);
    /** Kept rows that will never be written: said once, and counted for the file's next open. */
    void DropOrphan(const FString& Key, const FOrphanRows& Orphan, const TCHAR* Why);
    /** A path as a key: absolute, normalized, lower case. */
    static FString PathKey(const FString& Path);

    // Game thread only, like Consume.
    TMap<FString, FTableFile> OpenTables;                 // by PathKey of the file
    TMap<FString, FOrphanRows> Orphans;                   // by PathKey of the file
    TMap<uint64, FRunningSession> RunningSessions;        // by FSensorSinkSession::SessionKey
    TMap<FString, int64> DroppedSinceClose;               // by PathKey: rows dropped for a file with no table open,
                                                          // counted in its next open's account
    FString LastTableKey;                                 // the table of the last Rows record consumed...
    FSensorTableAccount LastTableAccount;                 // ...and its account then (GetTableAccount)
};
