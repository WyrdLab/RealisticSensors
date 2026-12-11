#include "Control/ThermalCommands.h"

#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName — ADR-0024's one spelling

#include "Components/DirectionalLightComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"

namespace
{
    /** First actor in the world carrying a UDirectionalLightComponent.
     *  NOTE: the search is by COMPONENT, not by ADirectionalLight class. The stage maps'
     *  sun is a Blueprint actor (BP_ThermalSun_C) whose light is a component, so a
     *  class-based search finds NOTHING there — verified 2026-09-08 on S07, where
     *  `find_actors(class_name_contains="DirectionalLight")` returns []. ADirectionalLight
     *  is a strict subset of what this finds. */
    AActor* FindFirstDirectionalLightActor(UWorld& World)
    {
        for (TActorIterator<AActor> It(&World); It; ++It)
        {
            if (It->FindComponentByClass<UDirectionalLightComponent>()) { return *It; }
        }
        return nullptr;
    }
}

namespace RsThermalCommands
{
    bool SetTimeOfDay(UThermalWorldSubsystem& Subsys, const TCHAR* Writer, float Hours,
                      TOptional<float> RateHoursPerSec, FString& OutRefusal)
    {
        // Asked BEFORE either write: the rate must not land when the hour is refused.
        if (Subsys.RefuseClockWriteIfOwned(Writer, &OutRefusal)) { return false; }

        // Through the setter, so the sun rig is re-aimed BEFORE this returns. Writing the field
        // and letting a Blueprint rig catch up on its next tick is the 2026-09-08 defect: the
        // next capture seeded levels at the stale sun.
        // A non-finite hour is refused by the setter (a Warning): refuse the whole write, so the rate
        // does not land either (testbed 2.1i). The RPC never gets here with one (its params check).
        if (!Subsys.SetTimeOfDayHours(Hours))
        {
            OutRefusal = FString::Printf(TEXT("%s refused: the hour %f is not finite; nothing was changed"), Writer, Hours);
            return false;
        }
        if (RateHoursPerSec.IsSet())
        {
            Subsys.SetTimeOfDayRate(RateHoursPerSec.GetValue());
        }
        return true;
    }

    bool SetTimeMultiplier(UThermalWorldSubsystem& Subsys, const TCHAR* Writer, float Multiplier, FString& OutRefusal)
    {
        if (Subsys.RefuseClockWriteIfOwned(Writer, &OutRefusal)) { return false; }
        Subsys.SetTimeOfDayRate(Multiplier / 3600.0f);
        return true;
    }

    FSunAimReport ReportSunAim(UWorld& World, const UThermalWorldSubsystem& Subsys)
    {
        FSunAimReport Report;
        const UThermalObjectComponent* Src = Subsys.FindDirectionalSource();
        Report.TimeOfDayHours  = Subsys.GetTimeOfDayHours();
        Report.Source          = Src ? Src->GetName() : FString();
        Report.TowardSun       = Src ? Src->GetEffectiveDirectionOrPosition().GetSafeNormal() : FVector::ZeroVector;
        Report.ElevationFactor = Subsys.GetSolarElevationFactor();

        for (TActorIterator<AActor> It(&World); It; ++It)
        {
            TArray<UDirectionalLightComponent*> Lights;
            It->GetComponents<UDirectionalLightComponent>(Lights);
            for (const UDirectionalLightComponent* L : Lights)
            {
                FSunAimLight& Line = Report.Lights.AddDefaulted_GetRef();
                Line.Light    = L->GetName();
                Line.Actor    = RS::Thermal::MakeActorKeyName(*It).ToString();
                Line.Rotation = L->GetComponentRotation();
            }
        }
        return Report;
    }

    FSunDriverAttachResult AttachSunDriver(UWorld& World, const UThermalWorldSubsystem& Subsys,
                                           TOptional<float> YawAtSolarNoon, TOptional<float> DegPerHour)
    {
        FSunDriverAttachResult Result;
        AActor* LightActor = FindFirstDirectionalLightActor(World);
        if (!LightActor) { return Result; }   // NoLight: nothing changed

        Result.LightActor = RS::Thermal::MakeActorKeyName(LightActor).ToString();
        Result.Before = ReportSunAim(World, Subsys);

        URsSunDriverComponent* Driver = LightActor->FindComponentByClass<URsSunDriverComponent>();
        if (Driver)
        {
            Result.Outcome = ESunDriverAttach::AlreadyPresent;
        }
        else
        {
            // RF_Transient: this is a RUNTIME A/B placement. Without it, running Attach from
            // the editor console would leave a saved instance component on the actor the next
            // time the map is saved — a map edit nobody asked for. Placing the real one is a map-authoring step.
            Driver = NewObject<URsSunDriverComponent>(LightActor, NAME_None, RF_Transient);
            if (YawAtSolarNoon.IsSet()) { Driver->YawAtSolarNoonDeg = YawAtSolarNoon.GetValue(); }
            if (DegPerHour.IsSet())     { Driver->AzimuthDegPerHour = DegPerHour.GetValue(); }
            LightActor->AddInstanceComponent(Driver);
            Driver->RegisterComponent();
            // AActor::HandleRegisterComponentWithWorld already calls BeginPlay (and so
            // BindToThermalClock) when the owner has begun play, which is the normal case
            // here. This call is the idempotent no-op that covers the case where it has not.
            Driver->BindToThermalClock();
            Result.Outcome = ESunDriverAttach::Added;
        }
        Result.YawAtSolarNoonDeg = Driver->YawAtSolarNoonDeg;
        Result.AzimuthDegPerHour = Driver->AzimuthDegPerHour;

        // Silence the Blueprint rig, and REMEMBER which actors we silenced: Detach must put
        // back exactly what Attach changed, never every '*ThermalSun*' actor in the map (one
        // may have had its tick off before we arrived, and re-enabling it is a scene edit).
        for (TActorIterator<AActor> It(&World); It; ++It)
        {
            // By FName or ADR-0024 name, never the editor label: the label half matched only in
            // an editor build, so a cooked run could silence a different set of actors.
            if (!It->GetName().Contains(TEXT("ThermalSun")) &&
                !RS::Thermal::MakeActorKeyName(*It).ToString().Contains(TEXT("ThermalSun"))) { continue; }
            if (!It->IsActorTickEnabled()) { continue; }   // already off — not ours to restore
            It->SetActorTickEnabled(false);
            Driver->SilencedActors.Add(*It);
            ++Result.SilencedActors;
        }

        Result.After = ReportSunAim(World, Subsys);
        return Result;
    }
}
