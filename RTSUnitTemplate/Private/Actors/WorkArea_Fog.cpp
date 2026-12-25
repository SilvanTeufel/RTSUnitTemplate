// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AWorkArea: fog visibility and build-start visuals (split from WorkArea.cpp, 22.12.2026 - no logic change).

#include "Actors/WorkArea.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/BuildingBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "EngineUtils.h"   // TActorIterator (AbandonIfUnclaimed: find a worker still walking here)
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (AI-only orphan cleanup)
#include "Core/WorkerData.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Net/UnrealNetwork.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Mass/Signals/MySignals.h"   // UnitSignals::Idle / GoToResourceExtraction (ReserveMiningSlotOrReassign follow-up)
#include "Engine/Texture.h"
#include "Actors/FogActor.h"   // IsWorldPositionRevealed (fog gate for planned build sites)
#include "Controller/PlayerController/CustomControllerBase.h"   // AlliedTeamsMask



namespace
{
	/**
	 * 1 = build areas of a foreign team follow the fog of war.
	 * 0 = the old behaviour (always drawn), kept so the two states can be measured against each other.
	 */
	static int32 GRTSFogHidesWorkAreas = 1;
	static FAutoConsoleVariableRef CVarRTSFogHidesWorkAreas(
		TEXT("rts.fow.workareas"),
		GRTSFogHidesWorkAreas,
		TEXT("Hide foreign build areas the local alliance cannot currently see. 0 = always visible (pre-fix behaviour)."),
		ECVF_Default);

	/**
	 * Aggregated over all areas, so the log gets one line per interval instead of one per actor.
	 *
	 * Deliberately counted in accumulated delta time rather than against the world clock: a static
	 * holding a world timestamp survives the PIE session that produced it, while the clock restarts
	 * at zero - the report would then sit in the future forever and never fire again.
	 */
	struct FWorkAreaFogDiag
	{
		float  ReportTimer        = 0.f;
		uint64 LastFrame          = 0;
		int32  SamplesForeign     = 0;   // foreign build areas sampled
		int32  SamplesInFog       = 0;   // ... of those, standing outside the local alliance's vision
		double SecondsInFog       = 0.0; // actor-seconds spent in fog
		double SecondsShownInFog  = 0.0; // ... of those, actor-seconds actually rendered
	};
	static FWorkAreaFogDiag GWorkAreaFogDiag;

	static constexpr float WorkAreaFogReportInterval = 20.f;
}

void AWorkArea::UpdateFogVisibility(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World) return;

	// A dedicated server draws nothing and keeps no fog mask - there is nothing to decide here.
	if (World->GetNetMode() == NM_DedicatedServer) return;

	// Resource areas belong to the map and stay visible; this gate is about planned build sites.
	if (Type != WorkAreaData::BuildArea && Type != WorkAreaData::Base) return;

	FogCheckTimer += DeltaTime;
	if (FogCheckTimer < FogCheckInterval) return;
	const float Elapsed = FogCheckTimer;
	FogCheckTimer = 0.f;

	// The report is advanced by whichever area runs first in a frame, so the interval stays wall
	// clock and does not scale with the number of areas alive.
	const bool bFirstThisFrame = (GWorkAreaFogDiag.LastFrame != GFrameCounter);
	if (bFirstThisFrame)
	{
		GWorkAreaFogDiag.LastFrame = GFrameCounter;
		// The frame's own delta, not this actor's accumulated interval: every area carries its own
		// timer, so whichever ran first contributed a value that had nothing to do with the frame
		// and the report fired far too early.
		GWorkAreaFogDiag.ReportTimer += World->GetDeltaSeconds();
	}

	ACustomControllerBase* LocalPC = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC && PC->IsLocalController())
		{
			LocalPC = Cast<ACustomControllerBase>(PC);
			break;
		}
	}
	if (!LocalPC)
	{
		ApplyFogHidden(false);   // no local view to judge with - never hide on a guess
		return;
	}

	// A neutral area (TeamId 0) is placed by the level, not planned by a team - always visible.
	// So is anything the local alliance owns, and everything at all for a spectator (team 0).
	int64 AllianceMask = LocalPC->AlliedTeamsMask;
	if (AllianceMask == 0 && LocalPC->SelectableTeamId != 0)
	{
		AllianceMask = (1LL << LocalPC->SelectableTeamId);
	}
	const bool bAlwaysVisible =
		   (TeamId == 0)
		|| (LocalPC->SelectableTeamId == 0)
		|| (TeamId == LocalPC->SelectableTeamId)
		|| ((AllianceMask & (1LL << TeamId)) != 0);

	if (bAlwaysVisible)
	{
		ApplyFogHidden(false);
		return;
	}

	AFogActor* Fog = CachedFogActor.Get();
	if (!Fog)
	{
		AFogActor* AnyFog = nullptr;
		for (TActorIterator<AFogActor> It(World); It; ++It)
		{
			AnyFog = *It;
			if (AnyFog->TeamId == LocalPC->SelectableTeamId)
			{
				Fog = AnyFog;
				break;
			}
		}
		if (!Fog) Fog = AnyFog;   // single-fog levels do not tag a team
		if (!Fog)
		{
			ApplyFogHidden(false);   // level without fog of war
			return;
		}
		CachedFogActor = Fog;
	}

	const bool bRevealed = Fog->IsWorldPositionRevealed(GetActorLocation());

	++GWorkAreaFogDiag.SamplesForeign;
	if (!bRevealed)
	{
		++GWorkAreaFogDiag.SamplesInFog;
		GWorkAreaFogDiag.SecondsInFog += Elapsed;
		if (!GRTSFogHidesWorkAreas)
		{
			GWorkAreaFogDiag.SecondsShownInFog += Elapsed;
		}
	}

	ApplyFogHidden(GRTSFogHidesWorkAreas != 0 && !bRevealed);

	if (bFirstThisFrame && GWorkAreaFogDiag.ReportTimer >= WorkAreaFogReportInterval)
	{
		const float Share = GWorkAreaFogDiag.SamplesForeign > 0
			? 100.f * float(GWorkAreaFogDiag.SamplesInFog) / float(GWorkAreaFogDiag.SamplesForeign)
			: 0.f;

		GWorkAreaFogDiag.ReportTimer = 0.f;
		GWorkAreaFogDiag.SamplesForeign = 0;
		GWorkAreaFogDiag.SamplesInFog = 0;
		GWorkAreaFogDiag.SecondsInFog = 0.0;
		GWorkAreaFogDiag.SecondsShownInFog = 0.0;
	}
}

void AWorkArea::ApplyFogHidden(bool bHide)
{
	if (bFogHidden == bHide) return;
	bFogHidden = bHide;

	// Via the COMPONENTS and not via SetActorHiddenInGame - the difference is
	// replication.
	//
	// Fog visibility is a decision PER VIEWER: two players in different teams
	// must see the same construction site differently. AActor::bHidden, however, is a value per
	// ACTOR and declared `Replicated` in Actor.h - what the server writes, everyone gets.
	// On the dedicated server that was fatal: BeginPlay hides every construction site, and the only
	// place that reverts it (UpdateFogVisibility) returns early for NM_DedicatedServer - rightly, since
	// without rendering there is no fog mask. The server held bHidden permanently and
	// sent it to every client.
	//
	// An attempt to solve this via DISABLE_REPLICATED_PRIVATE_PROPERTY(AActor, bHidden) and
	// keep SetActorHiddenInGame did NOT work - the construction sites stayed invisible.
	// USceneComponent::bHiddenInGame, in contrast, carries no Replicated marker and stays local.
	//
	// The original property is preserved: the switch lies ABOVE the visibility
	// that the Blueprint sets itself at construction start (that uses bVisible, not bHiddenInGame).
	// Collision stays untouched, the ECC_Visibility click channel keeps working.
	//
	// SetHiddenInGame(..., Propagate) alone is NOT enough: it OVERWRITES the flag of every child
	// (SceneComponent.cpp) and thus cleared the bHiddenInGame=true that the TriggerCapsule brings
	// from UShapeComponent - the collision capsule became visible in game. That is why the
	// initial state of each component is remembered once and restored on reveal,
	// instead of setting it to "visible" across the board.
	TInlineComponentArray<USceneComponent*> Components;
	GetComponents(Components);

	if (!bFogOwnStateRemembered)
	{
		FogOwnState.Reset();
		for (USceneComponent* K : Components)
		{
			if (K) FogOwnState.Add(K, K->bHiddenInGame);
		}
		bFogOwnStateRemembered = true;
	}

	for (USceneComponent* K : Components)
	{
		if (!K) continue;
		// When hiding, everything off; when revealing, back to what the component itself
		// wanted. Components added after remembering are unknown - they count as
		// visible, which matches the old behaviour of SetActorHiddenInGame.
		const bool* OwnCenterValue = FogOwnState.Find(K);
		K->SetHiddenInGame(bHide ? true : (OwnCenterValue ? *OwnCenterValue : false), /*bPropagateToChildren=*/false);
	}
}

void AWorkArea::HideWhenFinishedBuildingVisible()
{
	// Drawn visibly = the placement processor has set a visual instance of the building visible
	// once (bWasVisible). For skeletal units the visible actor is enough.
	bool bBuildingVisible = false;
	if (const AMassUnitBase* MassBuilding = Cast<AMassUnitBase>(FinishedBuilding))
	{
		if (MassBuilding->bUseSkeletalMovement)
		{
			bBuildingVisible = !MassBuilding->IsHidden();
		}
		else if (const FMassUnitVisualFragment* Visual = MassBuilding->GetVisualFragment())
		{
			for (const FMassUnitVisualInstance& Instance : Visual->VisualInstances)
			{
				if (Instance.bWasVisible)
				{
					bBuildingVisible = true;
					break;
				}
			}
		}
	}
	else
	{
		bBuildingVisible = FinishedBuilding && !FinishedBuilding->IsHidden();
	}

	if (!bBuildingVisible)
	{
		return;
	}

	bHiddenForFinishedBuilding = true;
	if (RootComponent)
	{
		RootComponent->SetVisibility(false, /*bPropagateToChildren=*/true);
	}
}

void AWorkArea::SetStartedBuilding(bool bNewStarted)
{
	// Only the server writes the state. The tick also runs on clients and reset
	// StartedBuilding there locally (Building is not replicated, so always empty on the client) -
	// that immediately brought the hidden mesh back on the client (dedicated server, 02.10.2026).
	// Clients get the value exclusively via OnRep_StartedBuilding.
	if (!HasAuthority())
	{
		return;
	}
	if (StartedBuilding == bNewStarted)
	{
		return;
	}
	StartedBuilding = bNewStarted;
	ApplyStartedBuildingVisuals();
}

void AWorkArea::OnRep_StartedBuilding()
{
	ApplyStartedBuildingVisuals();
}

void AWorkArea::ApplyStartedBuildingVisuals()
{
	if (bHideMeshOnBuildStart && Mesh)
	{
		if (StartedBuilding)
		{
			// Always hide and remember - not only when the mesh is currently visible. If it was off at that
			// moment for another reason, the flag stayed empty and nothing kept it hidden later.
			Mesh->SetVisibility(false, /*bPropagateToChildren=*/false);
			bMeshHiddenByBuildStart = true;
		}
		else if (bMeshHiddenByBuildStart)
		{
			Mesh->SetVisibility(true, /*bPropagateToChildren=*/false);
			bMeshHiddenByBuildStart = false;
		}
	}
	OnBuildStarted(StartedBuilding);
}
