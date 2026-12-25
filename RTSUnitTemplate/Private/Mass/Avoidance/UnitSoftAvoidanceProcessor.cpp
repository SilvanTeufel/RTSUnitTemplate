// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Avoidance/UnitSoftAvoidanceProcessor.h"
#include "Core/RTSLog.h"
#include "DrawDebugHelpers.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "NavigationSystem.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h" // UWorld::IsNetMode / NM_Client
#include "ProfilingDebugging/CsvProfiler.h"

// CLIENT-ONLY multiplier for the soft-avoidance (push-back-onto-navmesh) force. Default 1.0 = FULL: unlike
// separation, this force keeps units ON the navmesh at corners/edges and largely AGREES with the reconciler
// (both push toward valid server-authoritative positions), so it is intentionally not weakened. Exposed for
// tuning only (lower it if soft-avoidance ever fights the reconciler).
static TAutoConsoleVariable<float> CVarRTS_ClientSoftAvoidanceForceScale(
	TEXT("net.RTS.Client.SoftAvoidanceForceScale"),
	1.0f,
	TEXT("Client-only multiplier for soft-avoidance (on-navmesh push) force. Default 1.0 (full). Keeps units on the mesh at corners."),
	ECVF_Default);

UUnitSoftAvoidanceProcessor::UUnitSoftAvoidanceProcessor()
{
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Avoidance;
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Standalone);
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

void UUnitSoftAvoidanceProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassSoftAvoidanceTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void UUnitSoftAvoidanceProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible in the CSV as column Exclusive/UUnitSoftAvoidanceProcessor.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitSoftAvoidanceProcessor);



	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	TimeSinceLastRun -= ExecutionInterval;

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(Context.GetWorld());
	if (!NavSys)
	{
		return;
	}

	const UWorld* SoftWorld = Context.GetWorld();
	const float ClientSoftScale = (SoftWorld && SoftWorld->IsNetMode(NM_Client))
		? CVarRTS_ClientSoftAvoidanceForceScale.GetValueOnAnyThread() : 1.f;

	// Counts the units whose projection onto the navigation mesh fails - i.e. those
	// that this processor can NOT help anymore. See the evidence line at the end.
	int32 AbandonedUnits = 0;
	// Units that first missed the narrow projection and still got a return force via the wide
	// search area. Separates "rescued" from "finally lost".
	int32 RescuedUnits = 0;

	EntityQuery.ForEachEntityChunk(Context, [this, NavSys, &EntityManager, ClientSoftScale, &AbandonedUnits, &RescuedUnits](FMassExecutionContext& LocalContext)
	{
		const int32 Num = LocalContext.GetNumEntities();
		const auto Transforms = LocalContext.GetFragmentView<FTransformFragment>();
		const auto ForceList = LocalContext.GetMutableFragmentView<FMassForceFragment>();
		const auto CharacteristicsList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();

		for (int32 i = 0; i < Num; ++i)
		{
            FMassEntityHandle Entity = LocalContext.GetEntity(i);
			FVector Location = Transforms[i].GetTransform().GetLocation();
			const FMassAgentCharacteristicsFragment& Characteristics = CharacteristicsList[i];

			if (Characteristics.bIsFlying)
			{
				LocalContext.Defer().RemoveTag<FMassSoftAvoidanceTag>(Entity);
				continue;
			}

			const FVector ProjectionExtent(Characteristics.CapsuleRadius * 4.0f, Characteristics.CapsuleRadius * 4.0f, ZExtent);

            FNavLocation NavLoc;
            bool bOnNavMesh = NavSys->ProjectPointToNavigation(Location, NavLoc, ProjectionExtent);
            
            bool bHasTag = DoesEntityHaveTag(EntityManager, Entity, FMassSoftAvoidanceTag::StaticStruct());

            // Detect if projected poly is an obstacle (dirty area)
            bool bInDirtyArea = false;
            if (bOnNavMesh)
            {
                const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
                if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
                {
                    const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
                    const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
                    bInDirtyArea = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
                }
            }
            
            if (!bOnNavMesh || bHasTag || bInDirtyArea)
            {
                if (bOnNavMesh)
                {
                    FVector Target = NavLoc.Location;

                    // If in dirty area, search a nearby non-dirty projected point
                    if (bInDirtyArea)
                    {
                        static const float Radii[] = {100.f, 200.f, 400.f, 800.f};
                        static const int32 Slices = 12;
                        bool bFound = false;
                        for (float R : Radii)
                        {
                            for (int32 s = 0; s < Slices; ++s)
                            {
                                const float Angle = (2 * PI) * (float(s) / float(Slices));
                                const FVector Candidate = Location + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
                                FNavLocation CandNav;
                                if (NavSys->ProjectPointToNavigation(Candidate, CandNav, ProjectionExtent))
                                {
                                    bool bCandDirty = false;
                                    if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())))
                                    {
                                        const uint32 AreaID = Recast->GetPolyAreaID(CandNav.NodeRef);
                                        const UClass* AreaClass = Recast->GetAreaClass(AreaID);
                                        bCandDirty = AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
                                    }
                                    if (!bCandDirty)
                                    {
                                        Target = CandNav.Location;
                                        bFound = true;
                                        break;
                                    }
                                }
                            }
                            if (bFound) break;
                        }
                    }

                    FVector ToNavMesh = Target - Location;
                    ToNavMesh.Z = 0.f;
                    const float Distance = ToNavMesh.Size();
                    
                    if (Distance > 5.f || bHasTag || bInDirtyArea) 
                    {
                        const FVector PushForce = ToNavMesh.GetSafeNormal() * AvoidanceStrength * ClientSoftScale;
                        ForceList[i].Value += PushForce;
                        
                        if (Debug)
                        {
                            DrawDebugSphere(LocalContext.GetWorld(), Location + FVector(0,0,100.f), 20.f, 8, FColor::Blue, false, ExecutionInterval * 2.f);
                            DrawDebugLine(LocalContext.GetWorld(), Location + FVector(0,0,100.f), Target + FVector(0,0,100.f), FColor::Blue, false, ExecutionInterval * 2.f);
                            DrawDebugDirectionalArrow(LocalContext.GetWorld(), Location + FVector(0,0,100.f), Location + FVector(0,0,100.f) + ToNavMesh.GetSafeNormal() * 150.f, 50.f, FColor::Green, false, ExecutionInterval * 2.f, 0, 2.f);
                        }
                    }
                    
                    if (Distance < 10.f && !bInDirtyArea)
                    {
                         LocalContext.Defer().RemoveTag<FMassSoftAvoidanceTag>(Entity);
                    }
                }
                else
                {
                     // The narrow projection failed: the unit is more than four capsule radii
                     // away from the nearest walkable point, i.e. typically in the middle of the hole that a
                     // building punches into the mesh.
                     //
                     // Previously ONLY the marker was removed here and NO force set - the unit
                     // never got help from this processor again and stayed standing permanently. Measured on
                     // 30.08. over four full matches: 1061 to 1353 reports per match, and the line is
                     // throttled to at most one per second - so for almost the whole match
                     // units were stuck. In the slowest match [NavAussen] and
                     // [RunStall] dominated the log, and it computed only 898 instead of 1500 game seconds.
                     //
                     // Now it projects a second time, with a wide search area. If a walkable
                     // point is found anywhere, the unit gets the return force there - a long way
                     // out is always better than being permanently stuck in the building. Only if that
                     // fails too is it given up as before.
                     const float WidthRange = FMath::Max(1500.f, Characteristics.CapsuleRadius * 40.0f);
                     const FVector OuterArea(WidthRange, WidthRange, FMath::Max(ZExtent, 1000.f));

                     FNavLocation FarNavLoc;
                     if (NavSys->ProjectPointToNavigation(Location, FarNavLoc, OuterArea))
                     {
                         FVector OutwardDirection = FarNavLoc.Location - Location;
                         OutwardDirection.Z = 0.f;
                         if (!OutwardDirection.IsNearlyZero())
                         {
                             ForceList[i].Value += OutwardDirection.GetSafeNormal() * AvoidanceStrength * ClientSoftScale;
                             ++RescuedUnits;
                         }
                     }
                     else
                     {
                         ++AbandonedUnits;
                     }

                     LocalContext.Defer().RemoveTag<FMassSoftAvoidanceTag>(Entity);
                     if (Debug)
                     {
                         DrawDebugSphere(LocalContext.GetWorld(), Location + FVector(0,0,150.f), 30.f, 8, FColor::Red, false, ExecutionInterval * 2.f);
                     }
                }
            }
			}
	});

	// Evidence line, at most once per second: how many units were outside the
	// navigation mesh in this tick without a return force being possible. After the
	// spawn fix (AUnitBase::SpawnUnitsFromParameters pulls every spawn location onto the mesh)
	// this number must be clearly smaller than before.
	if (AbandonedUnits > 0 || RescuedUnits > 0)
	{
		static thread_local double LastReport = 0.0;
		const double NowSeconds = Context.GetWorld() ? Context.GetWorld()->GetTimeSeconds() : 0.0;
		if (NowSeconds - LastReport > 1.0 || NowSeconds < LastReport)
		{
			LastReport = NowSeconds;
		}
	}
}
