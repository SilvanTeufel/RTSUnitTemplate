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

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UUnitActorToFragmentSyncProcessor im CSV sichtbar.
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
				
				// KORREKTUR: Zugriff Ã¼ber EntityManager fÃ¼r optionale Fragmente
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

				// Das vom Server gewuerfelte Patrouillenziel auf dem Client nachfahren.
				//
				// UPatrolRandomStateProcessor laeuft mit `Server | Standalone`, auf dem Client
				// verarbeitet also NIEMAND das PatrolRandom-Tag - die Einheit bleibt stehen. Sie
				// hat dort alles ausser dem Ziel (am 14.09.2026 gemessen: Zustand, NextWaypoint
				// und TargetWaypointLocation waren vollstaendig da).
				//
				// Den Punkt hier selbst zu wuerfeln waere falsch: Server und Client liefen zu
				// verschiedenen Stellen. Der Server waehlt ihn in SetNewRandomPatrolTarget und
				// legt ihn auf AMassUnitBase::PatrolTargetLocation ab; hier wird nur gefolgt.
				//
				// Nur bei Aenderung: MoveTarget.CreateNewAction startet die Bewegung neu, und das
				// jeden Takt zu tun laesst eine Einheit endlos von vorn losgehen.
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
		Stats.AttackRange = Unit.Attributes->GetRange();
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
	// Unverwundbarkeit ins Fragment spiegeln, damit Mass-Prozessoren sie sehen, ohne den Actor
	// anzufassen. Der Schadenswaechter selbst sitzt im Attributsatz.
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
		// Wenn sich Flugparameter aendern (besonders auf dem Client wichtig),
		// muessen wir die visuelle Position neu berechnen, falls es ein Gebaeude ist.
		// Bei Einheiten, die sich bewegen, macht das der MovementProcessor/PlacementProcessor ohnehin.
		// Aber Gebaeude haben StopMovement und werden sonst nie wieder angefasst.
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

		// DROHNEN-ANKER JEDEN SYNC NEU, IM ZEICHENRAHMEN (02.10.2026).
		//
		// Gezeichnet wird die Drohne relativ zu CharFrag.PositionedTransform (MassUnitPlacementProcessor:
		// CurrentRelativeTransform * PositionedTransform). Der Anker wurde aber gegen die AKTOR-Transform
		// umgerechnet, und das nur einmal beim ersten Sync. Auf dem Client weichen beide in Z voneinander ab
		// bzw. steht die WorkArea beim ersten Sync noch nicht - die Drohne flog dort deutlich niedriger.
		if (ConstructionUnit->DroneBehavior && VisualEffect.bDroneEnabled && Characteristics)
		{
			// Hoehe aus dem BODEN UNTER DER BAUSTELLE (LastGroundLocation), nicht aus der Lage der
			// WorkArea: die repliziert ihre Bewegung nicht (SetReplicateMovement(false)) und steht auf dem
			// Client nach einem serverseitigen Verschieben an der alten, tieferen Stelle - mit ihr als Anker
			// versank die Drohne auf dem Client im Boden. XY ist die Baustelle selbst, sie sitzt mittig.
			//
			// NUR POSITIVE VERSAETZE: die vorhandenen negativen DroneVerticalOffset-Werte (-150 bis -700)
			// waren Ausgleich fuer den alten Anker, der Aktor- und Mass-Transform vermischte und dadurch auf
			// dem Server um die Kapselhoehe der Baustelle zu hoch lag. Gegen den Boden gerechnet zogen sie
			// die Drohne unter die Oberflaeche (gemessen 02.10.2026: WeltZ 387 bei Boden 512).
			const AWorkArea* AnkerWA = ConstructionUnit->WorkArea;
			const FVector BaustellenOrt = Characteristics->PositionedTransform.GetLocation();
			const FVector AnkerWelt(BaustellenOrt.X, BaustellenOrt.Y,
				Characteristics->LastGroundLocation + (AnkerWA ? FMath::Max(0.f, AnkerWA->DroneVerticalOffset) : 0.f));
			VisualEffect.DroneOrbitCenter = Characteristics->PositionedTransform.InverseTransformPosition(AnkerWelt);
		}

		if (ConstructionUnit->DroneBehavior && !VisualEffect.bDroneEnabled)
		{
			VisualEffect.bDroneEnabled = true;
			VisualEffect.DroneStage = 0;
			VisualEffect.DroneTimer = 0.f;
			VisualEffect.DroneCurrentAngle = 0.f;

			// Lokale Berechnung der Parameter (Building Height, Radius, Center)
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
            
			// Kopiere BP Defaults vom Actor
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

	AMassUnitBase* SchreibUnit = const_cast<AMassUnitBase*>(Cast<AMassUnitBase>(&Unit));

	// SERVERSEITE: den TATSAECHLICHEN Bewegungswillen hinausreichen, nicht den einmal
	// ausgewuerfelten Punkt.
	//
	// CL 433 schrieb PatrolTargetLocation in SetNewRandomPatrolTarget - also genau einmal, beim
	// Auswuerfeln. Gemessen am 14.09.2026 laufen die beiden aber auseinander: der Server stand
	// acht Sekunden bewegungslos mit DesiredSpeed=0 und einem MoveTarget.Center auf einem ganz
	// anderen Punkt, waehrend der replizierte Wert weiter das alte Ziel zeigte. Der Client rannte
	// dorthin, der Positionsabgleich riss ihn zurueck - Zappeln und endlose Laufanimation.
	//
	// Die einzige verlaessliche Quelle ist das, was der Server in diesem Moment wirklich tut.
	if (World->GetNetMode() != NM_Client)
	{
		if (SchreibUnit && Unit.StoredUnitState == UnitData::PatrolRandom)
		{
			SchreibUnit->PatrolTargetLocation = MoveTarget.Center;
			SchreibUnit->PatrolDesiredSpeed = MoveTarget.DesiredSpeed.Get();
		}
		return;
	}

	// NUR im Patrouillenzustand. Diese Synchronisierung gibt es allein deshalb, weil
	// UPatrolRandomStateProcessor mit Server|Standalone laeuft und auf dem Client niemand das
	// PatrolRandom-Tag bearbeitet. In jedem ANDEREN Zustand hat sie nichts zu suchen.
	//
	// Ohne diese Pruefung (gemessen am 14.09.2026): nach einem Bewegungsbefehl stand die
	// Einheit auf Zustand=3 (Run), Pfad und Vorhersage zeigten korrekt auf das neue Ziel - aber
	// MoveTarget.Center wurde hier weiter auf den alten Patrouillenpunkt gezogen. Sobald die
	// Vorhersage verbraucht war, fiel der Client darauf zurueck und lief zum Wegpunkt zurueck.
	// Schlimmer noch: StoredLocation wurde mitgezogen, also holte auch der Leerlauf sie dorthin.
	if (Unit.StoredUnitState != UnitData::PatrolRandom)
	{
		return;
	}

	const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(&Unit);
	if (!MassUnit || MassUnit->PatrolTargetLocation.IsNearlyZero())
	{
		return;
	}

	// Nur uebernehmen, wenn der Server wirklich ein neues Ziel gewaehlt hat. CreateNewAction
	// startet die Bewegung neu - jeden Takt aufgerufen liefe die Einheit endlos von vorn los und
	// kaeme nie an.
	if (MoveTarget.Center.Equals(MassUnit->PatrolTargetLocation, 1.f))
	{
		return;
	}

	// Nicht ueber UpdateMoveTarget: das traegt ein ensureMsgf gegen Aufrufe auf dem Client.
	// Dieselben Felder, ohne die serverseitige Navigationspruefung - das Ziel ist bereits vom
	// Server auf dem Navigationsnetz gewaehlt worden.
	const FVector Richtung = MassUnit->PatrolTargetLocation - MoveTarget.Center;

	// CreateNewAction ist ebenfalls AUTORITAETS-ONLY und hat auf dem Client ein ensure
	// ausgeloest ("This version of SetDesiredAction should only be called on the authority",
	// MassNavigationFragments.cpp:13). Die Engine hat fuer genau diesen Fall
	// CreateReplicatedAction - dieselbe Wirkung, ohne die Autoritaetspruefung, gedacht fuer
	// Zustaende die von aussen hereingereicht werden. Genau das ist hier der Fall: der Punkt
	// kommt vom Server.
	const double Jetzt = World->GetTimeSeconds();
	MoveTarget.CreateReplicatedAction(EMassMovementAction::Move,
		MoveTarget.GetCurrentActionID() + 1, Jetzt, Jetzt);
	if (!Richtung.IsNearlyZero())
	{
		MoveTarget.Forward = Richtung.GetSafeNormal();
	}
	MoveTarget.Center = MassUnit->PatrolTargetLocation;

	// Das Tempo des SERVERS uebernehmen, nicht pauschal RunSpeed. Steht er (DesiredSpeed 0),
	// muss der Client auch stehen - sonst rennt er gegen einen aufgegebenen Punkt an.
	MoveTarget.DesiredSpeed.Set(MassUnit->PatrolDesiredSpeed);
	MoveTarget.IntentAtGoal = EMassMovementAction::Stand;

	// Der Heimatanker muss mitwandern, sonst zieht der IdleStateProcessor die Einheit beim
	// naechsten Leerlauf wieder zum alten Punkt zurueck.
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
	// Auf dem Client: Warten, bis der AreaIndex vom Server repliziert wurde
	if (!Area.HasAuthority() && Area.AreaIndex == INDEX_NONE)
	{
		return;
	}

	if (!Impact.bIsInitializedOnClient)
	{
		// Sicherheitsnetz: Falls SetupMassOnEffectArea zu frÃ¼h durchkam (z.B. BaseRadius noch 0)
		if (!Area.HasAuthority() && Area.BaseRadius <= 0.1f)
		{
			return; 
		}

		// Einmaliger Sync der Radien und BP-Konstanten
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
            // Hinweis: Health wird NICHT synchronisiert, da dies bereits in InitStats geschah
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
        // Ãœbertrage den replizierten Status vom Actor in das Fragment
        Impact.bIsScalingAfterImpact = Area.bIsScalingAfterImpact;
        Impact.bImpactScaleTriggered = Area.bImpactScaleTriggered;
        
        // Falls die Skalierung auf dem Client gerade erst durch Replikation gestartet wurde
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
