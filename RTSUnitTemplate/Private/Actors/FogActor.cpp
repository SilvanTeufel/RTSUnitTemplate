// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/FogActor.h"

#include "MassActorSubsystem.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "System/PlayerTeamSubsystem.h"
#include "Engine/GameInstance.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "EngineUtils.h"
#include "RenderingThread.h"

// Sets default values
AFogActor::AFogActor()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;
	bAlwaysRelevant = true;

	SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("RootSceneComponent")));

	// --- 1. CREATE THE COMPONENT ---
	PostProcessComponent = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcessComponent"));
	PostProcessComponent->SetupAttachment(RootComponent); // Attach it to our root

	// --- 2. SET ITS CORE PROPERTIES ---
    
	// Set a high priority to ensure it overrides other volumes in the scene.
	PostProcessComponent->Priority = 100.0f;

	// Make the volume affect the entire world, not just a box area.
	PostProcessComponent->bUnbound = true;
    
	// We initially disable it. The code will enable it for the correct player.
	PostProcessComponent->bEnabled = false; 

	FogMinBounds = FVector2D(-FogSize*50, -FogSize*50);
	FogMaxBounds = FVector2D(FogSize*50, FogSize*50);

}

void AFogActor::BeginPlay()
{
	Super::BeginPlay();
	InitFogMaskTexture();

	// Register with local controller if possible
	if (GetNetMode() != NM_DedicatedServer)
	{
		if (APlayerController* PC = GetWorld()->GetFirstPlayerController())
		{
			if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
			{
				CustomPC->OnTeamIdChanged.AddDynamic(this, &AFogActor::OnTeamIdChanged);
			}
		}
	}

	// Try immediately; if TeamId isn’t replicated yet, we’ll retry via timer below.
	InitializeFogPostProcess();

	if (PostProcessComponent && !PostProcessComponent->bEnabled)
	{
		GetWorldTimerManager().SetTimer(
			FogUpdateTimerHandle,
			this,
			&AFogActor::RetryInitializeFogPostProcess,
			0.25f,
			true,
			0.25f);
	}
}

void AFogActor::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
}

void AFogActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AFogActor, TeamId);
	DOREPLIFETIME(AFogActor, FogMinBounds);
	DOREPLIFETIME(AFogActor, FogMaxBounds);
}


void AFogActor::InitFogMaskTexture()
{
	// Ensure bounds
	FogMinBounds = FVector2D(-FogSize*50, -FogSize*50);
	FogMaxBounds = FVector2D(FogSize*50, FogSize*50);
	
	// Create transient texture if needed
	if (!FogMaskTexture)
	{
		FogMaskTexture = UTexture2D::CreateTransient(FogTexSize, FogTexSize, PF_B8G8R8A8);
		check(FogMaskTexture);
		FogMaskTexture->SRGB = false;
		FogMaskTexture->CompressionSettings = TC_VectorDisplacementmap;
		
		// --- ADD THESE LINES TO PREVENT REPETITION ---
		FogMaskTexture->AddressX = TA_Clamp;
		FogMaskTexture->AddressY = TA_Clamp;
		// ---------------------------------------------
		
		FogMaskTexture->AddToRoot();
		FogMaskTexture->UpdateResource();
	}

	// Allocate and clear pixel buffer once
	FogPixels.SetNum(FogTexSize * FogTexSize);
	for (FColor& Pixel : FogPixels)
	{
		Pixel = FColor::Black;
	}

	// Upload an initial black mask so the material has valid data immediately
	if (FogMaskTexture)
	{
		FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, FogTexSize, FogTexSize);
		FogMaskTexture->UpdateTextureRegions(
			0, 1, Region,
			FogTexSize * sizeof(FColor),
			sizeof(FColor),
			reinterpret_cast<uint8*>(FogPixels.GetData())
		);
	}
}

void AFogActor::RetryInitializeFogPostProcess()
{
	InitPPAttempts++;
	InitializeFogPostProcess();
}

void AFogActor::InitializeFogPostProcess()
{
	if (!FogMaskTexture)
	{
		InitFogMaskTexture();
	}

	APlayerController* PC = GetWorld()->GetFirstPlayerController();
	ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC);
	
	if (CustomPC && CustomPC->IsLocalController() && TeamId != -1 && CustomPC->SelectableTeamId == TeamId)
	{
		UPostProcessComponent* PPC = PostProcessComponent;
		if (CustomPC->bFogOfWarCheatDisabled)
		{
			// Cheat "FoW Toggle": aus, bis der Schalter wieder umgelegt wird.
			if (PPC && PPC->bEnabled)
			{
				PPC->bEnabled = false;
			}
			return;
		}
		if (FogMaterial && FogMaskTexture && PPC)
		{
			if (!PPC->bEnabled)
			{
				// Das Blendable nur einmal anlegen - nach einem Cheat-Aus wird der PostProcess hier
				// erneut eingeschaltet, und ein zweites Blendable wuerde den Nebel doppelt legen.
				if (!FogMID)
				{
					FogMID = UMaterialInstanceDynamic::Create(FogMaterial, this);
					PPC->Settings.AddBlendable(FogMID, 1.0f);
				}
				FogMID->SetTextureParameterValue(TEXT("FogMaskTex"), FogMaskTexture);
				FVector4 FogBounds(FogMinBounds.X, FogMinBounds.Y, FogMaxBounds.X, FogMaxBounds.Y);
				FogMID->SetVectorParameterValue(TEXT("FogBounds"), FogBounds);
				FogMID->SetScalarParameterValue(TEXT("GroundPlaneZ"), bUseFogGroundPlane ? FogGroundPlaneZ : -10000000.f);
				PPC->bEnabled = true;
				GetWorldTimerManager().ClearTimer(FogUpdateTimerHandle);
			}
		}
	}
	else 
	{
		UPostProcessComponent* PPC = PostProcessComponent;
		if (PPC && PPC->bEnabled)
		{
			PPC->bEnabled = false;
		}
	}
}

void AFogActor::OnTeamIdChanged(int32 NewTeamId)
{
	InitializeFogPostProcess();
}

void AFogActor::ResizeFog(int32 NewFogSize, int32 NewTexSize)
{
	NewFogSize = FMath::Max(1, NewFogSize);
	NewTexSize = FMath::Clamp(NewTexSize, 16, 2048);
	if (NewFogSize == FogSize && NewTexSize == FogTexSize)
	{
		return;
	}
	FogSize = NewFogSize;
	if (!FogMaskTexture)
	{
		// Before BeginPlay: InitFogMaskTexture builds it with these values.
		FogTexSize = NewTexSize;
		FogMinBounds = FVector2D(-FogSize * 50, -FogSize * 50);
		FogMaxBounds = FVector2D(FogSize * 50, FogSize * 50);
		return;
	}
	// The render thread may still read FogPixels from an earlier upload - it is reallocated below.
	FlushRenderingCommands();
	if (NewTexSize != FogTexSize)
	{
		FogMaskTexture->RemoveFromRoot();
		FogMaskTexture = nullptr;
		FogTexSize = NewTexSize;
	}
	InitFogMaskTexture();
	if (FogMID)
	{
		FogMID->SetTextureParameterValue(TEXT("FogMaskTex"), FogMaskTexture);
		FogMID->SetVectorParameterValue(TEXT("FogBounds"), FVector4(FogMinBounds.X, FogMinBounds.Y, FogMaxBounds.X, FogMaxBounds.Y));
	}
	UE_LOG(LogTemp, Log, TEXT("[Fog] %s resized: +-%d uu, mask %d px."), *GetName(), FogSize * 50, FogTexSize);
}

void AFogActor::SetFogBounds(const FVector2D& Min, const FVector2D& Max)
{
	FogMinBounds = Min;
	FogMaxBounds = Max;
}

AFogActor* AFogActor::FindMaskingFogFor(const UWorld* World, int32 OwnerTeamId, TWeakObjectPtr<AFogActor>& Cache)
{
	if (!World || World->GetNetMode() == NM_DedicatedServer)
	{
		return nullptr;
	}
	const ACustomControllerBase* LocalPC = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (PC && PC->IsLocalController())
		{
			LocalPC = Cast<ACustomControllerBase>(PC);
			break;
		}
	}
	// No local view (or team not known yet) - judge nothing, show it. A spectator (team 0) sees everything,
	// the own alliance too.
	if (!LocalPC || LocalPC->SelectableTeamId <= 0 || LocalPC->SelectableTeamId == OwnerTeamId)
	{
		return nullptr;
	}
	if (OwnerTeamId >= 0 && OwnerTeamId < 64 && (LocalPC->AlliedTeamsMask & (1LL << OwnerTeamId)) != 0)
	{
		return nullptr;
	}

	AFogActor* Fog = Cache.Get();
	if (!Fog || (Fog->TeamId != LocalPC->SelectableTeamId && Fog->TeamId != -1))
	{
		Fog = nullptr;
		AFogActor* AnyFog = nullptr;
		for (TActorIterator<AFogActor> It(const_cast<UWorld*>(World)); It; ++It)
		{
			AnyFog = *It;
			if (AnyFog->TeamId == LocalPC->SelectableTeamId)
			{
				Fog = AnyFog;
				break;
			}
		}
		if (!Fog) Fog = AnyFog;   // single-fog levels do not tag a team
		Cache = Fog;
	}
	return Fog;   // null = level without fog of war: everything shows
}

bool AFogActor::IsWorldPositionRevealed(const FVector& WorldPosition) const
{
	// The mapping below must stay identical to the one in UpdateFogMaskWithCircles_Local, otherwise
	// this reads a different pixel than the one the units wrote.
	if (const ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(GetWorld()->GetFirstPlayerController()))
	{
		if (CustomPC->bFogOfWarCheatDisabled)
		{
			return true;   // cheat "FoW Toggle": no fog, everything revealed
		}
	}
	if (FogTexSize <= 0 || FogPixels.Num() < FogTexSize * FogTexSize)
	{
		return true;   // no mask on this machine - see the header: unknown never hides
	}

	const float WorldExtentX = FogMaxBounds.X - FogMinBounds.X;
	const float WorldExtentY = FogMaxBounds.Y - FogMinBounds.Y;
	if (FMath::IsNearlyZero(WorldExtentX) || FMath::IsNearlyZero(WorldExtentY))
	{
		return true;
	}

	const float U = (WorldPosition.X - FogMinBounds.X) / WorldExtentX;
	const float V = (WorldPosition.Y - FogMinBounds.Y) / WorldExtentY;
	if (U < 0.f || U > 1.f || V < 0.f || V > 1.f)
	{
		return true;   // outside the fogged rectangle
	}

	const int32 X = FMath::Clamp(FMath::RoundToInt(U * FogTexSize), 0, FogTexSize - 1);
	const int32 Y = FMath::Clamp(FMath::RoundToInt(V * FogTexSize), 0, FogTexSize - 1);

	return FogPixels[Y * FogTexSize + X].R > 0;
}

void AFogActor::UpdateFogMaskWithCircles_Local(
    const TArray<FVector_NetQuantize>& Positions,
    const TArray<float>&              WorldRadii,
    const TArray<uint8>&              UnitTeamIds)
{
    if (!FogMaskTexture)
    {
        return;
    }

    // 1) Clear mask to black
    for (FColor& Pixel : FogPixels)
    {
        Pixel = FColor::Black;
    }

    // 2) Precompute for pixel conversion
    const float WorldExtentX = FogMaxBounds.X - FogMinBounds.X;
    const float WorldExtentY = FogMaxBounds.Y - FogMinBounds.Y;

    // 3) Loop over the parallel arrays
    ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(GetWorld()->GetFirstPlayerController());
    int64 LocalAllianceMask = CustomPC ? CustomPC->AlliedTeamsMask : (1LL << TeamId);

    const int32 Count = FMath::Min3(Positions.Num(), WorldRadii.Num(), UnitTeamIds.Num());
    for (int32 i = 0; i < Count; ++i)
    {
        // 3a) Team filter
        if (UnitTeamIds[i] != TeamId)
        {
            if (!(LocalAllianceMask & (1LL << UnitTeamIds[i])))
            {
                continue;
            }
        }

        // 3b) Compute pixel‐space center
        const FVector WorldPos = Positions[i];
        const float U = (WorldPos.X - FogMinBounds.X) / WorldExtentX;
        const float V = (WorldPos.Y - FogMinBounds.Y) / WorldExtentY;
        const int32 CenterX = FMath::Clamp(FMath::RoundToInt(U * FogTexSize), 0, FogTexSize - 1);
        const int32 CenterY = FMath::Clamp(FMath::RoundToInt(V * FogTexSize), 0, FogTexSize - 1);

        // 3c) Compute soft circle radii in pixels
        const float Normalized = WorldRadii[i] / WorldExtentX;  
        int32 HardRadius = FMath::RoundToInt(Normalized * FogTexSize);
        HardRadius = FMath::Clamp(HardRadius, 0, FogTexSize - 1);
        const int32 FalloffPixels = FMath::Max(1, HardRadius / 10);

        const float HardRadiusSq  = float(HardRadius * HardRadius);
        const float OuterRadiusSq = float((HardRadius + FalloffPixels) * (HardRadius + FalloffPixels));

        // 3d) Draw the circle into FogPixels
        for (int32 dY = - (HardRadius + FalloffPixels); dY <= (HardRadius + FalloffPixels); ++dY)
        {
            const int32 Y = CenterY + dY;
            if (Y < 0 || Y >= FogTexSize) continue;

            FColor* Row = FogPixels.GetData() + Y * FogTexSize;
            for (int32 dX = - (HardRadius + FalloffPixels); dX <= (HardRadius + FalloffPixels); ++dX)
            {
                const int32 X = CenterX + dX;
                if (X < 0 || X >= FogTexSize) continue;

                const float DistSq = float(dX*dX + dY*dY);
                if (DistSq > OuterRadiusSq)
                {
                    continue;
                }

                float Intensity;
                if (DistSq <= HardRadiusSq)
                {
                    Intensity = 1.0f;
                }
                else
                {
                    const float Dist   = FMath::Sqrt(DistSq);
                    const float Delta  = (Dist - float(HardRadius)) / float(FalloffPixels); // 0..1
                    Intensity          = FMath::Clamp(1.0f - Delta, 0.0f, 1.0f);
                }

                const uint8 Gray = uint8(FMath::RoundToInt(Intensity * 255.0f));
                FColor& Pixel    = Row[X];
                if (Gray > Pixel.R)  // since R=G=B
                {
                    Pixel = FColor(Gray, Gray, Gray, 255);
                }
            }
        }
    }

    // 4) Upload updated pixels to the GPU texture
    FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, FogTexSize, FogTexSize);
    FogMaskTexture->UpdateTextureRegions(
        0, 1, Region,
        FogTexSize * sizeof(FColor),
        sizeof(FColor),
        reinterpret_cast<uint8*>(FogPixels.GetData())
    );
}

void AFogActor::Multicast_UpdateFogMaskWithCircles_Implementation(
    const TArray<FVector_NetQuantize>& Positions,
    const TArray<float>&              WorldRadii,
    const TArray<uint8>&              UnitTeamIds)
{
    if (!FogMaskTexture)
    {
        return;
    }

    // 1) Clear mask to black
    for (FColor& Pixel : FogPixels)
    {
        Pixel = FColor::Black;
    }

    // 2) Precompute for pixel conversion
    const float WorldExtentX = FogMaxBounds.X - FogMinBounds.X;
    const float WorldExtentY = FogMaxBounds.Y - FogMinBounds.Y;

    // 3) Loop over the parallel arrays
    ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(GetWorld()->GetFirstPlayerController());
    int64 LocalAllianceMask = CustomPC ? CustomPC->AlliedTeamsMask : (1LL << TeamId);

    const int32 Count = FMath::Min3(Positions.Num(), WorldRadii.Num(), UnitTeamIds.Num());
    for (int32 i = 0; i < Count; ++i)
    {
        // 3a) Team filter
        if (UnitTeamIds[i] != TeamId)
        {
            if (!(LocalAllianceMask & (1LL << UnitTeamIds[i])))
            {
                continue;
            }
        }

        // 3b) Compute pixel‐space center
        const FVector WorldPos = Positions[i];
        const float U = (WorldPos.X - FogMinBounds.X) / WorldExtentX;
        const float V = (WorldPos.Y - FogMinBounds.Y) / WorldExtentY;
        const int32 CenterX = FMath::Clamp(FMath::RoundToInt(U * FogTexSize), 0, FogTexSize - 1);
        const int32 CenterY = FMath::Clamp(FMath::RoundToInt(V * FogTexSize), 0, FogTexSize - 1);

        // 3c) Compute soft circle radii in pixels
        const float Normalized = WorldRadii[i] / WorldExtentX;  
        int32 HardRadius = FMath::RoundToInt(Normalized * FogTexSize);
        HardRadius = FMath::Clamp(HardRadius, 0, FogTexSize - 1);
        const int32 FalloffPixels = FMath::Max(1, HardRadius / 10);

        const float HardRadiusSq  = float(HardRadius * HardRadius);
        const float OuterRadiusSq = float((HardRadius + FalloffPixels) * (HardRadius + FalloffPixels));

        // 3d) Draw the circle into FogPixels
        for (int32 dY = - (HardRadius + FalloffPixels); dY <= (HardRadius + FalloffPixels); ++dY)
        {
            const int32 Y = CenterY + dY;
            if (Y < 0 || Y >= FogTexSize) continue;

            FColor* Row = FogPixels.GetData() + Y * FogTexSize;
            for (int32 dX = - (HardRadius + FalloffPixels); dX <= (HardRadius + FalloffPixels); ++dX)
            {
                const int32 X = CenterX + dX;
                if (X < 0 || X >= FogTexSize) continue;

                const float DistSq = float(dX*dX + dY*dY);
                if (DistSq > OuterRadiusSq)
                {
                    continue;
                }

                float Intensity;
                if (DistSq <= HardRadiusSq)
                {
                    Intensity = 1.0f;
                }
                else
                {
                    const float Dist   = FMath::Sqrt(DistSq);
                    const float Delta  = (Dist - float(HardRadius)) / float(FalloffPixels); // 0..1
                    Intensity          = FMath::Clamp(1.0f - Delta, 0.0f, 1.0f);
                }

                const uint8 Gray = uint8(FMath::RoundToInt(Intensity * 255.0f));
                FColor& Pixel    = Row[X];
                if (Gray > Pixel.R)  // since R=G=B
                {
                    Pixel = FColor(Gray, Gray, Gray, 255);
                }
            }
        }
    }

    // 4) Upload updated pixels to the GPU texture
    FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, FogTexSize, FogTexSize);
    FogMaskTexture->UpdateTextureRegions(
        0, 1, Region,
        FogTexSize * sizeof(FColor),
        sizeof(FColor),
        reinterpret_cast<uint8*>(FogPixels.GetData())
    );
}