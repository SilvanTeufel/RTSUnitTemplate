// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Core/RTSLineOfSight.h"

#include "Core/RTSUnitUtils.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassEntityManager.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/Projectile.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "DrawDebugHelpers.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"

static TAutoConsoleVariable<int32> CVarRTS_LOSEnable(
	TEXT("RTS.LOS.Enable"), 1,
	TEXT("1 = direct-fire ranged units need a free line (landscape, buildings) to their target before they shoot. 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_LOSDebug(
	TEXT("RTS.LOS.Debug"), 0,
	TEXT("1 = draw every line-of-sight check that was actually computed (green free, red blocked)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_LOSCacheSeconds(
	TEXT("RTS.LOS.CacheSeconds"), 0.3f,
	TEXT("How long a line-of-sight answer is reused per unit before it is computed again."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_LOSMoveTolerance(
	TEXT("RTS.LOS.MoveTolerance"), 75.f,
	TEXT("Shooter or target moving further than this (uu) renews a cached line-of-sight answer early."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_LOSMaxTracesPerFrame(
	TEXT("RTS.LOS.MaxTracesPerFrame"), 64,
	TEXT("Upper bound of line-of-sight computations per frame; above it units keep their cached answer."),
	ECVF_Default);

namespace
{
	/** Height above the entity location the line is drawn at (same as RTSUnitUtils::IsTargetBehindTerrain). */
	constexpr float LineHeight = 50.f;

	/** Seconds between two rebuilds of the building list. */
	constexpr double BlockerRefreshSeconds = 0.5;
}

bool URTSLineOfSightSubsystem::IsTargetHidden(const UWorld* World, const FMassEntityHandle Attacker,
	const FMassAgentCharacteristicsFragment& AttackerChar, const FMassCombatStatsFragment& AttackerStats,
	const FVector& AttackerLocation, const FVector& TargetLocation, const FMassAgentCharacteristicsFragment* TargetChar)
{
	// The older cliff check stays for every unit, unchanged (melee units walk up the slope instead of hitting the cliff).
	if (RTSUnitUtils::IsTargetBehindTerrain(World, AttackerChar, AttackerLocation, TargetLocation, TargetChar))
	{
		return true;
	}
	if (!World || !AttackerStats.bRequiresLineOfSight || CVarRTS_LOSEnable.GetValueOnAnyThread() == 0)
	{
		return false;
	}
	URTSLineOfSightSubsystem* Subsystem = World->GetSubsystem<URTSLineOfSightSubsystem>();
	if (!Subsystem)
	{
		return false;
	}
	const FVector From = AttackerLocation + FVector(0.f, 0.f, LineHeight);
	const FVector To = TargetLocation + FVector(0.f, 0.f, LineHeight);
	return Subsystem->IsBlocked(Attacker, From, To, TargetChar ? TargetChar->CapsuleRadius : 0.f);
}

bool URTSLineOfSightSubsystem::UnitRequiresLineOfSight(const AUnitBase& Unit, const UMassActorBindingComponent* Binding)
{
	if (!Unit.UseProjectile || !Binding || !Binding->bRequiresLineOfSight || !Unit.ProjectileBaseClass)
	{
		return false;
	}
	// Arc shots (mortar, artillery) fly over obstacles - they never need a free line.
	const AProjectile* Projectile = Unit.ProjectileBaseClass->GetDefaultObject<AProjectile>();
	return Projectile && Projectile->ArcHeight <= 0.f && Projectile->ArcHeightDistanceFactor <= 0.f;
}

void URTSLineOfSightSubsystem::Deinitialize()
{
	{
		FRWScopeLock Lock(BlockersLock, SLT_Write);
		Blockers.Reset();
	}
	{
		FScopeLock Lock(&CacheLock);
		Cache.Reset();
	}
	Super::Deinitialize();
}

void URTSLineOfSightSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	if (const UWorld* World = GetWorld())
	{
		RefreshBlockers(World->GetTimeSeconds());
	}
}

bool URTSLineOfSightSubsystem::IsBlocked(const FMassEntityHandle Attacker, const FVector& From, const FVector& To, float TargetRadius)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	const double Now = World->GetTimeSeconds();
	const bool bDebug = CVarRTS_LOSDebug.GetValueOnAnyThread() != 0;
	const float Tolerance = FMath::Max(0.f, CVarRTS_LOSMoveTolerance.GetValueOnAnyThread());
	const float CacheSeconds = FMath::Max(0.f, CVarRTS_LOSCacheSeconds.GetValueOnAnyThread());
	{
		FScopeLock Lock(&CacheLock);
		if (bDebug)
		{
			++StatQueries;
			ReportStats(Now);
		}
		const FCacheEntry* Entry = Attacker.IsSet() ? Cache.Find(Attacker) : nullptr;
		if (Entry
			&& Now - Entry->Time < CacheSeconds
			&& FVector::DistSquared(Entry->From, From) <= FMath::Square(Tolerance)
			&& FVector::DistSquared(Entry->To, To) <= FMath::Square(Tolerance))
		{
			StatCacheHits += bDebug ? 1 : 0;
			return Entry->bBlocked;
		}

		// Frame budget: above it, a unit that already has an answer keeps it until a later frame.
		if (TraceFrame != GFrameCounter)
		{
			TraceFrame = GFrameCounter;
			TracesThisFrame = 0;
		}
		if (Entry && TracesThisFrame >= CVarRTS_LOSMaxTracesPerFrame.GetValueOnAnyThread())
		{
			StatBudgetHits += bDebug ? 1 : 0;
			return Entry->bBlocked;
		}
		++TracesThisFrame;
	}

	const bool bByBuilding = IsBlockedByBuilding(From, To);
	const bool bByLandscape = !bByBuilding && IsBlockedByLandscape(From, To, TargetRadius);
	const bool bBlocked = bByBuilding || bByLandscape;

	if (Attacker.IsSet())
	{
		FScopeLock Lock(&CacheLock);
		FCacheEntry& NewEntry = Cache.FindOrAdd(Attacker);
		// Up to 30 % earlier, so units that started together do not all renew in the same frame.
		NewEntry.Time = Now - FMath::FRand() * 0.3 * CacheSeconds;
		NewEntry.From = From;
		NewEntry.To = To;
		NewEntry.bBlocked = bBlocked;
	}

	if (bDebug)
	{
		FScopeLock Lock(&CacheLock);
		++StatComputed;
		StatBlockedBuilding += bByBuilding ? 1 : 0;
		StatBlockedLandscape += bByLandscape ? 1 : 0;
		UE_LOG(LogTemp, Warning, TEXT("[LOS] %s Entity %d: %s Abstand %.0f (%.0f,%.0f,%.0f)->(%.0f,%.0f,%.0f)"),
			World->GetNetMode() == NM_Client ? TEXT("Client") : TEXT("Server"), Attacker.Index,
			bByBuilding ? TEXT("Gebaeude") : (bByLandscape ? TEXT("Landschaft") : TEXT("frei")),
			FVector::Dist(From, To), From.X, From.Y, From.Z, To.X, To.Y, To.Z);
		if (IsInGameThread())
		{
			DrawDebugLine(World, From, To, bBlocked ? FColor::Red : FColor::Green, false, FMath::Max(CacheSeconds, 0.1f), 0, 4.f);
		}
	}
	return bBlocked;
}

void URTSLineOfSightSubsystem::ReportStats(double Now)
{
	if (StatStart < 0.0 || Now < StatStart)
	{
		StatStart = Now;
		return;
	}
	if (Now - StatStart < 5.0)
	{
		return;
	}
	UE_LOG(LogTemp, Warning, TEXT("[LOS] %s %.1f s: Abfragen %d, berechnet %d (Gebaeude %d, Landschaft %d), Cache %d, Budget %d, Gebaeudeliste %d"),
		GetWorld() && GetWorld()->GetNetMode() == NM_Client ? TEXT("Client") : TEXT("Server"), Now - StatStart,
		StatQueries, StatComputed, StatBlockedBuilding, StatBlockedLandscape, StatCacheHits, StatBudgetHits, Blockers.Num());
	StatStart = Now;
	StatQueries = StatComputed = StatCacheHits = StatBudgetHits = StatBlockedBuilding = StatBlockedLandscape = 0;
}

bool URTSLineOfSightSubsystem::IsBlockedByBuilding(const FVector& From, const FVector& To) const
{
	const FVector Delta = To - From;
	const double Length = Delta.Size();
	if (Length < KINDA_SMALL_NUMBER)
	{
		return false;
	}
	const FVector Dir = Delta / Length;
	const FBox LineBox(FVector::Min(From, To), FVector::Max(From, To));
	const FVector2D From2D(From.X, From.Y);
	const FVector2D To2D(To.X, To.Y);

	FRWScopeLock Lock(BlockersLock, SLT_ReadOnly);
	for (const FBlocker& Blocker : Blockers)
	{
		if (!Blocker.Bounds.Intersect(LineBox))
		{
			continue;
		}
		// The shooter's own building (or the host a tower stands on) and the target building itself do not block.
		if (RTSUnitGeometry::DistanceToFootprint2D(Blocker.Shapes, From2D) <= 1.f
			|| RTSUnitGeometry::DistanceToFootprint2D(Blocker.Shapes, To2D) <= 1.f)
		{
			continue;
		}
		RTSUnitGeometry::EHitShape HitShape = RTSUnitGeometry::EHitShape::None;
		if (RTSUnitGeometry::RayTrace(Blocker.Shapes, From, Dir, Length, HitShape) >= 0.0)
		{
			return true;
		}
	}
	return false;
}

bool URTSLineOfSightSubsystem::IsBlockedByLandscape(const FVector& From, const FVector& To, float TargetRadius) const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	static const FName TraceTag(TEXT("RTSLineOfSight"));
	FCollisionQueryParams Params(TraceTag, false);
	TArray<FHitResult> Hits;
	World->LineTraceMultiByObjectType(Hits, From, To, FCollisionObjectQueryParams(ECC_WorldStatic), Params);
	for (const FHitResult& Hit : Hits)
	{
		const AActor* HitActor = Hit.GetActor();
		if (!HitActor || !HitActor->IsA<ALandscapeProxy>())
		{
			continue; // only the landscape counts here - rocks and cliffs are RTSUnitUtils::IsTargetBehindTerrain's job
		}
		// Ground right at the target (standing on a slope) does not hide it.
		if (FVector::Dist2D(Hit.ImpactPoint, To) > TargetRadius + 100.f)
		{
			return true;
		}
	}
	return false;
}

void URTSLineOfSightSubsystem::RefreshBlockers(double Now)
{
	if (Now - BlockersTime < BlockerRefreshSeconds && Now >= BlockersTime)
	{
		return;
	}
	BlockersTime = Now;
	check(IsInGameThread());

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	TArray<FBlocker> NewBlockers;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		const ABuildingBase* Building = *It;
		if (!IsValid(Building))
		{
			continue;
		}
		const FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle Handle;
		if (Building->GetMassEntityData(EntityManager, Handle) && EntityManager && EntityManager->IsEntityValid(Handle))
		{
			const FMassCombatStatsFragment* Stats = EntityManager->GetFragmentDataPtr<FMassCombatStatsFragment>(Handle);
			if ((Stats && Stats->Health <= 0.f) || DoesEntityHaveTag(*EntityManager, Handle, FMassStateDeadTag::StaticStruct()))
			{
				continue; // ruins do not block
			}
		}

		FBlocker Blocker;
		if (!RTSUnitGeometry::BuildForUnit(Building, Blocker.Shapes))
		{
			continue;
		}
		// The capsule carries the hover enlargement and the avoidance radius - what blocks a shot is the building
		// itself: its BoxCollision box and its mesh box. Only a building without either keeps its capsule.
		if (Blocker.Shapes.bBox || Blocker.Shapes.bMesh)
		{
			Blocker.Shapes.bCapsule = false;
		}
		Blocker.Bounds = RTSUnitGeometry::GetBoundingBox(Blocker.Shapes);
		NewBlockers.Add(MoveTemp(Blocker));
	}
	{
		FRWScopeLock Lock(BlockersLock, SLT_Write);
		Blockers = MoveTemp(NewBlockers);
	}

	// Entries of units that stopped asking (dead, out of combat) - keep the map small.
	FScopeLock Lock(&CacheLock);
	for (auto It = Cache.CreateIterator(); It; ++It)
	{
		if (Now - It.Value().Time > 10.0)
		{
			It.RemoveCurrent();
		}
	}
}
