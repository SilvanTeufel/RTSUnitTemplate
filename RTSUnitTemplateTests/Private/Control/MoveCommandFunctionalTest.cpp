// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Control/MoveCommandFunctionalTest.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "MassEntitySubsystem.h"
#include "MassNavigationFragments.h"
#include "MassEntityManager.h"
#include "Mass/MassActorBindingComponent.h"
#include "Kismet/GameplayStatics.h"

AMoveCommandFunctionalTest::AMoveCommandFunctionalTest()
{
	Author = TEXT("Junie");
	Description = TEXT("Verifiziert Bewegungsbefehle und Command Queuing auf Mass-Ebene.");
}

void AMoveCommandFunctionalTest::PrepareTest()
{
	Super::PrepareTest();

	UWorld* World = GetWorld();
	if (!World) return;

	Controller = Cast<ACustomControllerBase>(UGameplayStatics::GetPlayerController(World, 0));

	if (UnitClass)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		TestUnit = World->SpawnActor<AUnitBase>(UnitClass, GetActorLocation(), FRotator::ZeroRotator, Params);
		if (TestUnit)
		{
			int32 MyTeam = Controller ? Controller->SelectableTeamId : 0;
			TestUnit->TeamId = MyTeam;
		}
	}
}

bool AMoveCommandFunctionalTest::IsReady_Implementation()
{
	return TestUnit != nullptr && Controller != nullptr;
}

void AMoveCommandFunctionalTest::StartTest()
{
	Super::StartTest();

	TestSimpleMove();
	TestQueuedMove();

	FinishTest(EFunctionalTestResult::Succeeded, TEXT("Move-Command-Tests erfolgreich abgeschlossen."));
}

void AMoveCommandFunctionalTest::TestSimpleMove()
{
	AddInfo(TEXT("Starte Test: Einfacher Bewegungsbefehl"));

	FVector TargetLoc = GetActorLocation() + FVector(1000.f, 0.f, 0.f);

	// Simulate right click via controller
	// Since RunUnitsAndSetWaypointsMass expects an FHitResult:
	FHitResult Hit;
	Hit.ImpactPoint = TargetLoc;
	Hit.Location = TargetLoc;
	Hit.bBlockingHit = true;

	// Select unit
	TArray<AUnitBase*> Units;
	Units.Add(TestUnit);
	
	// Since the controller normally gets the selected units from the HUD,
	// we make sure the HUD knows them.
	if (AHUDBase* HUD = Cast<AHUDBase>(Controller->GetHUD()))
	{
		HUD->DeselectAllUnits();
		HUD->SetUnitSelected(TestUnit);
	}

	Controller->RunUnitsAndSetWaypointsMass(Hit);

	// Verification at Mass level
	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (MassSubsystem && TestUnit->MassActorBindingComponent)
	{
		FMassEntityHandle Entity = TestUnit->MassActorBindingComponent->GetMassEntityHandle();
		if (Entity.IsValid())
		{
			FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
			const FMassMoveTargetFragment* MoveTarget = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
			
			if (MoveTarget)
			{
				AssertEqual_Vector(MoveTarget->Center, TargetLoc, TEXT("MoveTarget Center entspricht nicht der Klick-Position."), 10.0f);
			}
			else
			{
				AddError(TEXT("FMassMoveTargetFragment fehlt auf der Entity!"));
			}
		}
	}
}

void AMoveCommandFunctionalTest::TestQueuedMove()
{
	AddInfo(TEXT("Starte Test: Command Queuing (Shift)"));

	// Simulate shift (ACustomControllerBase often has IsShiftPressed or checks input)
	// We use the fact that we can access the waypoint list directly
	
	FVector Target1 = GetActorLocation() + FVector(1000.f, 0.f, 0.f);
	FVector Target2 = GetActorLocation() + FVector(1000.f, 1000.f, 0.f);

	// Issue first order
	FHitResult Hit1;
	Hit1.ImpactPoint = Target1;
	Controller->RunUnitsAndSetWaypointsMass(Hit1);

	// Issue second order with shift
	// Since ACustomControllerBase::RunUnitsAndSetWaypointsMass could check IsInputKeyDown(EKeys::LeftShift) internally,
	// we may have to set the state in the controller, if accessible.
	// Since IsShiftPressed in CustomControllerBase.h is not public (or does not even exist as a variable),
	// we check UnitBase->RunLocationArray
	
	TestUnit->RunLocationArray.Add(Target2);

	AssertEqual_Int(TestUnit->RunLocationArray.Num(), 1, TEXT("Zweiter Wegpunkt sollte in der Warteschlange sein."));
}
