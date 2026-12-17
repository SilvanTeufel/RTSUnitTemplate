// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Characters/Unit/ConstructionUnit.h"
#include "Net/UnrealNetwork.h"
#include "Actors/WorkArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "Core/RTSDateiMessung.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "NiagaraComponent.h"
#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Core/CollisionUtils.h"
#include "GameFramework/Actor.h"
#include "Core/UnitData.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Engine/World.h"

AConstructionUnit::AConstructionUnit(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Name = TEXT("ConstructionSite");
	// Likely stationary
	CanMove = false;
	bIsConstructionUnit = true;
	PrimaryActorTick.bCanEverTick = false;
}

void AConstructionUnit::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AConstructionUnit, Worker);
	DOREPLIFETIME(AConstructionUnit, WorkArea);
	DOREPLIFETIME(AConstructionUnit, bIndicatorFootprintUseBox);
	DOREPLIFETIME(AConstructionUnit, IndicatorFootprintBoxExtent);
	DOREPLIFETIME(AConstructionUnit, IndicatorFootprintCapsuleRadius);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationOffsetA);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationOffsetB);
	DOREPLIFETIME(AConstructionUnit, Rep_VE_OscillationCyclesPerSecond);
	DOREPLIFETIME(AConstructionUnit, DroneBehavior);
	DOREPLIFETIME(AConstructionUnit, SiteBuildingClass);
	DOREPLIFETIME(AConstructionUnit, SiteLocation);
}

UClass* AConstructionUnit::GetSiteBuildingClass() const
{
	if (SiteBuildingClass)
	{
		return SiteBuildingClass.Get();
	}
	return IsValid(WorkArea) ? WorkArea->BuildingClass.Get() : nullptr;
}

FVector AConstructionUnit::GetSiteLocation() const
{
	if (SiteBuildingClass)
	{
		return SiteLocation;
	}
	return IsValid(WorkArea) ? WorkArea->GetActorLocation() : GetActorLocation();
}

void AConstructionUnit::BeginPlay()
{
	Super::BeginPlay();


	// Und KEIN Loch im Navigationsnetz waehrend des Baus.
	//
	// Die projekteigene Kennung CanManipulateNavMesh steht auf der ConstructionUnit auf false, sie
	// ruft also Multicast_RegisterBuildingAsObstacle nicht auf. Das genuegt aber nicht: in Unreal
	// traegt JEDE Primitivkomponente mit Kollision sich ins Navigations-Octree ein, solange
	// bCanEverAffectNavigation gesetzt ist - und das ist die Vorgabe. Die ConstructionUnit stanzt
	// deshalb trotzdem ein Loch, sichtbar als DirtyArea in dem Moment, in dem sie erscheint.
	//
	// Genau dieses Loch sperrt die Arbeiter aus: sie sollen ja AUF die Baustelle, und die Wegfindung
	// fuehrt sie darum herum. Waehrend des Baus darf hier nichts gecarvt werden; das fertige Gebaeude
	// uebernimmt das anschliessend selbst.
	TInlineComponentArray<UPrimitiveComponent*> Primitive(this);
	for (UPrimitiveComponent* Komponente : Primitive)
	{
		if (Komponente && Komponente->CanEverAffectNavigation())
		{
			Komponente->SetCanEverAffectNavigation(false);
		}
	}
	// Keine physische Sperre fuer Einheiten - das Umlaufen regelt das Navigationsnetz.
	//
	// ECC_Visibility muss dagegen BLOCKEN: der Bauplatz-Klick wird ueber diesen Kanal ermittelt
	// (CustomControllerBase -> CheckClickOnWorkArea). Ohne Sperre ging die Spur senkrecht durch den
	// Bauplatzhalter hindurch und traf die Landschaft; die Aufloesung fand keine WorkArea, und weil
	// CheckClickOnWorkArea ganz oben schon StopWorkOnSelectedUnit() ruft, blieben die angeklickten
	// Arbeiter mit einem blossen Laufbefehl vor der Baustelle stehen.
	if (UCapsuleComponent* Kapsel = GetCapsuleComponent())
	{
		Kapsel->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		Kapsel->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		Kapsel->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	}

	OpenHealthWidget = true;
	bShowLevelOnly = false;
}

void AConstructionUnit::SetCharacterVisibility(bool desiredVisibility)
{
	Super::SetCharacterVisibility(desiredVisibility);
	if (WorkArea != nullptr && WorkArea->Mesh != nullptr)
	{
		WorkArea->Mesh->SetHiddenInGame(!desiredVisibility);
	}
}

void AConstructionUnit::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Was the site selected, its building takes over the selection once it appears - on every machine
	// with a local player (the server's own handover only reaches the host).
	if (EndPlayReason == EEndPlayReason::Destroyed && GetWorld())
	{
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (AControllerBase* PC = Cast<AControllerBase>(It->Get()); PC && PC->IsLocalController())
			{
				PC->RememberFinishedConstruction(this);
			}
		}
	}

	// Baustelle weg (fertig oder abgebrochen): der Wirt rechnet seine Bau-Ability neu.
	// Ohne Blick auf WorkArea: das ist beim Abraeumen oft schon weg (GC nach DestroyAfterBuild,
	// oder vom Dead-Signal genullt) - dann blieb die Ability fuer immer gesperrt. Ohne
	// EnergyWallClass tut der Aufruf ohnehin nichts.
	// Extensions without energy walls (Bunker turret) go the same way since 14.12.2026: RefreshExtensionBuildAbility.
	if (ABuildingBase* Wirt = Cast<ABuildingBase>(Worker))
	{
		Wirt->RefreshExtensionBuildAbility();
	}
	Super::EndPlay(EndPlayReason);
}

namespace
{
	// AABB half-extents of a yaw-rotated rectangle: exact for cardinal (90-degree) deltas,
	// mildly conservative in between.
	FVector2D RotatedAABBExtents2D(const FVector2D& Extents, float YawDeg)
	{
		const float Rad = FMath::DegreesToRadians(YawDeg);
		const float C = FMath::Abs(FMath::Cos(Rad));
		const float S = FMath::Abs(FMath::Sin(Rad));
		return FVector2D(C * Extents.X + S * Extents.Y, S * Extents.X + C * Extents.Y);
	}
}

void AConstructionUnit::SeedIndicatorFootprint(const AWorkArea* InWorkArea)
{
	bIndicatorFootprintUseBox = false;
	IndicatorFootprintBoxExtent = FVector::ZeroVector;
	IndicatorFootprintCapsuleRadius = 0.f;

	if (!InWorkArea)
	{
		return;
	}
	SiteBuildingClass = InWorkArea->BuildingClass;
	SiteLocation = InWorkArea->GetActorLocation();

	// The HUD rotates the indicator by THIS unit's actor rotation, so all extents are stored
	// in this site's local frame. The site may spawn at a different yaw than the finished
	// building (worker path spawns at yaw 0, the building at ServerMeshRotationBuilding).
	const float OwnYaw = GetActorRotation().Yaw;

	if (InWorkArea->BuildingClass)
	{
		// Same box the finished building's Mass binding captures for the HUD
		// (InitializeMassEntityStatsFromOwner uses GetUnscaledBoxExtent on the tagged box),
		// rotated by the building-vs-site yaw delta so the drawn world rect matches.
		if (const UBoxComponent* BuildingBox = FCollisionUtils::FindTaggedBoxTemplateOnClass(InWorkArea->BuildingClass))
		{
			const FVector Extent = BuildingBox->GetUnscaledBoxExtent();
			const FVector2D LocalXY = RotatedAABBExtents2D(
				FVector2D(Extent.X, Extent.Y),
				InWorkArea->ServerMeshRotationBuilding.Yaw - OwnYaw);
			bIndicatorFootprintUseBox = true;
			IndicatorFootprintBoxExtent = FVector(LocalXY.X, LocalXY.Y, Extent.Z);
			return;
		}

		// No tagged box: mirror the building's capsule capture (scaled radius + the binding
		// component's AdditionalCapsuleRadius).
		if (const ABuildingBase* BuildingCDO = InWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
		{
			float Radius = 0.f;
			if (const UCapsuleComponent* Capsule = BuildingCDO->GetCapsuleComponent())
			{
				Radius = Capsule->GetScaledCapsuleRadius();
			}
			if (const UMassActorBindingComponent* Binding = BuildingCDO->FindComponentByClass<UMassActorBindingComponent>())
			{
				Radius += Binding->AdditionalCapsuleRadius;
			}
			if (Radius > KINDA_SMALL_NUMBER)
			{
				IndicatorFootprintCapsuleRadius = Radius;
				return;
			}
		}
	}

	// Fallback: the WorkArea mesh's world footprint is by definition the building's ground
	// plot. The world AABB is axis-aligned, so un-rotate it into this site's local frame.
	if (InWorkArea->Mesh)
	{
		const FVector AreaExtent = InWorkArea->Mesh->Bounds.GetBox().GetExtent();
		if (AreaExtent.X > KINDA_SMALL_NUMBER && AreaExtent.Y > KINDA_SMALL_NUMBER)
		{
			const FVector2D LocalXY = RotatedAABBExtents2D(FVector2D(AreaExtent.X, AreaExtent.Y), -OwnYaw);
			bIndicatorFootprintUseBox = true;
			IndicatorFootprintBoxExtent = FVector(LocalXY.X, LocalXY.Y, AreaExtent.Z);
		}
	}
}

void AConstructionUnit::ApplyBuildingFootprintScale(const AWorkArea* InWorkArea)
{
	if (!bMatchBuildingFootprintScale || !InWorkArea)
	{
		return;
	}

	// GLEICHES MASS AUF BEIDEN SEITEN.
	//
	// Der erste Anlauf rechnete den Grundriss des Gebaeudes gegen den KAPSELRADIUS der Baustelle.
	// Das sind zwei verschiedene Dinge: die Kapsel ist auf die Bewegung ausgelegt und bei einer
	// Baudrohne viel kleiner als ihre Darstellung. Bei einem grossen Gebaeude lief das Verhaeltnis
	// in die Deckelung und die Baustelle wurde um ein Vielfaches zu gross - beim DataCenter
	// sichtbar groesser als die WorkArea und als das Gebaeude selbst.
	//
	// Jetzt stehen auf beiden Seiten SICHTBARE Ausdehnungen: die Flaeche der WorkArea ist per
	// Definition der Bauplatz des Gebaeudes, und die eigene Groesse kommt aus den Meshbounds.
	if (!InWorkArea->Mesh)
	{
		return;
	}
	const FVector AreaExtent = InWorkArea->Mesh->CalcBounds(InWorkArea->Mesh->GetRelativeTransform()).BoxExtent;
	const float TargetRadius = FMath::Max(AreaExtent.X, AreaExtent.Y);
	if (TargetRadius <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	// Die EIGENE Groesse VOR dieser Skalierung. SetActorScale3D wirkt auf die Meshbounds, ein
	// zweiter Aufruf wuerde sich sonst selbst verstaerken - deshalb durch die aktuelle Skalierung
	// teilen statt den rohen Wert zu nehmen.
	const FBox EigeneBounds = ComputeVisualBounds(this);
	float OwnRadius = 0.f;
	if (EigeneBounds.IsValid)
	{
		const FVector EigeneAusdehnung = EigeneBounds.GetExtent();
		const FVector AktuelleSkala = GetActorScale3D();
		const float SkalaXY = FMath::Max(FMath::Abs(AktuelleSkala.X), FMath::Abs(AktuelleSkala.Y));
		OwnRadius = FMath::Max(EigeneAusdehnung.X, EigeneAusdehnung.Y)
			/ FMath::Max(SkalaXY, KINDA_SMALL_NUMBER);
	}

	// Rueckfall auf die Kapsel, falls noch kein Mesh steht. Dann lieber gar nicht skalieren, als
	// mit dem falschen Mass zu skalieren - genau daran ist der erste Anlauf gescheitert.
	if (OwnRadius <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	// Gleichmaessig skalieren; nur X/Y zu strecken wuerde die Darstellung verzerren.
	const float Faktor = FMath::Clamp(TargetRadius / OwnRadius,
		MinBuildingFootprintScale, MaxBuildingFootprintScale);

	SetActorScale3D(FVector(Faktor));
}

FBox AConstructionUnit::ComputeVisualBounds(const AUnitBase* Unit, const FTransform* InFrame)
{
	FBox VisualBox(ForceInit);
	if (!Unit)
	{
		return VisualBox;
	}

	const bool bSkeletal = Unit->bUseSkeletalMovement;

	// Nur fuer Gebaeude messen - diese Funktion laeuft auch fuer jede gewoehnliche Einheit.
	const bool bMesseKomponenten = Unit->IsA(ABuildingBase::StaticClass());
	const float AktorZ = Unit->GetActorLocation().Z;

	// A flying ISM unit (Mender Matrix) is drawn by the Mass visual manager; its own ISM component may hold no
	// instance. Its mesh still is the model - measure it, otherwise a flyer gets no mesh box and hover only
	// sees the small capsule.
	const bool bFlyingUnit = Unit->IsFlying;

	Unit->ForEachComponent<UMeshComponent>(false, [&VisualBox, bSkeletal, bMesseKomponenten, AktorZ, Unit, InFrame, bFlyingUnit](const UMeshComponent* MeshComp)
	{
		if (!IsValid(MeshComp) || !MeshComp->IsRegistered())
		{
			return;
		}

		// Components that never show up in the picture do not belong in the visual box: runtime
		// virtual texture writers (flat planes that only render into the RVT, e.g. the Xeno creep
		// RVTWriterMesh). They stretched the box - and with it hover, snap and the wall path
		// check - beyond the building. Hidden state is NOT a filter: fog of war and ISM mode
		// toggle it, and the capture may run in either state.
		if (!MeshComp->bRenderInMainPass)
		{
			return;
		}

		// Include-only filter: anything not matched below is skipped — in particular
		// UWidgetComponent, which DERIVES from UMeshComponent and must not skew the box.
		// Order matters: ISM derives from UStaticMeshComponent.
		if (const UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(MeshComp))
		{
			if (!ISM->GetStaticMesh())
			{
				return;
			}
			if (ISM->GetInstanceCount() == 0)
			{
				if (bFlyingUnit)
				{
					const FTransform MeshFrame = InFrame
						? ISM->GetComponentTransform().GetRelativeTransform(*InFrame)
						: ISM->GetComponentTransform();
					VisualBox += ISM->GetStaticMesh()->GetBounds().GetBox().TransformBy(MeshFrame);
				}
				return;
			}
		}
		else if (const UStaticMeshComponent* StaticComp = Cast<UStaticMeshComponent>(MeshComp))
		{
			if (!StaticComp->GetStaticMesh())
			{
				return;
			}
		}
		else if (const USkeletalMeshComponent* SkeletalComp = Cast<USkeletalMeshComponent>(MeshComp))
		{
			// ISM-mode units keep a hidden skeletal mesh at the capsule — leave it out.
			if (!bSkeletal || !SkeletalComp->GetSkeletalMeshAsset())
			{
				return;
			}
		}
		else
		{
			// Widgets and any other UMeshComponent subclass.
			return;
		}

		// CalcBounds instead of the cached Bounds: the ISM instance added during
		// FinishSpawning (InitializeUnitMode) only invalidates the bounds cache, so right
		// after spawn the cached value is still the pre-instance zero-extent point.
		//
		// Mit InFrame (01.10.2026) im uebergebenen Rahmen statt in Weltachsen vermessen. Der Rahmen
		// traegt keine Skalierung, die Box bleibt also in Welteinheiten - nur ohne Aktordrehung.
		const FTransform MessTransform = InFrame
			? MeshComp->GetComponentTransform().GetRelativeTransform(*InFrame)
			: MeshComp->GetComponentTransform();
		const FBox KomponentenBox = MeshComp->CalcBounds(MessTransform).GetBox();

		// MESSUNG (bleibt stehen bis abbestellt) -> Saved/VisualBounds.csv
		//
		// Gemessen am 24.09.2026: VisualTopOffset ist bei genau zwei Gebaeudetypen um ein
		// Vielfaches zu gross (Base 894.3 bei Kapselhalbhoehe 200, WallTower 696.4 bei 199),
		// waehrend vier andere plausibel liegen. Der Hover reagiert deshalb weit ueber dem
		// Gebaeude. Welche Komponente die Box hochzieht, ist NICHT gemessen - diese Zeile gibt
		// jede einzeln aus.
		//
		// Ueber FFileHelper statt UE_LOG, weil die Messung im SHIPPING laufen muss.
		if (bMesseKomponenten)
		{
			// MESSUNG AUSKOMMENTIERT (24.09.2026, Nutzerwunsch) - zum Wiedereinschalten die
			// folgenden Zeilen entkommentieren. Sie schreiben nach Saved/*.csv und ueberleben
			// als einzige Messung den Shipping-Build (UE_LOG ist dort wegkompiliert).
//			RTSDateiMessung::Schreibe(TEXT("VisualBounds.csv"), FString::Printf(
//				TEXT("%s;%s;%s;%.1f;%.1f;%.1f;%.1f"),
//				*Unit->GetName(), *MeshComp->GetName(), *MeshComp->GetClass()->GetName(),
//				KomponentenBox.Min.Z, KomponentenBox.Max.Z, AktorZ, KomponentenBox.Max.Z - AktorZ));
		}

		VisualBox += KomponentenBox;
	});

	return VisualBox;
}

void AConstructionUnit::AlignConstructionToArea(AUnitBase* NewConstruction, const FVector& AnchorXY, float GroundZ)
{
	if (!NewConstruction)
	{
		return;
	}

	// Drone construction sites are exempt: they keep ActorScale = 1 while their capsule is
	// resized to the WorkArea, and their visuals (drone body, DronePlane, authored ISM
	// instances) sit at authored offsets driven later by the Mass drone simulation. Bounds-
	// centering on those offsets pushes the PIVOT — and the HUD selection ring, which draws
	// at the pivot — off the WorkArea (worst on small areas, where the area-sized capsule no
	// longer swallows the constant-size drone parts). The spawn location already IS the WA
	// pivot, which is exactly where the site, its ring, and the finished building belong.
	if (const AConstructionUnit* Site = Cast<AConstructionUnit>(NewConstruction))
	{
		if (Site->DroneBehavior)
		{
			return;
		}
	}

	FBox VisualBox = ComputeVisualBounds(NewConstruction);
	if (!VisualBox.IsValid)
	{
		// No mesh bounds (e.g. plain capsule-only unit): keep the old whole-actor behavior.
		VisualBox = NewConstruction->GetComponentsBoundingBox(true);
	}

	const FVector VisualCenter = VisualBox.GetCenter();
	FVector FinalLoc = NewConstruction->GetActorLocation();
	FinalLoc.X += AnchorXY.X - VisualCenter.X;
	FinalLoc.Y += AnchorXY.Y - VisualCenter.Y;
	if (!NewConstruction->IsFlying)
	{
		FinalLoc.Z += GroundZ - VisualBox.Min.Z;
	}
	NewConstruction->SetActorLocation(FinalLoc);
	NewConstruction->SyncTranslation();
}

void AConstructionUnit::SetDronePlaneISM(UInstancedStaticMeshComponent* InISM)
{
	DronePlaneISM = InISM;

	if (InISM)
	{
		if (!InISM->GetStaticMesh())
		{
			// The plane is rendered through the pooled Mass visual path, which silently drops a template
			// that has no static mesh — warn so a missing mesh doesn't read as "wiring failed".
			UE_LOG(LogTemp, Warning,
				TEXT("SetDronePlaneISM: DronePlane ISM on %s has no StaticMesh; the plane will not render via Mass."),
				*GetName());
		}

		// Register the plane as a Mass visual instance now. This works whether called before or after the
		// one-time Mass registration pass (which early-outs once registered), so it is safe from BeginPlay
		// and from the OnMassRegistrationFinished Blueprint event.
		RegisterAdditionalVisualNow(InISM);
	}

	// Propagate immediately if the visual fragment already exists (covers the drone-already-active case).
	// UUnitActorToFragmentSyncProcessor::SyncVisualEffect also refreshes this every frame.
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->DronePlaneTemplateISM = InISM;
	}
}

UPrimitiveComponent* AConstructionUnit::ResolveVisualComponent() const
{
	if (VisualComponentOverride)
	{
		return VisualComponentOverride;
	}
	// Prefer a StaticMeshComponent if present
	TArray<UStaticMeshComponent*> Meshes;
	const_cast<AConstructionUnit*>(this)->GetComponents<UStaticMeshComponent>(Meshes);
	for (UStaticMeshComponent* C : Meshes)
	{
		if (IsValid(C)) return C;
	}
	// Fallback to root as primitive if possible
	if (UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(GetRootComponent()))
	{
		return Prim;
	}
	return nullptr;
}

void AConstructionUnit::MulticastStartRotateVisual_Implementation(const FVector& Axis, float DegreesPerSecond, float Duration)
{
	if (HasAuthority())
	{
		Rep_VE_ActiveEffects |= (1 << 1);
		Rep_VE_RotationAxis = Axis.GetSafeNormal().IsNearlyZero() ? FVector::UpVector : Axis.GetSafeNormal();
		Rep_VE_RotationDegreesPerSecond = DegreesPerSecond;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bRotationEnabled = true;
		EffectFrag->RotationAxis = Axis.GetSafeNormal().IsNearlyZero() ? FVector::UpVector : Axis.GetSafeNormal();
		EffectFrag->RotationDegreesPerSecond = DegreesPerSecond;
		EffectFrag->RotationDuration = Duration;
		EffectFrag->RotationElapsed = 0.f;
		UInstancedStaticMeshComponent* ResolvedISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		EffectFrag->RotationTargetISM = ResolvedISM ? ResolvedISM : ISMComponent;
	}
}

void AConstructionUnit::MulticastStartOscillateVisual_Implementation(const FVector& LocalOffsetA, const FVector& LocalOffsetB, float CyclesPerSecond, float Duration)
{
	if (HasAuthority())
	{
		Rep_VE_ActiveEffects |= (1 << 2);
		Rep_VE_OscillationOffsetA = LocalOffsetA;
		Rep_VE_OscillationOffsetB = LocalOffsetB;
		Rep_VE_OscillationCyclesPerSecond = CyclesPerSecond;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bOscillationEnabled = true;
		EffectFrag->OscillationOffsetA = LocalOffsetA;
		EffectFrag->OscillationOffsetB = LocalOffsetB;
		EffectFrag->OscillationCyclesPerSecond = CyclesPerSecond;
		EffectFrag->OscillationDuration = Duration;
		EffectFrag->OscillationElapsed = 0.f;
		UInstancedStaticMeshComponent* ResolvedISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		EffectFrag->OscillationTargetISM = ResolvedISM ? ResolvedISM : ISMComponent;
	}
}

void AConstructionUnit::KillConstructionUnit()
{
	if (HasAuthority())
	{
		// Perform immediately on the server. The site is done, not destroyed: a cosmetic death - no
		// death effects and no kill on the counter (AResourceGameState::AddUnitLoss).
		bSuppressDeathEffects = true;
		SwitchEntityTagByState(UnitData::Dead, UnitData::Dead);
		SetHealth(0.f);
		SetHidden(true);
	}
	else
	{
		// Request the server to execute authoritative changes
		Server_KillConstructionUnit();
	}
}

void AConstructionUnit::Server_KillConstructionUnit_Implementation()
{
	bSuppressDeathEffects = true;
	SwitchEntityTagByState(UnitData::Dead, UnitData::Dead);
	SetHealth(0.f);
	SetHidden(true);
}

void AConstructionUnit::MulticastPulsateScale_Implementation(const FVector& MinMultiplier, const FVector& MaxMultiplier, float TimeMinToMax, bool bEnable)
{
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bPulsateEnabled = bEnable;
		
		// For AConstructionUnit, we often want to pulsate around the base scale (e.g. WorkArea fit)
		// Our processor handles this by multiplying current relative scale.
		// So we calculate Min/Max scale based on current base scale.
		
		UInstancedStaticMeshComponent* TargetISM = Cast<UInstancedStaticMeshComponent>(ResolveVisualComponent());
		if (!TargetISM) TargetISM = ISMComponent;
		
		FVector BaseScale = GetCurrentLocalVisualScale(TargetISM);
		
		EffectFrag->PulsateMinScale = BaseScale * MinMultiplier;
		EffectFrag->PulsateMaxScale = BaseScale * MaxMultiplier;
		EffectFrag->PulsateHalfPeriod = TimeMinToMax;
		EffectFrag->PulsateElapsed = 0.f;
		EffectFrag->PulsateTargetISM = TargetISM;

		if (HasAuthority())
		{
			if (bEnable) Rep_VE_ActiveEffects |= (1 << 0); else Rep_VE_ActiveEffects &= ~(1 << 0);
			Rep_VE_PulsateMinScale = EffectFrag->PulsateMinScale;
			Rep_VE_PulsateMaxScale = EffectFrag->PulsateMaxScale;
			Rep_VE_PulsateHalfPeriod = EffectFrag->PulsateHalfPeriod;
		}
	}
}
