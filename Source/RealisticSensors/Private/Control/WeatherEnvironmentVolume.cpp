#include "Control/WeatherEnvironmentVolume.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Components/ArrowComponent.h"
#include "Components/BrushComponent.h"
#include "Engine/World.h"
#include "Engine/WindDirectionalSource.h"
#include "Components/WindDirectionalSourceComponent.h"

AWeatherEnvironmentVolume::AWeatherEnvironmentVolume()
{
    // A pure data volume — no collision, mirrors APostProcessVolume.
    if (UBrushComponent* BrushComp = GetBrushComponent())
    {
        BrushComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        BrushComp->SetCanEverAffectNavigation(false);
    }
    // Distinct editor brush color from APostProcessVolume's green.
    bColored = true;
    BrushColor = FColor(120, 200, 255, 255); // light blue

#if WITH_EDITORONLY_DATA
    // Editor-only wind-direction gizmo — visible only when `bOverride_Wind` is true AND no
    // `WindActor` is linked (the UE actor case has its own scene gizmo via the actor's transform).
    // The arrow points along the volume's local +X by default; we rotate it to match the local
    // `WindVelocityLocal_m_per_s` direction in PostEditChangeProperty so the user sees "where the wind goes."
    WindArrow = CreateEditorOnlyDefaultSubobject<UArrowComponent>(TEXT("WindArrow"));
    if (WindArrow)
    {
        WindArrow->SetupAttachment(GetBrushComponent());
        WindArrow->ArrowColor    = FColor(120, 200, 255, 255);
        WindArrow->ArrowSize     = 1.5f;
        WindArrow->ArrowLength   = 100.0f; // cm in local space
        WindArrow->bIsScreenSizeScaled = false;
        WindArrow->bHiddenInGame = true;
        WindArrow->SetVisibility(false);   // off until the user enables bOverride_Wind
    }
#endif
}

FVector AWeatherEnvironmentVolume::GetResolvedWindWorld_m_per_s() const
{
    // UE-actor override wins (live, world-space) — Speed is dimensionless in UE's foliage path; the
    // user dials WindUnitScale so `Speed · UnitScale` reads in m/s for thermal purposes.
    if (const AWindDirectionalSource* Actor = WindActor.Get())
    {
        if (const UWindDirectionalSourceComponent* Comp = Actor->GetComponent())
        {
            const float Speed_m_per_s = Comp->Speed * FMath::Max(WindUnitScale, 0.0f);
            return Actor->GetActorForwardVector() * Speed_m_per_s;
        }
    }
    // Manual case — WindVelocityLocal_m_per_s is in the volume's local space. Transform to world (rotation +
    // scale; no translation — it's a vector, not a point). `TransformVectorNoScale` keeps the
    // direction & magnitude unaffected by the actor's scale (volume scaling shouldn't change wind).
    return GetActorTransform().TransformVectorNoScale(WindVelocityLocal_m_per_s);
}

#if WITH_EDITOR
void AWeatherEnvironmentVolume::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // Refresh the arrow gizmo whenever any wind-related field changes (or the user toggles the
    // override). Visible only when the user wants the manual-vector authoring path.
    if (UArrowComponent* Arrow = WindArrow)
    {
        const bool bShowArrow = bOverride_Wind && WindActor.IsNull();
        Arrow->SetVisibility(bShowArrow);
        if (bShowArrow)
        {
            // Point the arrow in the WindVelocityLocal_m_per_s direction (local space). Length encodes
            // magnitude (clamped so a 30 m/s gale isn't off-screen, and a 0.1 m/s zephyr isn't
            // invisible). The arrow stays in local space — rotating the volume rotates it too.
            const float Mag = WindVelocityLocal_m_per_s.Size();
            const FVector Dir = (Mag > KINDA_SMALL_NUMBER) ? (WindVelocityLocal_m_per_s / Mag) : FVector::ForwardVector;
            const FRotator Rot = Dir.Rotation();
            Arrow->SetRelativeRotation(Rot);
            Arrow->ArrowLength = FMath::Clamp(20.0f + Mag * 30.0f, 30.0f, 400.0f);  // ~30 cm at 0 m/s, ~320 cm at 10 m/s
            Arrow->MarkRenderStateDirty();
        }
    }
}
#endif

bool AWeatherEnvironmentVolume::ContainsPoint(const FVector& WorldPoint) const
{
    // AVolume::EncompassesPoint goes through brush *collision*, which the ctor disables (pure data
    // volume, like APostProcessVolume) — so it would always say "no". OBB test instead: take the
    // point into the brush's local space (dividing out the actor's rotation/scale), check it
    // against the brush's local-space bounds.
    const UBrushComponent* BrushComp = GetBrushComponent();
    if (!BrushComp) { return false; }
    const FVector LocalPoint = BrushComp->GetComponentTransform().InverseTransformPosition(WorldPoint);
    const FBox    LocalBox   = BrushComp->CalcBounds(FTransform::Identity).GetBox();
    return LocalBox.IsInsideOrOn(LocalPoint);
}

float AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(float DistOutside_cm, float BlendRadius_cm)
{
    // NaN-safe, to NO influence (testbed 2.1i): written `!(x > 0)`, a NaN radius is a hard edge, and a
    // NaN ramp value (a NaN distance) is 0. FMath::Clamp(NaN, 0, 1) is 1, so a NaN gave a bounded
    // volume full weight everywhere outside its brush. 0 is the weight a volume has outside its
    // brush by default (BlendRadius_cm 0): a value that cannot say how far the skirt reaches extends
    // the volume nowhere. Test: RealisticSensors.Thermal.WeatherVolume.NaNBlendIsNoInfluence.
    if (!(BlendRadius_cm > 0.0f)) { return 0.0f; }                     // hard edge: no skirt
    const float W = 1.0f - DistOutside_cm / BlendRadius_cm;
    if (!(W > 0.0f)) { return 0.0f; }
    return FMath::Min(W, 1.0f);
}

float AWeatherEnvironmentVolume::GetSpatialWeight(const FVector& WorldPoint) const
{
    if (bUnbound) { return 1.0f; }                                    // unbound: everywhere, full weight
    const UBrushComponent* BrushComp = GetBrushComponent();
    if (!BrushComp) { return 0.0f; }

    // Same OBB framing as ContainsPoint: work in the brush's local space. Inside ⇒ full weight.
    const FTransform& Xf       = BrushComp->GetComponentTransform();
    const FVector     LocalPt  = Xf.InverseTransformPosition(WorldPoint);
    const FBox        LocalBox = BrushComp->CalcBounds(FTransform::Identity).GetBox();
    if (LocalBox.IsInsideOrOn(LocalPt)) { return 1.0f; }
    if (!(BlendRadius_cm > 0.0f)) { return 0.0f; }                    // hard edge (a NaN radius too)

    // Distance to the brush surface, measured in WORLD cm so BlendRadius_cm is a world distance:
    // clamp the local point onto the box (the local closest point), transform back to world, and
    // measure. NOTE: under non-uniform actor scale the world-space closest point is approximate
    // (the local-closest maps to a near-closest world point); exact for uniform/no scale, which is
    // the common box-brush case. Good enough for a v1 soft edge; revisit if a scaled volume needs it.
    const FVector LocalClosest(
        FMath::Clamp(LocalPt.X, LocalBox.Min.X, LocalBox.Max.X),
        FMath::Clamp(LocalPt.Y, LocalBox.Min.Y, LocalBox.Max.Y),
        FMath::Clamp(LocalPt.Z, LocalBox.Min.Z, LocalBox.Max.Z));
    const float DistOutside_cm = FVector::Dist(Xf.TransformPosition(LocalClosest), WorldPoint);
    return EdgeWeightFromDistanceOutside(DistOutside_cm, BlendRadius_cm);
}

void AWeatherEnvironmentVolume::BeginPlay()
{
    Super::BeginPlay();
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            Subsystem->RegisterEnvironmentVolume(this);
        }
    }
}

void AWeatherEnvironmentVolume::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            Subsystem->UnregisterEnvironmentVolume(this);
        }
    }
    Super::EndPlay(EndPlayReason);
}
