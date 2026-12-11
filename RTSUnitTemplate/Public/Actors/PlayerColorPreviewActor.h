// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "PlayerColorPreviewActor.generated.h"

class UInstancedStaticMeshComponent;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
class AUnitBase;

/**
 * Colour preview of the start screen (tester wish 08.12.2026: see colour, pattern and crest before confirming).
 * Local only, never replicated: one instance of a unit's or building's mesh with the unit's materials, far above the
 * map, turning slowly, filmed by its own capture into a render target the widget shows. The instance gets the same
 * custom data as the pooled units (UUnitVisualManager::WriteTeamColorValues), so it shows exactly what the units get.
 */
UCLASS(NotPlaceable, Transient)
class RTSUNITTEMPLATE_API APlayerColorPreviewActor : public AActor
{
	GENERATED_BODY()

public:
	APlayerColorPreviewActor();

	/** Mesh, materials and scale of the unit class's ISMComponent; the camera frames it. False = nothing to show. */
	bool SetupFromUnitClass(TSubclassOf<AUnitBase> UnitClass, int32 InTeamId);

	UTextureRenderTarget2D* GetRenderTarget() const { return RenderTarget; }

	virtual void Tick(float DeltaSeconds) override;

	/** Degrees per second. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Preview")
	float TurnSpeed = 25.f;

	/** Seen from this far above the horizon (degrees). */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Preview")
	float ViewPitch = 28.f;

	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Preview")
	int32 TextureSize = 512;

protected:
	UPROPERTY()
	USceneComponent* Pivot;

	/** Turns; carries the mesh. The capture hangs on the pivot and stays. */
	UPROPERTY()
	USceneComponent* Turntable;

	UPROPERTY()
	UInstancedStaticMeshComponent* Mesh;

	UPROPERTY()
	USceneCaptureComponent2D* Capture;

	UPROPERTY(Transient)
	UTextureRenderTarget2D* RenderTarget;

	int32 TeamId = 0;
	bool bBuilding = false;
	FVector MeshScale = FVector::OneVector;
	float ColourTimer = 0.f;

	void WriteColour();
};
