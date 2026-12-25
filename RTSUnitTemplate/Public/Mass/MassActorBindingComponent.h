// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassEntitySubsystem.h"
#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "MassEntityTypes.h"
#include "MassRepresentationTypes.h"
#include "Mass/UnitMassTag.h"
// Add near the top of UMassActorBindingComponent.h or .cpp
#include "MassEntityConfigAsset.h"
#include "MassCommandBuffer.h"
#include "MassEntityUtils.h" // For CreateEntityFromConfig helper
#include "Net/UnrealNetwork.h"
#include "MassActorBindingComponent.generated.h"


UENUM(BlueprintType)
enum class EMassBindingType : uint8
{
	Unit,
	Building,
	EffectArea
};

class UStaticMesh;
class UMaterialInterface;

// One selectable ruin variant. On death a dead ISM unit/building picks one of these at random (seeded
// by the replicated UnitIndex so client & server agree) and swaps its pooled ISM visual to Mesh. The
// ruin is FIRST auto-fitted to roughly match the original building mesh's world bounds, THEN
// StretchFactor is applied on top (per-axis) for mesh-dependent manual size correction.
USTRUCT(BlueprintType)
struct FRuinMeshEntry
{
	GENERATED_BODY()

	// The ruin static mesh to display. Required for the entry to be usable.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ruin")
	TObjectPtr<UStaticMesh> Mesh = nullptr;

	// Extra squash/stretch applied AFTER the automatic building-size fit (multiplied per-axis onto the
	// auto-fit scale). (1,1,1) = pure auto-fit. Use to correct meshes whose natural proportions differ
	// from the building footprint. This is the "obendrauf / danach" adjustment.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ruin")
	FVector StretchFactor = FVector::OneVector;
};

// A turret that is part of the unit's ONE mesh and is turned by the material (vertex offset), not a second
// ISM. Same aiming as AMassUnitBase::YawChaseISMName (UMassUnitVisualTweenProcessor), but the angle goes into
// per-instance custom data CustomDataIndex (degrees, relative to the hull) instead of an ISM transform. The
// "ProjectileSpawn" muzzle is turned around Pivot by the same angle (AUnitBase::GetProjectileSpawnLocation).
// The two-ISM turret (YawChaseISMName) is unaffected and still works on its own.
USTRUCT(BlueprintType)
struct FMassVertexTurretSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	bool bEnabled = false;

	// Turret pivot in actor space (the space of the "ProjectileSpawn" component's position).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled"))
	FVector Pivot = FVector::ZeroVector;

	// Per-instance custom data float the turret material reads.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	int32 CustomDataIndex = 25;

	// Like YawChaseDuration / YawChaseEaseExponent / YawChaseOffsetDegrees.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float TurnDuration = 0.25f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0.1"))
	float EaseExponent = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled"))
	float YawOffsetDegrees = 0.f;

	// Without a target the turret turns back to the front (0 degrees) instead of holding its last angle.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled"))
	bool bReturnToFrontWithoutTarget = false;

	// Drive value for the material (e.g. emissive pulse while driving): 0 = stands, 1 = DriveSpeedForFull or
	// faster, smoothed, into custom data DriveCustomDataIndex. Measured from the position change, so it also
	// works on clients. Independent of bEnabled.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	bool bWriteDriveValue = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bWriteDriveValue", ClampMin = "0"))
	int32 DriveCustomDataIndex = 26;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bWriteDriveValue", ClampMin = "1"))
	float DriveSpeedForFull = 300.f;
};

// Which targets a turret of FMassVertexTurrets3DSettings aims at and fires on.
UENUM(BlueprintType)
enum class EMassTurretTargetFilter : uint8
{
	Any,
	// Only targets with CanFly / bIsFlying = true.
	FlyingOnly,
	// Only targets that do not fly.
	GroundOnly
};

// One turret of FMassVertexTurrets3DSettings: a ball turret of the ONE unit mesh, turned by the material around
// Pivot with yaw AND pitch, so its barrel points at the target in all three directions.
USTRUCT(BlueprintType)
struct FMassVertexTurret3D
{
	GENERATED_BODY()

	// Turret pivot (ball center) in actor space.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	FVector Pivot = FVector::ZeroVector;

	// Barrel tip in actor space with the turret at rest (yaw 0, pitch 0) - the projectile spawns here, turned
	// with the turret.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	FVector Muzzle = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	EMassTurretTargetFilter TargetFilter = EMassTurretTargetFilter::Any;

	// Pitch limits in degrees (positive = up), e.g. so a turret under the hull does not aim into it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (ClampMin = "-90", ClampMax = "90"))
	float MinPitch = -89.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (ClampMin = "-90", ClampMax = "90"))
	float MaxPitch = 89.f;

	// Swivelling engine instead of a gun (VTOL nozzles, DatastreamTransport 20.12.2026): no target, no shots - the
	// pitch follows the unit's horizontal speed while it is in the air: SpeedPitchAtStand hovering on the spot,
	// 0 at SpeedForLevel and faster, linear in between (half speed = half the angle). On the ground 0 (yaw always 0).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	bool bPitchBySpeed = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bPitchBySpeed", ClampMin = "-90", ClampMax = "90"))
	float SpeedPitchAtStand = 90.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bPitchBySpeed", ClampMin = "1"))
	float SpeedForLevel = 600.f;

	// Seconds to close most of the gap to the wanted pitch (a heavy engine swivels slower than a gun turns).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bPitchBySpeed", ClampMin = "0"))
	float SpeedPitchTurnDuration = 0.6f;

	// Components of the unit actor (by name, e.g. the engine flames Niagara / Niagara_B) that turn with this turret
	// around Pivot - same yaw / pitch as the material, from their Blueprint transform. Relative to their parent, so
	// they have to hang on the actor root (actor space, like Pivot).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	TArray<FName> AttachedComponents;
};

// Several turrets in the ONE unit mesh that turn in 3D (yaw + pitch), each in its own material slot
// (Mat_Master_Skin_VAT: UseVertexTurret3D, TurretPivot = ball center in mesh units, TurretIndex = position in
// Turrets). Turret i writes its yaw / pitch (degrees, relative to the hull) into custom data
// FirstCustomDataIndex + 2 * i / + 2 * i + 1. Only turrets whose TargetFilter matches the unit's current target
// aim at it; the shots alternate between them (AUnitBase::GetProjectileSpawnLocation), never two at once.
// Independent of VertexTurret (the single yaw-only turret).
USTRUCT(BlueprintType)
struct FMassVertexTurrets3DSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret")
	bool bEnabled = false;

	// At most 4 (MaxVertexTurrets3D) - the material reads 8 custom data floats.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled"))
	TArray<FMassVertexTurret3D> Turrets;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	int32 FirstCustomDataIndex = 28;

	// Time to close most of the gap to the wanted angle, like VertexTurret.TurnDuration.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float TurnDuration = 0.25f;

	// Turrets without a matching target turn back to the front (yaw 0, pitch 0) instead of holding their angle.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled"))
	bool bReturnToFrontWithoutTarget = true;

	// Seconds the last aim point is kept when the target is missing (between attacks, short target switches).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Turret", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float HoldAimSeconds = 1.5f;
};

// Engine / thruster effects that ignite only once the unit has some speed (ShardInterceptor 20.12.2026): the named
// components (Niagara) are shown above IgniteSpeed and hidden again below ExtinguishSpeed (hysteresis, no flicker at
// the threshold). Speed = horizontal position change, smoothed (~0.3 s), so it works on clients too. HiddenInGame like
// the Blueprint did before - the fog of war keeps owning Visibility.
USTRUCT(BlueprintType)
struct FMassThrusterEffectSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thruster")
	bool bEnabled = false;

	// Component names on the unit actor (e.g. Niagara_A, Niagara_B).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thruster", meta = (EditCondition = "bEnabled"))
	TArray<FName> ComponentNames = { TEXT("Niagara_A"), TEXT("Niagara_B") };

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thruster", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float IgniteSpeed = 250.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thruster", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float ExtinguishSpeed = 150.f;
};

// Arm and weapon of a vertex-animated unit raise / lower toward the target (pitch only - the unit itself turns
// to face it). The material (UseVertexAim in Mat_Master_Skin_VAT and the Wraith VAT masters) turns the masked
// vertices (arm capsule / whole weapon slot) around the shoulder axis by the angle in custom data
// CustomDataIndex. Only for units with UseProjectile = true and CanOnlyAttackGround = false.
/**
 * The whole unit mesh sways in the material (MF_BodySway_AH, switch UseBodySway in M_Default_Master and
 * Mat_Master_Skin_VAT): hover vehicles bob and roll gently while standing and driving and tip back when they
 * start, tracked vehicles wobble with their speed (rough ground). Written per unit into custom data
 * CustomDataIndex (+0 height in mesh units, +1 pitch degrees, +2 roll degrees); the ISM needs index + 3 floats.
 * A DecalComponent named "HoverPodDecal" gets its pulse phase ("PulsePhase") from here: all pads in step,
 * slower while standing.
 */
USTRUCT(BlueprintType)
struct FMassBodySwaySettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway")
	bool bEnabled = false;

	/** Hover: bob and roll also while standing. Off (tracks): only the terrain wobble while driving. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	bool bHover = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	int32 CustomDataIndex = 40;

	/** Up / down amplitude in actor units. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float StandBobHeight = 3.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float MoveBobHeight = 2.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float BobCyclesPerSecond = 0.3f;

	/** Left / right roll amplitude, degrees. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float StandRollDegrees = 1.2f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float MoveRollDegrees = 1.8f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float RollCyclesPerSecond = 0.21f;

	/** Tip back on acceleration (forward on braking), degrees at an acceleration of SpeedForFull per second. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float AccelTiltDegrees = 4.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float MaxTiltDegrees = 6.f;

	/** Pitch / roll jitter at full speed, degrees (tracked vehicles over rough ground). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float TerrainWobbleDegrees = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float SpeedForFull = 300.f;

	/**
	 * Recoil when a projectile of this unit spawns: the body tips away from the shot direction (shot forward =
	 * nose up, shot to the side = that side up) by this many degrees and springs back. 0 = off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float RecoilDegrees = 0.f;

	/** How fast the recoil springs back (interp speed; 6 = roughly 0.4 s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled", ClampMin = "0.1"))
	float RecoilReturnSpeed = 6.f;

	/**
	 * Banking into turns (flyers): the body rolls toward the inside of a turn by up to this many degrees,
	 * scaled by the turn rate and the speed. 0 = off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float TurnBankDegrees = 0.f;

	/** Heading change (degrees, the turn not yet "flown through") that gives the full TurnBankDegrees. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled", ClampMin = "1"))
	float TurnAngleForFullBank = 60.f;

	/** Pulse cycles per second of the "HoverPodDecal" rings, standing / at full speed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float DecalPulseStand = 0.2f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway", meta = (EditCondition = "bEnabled"))
	float DecalPulseMove = 0.5f;
};

USTRUCT(BlueprintType)
struct FMassVertexAimSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim")
	bool bEnabled = false;

	// Shoulder (rotation axis point) in actor space, in the attack pose. The axis runs along the actor's right
	// vector; the projectile spawn point turns around it with the weapon.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled"))
	FVector Pivot = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	int32 CustomDataIndex = 36;

	// Pitch limits in degrees (positive = up).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled", ClampMin = "-90", ClampMax = "90"))
	float MinPitch = -30.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled", ClampMin = "-90", ClampMax = "90"))
	float MaxPitch = 60.f;

	// Time to close most of the gap to the wanted angle.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float TurnDuration = 0.25f;

	// Seconds the last aim point is kept when the target is missing (between attacks).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float HoldAimSeconds = 1.0f;

	// Aim only in the Attack / Pause states (the attack pose); in every other state (run, chase, idle) the arm
	// goes back to 0, so a walk cycle is never bent.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aim", meta = (EditCondition = "bEnabled"))
	bool bOnlyWhileAttacking = true;
};

// Delegate definition
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnMassArchetypeBuilding, AActor* /*Owner*/, TArray<const UScriptStruct*>& /*FragmentsAndTags*/);

UCLASS( ClassGroup=(Custom), meta=(BlueprintSpawnableComponent) )
class RTSUNITTEMPLATE_API UMassActorBindingComponent : public USceneComponent
{
	GENERATED_BODY()

public:	
	static FOnMassArchetypeBuilding OnMassArchetypeBuilding;
	
	// Sets default values for this component's properties
	UMassActorBindingComponent();

protected:
	// Called when the game starts
	virtual void BeginPlay() override;

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	virtual void OnComponentDestroyed(bool bDestroyingHierarchy) override;
	
	FMassEntityHandle MassEntityHandle;

	// Caches the Entity Subsystem pointer
	UPROPERTY() // Don't save this pointer
	UMassEntitySubsystem* MassEntitySubsystemCache;
	
public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bAddCapsuleHalfHeightToIsm = false;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bNeedsMassUnitSetup = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bNeedsMassBuildingSetup = false;
	
	FMassEntityHandle GetEntityHandle() { return MassEntityHandle; }

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	EMassBindingType BindingType = EMassBindingType::Unit;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool bDebugLogs = false;

	UFUNCTION(BlueprintCallable, Category = Mass)
	void SetupMassOnActor();

	UFUNCTION(BlueprintCallable, Category = Mass)
	void SetupMassOnUnit();

	UFUNCTION(BlueprintCallable, Category = Mass)
	void SetupMassOnBuilding();

	UFUNCTION(BlueprintCallable, Category = Mass)
	void SetupMassOnEffectArea();
	
	UPROPERTY() 
	AActor* MyOwner;
	// Set by your spawner when binding the actor to a Mass entity.
	//void SetMassEntityHandle(FMassEntityHandle InHandle) { MassEntityHandle = InHandle; }

	void ConfigureNewEntity(FMassEntityManager& EntityManager, FMassEntityHandle Entity);
	
	FMassEntityHandle CreateAndLinkOwnerToMassEntity();
	
	FMassEntityHandle CreateAndLinkBuildingToMassEntity();

	FMassEntityHandle CreateAndLinkEffectAreaToMassEntity();

	// Client-side request to queue safe Mass link after server creation
	UFUNCTION(BlueprintCallable, Category = Mass)
	void RequestClientMassLink();

	// Verifies if all replication data (NetID + Bubble data) are available on the client
	bool IsReadyForClientMassLink() const;

	// Controls visual freeze/visibility during initialization
	void SetVisualFreeze(bool bFrozen);

	// Client-side request to unlink/destroy the Mass entity when server unregistered
	UFUNCTION(BlueprintCallable, Category = Mass)
	void RequestClientMassUnlink();

	// Helpers to build archetype and shared values
	bool BuildArchetypeAndSharedValues(FMassArchetypeHandle& OutArchetype,
									   FMassArchetypeSharedFragmentValues& OutSharedValues);

	bool BuildArchetypeAndSharedValuesForBuilding(FMassArchetypeHandle& OutArchetype,
								   FMassArchetypeSharedFragmentValues& OutSharedValues);

	
	// Initialization routines, called by processor
	void InitTransform(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle);
	void InitMovementFragments(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle);
	void InitAIFragments(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle);
	void InitRepresentation(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle);
	void InitStats(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle, AActor* OwnerActor);


	
	void InitializeMassEntityStatsFromOwner(FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle, AActor* OwnerActor); // <<< ADD THIS
	/** InitializeMassEntityStatsFromOwner steps (22.12.2026, moved out unchanged). */
	void InitializeEffectAreaStatsFromOwner(FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle, AActor* OwnerActor);
	void InitializeCharacteristicsFromOwner(FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle, AActor* OwnerActor,
		struct FMassAgentCharacteristicsFragment& CharFragRef, class AUnitBase* UnitOwner, class UAttributeSetBase* UnitAttributes);

	// Getter for the handle
	FMassEntityHandle GetMassEntityHandle() const { return MassEntityHandle; }
	
	void CleanupMassEntity();
	
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float SightRadius = 2000.f; 

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float LoseSightRadius = 2500.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float LoseSightRadiusFactor = 2.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float LoseSightRadiusFactorTimer = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float DespawnTime = 10.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float HideActorTime = 5.0f;

	// --- Ruin-on-death (ISM buildings/units only; skeletal-driven visuals are not supported) ---
	// Master toggle. When true and RuinMeshArray is non-empty, the dead unit swaps its pooled ISM visual
	// to a random ruin mesh at SwitchToRuinMeshTime.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Ruin")
	bool bSpawnRuinOnDeath = false;

	// Seconds since death at which the ruin appears. Clamped to >= HideActorTime at bind (building hides
	// first, then the ruin). Keep < DespawnTime so the ruin is visible before the entity despawns.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Ruin", meta = (EditCondition = "bSpawnRuinOnDeath"))
	float SwitchToRuinMeshTime = 6.0f;

	// Candidate ruin meshes; one is chosen at random (seeded by the replicated UnitIndex so all machines
	// pick the same one) and auto-fitted to the original building mesh, then its StretchFactor applied.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Ruin", meta = (EditCondition = "bSpawnRuinOnDeath"))
	TArray<FRuinMeshEntry> RuinMeshArray;

	// Optional material override for the ruin ISM. If null, the ruin mesh's own default material is used.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Ruin", meta = (EditCondition = "bSpawnRuinOnDeath"))
	TObjectPtr<UMaterialInterface> RuinMaterialOverride = nullptr;

	// Whether the ruin ISM casts a shadow.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Ruin", meta = (EditCondition = "bSpawnRuinOnDeath"))
	bool bRuinCastShadow = true;

	// --- Optional corpse dissolve (works for BOTH skeletal-mesh (SKM) and instanced-static-mesh (ISM) units) ---
	// OFF unless DissolveMaterial is set. DissolveDuration seconds after death begins at DissolveStartTime, the
	// dead unit's visual is swapped to DissolveMaterial and a dissolve amount is ramped 0->1 over DissolveDuration,
	// so the corpse fades away instead of popping out. Driven every tick by UDeathStateProcessor on client + server
	// (like HideActorTime). Applied as:
	//   * SKM (bUseSkeletalMovement == true): a dynamic material instance on the actor's skeletal mesh; the amount
	//     is written to the scalar parameter "Dissolve".
	//   * ISM: the pooled instance is swapped to a (same mesh, DissolveMaterial) pool and the amount is written to
	//     PerInstanceCustomData index 13.
	// So DissolveMaterial should compute its dissolve mask from  ScalarParam("Dissolve") + PerInstanceCustomData[13]
	// (only one is ever non-zero for a given unit). Keep DissolveStartTime + DissolveDuration <= HideActorTime so
	// the fade finishes before the corpse is hidden. Use EITHER ruin OR dissolve on a unit, not both.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Dissolve")
	TObjectPtr<UMaterialInterface> DissolveMaterial = nullptr;

	// Seconds since death at which the dissolve starts (and the material swap happens). 0 = immediately on death.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Dissolve", meta = (EditCondition = "DissolveMaterial != nullptr"))
	float DissolveStartTime = 0.f;

	// Seconds over which the dissolve amount ramps 0->1. Must be > 0 for the feature to run.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Dissolve", meta = (EditCondition = "DissolveMaterial != nullptr"))
	float DissolveDuration = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float IsAttackedDuration = 0.3f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float AvoidanceDistance = 50.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float ObstacleSeparationStiffness = 250.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool RotatesToMovement = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool CanManipulateNavMesh = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool RotatesToEnemy = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float RotationSpeed = 15.f;

	/** Turret turned in the material (one mesh, vertex offset) - see FMassVertexTurretSettings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Turret")
	FMassVertexTurretSettings VertexTurret;

	/** Several ball turrets in the material, yaw + pitch, filtered by flying / ground target - see FMassVertexTurrets3DSettings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Turret")
	FMassVertexTurrets3DSettings VertexTurrets3D;

	/** Engine effects shown only above a speed threshold - see FMassThrusterEffectSettings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Visual")
	FMassThrusterEffectSettings ThrusterEffects;

	/** Arm + weapon raise / lower toward the target in the material - see FMassVertexAimSettings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Turret")
	FMassVertexAimSettings VertexAim;

	/** Hover bob / start tilt / terrain wobble of the whole mesh in the material - see FMassBodySwaySettings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass|Sway")
	FMassBodySwaySettings BodySway;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float MinRange = 0.f;

	/**
	 * Ranged units with a straight projectile only shoot when landscape and buildings leave a free line to the target
	 * (units and energy walls never block). Arc projectiles never need it. See URTSLineOfSightSubsystem.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool bRequiresLineOfSight = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float MaxAcceleration = 4000.0f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float AdditionalCapsuleRadius = 0.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float FollowRadius = 200.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float FollowOffset = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float VerticalDeathRotationMultiplier = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool StopSeparation = false;

	/**
	 * Heavy unit: the separation (UUnitSeparationProcessor) still pushes friends and enemies away from it,
	 * but never moves this unit - melee attackers no longer shove it aside, and it does not slide while the
	 * units around it sort themselves out. Unlike StopSeparation it keeps the others at a distance.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool bResistPush = false;

	/**
	 * Weight for separation and avoidance: a clearly heavier unit (2x or more) pushes lighter ones away and is not moved
	 * by them. 0 = from the footprint (a tank is much heavier than a soldier without setting anything). See
	 * FMassAgentCharacteristicsFragment::GetPushWeight.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass", meta = (ClampMin = "0.0"))
	float PushWeight = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool GroundAlignment = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool UseRotateToTargetProcessor = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool CanMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	bool RotatesToMovementIfMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float RotateToTargetDuration = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float RotateToTargetExp = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	float RotateToTargetYawOffset = 0.f;
};
