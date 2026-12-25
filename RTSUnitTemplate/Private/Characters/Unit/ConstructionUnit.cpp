// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Characters/Unit/ConstructionUnit.h"
#include "Core/RTSLog.h"
#include "Net/UnrealNetwork.h"
#include "Actors/WorkArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "Core/RTSFileMeasurement.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "NiagaraComponent.h"
#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Core/CollisionUtils.h"
#include "GameFramework/Actor.h"
#include "Core/UnitData.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Engine/World.h"

AConstructionUnit::AConstructionUnit(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Name = TEXT("ConstructionSite");
	// Likely stationary
	CanMove = false;
	bIsConstructionUnit = true;
	PrimaryActorTick.bCanEverTick = false;
}

void AConstructionUnit::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AConstructionUnit, Worker);
	DOREPLIFETIME(AConstructionUnit, WorkArea);
	DOREPLIFETIME(AConstructionUnit, bIndicatorFootprintUseBox);
	DOREPLIFETIME(AConstructionUnit, IndicatorFootprintBoxExtent);
	DOREPLIFETIME(AConstructionUnit, IndicatorFootprintCapsuleRadius);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationOffsetA);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationOffsetB);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationCyclesPerSecond);
	DOREPLIFETIME(AConstructionUnit, DroneBehavior);
	DOREPLIFETIME(AConstructionUnit, SiteBuildingClass);
	DOREPLIFETIME(AConstructionUnit, SiteLocation);
}

UClass* AConstructionUnit::GetSiteBuildingClass() const
{
	if (SiteBuildingClass)
	{
		return SiteBuildingClass.Get();
	}
	return IsValid(WorkArea) ? WorkArea->BuildingClass.Get() : nullptr;
}

FVector AConstructionUnit::GetSiteLocation() const
{
	if (SiteBuildingClass)
	{
		return SiteLocation;
	}
	return IsValid(WorkArea) ? WorkArea->GetActorLocation() : GetActorLocation();
}

void AConstructionUnit::BeginPlay()
{
	Super::BeginPlay();


	// And NO hole in the navigation mesh during construction.
	//
	// The project's own flag CanManipulateNavMesh is false on the ConstructionUnit, so it
	// does not call Multicast_RegisterBuildingAsObstacle. But that is not enough: in Unreal
	// EVERY primitive component with collision registers itself in the navigation octree as long as
	// bCanEverAffectNavigation is set - and that is the default. The ConstructionUnit therefore
	// punches a hole anyway, visible as a DirtyArea at the moment it appears.
	//
	// Exactly this hole locks out the workers: they are supposed to get ONTO the construction site, and
	// pathfinding leads them around it. Nothing may be carved here during construction; the finished
	// building takes care of that afterwards.
	TInlineComponentArray<UPrimitiveComponent*> Primitive(this);
	for (UPrimitiveComponent* ComponentRef : Primitive)
	{
		if (ComponentRef && ComponentRef->CanEverAffectNavigation())
		{
			ComponentRef->SetCanEverAffectNavigation(false);
		}
	}
	// No physical block for units - walking around is handled by the navigation mesh.
	//
	// ECC_Visibility, however, must BLOCK: the construction site click is determined via this channel
	// (CustomControllerBase -> CheckClickOnWorkArea). Without blocking, the trace went straight through
	// the site placeholder and hit the landscape; the resolution found no WorkArea, and since
	// CheckClickOnWorkArea already calls StopWorkOnSelectedUnit() at the very top, the clicked
	// workers stood in front of the construction site with a mere move command.
	if (UCapsuleComponent* CapsuleComp = GetCapsuleComponent())
	{
		CapsuleComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		CapsuleComp->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		CapsuleComp->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	}

	OpenHealthWidget = true;
	bShowLevelOnly = false;
}

void AConstructionUnit::SetCharacterVisibility(bool desiredVisibility)
{
	Super::SetCharacterVisibility(desiredVisibility);
	if (WorkArea != nullptr && WorkArea->Mesh != nullptr)
	{
		WorkArea->Mesh->SetHiddenInGame(!desiredVisibility);
	}
}

void AConstructionUnit::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Was the site selected, its building takes over the selection once it appears - on every machine
	// with a local player (the server's own handover only reaches the host).
	if (EndPlayReason == EEndPlayReason::Destroyed && GetWorld())
	{
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (AControllerBase* PC = Cast<AControllerBase>(It->Get()); PC && PC->IsLocalController())
			{
				PC->RememberFinishedConstruction(this);
			}
		}
	}

	// Construction site gone (finished or cancelled): the host recomputes its build ability.
	// Without looking at the WorkArea: during cleanup it is often already gone (GC after DestroyAfterBuild,
	// or nulled by the Dead signal) - then the ability stayed locked forever. Without an
	// EnergyWallClass the call does nothing anyway.
	// Extensions without energy walls (Bunker turret) go the same way since 14.12.2026: RefreshExtensionBuildAbility.
	if (ABuildingBase* HostActor = Cast<ABuildingBase>(Worker))
	{
		HostActor->RefreshExtensionBuildAbility();
	}
	Super::EndPlay(EndPlayReason);
}

namespace
{
	// AABB half-extents of a yaw-rotated rectangle: exact for cardinal (90-degree) deltas,
	// mildly conservative in between.
	FVector2D RotatedAABBExtents2D(const FVector2D& Extents, float YawDeg)
	{
		const float Rad = FMath::DegreesToRadians(YawDeg);
		const float C = FMath::Abs(FMath::Cos(Rad));
		const float S = FMath::Abs(FMath::Sin(Rad));
		return FVector2D(C * Extents.X + S * Extents.Y, S * Extents.X + C * Extents.Y);
	}
}

void AConstructionUnit::SeedIndicatorFootprint(const AWorkArea* InWorkArea)
{
	bIndicatorFootprintUseBox = false;
	IndicatorFootprintBoxExtent = FVector::ZeroVector;
	IndicatorFootprintCapsuleRadius = 0.f;

	if (!InWorkArea)
	{
		return;
	}
	SiteBuildingClass = InWorkArea->BuildingClass;
	SiteLocation = InWorkArea->GetActorLocation();

	// The HUD rotates the indicator by THIS unit's actor rotation, so all extents are stored
	// in this site's local frame. The site may spawn at a different yaw than the finished
	// building (worker path spawns at yaw 0, the building at ServerMeshRotationBuilding).
	const float OwnYaw = GetActorRotation().Yaw;

	if (InWorkArea->BuildingClass)
	{
		// Same box the finished building's Mass binding captures for the HUD
		// (InitializeMassEntityStatsFromOwner uses GetUnscaledBoxExtent on the tagged box),
		// rotated by the building-vs-site yaw delta so the drawn world rect matches.
		if (const UBoxComponent* BuildingBox = FCollisionUtils::FindTaggedBoxTemplateOnClass(InWorkArea->BuildingClass))
		{
			const FVector Extent = BuildingBox->GetUnscaledBoxExtent();
			const FVector2D LocalXY = RotatedAABBExtents2D(
				FVector2D(Extent.X, Extent.Y),
				InWorkArea->ServerMeshRotationBuilding.Yaw - OwnYaw);
			bIndicatorFootprintUseBox = true;
			IndicatorFootprintBoxExtent = FVector(LocalXY.X, LocalXY.Y, Extent.Z);
			return;
		}

		// No tagged box: mirror the building's capsule capture (scaled radius + the binding
		// component's AdditionalCapsuleRadius).
		if (const ABuildingBase* BuildingCDO = InWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
		{
			float Radius = 0.f;
			if (const UCapsuleComponent* Capsule = BuildingCDO->GetCapsuleComponent())
			{
				Radius = Capsule->GetScaledCapsuleRadius();
			}
			if (const UMassActorBindingComponent* Binding = BuildingCDO->FindComponentByClass<UMassActorBindingComponent>())
			{
				Radius += Binding->AdditionalCapsuleRadius;
			}
			if (Radius > KINDA_SMALL_NUMBER)
			{
				IndicatorFootprintCapsuleRadius = Radius;
				return;
			}
		}
	}

	// Fallback: the WorkArea mesh's world footprint is by definition the building's ground
	// plot. The world AABB is axis-aligned, so un-rotate it into this site's local frame.
	if (InWorkArea->Mesh)
	{
		const FVector AreaExtent = InWorkArea->Mesh->Bounds.GetBox().GetExtent();
		if (AreaExtent.X > KINDA_SMALL_NUMBER && AreaExtent.Y > KINDA_SMALL_NUMBER)
		{
			const FVector2D LocalXY = RotatedAABBExtents2D(FVector2D(AreaExtent.X, AreaExtent.Y), -OwnYaw);
			bIndicatorFootprintUseBox = true;
			IndicatorFootprintBoxExtent = FVector(LocalXY.X, LocalXY.Y, AreaExtent.Z);
		}
	}
}

void AConstructionUnit::ApplyBuildingFootprintScale(const AWorkArea* InWorkArea)
{
	if (!bMatchBuildingFootprintScale || !InWorkArea)
	{
		return;
	}

	// SAME MEASURE ON BOTH SIDES.
	//
	// The first attempt computed the building's footprint against the CAPSULE RADIUS of the construction
	// site. Those are two different things: the capsule is designed for movement and on a
	// build drone much smaller than its visual. With a large building the ratio ran into the
	// cap and the construction site became many times too large - on the DataCenter
	// visibly larger than the WorkArea and than the building itself.
	//
	// Now VISIBLE extents are on both sides: the area of the WorkArea is by
	// definition the building plot, and the own size comes from the mesh bounds.
	if (!InWorkArea->Mesh)
	{
		return;
	}
	const FVector AreaExtent = InWorkArea->Mesh->CalcBounds(InWorkArea->Mesh->GetRelativeTransform()).BoxExtent;
	const float TargetRadius = FMath::Max(AreaExtent.X, AreaExtent.Y);
	if (TargetRadius <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	// The OWN size BEFORE this scaling. SetActorScale3D affects the mesh bounds, a
	// second call would otherwise amplify itself - therefore divide by the current scale
	// instead of taking the raw value.
	const FBox OwnBounds = ComputeVisualBounds(this);
	float OwnRadius = 0.f;
	if (OwnBounds.IsValid)
	{
		const FVector OwnExtent = OwnBounds.GetExtent();
		const FVector CurrentScale = GetActorScale3D();
		const float ScaleXY = FMath::Max(FMath::Abs(CurrentScale.X), FMath::Abs(CurrentScale.Y));
		OwnRadius = FMath::Max(OwnExtent.X, OwnExtent.Y)
			/ FMath::Max(ScaleXY, KINDA_SMALL_NUMBER);
	}

	// Fallback to the capsule if no mesh is there yet. Better not to scale at all than
	// to scale with the wrong measure - exactly that is where the first attempt failed.
	if (OwnRadius <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	// Scale uniformly; stretching only X/Y would distort the visual.
	const float Factor = FMath::Clamp(TargetRadius / OwnRadius,
		MinBuildingFootprintScale, MaxBuildingFootprintScale);

	SetActorScale3D(FVector(Factor));
}

FBox AConstructionUnit::ComputeVisualBounds(const AUnitBase* Unit, const FTransform* InFrame)
{
	FBox VisualBox(ForceInit);
	if (!Unit)
	{
		return VisualBox;
	}

	const bool bSkeletal = Unit->bUseSkeletalMovement;

	// Only measure for buildings - this function also runs for every ordinary unit.
	const bool bMeasureComponents = Unit->IsA(ABuildingBase::StaticClass());
	const float ActorZ = Unit->GetActorLocation().Z;

	// A flying ISM unit (Mender Matrix) is drawn by the Mass visual manager; its own ISM component may hold no
	// instance. Its mesh still is the model - measure it, otherwise a flyer gets no mesh box and hover only
	// sees the small capsule.
	const bool bFlyingUnit = Unit->IsFlying;

	Unit->ForEachComponent<UMeshComponent>(false, [&VisualBox, bSkeletal, bMeasureComponents, ActorZ, Unit, InFrame, bFlyingUnit](const UMeshComponent* MeshComp)
	{
		if (!IsValid(MeshComp) || !MeshComp->IsRegistered())
		{
			return;
		}

		// Components that never show up in the picture do not belong in the visual box: runtime
		// virtual texture writers (flat planes that only render into the RVT, e.g. the Xeno creep
		// RVTWriterMesh). They stretched the box - and with it hover, snap and the wall path
		// check - beyond the building. Hidden state is NOT a filter: fog of war and ISM mode
		// toggle it, and the capture may run in either state.
		if (!MeshComp->bRenderInMainPass)
		{
			return;
		}

		// Include-only filter: anything not matched below is skipped — in particular
		// UWidgetComponent, which DERIVES from UMeshComponent and must not skew the box.
		// Order matters: ISM derives from UStaticMeshComponent.
		if (const UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(MeshComp))
		{
			if (!ISM->GetStaticMesh())
			{
				return;
			}
			if (ISM->GetInstanceCount() == 0)
			{
				if (bFlyingUnit)
				{
					const FTransform MeshFrame = InFrame
						? ISM->GetComponentTransform().GetRelativeTransform(*InFrame)
						: ISM->GetComponentTransform();
					VisualBox += ISM->GetStaticMesh()->GetBounds().GetBox().TransformBy(MeshFrame);
				}
				return;
			}
		}
		else if (const UStaticMeshComponent* StaticComp = Cast<UStaticMeshComponent>(MeshComp))
		{
			if (!StaticComp->GetStaticMesh())
			{
				return;
			}
		}
		else if (const USkeletalMeshComponent* SkeletalComp = Cast<USkeletalMeshComponent>(MeshComp))
		{
			// ISM-mode units keep a hidden skeletal mesh at the capsule — leave it out.
			if (!bSkeletal || !SkeletalComp->GetSkeletalMeshAsset())
			{
				return;
			}
		}
		else
		{
			// Widgets and any other UMeshComponent subclass.
			return;
		}

		// CalcBounds instead of the cached Bounds: the ISM instance added during
		// FinishSpawning (InitializeUnitMode) only invalidates the bounds cache, so right
		// after spawn the cached value is still the pre-instance zero-extent point.
		//
		// With InFrame (01.10.2026) measured in the given frame instead of world axes. The frame
		// carries no scale, so the box stays in world units - only without actor rotation.
		const FTransform MessTransform = InFrame
			? MeshComp->GetComponentTransform().GetRelativeTransform(*InFrame)
			: MeshComp->GetComponentTransform();
		const FBox ComponentsBox = MeshComp->CalcBounds(MessTransform).GetBox();

		// MEASUREMENT (stays until called off) -> Saved/VisualBounds.csv
		//
		// Measured on 24.09.2026: VisualTopOffset is many times too large on exactly two building types
		// (Base 894.3 with capsule half height 200, WallTower 696.4 with 199),
		// while four others are plausible. Hover therefore reacts far above the
		// building. Which component pulls the box up is NOT measured - this line outputs
		// each one individually.
		//
		// Via FFileHelper instead of UE_LOG because the measurement has to run in SHIPPING.
		if (bMeasureComponents)
		{
			// MEASUREMENT COMMENTED OUT (24.09.2026, user request) - to re-enable, uncomment the
			// following lines. They write to Saved/*.csv and are the only measurement that survives
			// the shipping build (UE_LOG is compiled out there).
//			RTSFileMeasurement::Schreibe(TEXT("VisualBounds.csv"), FString::Printf(
//				TEXT("%s;%s;%s;%.1f;%.1f;%.1f;%.1f"),
//				*Unit->GetName(), *MeshComp->GetName(), *MeshComp->GetClass()->GetName(),
//				ComponentsBox.Min.Z, ComponentsBox.Max.Z, AktorZ, ComponentsBox.Max.Z - AktorZ));
		}

		VisualBox += ComponentsBox;
	});

	return VisualBox;
}

void AConstructionUnit::AlignConstructionToArea(AUnitBase* NewConstruction, const FVector& AnchorXY, float GroundZ)
{
	if (!NewConstruction)
	{
		return;
	}

	// Drone construction sites are exempt: they keep ActorScale = 1 while their capsule is
	// resized to the WorkArea, and their visuals (drone body, DronePlane, authored ISM
	// instances) sit at authored offsets driven later by the Mass drone simulation. Bounds-
	// centering on those offsets pushes the PIVOT — and the HUD selection ring, which draws
	// at the pivot — off the WorkArea (worst on small areas, where the area-sized capsule no
	// longer swallows the constant-size drone parts). The spawn location already IS the WA
	// pivot, which is exactly where the site, its ring, and the finished building belong.
	if (const AConstructionUnit* Site = Cast<AConstructionUnit>(NewConstruction))
	{
		if (Site->DroneBehavior)
		{
			return;
		}
	}

	FBox VisualBox = ComputeVisualBounds(NewConstruction);
	if (!VisualBox.IsValid)
	{
		// No mesh bounds (e.g. plain capsule-only unit): keep the old whole-actor behavior.
		VisualBox = NewConstruction->GetComponentsBoundingBox(true);
	}

	const FVector VisualCenter = VisualBox.GetCenter();
	FVector FinalLoc = NewConstruction->GetActorLocation();
	FinalLoc.X += AnchorXY.X - VisualCenter.X;
	FinalLoc.Y += AnchorXY.Y - VisualCenter.Y;
	if (!NewConstruction->IsFlying)
	{
		FinalLoc.Z += GroundZ - VisualBox.Min.Z;
	}
	NewConstruction->SetActorLocation(FinalLoc);
	NewConstruction->SyncTranslation();
}

void AConstructionUnit::SetDronePlaneISM(UInstancedStaticMeshComponent* InISM)
{
	DronePlaneISM = InISM;

	if (InISM)
	{
		if (!InISM->GetStaticMesh())
		{
			// The plane is rendered through the pooled Mass visual path, which silently drops a template
			// that has no static mesh — warn so a missing mesh doesn't read as "wiring failed".
		}

		// Register the plane as a Mass visual instance now. This works whether called before or after the
		// one-time Mass registration pass (which early-outs once registered), so it is safe from BeginPlay
		// and from the OnMassRegistrationFinished Blueprint event.
		RegisterAdditionalVisualNow(InISM);
	}

	// Propagate immediately if the visual fragment already exists (covers the drone-already-active case).
	// UUnitActorToFragmentSyncProcessor::SyncVisualEffect also refreshes this every frame.
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->DronePlaneTemplateISM = InISM;
	}
}

UPrimitiveComponent* AConstructionUnit::ResolveVisualComponent() const
{
	if (VisualComponentOverride)
	{
		return VisualComponentOverride;
	}
	// Prefer a StaticMeshComponent if present
	TArray<UStaticMeshComponent*> Meshes;
	const_cast<AConstructionUnit*>(this)->GetComponents<UStaticMeshComponent>(Meshes);
	for (UStaticMeshComponent* C : Meshes)
	{
		if (IsValid(C)) return C;
	}
	// Fallback to root as primitive if possible
	if (UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(GetRootComponent()))
	{
		return Prim;
	}
	return nullptr;
}

void AConstructionUnit::MulticastStartRotateVisual_Implementation(const FVector& Axis, float DegreesPerSecond, float Duration)
{
	if (HasAuthority())
	{
		Rep_VE_ActiveEffects |= (1 << 1);
		Rep_VE_RotationAxis = Axis.GetSafeNormal().IsNearlyZero() ? FVector::UpVector : Axis.GetSafeNormal();
		Rep_VE_RotationDegreesPerSecond = DegreesPerSecond;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bRotationEnabled = true;
		EffectFrag->RotationAxis = Axis.GetSafeNormal().IsNearlyZero() ? FVector::UpVector : Axis.GetSafeNormal();
		EffectFrag->RotationDegreesPerSecond = DegreesPerSecond;
		EffectFrag->RotationDuration = Duration;
		EffectFrag->RotationElapsed = 0.f;
		UInstancedStaticMeshComponent* ResolvedISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		EffectFrag->RotationTargetISM = ResolvedISM ? ResolvedISM : ISMComponent;
	}
}

void AConstructionUnit::MulticastStartOscillateVisual_Implementation(const FVector& LocalOffsetA, const FVector& LocalOffsetB, float CyclesPerSecond, float Duration)
{
	if (HasAuthority())
	{
		Rep_VE_ActiveEffects |= (1 << 2);
		Rep_VE_OscillationOffsetA = LocalOffsetA;
		Rep_VE_OscillationOffsetB = LocalOffsetB;
		Rep_VE_OscillationCyclesPerSecond = CyclesPerSecond;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bOscillationEnabled = true;
		EffectFrag->OscillationOffsetA = LocalOffsetA;
		EffectFrag->OscillationOffsetB = LocalOffsetB;
		EffectFrag->OscillationCyclesPerSecond = CyclesPerSecond;
		EffectFrag->OscillationDuration = Duration;
		EffectFrag->OscillationElapsed = 0.f;
		UInstancedStaticMeshComponent* ResolvedISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		EffectFrag->OscillationTargetISM = ResolvedISM ? ResolvedISM : ISMComponent;
	}
}

void AConstructionUnit::KillConstructionUnit()
{
	if (HasAuthority())
	{
		// Perform immediately on the server. The site is done, not destroyed: a cosmetic death - no
		// death effects and no kill on the counter (AResourceGameState::AddUnitLoss).
		bSuppressDeathEffects = true;
		SwitchEntityTagByState(UnitData::Dead, UnitData::Dead);
		SetHealth(0.f);
		SetHidden(true);
	}
	else
	{
		// Request the server to execute authoritative changes
		Server_KillConstructionUnit();
	}
}

void AConstructionUnit::Server_KillConstructionUnit_Implementation()
{
	bSuppressDeathEffects = true;
	SwitchEntityTagByState(UnitData::Dead, UnitData::Dead);
	SetHealth(0.f);
	SetHidden(true);
}

void AConstructionUnit::MulticastPulsateScale_Implementation(const FVector& MinMultiplier, const FVector& MaxMultiplier, float TimeMinToMax, bool bEnable)
{
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bPulsateEnabled = bEnable;
		
		// For AConstructionUnit, we often want to pulsate around the base scale (e.g. WorkArea fit)
		// Our processor handles this by multiplying current relative scale.
		// So we calculate Min/Max scale based on current base scale.
		
		UInstancedStaticMeshComponent* TargetISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		if (!TargetISM) TargetISM = ISMComponent;
		
		FVector BaseScale = GetCurrentLocalVisualScale(TargetISM);
		
		EffectFrag->PulsateMinScale = BaseScale * MinMultiplier;
		EffectFrag->PulsateMaxScale = BaseScale * MaxMultiplier;
		EffectFrag->PulsateHalfPeriod = TimeMinToMax;
		EffectFrag->PulsateElapsed = 0.f;
		EffectFrag->PulsateTargetISM = TargetISM;

		if (HasAuthority())
		{
			if (bEnable) Rep_VE_ActiveEffects |= (1 << 0); else Rep_VE_ActiveEffects &= ~(1 << 0);
			Rep_VE_PulsateMinScale = EffectFrag->PulsateMinScale;
			Rep_VE_PulsateMaxScale = EffectFrag->PulsateMaxScale;
			Rep_VE_PulsateHalfPeriod = EffectFrag->PulsateHalfPeriod;
		}
	}
}
