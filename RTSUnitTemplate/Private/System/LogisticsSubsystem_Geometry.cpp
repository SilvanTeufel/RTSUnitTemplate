// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ULogisticsSubsystem: base/dock/roof geometry, landing (split from LogisticsSubsystem.cpp, 22.12.2026 - no logic change).

#include "System/LogisticsSubsystem.h"
#include "Core/RTSLog.h"
#include "Actors/LogisticsRoad.h"
#include "Actors/LogisticsPipeline.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "DrawDebugHelpers.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "GameModes/ResourceGameMode.h"
#include "GAS/AttributeSetBase.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "NavigationPath.h"
#include "NavigationSystem.h"
#include "NavFilters/NavFilter_LogisticsRoad.h"
#include "LogisticsSubsystem_Internal.h"


// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------

bool ULogisticsSubsystem::IsBaseAlive(const ABuildingBase* Base)
{
	return IsValid(Base) && Base->GetUnitState() != UnitData::Dead;
}

bool ULogisticsSubsystem::CanHaveRoad(const ABuildingBase* Base)
{
	// Roads and pipelines are fixed in the ground: only buildings that cannot move get one.
	return IsBaseAlive(Base) && !Base->CanMove;
}

bool ULogisticsSubsystem::IsUnitAlive(const AUnitBase* Unit)
{
	return IsValid(Unit) && Unit->GetUnitState() != UnitData::Dead;
}

float ULogisticsSubsystem::GetBaseRadius(const ABuildingBase* Base)
{
	if (!Base)
	{
		return 0.f;
	}

	float Radius = 0.f;
	if (const UCapsuleComponent* Capsule = Base->GetCapsuleComponent())
	{
		Radius = Capsule->GetScaledCapsuleRadius();
	}

	// The capsule of a building is often much smaller than what you see. Take the colliding
	// footprint too, clamped so an oversized helper component cannot push the road ends away.
	const FBox Bounds = Base->GetComponentsBoundingBox(/*bNonColliding=*/false);
	if (Bounds.IsValid)
	{
		const FVector Extent = Bounds.GetExtent();
		Radius = FMath::Max(Radius, FMath::Min(FMath::Max(Extent.X, Extent.Y), 2000.f));
	}
	return FMath::Max(Radius, 100.f);
}

FVector ULogisticsSubsystem::GetBaseEdgePoint(const ABuildingBase* Base, const FVector& Toward, float Margin) const
{
	const FVector Center = Base->GetActorLocation();
	FVector Dir = Toward - Center;
	Dir.Z = 0.f;
	Dir = Dir.GetSafeNormal();
	if (Dir.IsNearlyZero())
	{
		Dir = FVector::ForwardVector;
	}
	return Center + Dir * (GetBaseRadius(Base) + Margin);
}

float ULogisticsSubsystem::GetDockDistance(const ABuildingBase* Base, const AUnitBase* Unit) const
{
	float UnitRadius = 50.f;
	if (Unit && Unit->GetCapsuleComponent())
	{
		UnitRadius = Unit->GetCapsuleComponent()->GetScaledCapsuleRadius();
	}
	const AResourceGameMode* GameMode = GetWorld() ? Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	const float Gap = GameMode ? GameMode->LogisticsDockGap : 0.f;
	return FMath::Max(GetBaseRadius(Base) + UnitRadius + Gap, 0.f);
}

FVector ULogisticsSubsystem::GetDockPoint(const ABuildingBase* Base, const AUnitBase* Unit, const FVector& InToward) const
{
	// A flyer docks on the side it comes from. Toward is usually the end of the GROUND road, and that one runs
	// round energy walls: the flyer then flew round the wall to the far side of the base (or stuck between
	// wall and base) instead of straight over it.
	const FVector Toward = (Unit && Unit->IsFlying) ? Unit->GetMassActorLocation() : InToward;
	if (LandsOnRoof(Unit, Base))
	{
		return GetRoofDockPoint(Base, Toward);
	}
	const FVector EdgePoint = GetBaseEdgePoint(Base, Toward, GetDockDistance(Base, Unit) - GetBaseRadius(Base));
	return FindFreeDockSlot(Base, Unit, EdgePoint);
}

FVector ULogisticsSubsystem::FindFreeDockSlot(const ABuildingBase* Base, const AUnitBase* Unit, const FVector& EdgePoint) const
{
	// Every shuttle of a road docks at the same edge point - with many extractors on one store they queued behind
	// the one standing there, did not count as arrived and gave up after a few retries. Spots claimed by other
	// shuttles at this base are skipped: the next free one along the edge, alternating left and right.
	float UnitRadius = 50.f;
	if (Unit && Unit->GetCapsuleComponent())
	{
		UnitRadius = Unit->GetCapsuleComponent()->GetScaledCapsuleRadius();
	}
	const float Spacing = UnitRadius * 2.f + 40.f;

	TArray<FVector, TInlineAllocator<16>> Claimed;
	for (const FLogisticsJob& Other : Jobs)
	{
		if (Other.Unit.Get() == Unit || Other.TargetBase.Get() != Base || !Other.bHasIssuedTarget)
		{
			continue;
		}
		switch (Other.State)
		{
		case ELogisticsJobState::ToPickup:
		case ELogisticsJobState::Loading:
		case ELogisticsJobState::ToDropoff:
		case ELogisticsJobState::Unloading:
		case ELogisticsJobState::Returning:
			Claimed.Add(Other.IssuedTarget);
			break;
		default:
			break;
		}
	}
	if (Claimed.Num() == 0 || !Base)
	{
		return EdgePoint;
	}
	return FindFreeRingSlot(Base->GetActorLocation(), EdgePoint, Spacing, Claimed);
}

FVector ULogisticsSubsystem::FindFreeRingSlot(const FVector& Center, const FVector& EdgePoint, float Spacing, TConstArrayView<FVector> Claimed)
{
	if (Claimed.Num() == 0)
	{
		return EdgePoint;
	}

	FVector Dir = EdgePoint - Center;
	Dir.Z = 0.f;
	const float Radius = Dir.Size();
	if (Radius < KINDA_SMALL_NUMBER)
	{
		return EdgePoint;
	}
	Dir /= Radius;
	const float Step = FMath::Max(Spacing / Radius, 0.05f);
	constexpr float MaxAngle = UE_PI * 0.6f; // stay on the approach side, do not drive round the base
	for (int32 k = 0; ; ++k)
	{
		const float Angle = (k == 0) ? 0.f : ((k + 1) / 2) * Step * ((k % 2) ? 1.f : -1.f);
		if (FMath::Abs(Angle) > MaxAngle)
		{
			break;
		}
		FVector Candidate = Center + Dir.RotateAngleAxisRad(Angle, FVector::UpVector) * Radius;
		Candidate.Z = EdgePoint.Z;
		bool bFree = true;
		for (const FVector& Spot : Claimed)
		{
			if (FVector::Dist2D(Spot, Candidate) < Spacing)
			{
				bFree = false;
				break;
			}
		}
		if (bFree)
		{
			return Candidate;
		}
	}
	// Every spot on this side is taken: queue at the edge point as before.
	return EdgePoint;
}

bool ULogisticsSubsystem::LandsOnRoof(const AUnitBase* Unit, const ABuildingBase* Base)
{
	return Unit && Unit->LogisticsBehavior == ELogisticsBehavior::LandOnRoof && Unit->IsFlying
		&& (!Base || Base->bAllowRoofLanding);
}

FVector ULogisticsSubsystem::GetRoofDockPoint(const ABuildingBase* Base, const FVector& Toward) const
{
	// Close to the centre, where the top of the mesh is - a little towards the approach, so units coming
	// from different sides do not all stack on the same spot.
	return GetBaseEdgePoint(Base, Toward, -GetBaseRadius(Base) * 0.8f);
}

float ULogisticsSubsystem::GetRoofZ(const ABuildingBase* Base, const FVector& Location) const
{
	float BottomZ = Base->GetActorLocation().Z;
	float CapsuleTopZ = BottomZ;
	if (const UCapsuleComponent* Capsule = Base->GetCapsuleComponent())
	{
		BottomZ -= Capsule->GetScaledCapsuleHalfHeight();
		CapsuleTopZ += Capsule->GetScaledCapsuleHalfHeight();
	}
	if (Base->RoofLandingHeight > 0.f)
	{
		return BottomZ + Base->RoofLandingHeight;
	}

	// What is drawn, not the capsule (a gameplay shape, often taller or flatter than the building). In a
	// game world the building's ISM components are hidden and empty - the UnitVisualManager draws their
	// mesh at the component's transform - so the top comes from the mesh asset, placed by the component.
	float MeshTopZ = -UE_BIG_NUMBER;
	auto AddISM = [&MeshTopZ](const UInstancedStaticMeshComponent* ISM)
	{
		if (ISM && ISM->GetStaticMesh())
		{
			MeshTopZ = FMath::Max(MeshTopZ, ISM->GetStaticMesh()->GetBoundingBox().TransformBy(ISM->GetComponentTransform()).Max.Z);
		}
	};
	if (!Base->bUseSkeletalMovement)
	{
		AddISM(Base->ISMComponent);
	}
	for (const UInstancedStaticMeshComponent* ISM : Base->AdditionalISMComponents)
	{
		AddISM(ISM);
	}
	if (Base->bUseSkeletalMovement && Base->GetMesh() && Base->GetMesh()->GetSkeletalMeshAsset())
	{
		MeshTopZ = FMath::Max(MeshTopZ, Base->GetMesh()->Bounds.GetBox().Max.Z);
	}
	return MeshTopZ > BottomZ ? MeshTopZ : CapsuleTopZ;
}

void ULogisticsSubsystem::LandUnit(FLogisticsJob& Job, AUnitBase* Unit)
{
	const ABuildingBase* Base = Job.TargetBase.Get();
	if (!Base || !LandsOnRoof(Unit, Base))
	{
		Unit->IsFlying = false;
		Job.bLanded = true;
		return;
	}

	// Stays a flyer; only the height above the ground below is lowered so that it sits on the roof.
	// The ground below is measured the way the Mass height update measures it (WorldStatic, ignoring
	// the unit) - if that trace hits the building itself, the roof simply counts as the ground.
	const FVector Location = Unit->GetMassActorLocation();
	const float RoofZ = GetRoofZ(Base, Location);
	float GroundZ = Base->GetActorLocation().Z;
	if (const UCapsuleComponent* Capsule = Base->GetCapsuleComponent())
	{
		GroundZ -= Capsule->GetScaledCapsuleHalfHeight();
	}
	FCollisionQueryParams Params(SCENE_QUERY_STAT(LogisticsRoofGround));
	Params.AddIgnoredActor(Unit);
	FHitResult Hit;
	if (GetWorld()->LineTraceSingleByObjectType(Hit, FVector(Location.X, Location.Y, RoofZ + 10.f),
		FVector(Location.X, Location.Y, RoofZ - 10000.f), FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		GroundZ = Hit.ImpactPoint.Z;
	}
	const float HalfHeight = Unit->GetCapsuleComponent() ? Unit->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 50.f;

	Job.SavedFlyHeight = Unit->FlyHeight;
	Unit->FlyHeight = FMath::Max(RoofZ - GroundZ, 0.f) + HalfHeight;
	Unit->ForceNetUpdate();
	Job.bOnRoof = true;
	Job.bLanded = true;
}

void ULogisticsSubsystem::TakeOffUnit(FLogisticsJob& Job, AUnitBase* Unit)
{
	if (Unit && Job.bOnRoof)
	{
		Unit->FlyHeight = Job.SavedFlyHeight;
		Unit->ForceNetUpdate();
	}
	else if (Unit && Job.bLanded)
	{
		Unit->IsFlying = true;
	}
	Job.bOnRoof = false;
	Job.bLanded = false;
}
