// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/GameSaveSubsystem.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"
#include "HAL/FileManager.h"
#include "Save/RTSSaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Engine/GameInstance.h"
#include "Algo/Unique.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/LevelUnit.h"
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "GAS/AttributeSetBase.h"
#include "Characters/Unit/MassUnitBase.h"
#include "MassEntitySubsystem.h"
#include "MassNavigationFragments.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/Package.h"
#include "Actors/WorkArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "System/LogisticsSubsystem.h"
#include "AIController.h"
#include "Actors/WorkResource.h"
#include "AbilitySystemInterface.h"
#include "AbilitySystemComponent.h"
#include "GAS/GameplayAbilityBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/GASUnit.h"
#include "GameModes/RTSGameModeBase.h"
#include "GameModes/ResourceGameMode.h"
#include "GameStates/ResourceGameState.h"

void UGameSaveSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);

    // Only fetch the unlocks once the first map is up.
    //
    // It cannot be done directly here: during Initialize() the other
    // GameInstance subsystems may not be running yet, and without UMapSwitchSubsystem
    // there would be nowhere to write the state to. PostLoadMapWithWorld,
    // however, reliably fires afterwards - and the menu is the first map loaded.
    FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UGameSaveSubsystem::OnPostLoadMapWithWorld);
}

void UGameSaveSubsystem::Deinitialize()
{
    // Never leave a dangling PostLoadMapWithWorld binding across GameInstance / PIE teardown.
    FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
    bPendingQuickSave = false;
    PendingLoadedSave = nullptr;
    PendingSlotName.Reset();

    Super::Deinitialize();
}

void UGameSaveSubsystem::SaveCurrentGame(const FString& SlotName)
{
    UWorld* World = GetWorld();
    if (!World) return;

    // Clients must never write an authoritative save: on a networked client most state (GAS, Mass, resources)
    // is only partially replicated, so the resulting slot would be incomplete. Saving is server/standalone-only.
    if (World->GetNetMode() == NM_Client) return;

    URTSSaveGame* Save = Cast<URTSSaveGame>(UGameplayStatics::CreateSaveGameObject(URTSSaveGame::StaticClass()));
    if (!Save) return;

    // Map
    Save->SavedMapLongPackageName = World->GetOutermost()->GetName();

    // Timestamp
    Save->SavedUnixTimeSeconds = FDateTime::UtcNow().ToUnixTimestamp();

    // Camera (player 0)
    if (APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0))
    {
        if (APawn* Pawn = PC->GetPawn())
        {
            Save->CameraData.Location = Pawn->GetActorLocation();
            Save->CameraData.Rotation = Pawn->GetActorRotation();
        }
    }

    // Export MapSwitch state
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UMapSwitchSubsystem* MapSub = GI->GetSubsystem<UMapSwitchSubsystem>())
        {
            TMap<FString, TArray<FName>> Exported;
            MapSub->ExportStateForSave(Exported);

            Save->MapEnabledSwitchTags.Empty();
            Save->MapEnabledSwitchTags.Reserve(Exported.Num());
            for (TPair<FString, TArray<FName>>& Pair : Exported)
            {
                FMapSwitchTagsForMap Entry;
                Entry.MapKey = Pair.Key;
                Entry.Tags = MoveTemp(Pair.Value);
                Save->MapEnabledSwitchTags.Add(MoveTemp(Entry));
            }
        }
    }

    // Gather units
    for (TActorIterator<AUnitBase> It(World); It; ++It)
    {
        AUnitBase* Unit = *It;
        if (!Unit) continue;

        FUnitSaveData Data;
        Data.ActorName = Unit->GetName();
        // Save the unit's class
        Data.UnitClassPath = FSoftClassPath(Unit->GetClass());
        // Save team and selectability
        Data.TeamId = Unit->TeamId;
        Data.bIsSelectable = Unit->CanBeSelected;
        // Save state
        Data.UnitState = Unit->GetUnitState();
        Data.UnitStatePlaceholder = Unit->UnitStatePlaceholder;
        Data.Location = Unit->GetMassActorLocation();
        Data.Rotation = Unit->GetMassActorRotation();

        // Logistics: a store's stock and a hauler's load would otherwise simply vanish on load.
        if (const ABuildingBase* Building = Cast<ABuildingBase>(Unit))
        {
            if (Building->StoresLocally())
            {
                Data.StoredResources = Building->StoredResources;
            }
            if (Building->IsConverter())
            {
                Data.bHasConversion = Building->bHasConversion;
                Data.ConversionInput = static_cast<uint8>(Building->ConversionInput);
                Data.ConversionOutput = static_cast<uint8>(Building->ConversionOutput);
                Data.ConversionInputStock = Building->ConversionInputStock;
            }
        }
        if (Unit->IsLogisticsUnit())
        {
            Data.LogisticsCargo = Unit->LogisticsCargo;
        }

        // Summoner -> summons. Dead entries are left out; they no longer count against any limit.
        for (const FUnitSpawnData& Summoned : Unit->SummonedUnitsDataSet)
        {
            if (!IsValid(Summoned.UnitBase) || Summoned.UnitBase->GetUnitState() == UnitData::Dead)
            {
                continue;
            }
            FSummonedUnitSaveData& Entry = Data.SummonedUnits.AddDefaulted_GetRef();
            Entry.Id = Summoned.Id;
            Entry.UnitIndex = Summoned.UnitBase->UnitIndex;
            Entry.ActorName = Summoned.UnitBase->GetName();
            Entry.SpawnParameter = Summoned.SpawnParameter;
        }

        // If ALevelUnit: save UnitIndex, level and attribute data directly as well
        if (ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit))
        {
            Data.UnitIndex = LevelUnit->UnitIndex;
            // Level data
            Data.LevelData = LevelUnit->LevelData;
            Data.LevelUpData = LevelUnit->LevelUpData;

            // Read attribute data
            if (LevelUnit->Attributes)
            {
                UAttributeSetBase* Attr = LevelUnit->Attributes;
                FAttributeSaveData AttrData;
                AttrData.Health = Attr->GetHealth();
                AttrData.MaxHealth = Attr->GetMaxHealth();
                AttrData.HealthRegeneration = Attr->GetHealthRegeneration();
                AttrData.Shield = Attr->GetShield();
                AttrData.MaxShield = Attr->GetMaxShield();
                AttrData.ShieldRegeneration = Attr->GetShieldRegeneration();
                AttrData.AttackDamage = Attr->GetAttackDamage();
                AttrData.Range = Attr->GetRange();
                AttrData.RunSpeed = Attr->GetRunSpeed();
                AttrData.IsAttackedSpeed = Attr->GetIsAttackedSpeed();
                AttrData.ProjectileScaleActorDirectionOffset = Attr->GetProjectileScaleActorDirectionOffset();
                AttrData.ProjectileSpeed = Attr->GetProjectileSpeed();
                AttrData.Stamina = Attr->GetStamina();
                AttrData.AttackPower = Attr->GetAttackPower();
                AttrData.Willpower = Attr->GetWillpower();
                AttrData.Haste = Attr->GetHaste();
                AttrData.Armor = Attr->GetArmor();
                AttrData.MagicResistance = Attr->GetMagicResistance();
                AttrData.BaseHealth = Attr->GetBaseHealth();
                AttrData.BaseAttackDamage = Attr->GetBaseAttackDamage();
                AttrData.BaseRunSpeed = Attr->GetBaseRunSpeed();

                Data.AttributeSaveData = AttrData;
            }

            // Radial attribute-tree investment (per-node point counts). The attribute values these
            // produced are already stored in AttrData above; here we persist only the node bookkeeping.
            // Without it, after load the tree UI shows every node at 0/Max, unlock gating re-locks every
            // non-root branch (IsAttributeTreeNodeUnlocked reads the parent node's Points), and maxed
            // nodes read as investable again -> phantom re-invest that double-raises attributes.
            Data.AttributeTreeNodes.Reset(LevelUnit->AttributeTreeNodes.Num());
            for (const FAttributeTreeNodeState& NodeState : LevelUnit->AttributeTreeNodes)
            {
                FAttributeTreeNodeSaveData NodeSave;
                NodeSave.NodeId = NodeState.NodeId;
                NodeSave.Points = NodeState.Points;
                Data.AttributeTreeNodes.Add(NodeSave);
            }

            // The stock is no longer stored here but once per team further down.
        }

        // Ability states (owner-level toggles) for this unit
        if (IAbilitySystemInterface* ASI = Cast<IAbilitySystemInterface>(Unit))
        {
            if (UAbilitySystemComponent* ASC = ASI->GetAbilitySystemComponent())
            {
                if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
                {
                    auto CollectFromList = [&](const TArray<TSubclassOf<UGameplayAbilityBase>>& List)
                    {
                        for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : List)
                        {
                            if (!AbilityClass) continue;
                            const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
                            if (!AbilityCDO) continue;

                            FAbilitySaveData AbilitySave;
                            AbilitySave.AbilityClass = FSoftClassPath(AbilityClass);
                            AbilitySave.AbilityKey = AbilityCDO->AbilityKey;
                            AbilitySave.bOwnerDisabled = UGameplayAbilityBase::IsAbilityKeyDisabledForOwner(ASC, AbilitySave.AbilityKey);
                            AbilitySave.bOwnerForceEnabled = UGameplayAbilityBase::IsAbilityKeyForceEnabledForOwner(ASC, AbilitySave.AbilityKey);
                            Data.Abilities.Add(MoveTemp(AbilitySave));
                        }
                    };

                    CollectFromList(GASUnit->DefaultAbilities);
                    CollectFromList(GASUnit->SecondAbilities);
                    CollectFromList(GASUnit->ThirdAbilities);
                    CollectFromList(GASUnit->FourthAbilities);
                }
            }
        }

        if (OnUnitSave.IsBound())
        {
            OnUnitSave.Broadcast(Unit, Data);
        }

        Save->Units.Add(MoveTemp(Data));
    }

    // Gather WorkAreas
    Save->WorkAreas.Empty();
    for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA)
    {
        AWorkArea* WA = *ItWA;
        if (!WA) continue;

        FWorkAreaSaveData W;
        W.Tag = WA->Tag;
        W.WorkAreaClass = FSoftClassPath(WA->GetClass());
        W.Location = WA->GetActorLocation();
        W.Rotation = WA->GetActorRotation();
        W.Scale3D = WA->GetActorScale3D();

        W.TeamId = WA->TeamId;
        W.IsNoBuildZone = WA->IsNoBuildZone;
        W.Type = WA->Type;
        W.WorkResourceClass = WA->WorkResourceClass ? FSoftClassPath(*WA->WorkResourceClass) : FSoftClassPath();
        W.BuildingClass = WA->BuildingClass ? FSoftClassPath(*WA->BuildingClass) : FSoftClassPath();
        W.BuildTime = WA->BuildTime;
        W.CurrentBuildTime = WA->CurrentBuildTime;
        W.AvailableResourceAmount = WA->AvailableResourceAmount;
        W.MaxAvailableResourceAmount = WA->MaxAvailableResourceAmount;
        W.BuildZOffset = WA->BuildZOffset;
        W.PlannedBuilding = WA->PlannedBuilding;
        W.StartedBuilding = WA->StartedBuilding;
        W.DestroyAfterBuild = WA->DestroyAfterBuild;
        W.ConstructionCost = WA->ConstructionCost;
        W.ResetStartBuildTime = WA->ResetStartBuildTime;
        W.ControlTimer = WA->ControlTimer;
        W.IsPaid = WA->IsPaid;
        W.AreaEffectClass = WA->AreaEffect ? FSoftClassPath(*WA->AreaEffect) : FSoftClassPath();

        Save->WorkAreas.Add(MoveTemp(W));
    }

    // Team resource economy. Read from the server-authoritative GameMode (the GameState only holds a
    // replicated copy). Skips silently if the active GameMode has no resource economy.
    if (AResourceGameMode* ResourceGM = World->GetAuthGameMode<AResourceGameMode>())
    {
        Save->TeamResources = ResourceGM->TeamResources;
    }

    // Progress of the win conditions (02.09.2026). Was completely missing: after loading,
    // the first stage was up again and all counters at zero.
    for (TActorIterator<AWinLoseConfigActor> It(World); It; ++It)
    {
        AWinLoseConfigActor* Config = *It;
        if (!IsValid(Config)) continue;

        FWinLoseSaveData S;
        S.TeamId = Config->TeamId;
        S.ActorName = Config->GetName();
        S.CurrentWinConditionIndex = Config->CurrentWinConditionIndex;
        S.TagProgress = Config->TagProgress;
        Save->WinLoseStates.Add(MoveTemp(S));
    }

    // Also write the attribute tree per team. Since 20.09.2026 the stock lives there and no
    // longer on the units; without this block the whole tree progress would be lost
    // after loading.
    if (const AUpgradeGameState* UpgradeState = World->GetGameState<AUpgradeGameState>())
    {
        for (int32 TeamIndex = 0; TeamIndex < UpgradeState->TeamAttributeTrees.Num(); ++TeamIndex)
        {
            const FTeamAttributeTree& Tree = UpgradeState->TeamAttributeTrees[TeamIndex];

            FTeamAttributeTreeSaveData TreeSave;
            TreeSave.TeamId = TeamIndex + 1;  // Indexing as in the GameState: TeamIndex = TeamId - 1
            TreeSave.AvailablePoints = Tree.AvailablePoints;
            TreeSave.UsedPoints = Tree.UsedPoints;
            for (const FAttributeTreeNodeState& Node : Tree.Nodes)
            {
                TreeSave.NodeIds.Add(Node.NodeId);
                TreeSave.NodePoints.Add(Node.Points);
            }
            Save->TeamAttributeTrees.Add(MoveTemp(TreeSave));
        }
    }

    // Also write the elapsed game time, so time goals and the talent point tick do not
    // start over after loading.
    Save->SavedGameTimeSeconds = World->GetTimeSeconds();

    UGameplayStatics::SaveGameToSlot(Save, SlotName, 0);
}

void UGameSaveSubsystem::LoadGameFromSlot(const FString& SlotName)
{
    UWorld* World = GetWorld();
    if (!World) return;

    // Symmetric with SaveCurrentGame: a networked client must not drive an authoritative load. Doing so
    // would OpenLevel and locally spawn/destroy non-authoritative actors, desyncing from the server.
    // Loading is server/standalone-only; a client requesting a load should route through the host.
    if (World->GetNetMode() == NM_Client) return;

    URTSSaveGame* Save = Cast<URTSSaveGame>(UGameplayStatics::LoadGameFromSlot(SlotName, 0));
    if (!Save) return;

    PendingLoadedSave = Save;
    PendingSlotName = SlotName;
    bPendingQuickSave = false;

    const FString CurrentLongName = World->GetOutermost()->GetName();
    if (!Save->SavedMapLongPackageName.IsEmpty() && Save->SavedMapLongPackageName != CurrentLongName)
    {
        // Travel to the saved map; OnPostLoadMapWithWorld is called afterwards.
        FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UGameSaveSubsystem::OnPostLoadMapWithWorld);
        UGameplayStatics::OpenLevel(World, FName(*Save->SavedMapLongPackageName));
    }
    else
    {
        // Same map, apply directly
        ApplyLoadedData(World, Save);
        PendingLoadedSave = nullptr;
        PendingSlotName.Reset();
    }
}

void UGameSaveSubsystem::SetPendingQuickSave(bool bPending)
{
    bPendingQuickSave = bPending;

    // Always drop any prior binding first so repeated arming (or arming that never leads to a map load) can't
    // stack duplicate callbacks or leak a binding. The single callback also serves the LoadGame path.
    FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);

    if (bPendingQuickSave)
    {
        FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UGameSaveSubsystem::OnPostLoadMapWithWorld);
    }
}

void UGameSaveSubsystem::OnPostLoadMapWithWorld(UWorld* LoadedWorld)
{
    FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
    if (PendingLoadedSave)
    {
        ApplyLoadedData(LoadedWorld, PendingLoadedSave);
        PendingLoadedSave = nullptr;
        PendingSlotName.Reset();
    }
    else
    {
        // No load requested - i.e. the perfectly normal program start into the menu.
        // Only fetch the unlocks, nothing else. For a real load above
        // this would be redundant: ApplyLoadedData brings them along anyway.
        RestoreUnlocksFromLatestSave();
    }

    if (bPendingQuickSave)
    {
        FString NewSlotName = GetUniqueSaveSlotName(TEXT("QuickSave"));
        SaveCurrentGame(NewSlotName);
        bPendingQuickSave = false;
    }
}

FString UGameSaveSubsystem::GetUniqueSaveSlotName(const FString& BaseName) const
{
    if (!UGameplayStatics::DoesSaveGameExist(BaseName, 0))
    {
        return BaseName;
    }

    int32 Counter = 1;
    while (UGameplayStatics::DoesSaveGameExist(FString::Printf(TEXT("%s_%d"), *BaseName, Counter), 0))
    {
        Counter++;
    }

    return FString::Printf(TEXT("%s_%d"), *BaseName, Counter);
}

void UGameSaveSubsystem::ApplyLoadedData(UWorld* LoadedWorld, URTSSaveGame* SaveData)
{
    if (!LoadedWorld || !SaveData) return;

    // Import MapSwitch state
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UMapSwitchSubsystem* MapSub = GI->GetSubsystem<UMapSwitchSubsystem>())
        {
            TMap<FString, TArray<FName>> Imported;
            for (const FMapSwitchTagsForMap& Entry : SaveData->MapEnabledSwitchTags)
            {
                Imported.Add(Entry.MapKey, Entry.Tags);
            }
            MapSub->ImportStateFromSave(Imported);
        }
    }

    // Team resource economy. Write back onto the authoritative GameMode, then mirror to the GameState
    // (its replicated copy that drives the resource UI). Skip when the save carried no resources
    // (older save) so we don't wipe the freshly-initialized economy.
    if (SaveData->TeamResources.Num() > 0)
    {
        if (AResourceGameMode* ResourceGM = LoadedWorld->GetAuthGameMode<AResourceGameMode>())
        {
            ResourceGM->TeamResources = SaveData->TeamResources;
            if (AResourceGameState* ResourceGS = LoadedWorld->GetGameState<AResourceGameState>())
            {
                ResourceGS->SetTeamResources(ResourceGM->TeamResources);
            }
        }
    }

    // Replay the attribute tree per team. Empty for savegames from before 20.09.2026 -
    // then the tree stays empty instead of starting with half data.
    if (SaveData->TeamAttributeTrees.Num() > 0)
    {
        if (AUpgradeGameState* UpgradeState = LoadedWorld->GetGameState<AUpgradeGameState>())
        {
            for (const FTeamAttributeTreeSaveData& TreeSave : SaveData->TeamAttributeTrees)
            {
                UpgradeState->ResetTeamAttributeTree(TreeSave.TeamId);
                UpgradeState->GrantTeamAttributeTreePoints(TreeSave.TeamId, TreeSave.AvailablePoints + TreeSave.UsedPoints);

                // Book it the same way as in game, so stock and spent amount
                // match; the re-grant then fetches the effect on the units.
                const int32 Count = FMath::Min(TreeSave.NodeIds.Num(), TreeSave.NodePoints.Num());
                for (int32 i = 0; i < Count; ++i)
                {
                    for (int32 Step = 0; Step < TreeSave.NodePoints[i]; ++Step)
                    {
                        UpgradeState->InvestTeamAttributeTreeNode(TreeSave.TeamId, TreeSave.NodeIds[i], MAX_int32);
                    }
                }
            }

            // The units fetch the restored state themselves - the same
            // re-grant that also serves newly spawned units.
            for (TActorIterator<ALevelUnit> It(LoadedWorld); It; ++It)
            {
                if (ALevelUnit* Unit = *It)
                {
                    Unit->SyncAttributeTreeFromTeam();
                }
            }
        }
    }

    // Replay the progress of the win conditions (02.09.2026). Matched by the
    // actor name, otherwise by the team id - a map can have several configurations,
    // and the order of actor iteration is not guaranteed.
    if (SaveData->WinLoseStates.Num() > 0)
    {
        for (TActorIterator<AWinLoseConfigActor> It(LoadedWorld); It; ++It)
        {
            AWinLoseConfigActor* Config = *It;
            if (!IsValid(Config)) continue;

            const FWinLoseSaveData* Matching = SaveData->WinLoseStates.FindByPredicate(
                [Config](const FWinLoseSaveData& S){ return S.ActorName == Config->GetName(); });
            if (!Matching)
            {
                Matching = SaveData->WinLoseStates.FindByPredicate(
                    [Config](const FWinLoseSaveData& S){ return S.TeamId == Config->TeamId; });
            }
            if (!Matching) continue;

            Config->CurrentWinConditionIndex = Matching->CurrentWinConditionIndex;
            Config->TagProgress = Matching->TagProgress;
        }
    }

    // Match units: preferably by UnitIndex, otherwise by name
    TMap<int32, AUnitBase*> UnitsByIndex;
    TMap<FString, AUnitBase*> UnitsByName;
    TSet<AUnitBase*>          MatchedUnits;
    // Saved actor name -> unit it was restored into. Respawned units get a NEW name, so UnitsByName
    // cannot resolve references written at save time; this map can.
    TMap<FString, AUnitBase*> UnitsBySavedName;
    TArray<TPair<AUnitBase*, const FUnitSaveData*>> Summoners;

    for (TActorIterator<AUnitBase> It(LoadedWorld); It; ++It)
    {
        AUnitBase* Unit = *It;
        if (!Unit) continue;
        UnitsByName.Add(Unit->GetName(), Unit);
        if (ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit))
        {
            UnitsByIndex.Add(LevelUnit->UnitIndex, Unit);
        }
    }

    for (FUnitSaveData& SavedUnit : SaveData->Units)
    {
        AUnitBase* Unit = nullptr;

        if (SavedUnit.UnitIndex != INDEX_NONE)
        {
            if (AUnitBase** FoundIndex = UnitsByIndex.Find(SavedUnit.UnitIndex))
            {
                Unit = *FoundIndex;
            }
        }
        if (!Unit)
        {
            if (AUnitBase** FoundByName = UnitsByName.Find(SavedUnit.ActorName))
            {
                Unit = *FoundByName;
            }
        }

        if (!Unit)
        {
            // Unit does not exist -> spawn (preferably the saved class)
            UClass* SpawnClass = nullptr;

            if (SavedUnit.UnitClassPath.IsValid())
            {
                SpawnClass = SavedUnit.UnitClassPath.TryLoadClass<AUnitBase>();
            }
            if (!SpawnClass)
            {
                SpawnClass = DefaultUnitClass ? DefaultUnitClass.Get() : AUnitBase::StaticClass();
            }
            if (!SpawnClass)
            {
                continue;
            }

            FActorSpawnParameters Params;
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
            Unit = LoadedWorld->SpawnActor<AUnitBase>(SpawnClass, SavedUnit.Location, SavedUnit.Rotation, Params);
            if (!Unit)
            {
                continue;
            }

            // Register in maps
            UnitsByName.Add(Unit->GetName(), Unit);
            if (ALevelUnit* SpawnedLevel = Cast<ALevelUnit>(Unit))
            {
                if (SavedUnit.UnitIndex != INDEX_NONE)
                {
                    SpawnedLevel->SetUnitIndex(SavedUnit.UnitIndex);
                    UnitsByIndex.Add(SavedUnit.UnitIndex, Unit);
                }
            }
        }

        // Check whether we need to respawn: saved dead state or current dead tag/state
        bool bRespawn = (SavedUnit.UnitState == UnitData::Dead) || (Unit->GetUnitState() == UnitData::Dead);
        if (AMassUnitBase* ExistingMass = Cast<AMassUnitBase>(Unit))
        {
            if (UMassEntitySubsystem* MassSubsystem = LoadedWorld->GetSubsystem<UMassEntitySubsystem>())
            {
                FMassEntityManager& EM = MassSubsystem->GetMutableEntityManager();
                const FMassEntityHandle Handle = (ExistingMass->MassActorBindingComponent)
                    ? ExistingMass->MassActorBindingComponent->GetEntityHandle()
                    : FMassEntityHandle();

                if (EM.IsEntityValid(Handle))
                {
                    // Check DeadTag
                    if (DoesEntityHaveTag(EM, Handle, FMassStateDeadTag::StaticStruct()))
                    {
                        bRespawn = true;
                    }
                }
            }
        }

        if (bRespawn)
        {
            // Fully respawn the unit (class from save preferred)
            UClass* SpawnClass = nullptr;
            if (SavedUnit.UnitClassPath.IsValid())
            {
                SpawnClass = SavedUnit.UnitClassPath.TryLoadClass<AUnitBase>();
            }
            if (!SpawnClass)
            {
                SpawnClass = Unit->GetClass();
            }
            if (!SpawnClass)
            {
                SpawnClass = DefaultUnitClass ? DefaultUnitClass.Get() : AUnitBase::StaticClass();
            }

            FActorSpawnParameters Params;
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
            AUnitBase* NewUnit = LoadedWorld->SpawnActor<AUnitBase>(SpawnClass, SavedUnit.Location, SavedUnit.Rotation, Params);
            if (NewUnit)
            {
                // remove old instance and update references
                Unit->Destroy();
                Unit = NewUnit;

                // Update maps
                UnitsByName.Add(Unit->GetName(), Unit);
                if (SavedUnit.UnitIndex != INDEX_NONE)
                {
                    if (ALevelUnit* NewLevel = Cast<ALevelUnit>(Unit))
                    {
                        NewLevel->SetUnitIndex(SavedUnit.UnitIndex);
                        UnitsByIndex.Add(SavedUnit.UnitIndex, Unit);
                    }
                }
            }
        }

        // Apply transform
        Unit->SetActorLocation(SavedUnit.Location);
        Unit->SetActorRotation(SavedUnit.Rotation);

        // Apply team/selectability
        Unit->TeamId = SavedUnit.TeamId;
        Unit->CanBeSelected = SavedUnit.bIsSelectable;

        // Apply state
        Unit->UnitStatePlaceholder = SavedUnit.UnitStatePlaceholder;
        Unit->SetUnitState(SavedUnit.UnitState);

        // Logistics stock and cargo. The hauler's job is not saved: the dispatcher sees an idle unit
        // with cargo and delivers it to the nearest storing base first.
        if (ABuildingBase* Building = Cast<ABuildingBase>(Unit))
        {
            if (SavedUnit.StoredResources.Num() > 0)
            {
                Building->StoredResources = SavedUnit.StoredResources;
                Building->StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
            }
            // Set directly, not through SetConversion: that would move the stock away and treat the
            // load like a switch.
            const uint8 MaxType = static_cast<uint8>(EResourceType::MAX);
            if (Building->IsConverter() && SavedUnit.ConversionInput < MaxType && SavedUnit.ConversionOutput < MaxType)
            {
                Building->bHasConversion = SavedUnit.bHasConversion;
                Building->ConversionInput = static_cast<EResourceType>(SavedUnit.ConversionInput);
                Building->ConversionOutput = static_cast<EResourceType>(SavedUnit.ConversionOutput);
                Building->ConversionInputStock = SavedUnit.ConversionInputStock;
                Building->ConversionState = Building->bHasConversion ? EConversionState::WaitingForInput : EConversionState::NoRecipe;
                if (ULogisticsSubsystem* Logistics = Building->GetWorld()->GetSubsystem<ULogisticsSubsystem>())
                {
                    Logistics->MarkRoadsDirty();
                }
            }
        }
        if (SavedUnit.LogisticsCargo.Num() > 0)
        {
            Unit->LogisticsCargo = SavedUnit.LogisticsCargo;
            Unit->LogisticsCargo.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
        }

        // Apply level data (attributes follow afterwards)
        if (ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit))
        {
            LevelUnit->LevelData = SavedUnit.LevelData;
            LevelUnit->LevelUpData = SavedUnit.LevelUpData;

            // Restore the radial attribute-tree bookkeeping as raw state. We deliberately do NOT
            // call InvestInAttributeTreeNode here: the GAS attribute values are re-applied below via
            // UpdateAttributes(AttributeSaveData) and the point pool comes from LevelData, so
            // re-investing would double-spend points and re-raise (already-restored) attributes.
            // AttributeTreeNodes is replicated, so setting it on the authority reaches all clients.
            LevelUnit->AttributeTreeNodes.Reset(SavedUnit.AttributeTreeNodes.Num());
            for (const FAttributeTreeNodeSaveData& NodeSave : SavedUnit.AttributeTreeNodes)
            {
                FAttributeTreeNodeState NodeState;
                NodeState.NodeId = NodeSave.NodeId;
                NodeState.Points = NodeSave.Points;
                LevelUnit->AttributeTreeNodes.Add(NodeState);
            }

            // The stock is restored once per team, not per unit.
        }

        // Synchronise the Mass entity to the new actor position, adjust targets and set tags
        if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
        {
            MassUnit->SetTranslationLocation(SavedUnit.Location);

            if (UMassEntitySubsystem* MassSubsystem = LoadedWorld->GetSubsystem<UMassEntitySubsystem>())
            {
                FMassEntityManager& EM = MassSubsystem->GetMutableEntityManager();
                const FMassEntityHandle Handle = (MassUnit->MassActorBindingComponent)
                    ? MassUnit->MassActorBindingComponent->GetEntityHandle()
                    : FMassEntityHandle();

                if (EM.IsEntityValid(Handle))
                {
                    if (FMassMoveTargetFragment* MoveTargetFragmentPtr = EM.GetFragmentDataPtr<FMassMoveTargetFragment>(Handle))
                    {
                        MoveTargetFragmentPtr->Center = SavedUnit.Location;
                    }
                    if (FMassAIStateFragment* AiStatePtr = EM.GetFragmentDataPtr<FMassAIStateFragment>(Handle))
                    {
                        AiStatePtr->StoredLocation = SavedUnit.Location;
                    }
                }
            }
            
            // Set the correct Mass tags according to the saved state
            MassUnit->SwitchEntityTagByState(SavedUnit.UnitState, SavedUnit.UnitStatePlaceholder);
        }

        // Now apply all saved attributes
        if (ALevelUnit* LevelUnitForAttr = Cast<ALevelUnit>(Unit))
        {
            if (LevelUnitForAttr->Attributes)
            {
                LevelUnitForAttr->Attributes->UpdateAttributes(SavedUnit.AttributeSaveData);
            }
        }

        // Re-apply saved ability states (owner-level toggles) and optional execute-on-load
        if (IAbilitySystemInterface* ASI = Cast<IAbilitySystemInterface>(Unit))
        {
            if (UAbilitySystemComponent* ASC = ASI->GetAbilitySystemComponent())
            {
                auto MirrorToClients = [&](const FString& Key, bool bEnable)
                {
                    if (!Unit->HasAuthority()) return;
                    UWorld* World = Unit->GetWorld();
                    if (!World) return;
                    int32 SentCount = 0;
                    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
                    {
                        ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
                        if (!CustomPC) continue;
                        if (CustomPC->SelectableTeamId == Unit->TeamId)
                        {
                            CustomPC->Client_ApplyOwnerAbilityKeyToggle(Unit, Key, bEnable);
                            ++SentCount;
                        }
                    }
                };

                for (const FAbilitySaveData& SavedAbility : SavedUnit.Abilities)
                {
                    const FString& Key = SavedAbility.AbilityKey;

                    // Apply force-enabled state first
                    if (SavedAbility.bOwnerForceEnabled)
                    {
                        UGameplayAbilityBase::ApplyOwnerAbilityKeyToggle_Local(ASC, Key, true);
                        MirrorToClients(Key, true);
                        continue; // force enable overrides disabled
                    }

                    if (SavedAbility.bOwnerDisabled)
                    {
                        bool bExecutedInstead = false;
                        if (SavedAbility.AbilityClass.IsValid())
                        {
                            if (UClass* AbilityCls = SavedAbility.AbilityClass.TryLoadClass<UGameplayAbilityBase>())
                            {
                                if (const UGameplayAbilityBase* CDO = AbilityCls->GetDefaultObject<UGameplayAbilityBase>())
                                {
                                    if (CDO->bExecuteOnLoadIfDisabled)
                                    {
                                        // Try to activate this ability instead of disabling it
                                        if (ASC->TryActivateAbilityByClass(AbilityCls, true))
                                        {
                                            bExecutedInstead = true;
                                        }
                                        else
                                        {
                                            // If activation failed, still choose not to disable per requirement
                                            bExecutedInstead = true;
                                        }
                                    }
                                }
                            }
                        }

                        // If not executed-instead, then apply disable
                        if (!bExecutedInstead)
                        {
                            UGameplayAbilityBase::ApplyOwnerAbilityKeyToggle_Local(ASC, Key, false);
                            MirrorToClients(Key, false);
                        }
                    }
                }
            }
        }

        if (OnUnitLoad.IsBound())
        {
            OnUnitLoad.Broadcast(Unit, SavedUnit);
        }

        MatchedUnits.Add(Unit);
        UnitsBySavedName.Add(SavedUnit.ActorName, Unit);
        if (SavedUnit.SummonedUnits.Num() > 0)
        {
            Summoners.Emplace(Unit, &SavedUnit);
        }
    }

    // Summoner -> summons, once every unit exists (a summon may come later in the list than its
    // summoner). Replaces whatever the summoner already holds: a summoner that cast during the
    // load produced units that are not in the save and are removed just below.
    for (const TPair<AUnitBase*, const FUnitSaveData*>& Pair : Summoners)
    {
        AUnitBase* Summoner = Pair.Key;
        Summoner->SummonedUnitsDataSet.Reset();
        for (const FSummonedUnitSaveData& Saved : Pair.Value->SummonedUnits)
        {
            AUnitBase* Summoned = nullptr;
            if (Saved.UnitIndex != INDEX_NONE)
            {
                if (AUnitBase** Found = UnitsByIndex.Find(Saved.UnitIndex))
                {
                    Summoned = *Found;
                }
            }
            if (!Summoned)
            {
                if (AUnitBase** Found = UnitsBySavedName.Find(Saved.ActorName))
                {
                    Summoned = *Found;
                }
            }
            if (!IsValid(Summoned) || !MatchedUnits.Contains(Summoned))
            {
                continue;
            }
            FUnitSpawnData& Entry = Summoner->SummonedUnitsDataSet.AddDefaulted_GetRef();
            Entry.Id = Saved.Id;
            Entry.UnitBase = Summoned;
            Entry.SpawnParameter = Saved.SpawnParameter;
        }
    }

    // Remove surplus units (not present in the save)
    for (TActorIterator<AUnitBase> ItRemove(LoadedWorld); ItRemove; ++ItRemove)
    {
        AUnitBase* Existing = *ItRemove;
        if (!Existing) continue;
        if (!MatchedUnits.Contains(Existing))
        {
            Existing->Destroy();
        }
    }

    // Restore the GameMode's unit-index allocator high-water mark. ApplyLoadedData re-applies each
    // saved unit's UnitIndex via SetUnitIndex, but the allocator itself was reset by the freshly
    // loaded level's BeginPlay. Without this, a post-load spawn (ARTSGameModeBase increments
    // HighestUnitIndex then assigns it) can hand out an index that collides with a loaded unit,
    // breaking the UnitIndex->registry matching the hybrid-Mass replication link depends on.
    // GetAuthGameMode is null off the authority, so clients simply skip this.
    if (ARTSGameModeBase* RTSGM = LoadedWorld->GetAuthGameMode<ARTSGameModeBase>())
    {
        int32 MaxUnitIndex = RTSGM->HighestUnitIndex;
        for (const FUnitSaveData& SU : SaveData->Units)
        {
            MaxUnitIndex = FMath::Max(MaxUnitIndex, SU.UnitIndex);
        }
        for (TActorIterator<ALevelUnit> ItIdx(LoadedWorld); ItIdx; ++ItIdx)
        {
            if (ALevelUnit* LU = *ItIdx)
            {
                MaxUnitIndex = FMath::Max(MaxUnitIndex, LU->UnitIndex);
            }
        }
        RTSGM->HighestUnitIndex = MaxUnitIndex;
    }

    // Match WorkAreas
    TArray<AWorkArea*> ExistingAreas;
    TMap<FString, TArray<AWorkArea*>> ExistingByTag; // allow several per tag
    for (TActorIterator<AWorkArea> ItWA(LoadedWorld); ItWA; ++ItWA)
    {
        AWorkArea* WA = *ItWA;
        if (!WA) continue;
        ExistingAreas.Add(WA);
        ExistingByTag.FindOrAdd(WA->Tag).Add(WA);
    }

    TSet<AWorkArea*> MatchedAreas;

    // Helper: pick the first unmatched one from the list
    auto TakeUnusedWithSameTag = [&MatchedAreas](const TArray<AWorkArea*>& List) -> AWorkArea*
    {
        for (AWorkArea* Candidate : List)
        {
            if (Candidate && !MatchedAreas.Contains(Candidate))
            {
                return Candidate;
            }
        }
        return nullptr;
    };

    for (const FWorkAreaSaveData& SavedWA : SaveData->WorkAreas)
    {
        AWorkArea* WA = nullptr;

        // 1) Tag matching (only if not empty)
        if (!SavedWA.Tag.IsEmpty())
        {
            if (TArray<AWorkArea*>* FoundList = ExistingByTag.Find(SavedWA.Tag))
            {
                WA = TakeUnusedWithSameTag(*FoundList);
            }
        }

        // 2) Fallback: match by distance and (if possible) class
        if (!WA)
        {
            UClass* SavedClass = SavedWA.WorkAreaClass.IsValid() ? SavedWA.WorkAreaClass.TryLoadClass<AWorkArea>() : nullptr;
            const float MaxDistSq = FMath::Square(200.f); // Tolerance

            float BestDistSq = TNumericLimits<float>::Max();
            AWorkArea* Best = nullptr;
            for (AWorkArea* Candidate : ExistingAreas)
            {
                if (!Candidate || MatchedAreas.Contains(Candidate)) continue;

                const float DistSq = FVector::DistSquared(Candidate->GetActorLocation(), SavedWA.Location);
                if (DistSq > MaxDistSq) continue;

                // If class info is available, prefer the same class
                const bool ClassOk = (!SavedClass) || Candidate->GetClass() == SavedClass;
                if (!ClassOk) continue;

                if (DistSq < BestDistSq)
                {
                    BestDistSq = DistSq;
                    Best = Candidate;
                }
            }

            WA = Best;
        }

        // 3) Spawn if no match was found
        if (!WA)
        {
            UClass* WAClass = SavedWA.WorkAreaClass.IsValid() ? SavedWA.WorkAreaClass.TryLoadClass<AWorkArea>() : nullptr;
            if (!WAClass)
            {
                WAClass = AWorkArea::StaticClass();
            }

            FActorSpawnParameters Params;
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
            WA = LoadedWorld->SpawnActor<AWorkArea>(WAClass, SavedWA.Location, SavedWA.Rotation, Params);
            if (!WA)
            {
                continue;
            }
            ExistingAreas.Add(WA);
            ExistingByTag.FindOrAdd(SavedWA.Tag).Add(WA);
        }

        // Apply transform
        WA->SetActorLocation(SavedWA.Location);
        WA->SetActorRotation(SavedWA.Rotation);
        WA->SetActorScale3D(SavedWA.Scale3D);

        // Properties
        WA->Tag = SavedWA.Tag;
        WA->TeamId = SavedWA.TeamId;
        WA->IsNoBuildZone = SavedWA.IsNoBuildZone;
        WA->Type = SavedWA.Type;

        if (UClass* WR = SavedWA.WorkResourceClass.IsValid() ? SavedWA.WorkResourceClass.TryLoadClass<AWorkResource>() : nullptr)
        {
            WA->WorkResourceClass = WR;
        }
        if (UClass* BC = SavedWA.BuildingClass.IsValid() ? SavedWA.BuildingClass.TryLoadClass<ABuildingBase>() : nullptr)
        {
            WA->BuildingClass = BC;
        }

        WA->BuildTime = SavedWA.BuildTime;
        WA->CurrentBuildTime = SavedWA.CurrentBuildTime;
        WA->AvailableResourceAmount = SavedWA.AvailableResourceAmount;
        WA->MaxAvailableResourceAmount = SavedWA.MaxAvailableResourceAmount;
        WA->BuildZOffset = SavedWA.BuildZOffset;
        WA->PlannedBuilding = SavedWA.PlannedBuilding;
        WA->StartedBuilding = SavedWA.StartedBuilding;
        WA->DestroyAfterBuild = SavedWA.DestroyAfterBuild;
        WA->ConstructionCost = SavedWA.ConstructionCost;
        WA->ResetStartBuildTime = SavedWA.ResetStartBuildTime;
        WA->ControlTimer = SavedWA.ControlTimer;
        WA->IsPaid = SavedWA.IsPaid;

        if (UClass* AEC = SavedWA.AreaEffectClass.IsValid() ? SavedWA.AreaEffectClass.TryLoadClass<UGameplayEffect>() : nullptr)
        {
            WA->AreaEffect = AEC;
        }

        MatchedAreas.Add(WA);
    }

    // Remove WorkAreas that were not saved
    for (AWorkArea* WA : ExistingAreas)
    {
        if (WA && !MatchedAreas.Contains(WA))
        {
            WA->Destroy();
        }
    }

    // Resource places occupied by a building or a planned build site. The links are not saved; they
    // are re-derived from positions: both stand exactly on their place. Resource places may have just
    // been respawned, so every old link is dropped first.
    for (TActorIterator<AWorkArea> ItWA(LoadedWorld); ItWA; ++ItWA)
    {
        if (AWorkArea* WA = *ItWA)
        {
            WA->SetTargetResourcePlace(nullptr);
            WA->OccupyingBuildArea = nullptr;
            WA->OccupyingBuilding = nullptr;
        }
    }
    for (TActorIterator<ABuildingBase> ItB(LoadedWorld); ItB; ++ItB)
    {
        ABuildingBase* Building = *ItB;
        if (IsValid(Building) && Building->ExtractsByItself() && Building->GetUnitState() != UnitData::Dead)
        {
            Building->ExtractionResourcePlace = nullptr;
            Building->LinkResourcePlaceUnderneath();
        }
    }
    for (TActorIterator<AWorkArea> ItWA(LoadedWorld); ItWA; ++ItWA)
    {
        AWorkArea* WA = *ItWA;
        if (IsValid(WA) && WA->Type == WorkAreaData::BuildArea && WA->bPlaceOnResource)
        {
            WA->SetTargetResourcePlace(AWorkArea::FindFreeResourcePlace(LoadedWorld, WA->GetActorLocation(),
                WA->RequiredResourceType, /*MaxDistance=*/300.f, WA));
        }
    }

    // Camera (player 0)
    if (APlayerController* PC = UGameplayStatics::GetPlayerController(LoadedWorld, 0))
    {
        if (APawn* Pawn = PC->GetPawn())
        {
            Pawn->SetActorLocation(SaveData->CameraData.Location);
            Pawn->SetActorRotation(SaveData->CameraData.Rotation);
        }
    }
}

TArray<FString> UGameSaveSubsystem::GetAllSaveSlots() const
{
    TArray<FString> Result;
    const FString SaveDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SaveGames"));
    TArray<FString> Files;
    IFileManager::Get().FindFiles(Files, *FPaths::Combine(SaveDir, TEXT("*.sav")), true, false);
    for (const FString& File : Files)
    {
        Result.Add(FPaths::GetBaseFilename(File));
    }
    Result.Sort();
    Result.SetNum(Algo::Unique(Result));
    return Result;
}

bool UGameSaveSubsystem::RestoreUnlocksFromLatestSave()
{
    if (bUnlocksRestored)
    {
        return false;
    }

    UGameInstance* GI = GetGameInstance();
    UMapSwitchSubsystem* MapSub = GI ? GI->GetSubsystem<UMapSwitchSubsystem>() : nullptr;
    if (!MapSub)
    {
        return false;
    }

    // Find the most recent savegame - largest timestamp, not furthest progress.
    //
    // CAUTION, the first draft failed on this: the save folder does NOT contain only
    // savegames. Measured on 16.09.2026 there were 7860 files, almost all of them
    // ability files per unit, plus replays of over 30 MB. Touching each of them
    // noticeably costs time when entering the menu - that is exactly what caused the
    // long wait of the SaveGame widget earlier.
    //
    // Therefore first presort by the FILE's modification date and open only the newest
    // MaxCandidates. The modification date is only the preselection; the decision is still
    // made afterwards via the timestamp stored in the savegame. A file copied back
    // with a fresh file date can at most slip into the preselection, not
    // win wrongly.
    int64 BestTime = -1;
    int32 Checked = 0;
    int32 Candidates = 0;
    const FString BestSlot = FindNewestSaveGame(BestTime, Checked, Candidates);

    if (BestSlot.IsEmpty())
    {
        bUnlocksRestored = true;   // No savegame there - do not search again on every map change.
        return false;
    }

    URTSSaveGame* Save = Cast<URTSSaveGame>(UGameplayStatics::LoadGameFromSlot(BestSlot, 0));
    if (!Save)
    {
        bUnlocksRestored = true;
        return false;
    }

    TMap<FString, TArray<FName>> Unlocked;
    int32 TagCount = 0;
    for (const FMapSwitchTagsForMap& ListEntry : Save->MapEnabledSwitchTags)
    {
        Unlocked.Add(ListEntry.MapKey, ListEntry.Tags);
        TagCount += ListEntry.Tags.Num();
    }
    MapSub->ImportStateFromSave(Unlocked);
    bUnlocksRestored = true;

    return true;
}

FString UGameSaveSubsystem::FindNewestSaveGame(int64& OutTimestamp, int32& OutChecked,
                                                     int32& OutCandidates) const
{
    OutTimestamp = -1;
    OutChecked = 0;

    // Preselection by the FILE date: the save folder holds far more files than
    // savegames (measured 7860, almost all ability files per unit, plus replays of
    // over 30 MB). Opening each of them noticeably costs time when entering the menu.
    //
    // The file date decides NOTHING - it only selects which files get looked
    // into. A file copied back with a fresh file date thus at most slips into the
    // preselection; it can only win via its stored timestamp.
    const FString SaveFolder = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SaveGames"));
    constexpr int32 MaxCandidates = 50;

    TArray<TPair<FDateTime, FString>> AfterDate;
    for (const FString& Slot : GetAllSaveSlots())
    {
        const FString Path = FPaths::Combine(SaveFolder, Slot + TEXT(".sav"));
        AfterDate.Emplace(IFileManager::Get().GetTimeStamp(*Path), Slot);
    }
    AfterDate.Sort([](const TPair<FDateTime, FString>& A, const TPair<FDateTime, FString>& B)
    {
        return A.Key > B.Key;
    });
    OutCandidates = AfterDate.Num();

    FString BestSlot;
    for (const TPair<FDateTime, FString>& ListEntry : AfterDate)
    {
        if (OutChecked >= MaxCandidates)
        {
            break;
        }
        if (!IsSaveGameFile(ListEntry.Value))
        {
            continue;   // Costs only the file header, not the whole file.
        }
        ++OutChecked;

        FString MapAsset, LongName;
        int64 Time = 0;
        if (LoadSaveSummary(ListEntry.Value, MapAsset, LongName, Time) && Time > OutTimestamp)
        {
            OutTimestamp = Time;
            BestSlot = ListEntry.Value;
        }
    }
    return BestSlot;
}

bool UGameSaveSubsystem::PersistUnlocksToLatestSave()
{
    UWorld* World = GetWorld();
    if (!World || World->GetNetMode() == NM_Client)
    {
        // As with SaveCurrentGame: a client writes no authoritative savegame.
        return false;
    }

    UGameInstance* GI = GetGameInstance();
    UMapSwitchSubsystem* MapSub = GI ? GI->GetSubsystem<UMapSwitchSubsystem>() : nullptr;
    if (!MapSub)
    {
        return false;
    }

    TMap<FString, TArray<FName>> ExportedCount;
    MapSub->ExportStateForSave(ExportedCount);

    int64 BestTime = -1;
    int32 Checked = 0;
    int32 Candidates = 0;
    FString GoalLocation = FindNewestSaveGame(BestTime, Checked, Candidates);

    URTSSaveGame* Save = nullptr;
    if (!GoalLocation.IsEmpty())
    {
        Save = Cast<URTSSaveGame>(UGameplayStatics::LoadGameFromSlot(GoalLocation, 0));
    }

    if (!Save)
    {
        // No savegame yet - create one that carries ONLY the unlocks.
        // Without this the first unlock of a fresh installation would be lost.
        Save = Cast<URTSSaveGame>(UGameplayStatics::CreateSaveGameObject(URTSSaveGame::StaticClass()));
        if (!Save)
        {
            return false;
        }
        Save->SavedMapLongPackageName = World->GetOutermost()->GetName();
        Save->SavedUnixTimeSeconds = FDateTime::UtcNow().ToUnixTimestamp();
        GoalLocation = GetUniqueSaveSlotName(TEXT("Unlocks"));
    }

    // UNITE, do not replace.
    //
    // The first draft simply wrote the set of the running session into it. That can
    // DELETE an unlock: if the savegame had a tag the running session does not
    // know - e.g. because an older state was loaded -, it would be gone afterwards. An
    // unlock is never taken back, so the union is the right computation.
    TMap<FString, TSet<FName>> Merged;
    for (const FMapSwitchTagsForMap& Present : Save->MapEnabledSwitchTags)
    {
        Merged.FindOrAdd(Present.MapKey).Append(TSet<FName>(Present.Tags));
    }
    for (const TPair<FString, TArray<FName>>& PairEntry : ExportedCount)
    {
        Merged.FindOrAdd(PairEntry.Key).Append(TSet<FName>(PairEntry.Value));
    }

    // Touch ONLY this one field. Map, units and resources of the savegame stay
    // as they are - that is why it works here and not via SaveCurrentGame.
    Save->MapEnabledSwitchTags.Empty();
    Save->MapEnabledSwitchTags.Reserve(Merged.Num());
    int32 TagCount = 0;
    TMap<FString, TArray<FName>> Back;
    for (TPair<FString, TSet<FName>>& PairEntry : Merged)
    {
        FMapSwitchTagsForMap ListEntry;
        ListEntry.MapKey = PairEntry.Key;
        ListEntry.Tags = PairEntry.Value.Array();
        TagCount += ListEntry.Tags.Num();
        Back.Add(PairEntry.Key, ListEntry.Tags);
        Save->MapEnabledSwitchTags.Add(MoveTemp(ListEntry));
    }

    if (!UGameplayStatics::SaveGameToSlot(Save, GoalLocation, 0))
    {
        return false;
    }

    // Also take the united set back into the running state, otherwise the game knows
    // less than its own file - and on the next write the difference
    // shows up again and again.
    MapSub->ImportStateFromSave(Back);

    return true;
}

FString UGameSaveSubsystem::StartNewGame(const FString& SlotName)
{
    UWorld* World = GetWorld();
    if (!World || World->GetNetMode() == NM_Client)
    {
        return FString();
    }

    URTSSaveGame* Save = Cast<URTSSaveGame>(UGameplayStatics::CreateSaveGameObject(URTSSaveGame::StaticClass()));
    if (!Save)
    {
        return FString();
    }

    // Deliberately an EMPTY savegame: no units, no resources, no
    // unlocks. Only map and timestamp, so it shows up in the list and is the
    // most recent one.
    Save->SavedMapLongPackageName = World->GetOutermost()->GetName();
    Save->SavedUnixTimeSeconds = FDateTime::UtcNow().ToUnixTimestamp();
    Save->MapEnabledSwitchTags.Empty();

    const FString GoalLocation = SlotName.IsEmpty() ? GetUniqueSaveSlotName(TEXT("NewGame")) : SlotName;
    if (!UGameplayStatics::SaveGameToSlot(Save, GoalLocation, 0))
    {
        return FString();
    }

    // Also clear the running state, otherwise the portals stay open until the next
    // program start - the player clicks "New Game" and sees no difference.
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UMapSwitchSubsystem* MapSub = GI->GetSubsystem<UMapSwitchSubsystem>())
        {
            MapSub->ImportStateFromSave(TMap<FString, TArray<FName>>());
        }
    }
    // Load nothing more: otherwise the next map change would fetch the unlocks back from
    // an OLDER savegame, and the new game would be completed again immediately.
    bUnlocksRestored = true;

    return GoalLocation;
}

int32 UGameSaveSubsystem::ResetAllProgress()
{
    const FString Folder = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SaveGames"));
    int32 Deleted = 0;
    for (const FString& Slot : GetAllSaveSlots())
    {
        // Only what really is a savegame. The same folder holds replays and
        // ability files; a blanket delete would have taken them along.
        if (!IsSaveGameFile(Slot))
        {
            continue;
        }
        if (UGameplayStatics::DeleteGameInSlot(Slot, 0))
        {
            ++Deleted;
        }
        else if (IFileManager::Get().Delete(*FPaths::Combine(Folder, Slot + TEXT(".sav"))))
        {
            ++Deleted;
        }
    }

    // Also clear the running state, otherwise the portals stay open until the next
    // program start, although the files are gone.
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UMapSwitchSubsystem* MapSub = GI->GetSubsystem<UMapSwitchSubsystem>())
        {
            MapSub->ImportStateFromSave(TMap<FString, TArray<FName>>());
        }
    }
    PendingLoadedSave = nullptr;
    PendingSlotName.Reset();
    bPendingQuickSave = false;
    // After the reset nothing may be loaded any more - otherwise the next
    // map change would fetch the just-deleted unlocks back from a savegame that
    // no longer exists.
    bUnlocksRestored = true;

    return Deleted;
}

bool UGameSaveSubsystem::IsSaveGameFile(const FString& SlotName) const
{
    // Only look into the HEADER of the file instead of loading all of it.
    //
    // The folder Saved/SaveGames contains far more than savegames: abilities per unit,
    // replays, index files. Measured on 10.09.2026 it held 7884 files totalling 267 MB,
    // including replays of over 30 MB. LoadSaveSummary loaded every single one completely,
    // only to find afterwards that it is no URTSSaveGame - which is why the
    // SaveGame widget took so long to open.
    //
    // Unreal writes the savegame's class name far to the front of the file. Searching for it there
    // costs a few kilobytes instead of dozens of megabytes. If the header is not found as expected,
    // nothing is excluded - the full load then decides as before, so that a
    // changed file format does not make savegames disappear.
    const FString Path = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SaveGames"),
        SlotName + TEXT(".sav"));

    TUniquePtr<FArchive> SaveFile(IFileManager::Get().CreateFileReader(*Path));
    if (!SaveFile)
    {
        return true; // Not readable - take over the old decision.
    }

    const int64 Size = SaveFile->TotalSize();
    const int64 Amount = FMath::Min<int64>(Size, 4096);
    if (Amount <= 0)
    {
        return false;
    }

    TArray<uint8> Head;
    Head.SetNumUninitialized(static_cast<int32>(Amount));
    SaveFile->Serialize(Head.GetData(), Amount);
    SaveFile->Close();

    // The class name is in the header as plain text. Check both encodings, because Unreal
    // stores FString single-byte or two-byte depending on content.
    auto ContainsResult = [&Head](const ANSICHAR* Search) -> bool
    {
        const int32 Length = FCStringAnsi::Strlen(Search);
        if (Length <= 0 || Head.Num() < Length)
        {
            return false;
        }

        // Single-byte.
        for (int32 i = 0; i + Length <= Head.Num(); ++i)
        {
            if (FMemory::Memcmp(Head.GetData() + i, Search, Length) == 0)
            {
                return true;
            }
        }

        // Two-byte: each character followed by a zero.
        for (int32 i = 0; i + Length * 2 <= Head.Num(); ++i)
        {
            bool bFits = true;
            for (int32 j = 0; j < Length; ++j)
            {
                if (Head[i + j * 2] != static_cast<uint8>(Search[j]) || Head[i + j * 2 + 1] != 0)
                {
                    bFits = false;
                    break;
                }
            }
            if (bFits)
            {
                return true;
            }
        }

        return false;
    };

    if (ContainsResult("RTSSaveGame"))
    {
        return true;
    }

    // Clearly something else? Then safely sort it out.
    if (ContainsResult("ReplaySaveGame") || ContainsResult("ReplayIndexSaveGame") || ContainsResult("TalentSaveGame"))
    {
        return false;
    }

    // Unknown: do not guess, load completely as before.
    return true;
}

bool UGameSaveSubsystem::LoadSaveSummary(const FString& SlotName, FString& OutMapAssetName, FString& OutLongPackageName, int64& OutUnixTime) const
{
    OutMapAssetName.Reset();
    OutLongPackageName.Reset();
    OutUnixTime = 0;

    if (!IsSaveGameFile(SlotName))
    {
        return false;
    }

    USaveGame* SG = UGameplayStatics::LoadGameFromSlot(SlotName, 0);
    URTSSaveGame* RTS = Cast<URTSSaveGame>(SG);
    if (!RTS) return false;

    OutLongPackageName = RTS->SavedMapLongPackageName;
    OutUnixTime = RTS->SavedUnixTimeSeconds;

    // Derive asset name from the long package
    OutMapAssetName = FPackageName::GetLongPackageAssetName(OutLongPackageName);
    if (OutMapAssetName.IsEmpty())
    {
        OutMapAssetName = FPaths::GetBaseFilename(OutLongPackageName);
    }
    return true;
}
