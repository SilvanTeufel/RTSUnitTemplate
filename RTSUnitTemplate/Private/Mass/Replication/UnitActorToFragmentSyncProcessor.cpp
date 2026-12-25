// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/Replication/UnitActorToFragmentSyncProcessor.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/EffectArea.h"
#include "MassExecutionContext.h"
#include "MassReplicationFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/UnitNavigationFragments.h"
#include "Mass/Signals/MySignals.h"                 // UnitSignals::* used by the PlaceholderSignal refresh
#include "Mass/MassUnitVisualFragments.h"
#include "MassEntitySubsystem.h"
#include "GAS/AttributeSetBase.h"
#include "Engine/StaticMesh.h"
#include "Mass/MassActorBindingComponent.h"
#include "Actors/Waypoint.h"
#include "GameModes/ResourceGameMode.h"
#include "Core/RTSUnitUtils.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Core/RTSLineOfSight.h"
using namespace RTSUnitUtils;

// When a unit is FOLLOWING (FollowUnit set) the client must steer toward the replicated formation position
// (FMassMoveTargetFragment.Center), NOT a stale local move-prediction. A leftover Pred.bHasData=true from an
// earlier move command (whose Pred.Location can never converge to the now-far formation slot) deadlocks the unit
// in place (mover targets the stale Pred forever). When such a stale Pred is detected on a follower we clear
// bHasData so the mover falls back to the live MoveTarget.Center (UnitMovementProcessor steers there when bHasData==false).
static TAutoConsoleVariable<int32> CVarRTS_ClientFollowStalePredClear(
	TEXT("RTS.ClientFollowStalePredClear"), 1,
	TEXT("Client: clear a stale local move-prediction on a following unit so it resumes following the replicated formation position. 0=off."),
	ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientFollowStalePredDist(
	TEXT("RTS.ClientFollowStalePredDist"), 600.f,
	TEXT("Client: if a following unit's Pred.Location is farther than this (cm, 2D) from the replicated MoveTarget.Center, the Pred is treated as stale and cleared."),
	ECVF_Default);


UUnitActorToFragmentSyncProcessor::UUnitActorToFragmentSyncProcessor()
{
	bAutoRegisterWithProcessingPhases = true;
	ExecutionFlags = (int32)EProcessorExecutionFlags::All; // Allow Client and Server execution
	bRequiresGameThreadExecution = true; // we touch AActors
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
}

void UUnitActorToFragmentSyncProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassVisibilityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassVisualEffectFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FEffectAreaImpactFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassPatrolFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAllianceFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.RegisterWithProcessor(*this);
}

void UUnitActorToFragmentSyncProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UUnitActorToFragmentSyncProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitActorToFragmentSyncProcessor);

	
	EntityQuery.ForEachEntityChunk(Context, [&, this](FMassExecutionContext& ChunkContext)
	{
		const TArrayView<FMassActorFragment> ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
		const TArrayView<FMassCombatStatsFragment> CombatStatsList = ChunkContext.GetMutableFragmentView<FMassCombatStatsFragment>();
		const TArrayView<FMassAgentCharacteristicsFragment> CharacteristicsList = ChunkContext.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
		const TArrayView<FMassAIStateFragment> AIStateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
		const TArrayView<FMassVisibilityFragment> VisibilityList = ChunkContext.GetMutableFragmentView<FMassVisibilityFragment>();
		const TArrayView<FMassVisualEffectFragment> VisualEffectList = ChunkContext.GetMutableFragmentView<FMassVisualEffectFragment>();
		const TArrayView<FEffectAreaImpactFragment> ImpactList = ChunkContext.GetMutableFragmentView<FEffectAreaImpactFragment>();
		const TArrayView<FMassPatrolFragment> PatrolList = ChunkContext.GetMutableFragmentView<FMassPatrolFragment>();
		const TArrayView<FMassMoveTargetFragment> MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
		const TArrayView<FMassAITargetFragment> AITargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();
		const TArrayView<FMassAllianceFragment> AllianceList = ChunkContext.GetMutableFragmentView<FMassAllianceFragment>();
		const TArrayView<FTransformFragment> TransformList = ChunkContext.GetMutableFragmentView<FTransformFragment>();

		for (int32 EntityIndex = 0; EntityIndex < ChunkContext.GetNumEntities(); ++EntityIndex)
		{
			AActor* Actor = ActorList[EntityIndex].GetMutable();
			if (!Actor) continue;

			if (const AUnitBase* Unit = Cast<AUnitBase>(Actor))
			{
				if (CombatStatsList.Num() > 0) SyncCombatStats(*Unit, CombatStatsList[EntityIndex]);
				if (CharacteristicsList.Num() > 0) SyncCharacteristics(*Unit, CharacteristicsList[EntityIndex]);
				if (AIStateList.Num() > 0 && CombatStatsList.Num() > 0) SyncAIState(*Unit, AIStateList[EntityIndex], CombatStatsList[EntityIndex]);
				if (MoveTargetList.Num() > 0) SyncMoveTarget(*Unit, MoveTargetList[EntityIndex]);
				if (AITargetList.Num() > 0) SyncAITarget(*Unit, AITargetList[EntityIndex], EntityManager);
				if (VisibilityList.Num() > 0) SyncVisibility(*Unit, VisibilityList[EntityIndex]);
				if (VisualEffectList.Num() > 0) SyncVisualEffect(*Unit, VisualEffectList[EntityIndex],
					CharacteristicsList.Num() > 0 ? &CharacteristicsList[EntityIndex] : nullptr);
				if (AllianceList.Num() > 0) AllianceList[EntityIndex].AlliedTeamsMask = Unit->AlliedTeamsMask;
				
				// FIX: access via EntityManager for optional fragments
				FMassEntityHandle EntityHandle = ChunkContext.GetEntity(EntityIndex);

				// Animation gate (runs on client AND server): mirror StopMovement into a dedicated
				// StopAnimation tag, EXCEPT when the actor opts in via CanAnimate. The anim processor
				// excludes StopAnimation, so a stationary building (StopMovement) with CanAnimate=true still
				// animates while movement/avoidance stay locked (StopMovement itself is untouched). Guarded so
				// a tag command is only queued on an actual change.
				{
					const bool bHasStopMove = DoesEntityHaveTag(EntityManager, EntityHandle, FMassStateStopMovementTag::StaticStruct());
					const bool bWantStopAnim = bHasStopMove && !Unit->CanAnimate;
					const bool bHasStopAnim = DoesEntityHaveTag(EntityManager, EntityHandle, FMassStateStopAnimationTag::StaticStruct());
					if (bWantStopAnim && !bHasStopAnim)
						Context.Defer().AddTag<FMassStateStopAnimationTag>(EntityHandle);
					else if (!bWantStopAnim && bHasStopAnim)
						Context.Defer().RemoveTag<FMassStateStopAnimationTag>(EntityHandle);
				}

				if (FMassPatrolFragment* PatrolFrag = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(EntityHandle))
				{
					SyncPatrol(*Unit, *PatrolFrag, EntityManager, EntityHandle);
				}

				// Follow the patrol target rolled by the server on the client.
				//
				// UPatrolRandomStateProcessor runs with `Server | Standalone`, so on the client
				// NOBODY processes the PatrolRandom tag - the unit stays put. It
				// has everything there except the target (measured on 14.09.2026: state, NextWaypoint
				// and TargetWaypointLocation were completely there).
				//
				// Rolling the point here would be wrong: server and client would walk to
				// different places. The server chooses it in SetNewRandomPatrolTarget and
				// stores it on AMassUnitBase::PatrolTargetLocation; here it is only followed.
				//
				// Only on change: MoveTarget.CreateNewAction restarts the movement, and doing
				// that every tick makes a unit start over endlessly.
				if (MoveTargetList.Num() > 0 && AIStateList.Num() > 0 && CombatStatsList.Num() > 0)
				{
					SyncClientPatrolTarget(*Unit, MoveTargetList[EntityIndex],
						AIStateList[EntityIndex], CombatStatsList[EntityIndex]);
				}

				if (FMassWorkerStatsFragment* WorkerStats = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(EntityHandle))
				{
					if (Unit->IsWorker)
					{
						WorkerStats->BaseAvailable = IsValid(Unit->Base) && (Unit->Base->GetUnitState() != UnitData::Dead);
					}
				}
			
			}
			else if (const AEffectArea* Area = Cast<AEffectArea>(Actor))
			{
				if (ImpactList.Num() > 0)
				{
					SyncEffectArea(*Area, ImpactList[EntityIndex], 
						CombatStatsList.Num() > 0 ? &CombatStatsList[EntityIndex] : nullptr, 
						CharacteristicsList.Num() > 0 ? &CharacteristicsList[EntityIndex] : nullptr, 
						TransformList.Num() > 0 ? &TransformList[EntityIndex] : nullptr);
				}
			}
		}
	});
}

void UUnitActorToFragmentSyncProcessor::SyncCombatStats(const AUnitBase& Unit, FMassCombatStatsFragment& Stats)
{
	// TeamId is a replicated actor property (not a GAS attribute) and can always be synced.
	Stats.TeamId = Unit.TeamId;

	// Only import GAS-derived stats once the AbilitySystem attributes have actually replicated/
	// initialized. On clients GetHealth()/GetMaxHealth() transiently return 0 right after spawn
	// (before the GAS attributes replicate). Writing that 0 into the fragment makes
	// MainStateProcessor::ExecuteClient wrongly flag the still-alive unit as Dead, which then
	// stomps the replicated CanBeSelected (-> not selectable) and hides it (-> broken animation).
	// GetMaxHealth() <= 0 is the reliable "GAS not yet initialized" indicator; on the server the
	// attributes are always initialized so this guard is a no-op there. A legitimate death (Health
	// drops to 0 while MaxHealth stays > 0) still passes through unchanged.
	if (Unit.Attributes && Unit.Attributes->GetMaxHealth() > 0.f)
	{
		Stats.Health = Unit.Attributes->GetHealth();
		Stats.Shield = Unit.Attributes->GetShield();
		Stats.MaxHealth = Unit.Attributes->GetMaxHealth();
		Stats.MaxShield = Unit.Attributes->GetMaxShield();

		Stats.AttackDamage = Unit.Attributes->GetAttackDamage();
		// == the Range attribute, except while AirProjectileGroundBomb chases a low ground target.
		Stats.AttackRange = Unit.GetEffectiveAttackRange();
		Stats.RunSpeed = Unit.Attributes->GetRunSpeed();
		Stats.Armor = Unit.Attributes->GetArmor();
		Stats.MagicResistance = Unit.Attributes->GetMagicResistance();
	}

	Stats.PauseDuration = Unit.PauseDuration;
	Stats.AttackDuration = Unit.AttackDuration;
	Stats.bPlayRateRunTimeCalculation = Unit.PlayRateRunTimeCalculation;
	Stats.SpawnProjectileAtPercentage = Unit.SpawnProjectileAtPercentage;

	if (const AAbilityUnit* AbilityUnit = Cast<AAbilityUnit>(&Unit))
	{
		Stats.ContinuousAttackDuration = AbilityUnit->ContinuousAttackDuration;
	}

	// AirGroundAttackMode: melee or projectile depending on the current target (Default = UseProjectile).
	Stats.bUseProjectile = Unit.UsesProjectileAgainstCurrentTarget();
	Stats.bRequiresLineOfSight = URTSLineOfSightSubsystem::UnitRequiresLineOfSight(Unit, Unit.MassActorBindingComponent);
	Stats.CastTime = Unit.CastTime;
	Stats.IsInitialized = Unit.IsInitialized;
	Stats.bIsInitializedOnClient = true;
	// Null-guarded: SyncAIState guards the identical access, this one used to dereference blind.
	if (Unit.MassActorBindingComponent)
	{
		Stats.bCanMoveWhileAttacking = Unit.MassActorBindingComponent->CanMoveWhileAttacking;
		// Safe to overwrite unconditionally now: the "attacked -> see further" boost no longer scales
		// these fields (it is the separate FMassAIStateFragment::DetectionBonusRadius), so this
		// per-tick rewrite cannot erase it any more. It used to, which is why the old boost never worked.
		Stats.SightRadius = Unit.MassActorBindingComponent->SightRadius;
		Stats.LoseSightRadius = Unit.MassActorBindingComponent->LoseSightRadius;
	}
}

void UUnitActorToFragmentSyncProcessor::SyncCharacteristics(const AUnitBase& Unit, FMassAgentCharacteristicsFragment& Characteristics)
{
	// Mirror invulnerability into the fragment so Mass processors see it without touching
	// the actor. The damage guard itself sits in the attribute set.
	Characteristics.bIsInvulnerable = Unit.bIsInvulnerable;

	bool bFlyParamChanged = false;
	// GetEffectiveFlyHeight == FlyHeight unless AirGroundAttackMode lowers the unit onto a ground target;
	// HandleGroundAndHeight interpolates Z towards it, so the descent is smooth.
	const float EffectiveFlyHeight = Unit.GetEffectiveFlyHeight();
	if (Characteristics.FlyHeight != EffectiveFlyHeight)
	{
		Characteristics.FlyHeight = EffectiveFlyHeight;
		bFlyParamChanged = true;
	}

	if (Characteristics.bIsFlying != Unit.IsFlying)
	{
		Characteristics.bIsFlying = Unit.IsFlying;
		bFlyParamChanged = true;
	}

	if (bFlyParamChanged)
	{
		// When flight parameters change (especially important on the client),
		// we have to recompute the visual position if it is a building.
		// For units that move, the MovementProcessor/PlacementProcessor does it anyway.
		// But buildings have StopMovement and would otherwise never be touched again.
		if (!Unit.CanMove)
		{
			FVector FinalLoc = Characteristics.PositionedTransform.GetLocation();
			const float NewZ = Characteristics.bIsFlying ? (Characteristics.LastGroundLocation + Characteristics.FlyHeight) : (Characteristics.LastGroundLocation + Characteristics.CapsuleHeight);
			
			if (!FMath::IsNearlyEqual(FinalLoc.Z, NewZ))
			{
				FinalLoc.Z = NewZ;
				Characteristics.PositionedTransform.SetLocation(FinalLoc);
				Characteristics.bTransformDirty = true;
			}
		}
	}
	
	Characteristics.bCanOnlyAttackFlying = Unit.CanOnlyAttackFlying;
	Characteristics.bCanOnlyAttackGround = Unit.CanOnlyAttackGround;
	Characteristics.bCanDetectInvisible = Unit.CanDetectInvisible;
	const FVector CurrentActorScale = Unit.GetActorScale3D();
	
	if (!Characteristics.Scale.Equals(CurrentActorScale, 0.001f))
	{
		Characteristics.Scale = CurrentActorScale;
		Characteristics.PositionedTransform.SetScale3D(CurrentActorScale);
		Characteristics.bTransformDirty = true;
	}
}

void UUnitActorToFragmentSyncProcessor::SyncAIState(const AUnitBase& Unit, FMassAIStateFragment& AIState, FMassCombatStatsFragment& CombatStats)
{
	AIState.CanAttack = Unit.CanAttack;
	AIState.CanMove = Unit.CanMove;
	AIState.HoldPosition = Unit.bHoldPosition;

	// CLIENT: refresh the (non-replicated) PlaceholderSignal from the REPLICATED UnitStatePlaceholder.
	// The fragment value is seeded exactly once (UnitClientTagSyncProcessor::HandleUnitSpawned ->
	// AMassUnitBase::SwitchEntityTagByState), so a resume-state the SERVER assigned (patrol, worker job,
	// repair) never reaches the client, and ChaseStateProcessor::SwitchToPlaceholderState,
	// PauseStateProcessor::ClientExecute and CastingStateProcessor::HandleClientSetToPlaceholder then all
	// fall through to Idle. Client-only guard, so server, listen-server host and standalone are untouched.
	//
	// A fragment that already says Run is NEVER overwritten: the server move paths write only the
	// FRAGMENT and leave the replicated enum at the unit's OLD job for the whole move, so adopting it per
	// tick would delete the predicted Run and the unit would stop instead of resuming. This mirrors the
	// bSuppressWorkerStomp rule in ApplyReplicatedTagBits ("a fresh client move command beats a stale
	// replicated job"). It needs no timer: URunStateProcessor::SwitchToIdleState clears the Run on
	// arrival, releasing the guard.
	if (!Unit.HasAuthority() && AIState.PlaceholderSignal != UnitSignals::Run)
	{
		FName Mapped = NAME_None;
		switch (Unit.UnitStatePlaceholder)
		{
		case UnitData::Run:                    Mapped = UnitSignals::Run; break;
		case UnitData::PatrolRandom:           Mapped = UnitSignals::PatrolRandom; break;
		case UnitData::PatrolIdle:             Mapped = UnitSignals::PatrolIdle; break;
		case UnitData::GoToBase:               Mapped = UnitSignals::GoToBase; break;
		case UnitData::GoToBuild:              Mapped = UnitSignals::GoToBuild; break;
		case UnitData::Build:                  Mapped = UnitSignals::Build; break;
		case UnitData::GoToResourceExtraction: Mapped = UnitSignals::GoToResourceExtraction; break;
		case UnitData::ResourceExtraction:     Mapped = UnitSignals::ResourceExtraction; break;
		case UnitData::GoToRepair:             Mapped = UnitSignals::GoToRepair; break;
		case UnitData::Repair:                 Mapped = UnitSignals::Repair; break;
		default: break; // Idle / Patrol (the property default) / unmapped: keep the locally derived value
		}
		if (!Mapped.IsNone() && Mapped != AIState.PlaceholderSignal)
		{
			AIState.PlaceholderSignal = Mapped;
		}
	}

	// SightRadius / LoseSightRadius are synced once, in SyncCombatStats (which runs just before this for
	// every entity that has both fragments). The duplicate write that used to live here was gated on
	// bHasExtendedLoseSight to protect the old sight boost - a guard that never worked, because the
	// unguarded copy in SyncCombatStats had already overwritten the values in the same pass.
}

void UUnitActorToFragmentSyncProcessor::SyncMoveTarget(const AUnitBase& Unit, FMassMoveTargetFragment& MoveTarget)
{
	MoveTarget.SlackRadius = Unit.MovementAcceptanceRadius;
}

void UUnitActorToFragmentSyncProcessor::SyncAITarget(const AUnitBase& Unit, FMassAITargetFragment& AITarget, FMassEntityManager& EntityManager)
{
	// On Client, we sync the replicated FollowUnit from the Actor to the Mass Fragment
	if (!Unit.HasAuthority())
	{
		if (Unit.FollowUnit && Unit.FollowUnit->MassActorBindingComponent)
		{
			FMassEntityHandle TargetHandle = Unit.FollowUnit->MassActorBindingComponent->GetMassEntityHandle();
			if (EntityManager.IsEntityActive(TargetHandle))
			{
				AITarget.FriendlyTargetEntity = TargetHandle;
				AITarget.LastKnownFriendlyLocation = Unit.FollowUnit->GetActorLocation();
				AITarget.bFollowEngagesEnemies = Unit.bFollowAttacks;
			}
		}
		else
		{
			AITarget.FriendlyTargetEntity.Reset();
		}
	}
}

void UUnitActorToFragmentSyncProcessor::SyncVisibility(const AUnitBase& Unit, FMassVisibilityFragment& Visibility)
{
	if (Unit.Attributes)
	{
		Visibility.LastHealth = Unit.Attributes->GetHealth();
		Visibility.LastShield = Unit.Attributes->GetShield();
	}
}

void UUnitActorToFragmentSyncProcessor::SyncVisualEffect(const AUnitBase& Unit, FMassVisualEffectFragment& VisualEffect,
                                                         const FMassAgentCharacteristicsFragment* Characteristics)
{
	const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(&Unit);
	if (!MassUnit) return;

	VisualEffect.bPulsateEnabled = (MassUnit->Rep_VE_ActiveEffects & (1 << 0)) != 0;
	VisualEffect.PulsateMinScale = MassUnit->Rep_VE_PulsateMinScale;
	VisualEffect.PulsateMaxScale = MassUnit->Rep_VE_PulsateMaxScale;
	VisualEffect.PulsateHalfPeriod = MassUnit->Rep_VE_PulsateHalfPeriod;

	VisualEffect.bRotationEnabled = (MassUnit->Rep_VE_ActiveEffects & (1 << 1)) != 0;
	VisualEffect.RotationAxis = MassUnit->Rep_VE_RotationAxis;
	VisualEffect.RotationDegreesPerSecond = MassUnit->Rep_VE_RotationDegreesPerSecond;

	VisualEffect.bOscillationEnabled = (MassUnit->Rep_VE_ActiveEffects & (1 << 2)) != 0;
	if (const AConstructionUnit* ConstructionUnit = Cast<AConstructionUnit>(MassUnit))
	{
		VisualEffect.OscillationOffsetA = ConstructionUnit->Rep_VE_OscillationOffsetA;
		VisualEffect.OscillationOffsetB = ConstructionUnit->Rep_VE_OscillationOffsetB;
		VisualEffect.OscillationCyclesPerSecond = ConstructionUnit->Rep_VE_OscillationCyclesPerSecond;

		// Keep the optional DronePlane template reference current (assigned locally per machine via
		// SetDronePlaneISM). Set outside the one-time drone-init block so it tracks late assignment.
		VisualEffect.DronePlaneTemplateISM = ConstructionUnit->DronePlaneISM;
		VisualEffect.bDronePlaneFlicker = ConstructionUnit->bDronePlaneFlicker;
		VisualEffect.DronePlaneFlickerSpeed = ConstructionUnit->DronePlaneFlickerSpeed;
		VisualEffect.MaxDronePlaneScale = ConstructionUnit->MaxDronePlaneScale;

		// Auto-fit the DronePlane projection to the WorkArea, mirroring the construction-unit fit
		// (NewScale * 2 * ScaleConstructionUnit, see BuildStateProcessor). The drone actor itself is not
		// scaled, so the plane needs its own scale factor; computing it here keeps server and client in
		// step. Runs every sync (outside the one-time init block) so it tracks late ISM/area assignment.
		if (ConstructionUnit->DronePlaneISM && ConstructionUnit->WorkArea && ConstructionUnit->WorkArea->Mesh)
		{
			if (const UStaticMesh* PlaneMesh = ConstructionUnit->DronePlaneISM->GetStaticMesh())
			{
				const FVector MeshSize = PlaneMesh->GetBoundingBox().GetSize();
				// World-space bounds on purpose (NOT CalcBounds(GetRelativeTransform()) as the canonical
				// unit fit uses): the plane is a child of the DRONE entity, so the WorkArea actor's scale
				// never enters the plane's final transform â€” we must size against the WorkArea's actual
				// world footprint or a runtime-scaled WorkArea (Multicast_SetScale) would mismatch.
				const FVector AreaSize = ConstructionUnit->WorkArea->Mesh->Bounds.GetBox().GetSize();

				if (MeshSize.X > KINDA_SMALL_NUMBER && MeshSize.Y > KINDA_SMALL_NUMBER &&
					AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
				{
					const float Margin = 0.98f;
					const float ScaleX = (AreaSize.X * Margin) / MeshSize.X;
					const float ScaleY = (AreaSize.Y * Margin) / MeshSize.Y;
					float Uniform = FMath::Max(FMath::Min(ScaleX, ScaleY), 0.1f);
					// Cap how large the projection may grow to fit the WorkArea.
					Uniform = FMath::Min(Uniform, ConstructionUnit->MaxDronePlaneScale);
					VisualEffect.DronePlaneScale =
						FVector(Uniform, Uniform, Uniform) * 2.f * ConstructionUnit->WorkArea->ScaleConstructionUnit;
				}
			}
		}

		// DRONE ANCHOR ANEW EVERY SYNC, IN THE DRAWING FRAME (02.10.2026).
		//
		// The drone is drawn relative to CharFrag.PositionedTransform (MassUnitPlacementProcessor:
		// CurrentRelativeTransform * PositionedTransform). But the anchor was converted against the ACTOR
		// transform, and only once at the first sync. On the client the two differ in Z
		// or the WorkArea does not exist yet at the first sync - the drone flew clearly lower there.
		if (ConstructionUnit->DroneBehavior && VisualEffect.bDroneEnabled && Characteristics)
		{
			// Height from the GROUND UNDER THE CONSTRUCTION SITE (LastGroundLocation), not from the position of the
			// WorkArea: it does not replicate its movement (SetReplicateMovement(false)) and on the
			// client stays at the old, lower spot after a server-side move - with it as anchor
			// the drone sank into the ground on the client. XY is the construction site itself, it sits centred.
			//
			// ONLY POSITIVE OFFSETS: the existing negative DroneVerticalOffset values (-150 to -700)
			// compensated for the old anchor, which mixed actor and Mass transform and therefore was
			// too high by the capsule height of the site on the server. Computed against the ground they pulled
			// the drone below the surface (measured 02.10.2026: WeltZ 387 at ground 512).
			const AWorkArea* AnchorWA = ConstructionUnit->WorkArea;
			const FVector ConstructionSitesLocation = Characteristics->PositionedTransform.GetLocation();
			const FVector AnchorWorldPos(ConstructionSitesLocation.X, ConstructionSitesLocation.Y,
				Characteristics->LastGroundLocation + (AnchorWA ? FMath::Max(0.f, AnchorWA->DroneVerticalOffset) : 0.f));
			VisualEffect.DroneOrbitCenter = Characteristics->PositionedTransform.InverseTransformPosition(AnchorWorldPos);
		}

		if (ConstructionUnit->DroneBehavior && !VisualEffect.bDroneEnabled)
		{
			VisualEffect.bDroneEnabled = true;
			VisualEffect.DroneStage = 0;
			VisualEffect.DroneTimer = 0.f;
			VisualEffect.DroneCurrentAngle = 0.f;

			// Local calculation of the parameters (building height, radius, center)
			AWorkArea* WA = ConstructionUnit->WorkArea;
			if (WA && WA->Mesh)
			{
				// Per-build-site override: when the WorkArea mesh bounds are taller than the finished
				// building, DroneBuildingHeightOverride lets the designer pin the drone's scan height to
				// the real building height so it doesn't float too high. 0 = use the mesh bounds.
				VisualEffect.DroneBuildingHeight = (WA->DroneBuildingHeightOverride > 0.f)
					? WA->DroneBuildingHeightOverride
					: WA->Mesh->Bounds.BoxExtent.Z * 2.f;

				FVector BoxExtent = WA->Mesh->Bounds.BoxExtent;
				FVector ActorScale = Unit.GetActorScale3D();
                
				float ScaledX = BoxExtent.X * ActorScale.X;
				float ScaledY = BoxExtent.Y * ActorScale.Y;
                
				float WorldRadiusX = ScaledX + ConstructionUnit->DroneMeshSafetyBuffer;
				float WorldRadiusY = ScaledY + ConstructionUnit->DroneMeshSafetyBuffer;
                
				if (ActorScale.X > KINDA_SMALL_NUMBER)
					VisualEffect.DroneOrbitRadius.X = WorldRadiusX / ActorScale.X;
				else
					VisualEffect.DroneOrbitRadius.X = WorldRadiusX;

				if (ActorScale.Y > KINDA_SMALL_NUMBER)
					VisualEffect.DroneOrbitRadius.Y = WorldRadiusY / ActorScale.Y;
				else
					VisualEffect.DroneOrbitRadius.Y = WorldRadiusY;

				// Anchor the drone's height reference to the building BASE, not the WorkArea pivot. A
				// centered mesh pivot sits at mid-height, which confines every (strictly positive)
				// DroneOffset.Z to the upper half and above. Using the bottom of the mesh bounds makes
				// DroneOffset.Z == 0 correspond to the ground, so the [0, BuildingHeight] band spans the
				// actual building. Pivot-independent (works whatever the authored mesh pivot).
				// DroneVerticalOffset (per WorkArea) nudges the whole band up(+)/down(-) for fine-tuning.
				FVector WALocation = WA->GetActorLocation();
				const float BaseWorldZ = WA->Mesh->Bounds.Origin.Z - WA->Mesh->Bounds.BoxExtent.Z + WA->DroneVerticalOffset;
				const FVector AnchorWorld(WALocation.X, WALocation.Y, BaseWorldZ);
				VisualEffect.DroneOrbitCenter = Unit.GetActorTransform().InverseTransformPosition(AnchorWorld);
			}
            
			// Copy BP defaults from the actor
			VisualEffect.DroneOrbitSpeed = ConstructionUnit->DroneOrbitSpeed;
			VisualEffect.DroneRotationSpeed = ConstructionUnit->DroneRotationSpeed;
			VisualEffect.DroneInterpSpeed = ConstructionUnit->DroneInterpSpeed;
			VisualEffect.DroneAscentSpeed = ConstructionUnit->DroneAscentSpeed;
			VisualEffect.DroneSpawnHeight = ConstructionUnit->DroneSpawnHeight;
			VisualEffect.DroneSpawnPitch = ConstructionUnit->DroneSpawnPitch;
            
			// Initial Target Height (Stage 0: Fly down)
			VisualEffect.DroneTargetHeight = VisualEffect.DroneBuildingHeight * 0.5f;

			// Drone scale compensation
			FVector ActorScale = Unit.GetActorScale3D();
			if (!ActorScale.IsNearlyZero())
			{
				VisualEffect.DroneBaseScale = FVector(1.0f / ActorScale.X, 1.0f / ActorScale.Y, 1.0f / ActorScale.Z);
			}
			else
			{
				VisualEffect.DroneBaseScale = FVector::OneVector;
			}
		}
		else if (!ConstructionUnit->DroneBehavior)
		{
			VisualEffect.bDroneEnabled = false;
		}
	}

	VisualEffect.bDishRotationEnabled = (MassUnit->Rep_VE_ActiveEffects & (1 << 3)) != 0;
	VisualEffect.DishSpeedMin = MassUnit->Rep_VE_DishSpeedMin;
	VisualEffect.DishSpeedMax = MassUnit->Rep_VE_DishSpeedMax;
	VisualEffect.DishDurationMin = MassUnit->Rep_VE_DishDurationMin;
	VisualEffect.DishDurationMax = MassUnit->Rep_VE_DishDurationMax;
}


void UUnitActorToFragmentSyncProcessor::SyncClientPatrolTarget(const AUnitBase& Unit,
	FMassMoveTargetFragment& MoveTarget, FMassAIStateFragment& StateFrag,
	const FMassCombatStatsFragment& Stats)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	AMassUnitBase* WriteUnit = const_cast<AMassUnitBase*>(Cast<AMassUnitBase>(&Unit));

	// SERVER SIDE: pass out the ACTUAL movement intent, not the point rolled
	// once.
	//
	// CL 433 wrote PatrolTargetLocation in SetNewRandomPatrolTarget - i.e. exactly once, when
	// rolling. Measured on 14.09.2026, however, the two diverge: the server stood
	// motionless for eight seconds with DesiredSpeed=0 and a MoveTarget.Center at a completely
	// different point, while the replicated value still showed the old target. The client ran
	// there, the position sync yanked it back - jitter and endless run animation.
	//
	// The only reliable source is what the server actually does at this moment.
	if (World->GetNetMode() != NM_Client)
	{
		if (WriteUnit && Unit.StoredUnitState == UnitData::PatrolRandom)
		{
			WriteUnit->PatrolTargetLocation = MoveTarget.Center;
			WriteUnit->PatrolDesiredSpeed = MoveTarget.DesiredSpeed.Get();
		}
		return;
	}

	// ONLY in the patrol state. This synchronization exists solely because
	// UPatrolRandomStateProcessor runs with Server|Standalone and nobody processes the
	// PatrolRandom tag on the client. In any OTHER state it has no business.
	//
	// Without this check (measured on 14.09.2026): after a move command the
	// unit was in Zustand=3 (Run), path and prediction correctly pointed at the new target - but
	// MoveTarget.Center was still pulled to the old patrol point here. As soon as the
	// prediction was used up, the client fell back to it and walked back to the waypoint.
	// Worse still: StoredLocation was pulled along, so idle brought it there too.
	if (Unit.StoredUnitState != UnitData::PatrolRandom)
	{
		return;
	}

	const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(&Unit);
	if (!MassUnit || MassUnit->PatrolTargetLocation.IsNearlyZero())
	{
		return;
	}

	// Only apply if the server really chose a new target. CreateNewAction
	// restarts the movement - called every tick the unit would start over endlessly and
	// never arrive.
	if (MoveTarget.Center.Equals(MassUnit->PatrolTargetLocation, 1.f))
	{
		return;
	}

	// Not via UpdateMoveTarget: that carries an ensureMsgf against calls on the client.
	// The same fields, without the server-side navigation check - the target was already
	// chosen on the navmesh by the server.
	const FVector DirectionVec = MassUnit->PatrolTargetLocation - MoveTarget.Center;

	// CreateNewAction is also AUTHORITY-ONLY and triggered an ensure on the
	// client ("This version of SetDesiredAction should only be called on the authority",
	// MassNavigationFragments.cpp:13). The engine has CreateReplicatedAction for exactly this
	// case - same effect, without the authority check, meant for
	// states handed in from outside. That is exactly the case here: the point
	// comes from the server.
	const double NowSeconds = World->GetTimeSeconds();
	MoveTarget.CreateReplicatedAction(EMassMovementAction::Move,
		MoveTarget.GetCurrentActionID() + 1, NowSeconds, NowSeconds);
	if (!DirectionVec.IsNearlyZero())
	{
		MoveTarget.Forward = DirectionVec.GetSafeNormal();
	}
	MoveTarget.Center = MassUnit->PatrolTargetLocation;

	// Take the SERVER's speed, not RunSpeed blanket. If it stands (DesiredSpeed 0),
	// the client has to stand too - otherwise it runs against an abandoned point.
	MoveTarget.DesiredSpeed.Set(MassUnit->PatrolDesiredSpeed);
	MoveTarget.IntentAtGoal = EMassMovementAction::Stand;

	// The home anchor has to move along, otherwise the IdleStateProcessor pulls the unit
	// back to the old point on the next idle.
	StateFrag.StoredLocation = MassUnit->PatrolTargetLocation;
}

void UUnitActorToFragmentSyncProcessor::SyncPatrol(const AUnitBase& Unit, FMassPatrolFragment& PatrolFrag, FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle)
{
	if (!Unit.HasAuthority()) return;
	
	if (Unit.NextWaypoint)
	{
		if (PatrolFrag.TargetWaypointLocation != Unit.NextWaypoint->GetActorLocation())
		{
			PatrolFrag.bLoopPatrol = Unit.NextWaypoint->PatrolCloseToWaypoint;
			PatrolFrag.RandomPatrolMinIdleTime = Unit.NextWaypoint->PatrolCloseMinInterval;
			PatrolFrag.RandomPatrolMaxIdleTime = Unit.NextWaypoint->PatrolCloseMaxInterval;
			PatrolFrag.TargetWaypointLocation = Unit.NextWaypoint->GetActorLocation();
			PatrolFrag.RandomPatrolRadius = (Unit.NextWaypoint->PatrolCloseOffset.X + Unit.NextWaypoint->PatrolCloseOffset.Y) / 2.f;
			PatrolFrag.IdleChance = Unit.NextWaypoint->PatrolCloseIdlePercentage;
		}
	}
}

void UUnitActorToFragmentSyncProcessor::SyncEffectArea(const AEffectArea& Area, FEffectAreaImpactFragment& Impact, FMassCombatStatsFragment* CombatStats, FMassAgentCharacteristicsFragment* Characteristics, FTransformFragment* TransformFragment)
{
	// On the client: wait until the AreaIndex was replicated by the server
	if (!Area.HasAuthority() && Area.AreaIndex == INDEX_NONE)
	{
		return;
	}

	if (!Impact.bIsInitializedOnClient)
	{
		// Safety net: if SetupMassOnEffectArea got through too early (e.g. BaseRadius still 0)
		if (!Area.HasAuthority() && Area.BaseRadius <= 0.1f)
		{
			return; 
		}

		// One-time sync of radii and BP constants
        Impact.StartRadius = Area.StartRadius;
        Impact.EndRadius = Area.EndRadius;
        Impact.BaseRadius = Area.BaseRadius;
        Impact.TimeToEndRadius = Area.TimeToEndRadius;
        Impact.bScaleOnImpact = Area.bScaleOnImpact;
        Impact.bPulsate = Area.bPulsate;
        Impact.bDestroyOnImpact = Area.bDestroyOnImpact;
        Impact.bIsRadiusScaling = Area.bIsRadiusScaling;
        Impact.bScaleMesh = Area.ScaleMesh;
        Impact.IsHealing = Area.IsHealing;

        // Sync Gameplay Effects
        Impact.AreaEffectOne = Area.AreaEffectOne;
        Impact.AreaEffectTwo = Area.AreaEffectTwo;
        Impact.AreaEffectThree = Area.AreaEffectThree;

        // Sync Destruction/Spawn params from Actor/Component
        if (Area.MassBindingComponent)
        {
            Impact.HideActorTime = Area.MassBindingComponent->HideActorTime;
            Impact.DespawnTime = Area.MassBindingComponent->DespawnTime;

            if (Characteristics)
            {
                Characteristics->HideActorTime = Area.MassBindingComponent->HideActorTime;
                Characteristics->DespawnTime = Area.MassBindingComponent->DespawnTime;
            }
        }
        Impact.EarlySpawnTime = Area.EarlySpawnTime;
        Impact.SpawnRandomOffsetMin = Area.SpawnRandomOffsetMin;
        Impact.SpawnRandomOffsetMax = Area.SpawnRandomOffsetMax;

        // Existing syncs
        Impact.StartScaleTime = Area.StartScaleTime;
        Impact.VisualRotationOffset = Area.VisualRotationOffset;
        Impact.TeamId = Area.TeamId;

        if (CombatStats)
        {
            CombatStats->TeamId = Area.TeamId;
            // Note: health is NOT synced since that already happened in InitStats
        }

        if (TransformFragment)
        {
            TransformFragment->GetMutableTransform().SetLocation(Area.GetActorLocation());
            TransformFragment->GetMutableTransform().SetRotation(Area.GetActorRotation().Quaternion());
        }

        Impact.bIsInitializedOnClient = true;

    }

    if (!Area.HasAuthority())
    {
        // Transfer the replicated status from the actor into the fragment
        Impact.bIsScalingAfterImpact = Area.bIsScalingAfterImpact;
        Impact.bImpactScaleTriggered = Area.bImpactScaleTriggered;
        
        // If the scaling has only just started on the client through replication
        if (Impact.bIsScalingAfterImpact && Impact.ImpactScalingElapsedTime == 0.f)
        {
            Impact.RadiusAtImpactStart = Area.RadiusAtImpactStart;
        }
    }

    // Persistent safety check: If the transform is still at 0,0,0 but the actor has moved, re-sync.
    if (TransformFragment)
    {
        FVector FragLoc = TransformFragment->GetTransform().GetLocation();
        FVector ActorLoc = Area.GetActorLocation();
        if (FragLoc.IsNearlyZero() && !ActorLoc.IsNearlyZero())
        {
            TransformFragment->GetMutableTransform().SetLocation(ActorLoc);
            TransformFragment->GetMutableTransform().SetRotation(Area.GetActorRotation().Quaternion());
            
        }
    }
}
