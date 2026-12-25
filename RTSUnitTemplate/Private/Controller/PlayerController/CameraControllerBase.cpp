// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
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
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for the glide
#include "MassEntityTypes.h"
#include "Mass/UnitMassTag.h"
#include "GAS/GameplayAbilityBase.h"
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for the local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostic
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTIC (17.08.2026): path status at key press


void ACameraControllerBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME_CONDITION(ACameraControllerBase, MatchEndServerTime, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(ACameraControllerBase, MatchEndKills, COND_OwnerOnly);
}

// The self-test is further down with the other diagnostic commands; BeginPlay needs it
// already here though.
#include "CameraControllerConsoleCommands.h"
using CameraControllerConsole::RunAttributeTreeTestOff;
using CameraControllerConsole::TempoTest;


#include "Engine/GameInstance.h"
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "InputKeyEventArgs.h"

bool ACameraControllerBase::InputKey(const FInputKeyEventArgs& Params)
{
	// First the normal input (Enhanced Input, key state for IsInputKeyDown), then the
	// keyboard mapping. The keys of the mapping are no longer in the IMC (see
	// AExtendedCameraBase::ApplyInputMappingContext), so nothing fires twice.
	const bool bResult = Super::InputKey(Params);
	if (Params.Key == EKeys::LeftMouseButton)
	{
		// The press handler runs later in this frame (Enhanced Input), so the flag is ready for it.
		if (Params.Event == IE_DoubleClick)
		{
			bLeftDoubleClickPending = true;
		}
		else if (Params.Event == IE_Pressed)
		{
			bLeftDoubleClickPending = false;
		}
	}
	if (IsLocalController())
	{
		if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn()))
		{
			Camera->HandleBoundKey(Params.Key, Params.Event);
		}
	}
	return bResult;
}

#include "AIController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Actors/AutoCamWaypoint.h"
#include "Actors/AbilityIndicator.h" // LUX-ANPASSUNG (28.08.2026): indicator position as throw target
#include "Engine/GameViewportClient.h" // Include the header for UGameViewportClient
#include "Characters/Unit/LevelUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassEntitySubsystem.h"

// Seconds after game start after which RTS.AttributeTree.Test runs once by itself.
// 0 = off. Meant for measurement runs without interaction: -dpcvars=rts.attributetree.autotest=30
static TAutoConsoleVariable<float> CVarAttributeTreeSelfTest(
	TEXT("rts.attributetree.autotest"),
	0.f,
	TEXT("Sekunden nach Spielstart, nach denen der Attributbaum-Selbsttest einmal laeuft. 0 = aus."),
	ECVF_Default);

// Seconds after game start after which the attribute tree is reset ONCE.
// 0 = off. Counterpart to the self-test above, so the way back can also be proven without
// interaction: -dpcvars=rts.attributetree.autoreset=100
static TAutoConsoleVariable<float> CVarAttributeTreeSelfReset(
	TEXT("rts.attributetree.autoreset"),
	0.f,
	TEXT("Sekunden nach Spielstart, nach denen der Attributbaum des Teams einmal zurueckgesetzt wird. 0 = aus."),
	ECVF_Default);

// The same for the speed test: -dpcvars=rts.speedtest.auto=30
static TAutoConsoleVariable<float> CVarSpeedSelfTest(
	TEXT("rts.speedtest.auto"),
	0.f,
	TEXT("Sekunden nach Spielstart, nach denen RTS.Speed.Test einmal laeuft. 0 = aus."),
	ECVF_Default);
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

ACameraControllerBase::ACameraControllerBase()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	bReplicates = true;
}

void ACameraControllerBase::BeginPlay()
{
	Super::BeginPlay();

	// (The old static ServerTravel guard reset used to live here; the guard is now derived per-world from
	//  World->NextURL / IsInSeamlessTravel in Server_TravelToMap_Implementation, so no manual reset is needed.)

	// Check GameState for any active loading widget (useful if we join late)
	if (IsLocalPlayerController())
	{
		CheckForLoadingWidget();
	}

	HUDBase = Cast<APathProviderHUD>(GetHUD());
	CameraBase = Cast<ACameraBase>(GetPawn());
	SetActorTickEnabled(true);
	
	if(CameraBase) GetViewPortScreenSizes(CameraBase->GetViewPortScreenSizesState);
	
	GetAutoCamWaypoints();

	// Self-test of the attribute tree, if requested via CVar.
	//
	// -ExecCmds runs at map start, when the own team number is still -1 and
	// not a single unit exists - a test from there is guaranteed to measure nothing. So
	// a separate trigger with delay here:
	//     -dpcvars=rts.attributetree.autotest=30
	//
	// Repeating, not once: the Mass sync only runs on the next tick, so the value in the
	// fragment is still the old one immediately after investing. Only the SECOND pass
	// shows whether it really arrived - and that is exactly what matters, because combat computes
	// via the fragment and not via the attribute set.
	if (HasAuthority())
	{
		const float Delay = CVarAttributeTreeSelfTest.GetValueOnGameThread();
		if (Delay > 0.f)
		{
			FTimerHandle SelfTest;
			GetWorldTimerManager().SetTimer(SelfTest, FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				RunAttributeTreeTestOff(GetWorld(), *GLog, TArray<FString>(), this);
			}), Delay, /*bLoop=*/true);
		}

		// Once: resetting cannot sensibly be repeated - after the first time
		// there is nothing left that could be refunded.
		const float ResetDelay = CVarAttributeTreeSelfReset.GetValueOnGameThread();
		if (ResetDelay > 0.f)
		{
			FTimerHandle SelfReset;
			GetWorldTimerManager().SetTimer(SelfReset, FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				const UWorld* WorldPtr = GetWorld();
				const AUpgradeGameState* GameStateRef = WorldPtr ? WorldPtr->GetGameState<AUpgradeGameState>() : nullptr;
				if (!GameStateRef)
				{
					return;
				}

				// Before/after in ONE output - otherwise it cannot be told whether the
				// way back worked or nothing was invested anyway.
				const int32 StockBefore = GameStateRef->GetTeamAttributeTreePoints(SelectableTeamId);
				const int32 SpentBefore = GameStateRef->GetTeamUsedAttributeTreePoints(SelectableTeamId);
				const int32 PreviousNode = GameStateRef->GetTeamAttributeTreeNodes(SelectableTeamId).Num();

				if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn()))
				{
					Camera->Server_ResetTeamAttributeTree();
				}

			}), ResetDelay, /*bLoop=*/false);
		}

		// Once, not repeating: the speed test takes its intervention back by
		// itself, a repeat would only write the same line again.
		const float SpeedDelay = CVarSpeedSelfTest.GetValueOnGameThread();
		if (SpeedDelay > 0.f)
		{
			FTimerHandle SpeedSelfTest;
			GetWorldTimerManager().SetTimer(SpeedSelfTest, FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				TempoTest(TArray<FString>(), GetWorld(), *GLog);
			}), SpeedDelay, /*bLoop=*/false);
		}
	}

	// Talent points on a timer. Only the server distributes; LevelData is replicated, so clients
	// see the new points without further action.
	if (HasAuthority() && TalentPointInterval > 0.f)
	{
		// The FIRST grant comes early, then at the normal interval. A full minute without a
		// single point looks as if the granting were broken.
		GetWorldTimerManager().SetTimer(TalentPointTimerHandle, this,
			&ACameraControllerBase::GrantPeriodicTalentPoints, TalentPointInterval, true,
			FMath::Max(0.1f, TalentPointFirstDelay));
	}
}

void ACameraControllerBase::SetupInputComponent()
{
	Super::SetupInputComponent(); 
}

void ACameraControllerBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	CheckSpeakingUnits();
	RotateCam(DeltaSeconds);
	CameraBaseMachine(DeltaSeconds);
}
