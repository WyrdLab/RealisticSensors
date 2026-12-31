#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"

#include "Engine/World.h"
#include "GameFramework/Actor.h"

UThermalObjectComponent::UThermalObjectComponent()
{
    // Phase A does not tick the component; the subsystem coordinates updates.
    PrimaryComponentTick.bCanEverTick = false;
    PrimaryComponentTick.bStartWithTickEnabled = false;

    // Reasonable defaults for a passive thermal mass (a brick / wall / cube).
    Temperature_C = 20.0f;
    HeatGenerationRate_W = 0.0f;
    bSkipDynamics = false;
    Shape = EThermalSourceShape::Point;
    ShapeExtent = 50.0f;
    SurfaceAreaOverride_m2 = 0.0f;
    Emissivity = 0.95f;
    Conductivity_W_per_mK = 0.5f;
    SolarAbsorptivity = 0.7f;
    DynamicsMode = EThermalDynamicsMode::Tier1Relaxation;
    ThermalInertia = EThermalInertia::Medium;
    ThermalTimeConstant_s = 0.0f;
    HeatCapacityMode = EThermalHeatCapacityMode::Volumetric;
    VolumetricHeatCapacity_J_per_m3K = 1.7e6f;  // concrete-like default
    HeatCapacity_J_per_K = 1000.0f;
    SurfaceMode = EThermalSurfaceMode::Instantaneous;
    SourceVisibility = 1.0f;
    OcclusionSamplePattern = { FVector::ZeroVector };
}

float UThermalObjectComponent::GetThermalTimeConstant_s() const
{
    if (ThermalTimeConstant_s > 0.0f)
    {
        return FMath::Max(ThermalTimeConstant_s, 0.1f);
    }
    switch (ThermalInertia)
    {
    case EThermalInertia::Fast:   return 120.0f;     // ~2 min
    case EThermalInertia::Slow:   return 14400.0f;   // ~4 h
    case EThermalInertia::Medium:
    default:                      return 1800.0f;    // ~30 min
    }
}

namespace
{
    // Owning actor's axis-aligned bounding box, returned as (full extents in
    // metres). Falls back to a 1 m cube if there's no owner. Used by the
    // Point / MeshBounds branches of the M3.10.6a geometry helpers.
    FVector ThermalOwnerAabbFullExtentM(const UThermalObjectComponent& Comp)
    {
        if (const AActor* Owner = Comp.GetOwner())
        {
            FVector Origin, Extent;  // Extent = half-extents, cm
            Owner->GetActorBounds(/*bOnlyCollidingComponents=*/false, Origin, Extent);
            return (Extent * 2.0f) * 0.01f;
        }
        return FVector(1.0f, 1.0f, 1.0f);
    }
}

float UThermalObjectComponent::EstimateVolume_m3() const
{
    switch (Shape)
    {
    case EThermalSourceShape::Sphere:
    {
        const float r = FMath::Max(ShapeExtent, 0.0f) * 0.01f;
        return FMath::Max((4.0f / 3.0f) * PI * r * r * r, 1e-4f);
    }
    case EThermalSourceShape::Box:
    {
        const float s = FMath::Max(2.0f * ShapeExtent, 0.0f) * 0.01f;  // cube side
        return FMath::Max(s * s * s, 1e-4f);
    }
    case EThermalSourceShape::Directional:
        return 1.0f;  // irrelevant — directional sources are bSkipDynamics

    case EThermalSourceShape::Point:
    case EThermalSourceShape::MeshBounds:
    default:
    {
        const FVector F = ThermalOwnerAabbFullExtentM(*this);
        // A typical mesh fills roughly half of its AABB. (Hollow shells / odd
        // interiors should use HeatCapacityMode::Direct instead of relying on
        // this guess.)
        return FMath::Max(F.X * F.Y * F.Z * 0.5f, 1e-4f);
    }
    }
}

float UThermalObjectComponent::GetTotalHeatCapacity_J_per_K() const
{
    if (HeatCapacityMode == EThermalHeatCapacityMode::Direct)
    {
        return FMath::Max(HeatCapacity_J_per_K, 1.0f);  // floor avoids divide-by-zero
    }
    return FMath::Max(VolumetricHeatCapacity_J_per_m3K * EstimateVolume_m3(), 1.0f);
}

float UThermalObjectComponent::GetSurfaceArea_m2() const
{
    if (SurfaceAreaOverride_m2 > 0.0f)
    {
        // The same 1e-4 m² floor as every shape below (testbed 2.1i): an override in (0, 1e-4) was
        // returned as set. Test: RealisticSensors.Thermal.SurfaceArea.OverrideFloor.
        return FMath::Max(SurfaceAreaOverride_m2, 1e-4f);
    }

    switch (Shape)
    {
    case EThermalSourceShape::Sphere:
    {
        const float r = FMath::Max(ShapeExtent, 0.0f) * 0.01f;
        return FMath::Max(4.0f * PI * r * r, 1e-4f);
    }
    case EThermalSourceShape::Box:
    {
        const float s = FMath::Max(2.0f * ShapeExtent, 0.0f) * 0.01f;  // cube side
        return FMath::Max(6.0f * s * s, 1e-4f);
    }
    case EThermalSourceShape::Directional:
        return 1.0f;  // irrelevant — directional sources are bSkipDynamics and never convect

    case EThermalSourceShape::Point:
    case EThermalSourceShape::MeshBounds:
    default:
    {
        const FVector F = ThermalOwnerAabbFullExtentM(*this);
        // Surface of the AABB: 2(w·l + w·h + l·h).
        const float Area = 2.0f * (F.X * F.Y + F.X * F.Z + F.Y * F.Z);
        return FMath::Max(Area, 1e-4f);
    }
    }
}

float UThermalObjectComponent::GetEffectiveRadius_m() const
{
    switch (Shape)
    {
    case EThermalSourceShape::Sphere:
    case EThermalSourceShape::Box:
        return FMath::Max(ShapeExtent, 0.0f) * 0.01f;  // conservative for Box (under-subtracts at corners)

    case EThermalSourceShape::Directional:
    case EThermalSourceShape::Point:
        return 0.0f;

    case EThermalSourceShape::MeshBounds:
    default:
    {
        const FVector F = ThermalOwnerAabbFullExtentM(*this);
        // Half of the thinnest dimension — conservative (never over-subtracts
        // and so never spuriously collapses the pair distance to the floor).
        return FMath::Max(0.5f * FMath::Min3(F.X, F.Y, F.Z), 0.0f);
    }
    }
}

FVector UThermalObjectComponent::GetEffectiveDirectionOrPosition() const
{
    if (Shape == EThermalSourceShape::Directional)
    {
        // Convention: the component's +X axis points along the SOURCE'S
        // OUTGOING rays. "Toward source from lit surface" is therefore -X.
        // For an UThermalObjectComponent attached to an ADirectionalLight,
        // this naturally inherits the light actor's rotation, and
        // GetForwardVector() returns the light direction; negated, we get
        // the unit vector from a lit surface toward the sun.
        return -GetForwardVector();
    }
    return GetComponentLocation();
}

void UThermalObjectComponent::PostLoad()
{
    Super::PostLoad();
    for (FThermalSlotOverride& Slot : SlotOverrides) { FillWaterHoldFromPreset(Slot.InlineThermal, Slot.ThermalPreset); }
}

void UThermalObjectComponent::OnRegister()
{
    Super::OnRegister();

    // Initialize the runtime bulk temperature from the authored value. The
    // ODE step in UThermalWorldSubsystem evolves CurrentT_bulk_C from here;
    // bSkipDynamics components stay at this value forever.
    CurrentT_bulk_C = Temperature_C;
    AbsorptionSlope_C = 0.0f;

    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            CachedSubsystem = Subsystem;
            Subsystem->RegisterThermalObject(this);
        }
    }
}

void UThermalObjectComponent::OnUnregister()
{
    if (UThermalWorldSubsystem* Subsystem = CachedSubsystem.Get())
    {
        Subsystem->UnregisterThermalObject(this);
    }
    CachedSubsystem = nullptr;

    Super::OnUnregister();
}
