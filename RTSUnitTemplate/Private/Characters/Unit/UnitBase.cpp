// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Unit/UnitBase.h"
#include "Core/RTSLog.h"
#include "System/DeathVFXBudgetSubsystem.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Components/DecalComponent.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameModes/ResourceGameMode.h"
#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/Waypoint.h"
#include "GAS/AttributeSetBase.h"
#include "AbilitySystemComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "AIController.h"
#include "NavCollision.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Components/CapsuleComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/Projectile.h"
#include "Hud/HUDBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "System/LogisticsSubsystem.h"
#include "Navigation/CrowdAgentInterface.h"
#include "Navigation/CrowdManager.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/RTSBuildingGapSubsystem.h"
#include "Components/BoxComponent.h"
#include "Core/CollisionUtils.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitTimerWidget.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Widgets/SquadHealthBar.h"
#include "EngineUtils.h"
#include "System/PlayerTeamSubsystem.h"
#include "Components/AudioComponent.h"
#include "NiagaraComponent.h"
#include <climits>
// Mass includes for follow application and spawn return adjustments
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSDeathBlast.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "MassReplicationFragments.h"
#include "System/AutoAbilitySubsystem.h"
#include "Components/UnitAudioComponent.h"

const FName AUnitBase::BoxCollisionTag = TEXT("BoxCollision");

AControllerBase* ControllerBase;
// Sets default values
AUnitBase::AUnitBase(const FObjectInitializer& ObjectInitializer):Super(ObjectInitializer)
{
 	// Set this character to call Tick() every frame.  You can turn this off to improve performance if you don't need it.
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickInterval = TickInterval; 
	bUseControllerRotationPitch = false;
	bUseControllerRotationYaw = false;
	bUseControllerRotationRoll = false;

	// We replicate now via Mass
	//GetCharacterMovement()->SetIsReplicated(false);
	/*
	GetCharacterMovement()->bOrientRotationToMovement = true;
	GetCharacterMovement()->RotationRate = FRotator(0.0f, 600.0f, 0.0f);
	GetCharacterMovement()->SetIsReplicated(true);
	*/
	
	Niagara_A = CreateDefaultSubobject<UNiagaraComponent>(TEXT("Niagara"));
	Niagara_A->SetupAttachment(RootComponent);
	Niagara_A->SetIsReplicated(false);
	
	Niagara_B = CreateDefaultSubobject<UNiagaraComponent>(TEXT("Niagara_B"));
	Niagara_B->SetupAttachment(RootComponent);
	Niagara_B->SetIsReplicated(false);

	//SetReplicates(false);
	//bReplicates = false;
	
	//SetReplicates(true);
	//bReplicates = true;

	AbilitySystemComponent = CreateDefaultSubobject<UAbilitySystemComponentBase>("AbilitySystemComp");
	
	if(ensure(AbilitySystemComponent != nullptr))
	{
		AbilitySystemComponent->SetIsReplicated(true);
		AbilitySystemComponent->SetReplicationMode(EGameplayEffectReplicationMode::Minimal);
		// We switched to Minimal
		//AbilitySystemComponent->SetReplicationMode(EGameplayEffectReplicationMode::Full);
	}
	
	Attributes = CreateDefaultSubobject<UAttributeSetBase>("Attributes");

	// Example: Inside AUnitBase::AUnitBase() constructor
	UCharacterMovementComponent* MoveComp = GetCharacterMovement();
	if (MoveComp)
	{
		MoveComp->bUseRVOAvoidance = true;
		MoveComp->AvoidanceWeight = 1.0f;         // Higher weight = higher priority
		MoveComp->SetAvoidanceEnabled(true);  // Adjust based on unit size
		MoveComp->AvoidanceConsiderationRadius = 100.0f; // How far to check for obstacles
	}

	SetCanAffectNavigationGeneration(true, true); // Enable dynamic NavMesh updates
	GetCapsuleComponent()->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);


	// Force navigation update
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (NavSys)
	{
		NavSys->UpdateActorInNavOctree(*this); // Update NavMesh representation
	}
	

	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicates(true);
	SetNetUpdateFrequency(2);
	SetMinNetUpdateFrequency(1);
	GetCharacterMovement()->SetIsReplicated(false);
	GetCapsuleComponent()->SetIsReplicated(false);

	GetMesh()->SetIsReplicated(false);
	ISMComponent->SetIsReplicated(false);
	NavObstaclePadding = 5.0f;
	bIsBuilding = false;
}

// Called when the game starts or when spawned
void AUnitBase::ApplyStartupSupplyCost()
{
	if (bStartupSupplyCharged || !HasAuthority())
	{
		return;
	}

	// Level-placed units only. A trained unit already pays supply through its production ability, so
	// charging it here as well would bill it twice.
	if (!IsNetStartupActor())
	{
		return;
	}

	// Buildings are left out on purpose: several of them GRANT capacity, and they pay their own
	// ConstructionCost. This is about the army a faction starts the match with.
	if (bIsBuilding || bIsConstructionUnit)
	{
		return;
	}

	const int32 Amount = (StartupSupplyCost > 0) ? StartupSupplyCost : UnitSpaceNeeded;
	if (Amount <= 0)
	{
		return;
	}

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr);
	if (!ResourceGameMode)
	{
		return;
	}

	static const EResourceType AllTypes[] = {
		EResourceType::Primary, EResourceType::Secondary, EResourceType::Tertiary,
		EResourceType::Rare, EResourceType::Epic, EResourceType::Legendary };

	// MEASUREMENT: name the source so the balance can be summed per origin.
	const RTSSupplyMeasurement::FSource SupplySource(*FString::Printf(TEXT("Startkosten:%s"), *GetName()));

	for (const EResourceType SupplyType : AllTypes)
	{
		if (!ResourceGameMode->IsSupplyLikeResource(SupplyType))
		{
			continue;
		}
		// Negative means "pay": ModifyResource inverts the sign for supply-like resources, so this
		// raises the used amount exactly as training the unit would have.
		ResourceGameMode->ModifyResource(SupplyType, TeamId, -(float)Amount);
	}

	// Remember the exact figure so ReleaseUnitSupply hands back what was taken, not an estimate.
	ChargedSupplyAmount = Amount;
	bSupplyAmountKnown = true;
	bStartupSupplyCharged = true;
}

void AUnitBase::ReleaseUnitSupply()
{
	if (bSupplyReleased || !HasAuthority())
	{
		return;
	}
	bSupplyReleased = true;

	// Buildings hand back their GRANTED capacity through ReleaseSupplyCapacity() instead.
	//
	// Construction units belong in the same exclusion, and leaving them out was the sign error
	// behind a NEGATIVE used supply ("-55/70"): ApplyStartupSupplyCost skips them explicitly, so
	// they never pay - but every one of them refunded UnitSpaceNeeded on death. One building site
	// per building, dozens per match, each one subtracting from a counter it had never added to.
	if (bIsBuilding || bIsConstructionUnit)
	{
		return;
	}

	// Hand back exactly what was billed - and nothing at all when nothing was recorded.
	//
	// bSupplyAmountKnown is set by the two paths that actually charge: ApplyStartupSupplyCost for
	// level-placed units, and the spawn path for units trained by an ability. Everything else -
	// units placed by the GameMode spawn table, for instance - never paid, so it must not refund.
	// The old fallback to UnitSpaceNeeded is exactly what drove the used amount below zero and
	// produced the "-55/70" in the UI: a refund is only correct against a charge.
	if (!bSupplyAmountKnown)
	{
		// Named so an unpaid-but-refunding path can be identified instead of guessed at. Rate is
		// self-limiting: this runs once per unit, at death.
		return;
	}

	const int32 Amount = ChargedSupplyAmount;
	if (Amount <= 0)
	{
		return;
	}

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr);
	if (!ResourceGameMode)
	{
		return;
	}

	static const EResourceType AllSupplyTypes[] = {
		EResourceType::Primary, EResourceType::Secondary, EResourceType::Tertiary,
		EResourceType::Rare, EResourceType::Epic, EResourceType::Legendary };

	// MEASUREMENT: the unit's refund on death - the counterpart to the payment by the ability.
	const RTSSupplyMeasurement::FSource SupplySource(*FString::Printf(TEXT("Einheitentod:%s"), *GetName()));

	for (const EResourceType SupplyType : AllSupplyTypes)
	{
		if (!ResourceGameMode->IsSupplyLikeResource(SupplyType))
		{
			continue;
		}
		// Positive here: ModifyResource inverts the sign for supply-like resources, so this LOWERS
		// the used amount - the opposite of the charge in ApplyStartupSupplyCost.
		//
		// Named refund. The floor in ModifyResource still catches a refund against an empty
		// counter, but a floor that fires silently only hides the imbalance; this line says WHICH
		// unit refunded more than its side had ever paid.
		const float UsedBefore = ResourceGameMode->GetResource(TeamId, SupplyType);
		ResourceGameMode->ModifyResource(SupplyType, TeamId, (float)Amount);
	}
}

void AUnitBase::Destroyed()
{
	// Measurement: DEATH/disappearance of a unit. Counterpart to [EinheitAuf].
	// Destroyed() fires exactly once per actor - the signal path used earlier
	// (UnitStateProcessor::HandleStartDead) fired over a thousand times for ONE dead building
	// and thereby counted signal calls instead of deaths. Pure logging line.
	// Record the position: it distinguishes two explanations for the doubled Xeno loss rate
	// proven in R125 (31 against 17 at equal production).
	// Widely scattered death places -> the units arrive one by one.
	// Clustered death places on the way -> melee dies before ranged.
	// The Xeno base is at (6023, -6839); the distance to it is computed during
	// evaluation, not here - the log should stay raw.
	// Additionally the ACTOR NAME: only with it can ONE worker be tracked. In R137
	// 96 "worker deaths" per run stayed unexplained - combat is ruled out (only
	// 0-3 enemies in the base) and construction consumption too (the worker survives
	// construction completion, UnitStateProcessor:565-579 sends it SetUnitStatePlaceholder).
	// That leaves the suspicion that Destroyed() does not report a death here at all but
	// an actor swap. If the same name later shows up again in [EinheitAuf],
	// it is not a death. Diagnostic line - remove before shipping.
	// STATE at disappearance - that is the decisive column. Combat,
	// construction consumption and measurement error are ruled out as causes (R137), so
	// the line itself has to say WHAT the unit was doing. Correlation tests
	// did not hold up here: at 0.41 spawns/s the chance expectation
	// for a 3 s window is already ~70 %, so a hit share is worthless.
	const FVector BuildingLocation = GetActorLocation();

	Super::Destroyed();
}


void AUnitBase::BeginPlay()
{
	// Local unit audio (movement loop sound, boss roar): polled timers in UUnitAudioComponent (22.12.2026, same
	// conditions and intervals as before, when they were members of AUnitBase).
	if ((MovementLoopSound || RoarSound) && GetNetMode() != NM_DedicatedServer)
	{
		if (UUnitAudioComponent* Audio = EnsureUnitAudio())
		{
			Audio->StartPolling();
		}
	}
	// The attack flame starts hidden (shown by MultiCastStartAttackEvent).
	if (bShowNiagaraAWhileAttacking && Niagara_A)
	{
		Niagara_A->SetAutoActivate(false);
		Niagara_A->Deactivate();
		Niagara_A->SetHiddenInGame(true);
	}
	// Set the tick HERE and not only in the constructor.
	//
	// WHY: the constructor writes PrimaryActorTick.TickInterval from the C++ value (0.25 s).
	// Afterwards the Blueprint puts its own defaults on top - if its "Tick
	// Interval" field says 0, the unit ticks EVERY frame again, and the C++ value has no effect.
	// Exactly this case was found in the unit Blueprint on 17.09.2026. The same trap has
	// occurred several times in the project: a Blueprint default silently masks the code.
	//
	// The actor tick carries no movement - that comes from the Mass processors. So 0.25 s is
	// enough. Whoever needs more for a single unit sets TickInterval on it lower.
	if (TickInterval > 0.f)
	{
		SetActorTickInterval(TickInterval);
	}

	Super::BeginPlay();

	// Since 21.09.2026 collision lives EXCLUSIVELY in the Blueprint.
	//
	// Until then RTS.Units.NoCollision here turned off the capsule of every unit except heroes,
	// buildings and construction sites at start. User requirement: "We want no runtime code, it
	// should be switched off in the BP." The capsules of the unit Blueprints are therefore now
	// set to NoCollision themselves; only the four directly controlled units keep QueryOnly.
	//
	// Whoever wants to change a unit's collision changes it on the Blueprint - not here.

	// Measurement: CREATION of a unit. Counterpart is [EinheitAb] in the death path
	// (UnitStateProcessor::HandleStartDead). The class name carries faction AND type,
	// so it is enough - TeamId is not yet reliably set at this point.
	// Purpose: the question "do the units die or are they never created?"
	// can ONLY be answered through events, never through samples of the
	// inventory count - loss and new builds would otherwise cancel out within the sampling interval.
	// Actor name as in [EinheitAb] - only the pair allows following ONE actor over
	// its lifetime (see the reasoning there).

	if (APlayerController* PC = GetWorld()->GetFirstPlayerController())

	{
		if (AHUDBase* HUD = Cast<AHUDBase>(PC->GetHUD()))
		{
			HUD->RegisterUnit(this);
		}
	}
	
	BoxCollisionComponent = FCollisionUtils::FindTaggedBoxComponent(this);
	
	ControllerBase = Cast<AControllerBase>(GetWorld()->GetFirstPlayerController());
	SetupTimerWidget();
	
	SetReplicateMovement(false);

	if (HasAuthority())
	{
		// Deferred: TeamId is not reliable at BeginPlay, same reason the supply-granting buildings wait.
		FTimerHandle StartupSupplyHandle;
		GetWorldTimerManager().SetTimer(StartupSupplyHandle, this, &AUnitBase::ApplyStartupSupplyCost, 0.5f, false);
	}

	if (HasAuthority())
	{
		SetMeshRotationServer();
		if (UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>())
		{
			AlliedTeamsMask = TeamSubsystem->GetAlliedTeamsMask(TeamId);
		}
	}
	
	
	if (AbilitySystemComponent)
	{
		AbilitySystemComponent->GetGameplayAttributeValueChangeDelegate(UAttributeSetBase::GetHealthAttribute()).AddUObject(this, &AUnitBase::OnAttributeChanged);
		AbilitySystemComponent->GetGameplayAttributeValueChangeDelegate(UAttributeSetBase::GetShieldAttribute()).AddUObject(this, &AUnitBase::OnAttributeChanged);
	}
	

	InitHealthbarOwner();
}



void AUnitBase::InitHealthbarOwner()
{
	UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		
	if (HealthBarWidget)
	{
		HealthBarWidget->SetOwnerActor(this);
		HealthWidgetRelativeOffset = HealthWidgetComp->GetRelativeLocation();
	}
	// Ensure proper widget for squads
	EnsureSquadHealthbarState();
}

void AUnitBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (APlayerController* PC = GetWorld()->GetFirstPlayerController())
	{
		if (AHUDBase* HUD = Cast<AHUDBase>(PC->GetHUD()))
		{
			HUD->UnregisterUnit(this);
		}
	}

	Super::EndPlay(EndPlayReason);
}

void AUnitBase::EnsureSquadHealthbarState()
{
	if (!HealthWidgetComp) return;
	if (SquadId <= 0) return; // Regular units keep their own healthbar

	// Select designated owner: alive squadmate with smallest UnitIndex; fallback to first found
	AUnitBase* Best = nullptr;
	int32 BestIndex = TNumericLimits<int32>::Max();
	UWorld* World = GetWorld();
	if (!World) return;

	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* U = *It;
		if (!U || U->TeamId != TeamId || U->SquadId != SquadId) continue;
		if (U->GetUnitState() == UnitData::Dead) continue;
		int32 Index = U->UnitIndex;
		if (Index < 0) Index = INT_MAX - 1; // push invalids back
		if (!Best || Index < BestIndex)
		{
			Best = U;
			BestIndex = Index;
		}
	}

	if (!Best)
	{
		// No alive squadmates: hide this component just in case
		OpenHealthWidget = false;
		if (UUserWidget* UW = HealthWidgetComp->GetUserWidgetObject())
		{
			UW->SetVisibility(ESlateVisibility::Collapsed);
		}
		HealthWidgetComp->SetVisibility(false);
		return;
	}

	if (Best == this)
	{
		// This unit is the designated owner: ensure Squad widget is used
		if (!HealthWidgetComp->GetUserWidgetObject() || !HealthWidgetComp->GetUserWidgetObject()->IsA(USquadHealthBar::StaticClass()))
		{
			HealthWidgetComp->SetWidgetClass(USquadHealthBar::StaticClass());
			// Force-create the widget instance so we can set it up immediately
			HealthWidgetComp->InitWidget();
		}
		else if (!HealthWidgetComp->GetUserWidgetObject())
		{
			HealthWidgetComp->InitWidget();
		}

		if (UUnitBaseHealthBar* HB = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject()))
		{
			HB->SetOwnerActor(this);
			// If it is a SquadHealthBar and the designer wants it always visible, show it now
			if (USquadHealthBar* SquadHB = Cast<USquadHealthBar>(HB))
			{
				if (SquadHB->bAlwaysShowSquadHealthbar)
				{
					HB->SetVisibility(ESlateVisibility::Visible);
					HB->UpdateWidget();
				}
			}
		}
		// Ensure the component itself is visible so the widget can render.
		// BUT ONLY if the HUD does not draw the bars itself anyway - otherwise this spot switches
		// back on what BeginPlay just switched off. Exactly that produced the
		// reported "healthbars sometimes pop up".
		if (!DoesHudDrawHealthbars())
		{
			SetHealthbarWidgetActive(true);
		}
	}
	else
	{
		// Not owner: collapse and prevent updates
		OpenHealthWidget = false;
		if (UUserWidget* UW = HealthWidgetComp->GetUserWidgetObject())
		{
			UW->SetVisibility(ESlateVisibility::Collapsed);
		}
		HealthWidgetComp->SetVisibility(false);
	}
}

bool AUnitBase::IsSquadHealthbarOwner() const
{
	if (SquadId <= 0) return false;
	UWorld* World = GetWorld();
	if (!World) return false;

	const int32 MyTeam = TeamId;
	const int32 MySquad = SquadId;

	AUnitBase* Best = nullptr;
	int32 BestIndex = TNumericLimits<int32>::Max();
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* U = *It;
		if (!U || U->TeamId != MyTeam || U->SquadId != MySquad) continue;
		if (U->GetUnitState() == UnitData::Dead) continue;
		int32 Index = U->UnitIndex;
		if (Index < 0) Index = INT_MAX - 1; // push invalids back
		if (!Best || Index < BestIndex)
		{
			Best = U;
			BestIndex = Index;
		}
	}
	return Best == this;
}


void AUnitBase::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	
	DOREPLIFETIME(AUnitBase, bSuppressDeathEffects);
	DOREPLIFETIME(AUnitBase, bAutoSummonEnabled);
	DOREPLIFETIME(AUnitBase, AutoSummonAlive);
	DOREPLIFETIME(AUnitBase, AutoSummonMax);
	DOREPLIFETIME(AUnitBase, AutoSummonIcon);
	DOREPLIFETIME(AUnitBase, bAutoSummonIsLogistics);
	DOREPLIFETIME(AUnitBase, ToggleUnitDetection);
	DOREPLIFETIME(AUnitBase, RunLocation);
	DOREPLIFETIME(AUnitBase, MeshAssetPath);
	DOREPLIFETIME(AUnitBase, MeshMaterialPath);
	// DOREPLIFETIME(AUnitBase, UnitControlTimer); // Fragment Timer is source of truth
	DOREPLIFETIME(AUnitBase, CanActivateAbilities);
	DOREPLIFETIME(AUnitBase, NavObstaclePadding);

	DOREPLIFETIME(AUnitBase, CastTime); // Added for Build
	DOREPLIFETIME(AUnitBase, PauseDuration);
	DOREPLIFETIME(AUnitBase, AttackDuration);
	DOREPLIFETIME(AUnitBase, PlayRateRunTimeCalculation);
	DOREPLIFETIME(AUnitBase, SpawnProjectileAtPercentage);
	DOREPLIFETIME(AUnitBase, UseProjectile);
	DOREPLIFETIME(AUnitBase, ReduceCastTime); // Added for Build
	DOREPLIFETIME(AUnitBase, ReduceRootedTime); // Added for Build
	DOREPLIFETIME(AUnitBase, UnitToChase);
	DOREPLIFETIME(AUnitBase, FollowUnit);
	DOREPLIFETIME(AUnitBase, bFollowAttacks);
	DOREPLIFETIME(AUnitBase, AlliedTeamsMask);
	DOREPLIFETIME(AUnitBase, NextWaypoint);
	
	DOREPLIFETIME(AUnitBase, DelayDeadVFX);
	DOREPLIFETIME(AUnitBase, DelayDeadSound);
	
	DOREPLIFETIME(AUnitBase, CanMove);
	DOREPLIFETIME(AUnitBase, CanAnimate);
	DOREPLIFETIME(AUnitBase, CanOnlyAttackGround);
	DOREPLIFETIME(AUnitBase, CanOnlyAttackFlying);
	DOREPLIFETIME(AUnitBase, AirGroundAttackMode);
	DOREPLIFETIME(AUnitBase, GroundAttackFlyHeight);
	DOREPLIFETIME(AUnitBase, CanDetectInvisible);
	DOREPLIFETIME(AUnitBase, CanAttack);
	DOREPLIFETIME(AUnitBase, bIsInvisible);
	DOREPLIFETIME(AUnitBase, bCanBeInvisible);
	DOREPLIFETIME(AUnitBase, bIsInvulnerable);
	DOREPLIFETIME(AUnitBase, bHoldPosition);
	DOREPLIFETIME(AUnitBase, MovementAcceptanceRadius);
}


// Called every frame
void AUnitBase::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
}

// Called to bind functionality to input
void AUnitBase::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);

}

void AUnitBase::SetDeathVisualState(bool bShouldHide)
{
	// The blob shadow of MaterialDrivenShadows does NOT depend on SetHiddenInGame: the component
	// is a pure SceneComponent, the shadow is drawn by the plugin's subsystem. So the
	// loop further below only sets a flag, and the shadow patch stayed on the ground after
	// hiding. This is the right place: HandleHideUnit calls this
	// function on client AND server (see the NetMode line there), so the shadow disappears
	// on both sides.
	SetBlobShadowActive(!bShouldHide);

	if (bShouldHide)
	{
		// 1. Hide the Skeletal Mesh
		if (GetMesh()) GetMesh()->SetHiddenInGame(true);

		// 2. Hide the Health Bar Widget
		if (HealthWidgetComp) HealthWidgetComp->SetVisibility(false);

		// 3. Hide all other visual components EXCEPT the AreaDecalComponent
		TArray<USceneComponent*> Components;
		GetComponents<USceneComponent>(Components);
		for (USceneComponent* Comp : Components)
		{
			// We keep the RootComponent and any AreaDecalComponent visible
			if (Comp && Comp != GetRootComponent() && !Comp->IsA<UAreaDecalComponent>())
			{
				// Prevent flickering of texture painting (RVT)
				if (Comp->GetName().Contains(TEXT("RVTWriterMesh")))
				{
					continue;
				}
				Comp->SetHiddenInGame(true);
			}
		}
	}
	else
	{
		// Restore if needed (not typically used in this flow)
		if (GetMesh()) GetMesh()->SetHiddenInGame(false);
		if (!DoesHudDrawHealthbars()) SetHealthbarWidgetActive(true);
		
		TArray<USceneComponent*> Components;
		GetComponents<USceneComponent>(Components);
		for (USceneComponent* Comp : Components)
		{
			if (Comp)
			{
				Comp->SetHiddenInGame(false);
			}
		}
	}
}

void AUnitBase::OnRep_MeshAssetPath()
{
	// Check if the asset path is valid
	if (!MeshAssetPath.IsEmpty())
	{
		// Attempt to load the mesh from the given asset path
		USkeletalMesh* NewMesh = LoadObject<USkeletalMesh>(nullptr, *MeshAssetPath);

		// Check if the mesh is valid
		if (NewMesh)
		{
			// Apply the mesh to the component
			GetMesh()->SetSkeletalMesh(NewMesh);
		}
	}
}

void AUnitBase::OnRep_MeshMaterialPath()
{
	// Check if the material asset path is valid
	if (!MeshMaterialPath.IsEmpty())
	{
		// Attempt to load the material from the given asset path
		UMaterialInstance* NewMaterial = LoadObject<UMaterialInstance>(nullptr, *MeshMaterialPath);

		// Check if the material is valid
		if (NewMaterial)
		{
			// Apply the material to the first material slot
			if (bUseSkeletalMovement)
			{
				GetMesh()->SetMaterial(0, NewMaterial);
			}
			else
			{
				ISMComponent->SetMaterial(0, NewMaterial);
			}
		}
	}
}

void AUnitBase::SetMeshRotationServer()
{
	if (GetMesh())
	{
		if (HasAuthority())
		{
			GetMesh()->SetRelativeRotation(ServerMeshRotation);
		}
	}
}

void AUnitBase::ServerStartAttackEvent_Implementation()
{
	MultiCastStartAttackEvent();
}

bool AUnitBase::ServerStartAttackEvent_Validate()
{
	return true;
}

void AUnitBase::MultiCastStartAttackEvent_Implementation()
{
	// The attack flame (bShowNiagaraAWhileAttacking): on while attacking, off again after the hold time.
	if (bShowNiagaraAWhileAttacking && Niagara_A && GetNetMode() != NM_DedicatedServer && CanLocalPlayerPerceiveEffect(GetMassActorLocation()))
	{
		Niagara_A->SetHiddenInGame(false);
		if (!Niagara_A->IsActive())
		{
			Niagara_A->Activate(true);
		}
		GetWorldTimerManager().SetTimer(AttackNiagaraTimer, FTimerDelegate::CreateWeakLambda(this, [this]()
		{
			if (Niagara_A)
			{
				Niagara_A->Deactivate();
				Niagara_A->SetHiddenInGame(true);
			}
		}), AttackNiagaraHoldSeconds, false);
	}
	StartAttackEvent();
}


void AUnitBase::ServerMeeleImpactEvent_Implementation()
{
	MultiCastMeeleImpactEvent();
}

bool AUnitBase::ServerMeeleImpactEvent_Validate()
{
	return true;
}

void AUnitBase::MultiCastMeeleImpactEvent_Implementation()
{
	MeeleImpactEvent();
}


void AUnitBase::IsAttacked(AActor* AttackingCharacter) 
{
	SetUnitState(UnitData::IsAttacked);
	SetWalkSpeed(Attributes->GetIsAttackedSpeed());

}
void AUnitBase::SetRunLocation_Implementation(FVector Location)
{
	RunLocation = Location;
}

void AUnitBase::SetWalkSpeed_Implementation(float Speed)
{
	UCharacterMovementComponent* MovementPtr = GetCharacterMovement();
	if(Speed == 0.f)
	{
		MovementPtr->StopMovementImmediately();
	}else
	{
		MovementPtr->MaxWalkSpeed = Speed;
	}
}


void AUnitBase::SetWaypoint(AWaypoint* NewNextWaypoint)
{
	if (NextWaypoint == NewNextWaypoint) return;

	if (ABuildingBase* Building = Cast<ABuildingBase>(this))
	{
		if (NextWaypoint && IsValid(NextWaypoint)) NextWaypoint->RemoveAssignedUnit(this);
		NextWaypoint = NewNextWaypoint;
		if (NextWaypoint && IsValid(NextWaypoint)) NextWaypoint->AddAssignedUnit(this);
	}
	else
	{
		NextWaypoint = NewNextWaypoint;
	}
}

AWaypoint* AUnitBase::GetNextWaypoint() const
{
	return IsValid(NextWaypoint) ? NextWaypoint : nullptr;
}

void AUnitBase::ClearShieldImpact()
{
	if (USkeletalMeshComponent* MeshComp = GetMesh())
	{
		MeshComp->SetOverlayMaterial(nullptr);
	}
}

void AUnitBase::UpdateWidget()
{

	if(!HealthWidgetComp) return;
	
	UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
	
	if (HealthBarWidget)
	{
		HealthBarWidget->UpdateWidget();
	}
}

void AUnitBase::UpdateSquadHealthBar()
{
	if (SquadId <= 0) return;

	AUnitBase* Best = nullptr;
	int32 BestIndex = TNumericLimits<int32>::Max();
	UWorld* World = GetWorld();
	if (World)
	{
		for (TActorIterator<AUnitBase> It(World); It; ++It)
		{
			AUnitBase* U = *It;
			if (!U || U->TeamId != TeamId || U->SquadId != SquadId) continue;
			if (U->GetUnitState() == UnitData::Dead) continue;
			
			int32 Index = U->UnitIndex;
			if (Index < 0) Index = INT_MAX - 1;
			if (!Best || Index < BestIndex)
			{
				Best = U;
				BestIndex = Index;
			}
		}
	}

	if (Best)
	{
		Best->UpdateWidget();
	}
}

void AUnitBase::IncreaseExperience()
{
	LevelData.Experience++;

	UpdateWidget();

	// Bunker (bFireLoadedUnitsProjectiles): the loaded units share its XP gain, each 1 / their count.
	if (bFireLoadedUnitsProjectiles && LoadedUnits.Num() > 0 && ++LoadedExperienceHits >= LoadedUnits.Num())
	{
		LoadedExperienceHits = 0;
		for (ATransportUnit* Loaded : LoadedUnits)
		{
			if (AUnitBase* Unit = Cast<AUnitBase>(Loaded))
			{
				Unit->LevelData.Experience++;
				Unit->UpdateWidget();
			}
		}
	}
}

float AUnitBase::GetLoadedShotRate(const ATransportUnit* Loaded)
{
	const AUnitBase* Unit = Cast<AUnitBase>(Loaded);
	if (!Unit || !Unit->UseProjectile || !Unit->ProjectileBaseClass)
	{
		return 0.f;
	}
	return 1.f / FMath::Max(Unit->PauseDuration + Unit->AttackDuration, 0.05f);
}

void AUnitBase::ApplyAttackSpeedBuff(float SpeedMultiplier, float Duration)
{
	if (!HasAuthority() || SpeedMultiplier <= 1.f || Duration <= 0.f)
	{
		return;
	}

	// The unbuffed timing is remembered once; a second buff while one runs only refreshes it (the stronger
	// multiplier wins), it never stacks on the already shortened values.
	if (AttackSpeedBuffBaseAttack < 0.f)
	{
		AttackSpeedBuffBaseAttack = AttackDuration;
		AttackSpeedBuffBasePause = PauseDuration;
		AttackSpeedBuffMultiplier = SpeedMultiplier;
	}
	else
	{
		AttackSpeedBuffMultiplier = FMath::Max(AttackSpeedBuffMultiplier, SpeedMultiplier);
	}

	const float BaseAttack = AttackSpeedBuffBaseAttack;
	const float BasePause = AttackSpeedBuffBasePause;
	const float Cycle = (BaseAttack + BasePause) / AttackSpeedBuffMultiplier;

	if (!bUseSkeletalMovement && PlayRateRunTimeCalculation)
	{
		// Vertex animation: the attack clip is stretched to AttackDuration by the UnitAnimationProcessor,
		// so attack and pause can both be shortened and the clip still plays completely, just faster.
		AttackDuration = BaseAttack / AttackSpeedBuffMultiplier;
		PauseDuration = BasePause / AttackSpeedBuffMultiplier;
	}
	else
	{
		// Skeletal animation plays at its own speed - a shorter AttackDuration would cut the swing off.
		// So only the pause between two attacks gets shorter; the attack itself keeps its length.
		AttackDuration = BaseAttack;
		PauseDuration = FMath::Max(Cycle - BaseAttack, BasePause * FMath::Clamp(MinPauseFractionUnderAttackSpeedBuff, 0.f, 1.f));
	}

	GetWorldTimerManager().SetTimer(AttackSpeedBuffTimer, this, &AUnitBase::EndAttackSpeedBuff, Duration, false);
}

void AUnitBase::EndAttackSpeedBuff()
{
	GetWorldTimerManager().ClearTimer(AttackSpeedBuffTimer);
	if (AttackSpeedBuffBaseAttack < 0.f)
	{
		return;
	}
	AttackDuration = AttackSpeedBuffBaseAttack;
	PauseDuration = AttackSpeedBuffBasePause;
	AttackSpeedBuffBaseAttack = -1.f;
	AttackSpeedBuffBasePause = -1.f;
	AttackSpeedBuffMultiplier = 1.f;
}

void AUnitBase::OnLoadedUnitsChanged()
{
	Super::OnLoadedUnitsChanged();
	if (!bFireLoadedUnitsProjectiles || !HasAuthority())
	{
		return;
	}
	LoadedShotCredits.Init(0.f, LoadedUnits.Num());
	LoadedExperienceHits = 0;
	if (OwnAttackDuration < 0.f)
	{
		OwnAttackDuration = AttackDuration;
	}
	float Rate = 0.f;
	for (const ATransportUnit* Loaded : LoadedUnits)
	{
		Rate += GetLoadedShotRate(Loaded);
	}
	if (Rate <= 0.f)
	{
		// No loaded unit with a projectile: the bunker's own timing (the blueprint sets PauseDuration).
		AttackDuration = OwnAttackDuration;
		return;
	}
	// One shot per cycle, the loaded units' shot rates added up: the same DPS as the units outside.
	const float Cycle = 1.f / Rate;
	AttackDuration = FMath::Min(OwnAttackDuration, 0.5f * Cycle);
	PauseDuration = Cycle - AttackDuration;
}

AUnitBase* AUnitBase::PickLoadedShooter()
{
	if (!bFireLoadedUnitsProjectiles || LoadedUnits.Num() == 0)
	{
		return nullptr;
	}
	if (LoadedShotCredits.Num() != LoadedUnits.Num())
	{
		LoadedShotCredits.Init(0.f, LoadedUnits.Num());
	}
	// Smooth weighted round robin: every unit earns credit at its shot rate, the one furthest ahead fires -
	// one projectile at a time, a slower unit now and then in between.
	float Rate = 0.f;
	int32 Best = INDEX_NONE;
	for (int32 i = 0; i < LoadedUnits.Num(); ++i)
	{
		const float UnitRate = GetLoadedShotRate(LoadedUnits[i]);
		if (UnitRate <= 0.f)
		{
			continue;
		}
		LoadedShotCredits[i] += UnitRate;
		Rate += UnitRate;
		if (Best == INDEX_NONE || LoadedShotCredits[i] > LoadedShotCredits[Best])
		{
			Best = i;
		}
	}
	if (Best == INDEX_NONE)
	{
		return nullptr;
	}
	LoadedShotCredits[Best] -= Rate;
	return Cast<AUnitBase>(LoadedUnits[Best]);
}

const AUnitBase* AUnitBase::GetProjectileDamageSource(TSubclassOf<AProjectile> ProjectileClass) const
{
	if (bFireLoadedUnitsProjectiles && ProjectileClass)
	{
		for (const ATransportUnit* Loaded : LoadedUnits)
		{
			const AUnitBase* Unit = Cast<AUnitBase>(Loaded);
			if (Unit && Unit->ProjectileBaseClass == ProjectileClass)
			{
				return Unit;
			}
		}
	}
	return this;
}

void AUnitBase::SetSelected()
{
	Selected();
}

void AUnitBase::SetDeselected()
{
	// Remove rotation tag on deselection
	if (MassActorBindingComponent)
	{
		FMassEntityHandle Entity = MassActorBindingComponent->GetMassEntityHandle();
		if (Entity.IsValid())
		{
			UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
			if (MassSubsystem)
			{
				FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

				// DIAGNOSTICS [TagDiag] (17.08.2026) - this removal happens ONLY locally (no server RPC).
				// Exactly that caused the measured asymmetry during casting: server rotates to the mouse,
				// client to the ability target. The line names the moment in case, despite the
				// safeguard in AHUDBase::SetUnitSelected, another path still ends up here.
				if (GetNetMode() == NM_Client
					&& DoesEntityHaveTag(EntityManager, Entity, FMassRotateToMouseTag::StaticStruct()))
				{
				}

				EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): remove the lock tag together with the target tag.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
				EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);
			}
		}
	}
	
	Deselected();
}

void AUnitBase::SetupTimerWidget()
{
	if (TimerWidgetComp) {

		//TimerWidgetComp->SetRelativeLocation(TimerWidgetCompLocation, false, 0, ETeleportType::None);
		UUnitTimerWidget* Timerbar = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject());

		if (Timerbar) {
			Timerbar->SetOwnerActor(this);
		}
		
		TimerWidgetRelativeOffset = TimerWidgetComp->GetRelativeLocation();
	}
}

void AUnitBase::SetTimerWidgetCastingColor(FLinearColor Color)
{
	if (TimerWidgetComp) {

		UUnitTimerWidget* Timerbar = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject());

		if (Timerbar) {
			Timerbar->CastingColor = Color;
		}
	}
}

bool AUnitBase::SetNextUnitToChase()
{
	// Remove all units that are invalid, dead or out of sight range.
	UnitsToChase.RemoveAll([this](const AActor* Actor) -> bool {
		if (!IsValid(Actor)) return true;

		if (const AUnitBase* Unit = Cast<AUnitBase>(Actor))
		{
			return Unit->GetUnitState() == UnitData::Dead || GetDistanceTo(Unit) > MassActorBindingComponent->SightRadius;
		}

		if (const AEffectArea* EffectArea = Cast<AEffectArea>(Actor))
		{
			return GetDistanceTo(EffectArea) > MassActorBindingComponent->SightRadius;
		}

		return GetDistanceTo(Actor) > MassActorBindingComponent->SightRadius;
	});
	
	if (UnitsToChase.IsEmpty()) return false;
    
	float ShortestDistance = TNumericLimits<float>::Max();
	AActor* ClosestActor = nullptr;

	for (auto& Actor : UnitsToChase)
	{
		if (Actor)
		{
			bool bIsDead = false;
			if (const AUnitBase* Unit = Cast<AUnitBase>(Actor))
			{
				bIsDead = (Unit->GetUnitState() == UnitData::Dead);
			}

			if (!bIsDead)
			{
				float Distance = GetDistanceTo(Actor);
				if (Distance < ShortestDistance)
				{
					ShortestDistance = Distance;
					ClosestActor = Actor;
				}
			}
		}
	}

	// Set the closest living unit as the target, if any.
	if (ClosestActor)
	{
		UnitToChase = ClosestActor;
		return true;
	}

	return false;
}


void AUnitBase::ScheduleDelayedNavigationUpdate()
{
// Force NavMesh update for this unit

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (NavSys)
	{
		NavSys->UpdateActorInNavOctree(*this);
	}
	
	// Optional: Add delay if needed for physics stabilization
	GetWorld()->GetTimerManager().SetTimerForNextTick([this](){
		UpdateNavigationRelevance();
	});

}

void AUnitBase::UpdateUnitNavigation()
{
	// Force NavMesh update immediately
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
	{
		NavSys->UpdateActorInNavOctree(*this);
	}

	// Update navigation relevance immediately after navmesh update
	UpdateNavigationRelevance();
	
}

void AUnitBase::SetAbilityEnabledByKey(const FString& Key, bool bEnable)
{
	const FString NormalizedKey = NormalizeAbilityKey(Key);

	if (HasAuthority())
	{
		if (UWorld* World = GetWorld())
		{
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
				if (!CustomPC) continue;
				if (CustomPC->SelectableTeamId == TeamId)
				{
					CustomPC->Client_ApplyOwnerAbilityKeyToggle(this, NormalizedKey, bEnable);
				}
			}
		}
	}
}

bool AUnitBase::IsEngagingGroundTarget() const
{
	const AUnitBase* Target = Cast<AUnitBase>(UnitToChase);
	if (!IsValid(Target) || Target->IsFlying || Target->GetUnitState() == UnitData::Dead)
	{
		return false;
	}
	const UnitData::EState State = GetUnitState();
	return State == UnitData::Chase || State == UnitData::Attack || State == UnitData::Pause
		|| State == UnitData::IsAttacked;
}

bool AUnitBase::UsesProjectileAgainstCurrentTarget() const
{
	switch (AirGroundAttackMode)
	{
	case EAirGroundAttackMode::GroundProjectileAirMelee:
	{
		// Without a target the unit counts as ranged against ground (its main role).
		const AUnitBase* Target = Cast<AUnitBase>(UnitToChase);
		return !(IsValid(Target) && Target->IsFlying);
	}
	case EAirGroundAttackMode::MeleeDescendOnGround:
		return false;
	case EAirGroundAttackMode::AirProjectileGroundBomb:
		return true;
	default:
		return UseProjectile;
	}
}

bool AUnitBase::IsAirOrTallTarget(const AActor* Target) const
{
	const AUnitBase* TargetUnit = Cast<AUnitBase>(Target);
	if (!IsValid(TargetUnit))
	{
		return false;
	}
	if (TargetUnit->IsFlying)
	{
		return true;
	}
	// Height from the target's own actor data only. RTSUnitGeometry reads the target's Mass entity, and a
	// foreign entity read from inside a processor is what the CurrentArchetype assert is made of.
	float Height = 0.f;
	if (const UCapsuleComponent* Capsule = TargetUnit->GetCapsuleComponent())
	{
		Height = Capsule->GetScaledCapsuleHalfHeight() * 2.f;
	}
	if (TargetUnit->ISMComponent && TargetUnit->ISMComponent->GetStaticMesh())
	{
		Height = FMath::Max(Height, TargetUnit->ISMComponent->GetStaticMesh()->GetBounds().BoxExtent.Z * 2.f
			* FMath::Abs(TargetUnit->ISMComponent->GetComponentScale().Z));
	}
	if (TargetUnit->bUseSkeletalMovement && TargetUnit->GetMesh() && TargetUnit->GetMesh()->GetSkeletalMeshAsset())
	{
		Height = FMath::Max(Height, TargetUnit->GetMesh()->GetSkeletalMeshAsset()->GetBounds().BoxExtent.Z * 2.f
			* FMath::Abs(TargetUnit->GetMesh()->GetComponentScale().Z));
	}
	return Height >= TallTargetHeight;
}

float AUnitBase::GetEffectiveAttackRange() const
{
	const float Range = Attributes ? Attributes->GetRange() : 0.f;
	if (AirGroundAttackMode == EAirGroundAttackMode::AirProjectileGroundBomb
		&& IsValid(UnitToChase) && !IsAirOrTallTarget(UnitToChase))
	{
		return GroundAttackRange;
	}
	return Range;
}

TSubclassOf<AProjectile> AUnitBase::GetProjectileClassForCurrentTarget(FVector& OutSpawnOffset) const
{
	OutSpawnOffset = FVector::ZeroVector;
	if (AirGroundAttackMode == EAirGroundAttackMode::AirProjectileGroundBomb && AirProjectileClass
		&& IsAirOrTallTarget(UnitToChase))
	{
		OutSpawnOffset = AirProjectileSpawnOffset;
		return AirProjectileClass;
	}
	return ProjectileBaseClass;
}

float AUnitBase::GetEffectiveFlyHeight() const
{
	if (AirGroundAttackMode == EAirGroundAttackMode::MeleeDescendOnGround && IsFlying && IsEngagingGroundTarget())
	{
		return GroundAttackFlyHeight;
	}
	return FlyHeight;
}
