// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Navigation/CrowdAgentInterface.h"
#include "Navigation/CrowdFollowingComponent.h"
//#include "MassUnitBase.h"
#include "GameFramework/Character.h"
#include "Components/WidgetComponent.h"
#include "Core/UnitData.h"
#include "WorkingUnitBase.h"
#include "Actors/Projectile.h"
#include "Mass/Flamethrower/FlamethrowerTypes.h"
#include "Navigation/CrowdFollowingComponent.h"
#include "NavigationSystem.h"
#include "AI/Navigation/NavigationTypes.h"
#include "UnitBase.generated.h"

class UBoxComponent;

/** How a unit attacks depending on whether its current target flies. Default keeps the classic
 *  behaviour (UseProjectile alone decides). Room for more special cases later, e.g. different
 *  projectiles against air and ground. */
UENUM(BlueprintType)
enum class EAirGroundAttackMode : uint8
{
	/** UseProjectile decides, regardless of the target. */
	Default UMETA(DisplayName = "Default"),
	/** Ground targets: projectile (ProjectileBaseClass). Flying targets: melee. */
	GroundProjectileAirMelee UMETA(DisplayName = "Ground Projectile / Air Melee"),
	/** Always melee. A flying unit descends to GroundAttackFlyHeight while it engages a ground target. */
	MeleeDescendOnGround UMETA(DisplayName = "Melee / Descend On Ground Target"),
	/** Flying and tall targets (TallTargetHeight): AirProjectileClass at the normal Range, fired from
	 *  AirProjectileSpawnOffset. Every other ground target: ProjectileBaseClass at GroundAttackRange - the
	 *  unit flies right over it and drops the shot (bomb run). */
	AirProjectileGroundBomb UMETA(DisplayName = "Air/Tall Projectile / Ground Bomb Run"),
};

UCLASS()
class RTSUNITTEMPLATE_API AUnitBase : public AWorkingUnitBase
{
	GENERATED_BODY()
	
public:
	
	// Unit this unit will follow when assigned via PlayerController right-click on a friendly unit.
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	AUnitBase* FollowUnit = nullptr;

	// Follows with attack command: attacks enemies near the leader (FMassAITargetFragment::bFollowEngagesEnemies).
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bFollowAttacks = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int64 AlliedTeamsMask = 0;
	
	static const FName BoxCollisionTag;

	/**
	 * Moves the model in the unit selector's 3D window, as a fraction of the model's size (Z: + = up).
	 * The window centres the mesh bounds; a mesh whose visible part sits off its bounds (e.g. a VAT mesh
	 * animated away from its rest pose) is put right with this.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Preview")
	FVector PreviewModelOffset = FVector::ZeroVector;

	/**
	 * Enlarges the mouse-hover capsule (UMassUnitHoverProcessor) beyond the collision capsule, for models that
	 * stick out of it: HoverExtraHeight raises its top, HoverExtraRadius widens it. Hover only - collision,
	 * ranges and selection boxes keep the real capsule. E.g. the WallTower's turret sits above its capsule, so
	 * from a tilted camera the cursor on the turret hovered nothing.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Hover", meta = (ClampMin = "0"))
	float HoverExtraHeight = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Hover", meta = (ClampMin = "0"))
	float HoverExtraRadius = 0.f;

	/**
	 * Pixel-accurate hover for large or irregular models (on by default for buildings). After the mouse ray hits one of
	 * the hover shapes (capsule / box / mesh box), it must also hit a real triangle of the visible mesh - its complex
	 * collision data, tested directly, no collision settings needed. A ray through an empty corner of the mesh box then
	 * hovers the unit behind it instead. Meshes without triangle data keep the shape test.
	 * The click fallback (line traces, only used when hover found nothing) ignores such units: hover covers them.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Hover")
	bool bPreciseHover = false;

	/** Written into custom data slot 0 while the mouse is over this unit (per-instance data on ISMs,
	 *  custom primitive data on skeletal/static meshes); 0 when not hovered. The hover outline material
	 *  function picks its colour from it: 1 = primary (e.g. Singularian), 2 = secondary (e.g. Xeno). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Hover", meta = (ClampMin = "0"))
	float HoverCustomDataValue = 1.f;

	// --- Auto summon (ULogisticsSummonAbility with bAutoCast) ---------------------------------------

	/** Off = the unit's auto-casting summon abilities (workers, logistics units) stop producing.
	 *  Switched by a UAutoSummonToggleAbility button. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|AutoSummon")
	bool bAutoSummonEnabled = true;

	/** Living units of the auto summon ("2/3" over the building, AHUDBase). Written by the server. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|AutoSummon")
	int32 AutoSummonAlive = 0;

	/** The auto summon's limit (MaxSummonsPerOwner); 0 = this unit has none, nothing is drawn. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|AutoSummon")
	int32 AutoSummonMax = 0;

	/** Icon of the summon ability, drawn next to the count. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|AutoSummon")
	TObjectPtr<UTexture2D> AutoSummonIcon = nullptr;

	/** True when the summoned units are logistics units (count colour), false for workers. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|AutoSummon")
	bool bAutoSummonIsLogistics = false;

	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	UBoxComponent* BoxCollisionComponent = nullptr;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool CanMove = true;

	// Opt-in (default OFF): run the Mass animation processor for this actor EVEN when it is stationary
	// (CanMove=false / StopMovement, e.g. a building). Independent of CanMove — the building stays put but
	// animates. Requires per-actor anim CONTENT to show motion (ISMAnimationDataTable etc.).
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool CanAnimate = false;

	UPROPERTY()
	TObjectPtr<AActor> NavObstacleProxy;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float NavObstaclePadding = 5.0f;

	UFUNCTION(NetMulticast, Reliable)
	void Multicast_RegisterBuildingAsObstacle();

	UFUNCTION(NetMulticast, Reliable)
	void Multicast_UnregisterObstacle();

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsBuilding = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsConstructionUnit = false;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UTexture2D* UnitIcon;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString Name = "Unit";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FText Type;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FText Description;
	
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool IsPlayer = false;
	
	UPROPERTY(Replicated, BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool CanActivateAbilities = true;
	
	AUnitBase(const FObjectInitializer& ObjectInitializer);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool ControlUnitIntoMouseDirection = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TickInterval = 0.25f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float CollisionCooldown = 3.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	AUnitBase* CollisionUnit;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector CollisionLocation;

protected:
// Called when the game starts or when spawned
	virtual void BeginPlay() override;

	/**
	 * Only for measurement: counterpart to [EinheitAuf] in BeginPlay.
	 * Destroyed() is guaranteed to fire exactly ONCE per actor - unlike the
	 * signal path via UUnitStateProcessor::HandleStartDead, which in round 120
	 * triggered over a thousand times for ONE dead building and thus
	 * counted signal calls instead of deaths. The model is ABuildingBase::Destroyed.
	 */
	virtual void Destroyed() override;

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

public:	
// Called every frame
	virtual void Tick(float DeltaTime) override;

	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;
	
// Called to bind functionality to input
	virtual void SetupPlayerInputComponent(class UInputComponent* PlayerInputComponent) override;
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Visuals")
	virtual void SetDeathVisualState(bool bShouldHide);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FRotator ServerMeshRotation = FRotator(0.f, -90.f, 0.f);
	
	UPROPERTY(Replicated, BlueprintReadWrite, ReplicatedUsing=OnRep_MeshAssetPath, Category = RTSUnitTemplate)
	FString MeshAssetPath;

	UPROPERTY(Replicated, BlueprintReadWrite, ReplicatedUsing=OnRep_MeshMaterialPath, Category = RTSUnitTemplate)
	FString MeshMaterialPath;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnRep_MeshAssetPath();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnRep_MeshMaterialPath();

	float GetCollisionRadiusInDirection(const FVector& Direction) const;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetMeshRotationServer();

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool CanOnlyAttackGround = false;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool CanOnlyAttackFlying = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool CanDetectInvisible = false;

	/** Attack behaviour against air vs. ground targets (see EAirGroundAttackMode). */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	EAirGroundAttackMode AirGroundAttackMode = EAirGroundAttackMode::Default;

	/** MeleeDescendOnGround only: fly height used while engaging a ground target (instead of FlyHeight). */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float GroundAttackFlyHeight = 150.f;

	/** AirProjectileGroundBomb only: projectile against flying and tall targets (ProjectileBaseClass is the ground shot). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<AProjectile> AirProjectileClass;

	/** AirProjectileGroundBomb only: extra spawn offset of AirProjectileClass (actor space, on top of the normal spawn
	 *  point) - e.g. the mouth instead of the belly. Replicated to clients with the shot. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector AirProjectileSpawnOffset = FVector::ZeroVector;

	/** AirProjectileGroundBomb only: a ground target at least this tall (cm: capsule / mesh bounds) is treated like a flying one. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float TallTargetHeight = 800.f;

	/** AirProjectileGroundBomb only: attack range against the other ground targets (bomb run - right over them). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float GroundAttackRange = 0.f;

	/** True for flying targets and for ground targets at least TallTargetHeight tall (actor data only, no Mass access). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsAirOrTallTarget(const AActor* Target) const;

	/** Range attribute, or GroundAttackRange while AirProjectileGroundBomb chases a low ground target. */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	float GetEffectiveAttackRange() const;

	/** Projectile class for the current target (AirGroundAttackMode aware) and the extra spawn offset that goes with it. */
	TSubclassOf<AProjectile> GetProjectileClassForCurrentTarget(FVector& OutSpawnOffset) const;

	/** True while UnitToChase is a living, non-flying unit and this unit is in its attack cycle. */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsEngagingGroundTarget() const;

	/** Whether the next attack against the current target uses the projectile (AirGroundAttackMode aware). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool UsesProjectileAgainstCurrentTarget() const;

	/** FlyHeight the unit should hold right now (lowered for MeleeDescendOnGround vs. ground targets). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	float GetEffectiveFlyHeight() const;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool CanAttack = true;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool bHoldPosition = false;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool bCanBeInvisible = false;

	/**
	 * Takes no damage.
	 *
	 * Default OFF, and for every unit - this is a tool for abilities, not a
	 * permanent state. The value is replicated and also mirrored into the Mass fragment
	 * (FMassAgentCharacteristicsFragment::bIsInvulnerable).
	 *
	 * The guard sits in UAttributeSetBase::PostGameplayEffectExecute, NOT in
	 * AUnitBase::SetHealth. Measured on 30.08.: all combat damage runs through
	 * SetAttributeHealth and never calls SetHealth - a guard there is simply bypassed.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool bIsInvulnerable = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool UEPathfindingUsed = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool UsingUEPathfindingPatrol = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool SetUEPathfinding = true;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		//bool ReCalcRandomLocation = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float AutoSetUEPathfindingTimer = 0.f;
	
// RTSHud related //////////////////////////////////////////
public:
	UFUNCTION(Server, Reliable, WithValidation)
	void ServerStartAttackEvent();

	UFUNCTION(NetMulticast, Reliable)
	void MultiCastStartAttackEvent();
	
	UFUNCTION(BlueprintImplementableEvent, Category="RTSUnitTemplate")
	void StartAttackEvent();
	
	UFUNCTION(Server, Reliable, WithValidation)
	void ServerMeeleImpactEvent();

	UFUNCTION(NetMulticast, Reliable)
	void MultiCastMeeleImpactEvent();
	
	UFUNCTION(BlueprintImplementableEvent, Category="RTSUnitTemplate")
	void MeeleImpactEvent();
	
	// Called when this unit has been attacked by another actor (attacker can be nullptr)
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void Attacked(AActor* AttackingActor);
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "CreateCameraComp", Keywords = "RTSUnitTemplate CreateCameraComp"), Category = RTSUnitTemplate)
	void IsAttacked(AActor* AttackingCharacter); // AActor* SelectedCharacter

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetRunLocation(FVector Location);

	// ---- Flying-building helpers (server-authoritative building blocks; compose these in a BP ability) ----
	// Take off: FlyHeight=InFlyHeight, IsFlying=true, CanMove=true, drop the navmesh obstacle + StopMovement
	// freeze so the building rises (HandleGroundAndHeight interps Z up) and can move.
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void StartBuildingFlight(float InFlyHeight = 500.f);

	// Move this unit to a world location via the Mass mover (Run). Ideal for flyers (skips navmesh).
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void MoveUnitToLocation(FVector WorldLocation, float MoveSpeed = 600.f, float AcceptanceRadius = 50.f);

	// Begin a smooth landing: IsFlying=false so the unit interps down to the ground (keeps CanMove=true).
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void BeginLanding();

	// Finish landing: re-freeze (CanMove=false + StopMovement) and optionally re-carve the navmesh obstacle.
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void FinishLanding(bool bReRegisterObstacle = true);

	// One-call: take off, fly to WorldLocation, and auto-land there once the unit's X/Y arrives.
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void FlyUnitToLocationAndLand(FVector WorldLocation, float InFlyHeight = 500.f, float MoveSpeed = 600.f, float AcceptanceRadius = 60.f, float DescendTime = 2.5f);

	// True when this unit's X/Y is within AcceptanceRadius of WorldLocation (altitude-agnostic).
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate|Flight")
	bool IsUnitAtLocation2D(FVector WorldLocation, float AcceptanceRadius = 60.f) const;

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate|Flight")
	bool IsUnitFlying() const { return IsFlying; }

	// Sets the unit's X/Y HARD to WorldLocation (height stays). For landing a building
	// on the AbilityIndicator: the mover only gets within the arrival radius, which is not
	// enough when the building site has to be hit exactly.
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Flight")
	void SnapUnitToLocation2D(FVector WorldLocation);

	/** Sets the same snap on ALL machines. Without it the client keeps computing its Mass simulation
	 *  against the replicated position - the building jitters there during the landing
	 *  while it stands still on the server. */
	UFUNCTION(NetMulticast, Reliable)
	void Multicast_SnapUnitToLocation2D(FVector WorldLocation);

private:
	/** The actual work of SnapUnitToLocation2D - runs on server AND client. */
	void SnapExecute(FVector WorldLocation);

	// Internal auto-land lifecycle state for FlyUnitToLocationAndLand.
	FVector FlyLandTarget = FVector::ZeroVector;
	float FlyLandAcceptance = 60.f;
	float FlyLandDescendTime = 2.5f;
	FTimerHandle FlyLandArrivalTimer;
	FTimerHandle FlyLandDescendTimer;
	void PollFlyArrival();
	void FinishLandingDefault();
public:

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetWalkSpeed(float Speed);
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float MovementAcceptanceRadius = 50.f;

	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	float LastVisibleTime = -100.f;
///////////////////////////////////////////////////////////////////

// related to Animations  //////////////////////////////////////////
public:
	
	UPROPERTY(Replicated, BlueprintReadWrite, meta = (DisplayName = "UnitToChase", Keywords = "RTSUnitTemplate UnitToChase"), Category = RTSUnitTemplate)
	AActor* UnitToChase = nullptr;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "UnitsToChase", Keywords = "RTSUnitTemplate UnitsToChase"), Category = RTSUnitTemplate)
	TArray <AActor*> UnitsToChase;

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "SetNextUnitToChase", Keywords = "RTSUnitTemplate SetNextUnitToChase"), Category = RTSUnitTemplate)
	bool SetNextUnitToChase();

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "DistanceToUnitToChase", Keywords = "RTSUnitTemplate DistanceToUnitToChase"), Category = RTSUnitTemplate)
	float DistanceToUnitToChase;
///////////////////////////////////////////////////////

// related to Waypoints  //////////////////////////////////////////
public:
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "NextWaypoint", Keywords = "RTSUnitTemplate NextWaypoint"), Category = RTSUnitTemplate)
	class AWaypoint* NextWaypoint = nullptr;

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	class AWaypoint* GetNextWaypoint() const;

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "SetWaypoint", Keywords = "RTSUnitTemplate SetWaypoint"), Category = RTSUnitTemplate)
	void SetWaypoint(class AWaypoint* NewNextWaypoint);

	/**
	 * This unit should not stand around; set from FUnitSpawnParameter::bPreventIdling.
	 *
	 * By itself without effect - only an AIdlePatrolEnforcer in the level reads the
	 * flag and sends the unit from PatrolIdle/Idle back on patrol. The flag
	 * sits on the unit instead of the actor so it can be decided per spawn row.
	 *
	 * Deliberately not replicated: the enforcer only runs on the server.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bPreventIdling = false;
///////////////////////////////////////////////////////////////////



// related to Healthbar  //////////////////////////////////////////
public:

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void UnitWillDespawn();

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool DeadEffectsExecuted = false;
	
	virtual void SetHealth_Implementation(float NewHealth) override;

	/**
	 * Health / shield as a fraction of the max (0..1, < 0 = keep) - e.g. a building takes over its construction
	 * site's share. Kept as pending until the Mass entity has initialised the attributes (that resets them to
	 * full, and a building spawned during Mass processing gets its entity only later), then applied again.
	 */
	void ApplySpawnHealthFraction(float HealthFraction, float ShieldFraction);

	float PendingSpawnHealthFraction = -1.f;
	float PendingSpawnShieldFraction = -1.f;

	/**
	 * Server: runs Fn once the Mass entity has initialised the attributes - at once if it already has. That setup
	 * applies DefaultAttributeEffect again and resets health, damage, range ... to the class values, so anything a
	 * freshly spawned unit gets on top (e.g. a start loadout bonus) has to wait for it.
	 */
	void RunAfterAttributeInit(TFunction<void()> Fn);

	TArray<TFunction<void()>> PendingAfterAttributeInit;

	// Fires when health crosses 25% or 50% thresholds either upwards or downwards.
	// DidIncrease: true if health rose above the threshold, false if it dropped below it.
	// LowThreshold: true if 25% threshold is concerned.
	// HighThreshold: true if 50% threshold is concerned.
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void OnHealthThresholdCrossed(bool DidIncrease, bool LowThreshold, bool HighThreshold, float NewHealth);
	
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void DeadMultiCast();

	// Multicast to switch this unit to Idle state on all clients
	UFUNCTION(NetMulticast, Reliable)
	void Multicast_SwitchToIdle();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DeadEffectsAndEvents();
	
	virtual void SetShield_Implementation(float NewShield) override;
	virtual void SetMana_Implementation(float NewMana) override;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void InitHealthbarOwner();
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void EnsureSquadHealthbarState();
	
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	bool IsSquadHealthbarOwner() const;
	
	void OnAttributeChanged(const struct FOnAttributeChangeData& Data);

	// ---- Shield-impact effect (optional, client + server) ---------------------------------------
	/** When enabled, ShieldImpactMaterial flashes on the mesh whenever incoming damage is absorbed
	 *  by Shield (i.e. Shield decreases). Purely visual; each machine triggers its own flash because
	 *  the Shield attribute change fires on both server (GE execute) and client (OnRep). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ShieldImpact")
	bool bEnableShieldImpactEffect = false;

	/** Overlay (Surface-domain) material shown on the mesh when Shield absorbs damage. A scalar
	 *  parameter (ShieldImpactTimeParam) is set to the world hit-time so the material can flash+fade. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ShieldImpact")
	TObjectPtr<UMaterialInterface> ShieldImpactMaterial = nullptr;

	/** How long (s) the shield-impact overlay stays before it is removed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ShieldImpact")
	float ShieldImpactDuration = 0.6f;

	/** Scalar parameter set to the hit time (world seconds) so the material drives its own flash/fade. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ShieldImpact")
	FName ShieldImpactTimeParam = FName("HitTime");

	/** Flashes the shield-impact overlay now (local/visual only). */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|ShieldImpact")
	void TriggerShieldImpact();

	/**
	 * This unit lost health or shield: raises the minimap attack alert (ACustomControllerBase::ReportUnderAttack)
	 * for the local players of its team. Investments (ALevelUnit::ActiveInvestments) do not count, nor do combat
	 * units that are already attacking or chasing (the player's own push).
	 */
	void NotifyDamageForAttackAlert(float OldValue, float NewValue);

	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInstanceDynamic> ShieldImpactMID = nullptr;

	FTimerHandle ShieldImpactTimerHandle;
	void ClearShieldImpact();
///////////////////////////////////////////////////////////////////


// HUDBase related ///////////
public:
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateWidget();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateSquadHealthBar();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void IncreaseExperience();
	
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void Selected();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void Deselected();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetSelected();

	UFUNCTION(BlueprintCallable,  Category = RTSUnitTemplate)
	void SetDeselected();

	UPROPERTY(BlueprintReadWrite,  Category = RTSUnitTemplate)
	TArray <FVector> RunLocationArray;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 RunLocationArrayIterator = 0;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector RunLocation;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector RandomPatrolLocation;

	/////////////////////////////
	
	// Projectile related /////////
public:

	UFUNCTION(Server, Reliable, BlueprintCallable, meta = (DisplayName = "SpawnProjectile", Keywords = "RTSUnitTemplate SpawnProjectile"), Category = RTSUnitTemplate)
	void SpawnProjectile(AActor* Target, AActor* Attacker);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnProjectileFromClass(AActor* Aim, AActor* Attacker, TSubclassOf<class AProjectile> ProjectileClass, int MaxPiercedTargets, bool FollowTarget, int ProjectileCount, float Spread, bool IsBouncingNext, bool IsBouncingBack, bool DisableAutoZOffset, float ZOffset, float Scale = 1.f, FVector SpawnOffset = FVector(0.f, 0.f, 0.f));

	UFUNCTION(Server, Reliable, BlueprintCallable, meta = (DisplayName = "SpawnProjectileFromClassWithAim", Keywords = "RTSUnitTemplate SpawnProjectileFromClassWithAim"), Category = RTSUnitTemplate)
	void SpawnProjectileFromClassWithAim(FVector Aim, TSubclassOf<class AProjectile> ProjectileClass, int MaxPiercedTargets, int ProjectileCount, float Spread, bool IsBouncingNext, bool IsBouncingBack, float ZOffset, float Scale = 1.f, FVector SpawnOffset = FVector(0.f, 0.f, 0.f), float ExtraDamage = 0.f, TSubclassOf<class UGameplayEffect> NewEffect = nullptr, TSubclassOf<class UGameplayEffect> NewEffect2 = nullptr, TSubclassOf<class UGameplayEffect> NewEffect3 = nullptr, FEffectAreaInfo AreaInfo = FEffectAreaInfo());

    /** Version that accepts Mass Entity handles for direct registration. Source: fire that unit's projectile (a bunker for a loaded unit). */
    void SpawnProjectileWithEntities(AActor* Target, AActor* Attacker, FMassEntityHandle ShooterEntity = FMassEntityHandle(), FMassEntityHandle TargetEntity = FMassEntityHandle(), const AUnitBase* Source = nullptr);

	/** Bunker (bFireLoadedUnitsProjectiles): the loaded unit whose projectile the next shot is; nullptr: the own one. */
	AUnitBase* PickLoadedShooter();

	/** The unit whose attack values a hit of ProjectileClass uses: a loaded unit firing it through this bunker, else this. */
	const AUnitBase* GetProjectileDamageSource(TSubclassOf<class AProjectile> ProjectileClass) const;

	virtual void OnLoadedUnitsChanged() override;

private:
	/** Shots per second of a loaded unit, 0 without a projectile. */
	static float GetLoadedShotRate(const ATransportUnit* Loaded);

	/** PickLoadedShooter: credit per entry of LoadedUnits. */
	TArray<float> LoadedShotCredits;

	/** IncreaseExperience: hits since the loaded units last got one XP. */
	int32 LoadedExperienceHits = 0;

	/** AttackDuration before the loaded units set the timing. */
	float OwnAttackDuration = -1.f;

public:
	/**
	 * Faster attacks for Duration seconds (e.g. Overclock): one attack cycle (AttackDuration + PauseDuration)
	 * becomes SpeedMultiplier times shorter. Server only, the durations replicate.
	 *  - Vertex-animated units (no skeletal movement, PlayRateRunTimeCalculation on): attack and pause both
	 *    shrink, the attack clip is played faster to fill the shorter AttackDuration.
	 *  - Skeletal units: only the pause shrinks (at least MinPauseFractionUnderAttackSpeedBuff of it is kept),
	 *    the swing keeps its length so the animation is never cut off.
	 * A second buff while one runs refreshes the time; the stronger multiplier wins, nothing stacks.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ApplyAttackSpeedBuff(float SpeedMultiplier, float Duration);

	/**
	 * Shows Niagara_A while the unit attacks (a flamethrower's flame at the muzzle) and hides it again
	 * AttackNiagaraHoldSeconds after the last attack. Niagara_A follows the unit while it is visible (AMassUnitBase);
	 * an effect spawned at a location (a projectile's SpawnVFX) stays where it was spawned.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackVFX")
	bool bShowNiagaraAWhileAttacking = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackVFX", meta = (ClampMin = "0.05"))
	float AttackNiagaraHoldSeconds = 0.8f;

	/**
	 * Flamethrower instead of projectiles (UFlamethrowerProcessor): while attacking, a flame burns towards the target,
	 * everything hostile in the cone takes damage and catches fire. Needs FlameMaterial (M_Flamethrower_AH).
	 * Read when the unit's Mass entity is created.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Flamethrower")
	FFlamethrowerSettings Flamethrower;

	FTimerHandle AttackNiagaraTimer;

	/** Ends an attack speed buff early and restores the unbuffed timing. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void EndAttackSpeedBuff();

	/** Skeletal units under an attack speed buff keep at least this fraction of their PauseDuration. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float MinPauseFractionUnderAttackSpeedBuff = 0.2f;

	/** Never gets automatic abilities (cards, tree, level milestones), even when a card targets one of its tags. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AutoAbility")
	bool bNoAutoAbilities = false;

	// --- Movement loop sound (engines, tracks, footsteps) ------------------------------------------------

	/**
	 * Looping sound played (locally, never on a dedicated server) while the unit moves: thrusters, tracks,
	 * footsteps. Faded in when the unit starts moving and out when it stops; silent while the local player
	 * cannot see the unit (fog of war). Use a looping SoundCue with concurrency + attenuation - many units share it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio")
	USoundBase* MovementLoopSound = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "0.0"))
	float MovementLoopVolume = 1.f;

	/** Ground speed (uu/s) above which the unit counts as moving. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "0.0"))
	float MovementSoundMinSpeed = 40.f;

	/**
	 * Instead of the speed: play while Niagara_A or Niagara_B is shown (spaceships whose Blueprint shows the
	 * engine flame while they move).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio")
	bool bMovementSoundFollowsNiagara = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "0.0"))
	float MovementSoundFadeSeconds = 0.4f;

	// --- Roar (bosses) ------------------------------------------------------------------------------------

	/**
	 * Roar / scream of a boss. Played locally (never on a dedicated server, never in the fog of war): once when
	 * the local player first sees the unit, then every RoarIntervalMin..Max seconds while it fights. Use a random
	 * SoundCue with attenuation so the roars vary.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio")
	USoundBase* RoarSound = nullptr;

	/**
	 * Optional: the roar when the boss shows up (the first roar the local player hears). After that it joins RoarSound
	 * now and then (FirstRoarRepeatChance), so it stays one variant among the others.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio")
	USoundBase* FirstRoarSound = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float FirstRoarRepeatChance = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "0.0"))
	float RoarVolume = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "1.0"))
	float RoarIntervalMin = 14.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio", meta = (ClampMin = "1.0"))
	float RoarIntervalMax = 26.f;

	/** Roar when the local player sees the unit for the first time (or again after it was out of sight a while). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Audio")
	bool bRoarOnSight = true;

	/** Plays the roar now (local, if the player can perceive the unit). */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Audio")
	void PlayRoar();

private:

	float AttackSpeedBuffBaseAttack = -1.f;
	float AttackSpeedBuffBasePause = -1.f;
	float AttackSpeedBuffMultiplier = 1.f;
	FTimerHandle AttackSpeedBuffTimer;

	UPROPERTY(Transient)
	class UUnitAudioComponent* UnitAudio = nullptr;

	/** Local movement-loop/roar audio state (22.12.2026: moved out of AUnitBase); created on demand, never on a dedicated server. */
	class UUnitAudioComponent* EnsureUnitAudio();

public:

	void IncrementMassProjectileFireCounter(TSubclassOf<class AProjectile> ProjectileClass, float Speed, FMassEntityHandle ShooterEntity = FMassEntityHandle(), FMassEntityHandle TargetEntity = FMassEntityHandle(),
		float InitialAngle = 0.f, float RotSpeed = 0.f, float MaxRadius = 0.f, float InterpSpeed = 0.f, bool bFollow = false, FVector TargetLocation = FVector::ZeroVector, FVector Scale = FVector::OneVector, float Spread = 0.f, float Damage = -1.f, int32 MaxPiercedTargets = -1,
		int32 ProjectileCount = 1, bool IsBouncingNext = false, bool IsBouncingBack = false, float ZOffset = 0.f, FVector SpawnOffset = FVector::ZeroVector, bool DisableAutoZOffset = false, float TwinProjectileDistance = 0.f, TSubclassOf<class UGameplayEffect> ProjectileEffect = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect2 = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect3 = nullptr, FEffectAreaInfo AreaInfo = FEffectAreaInfo());

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
   	void HandleProjectileImpact(AActor* Shooter, const FVector& ImpactLocation, TSubclassOf<class AProjectile> ProjectileClass, float DamageOverride = -1.f, TSubclassOf<class UGameplayEffect> ProjectileEffect = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect2 = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect3 = nullptr);

	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "RTSUnitTemplate")
	void HandleEffectAreaImpact(float Damage, bool IsHealing, TSubclassOf<class UGameplayEffect> Effect1, TSubclassOf<class UGameplayEffect> Effect2, TSubclassOf<class UGameplayEffect> Effect3);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Spawn")
	void SpawnEffectArea(int InTeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, AUnitBase* ActorToLockOn);
	
	/** 
	 * Returns the world location for spawning projectiles.
	 * Checks for a USceneComponent with the tag "ProjectileSpawn" first.
	 * Falls back to standard offset logic if not found.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Projectile")
	FVector GetProjectileSpawnLocation(const FVector& AdditionalOffset = FVector::ZeroVector) const;

	/** Sideways axis for twin projectiles: the shooter's right axis when the projectile asks for it
	 *  (AProjectile::bTwinOffsetFollowsShooter), otherwise perpendicular to the 2D line to the target. */
	FVector GetTwinProjectileRight(const class AProjectile* ProjectileCDO, const FVector& DirToTarget2D) const;


	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, meta = (DisplayName = "UseProjectile", Keywords = "RTSUnitTemplate UseProjectile"), Category = RTSUnitTemplate)
	bool UseProjectile = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ProjectileSpawnOffset", Keywords = "RTSUnitTemplate ProjectileSpawnOffset"), Category = RTSUnitTemplate)
	FVector ProjectileSpawnOffset = FVector(0.f,0.f,0.f);

	/** Turns an actor-space point around the vertex turret's pivot by its current angle
	 *  (UMassActorBindingComponent::VertexTurret); unchanged without a vertex turret. */
	FVector ApplyTurretYaw(const FVector& ActorSpacePoint) const;

	/** Ball turrets (UMassActorBindingComponent::VertexTurrets3D): the actor-space muzzle of the turret that fires
	 *  this shot, turned with its current yaw / pitch. Only turrets aiming at the current target take part, in turn:
	 *  a call more than MultiTurretShotSpacing after the previous shot moves on to the next turret, so all calls
	 *  that belong to one shot (spawn, projectile init) get the same one. False = no ball turrets. */
	bool GetMultiTurretMuzzle(FVector& OutActorSpaceMuzzle) const;

	// Raised / lowered weapon (UMassActorBindingComponent::VertexAim): turns an actor-space point around the
	// shoulder axis by the current aim pitch, like the material does with arm and weapon.
	FVector ApplyVertexAimPitch(const FVector& ActorSpacePoint) const;

	mutable int32 MultiTurretShotCounter = -1;
	mutable double MultiTurretLastShotTime = -1000.0;
	static constexpr double MultiTurretShotSpacing = 0.05;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ProjectileScale", Keywords = "RTSUnitTemplate ProjectileScale"), Category = RTSUnitTemplate)
	FVector ProjectileScale = FVector(1.f,1.f,1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FRotator ProjectileRotationOffset = FRotator(0.f,90.f,-90.f);
	//////////////////////////////////////
	
	
// Used for Despawn  //////////////////////////////////////////
public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "DestroyAfterDeath", Keywords = "RTSUnitTemplate DestroyAfterDeath"), Category = RTSUnitTemplate)
		bool DestroyAfterDeath = true;
///////////////////////////////////////////////////////////////////

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, meta = (DisplayName = "PauseDuration", Keywords = "RTSUnitTemplate PauseDuration"), Category = RTSUnitTemplate)
		float PauseDuration = 0.6f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
		float AttackDuration = 0.6f;

	/**
	 * Only for ISM/vertex units. If the switch is on (default), the
	 * UnitAnimationProcessor computes the playback speed of the ATTACK CLIP at runtime
	 * so that it fills exactly AttackDuration - the clip then neither runs out early (PlayOnce
	 * otherwise holds the last frame and the unit looks frozen) nor gets cut off.
	 * Off: the PlayRate from the ISMAnimationData table applies.
	 * Skeletal animations are not affected.
	 */
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool PlayRateRunTimeCalculation = true;

	/**
	 * Only for ranged units (UseProjectile). When in the attack cycle the shot happens.
	 *
	 *   0.0 (default) - at the END OF THE PAUSE, i.e. at the same moment the unit switches into
	 *                   the attack. The projectile is there before the wind-up motion.
	 *   0.5           - after half the attack duration.
	 *   1.0           - at the END of the attack, after the attack animation.
	 *
	 * Note: the signal RangedAttack is not merely a projectile spawn. It performs the
	 * complete attack - damage, abilities and projectile. The value thus also shifts
	 * the time of damage. The attack rate stays the same, the cycle is still
	 * AttackDuration + PauseDuration.
	 */
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate,
		meta = (ClampMin = "0.0", ClampMax = "1.0", UIMin = "0.0", UIMax = "1.0"))
		float SpawnProjectileAtPercentage = 0.f;
	
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
		float CastTime = 5.f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ReduceCastTime = 0.5f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ReduceRootedTime = 0.1f;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		//FVector TimerWidgetCompLocation = FVector (0.f, 0.f, -180.f);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetupTimerWidget();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetTimerWidgetCastingColor(FLinearColor Color);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	TArray<FUnitSpawnData> SummonedUnitsDataSet;
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	TArray<AUnitBase*> SpawnUnitsFromParameters(
		TSubclassOf<class AUnitBase> UnitBaseClass, UMaterialInstance* Material, USkeletalMesh* CharacterMesh, FRotator HostMeshRotation, FVector Location,
		TEnumAsByte<UnitData::EState> UState,
		TEnumAsByte<UnitData::EState> UStatePlaceholder,
		int NewTeamId, FBuildingCost UsedConstructionCost, AWaypoint* Waypoint = nullptr, int UnitCount = 1, bool SummonContinuously = true, bool SpawnAsSquad = true, bool UseSummonDataSet = false, bool bSelectable = true,
		bool bDoGroundTrace = true, float WaypointDirectionOffset = 50.f, FVector OffsetLocation = FVector(0.f, 0.f, 0.f));

	// Applies/clears a follow target for this single unit on the server and updates the Mass AI fragment flag.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ApplyFollowTarget(AUnitBase* NewFollowTarget);

	UFUNCTION(BlueprintCallable, Category = Ability)
	bool IsSpawnedUnitDead(int UIndex);
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	int32 GetAliveUnitsInDataSet();
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	void SetUnitBase(int UIndex, AUnitBase* NewUnit);


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsOnPlatform = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsDragged = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float EnergyCost = 20.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FBuildingCost ConstructionCost;

	/**
	 * Supply a unit that is already standing on the map when the match starts occupies.
	 *
	 * A trained unit pays supply through its production ability, but a level-placed one never pays
	 * anything - so a faction that starts with an army got it for free and its cap only ever counted
	 * what it built afterwards. Charged once on BeginPlay, server-side, for level-placed units only.
	 *
	 * Zero falls back to UnitSpaceNeeded, which every unit already authors (worker 1, heavy unit 4),
	 * so this takes effect on existing content without hand-filling it everywhere. Note the fallback
	 * is a size proxy, not the real training cost - set this explicitly where the two should match.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Supply")
	int32 StartupSupplyCost = 0;

	/** Charges StartupSupplyCost against the team's supply. Level-placed units only, server only. */
	void ApplyStartupSupplyCost();

	/**
	 * Skips the death VFX/sound for this unit.
	 *
	 * The Xeno worker is killed at the moment its building finishes - it is hidden by then, but the
	 * death effects still played at its position, which reads as a unit exploding for no reason.
	 */
	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bSuppressDeathEffects = false;

	/** Kills the unit without the death effects. Use instead of SetHealth(0) where the death is cosmetic. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void KillSilently();

	/** bDeathTimeToMaterial: writes the world time of death into custom data 21 of the main mesh (this machine). */
	void WriteDeathTimeToMaterial();

	/** DeathShockwaveMaterial: spawns the ground shock wave decal at the unit (this machine, after DelayDeadVFX). */
	void SpawnDeathShockwave();

	/** One explosion from LayeredDeadVFX (legacy DeadVFX / DeadVFXArray if that is empty), at the unit, after DelayDeadVFX. */
	void SpawnDeathExplosion();

	/** Sets the suppression flag on every machine before the death multicast, so clients skip it too. */
	UFUNCTION(NetMulticast, Reliable)
	void MulticastSuppressDeathEffects();

	/** Guards against charging twice (BeginPlay can run more than once for a pooled actor). */
	bool bStartupSupplyCharged = false;

	/**
	 * Hands this unit's supply footprint back to its team. Only buildings released capacity before, so
	 * every fallen unit kept blocking supply forever: a faction that loses fights ran into its own cap
	 * and could not even train workers any more (measured 57 used against ~30 built capacity).
	 */
	void ReleaseUnitSupply();

	/** Guards against releasing twice - SetHealth can be entered again after death. */
	bool bSupplyReleased = false;

	/**
	 * What this unit actually paid in supply, so death gives back exactly that.
	 * Releasing UnitSpaceNeeded instead was only an estimate and could drive the team's used supply
	 * negative when the two differ. 0 means "never charged here" (trained units pay through their
	 * build ability), and then UnitSpaceNeeded is still the best available footprint.
	 */
	int32 ChargedSupplyAmount = 0;

	/**
	 * True once ChargedSupplyAmount holds the amount that was really billed - zero included.
	 *
	 * Without this flag a charge of zero was indistinguishable from "never recorded", and the
	 * refund fell back to UnitSpaceNeeded. That gap is what let the used supply go negative.
	 */
	UPROPERTY(Transient)
	bool bSupplyAmountKnown = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ScheduleDelayedNavigationUpdate();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateUnitNavigation();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilityEnabledByKey(const FString& Key, bool bEnable);

	UPROPERTY()
	float DisplayedHealthPct = -1.f;

	UPROPERTY()
	float DisplayedShieldPct = -1.f;

	UPROPERTY()
	float DisplayedManaPct = -1.f;
};








