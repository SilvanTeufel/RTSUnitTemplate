// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Camera/ExtendedCameraBase.h"
#include "Core/RTSLog.h"
#include "GameFramework/PlayerController.h"
#include "Framework/Application/SlateApplication.h"
#include "EngineUtils.h"
#include "Actors/WinLoseConfigActor.h"

#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Hud/PathProviderHUD.h"
#include "GameModes/ResourceGameMode.h"
#include "GameStates/ResourceGameState.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/GAS.h"
#include "Widgets/AbilityChooser.h"
#include "Widgets/ResourceWidget.h"
#include "Widgets/TaggedUnitSelector.h"
#include "Widgets/TalentChooser.h"
#include "Widgets/UnitWidgetSelector.h"
#include "Widgets/AttributeTreeWidget.h"
#include "Characters/Unit/LevelUnit.h"
#include "Widgets/SoundControlWidget.h"
#include "Widgets/WinConditionWidget.h"
#include "Widgets/WinLoseWidget.h"
#include "Core/RTSUnitTemplateSettings.h"
#include "Core/WinConditionNarration.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Actors/StoryTriggerActor.h"
#include "Engine/DataTable.h"
#include "Sound/SoundBase.h"
#include "Widgets/StoryWidgetBase.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Blueprint/UserWidget.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "Widgets/ControlWidget.h"
#include "Widgets/KeyLayoutWidgets.h"
#include "EnhancedInputSubsystems.h"
#include "InputMappingContext.h"

AExtendedCameraBase::AExtendedCameraBase(const FObjectInitializer& ObjectInitializer) :Super(ObjectInitializer)
{
	
	// Set this character to call Tick() every frame.  You can turn this off to improve performance if you don't need it.
	PrimaryActorTick.bCanEverTick = true;

	if (RootComponent == nullptr) {
		RootComponent = ObjectInitializer.CreateDefaultSubobject<USceneComponent>(this, TEXT("Root"));
	}
	
	CreateCameraComp();
	
	GetCameraBaseCapsule()->BodyInstance.bLockXRotation = true;
	GetCameraBaseCapsule()->BodyInstance.bLockYRotation = true;
	GetCameraBaseCapsule()->BodyInstance.bLockZRotation = true;
	
	
		UCapsuleComponent* CComponent = GetCapsuleComponent();
		if (CComponent)
		{
			CComponent->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);  // Enable both physics and overlap query
			CComponent->SetCollisionResponseToAllChannels(ECR_Ignore);  // Start by ignoring all channels
			CComponent->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);  // Block other pawns (this can be adjusted based on your requirements)
			CComponent->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Block);  // Important: Block WorldStatic so it can walk on static objects like ground, walls, etc.
			CComponent->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Ignore);  // ECR_Overlap Overlap with dynamic objects (adjust as needed)
		}

	
		UMeshComponent* CMesh = GetMesh();
		if(CMesh)
		{
			CMesh->AttachToComponent(GetCameraBaseCapsule(), FAttachmentTransformRules::KeepRelativeTransform);
			CMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);  // Typically, we use the capsule for physics and mesh for simple queries like overlap
			CMesh->SetCollisionResponseToAllChannels(ECR_Ignore);  // Start by ignoring all channels
			CMesh->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);  // Overlap with other pawns
			CMesh->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Ignore);  // Overlap with dynamic objects
		}
	
	bReplicates = true;
	SetNetUpdateFrequency(1);
	SetMinNetUpdateFrequency(1);
	SetReplicates(true);
	SetReplicatingMovement(false);

	for (int i = 0; i < 6; i++)
	{
		FKeyHoldTimes[i] = 0.f;
		bFKeyTagAssigned[i] = false;
		bFKeyPressed[i] = false;
	}
}

// BeginPlay implementation
void AExtendedCameraBase::BeginPlay()
{
	// Call the base class BeginPlay
	Super::BeginPlay();

	ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	if (MyPC)
	{
		MyPC->OnTeamIdChanged.AddDynamic(this, &AExtendedCameraBase::OnTeamIdChanged_Internal);
		
		// If team ID is already valid, trigger search
		if (MyPC->SelectableTeamId != -1)
		{
			OnTeamIdChanged_Internal(MyPC->SelectableTeamId);
		}
	}

	if (URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this))
	{
		Bindings->OnBindingsChanged.AddUniqueDynamic(this, &AExtendedCameraBase::OnKeyBindingsChanged);
	}
}

void AExtendedCameraBase::OnTeamIdChanged_Internal(int32 NewTeamId)
{
	InitializeWinConditionDisplay();
}

// DIAGNOSTIC (stays until called off): triggers the same display as the GOAL button.
//
// Without this command the button path can only be checked by hand - headless nobody
// clicks. With it you can prove whether the widget appears, and the diagnostic line below says
// what else is wrong.
static FAutoConsoleCommandWithWorld GShowVictoryGoal(
	TEXT("rts.wincondition.show"),
	TEXT("Blendet das Siegziel fuer 12 s ein - derselbe Weg wie der GOAL-Knopf."),
	FConsoleCommandWithWorldDelegate::CreateStatic([](UWorld* World)
	{
		if (!World)
		{
			return;
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			if (AExtendedCameraBase* Camera = PC ? Cast<AExtendedCameraBase>(PC->GetPawn()) : nullptr)
			{
				Camera->ShowWinConditionWidget(12.f);
				return;
			}
		}
	}),
	ECVF_Default);

void AExtendedCameraBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Slate content on the viewport survives the actor - without this the hint would stay after
	// leaving the map.
	if (TabHintSlateWidget.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(TabHintSlateWidget.ToSharedRef());
	}
	TabHintSlateWidget.Reset();

	if (URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this))
	{
		Bindings->OnBindingsChanged.RemoveDynamic(this, &AExtendedCameraBase::OnKeyBindingsChanged);
	}
	CloseKeyLayoutWindows();

	Super::EndPlay(EndPlayReason);
}

// Tick implementation
void AExtendedCameraBase::Tick(float DeltaTime)
{
	// Call the base class Tick
	Super::Tick(DeltaTime);

	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if (CameraControllerBase)
	{
		for (int i = 0; i < 6; i++)
		{
			if (bFKeyPressed[i])
			{
				FKeyHoldTimes[i] += DeltaTime;
				if (FKeyHoldTimes[i] > TagTime && !bFKeyTagAssigned[i])
				{
					FGameplayTag Tag;
					switch(i)
					{
					case 0: Tag = CameraControllerBase->KeyTagF1; break;
					case 1: Tag = CameraControllerBase->KeyTagF2; break;
					case 2: Tag = CameraControllerBase->KeyTagF3; break;
					case 3: Tag = CameraControllerBase->KeyTagF4; break;
					case 4: Tag = CameraControllerBase->KeyTagF5; break;
					case 5: Tag = CameraControllerBase->KeyTagF6; break;
					}

					if (Tag.IsValid())
					{
						CameraControllerBase->Server_AssignTagToSelectedUnits(Tag, CameraControllerBase->SelectedUnits, CameraControllerBase->SelectableTeamId);
					}
					bFKeyTagAssigned[i] = true;
				}
			}
		}

		// The health bars stay visible as long as the key is held - as before, when the
		// V action without trigger fired every frame.
		for (const TPair<FKey, ERTSKeyAction>& Held : HeldLayoutKeys)
		{
			if (Held.Value == ERTSKeyAction::ShowHealthbars)
			{
				CameraControllerBase->ShowFriendlyHealthbars();
				break;
			}
		}
	}
}


bool AExtendedCameraBase::IsOwnedByLocalPlayer()
{
	APlayerController* MyController = Cast<APlayerController>(GetController());
	return MyController && MyController->IsLocalPlayerController();
}

void AExtendedCameraBase::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);

	UEnhancedInputComponentBase* EIC = Cast<UEnhancedInputComponentBase>(PlayerInputComponent);
	if (!EIC)
	{
		return;
	}

	BindCameraInputActions(EIC);
	BindGameplayInputActions(EIC);
}
