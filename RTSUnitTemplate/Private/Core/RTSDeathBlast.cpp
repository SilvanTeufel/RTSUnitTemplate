// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Core/RTSDeathBlast.h"

#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "GAS/AttributeSetBase.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "NavigationSystem.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "DrawDebugHelpers.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarRTS_DeathBlastEnable(
	TEXT("rts.DeathBlast.Enable"), 1,
	TEXT("1 = exploding units (buildings, vehicles: they have a DeathShockwaveMaterial) damage and push the units around them, every team. 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastRadius(
	TEXT("rts.DeathBlast.Radius"), 220.f,
	TEXT("Reach of a death blast (uu) per unit of ScaleDeadVFX (largest axis), from the edge of the exploding unit to the edge of the hit unit."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastDamage(
	TEXT("rts.DeathBlast.Damage"), 45.f,
	TEXT("Damage in the centre of a death blast at ScaleDeadVFX 1; grows with Size^0.8, falls off to rts.DeathBlast.EdgeFactor at the edge."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastPush(
	TEXT("rts.DeathBlast.Push"), 260.f,
	TEXT("How far (uu) a 1-weight unit (40 uu soldier) in the centre is shoved at ScaleDeadVFX 1; grows with sqrt(Size), heavier units less (1/sqrt(weight))."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastEdgeFactor(
	TEXT("rts.DeathBlast.EdgeFactor"), 0.35f,
	TEXT("Damage and push at the edge of the blast relative to the centre."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastMinDamageFraction(
	TEXT("rts.DeathBlast.MinDamageFraction"), 0.3f,
	TEXT("Armor reduces blast damage, but never below this fraction of it."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_DeathBlastPushTime(
	TEXT("rts.DeathBlast.PushTime"), 0.35f,
	TEXT("Seconds a push takes (fast at first, then slowing down)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_DeathBlastDebug(
	TEXT("rts.DeathBlast.Debug"), 0,
	TEXT("1 = draw the reach of every death blast and log one [DeathBlast] line per blast and hit."),
	ECVF_Default);

namespace DeathBlastSettings
{
	/** Largest push of any single blast, so a huge explosion does not throw units across the map. */
	static constexpr float MaxPushDistance = 450.f;
	/** Size measure is clamped to this range (a scaled-up boss building should not wipe half the base). */
	static constexpr float MinSize = 0.3f;
	static constexpr float MaxSize = 4.f;
}

void URTSDeathBlastSubsystem::QueueFromDeath(AUnitBase& DeadUnit)
{
	UWorld* World = DeadUnit.GetWorld();
	if (!World || !DeadUnit.HasAuthority() || CVarRTS_DeathBlastEnable.GetValueOnGameThread() == 0)
	{
		return;
	}
	// Only units that explode. Infantry (blood) and bookkeeping deaths (the Xeno worker turning into its building) do not.
	if (!DeadUnit.DeathShockwaveMaterial || DeadUnit.bSuppressDeathEffects)
	{
		return;
	}
	URTSDeathBlastSubsystem* Self = World->GetSubsystem<URTSDeathBlastSubsystem>();
	if (!Self)
	{
		return;
	}
	// Same moment as the material shock wave (AUnitBase::SpawnDeathShockwave).
	float Delay = DeadUnit.DeathShockwaveDelay;
	if (Delay < 0.f)
	{
		Delay = DeadUnit.MassActorBindingComponent ? DeadUnit.MassActorBindingComponent->HideActorTime : DeadUnit.DelayDeadVFX;
	}
	FPendingBlast& Blast = Self->Pending.AddDefaulted_GetRef();
	Blast.FireTime = World->GetTimeSeconds() + FMath::Max(0.f, Delay);
	Blast.Source = &DeadUnit;
	Blast.Location = DeadUnit.GetMassActorLocation();
	Blast.Size = FMath::Clamp(DeadUnit.ScaleDeadVFX.GetMax(), DeathBlastSettings::MinSize, DeathBlastSettings::MaxSize);
	const FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle Entity;
	if (DeadUnit.GetMassEntityData(EntityManager, Entity) && EntityManager && EntityManager->IsEntityValid(Entity))
	{
		if (const FMassAgentCharacteristicsFragment* Char = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity))
		{
			const bool bBox = Char->bUseBoxComponent && Char->BoxExtent.X > 0.f && Char->BoxExtent.Y > 0.f;
			Blast.SourceRadius = bBox ? 0.5f * (Char->BoxExtent.X + Char->BoxExtent.Y) : FMath::Max(0.f, Char->CapsuleRadius);
			Blast.SourceHalfHeight = bBox && Char->BoxExtent.Z > 0.f ? Char->BoxExtent.Z : FMath::Max(0.f, Char->CapsuleHeight);
		}
	}
}

void URTSDeathBlastSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (Pending.Num() > 0)
	{
		const double Now = World->GetTimeSeconds();
		// Copy out first: Detonate kills units, whose death can queue new blasts (chain reaction) - next frame.
		TArray<FPendingBlast, TInlineAllocator<8>> Due;
		for (int32 i = Pending.Num() - 1; i >= 0; --i)
		{
			if (Pending[i].FireTime <= Now)
			{
				Due.Add(Pending[i]);
				Pending.RemoveAtSwap(i);
			}
		}
		for (const FPendingBlast& Blast : Due)
		{
			Detonate(Blast);
		}
	}
	TickPushes(DeltaTime);
}

void URTSDeathBlastSubsystem::Detonate(const FPendingBlast& Blast)
{
	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!EntitySubsystem)
	{
		return;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	// Where the wreck is now (a falling flyer), as long as it is still around and close.
	FVector Center = Blast.Location;
	if (AUnitBase* Source = Blast.Source.Get())
	{
		const FVector Now = Source->GetMassActorLocation();
		if (FVector::DistSquared(Now, Blast.Location) < FMath::Square(3000.f))
		{
			Center = Now;
		}
	}

	const float Radius = FMath::Max(50.f, CVarRTS_DeathBlastRadius.GetValueOnGameThread() * Blast.Size);
	const float CenterDamage = CVarRTS_DeathBlastDamage.GetValueOnGameThread() * FMath::Pow(Blast.Size, 0.8f);
	const float CenterPush = CVarRTS_DeathBlastPush.GetValueOnGameThread() * FMath::Sqrt(Blast.Size);
	const float EdgeFactor = FMath::Clamp(CVarRTS_DeathBlastEdgeFactor.GetValueOnGameThread(), 0.f, 1.f);
	const float MinDamageFraction = FMath::Clamp(CVarRTS_DeathBlastMinDamageFraction.GetValueOnGameThread(), 0.f, 1.f);
	const bool bDebug = CVarRTS_DeathBlastDebug.GetValueOnGameThread() != 0;
	// The blast reaches up about half its radius: low flyers over a big explosion yes, high ones over a small one no.
	const float VerticalReach = Radius * 0.5f;

	int32 Hits = 0;
	float DamageSum = 0.f;
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (!Unit || Unit == Blast.Source.Get() || !Unit->Attributes || Unit->GetUnitState() == UnitData::Dead
			|| Unit->Attributes->GetHealth() <= 0.f || Unit->bIsBuilding || Unit->IsA<ABuildingBase>() || Unit->IsInsideTransport)
		{
			continue;
		}
		FMassEntityManager* UnitManager = nullptr;
		FMassEntityHandle Entity;
		if (!Unit->GetMassEntityData(UnitManager, Entity) || UnitManager != &EntityManager || !EntityManager.IsEntityValid(Entity))
		{
			continue;
		}
		const FTransformFragment* Xf = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
		if (!Xf)
		{
			continue;
		}
		const FMassAgentCharacteristicsFragment* Char = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
		const FVector Location = Xf->GetTransform().GetLocation();
		const float UnitRadius = Char ? FMath::Max(0.f, Char->CapsuleRadius) : 40.f;
		const float HalfHeight = Char ? FMath::Max(0.f, Char->CapsuleHeight) : 88.f;

		// Distance to the EDGE of the unit (a tank's hull next to the blast is hit even if its centre is further away).
		const float Dist = FMath::Max(0.f, FVector::Dist2D(Center, Location) - UnitRadius - Blast.SourceRadius);
		// Gap between the two vertical spans (the exploding unit's and the hit unit's).
		const float DeltaZ = FMath::Max(0.f, FMath::Abs(Center.Z - Location.Z) - HalfHeight - Blast.SourceHalfHeight);
		if (Dist > Radius || DeltaZ > VerticalReach)
		{
			continue;
		}
		const float Falloff = FMath::Lerp(1.f, EdgeFactor, Dist / Radius);

		// Damage: armor counts, but the blast always does at least MinDamageFraction. Shield first, then health.
		float Damage = 0.f;
		if (!Unit->bIsInvulnerable)
		{
			const float Raw = CenterDamage * Falloff;
			Damage = FMath::Max(Raw - Unit->Attributes->GetArmor(), Raw * MinDamageFraction);
			if (Damage > 0.f)
			{
				float Rest = Damage;
				const float Shield = Unit->Attributes->GetShield();
				if (Shield > 0.f)
				{
					const float Absorbed = FMath::Min(Shield, Rest);
					Unit->SetShield_Implementation(Shield - Absorbed);
					Rest -= Absorbed;
				}
				if (Rest > 0.f)
				{
					Unit->SetHealth_Implementation(FMath::Max(0.f, Unit->Attributes->GetHealth() - Rest));
				}
				Unit->SpawnDamageIndicator(Damage, FLinearColor::Red, FLinearColor::White, 0.25f);
				DamageSum += Damage;
			}
		}

		// Push: away from the blast, heavier units less; units that cannot move (bResistPush, rooted) not at all.
		const bool bAlive = Unit->Attributes->GetHealth() > 0.f;
		const float Weight = Char ? Char->GetPushWeight() : 1.f;
		if (bAlive && Unit->CanMove && !Unit->IsFlying && Weight < 1000.f)
		{
			FVector2D Direction(Location.X - Center.X, Location.Y - Center.Y);
			if (!Direction.Normalize())
			{
				const float Angle = FMath::FRandRange(0.f, 2.f * PI);
				Direction = FVector2D(FMath::Cos(Angle), FMath::Sin(Angle));
			}
			const float Distance = FMath::Min(DeathBlastSettings::MaxPushDistance,
				CenterPush * Falloff / FMath::Sqrt(FMath::Max(1.f, Weight)));
			if (Distance > 5.f)
			{
				AddPush(Entity, Direction, Distance);
			}
		}

		++Hits;
		if (bDebug)
		{
			UE_LOG(LogTemp, Warning, TEXT("[DeathBlast]   hit %s team %d dist %.0f falloff %.2f damage %.1f weight %.1f"),
				*Unit->GetName(), Unit->TeamId, Dist, Falloff, Damage, Weight);
		}
	}

	if (bDebug)
	{
		UE_LOG(LogTemp, Warning, TEXT("[DeathBlast] %s at (%.0f,%.0f,%.0f) size %.2f radius %.0f (+%.0f footprint, half height %.0f) damage %.0f push %.0f -> %d hit, %.0f damage"),
			Blast.Source.IsValid() ? *Blast.Source->GetName() : TEXT("(gone)"), Center.X, Center.Y, Center.Z, Blast.Size,
			Radius, Blast.SourceRadius, Blast.SourceHalfHeight, CenterDamage, CenterPush, Hits, DamageSum);
		DrawDebugCircle(World, Center + FVector(0.f, 0.f, 20.f - Blast.SourceHalfHeight), Radius + Blast.SourceRadius, 48, FColor::Orange, false, 3.f, 0, 8.f,
			FVector(1.f, 0.f, 0.f), FVector(0.f, 1.f, 0.f), false);
	}
}

void URTSDeathBlastSubsystem::AddPush(const FMassEntityHandle Entity, const FVector2D& Direction, float Distance)
{
	const float Duration = FMath::Max(0.05f, CVarRTS_DeathBlastPushTime.GetValueOnGameThread());
	// Linear slow-down to zero: distance = v0 * T / 2.
	const FVector2D Velocity = Direction * (2.f * Distance / Duration);
	for (FActivePush& Push : Pushes)
	{
		if (Push.Entity == Entity)
		{
			// Two blasts at once: the pushes add up (still capped per blast above).
			Push.Velocity = Push.Velocity * (Push.Remaining / FMath::Max(Push.Duration, KINDA_SMALL_NUMBER)) + Velocity;
			Push.Remaining = Duration;
			Push.Duration = Duration;
			return;
		}
	}
	FActivePush& Push = Pushes.AddDefaulted_GetRef();
	Push.Entity = Entity;
	Push.Velocity = Velocity;
	Push.Remaining = Duration;
	Push.Duration = Duration;
}

void URTSDeathBlastSubsystem::TickPushes(float DeltaTime)
{
	if (Pushes.Num() == 0 || DeltaTime <= 0.f)
	{
		return;
	}
	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!EntitySubsystem)
	{
		Pushes.Reset();
		return;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);

	for (int32 i = Pushes.Num() - 1; i >= 0; --i)
	{
		FActivePush& Push = Pushes[i];
		FTransformFragment* Xf = EntityManager.IsEntityValid(Push.Entity) ? EntityManager.GetFragmentDataPtr<FTransformFragment>(Push.Entity) : nullptr;
		if (!Xf || Push.Remaining <= 0.f)
		{
			Pushes.RemoveAtSwap(i);
			continue;
		}
		const float Step = FMath::Min(DeltaTime, Push.Remaining);
		// Speed at the middle of this step (linear decay), so the full distance is covered regardless of frame rate.
		const float SpeedScale = (Push.Remaining - 0.5f * Step) / Push.Duration;
		const FVector2D Move = Push.Velocity * (SpeedScale * Step);
		Push.Remaining -= Step;

		FTransform& Transform = Xf->GetMutableTransform();
		const FVector From = Transform.GetLocation();
		FVector To(From.X + Move.X, From.Y + Move.Y, From.Z);
		// Stay on the navmesh: off it (a cliff, a building, water) the push stops - the movement would pull the unit back anyway.
		if (NavSys)
		{
			FNavLocation OnMesh;
			if (!NavSys->ProjectPointToNavigation(To, OnMesh, FVector(50.f, 50.f, 500.f))
				|| FVector::Dist2D(OnMesh.Location, To) > 10.f)
			{
				Pushes.RemoveAtSwap(i);
				continue;
			}
		}
		// Height stays with the existing ground logic (LastGroundLocation + CapsuleHeight in the transform sync).
		Transform.SetLocation(To);
		if (Push.Remaining <= 0.f)
		{
			Pushes.RemoveAtSwap(i);
		}
	}
}
