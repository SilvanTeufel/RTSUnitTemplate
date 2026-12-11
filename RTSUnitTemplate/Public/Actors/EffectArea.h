// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Characters/Unit/UnitBase.h"
#include "TimerManager.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassVisibilityInterface.h"
#include "EffectArea.generated.h"

class UMassActorBindingComponent;
class UInstancedStaticMeshComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnEffectAreaDead);

UCLASS()
class RTSUNITTEMPLATE_API AEffectArea : public AActor, public IMassVisibilityInterface
{
	GENERATED_BODY()
	
public:	
	// Sets default values for this actor's properties
	AEffectArea();
	
protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;
	
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	
public:	
	// Called every frame
	virtual void Tick(float DeltaTime) override;
	
	virtual void OnConstruction(const FTransform& Transform) override;
	
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USceneComponent* SceneRoot;
	

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UNiagaraComponent* Niagara_A;
	
	UPROPERTY(BlueprintAssignable, Category = "RTSUnitTemplate|Events")
	FOnEffectAreaDead OnEffectAreaDead;

	UFUNCTION(BlueprintImplementableEvent, Category = "Mass")
	void OnMassRegistrationFinished();

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 AreaIndex = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Health = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Effects")
	class UNiagaraSystem* DeathVFX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Effects")
	class USoundBase* DeathSound;

	void HandleDeath(bool bIsVisible);
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	float LifeTime = 0.f;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MaxLifeTime = 40.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int TeamId = 1;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int64 AlliedTeamsMask = 0;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	bool bUseEffectAreaImpactProcessor = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float StartRadius = 100.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float EndRadius = 500.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float TimeToEndRadius = 5.f;

	/**
	 * Waechst der Sichtkoerper mit dem Wirkradius mit?
	 *
	 * true (Standard): der Mesh wird jeden Takt auf CurrentRadius skaliert - Optik und Wirkbereich
	 * sind dieselbe Groesse. Das ist das Verhalten, das alle Flaechen bisher hatten.
	 *
	 * false: der Mesh behaelt die Skalierung, die im Blueprint an der ISM-Komponente eingestellt ist,
	 * und bleibt konstant - waehrend StartRadius/EndRadius weiter nur den Wirkbereich bestimmen. Fuer
	 * die Mine gedacht: klein aussehen, aus groesserer Entfernung ausloesen.
	 *
	 * Historie: das Flag existierte samt Replikation und zwei Kopien ins Mass-Fragment, wurde aber
	 * NIRGENDS gelesen (nachgezaehlt: sechs Vorkommen, alle schreibend). Der Standard stand deshalb
	 * auf false, obwohl sich alle Flaechen wie true verhielten - und BP_EffectArea_Nuke_AH hatte
	 * bereits true gesetzt, ohne Wirkung. Beim Anschliessen wurde der Standard auf true gedreht,
	 * damit genau das erhalten bleibt, was man vorher sah.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	bool ScaleMesh = true;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	bool bIsRadiusScaling = true;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float BaseRadius = 100.f;

	/**
	 * How far above/below the area a unit may be and still be hit. The radius test itself is horizontal,
	 * so this is the only thing separating ground units from flyers -- keep it well below FlyHeight (500).
	 *
	 * Units sit at LastGroundLocation + CapsuleHeight (88 by default) and areas at + their own
	 * CapsuleHeight (50), so a unit standing directly on an area is already ~38cm away vertically. The
	 * default leaves room for that plus terrain slope, while still rejecting flyers by ~3x.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float ImpactVerticalTolerance = 150.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	float BaseDamage = 0.f;


	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	bool bPulsate = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	bool bDestroyOnImpact = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (EditCondition = "bUseEffectAreaImpactProcessor"))
	bool bScaleOnImpact = false;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|Mass")
	bool bIsScalingAfterImpact = false;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|Mass")
	bool bImpactScaleTriggered = false;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|Mass")
	float RadiusAtImpactStart = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	float DuplicationRadius = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	float DuplicationTime = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	float RandomAngleRange = 90.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	FVector LastDuplicationDirection = FVector::ZeroVector;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	int32 MaxDuplicationCount = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float CapsuleHeight = 50.f;

	UFUNCTION(Server, Reliable)
	void HandleProjectileImpact(AActor* Shooter, const FVector& ImpactLocation, TSubclassOf<class AProjectile> ProjectileClass, float DamageOverride = -1.f, TSubclassOf<class UGameplayEffect> ProjectileEffect = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect2 = nullptr, TSubclassOf<class UGameplayEffect> ProjectileEffect3 = nullptr);

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Duplication")
	int32 DuplicationId = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	UInstancedStaticMeshComponent* ISMTemplate;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	class UNiagaraSystem* ImpactVFX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	class USoundBase* ImpactSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	class UNiagaraSystem* SpawnVFX;

	/** Scale of SpawnVFX. Only scales emitters in local space (a world-space emitter ignores the component scale). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	FVector SpawnVFXScale = FVector(1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	class USoundBase* SpawnSound;

	/**
	 * SpawnVFX and ImpactVFX are spawned in the world, not attached to the area. A LOOPING system there
	 * never finished on its own and stayed on the ground for the whole match after the area was gone
	 * (the boss goo pools on Level_6_Survive). They are now stopped when the area dies or ends.
	 * > 0: additionally stop them after this many seconds. 0: only when the area ends.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass", meta = (ClampMin = "0"))
	float SpawnEffectKillDelay = 0.f;

	/** Remember a spawned SpawnVFX/ImpactVFX so it is stopped together with the area (see SpawnEffectKillDelay). */
	void TrackSpawnedEffect(UNiagaraComponent* Effect);

	/** Stop every tracked effect: no new particles, the running ones fade out; destroyed shortly after. */
	void StopSpawnedEffects();

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Mass")
	float StartScaleTime = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn")
	TSubclassOf<class AUnitBase> SpawnClassOnDestruction = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn", meta = (ClampMin = "1"))
	int32 SpawnCountOnDestruction = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn")
	bool bSpawnDoGroundTrace = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn")
	float SpawnVerticalOffset = 0.f;

	// Random XY offset applied per spawned unit (radius in cm)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn", meta=(ClampMin="0.0"))
	float SpawnRandomOffsetMin = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn", meta=(ClampMin="0.0"))
	float SpawnRandomOffsetMax = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Spawn")
	float EarlySpawnTime = 1.0f;

	UFUNCTION(BlueprintImplementableEvent, Category = "RTSUnitTemplate")
	void OnEffectAreaDestructionStarted();

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Visuals")
	virtual void SetDeathVisualState(bool bShouldHide);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	float VisibilityOffset = 150.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	bool bAffectedByFogOfWar = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	bool bInvisibleToEnemies = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	bool bIsInvisible = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visibility")
	bool bCanBeInvisible = false;

	UPROPERTY(Transient)
	bool bIsVisibleByFog = false;

	UPROPERTY(Transient)
	bool bIsOnViewport = true;

	bool bLocalDeathEffectsExecuted = false;

	UPROPERTY()
	UNiagaraComponent* DeathNiagaraComp = nullptr;

	TArray<TWeakObjectPtr<UNiagaraComponent>> SpawnedEffects;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<UGameplayEffect> AreaEffectOne;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<UGameplayEffect> AreaEffectTwo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<UGameplayEffect> AreaEffectThree;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visuals")
	bool bAddRandomZRotation = false;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = "RTSUnitTemplate|Visuals")
	FQuat VisualRotationOffset = FQuat::Identity;

	static FQuat CalculateGroundRotationOffset(const FVector& GroundNormal, const FVector& ActorForward, float RandomZRotation = 0.f);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsHealing = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, Replicated)
	float BeaconRange = 0.f;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetBeaconRange(float NewRange);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsInBeaconRange() const;

	// Returns true if the location is within range of any Beacon (Building or EffectArea)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate, meta = (WorldContext = "World"))
	static bool IsLocationInBeaconRange(UWorld* World, const FVector& Location);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	UMassActorBindingComponent* MassBindingComponent;

	// IMassVisibilityInterface
	virtual void SetActorVisibility(bool bVisible) override;
	virtual void SetEnemyVisibility(AActor* DetectingActor, bool bVisible) override;
	virtual bool ComputeLocalVisibility() const override;
	virtual bool ComputeInherentVisibility() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void ImpactEvent(AUnitBase* Unit);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);
	
};
