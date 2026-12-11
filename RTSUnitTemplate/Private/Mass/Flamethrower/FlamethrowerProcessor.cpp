// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Flamethrower/FlamethrowerProcessor.h"

#include "Mass/Flamethrower/FlamethrowerTypes.h"
#include "Mass/Flamethrower/FlamethrowerSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Characters/Unit/UnitBase.h"
#include "Actors/Projectile.h"
#include "MassCommonFragments.h"
#include "MassActorSubsystem.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundBase.h"
#include "Materials/MaterialInterface.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"

static TAutoConsoleVariable<int32> CVarRTS_FlameEnable(
	TEXT("rts.Flame.Enable"), 1,
	TEXT("0 = flamethrowers neither burn nor do damage (debugging)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_FlameHitInterval(
	TEXT("rts.Flame.HitInterval"), 0.25f,
	TEXT("Seconds between two cone checks of all flamethrowers (who is in the flame, who catches fire)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_FlameDamageInterval(
	TEXT("rts.Flame.DamageInterval"), 0.5f,
	TEXT("Seconds between two damage applications of flame and burning (collected per victim in between; one damage number each)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_FlameMaxSounds(
	TEXT("rts.Flame.MaxSoundsPerQuarterSecond"), 6,
	TEXT("Most flamethrower sounds started per 0.25 s on this machine."), ECVF_Default);

namespace Flame
{
	static constexpr float GridCell = 500.f;
	/** Width of the flame right at the nozzle (uu, each side): the cone starts with a small mouth, not a point. */
	static constexpr float NozzleRadius = 40.f;

	struct FUnit
	{
		FMassEntityHandle Entity;
		FVector Center = FVector::ZeroVector;
		float Radius = 50.f;
		int32 Team = 0;
		bool bFlying = false;
		float Armor = 0.f;
		float MagicResistance = 0.f;
		AActor* Actor = nullptr;
		const FMassUnitVisualFragment* Visual = nullptr;
	};

	struct FActiveFlame
	{
		FMassEntityHandle Entity;
		FVector Muzzle;
		FVector Direction;
		float Length = 0.f;
		float TanHalf = 0.3f;
		int32 Team = 0;
		int64 AlliedMask = 0;
		float DamagePerHit = 0.f;
		float DamagePerSecond = 0.f;
		bool bMagic = false;
		float BurnDuration = 0.f;
		float BurnFraction = 0.f;
		bool bAffectFlying = true;
		AActor* Actor = nullptr;
	};

	static FIntPoint Cell(const FVector& P)
	{
		return FIntPoint(FMath::FloorToInt(P.X / GridCell), FMath::FloorToInt(P.Y / GridCell));
	}

	/** Units drawn by pooled ISMs keep the burn end time in their instance data; the material does the rest. */
	static void WriteBurnEnd(const FUnit& Unit, float EndTime)
	{
		bool bWritten = false;
		if (Unit.Visual)
		{
			for (const FMassUnitVisualInstance& Instance : Unit.Visual->VisualInstances)
			{
				UInstancedStaticMeshComponent* ISM = Instance.TargetISM.Get();
				if (ISM && Instance.InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > UFlamethrowerSubsystem::BurnCustomDataIndex
					&& ISM->IsValidInstance(Instance.InstanceIndex))
				{
					ISM->SetCustomDataValue(Instance.InstanceIndex, UFlamethrowerSubsystem::BurnCustomDataIndex, EndTime, true);
					bWritten = true;
				}
			}
		}
		if (!bWritten)
		{
			if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit.Actor))
			{
				UInstancedStaticMeshComponent* ISM = MassUnit->ISMComponent;
				if (ISM && MassUnit->InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > UFlamethrowerSubsystem::BurnCustomDataIndex
					&& ISM->IsValidInstance(MassUnit->InstanceIndex))
				{
					ISM->SetCustomDataValue(MassUnit->InstanceIndex, UFlamethrowerSubsystem::BurnCustomDataIndex, EndTime, true);
				}
			}
		}
	}

	static bool IsHiddenByFog(const AActor* Actor)
	{
		const APerformanceUnit* Unit = Cast<APerformanceUnit>(Actor);
		return Unit && Unit->EnableFog && !Unit->IsMyTeam && !Unit->IsRevealedByFogNow;
	}
}

UFlamethrowerProcessor::UFlamethrowerProcessor()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	// Applies damage to actors, spawns sounds and writes ISM data.
	bRequiresGameThreadExecution = true;
}

void UFlamethrowerProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	FlamerQuery.Initialize(EntityManager);
	FlamerQuery.AddRequirement<FMassFlamethrowerFragment>(EMassFragmentAccess::ReadWrite);
	FlamerQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	FlamerQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
	FlamerQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	FlamerQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	FlamerQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	FlamerQuery.AddRequirement<FMassAllianceFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	FlamerQuery.AddRequirement<FMassVisualEffectFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	FlamerQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::Optional);
	FlamerQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::Optional);
	FlamerQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Optional);
	FlamerQuery.RegisterWithProcessor(*this);

	UnitQuery.Initialize(EntityManager);
	UnitQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassUnitVisualFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	UnitQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	UnitQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	UnitQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	UnitQuery.RegisterWithProcessor(*this);
}

void UFlamethrowerProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UFlamethrowerProcessor);

	UWorld* World = EntityManager.GetWorld();
	UFlamethrowerSubsystem* Subsystem = World ? World->GetSubsystem<UFlamethrowerSubsystem>() : nullptr;
	if (!Subsystem || CVarRTS_FlameEnable.GetValueOnGameThread() == 0)
	{
		return;
	}
	const bool bFlamersExist = FlamerQuery.GetNumMatchingEntities() > 0;
	if (!bFlamersExist && Subsystem->Burning.Num() == 0 && Subsystem->PendingDamage.Num() == 0 && Subsystem->VisualBurnEnd.Num() == 0
		&& Subsystem->ActiveFlames.Num() == 0)
	{
		return;
	}

	const ENetMode NetMode = World->GetNetMode();
	const bool bServer = NetMode != NM_Client;
	const bool bVisuals = NetMode != NM_DedicatedServer;
	const float Now = World->GetTimeSeconds();
	const float DeltaTime = Context.GetDeltaTimeSeconds();

	// 1. All living units, once: position, size, team, actor, visuals. Targets and victims are looked up here, never
	//    through the entity manager (no reads of other entities' fragments).
	TArray<Flame::FUnit> Units;
	TMap<FMassEntityHandle, int32> UnitIndex;
	Units.Reserve(UnitQuery.GetNumMatchingEntities());
	UnitIndex.Reserve(Units.Max());
	UnitQuery.ForEachEntityChunk(Context, [&](FMassExecutionContext& Ctx)
	{
		const TConstArrayView<FTransformFragment> Transforms = Ctx.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FMassAgentCharacteristicsFragment> Chars = Ctx.GetFragmentView<FMassAgentCharacteristicsFragment>();
		const TConstArrayView<FMassCombatStatsFragment> Stats = Ctx.GetFragmentView<FMassCombatStatsFragment>();
		const TConstArrayView<FMassActorFragment> Actors = Ctx.GetFragmentView<FMassActorFragment>();
		const TConstArrayView<FMassUnitVisualFragment> Visuals = Ctx.GetFragmentView<FMassUnitVisualFragment>();
		for (int32 i = 0; i < Ctx.GetNumEntities(); ++i)
		{
			Flame::FUnit& Unit = Units.AddDefaulted_GetRef();
			Unit.Entity = Ctx.GetEntity(i);
			const FVector Location = Transforms[i].GetTransform().GetLocation();
			const FMassAgentCharacteristicsFragment& Char = Chars[i];
			// Same aim point as the projectiles: chest height, or flight height.
			Unit.Center = FVector(Location.X, Location.Y,
				Char.LastGroundLocation + (Char.bIsFlying ? Char.FlyHeight : Char.CapsuleHeight));
			Unit.Radius = FMath::Max(Char.CapsuleRadius, 30.f);
			Unit.bFlying = Char.bIsFlying;
			Unit.Team = Stats[i].TeamId;
			Unit.Armor = Stats[i].Armor;
			Unit.MagicResistance = Stats[i].MagicResistance;
			Unit.Actor = const_cast<AActor*>(Actors[i].Get());
			Unit.Visual = Visuals.Num() > 0 ? &Visuals[i] : nullptr;
			UnitIndex.Add(Unit.Entity, Units.Num() - 1);
		}
	});

	// 2. Flamers: are they flaming, where is the flame; draw it.
	FVector CameraLocation = FVector::ZeroVector;
	if (bVisuals)
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (PC->PlayerCameraManager)
			{
				CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
			}
		}
	}
	const float SoundWindow = 0.25f;
	if (Now - SoundBudgetTime >= SoundWindow)
	{
		SoundBudgetTime = Now;
		SoundsThisWindow = 0;
	}
	const int32 MaxSounds = CVarRTS_FlameMaxSounds.GetValueOnGameThread();

	TArray<Flame::FActiveFlame> ActiveFlames;
	TSet<FMassEntityHandle> SeenFlamers;
	FlamerQuery.ForEachEntityChunk(Context, [&](FMassExecutionContext& Ctx)
	{
		const TArrayView<FMassFlamethrowerFragment> Flamers = Ctx.GetMutableFragmentView<FMassFlamethrowerFragment>();
		const TConstArrayView<FTransformFragment> Transforms = Ctx.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FMassAITargetFragment> Targets = Ctx.GetFragmentView<FMassAITargetFragment>();
		const TConstArrayView<FMassCombatStatsFragment> Stats = Ctx.GetFragmentView<FMassCombatStatsFragment>();
		const TConstArrayView<FMassAgentCharacteristicsFragment> Chars = Ctx.GetFragmentView<FMassAgentCharacteristicsFragment>();
		const TConstArrayView<FMassActorFragment> Actors = Ctx.GetFragmentView<FMassActorFragment>();
		const TConstArrayView<FMassAllianceFragment> Alliances = Ctx.GetFragmentView<FMassAllianceFragment>();
		const TConstArrayView<FMassVisualEffectFragment> Effects = Ctx.GetFragmentView<FMassVisualEffectFragment>();
		const bool bAttacking = Ctx.DoesArchetypeHaveTag<FMassStateAttackTag>() || Ctx.DoesArchetypeHaveTag<FMassStatePauseTag>();
		const bool bDead = Ctx.DoesArchetypeHaveTag<FMassStateDeadTag>();

		for (int32 i = 0; i < Ctx.GetNumEntities(); ++i)
		{
			FMassFlamethrowerFragment& F = Flamers[i];
			const FMassEntityHandle Entity = Ctx.GetEntity(i);
			AActor* Actor = const_cast<AActor*>(Actors[i].Get());
			const AUnitBase* Unit = Cast<AUnitBase>(Actor);
			SeenFlamers.Add(Entity);

			if (!F.bInitialized && Unit)
			{
				const FFlamethrowerSettings& S = Unit->Flamethrower;
				F.ConeCos = FMath::Cos(FMath::DegreesToRadians(FMath::Clamp(S.ConeHalfAngle, 1.f, 80.f)));
				F.ReachBeyondTarget = S.ReachBeyondTarget;
				F.DamageMultiplier = S.DamageMultiplier;
				// Same damage per attack as the projectile the unit had: its flat Damage unless it uses the attribute.
				const AProjectile* ProjectileCDO = Unit->ProjectileBaseClass ? Unit->ProjectileBaseClass->GetDefaultObject<AProjectile>() : nullptr;
				F.FixedDamagePerHit = (ProjectileCDO && !ProjectileCDO->UseAttributeDamage) ? ProjectileCDO->Damage : -1.f;
				F.BurnDuration = S.BurnDuration;
				F.BurnDamageFraction = S.BurnDamageFraction;
				F.bAffectFlyingUnits = S.bAffectFlyingUnits;
				F.MuzzleOffset = S.MuzzleOffset;
				F.BuildUpTime = FMath::Max(0.05f, S.BuildUpTime);
				if (S.bMuzzleFromAttackEffect && Unit->Niagara_A)
				{
					F.LocalMuzzle = Unit->Niagara_A_Start_Transform.GetLocation();
					F.bHasLocalMuzzle = true;
				}
				F.FlameWidth = S.FlameWidth;
				F.Material = S.FlameMaterial;
				F.Sound = S.FlameSound;
				F.SoundInterval = S.SoundInterval;
				F.Seed = FMath::FRandRange(0.f, 100.f);
				F.bInitialized = true;
			}
			if (!F.bInitialized)
			{
				continue;
			}

			// The weapon: nozzle and horizontal aim, turned with the vertex turret like the old attack effect (Niagara_A)
			// was. Relative to the actor root = the capsule centre.
			const FMassAgentCharacteristicsFragment& Char = Chars[i];
			const FTransform& UnitTransform = Transforms[i].GetTransform();
			const FVector Location = UnitTransform.GetLocation();
			const FQuat Hull = UnitTransform.GetRotation();
			const FMassVisualEffectFragment* Effect = Effects.Num() > 0 ? &Effects[i] : nullptr;
			const bool bTurret = Effect && Effect->bVertexTurretEnabled;
			const FQuat TurretQuat = bTurret ? FQuat(FVector::UpVector, FMath::DegreesToRadians(Effect->VertexTurretYaw)) : FQuat::Identity;
			const float RootHeight = Char.bIsFlying ? Char.FlyHeight : Char.CapsuleHeight;
			const FVector Root(Location.X, Location.Y, Char.LastGroundLocation + RootHeight);
			const FVector LocalMuzzle = F.bHasLocalMuzzle ? F.LocalMuzzle : F.MuzzleOffset - FVector(0.f, 0.f, RootHeight);
			const FVector Pivot = bTurret ? Effect->VertexTurretPivot : FVector::ZeroVector;
			F.Muzzle = Root + Hull.RotateVector(Pivot + TurretQuat.RotateVector(LocalMuzzle - Pivot));
			// The turret stands VertexTurretOffset off the target direction when it aims at it - take that back out.
			const FQuat AimQuat = Hull * TurretQuat * FQuat(FVector::UpVector, FMath::DegreesToRadians(bTurret ? -Effect->VertexTurretOffset : 0.f));
			FVector AimForward = AimQuat.GetForwardVector();
			AimForward.Z = 0.f;
			AimForward = AimForward.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);

			// Flaming: attacking, alive, and the target in attack range (with the same slack the attack itself allows).
			bool bFlame = false;
			const FMassAITargetFragment& Target = Targets[i];
			float Pitch = F.Direction.Z;
			if (!bDead && bAttacking && Target.bHasValidTarget && Target.TargetEntity.IsSet())
			{
				if (const int32* TargetIdx = UnitIndex.Find(Target.TargetEntity))
				{
					const Flame::FUnit& TargetUnit = Units[*TargetIdx];
					FVector Flat = TargetUnit.Center - Location;
					Flat.Z = 0.f;
					const float Distance = Flat.Size();
					const float Range = Stats[i].AttackRange + Char.CapsuleRadius + TargetUnit.Radius;
					if (Distance <= Range * 1.15f + 50.f)
					{
						bFlame = true;
						// The flame points where the weapon points (it swings with the turret); only the pitch goes to the target.
						const FVector ToTarget = TargetUnit.Center - F.Muzzle;
						const float FlatDistance = FVector(ToTarget.X, ToTarget.Y, 0.f).Size();
						Pitch = FVector(FlatDistance, 0.f, ToTarget.Z).GetSafeNormal().Z;
						F.FullLength = FMath::Min(ToTarget.Size() + F.ReachBeyondTarget, Range * 1.15f + F.ReachBeyondTarget);
					}
				}
			}
			F.Direction = AimForward * FMath::Sqrt(FMath::Max(0.f, 1.f - Pitch * Pitch)) + FVector::UpVector * Pitch;
			F.bFlaming = bFlame;
			// Grows out over BuildUpTime and burns up within 0.15 s; when it stops it fades where it is.
			if (bFlame)
			{
				F.Grow = FMath::Min(1.f, F.Grow + DeltaTime / F.BuildUpTime);
				F.Intensity = FMath::Min(1.f, F.Intensity + DeltaTime / 0.15f);
			}
			else
			{
				F.Intensity = FMath::Max(0.f, F.Intensity - DeltaTime / 0.25f);
				if (F.Intensity <= 0.f)
				{
					F.Grow = 0.f;
				}
			}
			F.Length = F.FullLength * (1.f - FMath::Square(1.f - F.Grow));

			if (bFlame && bServer)
			{
				const FMassCombatStatsFragment& S = Stats[i];
				Flame::FActiveFlame& A = ActiveFlames.AddDefaulted_GetRef();
				A.Entity = Entity;
				A.Muzzle = F.Muzzle;
				A.Direction = F.Direction;
				A.Length = F.Length;
				A.TanHalf = FMath::Sqrt(FMath::Max(0.f, 1.f - F.ConeCos * F.ConeCos)) / FMath::Max(F.ConeCos, 0.05f);
				A.Team = S.TeamId;
				A.AlliedMask = Alliances.Num() > 0 ? Alliances[i].AlliedTeamsMask : 0;
				A.DamagePerHit = (F.FixedDamagePerHit >= 0.f ? F.FixedDamagePerHit : S.AttackDamage) * F.DamageMultiplier;
				A.DamagePerSecond = A.DamagePerHit / FMath::Max(0.2f, S.AttackDuration + S.PauseDuration);
				A.bMagic = Unit && Unit->IsDoingMagicDamage;
				A.BurnDuration = F.BurnDuration;
				A.BurnFraction = F.BurnDamageFraction;
				A.bAffectFlying = F.bAffectFlyingUnits;
				A.Actor = Actor;
			}
			else if (bFlame && bVisuals)
			{
				// Clients only need the cone for the burning look.
				Flame::FActiveFlame& A = ActiveFlames.AddDefaulted_GetRef();
				A.Entity = Entity;
				A.Muzzle = F.Muzzle;
				A.Direction = F.Direction;
				A.Length = F.Length;
				A.TanHalf = FMath::Sqrt(FMath::Max(0.f, 1.f - F.ConeCos * F.ConeCos)) / FMath::Max(F.ConeCos, 0.05f);
				A.Team = Stats[i].TeamId;
				A.AlliedMask = Alliances.Num() > 0 ? Alliances[i].AlliedTeamsMask : 0;
				A.BurnDuration = F.BurnDuration;
				A.bAffectFlying = F.bAffectFlyingUnits;
			}

			if (!bVisuals)
			{
				continue;
			}
			UMaterialInterface* Material = F.Material.Get();
			const bool bShow = Material && F.Intensity > 0.01f && !Flame::IsHiddenByFog(Actor);
			if (bShow)
			{
				if (F.VisualInstance == INDEX_NONE || F.VisualMaterial.Get() != Material)
				{
					if (F.VisualInstance != INDEX_NONE)
					{
						Subsystem->ReleaseFlame(F.VisualMaterial.Get(), F.VisualInstance);
					}
					F.VisualInstance = Subsystem->AcquireFlame(Material);
					F.VisualMaterial = Material;
				}
				if (F.VisualInstance != INDEX_NONE)
				{
					// A short flame (target right in front) must not be wider than long.
					const float Width = FMath::Min(F.FlameWidth, FMath::Max(80.f, F.Length * 0.5f));
					Subsystem->UpdateFlame(Material, F.VisualInstance, F.Muzzle, F.Direction, F.Length, Width, F.Intensity, F.Seed, CameraLocation);
					Subsystem->ActiveFlames.Add(Entity, UFlamethrowerSubsystem::FFlameOwner{ F.VisualMaterial, F.VisualInstance });
				}
				USoundBase* Sound = F.Sound.Get();
				if (bFlame && Sound && Now >= F.NextSoundTime && SoundsThisWindow < MaxSounds)
				{
					UGameplayStatics::PlaySoundAtLocation(World, Sound, F.Muzzle);
					F.NextSoundTime = Now + F.SoundInterval;
					++SoundsThisWindow;
				}
			}
			else if (F.VisualInstance != INDEX_NONE)
			{
				Subsystem->ReleaseFlame(F.VisualMaterial.Get(), F.VisualInstance);
				Subsystem->ActiveFlames.Remove(Entity);
				F.VisualInstance = INDEX_NONE;
			}
			if (!bFlame)
			{
				F.NextSoundTime = 0.f;
			}
		}
	});

	// Flamers that are gone (destroyed entity) leave their flame behind - hide it.
	for (auto It = Subsystem->ActiveFlames.CreateIterator(); It; ++It)
	{
		if (!SeenFlamers.Contains(It.Key()))
		{
			Subsystem->ReleaseFlame(It.Value().Material.Get(), It.Value().Instance);
			It.RemoveCurrent();
		}
	}
	if (bVisuals)
	{
		Subsystem->FlushFlames();
	}

	// 3. Who is in a flame (every HitInterval): set on fire, collect damage.
	DamageAccumulator += DeltaTime;
	const float HitInterval = FMath::Max(0.05f, CVarRTS_FlameHitInterval.GetValueOnGameThread());
	if (DamageAccumulator < HitInterval)
	{
		return;
	}
	const float Interval = DamageAccumulator;
	DamageAccumulator = 0.f;
	ApplyAccumulator += Interval;

	if (ActiveFlames.Num() > 0)
	{
		TMap<FIntPoint, TArray<int32, TInlineAllocator<8>>> Grid;
		Grid.Reserve(Units.Num() / 4 + 1);
		for (int32 u = 0; u < Units.Num(); ++u)
		{
			Grid.FindOrAdd(Flame::Cell(Units[u].Center)).Add(u);
		}

		for (const Flame::FActiveFlame& A : ActiveFlames)
		{
			const FVector End = A.Muzzle + A.Direction * A.Length;
			const float EndRadius = A.Length * A.TanHalf + Flame::NozzleRadius;
			const float Margin = EndRadius + 200.f;
			const FIntPoint MinCell = Flame::Cell(FVector(FMath::Min(A.Muzzle.X, End.X) - Margin, FMath::Min(A.Muzzle.Y, End.Y) - Margin, 0.f));
			const FIntPoint MaxCell = Flame::Cell(FVector(FMath::Max(A.Muzzle.X, End.X) + Margin, FMath::Max(A.Muzzle.Y, End.Y) + Margin, 0.f));
			for (int32 cx = MinCell.X; cx <= MaxCell.X; ++cx)
			{
				for (int32 cy = MinCell.Y; cy <= MaxCell.Y; ++cy)
				{
					const auto* Bucket = Grid.Find(FIntPoint(cx, cy));
					if (!Bucket)
					{
						continue;
					}
					for (const int32 u : *Bucket)
					{
						const Flame::FUnit& Victim = Units[u];
						if (Victim.Entity == A.Entity || Victim.Team == A.Team || (A.AlliedMask & (1LL << Victim.Team)) != 0)
						{
							continue;
						}
						if (Victim.bFlying && !A.bAffectFlying)
						{
							continue;
						}
						// Cone with a mouth: along the axis, and no further from it than the flame is wide there.
						const FVector ToVictim = Victim.Center - A.Muzzle;
						const float Along = FVector::DotProduct(ToVictim, A.Direction);
						if (Along < -Victim.Radius || Along > A.Length + Victim.Radius)
						{
							continue;
						}
						const float Off = (ToVictim - A.Direction * Along).Size();
						if (Off > FMath::Max(Along, 0.f) * A.TanHalf + Flame::NozzleRadius + Victim.Radius)
						{
							continue;
						}

						if (bServer)
						{
							// The victim's armor counts as it would against one shot of the same unit.
							const float Defense = A.bMagic ? Victim.MagicResistance : Victim.Armor;
							const float Ratio = A.DamagePerHit > 0.f ? FMath::Clamp((A.DamagePerHit - Defense) / A.DamagePerHit, 0.15f, 1.f) : 0.f;
							const float Damage = A.DamagePerSecond * Ratio * Interval;
							if (Damage > 0.f)
							{
								UFlamethrowerSubsystem::FPendingDamage& Pending = Subsystem->PendingDamage.FindOrAdd(Victim.Entity);
								Pending.Amount += Damage;
								Pending.Source = A.Actor;
							}
							if (A.BurnDuration > 0.f && A.BurnFraction > 0.f)
							{
								UFlamethrowerSubsystem::FBurnState& Burn = Subsystem->Burning.FindOrAdd(Victim.Entity);
								Burn.EndTime = FMath::Max(Burn.EndTime, Now + A.BurnDuration);
								Burn.DamagePerSecond = FMath::Max(Burn.DamagePerSecond, A.DamagePerSecond * Ratio * A.BurnFraction);
								Burn.Source = A.Actor;
							}
						}
						if (bVisuals && A.BurnDuration > 0.f)
						{
							const float NewEnd = Now + A.BurnDuration;
							float& Written = Subsystem->VisualBurnEnd.FindOrAdd(Victim.Entity, 0.f);
							// Rewrite only when it grows noticeably - a unit standing in the flame would be rewritten every hit.
							if (NewEnd > Written + 0.5f)
							{
								Written = NewEnd;
								Flame::WriteBurnEnd(Victim, NewEnd);
							}
						}
					}
				}
			}
		}
	}

	// 4. Server: burning units take damage over time; then everything collected is applied.
	if (bServer)
	{
		for (auto It = Subsystem->Burning.CreateIterator(); It; ++It)
		{
			if (It.Value().EndTime <= Now || !UnitIndex.Contains(It.Key()))
			{
				It.RemoveCurrent();
				continue;
			}
			UFlamethrowerSubsystem::FPendingDamage& Pending = Subsystem->PendingDamage.FindOrAdd(It.Key());
			Pending.Amount += It.Value().DamagePerSecond * Interval;
			if (!Pending.Source.IsValid())
			{
				Pending.Source = It.Value().Source;
			}
		}

		if (ApplyAccumulator >= FMath::Max(HitInterval, CVarRTS_FlameDamageInterval.GetValueOnGameThread()))
		{
			ApplyAccumulator = 0.f;
			for (const TPair<FMassEntityHandle, UFlamethrowerSubsystem::FPendingDamage>& Pair : Subsystem->PendingDamage)
			{
				const int32* Idx = UnitIndex.Find(Pair.Key);
				AUnitBase* Victim = Idx ? Cast<AUnitBase>(Units[*Idx].Actor) : nullptr;
				if (!IsValid(Victim) || Victim->GetUnitState() == UnitData::Dead || Pair.Value.Amount <= 0.f)
				{
					continue;
				}
				Victim->ApplyDamageAsEffect(Pair.Value.Amount);
				if (AActor* Source = Pair.Value.Source.Get())
				{
					Victim->Attacked(Source);
				}
			}
			Subsystem->PendingDamage.Reset();
		}
	}
	else
	{
		ApplyAccumulator = 0.f;
	}

	// Bookkeeping of the written burn times: drop the ones that ran out or whose unit is gone.
	for (auto It = Subsystem->VisualBurnEnd.CreateIterator(); It; ++It)
	{
		if (It.Value() < Now - 1.f || !UnitIndex.Contains(It.Key()))
		{
			It.RemoveCurrent();
		}
	}
}
