// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/EnergyWallFieldProcessor.h"

#include "MassExecutionContext.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Steering/MassSteeringFragments.h"
#include "EngineUtils.h"
#include "Components/BoxComponent.h"
#include "DrawDebugHelpers.h"
#include "AbilitySystemComponent.h"
#include "GameplayEffect.h"
#include "Actors/EnergyWall.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"

namespace
{
	/** A wall, as the processor needs it for this pass. */
	struct FWallVolume
	{
		AEnergyWall* Wall = nullptr;
		FTransform   ToWorld;      // World matrix of the box
		FTransform   ToLocal;      // its inverse, now only used for the height test
		FVector      HalfSize = FVector::ZeroVector;
		int32        TeamId = 0;

		// The wall as a segment in XY (01.10.2026). End points are the tower centers, NOT
		// the ends of the NavObstacleBox - it sticks out by MinPadding+AgentRadiusPadding (200 uu) beyond
		// each tower, and it is exactly into this invisible "blade" that the separation push pressed
		// a tower's attackers.
		FVector2D    A = FVector2D::ZeroVector;
		FVector2D    Dir = FVector2D(1.f, 0.f);   // Unit vector A -> B
		float        Length = 0.f;
		float        HalfThickness = 0.f;
		FVector2D    BoundsMin = FVector2D::ZeroVector;   // Coarse test: hull of the segment
		FVector2D    BoundsMax = FVector2D::ZeroVector;
	};
}

UEnergyWallFieldProcessor::UEnergyWallFieldProcessor()
{
	// AFTER ALL THREE force sources of the avoidance group (01.10.2026). That is the whole point:
	// separation push (UnitSeparationProcessor), soft avoidance (UnitSoftAvoidanceProcessor) and
	// moving avoidance (UnitMovingAvoidanceProcessor) are then already in the force, and
	// this processor can take out the part that points into the wall.
	// Previously only the separation push was listed here. But UnitMovingAvoidanceProcessor SETS the force
	// (Force.Value = ..., not +=) - if it happened to run afterwards, this processor's correction
	// was simply overwritten, and which order came out was decided by the
	// dependency solver, not by the code.
	// Cycle-free: none of the three names this processor in ExecuteBefore/After, and the
	// movement application (UnitApplyMassMovementProcessor, group Movement) runs after
	// the whole avoidance group anyway - so it sees the corrected force and velocity.
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Avoidance;
	ExecutionOrder.ExecuteAfter.Add(TEXT("UnitSeparationProcessor"));
	ExecutionOrder.ExecuteAfter.Add(TEXT("UnitSoftAvoidanceProcessor"));
	ExecutionOrder.ExecuteAfter.Add(TEXT("UnitMovingAvoidanceProcessor"));
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Standalone);
	bAutoRegisterWithProcessingPhases = true;
	// Reads actors (walls, towers, ASC) - belongs on the game thread. Foreign entities
	// are NOT touched, only the fragments of its own chunks.
	bRequiresGameThreadExecution = true;
}

void UEnergyWallFieldProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite);
	// Optional, not required (01.10.2026): a required requirement would silently drop every unit
	// without this fragment from the query - and thus from the wall block.
	// If it is missing, only the force and pose correction remains for this unit.
	EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	// ReadWrite, not ReadOnly: a read-only view yields const AActor*, and the
	// ability effect needs the actor non-const.
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void UEnergyWallFieldProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	UWorld* World = Context.GetWorld();
	if (!World)
	{
		return;
	}

	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (ExecutionInterval > 0.f && TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	TimeSinceLastRun = 0.f;

	// Same clamp as in UnitApplyMassMovementProcessor (Min(0.1, dt)) - the spring
	// below is stabilized against exactly the time step with which the force is integrated afterwards.
	const float FrameDelta = FMath::Clamp(Context.GetDeltaTimeSeconds(), 0.001f, 0.1f);

	// Debug lines live one frame (-1) when running per frame, otherwise two ticks.
	const float DebugLifeTime = ExecutionInterval > 0.f ? ExecutionInterval * 2.f : -1.f;

	// 1. Collect the current geometry of all standing walls.
	//
	// Deliberately anew every pass: RegisterObstacle re-measures the box at runtime as soon as
	// the towers move or the wall grows. A cached box would be wrong after the
	// first rebuild, and invisibly wrong.
	TArray<FWallVolume, TInlineAllocator<16>> Walls;
	for (TActorIterator<AEnergyWall> It(World); It; ++It)
	{
		AEnergyWall* Wall = *It;
		if (!IsValid(Wall) || !Wall->IsWallActive() || !Wall->NavObstacleBox)
		{
			continue;
		}

		FWallVolume Volume;
		Volume.Wall     = Wall;
		Volume.ToWorld  = Wall->NavObstacleBox->GetComponentTransform();
		Volume.ToLocal  = Volume.ToWorld.Inverse();
		Volume.HalfSize = Wall->NavObstacleBox->GetScaledBoxExtent();
		Volume.TeamId   = Wall->TeamId;
		// The real half wall thickness - what RegisterObstacle sets as box X half extent
		// (Lerp(MinThickness, MaxThickness) * 0.5, i.e. 2.5-5 uu). The padding for the
		// navmesh is only in Y and plays no role here anymore.
		Volume.HalfThickness = FMath::Max(0.f, static_cast<float>(Volume.HalfSize.X)) + ExtraHalfThickness;

		// End points: the two tower centers. If a tower is missing (demolished, not yet
		// replicated), the segment is derived from the box - longer than the real wall,
		// but continuous and without crashing. A wall without towers dissolves anyway.
		const ABuildingBase* BuildingA = Wall->GetBuildingA();
		const ABuildingBase* BuildingB = Wall->GetBuildingB();
		FVector2D EndA, EndB;
		if (IsValid(BuildingA) && IsValid(BuildingB))
		{
			const FVector LocA = BuildingA->GetActorLocation();
			const FVector LocB = BuildingB->GetActorLocation();
			EndA = FVector2D(LocA.X, LocA.Y);
			EndB = FVector2D(LocB.X, LocB.Y);
		}
		else
		{
			const FVector Center = Volume.ToWorld.GetLocation();
			const FVector AxisY  = Volume.ToWorld.GetUnitAxis(EAxis::Y) * Volume.HalfSize.Y;
			EndA = FVector2D(Center.X - AxisY.X, Center.Y - AxisY.Y);
			EndB = FVector2D(Center.X + AxisY.X, Center.Y + AxisY.Y);
		}

		const FVector2D AB = EndB - EndA;
		Volume.A      = EndA;
		Volume.Length = static_cast<float>(AB.Size());
		Volume.Dir    = Volume.Length > KINDA_SMALL_NUMBER ? AB / Volume.Length : FVector2D(1.f, 0.f);
		Volume.BoundsMin = FVector2D(FMath::Min(EndA.X, EndB.X), FMath::Min(EndA.Y, EndB.Y));
		Volume.BoundsMax = FVector2D(FMath::Max(EndA.X, EndB.X), FMath::Max(EndA.Y, EndB.Y));
		Walls.Add(Volume);

		if (Debug)
		{
			const float Z = Volume.ToWorld.GetLocation().Z;
			DrawDebugLine(World, FVector(EndA, Z), FVector(EndB, Z), FColor::Cyan, false, DebugLifeTime, 0, 3.f);
		}
	}

	if (Walls.Num() == 0)
	{
		return;
	}

	const double Now = World->GetTimeSeconds();
	const float  ReapplyInterval = FMath::Max(0.f, EffectReapplyInterval);
	const float  Band = FMath::Max(0.f, ContactBand);
	const float  Slop = FMath::Max(0.f, HardCorrectionSlop);

	// Stability limits of the spring. UnitApplyMassMovementProcessor integrates
	// v += force * dt * 4 and then p += v * dt. A spring force k*pen therefore moves in one
	// step by k*pen*4*dt^2. If that is larger than pen, the unit shoots past the wall
	// and comes back in the next frame - exactly the sawtooth jitter to be removed here.
	// Therefore at most HALF the penetration per step, even at a bad frame rate.
	const float StepFactor   = 4.f * FrameDelta;
	const float MaxStiffness = 0.5f / (StepFactor * FrameDelta);
	const float MaxDamping   = 0.5f / StepFactor;
	const float Stiffness    = FMath::Clamp(SpringStiffness, 0.f, MaxStiffness);
	const float Damping      = FMath::Clamp(SpringDamping, 0.f, MaxDamping);

	EntityQuery.ForEachEntityChunk(Context, [&](FMassExecutionContext& ChunkContext)
	{
		const int32 Num = ChunkContext.GetNumEntities();
		const auto Stats  = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
		const auto Traits = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
		auto Actors = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
		auto Transforms   = ChunkContext.GetMutableFragmentView<FTransformFragment>();
		auto Forces       = ChunkContext.GetMutableFragmentView<FMassForceFragment>();
		// Optional - empty if the archetype does not have the fragment.
		auto Velocities   = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
		auto Steerings    = ChunkContext.GetMutableFragmentView<FMassSteeringFragment>();
		const bool bHasVelocity = Velocities.Num() > 0;
		const bool bHasSteering = Steerings.Num() > 0;

		for (int32 i = 0; i < Num; ++i)
		{
			// Fliers cross the wall (10.11.2026). Their flight height lies within the
			// box height (wall height + NavigationZPadding), so the height test below repelled them like
			// ground units - they could not get over the wall.
			if (Traits[i].bIsFlying)
			{
				continue;
			}

			FVector       UnitWorld = Transforms[i].GetTransform().GetLocation();
			const float   Radius    = FMath::Max(1.f, Traits[i].CapsuleRadius);
			bool          bMoved    = false;

			// All walls within reach, not just the first (01.10.2026): with a soft spring
			// instead of hard repositioning, a corner of two walls no longer throws the unit
			// back and forth - both only take out their own normal component.
			for (const FWallVolume& Volume : Walls)
			{
				const float Contact = Volume.HalfThickness + Radius;
				const float Reach   = Contact + Band;

				// 2a. Coarse test against the hull of the segment - four comparisons, saves the rest
				// for almost all units, so the processor can run every frame.
				if (UnitWorld.X < Volume.BoundsMin.X - Reach || UnitWorld.X > Volume.BoundsMax.X + Reach ||
					UnitWorld.Y < Volume.BoundsMin.Y - Reach || UnitWorld.Y > Volume.BoundsMax.Y + Reach)
				{
					continue;
				}

				// 2b. Height still from the box - there the wall height decides, and a
				// unit on a bridge above should not be repelled.
				const FVector Local = Volume.ToLocal.TransformPosition(UnitWorld);
				if (FMath::Abs(Local.Z) >= Volume.HalfSize.Z)
				{
					continue;
				}

				// 2c. Distance to the SEGMENT between the tower centers. Behind a tower the closest
				// point clamps to its center - the normal becomes radial there and
				// continuously goes around the tower. The old box logic chose the side with the
				// least penetration: sign change at Local.X == 0 and a jump
				// of 90 degrees on the diagonal DepthX == DepthY. Neither exists here.
				const FVector2D P(UnitWorld.X, UnitWorld.Y);
				const FVector2D AP = P - Volume.A;
				const float     T  = FMath::Clamp(static_cast<float>(FVector2D::DotProduct(AP, Volume.Dir)), 0.f, Volume.Length);
				const FVector2D Delta = P - (Volume.A + Volume.Dir * T);
				const float     Dist  = static_cast<float>(Delta.Size());
				if (Dist >= Reach)
				{
					continue;
				}

				FVector2D Normal2D;
				if (Dist > NormalEpsilon)
				{
					Normal2D = Delta / Dist;
				}
				else
				{
					// Center lies (almost) exactly on the segment - the geometry gives no
					// side. The side the unit came from: against its velocity.
					// Without velocity always the positive perpendicular. Deterministic, so
					// two consecutive frames do not choose different sides.
					const FVector2D Perp(-Volume.Dir.Y, Volume.Dir.X);
					float Side = 0.f;
					if (bHasVelocity)
					{
						const FVector& Vel = Velocities[i].Value;
						Side = static_cast<float>(-FVector2D::DotProduct(Perp, FVector2D(Vel.X, Vel.Y)));
					}
					Normal2D = (Side >= 0.f) ? Perp : -Perp;
				}
				const FVector N(Normal2D.X, Normal2D.Y, 0.f);

				const float Gap = Dist - Contact;   // > 0: still clearance, < 0: stuck inside
				const float Pen = -Gap;

				// 3. Gameplay effect - what OnOverlapBegin used to be supposed to do and never did,
				// because units have no collision. Trigger on contact, not already in the
				// approach band.
				if (Gap < EffectContactMargin)
				{
					if (AActor* UnitActor = Actors[i].GetMutable())
					{
						if (AUnitBase* Unit = Cast<AUnitBase>(UnitActor))
						{
							const TPair<FMassEntityHandle, TWeakObjectPtr<AActor>> Key(
								ChunkContext.GetEntity(i), Volume.Wall);
							double& Last = LastEffectTime.FindOrAdd(Key, -1.0e9);

							if (Now - Last >= ReapplyInterval)
							{
								Last = Now;
								const TSubclassOf<UGameplayEffect> EffectToApply =
									(Unit->TeamId == Volume.TeamId)
										? Volume.Wall->FriendlyEffectClass
										: Volume.Wall->EnemyEffectClass;

								if (EffectToApply)
								{
									if (UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent())
									{
										FGameplayEffectContextHandle EffectContext = ASC->MakeEffectContext();
										EffectContext.AddInstigator(Volume.Wall, Volume.Wall);
										FGameplayEffectSpecHandle Spec = ASC->MakeOutgoingSpec(EffectToApply, 1.0f, EffectContext);
										if (Spec.IsValid())
										{
											ASC->ApplyGameplayEffectSpecToSelf(*Spec.Data.Get());
										}
									}
								}
							}
						}
					}
				}

				// 4. Sliding instead of bouncing. In the band in front of the wall, the part pointing INTO the
				// wall is removed from velocity, force and desired velocity -
				// proportionally, from 0 at the band edge to 1 at contact, so that stays continuous too.
				// The rest remains: separation push and movement intent across the wall lead the
				// unit ALONG it instead of pressing it in.
				// The desired velocity is included because UnitApplyMassMovementProcessor deflects a
				// force pointing against the walking direction sideways (bTangentialAvoidance):
				// if the unit kept walking into the wall, the counter spring below would become a side push.
				float Weight = 1.f;
				if (Gap > 0.f)
				{
					Weight = Band > KINDA_SMALL_NUMBER ? 1.f - FMath::Clamp(Gap / Band, 0.f, 1.f) : 0.f;
				}

				if (Weight > 0.f)
				{
					FVector& Force = Forces[i].Value;
					const float ForceN = FVector::DotProduct(Force, N);
					if (ForceN < 0.f)
					{
						Force -= N * (ForceN * Weight);
					}

					if (bHasVelocity)
					{
						FVector& Vel = Velocities[i].Value;
						const float VelN = FVector::DotProduct(Vel, N);
						if (VelN < 0.f)
						{
							Vel -= N * (VelN * Weight);
						}
					}

					if (bHasSteering && bSlideDesiredVelocity)
					{
						FVector& Desired = Steerings[i].DesiredVelocity;
						const float DesiredN = FVector::DotProduct(Desired, N);
						if (DesiredN < 0.f)
						{
							Desired -= N * (DesiredN * Weight);
						}
					}
				}

				// 5. If the unit is stuck inside: soft spring with damping instead of hard repositioning.
				// The damping only brakes the movement OUTWARDS (the inward one is already
				// removed above) - otherwise the spring shoots the unit past the band.
				if (Pen > 0.f)
				{
					const float OutwardSpeed = bHasVelocity
						? FMath::Max(0.f, FVector::DotProduct(Velocities[i].Value, N))
						: 0.f;
					const float Spring = Stiffness * Pen - Damping * OutwardSpeed;
					if (Spring > 0.f)
					{
						Forces[i].Value += N * Spring;
					}

					// Only the rest beyond the slop is hard-repositioned - the case where
					// a unit is deep inside (spawned, wall newly erected, crowd crush).
					// Small penetration is resolved by the spring alone, without a jump.
					if (Pen > Slop)
					{
						UnitWorld += N * (Pen - Slop);
						bMoved = true;
					}
				}

				if (Debug)
				{
					DrawDebugLine(World, UnitWorld + FVector(0, 0, 20.f),
						UnitWorld + FVector(0, 0, 20.f) + N * 150.f,
						Pen > 0.f ? FColor::Red : FColor::Orange, false, DebugLifeTime, 0, 3.f);
				}
			}

			if (bMoved)
			{
				// Only X/Y were moved - Z is as before (N has no Z component).
				Transforms[i].GetMutableTransform().SetLocation(UnitWorld);
			}
		}
	});

	// Don't carry entries of expired units and removed walls forever.
	if (LastEffectTime.Num() > 4096)
	{
		for (auto It = LastEffectTime.CreateIterator(); It; ++It)
		{
			if (!It.Key().Value.IsValid() || Now - It.Value() > 60.0)
			{
				It.RemoveCurrent();
			}
		}
	}
}
