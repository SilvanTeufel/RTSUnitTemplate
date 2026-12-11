// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AbilityUnit.h"
#include "NiagaraComponent.h"
#include "Actors/AreaDecalComponent.h"
#include "TimerManager.h"
#include "UObject/WeakObjectPtr.h"

class UStaticMeshComponent;
class AStaticMeshActor;
class UMassActorBindingComponent;
class UInstancedStaticMeshComponent;
class UNiagaraComponent;

#include "MassUnitBase.generated.h"

class AUnitBase;

/**
 * Up-and-down movement of one ISM while the unit works: casting, or (buildings) extracting resources.
 * Set it on the Blueprint defaults; it is applied in BeginPlay, no graph code needed.
 * Same effect as MulticastCastOscillateISM.
 */
USTRUCT(BlueprintType)
struct RTSUNITTEMPLATE_API FCastOscillationSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation")
	bool bEnabled = false;

	/** Name of the ISM component to move (e.g. an additional ISM "Dynamic"). It is registered as additional ISM automatically. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	FName ISMComponentName = TEXT("Dynamic");

	/** Upper turning point, relative to the rest position. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	float TopOffsetZ = 500.f;

	/** Lower turning point, relative to the rest position (above 0 so it does not go all the way down). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	float LowOffsetZ = 100.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled", ClampMin = "0.01"))
	float CyclesPerSecond = 0.2f;

	/** How quickly it follows the swing and returns to rest. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled", ClampMin = "0.01"))
	float FollowSpeed = 3.f;

	/** Spin around the unit's up axis while working (degrees per second; 0 = no spin). Keeps the ISM's own rotation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	float YawDegreesPerSecond = 30.f;

	/** Direction of the swing in actor space: (0,0,1) = up and down, (1,0,0) = along the building's length.
	 *  TopOffsetZ / LowOffsetZ are the two turning points along this axis. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	FVector MoveAxis = FVector::UpVector;

	/** Rock back and forth around MoveAxis while working: total range in degrees (180 = half a turn one way,
	 *  then back; 0 = off). An arch stays above the ground this way. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled", ClampMin = "0", ClampMax = "360"))
	float SwingDegrees = 0.f;

	/** Rocking speed (full back-and-forth cycles per second). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled", ClampMin = "0.01"))
	float SwingCyclesPerSecond = 0.2f;

	/** The moving part (e.g. the ring) is baked into the unit's ONE mesh as its own material slot instead of an
	 *  extra ISM. The motion then goes into custom data VertexCustomDataIndex (+0 offset along MoveAxis in mesh
	 *  units, +1 swing degrees, +2 yaw degrees) and the material of that slot moves its vertices
	 *  (MF_VertexPartMotion_AH, switch UseVertexPartMotion). ISMComponentName is ignored then. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled"))
	bool bVertexInMainMesh = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cast Oscillation", meta = (EditCondition = "bEnabled && bVertexInMainMesh", ClampMin = "0"))
	int32 VertexCustomDataIndex = 37;
};

/**
 *
 */
UCLASS()
class RTSUNITTEMPLATE_API AMassUnitBase : public AAbilityUnit
{
	GENERATED_BODY()

public:

	/**
	 * Zeichnet das HUD die Healthbars selbst (AHUDBase::bEnableHealthBars)?
	 *
	 * WOFUER: ist das der Fall, darf die Healthbar-WidgetComponent je Einheit weder sichtbar
	 * sein noch ticken - sie zeigte sonst denselben Balken ein zweites Mal und kostet dabei
	 * das Meiste. Gemessen am 17.09.2026 auf LevelSix mit 255 Einheiten: der Spiel-Thread
	 * braucht 16,37 ms von 16,39 ms Bildzeit, davon 11,59 ms in TickActors, und von den 816
	 * Ticks entfallen 255 auf genau diese WidgetComponents. Eine WidgetComponent kostet nicht
	 * nur den Tick, sondern ein eigenes Render-Target.
	 *
	 * WARUM ALS EIGENE FUNKTION: die Entscheidung stand bisher an vier Stellen verteilt, und
	 * drei weitere Stellen setzten die Sichtbarkeit wieder auf true, ohne sie zu pruefen -
	 * unter anderem der Besitzer einer Squad-Healthbar. Genau daraus entstand das gemeldete
	 * "die Balken poppen manchmal auf": eine Stelle schaltet aus, eine andere wieder ein.
	 *
	 * Das Ergebnis wird nach dem ersten Treffer gemerkt. Beim BeginPlay der Einheiten gibt es
	 * den PlayerController samt HUD naemlich oft noch nicht - die Pruefung lief dann ins Leere
	 * und die Widgets blieben an.
	 */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Performance")
	bool ZeichnetHudDieHealthbars() const;

	/** Schaltet die Healthbar-WidgetComponent passend zum HUD. Liefert true, wenn das HUD zeichnet. */
	bool HealthbarWidgetNachHudSchalten();

	/** Sichtbarkeit UND Tick der Healthbar-WidgetComponent gemeinsam setzen. */
	void SetzeHealthbarWidgetAktiv(bool bAktiv);

protected:
	/**
	 * Die Pose nur auswerten, wenn das Mesh tatsaechlich gezeichnet wird.
	 *
	 * Aus fuer Einheiten, deren Knochen auch unsichtbar gebraucht werden. Siehe BeginPlay().
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Performance")
	bool bOnlyTickPoseWhenRendered = true;

	/** -1 = noch nicht ermittelt, 0 = nein, 1 = ja. Siehe ZeichnetHudDieHealthbars(). */
	mutable int8 HudZeichnetHealthbars = -1;

public:
	// Helper to apply/clear follow target from parent class
	static void ApplyFollowTargetForUnit(class AUnitBase* ThisUnit, class AUnitBase* NewFollowTarget);
	
	AMassUnitBase(const FObjectInitializer& ObjectInitializer);

	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	UFUNCTION(BlueprintCallable, Category = ISM)
	virtual FVector GetMassActorLocation() const override;

	UFUNCTION(BlueprintCallable, Category = ISM)
	virtual FRotator GetMassActorRotation() const override;

	UFUNCTION(BlueprintCallable, Category = ISM)
	virtual FTransform GetMassActorTransform() const override;

	/**
	 * Zieht den Aktor SOFORT auf die Mass-Lage nach, unabhaengig von der Drosselung.
	 *
	 * WOFUER: UActorTransformSyncProcessor uebertraegt die Mass-Lage bei hohen Einheitenzahlen nur
	 * noch alle bis zu 0,5 s auf den Aktor (siehe ActorSyncScaleStartUnits). Fuer das ZEICHNEN ist
	 * das folgenlos - ISM-Einheiten werden ueber die Instanz gezeichnet, nicht ueber den Aktor.
	 * Wer nur eine POSITION braucht, nimmt GetMassActorLocation() und ist damit immer exakt.
	 *
	 * Diese Funktion ist fuer den dritten Fall: wenn der Aktor SELBST an der richtigen Stelle stehen
	 * muss, weil etwas an ihm haengt oder von ihm ausgeht - ein Projektil aus einem Mesh-Socket, ein
	 * angehefteter Effekt, eine Fahrzeugverladung. Einmal vorher aufgerufen kostet sie nichts
	 * Nennenswertes, weil sie je Schuss und nicht je Bild laeuft.
	 *
	 * Fuer DAUERHAFT angeheftete Sichtbares (Niagara_A/Niagara_B) reicht ein einmaliges Nachziehen
	 * NICHT - solche Einheiten werden stattdessen gar nicht erst gedrosselt, siehe
	 * UActorTransformSyncProcessor::BrauchtAktorJedesBild.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SyncActorTransformFromMass();

	/** Wahr, wenn ein angehefteter Niagara-Effekt sichtbar ist und deshalb jedes Bild mitgefuehrt werden muss. */
	virtual bool HasActiveAttachedEffect() const;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Visual")
	class UDataTable* ISMAnimationDataTable = nullptr;

	/**
	 * Swaps the vertex animation table at runtime and restarts the clip of the current state from it, on the
	 * server and every client. For units with modes (siege tank: travel / deploy / undeploy tables, each mapping
	 * every state to one clip). A play-once clip (StateCustomDataValue 5 or 2) then holds its last frame.
	 * @param ClipDurationSeconds > 0: the clips of this table play in exactly this time (e.g. the cast time of the
	 *        siege ability), whatever PlayRate the table rows say. 0 = table PlayRate.
	 * @param bSetMuzzle          true: also moves every component tagged "ProjectileSpawn" to MuzzleLocation
	 *        (relative), e.g. to the tip of the raised barrel.
	 */
	/**
	 * Ball turrets (MassActorBindingComponent::VertexTurrets3D) for a cast: the ground-capable turret nearest to
	 * WorldPoint turns to it for DurationSeconds, the others go back to the front. Only that turret is then in
	 * the aim mask, so GetProjectileSpawnLocation spawns the shot at its barrel.
	 */
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = "Mass|Turret")
	void MulticastAimTurretsAt(FVector WorldPoint, float DurationSeconds);

	/** Ground-capable ball turret nearest to WorldPoint (INDEX_NONE without VertexTurrets3D). */
	int32 PickCastTurret(const FVector& WorldPoint) const;

	/** World position of a ball turret's pivot (actor transform x pivot). */
	FVector GetVertexTurret3DWorldPivot(int32 TurretIndex) const;

	FVector TurretAimOverridePoint = FVector::ZeroVector;
	double TurretAimOverrideUntil = -1.0;
	int32 TurretAimOverrideTurret = INDEX_NONE;

	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = "Mass|Visual")
	void MulticastSetISMAnimationTable(class UDataTable* NewTable, float ClipDurationSeconds = 0.f, bool bSetMuzzle = false, FVector MuzzleLocation = FVector::ZeroVector);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = ISM)
	UMassActorBindingComponent* MassActorBindingComponent;

	UFUNCTION(BlueprintImplementableEvent, Category = "Mass")
	void OnMassRegistrationFinished();
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = ISM)
	UInstancedStaticMeshComponent* ISMComponent;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ISM")
	TArray<UInstancedStaticMeshComponent*> AdditionalISMComponents;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category= ISM)
	int32 InstanceIndex = INDEX_NONE;

	// Entity-INDEPENDENT cache of the POOLED UUnitVisualManager instance(s) assigned to this actor
	// (shared TargetISM + InstanceIndex). Recorded by UUnitVisualManager::AssignUnitVisual so EndPlay can
	// release the pooled instance directly even when the Mass entity is already gone — the normal
	// RemoveUnitVisual path is entity-gated and no-ops once the entity is inactive, which orphans the ISM
	// (actor destroyed but pooled instance left frozen at its last transform). Non-UPROPERTY on purpose:
	// plain weak ptrs, and it must survive MassEntityHandle.Reset().
	struct FCachedPooledVisual
	{
		TWeakObjectPtr<UInstancedStaticMeshComponent> TargetISM;
		int32 InstanceIndex = INDEX_NONE;
	};
	TArray<FCachedPooledVisual> CachedPooledVisuals;

	// Record (or refresh) a pooled visual instance owned by this actor. Idempotent by (ISM, Index).
	void CachePooledVisual(UInstancedStaticMeshComponent* InTargetISM, int32 InInstanceIndex);

	UPROPERTY(Transient)
	bool bMassVisualsRegistered = false;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsMassUnit = false;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = ISM)
	bool bUseSkeletalMovement = true;

	//UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = ISM)
	//bool bUseIsmWithActorMovement = true;
	
	/**
	 * Where this unit "belongs" when it is spawned - seeded by ARTSGameModeBase near the unit's
	 * waypoint (randomised within PatrolCloseOffset) and copied into
	 * FMassAIStateFragment::StoredLocation by UMassActorBindingComponent.
	 *
	 * Every return-to-post path (chase-abort, idle walk-back) targets StoredLocation. Seeding it
	 * from the raw spawn position made units walk all the way back to spawn after a fight.
	 * Replicated because StoredLocation itself is not, so without it client and server would each
	 * pick their own anchor and fight over the unit's position.
	 *
	 * ZeroVector = not seeded; the spawn position is then used as before.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector SpawnStoredLocation = FVector::ZeroVector;

	/**
	 * Der Patrouillenpunkt, den der SERVER gewuerfelt hat - damit der Client denselben ansteuert.
	 *
	 * Warum das noetig ist: UPatrolRandomStateProcessor und UUnitStateProcessor laufen mit
	 * `Server | Standalone`, also NICHT auf dem Client. Eine Einheit im Zustand PatrolRandom
	 * bekommt dort zwar das Tag (HandleUnitSpawned setzt es), aber kein Prozessor verarbeitet
	 * es - sie bleibt stehen. Gemessen am 14.09.2026: Zustand, NextWaypoint und
	 * TargetWaypointLocation waren auf dem Client vollstaendig vorhanden, es fehlte
	 * ausschliesslich das Ziel.
	 *
	 * Den Punkt auf dem Client selbst zu wuerfeln waere falsch - Server und Client liefen zu
	 * verschiedenen Zielen. Deshalb waehlt ihn weiterhin allein der Server
	 * (SetNewRandomPatrolTarget) und schickt ihn hierueber; der Client folgt nur.
	 *
	 * ZeroVector = kein Patrouillenziel gesetzt.
	 */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = RTSUnitTemplate)
	FVector PatrolTargetLocation = FVector::ZeroVector;

	// Das WUNSCHTEMPO, mit dem der Server gerade zu diesem Punkt laeuft.
	//
	// Ohne diesen Wert kann der Client nicht unterscheiden, ob der Server unterwegs ist oder
	// steht. Gemessen am 14.09.2026: der Server stand acht Sekunden lang bewegungslos in
	// PatrolRandom mit DesiredSpeed=0, waehrend der replizierte Punkt weiter auf ein laengst
	// aufgegebenes Ziel zeigte - der Client rannte dorthin und wurde vom Positionsabgleich
	// staendig zurueckgerissen. Das war das Zappeln und die endlose Laufanimation.
	UPROPERTY(Replicated, BlueprintReadOnly, Category = RTSUnitTemplate)
	float PatrolDesiredSpeed = 0.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsFlying = false;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float FlyHeight = 500.f;

	// --- Visual Effect Replication ---
	UPROPERTY(Replicated)
	uint8 Rep_VE_ActiveEffects = 0;

	UPROPERTY(Replicated)
	FVector Rep_VE_PulsateMinScale = FVector::OneVector;
	UPROPERTY(Replicated)
	FVector Rep_VE_PulsateMaxScale = FVector::OneVector;
	UPROPERTY(Replicated)
	float Rep_VE_PulsateHalfPeriod = 0.f;

	UPROPERTY(Replicated)
	FVector Rep_VE_RotationAxis = FVector::UpVector;
	UPROPERTY(Replicated)
	float Rep_VE_RotationDegreesPerSecond = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_DishSpeedMin = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_DishSpeedMax = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_DishDurationMin = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_DishDurationMax = 0.f;

	// Target ISMs of the effects above, so late-joining clients (and a call made before the Mass
	// visuals were registered) apply them to the right component instead of always ISMComponent.
	// Null rotation target = whole unit (MulticastContinuousUnitRotation).
	UPROPERTY(Replicated)
	TObjectPtr<UInstancedStaticMeshComponent> Rep_VE_RotationTargetISM = nullptr;

	UPROPERTY(Replicated)
	TObjectPtr<UInstancedStaticMeshComponent> Rep_VE_PulsateTargetISM = nullptr;

	UPROPERTY(Replicated)
	TObjectPtr<UInstancedStaticMeshComponent> Rep_VE_DishTargetISM = nullptr;

	// Cast oscillation (bit 4 of Rep_VE_ActiveEffects)
	UPROPERTY(Replicated)
	TObjectPtr<UInstancedStaticMeshComponent> Rep_VE_CastOscTargetISM = nullptr;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscTopZ = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscLowZ = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscCyclesPerSecond = 0.25f;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscFollowSpeed = 3.f;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscYawRate = 0.f;

	UPROPERTY(Replicated)
	FVector_NetQuantizeNormal Rep_VE_CastOscAxis = FVector::UpVector;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscSwingDegrees = 0.f;

	UPROPERTY(Replicated)
	float Rep_VE_CastOscSwingCycles = 0.2f;


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AddEffectTargetFragement = false;

	/** Let the main mesh's emissive blink while the unit works (casting / extracting). Sets per-instance custom
	 *  data 14 to 1; the material (e.g. Material_Master_B: CastBlinkRate, CastBlinkMin) turns it into the blink. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bBlinkEmissiveWhileWorking = false;

	/** Materialize a unit that spawns during the match (not level-placed): per-instance custom data 22 runs from 1
	 *  (invisible) to 0 (complete) over MaterializeOnSpawnDuration seconds of world time, on server and clients;
	 *  23 / 24 = bottom and height of the mesh in local space, so the front runs over exactly the model.
	 *  The unit's material turns it into the effect (MF_SpawnMaterialize_AH). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bMaterializeOnSpawn = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.05", EditCondition = "bMaterializeOnSpawn"))
	float MaterializeOnSpawnDuration = 3.f;

	/** Progress curve like AWorkArea::MaterializePower: amount = progress ^ power (3 = slow start, fast finish). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.1", EditCondition = "bMaterializeOnSpawn"))
	float MaterializeOnSpawnPower = 3.f;

	/** World time the spawn materialize started on this machine; < 0 = not yet. Re-assigned visuals continue it. */
	float MaterializeStartTime = -1.f;

	/**
	 * Pass the cast to the main mesh's material, on server and clients: per-instance custom data 18 = world time
	 * the cast started, 19 = its CastTime, negative once it ended (0 = never cast). Written only when a cast starts or ends -
	 * the material animates from that by itself (e.g. M_XenoCocoon_AH: wobbles harder while casting and swells
	 * up towards the end). Needs a pooled visual (20 custom data floats).
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bCastProgressToMaterial = false;

	/** Let the main mesh's emissive blink for Duration seconds (e.g. after an ability fired), on server and clients.
	 *  Same blink as bBlinkEmissiveWhileWorking, independent of the working state. */
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void MulticastBlinkEmissive(float Duration = 4.f);

	/** World time until which the emissive blinks (set by MulticastBlinkEmissive). */
	float BlinkEmissiveUntil = 0.f;

	/**
	 * Let the emissive blink while the unit attacks and this many seconds after (0 = off), e.g. a tesla coil
	 * that fired. Read from the Mass attack state on every machine (UMassUnitVisualTweenProcessor) - no
	 * network message of its own.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float BlinkEmissiveOnAttack = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AddGameplayEffectFragement = false;

	

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool HealthCompCreated = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bForceWidgetPosition = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int HideHealthBarUnitCount = 200;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool TimerUpdateTriggered = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	class UWidgetComponent* HealthWidgetComp;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HealthWidgetHeightOffset = 150.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector HealthWidgetRelativeOffset;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	//TSubclassOf<UUserWidget> HealthBarWidgetClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	class UWidgetComponent* TimerWidgetComp;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TimerWidgetHeightOffset = 100.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector TimerWidgetRelativeOffset;

protected:
	// Cached widget pointers to avoid repeated casting every tick
	UPROPERTY(Transient)
	class UUnitBaseHealthBar* CachedHealthBarWidget = nullptr;

	UPROPERTY(Transient)
	class UUnitTimerWidget* CachedTimerWidget = nullptr;

public:
	//UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	//UAreaDecalComponent* AreaDecalComponent;

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetInvisibility(bool NewInvisibility);
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool AddStopMovementTagToEntity();

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool AddStopSeparationTagToEntity();

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool RemoveStopSeparationTagFromEntity();

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetSeparationEnabled(bool bEnable);

	// Apply or remove the tag that freezes only X/Y movement (allowing Z updates)
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool ApplyStopXYMovementTag(bool bApply);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool EnableDynamicObstacle(bool Enable);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetUnitAvoidanceEnabled(bool bEnable);

	// Enable or disable nav mesh manipulation for this unit by adding/removing FMassStateDisableNavManipulationTag
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetNavManipulationEnabled(bool bEnable);
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool RemoveStopGameplayEffectTagToEntity();
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool AddStopGameplayEffectTagToEntity();
	
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SwitchEntityTag(UScriptStruct* TagToAdd);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SwitchEntityTagByState(TEnumAsByte<UnitData::EState> UState, TEnumAsByte<UnitData::EState> UStatePlaceholder);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool UpdateEntityStateOnUnload(const FVector& UnloadLocation);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool ResetTarget();
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool EditUnitDetection(bool HasDetection);
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool EditUnitDetectable(bool IsDetectable);
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool FocusEntityTarget(AUnitBase* TargetUnit);

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool IsUnitDetectable();
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool RemoveFocusEntityTarget();

	bool RemoveFriendlyFocusEntityTarget();
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool UpdateEntityHealth(float NewHealth, float CurrentShield = -1.f);
	
	virtual bool UpdateLevelUpTimestamp() override;
	
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SyncTranslation();

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SyncRotation();

	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetTranslationLocation(FVector NewLocation);
	
	// Updates MoveTarget and ClientPrediction fragments to reflect a new location and desired speed
	UFUNCTION(BlueprintCallable, Category = Mass)
	// bScharfstellen=false schreibt nur Ziel und Tempo, laesst bHasData aber unangetastet.
	// Eine scharfe Vorhersage UEBERSTIMMT das Serverziel im UnitMovementProcessor - sie darf
	// deshalb nur entstehen, wenn es wirklich etwas vorherzusagen gibt.
	bool UpdatePredictionFragment(const FVector& NewLocation, float DesiredSpeed = 0.f, bool bScharfstellen = true);

	// Stops Mass movement for this unit by setting MoveTarget to Stand on the server
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool StopMassMovement();
	
	// Fill or clear the path fragment with a list of world-space waypoints. If bClearExistingFirst is true, it resets the queue first.
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool SetPathWaypoints(const TArray<FVector>& NewPoints, bool bClearExistingFirst, bool bAttackToggled = false);
	
	// Clears all queued waypoints in the path fragment.
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool ClearPathWaypoints();
	
	UFUNCTION(NetMulticast, Unreliable)
	void Multicast_UpdateISMInstanceTransform(int32 InstIndex, const FTransform& NewTransform);

	UFUNCTION(BlueprintCallable, Category = Mass)
	void StartAcceleratingTowardsDestination(const FVector& NewDestination, float NewAccelerationRate, float NewRequiredDistanceToStart);

	UFUNCTION(BlueprintCallable, Category = Mass)
	void StartCharge(const FVector& NewDestination, float ChargeSpeed, float ChargeDuration);
	
	bool GetMassEntityData(FMassEntityManager*& OutEntityManager, FMassEntityHandle& OutEntityHandle);
	bool GetMassEntityData(const FMassEntityManager*& OutEntityManager, FMassEntityHandle& OutEntityHandle) const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UNiagaraComponent* Niagara_A;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	FTransform Niagara_A_Start_Transform;

	/** Shows or hides the hideable part of a one-mesh vertex unit (e.g. a shield baked into the VAT).
	 * The material slot needs the static switch UseHideablePart (Mat_Master_Skin_VAT); the value goes into
	 * instance custom data 27, so the unit ISM needs at least 28 custom data floats. Local only, like SetHiddenInGame. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Visual")
	void SetVertexPartVisible(bool bVisible) { bVertexPartVisible = bVisible; }

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Visual")
	bool bVertexPartVisible = false;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UNiagaraComponent* Niagara_B;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	FTransform Niagara_B_Start_Transform;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	FQuat MeshRotationOffset;
	
	virtual void Tick(float DeltaSeconds) override;

	UFUNCTION(BlueprintCallable, Category = Mass)
	void InitializeUnitMode();

	bool RegisterVisualsToMass();
	bool RegisterAdditionalVisualsToMass();

	UFUNCTION(BlueprintCallable, Category = "Mass|Visual")
	void RemoveAdditionalISMInstances();

	UFUNCTION(BlueprintCallable, Category = Mass)
	void InitializeAdditionalISM(UInstancedStaticMeshComponent* InISMComponent);

	/**
	 * ISM components (by component name) drawn as additional Mass visuals, e.g. a turret on its socket.
	 * Same as calling InitializeAdditionalISM from the construction script - without any Blueprint.
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ISM")
	TArray<FName> AdditionalISMNames;

	/** ISM component (by name, usually one of AdditionalISMNames) that turns its yaw towards the chased unit once Mass is set up. None = off. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ISM")
	FName YawChaseISMName;

	/** YawChaseISMName: seconds for one turn, ease exponent and yaw added to the facing direction. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ISM", meta = (ClampMin = "0"))
	float YawChaseDuration = 0.5f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ISM", meta = (ClampMin = "0.1"))
	float YawChaseEaseExponent = 1.f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ISM")
	float YawChaseOffsetDegrees = 0.f;

	/** Called by the Mass binding once the entity exists: native setup (YawChaseISMName), then the Blueprint event OnMassRegistrationFinished. */
	void NotifyMassRegistrationFinished();

private:
	/** InitializeAdditionalISM for every component named in AdditionalISMNames. */
	void InitializeNamedAdditionalISMs();
	UInstancedStaticMeshComponent* FindISMByName(FName ComponentName) const;

public:

	/** Register a single additional ISM as a Mass visual instance immediately, even after the one-time
	 *  Mass registration pass has completed. RegisterAdditionalVisualsToMass early-outs once
	 *  bMassVisualsRegistered is set, so an ISM added later would otherwise never receive a pooled
	 *  visual instance. This tracks the component (InitializeAdditionalISM) and, when the Mass entity is
	 *  already live, creates its visual via the visual manager. Idempotent (AssignUnitVisual reuses an
	 *  existing instance for the same template); safe to call before the entity exists (the component is
	 *  then picked up by the normal registration pass). Returns true if a visual was created now. */
	UFUNCTION(BlueprintCallable, Category = Mass)
	bool RegisterAdditionalVisualNow(UInstancedStaticMeshComponent* InISMComponent);

	/** Returns the actual ISM component and instance index used by the Mass Visual Manager.
	 * Matches the TemplateISM (e.g. ISMComponent or an Additional ISM) to the manager's instance.
	 */
	UFUNCTION(BlueprintCallable, Category = "Mass|Visual")
	bool GetMassVisualInstance(UInstancedStaticMeshComponent* TemplateISM, UInstancedStaticMeshComponent*& OutComponent, int32& OutInstanceIndex) const;

	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastTransformSync(const FVector& Location);

	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateISMLinear(const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	/** Smoothly move one per-instance custom data float of the unit's visual instances to TargetValue (runs on
	 *  server and clients). Starts from the value currently shown, so reversing mid-way does not jump. Used for
	 *  vertex animations driven by the material, e.g. wings folding out in siege (MF_WingFold_AH, CPD 44). */
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastTweenISMCustomData(int32 CustomDataIndex, float TargetValue, float InDuration, float InEaseExponent = 1.f);

	// Rotate an arbitrary static mesh component smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateActorLinear(UStaticMeshComponent* MeshToRotate, const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent);

	// Rotate an arbitrary niagara component smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateNiagaraLinear(UNiagaraComponent* NiagaraToRotate, const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent);

	// Move the ISM instance or skeletal mesh smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastMoveISMLinear(const FVector& NewLocation, float InMoveDuration, float InMoveEaseExponent, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	// Move an arbitrary static mesh component smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastMoveActorLinear(UStaticMeshComponent* MeshToMove, const FVector& NewLocation, float InMoveDuration, float InMoveEaseExponent);

	// Scale the ISM instance or skeletal mesh smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastScaleISMLinear(const FVector& NewScale, float InScaleDuration, float InScaleEaseExponent, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	// Scale an arbitrary static mesh component smoothly over time (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastScaleActorLinear(UStaticMeshComponent* MeshToScale, const FVector& NewScale, float InScaleDuration, float InScaleEaseExponent);

	// Continuously pulsate the ISM/skeletal visual scale between Min and Max (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastPulsateISMScale(const FVector& InMinScale, const FVector& InMaxScale, float TimeMinToMax, bool bEnable, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	// Continuously rotate a static mesh component's Yaw to face UnitToChase (runs on server and clients)
	// bEnable starts/stops the continuous follow; YawOffsetDegrees is added to the facing yaw.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateActorYawToChase(UStaticMeshComponent* MeshToRotate, float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees);

	// Continuously rotate an ISM instance's Yaw to face UnitToChase (runs on server and clients)
	// bEnable starts/stops the continuous follow; YawOffsetDegrees is added to the facing yaw.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateISMYawToChase(UInstancedStaticMeshComponent* ISMToRotate, float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees, bool bTeleport);

	// Continuously rotate the whole unit's Yaw to face UnitToChase (runs on server and clients)
	// bEnable starts/stops the continuous follow; YawOffsetDegrees is added to the facing yaw.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastRotateUnitYawToChase(float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees);

	// Continuously rotate the whole unit's Yaw at a constant rate (runs on server and clients)
	// YawRate is in degrees per second.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastContinuousUnitRotation(float YawRate, bool bEnable);

	// Smoothly move the whole unit (Actor) by a relative offset (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastMoveUnitLinear(const FVector& RelativeLocationChange, float InMoveDuration, float InMoveEaseExponent);

	/**
	 * Components (by name) that stay on the ground when MulticastMoveUnitLinear lifts or lowers the unit - e.g. the
	 * foundation decal under a reactor that hovers: it keeps its height while the building rises.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visual")
	TArray<FName> GroundAnchoredComponentNames;

	// Continuously rotate an ISM instance's Yaw at a constant rate (runs on server and clients)
	// YawRate is in degrees per second. Duration <= 0 means infinite.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastContinuousISMRotation(float YawRate, bool bEnable, float Duration = -1.f, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastEndlessISMYawRotation(UInstancedStaticMeshComponent* InISMComponent, float YawRate, bool bEnable);

	/**
	 * While the unit is casting (buildings: or extracting), swing an ISM up and down between LowOffsetZ and
	 * TopOffsetZ (relative to its rest position, in actor space). Each cast starts by rising to the top; when
	 * it ends the ISM glides back to the rest position and stays there. Runs on server and clients, survives
	 * late join. Call it once; bEnable=false switches it off. CastOscillation does the same without graph code.
	 * @param CyclesPerSecond  full top-low-top swings per second
	 * @param FollowSpeed      how quickly the ISM follows the swing / returns to rest (interp speed)
	 */
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastCastOscillateISM(UInstancedStaticMeshComponent* InISMComponent, float TopOffsetZ, float LowOffsetZ, float CyclesPerSecond = 0.25f, float FollowSpeed = 3.f, bool bEnable = true, float YawDegreesPerSecond = 0.f);

	/** Moves an ISM up and down while the unit casts or (buildings) extracts. Applied in BeginPlay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visual")
	FCastOscillationSettings CastOscillation;

	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastDishISMYawRotation(UInstancedStaticMeshComponent* InISMComponent, float MinSpeed, float MaxSpeed, float MinDur, float MaxDur, bool bEnable);

	// Smoothly move an ISM instance by a relative offset (runs on server and clients)
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastMoveISMLinearRelative(const FVector& RelativeLocationChange, float InMoveDuration, float InMoveEaseExponent, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	// Instantly sync the transform of an ISM instance across the network
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastISMTransformSync(const FVector& Location, const FRotator& Rotation, const FVector& Scale, UInstancedStaticMeshComponent* InISMComponent = nullptr);

	UFUNCTION(BlueprintImplementableEvent, Category = "RTS|Hover")
	void CustomOverlapStart(int32 InInstanceIndex, USkeletalMeshComponent* InMesh);

	UFUNCTION(BlueprintImplementableEvent, Category = "RTS|Hover")
	void CustomOverlapEnd(int32 InInstanceIndex, USkeletalMeshComponent* InMesh);

	UFUNCTION(BlueprintCallable, Category = "RTS|Mass")
	bool EditHoverTag(bool bApply);

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void OnConstruction(const FTransform& Transform) override;
	
	FQuat GetCurrentLocalVisualRotation(UInstancedStaticMeshComponent* InISM = nullptr) const;

	FVector GetCurrentLocalVisualLocation(UInstancedStaticMeshComponent* InISM = nullptr) const;

	FVector GetCurrentLocalVisualScale(UInstancedStaticMeshComponent* InISM = nullptr) const;

	// Fragment helpers
public:
	struct FMassUnitVisualFragment* GetMutableVisualFragment();
	const struct FMassUnitVisualFragment* GetVisualFragment() const;
	const struct FMassVisualEffectFragment* GetEffectFragment() const;
protected:
	struct FMassVisualTweenFragment* GetMutableTweenFragment();
	struct FMassVisualEffectFragment* GetMutableEffectFragment();
	
	// Lightweight tween state for rotating arbitrary static mesh components
	struct FStaticMeshRotateTween
	{
		float Duration = 0.f;
		float Elapsed = 0.f;
		float EaseExp = 1.f;
		FQuat Start = FQuat::Identity;
		FQuat Target = FQuat::Identity;
		bool bTeleport = true;
	};
	
	// Timer step for rotating arbitrary static mesh components (state stored internally in cpp)
	void StaticMeshRotations_Step();
	FTimerHandle StaticMeshRotateTimerHandle;
	
	// Active tweens indexed by component; allows rotating multiple static meshes in parallel
	TMap<TWeakObjectPtr<UStaticMeshComponent>, FStaticMeshRotateTween> ActiveStaticMeshTweens;

	// Timer step for rotating arbitrary niagara components
	void NiagaraRotations_Step();
	FTimerHandle NiagaraRotateTimerHandle;

	// Active tweens indexed by component; allows rotating multiple niagara components in parallel
	TMap<TWeakObjectPtr<UNiagaraComponent>, FStaticMeshRotateTween> ActiveNiagaraTweens;

	// Continuous yaw-follow state per static mesh
	struct FYawFollowData
	{
		float Duration = 0.f;
		float EaseExp = 1.f;
		float OffsetDegrees = 0.f;
		bool bTeleport = true;
	};
	TMap<TWeakObjectPtr<UStaticMeshComponent>, FYawFollowData> ActiveYawFollows;
	FTimerHandle StaticMeshYawFollowTimerHandle;
	void StaticMeshYawFollow_Step();

	// Lightweight tween state for moving arbitrary static mesh components
	struct FStaticMeshMoveTween
	{
		float Duration = 0.f;
		float Elapsed = 0.f;
		float EaseExp = 1.f;
		FVector Start = FVector::ZeroVector;
		FVector Target = FVector::ZeroVector;
	};

	// Smooth movement tween for the unit itself
	FStaticMeshMoveTween UnitMoveTween;
	FTimerHandle UnitMoveTimerHandle;
	void UnitMove_Step();

	/** Height the unit has been moved up (or down) by MulticastMoveUnitLinear in total, and that at the start of the current move. */
	float LinearMoveLiftZ = 0.f;
	float LinearMoveLiftZAtStart = 0.f;

	/** Relative locations of the GroundAnchoredComponentNames components before any lift. */
	TMap<FName, FVector> GroundAnchorRestLocations;

	/** Keeps the GroundAnchoredComponentNames components at the height they had before the lift. */
	void ApplyGroundAnchors();

	// Continuous constant rotation state for the unit itself
	bool bContinuousUnitRotationEnabled = false;
	float ContinuousUnitYawRate = 0.f;
	FTimerHandle ContinuousUnitRotationTimerHandle;
	void ContinuousUnitRotation_Step();

	void StaticMeshMoves_Step();
	FTimerHandle StaticMeshMoveTimerHandle;
	TMap<TWeakObjectPtr<UStaticMeshComponent>, FStaticMeshMoveTween> ActiveStaticMeshMoveTweens;

	// Lightweight tween state for scaling arbitrary static mesh components
	struct FStaticMeshScaleTween
	{
		float Duration = 0.f;
		float Elapsed = 0.f;
		float EaseExp = 1.f;
		FVector Start = FVector(1.f, 1.f, 1.f);
		FVector Target = FVector(1.f, 1.f, 1.f);
	};
	void StaticMeshScales_Step();
	FTimerHandle StaticMeshScaleTimerHandle;
	TMap<TWeakObjectPtr<UStaticMeshComponent>, FStaticMeshScaleTween> ActiveStaticMeshScaleTweens;
		
};
