// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Mass/Replication/ServerReplicationKickProcessor.h"
#include "MassEntityManager.h"
#include "Engine/World.h"
#include "Tests/AutomationCommon.h"
#include "MassEntityTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FServerKickProcessorAuthorityTest, "RTSUnitTemplate.Mass.ServerKickProcessorAuthority", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

/**
 * This test ensures that the ServerReplicationKickProcessor
 * is only executed on the server or in standalone mode.
 */
bool FServerKickProcessorAuthorityTest::RunTest(const FString& Parameters)
{
	// 1. Instantiate the processor
	UServerReplicationKickProcessor* Processor = NewObject<UServerReplicationKickProcessor>();
	if (!Processor)
	{
		AddError(TEXT("Failed to create UServerReplicationKickProcessor"));
		return false;
	}

	// 2. Check the execution flags
	// These flags control whether Mass includes the processor in the pipeline graph at all
	const int32 Flags = (int32)Processor->GetExecutionFlags();
	
	const bool bHasClientFlag = (Flags & (int32)EProcessorExecutionFlags::Client) != 0;
	const bool bHasServerFlag = (Flags & (int32)EProcessorExecutionFlags::Server) != 0;
	const bool bHasStandaloneFlag = (Flags & (int32)EProcessorExecutionFlags::Standalone) != 0;

	TestFalse(TEXT("ServerReplicationKickProcessor darf NICHT das Client-Flag haben"), bHasClientFlag);
	TestTrue(TEXT("ServerReplicationKickProcessor muss das Server-Flag haben"), bHasServerFlag);
	TestTrue(TEXT("ServerReplicationKickProcessor muss das Standalone-Flag haben"), bHasStandaloneFlag);

	// 3. Verify the processing phase
	// It should run in PrePhysics
	TestEqual(TEXT("Processor sollte in PrePhysics laufen"), Processor->GetProcessingPhase(), EMassProcessingPhase::PrePhysics);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
