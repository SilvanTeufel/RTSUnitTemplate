// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/MassUnitPlacementProcessor.h"
#include "MassCommonFragments.h"
#include "Characters/Unit/BuildingBase.h"
#include "MassExecutionContext.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassActorSubsystem.h"
#include "MassRepresentationFragments.h"
#include "GameFramework/Actor.h"
#include "Characters/Unit/UnitBase.h"
#include "ProfilingDebugging/CsvProfiler.h"

UMassUnitPlacementProcessor::UMassUnitPlacementProcessor() {
    ExecutionFlags = (int32)EProcessorExecutionFlags::All;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
    ExecutionOrder.ExecuteAfter.Add(TEXT("ActorTransformSyncProcessor"));
}

void UMassUnitPlacementProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) {
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddRequirement<FMassUnitVisualFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVisualEffectFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassVisibilityFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    // Optional, so that no entity missing the fragment drops out of the query.
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    // For the sync below: only so that a standing BUILDING that never got the stop tag
    // is recognized. Measured on 22.09.2026: WallTower extensions do not carry it.
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::Optional);
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Optional);
    EntityQuery.AddTagRequirement<FMassUseSkeletalMovementTag>(EMassFragmentPresence::None);
    EntityQuery.RegisterWithProcessor(*this);
}

// Collected ISM instance update for batched dispatch
struct FISMInstanceUpdate
{
    int32 InstanceIndex;
    FTransform NewTransform;
    bool bTeleport;
};

void UMassUnitPlacementProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) {

	// See mass_scopes: makes this processor visible in the CSV as column Exclusive/UMassUnitPlacementProcessor.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassUnitPlacementProcessor);

    // Batch-Update: collect updates per ISM component instead of calling UpdateInstanceTransform individually
    TMap<UInstancedStaticMeshComponent*, TArray<FISMInstanceUpdate>> BatchedUpdates;

    EntityQuery.ForEachEntityChunk(Context, ([&BatchedUpdates](FMassExecutionContext& Context) {
        TArrayView<FMassUnitVisualFragment> VisualList = Context.GetMutableFragmentView<FMassUnitVisualFragment>();
        TConstArrayView<FMassVisualEffectFragment> EffectList = Context.GetFragmentView<FMassVisualEffectFragment>();
        TConstArrayView<FMassVisibilityFragment> VisibilityList = Context.GetFragmentView<FMassVisibilityFragment>();
        TArrayView<FMassAgentCharacteristicsFragment> CharList = Context.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
        TConstArrayView<FMassRepresentationLODFragment> LODFragments = Context.GetFragmentView<FMassRepresentationLODFragment>();
        TArrayView<FTransformFragment> TransformList = Context.GetMutableFragmentView<FTransformFragment>();
        TConstArrayView<FMassActorFragment> ActorList = Context.GetFragmentView<FMassActorFragment>();

        const bool bHasEffect = !EffectList.IsEmpty();
        const bool bHasVisibility = !VisibilityList.IsEmpty();
        const bool bHasLOD = !LODFragments.IsEmpty();

        const bool bChunkIsStopped = Context.DoesArchetypeHaveTag<FMassStateStopMovementTag>();
        const bool bChunkIsDead = Context.DoesArchetypeHaveTag<FMassStateDeadTag>();

            
        for (int i = 0; i < Context.GetNumEntities(); ++i) {
            FMassUnitVisualFragment& VisualFrag = VisualList[i];
            FMassAgentCharacteristicsFragment& CharFrag = CharList[i];

            // KEEP THE FTransformFragment OF A STANDING UNIT UP TO DATE.
            //
            // MEASURED on 22.09.2026 on Level_6_Survive: for buildings PositionedTransform moves
            // along correctly (the ISM is drawn from it, and it visibly sits correctly on the
            // terrain) while the FTransformFragment REMAINS STUCK on an old value -
            // Xeno buildings at a constant 11.0 with ground 7.0, WallTower on the bare ground
            // (deviation -199.0 = exactly the capsule half height) or on frozen
            // intermediate values from the landing approach (-42.2, -231.1, -320.9, -470.4).
            //
            // It is not that someone writes a wrong value: NOBODY writes. Proven by
            // two measurements with zero hits - [BodenZweig] (HandleGroundAndHeight does not run
            // for standing buildings at all) and [TFragSchreiber] (neither LookAt nor the
            // movement processor touches it), while 4 buildings deviated in the same run.
            //
            // GetMassActorLocation reads the FTransformFragment FIRST. So the old
            // value hit everything that reads the Mass position: extension preview area,
            // hover point, EnergyWall socket, BuildArea on high ground.
            //
            // ONLY for stopped units. For a moving one the FTransformFragment is the
            // leading store and PositionedTransform follows it - there this sync would be
            // exactly the wrong way round and would throw the movement back.
            // A BUILDING that no longer flies and may no longer drive is standing - even without
            // a stop tag. The WallTower extensions never get it; in the measurement of 22.09.2026
            // therefore 23 of 47 buildings stayed on the old value, the towers at exactly
            // -199.0 (one capsule half height). During the landing approach CanMove is still true, there
            // the TransformFragment leads - exactly why CanMove is checked here and
            // not merely "is a building".
            bool bIsSettledBuilding = false;
            if (!ActorList.IsEmpty())
            {
                if (const AUnitBase* OwnerUnit = Cast<AUnitBase>(ActorList[i].Get()))
                {
                    bIsSettledBuilding = OwnerUnit->IsA(ABuildingBase::StaticClass())
                                      && !OwnerUnit->CanMove
                                      && !CharFrag.bIsFlying;
                }
            }

            if ((bChunkIsStopped || bIsSettledBuilding) && !TransformList.IsEmpty())
            {
                FTransform& LiveTransform = TransformList[i].GetMutableTransform();
                if (!LiveTransform.GetLocation().Equals(CharFrag.PositionedTransform.GetLocation(), 1.f))
                {
                    LiveTransform.SetLocation(CharFrag.PositionedTransform.GetLocation());
                }
            }

            bool bForceHidden = false;
            if (bHasEffect)
            {
                bForceHidden = EffectList[i].bForceHidden;
            }


            // LOD-Skip: Entities with LOD::Off get their ISMs hidden and are skipped
            if (bHasLOD && LODFragments[i].LOD == EMassLOD::Off)
            {
                for (FMassUnitVisualInstance& Instance : VisualFrag.VisualInstances)
                {
                    if (Instance.bWasVisible && Instance.TargetISM.IsValid())
                    {
                        FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
                        FISMInstanceUpdate& Update = BatchedUpdates.FindOrAdd(Instance.TargetISM.Get()).AddDefaulted_GetRef();
                        Update.InstanceIndex = Instance.InstanceIndex;
                        Update.NewTransform = HiddenTransform;
                        Update.bTeleport = true;
                        Instance.bWasVisible = false;
                    }
                }
                continue;
            }

            // Requested item 2: no more casts, PositionedTransform directly (BaseTransform)
            FTransform BaseTransform = CharFrag.PositionedTransform;


            if (bChunkIsStopped && bChunkIsDead)
            {
                // Continue death rotation only for flying units
                if (CharFrag.bIsFlying)
                {
                    FVector CurrentLocation = BaseTransform.GetLocation();
                    FRotator CurrentRot = BaseTransform.GetRotation().Rotator();
                    
                    // Target Z is the ground (LastGroundLocation + capsule offset)
                    float TargetZ = CharFrag.LastGroundLocation + CharFrag.CapsuleHeight;
                    bool bIsStillFalling = CurrentLocation.Z > (TargetZ + 1.f);

                    if (bIsStillFalling)
                    {
                        float DeltaTime = Context.GetDeltaTimeSeconds();

                        // A: continue the rotation (spin)
                        if (CharFrag.VerticalDeathRotationMultiplier > 0.f)
                        {
                            CurrentRot.Yaw += CharFrag.VerticalDeathRotationMultiplier * DeltaTime;
                        }

                        // B: force sinking (Z movement)
                        // 500.f serves as an example sink speed (roughly matches the SyncProcessor speed)
                        float NewZ = FMath::FInterpConstantTo(CurrentLocation.Z, TargetZ, DeltaTime, 500.f);
                        CurrentLocation.Z = NewZ;

                        // C: update the transform
                        BaseTransform.SetLocation(CurrentLocation);
                        BaseTransform.SetRotation(FRotator(0.f, CurrentRot.Yaw, 0.f).Quaternion());

                        // D: persistence (write into the fragment) so the next frame starts from the new position
                        CharFrag.PositionedTransform = BaseTransform;

                        // Force an update in the next frame while we are falling/rotating
                        CharFrag.bTransformDirty = true;
                    }
                    else
                    {
                        // Arrived on the ground: level the rotation (zero pitch/roll)
                        BaseTransform.SetRotation(FRotator(0.f, CurrentRot.Yaw, 0.f).Quaternion());
                        CharFrag.PositionedTransform.SetRotation(BaseTransform.GetRotation());
                    }
                }
                else 
                {
                    // Non-flying dead units: only level the rotation
                    FRotator CurrentRot = BaseTransform.GetRotation().Rotator();
                    BaseTransform.SetRotation(FRotator(0.f, CurrentRot.Yaw, 0.f).Quaternion());
                }
            }

            bool bVisible = true;
            if (bHasVisibility)
            {
                const FMassVisibilityFragment& Vis = VisibilityList[i];
                bVisible = Vis.bIsVisibleEnemy && Vis.bIsOnViewport && !bForceHidden;
            }
            else
            {
                bVisible = !bForceHidden;
            }

            // Check if visibility state has changed to force an update
            bool bVisibilityChanged = false;
            for (const FMassUnitVisualInstance& Instance : VisualFrag.VisualInstances)
            {
                if (Instance.bWasVisible != bVisible)
                {
                    bVisibilityChanged = true;
                    break;
                }
            }

            // Dirty-Flag check: skip entities whose transform hasn't changed and whose visibility is unchanged
            if (!CharFrag.bTransformDirty && !VisualFrag.bUseSkeletalMovement && !bVisibilityChanged)
            {
                continue;
            }

            if (bVisibilityChanged)
            {
                CharFrag.bTransformDirty = true;
            }

            // Reset dirty flag after processing
            CharFrag.bTransformDirty = false;

            if (VisualFrag.bUseSkeletalMovement) {
                for (FMassUnitVisualInstance& Instance : VisualFrag.VisualInstances) {
                    if (Instance.TargetISM.IsValid() && Instance.TemplateISM.IsValid()) {
                        FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
                        FISMInstanceUpdate& Update = BatchedUpdates.FindOrAdd(Instance.TargetISM.Get()).AddDefaulted_GetRef();
                        Update.InstanceIndex = Instance.InstanceIndex;
                        Update.NewTransform = HiddenTransform;
                        Update.bTeleport = true;
                        Instance.bWasVisible = false;
                    }
                }
                continue;
            }

            for (FMassUnitVisualInstance& Instance : VisualFrag.VisualInstances) {
                if (Instance.TargetISM.IsValid() && Instance.TemplateISM.IsValid()) {
                    if (bVisible) {
                        FTransform FinalTransform = Instance.CurrentRelativeTransform * BaseTransform;
                        bool bTeleport = !Instance.bWasVisible;
                        FISMInstanceUpdate& Update = BatchedUpdates.FindOrAdd(Instance.TargetISM.Get()).AddDefaulted_GetRef();
                        Update.InstanceIndex = Instance.InstanceIndex;
                        Update.NewTransform = FinalTransform;
                        Update.bTeleport = bTeleport;
                        Instance.bWasVisible = true;
                    } else {
                        FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
                        FISMInstanceUpdate& Update = BatchedUpdates.FindOrAdd(Instance.TargetISM.Get()).AddDefaulted_GetRef();
                        Update.InstanceIndex = Instance.InstanceIndex;
                        Update.NewTransform = HiddenTransform;
                        Update.bTeleport = true;
                        Instance.bWasVisible = false;
                    }
                }
            }
        }
    }));

    // Batched dispatch: sort by index for cache-friendliness, use BatchUpdateInstancesTransforms when contiguous
    for (auto& [ISM, Updates] : BatchedUpdates)
    {
        if (!ISM) continue;

        // Sort by InstanceIndex for cache-friendly access
        Updates.Sort([](const FISMInstanceUpdate& A, const FISMInstanceUpdate& B)
        {
            return A.InstanceIndex < B.InstanceIndex;
        });

        // Check if indices form a contiguous range
        bool bContiguous = Updates.Num() > 1;
        for (int32 j = 1; j < Updates.Num() && bContiguous; ++j)
        {
            if (Updates[j].InstanceIndex != Updates[j-1].InstanceIndex + 1)
            {
                bContiguous = false;
            }
        }

        if (bContiguous)
        {
            // Contiguous range — use BatchUpdateInstancesTransforms
            TArray<FTransform> Transforms;
            Transforms.Reserve(Updates.Num());
            bool bAnyTeleport = false;
            for (const FISMInstanceUpdate& U : Updates)
            {
                Transforms.Add(U.NewTransform);
                bAnyTeleport |= U.bTeleport;
            }
            ISM->BatchUpdateInstancesTransforms(
                Updates[0].InstanceIndex,
                MakeArrayView(Transforms),
                /*bWorldSpace=*/ true,
                /*bMarkRenderStateDirty=*/ false,
                bAnyTeleport);
        }
        else
        {
            // Non-contiguous — individual updates (but sorted for better cache usage)
            for (const FISMInstanceUpdate& U : Updates)
            {
                ISM->UpdateInstanceTransform(U.InstanceIndex, U.NewTransform, true, false, U.bTeleport);
            }
        }

        // Update only dynamic data (transforms) on GPU to maintain motion vectors for TAA/Motion Blur.
        ISM->MarkRenderDynamicDataDirty();
    }
}
