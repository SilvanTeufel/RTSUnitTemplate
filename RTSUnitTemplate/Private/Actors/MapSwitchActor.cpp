// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/MapSwitchActor.h"
#include "Core/RTSLog.h"
#include "System/GameSaveSubsystem.h"
#include "Components/CapsuleComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Blueprint/UserWidget.h"
#include "Widgets/MapMarkerWidget.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Widgets/MapSwitchWidget.h" // Include the widget header
#include "Kismet/GameplayStatics.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "System/MapSwitchSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "TimerManager.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarMapSwitchDiag(
	TEXT("rts.mapswitch.diag"),
	0,
	TEXT("1 = meldet alle 5 s, ob Einheiten am Knoten stehen, ueberlappen und zur Mannschaft des Spielers gehoeren."),
	ECVF_Default);


#define LOCTEXT_NAMESPACE "MapSwitchActor"

#include "Net/UnrealNetwork.h"

void AMapSwitchActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(AMapSwitchActor, bIsEnabled);
    DOREPLIFETIME(AMapSwitchActor, CenterPoint);
    DOREPLIFETIME(AMapSwitchActor, RotationRadius);
    DOREPLIFETIME(AMapSwitchActor, RotationSpeed);
    DOREPLIFETIME(AMapSwitchActor, CurrentAngle);
}

AMapSwitchActor::AMapSwitchActor()
{
    PrimaryActorTick.bCanEverTick = true;

    OverlapCapsule = CreateDefaultSubobject<UCapsuleComponent>(TEXT("OverlapCapsule"));
    RootComponent = OverlapCapsule;
    OverlapCapsule->SetCapsuleHalfHeight(90.0f);
    OverlapCapsule->SetCapsuleRadius(45.0f);

    MarkerWidgetComponent = CreateDefaultSubobject<UWidgetComponent>(TEXT("MarkerWidgetComponent"));
    MarkerWidgetComponent->SetupAttachment(RootComponent);
    MarkerWidgetComponent->SetWidgetSpace(EWidgetSpace::World);
    MarkerWidgetComponent->SetDrawAtDesiredSize(true);
    MarkerWidgetComponent->SetRelativeLocation(FVector(0.f, 0.f, 150.f));

    bReplicates = true;
    SetReplicateMovement(true);

    MarkerDisplayText = LOCTEXT("DefaultMarkerName", "Default Marker Name");
}

FName AMapSwitchActor::GetDestinationSwitchTagToEnable() const
{
    return DestinationSwitchTagToEnable;
}

void AMapSwitchActor::BuildDestinationStates(TArray<FMapSwitchDestinationState>& OutStates) const
{
    OutStates.Reset();

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    // Unlock state hangs off the map this actor stands in - exactly where
    // AWinLoseConfigActor::DestinationSwitchTagToEnable writes it on a win.
    const FString CurrentLevelName = UGameplayStatics::GetCurrentLevelName(World, /*bRemovePrefixString*/ true);
    const UMapSwitchSubsystem* Subsystem = nullptr;
    if (const UGameInstance* GI = World->GetGameInstance())
    {
        Subsystem = GI->GetSubsystem<UMapSwitchSubsystem>();
    }

    if (Destinations.Num() == 0)
    {
        // Legacy: emit the single-target fields as exactly one entry, so the five planets that
        // were already authored behave no differently than before.
        FMapSwitchDestinationState Legacy;
        Legacy.MapLongPackageName = TargetMap.IsNull() ? FString() : TargetMap.ToSoftObjectPath().GetLongPackageName();
        Legacy.DisplayName = LevelDisplayName;
        Legacy.DestinationSwitchTagToEnable = DestinationSwitchTagToEnable;
        Legacy.bUnlocked = bIsEnabled;
        OutStates.Add(Legacy);
        return;
    }

    for (const FMapSwitchDestination& Entry : Destinations)
    {
        if (Entry.TargetMap.IsNull())
        {
            continue;
        }

        FMapSwitchDestinationState State;
        State.MapLongPackageName = Entry.TargetMap.ToSoftObjectPath().GetLongPackageName();
        State.DisplayName = Entry.LevelDisplayName;
        State.DestinationSwitchTagToEnable = Entry.DestinationSwitchTagToEnable;

        if (Entry.bUnlockedByDefault || Entry.RequiredSwitchTag == NAME_None)
        {
            State.bUnlocked = true;
        }
        else if (Subsystem)
        {
            State.bUnlocked = Subsystem->IsSwitchEnabledForMap(CurrentLevelName, Entry.RequiredSwitchTag);
        }

        // bIsEnabled still gates the whole actor. A planet the player cannot see must not hand
        // out a level, even when one of its rows would be open on its own.
        State.bUnlocked = State.bUnlocked && bIsEnabled;

        OutStates.Add(State);
    }
}

void AMapSwitchActor::ApplyTravelUnlocks(const FString& TargetMapLongPackageName, FName DestinationTag)
{
    UWorld* World = GetWorld();
    UGameInstance* GI = World ? World->GetGameInstance() : nullptr;
    UMapSwitchSubsystem* Subsystem = GI ? GI->GetSubsystem<UMapSwitchSubsystem>() : nullptr;
    if (!Subsystem)
    {
        return;
    }

    bool bSomethingUnlocked = false;

    if (DestinationTag != NAME_None && !TargetMapLongPackageName.IsEmpty())
    {
        Subsystem->MarkSwitchEnabledForMap(TargetMapLongPackageName, DestinationTag);
        bSomethingUnlocked = true;
    }

    // See UnlockOnMap: the same visit can additionally open a door on ANOTHER map -
    // typically the star map from which one later wants to come back here.
    // A tag is always read against the map on which the asking actor stands; target and
    // reader are different maps here, which is why DestinationTag alone is not enough.
    if (!UnlockOnMap.IsNull() && UnlockSwitchTag != NAME_None)
    {
        const FString UnlockMapName = UnlockOnMap.ToSoftObjectPath().GetLongPackageName();
        Subsystem->MarkSwitchEnabledForMap(UnlockMapName, UnlockSwitchTag);
        bSomethingUnlocked = true;
    }

    // Save immediately. MarkSwitchEnabledForMap only writes to memory; without this step
    // the unlock was gone after quitting the game because it would only have been written with the next
    // full SaveCurrentGame.
    if (bSomethingUnlocked)
    {
        if (UGameSaveSubsystem* SaveSub = GI->GetSubsystem<UGameSaveSubsystem>())
        {
            SaveSub->PersistUnlocksToLatestSave();
        }
    }
}

void AMapSwitchActor::TravelToDestination(const FMapSwitchDestinationState& State)
{
    if (!State.bUnlocked || State.MapLongPackageName.IsEmpty())
    {
        return;
    }

    ApplyTravelUnlocks(State.MapLongPackageName, State.DestinationSwitchTagToEnable);

    StartMapSwitch();

    if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(UGameplayStatics::GetPlayerController(GetWorld(), 0)))
    {
        PC->Server_TravelToMap(State.MapLongPackageName, State.DestinationSwitchTagToEnable);
    }

    CloseWidget();
}

void AMapSwitchActor::BeginPlay()
{
    Super::BeginPlay();

    // 1. Initial value from the capsule (default)
    CachedMinimapRadius = OverlapCapsule ? OverlapCapsule->GetScaledCapsuleRadius() : 45.f;

    // 2. Look for a StaticMesh (preferred, if assigned in the Blueprint)
    if (const UStaticMeshComponent* MeshComp = FindComponentByClass<UStaticMeshComponent>())
    {
        if (MeshComp->GetStaticMesh())
        {
            // Uses the sphere radius of the mesh bounds as visual representation
            CachedMinimapRadius = MeshComp->Bounds.SphereRadius;
        }
    }

    // Safety fallback
    if (CachedMinimapRadius <= 0.f) CachedMinimapRadius = 45.f;
    
    OverlapCapsule->OnComponentBeginOverlap.AddDynamic(this, &AMapSwitchActor::OnOverlapBegin);
    OverlapCapsule->OnComponentEndOverlap.AddDynamic(this, &AMapSwitchActor::OnOverlapEnd);
    
    if(UMapMarkerWidget* MarkerWidget = Cast<UMapMarkerWidget>(MarkerWidgetComponent->GetUserWidgetObject()))
    {
        MarkerWidget->SetMarkerText(MarkerDisplayText);
    }
    
    if (HasAuthority() && SwitchTag != NAME_None)
    {
        if (UWorld* World = GetWorld())
        {
            if (UGameInstance* GI = World->GetGameInstance())
            {
                if (UMapSwitchSubsystem* Subsystem = GI->GetSubsystem<UMapSwitchSubsystem>())
                {
                    const FString CurrentLevelName = UGameplayStatics::GetCurrentLevelName(World, /*bRemovePrefixString*/ true);
                    const bool bWasEnabled = Subsystem->IsSwitchEnabledForMap(CurrentLevelName, SwitchTag);
                    if (bWasEnabled)
                    {
                        bIsEnabled = true;
                    }
                }
            }
        }
    }


    if (HasAuthority() && !FMath::IsNearlyZero(RotationSpeed))
    {
        CurrentAngle = FMath::RandRange(0.f, 2.f * PI);
    }

    if (!FMath::IsNearlyZero(RotationSpeed))
    {
        FVector NewLocation = CenterPoint;
        NewLocation.X += RotationRadius * FMath::Cos(CurrentAngle);
        NewLocation.Y += RotationRadius * FMath::Sin(CurrentAngle);

        SetActorLocation(NewLocation);
    }
}


void AMapSwitchActor::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);

    // Check proximity ourselves instead of waiting for overlap events.
    //
    // The hero is searched via TActorIterator instead of waiting for overlaps.
    //
    // The capsule of the vast majority of units is disabled - since 21.09.2026 directly in the
    // Blueprint, no longer via runtime code. Only the directly controlled units carry
    // QueryOnly. A disabled capsule generates no overlap - the node therefore never
    // sees such units.
    //
    // Measured on Level_3a: four own units in the node, the front one with 2 uu
    // height difference right inside it, capsule NoCollision, "overlaps according to actor 0" - and the
    // node kept reporting over many ticks exactly ONE overlapper, namely the one that
    // had happened to be swept over when the node was moved.
    //
    // The hero exception does not apply there either, because the PLACED unit does not carry the tag
    // Character.CameraUnit at all (the Blueprint does, the instance does not). That could
    // be added per map - but then the portal still depends on every map setting this
    // tag correctly, and normal units could never trigger it. The distance test here
    // is independent of tags, collision and movement type.
    //
    // Cost: one pass over the units per node every quarter second. The node is a
    // single actor per destination, not a component of every unit.
    if (OverlapCapsule)
    {
        OverlapRecheckTime += DeltaTime;
        if (OverlapRecheckTime >= OverlapRecheckInterval)
        {
            OverlapRecheckTime = 0.f;
            CheckUnitsInRange();
        }
    }

    // DIAGNOSTIC (stays until cancelled), switchable via rts.mapswitch.diag 1.
    //
    // The node does not trigger on some maps. There are exactly three possible places, and
    // this line separates them: does any unit get close enough at all, does the capsule report
    // it as an overlap, and does its team match the player's.
    if (CVarMapSwitchDiag.GetValueOnGameThread() != 0)
    {
        MapSwitchDiagTime += DeltaTime;
        if (MapSwitchDiagTime >= 5.f)
        {
            MapSwitchDiagTime = 0.f;

            const float Range = OverlapCapsule ? OverlapCapsule->GetScaledCapsuleRadius() + 400.f : 400.f;
            const FVector HereLocation = GetActorLocation();

            int32 NearCount = 0;
            int32 NearOwnTeamCount = 0;
            FString Example;
            int32 PlayerTeam = -1;
            if (const APlayerController* PC = UGameplayStatics::GetPlayerController(GetWorld(), 0))
            {
                if (const ACustomControllerBase* CPC = Cast<ACustomControllerBase>(PC))
                {
                    PlayerTeam = CPC->SelectableTeamId;
                }
            }

            for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
            {
                const FVector D = It->GetActorLocation() - HereLocation;
                if (FVector2D(D.X, D.Y).Size() > Range)
                {
                    continue;
                }
                ++NearCount;
                if (It->TeamId == PlayerTeam) ++NearOwnTeamCount;
                if (Example.IsEmpty())
                {
                    // Why a unit is not listed as an overlap has exactly two
                    // possible reasons: its capsule is disabled, or the engine's bookkeeping
                    // does not know it. Both are shown side by side here.
                    const UCapsuleComponent* CapsuleComp = It->GetCapsuleComponent();
                    Example = FString::Printf(TEXT("%s (Team %d, dZ %.0f, Kapsel %s, ueberlappt laut Aktor %d, Tags %s)"),
                        *It->GetName(), It->TeamId, D.Z,
                        CapsuleComp ? *UEnum::GetValueAsString(CapsuleComp->GetCollisionEnabled()) : TEXT("keine"),
                        IsOverlappingActor(*It) ? 1 : 0,
                        *It->UnitTags.ToStringSimple());
                }
            }

            TArray<AActor*> Overlapping;
            if (OverlapCapsule)
            {
                OverlapCapsule->GetOverlappingActors(Overlapping, AUnitBase::StaticClass());
            }


            // rts.mapswitch.diag 2 places ONE own unit on the node once.
            //
            // Without a mouse nobody walks there, and without someone in front of it one cannot
            // tell whether the node is broken or just never entered. The jump
            // answers exactly this question; it only happens on explicit request.
            if (CVarMapSwitchDiag.GetValueOnGameThread() >= 2 && !bDiagTeleportDone && PlayerTeam >= 0)
            {
                for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
                {
                    if (It->TeamId != PlayerTeam)
                    {
                        continue;
                    }
                    bDiagTeleportDone = true;

                    // Deliberately the NODE moves, not the unit: units are under
                    // Mass control, a SetActorLocation on them is overwritten again in the next
                    // frame (measured: five seconds later it stood at the old
                    // place again). The node belongs to nobody and stays where it is put.
                    const FVector GoalLocation = It->GetActorLocation();
                    SetActorLocation(GoalLocation, false, nullptr, ETeleportType::TeleportPhysics);
                    if (OverlapCapsule)
                    {
                        OverlapCapsule->UpdateOverlaps();
                    }
                    break;
                }
                if (!bDiagTeleportDone)
                {
                    bDiagTeleportDone = true;
                }
            }
        }
    }

    if (!FMath::IsNearlyZero(RotationSpeed))
    {
        CurrentAngle += RotationSpeed * DeltaTime * (PI / 180.f);

        FVector NewLocation = CenterPoint;
        NewLocation.X += RotationRadius * FMath::Cos(CurrentAngle);
        NewLocation.Y += RotationRadius * FMath::Sin(CurrentAngle);

        SetActorLocation(NewLocation);
    }
}
void AMapSwitchActor::CheckUnitsInRange()
{
    UWorld* World = GetWorld();
    if (!World || !OverlapCapsule)
    {
        return;
    }

    const FVector Center = OverlapCapsule->GetComponentLocation();
    const float Radius = OverlapCapsule->GetScaledCapsuleRadius();
    const float HalfHeight = OverlapCapsule->GetScaledCapsuleHalfHeight();

    TSet<TWeakObjectPtr<AUnitBase>> NowSeconds;

    for (TActorIterator<AUnitBase> It(World); It; ++It)
    {
        AUnitBase* Unit = *It;
        if (!IsValid(Unit))
        {
            continue;
        }

        // Selection happens via COLLISION, not via a tag.
        //
        // User requirement from 21.09.2026: "It should trigger for every unit, but collision is only
        // switched on for some." So the same place decides about the portal that
        // otherwise decides about collision - a unit with a
        // disabled capsule triggers nothing, and one that has it triggers. If the
        // collision rules change, the portal behavior follows by itself.
        //
        // Why check ourselves at all instead of waiting for overlaps: the pose of the
        // units is set by Mass without the engine's overlap bookkeeping running along.
        // Measured on Level_3a, the hero stood with 2 uu height difference right in the
        // node and was never listed as an overlap over many ticks.
        const UCapsuleComponent* Capsule = Unit->GetCapsuleComponent();
        if (!Capsule || Capsule->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
        {
            continue;
        }

        // Same shape as the capsule: horizontally the radius, vertically the half height.
        const FVector D = Unit->GetActorLocation() - Center;
        if (FVector2D(D.X, D.Y).SizeSquared() > FMath::Square(Radius) || FMath::Abs(D.Z) > HalfHeight)
        {
            continue;
        }

        NowSeconds.Add(Unit);
        if (!UnitsInRange.Contains(Unit))
        {
            OnOverlapBegin(OverlapCapsule, Unit, nullptr, 0, false, FHitResult());
        }
    }

    for (const TWeakObjectPtr<AUnitBase>& PreviousValue : UnitsInRange)
    {
        if (PreviousValue.IsValid() && !NowSeconds.Contains(PreviousValue))
        {
            OnOverlapEnd(OverlapCapsule, PreviousValue.Get(), nullptr, 0);
        }
    }

    UnitsInRange = MoveTemp(NowSeconds);
}

void AMapSwitchActor::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
    AUnitBase* Unit = Cast<AUnitBase>(OtherActor);

    // DIAGNOSTIC (stays until cancelled): reports EVERY overlap including the reason at which it
    // may fail. The three exits below all look the same from outside.
    if (CVarMapSwitchDiag.GetValueOnGameThread() != 0)
    {
        // Report the COMPONENT too, not just the actor: with the capsule disabled the
        // overlap must come from another component, and without its name one searches for it
        // through the whole component list.
    }

    if (!Unit)
    {
        return;
    }

    APlayerController* LocalPC = UGameplayStatics::GetPlayerController(GetWorld(), 0);
    if (!LocalPC)
    {
        return;
    }

    ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(LocalPC);
    if (!CustomPC)
    {
        return;
    }


    if (Unit->TeamId == CustomPC->SelectableTeamId)
    {
        if (WidgetCloseTimerHandle.IsValid())
        {
            GetWorldTimerManager().ClearTimer(WidgetCloseTimerHandle);
        }

        if (MapSwitchWidgetClass && !ActiveWidget)
        {
            ActiveWidget = CreateWidget<UMapSwitchWidget>(LocalPC, MapSwitchWidgetClass);
            if (ActiveWidget)
            {
                TArray<FMapSwitchDestinationState> States;
                BuildDestinationStates(States);

                // A list only pays off from two destinations up; with one it stays the familiar
                // yes/no dialog, so the four existing planets look exactly as they did.
                if (States.Num() > 1 && ActiveWidget->SupportsDestinationList())
                {
                    ActiveWidget->InitializeWidgetWithDestinations(States, this);
                }
                else
                {
                    FString MapToTravel = TargetMap.IsNull() ? "" : TargetMap.ToSoftObjectPath().GetLongPackageName();
                    FText Caption = LevelDisplayName;
                    bool bOpen = bIsEnabled;
                    if (States.Num() == 1)
                    {
                        MapToTravel = States[0].MapLongPackageName;
                        Caption = States[0].DisplayName;
                        bOpen = States[0].bUnlocked;
                    }
                    ActiveWidget->InitializeWidget(MapToTravel, this, bOpen, Caption);
                }
                ActiveWidget->AddToViewport();

                if (ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(LocalPC))
                {
                    CameraPC->bIsCameraMovementHaltedByUI = true;
                }
            }
        }
    }
}

void AMapSwitchActor::OnOverlapEnd(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex)
{
    AUnitBase* Unit = Cast<AUnitBase>(OtherActor);
    if (!Unit) return;

    APlayerController* LocalPC = UGameplayStatics::GetPlayerController(GetWorld(), 0);
    if (!LocalPC) return;

    ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(LocalPC);
    if (!CustomPC)
    {
        return;
    }

    if (Unit->TeamId == CustomPC->SelectableTeamId)
    {
        if (ActiveWidget)
        {
            GetWorldTimerManager().SetTimer(WidgetCloseTimerHandle, this, &AMapSwitchActor::CloseWidget, 5.0f, false);
        }
    }
}

void AMapSwitchActor::CloseWidget()
{
    if (WidgetCloseTimerHandle.IsValid())
    {
        GetWorldTimerManager().ClearTimer(WidgetCloseTimerHandle);
    }

    if (ActiveWidget)
    {
        ActiveWidget->RemoveFromParent();
        ActiveWidget = nullptr;
    }

    APlayerController* LocalPC = UGameplayStatics::GetPlayerController(GetWorld(), 0);
    if (ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(LocalPC))
    {
        CameraPC->bIsCameraMovementHaltedByUI = false;
    }
}