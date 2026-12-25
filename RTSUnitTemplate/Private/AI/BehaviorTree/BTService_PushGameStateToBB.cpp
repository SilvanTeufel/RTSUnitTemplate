// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "AI/BehaviorTree/BTService_PushGameStateToBB.h"
#include "Core/RTSLog.h"

#include "BehaviorTree/BlackboardComponent.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "Kismet/GameplayStatics.h"
#include "AI/RLAgent.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "AI/RL/InferenceComponent.h" // for FGameStateData
#include "AI/BehaviorTree/RTSBTController.h"
#include "HAL/IConsoleManager.h"

// Console variable to force a TeamId at runtime (for debugging / setups without controller possession)
static TAutoConsoleVariable<int32> CVarRTSBTForcedTeamId(
	TEXT("r.RTSBT.ForcedTeamId"),
	-1,
	TEXT("If >= 0, forces the TeamId used by UBTService_PushGameStateToBB. Useful when RLAgent has no controller yet."),
	ECVF_Default);

UBTService_PushGameStateToBB::UBTService_PushGameStateToBB()
{
	NodeName = TEXT("Push GameState To Blackboard");
	bNotifyBecomeRelevant = true;
	bNotifyTick = true;

	// IMPORTANT: ensure a tick happens even if the branch re-activates often
	bCallTickOnSearchStart = true;          // tick once immediately on activation
	bRestartTimerOnEachActivation = false;  // keep the interval timer across activations

	Interval = 0.1f;        // or 0.05f while testing
	RandomDeviation = 0.0f;
}

void UBTService_PushGameStateToBB::OnBecomeRelevant(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory)
{
	Super::OnBecomeRelevant(OwnerComp, NodeMemory);
	// Do an immediate push so we get data even if the branch deactivates quickly
	PushOnce(OwnerComp);
}

void UBTService_PushGameStateToBB::OnCeaseRelevant(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory)
{
	Super::OnCeaseRelevant(OwnerComp, NodeMemory);
}

void UBTService_PushGameStateToBB::TickNode(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory, float DeltaSeconds)
{
	Super::TickNode(OwnerComp, NodeMemory, DeltaSeconds);

	TickCounter++;

	PushOnce(OwnerComp);
}

void UBTService_PushGameStateToBB::PushOnce(UBehaviorTreeComponent& OwnerComp)
{
	UWorld* World = OwnerComp.GetWorld();
	if (!World)
	{
		return;
	}

	UBlackboardComponent* BB = OwnerComp.GetBlackboardComponent();
	if (!BB)
	{
		return;
	}

	// Resolve TeamId in a robust order: Owner Controller -> Forced -> Blackboard -> RLAgent's controller -> World fallback
	int32 TeamId = -1;

	if (AController* OwnerController = Cast<AController>(OwnerComp.GetOwner()))
	{
		if (ARTSBTController* RTSBT = Cast<ARTSBTController>(OwnerController))
		{
			TeamId = RTSBT->OrchestratorTeamId;
		}
		else if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(OwnerController))
		{
			TeamId = ExtPC->SelectableTeamId;
		}
	}

	if (TeamId < 0 && ForcedTeamId >= 0)
	{
		TeamId = ForcedTeamId;
	}
	else if (TeamId < 0 && bAllowConsoleForcedTeamId)
	{
		const int32 CVarTeam = CVarRTSBTForcedTeamId.GetValueOnAnyThread();
		if (CVarTeam >= 0)
		{
			TeamId = CVarTeam;
		}
	}

	if (TeamId < 0 && !TeamIdBBKey.IsNone())
	{
		TeamId = BB->GetValueAsInt(TeamIdBBKey);
		if (TeamId < 0)
		{
		}
	}

	// Find an RLAgent that can provide the aggregated FGameStateData
	ARLAgent* RLAgent = nullptr;
	{
		TArray<AActor*> Found;
		UGameplayStatics::GetAllActorsOfClass(World, ARLAgent::StaticClass(), Found);
		
		for (AActor* Actor : Found)
		{
			if (ARLAgent* Candidate = Cast<ARLAgent>(Actor))
			{
				// If we have a team ID, try to find the agent belonging to that team
				if (TeamId >= 0)
				{
					if (AExtendedControllerBase* CandidatePC = Cast<AExtendedControllerBase>(Candidate->GetController()))
					{
						if (CandidatePC->SelectableTeamId == TeamId)
						{
							RLAgent = Candidate;
							break;
						}
					}
				}
			}
		}

		if (!RLAgent && Found.Num() > 0)
		{
			RLAgent = Cast<ARLAgent>(Found[0]);
		}
	}

	if (!RLAgent)
	{
		return;
	}

	// Optionally expose the agent pawn to the Blackboard so BT tasks can fetch it
	if (!AgentPawnKey.IsNone())
	{
		BB->SetValueAsObject(AgentPawnKey, RLAgent);
	}

	if (TeamId < 0)
	{
		AExtendedControllerBase* PlayerCtrl = RLAgent->GetController() ? Cast<AExtendedControllerBase>(RLAgent->GetController()) : nullptr;
		if (PlayerCtrl)
		{
			TeamId = PlayerCtrl->SelectableTeamId;
		}
	}

	if (TeamId < 0 && bAllowWorldFallbackController)
	{
		TArray<AActor*> AllCtrls;
		UGameplayStatics::GetAllActorsOfClass(World, AExtendedControllerBase::StaticClass(), AllCtrls);
		if (AllCtrls.Num() > 0)
		{
			if (AExtendedControllerBase* AnyCtrl = Cast<AExtendedControllerBase>(AllCtrls[0]))
			{
				TeamId = AnyCtrl->SelectableTeamId;
			}
		}
	}

	if (TeamId < 0)
	{
		return;
	}

	const FGameStateData GS = RLAgent->GatherGameState(TeamId);

	auto SafeSetBBFloat = [&](FName KeyName, float Value)
	{
		if (KeyName.IsNone()) return;
		if (BB->GetKeyID(KeyName) == FBlackboard::InvalidKey)
		{
			return;
		}
		BB->SetValueAsFloat(KeyName, Value);
	};

	auto SafeSetBBInt = [&](FName KeyName, int32 Value)
	{
		if (KeyName.IsNone()) return;
		if (BB->GetKeyID(KeyName) == FBlackboard::InvalidKey)
		{
			return;
		}
		BB->SetValueAsInt(KeyName, Value);
	};

	SafeSetBBInt(MyUnitCountKey, GS.MyUnitCount);
	SafeSetBBInt(EnemyUnitCountKey, GS.EnemyUnitCount);
	SafeSetBBInt(TeamIdBBKey, TeamId);
	SafeSetBBFloat(MyTotalHealthKey, GS.MyTotalHealth);
	SafeSetBBFloat(EnemyTotalHealthKey, GS.EnemyTotalHealth);
	SafeSetBBFloat(PrimaryResourceKey, GS.PrimaryResource);
	SafeSetBBFloat(SecondaryResourceKey, GS.SecondaryResource);
	SafeSetBBFloat(TertiaryResourceKey, GS.TertiaryResource);
	SafeSetBBFloat(RareResourceKey, GS.RareResource);
	SafeSetBBFloat(EpicResourceKey, GS.EpicResource);
	SafeSetBBFloat(LegendaryResourceKey, GS.LegendaryResource);

	SafeSetBBFloat(MaxPrimaryResourceKey, GS.MaxPrimaryResource);
	SafeSetBBFloat(MaxSecondaryResourceKey, GS.MaxSecondaryResource);
	SafeSetBBFloat(MaxTertiaryResourceKey, GS.MaxTertiaryResource);
	SafeSetBBFloat(MaxRareResourceKey, GS.MaxRareResource);
	SafeSetBBFloat(MaxEpicResourceKey, GS.MaxEpicResource);
	SafeSetBBFloat(MaxLegendaryResourceKey, GS.MaxLegendaryResource);
	
	if (!AgentPositionKey.IsNone()) BB->SetValueAsVector(AgentPositionKey, GS.AgentPosition);
	if (!AverageFriendlyPositionKey.IsNone()) BB->SetValueAsVector(AverageFriendlyPositionKey, GS.AverageFriendlyPosition);
	if (!AverageEnemyPositionKey.IsNone()) BB->SetValueAsVector(AverageEnemyPositionKey, GS.AverageEnemyPosition);

	// Per-tag unit counts (friendly/enemy)
	BB->SetValueAsInt(TEXT("Alt1TagFriendlyUnitCount"), GS.Alt1TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt1TagEnemyUnitCount"), GS.Alt1TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Alt2TagFriendlyUnitCount"), GS.Alt2TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt2TagEnemyUnitCount"), GS.Alt2TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Alt3TagFriendlyUnitCount"), GS.Alt3TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt3TagEnemyUnitCount"), GS.Alt3TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Alt4TagFriendlyUnitCount"), GS.Alt4TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt4TagEnemyUnitCount"), GS.Alt4TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Alt5TagFriendlyUnitCount"), GS.Alt5TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt5TagEnemyUnitCount"), GS.Alt5TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Alt6TagFriendlyUnitCount"), GS.Alt6TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Alt6TagEnemyUnitCount"), GS.Alt6TagEnemyUnitCount);

	BB->SetValueAsInt(TEXT("Ctrl1TagFriendlyUnitCount"), GS.Ctrl1TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl1TagEnemyUnitCount"), GS.Ctrl1TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl2TagFriendlyUnitCount"), GS.Ctrl2TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl2TagEnemyUnitCount"), GS.Ctrl2TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl3TagFriendlyUnitCount"), GS.Ctrl3TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl3TagEnemyUnitCount"), GS.Ctrl3TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl4TagFriendlyUnitCount"), GS.Ctrl4TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl4TagEnemyUnitCount"), GS.Ctrl4TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl5TagFriendlyUnitCount"), GS.Ctrl5TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl5TagEnemyUnitCount"), GS.Ctrl5TagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl6TagFriendlyUnitCount"), GS.Ctrl6TagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("Ctrl6TagEnemyUnitCount"), GS.Ctrl6TagEnemyUnitCount);

	BB->SetValueAsInt(TEXT("CtrlQTagFriendlyUnitCount"), GS.CtrlQTagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlQTagEnemyUnitCount"), GS.CtrlQTagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlWTagFriendlyUnitCount"), GS.CtrlWTagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlWTagEnemyUnitCount"), GS.CtrlWTagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlETagFriendlyUnitCount"), GS.CtrlETagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlETagEnemyUnitCount"), GS.CtrlETagEnemyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlRTagFriendlyUnitCount"), GS.CtrlRTagFriendlyUnitCount);
	BB->SetValueAsInt(TEXT("CtrlRTagEnemyUnitCount"), GS.CtrlRTagEnemyUnitCount);

	const double Now = World->GetTimeSeconds();
 if (bDebug && (Now - LastDebugPrintTime >= DebugPrintInterval))
 {
     LastDebugPrintTime = Now;
     UE_LOG(LogRTSAI, Verbose, TEXT("  Tags Friendly -> Alt=[%d,%d,%d,%d,%d,%d] Ctrl=[%d,%d,%d,%d,%d,%d] Keys[QWER]=[%d,%d,%d,%d]"),
         GS.Alt1TagFriendlyUnitCount, GS.Alt2TagFriendlyUnitCount, GS.Alt3TagFriendlyUnitCount, GS.Alt4TagFriendlyUnitCount, GS.Alt5TagFriendlyUnitCount, GS.Alt6TagFriendlyUnitCount,
         GS.Ctrl1TagFriendlyUnitCount, GS.Ctrl2TagFriendlyUnitCount, GS.Ctrl3TagFriendlyUnitCount, GS.Ctrl4TagFriendlyUnitCount, GS.Ctrl5TagFriendlyUnitCount, GS.Ctrl6TagFriendlyUnitCount,
         GS.CtrlQTagFriendlyUnitCount, GS.CtrlWTagFriendlyUnitCount, GS.CtrlETagFriendlyUnitCount, GS.CtrlRTagFriendlyUnitCount);
     UE_LOG(LogRTSAI, Verbose, TEXT("  Tags Enemy    -> Alt=[%d,%d,%d,%d,%d,%d] Ctrl=[%d,%d,%d,%d,%d,%d] Keys[QWER]=[%d,%d,%d,%d]"),
         GS.Alt1TagEnemyUnitCount, GS.Alt2TagEnemyUnitCount, GS.Alt3TagEnemyUnitCount, GS.Alt4TagEnemyUnitCount, GS.Alt5TagEnemyUnitCount, GS.Alt6TagEnemyUnitCount,
         GS.Ctrl1TagEnemyUnitCount, GS.Ctrl2TagEnemyUnitCount, GS.Ctrl3TagEnemyUnitCount, GS.Ctrl4TagEnemyUnitCount, GS.Ctrl5TagEnemyUnitCount, GS.Ctrl6TagEnemyUnitCount,
         GS.CtrlQTagEnemyUnitCount, GS.CtrlWTagEnemyUnitCount, GS.CtrlETagEnemyUnitCount, GS.CtrlRTagEnemyUnitCount);
 }

	// Ping the controller watchdog so it knows the service is alive
	if (AController* OwnerController = Cast<AController>(OwnerComp.GetOwner()))
	{
		if (ARTSBTController* RTS = Cast<ARTSBTController>(OwnerController))
		{
			RTS->NotifyBBServiceTick();
		}
	}
}
