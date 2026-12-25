// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/WorkArea.h"
#include "Core/RTSLog.h"

#include "Characters/Unit/BuildingBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "EngineUtils.h"   // TActorIterator (AbandonIfUnclaimed: find a worker still walking here)
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (AI-only orphan cleanup)
#include "Core/WorkerData.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Net/UnrealNetwork.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Mass/Signals/MySignals.h"   // UnitSignals::Idle / GoToResourceExtraction (ReserveMiningSlotOrReassign follow-up)
#include "Engine/Texture.h"
#include "Actors/FogActor.h"   // IsWorldPositionRevealed (fog gate for planned build sites)
#include "Controller/PlayerController/CustomControllerBase.h"   // AlliedTeamsMask

// Sets default values
AWorkArea::AWorkArea()
{
 	// Set this actor to call Tick() every frame.  You can turn this off to improve performance if you don't need it.
	PrimaryActorTick.bCanEverTick = true;
	/*
	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
	*/
	SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	SetRootComponent(SceneRoot); // Set it as the root component
	
	Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Mesh"));
	Mesh->SetupAttachment(SceneRoot);
	//SetRootComponent(Mesh);
	
	// Set collision enabled 
	Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly); // Query Only (No Physics Collision)
	Mesh->SetCollisionObjectType(ECC_WorldStatic); // Object Type: WorldStatic
	Mesh->SetGenerateOverlapEvents(true);

	// Set collision responses
	Mesh->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block); // Visibility: Block
	Mesh->SetCollisionResponseToChannel(ECC_Camera, ECR_Overlap); // Camera: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Overlap); // WorldStatic: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Overlap); // WorldDynamic: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_Pawn, ECR_Overlap); // Pawn: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Overlap); // PhysicsBody: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Overlap); // Vehicle: Overlap
	Mesh->SetCollisionResponseToChannel(ECC_Destructible, ECR_Overlap); // Destructible: Overlap



	
	TriggerCapsule = CreateDefaultSubobject<UCapsuleComponent>(TEXT("TriggerCapsule"));
	TriggerCapsule->SetupAttachment(SceneRoot);
	TriggerCapsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TriggerCapsule->SetCollisionResponseToAllChannels(ECR_Ignore);
	TriggerCapsule->InitCapsuleSize(100.f, 100.0f);

	//SceneRoot->SetVisibility(false, true);
	
	//if (HasAuthority())
	//{
		bReplicates = true;
		//bAlwaysRelevant = true;
		//SetReplicateMovement(true);
	//}

	Mesh->SetIsReplicated(false); // was false
	MaxAvailableResourceAmount = AvailableResourceAmount;
	ShrinkResource = true;
}

// Called when the game starts or when spawned
void AWorkArea::BeginPlay()
{
	Super::BeginPlay();
	if (const UWorld* W = GetWorld())
	{
		DiagBirthTime = W->GetTimeSeconds();
	}
	// A growing place keeps the full amount its spawner gave it - it may start empty (AResourceGameMode spawns
	// the procedural places before the world's BeginPlay, so this runs after that).
	if (!bRegrows)
	{
		MaxAvailableResourceAmount = AvailableResourceAmount;
	}
	OriginalActorScale = GetActorScale3D();
	SetReplicateMovement(false);

	// Areas placed in the level carry their own value and get none from the player's placement
	// (SpawnWorkAreaReplicated) - an empty ConstructionUnitClass therefore takes the Blueprint's,
	// otherwise the handover fails (bConstructionUnitBuildsAlone) and the worker keeps building itself.
	if (HasAuthority() && !ConstructionUnitClass)
	{
		if (const AWorkArea* Default = GetClass()->GetDefaultObject<AWorkArea>())
		{
			ConstructionUnitClass = Default->ConstructionUnitClass;
		}
	}

	// Spawn hidden and let the FIRST TICK decide - deliberately not here.
	//
	// Build areas are created with a plain SpawnActor, so BeginPlay runs INSIDE the spawn call and
	// TeamId is only assigned on the line after it (AWorkingUnitBase::SpawnWorkAreaReplicated).
	// Evaluating here therefore reads TeamId 0, judges the area neutral, reveals it - and the fog
	// only caught up on the next tick. That was the one frame the enemy's build site flashed
	// through the fog. Starting hidden and letting the first tick answer costs an own area a single
	// frame of invisibility, which nobody can see.
	if (Type == WorkAreaData::BuildArea || Type == WorkAreaData::Base)
	{
		ApplyFogHidden(true);
		FogCheckTimer = FogCheckInterval;   // first Tick evaluates instead of waiting an interval
	}
	if (HasAuthority())
	{
		InitWorkerOverflowTimer();

		// A build area nobody ever claims must not sit on the map forever - it blocks placement for
		// everyone (a stray BroodHive area even ended up on an enemy DataCenter). After the timeout it
		// is removed and, if it had already been paid for, refunded.
		if (Type == WorkAreaData::BuildArea && AbandonTimeoutSeconds > 0.f)
		{
			GetWorld()->GetTimerManager().SetTimer(
				AbandonTimerHandle, this, &AWorkArea::AbandonIfUnclaimed, AbandonTimeoutSeconds, false);
		}

		// Recurring orphan check for AI-owned areas. The AI ownership test lives inside the callback, not
		// here: a build area can spawn before the controllers are up, and asking too early would answer
		// "not AI" for every area and silently disable the whole thing.
		if (Type == WorkAreaData::BuildArea && AiOrphanTimeoutSeconds > 0.f && AiOrphanCheckInterval > 0.f)
		{
			GetWorld()->GetTimerManager().SetTimer(
				AiOrphanTimerHandle, this, &AWorkArea::TickAiOrphanCheck, AiOrphanCheckInterval, true);
		}
	}
}

bool AWorkArea::IsOwnedByAiTeam() const
{
	const UWorld* World = GetWorld();
	if (!World) return false;

	// A team can carry MORE than one controller - the AI test level spectates team 2 with a human
	// camera controller while an RLAgent plays it. Returning the first match answered "player" for an
	// AI team, which silently disabled the orphan cleanup below for exactly that team. The team counts
	// as AI if ANY of its controllers is one.
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
		{
			if (PC->SelectableTeamId == TeamId && PC->bIsAi)
			{
				return true;
			}
		}
	}
	return false;
}

void AWorkArea::TickAiOrphanCheck()
{
	if (!HasAuthority()) return;
	if (Type != WorkAreaData::BuildArea) return;
	if (!IsOwnedByAiTeam()) return;   // the human player manages their own areas

	// Cheap claims first. Note that StartedBuilding is deliberately NOT one of them: an area whose
	// builder died mid-build keeps StartedBuilding=true forever and is precisely what has to go.
	if (ConstructionUnit || Building || bFinalBuildingSpawned || Workers.Num() > 0)
	{
		AiOrphanElapsed = 0.f;
		bAiOrphanWasClaimed = true;
		return;
	}

	// StartedBuilding/bConstructionUnitSpawned survive the death of the builder, so they are proof that
	// this area WAS claimed once - not proof that it still is. They only pick the timeout, never skip it.
	if (StartedBuilding || bConstructionUnitSpawned)
	{
		bAiOrphanWasClaimed = true;
	}

	// A unit still walking here counts as a claim - it carries the area as its BuildArea and shows up in
	// none of the fields above. Skipping this check is what made the one-shot abandon timer delete areas
	// whose builder was merely on the way, cutting the Xeno base from ~14-22 buildings down to 5-7.
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		const AUnitBase* Unit = *It;
		if (IsValid(Unit) && Unit->BuildArea == this)
		{
			AiOrphanElapsed = 0.f;
			bAiOrphanWasClaimed = true;
			return;
		}
	}

	AiOrphanElapsed += AiOrphanCheckInterval;

	// Nobody is on this area, so it must not keep claiming to be spoken for: GetClosestBuildPlaces filters
	// out everything with PlannedBuilding=true, which means a flag left over from a builder that never
	// arrived hides the area from every future worker. Clearing it gives the area one honest chance to be
	// picked up again before the timeout below removes it.
	if (PlannedBuilding && !StartedBuilding)
	{
		PlannedBuilding = false;
	}

	// An area that was claimed and lost its builder is dead and goes on the short timeout. One that was
	// never claimed at all may simply be queued behind a busy worker, so it gets the long grace period.
	const float Timeout = bAiOrphanWasClaimed ? AiOrphanTimeoutSeconds : AiUnclaimedTimeoutSeconds;
	if (Timeout <= 0.f || AiOrphanElapsed < Timeout) return;

	// Only refund what was actually taken - the cost is charged when a worker STARTS building.
	if (IsPaid)
	{
		if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode()))
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary,   TeamId, ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, TeamId, ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary,  TeamId, ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare,      TeamId, ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic,      TeamId, ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, TeamId, ConstructionCost.LegendaryCost);
		}
	}


	// The worker was consumed for this area - if construction aborts, the team gets it
	// back. Otherwise every discarded build order permanently costs a worker.
	RespawnConsumedWorker();

	GetWorld()->GetTimerManager().ClearTimer(AiOrphanTimerHandle);
	Destroy();
}

void AWorkArea::AbandonIfUnclaimed()
{
	if (!HasAuthority()) return;

	// Claimed in any way? Then leave it alone: a worker started, the ConstructionUnit spawned, or the
	// finished building already exists.
	if (StartedBuilding || bConstructionUnitSpawned || ConstructionUnit || Building || Workers.Num() > 0)
	{
		return;
	}

	// A worker still WALKING here counts as assigned - it appears in none of the fields above, it only
	// carries this area as its BuildArea. Without this check the timer deleted areas whose builder was
	// simply still on the way; measured, it wiped CarapacePod/LarvalPod/BroodHive/Bunker areas
	// repeatedly and cut the Xeno base from ~14-22 buildings down to 5-7. The defense push (+2800)
	// made it worst for defense areas, which have the longest walk.
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (IsValid(Unit) && Unit->BuildArea == this)
		{
			return;
		}
	}

	// Only refund what was actually taken - the cost is charged when a worker STARTS building, so an
	// area that never got that far was never paid for.
	if (IsPaid)
	{
		if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode()))
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary,   TeamId, ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, TeamId, ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary,  TeamId, ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare,      TeamId, ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic,      TeamId, ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, TeamId, ConstructionCost.LegendaryCost);
		}
	}


	// The worker was consumed for this area - if construction aborts, the team gets it
	// back. Otherwise every discarded build order permanently costs a worker.
	RespawnConsumedWorker();

	Destroy();
}

void AWorkArea::InitWorkerOverflowTimer()
{
	if (Type == WorkAreaData::BuildArea && WorkerReturnDelay > 0.f)
	{
		GetWorld()->GetTimerManager().SetTimer(
			OverflowWorkersTimerHandle,
			this,
			&AWorkArea::OnOverflowTimer,
			WorkerReturnDelay,
			true // loop
		);
		return;
	}

	// Resource deposits need the same tick, for the stale-entry purge at the top of OnOverflowTimer rather
	// than for overflow. This timer used to be build-areas-only, which is precisely why deposits were the
	// places that accumulated phantom workers and kept reporting "1/3" with nobody mining.
	const bool bIsResourceType = (Type == WorkAreaData::Primary || Type == WorkAreaData::Secondary ||
		Type == WorkAreaData::Tertiary || Type == WorkAreaData::Rare || Type == WorkAreaData::Epic ||
		Type == WorkAreaData::Legendary);

	if (bIsResourceType && HasAuthority())
	{
		GetWorld()->GetTimerManager().SetTimer(
			OverflowWorkersTimerHandle,
			this,
			&AWorkArea::OnOverflowTimer,
			2.0f,
			true // loop
		);
	}
}

void AWorkArea::AddAreaToGroup_Implementation()
{
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

	if(ResourceGameMode)
	{
		switch (Type)
		{
		case WorkAreaData::Primary:
			ResourceGameMode->WorkAreaGroups.PrimaryAreas.Add(this);
			break;
		case WorkAreaData::Secondary:
			ResourceGameMode->WorkAreaGroups.SecondaryAreas.Add(this);
			break;
		case WorkAreaData::Tertiary:
			ResourceGameMode->WorkAreaGroups.TertiaryAreas.Add(this);
			break;
		case WorkAreaData::Rare:
			ResourceGameMode->WorkAreaGroups.RareAreas.Add(this);
			break;
		case WorkAreaData::Epic:
			ResourceGameMode->WorkAreaGroups.EpicAreas.Add(this);
			break;
		case WorkAreaData::Legendary:
			ResourceGameMode->WorkAreaGroups.LegendaryAreas.Add(this);
			break;
		/*case WorkAreaData::Base:
			ResourceGameMode->WorkAreaGroups.BaseAreas.Add(this);
			break;*/
		case WorkAreaData::BuildArea:
			ResourceGameMode->WorkAreaGroups.BuildAreas.Add(this);
			break;
		default:
			// Handle any cases not explicitly covered
				break;
		}
	}
}

void AWorkArea::RemoveAreaFromGroup_Implementation()
{
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

	if(ResourceGameMode)
	{
		switch (Type)
		{
		case WorkAreaData::Primary:
			ResourceGameMode->WorkAreaGroups.PrimaryAreas.Remove(this);
			break;
		case WorkAreaData::Secondary:
			ResourceGameMode->WorkAreaGroups.SecondaryAreas.Remove(this);
			break;
		case WorkAreaData::Tertiary:
			ResourceGameMode->WorkAreaGroups.TertiaryAreas.Remove(this);
			break;
		case WorkAreaData::Rare:
			ResourceGameMode->WorkAreaGroups.RareAreas.Remove(this);
			break;
		case WorkAreaData::Epic:
			ResourceGameMode->WorkAreaGroups.EpicAreas.Remove(this);
			break;
		case WorkAreaData::Legendary:
			ResourceGameMode->WorkAreaGroups.LegendaryAreas.Remove(this);
			break;
		/* case WorkAreaData::Base:
			ResourceGameMode->WorkAreaGroups.BaseAreas.Remove(this);
			break; */
		case WorkAreaData::BuildArea:
			ResourceGameMode->WorkAreaGroups.BuildAreas.Remove(this);
			break;
		default:
			// Handle any cases not explicitly covered
				break;
		}
	}
}
// Called every frame
void AWorkArea::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (FinishedBuilding && !bHiddenForFinishedBuilding)
	{
		HideWhenFinishedBuildingVisible();
	}

	
	if(Building && Building->GetUnitState() == UnitData::Dead)
	{
		PlannedBuilding = false;
		SetStartedBuilding(false);
		Building = nullptr;
	}

	// If our construction unit (e.g. the extension build drone) was killed mid-build, tear the site down too.
	if (ConstructionUnit && ConstructionUnit->GetUnitState() == UnitData::Dead)
	{
		Destroy();
		return;
	}

	
	ControlTimer += DeltaTime;
	if(ControlTimer >= ResetStartBuildTime)
	{
		if(!Building || (PlannedBuilding && !StartedBuilding))
		{
			if (Workers.Num() == 0)
			{
				PlannedBuilding = false;
				SetStartedBuilding(false);
			}
		}
		ControlTimer = 0.f;
	}

	// Kept hidden while building: if something on the client makes the mesh visible again
	// (dropping, fog, construction unit), this takes it back immediately. Just one comparison per tick.
	if (bMeshHiddenByBuildStart && Mesh && Mesh->IsVisible())
	{
		Mesh->SetVisibility(false, /*bPropagateToChildren=*/false);
	}

	if (bMIDEnabled && WorkAreaMID)
	{
		float Value = (BuildTime > 0.f) ? FMath::Pow(FMath::Clamp(CurrentBuildTime / BuildTime, 0.0f, 1.0f), MaterializePower) : 0.0f;
		WorkAreaMID->SetScalarParameterValue(MaterializeParameterName, Value);
		for (UMaterialInstanceDynamic* SlotMID : AdditionalSlotMIDs)
		{
			SlotMID->SetScalarParameterValue(MaterializeParameterName, Value);
		}
	}

	UpdateFogVisibility(DeltaTime);
}

void AWorkArea::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	// There used to be a DISABLE_REPLICATED_PRIVATE_PROPERTY(AActor, bHidden) here to take bHidden out
	// of replication and keep SetActorHiddenInGame. That did NOT work -
	// the building sites stayed invisible on the dedicated server. The solution now lives in
	// ApplyFogHidden, which no longer touches any replicated flag.

	DOREPLIFETIME(AWorkArea, AreaEffect);
	DOREPLIFETIME(AWorkArea, Mesh);
	DOREPLIFETIME(AWorkArea, TeamId);
	DOREPLIFETIME(AWorkArea, bConstructionUnitBuildsAlone);
	DOREPLIFETIME(AWorkArea, IsNoBuildZone);
	DOREPLIFETIME(AWorkArea, ConstructionUnitClass);
	DOREPLIFETIME(AWorkArea, ConstructionUnit);
	DOREPLIFETIME(AWorkArea, BuildingClass);
	DOREPLIFETIME(AWorkArea, ScaleConstructionUnit);
	DOREPLIFETIME(AWorkArea, DroneVerticalOffset);
	DOREPLIFETIME(AWorkArea, DroneBuildingHeightOverride);
	DOREPLIFETIME(AWorkArea, IsExtensionArea);
	DOREPLIFETIME(AWorkArea, Workers);
	DOREPLIFETIME(AWorkArea, MaxWorkerCount);
	DOREPLIFETIME(AWorkArea, CurrentWorkers);
	DOREPLIFETIME(AWorkArea, PlannedBuilding);
	DOREPLIFETIME(AWorkArea, StartedBuilding);
	DOREPLIFETIME(AWorkArea, FinishedBuilding);
	DOREPLIFETIME(AWorkArea, bMIDEnabled);
	DOREPLIFETIME(AWorkArea, BuildTime);
	DOREPLIFETIME(AWorkArea, CurrentBuildTime);
	DOREPLIFETIME(AWorkArea, AvailableResourceAmount);
	DOREPLIFETIME(AWorkArea, bRegrows);
	DOREPLIFETIME(AWorkArea, bDepleted);
	DOREPLIFETIME(AWorkArea, MaxAvailableResourceAmount);
	DOREPLIFETIME(AWorkArea, ShrinkResource);
	DOREPLIFETIME(AWorkArea, AreaDropped);
	DOREPLIFETIME(AWorkArea, bPlaceOnResource);
	DOREPLIFETIME(AWorkArea, RequiredResourceType);
	DOREPLIFETIME(AWorkArea, TargetResourcePlace);
	DOREPLIFETIME(AWorkArea, OccupyingBuildArea);
	DOREPLIFETIME(AWorkArea, OccupyingBuilding);
}

bool AWorkArea::IsPlacementAllowed_Implementation(FText& OutReason)
{
    // Default: no extra rule. Projects override this in a child class.
    return true;
}

void AWorkArea::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// [Bauweg] Stage 2.5: balance per building site. An area that vanishes without a building has
	// either never seen a worker (then it is the assignment) or it has (then it is the way
	// or the abort). Only with this distinction can the 9 percent rate be explained.
	if (HasAuthority() && ConstructionCost.PrimaryCost + ConstructionCost.SecondaryCost > 0.f)
	{
		const UWorld* W = GetWorld();
		const float Lifetime = (W && DiagBirthTime >= 0.f) ? (W->GetTimeSeconds() - DiagBirthTime) : -1.f;

		UE_LOG(LogRTSActor, Warning,
			TEXT("[Bauweg] Team=%d Flaeche ENDE: %s fertig=%d ArbeiterMax=%d ArbeiterJetzt=%d Lebensdauer=%.0fs Grund=%d"),
			TeamId, *GetName(), bFinalBuildingSpawned ? 1 : 0, DiagMaxWorkers, Workers.Num(),
			Lifetime, (int32)EndPlayReason);

		// [Bauweg] WHO destroys an area that has only just been created?
		//
		// Measured on 18.08.: of 32 fired LaravalPod rules only 20 became a building site, and
		// EVERY failed area carried the same signature - ArbeiterMax=0, lifetime≈0s, Grund=0
		// (Destroyed). So it dies in the same tick in which it is created, before a worker can be
		// assigned to it. All known paths are ruled out individually: drop rejection (0
		// for pods), displacement ([Bauwahl] VERDRAENGT: 0), rule rejection (the rule fired),
		// ability activation (0 rejections for this team). That leaves the caller as the only
		// remaining unknown - and the line alone cannot name it.
		//
		// Narrowly scoped so it does not become a permanent barrage: only areas without a building, without ever
		// a worker and with less than one second of lifetime. According to the measurement that is about 16 to 20
		// per match. Diagnostics - remove before shipping.
		if (EndPlayReason == EEndPlayReason::Destroyed
			&& !bFinalBuildingSpawned
			&& DiagMaxWorkers == 0
			&& Lifetime >= 0.f && Lifetime < 1.f)
		{
			FDebug::DumpStackTraceToLog(TEXT("[Bauweg] Flaeche STARB SOFORT - Aufrufer:"), ELogVerbosity::Warning);
		}
	}

	// Release the resource-place links. A BuildArea that ends (built, cancelled, rejected) frees its
	// place - the finished building took over by then. A resource place that ends (depleted) leaves
	// its building and BuildArea without a place.
	if (HasAuthority())
	{
		if (IsValid(TargetResourcePlace) && TargetResourcePlace->OccupyingBuildArea == this)
		{
			TargetResourcePlace->OccupyingBuildArea = nullptr;
		}
		TargetResourcePlace = nullptr;

		if (IsValid(OccupyingBuildArea) && OccupyingBuildArea->TargetResourcePlace == this)
		{
			OccupyingBuildArea->TargetResourcePlace = nullptr;
		}
		OccupyingBuildArea = nullptr;

		if (IsValid(OccupyingBuilding) && OccupyingBuilding->ExtractionResourcePlace == this)
		{
			OccupyingBuilding->ExtractionResourcePlace = nullptr;
		}
		OccupyingBuilding = nullptr;
	}

	Super::EndPlay(EndPlayReason);
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(OverflowWorkersTimerHandle);
	}
}

bool AWorkArea::HandOverToConstructionUnit(AWorkingUnitBase* Worker)
{
	UWorld* World = GetWorld();
	if (!World || !HasAuthority() || !IsValid(Worker))
	{
		return false;
	}

	// Enable the extension path BEFORE the ConstructionUnit is created:
	// Server_SpawnExtensionConstructionUnit bails out immediately on !IsExtensionArea, and the
	// progress path in the UnitStateProcessor uses the same flag to decide who drives the counter.
	IsExtensionArea = true;

	AExtendedControllerBase* Controller = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (AExtendedControllerBase* AsExtended = Cast<AExtendedControllerBase>(It->Get()))
		{
			Controller = AsExtended;
			break;
		}
	}

	if (!Controller)
	{
		// Without a controller no ConstructionUnit - then better stick with the old path than
		// leave the area with IsExtensionArea set and without a builder.
		IsExtensionArea = false;
		return false;
	}

	// AWorkingUnitBase is the PARENT TYPE of AUnitBase, hence a downcast instead of a
	// silent conversion.
	AUnitBase* WorkerAsUnit = Cast<AUnitBase>(Worker);
	if (!WorkerAsUnit)
	{
		IsExtensionArea = false;
		return false;
	}

	// Server_SpawnExtensionConstructionUnit derives the rotation from the worker's position relative to the
	// area - right for extensions (they should attach to the host building), wrong
	// here: then every Xeno building would face the direction the worker happened to come from.
	// So remember the intended rotation and restore it afterwards.
	const FRotator IntendedRotation = ServerMeshRotationBuilding;
	Controller->Server_SpawnExtensionConstructionUnit(WorkerAsUnit, this);
	ServerMeshRotationBuilding = IntendedRotation;
	if (ConstructionUnit)
	{
		ConstructionUnit->SetActorRotation(IntendedRotation);
		// Server_SpawnExtensionConstructionUnit also set the mesh rotation to the worker direction
		// (visible only on the server) - back to that of the class, as on the clients.
		if (const AUnitBase* ClassDefault = ConstructionUnit->GetClass()->GetDefaultObject<AUnitBase>())
		{
			ConstructionUnit->ServerMeshRotation = ClassDefault->ServerMeshRotation;
			ConstructionUnit->SetMeshRotationServer();
		}
	}

	if (!ConstructionUnit)
	{
		IsExtensionArea = false;
		return false;
	}

	// Only now consume the worker. The class is remembered so an abort can put a replacement
	// at the building site.
	ConsumedWorkerClass = Worker->GetClass();
	RemoveWorkerFromArray(Worker);
	Worker->BuildArea = nullptr;


	// Via the hit points, because the whole cleanup chain hangs on them (supply back,
	// state Dead, collision off). A mere SetUnitState(Dead) would skip half
	// of that.
	Worker->SetHealth(0.f);
	return true;
}

void AWorkArea::RespawnConsumedWorker()
{
	UWorld* World = GetWorld();
	if (!World || !HasAuthority() || !ConsumedWorkerClass)
	{
		return;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(World->GetAuthGameMode());
	if (!GameMode)
	{
		return;
	}

	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	const FVector BuildingLocation = GetActorLocation();
	AUnitBase* Fallback = World->SpawnActor<AUnitBase>(ConsumedWorkerClass, BuildingLocation, GetActorRotation(), SpawnParams);
	if (!Fallback)
	{
		return;
	}

	Fallback->TeamId = TeamId;
	Fallback->SetUnitState(UnitData::Idle);
	GameMode->AddUnitIndexAndAssignToAllUnitsArray(Fallback);


	// Replace only once.
	ConsumedWorkerClass = nullptr;
}
