// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AWorkArea: materials and dynamic material instances (split from WorkArea.cpp, 22.12.2026 - no logic change).

#include "Actors/WorkArea.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/BuildingBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "EngineUtils.h"   // TActorIterator (AbandonIfUnclaimed: find a worker still walking here)
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (AI-only orphan cleanup)
#include "Core/WorkerData.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Net/UnrealNetwork.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Mass/Signals/MySignals.h"   // UnitSignals::Idle / GoToResourceExtraction (ReserveMiningSlotOrReassign follow-up)
#include "Engine/Texture.h"
#include "Actors/FogActor.h"   // IsWorldPositionRevealed (fog gate for planned build sites)
#include "Controller/PlayerController/CustomControllerBase.h"   // AlliedTeamsMask


void AWorkArea::TemporarilyChangeMaterial()
{
    // Ensure the Mesh component and the temporary material are valid
    if (!Mesh || !TemporaryHighlightMaterial)
    {
        return;
    }

    // If a revert timer is already active, clear it. This handles rapidly calling the function.
    GetWorld()->GetTimerManager().ClearTimer(ChangeMaterialTimerHandle);

    // If we haven't stored the original material yet, store it now.
    // This prevents overwriting the true original material if the function is called multiple times.
    if (!OriginalMaterial)
    {
        // We assume the material is on element index 0.
        OriginalMaterial = Mesh->GetMaterial(0); 
    }
    
    // Apply the temporary material
    Mesh->SetMaterial(0, TemporaryHighlightMaterial);

    // Duration from the setting instead of hardwired - see HighlightDuration.
    const float RevertDelay = FMath::Max(0.05f, HighlightDuration);
    GetWorld()->GetTimerManager().SetTimer(
        ChangeMaterialTimerHandle,      // The handle to manage this timer
        this,                           // The object to call the function on
        &AWorkArea::RevertMaterial,     // The function to call
        RevertDelay,                    // The delay in seconds
        false                           // Do not loop
    );
}

/**
 * Reverts the material back to the one stored in OriginalMaterial.
 */
void AWorkArea::RevertMaterial()
{
    // Clear the running timer as well. Otherwise, after an early reset (e.g. on drop)
    // it fires a second time and resets a meanwhile valid
    // material again.
    if (UWorld* W = GetWorld())
    {
        W->GetTimerManager().ClearTimer(ChangeMaterialTimerHandle);
    }

    // Ensure the Mesh and the stored OriginalMaterial are still valid
    if (Mesh && OriginalMaterial)
    {
        // Apply the original material back to the mesh
        Mesh->SetMaterial(0, OriginalMaterial);
    }
    else
    {
    }
    
    // Clear the stored material pointer now that we are done with it.
    // This makes the logic in TemporarilyChangeMaterial correct for the next time it's called.
    OriginalMaterial = nullptr;

    // It's good practice to clear the handle after the timer has finished its job.
    GetWorld()->GetTimerManager().ClearTimer(ChangeMaterialTimerHandle);
}

void AWorkArea::EnableMID()
{
	if (!bMIDEnabled)
	{
		bMIDEnabled = true;
		SetupMID();
	}
}

void AWorkArea::OnRep_MIDEnabled()
{
	SetupMID();
}

void AWorkArea::SetupMID()
{
	// The build material comes at build start (EnableMID) - reliably on every client via
	// OnRep_MIDEnabled. Surfaces that should disappear at build start (Xeno) therefore also hide
	// here and not only via StartedBuilding (dedicated server, 16.10.2026).
	if (bHideMeshOnBuildStart && Mesh)
	{
		Mesh->SetVisibility(false, /*bPropagateToChildren=*/false);
		bMeshHiddenByBuildStart = true;
	}

	if (Mesh && !WorkAreaMID)
	{
		UMaterialInterface* SourceMaterial = BuildMaterial ? BuildMaterial : Mesh->GetMaterial(0);
		if (SourceMaterial)
		{
			WorkAreaMID = Mesh->CreateDynamicMaterialInstance(0, SourceMaterial);
			WorkAreaMID->SetScalarParameterValue(OffsetParameterName, OffsetParameterValue);
			if (BaseTexParameterValue)
				WorkAreaMID->SetTextureParameterValue(BaseTexParameterName, BaseTexParameterValue);
			if (MetallicTexParameterValue)
				WorkAreaMID->SetTextureParameterValue(MetallicTexParameterName, MetallicTexParameterValue);
			if (NormalTexParameterValue)
				WorkAreaMID->SetTextureParameterValue(NormalTexParameterName, NormalTexParameterValue);
			if (SpecTexParameterValue)
				WorkAreaMID->SetTextureParameterValue(SpecTexParameterName, SpecTexParameterValue);
			if (BuildColorTint.A > 0.f)
				WorkAreaMID->SetVectorParameterValue(ColorTintParameterName, BuildColorTint);
			if (!GetWorld()->GetTimerManager().IsTimerActive(ChangeMaterialTimerHandle))
			{
				Mesh->SetMaterial(0, WorkAreaMID);
			}
			else
			{
				OriginalMaterial = WorkAreaMID;
			}
		}

		// Further slots (merged meshes): the same build material, with the textures of that slot.
		const int32 SlotCount = FMath::Min(AdditionalSlotTextures.Num(), Mesh->GetNumMaterials() - 1);
		for (int32 i = 0; i < SlotCount; ++i)
		{
			const int32 Slot = i + 1;
			UMaterialInterface* SlotSource = BuildMaterial ? BuildMaterial : Mesh->GetMaterial(Slot);
			if (!SlotSource)
			{
				continue;
			}
			const FWorkAreaSlotTextures& Tex = AdditionalSlotTextures[i];
			UMaterialInstanceDynamic* SlotMID = Mesh->CreateDynamicMaterialInstance(Slot, SlotSource);
			SlotMID->SetScalarParameterValue(OffsetParameterName, OffsetParameterValue);
			if (Tex.Base)
				SlotMID->SetTextureParameterValue(BaseTexParameterName, Tex.Base);
			if (Tex.Metallic)
				SlotMID->SetTextureParameterValue(MetallicTexParameterName, Tex.Metallic);
			if (Tex.Normal)
				SlotMID->SetTextureParameterValue(NormalTexParameterName, Tex.Normal);
			if (Tex.Spec)
				SlotMID->SetTextureParameterValue(SpecTexParameterName, Tex.Spec);
			if (BuildColorTint.A > 0.f)
				SlotMID->SetVectorParameterValue(ColorTintParameterName, BuildColorTint);
			AdditionalSlotMIDs.Add(SlotMID);
		}
	}
}
