// SelectionDecalComponent.cpp

// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/SelectionDecalComponent.h" // Adjust path if needed
#include "Materials/MaterialInstanceDynamic.h"

USelectionDecalComponent::USelectionDecalComponent()
{
	PrimaryComponentTick.bCanEverTick = false;

	// --- ALL REMOVED ---
	// No CreateDefaultSubobject and no SetupAttachment needed anymore!

	// We configure THIS component directly.
	SetVisibility(false);
	SetHiddenInGame(true);
	// Rotate the decal so it is projected from top to bottom onto the ground.
	SetRelativeRotation(FRotator(90.0f, 0.0f, 0.0f));

	// The decal size. Can also be adjusted in the Blueprint.
	DecalSize = FVector(100.f, 100.f, 100.f); 
}

void USelectionDecalComponent::BeginPlay()
{
	Super::BeginPlay();

	// Create a dynamic material instance from the material assigned to THIS component
	// in the Blueprint.
	if (DecalMaterial)
	{
		// IMPORTANT: we call SetDecalMaterial on ourselves to set the dynamic instance.
		DynamicDecalMaterial = UMaterialInstanceDynamic::Create(DecalMaterial, this);
		SetDecalMaterial(DynamicDecalMaterial);
		SetHiddenInGame(true);
	}
}

void USelectionDecalComponent::ShowSelection()
{
	if (DynamicDecalMaterial)
	{
		// Set a vector parameter named "SelectionColor" in the material.
		DynamicDecalMaterial->SetVectorParameterValue("SelectionColor", SelectionColor);
	}
    
	// We call SetVisibility directly on THIS component.
	SetVisibility(true);
	SetHiddenInGame(false);
}

void USelectionDecalComponent::HideSelection()
{
	// We call SetVisibility directly on THIS component.
	SetVisibility(false);
	SetHiddenInGame(true);
}