// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/MinimapWidget.h" // Change this path to match your file structure
#include "Core/RTSLog.h"
#include "Components/Image.h"
#include "Kismet/GameplayStatics.h"
#include "Actors/MinimapActor.h" // Change this path to match your file structure
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Controller/PlayerController/CustomControllerBase.h" // Change this path to match your file structure
#include "Engine/Texture2D.h"
#include "Rendering/DrawElements.h"
#include "Sound/SoundBase.h"

void UMinimapWidget::InitializeForTeam(int32 TeamId)
{
    PendingTeamId = TeamId;
    
    // --- 1. Find the correct MinimapActor for this player ---
    if (!GetWorld()) return;

    // A new team (e.g. switched at runtime) must not keep the previous team's actor.
    if (MinimapActorRef && MinimapActorRef->TeamId != TeamId)
    {
        MinimapActorRef = nullptr;
    }

    // Use the TeamId passed into this function
    const int32 PlayerTeamId = TeamId;

    TArray<AActor*> FoundActors;
    UGameplayStatics::GetAllActorsOfClass(GetWorld(), AMinimapActor::StaticClass(), FoundActors);

    for (AActor* Actor : FoundActors)
    {
        AMinimapActor* MinimapActor = Cast<AMinimapActor>(Actor);
        if (MinimapActor)
        {
			if (MinimapActor->TeamId == PlayerTeamId)
			{
				MinimapActorRef = MinimapActor;
				break; // Found our actor, no need to search further
			}
        }
    }
    if (MinimapActorRef && MinimapImage)
    {
        // 1. Create a dynamic instance of the material assigned to the image.
        UTexture2D* TopoTexture = MinimapActorRef->GetTopographyTexture();
        UTexture2D* DataTexture = MinimapActorRef->GetDynamicDataTexture();
        UMaterialInstanceDynamic* MID = MinimapImage->GetDynamicMaterial();

        if (MID && TopoTexture && DataTexture)
        {
            // 2. Set the texture parameter named "MinimapTexture" to our runtime texture.
            MID->SetTextureParameterValue(TEXT("TopographyTexture"), TopoTexture);
            MID->SetTextureParameterValue(TEXT("MinimapTexture"), DataTexture);
            
            // Pass Brightness and Contrast to the Material for potential runtime adjustments
            MID->SetScalarParameterValue(TEXT("MinimapBrightness"), MinimapActorRef->MinimapBrightness);
            MID->SetScalarParameterValue(TEXT("MinimapContrast"), MinimapActorRef->MinimapContrast);

            if (GetWorld())
            {
                GetWorld()->GetTimerManager().ClearTimer(RetryTimerHandle);
            }
        }
        else
        {
             if (GetWorld() && !RetryTimerHandle.IsValid())
             {
                 GetWorld()->GetTimerManager().SetTimer(RetryTimerHandle, this, &UMinimapWidget::RetryInitialize, 0.5f, true);
             }
        }
    }
    else
    {
        if (GetWorld() && !RetryTimerHandle.IsValid())
        {
            GetWorld()->GetTimerManager().SetTimer(RetryTimerHandle, this, &UMinimapWidget::RetryInitialize, 0.5f, true);
        }
    }
}

void UMinimapWidget::RetryInitialize()
{
    InitializeForTeam(PendingTeamId);
}

/*
void UMinimapWidget::InitializeForTeam(int32 TeamId)
{
    // --- 1. Find the correct MinimapActor for this player ---
    if (!GetWorld()) return;

    // Use the TeamId passed into this function
    const int32 PlayerTeamId = TeamId;

    TArray<AActor*> FoundActors;
    UGameplayStatics::GetAllActorsOfClass(GetWorld(), AMinimapActor::StaticClass(), FoundActors);

    for (AActor* Actor : FoundActors)
    {
        AMinimapActor* MinimapActor = Cast<AMinimapActor>(Actor);
        if (MinimapActor && MinimapActor->TeamId == PlayerTeamId)
        {
            MinimapActorRef = MinimapActor;
            break; // Found our actor, no need to search further
        }
    }

    // --- 2. Bind the texture to our Image widget ---
    if (MinimapActorRef && MinimapImage)
    {
        MinimapImage->SetBrushFromTexture(MinimapActorRef->MinimapTexture);
    }
    else
    {
        UE_LOG(LogRTSUI, Error, TEXT("MinimapWidget failed to find MinimapActor for Team ID %d or MinimapImage is not bound!"), PlayerTeamId);
    }
}
*/
FReply UMinimapWidget::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    const FKey Button = InMouseEvent.GetEffectingButton();

    // Mouse position on the map image itself (it may sit inside a frame), computed once.
    FVector2D LocalMousePosition;
    FVector2D WidgetSize;
    GetMapLocalPosition(InGeometry, InMouseEvent.GetScreenSpacePosition(), LocalMousePosition, WidgetSize);

    // Helper to compute world XY from minimap click with rotation correction
    auto ComputeWorldXY = [&](FVector2D& OutWorldXY)
    {
        if (!MinimapActorRef) return false;
        if (WidgetSize.X <= 0 || WidgetSize.Y <= 0) return false;

        // Rotation compensation identical to MoveCameraToMinimapLocation
        const FVector2D Center(WidgetSize.X * 0.5f, WidgetSize.Y * 0.5f);
        const float dx = LocalMousePosition.X - Center.X;
        const float dy = LocalMousePosition.Y - Center.Y;
        const float AngleRad = FMath::DegreesToRadians(-CurrentMapAngle);
        const float CosAngle = FMath::Cos(AngleRad);
        const float SinAngle = FMath::Sin(AngleRad);
        const float RotatedX_relative = dx * CosAngle - dy * SinAngle;
        const float RotatedY_relative = dx * SinAngle + dy * CosAngle;
        const FVector2D CorrectedLocalPosition(RotatedX_relative + Center.X, RotatedY_relative + Center.Y);

        const float U = FMath::Clamp(CorrectedLocalPosition.X / WidgetSize.X, 0.f, 1.f);
        const float V = FMath::Clamp(CorrectedLocalPosition.Y / WidgetSize.Y, 0.f, 1.f);
        const FVector2D& Min = MinimapActorRef->MinimapMinBounds;
        const FVector2D& Max = MinimapActorRef->MinimapMaxBounds;
        const float WorldExtentX = Max.X - Min.X;
        const float WorldExtentY = Max.Y - Min.Y;
        OutWorldXY.X = Min.X + (U * WorldExtentX);
        OutWorldXY.Y = Min.Y + (V * WorldExtentY);
        return true;
    };

    auto LineTraceGround = [&](const FVector2D& WorldXY, FVector& OutGround)
    {
        UWorld* World = GetWorld();
        if (!World) return false;
        APawn* PlayerPawn = GetOwningPlayerPawn();
        const FVector TraceStart(WorldXY.X, WorldXY.Y, 10000.0f);
        const FVector TraceEnd(WorldXY.X, WorldXY.Y, -10000.0f);
        FHitResult Hit;
        FCollisionQueryParams Params(SCENE_QUERY_STAT(MinimapTrace), false);
        if (PlayerPawn) Params.AddIgnoredActor(PlayerPawn);
        if (World->LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, ECC_Visibility, Params) && Hit.bBlockingHit)
        {
            OutGround = Hit.ImpactPoint;
            return true;
        }
        OutGround = FVector(WorldXY.X, WorldXY.Y, 0.f);
        return false;
    };

    // Handle Right Mouse Button: issue move commands for selected units via controller
    if (Button == EKeys::RightMouseButton)
    {
        FVector2D WorldXY;
        if (!ComputeWorldXY(WorldXY))
        {
            return FReply::Unhandled();
        }
        FVector Ground;
        LineTraceGround(WorldXY, Ground);

        // Call controller function
        APlayerController* PC = GetOwningPlayer();
        ACustomControllerBase* Ctrl = PC ? Cast<ACustomControllerBase>(PC) : nullptr;
        if (!Ctrl)
        {
            APawn* Pawn = GetOwningPlayerPawn();
            Ctrl = Pawn ? Cast<ACustomControllerBase>(Pawn->GetController()) : nullptr;
        }
        if (Ctrl)
        {
            Ctrl->RightClickPressedMassMinimap(Ground);
            return FReply::Handled();
        }
        return FReply::Unhandled();
    }

    // Handle Left Mouse Button
    if (Button == EKeys::LeftMouseButton)
    {
        // If AttackToggled and units are selected, do attack-move to minimap position
        APlayerController* PC = GetOwningPlayer();
        ACustomControllerBase* Ctrl = PC ? Cast<ACustomControllerBase>(PC) : nullptr;
        if (!Ctrl)
        {
            APawn* Pawn = GetOwningPlayerPawn();
            Ctrl = Pawn ? Cast<ACustomControllerBase>(Pawn->GetController()) : nullptr;
        }

        if (Ctrl && Ctrl->AttackToggled && Ctrl->SelectedUnits.Num() > 0)
        {
            FVector2D WorldXY;
            if (!ComputeWorldXY(WorldXY))
            {
                return FReply::Unhandled();
            }
            FVector Ground;
            LineTraceGround(WorldXY, Ground);
            Ctrl->LeftClickPressedMassMinimapAttack(Ground);
            return FReply::Handled();
        }

        // Default behavior: move camera to minimap location
        MoveCameraToMinimapLocation(LocalMousePosition, WidgetSize);
        return FReply::Handled();
    }

    // Other buttons: unhandled
    return FReply::Unhandled();
}

void UMinimapWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);
    // 1. Get the camera pawn.
    ACameraBase* CameraPawn = Cast<ACameraBase>(GetOwningPlayerPawn());
    if (CameraPawn && MinimapImage)
    {
        // 2. Query the camera yaw in WORLD COORDINATES.
        //
        // Here was `CameraPawn->SpringArmRotator.Yaw`, and that is the yaw RELATIVE to the pawn.
        // The pawn itself is never rotated (CameraBase rotates only the SpringArm), so it
        // keeps the rotation of its PlayerStart for the whole match. If this
        // PlayerStart is not at yaw 0 - which is the normal case for the second faction, because it
        // looks into the field from the opposite side - the minimap lacks exactly this fixed amount.
        // That explains all three reported symptoms at once, since CurrentMapAngle drives them
        // all: rotated image, camera marker standing the wrong way round and the click offset
        // (see ComputeWorldXY and MoveCameraToMinimapLocation).
        // The world rotation of the SpringArm contains both, pawn and relative rotation. With a
        // PlayerStart at yaw 0 the same value comes out as before - so for the faction where
        // it was already correct, nothing changes.
        const float CameraYaw = CameraPawn->SpringArm
            ? CameraPawn->SpringArm->GetComponentRotation().Yaw
            : CameraPawn->GetActorRotation().Yaw + CameraPawn->SpringArmRotator.Yaw;

        // 3. Calculate the final angle for the image.
        // We start with our base rotation of -90 degrees.
        // When the camera rotates, the minimap has to rotate "opposite"
        // so the alignment is right again. Therefore we subtract the camera yaw.
        CurrentMapAngle = -90.0f - CameraYaw;

        // 4. Apply the rotation angle to the image.
        MinimapImage->SetRenderTransformAngle(CurrentMapAngle);
    }

    // Attack alarm: sound once per new alarm, and redraw every frame while one is running.
    if (const ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetOwningPlayer()))
    {
        const TArray<FMinimapAttackAlert>& Alerts = PC->GetMinimapAttackAlerts();
        const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
        bool bAnyRunning = false;
        for (const FMinimapAttackAlert& Alert : Alerts)
        {
            bAnyRunning |= Now - Alert.StartTime <= PC->UnderAttackAlertDuration;
            if (Alert.Id <= LastAlertIdHandled)
            {
                continue;
            }
            LastAlertIdHandled = Alert.Id;
            if (UnderAttackSound && !(bSilentWhenOnScreen && Alert.bOnScreen) && Now - LastAlertSoundTime >= UnderAttackSoundCooldown)
            {
                LastAlertSoundTime = Now;
                UGameplayStatics::PlaySound2D(this, UnderAttackSound, UnderAttackSoundVolume * PC->GetSoundMultiplier());
            }
        }
        if (bAnyRunning)
        {
            Invalidate(EInvalidateWidgetReason::Paint);
        }
    }
}

int32 UMinimapWidget::NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
    FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
    const int32 MaxLayer = Super::NativePaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

    const ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetOwningPlayer());
    const UWorld* World = GetWorld();
    if (!PC || !World || !MinimapImage || !MinimapActorRef || PC->GetMinimapAttackAlerts().Num() == 0)
    {
        return MaxLayer;
    }

    // Draw in the space of the image: its paint geometry already carries the rotation (SetRenderTransformAngle),
    // so the brackets sit where the unit is visible on the rotated map.
    const FGeometry& MapGeometry = MinimapImage->GetPaintSpaceGeometry();
    const FVector2D Size = MapGeometry.GetLocalSize();
    const FVector2D& Min = MinimapActorRef->MinimapMinBounds;
    const FVector2D& Max = MinimapActorRef->MinimapMaxBounds;
    if (Size.X <= 0.f || Size.Y <= 0.f || Max.X <= Min.X || Max.Y <= Min.Y)
    {
        return MaxLayer;
    }

    const double Now = World->GetTimeSeconds();
    const int32 AlertLayer = MaxLayer + 1;
    for (const FMinimapAttackAlert& Alert : PC->GetMinimapAttackAlerts())
    {
        const double Age = Now - Alert.StartTime;
        if (Age < 0.0 || Age > PC->UnderAttackAlertDuration)
        {
            continue;
        }
        const FVector2D Center((Alert.Location.X - Min.X) / (Max.X - Min.X) * Size.X, (Alert.Location.Y - Min.Y) / (Max.Y - Min.Y) * Size.Y);

        // Two square brackets [ ] that contract towards the point - again and again while the alarm runs.
        // The offsets are rotated against the map rotation: so the brackets are always left and right
        // on screen, however the camera looks.
        const float Pulse = FMath::Fmod((float)Age, AttackAlertPulseTime) / AttackAlertPulseTime;
        const float Ease = 1.f - FMath::Square(1.f - Pulse);
        const float Half = FMath::Lerp(AttackAlertStartSize, AttackAlertEndSize, Ease) * FMath::Min(Size.X, Size.Y);
        const float Arm = FMath::Max(Half * 0.45f, 2.f);
        FLinearColor Color = AttackAlertColor;
        Color.A *= FMath::Lerp(0.55f, 1.f, Ease);

        const FQuat2D Unrotate(FMath::DegreesToRadians(-CurrentMapAngle));
        for (const float Side : { -1.f, 1.f })
        {
            const float X = Side * Half;
            TArray<FVector2D> Points;
            for (const FVector2D& Offset : { FVector2D(X - Side * Arm, -Half), FVector2D(X, -Half), FVector2D(X, Half), FVector2D(X - Side * Arm, Half) })
            {
                Points.Add(Center + Unrotate.TransformPoint(Offset));
            }
            FSlateDrawElement::MakeLines(OutDrawElements, AlertLayer, MapGeometry.ToPaintGeometry(), Points,
                ESlateDrawEffect::None, Color, true, AttackAlertThickness);
        }
    }
    return AlertLayer;
}

void UMinimapWidget::GetMapLocalPosition(const FGeometry& InGeometry, const FVector2D& ScreenPosition, FVector2D& OutLocal, FVector2D& OutSize) const
{
    OutLocal = InGeometry.AbsoluteToLocal(ScreenPosition);
    OutSize = InGeometry.GetLocalSize();
    if (!MinimapImage)
    {
        return;
    }
    // The image is rotated around its centre (render transform), so its centre stays put whatever its
    // geometry includes. From there with the layout scale only: the position before the rotation, which
    // the callers undo themselves (CurrentMapAngle).
    const FGeometry& ImageGeometry = MinimapImage->GetCachedGeometry();
    const FVector2D ImageSize = ImageGeometry.GetLocalSize();
    const float Scale = ImageGeometry.GetAccumulatedLayoutTransform().GetScale();
    if (ImageSize.X <= 0.f || ImageSize.Y <= 0.f || Scale <= KINDA_SMALL_NUMBER)
    {
        return;
    }
    const FVector2D CentreAbsolute = ImageGeometry.LocalToAbsolute(ImageSize * 0.5f);
    OutLocal = (ScreenPosition - CentreAbsolute) / Scale + ImageSize * 0.5f;
    OutSize = ImageSize;
}

FCursorReply UMinimapWidget::NativeOnCursorQuery(const FGeometry& InGeometry, const FPointerEvent& InCursorEvent)
{
    // The UMG default would be the system arrow; the game's cursor (a software cursor widget registered for
    // this cursor type, see AControllerBase::ApplyCustomMouseCursor) belongs to the controller.
    if (const APlayerController* PC = GetOwningPlayer())
    {
        return FCursorReply::Cursor(PC->CurrentMouseCursor);
    }
    return Super::NativeOnCursorQuery(InGeometry, InCursorEvent);
}

void UMinimapWidget::MoveCameraToMinimapLocation(const FVector2D& LocalMousePosition, const FVector2D& MapSize)
{
    if (!MinimapActorRef) return;
    APawn* PlayerPawn = GetOwningPlayerPawn();
    if (!PlayerPawn) return;

    ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(PlayerPawn->GetController());

    if (!CameraPC) return;
    
    const FVector2D WidgetSize = MapSize;
    if (WidgetSize.X <= 0 || WidgetSize.Y <= 0) return;

    // --- DYNAMIC ROTATION LOGIC ---

    // 1. Calculate the center of the widget.
    const FVector2D Center(WidgetSize.X * 0.5f, WidgetSize.Y * 0.5f);

    // 2. Calculate the click position relative to the center.
    const float dx = LocalMousePosition.X - Center.X;
    const float dy = LocalMousePosition.Y - Center.Y;

    // 3. Calculate the "counter rotation" to correct the click.
    // We take the negative angle we calculated in the tick.
    const float AngleRad = FMath::DegreesToRadians(-CurrentMapAngle);
    const float CosAngle = FMath::Cos(AngleRad);
    const float SinAngle = FMath::Sin(AngleRad);

    // 4. Apply the full 2D rotation formula to find the corrected position.
    const float RotatedX_relative = dx * CosAngle - dy * SinAngle;
    const float RotatedY_relative = dx * SinAngle + dy * CosAngle;

    // 5. Convert the rotated coordinates back into local widget space.
    const FVector2D CorrectedLocalPosition(RotatedX_relative + Center.X, RotatedY_relative + Center.Y);
    
    // --- END OF THE DYNAMIC LOGIC ---

    // 6. Calculate the final UVs (this part stays the same).
    const float U = FMath::Clamp(CorrectedLocalPosition.X / WidgetSize.X, 0.f, 1.f);
    const float V = FMath::Clamp(CorrectedLocalPosition.Y / WidgetSize.Y, 0.f, 1.f);

    // The rest of the function stays unchanged.
    const FVector2D& Min = MinimapActorRef->MinimapMinBounds;
    const FVector2D& Max = MinimapActorRef->MinimapMaxBounds;
    const float WorldExtentX = Max.X - Min.X;
    const float WorldExtentY = Max.Y - Min.Y;

    const float TargetWorldX = Min.X + (U * WorldExtentX);
    const float TargetWorldY = Min.Y + (V * WorldExtentY);

    const FVector CurrentLocation = PlayerPawn->GetActorLocation();

    
    // --- MODIFIED: LineTrace to find Ground Z-Coordinate only if not flying ---
    
    float TargetWorldZ = CurrentLocation.Z; // Default to the pawn's current Z-height.
    
    // Attempt to get the character's movement component.
    ACharacter* PlayerCharacter = Cast<ACharacter>(PlayerPawn);
    UCharacterMovementComponent* MovementComponent = PlayerCharacter ? PlayerCharacter->GetCharacterMovement() : nullptr;

    // Only perform the ground trace if we have a valid movement component AND the character is not flying.
    if (MovementComponent && MovementComponent->MovementMode != EMovementMode::MOVE_Flying)
    {
        UWorld* World = GetWorld();
        if (World)
        {
            const FVector TraceStart(TargetWorldX, TargetWorldY, 10000.0f);
            const FVector TraceEnd(TargetWorldX, TargetWorldY, -10000.0f);

            FHitResult HitResult;
            FCollisionQueryParams QueryParams;
            QueryParams.AddIgnoredActor(PlayerPawn);

            if (World->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, QueryParams))
            {
                // If we hit the ground, use that Z-coordinate.
                TargetWorldZ = HitResult.ImpactPoint.Z + PlayerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
            }
        }
    }
    // If the character is flying, TargetWorldZ remains at the current actor Z, so they don't snap to the ground.
    
    // --- END of LineTrace Logic ---

    // Construct the new location.
    const FVector NewLocation(TargetWorldX, TargetWorldY, TargetWorldZ);
    
    PlayerPawn->SetActorLocation(NewLocation);
    CameraPC->Server_SetCameraLocation(NewLocation);
}