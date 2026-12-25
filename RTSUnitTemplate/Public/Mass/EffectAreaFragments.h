// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 8/10 of UnitMassTag.h (split 22.12.2026, content unchanged): effect area tags/fragments, fragment traits, IsFullyValidTarget.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/ProjectileFragments.h"
#include "EffectAreaFragments.generated.h"

USTRUCT()
struct FMassEffectAreaActiveTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaVisualFragment : public FMassFragment
{
	GENERATED_BODY()
	int32 InstanceIndex = INDEX_NONE;
	TWeakObjectPtr<UInstancedStaticMeshComponent> ISMComponent;
	FTransform VisualRelativeTransform = FTransform::Identity;
	FTransform BaseRelativeTransform = FTransform::Identity;
	FQuat LastAppliedRotationOffset = FQuat::Identity;
	TWeakObjectPtr<UNiagaraComponent> Niagara_A;
	FTransform Niagara_A_RelativeTransform = FTransform::Identity;
	FTransform Niagara_A_BaseRelativeTransform = FTransform::Identity;
	float BaseMeshRadius = 100.f;
};

USTRUCT()
struct FEffectAreaImpactFragment : public FMassFragment
{
	GENERATED_BODY()
	// Scaling properties
	float StartRadius = 0.f;
	float EndRadius = 0.f;
	float TimeToEndRadius = 0.f;
	float CurrentRadius = 0.f;
	float ElapsedTime = 0.f;
	bool bScaleMesh = true;

	/** Diagnostics: the size report has already been issued for this area. */
	UPROPERTY()
	bool bSizeReported = false;
	bool bIsRadiusScaling = true;
	float BaseRadius = 100.f;

	// Max |deltaZ| between area and unit for an impact to count. The radius test is horizontal (2D), so
	// this is what keeps flying units out: a ground unit sits at LastGroundLocation + CapsuleHeight (88)
	// while an area sits at + its own CapsuleHeight (50), i.e. deltaZ ~38 even when standing on it; a flyer
	// sits at + FlyHeight (500), i.e. deltaZ ~450. Copied from AEffectArea::ImpactVerticalTolerance.
	float VerticalTolerance = 150.f;

	float MaxLifeTime = 0.f;        // 0.f = infinite
	bool bPulsate = false;          // Toggles between Start/EndRadius
	bool bDestroyOnImpact = false;  // Destroy on first hit
	bool bScaleOnImpact = false;    // Scale to EndRadius before destroying
    
	// Status for processor
	bool bIsScalingAfterImpact = false;
	float ImpactScalingElapsedTime = 0.f;
	float RadiusAtImpactStart = 0.f;      // lerp from this to EndRadius
	bool bImpactScaleTriggered = false;   // guard to trigger only once per area
	bool bImpactVFXTriggered = false; // Replication helpers for clients
	bool bSpawnEffectsTriggered = false;
	float StartScaleTime = 0.f;
	FQuat VisualRotationOffset = FQuat::Identity;
        
	// Destruction pipeline (hide -> destroy)
	bool  bPendingDestruction = false;      // set when destruction begins
	bool  bClientDestructionStarted = false; // Trigger for OnEffectAreaDestructionStarted on client
	float PostImpactTimer = 0.f;        // accumulates once pending
	float HideActorTime = 0.f;   // copied from actor
	float DespawnTime = 0.5f;  // copied from actor
	float EarlySpawnTime = 1.0f; // copied from actor
	// Random spawn offset (radius range in cm) copied from actor
	float SpawnRandomOffsetMin = 0.f;
	float SpawnRandomOffsetMax = 0.f;

	bool bHasHiddenVisual = false;          // ensure hide-once
	bool bHasSpawnedOnDestruction = false;  // ensure spawn-once

	// Only for the [BrutSpawn] diagnostics: makes sure the line comes once per area.
	bool bBroodDiagnosticReported = false;

	// Impact properties (cached to avoid frequent Actor access)
	int32 TeamId = 0;
	bool IsHealing = false;
	float BaseDamage = 0.f;
	
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectOne;
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectTwo;
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectThree;

	// Hit tracking (to prevent re-triggering on the same unit)
	static constexpr int32 MaxHitCount = 32;
	FMassEntityHandle HitEntities[MaxHitCount];
	int32 HitCount = 0;

	bool bIsInitializedOnClient = false; // New: prevents syncing static data multiple times
};

USTRUCT()
struct FMassEffectAreaImpactTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassEffectAreaDuplicateTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassEffectAreaLoadingTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaDuplicateFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationRadius = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationTimer = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float RandomAngleRange = 360.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	TSubclassOf<class AEffectArea> EffectAreaClass = nullptr;

	UPROPERTY(Transient)
	TWeakObjectPtr<class AEffectArea> SpawnedChild = nullptr;

	UPROPERTY(Transient)
	float ChildMassWaitTimer = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 TeamId = 0;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	FVector LastDirection = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 MaxDuplicationCount = 0;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 DuplicationId = 0;

	UPROPERTY(Transient)
	FVector PendingSpawnLocation = FVector::ZeroVector;
};

template<>
struct TMassFragmentTraits<FEffectAreaImpactFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};

template<>
struct TMassFragmentTraits<FEffectAreaDuplicateFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};

inline bool IsFullyValidTarget(FMassEntityManager& EM, FMassEntityHandle H)
{
	return H.IsSet()
		&& EM.IsEntityValid(H)
		&& DoesEntityHaveFragment<FTransformFragment>(EM,H)
		&& DoesEntityHaveFragment<FMassCombatStatsFragment>(EM,H)
		&& DoesEntityHaveFragment<FMassAgentCharacteristicsFragment>(EM,H);
}
