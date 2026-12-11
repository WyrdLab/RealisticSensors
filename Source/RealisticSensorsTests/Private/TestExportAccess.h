// The export queue's own tests submit a write to a path of their choice, BELOW the file sink:
// FSensorExportUtils' writers are private to FFileSink (no sensor writes a file — RS ADR-0040),
// and this is the automation fence that reaches them (its friend).
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorSink.h"

struct FRSFileWriterTestAccess
{
    /** Queue Text as the file Path, as the file sink queues a Text record. True when queued. */
    static bool QueueText(FString&& Text, const FString& Path)
    {
        return FSensorExportUtils::WriteString(FSensorPayload::MakeText(MoveTemp(Text)), Path, /*bSynchronous*/ false);
    }
};
