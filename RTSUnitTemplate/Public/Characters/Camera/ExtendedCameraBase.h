// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "CameraBase.h" // Include the header file for ACameraBase
#include "Widgets/AbilityChooser.h"
#include "Widgets/MinimapWidget.h" 
#include "Widgets/ResourceWidget.h"
#include "Widgets/TaggedUnitSelector.h"
#include "Widgets/TalentChooser.h"
#include "Widgets/UnitWidgetSelector.h"
#include "Widgets/WinConditionWidget.h"
#include "Widgets/MapMenuWidget.h"
#include "Widgets/StoryWidgetBase.h"
#include "Widgets/AttributeTreeWidget.h"
#include "Widgets/FormationSelectorWidget.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "GameplayTagContainer.h"
#include "ExtendedCameraBase.generated.h"

class ALevelUnit;
class UEnhancedInputComponentBase;

/**
 * Designer-tunable depth-of-field / blur applied to the camera's post-process while a
 * full-screen Tab menu (or the map / Esc menu) is open. Defaults are a gentle
 * "frosted-glass" blur that keeps the scene readable. Consumed by AExtendedCameraBase::UpdateViewportBlur().
 *
 * To reproduce the legacy full-screen white-out set:
 *   Fstop = 0.1, MinFstop = 0.1, FocalDistance = 1.0, SensorWidth = 1000.0,
 *   DepthBlurAmount = 1.0, DepthBlurRadius = 100.0,
 *   FocalRegion = 0, NearTransitionRegion = 0, FarTransitionRegion = 0.
 */
USTRUCT(BlueprintType)
struct FRTSViewportBlurSettings
{
	GENERATED_BODY()

	/** Master switch. When false, UpdateViewportBlur() never applies blur and always clears the DoF overrides. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur")
	bool bBlurEnabled = true;

	/** Cinematic-DoF aperture (f-number). LOWER = stronger blur. Real lenses ~f/1.4-f/22; legacy white-out used 0.1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "0.1", UIMin = "1.0", UIMax = "22.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldFstop = 2.0f;

	/** Smallest f-number the simulated diaphragm can reach. Keep <= Fstop. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "0.1", UIMin = "1.0", UIMax = "22.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldMinFstop = 1.2f;

	/** World-space distance (cm) to the in-focus plane. Small = whole distant scene out of focus; legacy used 1.0 cm. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "1.0", UIMin = "10.0", UIMax = "100000.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldFocalDistance = 10.0f;

	/** Sensor width (mm). Larger = shallower DoF (more blur). Full-frame ~36, Super-35 ~24.576; legacy used 1000. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "0.1", UIMin = "1.0", UIMax = "1000.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldSensorWidth = 24.576f;

	/** Distance ("depth") blur amount: engine reads this as the depth in km at which 50% of DepthBlurRadius is reached. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "0.000001", UIMin = "0.0", UIMax = "4.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldDepthBlurAmount = 1.0f;

	/** Max distance-blur radius (px @1920). Main "blur everything" knob. Legacy used 100 (full-frame smear). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur",
		meta = (ClampMin = "0.0", UIMin = "0.0", UIMax = "100.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldDepthBlurRadius = 4.0f;

	/** Mobile DoF fully-in-focus region width (cm). Inert under desktop cinematic DoF; drives mobile/ES31 blur. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur|Mobile DoF",
		meta = (ClampMin = "0.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldFocalRegion = 0.0f;

	/** Mobile DoF near transition region (cm). Inert under desktop cinematic DoF; drives mobile/ES31 blur. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur|Mobile DoF",
		meta = (ClampMin = "0.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldNearTransitionRegion = 0.0f;

	/** Mobile DoF far transition region (cm). Inert under desktop cinematic DoF; drives mobile/ES31 blur. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur|Mobile DoF",
		meta = (ClampMin = "0.0", EditCondition = "bBlurEnabled"))
	float DepthOfFieldFarTransitionRegion = 0.0f;
};

/**
 * ExtendedCameraBase is a child class of ACameraBase
 */
UCLASS()
class RTSUNITTEMPLATE_API AExtendedCameraBase : public ACameraBase
{
	GENERATED_BODY()

public:

	AExtendedCameraBase(const FObjectInitializer& ObjectInitializer);
	
	// Override the BeginPlay function
	virtual void BeginPlay() override;

	/** Removes the Tab hint from the viewport - it hangs on Slate, not on the actor. */
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	UFUNCTION(Client, Reliable)
	void Client_UpdateWidgets(UUnitWidgetSelector* NewWidgetSelector, UTaggedUnitSelector* NewTaggedSelector, UResourceWidget* NewResourceWidget);
	
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool SetupResourceWidget(AExtendedControllerBase* CameraControllerBase);
	// Override the Tick function
	virtual void Tick(float DeltaTime) override;
	
	virtual void SetupPlayerInputComponent(class UInputComponent* PlayerInputComponent) override;

protected:
	/** Binds ONLY camera-rig movement: WASD pan, Q/E rotate, X/Y + scroll zoom,
	 *  middle-mouse orbit, Space zoom-toggle, P orbit-move. A read-only pawn keeps this. */
	virtual void BindCameraInputActions(class UEnhancedInputComponentBase* EIC);

	/** Binds selection / commands / abilities / control-groups / UI toggles / modifier keys.
	 *  Override to an empty body in a spectator pawn to make the pawn read-only. */
	virtual void BindGameplayInputActions(class UEnhancedInputComponentBase* EIC);

public:

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SwitchControllerStateMachine(const FInputActionValue& InputActionValue, int32 NewCameraState);

	// ============================================================================================
	// Key bindings (09.11.2026). The keys that were previously hard-wired as W_Pressed, 1_Pressed ... in
	// the IMC now go through URTSKeyBindingSubsystem: the controller passes each key on to
	// HandleBoundKey, and ApplyInputMappingContext removes exactly these keys from the IMC.

	/**
	 * Off = the camera keeps the old fixed keys from the IMC and ignores the layout. For projects
	 * whose IMC maps the per-key actions to other keys.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Keys")
	bool bUseKeyLayout = true;

	/** Called by ACameraControllerBase::InputKey for every key event. True when the key belongs to the layout. */
	bool HandleBoundKey(const FKey& Key, EInputEvent Event);

	/** Runs the action of a layout key. bPressed false = the key was let go. */
	void ExecuteKeyAction(ERTSKeyAction Action, bool bPressed);

	/** "CTRL + 1" in the active layout - what tooltips show. Empty when the action has no key. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Keys")
	FText GetKeyBindingText(ERTSKeyAction Action) const;

	/** Opens the Modern / Classic / User defined choice over everything. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Keys")
	void OpenKeyLayoutChoice();

	/** The key list (URTSKeyBindingListWidget) - the user-defined layout is edited there. FocusKey marks its rows. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Keys")
	void OpenKeyboardEditor(FKey FocusKey);

	/** Closes the layout choice / keyboard window if one is open. True when something was closed. */
	bool CloseKeyLayoutWindows();

	/** The class used for the keyboard window: the HUD's control widget class if it is one, else UControlWidget. */
	TSubclassOf<class UControlWidget> GetKeyboardWidgetClass() const;

protected:
	UFUNCTION()
	void OnKeyBindingsChanged();

	/** Keys the layout held down at press time - the release goes to the same action even if Ctrl was let go in between. */
	TMap<FKey, ERTSKeyAction> HeldLayoutKeys;

	/** Copy of MappingContext without the keys of the layout - this one is registered, not the asset. */
	UPROPERTY(Transient)
	TObjectPtr<UInputMappingContext> FilteredMappingContext;

	virtual void ApplyInputMappingContext() override;

public:

	// ============================================================================================
	// LUX-ANPASSUNG (16.08.2026) - left click fires in direct control.
	// See Input_LeftClick_Pressed/Released in the .cpp. Carry this over when merging into the original
	// template. Deliberately WITHOUT UFUNCTION/UPROPERTY - pure C++ members so the UHT parser
	// does not pick up any of it.
	// ============================================================================================
	// true if the left click triggered the ability instead of the click routine. Needed on
	// release to end the hold cleanly.
	bool bLuxLeftClickWasAbility = false;

	// Shared condition for press and release: CameraUnit set, direct control active,
	// not following the mouse, and Shift is NOT pressed (Shift = old routine).
	bool LuxUseLeftClickAsAbility(class ACameraControllerBase* CameraControllerBase) const;
	// ===================== ENDE LUX-ANPASSUNG ======================================================

	/** Handles Enhanced Keyboard Inputs */

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_LeftClick_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_LeftClick_Released(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_RightClick_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_G_Pressed(const FInputActionValue& InputActionValue, int32 CamState);

	// Cycles the group formation shape (rectangle -> circle -> half circle -> wedge).
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_C_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_A_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Alt_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Alt_Released(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Ctrl_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Ctrl_Released(const FInputActionValue& InputActionValue, int32 CamState);

	/**
	 * Does the mouse stay locked in the window when opening the Tab/Esc interface?
	 *
	 * Tab and Esc switch to GameAndUI and hard-coded EMouseLockMode::DoNotLock.
	 * So the project setting DefaultViewportMouseLockMode=LockAlways had no effect after the first
	 * key press - the pointer could leave the window.
	 *
	 * On (default): the lock wanted in the project settings is preserved.
	 * Off: old behaviour, the pointer may leave the window in UI mode.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bKeepMouseLockedInUiMode = true;

	/** Sets the GameAndUI mode including the desired mouse lock. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ApplyGameAndUiInputMode();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Tab_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Tab_Released(const FInputActionValue& InputActionValue, int32 CamState);

	void Input_V_Pressed(const FInputActionValue& InputActionValue, int32 CamState);

	void Input_Tab_Released_BP(int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Shift_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Shift_Released(const FInputActionValue& InputActionValue, int32 CamState);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void Input_Esc_Pressed(const FInputActionValue& InputActionValue, int32 CamState);
	/** Handles Enhanced Keyboard Inputs */

	bool IsOwnedByLocalPlayer();


	/** The class of Minimap Widget to create. Assign this in the Blueprint editor for this camera pawn. */
	//UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	//class UWidgetComponent* MinimapWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMinimapWidget* Minimap; 
	// Abilitys + Talents /////

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UTalentChooser* TalentChooserWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UAbilityChooser* AbilityChooserWidget;

	// Radial attribute tree (alternative to the TalentChooser), shown on tab 4.
	// Wired from the MainHUD BP: place a UAttributeTreeWidget in your MainHUD and assign it here via
	// SetAttributeTreeWidget in EventPreConstruct (as BP_MainHUD/BP_MainHUD_2 do), like TalentChooserWidget.
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UAttributeTreeWidget* AttributeTreeWidget;

	// REMOVED on 20.09.2026: Server_InvestAttributeTreeNode and Server_ResetAttributeTree.
	// Replaced by the two team versions below - no Blueprint called them (checked).

	/**
	 * Invests ONE point of the team into the node and applies it immediately to all matching
	 * units.
	 *
	 * The team number is NOT passed in but read on the server from the own controller
	 * - a client could otherwise invest into the tree of another faction.
	 */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_InvestTeamAttributeTreeNode(FName NodeId);

	/** Resets the tree of the OWN team: refunds to the team pool, clears all units. */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_ResetTeamAttributeTree();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void SetUserWidget(AUnitBase* SelectedActor);
	// Abilitys + Talents /////

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UUnitWidgetSelector* UnitSelectorWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UTaggedUnitSelector* TaggedSelectorWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UResourceWidget* ResourceWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UWinConditionWidget* WinConditionWidget;

	/**
	 * Fallback in case no HUD created the WinConditionWidget.
	 *
	 * So far WinConditionWidget is set EXCLUSIVELY by the MainHUD Blueprints
	 * (BP_MainHUD_Singu_AH, _Xeno_AH, _Spectator_AH). On maps running a different HUD
	 * - the prologue e.g. runs with the WeaponSelectionHUD - the pointer stayed null, and
	 * ShowWinConditionWidget returned silently: the GOAL button did nothing without
	 * anything looking like an error.
	 *
	 * If this class is set, ShowWinConditionWidget creates the widget itself when needed.
	 * If a HUD already created it, it stays untouched - so there is never a second one.
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UWinConditionWidget> WinConditionWidgetClass;

	/**
	 * The widget created by the fallback itself - stored separately, NOT the same field.
	 *
	 * A HUD can later overwrite WinConditionWidget with its own (measured on Level_3a:
	 * the fallback on button press, the HUD 20 s later). Without this second pointer
	 * one would have lost track of the first, and it would hang as an orphan in the viewport
	 * two displays on top of each other.
	 */
	UPROPERTY()
	UWinConditionWidget* FallbackWinConditionWidget = nullptr;

	FTimerHandle WinConditionDisplayTimerHandle;
	FTimerHandle InitialWinConditionDelayTimerHandle;

	/** Win condition narration (URTSUnitTemplateSettings::bNarrateWinConditions) - local player only. */
	FTimerHandle WinConditionNarrationTimerHandle;
	bool bWinConditionStartNarrated = false;
	void NarrateWinCondition(bool bGameStart);
	void ScheduleWinConditionNarration(float Delay, bool bGameStart);

	/** The recording of a narration sentence (URTSUnitTemplateSettings::NarrationVoiceTable), else null. */
	class USoundBase* FindNarrationVoice(const FString& Sentence);
	/** NarrationVoiceTable by lower-case text; read on first use. */
	TOptional<TMap<FString, TSoftObjectPtr<class USoundBase>>> NarrationVoices;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ShowWinConditionWidget(float Duration);

	void HideWinConditionWidget();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool InitializeWinConditionDisplay();

	UFUNCTION()
	void OnWinConditionChanged(AWinLoseConfigActor* Config, EWinLoseCondition NewCondition);

	UFUNCTION()
	void OnTagProgressUpdated(AWinLoseConfigActor* Config);

	UFUNCTION()
	void OnTeamIdChanged_Internal(int32 NewTeamId);

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMapMenuWidget* MapMenuWidget;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UStoryWidgetBase* StoryWidget;

	// Formation picker (one icon button per EGridShape, same effect as the C hotkey).
	// Wired from the MainHUD BP: place a UFormationSelectorWidget in your MainHUD and assign it
	// here via SetFormationSelectorWidget in EventPreConstruct, as BP_MainHUD/BP_MainHUD_2 do.
	// BlueprintReadWrite is what generates that setter node - do not drop it.
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UFormationSelectorWidget* FormationSelectorWidget;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TagTime = 0.5f;
	
	int32 TabMode = 1;

	float FKeyHoldTimes[6];
	bool bFKeyTagAssigned[6];
	bool bFKeyPressed[6];
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateTabModeUI();

	/**
	 * Show talent and ability chooser for the Tab views.
	 *
	 * Deliberately separate from SetUserWidget: that one is attached to the selection button via SetWidgets
	 * and must NOT expand the AbilityChooser, the Tab path here however should.
	 */
	void ShowChoosersForTabMode(class AUnitBase* TargetUnit);

	/**
	 * Back to the start view (TabMode 1) and clean up the interface accordingly.
	 *
	 * 1 and not 0: that is the value the game starts with and the one
	 * ACustomControllerBase resets to. The next Tab press continues from there.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ShowStartScreen();

	// --- Hint "Tab for the next view" (19.09.2026) --------------------------------------------
	//
	// The Tab key cycles through five views (0 = default, 1 Resource, 2 Control,
	// 3 WinCondition, 4 attribute tree). That it goes on at all was written nowhere - therefore
	// UpdateTabHint() shows the hint at the bottom right as soon as TabMode != 0. In the
	// default view it deliberately stays off.
	//
	// Deliberately as Slate content on the viewport instead of a widget in the HUD Blueprint: this way it
	// works without wiring for BOTH faction HUDs and for every map. Font and colour are
	// configurable so the plugin does not point hard at project content - the default path
	// hits the project's ChakraPetch but degrades to nothing instead of an error if
	// another project does not have the font.

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FText TabHintText = FText::FromString(TEXT("PRESS TAB FOR NEXT SCREEN"));

	/** Label of the button that leads back to the start view. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FText TabBackText = FText::FromString(TEXT("BACK TO GAME"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FSoftObjectPath TabHintFontPath = FSoftObjectPath(TEXT("/Game/AIGenerated/Fonts/ChakraPetch-SemiBold_Font.ChakraPetch-SemiBold_Font"));

	/** TEXT_LIGHT from the design system. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FLinearColor TabHintColor = FLinearColor(0.82f, 0.89f, 0.96f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	int32 TabHintFontSize = 16;

	/** Distance to the lower right corner. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FMargin TabHintPadding = FMargin(0.f, 0.f, 48.f, 28.f);

	void UpdateTabHint();

private:
	TSharedPtr<class SWidget> TabHintSlateWidget;

	// Shared bodies of the HandleState_* key handlers (the BlueprintCallable functions stay as thin wrappers).
	// PressedState is one of the controller's W/S/A/D/Zoom state fields (1 = pressed, 2 = released).
	void BeginMoveKey(ACameraControllerBase* CameraControllerBase, int& PressedState);
	void BeginMoveKey_NoCtrl(ACameraControllerBase* CameraControllerBase, int& PressedState);
	void BeginZoomKey(ACameraControllerBase* CameraControllerBase, int& ZoomState, CameraData::CameraState ZoomCameraState);
	void BeginHoldRotate(ACameraControllerBase* CameraControllerBase, bool& RotatingFlag, CameraData::CameraState HoldCameraState);
	/** _NoCtrl rotation: while locked on a unit with tag the direction is mirrored (the other flag turns). */
	void SetRotate_NoCtrl(ACameraControllerBase* CameraControllerBase, bool& RotatingFlag, bool& MirroredFlag, bool bOn, CameraData::CameraState HoldCameraState);

public:

	/** Designer-tunable blur applied by UpdateViewportBlur() while a Tab / map / Esc menu is open. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur")
	FRTSViewportBlurSettings BlurSettings;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateViewportBlur(bool bEnable);

	/**
	 * Closes the map menu completely - visibility, control lock AND blur.
	 *
	 * Input_Esc_Pressed does exactly these three steps too. Whoever only sets the
	 * visibility leaves the blur in place and the controls locked; the player then sees a
	 * blurred image and cannot get to the game.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CloseMapMenu();

	/** Opens the map menu (visibility, control block, blur) without touching abilities or the selection. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OpenMapMenu();

	/** True while the map menu is shown in any visible state (Visible, HitTestInvisible, SelfHitTestInvisible). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsMapMenuOpen() const;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetSelectorWidget(int Id, AUnitBase* SelectedActor);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateSelectorWidget();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool InitUnitSelectorWidgetController(ACustomControllerBase* WithPC);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool InitTaggedSelectorWidgetController(ACustomControllerBase* WithPC);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool InitAbiltiyChooserWidgetController(ACustomControllerBase* WithPC);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnAbilityInputDetected(EGASAbilityInputID InputID, AGASUnit* SelectedUnit, const TArray<TSubclassOf<UGameplayAbilityBase>>& AbilitiesArray);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ExecuteOnAbilityInputDetected(EGASAbilityInputID InputID, ACameraControllerBase* CamController);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AutoAdjustTalentChooserPosition = true;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveW(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveW(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveS(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveS(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveA(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveA(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveD(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveD(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomIn(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomIn(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomOut(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomOut(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_LockOnCharacter();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_OrbitAndMove();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_SpawnEffects(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateLeft(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateLeft(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateRight(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateRight(ACameraControllerBase* CameraControllerBase);
	// Add other state handling functions as needed...
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveW_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveW_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveS_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveS_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveA_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveA_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveD_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveD_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomIn_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomIn_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomOut_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomOut_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateLeft_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateLeft_NoCtrl(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateRight_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateRight_NoCtrl(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_TPressed(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_PPressed(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_OPressed(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityArrayIndex(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityUnitIndex(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ScrollZoom(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MiddleMousePressed(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MiddleMouseReleased(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityOne(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityTwo(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityThree(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityFour(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilityFive(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_AbilitySix(ACameraControllerBase* CameraControllerBase);
};