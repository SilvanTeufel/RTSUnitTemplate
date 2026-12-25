// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/PCGCollisionDisabler.h"
#include "Core/RTSLog.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"

APCGCollisionDisabler::APCGCollisionDisabler()
{
	PrimaryActorTick.bCanEverTick = false;
}

void APCGCollisionDisabler::BeginPlay()
{
	Super::BeginPlay();
	DisableCollisionNow();
}

int32 APCGCollisionDisabler::DisableCollisionNow()
{
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return 0;
	}

	int32 Components = 0;
	int32 OwnerCount = 0;
	for (TActorIterator<AActor> It(WorldPtr); It; ++It)
	{
		AActor* A = *It;
		if (!A || !A->GetClass()->GetName().Contains(OwnerFilter))
		{
			continue;
		}

		TArray<UInstancedStaticMeshComponent*> Instances;
		A->GetComponents(Instances);
		if (Instances.Num() == 0)
		{
			continue;
		}
		++OwnerCount;
		for (UInstancedStaticMeshComponent* C : Instances)
		{
			if (!C || C->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
			{
				continue;
			}
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			++Components;
		}
	}

	return Components;
}
