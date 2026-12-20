// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Avoidance/UnitSeparationProcessor.h"

#include "DrawDebugHelpers.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "NavigationSystem.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h" // UWorld::IsNetMode / NM_Client
#include "ProfilingDebugging/CsvProfiler.h"

// CLIENT-ONLY multiplier for the separation (lateral unit-unit push) force. Separation's lateral shove is the
// main residual client jitter source when many units funnel a tight curve (large Overlap -> strong sideways
// push -> fights the authoritative reconciler). Weakened hard on the client (server keeps full separation, is
// authoritative & smooth). Soft-avoidance (keeps units ON the mesh) is intentionally NOT weakened. Live-tunable.
static TAutoConsoleVariable<float> CVarRTS_ClientSeparationForceScale(
	TEXT("net.RTS.Client.SeparationForceScale"),
	0.1f,
	TEXT("Client-only multiplier for unit-unit separation push (lateral). <1 reduces the tight-curve clump jitter fighting the reconciler. 1=full, 0=off."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_SeparationDiag(
	TEXT("RTS.SeparationDiag"), 0,
	TEXT("1 = log one [SepDiag] line per separation pass: units, pushed, nudges wanted / applied / blocked by the navmesh."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_AlliesMakeWay(
	TEXT("RTS.Sep.MakeWay"), 1,
	TEXT("1 = idle units step aside for allied units that run or chase through them (UUnitSeparationProcessor::bAlliesMakeWay must be on too). 0 = off."),
	ECVF_Default);

namespace
{
	struct FClumpUnitInfo
	{
		FMassEntityHandle Entity;
		FVector Location = FVector::ZeroVector;
		FVector Forward = FVector::ForwardVector;
		int32 TeamId = INDEX_NONE;
		float CapsuleRadius = 0.f;
		/** Tagged BoxCollision box (scaled half extent) - see UUnitSeparationProcessor::bUseBoxShapeForSeparation. */
		bool bUseBox = false;
		FVector BoxExtent = FVector::ZeroVector;
		/** Actor rotation (not the move direction in Forward): the box turns with the body. */
		FQuat Rotation = FQuat::Identity;
		FMassEntityHandle Target;
		bool bUseWorkerStrength = false;

		// NEU: Speichert, ob die Einheit gerade vom SoftAvoidanceProcessor gerettet wird
		bool bIsBracingAgainstWall = false;
		bool bIsFlying = false;
		bool bIsFollowing = false;
		/** FMassAgentCharacteristicsFragment::bResistPush: pushes the others, is never pushed itself. */
		bool bResistPush = false;

		/** FMassAgentCharacteristicsFragment::GetPushWeight - who makes way for whom (RTSPushWeight::Shares). */
		float Weight = 1.f;
		/** FMassAgentCharacteristicsFragment::GetFootprintWeight - Weight ignoring bResistPush (making way when idle). */
		float FootprintWeight = 1.f;

		/** In EntityQuery (gets pushed). False = obstacle only (idle, frozen, just spawned - bStandingUnitsAreObstacles). */
		bool bActive = true;
		/** Attack / Pause state without bCanMoveWhileAttacking: stands while it fights and holds its ground. */
		bool bStanding = false;
		/** Fights in melee right now (FMassCombatStatsFragment::bUseProjectile is false). */
		bool bMelee = false;
		/** On a worker job (gather, deliver, build, repair): keeps the old soft behaviour - no obstacles, no hard
		 *  depenetration - so the economy paths through a crowded base stay open. */
		bool bWorkerJob = false;
		/** Run state with a move goal (MoveTarget.Center): may "arrive" at a unit that already stands on its goal. */
		bool bRunning = false;
		FVector Goal = FVector::ZeroVector;
		/** Run / Chase state (not on a worker job): allied idle units in its path step aside (bAlliesMakeWay). */
		bool bMover = false;
		/** Obstacle in the plain Idle state (not frozen / stopped): may step aside for an allied mover. */
		bool bIdle = false;
	};

	static bool IsWorkerJobChunk(const FMassExecutionContext& C)
	{
		return C.DoesArchetypeHaveTag<FMassStateResourceExtractionTag>() || C.DoesArchetypeHaveTag<FMassStateGoToResourceExtractionTag>()
			|| C.DoesArchetypeHaveTag<FMassStateGoToBaseTag>() || C.DoesArchetypeHaveTag<FMassStateGoToBuildTag>()
			|| C.DoesArchetypeHaveTag<FMassStateBuildTag>() || C.DoesArchetypeHaveTag<FMassStateRepairTag>()
			|| C.DoesArchetypeHaveTag<FMassStateGoToRepairTag>();
	}

	/** How much of a push a unit takes: heavy units are inert (UUnitSeparationProcessor::bHeavyUnitsAreInert). */
	static float PushResponse(const FClumpUnitInfo& Unit, bool bInert, float MinResponse)
	{
		if (!bInert || Unit.Weight <= 1.f)
		{
			return 1.f;
		}
		return FMath::Max(MinResponse, FMath::InvSqrt(Unit.Weight));
	}

	static FVector Horizontal(const FVector& V)
	{
		return FVector(V.X, V.Y, 0.f);
	}

	/**
	 * Center-to-shape-edge distance along a horizontal world direction. Same formula as
	 * FMassAgentCharacteristicsFragment::GetRadiusInDirection (ray from the center to the box edge),
	 * but from the data cached in FClumpUnitInfo. Without a box: the capsule radius.
	 */
	[[maybe_unused]] static float RadiusInDirection(const FClumpUnitInfo& Unit, const FVector& WorldDirection)
	{
		if (!Unit.bUseBox || Unit.BoxExtent.X <= KINDA_SMALL_NUMBER || Unit.BoxExtent.Y <= KINDA_SMALL_NUMBER)
		{
			return Unit.CapsuleRadius;
		}

		FVector LocalDir = Unit.Rotation.UnrotateVector(WorldDirection);
		LocalDir.Z = 0.f;
		if (!LocalDir.Normalize())
		{
			return Unit.CapsuleRadius;
		}

		return 1.0f / FMath::Max(FMath::Abs(LocalDir.X) / Unit.BoxExtent.X, FMath::Abs(LocalDir.Y) / Unit.BoxExtent.Y);
	}

	static bool HasBox(const FClumpUnitInfo& Unit)
	{
		return Unit.bUseBox && Unit.BoxExtent.X > KINDA_SMALL_NUMBER && Unit.BoxExtent.Y > KINDA_SMALL_NUMBER;
	}

	/** Radius of the circle around the unit's footprint (box diagonal or capsule) - only for the distance cull. */
	static float BoundingRadius(const FClumpUnitInfo& Unit)
	{
		return HasBox(Unit) ? FVector2D(Unit.BoxExtent.X, Unit.BoxExtent.Y).Size() : Unit.CapsuleRadius;
	}

	/**
	 * Real 2D penetration of two footprints (box/box: separating axes, box/circle: closest point), shapes scaled by
	 * Scale (the distance multiplier). OutDirAB points from A to B. False = they do not touch.
	 *
	 * The center-line radius sum (RadiusInDirection for both) overestimates two long boxes passing each other
	 * side by side: the center line runs diagonally, the sum is close to a whole vehicle length, and the pair gets
	 * pushed although the boxes are apart - a push that switches on and off while they pass (the jitter reported
	 * 01.12.2026).
	 */
	static bool FootprintPenetration(const FClumpUnitInfo& A, const FClumpUnitInfo& B, float Scale, FVector& OutDirAB, float& OutDepth)
	{
		const FVector2D D(B.Location.X - A.Location.X, B.Location.Y - A.Location.Y);
		auto Axes = [](const FClumpUnitInfo& U, FVector2D& OutX, FVector2D& OutY)
		{
			const FVector Fwd = Horizontal(U.Rotation.GetForwardVector()).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
			OutX = FVector2D(Fwd.X, Fwd.Y);
			OutY = FVector2D(-Fwd.Y, Fwd.X);
		};

		if (HasBox(A) && HasBox(B))
		{
			FVector2D AX, AY, BX, BY;
			Axes(A, AX, AY);
			Axes(B, BX, BY);
			const float AEx = A.BoxExtent.X * Scale, AEy = A.BoxExtent.Y * Scale;
			const float BEx = B.BoxExtent.X * Scale, BEy = B.BoxExtent.Y * Scale;
			const FVector2D TestAxes[4] = { AX, AY, BX, BY };
			float Best = TNumericLimits<float>::Max();
			FVector2D BestAxis = AX;
			for (const FVector2D& N : TestAxes)
			{
				const float ProjA = AEx * FMath::Abs(AX | N) + AEy * FMath::Abs(AY | N);
				const float ProjB = BEx * FMath::Abs(BX | N) + BEy * FMath::Abs(BY | N);
				const float Along = D | N;
				const float Overlap = ProjA + ProjB - FMath::Abs(Along);
				if (Overlap <= 0.f)
				{
					return false; // separating axis
				}
				if (Overlap < Best)
				{
					Best = Overlap;
					BestAxis = Along >= 0.f ? N : -N;
				}
			}
			OutDepth = Best;
			OutDirAB = FVector(BestAxis.X, BestAxis.Y, 0.f);
			return true;
		}

		// Box against circle (either order).
		const bool bABox = HasBox(A);
		const FClumpUnitInfo& BoxUnit = bABox ? A : B;
		const FClumpUnitInfo& CircleUnit = bABox ? B : A;
		FVector2D BX, BY;
		Axes(BoxUnit, BX, BY);
		const FVector2D Rel = bABox ? D : -D; // circle center relative to the box center
		const float Ex = BoxUnit.BoxExtent.X * Scale, Ey = BoxUnit.BoxExtent.Y * Scale;
		const float R = CircleUnit.CapsuleRadius * Scale;
		const float LX = Rel | BX, LY = Rel | BY;
		FVector2D BoxToCircle;
		if (FMath::Abs(LX) <= Ex && FMath::Abs(LY) <= Ey)
		{
			// Center inside the box: out through the nearest face.
			const float ToX = Ex - FMath::Abs(LX), ToY = Ey - FMath::Abs(LY);
			if (ToX < ToY)
			{
				OutDepth = ToX + R;
				BoxToCircle = BX * (LX >= 0.f ? 1.f : -1.f);
			}
			else
			{
				OutDepth = ToY + R;
				BoxToCircle = BY * (LY >= 0.f ? 1.f : -1.f);
			}
		}
		else
		{
			const FVector2D Closest = BX * FMath::Clamp(LX, -Ex, Ex) + BY * FMath::Clamp(LY, -Ey, Ey);
			const FVector2D V = Rel - Closest;
			const float Len = V.Size();
			if (Len >= R)
			{
				return false;
			}
			OutDepth = R - Len;
			BoxToCircle = Len > KINDA_SMALL_NUMBER ? V / Len : BX;
		}
		const FVector2D DirAB = bABox ? BoxToCircle : -BoxToCircle;
		OutDirAB = FVector(DirAB.X, DirAB.Y, 0.f);
		return true;
	}
}

UUnitSeparationProcessor::UUnitSeparationProcessor()
{
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Avoidance;
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Standalone);
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

void UUnitSeparationProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	// ReadWrite: attacking units are nudged directly (see AccumNudge in Execute).
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	// ReadWrite: a unit whose goal is taken by a standing unit arrives where it is (see ArriveAtOccupiedGoal).
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateStopSeparationTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	
	//EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
	//EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);

	ObstacleQuery.Initialize(EntityManager);
	ObstacleQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	ObstacleQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
	ObstacleQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	ObstacleQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	ObstacleQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	ObstacleQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	ObstacleQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	ObstacleQuery.RegisterWithProcessor(*this);

	// Every live unit, idle included - the air pass filters for bIsFlying itself.
	AirQuery.Initialize(EntityManager);
	AirQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	AirQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
	AirQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	AirQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	AirQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	AirQuery.RegisterWithProcessor(*this);
}

void UUnitSeparationProcessor::UpdateAirHeightAvoidance(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	struct FAirUnit
	{
		FMassEntityHandle Entity;
		FVector2D Location = FVector2D::ZeroVector;
		float Z = 0.f;
		float Radius = 0.f;
		float FlyHeight = 0.f;
		float Offset = 0.f;
		float PrevTarget = 0.f;
	};
	TArray<FAirUnit> Air;
	AirQuery.ForEachEntityChunk(Context, [&Air, this](FMassExecutionContext& LocalContext)
	{
		const int32 Num = LocalContext.GetNumEntities();
		const auto Transforms = LocalContext.GetFragmentView<FTransformFragment>();
		auto Characs = LocalContext.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
		for (int32 i = 0; i < Num; ++i)
		{
			FMassAgentCharacteristicsFragment& C = Characs[i];
			if (!C.bIsFlying)
			{
				continue;
			}
			FAirUnit U;
			U.PrevTarget = C.AirAvoidOffsetTarget;
			C.AirAvoidOffsetTarget = 0.f; // nobody overlapping -> back to the normal fly height
			U.Entity = LocalContext.GetEntity(i);
			const FVector L = Transforms[i].GetTransform().GetLocation();
			U.Location = FVector2D(L.X, L.Y);
			U.Z = L.Z;
			U.Radius = (bUseBoxShapeForSeparation && C.bUseBoxComponent)
				? FVector2D(C.BoxExtent.X, C.BoxExtent.Y).Size() : C.CapsuleRadius;
			U.Radius = FMath::Max(U.Radius, 10.f);
			U.FlyHeight = C.FlyHeight;
			U.Offset = C.AirAvoidOffset;
			Air.Add(U);
		}
	});
	if (Air.Num() < 2)
	{
		return;
	}

	TArray<float> Wanted;
	Wanted.SetNumZeroed(Air.Num());
	int32 Pairs = 0;
	for (int32 a = 0; a < Air.Num(); ++a)
	{
		const FAirUnit& A = Air[a];
		for (int32 b = a + 1; b < Air.Num(); ++b)
		{
			const FAirUnit& B = Air[b];
			const float RadiusSum = A.Radius + B.Radius;
			const float Reach = RadiusSum * AirAvoidDistanceMultiplier;
			const float DistSq = FVector2D::DistSquared(A.Location, B.Location);
			if (DistSq >= Reach * Reach)
			{
				continue;
			}
			// 0 at the edge of the reach, 1 when the centers meet; smooth so passing flyers rise and sink gently.
			const float Closeness = FMath::SmoothStep(0.f, 1.f, 1.f - FMath::Sqrt(DistSq) / Reach);
			const float Half = 0.5f * AirAvoidHeightFactor * RadiusSum * Closeness;
			// Who goes up: whoever already has the higher avoid offset (keeps the decision stable while they
			// pass), then the bigger one, then the entity index. 07.12.2026: was the absolute Z - over uneven
			// terrain or a roof the order swapped and the two flyers crossed through each other vertically.
			bool bAUp;
			if (!FMath::IsNearlyEqual(A.Offset, B.Offset, 5.f))
			{
				bAUp = A.Offset > B.Offset;
			}
			else if (!FMath::IsNearlyEqual(A.Radius, B.Radius, 1.f))
			{
				bAUp = A.Radius > B.Radius;
			}
			else
			{
				bAUp = A.Entity.Index < B.Entity.Index;
			}
			Wanted[a] += bAUp ? Half : -Half;
			Wanted[b] += bAUp ? -Half : Half;
			++Pairs;
		}
	}

	for (int32 i = 0; i < Air.Num(); ++i)
	{
		const float MaxDown = AirAvoidMaxDownFraction * FMath::Max(0.f, Air[i].FlyHeight);
		const float NewTarget = FMath::IsNearlyZero(Wanted[i]) ? 0.f : FMath::Clamp(Wanted[i], -MaxDown, AirAvoidMaxUp);
		// Deadband: small changes (a flyer in a clump whose +/- contributions nearly cancel) keep the old target,
		// otherwise the sign of the sum flipped with every small move and the flyer bobbed.
		const float Target = (!FMath::IsNearlyZero(NewTarget) && FMath::Abs(NewTarget - Air[i].PrevTarget) < AirAvoidDeadband)
			? Air[i].PrevTarget : NewTarget;
		if (FMath::IsNearlyZero(Target))
		{
			continue;
		}
		if (FMassAgentCharacteristicsFragment* C = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Air[i].Entity))
		{
			C->AirAvoidOffsetTarget = Target;
		}
	}

	if (CVarRTS_SeparationDiag.GetValueOnGameThread() != 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("[AirSepDiag] flyers=%d overlappingPairs=%d"), Air.Num(), Pairs);
	}
}

void UUnitSeparationProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UUnitSeparationProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitSeparationProcessor);



	TimeSinceLastRun += Context.GetDeltaTimeSeconds();

	// Every frame: this frame's share of the last pass's push (see SpreadPush).
	if (SpreadPush.Num() > 0)
	{
		const float Share = FMath::Min(1.f, Context.GetDeltaTimeSeconds() / FMath::Max(ExecutionInterval, 0.01f));
		EntityQuery.ForEachEntityChunk(Context, [this, Share](FMassExecutionContext& LocalContext)
		{
			// Same exclusions as when the push is collected (casting, aiming, repairing: nothing consumes their force).
			if (LocalContext.DoesArchetypeHaveTag<FMassStateCastingTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStopWhileAimingTag>()
				|| LocalContext.DoesArchetypeHaveTag<FRunAnimationTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStateRepairTag>())
			{
				return;
			}
			auto ForceList = LocalContext.GetMutableFragmentView<FMassForceFragment>();
			for (int32 i = 0; i < LocalContext.GetNumEntities(); ++i)
			{
				if (const FVector* Push = SpreadPush.Find(LocalContext.GetEntity(i)))
				{
					ForceList[i].Value += *Push * Share;
				}
			}
		});
	}

	// Every frame: this frame's share of the last pass's hard depenetration / attack nudge (see SpreadDepen).
	if (SpreadDepen.Num() > 0)
	{
		const float DeltaSeconds = Context.GetDeltaTimeSeconds();
		const float Share = FMath::Min(1.f, DeltaSeconds / FMath::Max(ExecutionInterval, 0.01f));
		const float TurnDegPerSec = ShovedTurnDegreesPerSecond;
		ObstacleQuery.ForEachEntityChunk(Context, [this, Share, DeltaSeconds, TurnDegPerSec](FMassExecutionContext& LocalContext)
		{
			if (LocalContext.DoesArchetypeHaveTag<FMassStateCastingTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStopWhileAimingTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStateRepairTag>())
			{
				return;
			}
			// Running / chasing units turn to their own movement; fighters with a target keep facing it.
			const bool bStandChunk = LocalContext.DoesArchetypeHaveTag<FMassStateIdleTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStatePatrolIdleTag>();
			const bool bFightChunk = LocalContext.DoesArchetypeHaveTag<FMassStateAttackTag>()
				|| LocalContext.DoesArchetypeHaveTag<FMassStatePauseTag>();
			auto TransformList = LocalContext.GetMutableFragmentView<FTransformFragment>();
			const auto CharList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
			const auto StatsList = LocalContext.GetFragmentView<FMassCombatStatsFragment>();
			const auto TargetList = LocalContext.GetFragmentView<FMassAITargetFragment>();
			for (int32 i = 0; i < LocalContext.GetNumEntities(); ++i)
			{
				const FVector* Step = SpreadDepen.Find(LocalContext.GetEntity(i));
				if (!Step)
				{
					continue;
				}
				FTransform& Xf = TransformList[i].GetMutableTransform();
				Xf.SetLocation(Xf.GetLocation() + *Step * Share);

				const bool bMayTurn = bStandChunk || (bFightChunk && !TargetList[i].TargetEntity.IsSet());
				if (TurnDegPerSec > 0.f && bMayTurn && CharList[i].RotatesToMovement && !CharList[i].bIsFlying
					&& !SpreadMakeWayOnly.Contains(LocalContext.GetEntity(i)))
				{
					const FVector Dir = Horizontal(*Step);
					if (Dir.SizeSquared() > 1.f)
					{
						FRotator Rot = Xf.GetRotation().Rotator();
						const float OwnRate = StatsList[i].RotationSpeed * CharList[i].RotationSpeed;
						const float Rate = OwnRate > KINDA_SMALL_NUMBER ? FMath::Min(TurnDegPerSec, OwnRate) : TurnDegPerSec;
						Rot.Yaw = FMath::FixedTurn(Rot.Yaw, Dir.Rotation().Yaw, Rate * DeltaSeconds);
						Xf.SetRotation(Rot.Quaternion());
					}
				}
			}
		});
	}

	if (TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	TimeSinceLastRun -= ExecutionInterval;
	SpreadPush.Reset();
	SpreadDepen.Reset();
	SpreadMakeWayOnly.Reset();

	if (bAirHeightAvoidance)
	{
		UpdateAirHeightAvoidance(EntityManager, Context);
	}

	TArray<FClumpUnitInfo> Units;
	Units.Reserve(256);

	auto GatherFromQuery = [this, &EntityManager, &Units, &Context](FMassExecutionContext& LocalContext)
	{
		const int32 Num = LocalContext.GetNumEntities();
		const auto Transforms = LocalContext.GetFragmentView<FTransformFragment>();
		const auto CombatStats = LocalContext.GetFragmentView<FMassCombatStatsFragment>();
		const auto Characs = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
		const auto Targets = LocalContext.GetFragmentView<FMassAITargetFragment>();
		const auto MoveTargets = LocalContext.GetFragmentView<FMassMoveTargetFragment>();

		UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(Context.GetWorld());

		for (int32 i = 0; i < Num; ++i)
		{
			FVector Location = Transforms[i].GetTransform().GetLocation();
			if (NavSystem && !Characs[i].bIsFlying)
			{
				FNavLocation NavLoc;
				if (!NavSystem->ProjectPointToNavigation(Location, NavLoc, FVector(100.f, 100.f, 300.f)))
				{
					continue;
				}
			}

			FClumpUnitInfo Info;
			Info.Entity = LocalContext.GetEntity(i);
			Info.Location = Location;
			
			const FVector& TargetPos = MoveTargets[i].Center;
			FVector MoveDir = Horizontal(TargetPos - Info.Location);
			if (MoveDir.IsNearlyZero())
			{
				Info.Forward = Transforms[i].GetTransform().GetRotation().GetForwardVector();
			}
			else
			{
				Info.Forward = MoveDir.GetSafeNormal();
			}

			Info.TeamId = CombatStats[i].TeamId;
			Info.CapsuleRadius = Characs[i].CapsuleRadius;
			Info.bUseBox = bUseBoxShapeForSeparation && Characs[i].bUseBoxComponent;
			Info.BoxExtent = Characs[i].BoxExtent;
			Info.Rotation = Transforms[i].GetTransform().GetRotation();
			Info.Target = Targets[i].TargetEntity;
			Info.bIsFlying = Characs[i].bIsFlying;
			Info.bResistPush = Characs[i].bResistPush;
			Info.Weight = Characs[i].GetPushWeight();
			Info.FootprintWeight = Characs[i].GetFootprintWeight();
			Info.bStanding = (LocalContext.DoesArchetypeHaveTag<FMassStateAttackTag>() || LocalContext.DoesArchetypeHaveTag<FMassStatePauseTag>())
				&& !CombatStats[i].bCanMoveWhileAttacking;
			Info.bMelee = !CombatStats[i].bUseProjectile;
			Info.bWorkerJob = IsWorkerJobChunk(LocalContext);
			Info.bRunning = LocalContext.DoesArchetypeHaveTag<FMassStateRunTag>();
			Info.Goal = MoveTargets[i].Center;
			Info.bMover = (Info.bRunning || LocalContext.DoesArchetypeHaveTag<FMassStateChaseTag>()) && !Info.bWorkerJob;
			
			Info.bUseWorkerStrength = DoesEntityHaveTag(EntityManager, Info.Entity, FMassStateResourceExtractionTag::StaticStruct());

			// NEU: Prüfe, ob die Einheit an der Wand steht
			Info.bIsBracingAgainstWall = DoesEntityHaveTag(EntityManager, Info.Entity, FMassSoftAvoidanceTag::StaticStruct());
			Info.bIsFollowing = EntityManager.IsEntityActive(Targets[i].FriendlyTargetEntity);

			/*DoesEntityHaveTag(EntityManager, Info.Entity, FMassStateGoToBaseTag::StaticStruct()) || 
								   DoesEntityHaveTag(EntityManager, Info.Entity, FMassStateResourceExtractionTag::StaticStruct()) ||
								   DoesEntityHaveTag(EntityManager, Info.Entity, FMassStateGoToResourceExtractionTag::StaticStruct());
			*/
			Units.Add(Info);
		}
	};

	EntityQuery.ForEachEntityChunk(Context, GatherFromQuery);

	// Units the pass does not push (idle, frozen, just spawned) are still in the way of the others.
	if (bStandingUnitsAreObstacles && Units.Num() > 0)
	{
		TSet<FMassEntityHandle> ActiveSet;
		ActiveSet.Reserve(Units.Num());
		for (const FClumpUnitInfo& U : Units)
		{
			ActiveSet.Add(U.Entity);
		}
		ObstacleQuery.ForEachEntityChunk(Context, [&Units, &ActiveSet, this](FMassExecutionContext& LocalContext)
		{
			const bool bIdleChunk = LocalContext.DoesArchetypeHaveTag<FMassStateIdleTag>()
				&& !LocalContext.DoesArchetypeHaveTag<FMassStateFrozenTag>()
				&& !LocalContext.DoesArchetypeHaveTag<FMassStateStopMovementTag>()
				&& !LocalContext.DoesArchetypeHaveTag<FMassStateStopSeparationTag>()
				&& !LocalContext.DoesArchetypeHaveTag<FMassStateCastingTag>();
			const int32 Num = LocalContext.GetNumEntities();
			const auto Transforms = LocalContext.GetFragmentView<FTransformFragment>();
			const auto CombatStats = LocalContext.GetFragmentView<FMassCombatStatsFragment>();
			const auto Characs = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
			const auto Targets = LocalContext.GetFragmentView<FMassAITargetFragment>();
			for (int32 i = 0; i < Num; ++i)
			{
				const FMassEntityHandle Entity = LocalContext.GetEntity(i);
				if (Characs[i].bIsBuilding || ActiveSet.Contains(Entity))
				{
					continue;
				}
				const FTransform& Xf = Transforms[i].GetTransform();
				FClumpUnitInfo Info;
				Info.Entity = Entity;
				Info.Location = Xf.GetLocation();
				Info.Forward = Xf.GetRotation().GetForwardVector();
				Info.TeamId = CombatStats[i].TeamId;
				Info.CapsuleRadius = Characs[i].CapsuleRadius;
				Info.bUseBox = bUseBoxShapeForSeparation && Characs[i].bUseBoxComponent;
				Info.BoxExtent = Characs[i].BoxExtent;
				Info.Rotation = Xf.GetRotation();
				Info.Target = Targets[i].TargetEntity;
				Info.bIsFlying = Characs[i].bIsFlying;
				Info.bResistPush = Characs[i].bResistPush;
				Info.Weight = Characs[i].GetPushWeight();
				Info.FootprintWeight = Characs[i].GetFootprintWeight();
				Info.bActive = false;
				Info.bStanding = true;
				Info.bMelee = !CombatStats[i].bUseProjectile;
				Info.bWorkerJob = IsWorkerJobChunk(LocalContext);
				Info.bIdle = bIdleChunk;
				Units.Add(Info);
			}
		});
	}
	
	if (Debug)
	{
		UWorld* World = Context.GetWorld();
		if (Units.Num() > 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("UUnitSeparationProcessor: Processing %d units"), Units.Num());
		}
		for (const auto& Info : Units)
		{
			FVector DebugLocation = Info.Location + FVector(0, 0, 5.f);
			if (Info.bUseBox)
			{
				DrawDebugBox(World, DebugLocation, FVector(Info.BoxExtent.X, Info.BoxExtent.Y, 5.f), Info.Rotation, FColor::Green, false, ExecutionInterval * 2.f, 0, 2.f);
			}
			else
			{
				DrawDebugCircle(World, DebugLocation, Info.CapsuleRadius, 16, FColor::Green, false, ExecutionInterval * 2.f, 0, 2.f, FVector(1, 0, 0), FVector(0, 1, 0));
			}
		}
	}

	if (Units.Num() <= 1)
	{
		return;
	}

	TMap<FMassEntityHandle, FVector> AccumPush;
	AccumPush.Reserve(Units.Num());
	// Direct position correction for units that stand while they attack (Attack / Pause state): the
	// AttackStateProcessor zeroes their force and damps their velocity every tick, so a push never moved
	// them and attackers stayed stacked inside each other (reported 02.12.2026 at the SalvoDroid).
	TMap<FMassEntityHandle, FVector> AccumNudge;
	// Units that make way alone (see "Who holds its ground"): moved out of the other footprint directly.
	TMap<FMassEntityHandle, FVector> AccumDepen;
	// Units walking to a point a standing unit already occupies: they arrive where they touch it.
	TSet<FMassEntityHandle> ArriveAtOccupiedGoal;
	// Idle units stepping out of the path of an allied mover (bAlliesMakeWay), before it touches them.
	TMap<FMassEntityHandle, FVector> AccumMakeWay;
	const bool bMakeWayOn = bAlliesMakeWay && MakeWayStepPerRun > 0.f && CVarRTS_AlliesMakeWay.GetValueOnGameThread() != 0;
	// Mover ahead of Stander, Stander inside the corridor the mover sweeps: Stander steps to the near side out of it.
	auto TryMakeWay = [this, &AccumMakeWay](const FClumpUnitInfo& Mover, const FClumpUnitInfo& Stander)
	{
		if (!Mover.bMover || !Stander.bIdle || Stander.bWorkerJob || Stander.bIsFlying)
		{
			return;
		}
		// A clearly heavier VEHICLE (box footprint) keeps standing - the mover drives around it (the avoidance sees it).
		// By footprint, not bResistPush, and robots without a box step aside too (20.12.2026: idle EdgeDancers never
		// made way - resist-push is about holding ground in a fight, not about blocking allies when idle).
		if (Stander.bUseBox && Stander.FootprintWeight >= Mover.FootprintWeight * RTSPushWeight::HeavyRatio)
		{
			return;
		}
		const float MoverRadius = BoundingRadius(Mover);
		const float StanderRadius = BoundingRadius(Stander);
		// The mover is headed for this unit: it arrives there (ArriveAtOccupiedGoal), nobody has to step aside.
		if (FVector::Dist2D(Mover.Goal, Stander.Location) <= MoverRadius + StanderRadius)
		{
			return;
		}
		const FVector Fwd = Horizontal(Mover.Forward).GetSafeNormal();
		if (Fwd.IsNearlyZero())
		{
			return;
		}
		const FVector Rel = Horizontal(Stander.Location - Mover.Location);
		const float Along = Rel | Fwd;
		const float Reach = FMath::Min(MoverRadius + StanderRadius + MakeWayLookAhead,
			FVector::Dist2D(Mover.Goal, Mover.Location) + StanderRadius);
		if (Along <= 0.f || Along > Reach)
		{
			return;
		}
		const FVector Right(-Fwd.Y, Fwd.X, 0.f);
		const float Lateral = Rel | Right;
		const float Needed = MoverRadius + StanderRadius + MakeWayMargin;
		if (FMath::Abs(Lateral) >= Needed)
		{
			return;
		}
		// Dead ahead: a fixed side per unit, so a row of units opens up and the side does not flip between passes.
		const float Side = FMath::Abs(Lateral) > 2.f ? FMath::Sign(Lateral) : ((Stander.Entity.Index & 1) ? 1.f : -1.f);
		AccumMakeWay.FindOrAdd(Stander.Entity) += Right * (Side * (Needed - FMath::Abs(Lateral)));
	};

	for (int32 a = 0; a < Units.Num(); ++a)
	{
		const FClumpUnitInfo& A = Units[a];
		for (int32 b = a + 1; b < Units.Num(); ++b)
		{
			const FClumpUnitInfo& B = Units[b];

			if (A.bIsFlying != B.bIsFlying || (!A.bActive && !B.bActive))
			{
				continue;
			}
			// Workers on a job and the obstacles: as before 18.12.2026 (they did not see each other).
			if ((!A.bActive || !B.bActive) && (A.bWorkerJob || B.bWorkerJob))
			{
				continue;
			}

			const bool bSameTeam = (A.TeamId == B.TeamId);

			if (bOnlySeparateWhenSameTarget && bSameTeam)
			{
				if (A.Target != B.Target || !A.Target.IsSet())
				{
					continue;
				}
			}

			const FVector Delta = Horizontal(B.Location - A.Location);
			const float DistSq = Delta.SizeSquared();

			// Allies make way (before the distance cull: the look-ahead reaches further than the contact).
			if (bMakeWayOn && bSameTeam && !A.bWorkerJob && !B.bWorkerJob
				&& DistSq < FMath::Square(BoundingRadius(A) + BoundingRadius(B) + MakeWayLookAhead))
			{
				TryMakeWay(A, B);
				TryMakeWay(B, A);
			}

			const float DistanceMultiplier = bSameTeam ? DistanceMultiplierFriendly : DistanceMultiplierEnemy;
			// Box units (bUseBoxShapeForSeparation): the real overlap of the footprints, see FootprintPenetration.
			// Two capsule units take the old path unchanged.
			const bool bBoxPair = (HasBox(A) || HasBox(B)) && DistSq > KINDA_SMALL_NUMBER;
			const float Desired = bBoxPair
				? (BoundingRadius(A) + BoundingRadius(B)) * DistanceMultiplier
				: FMath::Max(1.f, A.CapsuleRadius + B.CapsuleRadius) * DistanceMultiplier;

			// A long box can need more than MaxCheckRadius - never cull a pair that still overlaps.
			if (MaxCheckRadius > 0.f && DistSq > FMath::Square(FMath::Max(MaxCheckRadius, Desired)))
			{
				continue;
			}

			FVector DirAB = FVector(1, 0, 0);
			float Overlap = 0.f;
			bool bTouching = false;
			if (bBoxPair)
			{
				FVector AxisAB;
				// The box is the real footprint: no 20 % safety margin (DistanceMultiplierFriendly) on top. With it a
				// tank that fits through a gap between two vehicles still "touched" both and was pushed from both sides.
				bTouching = FootprintPenetration(A, B, FMath::Min(DistanceMultiplier, 1.05f), AxisAB, Overlap);
				// The box decides IF and HOW DEEP they touch - the push direction stays the center line. The
				// separating axis jumps between the box's long and short axis (and between the left and the right
				// neighbour) while a vehicle squeezes through a gap; the two side pushes then stopped cancelling
				// and alternated, and the tank rocked left and right (reported 02.12.2026). The center line turns
				// continuously, like the capsule path always did.
				DirAB = Delta * FMath::InvSqrt(DistSq);
				// Soft start instead of a step: a penetration of a few units must not kick at full strength.
				Overlap = Overlap * FMath::Clamp(Overlap / 20.f, 0.25f, 1.f);
			}
			else if (DistSq < Desired * Desired)
			{
				const float Dist = FMath::Sqrt(FMath::Max(1.f, DistSq));
				DirAB = (Dist > KINDA_SMALL_NUMBER) ? (Delta / Dist) : FVector(1, 0, 0);
				Overlap = Desired - Dist;
				bTouching = true;
			}

			if (bTouching)
			{
				// Two units sent to the same point (18.12.2026): the first one arrives and stands, the next one is pushed
				// off it and never reaches the goal - it circled and turned on the spot. Touching a standing unit that
				// covers its goal counts as arrived.
				if (bStandingUnitsAreObstacles)
				{
					auto GoalTaken = [](const FClumpUnitInfo& Mover, const FClumpUnitInfo& Stander)
					{
						return Mover.bRunning && !Stander.bActive && !Mover.bWorkerJob
							&& FVector::Dist2D(Mover.Goal, Stander.Location) <= BoundingRadius(Stander) + BoundingRadius(Mover) * 1.1f + 30.f;
					};
					if (GoalTaken(A, B)) { ArriveAtOccupiedGoal.Add(A.Entity); }
					if (GoalTaken(B, A)) { ArriveAtOccupiedGoal.Add(B.Entity); }
				}

				float StrengthA = A.bUseWorkerStrength ? RepulsionStrengthWorker : (bSameTeam ? RepulsionStrengthFriendly : RepulsionStrengthEnemy);
				float StrengthB = B.bUseWorkerStrength ? RepulsionStrengthWorker : (bSameTeam ? RepulsionStrengthFriendly : RepulsionStrengthEnemy);

				if (A.bIsFollowing) StrengthA *= 0.5f;
				if (B.bIsFollowing) StrengthB *= 0.5f;

				const FVector RightA = FVector(-A.Forward.Y, A.Forward.X, 0.f);
				float LateralAmountA = DirAB | RightA;
				if (FMath::Abs(LateralAmountA) < KINDA_SMALL_NUMBER)
				{
					LateralAmountA = (A.Entity.Index < B.Entity.Index) ? 1.0f : -1.0f;
				}
				FVector PushA = RightA * (-LateralAmountA * Overlap * StrengthA);

				const FVector RightB = FVector(-B.Forward.Y, B.Forward.X, 0.f);
				float LateralAmountB = DirAB | RightB;
				if (FMath::Abs(LateralAmountB) < KINDA_SMALL_NUMBER)
				{
					LateralAmountB = (B.Entity.Index < A.Entity.Index) ? 1.0f : -1.0f;
				}
				FVector PushB = RightB * (LateralAmountB * Overlap * StrengthB);

				// GEÄNDERT: Wende die Kraft NUR an, wenn die Einheit nicht an der Wand lehnt!
				// So stoßen die Einheiten an der Wand die Crowd zurück, lassen sich aber nicht durch die Wand quetschen.
				// Weight (12.12.2026, tanks were shoved aside by soldiers): a clearly heavier unit stands its ground and
				// the lighter one makes way alone; similar weights share by their ratio; two equal units behave as
				// before. bResistPush is "infinitely heavy" - two heavy units (two SalvoDroids) still both make way,
				// otherwise neither moved and they stayed inside each other for good (reported 02.12.2026).
				float ShareA = 1.f, ShareB = 1.f;
				RTSPushWeight::Shares(A.Weight, B.Weight, ShareA, ShareB);

				// Who holds its ground (18.12.2026): a unit that is not pushed at all (obstacle), a unit that stands
				// while it fights against one that walks into it, and the target of an enemy melee attacker. The
				// other one makes way alone - unless it is clearly heavier (a tank still shoves soldiers aside).
				{
					bool bAHolds = !A.bActive || (A.bStanding && !B.bStanding);
					bool bBHolds = !B.bActive || (B.bStanding && !A.bStanding);
					bool bMeleePair = false;
					if (!bSameTeam && bMeleeAttackerYieldsToTarget)
					{
						const bool bAHitsB = A.bMelee && A.Target == B.Entity;
						const bool bBHitsA = B.bMelee && B.Target == A.Entity;
						if (bAHitsB != bBHitsA)
						{
							bAHolds = bBHitsA;
							bBHolds = bAHitsB;
							bMeleePair = true; // weight does not matter: a big melee unit must not shove its target
						}
					}
					if (bAHolds != bBHolds)
					{
						const bool bHolderMuchLighter = !bMeleePair && (bAHolds
							? (B.Weight >= A.Weight * RTSPushWeight::HeavyRatio)
							: (A.Weight >= B.Weight * RTSPushWeight::HeavyRatio));
						if (bHolderMuchLighter)
						{
							// The heavy one walks on; the light one gets out of its way.
							ShareA = bAHolds ? 2.f : 0.f;
							ShareB = bAHolds ? 0.f : 2.f;
						}
						else
						{
							ShareA = bAHolds ? 0.f : 2.f;
							ShareB = bAHolds ? 2.f : 0.f;
						}
					}
				}
				// Units that are not pushed (obstacles) never take force - only the hard depenetration below.
				if (!A.bActive && ShareA > 0.f && ShareB > 0.f) { ShareB = 2.f; ShareA = 0.f; }
				if (!B.bActive && ShareB > 0.f && ShareA > 0.f) { ShareA = 2.f; ShareB = 0.f; }

				// Hard depenetration: whoever makes way alone is moved out of the footprint directly.
				if (HardDepenetrationPerRun > 0.f && !A.bWorkerJob && !B.bWorkerJob)
				{
					if (ShareB <= 0.f && ShareA > 0.f && !A.bIsBracingAgainstWall)
					{
						AccumDepen.FindOrAdd(A.Entity) += -DirAB * Overlap;
					}
					else if (ShareA <= 0.f && ShareB > 0.f && !B.bIsBracingAgainstWall)
					{
						AccumDepen.FindOrAdd(B.Entity) += DirAB * Overlap;
					}
				}
				const float ResponseA = PushResponse(A, bHeavyUnitsAreInert, MinHeavyPushResponse);
				const float ResponseB = PushResponse(B, bHeavyUnitsAreInert, MinHeavyPushResponse);
				// The light unit against a clearly heavier one that stands its ground: its push is lateral to its own
				// heading, which is ~0 when it walks straight at the tank - it walked right through the tank (reported
				// 14.12.2026; before the weights the tank was shoved aside instead). It slides around the heavy unit:
				// at least half the lateral push (side from the current offset) plus a part out of the footprint.
				constexpr float MinLateralWhenMakingWay = 0.5f;
				constexpr float RadialWhenMakingWay = 0.5f;
				if (ShareB <= 0.f && ShareA > 0.f)
				{
					const float Lateral = FMath::Sign(LateralAmountA) * FMath::Max(FMath::Abs(LateralAmountA), MinLateralWhenMakingWay);
					PushA = RightA * (-Lateral * Overlap * StrengthA) - DirAB * (Overlap * StrengthA * RadialWhenMakingWay);
				}
				else if (ShareA <= 0.f && ShareB > 0.f)
				{
					const float Lateral = FMath::Sign(LateralAmountB) * FMath::Max(FMath::Abs(LateralAmountB), MinLateralWhenMakingWay);
					PushB = RightB * (Lateral * Overlap * StrengthB) + DirAB * (Overlap * StrengthB * RadialWhenMakingWay);
				}
				// Making way alone with the hard depenetration: that already takes it out of the footprint, the force
				// only steers it aside - at full strength on top a running unit shoved by a tank got too much swing.
				const bool bDepenActive = HardDepenetrationPerRun > 0.f && !A.bWorkerJob && !B.bWorkerJob;
				const float AloneScaleA = (bDepenActive && ShareB <= 0.f && !A.bStanding) ? MakeWayAloneForceScale : 1.f;
				const float AloneScaleB = (bDepenActive && ShareA <= 0.f && !B.bStanding) ? MakeWayAloneForceScale : 1.f;
				if (A.bActive && !A.bIsBracingAgainstWall && ShareA > 0.f)
				{
					AccumPush.FindOrAdd(A.Entity) += PushA * (ShareA * ResponseA * AloneScaleA);
					if (ShareB > 0.f) // making way alone: the hard depenetration moves it
					{
						AccumNudge.FindOrAdd(A.Entity) += -DirAB * (Overlap * 0.5f * ShareA * ResponseA);
					}
				}

				if (B.bActive && !B.bIsBracingAgainstWall && ShareB > 0.f)
				{
					AccumPush.FindOrAdd(B.Entity) += PushB * (ShareB * ResponseB * AloneScaleB);
					if (ShareA > 0.f)
					{
						AccumNudge.FindOrAdd(B.Entity) += DirAB * (Overlap * 0.5f * ShareB * ResponseB);
					}
				}

				if (Debug)
				{
					UWorld* World = Context.GetWorld();
					FVector LineStartA = A.Location + FVector(0, 0, 5.f);
					FVector LineStartB = B.Location + FVector(0, 0, 5.f);
					DrawDebugLine(World, LineStartA, LineStartA + PushA * 0.1f, FColor::Red, false, ExecutionInterval * 2.f, 0, 2.f);
					DrawDebugLine(World, LineStartB, LineStartB + PushB * 0.1f, FColor::Red, false, ExecutionInterval * 2.f, 0, 2.f);
				}
			}
		}
	}

	// Arrived at an occupied goal: the goal moves to where the unit stands, the RunStateProcessor stops it (server).
	if (ArriveAtOccupiedGoal.Num() > 0)
	{
		const UWorld* ArrWorld = Context.GetWorld();
		if (!(ArrWorld && ArrWorld->IsNetMode(NM_Client)))
		{
			EntityQuery.ForEachEntityChunk(Context, [&ArriveAtOccupiedGoal](FMassExecutionContext& LocalContext)
			{
				if (!LocalContext.DoesArchetypeHaveTag<FMassStateRunTag>())
				{
					return;
				}
				auto MoveTargetList = LocalContext.GetMutableFragmentView<FMassMoveTargetFragment>();
				const auto TransformList = LocalContext.GetFragmentView<FTransformFragment>();
				for (int32 i = 0; i < LocalContext.GetNumEntities(); ++i)
				{
					if (ArriveAtOccupiedGoal.Contains(LocalContext.GetEntity(i)))
					{
						const FVector Here = TransformList[i].GetTransform().GetLocation();
						MoveTargetList[i].Center = FVector(Here.X, Here.Y, MoveTargetList[i].Center.Z);
					}
				}
			});
			if (CVarRTS_SeparationDiag.GetValueOnGameThread() != 0)
			{
				UE_LOG(LogTemp, Warning, TEXT("[SepDiag] arrived at an occupied goal=%d"), ArriveAtOccupiedGoal.Num());
			}
		}
	}

	// Hard depenetration (server / standalone only; clients follow the replication). Any state except the ones that
	// must not slide (cast, aim, repair); never off the navmesh.
	{
		const UWorld* DepWorld = Context.GetWorld();
		const bool bDepenWanted = AccumDepen.Num() > 0 && HardDepenetrationPerRun > 0.f;
		if ((bDepenWanted || AccumMakeWay.Num() > 0) && !(DepWorld && DepWorld->IsNetMode(NM_Client)))
		{
			UNavigationSystemV1* DepNav = UNavigationSystemV1::GetCurrent(Context.GetWorld());
			const float MaxStep = HardDepenetrationPerRun;
			const float MaxMakeWay = MakeWayStepPerRun;
			int32 Moved = 0;
			int32 MadeWay = 0;
			ObstacleQuery.ForEachEntityChunk(Context, [this, &AccumDepen, &AccumMakeWay, DepNav, MaxStep, MaxMakeWay, &Moved, &MadeWay](FMassExecutionContext& LocalContext)
			{
				if (LocalContext.DoesArchetypeHaveTag<FMassStateCastingTag>()
					|| LocalContext.DoesArchetypeHaveTag<FMassStopWhileAimingTag>()
					|| LocalContext.DoesArchetypeHaveTag<FMassStateRepairTag>())
				{
					return;
				}
				const auto TransformList = LocalContext.GetFragmentView<FTransformFragment>();
				const auto CharList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
				for (int32 i = 0; i < LocalContext.GetNumEntities(); ++i)
				{
					const FVector* Depen = MaxStep > 0.f ? AccumDepen.Find(LocalContext.GetEntity(i)) : nullptr;
					const FVector* MakeWay = AccumMakeWay.Find(LocalContext.GetEntity(i));
					if (!Depen && !MakeWay)
					{
						continue;
					}
					FVector Step = Depen ? Horizontal(*Depen).GetClampedToMaxSize(MaxStep) : FVector::ZeroVector;
					if (MakeWay)
					{
						Step += Horizontal(*MakeWay).GetClampedToMaxSize(MaxMakeWay);
					}
					if (Step.SizeSquared() < 1.f)
					{
						continue;
					}
					const FVector From = TransformList[i].GetTransform().GetLocation();
					if (DepNav && !CharList[i].bIsFlying)
					{
						FVector Hit;
						if (UNavigationSystemV1::NavigationRaycast(DepNav->GetWorld(), From, From + Step.GetSafeNormal() * (Step.Size() + 40.f), Hit))
						{
							continue;
						}
					}
					// Paid out over the next frames (SpreadDepen), not as one jump.
					SpreadDepen.FindOrAdd(LocalContext.GetEntity(i)) += Step;
					if (!Depen)
					{
						// Only stepping aside: a side step, no turn towards the step (ShovedTurnDegreesPerSecond).
						SpreadMakeWayOnly.Add(LocalContext.GetEntity(i));
						++MadeWay;
					}
					else
					{
						++Moved;
					}
				}
			});
			if (CVarRTS_SeparationDiag.GetValueOnGameThread() != 0)
			{
				UE_LOG(LogTemp, Warning, TEXT("[SepDiag] depenetration wanted=%d moved=%d makeWayWanted=%d madeWay=%d"), AccumDepen.Num(), Moved, AccumMakeWay.Num(), MadeWay);
			}
		}
	}

	if (AccumPush.Num() == 0)
	{
		return;
	}

	// KEIN SCHUB AUF FLAECHEN OHNE NAVMESH.
	//
	// Der Trennschub ist eine reine Kraft in der Ebene - er fragt nicht, wohin er schiebt. In enger
	// Formation an einer Klippe summieren sich die Schuebe mehrerer Nachbarn, die Einheit wird ueber
	// die Kante gedrueckt, und HandleGroundAndHeight zieht sie anschliessend auf das gefundene
	// Gelaende OBEN. Ergebnis: Einheiten stehen auf Klippen, auf denen kein Navigationsnetz liegt,
	// und finden von dort keinen Weg zurueck.
	//
	// Die Eingangspruefung weiter oben schaut nur, ob die Einheit AKTUELL auf dem Netz steht - nicht,
	// ob das Ziel des Schubs es auch tut. Genau diese Luecke wird hier geschlossen: eine Vorausschau
	// in Schubrichtung, und faellt sie neben das Netz, entfaellt der Schub fuer diese Einheit.
	//
	// Kosten: eine zweite Projektion je geschobener Einheit und Durchlauf. Der Prozessor laeuft
	// getaktet (ExecutionInterval), nicht je Bild, und schiebt ohnehin nur die Einheiten, die sich
	// draengen - nicht die ganze Armee.
	UNavigationSystemV1* NavCheck = UNavigationSystemV1::GetCurrent(Context.GetWorld());
	if (NavCheck && SeparationNavLookahead > 0.f)
	{
		int32 Verworfen = 0;
		for (const FClumpUnitInfo& Info : Units)
		{
			// Flyers cannot be pushed over an edge, and they are above the navmesh anyway: the raycast
			// from up there always reported a hit and dropped every push between air units.
			if (Info.bIsFlying)
			{
				continue;
			}
			FVector* Push = AccumPush.Find(Info.Entity);
			if (!Push)
			{
				continue;
			}
			const FVector Richtung = Horizontal(*Push).GetSafeNormal();
			if (Richtung.IsNearlyZero())
			{
				continue;
			}

			// Vorausschau etwas ueber Agentenbreite, damit der Schub gestoppt wird, BEVOR die
			// Einheit auf der Kante steht - nicht erst, wenn sie schon darueber hinaus ist.
			const FVector Vorausschau = Info.Location + Richtung * SeparationNavLookahead;

			// Navmesh-Strahl statt Punktprojektion: die Projektion (Box 60/60/200) fand an einer Klippe
			// das Netz UNTEN neben dem Zielpunkt und liess den Schub durch. Der Strahl bleibt auf dem
			// Netz und meldet die Kante.
			FVector Hit;
			if (UNavigationSystemV1::NavigationRaycast(NavCheck->GetWorld(), Info.Location, Vorausschau, Hit))
			{
				*Push = FVector::ZeroVector;
				++Verworfen;
			}
		}
		if (Verworfen > 0)
		{
			UE_LOG(LogTemp, VeryVerbose, TEXT("[Separation] %d Schuebe verworfen (Ziel ohne NavMesh)"), Verworfen);
		}
	}

	// Weaken the separation push on the client only (server stays authoritative at full strength).
	const UWorld* SepWorld = Context.GetWorld();
	const float ClientSepScale = (SepWorld && SepWorld->IsNetMode(NM_Client))
		? CVarRTS_ClientSeparationForceScale.GetValueOnAnyThread() : 1.f;

	// Attacking units: move the transform itself, server / standalone only (clients follow the replication),
	// at most MaxNudgePerRun per pass and never off the navmesh.
	const bool bMayNudge = !(SepWorld && SepWorld->IsNetMode(NM_Client)) && AccumNudge.Num() > 0;
	if (bMayNudge)
	{
		constexpr float MaxNudgePerRun = 8.f;
		UNavigationSystemV1* NudgeNav = UNavigationSystemV1::GetCurrent(Context.GetWorld());
		int32 Nudged = 0, NavBlocked = 0, InAttackChunk = 0, NotAttacking = 0, CanMove = 0, TooSmall = 0;
		auto NudgeQuery = [this, &AccumNudge, NudgeNav, MaxNudgePerRun, &Nudged, &NavBlocked, &InAttackChunk, &NotAttacking, &CanMove, &TooSmall](FMassExecutionContext& LocalContext)
		{
			const int32 Num = LocalContext.GetNumEntities();
			if (!LocalContext.DoesArchetypeHaveTag<FMassStateAttackTag>() && !LocalContext.DoesArchetypeHaveTag<FMassStatePauseTag>())
			{
				for (int32 i = 0; i < Num; ++i)
				{
					NotAttacking += AccumNudge.Contains(LocalContext.GetEntity(i)) ? 1 : 0;
				}
				return;
			}
			if (LocalContext.DoesArchetypeHaveTag<FMassStateCastingTag>() || LocalContext.DoesArchetypeHaveTag<FMassStopWhileAimingTag>())
			{
				return;
			}
			const auto TransformList = LocalContext.GetFragmentView<FTransformFragment>();
			const auto StatsList = LocalContext.GetFragmentView<FMassCombatStatsFragment>();
			const auto CharList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
			for (int32 i = 0; i < Num; ++i)
			{
				const FVector* Nudge = AccumNudge.Find(LocalContext.GetEntity(i));
				if (!Nudge)
				{
					continue;
				}
				++InAttackChunk;
				if (StatsList[i].bCanMoveWhileAttacking)
				{
					++CanMove;
					continue; // moves anyway, the force reaches it
				}
				FVector Step = Horizontal(*Nudge).GetClampedToMaxSize(MaxNudgePerRun);
				if (Step.SizeSquared() < 0.25f)
				{
					++TooSmall;
					continue;
				}
				const FVector From = TransformList[i].GetTransform().GetLocation();
				if (NudgeNav && !CharList[i].bIsFlying)
				{
					FVector Hit;
					if (UNavigationSystemV1::NavigationRaycast(NudgeNav->GetWorld(), From, From + Step.GetSafeNormal() * 60.f, Hit))
					{
						++NavBlocked;
						continue; // would leave the navmesh
					}
				}
				// Paid out over the next frames (SpreadDepen), not as one jump.
				SpreadDepen.FindOrAdd(LocalContext.GetEntity(i)) += Step;
				++Nudged;
			}
		};
		EntityQuery.ForEachEntityChunk(Context, NudgeQuery);
		if (CVarRTS_SeparationDiag.GetValueOnGameThread() != 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("[SepDiag] units=%d pushed=%d nudgeWanted=%d inAttack=%d notAttacking=%d canMove=%d tooSmall=%d nudged=%d navBlocked=%d"),
				Units.Num(), AccumPush.Num(), AccumNudge.Num(), InAttackChunk, NotAttacking, CanMove, TooSmall, Nudged, NavBlocked);
		}
	}

	// Paid out over the next frames (see SpreadPush). Units that stand still for a cast or an aim, and repairing
	// workers, are skipped when it is paid out - nothing consumes their force (it used to be paid in one frame when
	// the cast ended, and repairing workers jittered at the building).
	SpreadPush.Reserve(AccumPush.Num());
	for (const TPair<FMassEntityHandle, FVector>& Pair : AccumPush)
	{
		SpreadPush.Add(Pair.Key, Horizontal(Pair.Value) * ClientSepScale);
	}
}
