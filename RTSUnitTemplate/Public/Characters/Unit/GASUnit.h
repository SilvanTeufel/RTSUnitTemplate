// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "GAS/GAS.h"
#include "Core/UnitData.h"
#include "AbilitySystemInterface.h"
#include <GameplayEffectTypes.h>
#include "SpawnerUnit.h"
#include "GAS/AbilitySystemComponentBase.h"
#include "GAS/AttributeSetBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Net/UnrealNetwork.h"
#include "Containers/Queue.h"

class APlayerController;

#include "GASUnit.generated.h"

USTRUCT(BlueprintType)
struct FQueuedAbility
{
	GENERATED_BODY()
    
	// The actual GameplayAbility class to activate
	UPROPERTY()
	TSubclassOf<UGameplayAbilityBase> AbilityClass;

	// If your abilities need HitResult data (mouse hit, etc.), store it here
	UPROPERTY()
	FHitResult HitResult;

	UPROPERTY()
	TWeakObjectPtr<APlayerController> InstigatorPC;

	UPROPERTY()
	int32 ClickCount = 0;

	UPROPERTY()
	EGASAbilityInputID InputID = EGASAbilityInputID::None;
    
	bool operator==(const FQueuedAbility& Other) const
	{
		return AbilityClass == Other.AbilityClass
			&& InputID == Other.InputID
			&& HitResult.Location.Equals(Other.HitResult.Location, 0.001f);
	}
};

UCLASS()
class RTSUNITTEMPLATE_API AGASUnit : public ASpawnerUnit, public IAbilitySystemInterface // ASpawnerUnit
{
	GENERATED_BODY()
	
public:
	//AGASUnit();
	
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category=RTSUnitTemplate, meta=(AllowPrivateAccess=true))
	class UAbilitySystemComponentBase* AbilitySystemComponent;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadOnly, Category=RTSUnitTemplate, meta=(AllowPrivateAccess=true))
	class UAttributeSetBase* Attributes;


	// A queue to store "next" abilities if the current one can't be activated or is still running
	TQueue<FQueuedAbility> AbilityQueue;

	UPROPERTY(Replicated, BlueprintReadOnly, Category=RTSUnitTemplate)
	TArray<FQueuedAbility> QueSnapshot;

	UPROPERTY(Replicated, BlueprintReadWrite, EditAnywhere, Category = Ability)
	int32 AbilityQueueSize = 0;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Ability)
	int32 MaxAbilityQueueSize = 6;
	
	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	const TArray<FQueuedAbility>& GetQueuedAbilities();

	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	bool DequeueAbility(int Index);

	/** Appends to the ability queue (and QueSnapshot), or puts it in front (UGameplayAbilityBase::bSkipsAbilityQueueLimit). */
	void EnqueueAbilityEntry(const FQueuedAbility& Queued, bool bFront);


	// Callback when an ability ends so we can pop the next one from the queue
	UFUNCTION()
	void OnAbilityEnded(UGameplayAbility* EndedAbility);

	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	void StopCurrentAbility(bool bWasCancelled);

	void NotifyInputReleased(EGASAbilityInputID InputID);

	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	void CancelCurrentAbility();
	
	UFUNCTION()
	void ActivateNextQueuedAbility();

	/** UGameplayAbilityBase::bQueueOnlyOnce: does a unit of this team run or queue this ability class already? */
	bool IsAbilityPendingInTeam(TSubclassOf<class UGameplayAbility> AbilityClass) const;

	/**
	 * Drops ActivatedAbilityInstance when it points at an ability that is no longer active.
	 * Guards against EndAbility being swallowed by IsEndAbilityValid() during activation, which
	 * otherwise locks the unit out of every ability. See the implementation for the measured case.
	 */
	void ClearStaleActivatedAbility();

	/**
	 * Prueft zwei Zusicherungen, die der Nutzer als Regel gesetzt hat, und stellt sie wieder her:
	 *   1. Laeuft eine Ability mit bUseCastingFallbackProcessor, MUSS die Einheit casten.
	 *   2. Ist keine Ability aktiv (beendet oder abgebrochen), darf sie NICHT im Casting bleiben.
	 * Ein Verstoss muss zwei Durchlaeufe ueberdauern, damit kurze Umschaltfenster nicht anschlagen.
	 */
	void EnforceCastingInvariant();

	virtual void BeginPlay() override;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

private:
	void GrantAbilitiesFromList(const TArray<TSubclassOf<UGameplayAbilityBase>>& AbilityList);
	
public:
	
	virtual void Tick(float DeltaTime) override;
	
	virtual class UAbilitySystemComponent* GetAbilitySystemComponent() const override;

	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	virtual void InitializeAttributes();
	
	
	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	virtual void GiveAbilities();

	virtual void PossessedBy(AController* NewController) override;
	
	virtual void OnRep_PlayerState() override;

	UFUNCTION(Server, Reliable, BlueprintCallable, meta = (DisplayName = "SetHealth", Keywords = "RTSUnitTemplate SetHealth"), Category = RTSUnitTemplate)
	void SetHealth(float NewHealth);
	virtual void SetHealth_Implementation(float NewHealth);

	UFUNCTION(Server, Reliable, BlueprintCallable, meta = (DisplayName = "SetShield", Keywords = "RTSUnitTemplate SetShield"), Category = RTSUnitTemplate)
	void SetShield(float NewShield);
	virtual void SetShield_Implementation(float NewShield);

	UFUNCTION(Server, Reliable, BlueprintCallable, meta = (DisplayName = "SetMana", Keywords = "RTSUnitTemplate SetMana"), Category = RTSUnitTemplate)
	void SetMana(float NewMana);
	virtual void SetMana_Implementation(float NewMana);

	UPROPERTY(ReplicatedUsing = OnRep_ToggleUnitDetection, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool ToggleUnitDetection = false;

	UFUNCTION()
	void OnRep_ToggleUnitDetection();
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetToggleUnitDetection(bool ToggleTo);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool GetToggleUnitDetection();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsAbilityOnCooldownByClass(TSubclassOf<UGameplayAbilityBase> AbilityClass) const;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsAnyAbilityActive() const;

	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	bool ActivateAbilityByInputID(EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>& AbilitiesArray, const FHitResult& HitResult = FHitResult(), APlayerController* InstigatorPC = nullptr);
	
	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	TSubclassOf<UGameplayAbility> GetAbilityForInputID(EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>& AbilitiesArray);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void FireMouseHitAbility(const FHitResult& InHitResult);
	
	virtual FVector GetMassActorLocation() const;
	
	virtual FRotator GetMassActorRotation() const;
	
	virtual FTransform GetMassActorTransform() const;
	
	UPROPERTY(Replicated,BlueprintReadWrite, EditDefaultsOnly, Category=RTSUnitTemplate)
	TSubclassOf<class UGameplayEffect>DefaultAttributeEffect;

	UPROPERTY(Replicated, BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<UGameplayAbilityBase>>DefaultAbilities;

	/** A second set of abilities, could be unlocked later or via some condition */
	UPROPERTY(Replicated, BlueprintReadWrite , EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<UGameplayAbilityBase>> SecondAbilities;

	/** A third set of abilities, potentially rare or harder to obtain */
	UPROPERTY(Replicated, BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<UGameplayAbilityBase>> ThirdAbilities;

	/** A fourth set of abilities, maybe ultimate or endgame powers */
	UPROPERTY(Replicated, BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<UGameplayAbilityBase>> FourthAbilities;
	
protected:
	// Function called when an ability is activated
	void OnAbilityActivated(UGameplayAbility* ActivatedAbility);

	// Replicated array to sync costs to all clients
	UPROPERTY(Replicated)
	TArray<FAbilityCostData> ReplicatedAbilityCosts;

	// Client-side cache for transient proxy objects (to avoid NewObject every frame)
	UPROPERTY(Transient)
	TMap<TSubclassOf<UGameplayAbilityBase>, UGameplayAbilityBase*> AbilityProxyCache;

public:

	void SetupAbilitySystemDelegates();
	// Reference to the activated ability instance
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	UGameplayAbilityBase* ActivatedAbilityInstance;

	/** A running ability with bRunsBesideAbilitySlot (never in ActivatedAbilityInstance). */
	UPROPERTY(Transient)
	TObjectPtr<UGameplayAbilityBase> SideAbilityInstance;

	UPROPERTY(ReplicatedUsing = OnRep_CurrentSnapshot, BlueprintReadWrite, Category=Ability)
	FQueuedAbility CurrentSnapshot;

	UFUNCTION()
	void OnRep_CurrentSnapshot();

	UPROPERTY()
	float QueueFallbackTimer = 0.f;

	/**
	 * Set while AAbilityUnit::ActivateStartAbilitiesOnSpawn activates its StartAbilities. An ability the unit
	 * starts by itself (an unlock like GA_ActivateAbilities_*) must never hold the production queue: if it is
	 * still registered as ActivatedAbilityInstance after StartAbilityQueueHoldSeconds while the player wants
	 * something, the slot is released (the ability itself keeps running - its unlock is not lost).
	 */
	bool bActivatingStartAbility = false;
	bool bActivatedAbilityIsStartAbility = false;
	float ActivatedAbilityRegisteredTime = 0.f;

	UPROPERTY(EditDefaultsOnly, Category = "Abilities", meta = (ClampMin = "0"))
	float StartAbilityQueueHoldSeconds = 2.f;

	/** See bActivatingStartAbility. Returns true when the slot was released. */
	bool ReleaseStrandedStartAbility(bool bPlayerWaiting);

	// Taktgeber und Ausdauerzaehler fuer EnforceCastingInvariant.
	float CastInvariantTimer = 0.f;
	int32 CastInvariantStrikes = 0;

	// Kein eigener public/private-Abschnitt hier: der umgebende Bereich ist bereits oeffentlich, und
	// ein eingeschobenes 'private:' hat beim ersten Versuch alles Nachfolgende mit abgeriegelt
	// (LastMouseHitRequestTime, AbilityReactivationThrottle und weitere - 10 Zugriffsfehler).
	/** Verwirft angesammelte Treffer des Cast-Waechters - siehe UGameplayAbilityBase::AddCastingFallback. */
	void ResetCastInvariantStrikes() { CastInvariantStrikes = 0; }

	UPROPERTY()
	float LastAbilityRequestTime = 0.f;

	UPROPERTY()
	float LastAbilitySafetyWindowTime = 0.f;

	UPROPERTY()
	float LastMouseHitRequestTime = 0.f;

	UPROPERTY(EditDefaultsOnly, Category = "Abilities")
	float AbilityReplicationTolerance = 0.5f;

	UPROPERTY(EditDefaultsOnly, Category = "Abilities")
	float AbilityReactivationThrottle = 0.1f;

	UPROPERTY()
	TWeakObjectPtr<APlayerController> CurrentInstigatorPC;
	
	UFUNCTION(BlueprintCallable, Category=RTSUnitTemplate)
	const FQueuedAbility GetCurrentSnapshot();

	// Call this on the Server whenever an ability's cost increases
	UFUNCTION(BlueprintCallable, Category = "GAS|Ability")
	void UpdateReplicatedAbilityCost(TSubclassOf<UGameplayAbilityBase> AbilityClass, FBuildingCost NewCost);

	// Helper to get a "real object" with the correct cost on any client
	UFUNCTION(BlueprintCallable, Category = "GAS|Ability")
	UGameplayAbilityBase* GetAbilityDisplayObject(TSubclassOf<UGameplayAbilityBase> AbilityClass);
};
