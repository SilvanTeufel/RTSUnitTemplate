// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Projectile/MassProjectileImpactProcessor.h"
#include "Core/RTSGroundShockwave.h"
#include "MassCommonFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "MassEntityManager.h"
#include "MassEntityTypes.h"
#include "Mass/Signals/MySignals.h"
#include "Core/CollisionUtils.h"
#include "MassCommands.h"
#include "Characters/Unit/UnitBase.h"
#include "Actors/EffectArea.h"

#include "Mass/Projectile/MassProjectileMovementProcessor.h"
#include "LandscapeProxy.h"
#include "Actors/Projectile.h"
#include "ProfilingDebugging/CsvProfiler.h"

// FIX (22.08.2026): minimum size of the units' hit zone.
//
// The hit test takes the radius from the Mass fragment, which in turn gets it from the
// collision capsule. For the Xeno units these capsules are much smaller than what
// the player sees: Needle-Wing has CapsuleRadius 30 at mesh scale 2, MonsterFly 300 at
// capsule scale 0.2 - so effectively 60. Measured over 639 missed shots, the target radius was
// 30 uu at the median, while the visible model occupies a multiple of it. The player
// hits the insect and the test sees a tiny cylinder in its middle go past.
//
// The capsules themselves stay untouched - they carry avoidance, click selection, pathfinding and
// unit spacing. Instead ONLY the projectile hit test gets a lower bound.
// As a console variable so the value can be tuned in the running game.
static TAutoConsoleVariable<float> CVarRTS_MinProjectileHitRadius(
	TEXT("r.RTS.MinProjectileHitRadius"),
	150.0f,
	TEXT("Mindestradius der Trefferzone einer Einheit fuer Projektile (uu). 0 = aus, dann gilt allein die Kollisionskapsel."),
	ECVF_Default);

UMassProjectileImpactProcessor::UMassProjectileImpactProcessor()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true; // Signal subsystem might need game thread

	ExecutionOrder.ExecuteAfter.Add(UMassProjectileMovementProcessor::StaticClass()->GetFName());
}

void UMassProjectileImpactProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	ProjectileQuery.Initialize(EntityManager);
	ProjectileQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	ProjectileQuery.AddRequirement<FMassProjectileFragment>(EMassFragmentAccess::ReadWrite);
	ProjectileQuery.AddRequirement<FMassProjectileVisualFragment>(EMassFragmentAccess::ReadWrite);
	ProjectileQuery.AddRequirement<FMassAllianceFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	ProjectileQuery.AddTagRequirement<FMassProjectileActiveTag>(EMassFragmentPresence::All);
	ProjectileQuery.AddSubsystemRequirement<UMassSignalSubsystem>(EMassFragmentAccess::ReadWrite);
	ProjectileQuery.RegisterWithProcessor(*this);

	UnitQuery.Initialize(EntityManager);
	UnitQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	UnitQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::Optional);
	UnitQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::Optional);
	UnitQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Optional);
	UnitQuery.RegisterWithProcessor(*this);
}

void UMassProjectileImpactProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UMassProjectileImpactProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassProjectileImpactProcessor);

	TArray<FMassEntityHandle> Units;
	TArray<FVector> UnitLocations;
	TArray<FRotator> UnitRotations;
	TArray<FMassAgentCharacteristicsFragment> UnitCharFrags;
	TArray<int32> UnitTeams;
	TArray<bool> UnitIsDead;

	UnitQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& UnitContext)
	{
		TConstArrayView<FTransformFragment> TransformList = UnitContext.GetFragmentView<FTransformFragment>();
		TConstArrayView<FMassAgentCharacteristicsFragment> CharList = UnitContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
		TConstArrayView<FMassCombatStatsFragment> CombatList = UnitContext.GetFragmentView<FMassCombatStatsFragment>();
		const bool bChunkIsDead = UnitContext.DoesArchetypeHaveTag<FMassStateDeadTag>();
		for (int32 i = 0; i < UnitContext.GetNumEntities(); ++i)
		{
			Units.Add(UnitContext.GetEntity(i));
			
			FVector Location = TransformList[i].GetTransform().GetLocation();
			
			// Adjust the Z position for the collision check so that projectiles 
			// hit the chest (or flight height) instead of flying over the feet.
			if (CharList[i].bIsFlying)
			{
				Location.Z = CharList[i].FlyHeight + CharList[i].LastGroundLocation;
			}
			else
			{
				Location.Z = CharList[i].CapsuleHeight + CharList[i].LastGroundLocation;
			}

			UnitLocations.Add(Location);
			UnitRotations.Add(TransformList[i].GetTransform().Rotator());
			UnitCharFrags.Add(CharList[i]);
			UnitTeams.Add(CombatList[i].TeamId);
			UnitIsDead.Add(bChunkIsDead);
		}
	}));

	if (Units.Num() == 0)
	{
		// return; // We no longer return early if no units, because we might need to check landscape hits.
	}

	ProjectileQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& ProjContext)
	{
		TConstArrayView<FTransformFragment> TransformList = ProjContext.GetFragmentView<FTransformFragment>();
		TArrayView<FMassProjectileFragment> ProjectileList = ProjContext.GetMutableFragmentView<FMassProjectileFragment>();
		TArrayView<FMassProjectileVisualFragment> VisualList = ProjContext.GetMutableFragmentView<FMassProjectileVisualFragment>();
		TConstArrayView<FMassAllianceFragment> AllianceList = ProjContext.GetFragmentView<FMassAllianceFragment>();

		for (int32 i = 0; i < ProjContext.GetNumEntities(); ++i)
		{
			const FVector& ProjPos = TransformList[i].GetTransform().GetLocation();
			FMassProjectileFragment& Projectile = ProjectileList[i];
			FMassEntityHandle ProjEntity = ProjContext.GetEntity(i);

			// --- NEW: Landscape Collision Check (Optimized) ---
			if (Projectile.bEnableLandscapeHit && Projectile.bHasLandscapeImpact)
			{
				float MoveDist = Projectile.Speed * 10.f * Context.GetDeltaTimeSeconds();
				FVector PrevPos = ProjPos - (Projectile.FlightDirection * MoveDist);
				
				// Use the center of flight if spiraling/homing (HomingOffset is the relative offset from center-line)
				FVector AdjustedProjPos = ProjPos - Projectile.HomingOffset;
				FVector AdjustedPrevPos = PrevPos - Projectile.HomingOffset;

				float DistSq = FMath::PointDistToSegmentSquared(Projectile.LandscapeImpactLocation, AdjustedPrevPos, AdjustedProjPos);
				
				// Check if we are within collision radius. 
				// We use a segment check now, so we don't need the SpeedBuffer in CheckRadius anymore, 
				// but we keep a generous safety margin.
				float CheckRadius = Projectile.CollisionRadius + 50.f;

				if (DistSq <= FMath::Square(CheckRadius))
				{
					// Trigger GroundHit on CDO (SERVER ONLY to avoid inaccuracy and CDO state pollution on client)
					if (Projectile.ProjectileClass && Context.GetWorld()->GetNetMode() != NM_Client)
					{
						if (AProjectile* ProjCDO = Projectile.ProjectileClass->GetDefaultObject<AProjectile>())
						{
							UObject* WorldCtx = Projectile.WorldContext.IsValid() ? Projectile.WorldContext.Get() : (UObject*)Context.GetWorld();
							ProjCDO->BeginGroundHitMeshState(VisualList[i].ISMComponent.Get(), VisualList[i].InstanceIndex,
								VisualList[i].VisualRelativeTransform * TransformList[i].GetTransform(), Projectile.FlightDirection * Projectile.Speed * 10.f);
							ProjCDO->GroundHit(Projectile.LandscapeImpactLocation, WorldCtx, Projectile.AreaInfo, Projectile.TeamId);
							ProjCDO->EndGroundHitMeshState();
							RTSGroundShockwave::FireProjectileImpact(EntityManager, Projectile.ShooterEntity, Projectile.ProjectileClass, Projectile.LandscapeImpactLocation);
						}
					}

					// Destroy Projectile
					EntityManager.Defer().DestroyEntity(ProjEntity);

					// Cleanup Visuals
					if (VisualList[i].InstanceIndex != INDEX_NONE && VisualList[i].ISMComponent.IsValid())
					{
						// Set Scale to 0 AND move far away to prevent ANY visual artifacts (including shadows)
						FTransform HiddenTransform(FRotator::ZeroRotator, FVector(0.f, 0.f, -1000000.f), FVector::ZeroVector);
						VisualList[i].ISMComponent->UpdateInstanceTransform(VisualList[i].InstanceIndex, HiddenTransform, true, true, true);
						VisualList[i].InstanceIndex = INDEX_NONE;
					}
					if (VisualList[i].Niagara_A.IsValid()) { VisualList[i].Niagara_A->Deactivate(); VisualList[i].Niagara_A->DestroyComponent(); }
					if (VisualList[i].Niagara_B.IsValid()) { VisualList[i].Niagara_B->Deactivate(); VisualList[i].Niagara_B->DestroyComponent(); }

					continue; // Move to next projectile
				}
			}

			// Opt-in per projectile class: ground targets also need a matching height (see AProjectile).
			const AProjectile* HeightCheckCDO = Projectile.ProjectileClass ? Projectile.ProjectileClass->GetDefaultObject<AProjectile>() : nullptr;
			const bool bCheckHeightOnGroundTargets = HeightCheckCDO && HeightCheckCDO->bCheckHeightOnGroundTargets;

			// Check distance to all units
			for (int32 j = 0; j < Units.Num(); ++j)
			{
				bool bIsTarget = (Units[j] == Projectile.TargetEntity);
				
				// Skip dead units unless they are the target
				if (UnitIsDead[j] && !bIsTarget)
				{
					continue;
				}

				bool bSameTeam = (Projectile.TeamId == UnitTeams[j]);
				const bool bIsAllied = (!AllianceList.IsEmpty() && (AllianceList[i].AlliedTeamsMask & (1LL << UnitTeams[j])));

				// Damage logic: Impact if different team OR if it's the specific target unit
				// Heal logic: Impact only if same team AND IsHealing is true
				bool bShouldImpact = false;
				if (Projectile.IsHealing)
				{
					bShouldImpact = bSameTeam && bIsTarget;
				}
				else
				{
					bShouldImpact = (!bSameTeam && !bIsAllied) || bIsTarget;
				}

				if (!bShouldImpact) continue; 

				// --- NEW: Skip if already hit this unit (Impact only once per Unit) ---
				bool bAlreadyHit = false;
				for (uint8 HitIdx = 0; HitIdx < Projectile.HitCount; ++HitIdx)
				{
					if (Projectile.HitEntities[HitIdx] == Units[j])
					{
						bAlreadyHit = true;
						break;
					}
				}
				if (bAlreadyHit) continue;

				// Enhanced distance check considering speed to prevent tunneling
				//
				// FIX (22.08.2026): height must not decide the hit.
				//
				// Measured over 3684 near misses of the player: the projectile flies at the median
				// 152 uu ABOVE the target (up to 550), because the ship hovers higher than the
				// ground units and the shot runs horizontally at ship height. The target radius
				// is only 30-60 uu. In a pure 3D sphere test the
				// height component therefore eats up half the radius: 173 of the 265 real near misses
				// (65%) would have been a hit without the Z component.
				//
				// The player aims in the plane, so the test is also in the plane - the sphere
				// becomes an upright cylinder. Height remains a bound, just a more
				// generous one: hit radius plus body height of the target. So a
				// shot still does not hit across several floors, but the height offset
				// between a flying shooter and a ground target no longer costs a hit.
				const FVector TargetDelta = ProjPos - UnitLocations[j];
				const float DistSqPlane = TargetDelta.X * TargetDelta.X + TargetDelta.Y * TargetDelta.Y;
				const float HeightDistance = FMath::Abs(TargetDelta.Z);
				float SpeedFactor = Projectile.Speed * 10.f * Context.GetDeltaTimeSeconds();
				float TargetCollisionRadius = UnitCharFrags[j].GetRadiusInDirection(ProjPos - UnitLocations[j], UnitRotations[j]);

				// Apply the lower bound - see CVarRTS_MinProjectileHitRadius above.
				const float MinTargetRadius = CVarRTS_MinProjectileHitRadius.GetValueOnAnyThread();
				if (MinTargetRadius > 0.f)
				{
					TargetCollisionRadius = FMath::Max(TargetCollisionRadius, MinTargetRadius);
				}

				
				// Be more generous on the server to ensure damage application
				float SafetyMargin = (Context.GetWorld()->GetNetMode() < NM_Client) ? 50.f : 25.f;
				float CombinedRadius = TargetCollisionRadius + Projectile.CollisionRadius + SpeedFactor + SafetyMargin;

				//
				// FIX (23.08.2026): for ground targets the height no longer counts at all.
				//
				// The bound above was already generous but kept costing hits: the
				// ship hovers, the ground target stands, and the target height is not read from the
				// transform but reconstructed from CapsuleHeight + LastGroundLocation.
				// If the target stands on raised geometry or LastGroundLocation is not yet
				// updated, for the test it sits at a wrong height - and a
				// shot that visually hits falls through.
				//
				// For ground units (bIsFlying == false) therefore only the plane counts.
				// For flying targets the bound remains, otherwise a shot
				// at a ground unit would also hit the fighter above it.
				const bool bTargetIsFlying = UnitCharFrags[j].bIsFlying;
				const float HeightTolerance = CombinedRadius + UnitCharFrags[j].CapsuleHeight;
				const bool bHeightMatches = (!bTargetIsFlying && !bCheckHeightOnGroundTargets) || (HeightDistance <= HeightTolerance);
				const bool bHitGeometry = (DistSqPlane <= FMath::Square(CombinedRadius))
					&& bHeightMatches;

				if (bHitGeometry)
				{
					// Impact!
					if (bIsTarget)
					{
						Projectile.bHasHitTarget = true;
					}
					
					// Register hit
					if (Projectile.HitCount < 16)
					{
						Projectile.HitEntities[Projectile.HitCount++] = Units[j];
					}

					Projectile.PiercedTargets++;
					
					if (Projectile.PiercedTargets >= Projectile.MaxPiercedTargets)
					{
						ProjContext.Defer().DestroyEntity(ProjEntity);

						// Used up on a unit: area shells still explode on the ground below (see bGroundHitOnUnitImpact).
						if (Projectile.bEnableLandscapeHit && Projectile.ProjectileClass && Context.GetWorld()->GetNetMode() != NM_Client)
						{
							AProjectile* ProjCDO = Projectile.ProjectileClass->GetDefaultObject<AProjectile>();
							if (ProjCDO && ProjCDO->bGroundHitOnUnitImpact)
							{
								UWorld* HitWorld = Context.GetWorld();
								// Fallback: straight below the hit unit. NOT LandscapeImpactLocation - that is where the shot
								// would have met the ground behind the unit (measured: 1400 uu past the target).
								FVector GroundPoint = UnitLocations[j];
								FCollisionQueryParams DownParams(SCENE_QUERY_STAT(ProjectileGroundBelowUnit), false);
								// Unit ISMs block WorldStatic and end a trace early, so they are ignored one by one.
								for (int32 Try = 0; Try < 8; ++Try)
								{
									FHitResult Down;
									if (!HitWorld->LineTraceSingleByChannel(Down, ProjPos + FVector(0.f, 0.f, 500.f), ProjPos - FVector(0.f, 0.f, 20000.f), ECC_WorldStatic, DownParams))
									{
										break;
									}
									if (Down.GetActor() && Down.GetActor()->IsA(AUnitBase::StaticClass()))
									{
										DownParams.AddIgnoredActor(Down.GetActor()); // a unit is no ground
										continue;
									}
									GroundPoint = Down.ImpactPoint;
									break;
								}
								UObject* WorldCtx = Projectile.WorldContext.IsValid() ? Projectile.WorldContext.Get() : (UObject*)HitWorld;
								ProjCDO->BeginGroundHitMeshState(VisualList[i].ISMComponent.Get(), VisualList[i].InstanceIndex,
									VisualList[i].VisualRelativeTransform * TransformList[i].GetTransform(), Projectile.FlightDirection * Projectile.Speed * 10.f);
								ProjCDO->GroundHit(GroundPoint, WorldCtx, Projectile.AreaInfo, Projectile.TeamId);
								ProjCDO->EndGroundHitMeshState();
								RTSGroundShockwave::FireProjectileImpact(EntityManager, Projectile.ShooterEntity, Projectile.ProjectileClass, GroundPoint);
							}
						}
						
						FMassProjectileVisualFragment& Visual = VisualList[i];
						if (Visual.ISMComponent.IsValid() && Visual.InstanceIndex != INDEX_NONE)
						{
							// Set Scale to 0 AND move far away to prevent ANY visual artifacts (including shadows)
							FTransform HiddenTransform(FRotator::ZeroRotator, FVector(0.f, 0.f, -1000000.f), FVector::ZeroVector);
							Visual.ISMComponent->UpdateInstanceTransform(Visual.InstanceIndex, HiddenTransform, true, true, true);
							Visual.InstanceIndex = INDEX_NONE;
						}

						if (UNiagaraComponent* NC_A = Visual.Niagara_A.Get())
						{
							NC_A->Deactivate();
							NC_A->SetVisibility(false);
							NC_A->DestroyComponent();
						}

						if (UNiagaraComponent* NC_B = Visual.Niagara_B.Get())
						{
							NC_B->Deactivate();
							NC_B->SetVisibility(false);
							NC_B->DestroyComponent();
						}
					}

					if (UMassSignalSubsystem* SignalSubsystem = Context.GetMutableSubsystem<UMassSignalSubsystem>())
					{
						SignalSubsystem->SignalEntity(UnitSignals::ProjectileImpact, Units[j]);
						// Let's use the CDO's Impact directly if we are on server
						if (UWorld* World = EntityManager.GetWorld())
						{
							if (World->GetNetMode() < NM_Client)
							{
								FMassActorFragment* TargetActorFrag = EntityManager.IsEntityActive(Units[j]) ? EntityManager.GetFragmentDataPtr<FMassActorFragment>(Units[j]) : nullptr;
								FMassActorFragment* ShooterActorFrag = EntityManager.IsEntityActive(Projectile.ShooterEntity) ? EntityManager.GetFragmentDataPtr<FMassActorFragment>(Projectile.ShooterEntity) : nullptr;

								if (TargetActorFrag)
								{
									AActor* TargetActor = TargetActorFrag->GetMutable();
									AActor* ShooterActor = ShooterActorFrag ? ShooterActorFrag->GetMutable() : nullptr;

									if (AUnitBase* TargetUnit = Cast<AUnitBase>(TargetActor))
									{
										// Use the SHOOTER position (not the current projectile position) as the incoming direction so the
										// impact surface lands on the side FACING the shooter. ProjPos can overshoot PAST the target center
										// for large targets — e.g. the WorkArea-sized capsule/box of the extension ConstructionUnit — which
										// flips the surface to the FAR side (VFX on the opposite side). Fall back to ProjPos only if no shooter.
										FVector PreciseImpactPos = ShooterActor
											? FCollisionUtils::ComputeImpactSurfaceXY(ShooterActor, TargetActor)
											: FCollisionUtils::ComputeImpactSurfaceXY(ShooterActor, TargetActor, ProjPos);
										
										// If target is flying, ensure impact VFX stay at projectile height
										if (UnitCharFrags[j].bIsFlying)
										{
											PreciseImpactPos.Z = ProjPos.Z;
										}
										
										TargetUnit->HandleProjectileImpact(ShooterActor, PreciseImpactPos, Projectile.ProjectileClass, Projectile.Damage, Projectile.ProjectileEffect, Projectile.ProjectileEffect2, Projectile.ProjectileEffect3);

										// Shot by someone outside our sight: widen the victim's DETECTION range for a
										// few seconds so it can find the shooter, but only while it has no target of
										// its own (ApplyAttackedDetectionBonus enforces that). This is the case the
										// melee/ranged-start paths in UUnitStateProcessor cannot cover - the shooter
										// may be far outside SightRadius when the projectile finally lands.
										if (FMassAIStateFragment* VictimState = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Units[j]))
										{
											const FMassAITargetFragment* VictimTarget = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Units[j]);
											const FMassCombatStatsFragment* VictimStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Units[j]);
											if (VictimTarget && VictimStats)
											{
												ApplyAttackedDetectionBonus(*VictimState, *VictimTarget, *VictimStats);
											}
										}

										// Fire the projectile CDO's ImpactEvent once per hit unit (server-only, mirrors GroundHit).
										// This block only runs for a newly-hit unit (HitEntities dedup above), so it is one-shot per unit.
										if (Projectile.ProjectileClass)
										{
											if (AProjectile* ProjCDO = Projectile.ProjectileClass->GetDefaultObject<AProjectile>())
											{
												UObject* ImpactWorldCtx = Projectile.WorldContext.IsValid() ? Projectile.WorldContext.Get() : (UObject*)World;
												ProjCDO->ImpactEvent(PreciseImpactPos, ImpactWorldCtx, TargetActor, Projectile.TeamId);
											}
										}
									}
									else if (AEffectArea* EffectArea = Cast<AEffectArea>(TargetActor))
									{
										// Use the SHOOTER position (not the current projectile position) as the incoming direction so the
										// impact surface lands on the side FACING the shooter. ProjPos can overshoot PAST the target center
										// for large targets — e.g. the WorkArea-sized capsule/box of the extension ConstructionUnit — which
										// flips the surface to the FAR side (VFX on the opposite side). Fall back to ProjPos only if no shooter.
										FVector PreciseImpactPos = ShooterActor
											? FCollisionUtils::ComputeImpactSurfaceXY(ShooterActor, TargetActor)
											: FCollisionUtils::ComputeImpactSurfaceXY(ShooterActor, TargetActor, ProjPos);
										
										// If target is flying, ensure impact VFX stay at projectile height
										if (UnitCharFrags[j].bIsFlying)
										{
											PreciseImpactPos.Z = ProjPos.Z;
										}
										
										EffectArea->HandleProjectileImpact(ShooterActor, PreciseImpactPos, Projectile.ProjectileClass, Projectile.Damage, Projectile.ProjectileEffect, Projectile.ProjectileEffect2, Projectile.ProjectileEffect3);
									}
								}
							}
						}
					}
					
					break; 
				}
			}
		}
	}));
}
