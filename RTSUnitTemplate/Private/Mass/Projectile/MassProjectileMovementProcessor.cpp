// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Projectile/MassProjectileMovementProcessor.h"
#include "Core/RTSGroundShockwave.h"
#include "Core/RTSLog.h"
#include "MassCommonFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassExecutionContext.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassEntityManager.h"
#include "MassEntityTypes.h"
#include "NiagaraComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "Actors/Projectile.h"
#include "Engine/World.h"
#include "Characters/Unit/UnitBase.h"
#include "MassActorSubsystem.h"
#include "ProfilingDebugging/CsvProfiler.h"

UMassProjectileMovementProcessor::UMassProjectileMovementProcessor()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

void UMassProjectileMovementProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassProjectileFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassProjectileVisualFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassVisibilityFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FMassProjectileActiveTag>(EMassFragmentPresence::All);
	EntityQuery.RegisterWithProcessor(*this);
}

void UMassProjectileMovementProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UMassProjectileMovementProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassProjectileMovementProcessor);

	static uint32 LogThrottle = 0;
	bool bSyncFromCDO = (LogThrottle % 120 == 0); // Sync from CDO every 120 frames
	LogThrottle++;
	
	// Phase 1: collect all young, server-confirmed projectiles (cross-chunk)
	TMap<FMassEntityHandle, FMassEntityHandle> ReplicatedProjectiles; // ShooterHandle -> ProjectileHandle
	
	EntityQuery.ForEachEntityChunk(Context, [&](FMassExecutionContext& ChunkContext)
	{
		TConstArrayView<FMassProjectileFragment> ProjectileList = ChunkContext.GetFragmentView<FMassProjectileFragment>();
		for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
		{
			if (!ProjectileList[i].bIsPredicted && ProjectileList[i].LifeTime < 0.05f)
			{
				ReplicatedProjectiles.Add(ProjectileList[i].ShooterEntity, ChunkContext.GetEntity(i));
			}
		}
	});

	EntityQuery.ForEachEntityChunk(Context, ([this, &EntityManager, bSyncFromCDO, &ReplicatedProjectiles](FMassExecutionContext& Context)
	{
		UProjectileVisualManager* VisualManager = EntityManager.GetWorld()->GetSubsystem<UProjectileVisualManager>();
		const float DeltaTime = Context.GetDeltaTimeSeconds();
		TArrayView<FTransformFragment> TransformList = Context.GetMutableFragmentView<FTransformFragment>();
		TArrayView<FMassProjectileFragment> ProjectileList = Context.GetMutableFragmentView<FMassProjectileFragment>();
		TArrayView<FMassProjectileVisualFragment> VisualList = Context.GetMutableFragmentView<FMassProjectileVisualFragment>();
		TConstArrayView<FMassVisibilityFragment> VisibilityList = Context.GetFragmentView<FMassVisibilityFragment>();

		for (int32 i = 0; i < Context.GetNumEntities(); ++i)
		{
			FTransform& Transform = TransformList[i].GetMutableTransform();
			FMassProjectileFragment& Projectile = ProjectileList[i];
			FMassProjectileVisualFragment& Visual = VisualList[i];
			const FMassVisibilityFragment& Visibility = VisibilityList[i];

			// DEDUPLICATION: if this is a predicted projectile,
			// we check whether a replicated "original" exists (cross-chunk).
			if (Projectile.bIsPredicted && Projectile.LifeTime < 0.05f)
			{
				if (FMassEntityHandle* OriginalHandle = ReplicatedProjectiles.Find(Projectile.ShooterEntity))
				{
					const FMassProjectileFragment& Other = EntityManager.GetFragmentDataChecked<FMassProjectileFragment>(*OriginalHandle);
					if (Other.ProjectileClass == Projectile.ProjectileClass)
					{
						// Distance check (cross-chunk)
						FVector MyPos = Transform.GetLocation();
						FVector OtherPos = EntityManager.GetFragmentDataChecked<FTransformFragment>(*OriginalHandle).GetTransform().GetLocation();
						
						if (FVector::DistSquared(MyPos, OtherPos) < 40000.f) // < 200 units
						{
							Projectile.LifeTime = Projectile.MaxLifeTime; // Mark for destruction
						}
					}
				}
			}

			const bool bVisible = Visibility.bIsOnViewport && (!Visibility.bAffectedByFogOfWar || Visibility.bIsMyTeam || Visibility.bIsVisibleEnemy);

			if (bSyncFromCDO && VisualManager)
			{
				if (const AProjectile* CDO = VisualManager->GetProjectileCDO(Projectile.ProjectileClass))
				{
					// Update runtime variables from CDO (Requirement 3)
					Projectile.RotationSpeed = CDO->RotationSpeed;
					Projectile.RotationOffset = CDO->RotationOffset;
					Visual.VisualRelativeTransform = CDO->ISMComponent ? CDO->ISMComponent->GetRelativeTransform() : FTransform::Identity;
					Projectile.bRotateMesh = CDO->RotateMesh;
					Projectile.bDisableAnyRotation = CDO->DisableAnyRotation;
					Projectile.MaxLifeTime = CDO->MaxLifeTime;
					Projectile.IsHealing = CDO->IsHealing;
					Projectile.bContinueAfterTarget = CDO->bContinueAfterTarget;
					if (!Projectile.bHasHitTarget) Projectile.bFollowTarget = CDO->FollowTarget;
					Projectile.ArcHeightDistanceFactor = CDO->ArcHeightDistanceFactor;
					Projectile.ArcHeight = CDO->ArcHeight;

					Projectile.CollisionRadius = CDO->CollisionRadius;

               					// Robust sync for Niagara
					Visual.Niagara_A_RelativeTransform = (CDO->Niagara_A) ? CDO->Niagara_A->GetRelativeTransform() : CDO->Niagara_A_Start_Transform;
					Visual.Niagara_B_RelativeTransform = (CDO->Niagara_B) ? CDO->Niagara_B->GetRelativeTransform() : CDO->Niagara_B_Start_Transform;
					// Speed is tricky as it might be from attributes. 
					// We only sync speed if it wasn't an override or if we want CDO changes to affect all.
					// Let's assume CDO changes should affect all for now, unless specific attribute logic is needed.
				}
			}

			Projectile.LifeTime += DeltaTime;


			if (Projectile.bIsHoming)
			{
				Projectile.bFollowTarget = true;
			}
			
			if (Projectile.LifeTime < DeltaTime && EntityManager.GetWorld())
			{
				// Only adjust if the projectile is really supposed to follow the target!
				if (Projectile.bFollowTarget && Projectile.TargetEntity.IsValid() && EntityManager.IsEntityActive(Projectile.TargetEntity))
				{
					if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Projectile.TargetEntity))
					{
						// Apply initial offset if TargetLocation is still on the ground (small Z difference)
						float Offset = TargetChar->bIsFlying ? TargetChar->FlyHeight : TargetChar->CapsuleHeight;
						Projectile.TargetLocation.Z = Offset+TargetChar->LastGroundLocation;

						// NEW: update FlightDirection since TargetLocation has changed
						Projectile.FlightDirection = (Projectile.TargetLocation - Transform.GetLocation()).GetSafeNormal();
					}
				}
			}


			FVector CurrentLocation = Transform.GetLocation();

			if (Projectile.bHasHitTarget)
			{
				// NEW: Check if target is flying or if it was an arc projectile
				bool bTargetIsFlying = false;
				if (EntityManager.IsEntityActive(Projectile.TargetEntity))
				{
					if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Projectile.TargetEntity))
					{
						bTargetIsFlying = TargetChar->bIsFlying;
					}
				}

				bool bWasArc = (Projectile.ArcHeight > 0.f || Projectile.ArcHeightDistanceFactor > 0.f);

				// A continuing arc (bContinueAfterTarget) keeps its BALLISTIC parabola: the arc branch below
				// stays active and carries it past the target, descending to the ground. It must NOT be
				// converted to a flat start->target pass-through here (that is the "flies parallel to the
				// landscape" bug). Only non-arc — or arcs without continue — get the flatten conversion.
				const bool bContinuingArc = bWasArc && Projectile.bContinueAfterTarget;

				if (bWasArc && !bContinuingArc)
				{
					// If it was an arc, set flight direction to the direction from start to target (linear pass-through)
					Projectile.FlightDirection = (Projectile.TargetLocation - Projectile.ArcStartLocation).GetSafeNormal();
				}

				// Stop actively chasing the (now-hit) target in every case; a continuing arc flies ballistically.
				Projectile.bFollowTarget = false;
				Projectile.bIsHoming = false;
				if (!bContinuingArc)
				{
					Projectile.ArcHeight = 0.f;
					Projectile.ArcHeightDistanceFactor = 0.f;
				}

				// Only flatten Z if NEITHER the target was flying NOR it was an arc projectile
				if (!bTargetIsFlying && !bWasArc)
				{
					Projectile.FlightDirection.Z = 0.f;
				}

				if (Projectile.FlightDirection.IsNearlyZero())
				{
					Projectile.FlightDirection = Transform.GetRotation().GetForwardVector();
					if (!bTargetIsFlying && !bWasArc)
					{
						Projectile.FlightDirection.Z = 0.f;
					}
				}
				Projectile.FlightDirection.Normalize();
			}
			
			FVector TargetLocation = Projectile.TargetLocation;


			// If following target entity, update TargetLocation
			if (Projectile.bFollowTarget && Projectile.TargetEntity.IsValid())
			{
				if (EntityManager.IsEntityActive(Projectile.TargetEntity))
				{
					if (const FTransformFragment* TargetTransform = EntityManager.GetFragmentDataPtr<FTransformFragment>(Projectile.TargetEntity))
					{
						TargetLocation = TargetTransform->GetTransform().GetLocation();

						// NEW: Check for flying units or ground units for Z-offset
						if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Projectile.TargetEntity))
						{
							if (TargetChar->bIsFlying)
							{
								TargetLocation.Z = TargetChar->FlyHeight+TargetChar->LastGroundLocation;
							}
							else
							{
								// NEW: Add CapsuleHeight for ground units to target the chest area
								TargetLocation.Z = TargetChar->CapsuleHeight+TargetChar->LastGroundLocation;
							}
						}

						Projectile.TargetLocation = TargetLocation;
					}
				}
				else
				{
					// Target is gone, stop following but keep the last known location
					Projectile.bFollowTarget = false;
					Projectile.TargetEntity = FMassEntityHandle();
				}
			}

			FVector NewLocation = CurrentLocation;

				if (Projectile.bIsHoming && Projectile.bFollowTarget)
				{
					const FVector DirToTarget = (TargetLocation - CurrentLocation).GetSafeNormal();
					const float CurrentAngle = Projectile.HomingInitialAngle + Projectile.LifeTime * Projectile.HomingRotationSpeed;

					float DesiredRadius = Projectile.HomingMaxSpiralRadius;
					const float DistanceToTarget = FVector::Dist(CurrentLocation, TargetLocation);

					// Shrink as we get closer than 500 units
					if (DistanceToTarget < 500.f)
					{
						// Aggressively shrink to 0 when we are close to the target (e.g. 100 units) to prevent circling
						DesiredRadius *= FMath::Clamp((DistanceToTarget - 150.f) / 350.f, 0.f, 1.f);
					}
					// Grow during the first 0.1 seconds of flight
					const float GrowthTime = 0.1f;
					if (Projectile.LifeTime < GrowthTime)
					{
						DesiredRadius *= (Projectile.LifeTime / GrowthTime);
					}

					FVector Right, Up;
					DirToTarget.FindBestAxisVectors(Right, Up);

					FVector NewOffset = (Right * FMath::Cos(FMath::DegreesToRadians(CurrentAngle)) +
									Up * FMath::Sin(FMath::DegreesToRadians(CurrentAngle))) * DesiredRadius;
					
					Projectile.HomingOffset = NewOffset;
				}

				if (Projectile.ArcHeight > 0.f || Projectile.ArcHeightDistanceFactor > 0.f)
				{
					// Arc Movement logic
					Projectile.ArcTravelTime += DeltaTime;
					float TotalDistance = Projectile.TotalDistance > 0.f ? Projectile.TotalDistance : FVector::Dist(Projectile.ArcStartLocation, Projectile.TargetLocation); 
					if (TotalDistance > 0.f)
					{
                        const float EffectiveArcHeight = Projectile.ArcHeight + (TotalDistance * Projectile.ArcHeightDistanceFactor);
						float CurrentDist = (Projectile.Speed * 10.f) * Projectile.ArcTravelTime;
						float Alpha = CurrentDist / TotalDistance;
                        
                        bool bIsArc = (Projectile.ArcHeight > 0.f || Projectile.ArcHeightDistanceFactor > 0.f);
                        if (Alpha >= 1.0f && Projectile.bContinueAfterTarget && !bIsArc)
                        {
                            // Transition to Linear flight
                            Projectile.FlightDirection = (Projectile.TargetLocation - Projectile.ArcStartLocation).GetSafeNormal();
                            if (Projectile.FlightDirection.IsNearlyZero())
                            {
                                Projectile.FlightDirection = Transform.GetRotation().GetForwardVector();
                            }
                            Projectile.ArcHeight = 0.f;
                            Projectile.ArcHeightDistanceFactor = 0.f;
                            Projectile.bIsHoming = false; // Stop homing when switching to linear
                            
                            // Extrapolate linearly past target
                            NewLocation = FMath::Lerp(Projectile.ArcStartLocation, Projectile.TargetLocation, Alpha);
                        }
                        else if (Alpha >= 1.0f && Projectile.bContinueAfterTarget && bIsArc)
                        {
                            // Arc keeps its ballistic trajectory PAST the target instead of expiring there.
                            // Not clamping Alpha lets the parabolic height term 4*H*Alpha*(1-Alpha) go NEGATIVE
                            // for Alpha > 1, so the projectile descends beyond the target and falls toward the
                            // ground (fixes arcs flying flat/parallel after an entity hit while continuing).
                            NewLocation = FMath::Lerp(Projectile.ArcStartLocation, Projectile.TargetLocation, Alpha);
                            float Height = 4.0f * EffectiveArcHeight * Alpha * (1.0f - Alpha);
                            NewLocation.Z += Height;

                            if (Projectile.bIsHoming)
                            {
                                NewLocation += Projectile.HomingOffset;
                            }

                            // The extended parabola overshoots the spawn-time LandscapeImpactLocation (which was
                            // aimed at the target), so detect the REAL ground by tracing THIS frame's movement
                            // segment. When the descending arc crosses terrain, snap to that point and (if the
                            // projectile uses landscape hits) fire GroundHit there — server-only, mirroring the
                            // impact processor. This works even when bEnableLandscapeHit is off or the target is
                            // already gone; MaxLifeTime stays the backstop if the arc never meets ground
                            // (e.g. it flies out over a void).
                            if (UWorld* HitWorld = EntityManager.GetWorld())
                            {
                                FCollisionQueryParams GroundParams;
                                GroundParams.bTraceComplex = false;

                                // CORRECTION (22.08.2026): units must not trigger this ground test.
                                //
                                // The units' ISMComponent carries the profile BlockAllDynamic and thereby also
                                // blocks ECC_WorldStatic - a simple LineTraceSingle therefore hits
                                // the ENEMY instead of the ground, sets NewLocation on its surface and
                                // ends the projectile via LifeTime = MaxLifeTime. The units' collision capsule
                                // explicitly ignores WorldStatic; only the ISM does not.
                                //
                                // Instead of changing the collision settings of all units (which also carry
                                // selection and pathfinding), several traces are done and the first hit that is NOT
                                // a unit is taken. If none is found, the projectile keeps flying
                                // and the hit check has the last word.
                                //
                                // IMPORTANT for context: this branch applies ONLY to arc shots
                                // (ArcHeight > 0). The ship weapons in /Game/RTSUnits/WeaponModule/Projectiles
                                // have ArcHeight = 0 AND bEnableLandscapeHit = false - neither this block
                                // nor GroundHit runs for them. Their "visibly hits but does no damage"
                                // had a different cause: the hit check measured in 3D, and the
                                // height offset between the higher hovering ship and the ground targets
                                // (median 152 uu with only 30-60 uu target radius) ate up the radius. Fixed in the
                                // MassProjectileImpactProcessor by checking in the plane.
                                TArray<FHitResult> GroundHits;
                                FHitResult GroundResult;
                                bool bRealGround = false;
                                if (HitWorld->LineTraceMultiByChannel(GroundHits, CurrentLocation, NewLocation, ECC_WorldStatic, GroundParams))
                                {
                                    for (const FHitResult& CandidateEntry : GroundHits)
                                    {
                                        AActor* HitResultData = CandidateEntry.GetActor();
                                        if (HitResultData && HitResultData->IsA(AUnitBase::StaticClass()))
                                        {
                                            continue; // a unit is not ground
                                        }

                                        GroundResult = CandidateEntry;
                                        bRealGround = true;
                                        break;
                                    }
                                }

                                if (bRealGround)
                                {
                                    NewLocation = GroundResult.ImpactPoint;

                                    if (Projectile.bEnableLandscapeHit && HitWorld->GetNetMode() != NM_Client && Projectile.ProjectileClass)
                                    {
                                        if (AProjectile* ProjCDO = Projectile.ProjectileClass->GetDefaultObject<AProjectile>())
                                        {
                                            UObject* GroundWorldCtx = Projectile.WorldContext.IsValid() ? Projectile.WorldContext.Get() : (UObject*)HitWorld;
                                            // Velocity from this step (arcs: FlightDirection is the launch direction, not the tangent).
                                            const FVector StepVelocity = DeltaTime > 0.f ? (NewLocation - CurrentLocation) / DeltaTime : Projectile.FlightDirection * Projectile.Speed * 10.f;
                                            ProjCDO->BeginGroundHitMeshState(Visual.ISMComponent.Get(), Visual.InstanceIndex,
                                                Visual.VisualRelativeTransform * Transform, StepVelocity);
                                            ProjCDO->GroundHit(NewLocation, GroundWorldCtx, Projectile.AreaInfo, Projectile.TeamId);
                                            ProjCDO->EndGroundHitMeshState();
                                            RTSGroundShockwave::FireProjectileImpact(EntityManager, Projectile.ShooterEntity, Projectile.ProjectileClass, NewLocation);
                                        }
                                    }

                                    // Stop the impact processor's landscape branch from firing GroundHit again for
                                    // this now-landed arc (it is keyed to the target-precomputed LandscapeImpactLocation).
                                    Projectile.bHasLandscapeImpact = false;
                                    Projectile.LifeTime = Projectile.MaxLifeTime;
                                }
                            }
                        }
                        else if (Alpha >= 1.0f)
                        {
                            Alpha = 1.0f;
                            NewLocation = Projectile.TargetLocation;

                            if (bIsArc || !Projectile.bContinueAfterTarget)
                            {
                                Projectile.LifeTime = Projectile.MaxLifeTime;
                            }
                        }
                        else
                        {
                            if (Alpha > 1.0f) Alpha = 1.0f;

						    NewLocation = FMath::Lerp(Projectile.ArcStartLocation, Projectile.TargetLocation, Alpha);
                            
						    float Height = 4.0f * EffectiveArcHeight * Alpha * (1.0f - Alpha);
						    NewLocation.Z += Height;

						    // Add Homing Spiral offset to the Arc position if enabled
						    if (Projectile.bIsHoming)
						    {
							    NewLocation += Projectile.HomingOffset;
						    }
                        }
					}
				}
			else
			{
				// Linear / Homing Movement logic
				FVector LocalFlightDirection;
				if (Projectile.bFollowTarget)
				{
					const FVector CurrentTarget = TargetLocation + Projectile.HomingOffset;
					FVector NewFlightDir = (CurrentTarget - CurrentLocation).GetSafeNormal();
                    
                    bool bStopFollowing = false;
                    if (Projectile.bContinueAfterTarget && !Projectile.TargetEntity.IsValid())
                    {
                        // Check if reached static target location (oscillation/flip prevention)
                        if (NewFlightDir.IsNearlyZero() || (NewFlightDir | Projectile.FlightDirection) < -0.5f)
                        {
                            bStopFollowing = true;
                        }
                    }

                    if (bStopFollowing)
                    {
                        Projectile.bFollowTarget = false;
                        Projectile.bIsHoming = false;
                        LocalFlightDirection = Projectile.FlightDirection;
                    }
                    else
                    {
                        LocalFlightDirection = NewFlightDir;
                        Projectile.FlightDirection = LocalFlightDirection;
                    }
					
					// Gradually reduce the offset if not pure homing
                    if (!Projectile.bIsHoming)
                    {
					    Projectile.HomingOffset = FMath::VInterpTo(Projectile.HomingOffset, FVector::ZeroVector, DeltaTime, Projectile.HomingInterpSpeed);
                    }
				}
				else
				{
					// Direct flight to target location - keep original direction to allow flying past target
					LocalFlightDirection = Projectile.FlightDirection;
                    if (LocalFlightDirection.IsNearlyZero())
                    {
                        LocalFlightDirection = (TargetLocation - CurrentLocation).GetSafeNormal();
                        if (LocalFlightDirection.IsNearlyZero())
                        {
                            LocalFlightDirection = Transform.GetRotation().GetForwardVector();
                        }
                        Projectile.FlightDirection = LocalFlightDirection;
                    }
				}

				// ROBUSTNESS: if the projectile exists with Speed 0, use an emergency speed (at least 100 units/s)
				const float EffectiveSpeed = FMath::Max(Projectile.Speed, 10.f); 
				// The last step only covers what is left of MaxLifeTime - at a low frame rate a full step would
				// carry the projectile up to Speed * 10 * DeltaTime past its intended range.
				const float StepTime = FMath::Clamp(Projectile.MaxLifeTime - (Projectile.LifeTime - DeltaTime), 0.f, DeltaTime);
				float MoveDist = (EffectiveSpeed * 10.f) * StepTime;
				float DistToTarget = FVector::Dist(CurrentLocation, TargetLocation);

				if (MoveDist >= DistToTarget && !Projectile.bFollowTarget && !Projectile.bContinueAfterTarget)
				{
					NewLocation = TargetLocation;
				}
				else
				{
					NewLocation = CurrentLocation + Projectile.FlightDirection * MoveDist;
				}
			}

			// EnergyWall Impact Check
			if (Projectile.bHasWallImpact && Projectile.LifeTime < Projectile.MaxLifeTime)
			{
				FVector DirToWall = Projectile.WallImpactLocation - CurrentLocation;
				float DistToWall = DirToWall.Size();
				float MoveDistThisFrame = FVector::Dist(NewLocation, CurrentLocation);

				if (MoveDistThisFrame >= DistToWall)
				{
					NewLocation = Projectile.WallImpactLocation;
					Projectile.LifeTime = Projectile.MaxLifeTime;

					// Trigger impact on server
					if (EntityManager.GetWorld()->GetNetMode() < NM_Client)
					{
						AActor* WallActor = Projectile.WallActor.Get();
						if (WallActor)
						{
							AActor* ShooterActor = nullptr;
							if (Projectile.ShooterEntity.IsValid())
							{
								if (FMassActorFragment* ActorFragment = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Projectile.ShooterEntity))
								{
									ShooterActor = ActorFragment->GetMutable();
								}
							}

							if (ShooterActor)
							{
								if (AUnitBase* ShootingUnit = Cast<AUnitBase>(ShooterActor))
								{
									// If the wall is actually a unit, trigger normal impact (damage)
									if (AUnitBase* WallUnit = Cast<AUnitBase>(WallActor))
									{
										WallUnit->HandleProjectileImpact(ShooterActor, Projectile.WallImpactLocation, Projectile.ProjectileClass, Projectile.Damage);
									}
									else if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
									{
										// It's just a wall or other non-unit actor -> Trigger effects but NO DAMAGE
										if (const AProjectile* CDO = Cast<AProjectile>(Projectile.ProjectileClass->GetDefaultObject()))
										{
											const FVector FromLoc = ShootingUnit->GetMassActorLocation();
											FVector Dir = (Projectile.WallImpactLocation - FromLoc);
											Dir.Z = 0.f;
											FRotator FaceRot = Dir.IsNearlyZero() ? FRotator::ZeroRotator : Dir.Rotation();

											PerfShooter->FireEffectsAtLocation(CDO->ImpactVFX, CDO->ImpactSound, CDO->ScaleImpactVFX, CDO->ScaleImpactSound, Projectile.WallImpactLocation, 2.0f, FaceRot);
											RTSGroundShockwave::FireProjectileImpact(PerfShooter, Projectile.ProjectileClass, Projectile.WallImpactLocation);
										}
									}
								}
							}
						}
					}
				}
			}

			// Update Rotation
			if (!Projectile.bDisableAnyRotation)
			{
				FVector MoveDir = (NewLocation - CurrentLocation).GetSafeNormal();
				float DistSqToTarget = FVector::DistSquared(NewLocation, TargetLocation);

				// Stop updating orientation at the very end to prevent weird flips or circling visuals
				if (DistSqToTarget > FMath::Square(100.f) && !MoveDir.IsNearlyZero())
				{
					// 1. Base rotation from movement direction (facing direction)
					FQuat BaseQuat = MoveDir.ToOrientationQuat();
					
					// 2. Apply static rotation offset from Projectile class
					FQuat FinalQuat = BaseQuat * Projectile.RotationOffset.Quaternion();

					// 3. Apply continuous self-rotation (RotationSpeed) over time, only if bRotateMesh is active
					if (Projectile.bRotateMesh)
					{
						// Calculate total rotation since start based on LifeTime to keep it smooth
						// Using FRotator directly to ensure same behavior as AProjectile::Tick
						FRotator TotalEigenRotation(
							Projectile.RotationSpeed.X * Projectile.LifeTime, 
							Projectile.RotationSpeed.Y * Projectile.LifeTime, 
							Projectile.RotationSpeed.Z * Projectile.LifeTime
						);
						FinalQuat = FinalQuat * TotalEigenRotation.Quaternion();
					}
					
					Transform.SetRotation(FinalQuat);
				}
			}
			Transform.SetLocation(NewLocation);

			if (Projectile.LifeTime >= Projectile.MaxLifeTime)
			{
				// Destroy projectile entity
				Context.Defer().DestroyEntity(Context.GetEntity(i));

				// Cleanup visuals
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

			// [TrailDiag] counterpart to the spawn log in ProjectileVisualManager: first flight tick.
			// If the two lines are apart, the trail is created somewhere else than it flies.
			{
				if (TrailDiagFlightCount < 8 && Projectile.LifeTime <= 0.12f)
				{
					++TrailDiagFlightCount;
					const FVector MeshWorld = (Visual.VisualRelativeTransform * Transform).GetLocation();
					const FVector TrailWorld = (Visual.Niagara_A_RelativeTransform * Transform).GetLocation();
				}
			}

			// Update Niagara
			// Own transform of the trail (see comment in ProjectileVisualManager: the
			// mesh anchor would have brought the mesh scale along and multiplied the effect).
			if (UNiagaraComponent* NC_A = Visual.Niagara_A.Get())
			{
				FTransform FinalNiagaraTransform = Visual.Niagara_A_RelativeTransform * Transform;
				NC_A->SetWorldTransform(FinalNiagaraTransform);
				NC_A->SetVisibility(bVisible);
			}

			if (UNiagaraComponent* NC_B = Visual.Niagara_B.Get())
			{
				FTransform FinalNiagaraTransform = Visual.Niagara_B_RelativeTransform * Transform;
				NC_B->SetWorldTransform(FinalNiagaraTransform);
				NC_B->SetVisibility(bVisible);
			}

			// Update ISM
			if (Visual.ISMComponent.IsValid() && Visual.InstanceIndex != INDEX_NONE)
			{
				if (bVisible)
				{
					// On the client we make sure visibility stays active
					if (EntityManager.GetWorld() && EntityManager.GetWorld()->GetNetMode() == NM_Client)
					{
						if (!Visual.ISMComponent->IsVisible() || Visual.ISMComponent->bHiddenInGame)
						{
							Visual.ISMComponent->SetHiddenInGame(false);
							Visual.ISMComponent->SetVisibility(true);
						}
					}

					Visual.ISMComponent->UpdateInstanceTransform(Visual.InstanceIndex, Visual.VisualRelativeTransform * Transform, true, true, true);
				}
				else
				{
					// Hide instance by setting scale to zero
					FTransform HiddenTransform = Visual.VisualRelativeTransform * Transform;
					HiddenTransform.SetScale3D(FVector::ZeroVector);
					Visual.ISMComponent->UpdateInstanceTransform(Visual.InstanceIndex, HiddenTransform, true, true, true);
				}
			}
		}
	}));
}
