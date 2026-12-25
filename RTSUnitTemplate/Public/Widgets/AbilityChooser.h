// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/TextBlock.h"
#include "Components/Button.h"
#include "Characters/Unit/AbilityUnit.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "AbilityChooser.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API UAbilityChooser : public UUserWidget
{
	GENERATED_BODY()

protected:
	UPROPERTY(Transient)
	AAbilityUnit* OwnerAbilityUnit;

private:
	
	const float UpdateInterval = 1.0f;

	FTimerHandle UpdateTimerHandle;

public:
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void StartUpdateTimer();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void StopTimer();
	
	virtual void NativeConstruct() override;

	/**
	 * Off = the chooser is not used (14.11.2026: the automatic abilities come from cards, the attribute tree and the
	 * unit's level milestones now - see UAutoAbilitySubsystem). It removes itself from the HUD, its toggle button in
	 * the UTaggedUnitSelector is hidden. Kept as a class, switched off in the project's Blueprint.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bChooserEnabled = true;

	void InitWidget(ACustomControllerBase* InController);
	//virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	// Interval in seconds for how often to update the resource display
	
	UPROPERTY(meta = (BindWidget))
	UTextBlock* OffensiveAbilityText;

	UPROPERTY(meta = (BindWidget))
	UTextBlock* DefensiveAbilityText;

	UPROPERTY(meta = (BindWidget))
	UTextBlock* AttackAbilityText;

	UPROPERTY(meta = (BindWidget))
	UTextBlock* ThrowAbilityText;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<class UImage*> SelectAbilityIcons;
	
	UPROPERTY(meta = (BindWidget))
	TArray<class UButton*> OffensiveAbilityButtons;

	UPROPERTY(meta = (BindWidget))
	TArray<class UButton*> DefensiveAbilityButtons;

	UPROPERTY(meta = (BindWidget))
	TArray<class UButton*> AttackAbilityButtons;

	UPROPERTY(meta = (BindWidget))
	TArray<class UButton*> ThrowAbilityButtons;

	UPROPERTY(meta = (BindWidget))
	TArray<class UAbilityButton*> SelectAbilityButtons;
	
	UPROPERTY(meta = (BindWidget))
	UTextBlock* AvailableAbilityPointsText;

	UPROPERTY(meta = (BindWidget))
	UTextBlock* UsedAbilityPointsText;

	UPROPERTY(meta = (BindWidget))
	TArray<class UTextBlock*> UsedAbilityPointsTextArray;
	
	UPROPERTY(EditAnywhere, meta = (BindWidget), Category=RTSUnitTemplate)
	int ButtonInitCount = 4;

	UPROPERTY(EditAnywhere, meta = (BindWidget), Category=RTSUnitTemplate)
	int SelectableAbilityCount = 35;
	
	UPROPERTY(EditAnywhere, meta = (BindWidget), Category=RTSUnitTemplate)
	TArray<FString> ButtonPreFixes = {"Offensive", "Defensive", "Attack", "Throw"};
	
	void SetOwnerActor(AAbilityUnit* NewOwner);
	
	void UpdateAbilityDisplay();
	
	void InitializeButtonArray(const FString& ButtonPrefix, TArray<UButton*>& ButtonArray);
	
	void InitializeAbilityIconArray(const FString& Prefix, TArray<UImage*>& IconArray, TArray<UAbilityButton*>& ButtonArray);
	// Utility function to get enum value as string
	static FString GetEnumValueAsString(const FString& EnumName, int32 EnumValue);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	AAbilityUnit* GetOwnerActor() {
		return OwnerAbilityUnit;
	}

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilityIcons();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetVisibleAbilityButtonCount();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ClearAbilityArray();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	ACustomControllerBase* ControllerBase;
	
	// --- Assignment per unit tier class (02.09.2026) --------------------------------------
	// So far the chooser only affected the one selected unit. With the tier class tags
	// Units.Tier.1-4 on the units a whole class can be equipped
	// at once instead. Default is T1.

	/** 1-4. Corresponds to Units.Tier.N. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tier")
	int32 SelectedTier = 1;

	/** Text below the buttons. The selection is a template: it applies to the whole class
	 *  *  and is automatically applied to units built later. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tier")
	FText TierHintText = NSLOCTEXT("RTSUnitTemplate", "TierHint",
		"Applies to every unit of this class - new units get it automatically.");

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Tier")
	void SetSelectedTier(int32 Tier);

	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Tier")
	int32 GetSelectedTier() const { return SelectedTier; }

	/** The tag for the current selection, e.g. Units.Tier.1. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Tier")
	FGameplayTag GetSelectedTierTag() const;

	/** For greying out the buttons: does any unit of this class have points at all? */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Tier")
	bool IsTierSpendable(int32 Tier) const;

	/** Grants the ability to the entire chosen tier class. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Tier")
	void SpendAbilityForSelectedTier(EGASAbilityInputID AbilityID, int32 AbilityIndex);

	/** Greys out buttons without operable units and sets the hint text. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Tier")
	void RefreshTierButtons();

	// --- Slot buttons: icon instead of number, tooltip, visible selection (02.09.2026) ----
	// The buttons Offensive_0..3 / Defensive_0..3 / Attack_0..3 / Throw_0..3 only carried the
	// digits 1-4. Each now gets the icon of the ability it occupies, a tooltip
	// and - if it is the chosen index - a visible highlight.

	/** Accent colour of the faction; set in the widget Blueprint. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Style")
	FLinearColor AccentColor = FLinearColor(0.114f, 0.541f, 0.918f, 1.f);

	/** Colour of a slot that carries no ability. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Style")
	FLinearColor EmptySlotColor = FLinearColor(0.10f, 0.12f, 0.15f, 1.f);

	/** Fill of the buttons. Dark and the same in BOTH states - highlighting is done via the frame. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "AbilityChooser|Auswahl")
	FLinearColor SlotFillColor = FLinearColor(0.05f, 0.06f, 0.08f, 0.92f);

	/** Frame thickness of the chosen button in pixels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "AbilityChooser|Auswahl", meta = (ClampMin = "0.0"))
	float SelectionOutlineWidth = 3.f;

	/** Corner radius of the buttons. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "AbilityChooser|Auswahl", meta = (ClampMin = "0.0"))
	float SlotCornerRadius = 6.f;

	/**
	 * Gives a button a dark background and - if chosen - a frame in the accent colour.
	 *
	 * Before, the chosen button was coloured FULL AREA in the accent colour. The icon lay
	 * on it and got lost in it; reported on 10.09.2026 as "hard to tell what was
	 * selected". A frame leaves the middle free, so the icon stays the main thing.
	 */
	void TurnSelectionBoxOn(class UButton* ButtonWidget, bool bChosen);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Style")
	void RefreshSlotButtons();

};