// A component that writes its owner's name from its EndPlay (FRsNameRegistry::NameForWriting), where
// a sensor's final record writes its host's: the ledger tests' stand-in for a host's last records.
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Core/RsNameRegistry.h"
#include "TestEndPlayNameWriter.generated.h"

UCLASS()
class UTestEndPlayNameWriter : public UActorComponent
{
    GENERATED_BODY()

public:
    /** The write its EndPlay makes. */
    FRsNameWrite Write;

    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override
    {
        FRsNameRegistry::NameForWriting(GetOwner(), Write);
        Super::EndPlay(EndPlayReason);
    }
};
