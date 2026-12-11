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

	/** Raeumt den Tab-Hinweis vom Viewport - er haengt an Slate, nicht am Aktor. */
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
	// Tastaturbelegung (09.11.2026). Die Tasten, die frueher fest als W_Pressed, 1_Pressed ... im
	// IMC hingen, laufen jetzt ueber URTSKeyBindingSubsystem: der Controller reicht jede Taste an
	// HandleBoundKey weiter, und ApplyInputMappingContext nimmt genau diese Tasten aus dem IMC.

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
	// LUX-ANPASSUNG (16.08.2026) â€” Linksklick feuert in der Direktsteuerung.
	// Siehe Input_LeftClick_Pressed/Released in der .cpp. Beim Uebernehmen ins Original-Template
	// mitnehmen. Bewusst OHNE UFUNCTION/UPROPERTY - reine C++-Member, damit der UHT-Parser
	// nichts davon einsammelt.
	// ============================================================================================
	// true, wenn der Linksklick statt der Klick-Routine die Faehigkeit ausgeloest hat. Wird beim
	// Loslassen gebraucht, um das Halten sauber zu beenden.
	bool bLuxLeftClickWasAbility = false;

	// Gemeinsame Bedingung fuer Press und Release: CameraUnit gesetzt, Direktsteuerung aktiv,
	// folgt nicht der Maus, und Shift ist NICHT gedrueckt (Shift = alte Routine).
	bool LuxUseLeftClickAsAbility(class ACameraControllerBase* CameraControllerBase) const;
	// ===================== ENDE LUX-ANPASSUNG ===================================================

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
	 * Bleibt die Maus beim Oeffnen der Tab-/Esc-Oberflaeche im Fenster eingesperrt?
	 *
	 * Tab und Esc schalten auf GameAndUI um und setzten dabei fest EMouseLockMode::DoNotLock.
	 * Damit war die Projekteinstellung DefaultViewportMouseLockMode=LockAlways nach dem ersten
	 * Tastendruck wirkungslos - der Zeiger konnte aus dem Fenster wandern.
	 *
	 * An (Vorgabe): der in den Projekteinstellungen gewuenschte Einschluss bleibt erhalten.
	 * Aus: altes Verhalten, der Zeiger darf im UI-Modus aus dem Fenster.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bKeepMouseLockedInUiMode = true;

	/** Setzt den GameAndUI-Modus samt gewuenschtem Maus-Einschluss. */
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

	// ENTFERNT am 20.09.2026: Server_InvestAttributeTreeNode und Server_ResetAttributeTree.
	// Ersetzt durch die beiden Team-Fassungen unten - kein Blueprint rief sie auf (geprueft).

	/**
	 * Investiert EINEN Punkt des Teams in den Knoten und wendet ihn sofort auf alle passenden
	 * Einheiten an.
	 *
	 * Die Teamnummer wird NICHT uebergeben, sondern auf dem Server aus dem eigenen Controller
	 * gelesen - ein Client koennte sonst in den Baum einer fremden Fraktion investieren.
	 */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_InvestTeamAttributeTreeNode(FName NodeId);

	/** Setzt den Baum des EIGENEN Teams zurueck: erstattet in den Teamtopf, leert alle Einheiten. */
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
	 * Rueckfall, falls kein HUD das WinConditionWidget erzeugt hat.
	 *
	 * Gesetzt wird WinConditionWidget bisher AUSSCHLIESSLICH von den MainHUD-Blueprints
	 * (BP_MainHUD_Singu_AH, _Xeno_AH, _Spectator_AH). Auf Karten, die ein anderes HUD fahren -
	 * der Prologue etwa laeuft mit dem WeaponSelectionHUD -, blieb der Zeiger null, und
	 * ShowWinConditionWidget kehrte still zurueck: der GOAL-Knopf tat nichts, ohne dass
	 * irgendetwas nach Fehler aussah.
	 *
	 * Ist diese Klasse gesetzt, legt ShowWinConditionWidget das Widget bei Bedarf selbst an.
	 * Hat ein HUD es bereits erzeugt, bleibt es unberuehrt - es entsteht also nie ein zweites.
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UWinConditionWidget> WinConditionWidgetClass;

	/**
	 * Das vom Rueckfall selbst erzeugte Widget - getrennt gemerkt, NICHT dasselbe Feld.
	 *
	 * Ein HUD kann WinConditionWidget spaeter mit seinem eigenen ueberschreiben (auf Level_3a
	 * gemessen: beim Knopfdruck der Rueckfall, 20 s spaeter das HUD). Ohne diesen zweiten Zeiger
	 * haette man den Ueberblick ueber das erste verloren und es haenge als Waise im Viewport -
	 * zwei uebereinanderliegende Anzeigen.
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
	 * Talent- und AbilityChooser fuer die Tab-Ansichten zeigen.
	 *
	 * Absichtlich getrennt von SetUserWidget: dieses haengt ueber SetWidgets am Auswahlknopf
	 * und darf den AbilityChooser NICHT aufklappen, der Tab-Weg hier dagegen schon.
	 */
	void ShowChoosersForTabMode(class AUnitBase* TargetUnit);

	/**
	 * Zurueck auf die Startansicht (TabMode 1) und die Oberflaeche entsprechend aufraeumen.
	 *
	 * 1 und nicht 0: das ist der Wert, mit dem das Spiel startet und auf den auch
	 * ACustomControllerBase zuruecksetzt. Der naechste Tab-Druck geht von dort aus weiter.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ShowStartScreen();

	// --- Hinweis "Tab fuer die naechste Ansicht" (19.09.2026) ---------------------------------
	//
	// Die Tab-Taste blaettert durch fuenf Ansichten (0 = Standard, 1 Resource, 2 Control,
	// 3 WinCondition, 4 Attributbaum). Dass es ueberhaupt weitergeht, stand nirgends - deshalb
	// blendet UpdateTabHint() den Hinweis unten rechts ein, sobald TabMode != 0 ist. In der
	// Standardansicht bleibt er bewusst aus.
	//
	// Bewusst als Slate-Inhalt am Viewport statt als Widget im HUD-Blueprint: so gilt er ohne
	// Verdrahtung fuer BEIDE Fraktions-HUDs und fuer jede Karte. Schrift und Farbe sind
	// einstellbar, damit das Plugin nicht hart auf Projektinhalte zeigt - der Standardpfad
	// trifft die ChakraPetch des Projekts, laeuft aber ins Leere statt in einen Fehler, wenn
	// ein anderes Projekt die Schrift nicht hat.

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FText TabHintText = FText::FromString(TEXT("PRESS TAB FOR NEXT SCREEN"));

	/** Beschriftung des Knopfes, der zurueck auf die Startansicht fuehrt. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FText TabBackText = FText::FromString(TEXT("BACK TO GAME"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FSoftObjectPath TabHintFontPath = FSoftObjectPath(TEXT("/Game/AIGenerated/Fonts/ChakraPetch-SemiBold_Font.ChakraPetch-SemiBold_Font"));

	/** TEXT_LIGHT aus dem Designsystem. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FLinearColor TabHintColor = FLinearColor(0.82f, 0.89f, 0.96f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	int32 TabHintFontSize = 16;

	/** Abstand zur unteren rechten Ecke. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tab")
	FMargin TabHintPadding = FMargin(0.f, 0.f, 48.f, 28.f);

	void UpdateTabHint();

private:
	TSharedPtr<class SWidget> TabHintSlateWidget;

public:

	/** Designer-tunable blur applied by UpdateViewportBlur() while a Tab / map / Esc menu is open. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Camera|Blur")
	FRTSViewportBlurSettings BlurSettings;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateViewportBlur(bool bEnable);

	/**
	 * Schliesst das Kartenmenue vollstaendig - Sichtbarkeit, Steuerungssperre UND Blur.
	 *
	 * Genau diese drei Schritte macht auch Input_Esc_Pressed. Wer nur die Sichtbarkeit
	 * setzt, laesst den Blur stehen und die Steuerung gesperrt; der Spieler sieht dann ein
	 * verschwommenes Bild und kommt nicht ans Spiel.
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
	void HandleState_MoveW_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveW_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveS_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveS_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveA_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveA_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_MoveD_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopMoveD_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomIn_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomIn_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_ZoomOut_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopZoomOut_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateLeft_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateLeft_NoStrg(ACameraControllerBase* CameraControllerBase);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_RotateRight_NoStrg(ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleState_StopRotateRight_NoStrg(ACameraControllerBase* CameraControllerBase);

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