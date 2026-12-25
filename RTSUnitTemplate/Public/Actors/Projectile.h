// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "GameplayEffect.h"
#include "NiagaraComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
class AUnitBase;
class AEffectArea;

#include "Projectile.generated.h"

USTRUCT(BlueprintType)
struct FEffectAreaInfo
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float Radius = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float Damage = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<class UGameplayEffect> Effect1 = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<class UGameplayEffect> Effect2 = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<class UGameplayEffect> Effect3 = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float Amount = 0.f;
};

UCLASS()
class RTSUNITTEMPLATE_API AProjectile : public AActor
{
	GENERATED_BODY()

private:
	// Timer to control the frequency of the overlap check
	float OverlapCheckTimer = 0.0f;
public:
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate")
	float OverlapCheckInterval = 0.1f;
	
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bContinueAfterTarget = true;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate")
	bool bUseMass = true;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate")
	bool DebugTargetLocation = false;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Movement")
	float ArcHeight = 0.f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Movement")
	float ArcHeightDistanceFactor = 0.f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	float TwinProjectileDistance = 0.f;

	/** Twin shots: offset the two spawn points sideways along the SHOOTER's right axis instead of across the line
	 *  to the target. For guns fixed to the hull (ShardInterceptor): the barrels do not turn toward an off-axis
	 *  target, so the target-based offset put both shots beside the barrel ends. Leave off for turret weapons. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile", meta = (EditCondition = "TwinProjectileDistance >= 10"))
	bool bTwinOffsetFollowsShooter = false;

	/** Climbing shots (air units, tall buildings): the weapon cannot pitch up, so the trail behind a fresh
	 *  projectile would hang below the barrel. The projectile starts this far further along its flight
	 *  direction, scaled from 0 (level shot) to 1 (about 20 degrees up or steeper). Mass projectiles only. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile", meta = (ClampMin = "0"))
	float ClimbSpawnAdvance = 80.f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	int32 HomingMissleCount = 0;

	// Internal property to handle irregular flight paths for homing missiles
	UPROPERTY(Replicated)
	FVector HomingOffset = FVector::ZeroVector;

	// Speed at which the irregular offset converges to the target
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	float HomingInterpSpeed = 2.0f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	float HomingRotationSpeed = 0.0f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	float HomingMaxSpiralRadius = 200.0f;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	float HomingSpeedVariation = 50.0f;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|Projectile")
	float HomingInitialAngle = 0.f;
	// Sets default values for this actor's properties
	AProjectile();

	// OnConstruction is the ideal place to create the instance
	virtual void OnConstruction(const FTransform& Transform) override;

	UFUNCTION(BlueprintCallable, Category="RTSUnitTemplate")
	void InitISMComponent(FTransform Transform);
	
	UPROPERTY(EditAnywhere, Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate")
	UInstancedStaticMeshComponent* ISMComponent;

	UPROPERTY(Replicated)
	int32 InstanceIndex;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float TickInterval = 0.025f;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	//FVector ScaleISM = FVector(0.25, 0.25, 0.25);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	USceneComponent* SceneRoot;

	
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector FlightDirection;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bIsInitialized = false;

	UPROPERTY(ReplicatedUsing = OnRep_bImpacted)
	bool bImpacted = false;

	UFUNCTION()
	void OnRep_bImpacted();
	
	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	UFUNCTION(BlueprintCallable, Category="RTSUnitTemplate")
	void Init(AActor* TargetActor, AActor* ShootingActor);

	UFUNCTION(BlueprintCallable, Category="RTSUnitTemplate")
	void InitForAbility(AActor* TargetActor, AActor* ShootingActor);

	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category="RTSUnitTemplate")
	void SetProjectileVisibility();
	
	UFUNCTION(BlueprintCallable, Category="RTSUnitTemplate")
	void InitForLocationPosition(FVector Aim, AActor* ShootingActor);

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool UseAttributeDamage = true;

	/**
	 * The hit damage goes in as an instant GameplayEffect on the EffectDamage attribute (negative) instead of
	 * setting Health/Shield directly: same numbers, but the damage indicator shows and invulnerability counts.
	 * For ability projectiles (Railgun, ...); autoattacks keep the cheap direct path.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bDamageAsGameplayEffect = false;

	UPROPERTY(Replicated)
	TArray<TObjectPtr<AActor>> PiercedActors;
	
	UPROPERTY(Replicated, BlueprintReadWrite, meta = (DisplayName = "Target", Keywords = "RTSUnitTemplate Target"), Category = "RTSUnitTemplate")
	AActor* Target;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	AActor* Shooter;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector TargetLocation;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector ShooterLocation;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FRotator RotationOffset = FRotator(0.f);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	float VisibilityOffset = 150.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	bool bAffectedByFogOfWar = true;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool FollowTarget = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	int MaxPiercedTargets = 1;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite,  Category = "RTSUnitTemplate")
	int PiercedTargets = 0;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool RotateMesh = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool DisableAnyRotation = false;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector RotationSpeed = FVector(0.5f);
	
	UFUNCTION(NetMulticast, Reliable, Category = "RTSUnitTemplate")
	void Multicast_UpdateISMTransform(const FTransform& NewTransform);
 
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UNiagaraComponent* Niagara_A;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FTransform Niagara_A_Start_Transform;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UNiagaraComponent* Niagara_B;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FTransform Niagara_B_Start_Transform;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UNiagaraSystem* ImpactVFX;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	USoundBase* ImpactSound;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector ScaleImpactVFX = FVector(1.f,1.f,1.f);

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float ScaleImpactSound = 1.f;

	/**
	 * Piercing projectiles (MaxPiercedTargets > 1) fire ImpactVFX/ImpactSound on EVERY unit they pass through. A
	 * cluster rocket falling through a blob of 30 units then covered the whole screen in explosions. True: only the
	 * first hit shows the impact effect; damage is unaffected.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bImpactEffectsOnlyOnce = false;

	/** ImpactVFX for this hit - null after the first hit when bImpactEffectsOnlyOnce. */
	UNiagaraSystem* ImpactVFXForHit() const { return (bImpactEffectsOnlyOnce && bImpactEffectsShown) ? nullptr : ImpactVFX; }
	USoundBase* ImpactSoundForHit() const { return (bImpactEffectsOnlyOnce && bImpactEffectsShown) ? nullptr : ImpactSound; }
	bool bImpactEffectsShown = false;

	/**
	 * Spawn (creation-time) effects, fired once at the projectile's spawn transform the moment the
	 * Mass entity is created - on the host and on every remote client, with no RPC.
	 * In Mass mode no AProjectile actor exists, so BeginPlay never runs; UProjectileVisualManager
	 * reads these straight off the CDO. Gated by bAffectedByFogOfWar, evaluated per viewer.
	 * Fires once per PROJECTILE: a twin/salvo weapon plays it once per projectile, not per shot.
	 * Not Replicated on purpose - both sides read the CDO locally, like VisibilityOffset above.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UNiagaraSystem* SpawnVFX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	USoundBase* SpawnSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FVector ScaleSpawnVFX = FVector(1.f,1.f,1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float ScaleSpawnSound = 1.f;

	/** Additive rotation applied to SpawnVFX on top of the projectile's spawn rotation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FRotator RotateSpawnVFX = FRotator::ZeroRotator;

	/** Beam-style SpawnVFX: name of a float user parameter (e.g. "BeamLength") that receives the distance from
	 *  the muzzle to the target when the shot fires, so the beam reaches the target. None = not set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	FName SpawnVFXLengthParameter = NAME_None;

	/** Multiplier on that distance (the beam's own length unit, e.g. 0.01 if the system counts in metres). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile", meta = (EditCondition = "SpawnVFXLengthParameter != None"))
	float SpawnVFXLengthScale = 1.f;

	/** For beams that grow along their local Z from an impact at their origin (e.g. BeamsPack NS_Beam_*): the
	 *  SpawnVFX is placed on the target with Z pointing back to the muzzle - impact on the target, beam up to
	 *  the muzzle (length through SpawnVFXLengthParameter). RotateSpawnVFX is not used then. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Projectile")
	bool bSpawnVFXFromTargetAlongZ = false;

	/**
	 * Seconds after which the spawned SpawnVFX/SpawnSound components are force-destroyed.
	 * One-shot systems already self-destroy; this is the backstop that stops a LOOPING system
	 * dropped into SpawnVFX from leaking for the whole session. Set 0 to rely on bAutoDestroy only.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float SpawnEffectKillDelay = 2.f;

	UPROPERTY(Replicated, EditAnywhere,BlueprintReadWrite, Category = "RTSUnitTemplate")
	float Damage;

	/**
	 * Only for shots fired by an ability (SpawnProjectileFromClassWithAim). Above 0 the shot additionally deals
	 * the shooter's AttackDamage attribute times this value - Damage 0 and 3 here is "triple damage", and it
	 * keeps scaling with every damage upgrade. 0 (default): only the flat Damage counts.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate", meta = (ClampMin = "0.0"))
	float AttackDamageMultiplier = 0.f;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float LifeTime = 0.f;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float MaxLifeTime = 2.f;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	int TeamId = 1;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float MovementSpeed = 1000.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<UGameplayEffect> ProjectileEffect;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<UGameplayEffect> ProjectileEffect2;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<UGameplayEffect> ProjectileEffect3;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool IsHealing = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bEnableLandscapeHit = false;

	/** With bEnableLandscapeHit: a shot that is used up on a UNIT fires GroundHit too, on the ground below the hit.
	 * Without it, an area shell aimed at enemies hit the first of them just before the ground and never
	 * spawned its area (Sovereign Strike: no explosion, no damage numbers). Off by default - most shells
	 * do their damage in ImpactEvent and would hit twice. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate", meta = (EditCondition = "bEnableLandscapeHit"))
	bool bGroundHitOnUnitImpact = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool IsBouncingBack = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool IsBouncingNext = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bCanBeRepelledByEnergyWall = false;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool BouncedBack = false;
protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;
	
	void InitArc(FVector ArcBeginLocation);

	UPROPERTY(Replicated)
	FVector ArcStartLocation;
	FVector PreviousLocation;
	FVector LastWallHitLocation;
	float ArcTotalDistance;
	UPROPERTY(Replicated)
	float ArcTravelTime = 0.f;
	
public:	
	// Called every frame
	virtual void Tick(float DeltaTime) override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool IsOnViewport = true;
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void CheckViewport();
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	bool IsInViewport(FVector WorldPosition, float Offset);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float CollisionRadius = 0.f;

	/**
	 * Ground targets normally count as hit as soon as the shot is above them in the plane - the height is
	 * ignored on purpose (UMassProjectileImpactProcessor, fix of 23.08.2026 for hovering shooters).
	 * A shot fired straight down from a high flyer (Bomber Bumblebee, FlyHeight 900) then "hits" in the
	 * very frame it spawns and is never seen. On: ground targets get the same height band as flying
	 * targets (hit radius + body height), so the shot has to come down to them first. Off by default.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bCheckHeightOnGroundTargets = false;

	/**
	 * Ground shock wave at the impact, drawn by a material (same decal as the buildings' death wave, e.g.
	 * MI/M_DeathShockwave_AH) instead of a particle ring. Fired by the server on a unit hit, wall hit and ground hit
	 * and shown on every machine that can see the spot. Several hits of one shell close together make one wave.
	 * Empty = none.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave")
	TObjectPtr<UMaterialInterface> ImpactShockwaveMaterial = nullptr;

	/** Radius (uu) the ring runs out to. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave", meta = (ClampMin = "50.0"))
	float ImpactShockwaveRadius = 800.f;

	/** Seconds until the ring has run out. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave", meta = (ClampMin = "0.1"))
	float ImpactShockwaveDuration = 1.2f;

	/** Strength of the dust ring (material parameter Strength, 1 = a large building's death wave). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave", meta = (ClampMin = "0.0"))
	float ImpactShockwaveStrength = 0.5f;

	/** Width of the ring (material parameter RingWidth, 450 = a large building's death wave). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave", meta = (ClampMin = "10.0"))
	float ImpactShockwaveRingWidth = 200.f;

	/** Projection depth of the decal (uu, up and down from the impact). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|ImpactShockwave", meta = (ClampMin = "10.0"))
	float ImpactShockwaveDepth = 1500.f;
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void FlyToUnitTarget(float DeltaSeconds);
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void FlyToLocationTarget(float DeltaSeconds);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void FlyInArc(float DeltaTime);
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate") //UFUNCTION(Server, Reliable)
	void Impact(AActor* ImpactTarget);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void ImpactHeal(AActor* ImpactTarget);
	
	UFUNCTION(Server, Reliable)
	void OnOverlapBegin(class UPrimitiveComponent* OverlappedComp, class AActor* OtherActor, class UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION(BlueprintImplementableEvent, Category = "RTSUnitTemplate")
	void BeginSpawn(FTransform Transform, UObject* WorldContext);

	UFUNCTION(BlueprintImplementableEvent, Category = "RTSUnitTemplate")
	void ImpactEvent(FVector ImpactLocation, UObject* WorldContext, AActor* HitActor, int32 InTeamId);

	UFUNCTION(BlueprintImplementableEvent, Category = "RTSUnitTemplate")
	void GroundHit(FVector ImpactLocation, UObject* WorldContext, FEffectAreaInfo AreaInfo, int32 InTeamId);

	/** Inside GroundHit (server): where the visible mesh was and how fast it flew when the shot reached the ground.
	 * The Mass processors set this on the CDO right before they fire GroundHit, so a follow-up actor (e.g. a crash
	 * wreck) can take over in exactly that pose - same place, angle, size and speed. bOutValid is false outside GroundHit. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate")
	void GetGroundHitMeshState(FTransform& OutMeshTransform, FVector& OutVelocity, bool& bOutValid) const;

	/** Called by the Mass processors before GroundHit: reads the ISM instance as it is drawn (Fallback if there is none). */
	void BeginGroundHitMeshState(UInstancedStaticMeshComponent* InISM, int32 InInstanceIndex, const FTransform& FallbackMeshTransform, const FVector& InVelocity);
	void EndGroundHitMeshState();

	/** C++ callers inside a GroundHit (any projectile class): the mesh state of the hit that is running right now. */
	static bool GetActiveGroundHitMeshState(FTransform& OutMeshTransform, FVector& OutVelocity);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void DestroyWhenMaxPierced();

private:
	FTransform GroundHitMeshTransform = FTransform::Identity;
	FVector GroundHitVelocity = FVector::ZeroVector;
	bool bHasGroundHitMeshState = false;
	static const AProjectile* ActiveGroundHitProjectile;

public:

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void DestroyProjectileWithDelay();
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void DestroyProjectile();

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void SetIsAttacked(AUnitBase* UnitToHit);
	
	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float DestructionDelayTime = 0.1f;

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void SetBackBouncing(AUnitBase* ShootingUnit);
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void SetNextBouncing(AUnitBase* ShootingUnit, AActor* UnitToHit);
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	AActor* GetNextUnitInRange(AUnitBase* ShootingUnit, AActor* UnitToHit);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void SetVisibility(bool Visible);

    /** Returns the transform of the projectile from Mass if it's bound to an entity */
    UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Projectile")
    FTransform GetMassProjectileTransform(UObject* WorldContext = nullptr) const;

    /** Retrieves a pooled ISM matching the template's mesh, material, and shadow settings */
    UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Projectile")
    UInstancedStaticMeshComponent* GetVisualISM(UInstancedStaticMeshComponent* TemplateISM, UObject* WorldContext = nullptr);

	/** Spawns an EffectArea actor and optionally attaches it to a unit */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Projectile")
	void SpawnEffectArea(UObject* WorldContext, int32 InTeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, FEffectAreaInfo AreaInfo, AUnitBase* ActorToLockOn = nullptr, bool UseAreaInfo = false);

	/**
	 * Instantaneous radial gameplay-effect apply around a point (AoE-on-impact helper).
	 *
	 * SAFE TO CALL FROM ImpactEvent / GroundHit / BeginSpawn: those BlueprintImplementableEvents
	 * fire on the projectile CDO, which has NO world - so DrawDebug / SphereOverlap / SpawnActor
	 * called with 'self' silently fail. This function takes an explicit WorldContextObject: wire
	 * the event's "World Context" output pin into it (do NOT use Self), exactly like SpawnEffectArea.
	 *
	 * Every AUnitBase whose capsule overlaps the sphere is classified against InTeamId:
	 *   - enemy  (different, non-allied team) -> receives EnemyEffect
	 *   - friendly (same team OR allied via UPlayerTeamSubsystem) -> receives FriendlyEffect
	 * Pass a null effect for a side you want to leave untouched. Dead units are skipped (their
	 * actor collision is off, so the overlap can't return them anyway). Gameplay effects apply on
	 * the server only; the optional debug spheres (yellow = area, green = friendly, red = enemy)
	 * draw locally. NOTE: the Mass ImpactEvent fires server-only, so debug drawn from there is
	 * visible on the host/listen-server/standalone but NOT on remote clients.
	 *
	 * @return number of units that actually received an effect (server); 0 on a pure client.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Projectile", meta = (AdvancedDisplay = "bDrawDebug,DebugDuration,DebugThickness"))
	int32 ApplyRadialGameplayEffects(
		UObject* WorldContextObject,
		FVector Center,
		float Radius,
		int32 InTeamId,
		TSubclassOf<UGameplayEffect> EnemyEffect,
		TSubclassOf<UGameplayEffect> FriendlyEffect,
		bool bDrawDebug = false,
		float DebugDuration = 2.0f,
		float DebugThickness = 1.5f);
};
