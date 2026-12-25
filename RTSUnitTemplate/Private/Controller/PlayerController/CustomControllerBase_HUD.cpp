// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: HUD, minimap, fog of war, unit stats popup (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // actual modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"


void ACustomControllerBase::Multi_HideEnemyWaypoints_Implementation()
{
	// Only execute for the local controller
	if (!IsLocalController())
	{
		return;
	}


	// Retrieve all waypoints from the world
	TArray<AActor*> FoundWaypoints;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AWaypoint::StaticClass(), FoundWaypoints);

	// Iterate over each waypoint
	for (AActor* Actor : FoundWaypoints)
	{
		if (AWaypoint* Waypoint = Cast<AWaypoint>(Actor))
		{
			// Hide the waypoint if its TeamId is different from our team AND it isn't neutral (TeamId == 0)
			if (Waypoint->TeamId != SelectableTeamId && Waypoint->TeamId != 0)
			{
				Waypoint->SetActorHiddenInGame(true);
			}
		}
	}
}


void ACustomControllerBase::Multi_InitFogOfWar_Implementation()
{
	for (TActorIterator<AFogActor> It(GetWorld()); It; ++It)
	{
		AFogActor* FogActor = *It;
		if (FogActor)
		{
			// We call this now to ensure all Player Controllers have their Team Ids assigned first.
			FogActor->InitializeFogPostProcess();
		}
	}
}

void ACustomControllerBase::SetFogOfWarCheatDisabled(bool bDisabled)
{
	bFogOfWarCheatDisabled = bDisabled;

	// The units follow by themselves (UUnitVisibilityProcessor reads the flag), the PostProcess
	// has to be switched here.
	for (TActorIterator<AFogActor> It(GetWorld()); It; ++It)
	{
		It->InitializeFogPostProcess();
	}

}

void ACustomControllerBase::ShowUnitStatsPopup(AUnitBase* Unit)
{
    if (!UnitStatsPopupClass || !IsValid(Unit) || !IsLocalController())
    {
        return;
    }
    if (!UnitStatsPopup)
    {
        UnitStatsPopup = CreateWidget<UUnitStatsTooltipWidget>(this, UnitStatsPopupClass);
        if (!UnitStatsPopup)
        {
            return;
        }
    }
    UnitStatsPopup->RemoveFromParent();
    UnitStatsPopup->bCloseWhenUnitGone = true;
    // Before AddToViewport: the Blueprint copies Name / TypeName / Description into its texts on Construct.
    UnitStatsPopup->SetUnit(Unit, /*bFillHeaderTexts=*/true);
    UnitStatsPopup->SetVisibility(ESlateVisibility::SelfHitTestInvisible); // children hoverable: ability icon tooltips
    if (bEnemyStatsPopupBottomLeft && Unit->TeamId != SelectableTeamId)
    {
        PlaceUnitStatsPopupBottomLeft();
    }
    else
    {
        PlaceUnitStatsPopupAtCursor();
    }
}

void ACustomControllerBase::PlaceUnitStatsPopupBottomLeft()
{
    const float Scale = FMath::Max(UWidgetLayoutLibrary::GetViewportScale(this), 0.01f);
    const FVector2D ViewSize = UWidgetLayoutLibrary::GetViewportSize(this) / Scale;
    float Left = 0.f;
    // Right of the TaggedUnitSelector (the bar on the left): its right edge on screen.
    if (const AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn()))
    {
        if (const UWidget* Selector = Camera->TaggedSelectorWidget)
        {
            const FGeometry& G = Selector->GetCachedGeometry();
            if (Selector->IsVisible() && G.GetLocalSize().X > 1.f)
            {
                FVector2D PixelPos, ViewportPos;
                USlateBlueprintLibrary::AbsoluteToViewport(this, G.LocalToAbsolute(FVector2D(G.GetLocalSize().X, 0.f)), PixelPos, ViewportPos);
                Left = ViewportPos.X;
            }
        }
    }
    SetUnitStatsPopupSlot(FVector2D(Left + EnemyStatsPopupMargin.X, ViewSize.Y - EnemyStatsPopupMargin.Y), FVector2D(0.f, 1.f));
}

void ACustomControllerBase::SetUnitStatsPopupSlot(const FVector2D& Position, const FVector2D& Alignment)
{
    // One slot write: SetPositionInViewport / SetAlignmentInViewport each reset the other while the widget is not (yet) managed by the viewport subsystem.
    UGameViewportSubsystem* ViewportSubsystem = UGameViewportSubsystem::Get(GetWorld());
    if (!ViewportSubsystem || !UnitStatsPopup)
    {
        return;
    }
    FGameViewportWidgetSlot Slot = UGameViewportSubsystem::SetWidgetSlotPosition(FGameViewportWidgetSlot(), UnitStatsPopup, Position, /*bRemoveDPIScale=*/false);
    Slot.Alignment = Alignment;
    Slot.ZOrder = 50;
    if (ViewportSubsystem->IsWidgetAdded(UnitStatsPopup))
    {
        ViewportSubsystem->SetWidgetSlot(UnitStatsPopup, Slot);
    }
    else
    {
        ViewportSubsystem->AddWidget(UnitStatsPopup, Slot);
    }
}

void ACustomControllerBase::PlaceUnitStatsPopupAtCursor()
{
    // Next to the cursor, on the side with more room.
    const FVector2D Mouse = UWidgetLayoutLibrary::GetMousePositionOnViewport(this);
    const FVector2D ViewSize = UWidgetLayoutLibrary::GetViewportSize(this) / FMath::Max(UWidgetLayoutLibrary::GetViewportScale(this), 0.01f);
    const bool bLeft = Mouse.X > ViewSize.X * 0.6f;
    const bool bUp = Mouse.Y > ViewSize.Y * 0.5f;
    SetUnitStatsPopupSlot(Mouse + FVector2D(bLeft ? -24.f : 24.f, bUp ? -24.f : 24.f), FVector2D(bLeft ? 1.f : 0.f, bUp ? 1.f : 0.f));
}

UUnitStatsTooltipWidget* ACustomControllerBase::ShowUnitStatsPopupForSnapshot(TSubclassOf<AUnitBase> UnitClass, const FUnitStatsValues& Values, AActor* PreviewSource)
{
    if (!UnitStatsPopupClass || !IsLocalController())
    {
        return nullptr;
    }
    if (!UnitStatsPopup)
    {
        UnitStatsPopup = CreateWidget<UUnitStatsTooltipWidget>(this, UnitStatsPopupClass);
        if (!UnitStatsPopup)
        {
            return nullptr;
        }
    }
    UnitStatsPopup->RemoveFromParent();
    UnitStatsPopup->bCloseWhenUnitGone = true;
    UnitStatsPopup->SetStatsSnapshot(UnitClass, Values, PreviewSource, /*bFillHeaderTexts=*/true);
    UnitStatsPopup->SetVisibility(ESlateVisibility::SelfHitTestInvisible); // children hoverable: ability icon tooltips
    PlaceUnitStatsPopupAtCursor();
    return UnitStatsPopup;
}

void ACustomControllerBase::HideUnitStatsPopup()
{
    if (UnitStatsPopup)
    {
        UnitStatsPopup->RemoveFromParent();
    }
}

void ACustomControllerBase::ReportUnderAttack(const FVector& Location)
{
    UWorld* World = GetWorld();
    if (!bEnableUnderAttackAlerts || !World || !IsLocalController())
    {
        return;
    }
    const double Now = World->GetTimeSeconds();
    MinimapAttackAlerts.RemoveAll([&](const FMinimapAttackAlert& A) { return Now - A.StartTime > UnderAttackAlertDuration; });
    RecentAttackAlerts.RemoveAll([&](const TPair<FVector, double>& A) { return Now - A.Value > UnderAttackAlertCooldown; });
    for (const TPair<FVector, double>& Recent : RecentAttackAlerts)
    {
        if (FVector::DistSquared2D(Recent.Key, Location) < FMath::Square(UnderAttackAlertRadius))
        {
            return;
        }
    }
    RecentAttackAlerts.Emplace(Location, Now);

    FMinimapAttackAlert& Alert = MinimapAttackAlerts.AddDefaulted_GetRef();
    Alert.Location = Location;
    Alert.StartTime = Now;
    Alert.Id = NextAttackAlertId++;
    FVector2D Screen;
    int32 ViewX = 0, ViewY = 0;
    GetViewportSize(ViewX, ViewY);
    Alert.bOnScreen = ProjectWorldLocationToScreen(Location, Screen, true)
        && Screen.X >= 0.f && Screen.Y >= 0.f && Screen.X <= ViewX && Screen.Y <= ViewY;
}

void ACustomControllerBase::UpdateFogMaskWithCircles(const TArray<FMassEntityHandle>& Entities)
{
    UWorld* World = GetWorld();
    if (!ensure(World)) return;

    // Prepare three parallel arrays
    TArray<FVector_NetQuantize> Positions;
    TArray<float>               WorldRadii;
    TArray<uint8>               UnitTeamIds;

    if (UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>())
    {
        FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();

        for (const FMassEntityHandle& E : Entities)
        {
            if (!EM.IsEntityValid(E))
                continue;

            const FTransformFragment*               TF       = EM.GetFragmentDataPtr<FTransformFragment>(E);
            const FMassCombatStatsFragment*         StateFrag= EM.GetFragmentDataPtr<FMassCombatStatsFragment>(E);
            const FMassAIStateFragment*             AI       = EM.GetFragmentDataPtr<FMassAIStateFragment>(E);
            const FMassAgentCharacteristicsFragment* CharFrag = EM.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(E);

            if (!TF || !StateFrag || !CharFrag)
                continue;

            // skip dead/despawned (if AI state is present)
            if (AI && StateFrag->Health <= 0.f && AI->StateTimer >= CharFrag->DespawnTime)
                continue;

                // 1) world‐loc
                Positions.Add(FVector_NetQuantize(TF->GetTransform().GetLocation()));
                // 2) world‐space sight radius
                WorldRadii.Add(StateFrag->SightRadius);
                // 3) unit’s team
                UnitTeamIds.Add(StateFrag->TeamId);
        }
    }
	
    for (TActorIterator<AFogActor> It(World); It; ++It)
    {
        // Whoever gets their mask from outside wants to know nothing of the living units.
        // Without this line two sources write alternately into the same mask - see
        // AFogActor::bExternalFogSource.
        if (It->bExternalFogSource)
        {
            continue;
        }

        It->UpdateFogMaskWithCircles_Local(Positions, WorldRadii, UnitTeamIds);
    }
}

void ACustomControllerBase::UpdateMinimap(const TArray<FMassEntityHandle>& Entities)
{
	if (bStopMinimapSearch) return;

	UWorld* World = GetWorld();
	if (!ensure(World)) return;

	// --- Search/cache logic ---
	if (CachedMinimapActor)
	{
		if (CachedMinimapActor->TeamId != SelectableTeamId)
		{
			CachedMinimapActor = nullptr;
		}
	}

	if (!CachedMinimapActor)
	{
		for (TActorIterator<AMinimapActor> It(World); It; ++It)
		{
			if (It->TeamId == SelectableTeamId)
			{
				CachedMinimapActor = *It;
				break;
			}
		}

		if (!CachedMinimapActor)
		{
			if (World->GetTimeSeconds() > MinimapSearchEndTime)
			{
				bStopMinimapSearch = true;
			}
			return;
		}
	}

	// Prepare the arrays.
	TArray<AActor*>             ActorRefs;
	TArray<FVector_NetQuantize> Positions;
	TArray<float>               UnitRadii;
	TArray<float>               FogRadii;
	TArray<uint8>               UnitTeamIds;

	if (UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>())
	{
		FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();

		for (const FMassEntityHandle& E : Entities)
		{
			if (!EM.IsEntityValid(E)) continue;

			// Fetch all necessary fragments
			FMassActorFragment* ActorFrag = EM.GetFragmentDataPtr<FMassActorFragment>(E);
			const FTransformFragment* TF = EM.GetFragmentDataPtr<FTransformFragment>(E);
			const FMassCombatStatsFragment* StateFrag = EM.GetFragmentDataPtr<FMassCombatStatsFragment>(E);
			
			// We need the actor and the base data
			if (!ActorFrag || !TF || !StateFrag) continue;

			AActor* Actor = ActorFrag->GetMutable();
			if (!Actor) continue;

			float MinimapRadius = 150.f;
			bool bIsValidForMinimap = false;

			if (AUnitBase* Unit = Cast<AUnitBase>(Actor))
			{
				const FMassAIStateFragment* AI = EM.GetFragmentDataPtr<FMassAIStateFragment>(E);
				const FMassAgentCharacteristicsFragment* CharFrag = EM.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(E);
				
				if (AI && CharFrag)
				{
					if (StateFrag->Health <= 0.f && AI->StateTimer >= CharFrag->DespawnTime) continue;
				}

				if (Unit->GetCapsuleComponent())
				{
					MinimapRadius = Unit->GetCapsuleComponent()->GetScaledCapsuleRadius() * 3.f;
				}
				bIsValidForMinimap = true;
			}
			else if (AEffectArea* Area = Cast<AEffectArea>(Actor))
			{
				MinimapRadius = Area->BaseRadius;
				
				// If present, use the current radius from the ImpactFragment
				if (const FEffectAreaImpactFragment* ImpactFrag = EM.GetFragmentDataPtr<FEffectAreaImpactFragment>(E))
				{
					MinimapRadius = ImpactFrag->CurrentRadius;
				}
				bIsValidForMinimap = true;
			}

			if (bIsValidForMinimap)
			{
				ActorRefs.Add(Actor);
				Positions.Add(FVector_NetQuantize(TF->GetTransform().GetLocation()));
				UnitRadii.Add(MinimapRadius);
				FogRadii.Add(StateFrag->SightRadius);
				UnitTeamIds.Add(StateFrag->TeamId);
			}
		}
	}

	// Use the cache
	if (CachedMinimapActor)
	{
		CachedMinimapActor->UpdateMinimap_Local(ActorRefs, Positions, UnitRadii, FogRadii, UnitTeamIds);
	}
}



void ACustomControllerBase::Multi_SetupPlayerMiniMap_Implementation()
{
	
	if (!CameraBase)
	{
		return;
	}

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);
	if (!ExtendedCameraBase)
	{
		return;
	}
	
	if (ExtendedCameraBase->Minimap)
	{
		ExtendedCameraBase->Minimap->InitializeForTeam(SelectableTeamId);
	}
	else
	{
	}
}

// === Client mirror helpers ===

void ACustomControllerBase::ShowFriendlyHealthbars()
{
	if (UWorld* World = GetWorld())
	{
		LastHealthBarPingTime = World->GetTimeSeconds();
	}
}


void ACustomControllerBase::Client_InitializeMainHUD_Implementation()
{
	if (!IsLocalController()) return;

	if (MainHUDs.Num() > 0)
	{
		TSubclassOf<UUserWidget> HUDClass = nullptr;
		if (MainHUDs.IsValidIndex(SelectableTeamId) && MainHUDs[SelectableTeamId])
		{
			HUDClass = MainHUDs[SelectableTeamId];
		}
		else if (MainHUDs[0])
		{
			HUDClass = MainHUDs[0];
		}

		if (HUDClass)
		{
			MainHUDInstance = CreateWidget<UUserWidget>(this, HUDClass);
			if (MainHUDInstance)
			{
				MainHUDInstance->AddToViewport();
			}
		}
	}

	MainHUDRetryCount = 0;
	GetWorldTimerManager().SetTimer(MainHUDRetryTimerHandle, this, &ACustomControllerBase::Retry_InitializeMainHUD, 0.5f, true);
}

void ACustomControllerBase::Retry_InitializeMainHUD()
{
	AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn());
	if (Camera)
	{
		bool bAllSuccess = true;
		bAllSuccess &= Camera->InitUnitSelectorWidgetController(this);
		bAllSuccess &= Camera->InitTaggedSelectorWidgetController(this);
		bAllSuccess &= Camera->InitAbiltiyChooserWidgetController(this);
		bAllSuccess &= Camera->InitializeWinConditionDisplay();
		bAllSuccess &= Camera->SetupResourceWidget(this);

		if (bAllSuccess)
		{
			Camera->TabMode = 1;
			Camera->UpdateTabModeUI();
			GetWorldTimerManager().ClearTimer(MainHUDRetryTimerHandle);
			return;
		}
	}

	MainHUDRetryCount++;
	if (MainHUDRetryCount >= 5)
	{
		if (Camera)
		{
			Camera->TabMode = 1;
			Camera->UpdateTabModeUI();
		}
		GetWorldTimerManager().ClearTimer(MainHUDRetryTimerHandle);
	}
}
