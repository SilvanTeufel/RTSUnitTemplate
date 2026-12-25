// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MapSwitchActor.generated.h"

class UCapsuleComponent;
class UUserWidget;
class AUnitBase;
class UMapSwitchWidget;
class UWidgetComponent;

/**
 * One level a switch actor can send the player to.
 *
 * A planet used to carry exactly one destination, which meant a second mission on the same planet
 * needed a second actor sitting inside the first one. Authoring several entries here keeps one
 * marker per planet and lets the missions unlock over the course of the campaign.
 */
USTRUCT(BlueprintType)
struct FMapSwitchDestination
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    TSoftObjectPtr<UWorld> TargetMap;

    /** Shown on the button. Empty falls back to the map's file name. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FText LevelDisplayName;

    /** Tag switched on for the TARGET map once this entry has been travelled to. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FName DestinationSwitchTagToEnable;

    /**
     * Gate. The entry stays greyed out until this tag is enabled for the map the actor stands in.
     * The tag is set by the WinLoseConfigActor of whichever level unlocks this one - see
     * AWinLoseConfigActor::DestinationSwitchTagToEnable. None means "playable from the start".
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FName RequiredSwitchTag;

    /** Ignores RequiredSwitchTag and is always offered. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    bool bUnlockedByDefault = false;
};

/** A destination plus the answer to "may the player go there right now?". Handed to the widget. */
USTRUCT(BlueprintType)
struct FMapSwitchDestinationState
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
    FString MapLongPackageName;

    UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
    FText DisplayName;

    UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
    FName DestinationSwitchTagToEnable;

    UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
    bool bUnlocked = false;
};

UCLASS()
class RTSUNITTEMPLATE_API AMapSwitchActor : public AActor
{
    GENERATED_BODY()

public:
    AMapSwitchActor();

    virtual void Tick(float DeltaTime) override;
    
    UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
    FName GetDestinationSwitchTagToEnable() const;

    UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
    void StartMapSwitch();

    UFUNCTION()
    void CloseWidget();

    float GetMinimapRadius() const { return CachedMinimapRadius; }

    /**
     * Every destination this actor offers, each with its unlock state resolved against the
     * MapSwitchSubsystem. When Destinations is empty the legacy single-target fields are wrapped
     * into one entry, so actors authored before this existed behave exactly as before.
     */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void BuildDestinationStates(TArray<FMapSwitchDestinationState>& OutStates) const;

    /** Travels to one of the entries from BuildDestinationStates. Ignores locked entries. */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void TravelToDestination(const FMapSwitchDestinationState& State);

    /**
     * Set all unlocks of this run and save immediately.
     *
     * ONE place for BOTH travel paths. The reason: an actor with only one destination falls back to the
     * old yes/no dialog (see OpenWidget), and its UMapSwitchWidget::OnYesClicked
     * did not know UnlockOnMap. The cave entrance on Level_3a has exactly one destination - so
     * 'BossMantis' was never set for the star map and the second destination of Planet C
     * stayed permanently locked although both sides were configured correctly.
     *
     * Saving happens here too: MarkSwitchEnabledForMap only writes to memory, and without
     * a subsequent SaveCurrentGame the unlock was gone after quitting.
     *
     * @param TargetMapLongPackageName Target map for which DestinationTag applies.
     * @param DestinationTag           Tag for the target map. None = none.
     */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void ApplyTravelUnlocks(const FString& TargetMapLongPackageName, FName DestinationTag);

protected:
    virtual void BeginPlay() override;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
    UCapsuleComponent* OverlapCapsule;

    /**
     * Interval between two overlap checks in seconds.
     *
     * The node is not a reaction test - a quarter of a second is not perceptible when entering a
     * portal and costs many times less than one check per frame.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    float OverlapRecheckInterval = 0.25f;

    float OverlapRecheckTime = 0.f;

    /** Who was in the node at the last pass - entries and exits are derived from this. */
    TSet<TWeakObjectPtr<class AUnitBase>> UnitsInRange;

    /** Searches the units in the node and reports entries and exits. */
    void CheckUnitsInRange();

    /** Timer of the diagnostic from rts.mapswitch.diag. */
    float MapSwitchDiagTime = 0.f;

    /** The diagnostic jump from rts.mapswitch.diag 2 happens exactly once. */
    bool bDiagTeleportDone = false;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
    UWidgetComponent* MarkerWidgetComponent;

    UPROPERTY()
    float CachedMinimapRadius = 45.f;

    UPROPERTY(EditAnywhere, Category = "UI")
    TSubclassOf<UMapSwitchWidget> MapSwitchWidgetClass;

    UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
    TSoftObjectPtr<UWorld> TargetMap;

    /**
     * Several levels behind one marker. Leave empty to keep using TargetMap / LevelDisplayName /
     * DestinationSwitchTagToEnable above; filling it in takes over completely.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    TArray<FMapSwitchDestination> Destinations;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FName SwitchTag;
    
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FName DestinationSwitchTagToEnable;

    /**
     * Additional unlock on ANOTHER map.
     *
     * DestinationSwitchTagToEnable always writes the tag for the TARGET map
     * (MarkSwitchEnabledForMap with State.MapLongPackageName). A tag is however read against the
     * map the asking actor stands on (IsSwitchEnabledForMap with CurrentLevelName).
     * The two only meet when target and reader are the same map.
     *
     * Measured on 21.09.2026: the cave entrance on Level_3a unlocks for Level_3b, but the
     * planet Mandible reads against SolarSystem - the boss destination therefore stayed permanently
     * locked. With these two fields the tag can be set where it is needed.
     *
     * Left empty, nothing changes.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    TSoftObjectPtr<UWorld> UnlockOnMap;

    /** The tag unlocked on UnlockOnMap. See there. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    FName UnlockSwitchTag;

    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

    UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    bool bIsEnabled = true;

    UPROPERTY(EditAnywhere, Category = "UI")
    FText MarkerDisplayText;

    // Optional display name for the target level, shown in the map-switch widget instead of the map's
    // file name. Leave empty to fall back to the level file name (FPaths::GetBaseFilename).
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UI")
    FText LevelDisplayName;

    // Optional: the whole question of the yes/no dialog (e.g. a story line in the Prologue) instead of
    // "Do you want to switch to map '<name>'?". Only for an open (allowed) travel.
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UI", meta = (MultiLine = true))
    FText DialogQuestion;

public:
    const FText& GetDialogQuestion() const { return DialogQuestion; }

protected:
    
    UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (MakeEditWidget = true))
    FVector CenterPoint;
    
    UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    float RotationRadius = 500.f;
    
    UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    float RotationSpeed = 0.f;
    
    UFUNCTION()
    void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

    UFUNCTION()
    void OnOverlapEnd(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex);

private:
    UPROPERTY()
    UMapSwitchWidget* ActiveWidget;

    FTimerHandle WidgetCloseTimerHandle;

    UPROPERTY(Replicated)
    float CurrentAngle = 0.f;
};
