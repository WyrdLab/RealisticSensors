// ==========================================================================
// RealisticSensors Plugin - Output Sinks
// ==========================================================================
//
// PURPOSE:
//   The seam between a sensor that PRODUCES output and whatever CONSUMES it. A sensor
//   describes each output as an FSensorOutputRecord — what it is (sensor, frame, capture time,
//   channel, kind, dimensions), never where it goes — and FSensorOutput::Emit hands it to
//   every sink in the list resolved for that sensor. FFileSink (SensorFileSink.h) writes the
//   session tree this plugin has always written; other modules register their own sinks by
//   name (a ROS sink lives in its own plugin — RealisticSensors never references ROS).
//
// CONTENTS:
//   - ESensorRecordKind      what a payload holds
//   - ESensorPixelEncoding   what an image record's pixels mean
//   - ESensorDataEncoding    what a data file record's bytes are
//   - ESensorRowTable, FSensorRows  a table that grows row by row: which one, its columns, values
//   - FSensorPayload         the ref-counted, immutable bytes of one record
//   - FSensorTableAccount    what a sink that keeps a table as a file did with its rows
//   - FSensorCameraIntrinsics  the camera an image record was taken with (typed, per record)
//   - FSensorOutputRecord    one output: identity + frame + capture time + naming + payload
//   - FSensorSinkSession     a recording session, as sinks see it
//   - ISensorSink            the sink interface
//   - FSensorSinkRegistry    string-named sink factories (process-wide)
//
// DESIGN:
//   - Sinks are a LIST (0..N), resolved along ESensorControlMode (see SensorOutput.h).
//   - Fan-out never copies pixels: the payload is built once (the pixel array is MOVED in)
//     and every sink receives the same shared, immutable buffer. When the last reference goes,
//     on whichever thread, the payload gives an image's or a binary's array back to the plugin's
//     recycler of whole-picture arrays (testbed perf 4 step 2), for a later frame to take.
//   - A payload may be DEFERRED (FSensorPayload::MakeDeferredBinary / MakeDeferredText): its
//     bytes are produced once, by the first reader, on that reader's thread, and shared from
//     then on — so a format that is expensive to encode (the DVS's event files) is encoded on
//     the file sink's export thread and never on the game thread that emits the record.
//   - The capture time rides every frame record (ADR-0034): CaptureStartNs / CaptureEndNs are
//     the frame's FSensorTimingInfo interval — the same values its metadata file carries as
//     capture_start_ns / capture_end_ns. CaptureEndNs is THE join key: the frame's render
//     instant, identical on every record of the frame, so consumers align channels by exact
//     time (a sink's stamp is the END). For every instant sensor (and TrackedActors /
//     FrameCosts) start == end; a DVS or IMU record starts at its own previous sample.
//   - A camera's image record carries its intrinsics as TYPED fields
//     (FSensorOutputRecord::CameraIntrinsics, Core/SensorCameraIntrinsics.h): a sink that needs
//     the camera model (the ROS sink's camera_info) reads the record and never the text of
//     sensor_config.json — a record describes itself whether or not a config record reached the
//     sink before it. They are the camera AT THE FRAME'S CAPTURE (snapshotted with the frame's
//     pose, UCameraSensorBase::PerformCapture), from the one function sensor_config.json is
//     written from (UCameraSensorBase::DescribeCamera).
//     Tests: RealisticSensors.Sink.ImageRecordsCarryIntrinsics,
//     RealisticSensors.CameraSensor.RecordCarriesCaptureTimeIntrinsics.
//
// THREADING:
//   Records are built and emitted on the game thread; Consume is called there. A sink that
//   does work off-thread keeps the payload alive by holding its shared reference.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include <atomic>
#include <initializer_list>
#include "Misc/TVariant.h"
#include "Templates/Function.h"
#include "Core/SensorCameraIntrinsics.h"
#include "Core/SensorOutputTypes.h"

class FJsonObject;

/** What an FSensorPayload holds. */
enum class ESensorRecordKind : uint8
{
    LdrImage,   // TArray<FColor>, BGRA8, row-major, Width*Height
    HdrImage,   // TArray<FLinearColor>, RGBA32F, row-major, Width*Height
    Text,       // FString (JSON sidecars and metadata)
    Binary,     // TArray<uint8>
    Rows        // FSensorRows: rows of typed values for a table that grows (imu_data, dvs_diagnostic)
};

/**
 * What an image record's pixels MEAN, stated by the emitter. Kind and ImageFormat say how the
 * FILE sink encodes a record; this says what the values are, so a sink that re-encodes (a ROS
 * sink choosing a sensor_msgs encoding) maps by tag and never guesses from the channel name —
 * an HdrImage may be thermal °C, a depth in centimetres, a flow in pixels or a unitless debug
 * field, an LdrImage may be colour, a grey value in RGB or a 16-bit value packed into R+G.
 * A sink that has no mapping for a tag refuses the record; it does not publish it as something
 * else (a tag is added here only where an existing one would be WRONG for the pixels: RS ADR-0040
 * decision 2). Tests: RealisticSensors.Sink.RecordsFrom*.
 */
enum class ESensorPixelEncoding : uint8
{
    None,               // not an image (Text / Binary)
    // ---- LdrImage (TArray<FColor>, BGRA8) -------------------------------------------------
    Bgra8Color,         // scene colour; A is renderer coverage, not signal (the file sink writes it opaque)
    Bgra8FalseColor,    // a visualisation palette (colorized thermal, colorized segmentation); A = 255
    Gray8,              // one 8-bit value replicated in R = G = B (a field normalised to its display range)
    Norm16RG,           // one 16-bit value: R = high byte, G = low byte, B = 0. The 16 bits are a field
                        // NORMALISED to a span, and the record does not carry the span: 0 and 65535 are
                        // the ends of a range, through a mapping, that only the sensor's sensor_config
                        // states — depth: depth_config min_depth / max_depth (cm) and scale_mode (Linear,
                        // Logarithmic or Inverse); thermal: the display window, thermal_config
                        // min_display_temp_c / max_display_temp_c, or one resolved per frame in the
                        // AGC display mode (NaN is written 0).
                        // A sink cannot turn the value back into centimetres or degrees from the record
                        // alone; one that needs the quantity takes the float record of the same frame.
                        // TODO(scope): carry the span and the mapping on the record (two floats and a
                        // mode), so a 16-bit record is usable without its sensor's config.
    SegClassId,         // the resolved class id replicated in R = G = B
    SegInstanceId,      // R = class id, G = instance id high byte, B = instance id low byte
    // ---- HdrImage (TArray<FLinearColor>, RGBA32F) -----------------------------------------
    FloatCelsius,       // one float in R (G, B copies), degrees Celsius; NaN = no data
    FloatScalar,        // one float in R (G, B copies), another unit (emissivity, a material id, ...)
    FloatDepthCm,       // one float in R (G, B copies): the engine's SceneDepth in centimetres (Unreal units) —
                        // the distance along the camera's view axis, not the range along the pixel's ray.
                        // NOT float32 precision: the depth comes out of the alpha of an RGBA16f render
                        // target, so every value is a HALF float held in a float — steps of 2 cm from
                        // 20.48 m, 4 cm from 40.96 m, 8 cm from 81.92 m, 16 cm from 163.84 m, 32 cm from
                        // 327.68 m. THE TEST A SINK USES for "nothing there" (sky, or anything beyond
                        // 655 m): value >= 65504.0, the largest finite half float — or not finite.
                        // What was MEASURED, once (2026-10-05, the six-sensor reference: S09_Outdoor,
                        // D3D12, the RGBA16f target): the 1729 sky pixels of 20336 read exactly
                        // 65504.0, no pixel was inf or NaN, the next value below was 5108. That is one
                        // format on one RHI and one map, not a property of the tag: another RHI or
                        // target format may saturate to inf instead, which the test above also takes.
    FloatFlowPx,        // optical flow, two floats: R = dx, G = dy in pixels of this image, (pixel now) -
                        // (pixel in the previous frame), +x right, +y down (the sensor's flow_convention);
                        // B = 0; NaN = no data
    FloatRgba           // linear RGBA colour
};

/** Encoding describes pixels of Kind (None goes with Text / Binary, never with an image).
 *  @param Encoding  The record's pixel encoding.
 *  @param Kind      The record's kind.
 *  @return true for an LdrImage tag with LdrImage, an HdrImage tag with HdrImage, and None with
 *          Text, Binary or Rows; false otherwise. */
REALISTICSENSORS_API bool IsPixelEncodingOfKind(ESensorPixelEncoding Encoding, ESensorRecordKind Kind);

/**
 * What a Text / Binary record's bytes ARE, stated by the emitter: the data-side twin of
 * ESensorPixelEncoding. A sensor's per-frame data files — a point cloud, a label file, a flow
 * field, an event batch — are records of kind Text or Binary; the file sink writes the bytes as
 * they are, and a sink that wants to publish them knows the format from this tag and never from
 * a file name. Each value DEFINES its bytes (all little-endian) or names the encoder that does.
 * A sink with no mapping for a tag refuses the record (RS ADR-0040 decisions 3 and 6).
 * Tests: RealisticSensors.Sink.RecordsFromLiDARFrame, .RecordsFromFlowFrame, .RecordsFromDVSFrame.
 */
enum class ESensorDataEncoding : uint8
{
    None,                       // an image (see ESensorPixelEncoding), or text / bytes the emitter does not
                                // tag: the JSON of frame metadata, sensor_config and the other sidecars
    // ---- LiDAR: one frame's returns, in ray order (ULiDARSensor) ---------------------------
    LidarPointsKittiBin,        // Binary. Per point four float32: x, y, z in METRES in the sensor's frame,
                                // right-handed (x forward, y left, z up — KITTI; Unreal's y negated), then
                                // intensity 0..1. No header; a frame with no return is zero bytes.
                                // ULiDARSensor::EncodeKittiBin.
    LidarLabelsSemanticKitti,   // Binary. Per point of the same frame's points, in the same order, one
                                // uint32: low 16 bits = class id, high 16 bits = the session's instance id
                                // (saturated at 65535). No header; zero points = zero bytes.
    LidarPointsCsv,             // Text, lines ended by "\n". The line "x,y,z,nx,ny,nz,intensity,
                                // incidence_angle,class_id,instance_id,channel_id,r,g,b,a", then one line
                                // per point: x, y, z in METRES in the KITTI frame above, 6 decimals; then,
                                // 4 decimals each: the surface normal nx, ny, nz — a unit vector along the
                                // WORLD's axes with y negated (NOT rotated into the sensor's frame, unlike
                                // the position), intensity 0..1, and incidence_angle, the angle between the
                                // beam and the normal in RADIANS, [0, pi/2] (0 = head-on); then whole
                                // numbers: class id, the session's instance id (unsigned, not saturated),
                                // the laser channel, and the point's colour r, g, b, a 0..255. A frame with
                                // no return is the header line alone. ULiDARSensor::ExportPointCloudCSV.
    // ---- optical flow (UOpticalFlowSensor) -------------------------------------------------
    FlowMiddleburyFlo,          // Binary. Middlebury .flo: float32 202021.25 ("PIEH"), int32 width, int32
                                // height, then width x height pairs of float32 (dx, dy), row-major, top row
                                // first: pixels, (pixel now) - (pixel in the previous frame), +x right,
                                // +y down. UOpticalFlowSensor::EncodeFlo.
    // ---- DVS: the events of one frame's window (UDVSSensor) --------------------------------
    DvsEventsCsv,               // Text. The line "x,y,t,p", then one line per event in the generator's
                                // order (grouped by pixel): pixel x, y; t = world time in nanoseconds;
                                // p = polarity (FDVSEvent::Polarity: 1 brighter, 0 darker).
    DvsEventsDvs2,              // Binary. "DVS2", then int64 frame, int64 window start ns, int64 window end
                                // ns, int32 width, int32 height, int32 event count (40 bytes), then per
                                // event 13 bytes: uint16 x, uint16 y, int64 t ns, uint8 polarity.
                                // UDVSSensor::EncodeEventsToDvs2; README_DVS.md "DVS2 binary layout".
    DvsEventsEvt2               // Binary. Prophesee EVT 2.0 words and nothing else (no file header):
                                // little-endian uint32, the type in the top 4 bits. Events are sorted by
                                // time (stable) and each is ONE word: type 0x1 = brighter / 0x0 = darker,
                                // bits 27..22 = the low 6 bits of its time, bits 21..11 = x, bits 10..0 = y
                                // (x, y above 2047 are masked). Time is MICROSECONDS (world nanoseconds
                                // floor-divided by 1000); its upper 28 bits are a word of type 0x8
                                // (TIME_HIGH, bits 27..0) written before the first event and again before
                                // any event whose upper bits differ from the last one written.
                                // Ref: docs.prophesee.ai, "EVT 2.0 Format"; DVSEvt2::Encode
                                // (DVSEvt2Encoder.h) is the writer, pinned by golden vectors.
};

/** Encoding describes bytes of Kind (None goes with every kind; a tag with Text or with Binary).
 *  @param Encoding  The record's data encoding.
 *  @param Kind      The record's kind.
 *  @return true for None with any kind, LidarPointsCsv and DvsEventsCsv with Text, and every other
 *          tag with Binary; false otherwise. */
REALISTICSENSORS_API bool IsDataEncodingOfKind(ESensorDataEncoding Encoding, ESensorRecordKind Kind);

/**
 * WHICH table a Rows record adds to. A table is not a file per frame: it grows by a row (or a
 * few) per capture for as long as its emitter keeps it open — the IMU's samples, the DVS's
 * per-frame diagnostic. The tag says what a row IS, so a sink that publishes rows maps the table
 * by tag (an IMU sample to an IMU message) and never by a file name (RS ADR-0040 decision 4).
 */
enum class ESensorRowTable : uint8
{
    None,           // not a Rows record
    ImuSamples,     // UIMUSensor: one row per capture. capture_start_ns, capture_end_ns (the finite-difference
                    // window, world time ns), accel_x/y/z (m/s^2), gyro_x/y/z (rad/s) in the sensor's body
                    // frame, hold (1 = a second sample at the same world time: the previous reading repeated)
    DvsDiagnostic   // UDVSSensor (Config.bEnableDiagnosticLog): one row per frame after the first. frame,
                    // n_pixels, mean / std / min / max of the per-pixel log-luminance change since the
                    // previous frame, and the positive and negative thresholds
};

enum class ESensorRowValueType : uint8
{
    Integer,    // an int64
    Float       // a double
};

/** One column of a table: its name, the type of its values, and how a value is spelled as TEXT. */
struct REALISTICSENSORS_API FSensorRowColumn
{
    /** The column's name (ASCII): a CSV file's header names it. */
    FString Name;
    ESensorRowValueType Type = ESensorRowValueType::Float;
    /** Float columns, a hint for a sink that writes TEXT (as ImageFormat is one for an image):
     *  digits after the decimal point ("%.6f"). A sink that publishes values has the double. */
    int32 Decimals = 6;

    /** An Integer column.
     *  @param InName  The column's name.
     *  @return The column, with Decimals 0. */
    static FSensorRowColumn Integer(const TCHAR* InName) { return { InName, ESensorRowValueType::Integer, 0 }; }
    /** A Float column.
     *  @param InName      The column's name.
     *  @param InDecimals  Digits after the decimal point when written as text; not checked.
     *  @return The column. */
    static FSensorRowColumn Float(const TCHAR* InName, int32 InDecimals) { return { InName, ESensorRowValueType::Float, InDecimals }; }
};

/**
 * One cell: an int64 or a double, and which of the two it is. The type is the VALUE's own, set
 * by how it was made, so a row can be checked against its columns (FSensorRows::AddRow): an
 * integer handed to a Float column would otherwise go out as 0.000000 to every sink, silently.
 */
struct REALISTICSENSORS_API FSensorRowValue
{
    ESensorRowValueType Type = ESensorRowValueType::Integer;
    int64 Integer = 0;   // when Type is Integer
    double Float = 0.0;  // when Type is Float

    FSensorRowValue() = default;
    FSensorRowValue(int64 InInteger) : Type(ESensorRowValueType::Integer), Integer(InInteger) {}
    FSensorRowValue(int32 InInteger) : Type(ESensorRowValueType::Integer), Integer(InInteger) {}
    FSensorRowValue(double InFloat) : Type(ESensorRowValueType::Float), Float(InFloat) {}
    FSensorRowValue(float InFloat) : Type(ESensorRowValueType::Float), Float(InFloat) {}
};

/**
 * The contents of a Rows record: the table's columns and zero or more rows of values, row-major
 * (Values.Num() == NumRows() * Columns.Num()). Every record of a table carries the same columns.
 * No rows is legal: the record then only opens the table (a file sink writes its header) or
 * closes it (FSensorOutputRecord::bClosesTable).
 */
struct REALISTICSENSORS_API FSensorRows
{
    TArray<FSensorRowColumn> Columns;
    TArray<FSensorRowValue> Values;

    /** How many whole rows Values holds.
     *  @return Values.Num() / Columns.Num(), rounded down; 0 with no columns. */
    int32 NumRows() const { return Columns.Num() > 0 ? Values.Num() / Columns.Num() : 0; }
    /** Append one row: one value per column, in column order, each of its column's type. A row
     *  with another count of values, or with a value of another type than its column's (an
     *  integer for a Float column, a double for an Integer one), is REFUSED: an Error naming the
     *  column, nothing appended, false. Test: RealisticSensors.Sink.RowsAsCsvText.
     *  @param Row  The row's values, in column order.
     *  @return true when the row was appended; false when it was refused. */
    bool AddRow(std::initializer_list<FSensorRowValue> Row);

    /** The column names joined by commas: a CSV file's header line, without the newline.
     *  @return The line; the names are not quoted or escaped. Empty with no columns. */
    FString HeaderLine() const;
    /** Row Index as CSV text, without the newline: integers as "%lld", floats as "%.<Decimals>f".
     *  THE spelling of a row as text: the file sink writes it, and a test can hold it.
     *  @param Index  The row, 0..NumRows()-1; outside that range is a programming error (check).
     *  @return The row's values joined by commas. */
    FString RowLine(int32 Index) const;
};

/**
 * What a sink that keeps a table as a FILE did with the rows of one table since its emitter
 * opened it (the first Rows record after none, or after a closing one): a file-mode notion, like
 * a frame's output_files. The emitter reads it from the Emit result to state its own account
 * (the IMU's session_stats rows_written / rows_dropped).
 */
struct REALISTICSENSORS_API FSensorTableAccount
{
    /** Rows that are in the file. */
    int64 RowsWritten = 0;
    /** Rows lost: the file could not be written and the buffer was full (FSensorTableFileHints::MaxBufferedRows). */
    int64 RowsDropped = 0;
    /** Rows accepted and not written yet (buffered, or kept after a failed write). */
    int64 RowsPending = 0;
};

/** How a table's FILE is kept: hints for a sink that writes one (the file sink), set by the
 *  emitter per record — its properties of the moment. Other sinks ignore them. */
struct REALISTICSENSORS_API FSensorTableFileHints
{
    /** Write the buffered rows out every N records; 0 = only at a synchronous record
     *  (FSensorOutputRecord::bSynchronous) or when the table closes. */
    int32 FlushEveryRecords = 1;
    /** While the file cannot be written, keep at most this many rows and drop the oldest beyond
     *  it (counted: FSensorTableAccount::RowsDropped). 0 = no cap. */
    int32 MaxBufferedRows = 0;
};

/**
 * The bytes of one record: built once, never mutated, shared by every sink it fans out to.
 * Build it with one of the Make* functions, moving the source array in.
 */
class REALISTICSENSORS_API FSensorPayload
{
public:
    using FRef = TSharedRef<const FSensorPayload, ESPMode::ThreadSafe>;

    /** An LdrImage payload.
     *  @param Pixels  The pixels, moved in (BGRA8, row-major); the size is not checked.
     *  @return The payload. */
    static FRef MakeLdr(TArray<FColor>&& Pixels);
    /** An HdrImage payload.
     *  @param Pixels  The pixels, moved in (RGBA32F, row-major); the size is not checked.
     *  @return The payload. */
    static FRef MakeHdr(TArray<FLinearColor>&& Pixels);
    /** A Text payload.
     *  @param Text  The text, moved in.
     *  @return The payload. */
    static FRef MakeText(FString&& Text);
    /** A Binary payload.
     *  @param Bytes  The bytes, moved in.
     *  @return The payload. */
    static FRef MakeBinary(TArray<uint8>&& Bytes);
    /** A Rows payload.
     *  @param Rows  The rows, moved in. At least one column and a whole number of rows of values,
     *               or a programming error (checkf).
     *  @return The payload. */
    static FRef MakeRows(FSensorRows&& Rows);

    /**
     * A payload whose contents are produced LATER, exactly once: Produce runs on whichever
     * thread first reads them (GetBinary / GetText / Num) — any other reader waits for it — and
     * the result is kept and never changes. For a format too heavy to encode on the game thread
     * (the DVS's event files): the emitter hands over the inputs, the file sink's queued write
     * is the first reader, so the encode runs on the export pool, and a second sink reads the
     * same bytes. Produce must be safe to run on any thread and is released once it has run.
     * Tests: RealisticSensors.Sink.DeferredPayloadIsProducedOnceByItsFirstReader,
     * RealisticSensors.Sink.RecordsFromDVSFrame.
     *
     * @param Produce  Makes the bytes; must not be empty (check).
     * @return The payload, of kind Binary.
     */
    static FRef MakeDeferredBinary(TUniqueFunction<TArray<uint8>()>&& Produce);
    /** The Text twin of MakeDeferredBinary.
     *  @param Produce  Makes the text; must not be empty (check).
     *  @return The payload, of kind Text. */
    static FRef MakeDeferredText(TUniqueFunction<FString()>&& Produce);

    /** What the payload holds.
     *  @return Its kind, fixed when it was made. */
    ESensorRecordKind GetKind() const { return Kind; }
    /** Made by MakeDeferred*: reading the contents may run the producer on the calling thread.
     *  Code on the game thread that only routes a record (a writer queueing it) must not read them.
     *  @return true for a payload made by MakeDeferredBinary or MakeDeferredText. */
    bool IsDeferred() const { return bDeferred; }

    /** The typed contents. Asking for a kind the payload does not hold is a programming error (check).
     *  @return The pixels of an LdrImage payload. */
    const TArray<FColor>& GetLdr() const;
    /** As GetLdr.
     *  @return The pixels of an HdrImage payload. */
    const TArray<FLinearColor>& GetHdr() const;
    /** As GetLdr; a deferred payload's text is produced first, on this thread, if no reader has yet.
     *  @return The text of a Text payload. */
    const FString& GetText() const;
    /** As GetText.
     *  @return The bytes of a Binary payload. */
    const TArray<uint8>& GetBinary() const;
    /** As GetLdr.
     *  @return The rows of a Rows payload. */
    const FSensorRows& GetRows() const;

    /** Element count of an image / char count of text / byte count of binary / row count of rows.
     *  @return That count (text: its TCHAR count, FString::Len). Runs a deferred payload's
     *          producer if no reader has yet. */
    int64 Num() const;

    // Public for MakeShared only; use the Make* functions.
    explicit FSensorPayload(TArray<FColor>&& Pixels);
    explicit FSensorPayload(TArray<FLinearColor>&& Pixels);
    explicit FSensorPayload(FString&& Text);
    explicit FSensorPayload(TArray<uint8>&& Bytes);
    explicit FSensorPayload(FSensorRows&& Rows);
    explicit FSensorPayload(TUniqueFunction<TArray<uint8>()>&& ProduceBytes);
    explicit FSensorPayload(TUniqueFunction<FString()>&& ProduceText);

    /** Gives an LdrImage's, HdrImage's or Binary's array (a deferred one's produced bytes) back to the plugin's
     *  recycler of whole-picture arrays, which keeps it only when a frame takes arrays of its type and size again.
     *  Runs once, when the last reference goes, on that reference's thread (a sink's export thread, the game
     *  thread): nothing can read the payload after it. Text and Rows give nothing. */
    ~FSensorPayload();

private:
    /** A deferred payload's contents, produced on first use (a no-op for every other payload). */
    void Resolve() const;

    ESensorRecordKind Kind;
    const bool bDeferred = false;
    // mutable: a deferred payload fills Data once, behind ProduceLock; every reader sees it
    // only after bProduced is set, and it never changes again.
    mutable TVariant<TArray<FColor>, TArray<FLinearColor>, FString, TArray<uint8>, FSensorRows> Data;
    mutable TUniqueFunction<TArray<uint8>()> ProduceBytes;
    mutable TUniqueFunction<FString()> ProduceText;
    mutable FCriticalSection ProduceLock;
    mutable std::atomic<bool> bProduced{true};
};

using FSensorPayloadRef = FSensorPayload::FRef;

/**
 * One output of a sensor (or of a recording session), described by what it IS.
 *
 * A record never carries a file path. It carries what a file sink needs to reproduce the
 * session tree exactly (ExportBasePath + Channel/FileStem + Extension + FrameNumber) and
 * what any other sink needs to publish it (identity, frame, capture time, kind, dimensions).
 * Build records with the FSensorOutput::Make* functions, which fill identity and capture time
 * from the sensor and the frame's timing so no call site can stamp a channel differently.
 */
struct REALISTICSENSORS_API FSensorOutputRecord
{
    // ---- identity ----------------------------------------------------------------------
    /** Owning actor's export name (its RS_Name tag, else its full FName; RS ADR-0024 amendment
     *  2026-09-25: the same in editor and cooked builds) — its folder in the file tree. For a sensor a
     *  running session holds, the name the session admitted it under, read ONCE for its folder and
     *  kept for every record of the session whatever its host's tags say meanwhile
     *  (FSensorCaptureDriver::FindHostName); for a sensor no session holds (Manual, or between
     *  sessions), read per record (FRsNameRegistry::NameForWriting). "Unknown" for a sensor with no
     *  host. Empty for session-level records. */
    FString HostName;
    /** Sensor, clean (ISensorInterface::GetSensorName). Empty for session-level records. */
    FString SensorName;
    /** The sensor's export folder (ISensorInterface::GetExportBasePath), or the session root
     *  for session-level records (FrameCosts, TrackedActors). The file sink writes under it. */
    FString ExportBasePath;
    /** The running session that holds the emitting sensor when the record is made
     *  (FSensorSinkSession::SessionKey of the session its capture driver runs); 0 when nothing
     *  drives the sensor or its driver has no session running, and for session-level records. */
    uint64 SessionKey = 0;

    // ---- frame -------------------------------------------------------------------------
    /** Capture frame number; INDEX_NONE for a sidecar (sensor_config.json, instance_map.json). */
    int64 FrameNumber = INDEX_NONE;
    /** Start of the interval the record's data describes: FSensorTimingInfo::CaptureStartNs
     *  (world time, ns; ADR-0034). == CaptureEndNs for every instant sensor; the previous
     *  sample for a DVS / IMU window. 0 for a sidecar. */
    int64 CaptureStartNs = 0;
    /** End of that interval: FSensorTimingInfo::CaptureEndNs — the frame's render instant, the
     *  same on EVERY record of the frame. THE join key and a sink's stamp
     *  (ADR-0034). 0 for a sidecar. */
    int64 CaptureEndNs = 0;

    // ---- naming ------------------------------------------------------------------------
    /** Per-frame record: the channel (the method / subfolder name — "raw", "rgb",
     *  "metadata", "FrameCosts"). Empty for a sidecar. */
    FString Channel;
    /** Sidecar: the file name without extension ("sensor_config"). Empty for a per-frame
     *  record, whose name is its zero-padded frame number. */
    FString FileStem;
    /** File extension without the dot ("png", "exr", "json"). */
    FString Extension;

    // ---- content -----------------------------------------------------------------------
    /** Image dimensions in pixels (0 for Text / Binary). */
    int32 Width = 0;
    int32 Height = 0;
    /** LdrImage encoding hint for the file sink (PNG / JPG / BMP / EXR). */
    EImageExportFormat ImageFormat = EImageExportFormat::PNG;
    /** JPG quality 1-100; ignored otherwise. */
    int32 Quality = 90;
    /** What the pixels mean (an image record's emitter must say; None for Text / Binary). */
    ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
    /** What a data file's bytes are (a per-frame Text / Binary record that is a sensor's data;
     *  None for an image and for JSON metadata / sidecars). */
    ESensorDataEncoding DataEncoding = ESensorDataEncoding::None;
    /** A Binary record with NO bytes is still data and is written as an empty file: the emitter
     *  says so (a LiDAR frame with no return — its metadata lists the file). Otherwise the file
     *  sink refuses an empty payload as a failed encode. */
    bool bAllowEmpty = false;
    /** A Rows record: which table its rows belong to (None for every other kind). In file terms
     *  the table is "<ExportBasePath>/<FileStem>.<Extension>" — a Rows record is named like a
     *  sidecar (FileStem, no Channel) and may carry the frame and capture time of its rows. */
    ESensorRowTable Table = ESensorRowTable::None;
    /** A Rows record: how a sink that writes the table's file keeps it (buffering, the cap). */
    FSensorTableFileHints TableFile;
    /** A Rows record: the emitter has no more rows for this table, for now — its session ended,
     *  it is shutting down, or it is about to write the table elsewhere. A sink that buffers
     *  writes out what it holds; the next Rows record of the table opens it again. The record
     *  may carry last rows, or none. */
    bool bClosesTable = false;
    /** The camera that took an image record, as it was when the frame was CAPTURED: set on every
     *  image a camera sensor (UCameraSensorBase) captured and emits — its raster is the record's
     *  Width x Height — and unset on everything else (Text / Binary, an image that is not one
     *  camera's view, an image emitted with a timing no capture stamped). The file sink does not
     *  read it. */
    TOptional<FSensorCameraIntrinsics> CameraIntrinsics;
    /**
     * The emitter needs this record DELIVERED before Emit returns: the file sink has written it
     * when Consume returns — after every queued write to the same file, so on the calling
     * thread when that file has none pending, else on the file's drainer thread while the
     * caller waits — and reports the outcome in the Emit result. Used for files rewritten in
     * place whose owners retry a failed write (instance_map.json, sensor_config.json,
     * FrameCosts). Other sinks may treat it as a hint.
     * A Rows record: the file sink attempts to write the table's buffered rows, these included,
     * before Consume returns (a row of a synchronous capture). A write that fails keeps the
     * rows and retries later: the record is still accepted, and the Emit result's table account
     * says what is in the file.
     */
    bool bSynchronous = false;

    /** The bytes. Shared, immutable; set by the FSensorOutput::Make* builders. */
    TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> Payload;

    /** Whether the record is of a frame.
     *  @return true unless FrameNumber is INDEX_NONE (a sidecar, or a Rows record made with no
     *          timing). */
    bool HasFrame() const { return FrameNumber != INDEX_NONE; }
    /** What the record's payload holds.
     *  @return The payload's kind; a record with no payload is a programming error (check). */
    ESensorRecordKind GetKind() const;

    /**
     * The record's file name relative to ExportBasePath, as the file sink writes it:
     * "<Channel>/<NNNNNN>.<Extension>" for a per-frame record, "<FileStem>.<Extension>" for a
     * sidecar. What a frame's metadata lists under output_files — a FILE-mode notion only
     * (the output-file manifest has no analogue in other sinks).
     *
     * @return That name: "<FileStem>.<Extension>" also for a Rows record (Table not None) of a
     *         frame. For a per-frame record NNNNNN is the frame number zero-padded to at least 6
     *         digits (FSensorExportUtils::FormatFrameNumber), and every leading '/' or '\' is
     *         stripped.
     */
    FString GetRelativeFilePath() const;
};

/**
 * A recording session, as a sink sees it.
 *
 * NOTE: sinks are PROCESS-WIDE (one instance per registered name, shared by every list that
 * names it), and session notifications are not guaranteed to be balanced or to enclose every
 * record: two worlds or a world and a controller can have sessions open at once; Manual
 * sensors emit with no session at all; a sidecar retry (instance_map.json) can emit after its
 * session ended. A stateful sink keys its state by SessionKey — NOT by OutputRoot, which two
 * sessions can share — and tolerates a record outside any session, a Started without an Ended
 * and an Ended it never saw start.
 */
struct REALISTICSENSORS_API FSensorSinkSession
{
    /** The session's output root (the resolved session folder). */
    FString OutputRoot;
    /** The session's id (USensorWorldSubsystem's FRecordingSession::SessionId); empty for a
     *  controller capture, which has none. */
    FString SessionId;
    /** THIS session, unique in the process (a number its capture driver draws when it begins
     *  one): what a sensor's records of the session carry as FSensorOutputRecord::SessionKey, and
     *  what a sink keys per-session state on. Two sessions may share an OutputRoot — two
     *  controllers do by default — and are still two sessions. 0: the notifier gave none. */
    uint64 SessionKey = 0;
    /** Who runs the session: its capture driver, the same number for every session that driver
     *  runs. A new session of the SAME owner in the same folder replaces the earlier one there;
     *  another owner's session in that folder is beside it. 0: not given. */
    uint64 OwnerKey = 0;
};

/**
 * A consumer of sensor output. Implementations register a factory with
 * FSensorSinkRegistry under a name; sink LISTS refer to them by that name.
 */
class REALISTICSENSORS_API ISensorSink
{
public:
    virtual ~ISensorSink() = default;

    /** The name this sink is registered under.
     *  @return That name. */
    virtual FName GetSinkName() const = 0;

    /** A recording session that lists this sink opened / closed. Optional.
     *  @param Session  The session that opened. */
    virtual void OnSessionStarted(const FSensorSinkSession& Session) {}
    /** The closing half of OnSessionStarted. Optional.
     *  @param Session  The session that closed. */
    virtual void OnSessionEnded(const FSensorSinkSession& Session) {}

    /**
     * What a sensor's data through this sink must say about the sink's own choices, recorded in every
     * sensor_config.json under sinks.<name> (e.g. the ros sink's topic profile and /clock mode). Optional;
     * an empty object says the sink has nothing to add. Game thread.
     *
     * @param Out  The object to add the sink's fields to; the default adds none.
     */
    virtual void DescribeSession(FJsonObject& Out) const {}

    /**
     * The address this sink gives a sensor's records when it addresses them by the sensor's
     * EXPORT NAME — (HostName, SensorName), the record's identity — rather than by their path:
     * what the sink derives from the pair, in its own spelling (the ros sink: its topic prefix,
     * each name through its token sanitiser, so two names it spells alike are one address).
     * Two sensors with one address are ONE destination in this sink, so a capture driver refuses
     * the second while a running session in the world holds it — its own session or another
     * driver's (FSensorExportClaims).
     * Empty: the sink addresses records by path alone (the file sink: ExportBasePath, which the
     * drivers claim as a folder whatever the sinks are). The default answers
     * "<HostName>/<SensorName>": a sink that does not say is assumed to be name-addressed.
     * Compared with case. Game thread.
     * Tests: RealisticSensors.Controller.ExportName.*.
     *
     * @param HostName    The record's host name.
     * @param SensorName  The record's sensor name.
     * @return The address; empty for a sink that addresses by path. The default joins the two with
     *         FString's operator/.
     */
    virtual FString GetExportNameAddress(const FString& HostName, const FString& SensorName) const;

    /**
     * Take one record. Called on the game thread. Returns true when the record was accepted
     * (queued, written or published) and false when it was dropped or failed — the emitter
     * reads that to keep its file manifest honest and to retry synchronous writes.
     *
     * @param Record  The record.
     * @return true when accepted; false when dropped or failed.
     */
    virtual bool Consume(const FSensorOutputRecord& Record) = 0;

    /**
     * Asked right after Consume of a Rows record: what this sink did with the rows of that
     * record's table since the emitter opened it. Only a sink that keeps the table as a file
     * answers (the file sink); the default says "no account". Game thread.
     *
     * @param RowsRecord  The Rows record just consumed.
     * @param OutAccount  Receives the account when true is returned; the default leaves it as it was.
     * @return true when the sink has an account of the table; false (the default) when not.
     */
    virtual bool GetTableAccount(const FSensorOutputRecord& RowsRecord, FSensorTableAccount& OutAccount) const { return false; }
};

using FSensorSinkRef = TSharedRef<ISensorSink, ESPMode::ThreadSafe>;
using FSensorSinkPtr = TSharedPtr<ISensorSink, ESPMode::ThreadSafe>;

/**
 * Process-wide, string-named sink factories. RealisticSensors registers "files" at module
 * startup; any other module registers its sinks at ITS startup. The instance is
 * created on first use and shared by every list that names it.
 *
 * NOTE: shared means shared across worlds, controllers and Manual sensors — see
 * FSensorSinkSession for what that implies for a sink that keeps session state.
 */
class REALISTICSENSORS_API FSensorSinkRegistry
{
public:
    using FFactory = TFunction<FSensorSinkRef()>;

    /** The process-wide registry.
     *  @return The one instance, made on first use. */
    static FSensorSinkRegistry& Get();

    /** Register a factory. False (Error logged) when the name is already taken.
     *  @param Name     The sink's name; an FName, so compared ignoring case ("Files" is "files").
     *  @param Factory  Makes the sink, called by the first Find; not checked here.
     *  @return true when registered; false when the name was taken (nothing changes). */
    bool Register(FName Name, FFactory Factory);

    /** Remove a factory and drop its instance (a module shutting down).
     *  @param Name  The sink's name, compared ignoring case; an unknown one does nothing. Whoever
     *               still holds the instance from Find keeps it alive. */
    void Unregister(FName Name);

    /** Whether a factory is registered under Name.
     *  @param Name  The sink's name, compared ignoring case.
     *  @return true when one is. */
    bool IsRegistered(FName Name) const;

    /** The sink registered under Name, created on first use; null when none is registered.
     *  @param Name  The sink's name, compared ignoring case.
     *  @return The shared instance (the factory runs, under the registry's lock, on the first
     *          call); null when no factory is registered under Name. */
    FSensorSinkPtr Find(FName Name);

private:
    struct FEntry
    {
        FFactory Factory;
        FSensorSinkPtr Instance;
    };

    mutable FCriticalSection Lock;
    TMap<FName, FEntry> Entries;
};
