// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Unit/PerformanceUnit.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "System/DamageNumberSubsystem.h"
#include "Actors/AreaDecalComponent.h"   // ground painting is exempt from the fog visibility push
#include "Characters/Unit/BuildingBase.h"

#include "Components/WidgetComponent.h"
#include "Components/CapsuleComponent.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Widgets/SquadHealthBar.h"
#include "Widgets/UnitTimerWidget.h"
#include "Components/SkeletalMeshComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "Subsystems/UnitVisualManager.h"
#include "Mass/MassActorBindingComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Hud/HUDBase.h"
#include "Engine/SkeletalMesh.h" // For USkeletalMesh
#include "Engine/SkeletalMeshLODSettings.h" // To access LOD settings
#include "Engine/SkinnedAssetCommon.h"
#include "EngineUtils.h"
#include <limits>

#include "Engine/World.h"              // For UWorld, GetWorld()
#include "GameFramework/Actor.h"         // For FActorSpawnParameters, SpawnActo
#include "Logging/LogMacros.h"
#include "NiagaraComponent.h"
#include "Components/AudioComponent.h"
#include "TimerManager.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Core/ViewportUtils.h"
#include "Components/DecalComponent.h"
#include "Materials/MaterialInstanceDynamic.h"

// Debug category for squad healthbar visibility
DEFINE_LOG_CATEGORY_STATIC(LogSquadHB, Log, All);

APerformanceUnit::APerformanceUnit(const FObjectInitializer& ObjectInitializer):Super(ObjectInitializer)
{
	if (RootComponent == nullptr) {
		RootComponent = ObjectInitializer.CreateDefaultSubobject<USceneComponent>(this, TEXT("Root"));
	}
}


void APerformanceUnit::UpdateWidgetPositions(const FVector& Location)
{
	CheckHealthBarVisibility();
	CheckTimerVisibility();
}

void APerformanceUnit::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	
	DOREPLIFETIME(APerformanceUnit, MeleeImpactVFX);
	DOREPLIFETIME(APerformanceUnit, MeleeImpactSound);
	DOREPLIFETIME(APerformanceUnit, ScaleImpactSound);
	DOREPLIFETIME(APerformanceUnit, ScaleImpactVFX);
	DOREPLIFETIME(APerformanceUnit, RotateImpactVFX);
	DOREPLIFETIME(APerformanceUnit, DeadSound);
	DOREPLIFETIME(APerformanceUnit, DeadVFX);
	DOREPLIFETIME(APerformanceUnit, DeadVFXArray);
	DOREPLIFETIME(APerformanceUnit, ScaleDeadSound);
	DOREPLIFETIME(APerformanceUnit, ScaleDeadVFX);
	DOREPLIFETIME(APerformanceUnit, DelayDeadSound);
	DOREPLIFETIME(APerformanceUnit, DelayDeadVFX);

	DOREPLIFETIME(APerformanceUnit, MeeleImpactVFXDelay);
	DOREPLIFETIME(APerformanceUnit, MeleeImpactSoundDelay);

	DOREPLIFETIME(APerformanceUnit, StopVisibilityTick);
	DOREPLIFETIME(APerformanceUnit, AbilityIndicatorVisibility);
	DOREPLIFETIME(APerformanceUnit, bIsInvisible);
	DOREPLIFETIME(APerformanceUnit, IsInitialized);

	
}

void APerformanceUnit::BeginPlay()
{
	SetCharacterVisibility(false);
	Super::BeginPlay();

	if (bForceWidgetPosition)
	{
		float CapsuleHalfHeight = 88.f;
		if (UCapsuleComponent* Capsule = GetCapsuleComponent())
		{
			CapsuleHalfHeight = Capsule->GetUnscaledCapsuleHalfHeight();
		}

		if (HealthWidgetComp)
		{
			HealthWidgetRelativeOffset = FVector(0.f, 0.f, CapsuleHalfHeight + HealthWidgetHeightOffset);
			HealthWidgetComp->SetRelativeLocation(HealthWidgetRelativeOffset);
		}

		if (TimerWidgetComp)
		{
			TimerWidgetRelativeOffset = FVector(0.f, 0.f, CapsuleHalfHeight + TimerWidgetHeightOffset);
			TimerWidgetComp->SetRelativeLocation(TimerWidgetRelativeOffset);
		}
	}
}

void APerformanceUnit::Destroyed()
{
	Super::Destroyed();
}

namespace
{
	/**
	 * The ground painting must never follow the fog.
	 *
	 * It writes into the runtime virtual texture and is meant to stay where it was painted;
	 * switching it with the fog made it blink under the building. AUnitBase::SetDeathVisualState
	 * spares the same two components for the same reason - this keeps both paths in agreement.
	 */
	static bool IsGroundPaintingComponent(const USceneComponent* Component)
	{
		return Component
			&& (Component->IsA<UAreaDecalComponent>() || Component->GetName().Contains(TEXT("RVTWriterMesh")));
	}
}

void APerformanceUnit::SetCharacterVisibility(bool desiredVisibility)
{
	// Blueprints ueber die Fog-Sichtbarkeit informieren - bei JEDEM Aufruf, nicht nur bei
	// Aenderung. Dieselbe Begruendung wie beim Neu-Setzen der Komponentensichtbarkeit im
	// UnitVisibilityProcessor: wer nur auf Aenderungen reagiert, verpasst alles, was den
	// ersten Push nicht miterlebt hat.
	//
	// Der konkrete Fehler der ersten Fassung: verglichen wurde gegen einen Startwert false.
	// Eine GEGNERISCHE Einheit, die im Nebel entsteht, ist von Anfang an unsichtbar - falsch
	// gleich falsch, das Ereignis feuerte nie, und ihr Anhaengsel behielt den Vorgabewert.
	// Sichtbar als Schatten, der durch den Nebel wandert.
	//
	// Wiederholen ist billig: im Blueprint wird nur ein bool gesetzt.
	// ...but not before the actor exists in full. Buildings are created with SpawnActorDeferred, and
	// a Blueprint's own components (UnitBlobShadow among them) are only built at FinishSpawning. A
	// push landing in that window ran the event graph against components that did not exist yet -
	// "Accessed None trying to read property UnitBlobShadow", hundreds of times per match.
	// IsActorInitialized() is true from PostInitializeComponents on, so BeginPlay's own first call
	// still gets through and the shadow is still off on the very first frame.
	if (IsActorInitialized())
	{
		OnFogVisibilityChanged(ComputeInherentVisibility());
	}

	UCapsuleComponent* Capsule = GetCapsuleComponent();

	if (Capsule)
	{
		// The ground painting hangs on the CAPSULE, not on the mesh: AreaDecal is attached to
		// CollisionCylinder, and the RVT writer mesh attaches to the decal's own parent - so this
		// one propagating call is what switched the texture painting on and off with the fog.
		// Walking the children by hand instead lets the painting stay put, exactly as
		// AUnitBase::SetDeathVisualState already spares it.
		Capsule->SetVisibility(desiredVisibility, false);

		for (USceneComponent* Child : Capsule->GetAttachChildren())
		{
			if (!Child) continue;
			if (IsGroundPaintingComponent(Child)) continue;

			Child->SetVisibility(desiredVisibility, true);
		}
	}
	
	USkeletalMeshComponent* SkelMesh = GetMesh();
	if (SkelMesh && bUseSkeletalMovement)
		{
			SkelMesh->SetVisibility(desiredVisibility, true);
			SkelMesh->bPauseAnims = !desiredVisibility;
		}

	if (!bUseSkeletalMovement)
	{
		// The unit itself is drawn as a pooled ISM instance, so the skeletal mesh must stay hidden -
		// but gear bolted onto its sockets (weapons, packs) are ordinary components on this actor.
		// The branch above is skipped for these units, so nothing ever propagated the fog state to
		// them and a socketed weapon kept hovering where the unit had vanished. Push it to the
		// children only, never to the skeletal mesh itself.
		if (SkelMesh)
		{
			for (USceneComponent* Child : SkelMesh->GetAttachChildren())
			{
				if (!Child) continue;

				if (IsGroundPaintingComponent(Child)) continue;

				Child->SetVisibility(desiredVisibility, true);
			}
		}

		UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>();
		if (VisualManager && MassActorBindingComponent)
		{
			FMassEntityHandle Entity = MassActorBindingComponent->GetEntityHandle();
			if (Entity.IsValid())
			{
				const bool bSichtbar = ComputeInherentVisibility();
				VisualManager->SetUnitVisualVisible(Entity, bSichtbar);
				// Schatten immer im Gleichschritt mit der gezeichneten Instanz - sonst bleibt er
				// im Nebel des Krieges oder nach dem Ausblenden als Fleck auf dem Boden liegen.
				SetzeBlobSchattenAktiv(bSichtbar);
			}
		}
	}
}


void APerformanceUnit::SetzeBlobSchattenAktiv(bool bAktiv)
{
	// Klasse ueber den Pfad suchen statt sie einzubinden - siehe Kommentar in der Kopfdatei.
	// FindObject findet sie nur, wenn das Modul bereits geladen ist; LoadObject holt sie sonst nach.
	static const TCHAR* KlassenPfad = TEXT("/Script/MaterialDrivenShadows.MaterialDrivenShadowComponent");
	static UClass* SchattenKlasse = nullptr;
	static bool bSuchteSchonMal = false;
	if (!bSuchteSchonMal)
	{
		bSuchteSchonMal = true;
		SchattenKlasse = FindObject<UClass>(nullptr, KlassenPfad);
		if (!SchattenKlasse)
		{
			SchattenKlasse = LoadObject<UClass>(nullptr, KlassenPfad);
		}
		UE_LOG(LogTemp, Log, TEXT("[BlobSchatten] MaterialDrivenShadowComponent %s"),
			SchattenKlasse ? TEXT("gefunden - Schatten werden mitgeschaltet")
			               : TEXT("NICHT gefunden - Plugin fehlt, Schatten bleiben unberuehrt"));
	}
	if (!SchattenKlasse)
	{
		return; // Plugin nicht vorhanden - nichts zu tun.
	}

	TArray<UActorComponent*> Schatten;
	GetComponents(SchattenKlasse, Schatten);
	for (UActorComponent* Komponente : Schatten)
	{
		if (!Komponente) continue;
		if (UFunction* Funktion = Komponente->FindFunction(FName(TEXT("SetShadowEnabled"))))
		{
			struct FParameter { bool bNewEnabled; };
			FParameter Parameter{ bAktiv };
			Komponente->ProcessEvent(Funktion, &Parameter);
		}
	}
}

void APerformanceUnit::HideMassVisualNow()
{
	SetActorHiddenInGame(true);

	// Der Schatten haengt nicht an der Actor-Sichtbarkeit, er muss ausdruecklich weg.
	SetzeBlobSchattenAktiv(false);

	if (USkeletalMeshComponent* SkelMesh = GetMesh())
	{
		SkelMesh->SetVisibility(false, true);
	}

	UWorld* World = GetWorld();
	UUnitVisualManager* VisualManager = World ? World->GetSubsystem<UUnitVisualManager>() : nullptr;
	if (VisualManager && MassActorBindingComponent)
	{
		const FMassEntityHandle Entity = MassActorBindingComponent->GetEntityHandle();
		if (Entity.IsValid())
		{
			VisualManager->SetUnitVisualVisible(Entity, false);
		}
	}
}

void APerformanceUnit::VisibilityTickFog()
{
	SetCharacterVisibility(ComputeLocalVisibility());
}


void APerformanceUnit::HandleSquadHealthBarVisibility()
{
	if (!HealthWidgetComp) return;

	// Eine Entscheidung, eine Stelle - siehe AMassUnitBase::ZeichnetHudDieHealthbars().
	if (HealthbarWidgetNachHudSchalten())
	{
		return;
	}

	// Use cached health bar widget pointer to avoid casting every tick
	if (!CachedHealthBarWidget)
	{
		CachedHealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		if (!CachedHealthBarWidget)
		{
			HealthWidgetComp->InitWidget();
			CachedHealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		}
	}

	const bool bFogAllows = (!EnableFog || IsVisibleEnemy || IsMyTeam);

	if (SquadId <= 0) return;

	// Determine owner among alive squadmates with same team
	AUnitBase* ThisAsUnit = Cast<AUnitBase>(this);
	AUnitBase* Best = nullptr;
	int32 BestIndex = TNumericLimits<int32>::Max();
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<AUnitBase> It(World); It; ++It)
		{
			AUnitBase* U = *It;
			if (!U || U->TeamId != TeamId || U->SquadId != SquadId) continue;
			if (U->GetUnitState() == UnitData::Dead) continue;
			int32 Index = U->UnitIndex;
			if (Index < 0) Index = INT_MAX - 1;
			if (!Best || Index < BestIndex)
			{
				Best = U;
				BestIndex = Index;
			}
		}
	}
	
	const bool bIsOwner = (ThisAsUnit && Best == ThisAsUnit);
	if (!bIsOwner)
	{
		if (UUserWidget* UW = HealthWidgetComp->GetUserWidgetObject())
		{
			UW->SetVisibility(ESlateVisibility::Collapsed);
		}
		HealthWidgetComp->SetVisibility(false);
		OpenHealthWidget = false;
		return;
	}

	{
		UUserWidget* ExistingUW = HealthWidgetComp->GetUserWidgetObject();
		const bool bNeedsSwitch = (!ExistingUW || !ExistingUW->IsA(USquadHealthBar::StaticClass()));
		if (bNeedsSwitch)
		{
			HealthWidgetComp->SetWidgetClass(USquadHealthBar::StaticClass());
			HealthWidgetComp->InitWidget();
			// Invalidate cache and re-cache after widget class switch
			CachedHealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		}
	}
	if (CachedHealthBarWidget)
	{
		if (CachedHealthBarWidget->GetOwnerActor() != ThisAsUnit)
		{
			CachedHealthBarWidget->SetOwnerActor(ThisAsUnit);
		}
	}

	if (!ZeichnetHudDieHealthbars())
	{
		SetzeHealthbarWidgetAktiv(true);
	}

	USquadHealthBar* SquadHB = Cast<USquadHealthBar>(CachedHealthBarWidget);
	if (SquadHB)
	{
		const bool bShouldShowSquad = IsOnViewport && bFogAllows && (SquadHB->bAlwaysShowSquadHealthbar || OpenHealthWidget || bShowLevelOnly);
		
		if (bShouldShowSquad)
		{
			CachedHealthBarWidget->SetVisibility(ESlateVisibility::Visible);
			CachedHealthBarWidget->bShowLevelOnly = bShowLevelOnly;
			CachedHealthBarWidget->UpdateWidget();
			if (!bUseSkeletalMovement)
			{
				FVector ALocation = GetMassActorLocation() + HealthWidgetRelativeOffset;
				HealthWidgetComp->SetWorldLocation(ALocation);
			}
		}
		else
		{
			CachedHealthBarWidget->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}

void APerformanceUnit::HandleStandardHealthBarVisibility()
{
	if (!HealthWidgetComp) return;

	// Eine Entscheidung, eine Stelle - siehe AMassUnitBase::ZeichnetHudDieHealthbars().
	if (HealthbarWidgetNachHudSchalten())
	{
		return;
	}

	// Use cached health bar widget pointer to avoid casting every tick
	if (!CachedHealthBarWidget)
	{
		CachedHealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		if (!CachedHealthBarWidget)
		{
			HealthWidgetComp->InitWidget();
			CachedHealthBarWidget = Cast<UUnitBaseHealthBar>(HealthWidgetComp->GetUserWidgetObject());
		}
	}
	if (!CachedHealthBarWidget)
	{
		return;
	}

	const bool bFogAllows = (!EnableFog || IsVisibleEnemy || IsMyTeam);

	const bool bShouldShow = IsOnViewport && (OpenHealthWidget || bShowLevelOnly) && bFogAllows;
	
	if (bShouldShow)
	{
		CachedHealthBarWidget->SetVisibility(ESlateVisibility::Visible);
		CachedHealthBarWidget->bShowLevelOnly = bShowLevelOnly;
		CachedHealthBarWidget->UpdateWidget();
	}
	else
	{
		CachedHealthBarWidget->SetVisibility(ESlateVisibility::Collapsed);
	}
}

void APerformanceUnit::CheckHealthBarVisibility()
{
	if (!HealthWidgetComp)
		return;

	if (SquadId > 0)
	{
		HandleSquadHealthBarVisibility();
		return;
	}

	HandleStandardHealthBarVisibility();
}


void APerformanceUnit::SpawnDamageIndicator_Implementation(const float Damage, FLinearColor HighColor, FLinearColor LowColor, float ColorOffset)
{
	// DIAGNOSE (20.09.2026, Umbau der Schadenszahlen): zaehlt, wieviele Zahlen ueberhaupt
	// entstehen. Ohne diese Zahl ist ein Vorher/Nachher-Vergleich wertlos - eine Messung, in der
	// der Pfad gar nicht laeuft, sieht aus wie eine schnelle Messung. Der Zaehler sitzt VOR dem
	// Nebelfilter-Zweig, damit beide Varianten dieselbe Last ausweisen.
	static int32 DamageNumberCount = 0;
	++DamageNumberCount;
	if ((DamageNumberCount % 100) == 0)
	{
		UE_LOG(LogTemp, Log, TEXT("[Schadenszahlen] %d Zahlen angefordert."), DamageNumberCount);
	}

	// NEBEL DES KRIEGES: unveraendert an dieser Stelle. Die Funktion ist ein NetMulticast, der
	// Filter wird also je Client ausgewertet - genau so soll es sein.
	if (IsOnViewport && (!EnableFog || IsVisibleEnemy || IsMyTeam))
	{
		if (Damage > 0)
		{
			// KEIN Aktor mehr je Treffer.
			//
			// Bis zum 20.09.2026 entstand hier je Schadenszahl ein AIndicatorActor mit einer
			// UWidgetComponent und eigenem Tick. Jetzt wandert die Zahl in einen Ringpuffer im
			// UDamageNumberSubsystem, und AHUDBase zeichnet einmal je Bild alle zusammen.
			if (const UWorld* World = GetWorld())
			{
				if (UDamageNumberSubsystem* Numbers = World->GetSubsystem<UDamageNumberSubsystem>())
				{
					Numbers->AddNumber(GetActorLocation(), Damage, HighColor, LowColor, ColorOffset);
				}
			}
		}
	}
}

void APerformanceUnit::ShowWorkAreaIfNoFog_Implementation(AWorkArea* WorkArea)
{
	if (WorkArea)
	{
		// Example condition checks: adapt these to your game logic
		if (!EnableFog || IsVisibleEnemy || IsMyTeam)
		{
			if (WorkArea->Mesh)
			{
				WorkArea->Mesh->SetHiddenInGame(false);

				if (WorkArea->IsNoBuildZone)
				{
					// Set a timer to call a lambda function after 5 seconds
					GetWorld()->GetTimerManager().SetTimer(WorkArea->HideWorkAreaTimerHandle, [WorkArea]()
					{
						if (WorkArea && WorkArea->Mesh)
						{
							WorkArea->Mesh->SetHiddenInGame(true);
						}
					}, 5.0f, false);
				}
			}
		}
	}
}

void APerformanceUnit::ShowAbilityIndicator_Implementation(AAbilityIndicator* AbilityIndicator)
{
	if (AbilityIndicator)
	{
		// Example condition checks: adapt these to your game logic
		if (IsMyTeam)
		{
			if (AbilityIndicator->IndicatorMesh)
			{
				AbilityIndicator->IndicatorMesh->SetHiddenInGame(false);
				AbilityIndicatorVisibility = true;
			}
		}
	}
}

void APerformanceUnit::HideAbilityIndicator_Implementation(AAbilityIndicator* AbilityIndicator)
{
	if (AbilityIndicator)
	{
		// Example condition checks: adapt these to your game logic
		if (IsMyTeam)
		{
			if (AbilityIndicator->IndicatorMesh)
			{
				AbilityIndicator->IndicatorMesh->SetHiddenInGame(true);
				AbilityIndicatorVisibility = false;
			}
		}
	}
}

bool APerformanceUnit::CanLocalPlayerPerceiveEffect(const FVector& Location) const
{
	// Fog: the CURRENT reveal, not IsVisibleEnemy - that one never drops for immobile units (buildings,
	// cocoons) once they were seen, or after the FoW cheat was toggled, so their production and
	// construction sounds kept playing from deep inside the fog.
	if (EnableFog && !IsMyTeam && !IsRevealedByFogNow)
	{
		return false;
	}
	return RTSViewportUtils::IsLocationNearLocalViewport(this, Location, EffectViewportMargin);
}

void APerformanceUnit::MulticastShowRangeRing_Implementation(UMaterialInterface* Material, FVector Location, float Radius, float Lifetime, FLinearColor Color)
{
	if (!Material || Radius <= 0.f || GetNetMode() == NM_DedicatedServer || !CanLocalPlayerPerceiveEffect(Location))
	{
		return;
	}
	const float Life = FMath::Max(0.2f, Lifetime);
	// Projected straight down; X is the depth of the projection box.
	if (UDecalComponent* Decal = UGameplayStatics::SpawnDecalAtLocation(this, Material, FVector(600.f, Radius, Radius), Location, FRotator(-90.f, 0.f, 0.f), 0.f))
	{
		if (UMaterialInstanceDynamic* MID = Decal->CreateDynamicMaterialInstance())
		{
			MID->SetVectorParameterValue(TEXT("Color"), Color);
		}
		Decal->SetFadeScreenSize(0.f);
		Decal->SetFadeOut(Life * 0.6f, Life * 0.4f, true);
	}
}

void APerformanceUnit::PlayFogAwareSound(USoundBase* Sound, FVector Location, float VolumeMultiplier, float PitchMultiplier)
{
	if (!Sound || !CanLocalPlayerPerceiveEffect(Location))
	{
		return;
	}

	float Multiplier = VolumeMultiplier;
	if (UGameInstance* GI = GetGameInstance())
	{
		if (AControllerBase* ControllerBase = Cast<AControllerBase>(GI->GetFirstLocalPlayerController()))
		{
			Multiplier *= ControllerBase->GetSoundMultiplier();
		}
	}
	UGameplayStatics::PlaySoundAtLocation(this, Sound, Location, Multiplier, PitchMultiplier);
}

void APerformanceUnit::FireEffects_Implementation(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, float EffectDelay, float SoundDelay, int32 ID)
{
    FireEffectsInternal(ImpactVFX, ImpactSound, ScaleVFX, ScaleSound, EffectDelay, SoundDelay, ID, 0.f);
}

void APerformanceUnit::CapNiagaraDuration(UNiagaraComponent* NiagaraComp, float Seconds)
{
    UWorld* World = NiagaraComp ? NiagaraComp->GetWorld() : nullptr;
    if (!World || Seconds <= 0.f)
    {
        return;
    }
    // Deactivate, not DeactivateImmediate: the system stops spawning and the particles alive finish, then the
    // auto-destroy component removes itself. Bound to the component, so a destroyed component just drops the timer.
    FTimerHandle Handle;
    World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(NiagaraComp, [NiagaraComp]()
    {
        NiagaraComp->Deactivate();
    }), Seconds, false);
}

void APerformanceUnit::FireEffectsInternal(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, float EffectDelay, float SoundDelay, int32 ID, float VFXMaxDuration)
{
    if (CanLocalPlayerPerceiveEffect(GetMassActorLocation()))
    {
        UWorld* World = GetWorld();
        if (!World)
        {
            return;
        }

        // Create a weak pointer to `this` to be safely used in the lambdas.
        TWeakObjectPtr<APerformanceUnit> WeakThis = this;

        // Spawn the Niagara visual effect
        if (ImpactVFX)
        {
            if (EffectDelay > 0.f)
            {
                FTimerHandle VisualEffectTimerHandle;
                World->GetTimerManager().SetTimer(
                    VisualEffectTimerHandle,
                    FTimerDelegate::CreateLambda([WeakThis, ImpactVFX, ScaleVFX, ID, VFXMaxDuration]()
                    {
                        if (APerformanceUnit* Unit = WeakThis.Get())
                        {
                            FVector Location = Unit->GetMassActorLocation();
                            FRotator Rotation = Unit->GetMassActorRotation();
                            if (UNiagaraComponent* NiagaraComp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(Unit->GetWorld(), ImpactVFX, Location, Rotation, ScaleVFX))
                            {
                                ALevelVFXSettingsActor::ApplyToNiagaraComponent(NiagaraComp);
                                Unit->ActiveNiagara.Add(FActiveNiagaraEffect(NiagaraComp, ID));
                                CapNiagaraDuration(NiagaraComp, VFXMaxDuration);
                            }
                        }
                    }),
                    EffectDelay,
                    false
                );
                PendingEffectTimers.Add(VisualEffectTimerHandle);
            }
            else
            {
                if (UNiagaraComponent* NiagaraComp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(GetWorld(), ImpactVFX, GetMassActorLocation(), GetActorRotation(), ScaleVFX))
                {
                    ALevelVFXSettingsActor::ApplyToNiagaraComponent(NiagaraComp);
                    ActiveNiagara.Add(FActiveNiagaraEffect(NiagaraComp, ID));
                    CapNiagaraDuration(NiagaraComp, VFXMaxDuration);
                }
            }
        }

        // Play the impact sound
        if (ImpactSound)
        {
            if (SoundDelay > 0.f)
            {
                FTimerHandle SoundTimerHandle;
                World->GetTimerManager().SetTimer(
                    SoundTimerHandle,
                    FTimerDelegate::CreateLambda([WeakThis, ImpactSound, ScaleSound]()
                    {
                        if (APerformanceUnit* Unit = WeakThis.Get())
                        {
                            FVector Location = Unit->GetMassActorLocation();
                            FRotator Rotation = Unit->GetMassActorRotation();

                            float Multiplier = ScaleSound;
                            if (UGameInstance* GI = Unit->GetGameInstance())
                            {
                                if (APlayerController* PC = GI->GetFirstLocalPlayerController())
                                {
                                    if (AControllerBase* ControllerBase = Cast<AControllerBase>(PC))
                                    {
                                        Multiplier *= ControllerBase->GetSoundMultiplier();
                                    }
                                }
                            }

                            if (UAudioComponent* AudioComp = UGameplayStatics::SpawnSoundAtLocation(Unit->GetWorld(), ImpactSound, Location, Rotation, Multiplier))
                            {
                                Unit->ActiveAudio.Add(AudioComp);
                            }
                        }
                    }),
                    SoundDelay,
                    false
                );
                PendingEffectTimers.Add(SoundTimerHandle);
            }
            else
            {
                float Multiplier = ScaleSound;
                if (UGameInstance* GI = GetGameInstance())
                {
                    if (APlayerController* PC = GI->GetFirstLocalPlayerController())
                    {
                        if (AControllerBase* ControllerBase = Cast<AControllerBase>(PC))
                        {
                            Multiplier *= ControllerBase->GetSoundMultiplier();
                        }
                    }
                }

                if (UAudioComponent* AudioComp = UGameplayStatics::SpawnSoundAtLocation(GetWorld(), ImpactSound, GetMassActorLocation(), GetActorRotation(), Multiplier))
                {
                    ActiveAudio.Add(AudioComp);
                }
            }
        }
    }
}

void APerformanceUnit::FireEffectsAtLocation_Implementation(UNiagaraSystem* ImpactVFX, USoundBase* ImpactSound, FVector ScaleVFX, float ScaleSound, const FVector Location, float KillDelay, FRotator Rotation, float EffectDelay, float SoundDelay, int32 ID)
{
    // Unlike FireEffects, this spawns AT Location, not on this unit - and the two can be a full
    // screen apart (artillery, a Mass projectile that flew off-camera, a melee hit at arm's reach
    // from a shooter standing just past the edge). For an IMPACT only the impact point counts:
    // that is where the burst is drawn and where the bang belongs. This unit is merely the RPC
    // carrier and the fog authority, NOT the anchor - so its IsOnViewport is deliberately NOT part
    // of this term. The old gate used it alone and was wrong in both directions: it dropped impacts
    // the player was looking straight at whenever the shooter stood off-screen, and it played
    // impacts a screen away whenever the shooter happened to be visible.
    // The fog half of the gate DOES stay anchored to the unit: fog asks "can the local player see
    // who fired", which is a property of the shooter, not of the point that got hit.
    // Viewport test with the world margin (EffectViewportMargin) at the impact point, fog test on the
    // shooter's CURRENT reveal - see CanLocalPlayerPerceiveEffect.
    if (CanLocalPlayerPerceiveEffect(Location))
    {
        UWorld* World = GetWorld();
        if (!World)
        {
            return;
        }

        TWeakObjectPtr<APerformanceUnit> WeakThis = this;

        // Spawn the Niagara visual effect
        if (ImpactVFX)
        {
            auto SpawnNiagara = [World, WeakThis, ImpactVFX, Location, Rotation, ScaleVFX, KillDelay, ID]()
            {
                if (APerformanceUnit* Unit = WeakThis.Get())
                {
                    if (UNiagaraComponent* NiagaraComp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(World, ImpactVFX, Location, Rotation, ScaleVFX))
                    {
                        ALevelVFXSettingsActor::ApplyToNiagaraComponent(NiagaraComp);
                        Unit->ActiveNiagara.Add(FActiveNiagaraEffect(NiagaraComp, ID));

                        if (KillDelay > 0.0f)
                        {
                            TWeakObjectPtr<UNiagaraComponent> WeakNiagaraComp = NiagaraComp;
                            FTimerHandle TimerHandle;
                            World->GetTimerManager().SetTimer(TimerHandle, FTimerDelegate::CreateLambda([WeakNiagaraComp]()
                            {
                                if (UNiagaraComponent* NC = WeakNiagaraComp.Get())
                                {
                                    NC->Deactivate();
                                    NC->DestroyComponent();
                                }
                            }), KillDelay, false);
                            Unit->PendingEffectTimers.Add(TimerHandle);
                        }
                    }
                }
            };

            if (EffectDelay > 0.f)
            {
                FTimerHandle VisualEffectTimerHandle;
                World->GetTimerManager().SetTimer(VisualEffectTimerHandle, FTimerDelegate::CreateLambda(SpawnNiagara), EffectDelay, false);
                PendingEffectTimers.Add(VisualEffectTimerHandle);
            }
            else
            {
                SpawnNiagara();
            }
        }

        // Spawn the sound effect
        if (ImpactSound)
        {
            auto SpawnSound = [World, WeakThis, ImpactSound, Location, Rotation, ScaleSound, KillDelay]()
            {
                if (APerformanceUnit* Unit = WeakThis.Get())
                {
                    float Multiplier = ScaleSound;
                    if (UGameInstance* GI = World->GetGameInstance())
                    {
                        if (APlayerController* PC = GI->GetFirstLocalPlayerController())
                        {
                            if (AControllerBase* ControllerBase = Cast<AControllerBase>(PC))
                            {
                                Multiplier *= ControllerBase->GetSoundMultiplier();
                            }
                        }
                    }

                    if (UAudioComponent* AudioComp = UGameplayStatics::SpawnSoundAtLocation(World, ImpactSound, Location, Rotation, Multiplier))
                    {
                        Unit->ActiveAudio.Add(AudioComp);

                        if (KillDelay > 0.0f)
                        {
                            TWeakObjectPtr<UAudioComponent> WeakAudioComp = AudioComp;
                            FTimerHandle TimerHandle;
                            World->GetTimerManager().SetTimer(TimerHandle, FTimerDelegate::CreateLambda([WeakAudioComp]()
                            {
                                if (UAudioComponent* AC = WeakAudioComp.Get())
                                {
                                    AC->Stop();
                                    AC->DestroyComponent();
                                }
                            }), KillDelay, false);
                            Unit->PendingEffectTimers.Add(TimerHandle);
                        }
                    }
                }
            };

            if (SoundDelay > 0.f)
            {
                FTimerHandle SoundTimerHandle;
                World->GetTimerManager().SetTimer(SoundTimerHandle, FTimerDelegate::CreateLambda(SpawnSound), SoundDelay, false);
                PendingEffectTimers.Add(SoundTimerHandle);
            }
            else
            {
                SpawnSound();
            }
        }
    }
}

void APerformanceUnit::CheckTimerVisibility()
{
	if (!TimerWidgetComp) return;

	// Use cached timer widget pointer to avoid casting every tick
	if (!CachedTimerWidget)
	{
		CachedTimerWidget = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject());
	}

	if (CachedTimerWidget)
	{
		if (IsOnViewport && IsMyTeam)
		{
			CachedTimerWidget->SetVisibility(ESlateVisibility::Visible);
			TimerUpdateTriggered = true;
		}
		else
		{
			CachedTimerWidget->SetVisibility(ESlateVisibility::Collapsed);
			TimerUpdateTriggered = false;
		}
	}
}


void APerformanceUnit::SetEnemyVisibility(AActor* DetectingActor, bool bVisible)
{
	// Do nothing for own team or if state already matches
	if (IsMyTeam) return;
	if (IsVisibleEnemy == bVisible) return;

	// DetectingActor may be null/not replicated yet on some clients; guard before use
	if (DetectingActor == nullptr || !DetectingActor->IsValidLowLevelFast())
	{
		return;
	}

	int32 DetectorTeamId = -1;
	if (AUnitBase* Unit = Cast<AUnitBase>(DetectingActor))
	{
		DetectorTeamId = Unit->TeamId;
	}

	if (DetectorTeamId == -1) return;
	
	UWorld* World = GetWorld();
	if (!World) return;  // Safety check

	// Ensure we have a controller reference and cast safely
	ACustomControllerBase* MyController = nullptr;
	if (OwningPlayerController)
	{
		MyController = Cast<ACustomControllerBase>(OwningPlayerController);
	}
	else
	{
		if (APlayerController* PlayerController = World->GetFirstPlayerController())
		{
			OwningPlayerController = PlayerController;
			MyController = Cast<ACustomControllerBase>(OwningPlayerController);
		}
	}

	if (MyController && MyController->IsValidLowLevelFast())
	{
		if (MyController->AlliedTeamsMask & (1LL << DetectorTeamId))
		{
			IsVisibleEnemy = bVisible;
		}
	}
}


ENetMode APerformanceUnit::GetUnitNetMode() const
{
	if (NetModeOverride != 255)
	{
		return (ENetMode)NetModeOverride;
	}
	return GetNetMode();
}

bool APerformanceUnit::ComputeInherentVisibility() const
{
	if (!IsInitialized)
	{
		return false;
	}

	// Wer den ACTOR versteckt, will die Einheit nicht sehen - auch dann nicht, wenn sie ueber
	// eine gepoolte ISM-Instanz gezeichnet wird. SetActorHiddenInGame erreicht diese Instanz
	// naemlich NICHT: sie haengt am UnitVisualISMManagerActor, nicht an der Einheit.
	//
	// Gemeldet am 08.09.2026: waehrend einer Replay-Wiedergabe blieb die komplette lebende
	// Armee sichtbar, obwohl UReplayPlaybackSubsystem alle Einheiten ueber
	// SetActorHiddenInGame ausgeblendet hatte - Spiel und Replay liefen uebereinander.
	// Seit der Umstellung auf ISM/Vertexanimation ist die Actor-Sichtbarkeit eben nicht mehr
	// das, was man sieht. Ueber diesen Weg wirkt sie wieder, und zwar fuer JEDEN Aufrufer.
	if (IsHidden())
	{
		return false;
	}

	if (bIsInvisible && !IsMyTeam)
	{
		return false;
	}

	const bool bResult = (!EnableFog || IsVisibleEnemy || IsMyTeam);
	
	return bResult;
}

bool APerformanceUnit::IsHiddenForReplay() const
{
	// Bewusst OHNE Nebel und OHNE Viewport-Keulung - siehe Kopfkommentar im Header.
	if (!IsInitialized)
	{
		return true;
	}
	if (IsHidden())
	{
		return true;
	}
	if (bIsInvisible && !IsMyTeam)
	{
		return true;
	}
	return false;
}

bool APerformanceUnit::ComputeLocalVisibility() const
{
	const bool bInherent = ComputeInherentVisibility();

	// Viewport culling is a LOCAL rendering optimization: hide units the local camera
	// can't see. Apply it on every machine that actually renders a local view
	// (Standalone, Listen-server host, Client) and skip it only on a Dedicated server,
	// which has no local viewport (and where UUnitVisibilityProcessor never computes
	// bIsOnViewport, so the flag would be a meaningless default).
	//
	// This stays replication-safe: the only REPLICATED visibility flag
	// (FMassVisualEffectFragment::bForceHidden) is driven by ComputeInherentVisibility()
	// via SetUnitVisualVisible(), never by this function -- so a host's camera can never
	// hide units on remote clients through here.
	const ENetMode CurrentNetMode = GetUnitNetMode();
	if (CurrentNetMode == NM_DedicatedServer)
	{
		return bInherent;
	}

	const bool bResult = IsOnViewport && bInherent;

	return bResult;
}

void APerformanceUnit::StopNiagaraComponent(UNiagaraComponent* NC, float FadeTime)
{
    if (!NC) return;
    UWorld* World = GetWorld();
    if (FadeTime > 0.f && World)
    {
        NC->Deactivate();
        FVector InitialScale = NC->GetRelativeScale3D();
        TWeakObjectPtr<UNiagaraComponent> WeakNC = NC;
        const float Delays[] = { 0.25f, 0.50f, 0.75f, 0.98f };
        const float Multipliers[] = { 0.75f, 0.50f, 0.25f, 0.0f };

        for (int32 Step = 0; Step < 4; ++Step)
        {
            FTimerHandle H;
            World->GetTimerManager().SetTimer(H, FTimerDelegate::CreateLambda([WeakNC, InitialScale, M = Multipliers[Step]]()
            {
                if (UNiagaraComponent* C = WeakNC.Get())
                {
                    C->SetRelativeScale3D(InitialScale * M);
                }
            }), FadeTime * Delays[Step], false);
            PendingEffectTimers.Add(H);
        }

        FTimerHandle DestroyHandle;
        World->GetTimerManager().SetTimer(DestroyHandle, FTimerDelegate::CreateLambda([WeakNC]()
        {
            if (UNiagaraComponent* C = WeakNC.Get())
            {
                C->DeactivateImmediate();
                C->DestroyComponent();
            }
        }), FadeTime + 0.01f, false);
        PendingEffectTimers.Add(DestroyHandle);
    }
    else
    {
        NC->DeactivateImmediate();
        NC->DestroyComponent();
    }
}

void APerformanceUnit::StopAudioComponent(UAudioComponent* AC, bool bFade, float FadeTime)
{
    if (!AC) return;
    if (bFade && FadeTime > 0.f)
    {
        AC->FadeOut(FadeTime, 0.f);
        if (UWorld* World = GetWorld())
        {
            TWeakObjectPtr<UAudioComponent> WeakAC = AC;
            FTimerHandle DestroyHandle;
            World->GetTimerManager().SetTimer(DestroyHandle, FTimerDelegate::CreateLambda([WeakAC]()
            {
                if (UAudioComponent* SafeAC = WeakAC.Get())
                {
                    SafeAC->Stop();
                    SafeAC->DestroyComponent();
                }
            }), FadeTime + 0.01f, false);
            PendingEffectTimers.Add(DestroyHandle);
        }
    }
    else
    {
        AC->Stop();
        AC->DestroyComponent();
    }
}

void APerformanceUnit::StopNiagaraByID_Implementation(int32 ID, float FadeTime)
{
    for (int32 i = ActiveNiagara.Num() - 1; i >= 0; --i)
    {
        if (ActiveNiagara[i].Id == ID)
        {
            if (UNiagaraComponent* NC = ActiveNiagara[i].Component.Get())
            {
                StopNiagaraComponent(NC, FadeTime);
            }
            ActiveNiagara.RemoveAt(i);
        }
    }
}

void APerformanceUnit::StopAllEffects_Implementation(bool bFadeAudio, float FadeTime)
{
    UWorld* World = GetWorld();
    if (World)
    {
        for (FTimerHandle& H : PendingEffectTimers)
        {
            World->GetTimerManager().ClearTimer(H);
        }
    }
    PendingEffectTimers.Empty();

    // Stop and destroy VFX
    for (int32 i = ActiveNiagara.Num() - 1; i >= 0; --i)
    {
        if (UNiagaraComponent* NC = ActiveNiagara[i].Component.Get())
        {
            StopNiagaraComponent(NC, FadeTime);
        }
    }
    ActiveNiagara.Empty();

    // Stop and destroy SFX
    for (int32 i = ActiveAudio.Num() - 1; i >= 0; --i)
    {
        if (UAudioComponent* AC = ActiveAudio[i].Get())
        {
            StopAudioComponent(AC, bFadeAudio, FadeTime);
        }
    }
    ActiveAudio.Empty();
}

