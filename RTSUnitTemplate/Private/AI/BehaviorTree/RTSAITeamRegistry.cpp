// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "AI/BehaviorTree/RTSAITeamRegistry.h"
#include "Core/RTSLog.h"

#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Misc/ScopeLock.h"
#include "UObject/ObjectKey.h"

namespace
{
	FCriticalSection GAITeamRegistryLock;
	TMap<FObjectKey, uint64> GAITeamMasks;

	bool IsTeamControlledByHuman(const UWorld* World, int32 TeamId)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const APlayerController* PC = It->Get();
			// The AI's controller is a PlayerController too, but it has no UPlayer behind it.
			if (!PC || !PC->Player)
			{
				continue;
			}
			if (const AControllerBase* Controller = Cast<AControllerBase>(PC))
			{
				if (Controller->SelectableTeamId == TeamId)
				{
					return true;
				}
			}
		}
		return false;
	}
}

void FRTSAITeamRegistry::MarkTeamAsAI(const UWorld* World, int32 TeamId)
{
	if (!World || TeamId < 0 || TeamId > 63)
	{
		return;
	}
	const uint64 Bit = 1ull << TeamId;
	{
		FScopeLock Lock(&GAITeamRegistryLock);
		if (const uint64* Mask = GAITeamMasks.Find(FObjectKey(World)))
		{
			if ((*Mask & Bit) != 0)
			{
				return;
			}
		}
	}
	if (IsTeamControlledByHuman(World, TeamId))
	{
		return;
	}
	FScopeLock Lock(&GAITeamRegistryLock);
	GAITeamMasks.FindOrAdd(FObjectKey(World)) |= Bit;
	UE_LOG(LogRTSAI, Log, TEXT("[AITeamRegistry] Team %d is AI-driven in %s."), TeamId, *World->GetName());
}

uint64 FRTSAITeamRegistry::GetAITeamMask(const UWorld* World)
{
	if (!World)
	{
		return 0;
	}
	FScopeLock Lock(&GAITeamRegistryLock);
	const uint64* Mask = GAITeamMasks.Find(FObjectKey(World));
	return Mask ? *Mask : 0;
}
