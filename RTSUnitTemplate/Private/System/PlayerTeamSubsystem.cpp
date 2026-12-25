// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/PlayerTeamSubsystem.h"
#include "Core/RTSLog.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/ControllerBase.h"

void UPlayerTeamSubsystem::SetTeamForPlayer(APlayerController* PlayerController, int32 TeamId)
{
	if (PlayerController && PlayerController->PlayerState)
	{
		// 1) PlayerId (can change across travel, but we store it anyway)
		const int32 PlayerId = PlayerController->PlayerState->GetPlayerId();
		PendingTeams.FindOrAdd(PlayerId) = TeamId;

		// 2) Player name as a more stable key across travel (as long as the name stays the same)
		const FString PlayerName = PlayerController->PlayerState->GetPlayerName();
		if (!PlayerName.IsEmpty())
		{
			PendingTeamsByName.FindOrAdd(PlayerName) = TeamId;
		}

		// 3) Network address as last fallback (seamless keeps the connection)
		const FString NetAddr = PlayerController->GetPlayerNetworkAddress();
		if (!NetAddr.IsEmpty())
		{
			PendingTeamsByNetworkAddress.FindOrAdd(NetAddr) = TeamId;
		}

	}
}

bool UPlayerTeamSubsystem::GetTeamForPlayer(APlayerController* PlayerController, int32& OutTeamId, bool bConsume)
{
	if (PlayerController && PlayerController->PlayerState)
	{
		const int32 PlayerId = PlayerController->PlayerState->GetPlayerId();
		const FString PlayerName = PlayerController->PlayerState->GetPlayerName();
		const FString NetAddr = PlayerController->GetPlayerNetworkAddress();

		// 1) Attempt via PlayerId
		if (int32* FoundTeam = PendingTeams.Find(PlayerId))
		{
			OutTeamId = *FoundTeam;
			if (bConsume)
			{
				PendingTeams.Remove(PlayerId);
				if (!PlayerName.IsEmpty()) { PendingTeamsByName.Remove(PlayerName); }
				if (!NetAddr.IsEmpty()) { PendingTeamsByNetworkAddress.Remove(NetAddr); }
			}
			return true;
		}

		// 2) Attempt via player name
		if (!PlayerName.IsEmpty())
		{
			if (int32* FoundTeamByName = PendingTeamsByName.Find(PlayerName))
			{
				OutTeamId = *FoundTeamByName;
				if (bConsume)
				{
					PendingTeamsByName.Remove(PlayerName);
					PendingTeams.Remove(PlayerId);
					if (!NetAddr.IsEmpty()) { PendingTeamsByNetworkAddress.Remove(NetAddr); }
				}
				return true;
			}
		}

		// 3) Attempt via network address
		if (!NetAddr.IsEmpty())
		{
			if (int32* FoundTeamByAddr = PendingTeamsByNetworkAddress.Find(NetAddr))
			{
				OutTeamId = *FoundTeamByAddr;
				if (bConsume)
				{
					PendingTeamsByNetworkAddress.Remove(NetAddr);
					PendingTeams.Remove(PlayerId);
					if (!PlayerName.IsEmpty()) { PendingTeamsByName.Remove(PlayerName); }
				}
				return true;
			}
		}
	}
	return false;
}

void UPlayerTeamSubsystem::SetAISlots(const TArray<int32>& TeamIds)
{
	AISlots = TeamIds;
}

void UPlayerTeamSubsystem::SetAISlot(int32 TeamId, bool bAI)
{
	if (bAI)
	{
		AISlots.Add(TeamId);
	}
	else
	{
		AISlots.RemoveSingle(TeamId);
	}
}

// Without a lobby (dedicated server, tests): AI players per team from the command line / console.
static TAutoConsoleVariable<FString> CVarLobbyAISlots(TEXT("RTS.Lobby.AISlots"), TEXT(""),
	TEXT("AI players when no lobby set any: team ids, comma separated (\"3\" or \"2,3,3\")."));

TArray<int32> UPlayerTeamSubsystem::ConsumeAISlots()
{
	TArray<int32> Out = MoveTemp(AISlots);
	AISlots.Reset();
	if (Out.Num() == 0)
	{
		TArray<FString> Parts;
		CVarLobbyAISlots.GetValueOnGameThread().ParseIntoArray(Parts, TEXT(","));
		for (const FString& Part : Parts)
		{
			if (Part.TrimStartAndEnd().IsNumeric())
			{
				Out.Add(FCString::Atoi(*Part.TrimStartAndEnd()));
			}
		}
	}
	return Out;
}

void UPlayerTeamSubsystem::ClearAll()
{
	AISlots.Empty();
	PendingTeams.Empty();
	PendingTeamsByName.Empty();
	PendingTeamsByNetworkAddress.Empty();
	AlliedTeamsMap.Empty();
}

void UPlayerTeamSubsystem::SetTeamsAllied(int32 TeamA, int32 TeamB, bool bAllied)
{
	if (bAllied)
	{
		AlliedTeamsMap.FindOrAdd(TeamA).AddUnique(TeamB);
		AlliedTeamsMap.FindOrAdd(TeamB).AddUnique(TeamA);
	}
	else
	{
		if (TArray<int32>* AlliesA = AlliedTeamsMap.Find(TeamA)) AlliesA->Remove(TeamB);
		if (TArray<int32>* AlliesB = AlliedTeamsMap.Find(TeamB)) AlliesB->Remove(TeamA);
	}

	UpdateAllUnitsAlliedMask(TeamA);
	UpdateAllUnitsAlliedMask(TeamB);
}

bool UPlayerTeamSubsystem::IsAllied(int32 TeamA, int32 TeamB) const
{
	if (TeamA == TeamB) return true;
	if (const TArray<int32>* Allies = AlliedTeamsMap.Find(TeamA))
	{
		return Allies->Contains(TeamB);
	}
	return false;
}

int64 UPlayerTeamSubsystem::GetAlliedTeamsMask(int32 TeamId) const
{
	int64 Mask = (1LL << TeamId);
	if (const TArray<int32>* Allies = AlliedTeamsMap.Find(TeamId))
	{
		for (int32 AllyId : *Allies)
		{
			if (AllyId >= 0 && AllyId < 64)
			{
				Mask |= (1LL << AllyId);
			}
		}
	}
	return Mask;
}

void UPlayerTeamSubsystem::UpdateAllUnitsAlliedMask(int32 TeamId)
{
	int64 NewMask = GetAlliedTeamsMask(TeamId);

	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		if (It->TeamId == TeamId)
		{
			It->AlliedTeamsMask = NewMask;
		}
	}

	for (TActorIterator<AControllerBase> It(GetWorld()); It; ++It)
	{
		if (It->SelectableTeamId == TeamId)
		{
			It->AlliedTeamsMask = NewMask;
		}
	}
}