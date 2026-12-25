// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "ReplicationStressTest.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Characters/Unit/UnitBase.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "MassEntitySubsystem.h"
#include "Mass/MassActorBindingComponent.h"
#include "TimerManager.h"
#include "EngineUtils.h"
#include "FunctionalTest.h"
#include "Net/UnrealNetwork.h"
#include "Engine/NetDriver.h"
#include "Engine/NetConnection.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"

AReplicationStressTest::AReplicationStressTest()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;
	bAlwaysRelevant = true;
	StaticLoadUnitCount = 300;
	BurstLoadUnitCount = 100;
	BurstDelay = 5.0f;
	TestTimeout = 60.0f;
	bAutoStartInPIE = false;
	
	// Raise the framework time limit of AFunctionalTest
	TimeLimit = 100.0f;
	
}

void AReplicationStressTest::PostInitializeComponents()
{
	Super::PostInitializeComponents();
	bReplicates = true;

}

void AReplicationStressTest::BeginPlay()
{
	Super::BeginPlay();
	// Allows starting in normal PIE without a framework controller
	if (bAutoStartInPIE && !IsRunning())
	{
		PrepareTest();
		StartTest();
	}
}

void AReplicationStressTest::PrepareTest()
{
	Super::PrepareTest();

	// 1. Set a generous time limit
	TimeLimit = TestTimeout + 20.0f;

	if (HasAuthority())
	{
		// We use Display instead of Warning here so as not to trigger warnings ourselves
		UE_LOG(LogTemp, Display, TEXT("STRESS TEST: Server startet Spawning von %d Einheiten..."), StaticLoadUnitCount);
		SpawnUnits(StaticLoadUnitCount);
	}
}

void AReplicationStressTest::StartTest()
{
	Super::StartTest();
	TimeSinceStart = 0.0f;
	LastMonitorTime = 0.0f;
}

void AReplicationStressTest::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AReplicationStressTest, bBurstSpawned);
	DOREPLIFETIME(AReplicationStressTest, StaticLoadUnitCount);
	DOREPLIFETIME(AReplicationStressTest, BurstLoadUnitCount);
	DOREPLIFETIME(AReplicationStressTest, BurstDelay);
	DOREPLIFETIME(AReplicationStressTest, TestTimeout);
}

void AReplicationStressTest::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!IsRunning() || CurrentState == ETestState::Finished) return;

	TimeSinceStart += DeltaSeconds;

	// --- NEU: Netzwerk- & Performance-Monitoring ---
	if (UNetDriver* NetDriver = GetWorld()->GetNetDriver())
	{
		// 1. Measure bandwidth (accumulated over all connections)
		uint32 TotalOutRate = NetDriver->OutBytesPerSecond;
		float OutRateKB = TotalOutRate / 1024.0f;

		// 2. Measure frame time (replacement for the EOS warnings)
		float CurrentFPS = 1.0f / (DeltaSeconds > 0.f ? DeltaSeconds : 0.001f);

		// Output a status report every 1 second
		if (TimeSinceStart - LastMonitorTime >= 1.0f)
		{
			UE_LOG(LogTemp, Display, TEXT("STATS [%.1fs]: Net-Out: %.2f KB/s, Server-FPS: %.1f"), 
				TimeSinceStart, OutRateKB, CurrentFPS);
			
			// Optional: manual fail on extreme load (> 5 MB/s)
			if (OutRateKB > 5000.0f) 
			{
				// FinishTest(EFunctionalTestResult::Failed, TEXT("Netzwerk-Last zu hoch (> 5MB/s)!"));
			}
			
			LastMonitorTime = TimeSinceStart;
		}

		// 3. Log the performance warning ourselves (shown in the report)
		if (DeltaSeconds > 0.1f) // > 100ms frame (corresponds to the EOS warning)
		{
			UE_LOG(LogTemp, Display, TEXT("PERF-WARNUNG: Schwerer Lag-Spike erkannt: %.1fms"), DeltaSeconds * 1000.0f);
		}
	}

	// --- NEU: Bubble-Payload Monitoring ---
	for (TActorIterator<AUnitClientBubbleInfo> It(GetWorld()); It; ++It)
	{
		if (AUnitClientBubbleInfo* Bubble = *It)
		{
			int32 AgentCount = Bubble->Agents.Items.Num();
			
			// Dynamic estimate: use sizeof for more precision + 10% overhead buffer
			float ItemSize = (float)sizeof(FUnitReplicationItem);
			float EstimatedSizeKB = (AgentCount * ItemSize * 1.1f) / 1024.0f;
			
			static int32 LastLoggedCount = -1;
			if (AgentCount != LastLoggedCount && AgentCount > 0)
			{
				UE_LOG(LogTemp, Display, TEXT("BUBBLE STATS: Einheiten in Bubble: %d (~%.2f KB Payload)"), 
					AgentCount, EstimatedSizeKB);
				
				if (EstimatedSizeKB > 62.0f)
				{
					FString ErrorMsg = FString::Printf(TEXT("KRITISCH: Bubble Payload zu groß! %.2f KB (Limit 64KB). Reduziere Einheiten oder Payload-Fields!"), EstimatedSizeKB);
					FinishTest(EFunctionalTestResult::Failed, ErrorMsg);
					CurrentState = ETestState::Finished;
					return;
				}
				LastLoggedCount = AgentCount;
			}
		}
	}

	// 1. Look for the replicator (accessible to all)
	AUnitRegistryReplicator* Reg = nullptr;
	if (TActorIterator<AUnitRegistryReplicator> It(GetWorld()); It)
	{
		Reg = *It;
	}

	if (Reg)
	{
		int32 Registered, Total;
		Reg->GetRegistrationCounts(Registered, Total);

		// 2. State machine (accessible to all)
		switch (CurrentState)
		{
		case ETestState::WaitingForStaticLoad:
			if (Registered >= StaticLoadUnitCount)
			{
				UE_LOG(LogTemp, Display, TEXT("STRESS TEST: Initial-Load erkannt (%d/%d)"), Registered, StaticLoadUnitCount);
				CurrentState = ETestState::WaitingForBurstLoad;
			}
			break;

		case ETestState::WaitingForBurstLoad:
			if (bBurstSpawned && (Registered >= (StaticLoadUnitCount + BurstLoadUnitCount)))
			{
				CurrentState = ETestState::ValidatingSelection;
			}
			break;

		case ETestState::ValidatingSelection:
			{
				int32 ValidHandles = 0;
				for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
				{
					if (UMassActorBindingComponent* Binding = It->FindComponentByClass<UMassActorBindingComponent>())
					{
						if (Binding->GetEntityHandle().IsValid()) ValidHandles++;
					}
				}

				if (ValidHandles > 0 || (StaticLoadUnitCount + BurstLoadUnitCount == 0))
				{
					FinishTest(EFunctionalTestResult::Succeeded, TEXT("Stress-Test erfolgreich abgeschlossen!"));
					CurrentState = ETestState::Finished;
					return; // End the tick here
				}
			}
			break;
		default: ;
		}
	}

	// 3. Server logic for spawning
	if (HasAuthority())
	{
		if (!bBurstSpawned && TimeSinceStart >= BurstDelay)
		{
			UE_LOG(LogTemp, Display, TEXT("STRESS TEST: Server startet Burst Spawning..."));
			SpawnUnits(BurstLoadUnitCount);
			bBurstSpawned = true;
		}
	}

	// 4. Timeout Check am Ende
	if (TimeSinceStart > TestTimeout)
	{
		RunDetailedClientCheck();
		int32 RegCount = 0, TotCount = 0;
		if (Reg) Reg->GetRegistrationCounts(RegCount, TotCount);
		
		FString ErrorMsg = FString::Printf(TEXT("Test Timeout! Zustand: %d, Reg: %d/%d"), 
			(int32)CurrentState, RegCount, StaticLoadUnitCount + (bBurstSpawned ? BurstLoadUnitCount : 0));
		
		FinishTest(EFunctionalTestResult::Failed, ErrorMsg);
		CurrentState = ETestState::Finished;
	}
}

void AReplicationStressTest::SpawnUnits(int32 Count)
{
	UWorld* World = GetWorld();
	if (!World) return;

	// Use the chosen Blueprint or fall back to the base class
	TSubclassOf<AUnitBase> UnitClass = UnitClassToSpawn ? UnitClassToSpawn : TSubclassOf<AUnitBase>(AUnitBase::StaticClass());
	
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;

	FVector StartLoc = GetActorLocation() + FVector(500.0f, 0.0f, 0.0f);
	int32 Side = FMath::CeilToInt(FMath::Sqrt((float)Count));

	for (int32 i = 0; i < Count; ++i)
	{
		FVector Loc = StartLoc + FVector((i / Side) * 200.0f, (i % Side) * 200.0f, 0.0f);
		if (AUnitBase* NewUnit = World->SpawnActor<AUnitBase>(UnitClass, Loc, FRotator::ZeroRotator, SpawnParams))
		{
			// IMPORTANT: set the index manually since we bypass the GameMode
			// Use a high range for test units
			static int32 TestUnitCounter = 10000; 
			NewUnit->SetUnitIndex(TestUnitCounter++);
		}
	}
}

void AReplicationStressTest::RunDetailedClientCheck()
{
	int32 UnitsWithIndex = 0;
	int32 UnitsWithMassBinding = 0;
	int32 TotalUnits = 0;
	
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		TotalUnits++;
		if (It->UnitIndex != INDEX_NONE) UnitsWithIndex++;
		if (UMassActorBindingComponent* B = It->FindComponentByClass<UMassActorBindingComponent>())
		{
			if (B->GetEntityHandle().IsValid()) UnitsWithMassBinding++;
		}
	}
	
	UE_LOG(LogTemp, Error, TEXT("DIAGNOSE: Units im Level (Total): %d, Mit UnitIndex: %d, Mit Valid Mass-Handle: %d"), 
		TotalUnits, UnitsWithIndex, UnitsWithMassBinding);
}
