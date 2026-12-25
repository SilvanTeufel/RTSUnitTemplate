// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Characters/Unit/MassUnitBase.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/GASUnit.h"
#include "GAS/GameplayAbilityBase.h"
#include "NavigationSystem.h"

#include "MassSignalSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "GAS/AttributeSetBase.h"
#include "Hud/HUDBase.h"
#include "Mass/Signals/MySignals.h"
#include "Net/UnrealNetwork.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Components/CapsuleComponent.h"
#include "Mass/States/ChaseStateProcessor.h"
#include "MassCommonFragments.h"
#include "GameFramework/CharacterMovementComponent.h"
// For updating FMassMoveTargetFragment and prediction helpers
#include "Mass/UnitMassTag.h"
#include "MassNavigationFragments.h"
#include "TimerManager.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "System/UnitVisualManager.h"
#include "Mass/MassUnitVisualFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassCommandBuffer.h"
#include "Animations/UnitAnimationProcessor.h"
#include "Engine/DataTable.h"

AMassUnitBase::AMassUnitBase(const FObjectInitializer& ObjectInitializer)
{
		
	// Create the Mass Actor Binding Component
	MassActorBindingComponent = CreateDefaultSubobject<UMassActorBindingComponent>(TEXT("MassActorBindingComponent"));
	if (MassActorBindingComponent)
	{
		// Attach it to the root component (optional, depending on your needs)
		MassActorBindingComponent->SetupAttachment(RootComponent);

		ISMComponent = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("ISMComponent"));
		ISMComponent->SetupAttachment(RootComponent);
		// ISMComponent->SetVisibility(false);
		ISMComponent->SetIsReplicated(false);
		// The animation processor writes custom-data indices 1..12 (13 floats) and the corpse-dissolve
		// writes index 13, so 14 total. Size the template here so it is correct before any instance is
		// added, and so the value copied into the pooled ISM in UUnitVisualManager::AssignUnitVisual is
		// never undersized. No instances exist at construction, so this just sets the default count.
		ISMComponent->NumCustomDataFloats = 14;
	}

	
	HealthWidgetComp = ObjectInitializer.CreateDefaultSubobject<UWidgetComponent>(this, TEXT("Healthbar"));
	HealthWidgetComp->SetupAttachment(RootComponent);
	// Visible by default, but WITHOUT tick.
	//
	// Measured on 17.09.2026 with 510 units: after the skeletal tick was gone,
	// 510 WidgetComponent ticks remained - and those were then practically the whole TickActors item
	// (17.31 ms of 24.82 ms game thread, about 34 microseconds per widget). A WidgetComponent
	// draws into its own render target; that costs even when nobody is looking.
	//
	// Why not switch it off only in BeginPlay as before: the switch-off there depends on
	// PlayerController AND HUD being reachable. If they are not - and at BeginPlay of the
	// units they often are not - the tick kept running for the whole match. Exactly that
	// showed the measurement. The reverse is safe: off as the initial state, and whoever actually
	// shows the bar switches it on with it (see SetHealthbarWidgetActive).
	HealthWidgetComp->SetVisibility(true);
	HealthWidgetComp->SetComponentTickEnabled(false);
	HealthWidgetComp->PrimaryComponentTick.bStartWithTickEnabled = false;
	HealthWidgetComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	HealthWidgetComp->SetIsReplicated(false);

	float CapsuleHalfHeight = 88.f;
	if (UCapsuleComponent* Capsule = GetCapsuleComponent())
	{
		CapsuleHalfHeight = Capsule->GetUnscaledCapsuleHalfHeight();
	}

	HealthWidgetRelativeOffset = FVector(0.f, 0.f, CapsuleHalfHeight + HealthWidgetHeightOffset);
	HealthWidgetComp->SetRelativeLocation(HealthWidgetRelativeOffset);

	TimerWidgetComp = ObjectInitializer.CreateDefaultSubobject<UWidgetComponent>(this, TEXT("Timer"));
	TimerWidgetComp->SetupAttachment(RootComponent);
	TimerWidgetComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TimerWidgetComp->SetIsReplicated(false);
	TimerWidgetRelativeOffset = FVector(0.f, 0.f, CapsuleHalfHeight + TimerWidgetHeightOffset);
	TimerWidgetComp->SetRelativeLocation(TimerWidgetRelativeOffset);
}

void AMassUnitBase::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	InitializeUnitMode();
	InitializeNamedAdditionalISMs();
}

UInstancedStaticMeshComponent* AMassUnitBase::FindISMByName(FName ComponentName) const
{
	if (ComponentName.IsNone())
	{
		return nullptr;
	}
	TInlineComponentArray<UInstancedStaticMeshComponent*> ISMs(this);
	for (UInstancedStaticMeshComponent* Candidate : ISMs)
	{
		if (Candidate && Candidate->GetFName() == ComponentName)
		{
			return Candidate;
		}
	}
	return nullptr;
}

void AMassUnitBase::InitializeNamedAdditionalISMs()
{
	for (const FName& Name : AdditionalISMNames)
	{
		UInstancedStaticMeshComponent* Candidate = FindISMByName(Name);
		if (Candidate && Candidate != ISMComponent)
		{
			InitializeAdditionalISM(Candidate);
		}
	}
}

void AMassUnitBase::NotifyMassRegistrationFinished()
{
	if (UInstancedStaticMeshComponent* ChaseISM = FindISMByName(YawChaseISMName))
	{
		// Runs on every machine that registers the unit, so the local implementation is enough.
		MulticastRotateISMYawToChase_Implementation(ChaseISM, YawChaseDuration, YawChaseEaseExponent, true, YawChaseOffsetDegrees, false);
	}
	OnMassRegistrationFinished();
}

void AMassUnitBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AMassUnitBase, bIsMassUnit);
	DOREPLIFETIME(AMassUnitBase, SpawnStoredLocation);
	DOREPLIFETIME(AMassUnitBase, PatrolTargetLocation);
	DOREPLIFETIME(AMassUnitBase, PatrolDesiredSpeed);
	DOREPLIFETIME(AMassUnitBase, bUseSkeletalMovement);
	//DOREPLIFETIME(AMassUnitBase, bUseIsmWithActorMovement);

	DOREPLIFETIME(AMassUnitBase, MeshRotationOffset);
	
	DOREPLIFETIME(AMassUnitBase, IsFlying);
	DOREPLIFETIME(AMassUnitBase, FlyHeight);

	DOREPLIFETIME(AMassUnitBase, Rep_VE_ActiveEffects);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_PulsateMinScale);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_PulsateMaxScale);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_PulsateHalfPeriod);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_RotationAxis);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_RotationDegreesPerSecond);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_DishSpeedMin);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_DishSpeedMax);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_DishDurationMin);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_DishDurationMax);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_RotationTargetISM);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_PulsateTargetISM);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_DishTargetISM);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscTargetISM);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscTopZ);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscLowZ);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscCyclesPerSecond);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscFollowSpeed);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscYawRate);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscAxis);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscSwingDegrees);
	DOREPLIFETIME(AMassUnitBase, Rep_VE_CastOscSwingCycles);
}


FVector AMassUnitBase::GetMassActorLocation() const
{
	if (!bUseSkeletalMovement)
	{
		const FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (GetMassEntityData(EntityManager, EntityHandle))
		{
			if (const FTransformFragment* TF = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle))
			{
				return TF->GetTransform().GetLocation();
			}
			if (const FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				return CharFrag->PositionedTransform.GetLocation();
			}
		}
	}

	return Super::GetMassActorLocation();
}

FRotator AMassUnitBase::GetMassActorRotation() const
{
	if (!bUseSkeletalMovement)
	{
		const FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (GetMassEntityData(EntityManager, EntityHandle))
		{
			if (const FTransformFragment* TF = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle))
			{
				return TF->GetTransform().Rotator();
			}
			if (const FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				return CharFrag->PositionedTransform.GetRotation().Rotator();
			}
		}
	}

	return Super::GetMassActorRotation();
}

FTransform AMassUnitBase::GetMassActorTransform() const
{
	if (!bUseSkeletalMovement)
	{
		const FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (GetMassEntityData(EntityManager, EntityHandle))
		{
			if (const FTransformFragment* TF = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle))
			{
				return TF->GetTransform();
			}
			if (const FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				return CharFrag->PositionedTransform;
			}
		}
	}

	return Super::GetMassActorTransform();
}

void AMassUnitBase::SyncActorTransformFromMass()
{
	// See comment at the header. Skeletal units are never throttled, for them the actor
	// is the truth anyway - catching up there would not only be needless but wrong.
	if (bUseSkeletalMovement)
	{
		return;
	}

	const FTransform MassXf = GetMassActorTransform();
	if (!MassXf.GetLocation().Equals(GetActorLocation(), 0.01f)
		|| !MassXf.GetRotation().Equals(GetActorQuat(), 0.0001f))
	{
		SetActorTransform(MassXf, false, nullptr, ETeleportType::TeleportPhysics);
	}
}

bool AMassUnitBase::HasActiveAttachedEffect() const
{
	// THE ASSET CHECK IS THE DECISIVE PART, not IsActive().
	//
	// UnitBase.cpp creates Niagara_A/Niagara_B as default subobjects and - unlike
	// AProjectile, which calls SetAutoActivate(false) - does NOT switch off self-activation. The default
	// of UNiagaraComponent is bAutoActivate = true. Without the asset check EVERY
	// unit therefore reported an active effect, each was exempt from throttling, and throttling was
	// effectively switched off: measured 507 transfers per frame instead of the expected 18.
	//
	// A component without an assigned system draws nothing and therefore does not need to carry
	// anything along. Only an effect with a system, visible and running, forces the actor to be
	// updated every frame.
	auto FollowsActor = [](const UNiagaraComponent* Component)
	{
		return Component != nullptr
			&& Component->GetAsset() != nullptr
			&& !Component->bHiddenInGame
			&& Component->IsActive();
	};

	return FollowsActor(Niagara_A) || FollowsActor(Niagara_B);
}

bool AMassUnitBase::SetInvisibility(bool NewInvisibility)
{
	
	if (!MassActorBindingComponent)
	{
		return false;
	}
	
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	// Reset state timers
	FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle);
	
	if (!CharFrag) return false;

	AUnitBase* Unit = Cast<AUnitBase>(this);
	
	Unit->bIsInvisible = NewInvisibility;
	Unit->bCanBeInvisible = NewInvisibility;
	CharFrag->bIsInvisible = NewInvisibility;
	CharFrag->bCanBeInvisible = NewInvisibility;
	
	return true;
}

bool AMassUnitBase::DoesHudDrawHealthbars() const
{
	if (HudDrawsHealthbars >= 0)
	{
		return HudDrawsHealthbars == 1;
	}

	const UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return false;   // Do not memorize anything yet - the answer would be guessed.
	}
	const APlayerController* PC = WorldPtr->GetFirstPlayerController();
	const AHUDBase* HUD = PC ? Cast<AHUDBase>(PC->GetHUD()) : nullptr;
	if (!HUD)
	{
		// DELIBERATELY NOT MEMORIZED. At BeginPlay of the units the HUD often does not exist yet;
		// a "no" memorized here would stick for the whole match, and exactly that caused
		// the measured state: all 255 widgets kept running.
		return false;
	}

	HudDrawsHealthbars = HUD->bEnableHealthBars ? 1 : 0;
	return HudDrawsHealthbars == 1;
}

void AMassUnitBase::SetHealthbarWidgetActive(bool bIsActive)
{
	if (!HealthWidgetComp)
	{
		return;
	}
	// Visibility and tick belong together: a visible widget without tick freezes, a
	// ticking one without visibility costs for nothing. Before they were set separately in seven places,
	// and exactly that produced both reported bugs.
	if (HealthWidgetComp->IsVisible() != bIsActive)
	{
		HealthWidgetComp->SetVisibility(bIsActive);
	}
	if (HealthWidgetComp->IsComponentTickEnabled() != bIsActive)
	{
		HealthWidgetComp->SetComponentTickEnabled(bIsActive);
	}
}

bool AMassUnitBase::SwitchHealthbarWidgetToHud()
{
	const bool bHud = DoesHudDrawHealthbars();
	if (bHud && HealthWidgetComp
		&& (HealthWidgetComp->IsVisible() || HealthWidgetComp->IsComponentTickEnabled()))
	{
		HealthWidgetComp->SetVisibility(false);
		HealthWidgetComp->SetComponentTickEnabled(false);
	}
	return bHud;
}

int32 AMassUnitBase::PickCastTurret(const FVector& WorldPoint) const
{
	if (!MassActorBindingComponent || !MassActorBindingComponent->VertexTurrets3D.bEnabled)
	{
		return INDEX_NONE;
	}
	const TArray<FMassVertexTurret3D>& Turrets = MassActorBindingComponent->VertexTurrets3D.Turrets;
	int32 Best = INDEX_NONE;
	double BestDistSq = TNumericLimits<double>::Max();
	for (int32 t = 0; t < FMath::Min(Turrets.Num(), FMassVisualEffectFragment::MaxVertexTurrets3D); ++t)
	{
		if (Turrets[t].TargetFilter == EMassTurretTargetFilter::FlyingOnly)
		{
			continue; // a ground strike
		}
		const double DistSq = FVector::DistSquared(GetVertexTurret3DWorldPivot(t), WorldPoint);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = t;
		}
	}
	return Best;
}

FVector AMassUnitBase::GetVertexTurret3DWorldPivot(int32 TurretIndex) const
{
	if (!MassActorBindingComponent || !MassActorBindingComponent->VertexTurrets3D.Turrets.IsValidIndex(TurretIndex))
	{
		return GetMassActorLocation();
	}
	const FVector Pivot = MassActorBindingComponent->VertexTurrets3D.Turrets[TurretIndex].Pivot;
	return GetMassActorLocation() + GetActorRotation().RotateVector(Pivot);
}

void AMassUnitBase::MulticastAimTurretsAt_Implementation(FVector WorldPoint, float DurationSeconds)
{
	TurretAimOverrideTurret = PickCastTurret(WorldPoint);
	TurretAimOverridePoint = WorldPoint;
	TurretAimOverrideUntil = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0) + FMath::Max(0.f, DurationSeconds);
}

void AMassUnitBase::MulticastSetISMAnimationTable_Implementation(UDataTable* NewTable, float ClipDurationSeconds, bool bSetMuzzle, FVector MuzzleLocation)
{
	if (bSetMuzzle)
	{
		// GetProjectileSpawnLocation reads the tagged component, so the muzzle follows the mode (raised barrel).
		TArray<UActorComponent*> MuzzleComponents = GetComponentsByTag(USceneComponent::StaticClass(), TEXT("ProjectileSpawn"));
		for (UActorComponent* MuzzleComponent : MuzzleComponents)
		{
			if (USceneComponent* Muzzle = Cast<USceneComponent>(MuzzleComponent))
			{
				Muzzle->SetRelativeLocation(MuzzleLocation);
			}
		}
	}
	if (!NewTable)
	{
		return;
	}
	ISMAnimationDataTable = NewTable;
	if (!MassActorBindingComponent)
	{
		return;
	}
	const FMassEntityHandle Entity = MassActorBindingComponent->GetEntityHandle();
	UMassEntitySubsystem* EntitySubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!Entity.IsValid() || !EntitySubsystem)
	{
		return;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityValid(Entity))
	{
		return;
	}
	if (FUnitAnimationFragment* AnimFrag = EntityManager.GetFragmentDataPtr<FUnitAnimationFragment>(Entity))
	{
		AnimFrag->ISMAnimationDataTable = NewTable;
		AnimFrag->ClipDurationOverride = FMath::Max(0.f, ClipDurationSeconds);
		// "Never written": the processor writes the new clip at once and fully blended (no cross fade - a mode
		// clip starts in the pose the previous one ended in).
		AnimFrag->LastProcessedState = UnitData::None;
	}
}

void AMassUnitBase::BeginPlay()
{
	// Before Super: the Blueprint BeginPlay (inside Super) registers the unit with Mass, and the additional
	// ISM must be known by then. The server writes the replicated settings, which RegisterVisualsToMass
	// applies on server and clients.
	InitializeNamedAdditionalISMs();
	if (CastOscillation.bEnabled && !CastOscillation.bVertexInMainMesh && ISMComponent
		&& ISMComponent->NumCustomDataFloats >= CastOscillation.VertexCustomDataIndex + 3)
	{
		// Units placed in a level keep the struct value they were saved with. A building whose separate ring ISM was
		// merged into the main mesh still says "separate ISM" there, finds no component of that name and its ring
		// never moved (reported 01.12.2026). No such component + enough custom data floats = the part is in the mesh.
		bool bNamedISMExists = false;
		TInlineComponentArray<UInstancedStaticMeshComponent*> NamedCandidates(this);
		for (const UInstancedStaticMeshComponent* Candidate : NamedCandidates)
		{
			if (Candidate && Candidate != ISMComponent && Candidate->GetFName() == CastOscillation.ISMComponentName)
			{
				bNamedISMExists = true;
				break;
			}
		}
		if (!bNamedISMExists)
		{
			CastOscillation.bVertexInMainMesh = true;
		}
	}
	if (CastOscillation.bEnabled && CastOscillation.bVertexInMainMesh)
	{
		// The part lives in the main mesh: the processor writes custom data instead of moving an ISM.
		if (HasAuthority())
		{
			Rep_VE_CastOscAxis = CastOscillation.MoveAxis.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
			Rep_VE_CastOscSwingDegrees = CastOscillation.SwingDegrees;
			Rep_VE_CastOscSwingCycles = CastOscillation.SwingCyclesPerSecond;
			MulticastCastOscillateISM_Implementation(ISMComponent, CastOscillation.TopOffsetZ, CastOscillation.LowOffsetZ,
				CastOscillation.CyclesPerSecond, CastOscillation.FollowSpeed, true, CastOscillation.YawDegreesPerSecond);
		}
	}
	else if (CastOscillation.bEnabled)
	{
		TInlineComponentArray<UInstancedStaticMeshComponent*> ISMs(this);
		for (UInstancedStaticMeshComponent* Candidate : ISMs)
		{
			if (Candidate && Candidate != ISMComponent && Candidate->GetFName() == CastOscillation.ISMComponentName)
			{
				InitializeAdditionalISM(Candidate);
				if (HasAuthority())
				{
					Rep_VE_CastOscAxis = CastOscillation.MoveAxis.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
					Rep_VE_CastOscSwingDegrees = CastOscillation.SwingDegrees;
					Rep_VE_CastOscSwingCycles = CastOscillation.SwingCyclesPerSecond;
					MulticastCastOscillateISM_Implementation(Candidate, CastOscillation.TopOffsetZ, CastOscillation.LowOffsetZ,
						CastOscillation.CyclesPerSecond, CastOscillation.FollowSpeed, true, CastOscillation.YawDegreesPerSecond);
				}
				break;
			}
		}
	}

	Super::BeginPlay();

	SwitchHealthbarWidgetToHud();

	// A mesh that is not drawn does not need to evaluate a pose either.
	//
	// VisibilityBasedAnimTickOption was nowhere in the project, so it was on the default value
	// AlwaysTickPoseAndRefreshBones: the animation kept running every frame also for the hidden SKM of
	// ISM units. Measured on 17.09.2026: 255 SkeletalMeshComponent ticks
	// out of 816 ticks in total, for meshes nobody sees.
	//
	// RISK, deliberately kept switchable: whoever needs bones of a NOT drawn unit
	// - e.g. a socket that shoots from off-screen - then gets
	// stale poses. Hence bOnlyTickPoseWhenRendered as a switch and not as a law.
	if (USkeletalMeshComponent* Skeleton = GetMesh())
	{
		if (!bUseSkeletalMovement)
		{
			// The unit is drawn via ISM - the skeleton is pure legacy on the actor.
			//
			// Switch it off entirely instead of only saving the pose: without bUseSkeletalMovement nobody
			// reads a bone position any more, GetMassActorLocation and GetMassActorRotation get
			// their values straight from the transform fragment. That removes the complete
			// SkeletalMeshComponent tick and not only its expensive part.
			//
			// Measured on 17.09.2026: 255 of 816 ticks went to these components.
			Skeleton->SetComponentTickEnabled(false);
			Skeleton->PrimaryComponentTick.bStartWithTickEnabled = false;
			Skeleton->VisibilityBasedAnimTickOption =
				EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
			Skeleton->bNoSkeletonUpdate = true;
			Skeleton->SetComponentTickInterval(0.f);
		}
		else if (bOnlyTickPoseWhenRendered)
		{
			// Skeletally drawn units keep their tick but only evaluate the pose
			// when they are really in view.
			Skeleton->VisibilityBasedAnimTickOption =
				EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
		}
	}
}

void AMassUnitBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
}

void AMassUnitBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bMassVisualsRegistered = false;

	if (UUnitVisualManager* VisualManager = GetWorld() ? GetWorld()->GetSubsystem<UUnitVisualManager>() : nullptr)
	{
		if (MassActorBindingComponent)
		{
			FMassEntityHandle EntityHandle = MassActorBindingComponent->GetEntityHandle();
			if (EntityHandle.IsValid())
			{
				VisualManager->RemoveUnitVisual(EntityHandle);
			}
		}

		// Entity-INDEPENDENT fallback: free any pooled instance recorded for this actor directly, so a
		// destroyed actor never leaves a visible orphan even if its Mass entity was already gone / the
		// handle was Reset() (the RemoveUnitVisual above no-ops once the entity is inactive). The Owner
		// guard inside ReleaseInstanceDirect makes this harmless when the entity path already freed it.
		for (const FCachedPooledVisual& Cached : CachedPooledVisuals)
		{
			if (Cached.TargetISM.IsValid() && Cached.InstanceIndex != INDEX_NONE)
			{
				VisualManager->ReleaseInstanceDirect(Cached.TargetISM.Get(), Cached.InstanceIndex, this);
			}
		}
		CachedPooledVisuals.Empty();
	}

	// Stop any pending rotation/movement timers for static meshes/niagara
	GetWorldTimerManager().ClearTimer(StaticMeshRotateTimerHandle);
	GetWorldTimerManager().ClearTimer(StaticMeshYawFollowTimerHandle);
	ActiveStaticMeshTweens.Empty();
	ActiveYawFollows.Empty();

	GetWorldTimerManager().ClearTimer(StaticMeshMoveTimerHandle);
	ActiveStaticMeshMoveTweens.Empty();

	// Stop any pending scaling timers
	GetWorldTimerManager().ClearTimer(StaticMeshScaleTimerHandle);
	ActiveStaticMeshScaleTweens.Empty();

	// Remove our specific instance from the component when the actor is destroyed
	if (InstanceIndex != INDEX_NONE && ISMComponent)
	{
		// Set scale to 0 instead of RemoveInstance to avoid shifting indices for other entities
		FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
		ISMComponent->UpdateInstanceTransform(InstanceIndex, HiddenTransform, true, true, true);
		InstanceIndex = INDEX_NONE; // Reset the index
	}

	Super::EndPlay(EndPlayReason);
}
