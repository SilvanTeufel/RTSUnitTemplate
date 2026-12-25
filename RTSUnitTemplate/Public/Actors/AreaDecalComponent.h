// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameplayEffect.h"
#include "Components/DecalComponent.h"
#include "Net/UnrealNetwork.h"
#include "AreaDecalComponent.generated.h"

class UMaterialInterface;
class UMaterialInstanceDynamic;
class URuntimeVirtualTexture;
class UStaticMeshComponent;
class UStaticMesh;
class UTexture2D;
class AFogActor;

UCLASS(Blueprintable, meta=(BlueprintSpawnableComponent))
class RTSUNITTEMPLATE_API UAreaDecalComponent : public UDecalComponent
{
	GENERATED_BODY()

public:
	UAreaDecalComponent();

	TSubclassOf<UGameplayEffect> GetFriendlyEffect() const { return FriendlyEffect; }
	TSubclassOf<UGameplayEffect> GetEnemyEffect() const { return EnemyEffect; }
	bool AffectsFlyingUnits() const { return bAffectFlyingUnits; }

	// Required function to register replicated properties.
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

protected:
	virtual void BeginPlay() override;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<UGameplayEffect> FriendlyEffect;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<UGameplayEffect> EnemyEffect;

	/** False: flying units inside the area get neither FriendlyEffect nor EnemyEffect (a ground field). Server side. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bAffectFlyingUnits = true;
	
	// The current material being used for the decal. Replicated.
	UPROPERTY(Transient, ReplicatedUsing = OnRep_CurrentMaterial)
	UMaterialInterface* CurrentMaterial;

	// The current color of the decal. Replicated.
	UPROPERTY(Transient, ReplicatedUsing = OnRep_DecalColor)
	FLinearColor CurrentDecalColor;

	// The current radius of the decal. Replicated.
	UPROPERTY(Transient, ReplicatedUsing = OnRep_DecalRadius)
	float CurrentDecalRadius;

	float LastNotifiedRadius = -1.f;
	FLinearColor LastNotifiedColor = FLinearColor::Transparent;

	UPROPERTY(Transient)
	float VisibilityCheckInterval = 10.f;

	float TimeSinceLastVisibilityCheck = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float StandardDecalRadiusDivider = 3.f;

	UPROPERTY(EditAnywhere, Transient, ReplicatedUsing = OnRep_DecalIsVisible, Category = "RTSUnitTemplate")
	bool bDecalIsVisible = false;

	// --- RVT Support ---

	// Switches between normal decal and RVT writing mode
	UPROPERTY(EditAnywhere, BlueprintReadWrite, ReplicatedUsing = OnRep_UseRuntimeVirtualTexture, Category = "RVT")
	bool bUseRuntimeVirtualTexture = false;

	// Adjustable size of the RVT write mesh (edge length in Unreal Units). Default 2000
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	float RVTWriterMeshSize = 2000.f;

	// Adjustable material parameter range for the radius (0..0.5 corresponds to mesh half edge)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	float RVTMaterialRadiusMin = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	float RVTMaterialRadiusMax = 0.5f;

	// Number of decimal places for the normalized radius/alpha (Default: 2)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	int32 RVTMaterialRadiusPrecision = 4;

	// The target RVT to write into
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	URuntimeVirtualTexture* TargetVirtualTexture;

	// Material for the RVT write pass (should be an RVT output material)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	UMaterialInterface* RVTWriterMaterial;

	// Custom mesh for RVT writing. If null, a default plane is used.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT")
	UStaticMesh* RVTWriterCustomMesh;

	// Helper component for writing into the RVT (created dynamically at runtime to avoid template mismatch)
	UPROPERTY(Transient, VisibleAnywhere, BlueprintReadOnly, Category = "RVT")
	UStaticMeshComponent* RVTWriterComponent = nullptr;

	// Cached default plane mesh for RVT writer
	UPROPERTY()
	UStaticMesh* DefaultPlaneMesh = nullptr;

	UPROPERTY(Transient)
	UMaterialInstanceDynamic* RVTWriterDynamicMaterial;
	
	// Called on clients when CurrentMaterial is updated by the server.
	UFUNCTION()
	void OnRep_CurrentMaterial();
	
	// Called on clients when CurrentDecalColor is updated.
	UFUNCTION()
	void OnRep_DecalColor();

	// Called on clients when CurrentDecalRadius is updated.
	UFUNCTION()
	void OnRep_DecalRadius();

	// Called on clients when bUseRuntimeVirtualTexture is updated.
	UFUNCTION()
	void OnRep_UseRuntimeVirtualTexture();

	// Called on clients when bDecalIsVisible is updated.
	UFUNCTION()
	void OnRep_DecalIsVisible();

	// Helper function to apply all visual updates based on replicated properties.
	void UpdateDecalVisuals();

private:
	// Dynamic material instance to change parameters at runtime.
	UPROPERTY()
	UMaterialInstanceDynamic* DynamicDecalMaterial;

public:
	/**
	 * Activates the AoE decal. Must be called on the server.
	 * @param NewMaterial The material to use for the decal's appearance.
	 * @param NewColor The color to apply to the material.
	 * @param NewRadius The radius of the decal effect.
	 */
	UFUNCTION(BlueprintCallable, Category = "Area Decal", Server, Reliable)
	void Server_ActivateDecal(UMaterialInterface* NewMaterial, FLinearColor NewColor, float NewRadius);

	/**
	 * Deactivates the AoE decal. Must be called on the server.
	 */
	UFUNCTION(BlueprintCallable, Category = "Area Decal", Server, Reliable)
	void Server_DeactivateDecal();

	/**
	 * Smoothly scales the decal radius to the target value over the given time (linear interpolation).
	 * Must be called on the server.
	 * @param EndRadius Target radius to reach.
	 * @param TimeSeconds Duration for the transition. If <= 0, the radius is set immediately.
	 */
	UFUNCTION(BlueprintCallable, Category = "Area Decal", Server, Reliable)
	void Server_ScaleDecalToRadius(float EndRadius, float TimeSeconds, bool OwnerIsBeacon = false);

	void SetCurrentDecalRadiusFromMass(float NewRadius);

	/**
	 * Multicast version of ScaleDecalToRadius to allow smooth client-side interpolation.
	 */
	UFUNCTION(NetMulticast, Reliable)
	void Multicast_ScaleDecalToRadius(float EndRadius, float TimeSeconds, bool OwnerIsBeacon);

	// Mass-based scaling helpers
	UFUNCTION(BlueprintCallable, Category = "Area Decal")
	void StartMassScaling(float InStartRadius, float InTargetRadius, float InDurationSeconds, bool bInOwnerIsBeacon);

	bool AdvanceMassScaling(float DeltaSeconds, float& OutNewRadius, bool& bOutCompleted);
	bool IsBeaconScaling() const { return bScaleOwnerIsBeacon; }

	/**
	  * Turns writing into the Runtime Virtual Texture off and on again without touching the state of
	  * the decal itself.
	  *
	  * Needed by the ReplayModule: during playback the creep of the RUNNING game must be
	  * off screen. SetActorHiddenInGame is NOT enough for this - RVTWriterComponent carries
	  * bHiddenInGame permanently anyway and renders past the main pass via
	  * VirtualTextureRenderPassType::Exclusive. Only visibility removes it from all passes.
	  *
	  * The state before switching off is remembered so that switching back on does not wake a
	  * writer that was off anyway (inactive decal or no RVT mode).
	  */
	UFUNCTION(BlueprintCallable, Category = "Area Decal")
	void SetVirtualTextureWritingEnabled(bool bEnabled);

	/**
	  * Sets the state a replay stand-in needs: visible with exactly this radius.
	  *
	  * A decal rebuilt via the ReplayModule has never seen Server_ActivateDecal - its
	  * runtime fields (bDecalIsVisible, CurrentDecalRadius) are therefore at class default
	  * and the RVT writer stays silent. Without this entry point playback shows no creep at all,
	  * although material and target texture are set correctly on the rebuilt decal.
	  */
	UFUNCTION(BlueprintCallable, Category = "Area Decal")
	void ApplyReplayState(float NewRadius);

	/** Current radius - needed by the ReplayModule, which records it frame by frame. */
	float GetCurrentDecalRadius() const { return CurrentDecalRadius; }

	// --- Fog of war (RVT mode, e.g. the Xeno creep) ---------------------------------------------------

	/**
	 * Other teams see the area only where their fog of war has revealed it at least once - like a building it
	 * stays visible after that, piece by piece; it is forgotten when the area goes away completely (radius 0 /
	 * deactivated). Growth into the fog stays hidden until seen. Per machine, each client with its own fog.
	 * Needs the writer material's FogMask parameters (FogMask, FogMaskOrigin, FogMaskSize, FogMaskStrength).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT|FogOfWar")
	bool bRevealToEnemiesByFog = true;

	/** Seconds between two fog checks of an enemy area. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT|FogOfWar", meta = (ClampMin = "0.05"))
	float FogRevealInterval = 0.4f;

	/** Size of a remembered revealed cell (uu) - also the texel size of the mask. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RVT|FogOfWar", meta = (ClampMin = "25"))
	float FogRevealCellSize = 100.f;

	/** The writer is masked for the local viewer (enemy area under fog of war). */
	bool IsFogMasked() const { return bFogMasked; }

	/** Number of remembered revealed cells (tests). */
	UFUNCTION(BlueprintPure, Category = "RVT|FogOfWar")
	int32 GetFogRevealedCellCount() const { return FogRevealedCells.Num(); }

protected:
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Cells (FogRevealCellSize, world grid) of the area the local team has seen. */
	TSet<FIntPoint> FogRevealedCells;

	bool bFogMasked = false;

	FTimerHandle FogRevealTimer;

	TWeakObjectPtr<AFogActor> CachedFogActor;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> FogMaskTexture;

	/** Where the mask texture was centred and how wide it is (world). */
	FVector2D FogMaskOrigin = FVector2D::ZeroVector;
	float FogMaskSize = 0.f;
	int32 FogMaskTexels = 0;

	/** Team of the owning unit / effect area; INDEX_NONE = unknown (never masked). */
	int32 GetOwnerTeamId() const;

	AFogActor* GetMaskingFog();

	FIntPoint FogCell(const FVector2D& P) const;

	/** Timer: remembers newly seen cells inside the area and updates the mask. */
	void UpdateFogReveal();

	/** Writes the revealed cells into the mask texture around the writer. */
	void RebuildFogMaskTexture();

	/** Sets the FogMask parameters on the writer material (strength 0 = unmasked). */
	void ApplyFogMaskParameters();

	/** Remembers whether the writer was even active before a SetVirtualTextureWritingEnabled(false). */
	bool bVirtualTextureWritingWasEnabled = false;

	float ScaleStartRadius = 0.f;
	float ScaleTargetRadius = 0.f;
	float ScaleDuration = 0.f;
	bool bIsScaling = false;
	bool bScaleOwnerIsBeacon = false; // if true, push current radius to owning Building's beacon range each step

	// Mass-based scaling elapsed accumulator
	float MassElapsedTime = 0.f;

	// Helper to propagate radius to Mass fragment when available (server-only)
	void UpdateMassEffectRadius(float NewRadius);
};
