// Copyright 2024 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/EnergyWall.h"
#include "Core/RTSLog.h"
#include "Mass/EnergyWallBatchSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/BoxComponent.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "Blueprint/PCGClearingBlueprintLibrary.h"
#include "NavAreas/NavArea_EnergyWall.h"
#include "NavigationSystem.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/UnitMassTag.h"
#include "MassEntityManager.h"
#include "Components/CapsuleComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "AbilitySystemComponent.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Kismet/KismetMathLibrary.h"
#include "Engine/StaticMesh.h"
#include "Components/DecalComponent.h"
#include "System/LogisticsSubsystem.h"

AEnergyWall::AEnergyWall()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;

	WallRoot = CreateDefaultSubobject<USceneComponent>(TEXT("WallRoot"));
	RootComponent = WallRoot;

	TopRodISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("TopRodISM"));
	TopRodISM->SetupAttachment(WallRoot);

	BottomRodISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("BottomRodISM"));
	BottomRodISM->SetupAttachment(WallRoot);

	ShieldISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("ShieldISM"));
	ShieldISM->SetupAttachment(WallRoot);

	// Disable navigation on visual components to avoid interference
	TopRodISM->SetCanEverAffectNavigation(false);
	BottomRodISM->SetCanEverAffectNavigation(false);
	ShieldISM->SetCanEverAffectNavigation(false);

	// One instance datum for the shear - see AEnergyWall::WallSlopePerUnit.
	ShieldISM->NumCustomDataFloats = 1;

	NavObstacleBox = CreateDefaultSubobject<UBoxComponent>(TEXT("NavObstacleBox"));
	NavObstacleBox->SetupAttachment(WallRoot);
	// Collision for physical blocking and projectile interception, but NOT for NavMesh generation
	NavObstacleBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NavObstacleBox->SetCollisionResponseToAllChannels(ECR_Ignore);
	NavObstacleBox->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
	NavObstacleBox->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	NavObstacleBox->SetCanEverAffectNavigation(true);

	FoundationDecal = CreateDefaultSubobject<UDecalComponent>(TEXT("FoundationDecal"));
	FoundationDecal->SetupAttachment(WallRoot);
	// Projects straight down; local Y runs along the wall, local Z across it.
	FoundationDecal->SetRelativeRotation(FRotator(-90.f, 0.f, 0.f));
	FoundationDecal->DecalSize = FVector(200.f, 100.f, FoundationHalfWidth);
	FoundationDecal->SetVisibility(false);

	// NO overlap event anymore. Units have no collision (user requirement, set in the
	// Blueprints), so OnComponentBeginOverlap never fired here - the effect on touching
	// the wall was never applied. Since 29.09.2026 the UEnergyWallFieldProcessor handles
	// that: it reads this box's geometry every pass and tests the units in Mass, where
	// they actually are. The handler is kept as a function in case someone wants to
	// hook the box back up to a channel later.
	// NavObstacleBox->OnComponentBeginOverlap.AddDynamic(this, &AEnergyWall::OnOverlapBegin);

	NavModifier = CreateDefaultSubobject<UNavModifierComponent>(TEXT("NavModifier"));
	NavModifier->SetAreaClass(nullptr); 
	NavModifier->bAutoActivate = false;
	NavModifier->SetActive(false);
	//NavModifier->SetAreaClass(UNavArea_Obstacle::StaticClass());

	// The tag by which the PCG graphs leave out the vegetation.
	//
	// Looked up in PCG_Landscape_3 (and identical in the others under
	// /Game/RTSUnits/Material/Landscape/PCG): the GetActorData node selects
	// actorFilter=AllWorldActors, actorSelection=ByTag, actorSelectionTag="Obstacle" and goes
	// from there into a Difference node - so everything with this tag is cut out of the
	// scatter. Every building already carries it.
	//
	// Set here in the constructor and not only in the Blueprint, so it does not depend on an asset
	// change: if it ever disappears there, vegetation silently grows through the wall again,
	// and nobody looks for the reason in a tag list. AddUnique, so that a Blueprint that
	// also sets it does not create a duplicate entry.
	Tags.AddUnique(FName(TEXT("Obstacle")));
}

void AEnergyWall::BeginPlay()
{
	Super::BeginPlay();
}

void AEnergyWall::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (!bIsInitialized && CachedBuildingA && CachedBuildingB)
	{
		UpdateVisibility();
		if (bIsVisibleByFoW)
		{
			InitializeWallInternal();
		}
	}

	if (bIsInitialized && (bIsInitializing || bIsDespawning))
	{
		float Alpha = 0.f;
		if (bIsInitializing)
		{
			float Elapsed = GetWorldTimerManager().GetTimerElapsed(InitializationTimerHandle);
			if (Elapsed < 0.f) Elapsed = InitializationDuration;
			float TotalInitTime = FMath::Max(InitializationDuration, 0.001f);
			Alpha = FMath::Clamp(Elapsed / TotalInitTime, 0.f, 1.f);

			if (Alpha <= 0.5f)
			{
				CurrentScaleY = TargetScaleY * (Alpha * 2.f);
			}
			else
			{
				CurrentScaleY = TargetScaleY;
			}
		}
		else // bIsDespawning
		{
			float Elapsed = GetWorldTimerManager().GetTimerElapsed(InitializationTimerHandle);
			float TotalDespawnTime = FMath::Max(DespawnDelay, 0.001f);
			
			// Fallback to LifeSpan if timer is not active (e.g. real destruction)
			if (Elapsed < 0.f && GetLifeSpan() > 0.f)
			{
				float Remaining = GetLifeSpan();
				Alpha = 1.f - FMath::Clamp(Remaining / TotalDespawnTime, 0.f, 1.f);
			}
			else
			{
				Alpha = FMath::Clamp(Elapsed / TotalDespawnTime, 0.f, 1.f);
			}

			if (Alpha >= 0.5f)
			{
				float ScalingAlpha = (Alpha - 0.5f) * 2.f;
				CurrentScaleY = TargetScaleY * (1.f - ScalingAlpha);
			}
			else
			{
				CurrentScaleY = TargetScaleY;
			}
		}

		FTransform TopTransform;
		if (TopRodISM->GetInstanceTransform(0, TopTransform))
		{
			TopTransform.SetScale3D(FVector(1.f, CurrentScaleY, 1.f));
			TopRodISM->UpdateInstanceTransform(0, TopTransform, false, true, true);
		}

		FTransform BottomTransform;
		if (BottomRodISM->GetInstanceTransform(0, BottomTransform))
		{
			BottomTransform.SetScale3D(FVector(1.f, CurrentScaleY, 1.f));
			BottomRodISM->UpdateInstanceTransform(0, BottomTransform, false, true, true);
		}

		FTransform ShieldTransform;
		if (ShieldISM->GetInstanceTransform(0, ShieldTransform))
		{
			ShieldTransform.SetScale3D(FVector(1.f, CurrentScaleY, 1.f));
			ShieldISM->UpdateInstanceTransform(0, ShieldTransform, false, true, true);
		}

		// The own instances above carry the Y scale; the batch receives them in world pose.
		WriteBatchTransforms();

		// Handle Shield Visibility (Flickering or hidden)
		if (!bIsVisibleByFoW)
		{
			SetShieldVisible(false);
		}
		else if (bIsInitializing)
		{
			if (Alpha > 0.5f)
			{
				if (bFlickerOnInitialize)
				{
					float FlickerAlpha = (Alpha - 0.5f) * 2.f;
					float VisibilityProb = FMath::Lerp(0.1f, 1.0f, FlickerAlpha);
					float Frequency = FMath::Lerp(25.f, 5.f, FlickerAlpha);
					const float SwitchProb = !bShieldLastVisible ? (Frequency * DeltaTime * VisibilityProb) : (Frequency * DeltaTime * (1.f - VisibilityProb));
					if (FMath::FRand() < SwitchProb)
					{
						SetShieldVisible(!bShieldLastVisible);
					}
				}
				else
				{
					SetShieldVisible(true);
				}
			}
			else
			{
				SetShieldVisible(false);
			}
		}
		else if (bIsDespawning)
		{
			if (Alpha <= 0.5f)
			{
				if (bFlickerOnDespawn)
				{
					float FlickerAlpha = Alpha * 2.f;
					float VisibilityProb = FMath::Lerp(0.9f, 0.0f, FlickerAlpha);
					float Frequency = FMath::Lerp(25.f, 5.f, FlickerAlpha);
					const float SwitchProb = !bShieldLastVisible ? (Frequency * DeltaTime * VisibilityProb) : (Frequency * DeltaTime * (1.f - VisibilityProb));
					if (FMath::FRand() < SwitchProb)
					{
						SetShieldVisible(!bShieldLastVisible);
					}
				}
				else
				{
					SetShieldVisible(true);
				}
			}
			else
			{
				SetShieldVisible(false);
			}
		}
	}
}

void AEnergyWall::Multicast_InitializeWall_Implementation(ABuildingBase* BuildingA, ABuildingBase* BuildingB)
{
	CachedBuildingA = BuildingA;
	CachedBuildingB = BuildingB;

	if (CachedBuildingA && CachedBuildingB)
	{
		InitializeWallInternal();
	}
}

void AEnergyWall::UpdateWallTransformAndDimensions()
{
	if (!CachedBuildingA || !CachedBuildingB) return;

	// BASE, NOT ACTOR CENTER.
	//
	// GetActorLocation() returns the CAPSULE CENTER for these towers. Using it as the attach point
	// puts the whole wall half a capsule height too high - reported exactly like that on 22.09.2026,
	// after the wall height was switched from the ground trace value to the tower height.
	//
	// The bottom edge is the correct reference: the tower visibly starts there, and that is where
	// the wall should attach.
	auto BaseFrom = [](ABuildingBase* BuildingActor) -> FVector
	{
		// XY from Mass, Z from the ACTOR'S CAPSULE.
		//
		// Measured on 22.09.2026 on the 21 WallTowers on Level_6_Survive: the actor heights are
		// exactly two values (711.1 and 389.2, half height 199 each, so base 512.1 and 190.2).
		// Towers on the same level are identical to 0.1 uu - a wall between them MUST have zero
		// slope. It was still built slanted, and the hover point of the same towers sometimes
		// sits below the tower: both read the MASS position.
		//
		// NOTE, OPEN QUESTION: that the Mass position lags behind was only INFERRED from this.
		// The direct measurement on 22.09.2026 (rts.massz.dump, see ActorTransformSyncProcessor)
		// shows deviation 0.0 for all six starting buildings of Level_6_Survive - so the throttle
		// explanation is DISPROVEN for these cases. WallTowers were not among them, because they
		// are only created during the game; the measurement for them is still missing.
		//
		// The slanted walls could just as well have come from the earlier ground trace below the
		// midpoint, which was removed at the same time. Going through the capsule is still
		// right: it is independent of when the fragment was last written.
		// Therefore: XY still from Mass, Z from the actor's capsule.
		FVector BuildingLocation = BuildingActor->GetMassActorLocation();

		// BASE FROM THE MASS REFERENCE VALUE, NOT FROM THE ACTOR'S CAPSULE (24.09.2026).
		//
		// The detour via the actor capsule was a stopgap against an FTransformFragment that is
		// permanently wrong for some of the buildings - measured over about 280,000 lines it holds
		// ground heights without the height offset (190.2 instead of 389.2, 512.1 instead of 711.1).
		//
		// PositionedTransform did not deviate in ANY line of the same measurement. It is built in
		// UMassActorBindingComponent as LastGroundLocation + CapsuleHeight, so it is the capsule
		// center, and it is the same value the visible ISM is drawn from. The wall therefore
		// attaches exactly where the tower appears on screen.
		//
		// CapsuleHeight in the fragment is the HALF height (MassActorBindingComponent:1213), so the
		// subtraction goes from the center to the bottom edge.
		if (const AMassUnitBase* MassBuilding = Cast<AMassUnitBase>(BuildingActor))
		{
			const FMassEntityManager* EntityManager = nullptr;
			FMassEntityHandle EntityHandle;
			if (MassBuilding->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
			{
				if (const FMassAgentCharacteristicsFragment* CharFragment =
						EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
				{
					BuildingLocation = CharFragment->PositionedTransform.GetLocation();
					BuildingLocation.Z -= CharFragment->CapsuleHeight;
					return BuildingLocation;
				}
			}
		}

		// Fallback as before, in case the entity is not bound (yet).
		if (const UCapsuleComponent* CapsuleComp = BuildingActor->FindComponentByClass<UCapsuleComponent>())
		{
			BuildingLocation.Z = CapsuleComp->GetComponentLocation().Z - CapsuleComp->GetScaledCapsuleHalfHeight();
		}

		return BuildingLocation;
	};

	FVector LocA = BaseFrom(CachedBuildingA);
	FVector LocB = BaseFrom(CachedBuildingB);

	FVector Midpoint = (LocA + LocB) * 0.5f;
	float Distance2D = FVector::Dist2D(LocA, LocB);

	// Perform ground trace at midpoint to position the wall base correctly
	FHitResult Hit;
	FVector Start = Midpoint + FVector(0, 0, 1000.f);
	FVector End = Midpoint - FVector(0, 0, 1000.f);
	FCollisionQueryParams Params;
	Params.AddIgnoredActor(this);
	Params.AddIgnoredActor(CachedBuildingA);
	Params.AddIgnoredActor(CachedBuildingB);

	float GroundZ = Midpoint.Z;
	if (GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Params))
	{
		GroundZ = Hit.Location.Z;
	}

	// THE TOWERS DETERMINE THE HEIGHT, NOT THE GROUND.
	//
	// Previously the wall was placed at the traced ground height below its midpoint. For a sloped
	// wall that is wrong: on a hilltop the ground in the middle is HIGHER than the average
	// height of the two tower attach points, and the wall slid upward - reported as
	// "the EnergyWall was built too high up".
	//
	// The wall may run through the terrain; what matters is that start and end sit on the
	// towers. So for a sloped wall the real midpoint of the connection counts.
	// Without slope the ground trace value stays, so nothing changes on existing maps.
	// The towers determine the height, not the ground below the wall center - see the report
	// "EnergyWall was built too high up" of 22.09.2026 (on a hilltop the ground in the
	// middle is higher than the average height of the two attach points).
	SetActorLocation(bFollowTerrainSlope
		? Midpoint
		: FVector(Midpoint.X, Midpoint.Y, GroundZ));
	
	// Rotate wall to align its Y-axis (Length) with the vector between buildings
	//
	// The height difference used to be thrown away here with `Direction.Z = 0` - which is why the
	// wall was always horizontal even between towers of different height. If it is kept, the wall
	// tilts and actually connects the towers. On flat ground the difference is zero,
	// so everything stays as before there.
	FVector Direction = (LocB - LocA);
	if (!bFollowTerrainSlope)
	{
		Direction.Z = 0;
	}
	// DO NOT ADD ROTATORS as soon as a pitch angle is involved.
	//
	// `Direction.Rotation() + FRotator(0, -90, 0)` worked as long as Direction.Z was forced to
	// zero: the direction then carried only a yaw angle, and adding matched the rotation.
	// With a pitch angle adding is NO LONGER a composition - the -90 degrees then act around
	// the wrong axis and roll the wall instead of tilting it. From outside it therefore still
	// looked horizontal although the height difference had long been computed.
	//
	// The correct way is composing via quaternions: first rotate into the direction, THEN yaw
	// locally by -90 degrees, so the longitudinal axis (Y) lies on the connecting line.
	// YAW ONLY - the slope is done by the MATERIAL, not the actor.
	//
	// A tilted instance stays a tilted RECTANGLE: its side edges are then skewed against
	// the vertical towers. What is wanted is a trapezoid - side edges vertical, top and
	// bottom edge slanted. That is a SHEAR, and an instance transform cannot do that
	// (it only knows translation, rotation, scale).
	//
	// Therefore: align the actor horizontally as before, and pass the height difference as
	// instance data to the shield material, which shifts the vertices in Z along the length.
	FVector FlatDirection = Direction;
	FlatDirection.Z = 0.f;
	SetActorRotation(FlatDirection.Rotation() + FRotator(0, -90.f, 0.f));

	// Slope per unit of length, along the local Y axis (the wall's longitudinal axis).
	// The sign follows the order A -> B, i.e. the same direction as the orientation above.
	const float LengthXY = FMath::Max(Distance2D, 1.f);
	WallSlopePerUnit = (LocB.Z - LocA.Z) / LengthXY;

	// Horizontal direction A -> B, normalized. The material needs it to determine the distance of a
	// vertex from the instance center ALONG the wall - see CustomDataDirectionX/Y.
	FVector2D DirectionVec(LocB.X - LocA.X, LocB.Y - LocA.Y);
	WallDirectionXY = DirectionVec.IsNearlyZero() ? FVector2D(1.f, 0.f) : DirectionVec.GetSafeNormal();

	// The batch has to see the new value - the wall can realign when a tower is
	// replaced or the map is reshaped afterwards.
	SendSlopeToBatch();

	float NativeTopZ = TopRodISM->GetRelativeLocation().Z;
	float NativeBottomZ = BottomRodISM->GetRelativeLocation().Z;
	float NativeHeight = FMath::Max(FMath::Abs(NativeTopZ - NativeBottomZ), 1.0f);
	float NativeLength = 100.0f;
	if (ShieldISM)
	{
		if (UStaticMesh* Mesh = ShieldISM->GetStaticMesh())
		{
			NativeLength = FMath::Max(Mesh->GetBounds().BoxExtent.Y * 2.0f * ShieldISM->GetRelativeScale3D().Y, 1.0f);
		}
	}

	// For a sloped wall the 2D distance is too SHORT: it has to bridge the span diagonally,
	// otherwise it ends before the higher tower. Horizontally both values are equal.
	// The length now lies HORIZONTALLY (the height is done by the shear in the material), so
	// the 2D distance counts again. With the 3D distance the wall would be too long and stick out
	// past the tower - the 3D distance was only right while the instance itself was tilted.
	const float Span = Distance2D;

	TargetScaleY = Span / NativeLength;
	TargetDistance2D = Distance2D;
	TargetWallHeight = NativeHeight;

	// Foundation: a strip under the whole wall line (the actor sits at the middle between the tower bases).
	if (FoundationDecal)
	{
		const float Drop = FMath::Abs(LocB.Z - LocA.Z);
		FoundationDecal->DecalSize = FVector(200.f + Drop, Distance2D * 0.5f + FoundationEndPadding, FoundationHalfWidth);
		FoundationDecal->MarkRenderStateDirty();
	}
}

void AEnergyWall::InitializeWallInternal()
{
	if (bIsInitialized || !CachedBuildingA || !CachedBuildingB) return;

	if (NavModifier) NavModifier->SetActive(false);

	UpdateWallTransformAndDimensions();

	// Setup instances for the rods and the shield
	TopRodISM->ClearInstances();
	BottomRodISM->ClearInstances();
	ShieldISM->ClearInstances();

	bIsInitialized = true;

	// Register with the shared batch. The own instances below remain: they are
	// the template for mesh, material and the relative pose of the three parts.
	RegisterWithBatch();

	// Add instance for top rod with 0 scale at its Blueprint position
	TopRodISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, 0.f, 1.f)));

	// Add instance for bottom rod with 0 scale at its Blueprint position
	BottomRodISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, 0.f, 1.f)));

	// Add instance for shield plane at its Blueprint position, and hide it
	ShieldISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, TargetScaleY, 1.f)));

	// NOTE: the own ISMs are switched invisible, drawing happens from the batch. An
	// instance datum HERE has no visible effect - the slope goes via SendSlopeToBatch().
	SetShieldVisible(false);

	// A wall that replicated in already-deactivated (e.g. to a late-joining client) must stay
	// collapsed + hidden and NOT play the spawn/inflate animation. The instances above still exist
	// so a later Multicast_ActivateWall can inflate them normally.
	if (bIsDeactivated)
	{
		bIsInitializing = false;
		CurrentScaleY = 0.f;
		UpdateVisibility();
		return;
	}

	bIsInitializing = true;
	GetWorldTimerManager().SetTimer(InitializationTimerHandle, this, &AEnergyWall::OnInitializationTimerComplete, InitializationDuration, false);

	UpdateVisibility();
}

void AEnergyWall::UpdateVisibility()
{
	bIsVisibleByFoW = false;

	if (CachedBuildingA && (CachedBuildingA->IsMyTeam || CachedBuildingA->IsVisibleEnemy))
	{
		bIsVisibleByFoW = true;
	}
	else if (CachedBuildingB && (CachedBuildingB->IsMyTeam || CachedBuildingB->IsVisibleEnemy))
	{
		bIsVisibleByFoW = true;
	}

	// Visibility goes through the instance scale, no longer through SetHiddenInGame.
	//
	// In the shared batch ISM there is no PER-INSTANCE visibility - SetHiddenInGame would hide ALL
	// walls. Invisible here means scale zero; see WriteBatchTransforms.
	if (!bIsInitializing && !bIsDespawning)
	{
		// Outside of build-up and teardown the fog determines the shield. During both phases
		// the tick controls the flicker and must not be overwritten here.
		bShieldLastVisible = bIsVisibleByFoW && !bIsDeactivated;
	}

	if (FoundationDecal)
	{
		// No foundation without a material: a decal without material would draw the white default material.
		FoundationDecal->SetVisibility(bIsVisibleByFoW && !bIsDeactivated && FoundationDecal->GetDecalMaterial() != nullptr);
	}

	WriteBatchTransforms();
}

void AEnergyWall::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(AEnergyWall, CachedBuildingA);
	DOREPLIFETIME(AEnergyWall, CachedBuildingB);
	DOREPLIFETIME(AEnergyWall, bIsDeactivated);
	DOREPLIFETIME(AEnergyWall, TeamId);
}

void AEnergyWall::OnInitializationTimerComplete()
{
	bIsInitializing = false;
	CurrentScaleY = TargetScaleY;

	// Final scale update
	FTransform TopTransform;
	if (TopRodISM->GetInstanceTransform(0, TopTransform))
	{
		TopTransform.SetScale3D(FVector(1.f, TargetScaleY, 1.f));
		TopRodISM->UpdateInstanceTransform(0, TopTransform, false, true, true);
	}

	FTransform BottomTransform;
	if (BottomRodISM->GetInstanceTransform(0, BottomTransform))
	{
		BottomTransform.SetScale3D(FVector(1.f, TargetScaleY, 1.f));
		BottomRodISM->UpdateInstanceTransform(0, BottomTransform, false, true, true);
	}

	// Update visibility based on FoW
	UpdateVisibility();

	RegisterObstacle(TargetDistance2D, TargetWallHeight);
}

void AEnergyWall::InitializeISMs()
{
	if (!NavObstacleBox) return;

	// Align Box Y (Length) with Actor Y (Wall Direction)
	NavObstacleBox->SetRelativeRotation(FRotator(0, 0.f, 0));

	float NativeTopZ = TopRodISM->GetRelativeLocation().Z;
	float NativeBottomZ = BottomRodISM->GetRelativeLocation().Z;
	float NativeHeight = FMath::Max(FMath::Abs(NativeTopZ - NativeBottomZ), 1.0f);
	float NativeLength = 100.0f;
	if (ShieldISM)
	{
		if (UStaticMesh* Mesh = ShieldISM->GetStaticMesh())
		{
			NativeLength = FMath::Max(Mesh->GetBounds().BoxExtent.Y * 2.0f * ShieldISM->GetRelativeScale3D().Y, 1.0f);
		}
	}

	float WallHeight = NativeHeight;

	// Update NavObstacleBox position to be centered between rods
	float MidZ = (NativeTopZ + NativeBottomZ) * 0.5f;
	NavObstacleBox->SetRelativeLocation(FVector(0, 0, MidZ));
	float PreviewScaleY = 500.f / NativeLength; // 500 units long

	// Top Rod
	if (TopRodISM)
	{
		TopRodISM->ClearInstances();
		TopRodISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, PreviewScaleY, 1.f)));
	}

	// Bottom Rod
	if (BottomRodISM)
	{
		BottomRodISM->ClearInstances();
		BottomRodISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, PreviewScaleY, 1.f)));
	}

	// Shield
	if (ShieldISM)
	{
		ShieldISM->ClearInstances();
		ShieldISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.f, PreviewScaleY, 1.f)));
	}
}

void AEnergyWall::InitializeAdditionalISM(UInstancedStaticMeshComponent* InISMComponent)
{
	if (!InISMComponent || !InISMComponent->GetStaticMesh())
	{
		return;
	}

	const FTransform LocalIdentityTransform = FTransform::Identity;
	if (InISMComponent->GetInstanceCount() == 0)
	{
		InISMComponent->AddInstance(LocalIdentityTransform, false);
	}
	else
	{
		InISMComponent->UpdateInstanceTransform(0, LocalIdentityTransform, false, true, false);
	}
}

void AEnergyWall::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if (!HasAuthority()) return;

	AUnitBase* Unit = Cast<AUnitBase>(OtherActor);
	if (Unit)
	{
		UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
		if (ASC)
		{
			TSubclassOf<UGameplayEffect> EffectToApply = (Unit->TeamId == this->TeamId) ? FriendlyEffectClass : EnemyEffectClass;
			if (EffectToApply)
			{
				FGameplayEffectContextHandle EffectContext = ASC->MakeEffectContext();
				EffectContext.AddInstigator(this, this);

				FGameplayEffectSpecHandle NewHandle = ASC->MakeOutgoingSpec(EffectToApply, 1.0f, EffectContext);
				if (NewHandle.IsValid())
				{
					ASC->ApplyGameplayEffectSpecToSelf(*NewHandle.Data.Get());
				}
			}
		}
	}
}

bool AEnergyWall::IsWallActive() const
{
	// bIsInitialized alone is not enough: the box is only measured in RegisterObstacle, and
	// until then it has no extent. A box without extent would report every unit as
	// "not inside" - harmless, but the test then costs every pass for nothing.
	// An opened (or currently dissolving) wall no longer stops anyone: DeactivateNavigation
	// only switches off collision and NavModifier, the box keeps its size - without this check the
	// UEnergyWallFieldProcessor kept pushing workers and logisticians back in front of the open wall.
	return bIsInitialized && !bIsDeactivated && !bIsDespawning && NavObstacleBox && NavObstacleBox->GetScaledBoxExtent().SizeSquared() > 1.f;
}

void AEnergyWall::NotifyLogisticsPassageChanged() const
{
	// Roads and pipelines search their path again as soon as the navmesh has applied the change:
	// around the wall when closed, through it again when opened. Only the server runs the logistics.
	if (!HasAuthority() || !NavObstacleBox)
	{
		return;
	}
	if (ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr)
	{
		Logistics->NotifyPassageChanged(NavObstacleBox->Bounds.GetBox());
	}
}

void AEnergyWall::RegisterObstacle(float Length, float Height)
{
	FVector StartPoint = CachedBuildingA ? CachedBuildingA->GetActorLocation() : FVector::ZeroVector;
	FVector EndPoint = CachedBuildingB ? CachedBuildingB->GetActorLocation() : FVector::ZeroVector;

	// Calculate a diagonal boost for the length padding to ensure no gaps at building connections
	FRotator Rotation = GetActorRotation();
	float AngleRad = FMath::DegreesToRadians(Rotation.Yaw);
	// DiagonalScale is 1.0 for axis-aligned and ~1.414 for 45-degree diagonal
	float DiagonalScale = FMath::Abs(FMath::Sin(AngleRad)) + FMath::Abs(FMath::Cos(AngleRad));
	// Map DiagonalScale [1.0, 1.414...] to [0, 1] for smoother control
	float Alpha = FMath::Clamp((DiagonalScale - 1.0f) / 0.41421356f, 0.0f, 1.0f);

	if (NavObstacleBox)
	{
		// The box no longer blocks units - the UEnergyWallFieldProcessor evaluates that in
		// Mass. But two things have to stay:
		//  - QueryOnly instead of QueryAndPhysics: the collision switch was only here
		//    at all to reliably trigger the navigation mesh update.
		//  - ECC_WorldDynamic BLOCKING: the projectile defense depends on it. The line trace in
		//    ProjectileVisualManager (bCanBeRepelledByEnergyWall) looks for the wall exactly on
		//    this channel. Set to Ignore, all projectiles fly through the wall.
		NavObstacleBox->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		NavObstacleBox->SetCollisionResponseToAllChannels(ECR_Ignore);
		NavObstacleBox->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
		NavObstacleBox->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);

		FVector BoxExtent;
		
		// Thickness adjusted based on angle - use more generous thickness for diagonals
		BoxExtent.X = FMath::Lerp(MinThickness, MaxThickness, Alpha) * 0.5f;
		
		// Set half-extent for Height (Z) with extra padding to ensure it reaches the ground on uneven terrain
		BoxExtent.Z = (Height * 0.5f) + NavigationZPadding;
		
		// Set half-extent for the distance (Length / 2) with padding
		float CurrentPadding = FMath::Lerp(MinPadding, MaxPadding, Alpha);
		BoxExtent.Y = (Length * 0.5f) + CurrentPadding + AgentRadiusPadding;
		
		// Set box properties and ensure navigation is triggered
		NavObstacleBox->SetBoxExtent(BoxExtent, true);
		NavObstacleBox->UpdateBounds();
		NavObstacleBox->UpdateComponentToWorld();
		
		// Position and rotate relative to actor - Actor is already rotated between buildings
		float MidZ = (TopRodISM->GetRelativeLocation().Z + BottomRodISM->GetRelativeLocation().Z) * 0.5f;
		NavObstacleBox->SetRelativeLocation(FVector(0, 0, MidZ));
		NavObstacleBox->SetRelativeRotation(FRotator::ZeroRotator);
		NavObstacleBox->UpdateComponentToWorld();

		if (NavModifier)
		{
			NavModifier->SetAreaClass(UNavArea_EnergyWall::StaticClass());
			NavModifier->FailsafeExtent = BoxExtent;
			NavModifier->SetActive(true);
		}
	}

	if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
	{
		if (NavObstacleBox)
		{
			// Expand the dirty area to ensure neighboring NavMesh tiles are properly updated
			FBox DirtyBox = NavObstacleBox->Bounds.GetBox().ExpandBy(DirtyAreaExpansion);
			
			// Mark area as dirty
			NavSys->AddDirtyArea(DirtyBox, ENavigationDirtyFlag::All);

			// Update Octree
			NavSys->UpdateNavOctreeBounds(this);
			NavSys->UpdateActorInNavOctree(*this);

			// Refresh modifiers after the octree update
			if (NavModifier)
			{
				NavModifier->RefreshNavigationModifiers();
			}
		}
	}

	// Only HERE, not earlier: before this the box is not at its final size yet,
	// and clearing with half a length would leave the second half overgrown.
	ClearPCGAlongWall();
	NotifyLogisticsPassageChanged();
}

int32 AEnergyWall::ClearPCGAlongWall()
{
	if (!bClearPCGAlongWall || !NavObstacleBox)
	{
		return 0;
	}

	// Location and rotation of the box, but WITHOUT its scale.
	//
	// This is not cosmetic, it is the difference between right and wrong:
	// TransformPosition with the inverse of a SCALED transform removes the scale - the local
	// coordinates would come out unscaled and be tested against a scaled half extent. At
	// scale 1 that goes unnoticed, at any other the wall clears a strip that is wrong by
	// exactly that factor. And the padding would also no longer be in
	// centimeters.
	//
	// So: unscaled transform plus scaled half extent. Both then in world scale.
	const FTransform BoxLocation(NavObstacleBox->GetComponentQuat(),
	                        NavObstacleBox->GetComponentLocation());
	const FVector HalfExtent = NavObstacleBox->GetScaledBoxExtent();

	// Not replicated and executed on every machine - the vegetation is purely visual,
	// each side carries its own instances. The radius path of the buildings does the same.
	const int32 Removed = UPCGClearingBlueprintLibrary::ClearPCGInstancesInBox(
		this,
		BoxLocation,
		HalfExtent,
		PCGClearPadding,
		/*bIncludeVertical=*/false);

	// Verbose and not Warning: invisible in normal operation, but verifiable on demand with
	// -LogCmds="LogRTSActor Verbose". Without such a line "nothing was cleared"
	// cannot be told apart from "there was nothing there".
	return Removed;
}

void AEnergyWall::DeactivateNavigation()
{
	if (NavObstacleBox)
	{
		// Use collision toggling for dynamic navigation state changes
		NavObstacleBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}

	if (NavModifier)
	{
		NavModifier->SetAreaClass(nullptr);
		NavModifier->SetActive(false);
	}

	if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
	{
		// Force refresh of the octree and then modifiers
		NavSys->UpdateNavOctreeBounds(this);
		NavSys->UpdateActorInNavOctree(*this);

		if (NavModifier)
		{
			NavModifier->RefreshNavigationModifiers();
		}

		if (NavObstacleBox)
		{
			FBox DirtyBox = NavObstacleBox->Bounds.GetBox().ExpandBy(DirtyAreaExpansion);
			NavSys->AddDirtyArea(DirtyBox, ENavigationDirtyFlag::All);
		}
	}
	NotifyLogisticsPassageChanged();
}

void AEnergyWall::ApplyDespawnEffects()
{
	// The dissolve time goes into custom data 0, no longer into a dynamic material PER WALL.
	//
	// In the shared batch ISM all walls share ONE material - creating a dynamic material
	// would have given all of them the same dissolve time, and the wall built first would have
	// triggered the animation of all others. The material reads the value from PerInstanceCustomData
	// (slot 0) instead of the scalar parameter DespawnStartTimeParameterName.
	if (UEnergyWallBatchSubsystem* Batch = UEnergyWallBatchSubsystem::Get(this))
	{
		const float NowSeconds = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
		Batch->SetDissolveStart(EEnergyWallPart::TopRod,    BatchIndexTop,    NowSeconds);
		Batch->SetDissolveStart(EEnergyWallPart::BottomRod, BatchIndexBottom, NowSeconds);
		Batch->SetDissolveStart(EEnergyWallPart::Shield,    BatchIndexShield, NowSeconds);
	}
}

void AEnergyWall::ActivateNavigation()
{
	RegisterObstacle(TargetDistance2D, TargetWallHeight);
}

void AEnergyWall::Multicast_DeactivateWall_Implementation()
{
	if (bIsDeactivated || bIsDespawning) return;

	bIsDespawning = true;
	bIsInitializing = false;
	bIsDeactivated = true;

	ApplyDespawnEffects();
	DeactivateNavigation();

	GetWorldTimerManager().SetTimer(InitializationTimerHandle, this, &AEnergyWall::OnDeactivationTimerComplete, DespawnDelay, false);
}

void AEnergyWall::Multicast_ActivateWall_Implementation()
{
	if (!bIsDeactivated && !bIsDespawning) return;

	UpdateWallTransformAndDimensions();
	
	bIsInitializing = true;
	bIsDespawning = false;
	bIsDeactivated = false;

	GetWorldTimerManager().SetTimer(InitializationTimerHandle, this, &AEnergyWall::OnInitializationTimerComplete, InitializationDuration, false);

	UpdateVisibility();
}

void AEnergyWall::OnDeactivationTimerComplete()
{
	bIsDespawning = false;
	CurrentScaleY = 0.f;

	// Final scale update to ensure it's hidden
	FTransform TopTransform;
	if (TopRodISM->GetInstanceTransform(0, TopTransform))
	{
		TopTransform.SetScale3D(FVector(1.f, 0.f, 1.f));
		TopRodISM->UpdateInstanceTransform(0, TopTransform, false, true, true);
	}

	FTransform BottomTransform;
	if (BottomRodISM->GetInstanceTransform(0, BottomTransform))
	{
		BottomTransform.SetScale3D(FVector(1.f, 0.f, 1.f));
		BottomRodISM->UpdateInstanceTransform(0, BottomTransform, false, true, true);
	}

	UpdateVisibility();
}

void AEnergyWall::StartDespawn(AActor* DestroyedActor)
{
	// A real (active-wall) despawn is already running with its lifespan counting down: don't restart it.
	if (bIsDespawning && GetLifeSpan() > 0.0f)
	{
		return;
	}

	// Stop listening to the (now dying) buildings on every path.
	if (CachedBuildingA) CachedBuildingA->OnDestroyed.RemoveAll(this);
	if (CachedBuildingB) CachedBuildingB->OnDestroyed.RemoveAll(this);

	bIsInitializing = false;
	GetWorldTimerManager().ClearTimer(InitializationTimerHandle);

	// If the wall was already deactivated (rods collapsed to 0, shield hidden), tear it down
	// SILENTLY. We must NOT set bIsDespawning here: the Tick despawn branch would otherwise reset
	// CurrentScaleY = TargetScaleY (re-inflating the rods from 0 to full) and flicker the shield
	// back on -> the reported "deactivated wall reappears / replays a despawn animation on building
	// death" bug (and on clients, with no lifespan/timer, it would be stuck at full scale until the
	// replicated actor destroy arrives).
	if (bIsDeactivated)
	{
		bIsDespawning = false;
		CurrentScaleY = 0.f;

		FTransform InstTransform;
		if (TopRodISM && TopRodISM->GetInstanceTransform(0, InstTransform))
		{
			InstTransform.SetScale3D(FVector(1.f, 0.f, 1.f));
			TopRodISM->UpdateInstanceTransform(0, InstTransform, false, true, true);
		}
		if (BottomRodISM && BottomRodISM->GetInstanceTransform(0, InstTransform))
		{
			InstTransform.SetScale3D(FVector(1.f, 0.f, 1.f));
			BottomRodISM->UpdateInstanceTransform(0, InstTransform, false, true, true);
		}
		if (ShieldISM) SetShieldVisible(false);

		DeactivateNavigation(); // idempotent; nav is already down for a deactivated wall
		if (HasAuthority())
		{
			SetLifeSpan(DespawnDelay);
		}
		return;
	}

	// Normal active-wall despawn: unchanged shrink/dissolve animation.
	bIsDespawning = true;
	ApplyDespawnEffects();
	DeactivateNavigation();

	if (HasAuthority())
	{
		SetLifeSpan(DespawnDelay);
	}
}


// ============================================================================================
// Batch drawing (09.09.2026)
//
// Previously each wall held three own ISM components with ONE instance each - so 3N draw calls
// for N walls. The components remain as mesh and material source (the Blueprint sets them),
// but are hidden; drawing happens via three shared ISMs in the
// UEnergyWallBatchSubsystem.
//
// The instance transforms were purely LOCAL (position and rotation zero, only the Y scale
// changed) - the pose came from the actor transform. In the shared ISM both have to be
// combined, hence component transform * scale.
// ============================================================================================

void AEnergyWall::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	UnregisterFromBatch();
	Super::EndPlay(EndPlayReason);
}

void AEnergyWall::SendSlopeToBatch()
{
	// All THREE parts need the same value: top and bottom rod and the shield are
	// sheared together, otherwise they drift apart.
	UEnergyWallBatchSubsystem* Batch = UEnergyWallBatchSubsystem::Get(this);
	if (!Batch)
	{
		return;
	}

	Batch->SetSlope(EEnergyWallPart::TopRod,    BatchIndexTop,    WallSlopePerUnit, WallDirectionXY);
	Batch->SetSlope(EEnergyWallPart::BottomRod, BatchIndexBottom, WallSlopePerUnit, WallDirectionXY);
	Batch->SetSlope(EEnergyWallPart::Shield,    BatchIndexShield, WallSlopePerUnit, WallDirectionXY);
}

void AEnergyWall::RegisterWithBatch()
{
	UEnergyWallBatchSubsystem* Batch = UEnergyWallBatchSubsystem::Get(this);
	if (!Batch || BatchIndexTop != INDEX_NONE)
	{
		return;
	}

	// Stop drawing the own components - they only remain as templates.
	if (TopRodISM)    { TopRodISM->SetVisibility(false, true); }
	if (BottomRodISM) { BottomRodISM->SetVisibility(false, true); }
	if (ShieldISM)    { ShieldISM->SetVisibility(false, true); }

	BatchIndexTop    = Batch->OccupySlot(EEnergyWallPart::TopRod,    TopRodISM,    FTransform::Identity);
	BatchIndexBottom = Batch->OccupySlot(EEnergyWallPart::BottomRod, BottomRodISM, FTransform::Identity);
	BatchIndexShield = Batch->OccupySlot(EEnergyWallPart::Shield,    ShieldISM,    FTransform::Identity);

	// Supply the slope right after allocating - the slot is fresh and is 0.
	SendSlopeToBatch();

	WriteBatchTransforms();
}

void AEnergyWall::SetShieldVisible(bool bIsVisible)
{
	if (bShieldLastVisible == bIsVisible)
	{
		return;
	}

	bShieldLastVisible = bIsVisible;
	WriteBatchTransforms();
}

void AEnergyWall::UnregisterFromBatch()
{
	UEnergyWallBatchSubsystem* Batch = UEnergyWallBatchSubsystem::Get(this);
	if (!Batch)
	{
		return;
	}

	Batch->ReleaseSlot(EEnergyWallPart::TopRod,    BatchIndexTop);
	Batch->ReleaseSlot(EEnergyWallPart::BottomRod, BatchIndexBottom);
	Batch->ReleaseSlot(EEnergyWallPart::Shield,    BatchIndexShield);

	BatchIndexTop = INDEX_NONE;
	BatchIndexBottom = INDEX_NONE;
	BatchIndexShield = INDEX_NONE;
}

void AEnergyWall::WriteBatchTransforms()
{
	UEnergyWallBatchSubsystem* Batch = UEnergyWallBatchSubsystem::Get(this);
	if (!Batch || BatchIndexTop == INDEX_NONE)
	{
		return;
	}

	// The Y scale is the build-up and teardown of the wall; position and rotation come from the
	// component attached to the wall actor.
	// Invisible = scale zero.
	//
	// Deliberately NOT via custom data: measured on 09.09.2026, NEITHER of the two wall materials
	// (M_Shield_AH_Inst, MI_Emissive_03) has a suitable parameter - the material would have had to
	// be rebuilt first. Via the scale it works without touching any material, and it
	// matches the existing look: the wall already moves up and down via the Y scale
	// during build-up and teardown anyway.
	auto WorldPose = [this](const UInstancedStaticMeshComponent* ComponentRef, bool bIsVisible) -> FTransform
	{
		FTransform T = ComponentRef ? ComponentRef->GetComponentTransform() : GetActorTransform();
		if (!bIsVisible)
		{
			T.SetScale3D(FVector::ZeroVector);
			return T;
		}

		const FVector S = T.GetScale3D();
		T.SetScale3D(FVector(S.X, S.Y * CurrentScaleY, S.Z));
		return T;
	};

	// THE RODS ARE TILTED, NOT SHEARED.
	//
	// A rod is a cylinder, i.e. a one-dimensional part - it needs no shear, it only has to
	// stand slanted, then it forms exactly the top or bottom edge of the shield.
	// That avoids touching MI_Emissive_03, which the rods SHARE with other objects in the
	// project; building a shear in there would have affected everything else that uses it.
	// Only the shield (a surface) is sheared in the material.
	auto WithTilt = [this](FTransform T) -> FTransform
	{
		if (FMath::IsNearlyZero(WallSlopePerUnit))
		{
			return T;
		}

		// Rotation around the LOCAL X axis (roll): the rod's longitudinal axis is Y, and a rotation
		// around X raises one end and lowers the other.
		// SIGN: negative. Measured on the image of 22.09.2026 - with positive roll the rods ran
		// opposite to the shield and crossed it. The direction of rotation around the local X axis
		// is opposite to the slope.
		const float AngleDeg = -FMath::RadiansToDegrees(FMath::Atan(WallSlopePerUnit));
		T.SetRotation(T.GetRotation() * FQuat(FRotator(0.f, 0.f, AngleDeg)));

		// Slanted is longer than horizontal: without this stretch the rod ends before the
		// higher tower. The factor is the hypotenuse of 1 and the slope.
		const FVector S = T.GetScale3D();
		T.SetScale3D(FVector(S.X, S.Y * FMath::Sqrt(1.f + WallSlopePerUnit * WallSlopePerUnit), S.Z));
		return T;
	};

	Batch->SetTransform(EEnergyWallPart::TopRod,    BatchIndexTop,    WithTilt(WorldPose(TopRodISM,    bIsVisibleByFoW)));
	Batch->SetTransform(EEnergyWallPart::BottomRod, BatchIndexBottom, WithTilt(WorldPose(BottomRodISM, bIsVisibleByFoW)));
	Batch->SetTransform(EEnergyWallPart::Shield,    BatchIndexShield, WorldPose(ShieldISM,    bIsVisibleByFoW && bShieldLastVisible));
}
