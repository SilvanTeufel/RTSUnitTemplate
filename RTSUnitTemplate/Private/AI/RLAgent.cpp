// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "AI/RLAgent.h"
#include "Core/RTSLog.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GameModes/UpgradeGameMode.h"
#include "Kismet/GameplayStatics.h"
#include "Landscape.h"
#include "AIController.h"
#include "BehaviorTree/BlackboardComponent.h"
#include "Components/BoxComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Kismet/KismetSystemLibrary.h"
#include "EngineUtils.h"
#include "Actors/WorkArea.h"   // Build queue in the state vector
#include "Components/SceneComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "GameplayTagContainer.h"
#include "HAL/IConsoleManager.h"

// Group selection (actions 0-9) and ability press (10-15) are separate in the action space. Between
// the two there are on average several other moves - 27 % of them camera moves - and the selection
// does not survive that. The rule-based AI does not have the problem because BuildCompositeActionJSON packs
// selection and press into ONE decision; behaviour cloning therefore cannot learn this coupling at all.
// 1 = with an empty selection the press restores the last successful group.
static int32 GRLAbilityReselect = 0;
static FAutoConsoleVariableRef CVarRLAbilityReselect(
    TEXT("rts.rl.ability.reselect"),
    GRLAbilityReselect,
    TEXT("1 = ein Faehigkeitsdruck des Netzes stellt bei leerer Auswahl die zuletzt gewaehlte Gruppe wieder her (nur KI-Pfad)."),
    ECVF_Default);

ARLAgent::ARLAgent(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    // Enable ticking for continuous RL decision processing.
    PrimaryActorTick.bCanEverTick = true;
    InferenceComponent = CreateDefaultSubobject<UInferenceComponent>(TEXT("InferenceComponent"));
}

void ARLAgent::BeginPlay()
{
    Super::BeginPlay();
    CameraBoundsReference = GetActorLocation();
    if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[RLAgent] BeginPlay on %s Controller=%s HasAuthority=%s"), *GetNameSafe(this), *GetNameSafe(GetController()), HasAuthority() ? TEXT("true") : TEXT("false"));
}


void ARLAgent::AgentInitialization()
{
    FString MemoryName;
 
    if (AExtendedControllerBase* ExtendedController = Cast<AExtendedControllerBase>(GetController()))
    {
        
        ExtendedController->SetViewTargetWithBlend(this, 0.5f);
        
        if (AExtendedControllerBase* ControllerBase = Cast<AExtendedControllerBase>(ExtendedController))
        {
            // Retrieve the Team ID from ControllerBase
            int32 TeamId = ControllerBase->SelectableTeamId;
        
            // Create the memory name using FString::Printf
            MemoryName = FString::Printf(TEXT("UnrealRLSharedMemory_TeamId_%d"), TeamId);

            // Create SharedMemoryManager only if explicitly enabled
            if (bEnableSharedMemoryIO)
            {
                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Creating SharedMemoryManager (bEnableSharedMemoryIO=true)."));
                SharedMemoryManager = new FSharedMemoryManager(*MemoryName, sizeof(SharedData));
            }
            else
            {
                SharedMemoryManager = nullptr;
                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] SharedMemory disabled (bEnableSharedMemoryIO=false), skipping creation."));
            }
        }

        // --- Initialize Behavior Tree brain components if enabled ---
        if (InferenceComponent)
        {
            AController* C = GetController();
            if (AAIController* AI = Cast<AAIController>(C))
            {
                InferenceComponent->InitializeBehaviorTree(AI);
            }
            else
            {
            }
        }
    }
    
    SIZE_T MemorySizeNeeded = sizeof(SharedData);
    
    if (GetWorld() && GetWorld()->IsNetMode(ENetMode::NM_Client))
    {
        if (SharedMemoryManager)
        {
            if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] SharedMemoryManager created successfully with name: %s and size: %lld."), *MemoryName, MemorySizeNeeded);
        }
        else
        {
            if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("[ARLAgent] Failed to create SharedMemoryManager."));
        }
    }

    FInputActionValue InputActionValue;
    InputActionValue = FInputActionValue(1.0f);
    Input_Tab_Released(InputActionValue, 0);
    // Set up a timer to update the game state only when SharedMemory IO is enabled (RL mode)
    if (bEnableSharedMemoryIO)
    {
        GetWorldTimerManager().SetTimer(RLUpdateTimerHandle, this, &ARLAgent::UpdateGameState, 0.1f, true);
    }

    // In BT mode (or whenever SharedMemory IO is disabled), expect a BT Service to feed the Blackboard.
    if (!bEnableSharedMemoryIO)
    {
    }
}

FString ARLAgent::CreateGameStateJSON(const FGameStateData& GameState)
{
    return FString::Printf(TEXT("{\"MyUnits\": %d, \"EnemyUnits\": %d, \"MyHealth\": %.2f, \"EnemyHealth\": %.2f, \"MyAttack\": %.2f, \"EnemyAttack\": %.2f, \"AgentPosition\": [%.2f, %.2f, %.2f], \"AvgFriendlyPos\": [%.2f, %.2f, %.2f], \"AvgEnemyPos\": [%.2f, %.2f, %.2f], \"PrimaryResource\": %.2f, \"SecondaryResource\": %.2f, \"TertiaryResource\": %.2f, \"RareResource\": %.2f, \"EpicResource\": %.2f, \"LegendaryResource\": %.2f}"),
        GameState.MyUnitCount,
        GameState.EnemyUnitCount,
        GameState.MyTotalHealth,
        GameState.EnemyTotalHealth,
        GameState.MyTotalAttackDamage,
        GameState.EnemyTotalAttackDamage,
        GameState.AgentPosition.X,
        GameState.AgentPosition.Y,
        GameState.AgentPosition.Z,
        GameState.AverageFriendlyPosition.X,
        GameState.AverageFriendlyPosition.Y,
        GameState.AverageFriendlyPosition.Z,
        GameState.AverageEnemyPosition.X,
        GameState.AverageEnemyPosition.Y,
        GameState.AverageEnemyPosition.Z,
        GameState.PrimaryResource,
        GameState.SecondaryResource,
        GameState.TertiaryResource,
        GameState.RareResource,
        GameState.EpicResource,
        GameState.LegendaryResource
    );
}

void ARLAgent::UpdateGameState()
{
   // UE_LOG(LogRTSAI, Log, TEXT("UpdateGameState"));

    ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
    if (!CameraControllerBase) return;

    if (bIsTraining)
        Server_RequestGameState(CameraControllerBase->SelectableTeamId);
    else
        Server_PlayGame(CameraControllerBase->SelectableTeamId);
    
}

void ARLAgent::CheckForNewActions()
{
    FString ActionJSON = SharedMemoryManager->ReadAction();

    ReceiveRLAction(ActionJSON);
}

void ARLAgent::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);

    
    
}


void ARLAgent::ReceiveRLAction(FString ActionJSON)
{

    const FString UTF8_BOM = TEXT("\xEF\xBB\xBF");
    
    if (!ActionJSON.IsEmpty())
    {
        // Check for and remove the BOM character
        FString CleanedActionJSON = ActionJSON.TrimStart();

        if (!CleanedActionJSON.IsEmpty() && CleanedActionJSON[0] == 0xFEFF)
        {
            CleanedActionJSON.RemoveAt(0);
        }
        
        TSharedPtr<FJsonObject> Action;
        TSharedRef<TJsonReader<TCHAR>> JsonReader = TJsonReaderFactory<TCHAR>::Create(CleanedActionJSON);

        if (FJsonSerializer::Deserialize(JsonReader, Action) && Action.IsValid())
        {
            if (!Action.IsValid())
            {
                if (bDebug) UE_LOG(LogRTSAI, Warning, TEXT("[ARLAgent] Received invalid Action JSON."));
                return;
            }

            FInputActionValue InputActionValue(1.0f);
            int32 NewCameraState = 0;
            FString ActionName = Action->GetStringField(TEXT("action"));

            AExtendedControllerBase* ExtendedController = Cast<AExtendedControllerBase>(GetController());
            if (!ExtendedController)
            {
                if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("[ARLAgent] Could not cast Controller to AExtendedControllerBase."));
                return;
            }
            

            if (Action->HasField(TEXT("input_value")))
            {
                InputActionValue = FInputActionValue(static_cast<float>(Action->GetNumberField(TEXT("input_value"))));
                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Setting Input Value to: %.2f"), InputActionValue.Get<float>());
            }
            if (Action->HasField(TEXT("alt")))
            {
                ExtendedController->AltIsPressed = Action->GetBoolField(TEXT("alt"));
                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Setting Alt to: %s"), ExtendedController->AltIsPressed ? TEXT("True") : TEXT("False"));
            }
            if (Action->HasField(TEXT("ctrl")))
            {
                ExtendedController->IsCtrlPressed = Action->GetBoolField(TEXT("ctrl"));
                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Setting Ctrl to: %s"), ExtendedController->IsCtrlPressed ? TEXT("True") : TEXT("False"));
            }
            // ExtendedController->SetModifierKeys(AltIsPressed, CtrlIsPressed);

            if (Action->HasField(TEXT("camera_state")))
            {
                NewCameraState = static_cast<int32>(Action->GetNumberField(TEXT("camera_state")));
                // if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] NewCameraState: %d"), NewCameraState);
            }

            // Intent flag for the click that follows. Reset every action so it never leaks into the
            // next decision - a stale "true" would hijack ordinary move orders.
            bActionAimsAtTransporter = Action->HasField(TEXT("aim_at_transporter"))
                                       && Action->GetBoolField(TEXT("aim_at_transporter"));

            // Which ability array this action means. It has to be applied HERE, immediately before the
            // press: setting it on the controller when the rule was chosen let the next decision
            // overwrite it first, so an "OrbitalUplink" rule ended up pressing array 0 and built a
            // BioIntegrator instead (measured 16 of them instead of the 2 the cap allows).
            if (Action->HasField(TEXT("ability_array_index")))
            {
                if (ACameraControllerBase* CamCtrl = Cast<ACameraControllerBase>(ExtendedController))
                {
                    CamCtrl->AbilityArrayIndex = FMath::Clamp(
                        static_cast<int32>(Action->GetNumberField(TEXT("ability_array_index"))), 0, 3);
                }
            }

            /*
            if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Pre-Action State: ActionName=%s, SelectedUnits=%d, IsCtrl=%s, Alt=%s"), 
                *ActionName, ExtendedController->SelectedUnits.Num(), 
                ExtendedController->IsCtrlPressed ? TEXT("True") : TEXT("False"), 
                ExtendedController->AltIsPressed ? TEXT("True") : TEXT("False"));
            */

            if(ActionName.StartsWith("move_camera"))
            {
                // Helper that moves the camera while constraining it to an optional bounding box actor
                // placed in the level and tagged with "RLAgentCameraBounds". If no such actor exists,
                // it falls back to the legacy min/max checks and bounce behavior.
                auto MoveWithBounds = [&](const FVector& Delta, const FVector& FallbackBounceDelta)
                {
                    const FVector CurrentLocation = GetActorLocation();
                    const FVector Proposed = CurrentLocation + Delta;

                    // Try to find a bounds provider: 1) Actor tag; 2) Component tag on any component (e.g., BoxComponent)
                    TArray<AActor*> BoundsActors;
                    FBox BoundsBox(EForceInit::ForceInit);
                    bool bHasBounds = false;
                    if (GetWorld())
                    {
                        // Prefer an Actor with the tag; then try to use its BoxComponent (or any primitive component) tagged with the same tag
                        UGameplayStatics::GetAllActorsWithTag(GetWorld(), FName(TEXT("RLAgentCameraBounds")), BoundsActors);

                        // With more than one AI in the level each side needs its own box, otherwise every
                        // agent is pinned to whichever one happened to be found first and builds its base
                        // across the map. Each agent takes the box it started inside, or else the closest.
                        AActor* BoundsActor = nullptr;
                        {
                            double BestDistSq = TNumericLimits<double>::Max();
                            for (AActor* Candidate : BoundsActors)
                            {
                                if (!Candidate) continue;

                                FVector CandOrigin, CandExtent;
                                Candidate->GetActorBounds(true, CandOrigin, CandExtent);
                                const FBox CandBox(CandOrigin - CandExtent, CandOrigin + CandExtent);

                                if (CandBox.IsInsideXY(CameraBoundsReference))
                                {
                                    BoundsActor = Candidate;
                                    break;
                                }

                                const double DistSq = FVector::DistSquared2D(CandOrigin, CameraBoundsReference);
                                if (DistSq < BestDistSq)
                                {
                                    BestDistSq = DistSq;
                                    BoundsActor = Candidate;
                                }
                            }
                        }

                        if (BoundsActor)
                        {
                            // Look for a component on this actor with ComponentTag "RLAgentCameraBounds"
                            TInlineComponentArray<UActorComponent*> Comps;
                            BoundsActor->GetComponents(Comps);
                            for (UActorComponent* Comp : Comps)
                            {
                                if (Comp && Comp->ComponentHasTag(FName(TEXT("RLAgentCameraBounds"))))
                                {
                                    if (UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp))
                                    {
                                        const FBoxSphereBounds B = Prim->Bounds;
                                        BoundsBox = FBox(B.Origin - B.BoxExtent, B.Origin + B.BoxExtent);
                                        bHasBounds = true;
                                        if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[RLAgent] Camera bounds from Component tag on: %s.%s"), *BoundsActor->GetName(), *Comp->GetName());
                                    }
                                    else
                                    {
                                        // Use owner's bounds as a fallback if the component is not primitive
                                        FVector Origin, Extent;
                                        BoundsActor->GetActorBounds(true, Origin, Extent);
                                        BoundsBox = FBox(Origin - Extent, Origin + Extent);
                                        bHasBounds = true;
                                        if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[RLAgent] Camera bounds from non-primitive Component tag on: %s.%s (using owner bounds)"), *BoundsActor->GetName(), *Comp->GetName());
                                    }
                                    break;
                                }
                            }

                            // If no tagged component found on the tagged actor, fallback to actor bounds
                            if (!bHasBounds)
                            {
                                FVector Origin, Extent;
                                BoundsActor->GetActorBounds(true, Origin, Extent);
                                BoundsBox = FBox(Origin - Extent, Origin + Extent);
                                bHasBounds = true;
                                if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[RLAgent] Camera bounds from Actor tag on: %s (no tagged component found; using actor bounds)"), *BoundsActor->GetName());
                            }
                        }
                    }

                    if (bHasBounds)
                    {
                        FVector Clamped = Proposed;
                        Clamped.X = FMath::Clamp(Clamped.X, BoundsBox.Min.X, BoundsBox.Max.X);
                        Clamped.Y = FMath::Clamp(Clamped.Y, BoundsBox.Min.Y, BoundsBox.Max.Y);
                        SetActorLocation(Clamped);
                    }
                    else
                    {
                        // Fallback to legacy behavior if no bounds actor is placed in the map.
                        if (Proposed.X < CameraPositionMin.X || Proposed.X > CameraPositionMax.X ||
                            Proposed.Y < CameraPositionMin.Y || Proposed.Y > CameraPositionMax.Y)
                        {
                            SetActorLocation(CurrentLocation + FallbackBounceDelta);
                        }
                        else
                        {
                            SetActorLocation(Proposed);
                        }
                    }
                };

                if (NewCameraState == 1)
                {
                    MoveWithBounds(FVector(DeltaMovement, 0.0f, 0.0f), FVector(-FallbackBounceDelta, 0.0f, 0.0f));
                }
                else if (NewCameraState == 2)
                {
                    MoveWithBounds(FVector(-DeltaMovement, 0.0f, 0.0f), FVector(FallbackBounceDelta, 0.0f, 0.0f));
                }
                else if (NewCameraState == 3)
                {
                    MoveWithBounds(FVector(0.0f, DeltaMovement, 0.0f), FVector(0.0f, -FallbackBounceDelta, 0.0f));
                }
                else if (NewCameraState == 4)
                {
                    MoveWithBounds(FVector(0.0f, -DeltaMovement, 0.0f), FVector(0.0f, FallbackBounceDelta, 0.0f));
                }
            }
            else if (ActionName == "switch_camera_state" || ActionName.StartsWith("switch_camera_state_ability") || ActionName.StartsWith("stop_move_camera") || ActionName == "change_ability_index")
            {
                // This used to abort the WHOLE action when SelectedUnits[0] happened to hold a BuildArea.
                // The agent selects every worker it owns, so index 0 is arbitrary - and self-reinforcing:
                // the worker that took the last build order is exactly the one carrying a BuildArea, so
                // from then on every further ability action was dropped until it finished. Whole factions
                // built nothing because of this. Only give up when NOBODY in the selection is free.
                const bool bIsAbilityPress = ActionName.StartsWith("switch_camera_state_ability");

                // Only intervene if the selection IS empty - a press with a valid selection
                // stays unchanged. The intervention only affects the AI path.
                if (bIsAbilityPress && GRLAbilityReselect != 0
                    && ExtendedController->SelectedUnits.Num() == 0 && LastSelectionKey >= 0)
                {
                    // The group selection actions carry ctrl=true, the ability press ctrl=false -
                    // and ReceiveRLAction already wrote that to the controller above. Without
                    // setting it here I press "1" instead of "Ctrl+1", which is not a group selection at all:
                    // measured on 01.09.2026, 869 of 869 re-selections failed.
                    const bool bCtrlWasDown = ExtendedController->IsCtrlPressed;
                    ExtendedController->IsCtrlPressed = true;
                    SwitchControllerStateMachine(InputActionValue, LastSelectionKey);
                    ExtendedController->IsCtrlPressed = bCtrlWasDown;
                    UE_LOG(LogRTSAI, Warning,
                        TEXT("[NetzDruck] Team %d Nachwahl Gruppe=%d -> Auswahl=%d"),
                        ExtendedController->SelectableTeamId, LastSelectionKey,
                        ExtendedController->SelectedUnits.Num());
                }

                {
                    bool bAnyFree = false;
                    for (AUnitBase* Selected : ExtendedController->SelectedUnits)
                    {
                        if (IsValid(Selected) && Selected->BuildArea == nullptr)
                        {
                            bAnyFree = true;
                            break;
                        }
                    }

                    // [NetzDruck] Measured on 01.09.2026: the network picks an ability in 24.1 % of its moves
                    // (rule-based AI: 36.6 %), but over a whole measurement series triggers only 118
                    // rejections in ActivateAbilityByInputID - versus 14,710 for the rule-based AI. So its
                    // build requests do not even arrive there. This line says how far they
                    // get; without it an empty selection cannot be told apart from a successful
                    // build.
                    if (bIsAbilityPress)
                    {
                        // Which ability a key triggers depends not only on the key
                        // but on the array index - and on WHICH units are selected:
                        // the press fires on all of them. Measured on 01.09.2026, the network mostly
                        // triggered burrow/unburrow (4 of 147 activations were a build).
                        // These two fields separate "wrong index" from "wrong units".
                        int32 WorkerUnit = 0;
                        for (AUnitBase* Selected : ExtendedController->SelectedUnits)
                        {
                            if (IsValid(Selected) && Selected->IsWorker) { ++WorkerUnit; }
                        }
                        UE_LOG(LogRTSAI, Warning,
                            TEXT("[NetzDruck] Team %d Taste=%d Auswahl=%d frei=%d Index=%d Arbeiter=%d"),
                            ExtendedController->SelectableTeamId, NewCameraState,
                            ExtendedController->SelectedUnits.Num(), bAnyFree ? 1 : 0,
                            ExtendedController->AbilityArrayIndex, WorkerUnit);
                    }

                    if (!bAnyFree && ExtendedController->SelectedUnits.Num() > 0)
                    {
                        if (bIsAbilityPress)
                        {
                            UE_LOG(LogRTSAI, Warning,
                                TEXT("[NetzDruck] Team %d VERWORFEN: alle %d ausgewaehlten Einheiten bauen schon"),
                                ExtendedController->SelectableTeamId, ExtendedController->SelectedUnits.Num());
                        }
                        if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("[ARLAgent] Every selected unit is already building."));
                        return;
                    }
                }
                
                bool bSkipSwitch = false;
                // If this is an ability action, check if the unit is already busy with another ability.
                if (ActionName.StartsWith("switch_camera_state_ability") && NewCameraState >= 21 && NewCameraState <= 26)
                {
                    if (ExtendedController->SelectedUnits.Num() > 0 && ExtendedController->SelectedUnits[0])
                    {
                            // If it's a worker, we don't skip, because it might be a multi-step ability activation (e.g. build -> place)
                            if (ExtendedController->SelectedUnits[0]->ActivatedAbilityInstance != nullptr && !ExtendedController->SelectedUnits[0]->IsWorker)
                            {
                                bSkipSwitch = true;
                            }
                    }
                }
                
                if (!bSkipSwitch)
                {
                    SwitchControllerStateMachine(InputActionValue, NewCameraState);
                }

                // [NetzDruck] Without this line two causes cannot be separated: the network selects
                // groups that have no units at all - or the selection is lost again before the
                // press. Only comparing both lines decides that.
                if (ActionName == "switch_camera_state")
                {
                    const int32 AfterChoice = ExtendedController->SelectedUnits.Num();
                    UE_LOG(LogRTSAI, Warning, TEXT("[NetzDruck] Team %d Gruppenwahl=%d Auswahl=%d"),
                        ExtendedController->SelectableTeamId, NewCameraState, AfterChoice);
                    if (AfterChoice > 0)
                    {
                        LastSelectionKey = NewCameraState;
                    }
                }

                // if (bDebug) UE_LOG(LogRTSAI, Log, TEXT("[ARLAgent] Post-Switch State: SelectedUnits=%d"), ExtendedController->SelectedUnits.Num());
                
                if (ActionName.StartsWith("switch_camera_state_ability"))
                {
                    // If we have a worker selected, we perform the specialized "Drop Work Area" logic.
                    // If NOT a worker (e.g., a building), SwitchControllerStateMachine already triggered ExecuteOnAbilityInputDetected,
                    // so we skip the worker-specific drop logic to avoid conflicts.
                    bool bIsWorker = (ExtendedController->SelectedUnits.Num() > 0 && ExtendedController->SelectedUnits[0] && ExtendedController->SelectedUnits[0]->IsWorker);

                    if (bIsWorker)
                    {

                        if (ExtendedController->SelectedUnits.Num() > 0 && ExtendedController->SelectedUnits[0])
                        {
                            // The build ability spawned the work-area ghost during the SwitchControllerStateMachine
                            // call above, so this frame its bounds and overlap set are still empty. Validating now
                            // makes PerformWorkAreaDistanceResolution bail out and GetOverlappingActors come back
                            // empty, which is how the AI ended up stacking buildings on top of each other. One tick
                            // later the ghost is fully registered and the normal placement rules do their job.
                            // Drop the ghost for the worker that actually RECEIVED it. The controller no
                            // longer forces the order onto SelectedUnits[0] for the AI, so assuming index 0
                            // here would hand the drop to a worker holding nothing while the real ghost
                            // stayed stuck on another one.
                            AUnitBase* GhostOwner = ExtendedController->SelectedUnits[0];
                            for (AUnitBase* Selected : ExtendedController->SelectedUnits)
                            {
                                if (IsValid(Selected) && Selected->CurrentDraggedWorkArea)
                                {
                                    GhostOwner = Selected;
                                    break;
                                }
                            }

                            TWeakObjectPtr<AExtendedControllerBase> WeakController(ExtendedController);
                            TWeakObjectPtr<AUnitBase> WeakWorker(GhostOwner);
                            const FTransform DropTransform = GetActorTransform();

                            if (UWorld* World = GetWorld())
                            {
                                World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateLambda(
                                    [WeakController, WeakWorker, DropTransform]()
                                    {
                                        if (!WeakController.IsValid() || !WeakWorker.IsValid()) return;
                                        WeakController->SetWorkArea(DropTransform);
                                        // Without a ghost there is nothing to drop: then the ability above
                                        // created no build site, so the press was already ineffective before.
                                        // DropWorkAreaForUnit leaves this case at
                                        // Verbose and thus invisible - measured on 01.09.2026,
                                        // 165 of 210 failures remained without any named reason.
                                        const bool bHadGhost = WeakWorker->CurrentDraggedWorkArea != nullptr;
                                        const bool bDropSucceeded = WeakController->DropWorkAreaForUnit(
                                            WeakWorker.Get(), false, WeakController->DropWorkAreaFailedSound);
                                        // The build site is the agent's camera position. If the
                                        // drop fails, the press was wasted - so far silently.
                                        UE_LOG(LogRTSAI, Warning,
                                            TEXT("[NetzDruck] Team %d Abwurf %s Geist=%d bei (%.0f,%.0f)"),
                                            WeakController->SelectableTeamId,
                                            bDropSucceeded ? TEXT("OK") : TEXT("FEHLGESCHLAGEN"),
                                            bHadGhost ? 1 : 0,
                                            DropTransform.GetLocation().X, DropTransform.GetLocation().Y);
                                    }));
                            }
                        }
                        else
                        {
                            UE_LOG(LogRTSAI, Warning,
                                TEXT("[NetzDruck] Team %d VERWORFEN: keine Einheit fuer den Abwurf ausgewaehlt"),
                                ExtendedController->SelectableTeamId);
                            if (bDebug) UE_LOG(LogRTSAI, Warning, TEXT("[ARLAgent] switch_camera_state_ability: No unit selected to drop work area for."));
                        }
                    }
                }
            }
            else if (ActionName == "left_click")
            {
                FVector StartLocation = GetActorLocation() + FVector(0, 0, 500.0f); // Start slightly above
                FVector EndLocationDown = GetActorLocation() - FVector(0, 0, 1000.0f); // Trace downwards
                FHitResult HitResult;
                FCollisionQueryParams CollisionParams;
                CollisionParams.AddIgnoredActor(this); // Ignore this actor
                bool IsHit = GetWorld()->LineTraceSingleByChannel(HitResult, StartLocation, EndLocationDown, ECC_Visibility, CollisionParams);
                
                if (NewCameraState == 1 && IsHit)
                {
                    PerformLeftClickAction(HitResult, false);
                }else if (NewCameraState == 2 && IsHit)
                {
                    PerformLeftClickAction(HitResult, true);
                }
                else
                {
                    if (bDebug) UE_LOG(LogRTSAI, Warning, TEXT("[ARLAgent] Left Click: No ground hit found."));
                }
        
                //if (NewCameraState == 2)
                    //ExtendedController->LeftClickReleased();
            }
            else if (ActionName == "right_click")
            {
                FVector StartLocation = GetActorLocation() + FVector(0, 0, 500.0f); // Start slightly above
                FVector EndLocationDown = GetActorLocation() - FVector(0, 0, 1000.0f); // Trace downwards
                FHitResult HitResult;
                FCollisionQueryParams CollisionParams;
                CollisionParams.AddIgnoredActor(this); // Ignore this actor

                if (GetWorld()->LineTraceSingleByChannel(HitResult, StartLocation, EndLocationDown, ECC_Visibility, CollisionParams))
                {
                    PerformRightClickAction(HitResult);
                }
                else
                {
                    if (bDebug) UE_LOG(LogRTSAI, Warning, TEXT("[ARLAgent] Right Click: No ground hit found."));
                }
            }  else if (ActionName == "resource_management")
            {
                if (NewCameraState == 1)
                    AddWorkerToResource(EResourceType::Primary, ExtendedController->SelectableTeamId);
                if (NewCameraState == 2)
                    RemoveWorkerFromResource(EResourceType::Primary, ExtendedController->SelectableTeamId);
                if (NewCameraState == 3)
                    AddWorkerToResource(EResourceType::Secondary, ExtendedController->SelectableTeamId);
                if (NewCameraState == 4)
                    RemoveWorkerFromResource(EResourceType::Secondary, ExtendedController->SelectableTeamId);
                if (NewCameraState == 5)
                    AddWorkerToResource(EResourceType::Tertiary, ExtendedController->SelectableTeamId);
                if (NewCameraState == 6)
                    RemoveWorkerFromResource(EResourceType::Tertiary, ExtendedController->SelectableTeamId);
            }
        } else
        {
        }
    }

    
    // Handle the initial setting of InputActionValue, Alt, and Ctrl if needed
    // (They are set before potentially calling other functions)
}

void ARLAgent::PerformRightClickAction(const FHitResult& HitResult)
{
 
    ACustomControllerBase* ExtendedController = Cast<ACustomControllerBase>(GetController());
    if (!ExtendedController)
    {
        if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("[ARLAgent] Could not cast Controller to AExtendedControllerBase in PerformRightClickAction."));
        return;
    }

    ExtendedController->AttackToggled = false;

    // The agent's right-click traces straight DOWN from its camera, so it can only ever hit whatever
    // happens to sit directly underneath - it will practically never land on a transporter. A human
    // aims at the Antimatter reactor and the workers get loaded; the agent could not, so that resource
    // source stayed unused. Re-aim the click at a nearby friendly transporter when the selection is
    // made of loadable workers. AI-only by construction: this whole class is the agent's input path.
    FHitResult EffectiveHit = HitResult;
    {
        bool bHasLoadableWorker = false;
        for (AUnitBase* Selected : ExtendedController->SelectedUnits)
        {
            // CanBeTransported is the real condition - requiring IsWorker as well meant the re-aim
            // only ever worked for workers, so a rule that sends SOLDIERS into a bunker right-clicked
            // wherever the camera happened to point and nothing was ever loaded.
            if (IsValid(Selected) && Selected->CanBeTransported &&
                Selected->GetUnitState() != UnitData::Dead)
            {
                bHasLoadableWorker = true;
                break;
            }
        }

        if (bActionAimsAtTransporter)
        {
            // Logged BEFORE the guards, not after - a log inside the block only ever fires on success
            // and tells nothing about which condition rejected the click.
            UE_LOG(LogRTSAI, Warning, TEXT("[Load] aim=1 selected=%d loadable=%d hitActorIsUnit=%d"),
                   ExtendedController->SelectedUnits.Num(), bHasLoadableWorker ? 1 : 0,
                   Cast<AUnitBase>(HitResult.GetActor()) ? 1 : 0);
        }

        if (bHasLoadableWorker && !Cast<AUnitBase>(HitResult.GetActor()))
        {
            const FVector ClickLocation = HitResult.Location;
            AUnitBase* BestTransporter = nullptr;
            double BestDistSq = TNumericLimits<double>::Max();

            for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
            {
                AUnitBase* Candidate = *It;
                if (!IsValid(Candidate) || !Candidate->IsATransporter) continue;
                if (Candidate->TeamId != ExtendedController->SelectableTeamId) continue;
                if (Candidate->GetUnitState() == UnitData::Dead) continue;
                // Full transporters are skipped, otherwise the workers walk over and bounce off.
                if (Candidate->CurrentUnitsLoaded >= Candidate->MaxTransportUnits) continue;

                const double DistSq = FVector::DistSquared2D(Candidate->GetActorLocation(), ClickLocation);
                if (DistSq < BestDistSq)
                {
                    BestDistSq = DistSq;
                    BestTransporter = Candidate;
                }
            }

            // A rule that explicitly means "load these units" targets the transporter at any distance.
            // The radius only guards the accidental case, where the agent happens to right-click near
            // one while giving an ordinary move order - that ambiguity is exactly what the flag removes.
            if (bActionAimsAtTransporter)
            {
                UE_LOG(LogRTSAI, Warning, TEXT("[Load] transporterFound=%d dist=%.0f"),
                       BestTransporter ? 1 : 0,
                       BestTransporter ? FMath::Sqrt(BestDistSq) : -1.0);
            }

            const float EffectiveRadius = bActionAimsAtTransporter ? TNumericLimits<float>::Max()
                                                                   : AiTransporterClickRadius;
            if (BestTransporter && (bActionAimsAtTransporter || BestDistSq <= FMath::Square(EffectiveRadius)))
            {
                EffectiveHit.Location = BestTransporter->GetActorLocation();
                EffectiveHit.ImpactPoint = EffectiveHit.Location;
                EffectiveHit.HitObjectHandle = FActorInstanceHandle(BestTransporter);

                // When the rule explicitly means "load", hand the transporter over DIRECTLY instead of
                // routing it through the hit result. CheckClickOnTransportUnit relies on
                // Hit_Pawn.GetActor() casting to AUnitBase, and a hand-built FHitResult does not
                // reliably reproduce that - the load then fails silently with no log at all. We already
                // hold the pointer here, so there is nothing to reconstruct.
                if (bActionAimsAtTransporter)
                {
                    // LoadUnits() only loads on the spot within InstantLoadRange - anything further away
                    // merely gets a run order and loads on arrival. That never completes for the AI: it
                    // re-decides every few seconds and re-selects the same tag group, so the walking unit
                    // is pulled away again long before it gets there. Measured result was Bunker [0,0,0]
                    // although the order itself went through every time. Load directly instead; nothing in
                    // C++ unloads again except the transporter's death (KillLoadedUnits).
                    int32 Attempted = 0;
                    int32 Loaded = 0;
                    for (AUnitBase* UnitToLoad : ExtendedController->SelectedUnits)
                    {
                        if (!IsValid(UnitToLoad) || UnitToLoad == BestTransporter) continue;
                        if (!UnitToLoad->CanBeTransported) continue;
                        if (UnitToLoad->GetUnitState() == UnitData::Dead) continue;

                        ++Attempted;
                        const int32 Before = BestTransporter->CurrentUnitsLoaded;
                        BestTransporter->LoadUnit(UnitToLoad);
                        if (BestTransporter->CurrentUnitsLoaded > Before) ++Loaded;
                    }

                    UE_LOG(LogRTSAI, Warning,
                           TEXT("[Load] team %d -> %s: attempted=%d loaded=%d now=%d/%d"),
                           ExtendedController->SelectableTeamId, *BestTransporter->GetName(),
                           Attempted, Loaded,
                           BestTransporter->CurrentUnitsLoaded, BestTransporter->MaxTransportUnits);
                    return;
                }
            }
        }
    }

    if (!ExtendedController->CheckClickOnTransportUnit(EffectiveHit))
    {
        if (ExtendedController->SelectedUnits.Num() == 0 ||
            (ExtendedController->SelectedUnits[0] && !ExtendedController->SelectedUnits[0]->CurrentDraggedWorkArea))
        {
            if (!ExtendedController->CheckClickOnWorkArea(EffectiveHit))
            {
                // Take workers out of the march order - but ONLY here, in the AI path.
                //
                // RunUnitsAndSetWaypointsMass runs over the whole selection and has no
                // worker exclusion; PerformLeftClickAction has it in both branches. The
                // right click therefore drags the workers along, and StopWorkOnSelectedUnit takes
                // away their work - exactly the picture "the AI sends all workers away".
                // It is triggered by rule rows that carry action 29 (RightClick1); in the
                // Singularian table Load_Antimatter does that.
                //
                // The exclusion must NOT be in RunUnitsAndSetWaypointsMass itself: the player's
                // right click (CustomControllerBase.cpp:2167) and the
                // minimap command (:2202) run through it too. A filter there would have taken away
                // the player's control over his workers.
                TArray<AUnitBase*> SelectionBefore = ExtendedController->SelectedUnits;
                ExtendedController->SelectedUnits.RemoveAll([](const AUnitBase* U)
                {
                    return U && U->IsWorker;
                });

                const int32 Removed = SelectionBefore.Num() - ExtendedController->SelectedUnits.Num();
                if (Removed > 0)
                {
                    UE_LOG(LogRTSAI, Warning, TEXT("[ArbeiterSchutz] Team %d: %d von %d Arbeitern vom Marschbefehl ausgenommen"),
                        ExtendedController->SelectableTeamId, Removed, SelectionBefore.Num());
                }

                if (ExtendedController->SelectedUnits.Num() > 0)
                {
                    ExtendedController->RunUnitsAndSetWaypointsMass(EffectiveHit);
                }

                ExtendedController->SelectedUnits = SelectionBefore;
            }
        }
    }
 
    if (ExtendedController->SelectedUnits.Num() > 0 && ExtendedController->SelectedUnits[0] && ExtendedController->SelectedUnits[0]->CurrentDraggedWorkArea)
    {
        ExtendedController->DestroyDraggedArea(ExtendedController->SelectedUnits[0]);
    }
    
}

void ARLAgent::RunUnitsAndSetWaypoints(FHitResult Hit, AExtendedControllerBase* ExtendedController)
{
	// DEAD PATH, kept only so an existing reference still links: the sole call site (see
	// PerformMoveAction, where it sits commented out just below the live call) has been disabled -
	// RL move orders go through ACustomControllerBase::RunUnitsAndSetWaypointsMass.
	//
	// It used to carry its own copy of the layout logic built on ComputeGridSize +
	// CalculateGridOffset, which always produced a rectangle and silently ignored
	// GridFormationShape. Forwarding instead of maintaining that duplicate means re-enabling this
	// cannot resurrect the old mismatch between the RL path and the player path.
	if (ACustomControllerBase* CustomController = Cast<ACustomControllerBase>(ExtendedController))
	{
		CustomController->RunUnitsAndSetWaypointsMass(Hit);
	}
}

void ARLAgent::PerformLeftClickAction(const FHitResult& HitResult, bool AttackToggled)
{
    
    ACustomControllerBase* CustomControllerBase = Cast<ACustomControllerBase>(GetController());
    if (!CustomControllerBase)
    {
        if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("[ARLAgent] Could not cast Controller to AExtendedControllerBase in PerformLeftClickAction."));
        return;
    }
    
    CustomControllerBase->AbilityArrayIndex = 0;

    if (!CustomControllerBase->CameraBase || CustomControllerBase->CameraBase->TabToggled) return;

    if (CustomControllerBase->AltIsPressed)
    {
        CustomControllerBase->DestroyWorkArea();
        for (int32 i = 0; i < CustomControllerBase->SelectedUnits.Num(); i++)
        {
            CustomControllerBase->CancelAbilitiesIfNoBuilding(CustomControllerBase->SelectedUnits[i]);
        }
    }
    else if (AttackToggled)
    {
        AWaypoint* BWaypoint = nullptr;

        // The AI's attack order so far targeted the ground UNDER THE AGENT - i.e. wherever
        // the AI camera happens to be. For the rule-based AI this is harmless, it goes via
        // IssueDirectAttackMove with its own target selection. For the NETWORK it was the reason it never
        // attacks: it would first have to move the camera to the enemy and then attack, and it practically
        // never manages this chaining. Measured over 34 matches: team 1 (network) ZERO
        // attack orders, team 2 (rules) up to 90 - with better building performance by the network.
        //
        // Therefore the attack order gets the same target selection here as the rule-based AI: the enemy
        // BUILDING closest to the own centroid. Buildings because they stay put (see
        // bPreferBuildingTargets in the decider). If none is found, the original
        // point stays, and the behaviour is as before.
        //
        // This branch is in ARLAgent and is only run by the AI - the
        // player is not affected.
        FHitResult TargetHit = HitResult;
        if (bAimAttackAtNearestEnemyBuilding)
        {
            if (const UWorld* WorldPtr = GetWorld())
            {
                const int32 OwnTeam = CustomControllerBase->SelectableTeamId;

                FVector OwnCentroid = FVector::ZeroVector;
                int32 OwnCount = 0;
                FVector BestTarget = FVector::ZeroVector;
                bool bTargetFound = false;

                TArray<ABuildingBase*> EnemyOwned;
                for (TActorIterator<ABuildingBase> It(WorldPtr); It; ++It)
                {
                    ABuildingBase* BuildingActor = *It;
                    if (!IsValid(BuildingActor)) continue;
                    if (BuildingActor->TeamId == OwnTeam)
                    {
                        OwnCentroid += BuildingActor->GetActorLocation();
                        ++OwnCount;
                    }
                    else
                    {
                        EnemyOwned.Add(BuildingActor);
                    }
                }

                const FVector Reference = (OwnCount > 0)
                    ? (OwnCentroid / (float)OwnCount)
                    : GetActorLocation();

                double BestDistanceSq = TNumericLimits<double>::Max();
                for (const ABuildingBase* Opponent : EnemyOwned)
                {
                    const double DistSq = FVector::DistSquared2D(Opponent->GetActorLocation(), Reference);
                    if (DistSq < BestDistanceSq)
                    {
                        BestDistanceSq = DistSq;
                        BestTarget = Opponent->GetActorLocation();
                        bTargetFound = true;
                    }
                }

                if (bTargetFound)
                {
                    TargetHit.Location = BestTarget;
                    TargetHit.ImpactPoint = BestTarget;
                    UE_LOG(LogRTSAI, Warning,
                        TEXT("[NetzAngriff] Team=%d Angriffsziel auf naechstes Gegnergebaeude gesetzt: (%.0f, %.0f), %d Kandidaten"),
                        OwnTeam, BestTarget.X, BestTarget.Y, EnemyOwned.Num());
                }
            }
        }
        const FHitResult& HitResultTarget = TargetHit;

        // Use the same formation solver the human paths use, so GridFormationShape means the same
        // thing for an RL agent as for a player. The ring and wedge layouts size each ring from the
        // largest unit still unplaced, so they REQUIRE descending-radius order - hence the sorted
        // copy, mirroring HandleAttackMovePressed. Offsets are looked up per unit so the loop below
        // (and which units get FireAbilityMouseHit) stays exactly as it was.
        TMap<AUnitBase*, FVector> RLFormationOffsets;
        {
            TArray<AUnitBase*> SortedUnits;
            for (AUnitBase* Candidate : CustomControllerBase->SelectedUnits)
            {
                if (Candidate && Candidate != CustomControllerBase->CameraUnitWithTag
                    && !Candidate->IsWorker && !Cast<ABuildingBase>(Candidate))
                {
                    SortedUnits.Add(Candidate);
                }
            }
            SortedUnits.Sort([](const AUnitBase& A, const AUnitBase& B)
            {
                float RA = 50.0f;
                if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
                float RB = 50.0f;
                if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
                if (FMath::IsNearlyEqual(RA, RB)) return A.GetName() > B.GetName();
                return RA > RB;
            });

            const TArray<FVector> Offsets = CustomControllerBase->ComputeSlotOffsetsDirectional(
                SortedUnits, -1.f,
                CustomControllerBase->ComputeApproachDirection(SortedUnits, HitResultTarget.Location));

            for (int32 s = 0; s < SortedUnits.Num() && s < Offsets.Num(); ++s)
            {
                RLFormationOffsets.Add(SortedUnits[s], Offsets[s]);
            }
        }

        // Collect all mass units and their positions to issue one RPC
        TArray<AUnitBase*> MassUnits;
        TArray<FVector>    MassLocations;
        TArray<AUnitBase*> BuildingUnits;
        TArray<FVector>    BuildingLocs;
        bool PlayWaypointSoundTotal = false;

        for (int32 i = 0; i < CustomControllerBase->SelectedUnits.Num(); i++)
        {
            AUnitBase* U = CustomControllerBase->SelectedUnits[i];
            if (U != CustomControllerBase->CameraUnitWithTag && !U->IsWorker)
            {
                // FindRef yields a zero offset for buildings (never inserted), which is exactly the
                // "use the raw hit location" case the ternary already handled.
                FVector RunLocation = Cast<ABuildingBase>(U) ? (FVector)HitResultTarget.Location : (FVector)HitResultTarget.Location + RLFormationOffsets.FindRef(U);
                bool HitNavModifier;
                RunLocation = CustomControllerBase->TraceRunLocation(RunLocation, HitNavModifier);
                if (HitNavModifier) continue;

                bool PlayWaypointSound;
                
                bool bSuccess = false;
                CustomControllerBase->SetBuildingWaypoint(RunLocation, U, BWaypoint, PlayWaypointSound, bSuccess);
                if (bSuccess)
                {
                    // Do Nothing
                    BuildingUnits.Add(U);
                    BuildingLocs.Add(RunLocation);
                    if (PlayWaypointSound) PlayWaypointSoundTotal = true;
                }
                else
                {
                    CustomControllerBase->DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Red);
                    if (U->bIsMassUnit)
                    {
                        MassUnits.Add(U);
                        MassLocations.Add(RunLocation);
                    }
                    else
                    {
                        CustomControllerBase->LeftClickAttack(U, RunLocation);
                    }
                }
            }

            if (U)
                CustomControllerBase->FireAbilityMouseHit(U, HitResultTarget);
        }

        if (BuildingUnits.Num() > 0)
        {
            CustomControllerBase->Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
        }

        if (CustomControllerBase->WaypointSound && PlayWaypointSoundTotal)
        {
            UGameplayStatics::PlaySound2D(CustomControllerBase, CustomControllerBase->WaypointSound, CustomControllerBase->GetSoundMultiplier());
        }

        if (MassUnits.Num() > 0)
        {
            CustomControllerBase->LeftClickAttackMass(MassUnits, MassLocations, AttackToggled);
        }

    } else {
        for (int32 i = 0; i < CustomControllerBase->SelectedUnits.Num(); i++)
        {
            if (CustomControllerBase->SelectedUnits[i] && !CustomControllerBase->SelectedUnits[i]->IsWorker && CustomControllerBase->SelectedUnits[i]->CurrentSnapshot.AbilityClass && CustomControllerBase->CurrentDraggedAbilityIndicator)
            {
                CustomControllerBase->FireAbilityMouseHit(CustomControllerBase->SelectedUnits[i], HitResult);

            }
        }
    }

    CustomControllerBase->LeftClickIsPressed = false; // Reset the pressed state
}


void ARLAgent::AddWorkerToResource(EResourceType ResourceType, int TeamId)
{
    AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
    if (GameMode)
    {
        GameMode->AddMaxWorkersForResourceType(TeamId, ResourceType, 1); // Assuming this function exists in GameMode
    }
    //UpdateWidget();
}

void ARLAgent::RemoveWorkerFromResource(EResourceType ResourceType, int TeamId)
{
    AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
    if (GameMode)
    {
        GameMode->AddMaxWorkersForResourceType(TeamId, ResourceType, -1); // Assuming this function exists in GameMode
    }
    //UpdateWidget();
}

void ARLAgent::Server_PlayGame_Implementation(int32 SelectableTeamId)
{
    // Log entry point of the function

    // 1. Get the current game state (you need to implement this part)
    FGameStateData GameState = GatherGameState(SelectableTeamId);

    // 2. Get the action JSON from the inference component
    FString ActionJSON = InferenceComponent->ChooseJsonAction(GameState);

    // Log the action chosen by the model. This is the most important log.

    // 3. Process the action using your existing function
    ReceiveRLAction(ActionJSON);
}

void ARLAgent::Server_RequestGameState_Implementation(int32 SelectableTeamId)
{
    // Gather game state data on the server.
    FGameStateData GameState = GatherGameState(SelectableTeamId);
    
    // Send the data back to the client.
    Client_ReceiveGameState(GameState);
}

void ARLAgent::Client_ReceiveGameState_Implementation(const FGameStateData& GameState)
{
    // If Shared Memory IO is disabled, do nothing in this path (BT mode or non-RL usage)
    if (!bEnableSharedMemoryIO)
    {
        return;
    }

    // Convert GameStateData to JSON (or another format your RL process understands)
    FString GameStateJSON = CreateGameStateJSON(GameState);
    
    // Write to shared memory
    if (SharedMemoryManager)
    {
        SharedMemoryManager->WriteGameState(GameStateJSON);
    }
    else
    {
    }
    
    // Check for new actions
    CheckForNewActions();
}

FGameStateData ARLAgent::GatherGameState(int32 SelectableTeamId)
{
    FGameStateData GameState;
    
    AGameModeBase* BaseGameMode = GetWorld()->GetAuthGameMode();
    AUpgradeGameMode* GameMode = Cast<AUpgradeGameMode>(BaseGameMode);
    if (!GameMode) return GameState;

    // Get Agent Position
    GameState.AgentPosition = GetActorLocation();

    // Calculate Average Unit Positions
    FVector SumFriendlyPositions = FVector::ZeroVector;
    int32 NumFriendlyUnits = 0;
    FVector SumEnemyPositions = FVector::ZeroVector;
    int32 NumEnemyUnits = 0;

    // Pre-resolve the gameplay tags we care about
    static const FGameplayTag TagAlt1 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt1"));
    static const FGameplayTag TagAlt2 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt2"));
    static const FGameplayTag TagAlt3 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt3"));
    static const FGameplayTag TagAlt4 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt4"));
    static const FGameplayTag TagAlt5 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt5"));
    static const FGameplayTag TagAlt6 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Alt6"));

    static const FGameplayTag TagCtrl1 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl1"));
    static const FGameplayTag TagCtrl2 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl2"));
    static const FGameplayTag TagCtrl3 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl3"));
    static const FGameplayTag TagCtrl4 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl4"));
    static const FGameplayTag TagCtrl5 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl5"));
    static const FGameplayTag TagCtrl6 = FGameplayTag::RequestGameplayTag(FName("KeyTag.Ctrl6"));

    static const FGameplayTag TagCtrlQ = FGameplayTag::RequestGameplayTag(FName("KeyTag.CtrlQ"));
    static const FGameplayTag TagCtrlW = FGameplayTag::RequestGameplayTag(FName("KeyTag.CtrlW"));
    static const FGameplayTag TagCtrlE = FGameplayTag::RequestGameplayTag(FName("KeyTag.CtrlE"));
    static const FGameplayTag TagCtrlR = FGameplayTag::RequestGameplayTag(FName("KeyTag.CtrlR"));

    // Eco buildings, order fixed by FGameStateData::EcoClassCounts. Not every project defines all of them.
    static const TArray<FGameplayTag> EcoTags = []()
    {
        static const TCHAR* Names[EcoStateSlots] = {
            TEXT("Buildings.Singularian.Collector"), TEXT("Buildings.Singularian.Stock"),
            TEXT("Buildings.Singularian.ExtractorPrimary"), TEXT("Buildings.Singularian.ExtractorSecondary"),
            TEXT("Buildings.Singularian.ExtractorTertiary"), TEXT("Buildings.Singularian.Converter"),
            TEXT("Buildings.Xeno.GatheringMaw"), TEXT("Buildings.Xeno.ReserveBladder"),
            TEXT("Buildings.Xeno.DeepRoot"), TEXT("Buildings.Xeno.DigestionChamber"),
            TEXT("Buildings.Xeno.LaravalPod"), TEXT("Buildings.Xeno.CarapacePod"),
            TEXT("Buildings.Xeno.AerialPod"), TEXT("Buildings.Xeno.TitanPod"),
            TEXT("Buildings.Xeno.SynapseCluster"), TEXT("Buildings.Xeno.MetabolicSiphon") };
        TArray<FGameplayTag> Out;
        for (const TCHAR* N : Names)
        {
            Out.Add(FGameplayTag::RequestGameplayTag(FName(N), false));
        }
        return Out;
    }();
    GameState.EcoClassCounts.Init(0, EcoStateSlots);

    for (AActor* Unit : GameMode->AllUnits)
    {
        AUnitBase* MyUnit = Cast<AUnitBase>(Unit);

        if (MyUnit && MyUnit->IsValidLowLevelFast()) // Ensure the unit is valid
        {
            UAttributeSetBase* Attributes = MyUnit->Attributes;
            if (Attributes && Attributes->IsValidLowLevelFast()) // Ensure attributes are valid
            {
                const bool bFriendly = (MyUnit->TeamId == SelectableTeamId);
                if (bFriendly)
                {
                    GameState.MyUnitCount++;
                    GameState.MyTotalHealth += Attributes->GetHealth();
                    GameState.MyTotalAttackDamage += Attributes->GetAttackDamage();
                    SumFriendlyPositions += MyUnit->GetMassActorLocation();
                    NumFriendlyUnits++;
                }
                else
                {
                    GameState.EnemyUnitCount++;
                    GameState.EnemyTotalHealth += Attributes->GetHealth();
                    GameState.EnemyTotalAttackDamage += Attributes->GetAttackDamage();
                    SumEnemyPositions += MyUnit->GetMassActorLocation();
                    NumEnemyUnits++;
                }

                // Count per-tag unit membership
                auto CountTag = [&MyUnit, bFriendly](const FGameplayTag& T, int32& FriendlyCounter, int32& EnemyCounter)
                {
                    if (T.IsValid() && MyUnit->UnitTags.HasTagExact(T))
                    {
                        if (bFriendly) { ++FriendlyCounter; } else { ++EnemyCounter; }
                    }
                };

                CountTag(TagAlt1, GameState.Alt1TagFriendlyUnitCount, GameState.Alt1TagEnemyUnitCount);
                CountTag(TagAlt2, GameState.Alt2TagFriendlyUnitCount, GameState.Alt2TagEnemyUnitCount);
                CountTag(TagAlt3, GameState.Alt3TagFriendlyUnitCount, GameState.Alt3TagEnemyUnitCount);
                CountTag(TagAlt4, GameState.Alt4TagFriendlyUnitCount, GameState.Alt4TagEnemyUnitCount);
                CountTag(TagAlt5, GameState.Alt5TagFriendlyUnitCount, GameState.Alt5TagEnemyUnitCount);
                CountTag(TagAlt6, GameState.Alt6TagFriendlyUnitCount, GameState.Alt6TagEnemyUnitCount);

                CountTag(TagCtrl1, GameState.Ctrl1TagFriendlyUnitCount, GameState.Ctrl1TagEnemyUnitCount);
                CountTag(TagCtrl2, GameState.Ctrl2TagFriendlyUnitCount, GameState.Ctrl2TagEnemyUnitCount);
                CountTag(TagCtrl3, GameState.Ctrl3TagFriendlyUnitCount, GameState.Ctrl3TagEnemyUnitCount);
                CountTag(TagCtrl4, GameState.Ctrl4TagFriendlyUnitCount, GameState.Ctrl4TagEnemyUnitCount);
                CountTag(TagCtrl5, GameState.Ctrl5TagFriendlyUnitCount, GameState.Ctrl5TagEnemyUnitCount);
                CountTag(TagCtrl6, GameState.Ctrl6TagFriendlyUnitCount, GameState.Ctrl6TagEnemyUnitCount);

                CountTag(TagCtrlQ, GameState.CtrlQTagFriendlyUnitCount, GameState.CtrlQTagEnemyUnitCount);
                CountTag(TagCtrlW, GameState.CtrlWTagFriendlyUnitCount, GameState.CtrlWTagEnemyUnitCount);
                CountTag(TagCtrlE, GameState.CtrlETagFriendlyUnitCount, GameState.CtrlETagEnemyUnitCount);
                CountTag(TagCtrlR, GameState.CtrlRTagFriendlyUnitCount, GameState.CtrlRTagEnemyUnitCount);

                if (bFriendly)
                {
                    for (int32 EcoIdx = 0; EcoIdx < EcoTags.Num(); ++EcoIdx)
                    {
                        if (EcoTags[EcoIdx].IsValid() && MyUnit->UnitTags.HasTagExact(EcoTags[EcoIdx]))
                        {
                            ++GameState.EcoClassCounts[EcoIdx];
                        }
                    }
                }
            }
        }
    }
    
    // Game time and build queue - the two inner states that the rule teacher queries and
    // that were so far missing from the state vector. Reasoning at the fields in FGameStateData.
    if (UWorld* StateWorld = GetWorld())
    {
        GameState.GameTimeSeconds = StateWorld->GetTimeSeconds();

        // Planned, not yet finished buildings. Counted by the building class of the area -
        // exactly as CountByClassTag does with bIncludePendingAreas=true. An area whose
        // building already stands is no longer a queue and drops out via Building.
        auto CountPending = [](const FGameplayTag& T, const AUnitBase* CDO, int32& Counter)
        {
            if (T.IsValid() && CDO && CDO->UnitTags.HasTagExact(T))
            {
                ++Counter;
            }
        };

        for (TActorIterator<AWorkArea> It(StateWorld); It; ++It)
        {
            const AWorkArea* Area = *It;
            if (!IsValid(Area) || Area->Type != WorkAreaData::BuildArea) continue;
            if (Area->TeamId != SelectableTeamId) continue;
            if (Area->Building || Area->bFinalBuildingSpawned) continue;   // already built
            if (!Area->BuildingClass) continue;

            const AUnitBase* BuildingCDO = Cast<AUnitBase>(Area->BuildingClass->GetDefaultObject());
            if (!BuildingCDO) continue;

            CountPending(TagAlt1, BuildingCDO, GameState.Alt1TagPendingBuildCount);
            CountPending(TagAlt2, BuildingCDO, GameState.Alt2TagPendingBuildCount);
            CountPending(TagAlt3, BuildingCDO, GameState.Alt3TagPendingBuildCount);
            CountPending(TagAlt4, BuildingCDO, GameState.Alt4TagPendingBuildCount);
            CountPending(TagAlt5, BuildingCDO, GameState.Alt5TagPendingBuildCount);
            CountPending(TagAlt6, BuildingCDO, GameState.Alt6TagPendingBuildCount);
            CountPending(TagCtrl1, BuildingCDO, GameState.Ctrl1TagPendingBuildCount);
            CountPending(TagCtrl2, BuildingCDO, GameState.Ctrl2TagPendingBuildCount);
            CountPending(TagCtrl3, BuildingCDO, GameState.Ctrl3TagPendingBuildCount);
            CountPending(TagCtrl4, BuildingCDO, GameState.Ctrl4TagPendingBuildCount);
            CountPending(TagCtrl5, BuildingCDO, GameState.Ctrl5TagPendingBuildCount);
            CountPending(TagCtrl6, BuildingCDO, GameState.Ctrl6TagPendingBuildCount);
            CountPending(TagCtrlQ, BuildingCDO, GameState.CtrlQTagPendingBuildCount);
            CountPending(TagCtrlW, BuildingCDO, GameState.CtrlWTagPendingBuildCount);
            CountPending(TagCtrlE, BuildingCDO, GameState.CtrlETagPendingBuildCount);
            CountPending(TagCtrlR, BuildingCDO, GameState.CtrlRTagPendingBuildCount);

            for (int32 EcoIdx = 0; EcoIdx < EcoTags.Num(); ++EcoIdx)
            {
                CountPending(EcoTags[EcoIdx], BuildingCDO, GameState.EcoClassCounts[EcoIdx]);
            }
        }
    }

    // Calculate Averages
    if (NumFriendlyUnits > 0)
    {
        GameState.AverageFriendlyPosition = SumFriendlyPositions / NumFriendlyUnits;
    }
    else
    {
        GameState.AverageFriendlyPosition = FVector::ZeroVector; // Or some other default if no friendly units
    }

    if (NumEnemyUnits > 0)
    {
        GameState.AverageEnemyPosition = SumEnemyPositions / NumEnemyUnits;
    }
    else
    {
        GameState.AverageEnemyPosition = FVector::ZeroVector; // Or some other default if no enemy units
    }

    // Get Resources
    if (GameMode)
    {
        int32 MyTeamId = SelectableTeamId;
        GameState.PrimaryResource = GameMode->GetResource(MyTeamId, EResourceType::Primary);
        GameState.SecondaryResource = GameMode->GetResource(MyTeamId, EResourceType::Secondary);
        GameState.TertiaryResource = GameMode->GetResource(MyTeamId, EResourceType::Tertiary);
        GameState.RareResource = GameMode->GetResource(MyTeamId, EResourceType::Rare);
        GameState.EpicResource = GameMode->GetResource(MyTeamId, EResourceType::Epic);
        GameState.LegendaryResource = GameMode->GetResource(MyTeamId, EResourceType::Legendary);

        GameState.MaxPrimaryResource = GameMode->GetMaxResource(EResourceType::Primary, MyTeamId);
        GameState.MaxSecondaryResource = GameMode->GetMaxResource(EResourceType::Secondary, MyTeamId);
        GameState.MaxTertiaryResource = GameMode->GetMaxResource(EResourceType::Tertiary, MyTeamId);
        GameState.MaxRareResource = GameMode->GetMaxResource(EResourceType::Rare, MyTeamId);
        GameState.MaxEpicResource = GameMode->GetMaxResource(EResourceType::Epic, MyTeamId);
        GameState.MaxLegendaryResource = GameMode->GetMaxResource(EResourceType::Legendary, MyTeamId);
    }

    return GameState;
}