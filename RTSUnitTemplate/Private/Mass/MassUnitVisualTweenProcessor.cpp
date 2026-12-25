// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/MassUnitVisualTweenProcessor.h"
#include "Core/RTSLog.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassActorBindingComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/DecalComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "NiagaraComponent.h"
#include "MassActorSubsystem.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/WorkArea.h"
#include "MassNavigationFragments.h"
#include <type_traits>
#include "ProfilingDebugging/CsvProfiler.h"
#include "HAL/IConsoleManager.h"

// Preview aid: run every cast oscillation as if its unit were working (casting / extracting).
static TAutoConsoleVariable<int32> CVarCastOscForceWorking(
    TEXT("RTS.CastOscForceWorking"), 0,
    TEXT("1 = cast oscillations (e.g. the 'Dynamic' rings) always move as if the unit were working. Preview only."),
    ECVF_Cheat);

// Diagnosis of the ball turrets (UMassActorBindingComponent::VertexTurrets3D): one [Turret3DDiag] line per unit
// every 0.5 s with target, filter mask and angles.
static TAutoConsoleVariable<int32> CVarTurret3DDiag(
    TEXT("RTS.Turret3DDiag"), 0,
    TEXT("1 = log [Turret3DDiag] lines for units with VertexTurrets3D and [VertexAimDiag] lines for units with VertexAim (every 0.5 s per unit)."),
    ECVF_Default);

UMassUnitVisualTweenProcessor::UMassUnitVisualTweenProcessor() {
    ExecutionFlags = (int32)EProcessorExecutionFlags::All;
    ProcessingPhase = EMassProcessingPhase::PrePhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
    bLogDebug = false;
}

void UMassUnitVisualTweenProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) {
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassUnitVisualFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVisualTweenFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVisualEffectFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.RegisterWithProcessor(*this);
}

namespace
{
	// Writes one custom data float into every pooled ISM instance of the entity (was a lambda in Execute).
	void WriteVisualInstanceCustomData(FMassUnitVisualFragment& Visual, int32 Index, float Value)
	{
		for (const FMassUnitVisualInstance& DataInstance : Visual.VisualInstances) {
			UInstancedStaticMeshComponent* ISM = DataInstance.TargetISM.Get();
			if (ISM && DataInstance.InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > Index
				&& ISM->IsValidInstance(DataInstance.InstanceIndex)) {
				ISM->SetCustomDataValue(DataInstance.InstanceIndex, Index, Value, true);
			}
		}
	}
}

void UMassUnitVisualTweenProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) {

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UMassUnitVisualTweenProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassUnitVisualTweenProcessor);

    const float DeltaTime = Context.GetDeltaTimeSeconds();

    static double LastLogTime = 0.0;
    static int32 LoggedThisFrame = 0;
    double CurrentTime = FPlatformTime::Seconds();
    bool bShouldLog = bLogDebug && (CurrentTime - LastLogTime) > 0.5;
    if (bShouldLog) {
        LastLogTime = CurrentTime;
        LoggedThisFrame = 0;
    }

    EntityQuery.ForEachEntityChunk(Context, ([this, &EntityManager, DeltaTime, bShouldLog](FMassExecutionContext& Context) {
        TConstArrayView<FTransformFragment> TransformList = Context.GetFragmentView<FTransformFragment>();
        TConstArrayView<FMassActorFragment> ActorList = Context.GetFragmentView<FMassActorFragment>();
        TArrayView<FMassUnitVisualFragment> VisualList = Context.GetMutableFragmentView<FMassUnitVisualFragment>();
        TArrayView<FMassVisualTweenFragment> TweenList = Context.GetMutableFragmentView<FMassVisualTweenFragment>();
        TArrayView<FMassVisualEffectFragment> EffectList = Context.GetMutableFragmentView<FMassVisualEffectFragment>();
        TArrayView<FMassAgentCharacteristicsFragment> CharList = Context.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
        TConstArrayView<FMassAITargetFragment> TargetList = Context.GetFragmentView<FMassAITargetFragment>();
        bool bHasTargetFrag = (TargetList.Num() > 0);

        for (int i = 0; i < Context.GetNumEntities(); ++i) {
            FMassUnitVisualFragment& Visual = VisualList[i];
            FMassVisualTweenFragment& Tween = TweenList[i];
            FMassVisualEffectFragment& Effect = EffectList[i];
            const FTransform& EntityTransform = TransformList[i].GetTransform();

            // 1. Process Tweens
            auto UpdateTween = [DeltaTime](FMassVisualTweenState& State) {
                if (State.bActive) {
                    State.Elapsed += DeltaTime;
                    if (State.Elapsed >= State.Duration) {
                        State.Elapsed = FMath::Max(State.Duration, 0.0001f);
                        State.bActive = false;
                    }
                }
            };

            auto GetTweenAlpha = [](const FMassVisualTweenState& State) -> float {
                float Alpha = FMath::Clamp(State.Elapsed / State.Duration, 0.f, 1.f);
                if (!FMath::IsNearlyEqual(State.EaseExp, 1.f)) {
                    Alpha = FMath::Pow(Alpha, State.EaseExp);
                }
                return Alpha;
            };

            UpdateTween(Tween.RotationTween);
            UpdateTween(Tween.LocationTween);
            UpdateTween(Tween.ScaleTween);

            float RotAlpha = GetTweenAlpha(Tween.RotationTween);
            float LocAlpha = GetTweenAlpha(Tween.LocationTween);
            float ScaleAlpha = GetTweenAlpha(Tween.ScaleTween);

            FQuat CurrentRotTween = FQuat::Slerp(Tween.RotationTween.StartRotation, Tween.RotationTween.TargetRotation, RotAlpha).GetNormalized();
            FVector CurrentLocTween = FMath::Lerp(Tween.LocationTween.StartLocation, Tween.LocationTween.TargetLocation, LocAlpha);
            FVector CurrentScaleTween = FMath::Lerp(Tween.ScaleTween.StartScale, Tween.ScaleTween.TargetScale, ScaleAlpha);

            // 2. Process Effects
            // Pulsate
            FVector CurrentPulsateScale = FVector::OneVector;
            if (Effect.bPulsateEnabled) {
                Effect.PulsateElapsed += DeltaTime;
                float PulsateAlpha = 0.5f * (1.f - FMath::Cos(PI * Effect.PulsateElapsed / Effect.PulsateHalfPeriod));
                CurrentPulsateScale = FMath::Lerp(Effect.PulsateMinScale, Effect.PulsateMaxScale, PulsateAlpha);
                
                if (bShouldLog && LoggedThisFrame < 10 && Effect.PulsateTargetISM.IsValid()) {
                    LoggedThisFrame++;
                }
            }

            // Continuous Rotation (Total Rotation since start)
            FQuat TotalRotation = FQuat::Identity;
            if (Effect.bRotationEnabled) {
                Effect.RotationElapsed += DeltaTime;
                float TotalAngle = Effect.RotationDegreesPerSecond * Effect.RotationElapsed;
                TotalRotation = FQuat(Effect.RotationAxis, FMath::DegreesToRadians(TotalAngle));
                
                if (Effect.RotationDuration > 0.f && Effect.RotationElapsed >= Effect.RotationDuration) {
                    Effect.bRotationEnabled = false;
                }
                
                if (bShouldLog && LoggedThisFrame < 10 && Effect.RotationTargetISM.IsValid()) {
                    LoggedThisFrame++;
                }
            }

            // Oscillation
            FVector CurrentOscOffset = FVector::ZeroVector;
            if (Effect.bOscillationEnabled) {
                Effect.OscillationElapsed += DeltaTime;
                float Omega = 2.f * PI * Effect.OscillationCyclesPerSecond;
                float OscAlpha = 0.5f * (1.f - FMath::Cos(Omega * Effect.OscillationElapsed));
                CurrentOscOffset = FMath::Lerp(Effect.OscillationOffsetA, Effect.OscillationOffsetB, OscAlpha);
                
                if (Effect.OscillationDuration > 0.f && Effect.OscillationElapsed >= Effect.OscillationDuration) {
                    Effect.bOscillationEnabled = false;
                }

                if (bShouldLog && LoggedThisFrame < 10 && Effect.OscillationTargetISM.IsValid()) {
                    LoggedThisFrame++;
                }
            }

            // Cast oscillation: swing between Low and Top while casting, glide back to rest otherwise.
            // Casting is read from the Mass state tag (server and clients: the client tag sync keeps it)
            // with the actor's unit state as a fallback.
            auto IsWorking = [&]() {
                bool bWorking = Context.DoesArchetypeHaveTag<FMassStateCastingTag>();
                if (!bWorking) {
                    if (const AUnitBase* CastUnit = Cast<AUnitBase>(ActorList[i].Get())) {
                        bWorking = CastUnit->GetUnitState() == UnitData::Casting;
                    }
                }
                // Buildings that extract by themselves count as "working" while they extract.
                if (!bWorking) {
                    if (const ABuildingBase* Building = Cast<ABuildingBase>(ActorList[i].Get())) {
                        bWorking = Building->bIsExtracting;
                    }
                }
                return bWorking || CVarCastOscForceWorking.GetValueOnAnyThread() > 0;
            };

            // Emissive blink while working: per-instance custom data 14 on the unit's main mesh
            // (Material_Master_B multiplies its emissive with a pulse while it is 1). Written only on change.
            // Also for a timed blink (MulticastBlinkEmissive, e.g. after the nuke launched).
            // A Converter with a picked conversion blinks for as long as the conversion is set, and passes
            // its input / output resource (custom data 15 / 16: EResourceType + 1, 0 = none) so the material
            // can tint the lower / upper emissive parts in the resource colours.
            const ABuildingBase* ConverterBuilding = Cast<ABuildingBase>(ActorList[i].Get());
            if (ConverterBuilding && !ConverterBuilding->IsConverter()) { ConverterBuilding = nullptr; }
            if (ConverterBuilding) {
                const float InCode = ConverterBuilding->bHasConversion ? float(static_cast<int32>(ConverterBuilding->ConversionInput) + 1) : 0.f;
                const float OutCode = ConverterBuilding->bHasConversion ? float(static_cast<int32>(ConverterBuilding->ConversionOutput) + 1) : 0.f;
                // Instance origin height (custom data 17): ObjectPositionWS is the ISM component's origin, not the
                // instance's, so the material needs the instance height to split the mesh into lower / upper part.
                const float BaseZ = static_cast<float>(ConverterBuilding->GetActorLocation().Z + ConverterBuilding->ISMComponent->GetRelativeLocation().Z);
                if (InCode != Effect.ConverterInCode || OutCode != Effect.ConverterOutCode || !FMath::IsNearlyEqual(BaseZ, Effect.ConverterBaseZ, 1.f)) {
                    Effect.ConverterInCode = InCode;
                    Effect.ConverterOutCode = OutCode;
                    Effect.ConverterBaseZ = BaseZ;
                    for (const FMassUnitVisualInstance& ConvInstance : Visual.VisualInstances) {
                        UInstancedStaticMeshComponent* ConvISM = ConvInstance.TargetISM.Get();
                        if (ConvISM && ConvInstance.InstanceIndex != INDEX_NONE && ConvInstance.TemplateISM == ConverterBuilding->ISMComponent
                            && ConvISM->NumCustomDataFloats > 17) {
                            ConvISM->SetCustomDataValue(ConvInstance.InstanceIndex, 15, InCode, false);
                            ConvISM->SetCustomDataValue(ConvInstance.InstanceIndex, 16, OutCode, false);
                            ConvISM->SetCustomDataValue(ConvInstance.InstanceIndex, 17, BaseZ, true);
                        }
                    }
                }
            }
            // Blink after an attack (AMassUnitBase::BlinkEmissiveOnAttack): from the Mass attack state, on server
            // and clients alike (the client tag sync keeps it) - no network message of its own.
            if (const AMassUnitBase* AttackBlinkUnit = Cast<AMassUnitBase>(ActorList[i].Get());
                AttackBlinkUnit && AttackBlinkUnit->BlinkEmissiveOnAttack > 0.f && Context.DoesArchetypeHaveTag<FMassStateAttackTag>()) {
                Effect.AttackBlinkUntil = AttackBlinkUnit->GetWorld()->GetTimeSeconds() + AttackBlinkUnit->BlinkEmissiveOnAttack;
            }
            if (const AMassUnitBase* BlinkUnit = Cast<AMassUnitBase>(ActorList[i].Get());
                BlinkUnit && (BlinkUnit->bBlinkEmissiveWhileWorking || BlinkUnit->BlinkEmissiveUntil > 0.f || Effect.AttackBlinkUntil > 0.f || ConverterBuilding)) {
                const float BlinkNow = BlinkUnit->GetWorld()->GetTimeSeconds();
                const bool bTimedBlink = BlinkUnit->BlinkEmissiveUntil > BlinkNow || Effect.AttackBlinkUntil > BlinkNow;
                const bool bConverterBlink = ConverterBuilding && ConverterBuilding->bHasConversion;
                const float BlinkValue = (bTimedBlink || bConverterBlink || (BlinkUnit->bBlinkEmissiveWhileWorking && IsWorking())) ? 1.f : 0.f;
                if (BlinkValue != Effect.CastBlinkValue) {
                    Effect.CastBlinkValue = BlinkValue;
                    for (const FMassUnitVisualInstance& BlinkInstance : Visual.VisualInstances) {
                        UInstancedStaticMeshComponent* BlinkISM = BlinkInstance.TargetISM.Get();
                        if (BlinkISM && BlinkInstance.InstanceIndex != INDEX_NONE && BlinkInstance.TemplateISM == BlinkUnit->ISMComponent
                            && BlinkISM->NumCustomDataFloats > 14) {
                            BlinkISM->SetCustomDataValue(BlinkInstance.InstanceIndex, 14, BlinkValue, true);
                        }
                    }
                }
            }

            // Cast for the material (AMassUnitBase::bCastProgressToMaterial): custom data 18 = cast start in world
            // time, 19 = cast time (0 = never cast). When the cast ends 18 stays and 19 turns negative, so the
            // material can ease out instead of snapping back (a cocoon hatches a moment after its cast ended).
            // Written only when a cast starts or ends; latched only once an instance took it (the visual may not
            // be pooled yet in the first frames).
            if (const AMassUnitBase* CastMatUnit = Cast<AMassUnitBase>(ActorList[i].Get());
                CastMatUnit && CastMatUnit->bCastProgressToMaterial) {
                const bool bCasting = Context.DoesArchetypeHaveTag<FMassStateCastingTag>()
                    || CastMatUnit->GetUnitState() == UnitData::Casting;
                if (bCasting != Effect.bMaterialCastWritten) {
                    const AUnitBase* CastTimeUnit = Cast<AUnitBase>(CastMatUnit);
                    if (bCasting) {
                        Effect.MaterialCastStart = CastMatUnit->GetWorld()->GetTimeSeconds();
                        Effect.MaterialCastDuration = FMath::Max(0.1f, CastTimeUnit ? CastTimeUnit->CastTime : 1.f);
                    }
                    const float CastStart = Effect.MaterialCastStart;
                    const float CastDuration = bCasting ? Effect.MaterialCastDuration : -Effect.MaterialCastDuration;
                    bool bWritten = false;
                    for (const FMassUnitVisualInstance& CastInstance : Visual.VisualInstances) {
                        UInstancedStaticMeshComponent* CastISM = CastInstance.TargetISM.Get();
                        if (CastISM && CastInstance.InstanceIndex != INDEX_NONE && CastInstance.TemplateISM == CastMatUnit->ISMComponent
                            && CastISM->NumCustomDataFloats > 19) {
                            CastISM->SetCustomDataValue(CastInstance.InstanceIndex, 18, CastStart, false);
                            CastISM->SetCustomDataValue(CastInstance.InstanceIndex, 19, CastDuration, true);
                            bWritten = true;
                        }
                    }
                    if (bWritten) {
                        Effect.bMaterialCastWritten = bCasting;
                    }
                }
            }

            bool bCastOscMoving = false;
            if (Effect.bCastOscillationEnabled) {
                const bool bCasting = IsWorking();
                if (bCasting && !Effect.bCastOscWasCasting) {
                    Effect.CastOscPhase = 0.f; // every cast starts by rising to the top
                }
                Effect.bCastOscWasCasting = bCasting;

                float TargetZ = 0.f;
                if (bCasting) {
                    Effect.CastOscYaw = FMath::Fmod(Effect.CastOscYaw + Effect.CastOscYawRate * DeltaTime, 360.f);
                    Effect.CastOscPhase += DeltaTime * Effect.CastOscCyclesPerSecond;
                    // Phase 0 = top, then down to Low and back up: a smooth cosine swing.
                    const float Swing = 0.5f * (1.f + FMath::Cos(2.f * PI * Effect.CastOscPhase));
                    TargetZ = FMath::Lerp(Effect.CastOscLowZ, Effect.CastOscTopZ, Swing);
                }
                Effect.CastOscCurrentZ = FMath::FInterpTo(Effect.CastOscCurrentZ, TargetZ, DeltaTime, FMath::Max(Effect.CastOscFollowSpeed, 0.01f));
                if (!bCasting && FMath::Abs(Effect.CastOscCurrentZ) < 0.05f) {
                    Effect.CastOscCurrentZ = 0.f; // resting: stop re-dirtying the transform
                }
                // Rocking around the swing axis: half of the range to each side, smooth sine, back to 0 at rest.
                float TargetSwing = 0.f;
                if (bCasting && Effect.CastOscSwingDegrees > 0.f) {
                    Effect.CastOscSwingPhase = FMath::Fmod(Effect.CastOscSwingPhase + DeltaTime * Effect.CastOscSwingCycles, 1.f);
                    TargetSwing = 0.5f * Effect.CastOscSwingDegrees * FMath::Sin(2.f * PI * Effect.CastOscSwingPhase);
                }
                Effect.CastOscSwingAngle = FMath::FInterpTo(Effect.CastOscSwingAngle, TargetSwing, DeltaTime, FMath::Max(Effect.CastOscFollowSpeed, 0.01f));
                if (!bCasting && FMath::Abs(Effect.CastOscSwingAngle) < 0.05f) {
                    Effect.CastOscSwingAngle = 0.f;
                    Effect.CastOscSwingPhase = 0.f;
                }
                // A part baked into the main mesh moves in the material (custom data, below) - no ISM transform.
                bCastOscMoving = !Effect.bCastOscVertexMode
                    && (bCasting || Effect.CastOscCurrentZ != 0.f || Effect.CastOscSwingAngle != 0.f);
            }

            // Dish Rotation
            FQuat DishRotation = FQuat::Identity;
            if (Effect.bDishRotationEnabled) {
                if (Effect.DishTimeRemaining <= 0.f) {
                    Effect.DishCurrentSpeed = FMath::FRandRange(Effect.DishSpeedMin, Effect.DishSpeedMax);
                    if (FMath::RandBool()) Effect.DishCurrentSpeed *= -1.f;
                    Effect.DishTimeRemaining = FMath::FRandRange(Effect.DishDurationMin, Effect.DishDurationMax);
                }
                Effect.DishTimeRemaining -= DeltaTime;
                Effect.DishAccumulatedAngle += Effect.DishCurrentSpeed * DeltaTime;
                DishRotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(Effect.DishAccumulatedAngle));
            }

            // Yaw-to-Chase
            FRotator TargetYawRot = FRotator::ZeroRotator;
            bool bHasYawChaseTarget = false;
            
            FMassEntityHandle TargetEntity = Effect.TargetEntity;
            if (!TargetEntity.IsValid() && bHasTargetFrag) {
                TargetEntity = TargetList[i].TargetEntity;
            }

            if (Effect.bYawChaseEnabled && EntityManager.IsEntityActive(TargetEntity)) {
                const FTransformFragment* TargetTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity);
                if (TargetTransformFrag) {
                    FVector ToTarget = TargetTransformFrag->GetTransform().GetLocation() - EntityTransform.GetLocation();
                    ToTarget.Z = 0.f;
                    if (!ToTarget.IsNearlyZero()) {
                        FRotator TargetRot = FRotationMatrix::MakeFromX(ToTarget.GetSafeNormal()).Rotator();
                        TargetRot.Yaw += Effect.YawChaseOffset;
                        // Correct relative rotation calculation: ParentInv * World
                        TargetYawRot = (EntityTransform.GetRotation().Inverse() * TargetRot.Quaternion()).Rotator();
                        bHasYawChaseTarget = true;
                    }
                }
            }

            // Vertex turret: the turret is part of the ONE unit mesh and the material turns it. Same aim as the
            // yaw chase above (enemy target, relative to the hull), but the angle goes into instance custom data.
            if (!Effect.bVertexTurretRead) {
                ReadVertexTurretSettings(Effect, ActorList[i]);
            }
            auto WriteInstanceCustomData = [&Visual](int32 Index, float Value) {
                WriteVisualInstanceCustomData(Visual, Index, Value);
            };
            // Custom data tweens (MulticastTweenISMCustomData), e.g. the EclipseWing wing fold.
            for (FMassVisualCustomDataTween& DataTween : Tween.CustomDataTweens) {
                if (DataTween.Index == INDEX_NONE) continue;
                if (DataTween.bActive) {
                    DataTween.Elapsed += DeltaTime;
                    float Alpha = DataTween.Duration > KINDA_SMALL_NUMBER ? FMath::Clamp(DataTween.Elapsed / DataTween.Duration, 0.f, 1.f) : 1.f;
                    if (Alpha >= 1.f) {
                        DataTween.bActive = false;
                    }
                    if (!FMath::IsNearlyEqual(DataTween.EaseExp, 1.f)) {
                        Alpha = FMath::Pow(Alpha, DataTween.EaseExp);
                    }
                    DataTween.CurrentValue = FMath::Lerp(DataTween.StartValue, DataTween.TargetValue, Alpha);
                }
                if (!FMath::IsNearlyEqual(DataTween.CurrentValue, DataTween.WrittenValue, 0.0005f)) {
                    WriteInstanceCustomData(DataTween.Index, DataTween.CurrentValue);
                    DataTween.WrittenValue = DataTween.CurrentValue;
                }
            }
            // Thrusters (UMassActorBindingComponent::ThrusterEffects): ignite above IgniteSpeed, out below ExtinguishSpeed.
            if (Effect.bThrusterEnabled && DeltaTime > 0.f) {
                const FVector ThrusterLocation = EntityTransform.GetLocation();
                const float RawSpeed = Effect.ThrusterLastLocation.IsZero() ? 0.f
                    : FVector::Dist2D(ThrusterLocation, Effect.ThrusterLastLocation) / DeltaTime;
                Effect.ThrusterLastLocation = ThrusterLocation;
                Effect.ThrusterSpeed = FMath::FInterpTo(Effect.ThrusterSpeed, FMath::Min(RawSpeed, 5000.f), DeltaTime, 3.f);
                const bool bWantOn = Effect.bThrusterOn ? Effect.ThrusterSpeed > Effect.ThrusterExtinguishSpeed
                    : Effect.ThrusterSpeed >= Effect.ThrusterIgniteSpeed;
                if (bWantOn != Effect.bThrusterOn || !Effect.bThrusterApplied) {
                    Effect.bThrusterOn = bWantOn;
                    Effect.bThrusterApplied = true;
                    for (int32 c = 0; c < Effect.NumThrusterComponents; ++c) {
                        if (USceneComponent* Comp = Effect.ThrusterComponents[c].Get()) {
                            Comp->SetHiddenInGame(!bWantOn, true);
                        }
                    }
                }
            }
            if (Effect.bDriveValueEnabled && DeltaTime > 0.f) {
                const FVector DriveLocation = EntityTransform.GetLocation();
                float WantedDrive = 0.f;
                if (!Effect.DriveLastLocation.IsZero()) {
                    const float Speed = FVector::Dist2D(DriveLocation, Effect.DriveLastLocation) / DeltaTime;
                    WantedDrive = FMath::Clamp(Speed / FMath::Max(1.f, Effect.DriveSpeedForFull), 0.f, 1.f);
                }
                Effect.DriveLastLocation = DriveLocation;
                // ~0.3 s to follow, so the stepping network position on a client does not flicker.
                Effect.DriveValue = FMath::FInterpTo(Effect.DriveValue, WantedDrive, DeltaTime, 3.f);
                if (FMath::Abs(Effect.DriveValue - Effect.DriveValueWritten) > 0.01f) {
                    WriteInstanceCustomData(Effect.DriveCustomDataIndex, Effect.DriveValue);
                    Effect.DriveValueWritten = Effect.DriveValue;
                }
            }
            // Body sway (UMassActorBindingComponent::BodySway): height, pitch and roll of the whole mesh.
            if (Effect.bBodySwayEnabled && DeltaTime > 0.f) {
                UpdateBodySway(Effect, Visual, EntityTransform, DeltaTime, ActorList[i]);
            }

            // State ground decal: a decal component named "StateGroundDecal" fades in while the unit casts
            // (ShardInterceptor: the Hover/Fly switch) and out otherwise.
            // Fades through the material's PulseIntensity (base value read once), pulses through PulsePhase.
            if (!Effect.bStateDecalSearched) {
                Effect.bStateDecalSearched = true;
                if (AActor* StateActor = const_cast<AActor*>(ActorList[i].Get())) {
                    const ATransportUnit* DustUnit = Cast<ATransportUnit>(StateActor);
                    TInlineComponentArray<UDecalComponent*> Decals(StateActor);
                    for (UDecalComponent* Decal : Decals) {
                        if (Decal && Decal->GetFName() == TEXT("StateGroundDecal")) {
                            Effect.StateDecal = Decal;
                            // Only units that mark their switch with this decal get the dust instead.
                            Effect.bStateDust = DustUnit && DustUnit->LandingDustMaterial != nullptr;
                            Effect.StateDecalMID = Decal->CreateDynamicMaterialInstance();
                            if (UMaterialInstanceDynamic* MID = Effect.StateDecalMID.Get()) {
                                Effect.StateDecalBaseIntensity = MID->K2_GetScalarParameterValue(TEXT("PulseIntensity"));
                                Effect.StateDecalBaseOpacity = MID->K2_GetScalarParameterValue(TEXT("OpacityScale"));
                                MID->SetScalarParameterValue(TEXT("OpacityScale"), 0.f);
                                MID->SetScalarParameterValue(TEXT("PulseIntensity"), 0.f);
                            }
                            // HiddenInGame, not Visibility: APerformanceUnit::SetCharacterVisibility re-pushes the fog
                            // visibility onto every capsule child several times a second while the unit moves, which
                            // switched the decal back on every few frames - it flickered (reported 04.12.2026).
                            // The fog keeps owning Visibility, this processor owns HiddenInGame.
                            Decal->SetHiddenInGame(true);
                            // The BP default is Visibility=false (from the old toggle); hand it to the fog push.
                            if (const AActor* Owner = Decal->GetOwner(); Owner && !Owner->IsHidden()) {
                                Decal->SetVisibility(true);
                            }
                            break;
                        }
                    }
                }
            }
            if (Effect.bStateDust) {
                // Dust like the dropship landing (shock-wave decal) when the switch starts and when it ends.
                const bool bCasting = Context.DoesArchetypeHaveTag<FMassStateCastingTag>();
                if (bCasting != Effect.bStateDustCasting) {
                    Effect.bStateDustCasting = bCasting;
                    if (ATransportUnit* DustUnit = Cast<ATransportUnit>(const_cast<AActor*>(ActorList[i].Get()))) {
                        if (!DustUnit->IsHidden()) {
                            DustUnit->SpawnLandingDustLocal(DustUnit->GetMassActorLocation(), bCasting ? 1.f : FMath::Max(0.3f, DustUnit->TakeOffDustScale));
                        }
                    }
                }
            }
            else if (UDecalComponent* StateDecal = Effect.StateDecal.Get()) {
                // Only while casting (Hover/Fly switch) - not when idle (user 03.12.2026).
                const bool bWantDecal = Context.DoesArchetypeHaveTag<FMassStateCastingTag>();
                Effect.StateDecalAlpha = FMath::FInterpConstantTo(Effect.StateDecalAlpha, bWantDecal ? 1.f : 0.f, DeltaTime, 2.5f);
                const bool bShow = Effect.StateDecalAlpha > 0.01f;
                if (StateDecal->bHiddenInGame == bShow) {
                    StateDecal->SetHiddenInGame(!bShow);
                }
                if (UMaterialInstanceDynamic* MID = Effect.StateDecalMID.Get(); MID && bShow) {
                    Effect.StateDecalPhase = FMath::Fmod(Effect.StateDecalPhase + DeltaTime * (Context.DoesArchetypeHaveTag<FMassStateCastingTag>() ? 1.2f : 0.35f), 1000.f);
                    MID->SetScalarParameterValue(TEXT("PulsePhase"), Effect.StateDecalPhase);
                    MID->SetScalarParameterValue(TEXT("PulseIntensity"), Effect.StateDecalBaseIntensity * Effect.StateDecalAlpha);
                    MID->SetScalarParameterValue(TEXT("OpacityScale"), Effect.StateDecalBaseOpacity * Effect.StateDecalAlpha);
                }
            }

            // Hideable part (shield baked into the VAT): only units whose ISM carries index 27.
            if (Visual.VisualInstances.Num() > 0) {
                const FMassUnitVisualInstance& First = Visual.VisualInstances[0];
                const UInstancedStaticMeshComponent* FirstISM = First.TargetISM.Get();
                if (FirstISM && FirstISM->NumCustomDataFloats > 27 && First.InstanceIndex != INDEX_NONE) {
                    if (const AMassUnitBase* PartUnit = Cast<AMassUnitBase>(ActorList[i].Get())) {
                        const float WantedPart = PartUnit->bVertexPartVisible ? 1.f : 0.f;
                        if (WantedPart != Effect.VertexPartWritten || FirstISM != Effect.VertexPartISM
                            || First.InstanceIndex != Effect.VertexPartInstance) {
                            WriteInstanceCustomData(27, WantedPart);
                            Effect.VertexPartWritten = WantedPart;
                            Effect.VertexPartISM = FirstISM;
                            Effect.VertexPartInstance = First.InstanceIndex;
                        }
                    }
                }
            }
            if (Effect.bVertexTurretEnabled) {
                UpdateVertexTurret(Effect, Visual, EntityTransform, DeltaTime, EntityManager, ActorList[i], TargetEntity);
            }

            // Ball turrets in 3D (UMassActorBindingComponent::VertexTurrets3D): each turret whose filter matches the
            // target turns yaw + pitch toward it; the others go back to the front. Heights as everywhere for
            // projectiles: unit center = LastGroundLocation + FlyHeight (flying) or + CapsuleHeight.
            if (Effect.NumVertexTurrets3D > 0) {
                UpdateVertexTurrets3D(Effect, Visual, EntityTransform, DeltaTime, EntityManager, ActorList[i], CharList[i], TargetEntity);
            }

            // Cast oscillation of a part baked into the main mesh (FCastOscillationSettings::bVertexInMainMesh):
            // offset along the axis (mesh units), swing and yaw degrees for the material of that slot.
            if (Effect.bCastOscillationEnabled && Effect.bCastOscVertexMode && Visual.VisualInstances.Num() > 0) {
                const FMassUnitVisualInstance& First = Visual.VisualInstances[0];
                if (First.TargetISM.Get() != Effect.CastOscVertexISM || First.InstanceIndex != Effect.CastOscVertexInstance) {
                    Effect.CastOscVertexISM = First.TargetISM.Get();
                    Effect.CastOscVertexInstance = First.InstanceIndex;
                    Effect.CastOscVertexWritten = FVector3f(-1.e9f);
                }
                const FVector3f Wanted(Effect.CastOscCurrentZ * Effect.CastOscVertexUnitScale, Effect.CastOscSwingAngle, Effect.CastOscYaw);
                if (!Wanted.Equals(Effect.CastOscVertexWritten, 0.01f)) {
                    WriteInstanceCustomData(Effect.CastOscVertexIndex, Wanted.X);
                    WriteInstanceCustomData(Effect.CastOscVertexIndex + 1, Wanted.Y);
                    WriteInstanceCustomData(Effect.CastOscVertexIndex + 2, Wanted.Z);
                    Effect.CastOscVertexWritten = Wanted;
                }
            }

            // Arm / weapon pitch (UMassActorBindingComponent::VertexAim): the unit faces its target already, the
            // material raises / lowers arm and weapon around the shoulder. Same heights as the ball turrets.
            if (Effect.bVertexAimEnabled) {
                UpdateVertexAim(Effect, Visual, EntityTransform, DeltaTime, EntityManager, ActorList[i], CharList[i], TargetEntity, Context);
            }

            // 2.5 Drone Simulation
            if (Effect.bDroneEnabled) {
                UpdateConstructionDrone(Effect, ActorList[i], Context);
            }

            // 3. Apply everything to instances
            for (int32 InstanceIdx = 0; InstanceIdx < Visual.VisualInstances.Num(); ++InstanceIdx) {
                FMassUnitVisualInstance& Instance = Visual.VisualInstances[InstanceIdx];
                UInstancedStaticMeshComponent* InstanceTemplate = Instance.TemplateISM.Get();
                if (!InstanceTemplate) continue;

                // Start with the base offset from the Blueprint/Fragment
                FTransform NewTransform = Instance.BaseOffset;

                // --- Apply Tweens as Overrides ---
                // Rotation
                if (Tween.RotationTween.bActive || Tween.RotationTween.Elapsed > 0.f) {
                    bool bShouldApply = (!Tween.RotationTween.TargetISM.IsValid() || Tween.RotationTween.TargetISM == InstanceTemplate);
                    if (bShouldApply) {
                         NewTransform.SetRotation(CurrentRotTween);
                    }
                }
                // Location
                if (Tween.LocationTween.bActive || Tween.LocationTween.Elapsed > 0.f) {
                    bool bShouldApply = (!Tween.LocationTween.TargetISM.IsValid() || Tween.LocationTween.TargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        NewTransform.SetLocation(CurrentLocTween);
                    }
                }
                // Scale
                if (Tween.ScaleTween.bActive || Tween.ScaleTween.Elapsed > 0.f) {
                    bool bShouldApply = (!Tween.ScaleTween.TargetISM.IsValid() || Tween.ScaleTween.TargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        NewTransform.SetScale3D(CurrentScaleTween);
                    }
                }

                // --- Apply Effects ---
                // Pulsate (Pulsate values are usually absolute scales)
                if (Effect.bPulsateEnabled) {
                    bool bShouldApply = (!Effect.PulsateTargetISM.IsValid() || Effect.PulsateTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                         NewTransform.SetScale3D(CurrentPulsateScale);
                    }
                }

                // Continuous Rotation (Combine with base rotation)
                if (Effect.bRotationEnabled) {
                    bool bShouldApply = (!Effect.RotationTargetISM.IsValid() || Effect.RotationTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        NewTransform.SetRotation(TotalRotation * NewTransform.GetRotation());
                    }
                }

                // Oscillation (Additively to location)
                if (Effect.bOscillationEnabled) {
                    bool bShouldApply = (!Effect.OscillationTargetISM.IsValid() || Effect.OscillationTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        NewTransform.AddToTranslation(CurrentOscOffset);
                    }
                }

                // Cast oscillation: height above the rest position + spin around the actor's up axis
                // (applied before the ISM's own rotation, so its authored orientation is kept)
                if (Effect.bCastOscillationEnabled && !Effect.bCastOscVertexMode) {
                    bool bShouldApply = (!Effect.CastOscTargetISM.IsValid() || Effect.CastOscTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        if (Effect.CastOscCurrentZ != 0.f) {
                            NewTransform.AddToTranslation(Effect.CastOscAxis * Effect.CastOscCurrentZ);
                        }
                        if (Effect.CastOscSwingAngle != 0.f) {
                            NewTransform.SetRotation(FQuat(Effect.CastOscAxis, FMath::DegreesToRadians(Effect.CastOscSwingAngle)) * NewTransform.GetRotation());
                        }
                        if (Effect.CastOscYaw != 0.f) {
                            NewTransform.SetRotation(FQuat(FVector::UpVector, FMath::DegreesToRadians(Effect.CastOscYaw)) * NewTransform.GetRotation());
                        }
                    }
                }

                // Dish Rotation
                if (Effect.bDishRotationEnabled) {
                    bool bShouldApply = (!Effect.DishTargetISM.IsValid() || Effect.DishTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        NewTransform.SetRotation(DishRotation * NewTransform.GetRotation());
                    }
                }

                // Yaw-to-Chase (Slerp towards target relative rotation)
                if (Effect.bYawChaseEnabled) {
                    bool bShouldApply = (!Effect.YawChaseTargetISM.IsValid() || Effect.YawChaseTargetISM == InstanceTemplate);
                    if (bShouldApply) {
                        if (bHasYawChaseTarget) {
                            FQuat TargetQuat = TargetYawRot.Quaternion();
                            if (Effect.bYawChaseTeleport || Effect.YawChaseDuration <= 0.f) {
                                NewTransform.SetRotation(TargetQuat);
                            } else {
                                // Slerp from CURRENT rotation (previous frame) to TARGET rotation
                                FQuat StartQuat = Instance.CurrentRelativeTransform.GetRotation();
                                float Alpha = FMath::Clamp(DeltaTime / Effect.YawChaseDuration, 0.f, 1.f);
                                if (!FMath::IsNearlyEqual(Effect.YawChaseEaseExp, 1.f)) {
                                    Alpha = FMath::Pow(Alpha, Effect.YawChaseEaseExp);
                                }
                                NewTransform.SetRotation(FQuat::Slerp(StartQuat, TargetQuat, Alpha).GetNormalized());
                            }
                        } else {
                            // Target lost (dead / inactive): HOLD the last chase facing instead of
                            // letting NewTransform fall back to Instance.BaseOffset. CurrentRelativeTransform
                            // is seeded to BaseOffset at instance creation, so before any target this keeps
                            // the authored default; after chasing it keeps the last faced yaw — preventing the
                            // silent revert that would otherwise SNAP the ISM to default on the next re-dirty.
                            NewTransform.SetRotation(Instance.CurrentRelativeTransform.GetRotation());
                        }
                    }
                }

                // Drone Behavior
                if (Effect.bDroneEnabled) {
                    const bool bIsDronePlane =
                        Effect.DronePlaneTemplateISM.IsValid() &&
                        Instance.TemplateISM == Effect.DronePlaneTemplateISM;

                    if (bIsDronePlane) {
                        // The DronePlane projection is a rigid child of the drone: compose its relative
                        // Blueprint offset UNDERNEATH the drone's simulated transform (transform
                        // multiplication, matching how the placement processor later applies the entity
                        // transform: FinalTransform = CurrentRelativeTransform * BaseTransform). This keeps
                        // the plane at its relative offset AND rotates/scales that offset with the drone,
                        // instead of merely adding an un-rotated world offset.
                        const FTransform DroneTransform(
                            Effect.DroneVisualRotation,
                            Effect.DroneVisualOffset + Effect.DroneOrbitCenter,
                            Effect.DroneBaseScale * Effect.DronePlaneScale);
                        NewTransform = NewTransform * DroneTransform;

                        // Visible only during the vertical-move stage (Stage 3). When flicker is enabled,
                        // gate visibility on an irregular overlapping-sine pattern for an organic strobe.
                        bool bPlaneVisible = (Effect.DroneStage == 3);
                        if (bPlaneVisible && Effect.bDronePlaneFlicker) {
                            const float FlickerVal =
                                FMath::Sin(Effect.DroneTimer * 25.f * Effect.DronePlaneFlickerSpeed) +
                                FMath::Sin(Effect.DroneTimer * 13.f * Effect.DronePlaneFlickerSpeed) +
                                FMath::Sin(Effect.DroneTimer * 37.f * Effect.DronePlaneFlickerSpeed);
                            // Threshold sets the on/off duty cycle (-0.5 keeps it "on" more than "off").
                            bPlaneVisible = (FlickerVal > -0.5f);
                        }

                        // Hide by zeroing scale (position kept). When visible, leave the composed scale
                        // (DroneBaseScale * the plane's BaseOffset scale) untouched so the plane's authored
                        // size is preserved rather than forced to DroneBaseScale.
                        if (!bPlaneVisible) {
                            NewTransform.SetScale3D(FVector::ZeroVector);
                        }
                    }
                    else {
                        // Main mesh / other instances keep the original actor-local additive placement, so
                        // concurrent oscillation / location tweens / non-identity base offsets are
                        // unaffected by the rigid-child composition above.
                        NewTransform.AddToTranslation(Effect.DroneVisualOffset + Effect.DroneOrbitCenter);
                        NewTransform.SetRotation(Effect.DroneVisualRotation * NewTransform.GetRotation());
                        NewTransform.SetScale3D(Effect.DroneBaseScale * NewTransform.GetScale3D());
                    }
                }

                Instance.CurrentRelativeTransform = NewTransform;
            }

            // Set dirty flag when any tween or effect is active so PlacementProcessor updates the ISM
            const bool bHasActiveTweenOrEffect =
                Tween.RotationTween.bActive || Tween.LocationTween.bActive || Tween.ScaleTween.bActive ||
                Effect.bPulsateEnabled || Effect.bRotationEnabled || Effect.bOscillationEnabled ||
                Effect.bDishRotationEnabled || (Effect.bYawChaseEnabled && bHasYawChaseTarget) || Effect.bDroneEnabled ||
                bCastOscMoving;

            if (bHasActiveTweenOrEffect)
            {
                CharList[i].bTransformDirty = true;
            }
        }
    }));
}

// Execute step (22.12.2026, moved out unchanged): Reads the VertexTurret / VertexTurrets3D / VertexAim settings from the actor once.
void UMassUnitVisualTweenProcessor::ReadVertexTurretSettings(FMassVisualEffectFragment& Effect, const FMassActorFragment& ActorFragment)
{
    Effect.bVertexTurretRead = true;
    const AActor* TurretActor = ActorFragment.Get();
    if (const UMassActorBindingComponent* Binding = TurretActor ? TurretActor->FindComponentByClass<UMassActorBindingComponent>() : nullptr) {
        const FMassVertexTurretSettings& Settings = Binding->VertexTurret;
        Effect.bVertexTurretEnabled = Settings.bEnabled;
        Effect.VertexTurretPivot = Settings.Pivot;
        Effect.VertexTurretCustomDataIndex = Settings.CustomDataIndex;
        Effect.VertexTurretDuration = Settings.TurnDuration;
        Effect.VertexTurretEaseExp = Settings.EaseExponent;
        Effect.VertexTurretOffset = Settings.YawOffsetDegrees;
        Effect.bVertexTurretReturnToFront = Settings.bReturnToFrontWithoutTarget;
        Effect.bDriveValueEnabled = Settings.bWriteDriveValue;
        Effect.DriveCustomDataIndex = Settings.DriveCustomDataIndex;
        Effect.DriveSpeedForFull = Settings.DriveSpeedForFull;

        const FMassThrusterEffectSettings& Thruster = Binding->ThrusterEffects;
        Effect.bThrusterEnabled = Thruster.bEnabled && Thruster.ComponentNames.Num() > 0;
        Effect.ThrusterIgniteSpeed = Thruster.IgniteSpeed;
        Effect.ThrusterExtinguishSpeed = FMath::Min(Thruster.ExtinguishSpeed, Thruster.IgniteSpeed);
        Effect.NumThrusterComponents = 0;
        if (Effect.bThrusterEnabled) {
            TInlineComponentArray<USceneComponent*> SceneComps(TurretActor);
            for (USceneComponent* Comp : SceneComps) {
                if (Comp && Effect.NumThrusterComponents < FMassVisualEffectFragment::MaxThrusterComps
                    && Thruster.ComponentNames.Contains(Comp->GetFName())) {
                    Effect.ThrusterComponents[Effect.NumThrusterComponents++] = Comp;
                }
            }
            Effect.bThrusterEnabled = Effect.NumThrusterComponents > 0;
        }

        const FMassVertexTurrets3DSettings& Turrets3D = Binding->VertexTurrets3D;
        Effect.NumVertexTurrets3D = Turrets3D.bEnabled
            ? FMath::Min(Turrets3D.Turrets.Num(), FMassVisualEffectFragment::MaxVertexTurrets3D) : 0;
        Effect.VertexTurrets3DFirstIndex = Turrets3D.FirstCustomDataIndex;
        Effect.VertexTurrets3DDuration = Turrets3D.TurnDuration;
        Effect.VertexTurrets3DHoldAim = Turrets3D.HoldAimSeconds;
        Effect.bVertexTurrets3DReturnToFront = Turrets3D.bReturnToFrontWithoutTarget;
        for (int32 t = 0; t < Effect.NumVertexTurrets3D; ++t) {
            const FMassVertexTurret3D& Turret = Turrets3D.Turrets[t];
            Effect.VertexTurret3DPivot[t] = Turret.Pivot;
            Effect.VertexTurret3DFilter[t] = static_cast<uint8>(Turret.TargetFilter);
            Effect.VertexTurret3DPitchLimits[t] = FVector2f(FMath::Min(Turret.MinPitch, Turret.MaxPitch), FMath::Max(Turret.MinPitch, Turret.MaxPitch));
            Effect.bVertexTurret3DSpeedPitch[t] = Turret.bPitchBySpeed;
            Effect.NumVertexTurret3DComps[t] = 0;
            if (Turret.AttachedComponents.Num() > 0) {
                TInlineComponentArray<USceneComponent*> TurretComps(TurretActor);
                for (USceneComponent* Comp : TurretComps) {
                    int32& NumComps = Effect.NumVertexTurret3DComps[t];
                    if (Comp && NumComps < FMassVisualEffectFragment::MaxTurret3DComps
                        && Turret.AttachedComponents.Contains(Comp->GetFName())) {
                        Effect.VertexTurret3DComps[t][NumComps] = Comp;
                        Effect.VertexTurret3DCompStartLoc[t][NumComps] = Comp->GetRelativeLocation();
                        Effect.VertexTurret3DCompStartRot[t][NumComps] = Comp->GetRelativeRotation();
                        ++NumComps;
                    }
                }
            }
            Effect.VertexTurret3DSpeedPitch[t] = FVector3f(Turret.SpeedPitchAtStand, FMath::Max(1.f, Turret.SpeedForLevel), Turret.SpeedPitchTurnDuration);
        }

        // Arm / weapon pitch: only shooters that can also hit the air.
        const FMassVertexAimSettings& Aim = Binding->VertexAim;
        const AUnitBase* AimUnit = Cast<AUnitBase>(TurretActor);
        Effect.bVertexAimEnabled = Aim.bEnabled && AimUnit && AimUnit->UseProjectile && !AimUnit->CanOnlyAttackGround;
        Effect.bVertexAimOnlyWhileAttacking = Aim.bOnlyWhileAttacking;
        Effect.VertexAimPivot = Aim.Pivot;
        Effect.VertexAimCustomDataIndex = Aim.CustomDataIndex;
        Effect.VertexAimPitchLimits = FVector2f(FMath::Min(Aim.MinPitch, Aim.MaxPitch), FMath::Max(Aim.MinPitch, Aim.MaxPitch));
        Effect.VertexAimDuration = Aim.TurnDuration;
        Effect.VertexAimHold = Aim.HoldAimSeconds;

        const FMassBodySwaySettings& Sway = Binding->BodySway;
        Effect.bBodySwayEnabled = Sway.bEnabled;
        Effect.bBodySwayHover = Sway.bHover;
        Effect.BodySwayIndex = Sway.CustomDataIndex;
        Effect.BodySwayStandBob = Sway.StandBobHeight;
        Effect.BodySwayMoveBob = Sway.MoveBobHeight;
        Effect.BodySwayBobCycles = Sway.BobCyclesPerSecond;
        Effect.BodySwayStandRoll = Sway.StandRollDegrees;
        Effect.BodySwayMoveRoll = Sway.MoveRollDegrees;
        Effect.BodySwayRollCycles = Sway.RollCyclesPerSecond;
        Effect.BodySwayAccelTilt = Sway.AccelTiltDegrees;
        Effect.BodySwayMaxTilt = Sway.MaxTiltDegrees;
        Effect.BodySwayTerrainWobble = Sway.TerrainWobbleDegrees;
        Effect.BodySwaySpeedForFull = FMath::Max(1.f, Sway.SpeedForFull);
        Effect.BodySwayDecalStandSpeed = Sway.DecalPulseStand;
        Effect.BodySwayDecalMoveSpeed = Sway.DecalPulseMove;
        Effect.BodySwayRecoilDegrees = Sway.RecoilDegrees;
        Effect.BodySwayRecoilReturn = FMath::Max(0.1f, Sway.RecoilReturnSpeed);
        Effect.BodySwayTurnBank = Sway.TurnBankDegrees;
        Effect.BodySwayTurnAngleForFull = FMath::Max(1.f, Sway.TurnAngleForFullBank);
        Effect.BodySwayPhase = FMath::FRandRange(0.f, 100.f);
        if (const AMassUnitBase* SwayUnit = Cast<AMassUnitBase>(TurretActor)) {
            const float SwayScale = SwayUnit->ISMComponent ? SwayUnit->ISMComponent->GetRelativeScale3D().Z : 1.f;
            Effect.BodySwayUnitScale = SwayScale > KINDA_SMALL_NUMBER ? 1.f / SwayScale : 1.f;
            const float MeshYaw = SwayUnit->ISMComponent ? FMath::DegreesToRadians(SwayUnit->ISMComponent->GetRelativeRotation().Yaw) : 0.f;
            Effect.BodySwayMeshYawCos = FMath::Cos(MeshYaw);
            Effect.BodySwayMeshYawSin = FMath::Sin(MeshYaw);
        }
    }
    // Cast oscillation of a part baked into the main mesh (ring): custom data instead of an ISM.
    if (const AMassUnitBase* OscUnit = Cast<AMassUnitBase>(TurretActor)) {
        Effect.bCastOscVertexMode = OscUnit->CastOscillation.bEnabled && OscUnit->CastOscillation.bVertexInMainMesh;
        Effect.CastOscVertexIndex = OscUnit->CastOscillation.VertexCustomDataIndex;
        const float MeshScale = OscUnit->ISMComponent ? OscUnit->ISMComponent->GetRelativeScale3D().Z : 1.f;
        Effect.CastOscVertexUnitScale = MeshScale > KINDA_SMALL_NUMBER ? 1.f / MeshScale : 1.f;
    }

}

// Execute step (22.12.2026, moved out unchanged): Body sway: hover bob, acceleration tilt, terrain wobble, recoil, turn bank, hover pad decal.
void UMassUnitVisualTweenProcessor::UpdateBodySway(FMassVisualEffectFragment& Effect, FMassUnitVisualFragment& Visual, const FTransform& EntityTransform, float DeltaTime, const FMassActorFragment& ActorFragment)
{
	auto WriteInstanceCustomData = [&Visual](int32 Index, float Value) { WriteVisualInstanceCustomData(Visual, Index, Value); };
    const FVector SwayLocation = EntityTransform.GetLocation();
    float RawSpeed = 0.f;
    if (!Effect.BodySwayLastLocation.IsZero()) {
        RawSpeed = FVector::Dist2D(SwayLocation, Effect.BodySwayLastLocation) / DeltaTime;
    }
    Effect.BodySwayLastLocation = SwayLocation;
    RawSpeed = FMath::Min(RawSpeed, Effect.BodySwaySpeedForFull * 3.f); // a teleport is no acceleration
    const float PrevSpeed = Effect.BodySwaySpeed;
    // ~0.25 s: the stepping network position on a client must not read as shaking.
    Effect.BodySwaySpeed = FMath::FInterpTo(Effect.BodySwaySpeed, RawSpeed, DeltaTime, 4.f);
    const float Accel = (Effect.BodySwaySpeed - PrevSpeed) / DeltaTime;
    const float WantedTilt = FMath::Clamp(-Accel / Effect.BodySwaySpeedForFull * Effect.BodySwayAccelTilt,
        -Effect.BodySwayMaxTilt, Effect.BodySwayMaxTilt);
    Effect.BodySwayTilt = FMath::FInterpTo(Effect.BodySwayTilt, WantedTilt, DeltaTime, 3.f);

    const float MoveAlpha = FMath::Clamp(Effect.BodySwaySpeed / Effect.BodySwaySpeedForFull, 0.f, 1.f);
    Effect.BodySwayClock += DeltaTime;
    const float T = Effect.BodySwayClock + Effect.BodySwayPhase;
    float Height = 0.f, Pitch = Effect.BodySwayTilt, Roll = 0.f;
    if (Effect.bBodySwayHover) {
        const float Bob = FMath::Lerp(Effect.BodySwayStandBob, Effect.BodySwayMoveBob, MoveAlpha);
        const float RollAmp = FMath::Lerp(Effect.BodySwayStandRoll, Effect.BodySwayMoveRoll, MoveAlpha);
        Height = Bob * FMath::Sin(2.f * PI * Effect.BodySwayBobCycles * T);
        Roll = RollAmp * FMath::Sin(2.f * PI * Effect.BodySwayRollCycles * T + 1.3f);
        Pitch += 0.35f * RollAmp * FMath::Sin(2.f * PI * Effect.BodySwayRollCycles * 0.73f * T + 0.4f);
    }
    if (Effect.BodySwayTerrainWobble > 0.f && MoveAlpha > 0.01f) {
        // Two detuned sines per axis = irregular bumps; frequency grows with the speed.
        const float W = Effect.BodySwayTerrainWobble * MoveAlpha;
        const float F = 1.5f + 2.5f * MoveAlpha;
        Pitch += W * (0.6f * FMath::Sin(2.f * PI * F * T) + 0.4f * FMath::Sin(2.f * PI * F * 1.73f * T + 2.1f));
        Roll += W * (0.6f * FMath::Sin(2.f * PI * F * 0.81f * T + 0.7f) + 0.4f * FMath::Sin(2.f * PI * F * 2.31f * T));
        Height += 0.6f * W * FMath::Sin(2.f * PI * F * 1.37f * T + 1.1f);
    }
    // Recoil: the kick lands at once, then springs back.
    if (!Effect.BodySwayRecoilPending.IsNearlyZero()) {
        const float MaxRecoil = Effect.BodySwayRecoilDegrees * 1.5f; // a salvo must not tip it over
        Effect.BodySwayRecoil += Effect.BodySwayRecoilPending;
        Effect.BodySwayRecoil.X = FMath::Clamp(Effect.BodySwayRecoil.X, -MaxRecoil, MaxRecoil);
        Effect.BodySwayRecoil.Y = FMath::Clamp(Effect.BodySwayRecoil.Y, -MaxRecoil, MaxRecoil);
        Effect.BodySwayRecoilPending = FVector2f::ZeroVector;
    } else if (!Effect.BodySwayRecoil.IsNearlyZero(0.01f)) {
        const float Decay = FMath::Clamp(DeltaTime * Effect.BodySwayRecoilReturn, 0.f, 1.f);
        Effect.BodySwayRecoil *= (1.f - Decay);
    } else {
        Effect.BodySwayRecoil = FVector2f::ZeroVector;
    }
    Pitch += Effect.BodySwayRecoil.X;
    Roll += Effect.BodySwayRecoil.Y;
    // Banking into turns: right turn (yaw grows) = right side (+Y) down = negative roll. Units turn
    // within a frame or two, so the bank follows a heading that trails the yaw (~1 s), not the turn rate.
    if (Effect.BodySwayTurnBank > 0.f) {
        const float Yaw = EntityTransform.GetRotation().Rotator().Yaw;
        if (!Effect.bBodySwayYawValid) {
            Effect.BodySwayHeading = Yaw;
            Effect.bBodySwayYawValid = true;
        }
        const float Gap = FMath::FindDeltaAngleDegrees(Effect.BodySwayHeading, Yaw);
        Effect.BodySwayHeading = FRotator::NormalizeAxis(Effect.BodySwayHeading
            + Gap * FMath::Clamp(DeltaTime * 2.5f, 0.f, 1.f));
        // Gap of TurnAngleForFullBank degrees = full bank.
        const float WantedBank = FMath::Clamp(Gap / Effect.BodySwayTurnAngleForFull, -1.f, 1.f)
            * Effect.BodySwayTurnBank * FMath::Max(MoveAlpha, 0.5f);
        Effect.BodySwayBank = FMath::FInterpTo(Effect.BodySwayBank, WantedBank, DeltaTime, 6.f);
        Roll -= Effect.BodySwayBank;
    }
    // Actor frame -> mesh frame (ISM yawed in the BP). As a tilt vector (how far +X / +Y sink):
    // (Pitch, -Roll); rotated by -MeshYaw.
    {
        const float C = Effect.BodySwayMeshYawCos, S = Effect.BodySwayMeshYawSin;
        const float TiltX = Pitch, TiltY = -Roll;
        Pitch = C * TiltX + S * TiltY;
        Roll = -(-S * TiltX + C * TiltY);
    }
    const FVector3f SwayWanted(Height * Effect.BodySwayUnitScale, Pitch, Roll);
    if (!SwayWanted.Equals(Effect.BodySwayWritten, 0.01f)) {
        WriteInstanceCustomData(Effect.BodySwayIndex, SwayWanted.X);
        WriteInstanceCustomData(Effect.BodySwayIndex + 1, SwayWanted.Y);
        WriteInstanceCustomData(Effect.BodySwayIndex + 2, SwayWanted.Z);
        Effect.BodySwayWritten = SwayWanted;
    }

    // Hover pad decal: one phase for all four pads, slower while standing.
    if (!Effect.bBodySwayDecalSearched) {
        Effect.bBodySwayDecalSearched = true;
        if (AActor* DecalActor = const_cast<AActor*>(ActorFragment.Get())) {
            TInlineComponentArray<UDecalComponent*> Decals(DecalActor);
            for (UDecalComponent* Decal : Decals) {
                if (Decal && Decal->GetFName() == TEXT("HoverPodDecal")) {
                    Effect.BodySwayDecalMID = Decal->CreateDynamicMaterialInstance();
                    break;
                }
            }
        }
    }
    if (UMaterialInstanceDynamic* DecalMID = Effect.BodySwayDecalMID.Get()) {
        Effect.BodySwayDecalPhase += DeltaTime * FMath::Lerp(Effect.BodySwayDecalStandSpeed, Effect.BodySwayDecalMoveSpeed, MoveAlpha);
        Effect.BodySwayDecalPhase = FMath::Fmod(Effect.BodySwayDecalPhase, 1000.f);
        DecalMID->SetScalarParameterValue(TEXT("PulsePhase"), Effect.BodySwayDecalPhase);
    }

}

// Execute step (22.12.2026, moved out unchanged): Single vertex turret: yaw toward the target (or back to front).
void UMassUnitVisualTweenProcessor::UpdateVertexTurret(FMassVisualEffectFragment& Effect, FMassUnitVisualFragment& Visual, const FTransform& EntityTransform, float DeltaTime, FMassEntityManager& EntityManager, const FMassActorFragment& ActorFragment, FMassEntityHandle TargetEntity)
{
	auto WriteInstanceCustomData = [&Visual](int32 Index, float Value) { WriteVisualInstanceCustomData(Visual, Index, Value); };
    bool bHasWantedYaw = false;
    float WantedYaw = 0.f;
    if (EntityManager.IsEntityActive(TargetEntity)) {
        if (const FTransformFragment* TargetXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity)) {
            FVector ToTarget = TargetXf->GetTransform().GetLocation() - EntityTransform.TransformPosition(Effect.VertexTurretPivot);
            ToTarget.Z = 0.f;
            if (ToTarget.SizeSquared() > 25.f) {
                WantedYaw = FMath::FindDeltaAngleDegrees(EntityTransform.GetRotation().Rotator().Yaw,
                    ToTarget.Rotation().Yaw + Effect.VertexTurretOffset);
                bHasWantedYaw = true;
            }
        }
    }
    else if (Effect.bVertexTurretReturnToFront) {
        bHasWantedYaw = true; // back to the front (0 degrees)
    }
    if (bHasWantedYaw) {
        float Alpha = 1.f;
        if (Effect.VertexTurretDuration > 0.f) {
            Alpha = FMath::Clamp(DeltaTime / Effect.VertexTurretDuration, 0.f, 1.f);
            if (!FMath::IsNearlyEqual(Effect.VertexTurretEaseExp, 1.f)) {
                Alpha = FMath::Pow(Alpha, Effect.VertexTurretEaseExp);
            }
        }
        Effect.VertexTurretYaw = FRotator::NormalizeAxis(Effect.VertexTurretYaw
            + FMath::FindDeltaAngleDegrees(Effect.VertexTurretYaw, WantedYaw) * Alpha);
    }
    if (CVarTurret3DDiag.GetValueOnGameThread() != 0) {
        const AActor* DiagActor = ActorFragment.Get();
        const float DiagNow = DiagActor && DiagActor->GetWorld() ? DiagActor->GetWorld()->GetTimeSeconds() : 0.f;
        if (DiagNow >= Effect.VertexTurretNextDiagTime) {
            Effect.VertexTurretNextDiagTime = DiagNow + 0.5f;
        }
    }
    // No target (and no bReturnToFrontWithoutTarget): hold the last angle (like the yaw chase).
    if (FMath::Abs(Effect.VertexTurretYaw - Effect.VertexTurretYawWritten) > 0.05f) {
        WriteInstanceCustomData(Effect.VertexTurretCustomDataIndex, Effect.VertexTurretYaw);
        Effect.VertexTurretYawWritten = Effect.VertexTurretYaw;
    }
    // The attack effect (Niagara_A, e.g. a flamethrower) belongs to the turret: while it is shown it keeps
    // its start offset, turned with the turret around the pivot. Relative to the root = actor space.
    if (const AMassUnitBase* TurretUnit = Cast<AMassUnitBase>(ActorFragment.Get())) {
        UNiagaraComponent* AttackEffect = TurretUnit->Niagara_A;
        if (AttackEffect && !AttackEffect->bHiddenInGame) {
            const FQuat TurretQuat(FVector::UpVector, FMath::DegreesToRadians(Effect.VertexTurretYaw));
            const FTransform& Start = TurretUnit->Niagara_A_Start_Transform;
            AttackEffect->SetRelativeLocationAndRotation(
                Effect.VertexTurretPivot + TurretQuat.RotateVector(Start.GetLocation() - Effect.VertexTurretPivot),
                TurretQuat * Start.GetRotation());
        }
    }

}

// Execute step (22.12.2026, moved out unchanged): Ball turrets (VertexTurrets3D): yaw + pitch per turret toward the aim point.
void UMassUnitVisualTweenProcessor::UpdateVertexTurrets3D(FMassVisualEffectFragment& Effect, FMassUnitVisualFragment& Visual, const FTransform& EntityTransform, float DeltaTime, FMassEntityManager& EntityManager, const FMassActorFragment& ActorFragment, FMassAgentCharacteristicsFragment& CharFragment, FMassEntityHandle TargetEntity)
{
	auto WriteInstanceCustomData = [&Visual](int32 Index, float Value) { WriteVisualInstanceCustomData(Visual, Index, Value); };
    const FMassAgentCharacteristicsFragment& OwnChar = CharFragment;
    FVector Origin = EntityTransform.GetLocation();
    Origin.Z = OwnChar.LastGroundLocation + (OwnChar.bIsFlying ? OwnChar.FlyHeight : OwnChar.CapsuleHeight);
    const FQuat HullRotation = EntityTransform.GetRotation();

    bool bHasAimTarget = false;
    bool bTargetFlying = false;
    FVector AimPoint = FVector::ZeroVector;
    if (EntityManager.IsEntityActive(TargetEntity)) {
        if (const FTransformFragment* TargetXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity)) {
            AimPoint = TargetXf->GetTransform().GetLocation();
            if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetEntity)) {
                bTargetFlying = TargetChar->bIsFlying;
                AimPoint.Z = TargetChar->LastGroundLocation + (TargetChar->bIsFlying ? TargetChar->FlyHeight : TargetChar->CapsuleHeight);
            }
            bHasAimTarget = true;
        }
    }
    // A cast that aims one turret at a point (AMassUnitBase::MulticastAimTurretsAt, e.g. Sovereign Strike).
    int32 OnlyTurret = INDEX_NONE;
    if (const AMassUnitBase* OverrideUnit = Cast<AMassUnitBase>(ActorFragment.Get());
        OverrideUnit && OverrideUnit->TurretAimOverrideTurret != INDEX_NONE && OverrideUnit->GetWorld()
        && OverrideUnit->GetWorld()->GetTimeSeconds() < OverrideUnit->TurretAimOverrideUntil) {
        AimPoint = OverrideUnit->TurretAimOverridePoint;
        bTargetFlying = false;
        bHasAimTarget = true;
        OnlyTurret = OverrideUnit->TurretAimOverrideTurret;
    }
    const bool bLiveTarget = bHasAimTarget;
    Effect.VertexTurrets3DClock += DeltaTime;
    if (bHasAimTarget) {
        Effect.VertexTurrets3DLastAimTime = Effect.VertexTurrets3DClock;
        Effect.VertexTurrets3DLastAimPoint = AimPoint;
        Effect.bVertexTurrets3DLastTargetFlying = bTargetFlying;
    }
    else if (Effect.VertexTurrets3DClock - Effect.VertexTurrets3DLastAimTime < Effect.VertexTurrets3DHoldAim) {
        AimPoint = Effect.VertexTurrets3DLastAimPoint;
        bTargetFlying = Effect.bVertexTurrets3DLastTargetFlying;
        bHasAimTarget = true;
    }

    if (Visual.VisualInstances.Num() > 0) {
        const FMassUnitVisualInstance& First = Visual.VisualInstances[0];
        if (First.TargetISM.Get() != Effect.VertexTurrets3DISM || First.InstanceIndex != Effect.VertexTurrets3DInstance) {
            Effect.VertexTurrets3DISM = First.TargetISM.Get();
            Effect.VertexTurrets3DInstance = First.InstanceIndex;
            for (int32 t = 0; t < Effect.NumVertexTurrets3D; ++t) {
                Effect.VertexTurret3DWritten[t] = FVector2f(-1000.f);
            }
        }
    }

    float Alpha = 1.f;
    if (Effect.VertexTurrets3DDuration > 0.f) {
        Alpha = FMath::Clamp(DeltaTime / Effect.VertexTurrets3DDuration, 0.f, 1.f);
    }
    // Swivelling engines (bPitchBySpeed): horizontal speed, smoothed like the drive value (~0.3 s), and
    // "in the air" = hull clearly above the ground (also while it sinks to land / rises after take-off).
    const FVector SpeedLocation = EntityTransform.GetLocation();
    if (DeltaTime > 0.f) {
        const float RawSpeed = Effect.VertexTurrets3DLastLocation.IsZero() ? 0.f
            : FVector::Dist2D(SpeedLocation, Effect.VertexTurrets3DLastLocation) / DeltaTime;
        Effect.VertexTurrets3DSpeed = FMath::FInterpTo(Effect.VertexTurrets3DSpeed, FMath::Min(RawSpeed, 5000.f), DeltaTime, 3.f);
    }
    Effect.VertexTurrets3DLastLocation = SpeedLocation;
    const bool bAirborne = SpeedLocation.Z - (OwnChar.LastGroundLocation + OwnChar.CapsuleHeight) > 40.f;
    uint8 AimMask = 0;
    for (int32 t = 0; t < Effect.NumVertexTurrets3D; ++t) {
        if (Effect.bVertexTurret3DSpeedPitch[t]) {
            const FVector3f& Drive = Effect.VertexTurret3DSpeedPitch[t];
            const float WantedPitch = bAirborne
                ? Drive.X * (1.f - FMath::Clamp(Effect.VertexTurrets3DSpeed / Drive.Y, 0.f, 1.f)) : 0.f;
            const float PitchAlpha = Drive.Z > 0.f ? FMath::Clamp(DeltaTime / Drive.Z, 0.f, 1.f) : 1.f;
            FVector2f& Angles = Effect.VertexTurret3DAngles[t];
            Angles.X = 0.f;
            Angles.Y += (WantedPitch - Angles.Y) * PitchAlpha;
            FVector2f& Written = Effect.VertexTurret3DWritten[t];
            if (FMath::Abs(Angles.X - Written.X) > 0.05f || FMath::Abs(Angles.Y - Written.Y) > 0.05f) {
                WriteInstanceCustomData(Effect.VertexTurrets3DFirstIndex + 2 * t, Angles.X);
                WriteInstanceCustomData(Effect.VertexTurrets3DFirstIndex + 2 * t + 1, Angles.Y);
                Written = Angles;
                // Attached components (engine flames) turn with the part: same order as the material
                // (pitch about Y, then yaw about Z) around the actor-space pivot.
                const FQuat TurnQuat = FRotator(Angles.Y, Angles.X, 0.f).Quaternion();
                const FVector& Pivot = Effect.VertexTurret3DPivot[t];
                for (int32 c = 0; c < Effect.NumVertexTurret3DComps[t]; ++c) {
                    if (USceneComponent* Comp = Effect.VertexTurret3DComps[t][c].Get()) {
                        const FVector& StartLoc = Effect.VertexTurret3DCompStartLoc[t][c];
                        Comp->SetRelativeLocationAndRotation(Pivot + TurnQuat.RotateVector(StartLoc - Pivot),
                            TurnQuat * Effect.VertexTurret3DCompStartRot[t][c].Quaternion());
                    }
                }
            }
            continue;
        }
        const EMassTurretTargetFilter Filter = static_cast<EMassTurretTargetFilter>(Effect.VertexTurret3DFilter[t]);
        const bool bMatches = bHasAimTarget && (OnlyTurret == INDEX_NONE ? (Filter == EMassTurretTargetFilter::Any
            || (Filter == EMassTurretTargetFilter::FlyingOnly) == bTargetFlying) : t == OnlyTurret);
        bool bHasWanted = false;
        FVector2f Wanted = FVector2f::ZeroVector;
        if (bMatches) {
            const FVector PivotWorld = Origin + HullRotation.RotateVector(Effect.VertexTurret3DPivot[t]);
            const FVector Local = HullRotation.UnrotateVector(AimPoint - PivotWorld);
            if (Local.SizeSquared() > 25.f) {
                const FVector2f& Limits = Effect.VertexTurret3DPitchLimits[t];
                Wanted.X = FMath::RadiansToDegrees(FMath::Atan2(Local.Y, Local.X));
                Wanted.Y = FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(Local.Z, Local.Size2D())), Limits.X, Limits.Y);
                bHasWanted = true;
                AimMask |= (1 << t);
            }
        }
        else if (Effect.bVertexTurrets3DReturnToFront) {
            bHasWanted = true;
        }
        FVector2f& Angles = Effect.VertexTurret3DAngles[t];
        if (bHasWanted) {
            Angles.X = FRotator::NormalizeAxis(Angles.X + FMath::FindDeltaAngleDegrees(Angles.X, Wanted.X) * Alpha);
            Angles.Y = Angles.Y + (Wanted.Y - Angles.Y) * Alpha;
        }
        FVector2f& Written = Effect.VertexTurret3DWritten[t];
        if (FMath::Abs(Angles.X - Written.X) > 0.05f || FMath::Abs(Angles.Y - Written.Y) > 0.05f) {
            WriteInstanceCustomData(Effect.VertexTurrets3DFirstIndex + 2 * t, Angles.X);
            WriteInstanceCustomData(Effect.VertexTurrets3DFirstIndex + 2 * t + 1, Angles.Y);
            Written = Angles;
        }
    }
    Effect.VertexTurrets3DAimMask = AimMask;
    if (CVarTurret3DDiag.GetValueOnGameThread() > 0 && Effect.VertexTurrets3DClock >= Effect.VertexTurrets3DNextDiagTime) {
        Effect.VertexTurrets3DNextDiagTime = Effect.VertexTurrets3DClock + 0.5f;
        const AActor* DiagActor = ActorFragment.Get();
    }

}

// Execute step (22.12.2026, moved out unchanged): Vertex aim: weapon pitch toward the target while attacking.
void UMassUnitVisualTweenProcessor::UpdateVertexAim(FMassVisualEffectFragment& Effect, FMassUnitVisualFragment& Visual, const FTransform& EntityTransform, float DeltaTime, FMassEntityManager& EntityManager, const FMassActorFragment& ActorFragment, FMassAgentCharacteristicsFragment& CharFragment, FMassEntityHandle TargetEntity, FMassExecutionContext& Context)
{
	auto WriteInstanceCustomData = [&Visual](int32 Index, float Value) { WriteVisualInstanceCustomData(Visual, Index, Value); };
    const FMassAgentCharacteristicsFragment& OwnChar = CharFragment;
    FVector Origin = EntityTransform.GetLocation();
    Origin.Z = OwnChar.LastGroundLocation + (OwnChar.bIsFlying ? OwnChar.FlyHeight : OwnChar.CapsuleHeight);
    const FQuat HullRotation = EntityTransform.GetRotation();
    const bool bAttackPose = !Effect.bVertexAimOnlyWhileAttacking
        || Context.DoesArchetypeHaveTag<FMassStateAttackTag>() || Context.DoesArchetypeHaveTag<FMassStatePauseTag>();

    bool bHasAimTarget = false;
    FVector AimPoint = FVector::ZeroVector;
    if (EntityManager.IsEntityActive(TargetEntity)) {
        if (const FTransformFragment* TargetXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity)) {
            AimPoint = TargetXf->GetTransform().GetLocation();
            if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetEntity)) {
                AimPoint.Z = TargetChar->LastGroundLocation + (TargetChar->bIsFlying ? TargetChar->FlyHeight : TargetChar->CapsuleHeight);
            }
            bHasAimTarget = true;
        }
    }
    const bool bLiveTarget = bHasAimTarget;
    Effect.VertexAimClock += DeltaTime;
    if (bHasAimTarget) {
        Effect.VertexAimLastTime = Effect.VertexAimClock;
        Effect.VertexAimLastPoint = AimPoint;
    }
    else if (Effect.VertexAimClock - Effect.VertexAimLastTime < Effect.VertexAimHold) {
        AimPoint = Effect.VertexAimLastPoint;
        bHasAimTarget = true;
    }

    float WantedPitch = 0.f;
    if (bHasAimTarget && bAttackPose) {
        const FVector PivotWorld = Origin + HullRotation.RotateVector(Effect.VertexAimPivot);
        const FVector ToTarget = AimPoint - PivotWorld;
        if (ToTarget.SizeSquared() > 25.f) {
            WantedPitch = FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(ToTarget.Z, ToTarget.Size2D())),
                Effect.VertexAimPitchLimits.X, Effect.VertexAimPitchLimits.Y);
        }
    }
    float Alpha = 1.f;
    if (Effect.VertexAimDuration > 0.f) {
        Alpha = FMath::Clamp(DeltaTime / Effect.VertexAimDuration, 0.f, 1.f);
    }
    Effect.VertexAimPitch += (WantedPitch - Effect.VertexAimPitch) * Alpha;

    if (Visual.VisualInstances.Num() > 0) {
        const FMassUnitVisualInstance& First = Visual.VisualInstances[0];
        if (First.TargetISM.Get() != Effect.VertexAimISM || First.InstanceIndex != Effect.VertexAimInstance) {
            Effect.VertexAimISM = First.TargetISM.Get();
            Effect.VertexAimInstance = First.InstanceIndex;
            Effect.VertexAimPitchWritten = -1000.f;
        }
    }
    if (FMath::Abs(Effect.VertexAimPitch - Effect.VertexAimPitchWritten) > 0.05f) {
        WriteInstanceCustomData(Effect.VertexAimCustomDataIndex, Effect.VertexAimPitch);
        Effect.VertexAimPitchWritten = Effect.VertexAimPitch;
    }
    if (CVarTurret3DDiag.GetValueOnGameThread() > 0 && Effect.VertexAimClock >= Effect.VertexAimNextDiagTime) {
        Effect.VertexAimNextDiagTime = Effect.VertexAimClock + 0.5f;
        const AActor* DiagActor = ActorFragment.Get();
    }

}

// Execute step (22.12.2026, moved out unchanged): Construction drone stages (scan, weld, orbit, despawn) of a construction unit.
void UMassUnitVisualTweenProcessor::UpdateConstructionDrone(FMassVisualEffectFragment& Effect, const FMassActorFragment& ActorFragment, FMassExecutionContext& Context)
{
    float DroneDeltaTime = Context.GetDeltaTimeSeconds();

    // Build progress (0..1) of this drone's construction site. Used to let the vertical scan
    // band follow the build front (buildings rise bottom-up) and to trigger the despawn.
    const AConstructionUnit* DroneCU = Cast<AConstructionUnit>(ActorFragment.Get());
    float DroneBuildProgress = 1.f;
    if (DroneCU && DroneCU->WorkArea && DroneCU->WorkArea->BuildTime > 0.f) {
        DroneBuildProgress = FMath::Clamp(DroneCU->WorkArea->CurrentBuildTime / DroneCU->WorkArea->BuildTime, 0.f, 1.f);
    }
    // Scan ceiling (max scan height) stepped by which THIRD of the build TIME we are in:
    //   first third  (0 .. 1/3)  -> Third1 * H
    //   second third (1/3 .. 2/3)-> Third2 * H
    //   last third   (2/3 .. 1)  -> Third3 * H
    // The Stage-3 bounce peak sits at this ceiling and oscillates downward toward SafeMin.
    float DroneCeilFrac = DroneThird3HeightFraction;
    if (bDroneFollowBuildProgress) {
        DroneCeilFrac = (DroneBuildProgress < (1.f / 3.f)) ? DroneThird1HeightFraction
                      : (DroneBuildProgress < (2.f / 3.f)) ? DroneThird2HeightFraction
                      :                                      DroneThird3HeightFraction;
    }
    const float DroneScanCeiling = FMath::Max(DroneTargetHeightMin, Effect.DroneBuildingHeight * DroneCeilFrac);

    // Stage Transition Log
    if (Effect.DroneStage != Effect.DroneLastStage) {
        Effect.DroneTimer = 0.f;
        Effect.DroneLastStage = Effect.DroneStage;
        if (Effect.DroneStage == 0) {
            Effect.DroneOffset = FVector(Effect.DroneOrbitRadius.X, 0.f, Effect.DroneSpawnHeight);
            Effect.DroneRotation = FRotator(Effect.DroneSpawnPitch, 0.f, 0.f).Quaternion();
            Effect.DroneVisualOffset = Effect.DroneOffset;
            Effect.DroneVisualRotation = Effect.DroneRotation;
            Effect.DroneCurrentAngle = 0.f;
        }
        else if (Effect.DroneStage == 3) {
            const float SafeMin = FMath::Max(DroneMinHeightAbs, Effect.DroneBuildingHeight * DroneMinHeightFraction);
            Effect.DroneBounceCycles   = FMath::FRandRange(DroneBounceCyclesMin, DroneBounceCyclesMax);
            Effect.DroneBounceDuration = FMath::FRandRange(DroneBounceDurationMin, DroneBounceDurationMax);

            // The bounce PEAK follows the build front (DroneScanCeiling, which rises with build
            // progress): up to the middle at mid-build, up to the top at the end. The drone
            // oscillates DOWNWARD from that peak toward SafeMin, scanning the just-built band.
            // Amplitude spans a fraction of [SafeMin, BuildFront]; base is set so peak == BuildFront.
            const float BuildFront = FMath::Max(SafeMin, DroneScanCeiling);
            const float Amp = FMath::FRandRange(DroneBounceAmplitudeMinFraction, DroneBounceAmplitudeMaxFraction) * (BuildFront - SafeMin);
            Effect.DroneBounceAmplitude  = Amp;
            Effect.DroneBounceBaseHeight = BuildFront - Amp;             // peak (base + Amp) == build front
            Effect.DroneTargetHeight     = Effect.DroneBounceBaseHeight; // settle at the bounce center
        }
    }

    switch (Effect.DroneStage) {
    case 0: // Spawn / Fly down
    {
        Effect.DroneOffset.Z = FMath::FInterpTo(Effect.DroneOffset.Z, Effect.DroneTargetHeight, DroneDeltaTime, Effect.DroneInterpSpeed);
        FRotator CurrentRot = Effect.DroneRotation.Rotator();
        CurrentRot.Pitch = FMath::FInterpTo(CurrentRot.Pitch, 90.f, DroneDeltaTime, Effect.DroneRotationSpeed);
        Effect.DroneRotation = CurrentRot.Quaternion();

        if (Effect.DroneTimer >= DroneFlyDownDuration) {
            Effect.DroneStage = 1;
            Effect.DroneTargetAngle = FMath::FRandRange(DroneOrbitAngleMin, DroneOrbitAngleMax);
        }
    }
    break;
    case 1: // Orbit
    {
        Effect.DroneCurrentAngle += Effect.DroneOrbitSpeed * DroneDeltaTime;
        float Rad = FMath::DegreesToRadians(Effect.DroneCurrentAngle);
        
        FVector TargetOffset = Effect.DroneOffset;
        TargetOffset.X = FMath::Cos(Rad) * Effect.DroneOrbitRadius.X;
        TargetOffset.Y = FMath::Sin(Rad) * Effect.DroneOrbitRadius.Y;
        
        // Use interpolation for smoother movement during orbit
        Effect.DroneOffset = FMath::VInterpTo(Effect.DroneOffset, TargetOffset, DroneDeltaTime, Effect.DroneInterpSpeed);

        // Compute world rotation relative to building
        // We want the drone to face "forward" in its orbit
        FRotator TargetRot = FRotator(0.f, Effect.DroneCurrentAngle + 90.f, 0.f);
        
        // DroneRotation is relative to Actor.
        Effect.DroneRotation = FMath::QInterpTo(Effect.DroneRotation, TargetRot.Quaternion(), DroneDeltaTime, Effect.DroneRotationSpeed);

        float EstimatedTime = Effect.DroneTargetAngle / Effect.DroneOrbitSpeed;
        if (Effect.DroneTimer >= EstimatedTime) {
            Effect.DroneStage = 2;
        }
    }
    break;
    case 2: // Focus
    {
        FVector Direction = -Effect.DroneOffset;
        Direction.Z = 0.f;
        FRotator TargetRot = Direction.Rotation();
        Effect.DroneRotation = FMath::QInterpTo(Effect.DroneRotation, TargetRot.Quaternion(), DroneDeltaTime, Effect.DroneRotationSpeed);

        if (Effect.DroneTimer >= DroneFocusDuration) {
            Effect.DroneStage = 3;
            // The scan height (bounce peak + settle) is derived from the build front on Stage-3 entry.
        }
    }
    break;
    case 3: // Vertical Move — bounce up/down a few times, then settle at a random height
    {
        const float SafeMinHeight = FMath::Max(DroneMinHeightAbs, Effect.DroneBuildingHeight * DroneMinHeightFraction);

        if (Effect.DroneTimer < Effect.DroneBounceDuration)
        {
            // Smooth sine bounce around the base height. Lowest point clamped above ground.
            const float Omega = 2.f * PI * Effect.DroneBounceCycles / FMath::Max(0.001f, Effect.DroneBounceDuration);
            const float BounceZ = Effect.DroneBounceBaseHeight + Effect.DroneBounceAmplitude * FMath::Sin(Omega * Effect.DroneTimer);
            Effect.DroneOffset.Z = FMath::Max(BounceZ, SafeMinHeight);
        }
        else
        {
            // Bounces finished: settle smoothly at the random target height (kept above ground).
            const float SettleZ = FMath::Max(Effect.DroneTargetHeight, SafeMinHeight);
            Effect.DroneOffset.Z = FMath::FInterpTo(Effect.DroneOffset.Z, SettleZ, DroneDeltaTime, Effect.DroneInterpSpeed);
        }

        FVector Direction = -Effect.DroneOffset;
        Direction.Z = 0.f;
        FRotator TargetRot = Direction.Rotation();
        Effect.DroneRotation = FMath::QInterpTo(Effect.DroneRotation, TargetRot.Quaternion(), DroneDeltaTime, Effect.DroneRotationSpeed);

        // Transition only after the bounces AND a short settle window. Near the end of the
        // build, DON'T start another reorient/orbit loop (Stage 4 -> 1): stay in the vertical
        // move (keep hovering over the site, "weiterlaufen") so the drone doesn't fly off on a
        // fresh orbit right before finishing — the autonomous despawn check below then lifts it
        // straight into Stage 5 once DroneDespawnBuildFraction is reached.
        if (Effect.DroneTimer >= Effect.DroneBounceDuration + DroneSettleWindow &&
            DroneBuildProgress < DroneSkipReorientBuildFraction) {
            Effect.DroneStage = 4;
        }
    }
    break;
    case 4: // Reorient
    {
        FRotator TargetRot = FRotator(0.f, Effect.DroneCurrentAngle + 90.f, 0.f);
        Effect.DroneRotation = FMath::QInterpTo(Effect.DroneRotation, TargetRot.Quaternion(), DroneDeltaTime, Effect.DroneRotationSpeed);

        if (Effect.DroneTimer >= DroneReorientDuration) {
            Effect.DroneStage = 1;
            Effect.DroneTargetAngle = FMath::FRandRange(DroneOrbitAngleMin, DroneOrbitAngleMax);
        }
    }
    break;
    case 5: // Despawn — rise upward and fly out of sight
    {
        // Interpolate toward a FIXED, high target Z so the remaining distance stays large and
        // the ascent keeps moving (recomputing a target just above the current Z would make
        // VInterpTo crawl). Speed / rise-height / duration are editable on the processor so the
        // exit can be tuned slower (DroneDespawnAscentSpeed) and started later
        // (DroneDespawnBuildFraction).
        const float DespawnTargetZ = Effect.DroneSpawnHeight + DroneDespawnRiseHeight; // far above the scene
        Effect.DroneOffset.Z = FMath::FInterpTo(Effect.DroneOffset.Z, DespawnTargetZ, DroneDeltaTime, DroneDespawnAscentSpeed);

        FRotator CurrentRot = Effect.DroneRotation.Rotator();
        CurrentRot.Pitch = FMath::FInterpTo(CurrentRot.Pitch, 90.f, DroneDeltaTime, Effect.DroneRotationSpeed + DroneDespawnPitchSpeedBonus);
        Effect.DroneRotation = CurrentRot.Quaternion();

        if (Effect.DroneTimer >= DroneDespawnDuration) {
            Effect.bDroneEnabled = false;
        }
    }
    break;
    }

    // Autonome Despawn Erkennung. This is the authoritative trigger for the VISIBLE fly-up
    // (Effect.DroneStage is never synced from the actor's Rep_DroneStage; CurrentBuildTime is
    // replicated so this runs on every machine). Raise DroneDespawnBuildFraction to make the
    // drone leave later.
    if (Effect.DroneStage < 5 && DroneCU && DroneCU->WorkArea && DroneCU->WorkArea->BuildTime > 0.f &&
        DroneBuildProgress > DroneDespawnBuildFraction) {
        Effect.DroneStage = 5;
    }

    // Interpolate visual representation to match the simulated authoritative state
    // This smooths out any jitter from replication or physics-sync
    if (Effect.DroneVisualOffset.IsZero()) {
        Effect.DroneVisualOffset = Effect.DroneOffset;
        Effect.DroneVisualRotation = Effect.DroneRotation;
    } else {
        Effect.DroneVisualOffset = FMath::VInterpTo(Effect.DroneVisualOffset, Effect.DroneOffset, DroneDeltaTime, Effect.DroneInterpSpeed);
        Effect.DroneVisualRotation = FMath::QInterpTo(Effect.DroneVisualRotation, Effect.DroneRotation, DroneDeltaTime, Effect.DroneRotationSpeed);
    }

    Effect.DroneTimer += DroneDeltaTime;

}

