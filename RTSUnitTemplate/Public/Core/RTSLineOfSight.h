// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassEntityHandle.h"
#include "Subsystems/WorldSubsystem.h"
#include "Misc/ScopeRWLock.h"
#include "Core/RTSUnitGeometry.h"
#include "RTSLineOfSight.generated.h"

struct FMassAgentCharacteristicsFragment;
struct FMassCombatStatsFragment;
class AUnitBase;
class UMassActorBindingComponent;

/**
 * Line of sight for direct-fire ranged units (12.12.2026).
 *
 * A ranged unit with a straight projectile only switches from chasing to shooting when nothing but units and energy
 * walls stand between it and its target. Blockers are:
 *  - the landscape (hills), by a trace against static world that only counts landscape hits,
 *  - buildings, by MATH against their captured shapes (RTSUnitGeometry: BoxCollision box and mesh box), no trace.
 * Units never block, energy walls never block (shots go through them and the wall catches the projectile as before).
 * Arc projectiles (ArcHeight > 0), melee units and units with bRequiresLineOfSight = false are not affected; for them
 * only the older cliff check (RTSUnitUtils::IsTargetBehindTerrain) applies, unchanged.
 *
 * Why math for buildings: no collision channel in the project config (works in every project that uses the plugin),
 * no collision settings on every building blueprint, and the shapes are the same ones hover, wall snap and path
 * check already use - one geometry for the building.
 *
 * Cost (800 entities at 60 fps): results are cached per attacker entity and only renewed when the cache is older
 * than RTS.LOS.CacheSeconds or attacker/target moved more than RTS.LOS.MoveTolerance; landscape traces are capped
 * per frame (RTS.LOS.MaxTracesPerFrame), above the cap the cached answer is used. Pause asks once per attack cycle.
 *
 * Replication: client and server call the same function at the same decision points (Chase arrival, Pause
 * re-decision), with the same inputs (entity transform, LastKnownLocation, replicated buildings) - client prediction
 * and server decision agree; the server stays authoritative.
 *
 * Threads: the state processors call it from Mass WORKER threads (measured 12.12.2026: an actor iterator in there
 * asserted IsInGameThread). The building list is therefore rebuilt only in Tick (game thread) and read under a lock;
 * the cache and the frame budget have their own lock; debug lines are drawn on the game thread only.
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSLineOfSightSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(URTSLineOfSightSubsystem, STATGROUP_Tickables); }

	/**
	 * True when the target cannot be shot at from here: the older cliff check for every unit, plus - for units with
	 * Stats.bRequiresLineOfSight - landscape and buildings on the line. Cached per Attacker (see class comment).
	 */
	static bool IsTargetHidden(const UWorld* World, const FMassEntityHandle Attacker,
		const FMassAgentCharacteristicsFragment& AttackerChar, const FMassCombatStatsFragment& AttackerStats,
		const FVector& AttackerLocation, const FVector& TargetLocation, const FMassAgentCharacteristicsFragment* TargetChar);

	/** Does this unit need a free line to shoot (projectile without arc, flag on the binding component)? */
	static bool UnitRequiresLineOfSight(const AUnitBase& Unit, const UMassActorBindingComponent* Binding);

	virtual void Deinitialize() override;

private:
	struct FBlocker
	{
		RTSUnitGeometry::FShapeSet Shapes;
		FBox Bounds;
	};

	struct FCacheEntry
	{
		double Time = 0.0;
		FVector From = FVector::ZeroVector;
		FVector To = FVector::ZeroVector;
		bool bBlocked = false;
	};

	bool IsBlocked(const FMassEntityHandle Attacker, const FVector& From, const FVector& To, float TargetRadius);
	bool IsBlockedByBuilding(const FVector& From, const FVector& To) const;
	bool IsBlockedByLandscape(const FVector& From, const FVector& To, float TargetRadius) const;
	void RefreshBlockers(double Now);

	TArray<FBlocker> Blockers;
	double BlockersTime = -1000.0;
	mutable FRWLock BlockersLock;

	TMap<FMassEntityHandle, FCacheEntry> Cache;
	FCriticalSection CacheLock;

	uint64 TraceFrame = 0;
	int32 TracesThisFrame = 0;

	/** RTS.LOS.Debug: counters for the 5 s summary in the log. */
	int32 StatQueries = 0;
	int32 StatComputed = 0;
	int32 StatCacheHits = 0;
	int32 StatBudgetHits = 0;
	int32 StatBlockedBuilding = 0;
	int32 StatBlockedLandscape = 0;
	double StatStart = -1.0;
	void ReportStats(double Now);
};
