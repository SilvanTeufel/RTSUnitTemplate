// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Components/StartLoadoutComponent.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "GameModes/ResourceGameMode.h"
#include "Components/StartLoadoutPlayerComponent.h"
#include "Widgets/StartLoadoutWidget.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "PlayerStart/PlayerStartBase.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "AbilitySystemComponent.h"
#include "Abilities/GameplayAbility.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/DataTable.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GAS/AttributeSetBase.h"
#include "HAL/IConsoleManager.h"
#include "NavigationSystem.h"
#include "TimerManager.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/AutoAbility.h"


namespace
{
	// The sets offered last time, per faction. A process-wide memory on purpose: "Restart Level" builds a new world
	// (and a new component), and the player wants different cards than the ones he just had.
	TMap<FName, TArray<FName>> LastOfferedSets;

	int32 CountCards(const FStartLoadoutSetRow& Set)
	{
		auto Has = [](const FStartLoadoutCard& Card) { return Card.UnitClass && Card.Count > 0 ? 1 : 0; };
		int32 Count = Has(Set.Workers) + Has(Set.Army) + Has(Set.Tech) + Has(Set.Production) + Has(Set.Support) + (Set.bResetCooldowns ? 1 : 0)
			+ (Set.AutoAbility.IsSet() ? 2 : 0);
		for (const FStartLoadoutCard& Extra : Set.ExtraArmy)
		{
			Count += Has(Extra);
		}
		return Count;
	}
}

bool FStartLoadoutAutoAbility::IsSet() const
{
	return Ability.Get() != nullptr && UnitTag.IsValid();
}

UStartLoadoutComponent::UStartLoadoutComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
	WidgetClass = UStartLoadoutWidget::StaticClass();
}

void UStartLoadoutComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Ticker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(Ticker);
		Ticker.Reset();
	}
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearAllTimersForObject(this);
	}
	Super::EndPlay(EndPlayReason);
}

void UStartLoadoutComponent::OnControllersGathered()
{
	if (!GetOwner() || !GetOwner()->HasAuthority())
	{
		return;
	}
	// The players' line to the server now - it has replicated to them by the time the selection opens. Also without a
	// start selection: the player colour (saved choice, cheat panel) goes through it.
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (PC && !PC->bIsAi)
		{
			UStartLoadoutPlayerComponent::FindOrAdd(PC);
		}
	}
	if (!bEnabled)
	{
		return;
	}
	bGathered = true;
	if (bBeginPending)
	{
		BeginSelection();
	}
}

void UStartLoadoutComponent::GetSetsForFaction(const UDataTable* Table, FName Faction, TArray<FName>& OutRowNames, TArray<FStartLoadoutSetRow>& OutRows) const
{
	if (!Table || Table->GetRowStruct() != FStartLoadoutSetRow::StaticStruct())
	{
		return;
	}
	for (const TPair<FName, uint8*>& Pair : Table->GetRowMap())
	{
		const FStartLoadoutSetRow* Row = reinterpret_cast<const FStartLoadoutSetRow*>(Pair.Value);
		if (Row && Row->Faction == Faction)
		{
			OutRowNames.Add(Pair.Key);
			FStartLoadoutSetRow& Set = OutRows.Add_GetRef(*Row);
			// Too many cards for the screen: drop the last extra army cards, then the support building. The offer and
			// the spawn both use this copy (FindOfferedRow), so the player gets exactly what the cards show.
			const int32 Before = CountCards(Set);
			while (MaxCardsPerSet > 0 && CountCards(Set) > MaxCardsPerSet)
			{
				if (Set.ExtraArmy.Num() > 0)
				{
					Set.ExtraArmy.Pop();
				}
				else if (Set.Support.UnitClass)
				{
					Set.Support = FStartLoadoutCard();
				}
				else
				{
					break;
				}
			}
			if (CountCards(Set) != Before)
			{
			}
		}
	}
}

const FStartLoadoutFaction* UStartLoadoutComponent::FindFactionForTeam(int32 TeamId) const
{
	for (const FStartLoadoutFaction& Faction : Factions)
	{
		if (Faction.TeamIds.Contains(TeamId))
		{
			return &Faction;
		}
	}
	// No explicit team: the faction whose main base the team already has.
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		if (!IsValid(*It) || It->TeamId != TeamId || !It->IsBase)
		{
			continue;
		}
		for (const FStartLoadoutFaction& Faction : Factions)
		{
			if (Faction.TeamIds.Num() == 0 && Faction.MainBase.UnitClass && It->IsA(Faction.MainBase.UnitClass))
			{
				return &Faction;
			}
		}
	}
	return nullptr;
}

void UStartLoadoutComponent::DrawOffer(FName Faction, TArray<FName>& Names, TArray<FStartLoadoutSetRow>& Rows) const
{
	GetSetsForFaction(Active.Table, Faction, Names, Rows);
	// The autobattler has no use for a cooldown reset - every round brings fresh units.
	if (Active.Kind == ESelectionKind::Autobattler)
	{
		for (int32 i = Rows.Num() - 1; i >= 0; --i)
		{
			if (Rows[i].bResetCooldowns && !Rows[i].Army.UnitClass)
			{
				Rows.RemoveAt(i);
				Names.RemoveAt(i);
			}
		}
	}
	// Every player his own random draw - different army units where the table has enough (table order on screen).
	if (Active.Offered > 0 && Names.Num() > Active.Offered)
	{
		// An own stream, seeded from the clock: the C generator behind FMath::RandRange can be reset by a fixed seed
		// (ARTSGameModeBase::FixedRandomStartValue, rts.ai.seed) - then every restart drew the same sets. With a
		// fixed seed set on purpose the draw stays reproducible.
		const ARTSGameModeBase* GameMode = GetWorld() ? GetWorld()->GetAuthGameMode<ARTSGameModeBase>() : nullptr;
		const bool bFixedSeed = GameMode && GameMode->FixedRandomStartValue != 0;
		const FRandomStream Stream(bFixedSeed ? FMath::Rand() : (int32)(FPlatformTime::Cycles() ^ (uint32)FDateTime::Now().GetTicks() ^ (uint32)FMath::Rand()));

		TArray<int32> Shuffled;
		for (int32 i = 0; i < Names.Num(); ++i)
		{
			Shuffled.Add(i);
		}
		for (int32 i = Shuffled.Num() - 1; i > 0; --i)
		{
			Shuffled.Swap(i, Stream.RandRange(0, i));
		}
		// The sets of the last offer to the back: a restart shows different cards as long as the table has enough.
		if (const TArray<FName>* Last = LastOfferedSets.Find(Faction))
		{
			TArray<int32> Fresh;
			TArray<int32> Seen;
			for (const int32 i : Shuffled)
			{
				(Last->Contains(Names[i]) ? Seen : Fresh).Add(i);
			}
			if (Fresh.Num() >= Active.Offered)
			{
				Shuffled = MoveTemp(Fresh);   // enough new ones: none of the old sets at all
			}
			else
			{
				Shuffled = MoveTemp(Fresh);
				Shuffled.Append(Seen);
			}
		}
		TArray<int32> Order;
		TSet<UClass*> Armies;
		for (int32 Pass = 0; Pass < 2 && Order.Num() < Active.Offered; ++Pass)
		{
			for (const int32 i : Shuffled)
			{
				// Different army units - or, for auto ability cards, different abilities - where the table has enough.
				UClass* Key = Rows[i].AutoAbility.IsSet() ? Rows[i].AutoAbility.Ability.Get() : Rows[i].Army.UnitClass.Get();
				if (Order.Num() < Active.Offered && !Order.Contains(i) && (Pass == 1 || !Armies.Contains(Key)))
				{
					Order.Add(i);
					Armies.Add(Key);
				}
			}
		}
		Order.Sort();
		TArray<FName> DrawnNames;
		TArray<FStartLoadoutSetRow> DrawnRows;
		for (const int32 i : Order)
		{
			DrawnNames.Add(Names[i]);
			DrawnRows.Add(Rows[i]);
		}
		Names = MoveTemp(DrawnNames);
		Rows = MoveTemp(DrawnRows);
	}
	if (Active.Kind == ESelectionKind::Start)
	{
		// Several players of one faction: the union of their offers.
		TArray<FName>& Last = LastOfferedSets.FindOrAdd(Faction);
		if (!LastOfferRenewed.Contains(Faction))
		{
			Last.Reset();
			LastOfferRenewed.Add(Faction);
		}
		for (const FName& Name : Names)
		{
			Last.AddUnique(Name);
		}
	}
	DrawBonuses(Rows);
}
