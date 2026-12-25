// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/Replication/ClientReplicationProcessor.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Mass/Traits/UnitReplicationFragments.h" // FUnitReplicatedTransformFragment::GetServerStillTime (defined below)

// CVARs for ClientReplicationProcessor (client)
static TAutoConsoleVariable<FString> CVarRTS_ClientRunIdleDiag(
	TEXT("RTS.ClientRunIdleDiag"), TEXT(""),
	TEXT("Client: name fragment of units whose replicated Idle bit, move speed and Run/Idle tags are logged every 0.25 s ([RunIdleDiag]). Empty = off."));

static TAutoConsoleVariable<int32> CVarRTS_ClientReplication_EnableCache(
    TEXT("net.RTS.ClientReplication.EnableCache"),
    1,
    TEXT("Enable shared OwnerName->Binding cache to avoid actor scans."),
    ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientReplication_CacheRebuildSeconds(
    TEXT("net.RTS.ClientReplication.CacheRebuildSeconds"),
    1.0f,
    TEXT("Seconds between cache rebuilds when enabled."),
    ECVF_Default);
static TAutoConsoleVariable<int32> CVarRTS_ClientReplication_BudgetPerTick(
    TEXT("net.RTS.ClientReplication.BudgetPerTick"),
    64,
    TEXT("Max reconcile/link/unlink operations per tick on client."),
    ECVF_Default);
// 0=Off, 1=Warn, 2=Verbose
static TAutoConsoleVariable<int32> CVarRTS_ClientReplication_LogLevel(
    TEXT("net.RTS.ClientReplication.LogLevel"),
    0,
    TEXT("Logging level: 0=Off, 1=Warn, 2=Verbose."),
    ECVF_Default);
// Debounce window to wait after last registry chunk before unlinking missing entities
static TAutoConsoleVariable<float> CVarRTS_ClientReplication_UnlinkDebounceSeconds(
    TEXT("net.RTS.ClientReplication.UnlinkDebounceSeconds"),
    0.10f,
    TEXT("Seconds to wait after the registry changes before executing unlink reconciliation."),
    ECVF_Default);

// #2b context-aware reconciliation softening: in a tight/dense spot (FMassSoftAvoidanceTag present) gently
// reduce the correction gain Kp and widen the tolerance so the reconciler pulls a moving unit back LESS hard
// while local crowd avoidance jostles it -> less corner/curve micro-fighting. Faded (CornerSoftenWeight) to
// avoid Kp flicker from the per-tick tag toggling; skipped within the command grace window.
static TAutoConsoleVariable<float> CVarRTS_ClientCornerSoftenKpScale(
    TEXT("net.RTS.Client.CornerSoftenKpScale"),
    0.6f,
    TEXT("Kp multiplier applied to a MOVING unit in a tight/dense spot (faded). 1=off (no softening)."),
    ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientCornerSoftenTolScale(
    TEXT("net.RTS.Client.CornerSoftenTolScale"),
    1.5f,
    TEXT("MinError tolerance multiplier applied to a MOVING unit in a tight/dense spot (faded). 1=off."),
    ECVF_Default);
// IDEA 2 Ã¢â‚¬â€ tunable reconcile cadence. The position correction (VInterpTo toward the authoritative bubble Location)
// runs at this rate. The default 10Hz creates a structural "beat" against the 60Hz local mover. Lowering this runs
// the correction MORE often (toward per-frame), shrinking the beat in the SIM (Idea 1 already hides it visually).
// Fix C/E blocked-detection is ratio-based (ExpectedAuthMove = DesiredSpeed*AccumulatedDelta), so it auto-scales and
// stays correct at any cadence. TRADE-OFF: the reconciler's heavy per-tick mapping (registry/bubble scan) also runs
// at this rate, so very small values raise CPU cost on unit-heavy maps. Clamped to a sane floor.
static TAutoConsoleVariable<float> CVarRTS_ClientReconcileInterval(
    TEXT("net.RTS.ClientReplication.ReconcileInterval"),
    0.1f,
    TEXT("Seconds between client reconcile/correction ticks (default 0.1=10Hz). Lower = more frequent correction = smaller 10Hz beat, but higher CPU. e.g. 0.0333=30Hz, 0.0166=60Hz."),
    ECVF_Default);

// When the reconciler HARD-SNAPS a unit to the authoritative position (divergence exceeded the snap range), the
// local move-prediction is stale by definition Ã¢â‚¬â€ keeping it makes the mover drag the unit back to the now-invalid
// Pred.Location, re-diverging and snapping again (or hanging). Releasing it lets the mover resume from the snapped
// position toward the replicated MoveTarget.Center. Grace-guarded so a just-issued client command is not nuked.
static TAutoConsoleVariable<int32> CVarRTS_ClientSnapClearsPrediction(
    TEXT("RTS.ClientSnapClearsPrediction"),
    0, // DEFAULT OFF: clearing on snap also nukes legitimate ahead-of-server prediction. See note below.
    TEXT("Client: on a hard reconcile snap, release a stale local move-prediction (bHasData=false) so the unit resyncs to server data. 0=off."),
    ECVF_Default);

// Replication-staleness guard for the server-stop/blocked prediction clear. Under heavy load (e.g. 120 units +
// mining workers) the bubble can't deliver every entity's position every 10Hz reconcile tick, so many ticks show
// ActualAuthMove==0 (NO fresh data) for units that ARE moving server-side. The stop/blocked detector misreads that
// as "stopped/blocked" and kills+damps the prediction -> units FREEZE. With the guard on, a stop/blocked conclusion
// is only drawn on ticks where FRESH authoritative data actually arrived (ActualAuthMove > FreshEps).
/**
 * Number of seconds without any reported server movement after which the server counts as STANDING (client).
 * Replaces, for brake and reconciler, the counting of "reconcile ticks without movement", which could not
 * distinguish a 5 Hz data gap from a standing server.
 */
static TAutoConsoleVariable<float> CVarRTS_ClientServerStillTime(
    TEXT("RTS.ClientServerStillTime"),
    0.6f,
    TEXT("Client: Server gilt als stehend, wenn so viele Sekunden keine Bewegung gemeldet wurde (0 = alte Taktzaehlung)."),
    ECVF_Default);

float FUnitReplicatedTransformFragment::GetServerStillTime()
{
    return CVarRTS_ClientServerStillTime.GetValueOnAnyThread();
}
static TAutoConsoleVariable<int32> CVarRTS_ClientReplStaleGuard(
    TEXT("RTS.ClientReplStaleGuard"),
    1,
    TEXT("Client: ignore no-fresh-data reconcile ticks when deciding server-stopped/blocked (prevents prediction freeze under load). 0=off (old behavior)."),
    ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientReplFreshEps(
    TEXT("RTS.ClientReplFreshEps"),
    1.0f,
    TEXT("Client: min authoritative move (cm, 2D) between reconcile ticks to count as FRESH replication data. <= this = treated as 'no new data', not as a block."),
    ECVF_Default);

#include "MassCommonFragments.h"
#include "MassEntityTypes.h"
#include "Mass/Traits/UnitReplicationFragments.h"
#include "MassExecutionContext.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationTypes.h"
#include "MassActorSubsystem.h"
#include "MassReplicationFragments.h"
#include "Mass/Replication/UnitReplicationCacheSubsystem.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Animations/UnitAnimationProcessor.h"   // RTSDiagIsSelected
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpawnerUnit.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/Replication/UnitReplicationPayload.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Mass/Replication/RTSWorldCacheSubsystem.h"
#include "EngineUtils.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Steering/MassSteeringFragments.h"
#include "Mass/UnitNavigationFragments.h" // FUnitNavigationPathFragment (reset local path on hard snap)

UClientReplicationProcessor::UClientReplicationProcessor()
	: EntityQuery(*this)
{
	bAutoRegisterWithProcessingPhases = true;
	ExecutionFlags = (int32)EProcessorExecutionFlags::Client;
	bRequiresGameThreadExecution = true;
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
}

void UClientReplicationProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
}

void UClientReplicationProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FUnitReplicatedTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassNetworkIDFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassVisualEffectFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassRotateToMouseFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FEffectAreaImpactFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FRunAnimationFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassUnitYawFollowFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Optional);
	EntityQuery.AddTagRequirement<FMassUnitYawFollowTag>(EMassFragmentPresence::Optional);
	EntityQuery.RegisterWithProcessor(*this);

	MappingQuery.Initialize(EntityManager);
	MappingQuery.AddRequirement<FMassNetworkIDFragment>(EMassFragmentAccess::ReadOnly);
	MappingQuery.RegisterWithProcessor(*this);
}

void UClientReplicationProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible in the CSV as column Exclusive/UClientReplicationProcessor.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UClientReplicationProcessor);

	if (bSkipReplication) return;

	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	// IDEA 2: cadence is CVar-tunable (default = ExecutionInterval 0.1). Floor at ~one frame so it can approach
	// per-frame correction without busy-looping. Lower = smaller structural 10Hz beat in the sim (Idea 1 already
	// hides it visually); raises reconcile CPU since the heavy mapping also runs at this rate.
	const float ReconcileInterval = FMath::Max(0.0f, CVarRTS_ClientReconcileInterval.GetValueOnGameThread());
	if (TimeSinceLastRun < ReconcileInterval) return;
	const float AccumulatedDelta = TimeSinceLastRun;
	TimeSinceLastRun = 0.f;

		UWorld* World = GetWorld();
	if (!World || !World->IsNetMode(NM_Client)) return;
	if (RTSReplicationSettings::GetReplicationMode() != RTSReplicationSettings::Mass) return;

	AExtendedControllerBase* LocalPC = Cast<AExtendedControllerBase>(World->GetFirstPlayerController());

	// 1) Gather existing client-side NetIDs
	TSet<uint32> ExistingIDs;
	EntityQuery.ForEachEntityChunk(Context, [&ExistingIDs](FMassExecutionContext& GatherCtx)
	{
		const int32 Num = GatherCtx.GetNumEntities();
		const TConstArrayView<FMassNetworkIDFragment> NetIDList = GatherCtx.GetFragmentView<FMassNetworkIDFragment>();
		for (int32 i = 0; i < Num; ++i) ExistingIDs.Add(NetIDList[i].NetID.GetValue());
	});

	// 2) Registry and Bubble mapping
	AUnitRegistryReplicator* RegistryActor = nullptr;
	TMap<int32, FMassNetworkID> AuthoritativeByUnitIndex;
	TMap<FName, FMassNetworkID> AuthoritativeByOwnerName;
	if (TActorIterator<AUnitRegistryReplicator> It(World); It)
	{
		RegistryActor = *It;
		for (const FUnitRegistryItem& Item : RegistryActor->Registry.Items)
		{
			if (Item.UnitIndex != INDEX_NONE) AuthoritativeByUnitIndex.Add(Item.UnitIndex, Item.NetID);
			if (Item.OwnerName != NAME_None) AuthoritativeByOwnerName.Add(Item.OwnerName, Item.NetID);
		}
	}

	TMap<uint32, FMassEntityHandle> GlobalNetToEntity;
	MappingQuery.ForEachEntityChunk(Context, [&GlobalNetToEntity](FMassExecutionContext& Ctx)
	{
		const int32 Num = Ctx.GetNumEntities();
		const TConstArrayView<FMassNetworkIDFragment> NetIDs = Ctx.GetFragmentView<FMassNetworkIDFragment>();
		for (int32 i = 0; i < Num; ++i)
		{
			const uint32 NID = NetIDs[i].NetID.GetValue();
			if (NID != 0) GlobalNetToEntity.Add(NID, Ctx.GetEntity(i));
		}
	});

	int32 Actions = 0;
	int32 MaxActionsPerTick = CVarRTS_ClientReplication_BudgetPerTick.GetValueOnGameThread();

	// 3) Main loop: apply replication
	EntityQuery.ForEachEntityChunk(Context, [this, AuthoritativeByUnitIndex, AuthoritativeByOwnerName, &EntityManager, &GlobalNetToEntity, LocalPC, World, AccumulatedDelta, &Context](FMassExecutionContext& ChunkCtx)
	{
		static TMap<TWeakObjectPtr<AActor>, int32> ZeroIdStreak;
		const int32 NumEntities = ChunkCtx.GetNumEntities();

		TArrayView<FUnitReplicatedTransformFragment> ReplicatedTransformList = ChunkCtx.GetMutableFragmentView<FUnitReplicatedTransformFragment>();
		TArrayView<FTransformFragment> TransformList = ChunkCtx.GetMutableFragmentView<FTransformFragment>();
		TArrayView<FMassActorFragment> ActorList = ChunkCtx.GetMutableFragmentView<FMassActorFragment>();
		TArrayView<FMassNetworkIDFragment> NetIDList = ChunkCtx.GetMutableFragmentView<FMassNetworkIDFragment>();
		TArrayView<FMassAITargetFragment> AITargetList = ChunkCtx.GetMutableFragmentView<FMassAITargetFragment>();
		TArrayView<FMassCombatStatsFragment> CombatList = ChunkCtx.GetMutableFragmentView<FMassCombatStatsFragment>();
		TArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkCtx.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
		TArrayView<FMassAIStateFragment> AIStateList = ChunkCtx.GetMutableFragmentView<FMassAIStateFragment>();
		TArrayView<FMassMoveTargetFragment> MoveTargetList = ChunkCtx.GetMutableFragmentView<FMassMoveTargetFragment>();
		TArrayView<FMassVelocityFragment> VelocityList = ChunkCtx.GetMutableFragmentView<FMassVelocityFragment>();
		TArrayView<FMassForceFragment> ForceList = ChunkCtx.GetMutableFragmentView<FMassForceFragment>();
		TArrayView<FMassSteeringFragment> SteeringList = ChunkCtx.GetMutableFragmentView<FMassSteeringFragment>();
		TArrayView<FMassVisualEffectFragment> EffectList = ChunkCtx.GetMutableFragmentView<FMassVisualEffectFragment>();
		TArrayView<FMassWorkerStatsFragment> WorkerStatsList = ChunkCtx.GetMutableFragmentView<FMassWorkerStatsFragment>();
		TArrayView<FEffectAreaImpactFragment> EffectAreaImpactList = ChunkCtx.GetMutableFragmentView<FEffectAreaImpactFragment>();
		TArrayView<FRunAnimationFragment> RunAnimList = ChunkCtx.GetMutableFragmentView<FRunAnimationFragment>();
		TConstArrayView<FMassUnitYawFollowFragment> FollowList = ChunkCtx.GetFragmentView<FMassUnitYawFollowFragment>();
		TArrayView<FMassClientPredictionFragment> PredList = ChunkCtx.GetMutableFragmentView<FMassClientPredictionFragment>();

		TArray<bool> JustLinked;
		JustLinked.Init(false, NumEntities);

		for (int32 EntityIdx = 0; EntityIdx < NumEntities; ++EntityIdx)
		{
			// a) Authoritative NetID Sync
			if (AActor* OwnerActor = ActorList[EntityIdx].GetMutable())
			{
				const FMassNetworkID* FoundID = nullptr;
				if (AUnitBase* AsUnit = Cast<AUnitBase>(OwnerActor))
				{
					FoundID = AuthoritativeByUnitIndex.Find(AsUnit->UnitIndex);
				}
				else if (AEffectArea* AsArea = Cast<AEffectArea>(OwnerActor))
				{
					FoundID = AuthoritativeByUnitIndex.Find(AsArea->AreaIndex);
				}

				if (!FoundID) // Fallback for actors without an index
				{
					FoundID = AuthoritativeByOwnerName.Find(OwnerActor->GetFName());
				}

				if (FoundID && NetIDList[EntityIdx].NetID != *FoundID)
				{
					JustLinked[EntityIdx] = (NetIDList[EntityIdx].NetID.GetValue() == 0);
					NetIDList[EntityIdx].NetID = *FoundID;

				}
			}

			// b) Fetch replication data from the bubble
			FTransform FinalXf = TransformList[EntityIdx].GetTransform();
			bool bFromBubble = false;
			double ItemArrivalTime = -1.0; // when this server state ACTUALLY arrived (see StampClientArrival)

			if (URTSWorldCacheSubsystem* CacheSub = World->GetSubsystem<URTSWorldCacheSubsystem>())
			{
				if (AUnitClientBubbleInfo* Bubble = CacheSub->GetBubble(false))
				{
					if (const FUnitReplicationItem* UseItem = Bubble->Agents.FindItemByNetID(NetIDList[EntityIdx].NetID))
					{
						const uint16 YQ = (uint16)(UseItem->PackedBits & 0xFFFF);
						const uint16 PE = (uint16)(UseItem->PackedBits >> 16);
						const float LYaw = (static_cast<float>(YQ) / 65535.0f) * 360.0f;

						FVector LocalScale = CharList.IsValidIndex(EntityIdx) ? CharList[EntityIdx].Scale : FVector::OneVector;
						FinalXf = FTransform(FQuat(FRotator(0.f, LYaw, 0.f)), FVector(UseItem->Location), LocalScale);
						ItemArrivalTime = UseItem->ClientArrivalTime;
						bFromBubble = true;

						// Apply TagBits. The authoritative move speed (MoveData bits 8-19, same decode as
						// the Move Target block below) is only valid when the move slot is present; it lets
						// the zero-state-tag backstop pick Run vs Idle instead of always guessing Idle.
						const float ReplDesiredSpeed = (UseItem->TagBits & UnitReplicationBits::Slot_TargetIsMove)
							? (float)((UseItem->MoveData >> 8) & 0xFFF)
							: 0.f;
						ApplyReplicatedTagBits(EntityManager, ChunkCtx.GetEntity(EntityIdx), UseItem->TagBits, ReplDesiredSpeed);

						// [RunIdleDiag] What the client gets from the server against what it shows (running on the spot).
						const FString RunIdleDiag = CVarRTS_ClientRunIdleDiag.GetValueOnGameThread();
						if (!RunIdleDiag.IsEmpty() && ActorList.IsValidIndex(EntityIdx) && ActorList[EntityIdx].Get()
							&& ActorList[EntityIdx].Get()->GetName().Contains(RunIdleDiag))
						{
							static TMap<FString, double> LastDiag;
							const FString DiagName = ActorList[EntityIdx].Get()->GetName();
							const double DiagNow = World->GetTimeSeconds();
							double& Last = LastDiag.FindOrAdd(DiagName, -100.0);
							if (DiagNow - Last >= 0.25)
							{
								Last = DiagNow;
								const FMassEntityHandle DiagEntity = ChunkCtx.GetEntity(EntityIdx);
								const FMassClientPredictionFragment* DiagPred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(DiagEntity);
							}
						}

						// AI Target Slot 1
						if (AITargetList.IsValidIndex(EntityIdx))
						{
							FMassAITargetFragment& AIT = AITargetList[EntityIdx];
							
							// Synchronize Target Entity if server has one
							// Note: We avoid resetting to zero here to prevent "flapping" with client-side detection.
							const FMassEntityHandle* FoundTarget = (UseItem->TargetID != 0) ? GlobalNetToEntity.Find(UseItem->TargetID) : nullptr;
							if (FoundTarget && EntityManager.IsEntityActive(*FoundTarget))
							{
								if (!AIT.TargetEntity.IsSet() || AIT.TargetEntity != *FoundTarget)
								{
									AIT.TargetEntity = *FoundTarget;
									AIT.bHasValidTarget = true;

									// Immediate initialization of the location from the entity transform
									if (const FTransformFragment* TgtXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(*FoundTarget))
									{
										AIT.LastKnownLocation = TgtXf->GetTransform().GetLocation();
									}
								}
							}
							else
							{
								// AIT.TargetEntity.Reset(); // Keep as memory for DetectionProcessor hysteresis
							}

							// Synchronize LastKnownLocation if provided and not a movement target
							if (!(UseItem->TagBits & UnitReplicationBits::Slot_TargetIsMove))
							{
								if (!UseItem->TargetLoc.IsNearlyZero())
								{
									AIT.LastKnownLocation = FVector(UseItem->TargetLoc);
									if (!AIT.TargetEntity.IsSet()) AIT.bHasValidTarget = true;
								}
							}

							// Synchronize other flags from packed bits
							AIT.IsFocusedOnTarget = (PE & UnitReplicationBits::Packed_IsFocusedOnTarget) != 0;
							AIT.bHasValidTarget = (PE & UnitReplicationBits::Packed_HasValidTarget) != 0;
							
							// Action Slot 2 (Abilities only now). The FRIENDLY follow target is no longer carried in
							// this contended slot Ã¢â‚¬â€ it is replicated via AUnitBase::FollowUnit and written into
							// AIT.FriendlyTargetEntity / LastKnownFriendlyLocation by UnitActorToFragmentSyncProcessor::
							// SyncAITarget. (Projectile target is handled in the AI State block below.)
							if (UseItem->TagBits & UnitReplicationBits::Slot_ActionIsAbility)
							{
								AIT.AbilityTargetLocation = FVector(UseItem->ActionLoc);
							}
						}

						// AI State & Projectile
						if (AIStateList.IsValidIndex(EntityIdx))
						{
							FMassAIStateFragment& AIS = AIStateList[EntityIdx];
							AIS.CanAttack = (UseItem->ReplicationBits & UnitReplicationBits::AIS_CanAttack) != 0;
							AIS.CanMove = (UseItem->ReplicationBits & UnitReplicationBits::AIS_CanMove) != 0;
							if (UseItem->TagBits & UnitReplicationBits::Slot_ActionIsProjectile)
							{
								AIS.ProjectileFireCounter = (uint8)((UseItem->AuxData >> 16) & 0xFF);
								AIS.LastProjectileTargetLocation = FVector(UseItem->ActionLoc);
								AIS.LastTargetNetID = UseItem->ActionID;

								// Resolve Projectile Style from Registry
								uint8 StyleIdx = (uint8)((UseItem->ReplicationBits & UnitReplicationBits::AIS_StyleIndexMask) >> UnitReplicationBits::AIS_StyleIndexShift);
								if (StyleIdx > 0 && Bubble && Bubble->ProjectileStyleRegistry.IsValidIndex(StyleIdx - 1))
								{
									AIS.LastProjectileClass = Bubble->ProjectileStyleRegistry[StyleIdx - 1].ProjectileClass;
								}
								else
								{
									AIS.LastProjectileClass = nullptr; // Fallback to unit default
								}
							}
						}

						// Effect Area Sync
						if (EffectAreaImpactList.IsValidIndex(EntityIdx))
						{
							FEffectAreaImpactFragment& Impact = EffectAreaImpactList[EntityIdx];
							bool bWasScaling = Impact.bIsScalingAfterImpact;
							Impact.bIsScalingAfterImpact = (UseItem->ReplicationBits & UnitReplicationBits::EA_bIsScalingAfterImpact) != 0;
							Impact.bImpactScaleTriggered = (UseItem->ReplicationBits & UnitReplicationBits::EA_bImpactScaleTriggered) != 0;
							Impact.bPendingDestruction = (UseItem->ReplicationBits & UnitReplicationBits::EA_bPendingDestruction) != 0;
							Impact.bImpactVFXTriggered = (UseItem->ReplicationBits & UnitReplicationBits::EA_bImpactVFXTriggered) != 0;

						}

						// Animation
						if (RunAnimList.IsValidIndex(EntityIdx))
						{
							RunAnimList[EntityIdx].Duration = (float)(UseItem->AuxData & 0xFFFF) / 100.f;
							RunAnimList[EntityIdx].AnimationState = static_cast<UnitData::EState>((PE & UnitReplicationBits::Packed_AnimStateMask) >> UnitReplicationBits::Packed_AnimStateShift);
						}

						// Visual Effects
						if (EffectList.IsValidIndex(EntityIdx))
						{
							uint16 Active = (PE & UnitReplicationBits::Packed_ActiveEffectsMask) >> UnitReplicationBits::Packed_ActiveEffectsShift;
							EffectList[EntityIdx].bPulsateEnabled = (Active & (1 << 0)) != 0;
							EffectList[EntityIdx].bRotationEnabled = (Active & (1 << 1)) != 0;
							EffectList[EntityIdx].bOscillationEnabled = (Active & (1 << 2)) != 0;
						}

						// Move Target
						if (MoveTargetList.IsValidIndex(EntityIdx))
						{
							FMassMoveTargetFragment& MT = MoveTargetList[EntityIdx];
							if (UseItem->TagBits & UnitReplicationBits::Slot_TargetIsMove)
							{
								MT.Center = FVector(UseItem->TargetLoc);
								MT.SlackRadius = (float)(UseItem->MoveData & 0xFF);
								MT.DesiredSpeed.Set((float)((UseItem->MoveData >> 8) & 0xFFF));
								MT.IntentAtGoal = static_cast<EMassMovementAction>((PE & UnitReplicationBits::Packed_MoveIntentMask) >> UnitReplicationBits::Packed_MoveIntentShift);
								MT.DistanceToGoal = (float)((UseItem->AuxData >> 24) & 0xFF) * 4.f;

								const uint32 ActionID = (UseItem->MoveData >> 20) & 0xFFF;
								if (AActor* OA = ActorList[EntityIdx].GetMutable())
								{
									MT.CreateReplicatedAction(MT.IntentAtGoal, ActionID, World->GetTimeSeconds(), (double)UseItem->Move_ServerStartTime);
								}
							}
							else
							{
								// NEW: When the server no longer signals movement, the client has to stop locally.
								// This prevents the local MovementProcessor from pushing the unit against the replication.
								// Additionally: re-anchor MoveTarget.Center to the AUTHORITATIVE position. Otherwise Center stays
								// "stale" on the last move target, the convergence clear in UnitMovementProcessor
								// (Dist2D(MoveTarget.Center, Pred.Location) <= r^2) never fires, Pred.bHasData stays true forever
								// and the local mover fights the reconciler -> end position jitter.
								MT.Center = FVector(UseItem->Location);
								if (MT.DesiredSpeed.Get() > 0.f)
								{
									MT.DesiredSpeed.Set(0.f);
									MT.IntentAtGoal = EMassMovementAction::Stand;
								}
							}
						}
					}
				}
			}

			// c) Apply transform (snap or reconciliation)
			if (bFromBubble)
			{
				FTransform& ClientXf = TransformList[EntityIdx].GetMutableTransform();
				const FVector CurrentLocation = ClientXf.GetLocation();
				const FVector TargetLocation = FinalXf.GetLocation();
				const float DistanceSq = FVector::DistSquared2D(CurrentLocation, TargetLocation);

				// --- Server movement tracking (Fix E) ---
				// Remember the previous authoritative position to detect whether the SERVER unit actually
				// moves. In clumps/at corners the avoidance blocks the unit SHORTLY BEFORE its commanded slot:
				// the server keeps reporting movement nominally (DesiredSpeed>0, Slot_TargetIsMove), so the
				// server stop path (Fix B/C) never fires - but the authoritative position does not advance. The client keeps
				// steering locally towards the unreachable slot while the reconciler holds it at the resting point -> heavy
				// corner/clump jitter. ActualAuthMove (real movement) vs. expected (speed*dt) classifies "blocked".
				const FVector PrevAuthLocation = ReplicatedTransformList[EntityIdx].Transform.GetLocation();
				const float ActualAuthMove = PrevAuthLocation.IsNearlyZero() ? 1.0e9f : FVector::Dist2D(TargetLocation, PrevAuthLocation);
				ReplicatedTransformList[EntityIdx].Transform = FinalXf; // remember for the next reconcile tick

				// Estimate server speed from two FRESH updates (bubble only 5 Hz). The distance brake in
				// UnitMovementProcessor uses it to extrapolate the server state to NOW instead of braking against a
				// state up to 200 ms old (measured 07.10.2026: stop-and-go stutter on the client).
				{
					FUnitReplicatedTransformFragment& Repl = ReplicatedTransformList[EntityIdx];
					// Arrival time of the packet instead of the time of this reconcile tick: that one only runs at 10 Hz
					// and made the state on average ~50 ms (up to 100 ms) older than the extrapolation assumed.
					const double Now = (ItemArrivalTime >= 0.0 && ItemArrivalTime <= World->GetTimeSeconds())
						? ItemArrivalTime : World->GetTimeSeconds();
					if (!PrevAuthLocation.IsNearlyZero() && ActualAuthMove > CVarRTS_ClientReplFreshEps.GetValueOnAnyThread()
						&& ActualAuthMove < 1.0e8f)
					{
						if (Repl.LastFreshTime >= 0.0)
						{

							const double Dt = FMath::Clamp(Now - Repl.LastFreshTime, 0.05, 1.0);
							FVector Velocity = (TargetLocation - PrevAuthLocation) / static_cast<float>(Dt);
							Velocity.Z = 0.f;
							Repl.EstimatedVelocity = FMath::Lerp(Repl.EstimatedVelocity, Velocity, 0.6f);
						}
						Repl.LastFreshTime = Now;
					}
					else if (Repl.LastFreshTime < 0.0 || Now - Repl.LastFreshTime > 0.5)
					{
						// No movement reported for a long time: the server is standing (or nothing is arriving) -
						// do not keep extrapolating.
						Repl.EstimatedVelocity = FVector::ZeroVector;
						if (Repl.LastFreshTime < 0.0) { Repl.LastFreshTime = Now; }
					}
				}

					// === Client-side prediction must DRIVE local movement when server data is STALE ===
					// ActualAuthMove==0 EXACTLY means NO fresh bubble update arrived this reconcile (common at 120 units
					// under load). Reconciling a PREDICTING unit back toward its last (stale) authoritative position fights
					// the local mover -> the unit appears frozen until replication catches up (the whole point of prediction
					// is to move locally in the meantime). So on a stale tick, if the unit is predicting, let the mover run
					// FREE: skip snap, skip position correction, skip the backward-pull damp and the stop/blocked clear.
					// Once fresh data arrives (bFreshAuthData), normal reconciliation resumes. Gated by RTS.ClientReplStaleGuard.
					const bool bStaleGuard = CVarRTS_ClientReplStaleGuard.GetValueOnAnyThread() != 0;
					const float FreshAuthEps = CVarRTS_ClientReplFreshEps.GetValueOnAnyThread();
					const bool bFreshAuthData = !bStaleGuard || (ActualAuthMove > FreshAuthEps);
					const bool bIsPredicting = PredList.IsValidIndex(EntityIdx) && PredList[EntityIdx].bHasData;
					// If the server is recognizably standing (no movement for longer than RTS.ClientServerStillTime),
					// "no new movement" is NO data gap anymore. Without this exception, reconciler and
					// client halt blocked each other: measured 07.10.2026, 16 units stood 6.6 m short of the target
					// while the server had long arrived.
					// Only if the server also reports NO speed - position gaps alone (dedicated server:
					// up to several seconds) do not mean it is standing.
					const bool bServerKnownStill = ReplicatedTransformList[EntityIdx].IsServerStill(
						World->GetTimeSeconds(), FUnitReplicatedTransformFragment::GetServerStillTime())
						&& !(MoveTargetList.IsValidIndex(EntityIdx) && MoveTargetList[EntityIdx].DesiredSpeed.Get() > 10.f);
					const bool bLetPredictionRun = bStaleGuard && bIsPredicting && !bFreshAuthData && !bServerKnownStill;

				// --- NEU: Following detection ---
				const bool bIsFollowing = (AITargetList.IsValidIndex(EntityIdx) && EntityManager.IsEntityActive(AITargetList[EntityIdx].FriendlyTargetEntity)) ||
										   DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassUnitYawFollowTag::StaticStruct());

				float CurrentSnapRange = FullReplicationDistance;
				if (bIsFollowing)
				{
					// INTENTIONAL: give followers a LARGER snap range (snap LATER, more tolerance) Ã¢â‚¬â€ the *3.5 is
					// wanted. Server and client cannot compute identical follow positions (CalculateFollowPosition is
					// self-referential on the follower's own position and the leader moves), so followers legitimately
					// diverge more; snapping them as eagerly as normal units would cause constant teleport-snapping.
					// (The smooth reconciler still pulls them in; the projection-based path-index advance handles the
					// waypoint overshoot that the rare-snap previously left unfixed for followers.)
					CurrentSnapRange *= 3.5f;
				}

				// Don't snap a PREDICTING unit back to STALE data (no fresh update this tick) Ã¢â‚¬â€ that's the prediction
				// legitimately running ahead, not a real divergence. JustLinked / full-replication still snap.
				const bool bDistanceSnap = (DistanceSq > FMath::Square(CurrentSnapRange)) && !bLetPredictionRun;
				if (bUseFullReplication || JustLinked[EntityIdx] || bDistanceSnap)
				{
					ClientXf = FinalXf;

					// After a hard snap/teleport the local nav path is STALE: its waypoints are relative
					// to the OLD position before the jump. Path following in UnitMovementProcessor would then steer back to
					// waypoints (now behind the unit) -> fights the reconciler.
					// SOLUTION: do not discard the whole path (that forced asynchronous re-pathfinding, during which
					// the steering velocity is set to 0 -> short stall at sharp corners!), but keep the existing
					// path and only re-sync CurrentPathPointIndex to the waypoint closest to the snapped position
					// (and steer to the next one FORWARD). No steering backwards AND no re-pathfind stall.
					// Only on a real jump (JustLinked / distance snap), not in full replication mode.
					if (JustLinked[EntityIdx] || DistanceSq > FMath::Square(CurrentSnapRange))
					{
						if (FUnitNavigationPathFragment* NavPathFrag = EntityManager.GetFragmentDataPtr<FUnitNavigationPathFragment>(ChunkCtx.GetEntity(EntityIdx)))
						{
							if (NavPathFrag->HasValidPath() && NavPathFrag->CurrentPath->IsValid() && NavPathFrag->CurrentPath->GetPathPoints().Num() > 1)
							{
								const TArray<FNavPathPoint>& Pts = NavPathFrag->CurrentPath->GetPathPoints();
								const FVector SnappedLoc = FinalXf.GetLocation();
								int32 NearestIdx = NavPathFrag->CurrentPathPointIndex;
								float BestDistSq = TNumericLimits<float>::Max();
								for (int32 p = 0; p < Pts.Num(); ++p)
								{
									const float DSq = FVector::DistSquared2D(SnappedLoc, Pts[p].Location);
									if (DSq < BestDistSq) { BestDistSq = DSq; NearestIdx = p; }
								}
								NavPathFrag->CurrentPathPointIndex = FMath::Min(NearestIdx + 1, Pts.Num() - 1);
							}
							else
							{
								// No valid path -> plan anew (falls back to the original behaviour).
								NavPathFrag->ResetPath();
								NavPathFrag->bIsPathfindingInProgress = false;
							}
						}
					}
				}
				else if (!DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStateDeadTag::StaticStruct()))
				{
					// --- Location Reconciliation ---
					
					// 1. Check whether the unit logically MUST be stationary (attack/pause without movement)
					const bool bHasAttackTag = DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStateAttackTag::StaticStruct());
					const bool bHasPauseTag = DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStatePauseTag::StaticStruct());
					const bool bIsIdle = DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStateIdleTag::StaticStruct());
					const bool bIsMouseRotating = DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassRotateToMouseTag::StaticStruct());
					const bool bIsHoldPosition = AIStateList[EntityIdx].HoldPosition;

					const bool bIsStationaryAttack = (bHasAttackTag || bHasPauseTag || bIsIdle || bIsHoldPosition || bIsMouseRotating) && CombatList.IsValidIndex(EntityIdx) && !CombatList[EntityIdx].bCanMoveWhileAttacking;

					float CurrentKp = bIsStationaryAttack ? 1.0f : Kp;
					float CurrentMinErrorSq = bIsStationaryAttack ? 1.0f : MinErrorForCorrectionSq; // Only 1cm tolerance while standing

					// #2b: context-dependent softening for MOVING units in dense/narrow places
					// (FMassSoftAvoidanceTag). Kp down + tolerance up -> the reconciler pulls a unit that is
					// currently being pushed by crowd avoidance back less hard -> less micro jitter in curves.
					// Faded (CornerSoftenWeight, FInterpTo) against Kp flicker from the tag toggling every tick;
					// skipped in the command grace window (fresh prediction stays crisp). Server stays authoritative.
					if (PredList.IsValidIndex(EntityIdx))
					{
						const bool bTightSpot = DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassSoftAvoidanceTag::StaticStruct());
						float& CornerW = PredList[EntityIdx].CornerSoftenWeight;
						CornerW = FMath::FInterpTo(CornerW, bTightSpot ? 1.f : 0.f, AccumulatedDelta, 6.f);
						const bool bRecentlyCommandedSoft = PredList[EntityIdx].CommandPredictTime >= 0.f &&
							(World->GetTimeSeconds() - PredList[EntityIdx].CommandPredictTime) < 0.6f;
						if (CornerW > KINDA_SMALL_NUMBER && !bIsStationaryAttack && !bRecentlyCommandedSoft)
						{
							CurrentKp *= FMath::Lerp(1.f, CVarRTS_ClientCornerSoftenKpScale.GetValueOnAnyThread(), CornerW);
							CurrentMinErrorSq *= FMath::Lerp(1.f, CVarRTS_ClientCornerSoftenTolScale.GetValueOnAnyThread(), CornerW);
						}
					}

					if (bIsFollowing)
					{
						// Increase Kp for followers so they are pulled harder towards their server position
						CurrentKp *= 0.3f; 
					}

					const bool bIsMoving = (MoveTargetList.IsValidIndex(EntityIdx) && MoveTargetList[EntityIdx].DesiredSpeed.Get() > 10.f) || 
										   (PredList.IsValidIndex(EntityIdx) && PredList[EntityIdx].bHasData);
					
					//if (bIsMoving)
					{
						// Increase tolerance and decrease correction speed while moving to prevent stuttering
						CurrentMinErrorSq *= 2.0f; // Tolerance while moving: 200 (approx. 14 cm) instead of 100 (10 cm) so far
						CurrentKp *= 0.4f;

						if (bIsFollowing)
						{
							CurrentKp *= 2.5f; // Compensates for the movement reduction for followers
						}

						// If the server is pulling us backwards, be even more gentle
						const FVector Forward = ClientXf.GetRotation().GetForwardVector();
						const FVector ErrorDir = (TargetLocation - CurrentLocation).GetSafeNormal();
						if (!bLetPredictionRun && FVector::DotProduct(Forward, ErrorDir) < -0.2f)
						{
							CurrentKp *= 0.5f;

							// NEW: When the replication pulls us against the direction of travel, 
							// we throttle the local velocity slightly (by approx. 20%).
							if (VelocityList.IsValidIndex(EntityIdx))
							{
								VelocityList[EntityIdx].Value *= 0.8f;
							}
						}
					}
					//else
					//{
						// NEW: Keep a slight damping even when standing still, to avoid jitter.
						//CurrentMinErrorSq *= 1.25f;
						//CurrentKp *= 0.75f;
					//}

					// How far the reconciler pulled the unit in THIS tick. That is exactly
					// the visible jerk; without this number the wobble remains a guess.
					float DiagCorrectionDistance = 0.f;
					const float ErrorRatio = DistanceSq / CurrentMinErrorSq;
					if (!bLetPredictionRun && ErrorRatio > 1.0f)
					{
						// NEW: Soft-threshold weighting (fade-in from 0.0 to 1.0)
						const float SoftWeight = FMath::Clamp(ErrorRatio - 1.0f, 0.0f, 1.0f);
						const float FinalKp = CurrentKp * SoftWeight;

						// Proportional gain Kp used as interpolation speed for smooth correction
						FVector NewLocation = FMath::VInterpTo(CurrentLocation, TargetLocation, AccumulatedDelta, FinalKp);

						if (CharList.IsValidIndex(EntityIdx) && !CharList[EntityIdx].bIsFlying)
						{
							// Disable Z correction since the local ActorTransformSyncProcessor (ground trace) takes precedence
							NewLocation.Z = CurrentLocation.Z; 
						}

						// Use MaxCorrectionAccel as a velocity limit (Speed Cap) for the reconciliation
						const FVector DeltaMove = NewLocation - CurrentLocation;
						const float MaxMove = MaxCorrectionAccel * AccumulatedDelta;
						if (DeltaMove.SizeSquared() > FMath::Square(MaxMove))
						{
							NewLocation = CurrentLocation + (DeltaMove.GetSafeNormal() * MaxMove);
						}

						ClientXf.SetLocation(NewLocation);
						DiagCorrectionDistance = FVector::Dist2D(NewLocation, CurrentLocation);

						// NEW: Prevents the local physics from immediately undoing the correction
						// FIX: Only damp if, according to replication, the unit is NOT moving or is attacking while stationary.
						if (!bIsMoving || bIsStationaryAttack)
						{
							if (VelocityList.IsValidIndex(EntityIdx)) VelocityList[EntityIdx].Value *= 0.05f; // Harder brake
							if (ForceList.IsValidIndex(EntityIdx)) ForceList[EntityIdx].Value = FVector::ZeroVector;
							
							// NEW: Also stop steering (avoidance/movement) immediately
							if (SteeringList.IsValidIndex(EntityIdx)) SteeringList[EntityIdx].DesiredVelocity = FVector::ZeroVector;
						}
					}

					// --- Server stop residual damping ---
					// When the server is authoritatively standing (no move slot -> DesiredSpeed 0) but a stale /
					// stuck client prediction (Pred.bHasData) keeps bIsMoving=true, the logic above
					// (only on !bIsMoving) does NOT damp the local velocity -> the per-frame mover keeps pushing the unit
					// between the 10Hz reconcile ticks -> jitter while standing / at NavMesh edges. Here the
					// residual movement is killed and the stuck prediction released. PROTECTED by the
					// command grace window, so that a freshly client-commanded move is not destroyed before
					// the server replicates it back (otherwise the instant move prediction breaks again).
					{
						const float SrvDesiredSpeed = MoveTargetList.IsValidIndex(EntityIdx) ? MoveTargetList[EntityIdx].DesiredSpeed.Get() : 0.f;
						const float ExpectedAuthMove = SrvDesiredSpeed * AccumulatedDelta;
						// Replication-staleness guard (RTS.ClientReplStaleGuard): ActualAuthMove==0 EXACTLY means NO fresh
						// bubble update arrived since the last reconcile (common at 120 units under load), NOT that the
						// server unit stopped/blocked. Only trust a stop/blocked conclusion on FRESH-data ticks.
						const bool bAuthMovingFast = ActualAuthMove > (ExpectedAuthMove * 0.5f); // fresh data shows clear progress
						// Stale-move-bit guard: if fresh data shows the unit clearly STILL moving, a replicated
						// DesiredSpeed<=10 read is stale -> do NOT treat as stopped (e.g. log NetID=116 ActualMove=78, SrvSpd=0).
						const bool bServerStopped = (SrvDesiredSpeed <= 10.f) && !(bStaleGuard && bAuthMovingFast);
						// Blocked/settled: the server WANTS to move (DesiredSpeed>0), but the authoritative position barely
						// advances (clump/corner avoidance) AND we are already close. CAUTION: a single-tick measurement
						// cannot tell "briefly slow while cornering sharply" from "blocked in a clump".
						// Hence persistence: only count as blocked after several consecutive ticks (~0.5s).
						// That way a short slowdown in a curve does NOT trigger a false re-anchor+damp
						// (= corner stall), whereas a real clump block (lasting for seconds) does.
						// Only count a tick toward the blocked streak when FRESH data arrived (bFreshAuthData). A no-data
						// tick (ActualAuthMove==0 under load) resets the streak instead of falsely building it.
						const bool bBlockedThisTick = !bServerStopped && bFreshAuthData && DistanceSq < FMath::Square(75.f) &&
							ActualAuthMove < (ExpectedAuthMove * 0.25f);
						// Count UNFILTERED how long the authoritative position has been standing. See
						// FMassClientPredictionFragment::AuthStillStreak: the fresh data protection
						// below excludes exactly the case that matters here.
						if (PredList.IsValidIndex(EntityIdx))
						{
							PredList[EntityIdx].AuthStillStreak = (ActualAuthMove <= FreshAuthEps)
								? FMath::Min(PredList[EntityIdx].AuthStillStreak + 1, 1000)
								: 0;
						}
						if (PredList.IsValidIndex(EntityIdx))
						{
							PredList[EntityIdx].ServerBlockedStreak = bBlockedThisTick
								? FMath::Min(PredList[EntityIdx].ServerBlockedStreak + 1, 1000)
								: 0;
						}
						const bool bServerBlocked = PredList.IsValidIndex(EntityIdx) && PredList[EntityIdx].ServerBlockedStreak >= 5; // sustained for ~0.5s
						const bool bRecentlyCommanded = PredList.IsValidIndex(EntityIdx) && PredList[EntityIdx].CommandPredictTime >= 0.f &&
							(World->GetTimeSeconds() - PredList[EntityIdx].CommandPredictTime) < 0.6f;
						if ((bServerStopped || bServerBlocked) && !bRecentlyCommanded && !bIsStationaryAttack && !bLetPredictionRun)
						{
							// Re-anchor the target/arrival reference to the AUTHORITATIVE position so that the client's own
							// arrival check (UnitMovementProcessor / RunStateProcessor) recognizes "arrived" and switches
							// Run->Idle (where IdleStateProcessor releases the prediction), instead of chasing the
							// unreachable commanded slot forever. As soon as the server really makes progress again
							// (ActualAuthMove rises), the replicated move target flows back automatically.
							if (MoveTargetList.IsValidIndex(EntityIdx)) MoveTargetList[EntityIdx].Center = TargetLocation;
							if (VelocityList.IsValidIndex(EntityIdx)) VelocityList[EntityIdx].Value *= 0.05f;
							if (ForceList.IsValidIndex(EntityIdx)) ForceList[EntityIdx].Value = FVector::ZeroVector;
							if (SteeringList.IsValidIndex(EntityIdx)) SteeringList[EntityIdx].DesiredVelocity = FVector::ZeroVector;
					}

						// [WackelDiag] - why the damping above does not apply.
						//
						// The reconciler runs at 10 Hz (net.RTS.ClientReplication.ReconcileInterval)
						// against a mover that computes every frame. Between two ticks the
						// mover pushes the unit ahead by about DesiredSpeed*0.1 = 29 uu, then the
						// reconciler pulls it back in ONE frame. Exactly this beat is the wobble
						// (measured 16.09.2026: seven frames at 290 uu/s, then one at 1500).
						//
						// The damping above exists for exactly this case - but it does not apply.
						// Two suspects, and the line here separates them:
						//
						//  1. bFrisch: ActualAuthMove must be above RTS.ClientReplFreshEps (1 cm)
						//     for a tick to be COUNTED as blocked at all. But a blocked
						//     unit by definition barely moves - the measured creep
						//     was about 1.6 cm per tick, i.e. EXACTLY on the threshold. Every tick
						//     below it resets the streak to 0, and it never reaches the
						//     required 5. Then the release of the damping is unreachable.
						//
						//  2. The damping applies but fizzles out: it sets MoveTarget.Center to the
						//     authoritative position - but with Pred.bHasData the mover steers towards
						//     Pred.Location and ignores Center. It rebuilds the damped velocity
						//     in the next frame.
						//
						// If the streak stays at 0 to 4, it is the first case. If it reaches 5
						// and the correction still stays large, it is the second.
						if (RTSDiagIsSelected(ActorList.IsValidIndex(EntityIdx) ? ActorList[EntityIdx].Get() : nullptr))
						{
						}
					}

						// --- Rotation Reconciliation ---
					float FinalKpRot = KpRot;

					// If the unit is stationary (Idle, HoldPosition, stationary attack), 
					// we switch the correction off (0.0f) to prevent wobbling from network jitter.
					if (bIsStationaryAttack || DoesEntityHaveTag(EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStateIdleTag::StaticStruct()))
					{
						FinalKpRot = 0.0f;
					}
					
					// NEW: When the unit rotates locally towards the target, we damp the correction from replication strongly.
					// This prevents the replication from "counter-steering" against the smooth local prediction.
					const bool bIsFollowTarget = FollowList.IsValidIndex(EntityIdx);
					const bool bHasAITarget = AITargetList.IsValidIndex(EntityIdx) && AITargetList[EntityIdx].bHasValidTarget;

					// ====================================================================================
					// LUX-ANPASSUNG (17.08.2026) - jitter while casting/aiming on the client.
					//
					// Same reasoning as one line above, only for the mouse aiming case:
					// the unit rotates smoothly towards the mouse locally (UMassRotateToMouseProcessor,
					// slerp with a 2.5 degree dead zone), while the server only updates its own rotation
					// every 0.05 s and replicates it back. Without damping the
					// replication pulls against the local rotation every tick - exactly the heavy jitter.
					//
					// The existing protection does NOT apply here: it depends on bIsStationaryAttack, and
					// that is by definition false for a unit that may fire while running
					// (the condition ends with "&& !bCanMoveWhileAttacking"). So for exactly our
					// directly controlled CameraUnit the rotation correction was fully active.
					//
					// Deliberately damp instead of switching off: the server stays authoritative, the
					// correction still works - just slowly enough not to work against the input.
					// Both aim at the same point anyway, since the mouse position
					// reliably reaches the server (CameraControllerBase, LUX-ANPASSUNG 7/7).
					// ====================================================================================
					const bool bAimsWithMouse = DoesEntityHaveTag(
						EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassRotateToMouseTag::StaticStruct());

					// Casting included: during a cast
					// ActorTransformSyncProcessor::RotateTowardsAbility also turns the unit towards the
					// target of the ability. Client and server do this independently of each other and
					// not in step - a hard correction on top gives the same jitter.
					const bool bCasts = DoesEntityHaveTag(
						EntityManager, ChunkCtx.GetEntity(EntityIdx), FMassStateCastingTag::StaticStruct());

					if (bIsFollowTarget || bHasAITarget || bIsFollowing || bAimsWithMouse || bCasts)
					{
						FinalKpRot *= 0.1f; // Strongly reduce replication influence
					}

					// ====================================================================================
					// LUX-ANPASSUNG (17.08.2026) - if the LOCAL player rotates this unit, the
					// replication no longer corrects its rotation AT ALL.
					//
					// Two measurement series showed that damping fundamentally is not enough here:
					// the server cannot catch up with the local rotation. It only follows at 20 Hz
					// (UMassRotateToMouseProcessor), snaps the angle to 15 degrees when sending
					// (net.RTS.ServerRep.AngleThresholdDeg) and rotates itself via slerp - measured
					// lags of up to 74 degrees. So every correction pulls the client to an
					// inherently outdated angle; its input pulls back. That is the jitter,
					// and it does not go away by pulling more slowly.
					//
					// Exactly one side is in charge: whoever moves the mouse determines the view direction.
					// ActiveRotationPlayerId is the right key for this - the server sets it
					// on activation, it is REPLICATED, and it names the player who owns the
					// rotation. Other units (including those of other players) keep being
					// corrected, there replication is the only source.
					//
					// The position remains authoritative - only the view angle follows locally.
					// ====================================================================================
					bool bLocalTurnAuthority = false;
					{
						const AActor* TurnActor = ActorList[EntityIdx].Get();
						const APlayerController* LocalPlayerController = World ? World->GetFirstPlayerController() : nullptr;

						// 1. The unit directly controlled by the local player: its view direction
						//    ALWAYS belongs to the player - no matter whether aiming, running or casting.
						//    MEASURED: the first criterion (ActiveRotationPlayerId) alone was not enough,
						//    because it is reset to -1 on cast start; exactly there the
						//    correction kept running (KpRot=0.50 at CastTag=1) and exactly there
						//    the jitter remained.
						if (const AControllerBase* ControlPC = Cast<AControllerBase>(LocalPlayerController))
						{
							if (TurnActor && ControlPC->CameraUnitWithTag == TurnActor)
							{
								bLocalTurnAuthority = true;
							}
						}

						// 2. Otherwise: every unit whose rotation the local player is currently driving
						//    (mouse aiming across several selected units).
						if (!bLocalTurnAuthority)
						{
							if (const ASpawnerUnit* TurnUnit = Cast<ASpawnerUnit>(TurnActor))
							{
								if (TurnUnit->ActiveRotationPlayerId >= 0)
								{
									const int32 LocalId = (LocalPlayerController && LocalPlayerController->PlayerState)
										? LocalPlayerController->PlayerState->GetPlayerId() : -2;
									bLocalTurnAuthority = (TurnUnit->ActiveRotationPlayerId == LocalId);
								}
							}
						}
					}
					if (bLocalTurnAuthority)
					{
						FinalKpRot = 0.f;
					}

					// ====================================================================================
					// LUX-ANPASSUNG (17.08.2026) - tolerance must not be finer than the transmission.
					//
					// MEASURED: the replicated yaw arrives exclusively in 15 degree steps
					// (120.0 / 60.0 / 15.0 / -60.0 / -135.0 ...), because the server snaps it before sending
					// - net.RTS.ServerRep.AngleThresholdDeg, default 15.
					// But the correction here already kicked in from MinYawErrorForCorrectionDeg = 2 degrees.
					// So the client chases a number that is NOT transmitted more precisely at all: up to
					// +-7.5 degrees of residual error are always present by design, the correction pulls
					// permanently against it, the local rotation pulls back - that is the jitter.
					//
					// Therefore: no correction below half the grid width. This is not a
					// tolerance "on suspicion" but exactly the resolution that arrives.
					// Whoever wants to correct more finely must first send more finely (lower the CVar) -
					// the rule then adapts automatically.
					// ====================================================================================
					static IConsoleVariable* CVarAngleGrid =
						IConsoleManager::Get().FindConsoleVariable(TEXT("net.RTS.ServerRep.AngleThresholdDeg"));
					const float GridSpacing = CVarAngleGrid ? CVarAngleGrid->GetFloat() : 15.f;
					const float EffectiveTolerance =
						FMath::Max(MinYawErrorForCorrectionDeg, GridSpacing * 0.5f + 1.f);

					// ====================================================================================
					// DIAGNOSTICS [RotDiag] (17.08.2026) - the damping did NOT fix the jitter.
					// So measure instead of turning the knob further. The line answers three questions:
					//   1. Does the entity on the CLIENT even carry the tags on which all
					//      protection rules depend? (MausTag/CastTag = 0 would mean: no rule applies.)
					//   2. Do client and server aim at the same point? (small error = yes; then it is
					//      a timing problem, not an aiming problem.)
					//   3. How strongly does replication still correct? (KpRot, step)
					// Only aiming/casting units, at most four lines per second.
					// ====================================================================================
					if ((bAimsWithMouse || bCasts) && World
						&& World->GetTimeSeconds() - LastRotDiagTime > 0.25f)
					{
						LastRotDiagTime = World->GetTimeSeconds();
						const float ClientYaw = ClientXf.GetRotation().Rotator().Yaw;
						const float ServerYaw = FinalXf.GetRotation().Rotator().Yaw;
						// AbilityTarget/DrehtZuFaeh answer the second finding: during the cast the server
						// rotates towards AbilityTargetLocation, the client derives the same rotation from
						// the REPLICATED value (CastingStateProcessor:
						// bRotateTowardsAbility = !AbilityTargetLocation.IsNearlyZero()).
						// If the client has a zero there, it does not rotate at all - that would be the
						// explanation for the measured constant 66 degree difference.
						const FVector AbilityTarget = AITargetList.IsValidIndex(EntityIdx)
							? AITargetList[EntityIdx].AbilityTargetLocation : FVector::ZeroVector;
						const bool bTurningToAbility = AITargetList.IsValidIndex(EntityIdx)
							&& AITargetList[EntityIdx].bRotateTowardsAbility;

					}


					if (bRotationYawOnly)
					{
						FRotator CurrentRotator = ClientXf.GetRotation().Rotator();
						FRotator TargetRotator = FinalXf.GetRotation().Rotator();
						float YawError = FRotator::NormalizeAxis(TargetRotator.Yaw - CurrentRotator.Yaw);

 					const float AbsYawError = FMath::Abs(YawError);
 					if (AbsYawError > ((bIsStationaryAttack && !bIsFollowing) ? 0.1f : EffectiveTolerance))
 					{
 						// NEW: Here too the correction strength fades in smoothly (except for stationary attacks, for immediate snapping)
 						const float RotSoftWeight = (bIsStationaryAttack && !bIsFollowing) ? 1.0f : FMath::Clamp((AbsYawError - EffectiveTolerance) / EffectiveTolerance, 0.0f, 1.0f);
 						const float FinalKpRotSoft = FinalKpRot * RotSoftWeight;

							// Apply proportional correction limited by MaxRotationCorrectionDegPerSec
							const float MaxStep = MaxRotationCorrectionDegPerSec * AccumulatedDelta;
							const float DesiredStep = YawError * FinalKpRotSoft;
							const float Step = FMath::Clamp(DesiredStep, -MaxStep, MaxStep);
							
							CurrentRotator.Yaw = FRotator::NormalizeAxis(CurrentRotator.Yaw + Step);
							ClientXf.SetRotation(CurrentRotator.Quaternion());
						}
					}
					else
					{
						// Full Rotation Slerp
						const FQuat CurrentRot = ClientXf.GetRotation();
						const FQuat TargetRot = FinalXf.GetRotation();
						
						// Angle distance for threshold check
						const float AngleRad = CurrentRot.AngularDistance(TargetRot);
						if (FMath::RadiansToDegrees(AngleRad) > EffectiveTolerance) // see grid width above
						{
							// We use FinalKpRot * 10.0f to keep it in a similar range as the original logic 
							// where InterpRate was around 5-10.
							ClientXf.SetRotation(FQuat::Slerp(CurrentRot, TargetRot, FMath::Min(1.0f, AccumulatedDelta * FinalKpRot * 10.f)));
						}
					}
				}
			}

			// d) Self-Heal
			if (AActor* OA = ActorList[EntityIdx].GetMutable())
			{
				if (NetIDList[EntityIdx].NetID.GetValue() == 0)
				{
					int32& Streak = ZeroIdStreak.FindOrAdd(OA);
					if (++Streak >= 3)
					{
						if (UMassActorBindingComponent* Bind = OA->FindComponentByClass<UMassActorBindingComponent>()) Bind->RequestClientMassLink();
						Streak = 0;
					}
				}
				else ZeroIdStreak.Remove(OA);
			}
		}
	});
}
