// Copyright 2024 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Net/UnrealNetwork.h"
#include "EnergyWall.generated.h"

class UInstancedStaticMeshComponent;
class UBoxComponent;
class UDecalComponent;
class UNavModifierComponent;
class ABuildingBase;

/**
 * AEnergyWall - An adaptive energy wall actor that connects two buildings.
 * Holds three ISM meshes (Top Rod, Bottom Rod, Shield Plane) and acts as a navigation obstacle.
 */
UCLASS()
class RTSUNITTEMPLATE_API AEnergyWall : public AActor
{
	GENERATED_BODY()
	
public:	
	AEnergyWall();

protected:
	virtual void BeginPlay() override;

	/** Returns the batch slots. Without this an invisible instance would stay occupied forever. */
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

public:	
	virtual void Tick(float DeltaTime) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	USceneComponent* WallRoot;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UInstancedStaticMeshComponent* TopRodISM;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UInstancedStaticMeshComponent* BottomRodISM;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UInstancedStaticMeshComponent* ShieldISM;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UBoxComponent* NavObstacleBox;

	/** Foundation decal under the wall line; the Blueprint sets its material (same as the tower foundation). */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UDecalComponent* FoundationDecal;

	/** Half width of the foundation across the wall (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Visual")
	float FoundationHalfWidth = 90.f;

	/** The foundation reaches this far past each tower along the wall (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Visual")
	float FoundationEndPadding = 40.f;

	/**
	  * Is the wall standing and its blocking area measured?
	  *
	  * Needed by UEnergyWallFieldProcessor: it re-reads the NavObstacleBox every pass
	  * and has to skip walls still under construction - their box is still empty then.
	  */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|EnergyWall")
	bool IsWallActive() const;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "EnergyWall")
	int32 TeamId;

	/**
	  * Lets the wall follow the height difference of its two towers instead of standing horizontally.
	  *
	  * Previously the height difference was explicitly thrown away with `Direction.Z = 0` - the wall
	  * always stood flat, even on slopes. On level ground this switch changes NOTHING:
	  * there the difference is zero and so is the slope.
	  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bFollowTerrainSlope = true;

	/**
	  * Slope of the wall per unit length (dZ per uu along the local Y axis).
	  *
	  * Passed as instance data 0 to the shield material, which builds the shear from it:
	  * WorldPositionOffset.Z = WallSlopePerUnit * local Y. This keeps the side edges
	  * vertical and only the top and bottom edges run slanted - the desired trapezoid.
	  */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float WallSlopePerUnit = 0.f;

	/** Horizontal direction of the wall (normalized), for the shear in the material. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	FVector2D WallDirectionXY = FVector2D(1.f, 0.f);

	/** Passes slope and direction on to all three batch instances (custom data 2..4). */
	void SendSlopeToBatch();

	UPROPERTY(EditAnywhere, Category = "EnergyWall|Effects")
	TSubclassOf<class UGameplayEffect> FriendlyEffectClass;

	UPROPERTY(EditAnywhere, Category = "EnergyWall|Effects")
	TSubclassOf<class UGameplayEffect> EnemyEffectClass;

	/**
	  * Remove vegetation along the NavObstacleBox.
	  *
	  * WHY THE "Obstacle" TAG IS NOT ENOUGH HERE: the PCG graphs under
	  * /Game/RTSUnits/Material/Landscape/PCG get all actors with this tag via GetActorData
	  * and subtract them from the scatter area with Difference - what gets subtracted are the
	  * BOUNDS of the actor. For a building that fits. Not for a wall: what blocks the ground
	  * is the NavObstacleBox, which spans between the two towers, and it
	  * only exists once the wall knows its length.
	  *
	  * Second, PCG only queries the actors when generating (bAlwaysRequeryActors = false). A wall
	  * built during the game therefore no longer reaches the graph anyway - so it is cleared here directly,
	  * as the buildings also do via ClearPCGInstancesInRadius.
	  */
	UFUNCTION(BlueprintCallable, Category = "EnergyWall|PCG")
	int32 ClearPCGAlongWall();

	/** Extra width when clearing, so nothing sticks right against the wall (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|PCG")
	float PCGClearPadding = 120.f;

	/** Whether to perform clearing at all. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|PCG")
	bool bClearPCGAlongWall = true;

	UFUNCTION()
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UNavModifierComponent* NavModifier;
	
	/**
	 * Initializes the wall between two buildings, setting up its position, rotation, scaling, and navigation obstacle.
	 * @param BuildingA First building to connect.
	 * @param BuildingB Second building to connect.
	 */
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = "EnergyWall")
	void Multicast_InitializeWall(ABuildingBase* BuildingA, ABuildingBase* BuildingB);

	/**
	 * Updates the visibility of the wall components based on the visibility of the connected buildings.
	 */
	UFUNCTION(BlueprintCallable, Category = "EnergyWall")
	void UpdateVisibility();

	/**
	 * Internal initialization of the wall, called on server and client.
	 */
	void InitializeWallInternal();

	/**
	 * Initializes the ISMs for the wall.
	 */
	UFUNCTION(BlueprintCallable, Category = "EnergyWall")
	void InitializeISMs();

	/**
	 * Initializes an additional ISM for the wall.
	 * @param InISMComponent The ISM component to initialize.
	 * @return The index of the added or updated instance.
	 */
	UFUNCTION(BlueprintCallable, Category = "EnergyWall")
	void InitializeAdditionalISM(UInstancedStaticMeshComponent* InISMComponent);

	/**
	 * Starts the despawn process, notifying the navigation system and applying visual effects via materials.
	 * @param DestroyedActor The actor whose destruction triggered this call.
	 */
	UFUNCTION()
	void StartDespawn(AActor* DestroyedActor);

	/**
	 * Deactivates the wall visually and for navigation, without destroying the actor.
	 */
	UFUNCTION(NetMulticast, Reliable, Category = "EnergyWall")
	void Multicast_DeactivateWall();

	/**
	 * Activates the wall visually and for navigation.
	 */
	UFUNCTION(NetMulticast, Reliable, Category = "EnergyWall")
	void Multicast_ActivateWall();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall")
	float DespawnDelay = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall")
	FName DespawnStartTimeParameterName = "DespawnStartTime";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float MinThickness = 5.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float MaxThickness = 10.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float MinPadding = 100.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float MaxPadding = 100.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float NavigationZPadding = 500.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float AgentRadiusPadding = 100.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Navigation")
	float DirtyAreaExpansion = 300.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Visual")
	float InitializationDuration = 3.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Visual")
	bool bFlickerOnInitialize = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "EnergyWall|Visual")
	bool bFlickerOnDespawn = true;

	UFUNCTION(BlueprintPure, Category = "EnergyWall")
	ABuildingBase* GetBuildingA() const { return CachedBuildingA; }

	UFUNCTION(BlueprintPure, Category = "EnergyWall")
	ABuildingBase* GetBuildingB() const { return CachedBuildingB; }

	UFUNCTION(BlueprintPure, Category = "EnergyWall")
	bool IsDeactivated() const { return bIsDeactivated; }

	/** Server: the wall closed or opened - roads and pipelines near it look for their way again. */
	void NotifyLogisticsPassageChanged() const;

private:
	UPROPERTY(Replicated)
	ABuildingBase* CachedBuildingA;

	UPROPERTY(Replicated)
	ABuildingBase* CachedBuildingB;

	bool bIsInitialized = false;
	void UpdateWallTransformAndDimensions();
	void RegisterObstacle(float Length, float Height);

	void DeactivateNavigation();

	void ApplyDespawnEffects();

	void ActivateNavigation();

	UFUNCTION()
	void OnInitializationTimerComplete();

	UFUNCTION()
	void OnDeactivationTimerComplete();

	FTimerHandle InitializationTimerHandle;
	/**
	  * Slots in the shared batch ISM (UEnergyWallBatchSubsystem).
	  *
	  * The three own ISM components stay as mesh and material source - the blueprint
	  * sets them - but are no longer drawn. Drawing happens via these indices.
	  * INDEX_NONE means "not occupied".
	  */
	int32 BatchIndexTop = INDEX_NONE;
	int32 BatchIndexBottom = INDEX_NONE;
	int32 BatchIndexShield = INDEX_NONE;

	/** Registers the three parts with the batch and hides the own components. */
	void RegisterWithBatch();

	/** Returns the three slots. Can be called multiple times. */
	void UnregisterFromBatch();

	/** Writes position and size of the three parts into the batch. */
	void WriteBatchTransforms();

	/** Toggles the shield visible or invisible via custom data 1. */
	void SetShieldVisible(bool bIsVisible);

	/**
	  * Last set shield visibility.
	  *
	  * The code used to read back ShieldISM->bHiddenInGame. In the shared batch this
	  * state no longer exists per instance, so it is kept here - it is the toggle source for the
	  * flickering.
	  */
	bool bShieldLastVisible = false;

	float TargetScaleY = 1.0f;
	float CurrentScaleY = 0.0f;
	float TargetDistance2D = 0.0f;
	float TargetWallHeight = 0.0f;
	bool bIsInitializing = false;
	bool bIsDespawning = false;
	bool bIsVisibleByFoW = false;

	UPROPERTY(Replicated)
	bool bIsDeactivated = false;
};
