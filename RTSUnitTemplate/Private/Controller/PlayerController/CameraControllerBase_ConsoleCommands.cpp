// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: talent / attribute-tree / speed test console commands (split from CameraControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"
#include "System/RTSTravelHelpers.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "DrawDebugHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "Characters/Unit/UnitBase.h" // Include UnitBase for the RPC
#include "Widgets/WinLoseWidget.h"
#include "Widgets/LoadingWidget.h"
#include "GameModes/RTSGameModeBase.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "GameStates/ResourceGameState.h"
#include "Blueprint/UserWidget.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "Containers/Ticker.h"
#include "Engine/GameViewportClient.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for coasting to a stop
#include "MassEntityTypes.h"
#include "Mass/UnitMassTag.h"
#include "GAS/GameplayAbilityBase.h"
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for the local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostics
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTICS (17.08.2026): path status at key press
#include "Engine/GameInstance.h"
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "InputKeyEventArgs.h"
#include "AIController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Actors/AutoCamWaypoint.h"
#include "Actors/AbilityIndicator.h" // LUX-ANPASSUNG (28.08.2026): indicator position as throw target
#include "Engine/GameViewportClient.h" // Include the header for UGameViewportClient
#include "Characters/Unit/LevelUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassEntitySubsystem.h"
#include "EngineUtils.h"
#include "AI/RLAgent.h"
#include "HAL/PlatformTime.h"
#include "GameFramework/PlayerState.h"
#include "Components/AudioComponent.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/Engine.h"
#include "Kismet/GameplayStatics.h"
#include "Framework/Application/SlateApplication.h"
#include "CameraControllerConsoleCommands.h"


// ---------------------------------------------------------------------------------------------
// Diagnostics of the talent point grant
//
// `RTS.Talents.Status` answers in one line why no points arrive: does the tick run
// at all, are interval and amount right, does the team number match, and how many points do the
// units currently have. Without this all that is left is guessing - the values live in the controller's Blueprint and
// cannot be seen from outside.
//
// `RTS.Talents.Grant <amount>` grants immediately, to check the UI without waiting a
// minute.
// ---------------------------------------------------------------------------------------------

static ACameraControllerBase* GetCameraController(UWorld* World)
{
	return World ? Cast<ACameraControllerBase>(World->GetFirstPlayerController()) : nullptr;
}

// ---------------------------------------------------------------------------------------------
// RTS.AttributeTree.Test - proves in ONE output that a point really arrives.
//
// The legitimate question behind it: Stamina, AttackPower, Willpower and Haste are on their
// own DEAD values. Nothing in the whole plugin reads them for combat - only Armor and
// MagicResistance are subtracted from damage directly (Projectile.cpp, UnitBase.cpp, Missile.cpp).
// The four only take effect because the same GameplayEffect ALSO raises a real combat value:
// Stamina->MaxHealth/Health, AttackPower->AttackDamage, Haste->RunSpeed,
// Willpower->regeneration or armor. If the effect is missing on the unit, nothing happens.
//
// The command takes the first own unit with an attribute tree, reads ALL real combat values,
// invests a point and reads again. It prints the difference - on the attribute set AND
// on the Mass fragment, because combat runs via the fragment and a value that did not arrive there
// would be ineffective in battle.
// ---------------------------------------------------------------------------------------------
struct FTreeSamples
{
	float Health = 0.f, MaxHealth = 0.f, AttackDamage = 0.f, RunSpeed = 0.f;
	float Armor = 0.f, MagicResistance = 0.f, HealthRegen = 0.f, ShieldRegen = 0.f;
	float FragMaxHealth = -1.f, FragAttackDamage = -1.f;
	float FragRunSpeed = -1.f, FragArmor = -1.f, FragMagicResistance = -1.f;
};

static FTreeSamples ReadSamples(ALevelUnit* Unit)
{
	FTreeSamples M;
	if (!Unit || !Unit->Attributes)
	{
		return M;
	}
	M.Health          = Unit->Attributes->GetHealth();
	M.MaxHealth       = Unit->Attributes->GetMaxHealth();
	M.AttackDamage    = Unit->Attributes->GetAttackDamage();
	M.RunSpeed        = Unit->Attributes->GetRunSpeed();
	M.Armor           = Unit->Attributes->GetArmor();
	M.MagicResistance = Unit->Attributes->GetMagicResistance();
	M.HealthRegen     = Unit->Attributes->GetHealthRegeneration();
	M.ShieldRegen     = Unit->Attributes->GetShieldRegeneration();

	// And the same from the Mass fragment. The sync runs via
	// UUnitActorToFragmentSyncProcessor::SyncCombatStats and needs at least one tick.
	AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit);
	UWorld* WorldPtr = Unit->GetWorld();
	if (MassUnit && WorldPtr && MassUnit->MassActorBindingComponent)
	{
		if (UMassEntitySubsystem* Sub = WorldPtr->GetSubsystem<UMassEntitySubsystem>())
		{
			FMassEntityManager& EM = Sub->GetMutableEntityManager();
			const FMassEntityHandle H = MassUnit->MassActorBindingComponent->GetEntityHandle();
			if (H.IsSet() && EM.IsEntityValid(H))
			{
				if (const FMassCombatStatsFragment* S = EM.GetFragmentDataPtr<FMassCombatStatsFragment>(H))
				{
					M.FragMaxHealth       = S->MaxHealth;
					M.FragAttackDamage    = S->AttackDamage;
					M.FragRunSpeed        = S->RunSpeed;
					M.FragArmor           = S->Armor;
					M.FragMagicResistance = S->MagicResistance;
				}
			}
		}
	}
	return M;
}
namespace CameraControllerConsole
{

void RunAttributeTreeTestOff(UWorld* World, FOutputDevice& Ar, const TArray<FString>& Args,
                                      ACameraControllerBase* InPC)
{
	// Use the OWN controller if one is passed in.
	//
	// GetCameraController always returns the same one - on a map with several controllers
	// (AI vs AI plus spectator) that is the one with team number 0, and it owns no unit.
	// The self-test therefore reported "no own unit found" 20 times in a row,
	// although team 1 and team 2 each had 13 units with a tree.
	ACameraControllerBase* PC = InPC ? InPC : GetCameraController(World);
	if (!PC)
	{
		Ar.Log(TEXT("[Attributbaum] Kein ACameraControllerBase."));
		return;
	}
	if (!PC->HasAuthority())
	{
		Ar.Log(TEXT("[Attributbaum] Nur der Server kann investieren - auf dem Client waere das Ergebnis geraten."));
		return;
	}

	ALevelUnit* GoalLocation = nullptr;
	for (TActorIterator<ALevelUnit> It(World); It; ++It)
	{
		ALevelUnit* U = *It;
		if (!IsValid(U) || U->TeamId != PC->SelectableTeamId || !U->AttributeTreeDataTable)
		{
			continue;
		}
		if (Args.Num() > 0 && !U->GetName().Contains(Args[0]))
		{
			continue;
		}
		GoalLocation = U;
		break;
	}

	if (!GoalLocation)
	{
		Ar.Logf(TEXT("[Attributbaum] Keine eigene Einheit mit Attributbaum gefunden (Team %d)."),
			PC->SelectableTeamId);
		return;
	}

	// Which nodes does this unit see at all? The table's tag filter decides that.
	TArray<FName> Visible;
	for (const FName& RowName : GoalLocation->AttributeTreeDataTable->GetRowNames())
	{
		const FAttributeTreeNodeRow* Row =
			GoalLocation->AttributeTreeDataTable->FindRow<FAttributeTreeNodeRow>(RowName, TEXT("Test"), false);
		if (Row && GoalLocation->DoesAttributeTreeNodeMatchUnit(*Row))
		{
			Visible.Add(RowName);
		}
	}

	FString Levels;
	for (const FGameplayTag& T : GoalLocation->UnitTags)
	{
		const FString Name = T.ToString();
		if (Name.StartsWith(TEXT("Units.Tier.")))
		{
			Levels += Levels.IsEmpty() ? Name : (TEXT(";") + Name);
		}
	}

	// "fits the unit", NOT "visible": since 11.09.2026 the widget shows ALL nodes of the
	// table - five branches T0 to T4. This number only says how many of them affect THIS unit.
	Ar.Logf(TEXT("[Attributbaum] Einheit '%s' (Team %d), Stufe %s, Tabelle '%s': %d von %d Knoten passen zu ihr (gezeichnet werden alle)."),
		*GoalLocation->GetName(), GoalLocation->TeamId, Levels.IsEmpty() ? TEXT("KEINE") : *Levels,
		*GoalLocation->AttributeTreeDataTable->GetName(), Visible.Num(),
		GoalLocation->AttributeTreeDataTable->GetRowNames().Num());

	if (Visible.Num() == 0)
	{
		Ar.Log(TEXT("[Attributbaum] URSACHE: kein Knoten passt zum Tag der Einheit - sie kann nichts aufwerten."));
		return;
	}

	// Ensure points and find an investable node.
	//
	// Since 20.09.2026 the stock belongs to the TEAM - so the test puts it there and
	// no longer on the unit. 'Ziel' now only serves as measurement object for the attribute values.
	AUpgradeGameState* GameStateRef = World->GetGameState<AUpgradeGameState>();
	if (!GameStateRef)
	{
		Ar.Log(TEXT("[Attributbaum] Kein AUpgradeGameState - ohne ihn gibt es keinen Teamtopf."));
		return;
	}
	const int32 TestTeamId = PC->SelectableTeamId;
	GameStateRef->GrantTeamAttributeTreePoints(TestTeamId, 10);

	FName Node = NAME_None;
	if (Args.Num() > 1)
	{
		Node = FName(*Args[1]);
	}
	else
	{
		for (const FName& N : Visible)
		{
			// Check unlock and cap on the TEAM, not on the unit - the unit no
			// longer has a stock of its own.
			const FAttributeTreeNodeRow* CandidateEntry =
				GoalLocation->AttributeTreeDataTable->FindRow<FAttributeTreeNodeRow>(N, TEXT("Test"), false);
			if (!CandidateEntry || !GameStateRef->IsTeamAttributeTreeNodeUnlocked(TestTeamId, N))
			{
				continue;
			}
			if (GameStateRef->GetTeamAttributeTreeNodePoints(TestTeamId, N) >= FMath::Max(1, CandidateEntry->MaxPoints))
			{
				continue;
			}
			Node = N;
			break;
		}
	}

	if (Node.IsNone())
	{
		Ar.Log(TEXT("[Attributbaum] Kein investierbarer Knoten - alles voll oder gesperrt."));
		return;
	}

	const FAttributeTreeNodeRow* Row =
		GoalLocation->AttributeTreeDataTable->FindRow<FAttributeTreeNodeRow>(Node, TEXT("Test"), false);
	const FTreeSamples PreviousValue = ReadSamples(GoalLocation);

	// Via the same path as the button in the widget: book on the team, apply to ALL matching
	// units. A separate test path would check something other than what the player does.
	const int32 StockBefore = GameStateRef->GetTeamAttributeTreePoints(TestTeamId);
	if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(PC->GetPawn()))
	{
		Camera->Server_InvestTeamAttributeTreeNode(Node);
	}
	else
	{
		Ar.Log(TEXT("[Attributbaum] Kein AExtendedCameraBase als Pawn - der Investitionsweg des Widgets ist nicht erreichbar."));
		return;
	}
	const FTreeSamples After = ReadSamples(GoalLocation);
	const int32 StockAfter = GameStateRef->GetTeamAttributeTreePoints(TestTeamId);

	Ar.Logf(TEXT("[Attributbaum] Knoten '%s' (Attribut %s): investiert %s, Teamtopf %d -> %d frei / %d vergeben."),
		*Node.ToString(),
		Row ? *StaticEnum<EAttributeTreeStat>()->GetNameStringByValue((int64)Row->Attribute) : TEXT("?"),
		(StockAfter < StockBefore) ? TEXT("JA") : TEXT("NEIN"),
		StockBefore, StockAfter,
		GameStateRef->GetTeamUsedAttributeTreePoints(TestTeamId));

	auto TableRow = [&Ar](const TCHAR* Name, float A, float B)
	{
		if (!FMath::IsNearlyEqual(A, B))
		{
			Ar.Logf(TEXT("[Attributbaum]   %s %.2f -> %.2f   (%+.2f)"), Name, A, B, B - A);
		}
	};

	Ar.Log(TEXT("[Attributbaum] Aenderungen am Attributsatz (nur was sich bewegt hat):"));
	TableRow(TEXT("Health"),          PreviousValue.Health,          After.Health);
	TableRow(TEXT("MaxHealth"),       PreviousValue.MaxHealth,       After.MaxHealth);
	TableRow(TEXT("AttackDamage"),    PreviousValue.AttackDamage,    After.AttackDamage);
	TableRow(TEXT("RunSpeed"),        PreviousValue.RunSpeed,        After.RunSpeed);
	TableRow(TEXT("Armor"),           PreviousValue.Armor,           After.Armor);
	TableRow(TEXT("MagicResistance"), PreviousValue.MagicResistance, After.MagicResistance);
	TableRow(TEXT("HealthRegen"),     PreviousValue.HealthRegen,     After.HealthRegen);
	TableRow(TEXT("ShieldRegen"),     PreviousValue.ShieldRegen,     After.ShieldRegen);

	if (After.FragMaxHealth < 0.f)
	{
		Ar.Log(TEXT("[Attributbaum] Kein Mass-Fragment (Einheit ist kein AMassUnitBase oder noch nicht verknuepft)."));
	}
	else
	{
		// The fragment is only updated on the next sync. The value right after investing
		// is therefore still the old one - that is not an error. A second call shows it.
		Ar.Logf(TEXT("[Attributbaum] Mass-Fragment JETZT: MaxHealth %.2f, AttackDamage %.2f, RunSpeed %.2f, Armor %.2f, MagicResistance %.2f"),
			After.FragMaxHealth, After.FragAttackDamage, After.FragRunSpeed,
			After.FragArmor, After.FragMagicResistance);
		Ar.Log(TEXT("[Attributbaum] Das Fragment zieht UUnitActorToFragmentSyncProcessor je Tick nach - Befehl nach einer Sekunde erneut aufrufen, dann steht der neue Wert drin."));
	}
}

// RTS.Speed.Test - proves whether a player order uses the CURRENT RunSpeed.
//
// Background: there are two movement paths. The Mass processors read
// FMassCombatStatsFragment::RunSpeed (fed from Attributes->GetRunSpeed()), the
// player orders read Attributes->GetBaseRunSpeed() until 11.09.2026. A Haste point from
// the attribute tree gives RunSpeed +10 (verified on GE_HasteInvestmentEffect) - so it sped
// up AI movement, but every click of the player reset the unit to the speed
// at spawn time.
//
// The command issues the same move order TWICE via exactly the path the
// right click takes (Batch_CorrectSetUnitMoveTargets), and raises RunSpeed by 10 in between
// - i.e. by exactly one Haste point. If DesiredSpeed rises with it, the point works.
void TempoTest(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
{
	if (!World)
	{
		Ar.Log(TEXT("[Tempo] Keine Welt - der Befehl braucht ein laufendes Spiel."));
		return;
	}

	ACustomControllerBase* Controller = Cast<ACustomControllerBase>(World->GetFirstPlayerController());
	if (!Controller)
	{
		Ar.Log(TEXT("[Tempo] Kein ACustomControllerBase - ohne ihn gibt es keinen Spielerbefehl zu messen."));
		return;
	}

	const FString Filter = Args.Num() > 0 ? Args[0] : FString();

	// Iterate over AUnitBase, not AMassUnitBase: CanMove only sits in AUnitBase
	// (chain AUnitBase -> AWorkingUnitBase -> ATransportUnit -> APerformanceUnit -> AMassUnitBase),
	// and Batch_CorrectSetUnitMoveTargets takes TArray<AUnitBase*> anyway.
	AUnitBase* GoalLocation = nullptr;
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* U = *It;
		if (!IsValid(U) || !U->Attributes || !U->CanMove || !U->bIsMassUnit)
		{
			continue;
		}
		if (!Filter.IsEmpty() && !U->GetName().Contains(Filter))
		{
			continue;
		}
		GoalLocation = U;
		break;
	}

	if (!GoalLocation)
	{
		Ar.Logf(TEXT("[Tempo] Keine bewegliche Mass-Einheit gefunden%s."),
			Filter.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (Filter '%s')"), *Filter));
		return;
	}

	UMassEntitySubsystem* MassSys = World->GetSubsystem<UMassEntitySubsystem>();
	FMassEntityHandle Handle = GoalLocation->MassActorBindingComponent
		? GoalLocation->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
	if (!MassSys || !Handle.IsSet() || !MassSys->GetMutableEntityManager().IsEntityValid(Handle))
	{
		Ar.Logf(TEXT("[Tempo] '%s' hat keine gueltige Mass-Entitaet - nichts zu messen."), *GoalLocation->GetName());
		return;
	}
	FMassEntityManager& EM = MassSys->GetMutableEntityManager();
	FMassMoveTargetFragment* MoveTarget = EM.GetFragmentDataPtr<FMassMoveTargetFragment>(Handle);
	if (!MoveTarget)
	{
		Ar.Logf(TEXT("[Tempo] '%s' hat kein FMassMoveTargetFragment."), *GoalLocation->GetName());
		return;
	}

	const float RunBefore  = GoalLocation->Attributes->GetRunSpeed();
	const float BaseBefore = GoalLocation->Attributes->GetBaseRunSpeed();

	// Exactly the right click path: RunUnitsAndSetWaypointsMass fills BatchSpeeds from
	// Attributes->GetRunSpeed() and passes them on to Batch_CorrectSetUnitMoveTargets.
	auto GiveCommand = [&](float Speed)
	{
		TArray<AUnitBase*> UnitList;   UnitList.Add(GoalLocation);
		TArray<FVector>    Locations;        Locations.Add(GoalLocation->GetMassActorLocation() + FVector(1000.f, 0.f, 0.f));
		TArray<float>      Tempi;       Tempi.Add(Speed);
		TArray<float>      Radii;      Radii.Add(50.f);
		Controller->Batch_CorrectSetUnitMoveTargets(World, UnitList, Locations, Tempi, Radii, false, true, true);
	};

	GiveCommand(GoalLocation->Attributes->GetRunSpeed());
	const float SpeedBefore = MoveTarget->DesiredSpeed.Get();

	// Raise by exactly one Haste point (GE_HasteInvestmentEffect: Haste +1, RunSpeed +10).
	GoalLocation->Attributes->SetAttributeRunSpeed(RunBefore + 10.f);
	const float RunAfter = GoalLocation->Attributes->GetRunSpeed();

	GiveCommand(GoalLocation->Attributes->GetRunSpeed());
	const float SpeedAfter = MoveTarget->DesiredSpeed.Get();

	Ar.Logf(TEXT("[Tempo] Einheit '%s'"), *GoalLocation->GetName());
	Ar.Logf(TEXT("[Tempo] Attribut RunSpeed %.2f -> %.2f (+10, ein Haste-Punkt), BaseRunSpeed unveraendert %.2f"),
		RunBefore, RunAfter, BaseBefore);
	Ar.Logf(TEXT("[Tempo] MoveTarget.DesiredSpeed nach dem Spielerbefehl: %.2f -> %.2f (Differenz %.2f)"),
		SpeedBefore, SpeedAfter, SpeedAfter - SpeedBefore);

	if (FMath::IsNearlyEqual(SpeedAfter - SpeedBefore, RunAfter - RunBefore, 0.01f))
	{
		Ar.Log(TEXT("[Tempo] ERGEBNIS: der Spielerbefehl uebernimmt den Punkt vollstaendig."));
	}
	else if (FMath::IsNearlyEqual(SpeedBefore, SpeedAfter, 0.01f))
	{
		Ar.Logf(TEXT("[Tempo] ERGEBNIS: der Punkt kommt NICHT an - der Befehl haengt weiter am Ausgangswert (%.2f)."), BaseBefore);
	}
	else
	{
		Ar.Log(TEXT("[Tempo] ERGEBNIS: teilweise - irgendetwas skaliert den Wert zwischen Attribut und Fragment."));
	}

	// Undo the measurement intervention: the command should not change the savegame.
	GoalLocation->Attributes->SetAttributeRunSpeed(RunBefore);
	Ar.Logf(TEXT("[Tempo] RunSpeed wieder auf %.2f zurueckgesetzt."), GoalLocation->Attributes->GetRunSpeed());
}
}
using CameraControllerConsole::RunAttributeTreeTestOff;
using CameraControllerConsole::TempoTest;



static void TalentsStatus(const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Ar)
{
	ACameraControllerBase* PC = GetCameraController(World);
	if (!PC)
	{
		Ar.Log(TEXT("[Talente] Kein ACameraControllerBase - falsche Karte oder kein Spieler."));
		return;
	}

	const bool bTimer = World->GetTimerManager().IsTimerActive(PC->TalentPointTimerHandle);

	Ar.Logf(TEXT("[Talente] Autoritaet %s | Intervall %.1f s | je Intervall %d | Timer %s | naechste Vergabe in %.1f s | eigenes Team %d"),
		PC->HasAuthority() ? TEXT("ja") : TEXT("NEIN (nur der Server vergibt)"),
		PC->TalentPointInterval, PC->TalentPointsPerInterval,
		bTimer ? TEXT("laeuft") : TEXT("LAEUFT NICHT"),
		bTimer ? World->GetTimerManager().GetTimerRemaining(PC->TalentPointTimerHandle) : -1.f,
		PC->SelectableTeamId);

	if (PC->TalentPointInterval <= 0.f || PC->TalentPointsPerInterval <= 0)
	{
		Ar.Log(TEXT("[Talente] URSACHE: Intervall oder Menge steht auf 0 - dann wird der Takt gar nicht erst gestartet. Beides steht im Blueprint des Controllers."));
	}

	int32 Own = 0;
	int32 Others = 0;
	int32 SumPoints = 0;
	int32 SumTreePoints = 0;  // filled from the team pool, no longer summed up
	for (TActorIterator<ALevelUnit> It(World); It; ++It)
	{
		ALevelUnit* Unit = *It;
		if (!IsValid(Unit))
		{
			continue;
		}

		if (Unit->TeamId == PC->SelectableTeamId)
		{
			++Own;
			SumPoints += Unit->LevelData.TalentPoints;
		}
		else
		{
			++Others;
		}
	}

	// Report the two stocks SEPARATELY - they have been diverging since 10.09.2026, and
	// a single number would leave open which of the two is meant. Since
	// 20.09.2026 the attribute tree is ONE value per team and no longer a sum over units.
	if (const AUpgradeGameState* GameStateRef = World->GetGameState<AUpgradeGameState>())
	{
		SumTreePoints = GameStateRef->GetTeamAttributeTreePoints(PC->SelectableTeamId);
	}
	Ar.Logf(TEXT("[Talente] Einheiten: %d eigene (zusammen %d freie Talentpunkte), Teamtopf des Attributbaums: %d frei. %d fremde Einheiten."),
		Own, SumPoints, SumTreePoints, Others);

	if (Own == 0)
	{
		Ar.Log(TEXT("[Talente] URSACHE: keine einzige Einheit traegt die eigene Teamnummer - die Vergabe laeuft ins Leere."));
	}

	// And now the decisive question: is a unit ATTACHED to the widget at all, and is it one
	// of those with points? Exactly here was the gap - the server granted (the message came),
	// the widget still showed nothing.
	const AExtendedCameraBase* CameraPawn = Cast<AExtendedCameraBase>(PC->GetPawn());
	if (!CameraPawn)
	{
		Ar.Log(TEXT("[Talente] Kein AExtendedCameraBase als Pawn - die Widgets haengen dort."));
		return;
	}

	auto ShowTarget = [&Ar](const TCHAR* Name, ALevelUnit* GoalLocation)
	{
		if (!GoalLocation)
		{
			Ar.Logf(TEXT("[Talente] %s: KEINE Zieleinheit gesetzt - deshalb steht dort nichts und laesst sich nichts vergeben."), Name);
			return;
		}

		// The attribute tree is no longer listed here: its stock belongs to the team, not the
		// target unit. It is printed once per team further down.
		Ar.Logf(TEXT("[Talente] %s: Ziel '%s' (Team %d) - Talent: %d frei / %d verbraucht."),
			Name, *GoalLocation->GetName(), GoalLocation->TeamId,
			GoalLocation->LevelData.TalentPoints, GoalLocation->LevelData.UsedTalentPoints);
	};

	ShowTarget(TEXT("TalentChooser"),
		CameraPawn->TalentChooserWidget ? CameraPawn->TalentChooserWidget->GetOwnerActor() : nullptr);

	if (!CameraPawn->TalentChooserWidget)
	{
		Ar.Log(TEXT("[Talente] TalentChooser: das Widget selbst ist nicht gesetzt (im MainHUD-BP zuweisen)."));
	}

	ShowTarget(TEXT("AttributeTree"),
		CameraPawn->AttributeTreeWidget ? CameraPawn->AttributeTreeWidget->GetTargetUnit() : nullptr);

	if (!CameraPawn->AttributeTreeWidget)
	{
		Ar.Log(TEXT("[Talente] AttributeTree: das Widget selbst ist nicht gesetzt (SetAttributeTreeWidget im MainHUD-BP)."));
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GTalentsStatusCmd(
	TEXT("RTS.Talents.Status"),
	TEXT("Warum kommen keine Talentpunkte an - Takt, Menge, Teamnummer und Bestand."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&TalentsStatus));

static void GiveTalents(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
{
	ACameraControllerBase* PC = GetCameraController(World);
	if (!PC || !PC->HasAuthority())
	{
		Ar.Log(TEXT("[Talente] Nur der Server kann Punkte vergeben."));
		return;
	}

	const int32 ItemAmount = Args.Num() > 0 ? FMath::Max(1, FCString::Atoi(*Args[0])) : 10;

	int32 Recipient = 0;
	for (TActorIterator<ALevelUnit> It(World); It; ++It)
	{
		ALevelUnit* Unit = *It;
		if (IsValid(Unit) && Unit->TeamId == PC->SelectableTeamId)
		{
			Unit->LevelData.TalentPoints += ItemAmount;
			++Recipient;
		}
	}

	// The attribute tree gets its points on the team, not per unit.
	if (AUpgradeGameState* GameStateRef = World->GetGameState<AUpgradeGameState>())
	{
		GameStateRef->GrantTeamAttributeTreePoints(PC->SelectableTeamId, ItemAmount);
	}

	Ar.Logf(TEXT("[Talente] %d Talentpunkte an %d eigene Einheiten und %d Punkte an den Attributbaum von Team %d."),
		ItemAmount, Recipient, ItemAmount, PC->SelectableTeamId);

	// Like the real grant: with RTS.Talents.PauseOnPoint the game pauses and the tree opens.
	PC->MaybeStartTalentPause();
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GGiveTalentsCmd(
	TEXT("RTS.Talents.Grant"),
	TEXT("RTS.Talents.Grant <Anzahl> - vergibt sofort Talentpunkte an alle eigenen Einheiten."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&GiveTalents));

static void AttributeTreeTest(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
{
	RunAttributeTreeTestOff(World, Ar, Args);
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GTempoTestCmd(
	TEXT("RTS.Speed.Test"),
	TEXT("RTS.Speed.Test [Namensteil] - prueft, ob ein Spielerbefehl den aktuellen RunSpeed benutzt (Haste-Punkt)."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&TempoTest));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GAttributeTreeTestCmd(
	TEXT("RTS.AttributeTree.Test"),
	TEXT("RTS.AttributeTree.Test [Namensteil] [KnotenId] - investiert einen Punkt und zeigt, welche Kampfwerte sich dadurch bewegen."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&AttributeTreeTest));
