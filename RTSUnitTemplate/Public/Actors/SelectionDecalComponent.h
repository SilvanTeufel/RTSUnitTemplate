// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Components/DecalComponent.h"
#include "SelectionDecalComponent.generated.h"

class UDecalComponent;
class UMaterialInstanceDynamic;

UCLASS(ClassGroup=(Custom), meta=(BlueprintSpawnableComponent))
class RTSUNITTEMPLATE_API USelectionDecalComponent : public UDecalComponent
{
	GENERATED_BODY()

public:
	USelectionDecalComponent();

protected:
	virtual void BeginPlay() override;

public:
	// The decal material assigned in the Blueprint. 
	// This should be a material whose domain is set to "Deferred Decal".
	//UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Selection Decal")
	//UMaterialInterface* DecalMaterial;

	// Function to show the decal (e.g. with a certain colour).
	UPROPERTY(EditAnywhere, Category = "Selection Decal")
	FLinearColor SelectionColor = FLinearColor::Green;
	
	UFUNCTION(BlueprintCallable, Category = "Selection Decal")
	void ShowSelection();

	// Function to hide the decal.
	UFUNCTION(BlueprintCallable, Category = "Selection Decal")
	void HideSelection();

private:
	// The actual decal component projecting the selection circle.
	//UPROPERTY(VisibleAnywhere, Category = "Selection Decal")
	//UDecalComponent* SelectionDecal;

	// A dynamic instance of the material to change parameters like colour at runtime.
	UPROPERTY()
	UMaterialInstanceDynamic* DynamicDecalMaterial;
};