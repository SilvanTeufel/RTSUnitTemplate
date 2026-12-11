// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/PlayerColorPreviewActor.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Subsystems/UnitVisualManager.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Kismet/KismetRenderingLibrary.h"

APlayerColorPreviewActor::APlayerColorPreviewActor()
{
	PrimaryActorTick.bCanEverTick = true;
	// The start selection pauses the game - the preview has to turn and follow the colour choice right then.
	PrimaryActorTick.bTickEvenWhenPaused = true;
	bReplicates = false;
	SetCanBeDamaged(false);

	Pivot = CreateDefaultSubobject<USceneComponent>(TEXT("Pivot"));
	RootComponent = Pivot;

	Turntable = CreateDefaultSubobject<USceneComponent>(TEXT("Turntable"));
	Turntable->SetupAttachment(Pivot);

	Mesh = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("Mesh"));
	Mesh->SetupAttachment(Turntable);
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Mesh->SetCastShadow(false);
	Mesh->bReceivesDecals = false;
	Mesh->SetVisibleInSceneCaptureOnly(true);	// never in the game view, only in its own capture

	Capture = CreateDefaultSubobject<USceneCaptureComponent2D>(TEXT("Capture"));
	Capture->SetupAttachment(RootComponent);
	Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
	// Base colour, not final colour: high above the map the final image came out black (no lighting up there - the
	// studio captures of the material skill hit the same). The colour, pattern and crest are all in the base colour.
	Capture->CaptureSource = ESceneCaptureSource::SCS_BaseColor;
	Capture->bCaptureEveryFrame = true;
	Capture->bCaptureOnMovement = false;
	Capture->FOVAngle = 30.f;
	// The map's post process (fog of war, grading) and fog must not reach the preview.
	Capture->ShowFlags.SetPostProcessMaterial(false);
	Capture->ShowFlags.SetFog(false);
	Capture->ShowFlags.SetVolumetricFog(false);
	Capture->ShowFlags.SetAtmosphere(false);
	Capture->ShowFlags.SetDecals(false);
	Capture->PostProcessBlendWeight = 1.f;
	Capture->PostProcessSettings.bOverride_AutoExposureMinBrightness = true;
	Capture->PostProcessSettings.bOverride_AutoExposureMaxBrightness = true;
	Capture->PostProcessSettings.AutoExposureMinBrightness = 1.f;
	Capture->PostProcessSettings.AutoExposureMaxBrightness = 1.f;
}

bool APlayerColorPreviewActor::SetupFromUnitClass(TSubclassOf<AUnitBase> UnitClass, int32 InTeamId)
{
	TeamId = InTeamId;
	const AMassUnitBase* CDO = UnitClass ? Cast<AMassUnitBase>(UnitClass->GetDefaultObject()) : nullptr;
	const UInstancedStaticMeshComponent* Template = CDO ? CDO->ISMComponent : nullptr;
	UStaticMesh* StaticMesh = Template ? Template->GetStaticMesh() : nullptr;
	if (!StaticMesh)
	{
		return false;
	}
	bBuilding = CDO->IsA<ABuildingBase>();
	MeshScale = Template->GetRelativeScale3D();

	Mesh->SetStaticMesh(StaticMesh);
	for (int32 i = 0; i < Template->GetNumMaterials(); ++i)
	{
		Mesh->SetMaterial(i, Template->GetMaterial(i));
	}
	Mesh->SetNumCustomDataFloats(FMath::Max(Template->NumCustomDataFloats,
		UUnitVisualManager::TeamColorCustomDataIndex + UUnitVisualManager::TeamColorCustomDataNum));
	Mesh->ClearInstances();
	Mesh->AddInstance(FTransform(FQuat::Identity, FVector::ZeroVector, MeshScale));

	// Frame it: bounds of the scaled mesh, its centre on the turntable axis.
	const FBoxSphereBounds B = StaticMesh->GetBounds();
	const float Radius = FMath::Max(1.f, static_cast<float>(B.SphereRadius * MeshScale.GetAbsMax()));
	const FRotator MeshYaw(0.f, Template->GetRelativeRotation().Yaw, 0.f);
	Mesh->SetRelativeLocationAndRotation(-MeshYaw.RotateVector(B.Origin * MeshScale), MeshYaw);
	const float Distance = Radius / FMath::Tan(FMath::DegreesToRadians(Capture->FOVAngle * 0.5f)) * 1.1f;
	const FRotator View(-ViewPitch, 180.f, 0.f);
	Capture->SetRelativeLocationAndRotation(-View.Vector() * Distance, View);
	Capture->ShowOnlyComponents.Reset();
	Capture->ShowOnlyComponent(Mesh);

	if (!RenderTarget)
	{
		// Linear base colour into a non-sRGB target: the UI shows it gamma-lifted (like the studio contact sheets).
		RenderTarget = UKismetRenderingLibrary::CreateRenderTarget2D(this, TextureSize, TextureSize, RTF_RGBA8, FLinearColor::Transparent);
	}
	Capture->TextureTarget = RenderTarget;
	WriteColour();
	return RenderTarget != nullptr;
}

void APlayerColorPreviewActor::WriteColour()
{
	if (const UUnitVisualManager* Visuals = GetWorld() ? GetWorld()->GetSubsystem<UUnitVisualManager>() : nullptr)
	{
		Visuals->WriteTeamColorValues(Mesh, 0, TeamId, bBuilding, &MeshScale);
		Mesh->MarkRenderStateDirty();
	}
}

void APlayerColorPreviewActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	// The mesh turns, the camera stays: every side and its crest comes round.
	Turntable->AddRelativeRotation(FRotator(0.f, TurnSpeed * DeltaSeconds, 0.f));
	// The choice comes back from the server: read it a few times a second.
	ColourTimer -= DeltaSeconds;
	if (ColourTimer <= 0.f)
	{
		ColourTimer = 0.2f;
		WriteColour();
	}
}
