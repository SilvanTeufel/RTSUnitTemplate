// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GASUnit.h"
//#include "LevelUnit.h"
#include "MassEntityTypes.h"
#include "MassUnitBase.h"
#include "GameFramework/Character.h"
#include "Core/UnitData.h"
#include "Actors/DijkstraCenter.h"
#include "Core/DijkstraMatrix.h"
#include "Actors/Projectile.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/EngineTypes.h"
#include "Mass/UnitMassTag.h"
#include "PerformanceUnit.generated.h"

class UNiagaraComponent;
class UNiagaraSystem;
class UAudioComponent;
class UMaterialInterface;
struct FTimerHandle;
class UUnitBaseHealthBar;
class UUnitTimerWidget;

/** One entry of APerformanceUnit::LayeredDeadVFX: an explosion and its size relative to ScaleDeadVFX. */
USTRUCT(BlueprintType)
struct FLayeredDeathVFX
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TObjectPtr<UNiagaraSystem> System = nullptr;

	/** Multiplies ScaleDeadVFX - evens out the native sizes of different effects so each fits the unit. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Scale = 1.f;

	/**
	 * For systems that simulate in world space and therefore ignore the component scale (e.g. the PyroVFX explosions):
	 * the size is also applied to their user parameters scale / Scale / Velocity. Leave off for systems whose size
	 * already follows the component scale (it would shrink them twice).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bScaleUserParameters = false;
};

USTRUCT(BlueprintType)
struct FActiveNiagaraEffect
{
	GENERATED_BODY()

	UPROPERTY()
	TWeakObjectPtr<UNiagaraComponent> Component;

	UPROPERTY()
	int32 Id;

	FActiveNiagaraEffect() : Component(nullptr), Id(-1) {}
	FActiveNiagaraEffect(UNiagaraComponent* InComponent, int32 InId) : Component(InComponent), Id(InId) {}
};

UCLASS()
class RTSUNITTEMPLATE_API APerformanceUnit : public AMassUnitBase, public IMassVisibilityInterface
{
	GENERATED_BODY()

public:
	APerformanceUnit(const FObjectInitializer& ObjectInitializer);
	
	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UNiagaraSystem* MeleeImpactVFX;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MeeleImpactVFXDelay = 0.f;
	
	/** LEGACY - use Death VFX (LayeredDeadVFX). Only played while Death VFX is empty, then together with DeadVFXArray as
	 *  one pool, at scale 1. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "RTSUnitTemplate|Legacy")
	UNiagaraSystem* DeadVFX;

	/** LEGACY - use Death VFX (LayeredDeadVFX). Only played while Death VFX is empty. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "RTSUnitTemplate|Legacy")
	TArray<UNiagaraSystem*> DeadVFXArray;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector ScaleDeadVFX = FVector(1.f, 1.f,1.f);

	/**
	 * The death explosion: ONE entry is picked at random per death and played at ScaleDeadVFX x Entry.Scale after
	 * DelayDeadVFX, at the place the unit died (also when the unit is gone by then). DeadSound plays separately.
	 * Capped by UDeathVFXBudgetSubsystem (rts.DeathVFX.LayerBudget per rts.DeathVFX.LayerWindow) so mass deaths do not
	 * flood the screen. Empty = the legacy DeadVFX / DeadVFXArray are used. Cosmetic and local per machine (each picks
	 * its own); not replicated - it is class data.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (DisplayName = "Death VFX"))
	TArray<FLayeredDeathVFX> LayeredDeadVFX;

	/**
	 * Ground shock wave on death, drawn by a material instead of a particle system: a big deferred decal at the unit
	 * whose material draws a ring running outwards from Center and fading out (parameters Center, StartTime,
	 * Duration, MaxRadius - see M_DeathShockwave_AH). Empty = none. Cosmetic and local; only where the local player can
	 * see the death (fog of war), at most rts.DeathShockwave.Max at once.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave")
	TObjectPtr<UMaterialInterface> DeathShockwaveMaterial = nullptr;

	/** Radius (uu) the ring runs out to. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "100.0"))
	float DeathShockwaveRadius = 6000.f;

	/** Seconds until the ring has run out. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "0.1"))
	float DeathShockwaveDuration = 2.2f;

	/**
	 * Seconds after death at which the shock wave starts. < 0 = the moment the unit disappears (HideActorTime of its
	 * Mass binding; DelayDeadVFX if it has none), so the wave rolls out of the spot the building just vanished from.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave")
	float DeathShockwaveDelay = -1.f;

	/**
	 * The core of the blast that belongs to the shock wave (e.g. NS_DeathBlast_AH: flash, fire ball, sparks, debris -
	 * without a wave of its own, the material wave is that). Starts DeathBlastLeadTime before the shock wave, so the
	 * wave rolls out of it as it ends, and is drawn on top of the other death effects. Empty = none.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave")
	TObjectPtr<UNiagaraSystem> DeathBlastVFX = nullptr;

	/**
	 * Size of DeathBlastVFX = DeathBlastScale x (largest axis of ScaleDeadVFX) ^ DeathBlastSizeExponent, uniform.
	 * An exponent above 1 lets the blast grow faster than the unit, so large buildings get a far bigger blast than tanks.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "0.0"))
	float DeathBlastScale = 1.f;

	/** See DeathBlastScale. 1 = the blast grows like ScaleDeadVFX. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float DeathBlastSizeExponent = 1.6f;

	/** Seconds the blast starts before the shock wave (never before the death itself). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "0.0"))
	float DeathBlastLeadTime = 0.6f;

	/** Projection depth of the decal (uu, up and down from the unit) - enough for slopes and plateaus. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|DeathShockwave", meta = (ClampMin = "10.0"))
	float DeathShockwaveDepth = 2500.f;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector ScaleImpactVFX = FVector(1.f, 1.f,1.f);

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FRotator RotateImpactVFX = FRotator::ZeroRotator;
	
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* MeleeImpactSound;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MeleeImpactSoundDelay = 0.f;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* DeadSound;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ScaleImpactSound = 1.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ScaleDeadSound = 1.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float DelayDeadVFX = 0.f;

	/**
	 * Death effects (DeadVFX pool and LayeredDeadVFX) are deactivated this many seconds after they spawn: no new
	 * particles, the ones alive finish. A looping system in a death pool otherwise keeps exploding forever - the
	 * spawned component is not attached to the unit, so the unit's own destruction does not end it. 0 = no cap.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0"))
	float DeathVFXMaxDuration = 6.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float DelayDeadSound = 0.f;

	/**
	 * Pass the moment of death to the main mesh's material, on every machine: per-instance custom data 21 = world
	 * time of death (0 = alive). The material animates from that by itself (Material_Master_B / M_XenoCocoon_AH:
	 * swells up until the explosion). Match the material's DeathSwellDuration with DelayDeadVFX / DelayDeadSound
	 * and HideActorTime of the Mass binding. Needs a pooled visual (22 custom data floats).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bDeathTimeToMaterial = false;
	
	virtual void BeginPlay() override;

	virtual void Destroyed() override;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector FogManagerMultiplier = FVector(0.01, 0.01, 200);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector FogManagerPositionOffset = FVector(0, 0, 50.f);
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool StopVisibilityTick = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsInitialized = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsOnViewport = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsMyTeam = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool EnemyStartVisibility = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsVisibleEnemy = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIsInvisible = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float FogDeadVisibilityTime = 10.0f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool EnableFog = true;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int FogManagerOverlaps = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int DetectorOverlaps = 0;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float VisibilityOffset = 150.f;

	/**
	 * Fog state of THIS moment, set by UUnitVisibilityProcessor. Unlike IsVisibleEnemy it has no
	 * memory: a building that was seen once stays drawn (IsVisibleEnemy), but its sounds and effects
	 * must only fire while it is really revealed.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool IsRevealedByFogNow = false;

	/**
	 * Multiplies the SpawnVFX scale of every projectile this unit fires (muzzle flash). Lets two units
	 * share one projectile class and still flash at their own size - set by the WeaponModule from
	 * FWeaponData::SpawnVFXScale on every weapon switch. Local only, both sides set it themselves.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float SpawnVFXScaleMultiplier = 1.f;

	/** World distance around the view inside which FireEffects / PlayFogAwareSound still play. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float EffectViewportMargin = 1000.f;

	/** True when the local player may see/hear an effect of this unit at Location (fog + view + margin). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool CanLocalPlayerPerceiveEffect(const FVector& Location) const;

	/** PlaySoundAtLocation that respects fog of war and the view (+ EffectViewportMargin). Local only. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void PlayFogAwareSound(USoundBase* Sound, FVector Location, float VolumeMultiplier = 1.f, float PitchMultiplier = 1.f);

	void UpdateWidgetPositions(const FVector& Location);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	virtual void SetCharacterVisibility(bool desiredVisibility);

	/**
	 * Hides the body IMMEDIATELY, also for Mass units.
	 *
	 * AActor::SetHidden is not enough for that: the visible body of a Mass unit is an
	 * instance in a pooled ISM of the UUnitVisualManager, not an actor mesh. A hidden
	 * actor mesh changes nothing about the ISM instance - the unit stays where it was.
	 *
	 * Meant for the moment when something should disappear before the usual
	 * visibility computation (fog, view) runs next.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HideMassVisualNow();

	/**
	 * Toggles the blob shadow of MaterialDrivenShadows with the unit's visibility.
	 *
	 * The shadow component is a SceneComponent, not a PrimitiveComponent - so SetActorHiddenInGame
	 * does not reach it; it is drawn by the plugin's subsystem. Without this call
	 * the shadow stayed after a dead unit had been hidden via HideActorTime.
	 *
	 * Deliberately via reflection instead of a direct call: MaterialDrivenShadows exists only in the
	 * game project, not in Lux and not in RTSUnitExample. A module dependency here would
	 * stop the other two projects from building. If the plugin is missing, simply nothing happens.
	 */
	void SetBlobShadowActive(bool bIsActive);

	// --------------------------------------------------------------------------------------------
	// Reports the visibility of this unit in the fog of war to Blueprints.
	//
	// Meant for attachments that should follow the unit but do not hang on its components
	// - in the AstraHelix project e.g. the blob shadow from MaterialDrivenShadows.
	// Component visibility is NOT suitable for this: Mass units are drawn as pooled ISM,
	// their actor components stay permanently invisible.
	//
	// The value is deliberately the INHERENT one (fog of war), not the local one with the
	// viewport part: otherwise the attachment flickers as soon as the unit briefly slips out of
	// the image. And it is determined on EVERY machine individually - server and client have
	// different views, each should see its own attachments.
	// --------------------------------------------------------------------------------------------
	UFUNCTION(BlueprintImplementableEvent, Category = "RTSUnitTemplate|Sichtbarkeit")
	void OnFogVisibilityChanged(bool bVisible);


	
	/** Synchronizes visibility of any attached assets (e.g. WorkResource mesh) with the unit's local visibility state. */
	virtual void SyncAttachedAssetsVisibility() {}

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void VisibilityTickFog();

	/**
	 * Unreliable since 20.09.2026.
	 *
	 * A lost damage number is inconsequential - a clogged reliable channel is not.
	 * In a fight with hundreds of hits per second a guaranteed-delivery packet went over the
	 * line per hit here.
	 */
	UFUNCTION(NetMulticast, Unreliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnDamageIndicator(const float Damage, FLinearColor HighColor, FLinearColor LowColor, float ColorOffset);
	
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ShowWorkAreaIfNoFog(AWorkArea* WorkArea);

	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ShowAbilityIndicator(AAbilityIndicator* AbilityIndicator);

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AbilityIndicatorVisibility = false;
	
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void HideAbilityIndicator(AAbilityIndicator* AbilityIndicator);
	
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void FireEffects(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, float EffectDelay = 0.f, float SoundDelay = 0.f, int32 ID = -1);

	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void FireEffectsAtLocation(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, const FVector Location, float KillDelay, FRotator Rotation = FRotator(0.0f, 0.0f, 0.0f), float EffectDelay = 0.f, float SoundDelay = 0.f, int32 ID = -1);

	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void StopAllEffects(bool bFadeAudio = true, float FadeTime = 0.15f);

	/**
	 * A ring on the ground that marks the reach of an area ability: a decal of Material (deferred decal with a
	 * vector parameter "Color"), Radius wide, fading out over the last part of Lifetime. Everyone who can see
	 * Location (fog, viewport) gets it.
	 */
	UFUNCTION(NetMulticast, Unreliable, BlueprintCallable, Category = RTSUnitTemplate)
	void MulticastShowRangeRing(UMaterialInterface* Material, FVector Location, float Radius, float Lifetime, FLinearColor Color);

	/** Material ground shock wave at Location (RTSGroundShockwave::Spawn) for everyone who can see the spot - projectile impacts. */
	UFUNCTION(NetMulticast, Unreliable, Category = RTSUnitTemplate)
	void MulticastGroundShockwave(UMaterialInterface* Material, FVector Location, float Radius, float Duration, float Strength, float RingWidth, float Depth);

	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void StopNiagaraByID(int32 ID, float FadeTime = 0.15f);
		
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CheckHealthBarVisibility();

	// Helpers to handle specific healthbar modes (no Blueprint exposure)
	void HandleStandardHealthBarVisibility();
	void HandleSquadHealthBarVisibility();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CheckTimerVisibility();
		
	virtual ENetMode GetUnitNetMode() const;
	
	UPROPERTY()
	uint8 NetModeOverride = 255;

	private:
		
		UPROPERTY(Transient)
		TArray<FActiveNiagaraEffect> ActiveNiagara;
		
		UPROPERTY(Transient)
		TArray<TWeakObjectPtr<UAudioComponent>> ActiveAudio;
		
	UPROPERTY(Transient)
		TArray<FTimerHandle> PendingEffectTimers;

		void StopNiagaraComponent(class UNiagaraComponent* NC, float FadeTime);
		void StopAudioComponent(class UAudioComponent* AC, bool bFade, float FadeTime);

protected:
	/** FireEffects body. VFXMaxDuration > 0 deactivates the spawned system after that many seconds (see DeathVFXMaxDuration). */
	void FireEffectsInternal(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, float EffectDelay, float SoundDelay, int32 ID, float VFXMaxDuration);

	/** Deactivates NiagaraComp after Seconds on a world timer bound to the component, so it outlives this unit. */
	static void CapNiagaraDuration(class UNiagaraComponent* NiagaraComp, float Seconds);

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<AProjectile> ProjectileBaseClass;
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	AProjectile* Projectile;
	
	UPROPERTY(VisibleAnywhere, Category = RTSUnitTemplate)
	APlayerController* OwningPlayerController;
	
	
	// IMassVisibilityInterface
	virtual void SetActorVisibility(bool bVisible) override { SetCharacterVisibility(bVisible); }
	virtual void SetEnemyVisibility(AActor* DetectingActor, bool bVisible) override;
	virtual bool ComputeLocalVisibility() const override;
	virtual bool ComputeInherentVisibility() const override;

	/**
	 * Is the unit hidden for GAMEPLAY reasons - independent of the fog of war?
	 *
	 * For replay recording. ComputeInherentVisibility is NOT suitable for this: it includes
	 * the fog (`!EnableFog || IsVisibleEnemy || IsMyTeam`), and a replay that records the
	 * fog would make half the enemy army disappear.
	 *
	 * Captures exactly the reasons that also hide the COMPLETE unit including Niagara
	 * in the game:
	 * - `!IsInitialized`: loading into a transporter resets it
	 *   *   (ATransportUnit::SetCollisionAndVisibility)
	 * - `IsHidden()`: someone explicitly hid the actor
	 * - cloaking towards the foreign team
	 */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsHiddenForReplay() const;
	// End IMassVisibilityInterface
	
};
