// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AUnitBase: health, death effects, shield impact, attribute changes (split from UnitBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/UnitBase.h"
#include "Core/RTSLog.h"
#include "System/DeathVFXBudgetSubsystem.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Components/DecalComponent.h"
#include "Core/RTSGroundShockwave.h"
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


void AUnitBase::ApplySpawnHealthFraction(float HealthFraction, float ShieldFraction)
{
	if (!Attributes)
	{
		return;
	}
	if (HealthFraction >= 0.f)
	{
		// At least 1: the construction site was alive when it finished.
		SetHealth_Implementation(FMath::Max(1.f, Attributes->GetMaxHealth() * FMath::Min(HealthFraction, 1.f)));
	}
	if (ShieldFraction >= 0.f)
	{
		SetShield_Implementation(Attributes->GetMaxShield() * FMath::Min(ShieldFraction, 1.f));
	}
	// Not linked to Mass yet: its setup resets the attributes, so apply it once more there.
	const bool bLinked = MassActorBindingComponent && MassActorBindingComponent->GetMassEntityHandle().IsValid();
	PendingSpawnHealthFraction = bLinked ? -1.f : HealthFraction;
	PendingSpawnShieldFraction = bLinked ? -1.f : ShieldFraction;
}

void AUnitBase::RunAfterAttributeInit(TFunction<void()> Fn)
{
	const bool bLinked = MassActorBindingComponent && MassActorBindingComponent->GetMassEntityHandle().IsValid();
	if (bLinked)
	{
		Fn();
	}
	else
	{
		PendingAfterAttributeInit.Add(MoveTemp(Fn));
	}
}

void AUnitBase::SetHealth_Implementation(float NewHealth)
{
	float OldHealth = Attributes->GetHealth();

	// Invulnerability is NO longer checked here. The guard that used to be here
	// was ineffective: all combat damage runs through
	// UAttributeSetBase::PostGameplayEffectExecute and writes the attribute value directly, without
	// ever calling SetHealth. The guard now sits there - see AUnitBase::bIsInvulnerable.

	// Since 20.09.2026 the threshold detection lives in UAttributeSetBase::SetAttributeHealth.
	//
	// Here it sat on a side path: SetHealth is only called by repair, while
	// regeneration and combat damage write the attribute value directly. Measured: the same
	// WallTower crossed the 50 % downward nineteen times and not once upward.
	// The call below runs through SetAttributeHealth and therefore reports by itself.

	Attributes->SetAttributeHealth(NewHealth);
	UpdateEntityHealth(NewHealth, Attributes->GetShield());
	if(NewHealth <= 0.f)
	{
		SetWalkSpeed(0);
		GetMesh()->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		SetActorEnableCollision(false);
		SetDeselected();
		CanBeSelected = false;
		SetUnitState(UnitData::Dead);

		// A dead unit no longer occupies supply. Without this the used amount only ever grew, so the
		// side that takes casualties slowly locked itself out of training anything at all.
		ReleaseUnitSupply();

		if (ABuildingBase* Building = Cast<ABuildingBase>(this))
		{
			// Hand the supply capacity back here rather than in Destroyed(): a killed building is only
			// switched to Dead, the actor lives on as a ruin, so Destroyed() never runs and the team
			// kept the supply of buildings it had already lost.
			Building->ReleaseSupplyCapacity();

			if (Building->HasWaypoint && Building->NextWaypoint)
			{
				AWaypoint* WP = Building->NextWaypoint;
				Building->SetWaypoint(nullptr);
				if (HasAuthority() && WP->GetAssignedUnitCount() <= 0)
				{
					WP->Destroy(true, true);
				}
			}
		}

		// Server-authoritative: immediately remove this unit from the replicated registry to avoid stale ghosts
		if (HasAuthority())
		{
			if (UWorld* W = GetWorld())
			{
				if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*W))
				{
					bool bRemoved = false;
					if (UnitIndex != INDEX_NONE)
					{
						bRemoved |= Reg->Registry.RemoveByUnitIndex(UnitIndex);
					}
					bRemoved |= Reg->Registry.RemoveByOwner(GetFName());
					if (bRemoved)
					{
						Reg->Registry.MarkArrayDirty();
						Reg->ForceNetUpdate();
					}
				}
			}
		}

		DeadEffectsAndEvents();
		UnitControlTimer = 0.f;
	}
}

void AUnitBase::DeadMultiCast_Implementation()
{
	SetUnitState(UnitData::Dead);
	SwitchEntityTagByState(UnitData::Dead, UnitData::Dead);

	// A death that is only bookkeeping (the Xeno worker becoming its building) must not play the
	// explosion - the unit is hidden at that point, so the effect appears out of nowhere.
	if (bSuppressDeathEffects)
	{
		return;
	}

	if (bDeathTimeToMaterial && GetNetMode() != NM_DedicatedServer)
	{
		WriteDeathTimeToMaterial();
	}

	// The sound alone through the usual path; the explosion below.
	FireEffectsInternal(nullptr, DeadSound, ScaleDeadVFX, ScaleDeadSound, DelayDeadVFX, DelayDeadSound, -1, DeathVFXMaxDuration);

	SpawnDeathShockwave();
	SpawnDeathExplosion();

	// Damage and push of the explosion on the units around it (server only, URTSDeathBlastSubsystem).
	URTSDeathBlastSubsystem::QueueFromDeath(*this);
}

namespace DeathEffectPlacement
{
	/**
	 * Where a delayed death effect goes off: where the dead unit is NOW, not where it died. A flying unit sinks after
	 * its death (The Sovereign drops ~550 uu in half a second), so the death location leaves the explosion hanging in
	 * the air above the wreck. Falls back to the death location once the unit is gone or reused (no longer dead) or
	 * has no Mass entity any more (its actor location would be stale).
	 */
	static FVector Current(const TWeakObjectPtr<AUnitBase>& WeakUnit, const FVector& DeathLocation)
	{
		AUnitBase* Unit = WeakUnit.Get();
		if (!Unit || Unit->GetUnitState() != UnitData::Dead)
		{
			return DeathLocation;
		}
		const FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle Entity;
		if (!Unit->GetMassEntityData(EntityManager, Entity))
		{
			return DeathLocation;
		}
		const FVector Now = Unit->GetMassActorLocation();
		// Guard against a unit that was moved far away (teleported, pooled under a new identity).
		return FVector::DistSquared(Now, DeathLocation) < FMath::Square(3000.f) ? Now : DeathLocation;
	}

	/**
	 * How far below its centre a dead BUILDING's explosion starts. The centre of a building lies high (the main base
	 * ~900 uu above the ground) and the explosion sprites grow upwards from their spawn point: started at the centre,
	 * the fireball sat above the roof and the smoke rose away from it (14.12.2026). Started near the foot (80 % of
	 * the half height of its box/capsule down), the fire covers the building. Units keep their centre.
	 */
	static float BuildingDrop(const AUnitBase& Unit)
	{
		if (!Unit.bIsBuilding)
		{
			return 0.f;
		}
		const FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle Entity;
		if (!Unit.GetMassEntityData(EntityManager, Entity) || !EntityManager || !EntityManager->IsEntityValid(Entity))
		{
			return 0.f;
		}
		const FMassAgentCharacteristicsFragment* Char = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
		if (!Char)
		{
			return 0.f;
		}
		const bool bBox = Char->bUseBoxComponent && Char->BoxExtent.X > 0.f && Char->BoxExtent.Y > 0.f && Char->BoxExtent.Z > 0.f;
		const float HalfHeight = bBox ? Char->BoxExtent.Z : FMath::Max(0.f, Char->CapsuleHeight);
		return 0.8f * HalfHeight;
	}
}

static TAutoConsoleVariable<float> CVarRTS_DeathVFXVariation(
	TEXT("rts.DeathVFX.Variation"),
	1.f,
	TEXT("Randomises every death explosion so no two look the same: 0 = off, 1 = default (yaw 0-360, size +-15%, spread, speed and smoke tint)."),
	ECVF_Default);

void AUnitBase::SpawnDeathExplosion()
{
	UWorld* World = GetWorld();
	if (!World || GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	// ONE death explosion, picked at random from LayeredDeadVFX ("Death VFX"). The legacy DeadVFX / DeadVFXArray only
	// count while that list is empty (units not converted yet), at scale 1 - so no unit plays two explosion systems.
	TArray<FLayeredDeathVFX, TInlineAllocator<12>> Pool;
	for (const FLayeredDeathVFX& Entry : LayeredDeadVFX)
	{
		if (Entry.System)
		{
			Pool.Add(Entry);
		}
	}
	if (Pool.Num() == 0)
	{
		for (UNiagaraSystem* VFX : DeadVFXArray)
		{
			if (VFX)
			{
				FLayeredDeathVFX& Entry = Pool.AddDefaulted_GetRef();
				Entry.System = VFX;
			}
		}
		if (DeadVFX && !DeadVFXArray.Contains(DeadVFX))
		{
			FLayeredDeathVFX& Entry = Pool.AddDefaulted_GetRef();
			Entry.System = DeadVFX;
		}
	}
	const FVector Location = GetMassActorLocation();
	if (Pool.Num() == 0 || !CanLocalPlayerPerceiveEffect(Location))
	{
		return;
	}
	// Mass deaths (a nuke): only so many explosions per window, the rest keep their sound and shock wave.
	UDeathVFXBudgetSubsystem* Budget = World->GetSubsystem<UDeathVFXBudgetSubsystem>();
	if (Budget && !Budget->TryConsume())
	{
		return;
	}
	const FLayeredDeathVFX& Chosen = Pool[FMath::RandRange(0, Pool.Num() - 1)];
	const FVector Drop(0.f, 0.f, DeathEffectPlacement::BuildingDrop(*this));
	TWeakObjectPtr<UWorld> WeakWorld = World;
	TWeakObjectPtr<UNiagaraSystem> System = Chosen.System.Get();
	// Variation: a random turn and size per explosion (the size still follows the unit: ScaleDeadVFX x entry scale).
	const float Variation = FMath::Clamp(CVarRTS_DeathVFXVariation.GetValueOnGameThread(), 0.f, 2.f);
	const FRotator Rotation = Variation > 0.f ? FRotator(0.f, FMath::FRandRange(0.f, 360.f), 0.f) : GetMassActorRotation();
	const FVector Scale = ScaleDeadVFX * Chosen.Scale * (1.f + FMath::FRandRange(-0.15f, 0.15f) * Variation);
	const bool bScaleUserParameters = Chosen.bScaleUserParameters;
	const float MaxDuration = DeathVFXMaxDuration;
	// The unit may already be gone (despawned, pooled) when the explosion is due - that used to drop the explosion of
	// exactly those buildings - so the death location is kept as a fallback (DeathEffectPlacement::Current).
	TWeakObjectPtr<AUnitBase> WeakUnit = this;
	auto Spawn = [WeakWorld, WeakUnit, System, Location, Rotation, Scale, MaxDuration, bScaleUserParameters, Variation, Drop]()
	{
		UWorld* W = WeakWorld.Get();
		UNiagaraSystem* S = System.Get();
		if (!W || !S)
		{
			return;
		}
		const FVector Where = DeathEffectPlacement::Current(WeakUnit, Location) - Drop;
		// Spawned inactive: the size goes in before the first burst.
		if (UNiagaraComponent* Comp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(W, S, Where, Rotation, Scale, true, false))
		{
			// Explosions that simulate in world space ignore the component scale (the Pyro ones do); they have their
			// own size and speed knobs. Only for entries that ask for it (FLayeredDeathVFX::bScaleUserParameters).
			const float Factor = Scale.GetMax();
			if (bScaleUserParameters && !FMath::IsNearlyEqual(Factor, 1.f))
			{
				const FNiagaraUserRedirectionParameterStore& Defaults = S->GetExposedParameters();
				static const FName Knobs[] = { TEXT("scale"), TEXT("Scale"), TEXT("Velocity"), TEXT("velocity") };
				for (const FName& Knob : Knobs)
				{
					const FNiagaraVariable Var(FNiagaraTypeDefinition::GetFloatDef(), FName(*(TEXT("User.") + Knob.ToString())));
					if (Defaults.FindParameterOffset(Var))
					{
						Comp->SetVariableFloat(Knob, Defaults.GetParameterValue<float>(Var) * Factor);
					}
				}
			}
			// Variation of the explosion's own knobs, where the system has them (the Pyro ones: User.variance = spread,
			// User.Velocity = speed, User.Color = tint of the smoke). Multiplied onto what is already set.
			if (Variation > 0.f)
			{
				const FNiagaraUserRedirectionParameterStore& Defaults = S->GetExposedParameters();
				auto Jitter = [&](const TCHAR* Knob, float Range)
				{
					const FNiagaraVariable Var(FNiagaraTypeDefinition::GetFloatDef(), FName(*(FString(TEXT("User.")) + Knob)));
					if (Defaults.FindParameterOffset(Var))
					{
						const float Current = Comp->GetOverrideParameters().GetParameterValueOrDefault<float>(Var, Defaults.GetParameterValue<float>(Var));
						Comp->SetVariableFloat(FName(Knob), Current * (1.f + FMath::FRandRange(-Range, Range) * Variation));
					}
				};
				Jitter(TEXT("variance"), 0.25f);
				Jitter(TEXT("Velocity"), 0.15f);
				Jitter(TEXT("velocity"), 0.15f);
				const FNiagaraVariable ColorVar(FNiagaraTypeDefinition::GetColorDef(), TEXT("User.Color"));
				if (Defaults.FindParameterOffset(ColorVar))
				{
					// Warm to neutral smoke, a little lighter or darker.
					const float Light = 1.f + FMath::FRandRange(-0.2f, 0.15f) * Variation;
					const float Warm = FMath::FRandRange(0.f, 0.15f) * Variation;
					Comp->SetVariableLinearColor(TEXT("Color"), FLinearColor(Light, Light * (1.f - Warm * 0.5f), Light * (1.f - Warm), 1.f));
				}
			}
			ALevelVFXSettingsActor::ApplyToNiagaraComponent(Comp);
			Comp->Activate(true);
			APerformanceUnit::CapNiagaraDuration(Comp, MaxDuration);
		}
	};
	if (DelayDeadVFX <= 0.f)
	{
		Spawn();
		return;
	}
	FTimerHandle Handle;
	World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda(Spawn), DelayDeadVFX, false);
}

// rts.DeathShockwave.Max (decals alive at once) lives in Core/RTSGroundShockwave.cpp - projectile impacts share it.

static TAutoConsoleVariable<float> CVarRTS_DeathShockwaveRadiusScale(
	TEXT("rts.DeathShockwave.RadiusScale"),
	0.75f,
	TEXT("Multiplies the reach of every death shock wave (DeathShockwaveRadius)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathShockwaveFullScale(
	TEXT("rts.DeathShockwave.FullSizeScale"),
	2.2f,
	TEXT("ScaleDeadVFX (largest axis) at which the death shock wave runs at full size; smaller units get a smaller, fainter, shorter wave."),
	ECVF_Default);

namespace DeathShockwave
{
	/** Default RingWidth of M_DeathShockwave_AH, scaled down with the unit. */
	static constexpr float FullRingWidth = 450.f;

	/**
	 * Size of the wave from the size of the unit: ScaleDeadVFX already fits the explosion to the unit, so it is the
	 * measure. 1 at rts.DeathShockwave.FullSizeScale and above (large buildings, The Sovereign), towards 0 for small units.
	 */
	static float SizeAlpha(const FVector& ScaleDeadVFX)
	{
		const float Full = FMath::Max(0.1f, CVarRTS_DeathShockwaveFullScale.GetValueOnGameThread());
		return FMath::Clamp(ScaleDeadVFX.GetMax() / Full, 0.f, 1.f);
	}

	static void Spawn(UWorld* World, UMaterialInterface* Material, const FVector& Location, float FullRadius, float FullDuration, float Depth, float UnitSize)
	{
		if (!World || !Material)
		{
			return;
		}
		// The smaller the unit, the shorter the reach, the fainter and narrower the dust and the quicker it is over.
		const float Radius = FMath::Max(100.f, FullRadius * FMath::Max(0.05f, CVarRTS_DeathShockwaveRadiusScale.GetValueOnGameThread())
			* FMath::Lerp(0.12f, 1.f, FMath::Pow(UnitSize, 1.3f)));
		const float Duration = FullDuration * FMath::Lerp(0.55f, 1.f, UnitSize);
		const float Strength = FMath::Lerp(0.3f, 1.f, UnitSize);
		const float RingWidth = FullRingWidth * FMath::Lerp(0.3f, 1.f, UnitSize);
		RTSGroundShockwave::Spawn(World, Material, Location, Radius, Duration, Depth, Strength, RingWidth);
	}
}

void AUnitBase::SpawnDeathShockwave()
{
	UWorld* World = GetWorld();
	if (!DeathShockwaveMaterial || !World || GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	const FVector Location = GetMassActorLocation();
	if (!CanLocalPlayerPerceiveEffect(Location))
	{
		return;
	}
	// The unit may be gone when the delay runs out: the death location is the fallback (DeathEffectPlacement::Current).
	TWeakObjectPtr<UWorld> WeakWorld = World;
	TWeakObjectPtr<AUnitBase> WeakUnit = this;
	TWeakObjectPtr<UMaterialInterface> Material = DeathShockwaveMaterial.Get();
	const float Radius = DeathShockwaveRadius;
	const float Duration = DeathShockwaveDuration;
	const float Depth = DeathShockwaveDepth;
	const float Size = DeathShockwave::SizeAlpha(ScaleDeadVFX);
	float Delay = DeathShockwaveDelay;
	if (Delay < 0.f)
	{
		Delay = MassActorBindingComponent ? MassActorBindingComponent->HideActorTime : DelayDeadVFX;
	}

	// The blast core: DeathBlastLeadTime before the wave, on top of the other death effects.
	if (DeathBlastVFX)
	{
		UDeathVFXBudgetSubsystem* Budget = World->GetSubsystem<UDeathVFXBudgetSubsystem>();
		if (!Budget || Budget->TryConsume())
		{
			TWeakObjectPtr<UNiagaraSystem> Blast = DeathBlastVFX.Get();
			const float UnitSize = FMath::Max(0.01f, ScaleDeadVFX.GetMax());
			const FVector BlastScale(DeathBlastScale * FMath::Pow(UnitSize, DeathBlastSizeExponent));
			const FRotator BlastRotation = GetMassActorRotation();
			const float BlastMaxDuration = DeathVFXMaxDuration;
			auto SpawnBlast = [WeakWorld, WeakUnit, Blast, Location, BlastRotation, BlastScale, BlastMaxDuration]()
			{
				UWorld* W = WeakWorld.Get();
				UNiagaraSystem* S = Blast.Get();
				if (!W || !S)
				{
					return;
				}
				const FVector Where = DeathEffectPlacement::Current(WeakUnit, Location);
				if (UNiagaraComponent* Comp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(W, S, Where, BlastRotation, BlastScale, true, false))
				{
					Comp->SetTranslucentSortPriority(10);
					ALevelVFXSettingsActor::ApplyToNiagaraComponent(Comp);
					Comp->Activate(true);
					APerformanceUnit::CapNiagaraDuration(Comp, BlastMaxDuration);
				}
			};
			const float BlastDelay = FMath::Max(0.f, Delay - DeathBlastLeadTime);
			if (BlastDelay <= 0.f)
			{
				SpawnBlast();
			}
			else
			{
				FTimerHandle BlastHandle;
				World->GetTimerManager().SetTimer(BlastHandle, FTimerDelegate::CreateLambda(SpawnBlast), BlastDelay, false);
			}
		}
	}

	if (Delay <= 0.f)
	{
		DeathShockwave::Spawn(World, Material.Get(), Location, Radius, Duration, Depth, Size);
		return;
	}
	FTimerHandle Handle;
	World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([WeakWorld, WeakUnit, Material, Location, Radius, Duration, Depth, Size]()
	{
		DeathShockwave::Spawn(WeakWorld.Get(), Material.Get(), DeathEffectPlacement::Current(WeakUnit, Location), Radius, Duration, Depth, Size);
	}), Delay, false);
}

void AUnitBase::WriteDeathTimeToMaterial()
{
	// Local world time - the material's Time. Pooled visual first; a unit drawn by its own ISM otherwise.
	const UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const float Now = World->GetTimeSeconds();
	bool bWritten = false;
	for (const FCachedPooledVisual& Visual : CachedPooledVisuals)
	{
		UInstancedStaticMeshComponent* TargetISM = Visual.TargetISM.Get();
		if (TargetISM && Visual.InstanceIndex != INDEX_NONE && TargetISM->NumCustomDataFloats > 21
			&& TargetISM->IsValidInstance(Visual.InstanceIndex))
		{
			TargetISM->SetCustomDataValue(Visual.InstanceIndex, 21, Now, true);
			bWritten = true;
		}
	}
	if (!bWritten && ISMComponent && ISMComponent->NumCustomDataFloats > 21 && ISMComponent->IsValidInstance(0))
	{
		ISMComponent->SetCustomDataValue(0, 21, Now, true);
	}
}

void AUnitBase::MulticastSuppressDeathEffects_Implementation()
{
	bSuppressDeathEffects = true;
}

void AUnitBase::KillSilently()
{
	if (!HasAuthority())
	{
		return;
	}

	// Reliable multicast first so every client has the flag before the death multicast reaches it -
	// relying on the replicated property alone would race the RPC.
	bSuppressDeathEffects = true;
	MulticastSuppressDeathEffects();

	SetHealth(0.f);
}
void AUnitBase::Multicast_SwitchToIdle_Implementation()
{
	SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
}

void AUnitBase::DeadEffectsAndEvents()
{
	if (!DeadEffectsExecuted)
	{
		if (HasAuthority())
		{
			// Combat damage kills through the attribute set (PostGameplayEffectExecute), which never calls SetHealth -
			// so the supply refund there was missed for every unit killed in a fight. Both calls run only once.
			ReleaseUnitSupply();
			if (ABuildingBase* Building = Cast<ABuildingBase>(this))
			{
				Building->ReleaseSupplyCapacity();
			}
			if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode()))
			{
				GM->CheckWinLoseCondition(this);
			}
		}

		DeadMultiCast();
		//FireEffects(DeadVFX, DeadSound, ScaleDeadVFX, ScaleDeadSound, DelayDeadVFX, DelayDeadSound);
		StoppedMoving();
		IsDead();
		DeadEffectsExecuted = true;
	}
	// If we are part of a squad, ensure the healthbar ownership migrates to another alive member
	if (SquadId > 0)
	{
		UWorld* World = GetWorld();
		if (World)
		{
			for (TActorIterator<AUnitBase> It(World); It; ++It)
			{
				AUnitBase* U = *It;
				if (!U || U == this) continue;
				if (U->TeamId == TeamId && U->SquadId == SquadId)
				{
					U->EnsureSquadHealthbarState();
				}
			}
		}
	}
}





void AUnitBase::SetShield_Implementation(float NewShield)
{
	Attributes->SetAttributeShield(NewShield);
	UpdateEntityHealth(Attributes->GetHealth(), NewShield);
}

void AUnitBase::SetMana_Implementation(float NewMana)
{
	Attributes->SetAttributeMana(NewMana);
}



void AUnitBase::OnAttributeChanged(const FOnAttributeChangeData& Data)
{
	// Classes without an attribute set still get the delegate from InitializeAttributes.
	if (!Attributes)
	{
		return;
	}

	// 1. Sync local Mass fragment immediately
	UpdateEntityHealth(Attributes->GetHealth(), Attributes->GetShield());

	// 1b. Shield-impact flash: incoming damage was absorbed by Shield (Shield went DOWN). Fires on
	// server (GE execute) AND client (OnRep_Shield -> attribute-change delegate), so the visual runs
	// on every machine that renders the unit. Optional per unit.
	if (bEnableShieldImpactEffect && ShieldImpactMaterial &&
		Data.Attribute == UAttributeSetBase::GetShieldAttribute() &&
		Data.OldValue > KINDA_SMALL_NUMBER &&
		Data.NewValue < Data.OldValue - KINDA_SMALL_NUMBER)
	{
		TriggerShieldImpact();
	}

	// 2. Immediate UI Reaction (The "Signal")
	//
	// A deliberate investment is not damage - see ALevelUnit::ActiveInvestments.
	if (Data.OldValue > 0.5f && !IsInvestmentActive())
	{
		const float Delta = Data.NewValue - Data.OldValue;
		if (Delta < -1.0f || Delta > 10.0f) // Damage or significant heal
		{
			OpenHealthWidget = true;
			bShowLevelOnly = false;
			CheckHealthBarVisibility(); // Forces UI visibility refresh instantly
		}

		// Minimap attack alert. On a client this is the path the replicated health / shield take; on the
		// server UAttributeSetBase reports every health change itself (combat writes the value directly,
		// which does not fire this delegate).
		NotifyDamageForAttackAlert(Data.OldValue, Data.NewValue);
	}

	if (SquadId > 0)
	{
		UpdateSquadHealthBar();
	}
	else
	{
		UpdateWidget();
	}
}

void AUnitBase::NotifyDamageForAttackAlert(float OldValue, float NewValue)
{
	UWorld* World = GetWorld();
	// The first seconds of a unit are its start values being applied (a GE may set Health below the
	// class default) - that is no attack.
	if (!World || NewValue >= OldValue - 1.0f || OldValue <= 0.5f || IsInvestmentActive() || GetGameTimeSinceCreation() < 3.f)
	{
		return;
	}
	// Only raids count: a combat unit that is already fighting (attacking / chasing a target) is the player's
	// own push taking return fire - no alert. Buildings and workers always alert; an idle or moving combat
	// unit alerts on the first hit, before it turns to fight back.
	if (!bIsBuilding && !IsWorker)
	{
		const UnitData::EState State = GetUnitState();
		if (State == UnitData::Attack || State == UnitData::Chase || State == UnitData::ContinousAttack || State == UnitData::Aim)
		{
			return;
		}
	}
	// Each machine only tells its own local controllers; a remote client gets the replicated value.
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get());
		if (PC && PC->IsLocalController() && PC->SelectableTeamId == TeamId)
		{
			PC->ReportUnderAttack(GetActorLocation());
		}
	}
}

void AUnitBase::TriggerShieldImpact()
{
	if (!ShieldImpactMaterial) return;
	// Purely a rendered effect: skip on a dedicated server (nothing is drawn there).
	if (GetNetMode() == NM_DedicatedServer) return;

	USkeletalMeshComponent* MeshComp = GetMesh();
	if (!MeshComp) return;

	if (!ShieldImpactMID)
	{
		ShieldImpactMID = UMaterialInstanceDynamic::Create(ShieldImpactMaterial, this);
	}
	if (!ShieldImpactMID) return;

	const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
	ShieldImpactMID->SetScalarParameterValue(ShieldImpactTimeParam, Now);

	// Overlay pass on the mesh; removed again after the flash so idle units pay nothing.
	MeshComp->SetOverlayMaterial(ShieldImpactMID);
	GetWorldTimerManager().SetTimer(ShieldImpactTimerHandle, this, &AUnitBase::ClearShieldImpact,
		FMath::Max(ShieldImpactDuration, 0.05f), false);
}
