// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/AIExpansionSite.h"
#include "Components/BillboardComponent.h"

const FName AAIExpansionSite::ExpansionSiteTag(TEXT("AIExpansionSite"));

AAIExpansionSite::AAIExpansionSite()
{
	PrimaryActorTick.bCanEverTick = false;

	SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	SetRootComponent(SceneRoot);

#if WITH_EDITORONLY_DATA
	Billboard = CreateDefaultSubobject<UBillboardComponent>(TEXT("Billboard"));
	Billboard->SetupAttachment(SceneRoot);
	Billboard->SetHiddenInGame(true);
#endif

	// The expansion logic searches via the tag, not via the class - so actors tagged by hand
	// from older levels remain valid.
	Tags.AddUnique(ExpansionSiteTag);
}

bool AAIExpansionSite::IsTeamAllowed(int32 TeamId) const
{
	// An empty list deliberately means "open to all": a freshly placed marker should work
	// without having to enter teams first.
	return AllowedTeamIds.IsEmpty() || AllowedTeamIds.Contains(TeamId);
}

bool AAIExpansionSite::IsTeamAllowedForActor(const AActor* Marker, int32 TeamId)
{
	if (!IsValid(Marker))
	{
		return false;
	}

	if (const AAIExpansionSite* SlotLocation = Cast<AAIExpansionSite>(Marker))
	{
		return SlotLocation->IsTeamAllowed(TeamId);
	}

	// Only tagged, not an own class: unchanged behaviour, every team may.
	return true;
}
