// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): fuer die Direktsteuerungs-Ausnahme bei FMassStopWhileAimingTag

static TAutoConsoleVariable<float> CVarRTS_WallPreviewInterpSpeed(
	TEXT("rts.wallpreview.interpspeed"),
	// 0 ist die abgenommene Vorgabe (22.09.2026). Stand vorher auf 15 und wurde ueber
	// DefaultEngine.ini auf 0 gezogen - beim Abbau der Diagnose-CVars waere die Verzoegerung
	// dadurch stillschweigend zurueckgekommen.
	0.f,
	TEXT("Wie schnell die Bauvorschau der Maus folgt. 0 = ohne Verzoegerung, hart unter dem ")
	TEXT("Zeiger. Kleiner = traeger und damit sichtbar versetzt."),
	ECVF_Default);

#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "MassSignalSubsystem.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Characters/Camera/RLAgent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EnergyWall.h"
#include "Actors/WorkArea.h"
#include "Actors/AbilityIndicator.h"
#include "Kismet/KismetSystemLibrary.h"  
#include "GameModes/ResourceGameMode.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/MassActorBindingComponent.h"
#include "Hud/HUDBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "AbilitySystemComponent.h"
#include "GameplayAbilitySpec.h"
#include "GAS/GameplayAbilityBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/BoxComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - nur fuer die Bauplatz-Diagnose
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Default.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "Mass/Abilitys/CastingFallBackProcessor.h"
#include "MassCommandBuffer.h"
#include "MassCommonFragments.h"
#include "MassNavigationFragments.h"
#include "MassReplicationFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/AIExpansionSite.h"
#include "Subsystems/UnitVisualManager.h"
#include "Core/UnitData.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Core/RTSUnitUtils.h"
#include "Core/RTSUnitGeometry.h"

using namespace RTSUnitUtils;

// A dead building keeps its actor, bounds and EnergyWallArray (emptied) until EndDead destroys it
// DespawnTime + 1 s later. It must not block a drop, snap a wall or count as a wall target:
// players rebuild on the spot of a destroyed tower, and the corpse despawns anyway.
static bool IsDeadForPlacement(const AActor* Actor)
{
	const AUnitBase* Unit = Cast<AUnitBase>(Actor);
	if (!Unit)
	{
		return false;
	}
	return Unit->GetUnitState() == UnitData::Dead
		|| (Unit->Attributes && Unit->Attributes->GetHealth() <= 0.f);
}

// Helper: compute snap center/extent for any actor (works with ISMs too)
// Vorwaertsdeklaration: GatherBlockersByBounds braucht sie, steht aber davor.
static bool GetActorBoundsForSnap(AActor* Actor, FVector& OutCenter, FVector& OutExtent);

namespace
{
	/** What a placed building, or the building of a build area, does with resources. */
	EBaseType PlacementBaseType(const AActor* Actor)
	{
		if (const ABuildingBase* Building = Cast<ABuildingBase>(Actor))
		{
			return Building->BaseType;
		}
		const AWorkArea* Area = Cast<AWorkArea>(Actor);
		const ABuildingBase* Cdo = Area && Area->BuildingClass ? Area->BuildingClass->GetDefaultObject<ABuildingBase>() : nullptr;
		return Cdo ? Cdo->BaseType : EBaseType::None;
	}

	/** A resource place (Primary..Legendary work area). */
	bool IsResourcePlace(const AActor* Actor)
	{
		const AWorkArea* Area = Cast<AWorkArea>(Actor);
		if (!Area)
		{
			return false;
		}
		const WorkAreaData::WorkAreaType T = Area->Type;
		return T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary
			|| T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary;
	}

	/**
	 * Half-width an actor occupies on the ground for the spacing rules below: the larger of its snap radius
	 * (WorkArea mesh / ISM bounds, building box or capsule) and the capsule of the building - for a build
	 * area the building it will become, whose capsule is often larger than the area's mesh.
	 */
	float PlacementFootprintRadius(const AActor* Actor, float SnapRadius)
	{
		const ABuildingBase* Bld = Cast<ABuildingBase>(Actor);
		if (!Bld)
		{
			const AWorkArea* Area = Cast<AWorkArea>(Actor);
			Bld = Area && Area->BuildingClass ? Area->BuildingClass->GetDefaultObject<ABuildingBase>() : nullptr;
		}
		float R = SnapRadius;
		if (const UCapsuleComponent* Capsule = Bld ? Bld->FindComponentByClass<UCapsuleComponent>() : nullptr)
		{
			float CapsuleR = Capsule->GetScaledCapsuleRadius();
			if (Bld->MassActorBindingComponent)
			{
				CapsuleR += Bld->MassActorBindingComponent->AdditionalCapsuleRadius;
			}
			R = FMath::Max(R, CapsuleR);
		}
		return R;
	}

	/**
	 * Centre distance the dragged area must keep from a resource place (DenyPlacementCloseToResources):
	 * AWorkArea::ResourcePlacementDistance between the two footprints. 0 = no rule.
	 */
	float ResourceSpacing(const AWorkArea* Dragged, const AActor* Neighbor, float DragR, float NeighborR)
	{
		if (!Dragged || !Dragged->DenyPlacementCloseToResources || Dragged->ResourcePlacementDistance <= 0.f || !IsResourcePlace(Neighbor))
		{
			return 0.f;
		}
		return PlacementFootprintRadius(Dragged, DragR) + PlacementFootprintRadius(Neighbor, NeighborR) + Dragged->ResourcePlacementDistance;
	}

	/**
	 * Centre distance the dragged area must keep from Neighbor because of a base-type rule (snap radii DragR /
	 * NeighborR, widened to the footprints by PlacementFootprintRadius); 0 = no rule:
	 * - a Converter and a storing base: AWorkArea::ConverterStockGap between the footprints,
	 * - a Store Only base (stock) and a collecting place - Collect Only base, extractor (Collect Only Without
	 *   Worker), resource place, or the build area of one: AWorkArea::StockCollectorGap.
	 */
	float ConverterStockSpacing(const AWorkArea* Dragged, const AActor* Neighbor, float DragR, float NeighborR)
	{
		if (!Dragged || !Neighbor)
		{
			return 0.f;
		}
		const EBaseType Own = PlacementBaseType(Dragged);
		const EBaseType Other = PlacementBaseType(Neighbor);
		DragR = PlacementFootprintRadius(Dragged, DragR);
		NeighborR = PlacementFootprintRadius(Neighbor, NeighborR);
		float Spacing = 0.f;
		if (Dragged->ConverterStockGap > 0.f)
		{
			auto IsStock = [](EBaseType T) { return T == EBaseType::StoreOnly || T == EBaseType::CollectAndStore; };
			if ((Own == EBaseType::Converter && IsStock(Other)) || (IsStock(Own) && Other == EBaseType::Converter))
			{
				Spacing = DragR + NeighborR + Dragged->ConverterStockGap;
			}
		}
		if (Dragged->StockCollectorGap > 0.f)
		{
			auto IsCollecting = [](const AActor* Actor, EBaseType T)
			{
				return T == EBaseType::CollectOnly || T == EBaseType::CollectOnlyWithoutWorker || IsResourcePlace(Actor);
			};
			if ((Own == EBaseType::StoreOnly && IsCollecting(Neighbor, Other)) || (Other == EBaseType::StoreOnly && IsCollecting(Dragged, Own)))
			{
				Spacing = FMath::Max(Spacing, DragR + NeighborR + Dragged->StockCollectorGap);
			}
		}
		return Spacing;
	}
}

/**
 * Findet WorkAreas und Gebaeude, deren Ausdehnung einen Testkasten schneidet - OHNE Kollision.
 *
 * Warum nicht BoxOverlapActors: der fragt die Kollisionsantwort ab. Sobald an Gebaeuden
 * CollisionProfile = NoCollision steht (genau das ist gewollt), meldet er sie nicht mehr - das
 * Einrasten waere tot und WorkAreas liessen sich in Gebaeude hineinsetzen. Diese Fassung liest
 * stattdessen die GEOMETRIE ueber GetActorBoundsForSnap, und die haengt nicht an der Kollision:
 * fuer WorkAreas kommt sie aus dem Mesh, fuer Gebaeude aus Kapselradius und -hoehe. Eine Kapsel
 * auf NoCollision behaelt ihre Masse.
 *
 * Bewusst nur ueber AWorkArea und ABuildingBase iteriert statt ueber alle Aktoren: nur diese
 * beiden sollen das Setzen blockieren, und die Schleife laeuft waehrend eines Ziehvorgangs je
 * Bild. Landschaft und Kulisse wuerden ohnehin gleich wieder herausgefiltert.
 */
/**
 * Testkasten der gezogenen Flaeche an einer Wunschposition.
 *
 * GetOverlappingActors taugt hier nicht: das liest die REGISTRIERTEN Overlap-Ereignisse, und die
 * setzen Kollision auf BEIDEN Seiten plus aktivierte Overlap-Events voraus. Gebaeude erfuellen
 * das, WorkAreas nicht - genau deshalb wurde eine WorkArea zwischen zwei Tuermen nie erkannt,
 * waehrend ein Gebaeude erkannt wurde. Mit NoCollision an Gebaeuden fiele auch der Rest weg.
 */
// Vorwaertsdeklarationen: FindBlockerAlongWallSpan braucht beide, steht aber davor.
static void GatherBlockersByBounds(UWorld* World, const FVector& TestCenter, const FVector& TestExtent,
                                   const TArray<AActor*>& ActorsToIgnore, TArray<AActor*>& OutActors);

namespace WallSpan
{
	/** One obstacle of the wall span test: the actor and its footprint shapes. */
	struct FObstacle
	{
		const AActor* Actor = nullptr;
		RTSUnitGeometry::FShapeSet Shapes;
	};

	/** Does the wall A-B come closer than Grenze to the footprint? (cheap circle pre-filter first) */
	static bool Hits(const RTSUnitGeometry::FShapeSet& Formen, const FVector2D& A, const FVector2D& B, float Grenze)
	{
		if (!Formen.bValid)
		{
			return false;
		}
		const FVector2D Achse(Formen.BroadStart.X, Formen.BroadStart.Y);
		const FVector2D AB = B - A;
		const float Len2 = AB.SizeSquared();
		const float T = Len2 > KINDA_SMALL_NUMBER ? FMath::Clamp(FVector2D::DotProduct(Achse - A, AB) / Len2, 0.f, 1.f) : 0.f;
		if ((Achse - (A + AB * T)).Size() > Formen.BroadRadius + Grenze)
		{
			return false;
		}
		return RTSUnitGeometry::SegmentDistanceToFootprint2D(Formen, A, B) <= Grenze;
	}

	/** Everything that can block a wall: living buildings (not of the towers' own kind) and build areas. */
	static void Collect(UWorld* World, const TArray<AActor*>& ActorsToIgnore, UClass* BauartDerEndpunkte, TArray<FObstacle>& Out)
	{
		for (TActorIterator<ABuildingBase> It(World); It; ++It)
		{
			ABuildingBase* Kandidat = *It;
			if (!IsValid(Kandidat) || ActorsToIgnore.Contains(Kandidat) || IsDeadForPlacement(Kandidat))
			{
				continue;
			}

			// ANDERE TUERME DERSELBEN ART SIND KEINE SPERRE (22.09.2026): WallTower stehen bauartbedingt
			// in einer Reihe, ein dritter Turm zwischen zweien ist der Normalfall.
			if (BauartDerEndpunkte && Kandidat->GetClass() == BauartDerEndpunkte)
			{
				continue;
			}

			FObstacle Entry;
			Entry.Actor = Kandidat;
			if (RTSUnitGeometry::BuildForUnit(Kandidat, Entry.Shapes))
			{
				Out.Add(MoveTemp(Entry));
			}
		}

		// Nur Bauplaetze blockieren; Ressourcenstellen sind keine Hindernisse - dieselbe Regel wie
		// bei der Ablagepruefung, sonst koennte die KI neben Ressourcen gar nicht mehr bauen.
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			AWorkArea* Flaeche = *It;
			if (!IsValid(Flaeche) || ActorsToIgnore.Contains(Flaeche) || Flaeche->Type != WorkAreaData::BuildArea || !Flaeche->Mesh)
			{
				continue;
			}
			const FBoxSphereBounds Bounds = Flaeche->Mesh->Bounds;
			FObstacle Entry;
			Entry.Actor = Flaeche;
			RTSUnitGeometry::FShapeSet& Formen = Entry.Shapes;
			Formen.bBox = true;
			Formen.BoxCenter = Bounds.Origin;
			Formen.BoxRotation = FQuat::Identity;
			Formen.BoxExtent = Bounds.BoxExtent;
			Formen.BroadStart = FVector(Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z - Bounds.BoxExtent.Z);
			Formen.BroadEnd = FVector(Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z + Bounds.BoxExtent.Z);
			Formen.BroadRadius = FVector2D(Bounds.BoxExtent.X, Bounds.BoxExtent.Y).Size();
			Formen.bValid = true;
			Out.Add(MoveTemp(Entry));
		}
	}
}

/**
 * Liegt etwas auf der STRECKE zwischen zwei Tuermen, das die Energiewand blockiert?
 *
 * Diese Pruefung fehlte vollstaendig. Alle bisherigen Tests schauen nur um den gezogenen Turm
 * oder um den Ablagepunkt herum - die Wand selbst spannt aber ueber hunderte Einheiten dazwischen,
 * und was dort steht, sah niemand. Deshalb liess sich eine Wand durch eine WorkArea ziehen.
 *
 * Dass es bei GEBAEUDEN zu funktionieren schien, war ein Nebeneffekt: die sind gross genug, um den
 * Turmbereich selbst zu beruehren, und fielen damit in die vorhandene Punktpruefung. WorkAreas sind
 * kleiner und rutschten hindurch.
 *
 * Geprueft wird ein Kasten ueber die Verbindungslinie, halb so breit wie SpannBreite. Bewusst
 * achsparallel und damit etwas grosszuegig: ein exakter gedrehter Kasten waere genauer, aber eine
 * zu grosszuegige Sperre ist hier der harmlosere Fehler als eine Wand, die durch ein Gebaeude geht.
 */
static const AActor* FindBlockerAlongWallSpan(UWorld* World, const FVector& VonOrt, const FVector& BisOrt,
                                              float SpannBreite, const TArray<AActor*>& ActorsToIgnore,
                                              UClass* BauartDerEndpunkte, float Spielraum)
{
	if (!World)
	{
		return nullptr;
	}

	// DIESELBE GEOMETRIE WIE HOVER UND SNAP (01.10.2026, zweiter Durchgang).
	//
	// Vorher: ein achsparalleler Grobkasten, dann ein KREIS mit dem groessten XY-Mass der
	// sichtbaren Aktorbounds als Radius. Bei einem laenglichen oder gedrehten Gebaeude ist dieser
	// Kreis viel groesser als der Grundriss - die Wand galt als blockiert, obwohl sie sichtbar
	// daneben lief. Dazu lagen die Aktorbounds von ISM-Gebaeuden nicht dort, wo ihr Bild ist.
	//
	// Jetzt: Strecke gegen Kapsel, BoxCollision-Box und Mesh-Box (RTSUnitGeometry), jede als
	// gedrehter Grundriss, verankert an der Mass-Entitaet. Breite = Wandbreite, nicht Flaechenbreite.
	// The obstacle list is shared with the placement preview (WallSpan::Collect), which tests many spans at once.
	const FVector2D A(VonOrt.X, VonOrt.Y);
	const FVector2D B(BisOrt.X, BisOrt.Y);
	const float Grenze = FMath::Max(0.f, SpannBreite * 0.5f + Spielraum);

	TArray<WallSpan::FObstacle> Obstacles;
	WallSpan::Collect(World, ActorsToIgnore, BauartDerEndpunkte, Obstacles);
	for (const WallSpan::FObstacle& Obstacle : Obstacles)
	{
		if (WallSpan::Hits(Obstacle.Shapes, A, B, Grenze))
		{
			return Obstacle.Actor;
		}
	}
	return nullptr;
}

static void GetDraggedTestBox(AWorkArea* Dragged, const FVector& AtLocation, FVector& OutCenter, FVector& OutExtent)
{
	OutCenter = AtLocation;
	OutExtent = FVector(50.f, 50.f, 50.f);
	if (!Dragged || !Dragged->Mesh)
	{
		return;
	}

	const FBoxSphereBounds B = Dragged->Mesh->CalcBounds(Dragged->Mesh->GetComponentTransform());
	// Die Meshmitte kann neben dem Aktorpunkt liegen; der Versatz wandert mit.
	OutCenter = AtLocation + (B.Origin - Dragged->GetActorLocation());
	OutExtent = B.BoxExtent;
}

static void GatherBlockersByBounds(UWorld* World, const FVector& TestCenter, const FVector& TestExtent,
                                   const TArray<AActor*>& ActorsToIgnore, TArray<AActor*>& OutActors)
{
	OutActors.Reset();
	if (!World)
	{
		return;
	}

	const FBox TestBox = FBox::BuildAABB(TestCenter, TestExtent);

	auto Pruefe = [&](AActor* Kandidat)
	{
		if (!IsValid(Kandidat) || ActorsToIgnore.Contains(Kandidat) || IsDeadForPlacement(Kandidat))
		{
			return;
		}

		FVector Mitte, Ausdehnung;
		if (!GetActorBoundsForSnap(Kandidat, Mitte, Ausdehnung))
		{
			return;
		}

		if (TestBox.Intersect(FBox::BuildAABB(Mitte, Ausdehnung)))
		{
			OutActors.Add(Kandidat);
		}
	};

	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		Pruefe(*It);
	}
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		Pruefe(*It);
	}
}

static bool GetActorBoundsForSnap(AActor* Actor, FVector& OutCenter, FVector& OutExtent)
{
	if (!Actor)
	{
		return false;
	}

	// Prefer explicit mesh on WorkArea
	if (AWorkArea* WA = Cast<AWorkArea>(Actor))
	{
		if (WA->Mesh)
		{
			const FBoxSphereBounds B = WA->Mesh->CalcBounds(WA->Mesh->GetComponentTransform());
			OutCenter = B.Origin;
			OutExtent = B.BoxExtent;
			return true;
		}
	}

	// For buildings: approximate footprint as a square using the capsule radius (radius*2 side length)
	if (ABuildingBase* Bld = Cast<ABuildingBase>(Actor))
	{
		// AN DER MASS-ENTITAET MESSEN, NICHT AM AKTOR (01.10.2026). Bei ISM-Gebaeuden steht der
		// Aktor nicht zwingend dort, wo das Bild ist; Kapsel und Box werden deshalb um den Versatz
		// zwischen Aktor und Mass-Anker (RTSUnitGeometry::GetUnitAnchor) verschoben.
		FVector MassVersatz = FVector::ZeroVector;
		FVector MassAnker;
		if (RTSUnitGeometry::GetUnitAnchor(Bld, MassAnker))
		{
			MassVersatz = MassAnker - Bld->GetActorLocation();
		}

		// EINE BOX SCHLAEGT DIE KAPSEL.
		//
		// Der Kapselradius ist ein grober Ersatz und bei laenglichen oder grossen Gebaeuden deutlich
		// ZU KLEIN - die Wandstrecke lief dann sichtbar durch ein Gebaeude, ohne dass die Pruefung
		// etwas fand. Wer eine Box mitbringt (Komponente vom Typ UBoxComponent oder mit dem Tag
		// "BoxCollision"), liefert damit das ehrlichere Mass; die Kapsel bleibt der Rueckfall.
		for (UActorComponent* Komponente : Bld->GetComponents())
		{
			UBoxComponent* Box = Cast<UBoxComponent>(Komponente);
			if (!Box) continue;
			// Dieselbe Box wie Hover und Mass-Fragment, nicht irgendeine (Trigger-Boxen o. ae.).
			if (Bld->BoxCollisionComponent && Box != Bld->BoxCollisionComponent) continue;

			OutCenter = Box->GetComponentLocation() + MassVersatz;
			OutExtent = Box->GetScaledBoxExtent();
			return true;
		}

		if (UCapsuleComponent* Capsule = Bld->FindComponentByClass<UCapsuleComponent>())
		{
			float R = Capsule->GetScaledCapsuleRadius();
			if (Bld->MassActorBindingComponent)
			{
				R += Bld->MassActorBindingComponent->AdditionalCapsuleRadius;
			}
			OutCenter = Bld->GetActorLocation() + MassVersatz;
			// Use radius for XY half-extents; keep Z from capsule half-height
			OutExtent.X = R;
			OutExtent.Y = R;
			OutExtent.Z = Capsule->GetScaledCapsuleHalfHeight();
			return true;
		}
	}

	// Otherwise, fall back to aggregate component bounds (works for ISM as well)
	const FBox CompBox = Actor->GetComponentsBoundingBox(/*bNonColliding=*/true);
	OutCenter = CompBox.GetCenter();
	OutExtent = CompBox.GetExtent();
	return true;
}

void AExtendedControllerBase::BeginPlay()
{
	Super::BeginPlay();

	if (IsLocalController())
	{
		if (UMassSignalSubsystem* SignalSubsystem = GetWorld()->GetSubsystem<UMassSignalSubsystem>())
		{
			ExtractionSignalHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ResourceExtraction)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(AExtendedControllerBase, HandleExtractionSignal));
		}

		// Placement preview only for the player in front of this screen - never for a remote controller.
		if (bShowBuildPlacementPreview && !BuildPlacementPreview)
		{
			UClass* PreviewClass = BuildPlacementPreviewClass ? *BuildPlacementPreviewClass : UBuildPlacementPreviewComponent::StaticClass();
			BuildPlacementPreview = NewObject<UBuildPlacementPreviewComponent>(this, PreviewClass, TEXT("BuildPlacementPreview"));
			BuildPlacementPreview->RegisterComponent();
		}
	}


}

void AExtendedControllerBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	LogSelectedUnitsMassTags();

	MoveDraggedUnit_Implementation(DeltaSeconds);
	MoveWorkArea_Local(DeltaSeconds);
	ShowWorkAreaPlacementHookFeedback();

	if (IsLocalController())
	{
		FVector MouseGround;
		FHitResult Hit;
		if (TraceMouseToGround(MouseGround, Hit))
		{
			UpdateMouseLocationWithThrottling(MouseGround);
		}

		// Call every frame for maximum responsiveness
		ProcessHeldAbilities();
	}

	// Held ability inputs are processed every frame

	// Cleanup indicator if everything is deselected
	if (IsLocalController() && SelectedUnits.IsEmpty() && AbilityIndicatorRefCount > 0)
	{
		while (AbilityIndicatorRefCount > 0)
		{
			HandleAbilityIndicatorEnd();
		}
		Server_ClearAbilityIndicator();
	}

	// Safety Loop: Verify if units associated with the indicator are still valid and aiming
	if (CurrentDraggedAbilityIndicator && !CurrentDraggedAbilityIndicator->AssociatedUnits.IsEmpty())
	{
		TArray<AGASUnit*> UnitsToCleanup;
		for (AGASUnit* Unit : CurrentDraggedAbilityIndicator->AssociatedUnits)
		{
			bool bValid = IsValid(Unit);
			bool bStillAiming = false;
			
			if (bValid)
			{
				// Check if the unit still has an active ability snapshot that matches this indicator class
				if (Unit->CurrentSnapshot.AbilityClass)
				{
					if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
					{
						if (AbilityCDO->AbilityIndicatorClass == CurrentDraggedAbilityIndicator->GetClass())
						{
							bStillAiming = true;
						}
					}
				}
				else if (GetWorld()->GetTimeSeconds() - Unit->LastAbilitySafetyWindowTime < Unit->AbilityReplicationTolerance)
				{
					// We just pressed it. We hold the indicator active while we wait for the replication from the server.
					bStillAiming = true;
				}
			}

			if (!bValid || !bStillAiming)
			{
				UnitsToCleanup.Add(Unit);
			}
		}

		for (AGASUnit* Unit : UnitsToCleanup)
		{
			HandleAbilityIndicatorEnd(Unit);
		}
	}


	MoveAbilityIndicator_Local(DeltaSeconds);
	UpdateExtractionSounds(DeltaSeconds);
}


void AExtendedControllerBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExtendedControllerBase, ReplicatedMouseLocation);
}

void AExtendedControllerBase::Server_UpdateMouseLocation_Implementation(FVector NewLocation)
{
	ReplicatedMouseLocation = NewLocation;
}

void AExtendedControllerBase::UpdateMouseLocationWithThrottling(FVector NewLocation)
{
	const float CurrentTime = GetWorld()->GetTimeSeconds();
	const float DeltaTime = CurrentTime - LastMouseRPCTime;
	const float DistSq = FVector::DistSquared(NewLocation, LastSentMouseLocation);

	if (DeltaTime >= 0.05f || DistSq >= 225.f) // 20Hz or > 15 units movement
	{
		Server_UpdateMouseLocation(NewLocation);
		LastMouseRPCTime = CurrentTime;
		LastSentMouseLocation = NewLocation;
	}
}

void AExtendedControllerBase::BatchSetRotateToMouseTagLocally(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous)
{
	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}

	int32 CurrentPlayerId = (PlayerState) ? PlayerState->GetPlayerId() : -1;

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit->MassActorBindingComponent)
		{
			FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
			if (Entity.IsValid())
			{
				if (bAdd)
				{
					if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
					{
						SpawnerUnit->ActiveRotationPlayerId = CurrentPlayerId;
					}

					EntityManager.Defer().AddTag<FMassRotateToMouseTag>(Entity);

					// LUX-ANPASSUNG (16.08.2026): Bewegungssperre beim Zielen, siehe
					// FMassStopWhileAimingTag in UnitMassTag.h. Ausnahme nur fuer die direkt
					// gesteuerte CameraUnit, deren laufende Faehigkeit Bewegung erlaubt.
					{
						bool bLuxStopWhileAiming = true;
						const UGameplayAbilityBase* LuxRunning = Unit ? Unit->ActivatedAbilityInstance : nullptr;
						if (LuxRunning && !LuxRunning->bStopMovementOnActivation)
						{
							const ACameraControllerBase* LuxPC = Cast<ACameraControllerBase>(this);
							if (LuxPC && LuxPC->bUnitDirectControl && !LuxPC->CameraUnitMouseFollow
								&& LuxPC->CameraUnitWithTag == Unit)
							{
								bLuxStopWhileAiming = false;
							}
						}
						if (bLuxStopWhileAiming)
						{
							EntityManager.Defer().AddTag<FMassStopWhileAimingTag>(Entity);
						}
					}

					if (bIsContinuous)
					{
						if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
						{
							StateFrag->StateTimerClient = 0.f;
						}
						EntityManager.Defer().AddTag<FMassStateContinuousAttackTag>(Entity);
					}
					
					FMassRotateToMouseFragment RTM;
					EntityManager.Defer().PushCommand<FMassCommandAddFragmentInstances<FMassRotateToMouseFragment>>(Entity, RTM);
				}
				else
				{
					if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
					{
						SpawnerUnit->ActiveRotationPlayerId = -1;
					}

					// DIAGNOSE [TagDiag] (17.08.2026) - zweiter moeglicher Entferner (siehe unten
					// ApplyRunAnimationTag und AUnitBase::SetDeselected).
					if (!HasAuthority()
						&& DoesEntityHaveTag(EntityManager, Entity, FMassRotateToMouseTag::StaticStruct()))
					{
						UE_LOG(LogTemp, Warning,
							TEXT("[TagDiag] BatchSetRotateToMouseTagLocally(false) nimmt %s den Maus-Ziel-Tag"),
							*Unit->GetName());
					}

					EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): den Sperr-Tag zusammen mit dem Ziel-Tag entfernen.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
					EntityManager.Defer().RemoveTag<FMassStateContinuousAttackTag>(Entity);
					EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);
				}
			}
		}
	}
}

void AExtendedControllerBase::Server_BatchSetRotateToMouseTag_Implementation(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous)
{
	BatchSetRotateToMouseTagLocally(Units, bAdd, bIsContinuous);
}

void AExtendedControllerBase::BatchSetRunAnimationTagLocally(const TArray<AUnitBase*>& Units, float Duration, bool bAdd)
{
	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit->MassActorBindingComponent)
		{
			FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
			if (Entity.IsValid())
			{
				if (bAdd)
				{
					if (DoesEntityHaveTag(EntityManager, Entity, FMassStateContinuousAttackTag::StaticStruct()))
					{
						continue;
					}
					ApplyRunAnimationTag(EntityManager, Entity, Duration, UnitData::Attack);
				}
				else
				{
					EntityManager.Defer().RemoveTag<FRunAnimationTag>(Entity);
					EntityManager.Defer().RemoveFragment<FRunAnimationFragment>(Entity);
				}
			}
		}
	}

	if (IsLocalPlayerController() && !HasAuthority())
	{
		Server_BatchSetRunAnimationTag(Units, Duration, bAdd);
	}
}

void AExtendedControllerBase::Server_BatchSetRunAnimationTag_Implementation(const TArray<AUnitBase*>& Units, float Duration, bool bAdd)
{
	BatchSetRunAnimationTagLocally(Units, Duration, bAdd);
}

void AExtendedControllerBase::ApplyRunAnimationTag(FMassEntityManager& EntityManager, FMassEntityHandle Entity, float Duration, UnitData::EState State)
{
	if (!Entity.IsValid()) return;

	// DIAGNOSE [TagDiag] (17.08.2026) - dritter moeglicher Entferner des Maus-Ziel-Tags.
	// Laeuft dieser Pfad auf dem CLIENT, waehrend der Server den Tag behaelt, drehen beide Seiten
	// nach verschiedenen Regeln - das ist das gemessene Zittern beim Casting.
	if (const UWorld* DiagWorld = EntityManager.GetWorld())
	{
		if (DiagWorld->GetNetMode() == NM_Client
			&& DoesEntityHaveTag(EntityManager, Entity, FMassRotateToMouseTag::StaticStruct()))
		{
			UE_LOG(LogTemp, Warning,
				TEXT("[TagDiag] ApplyRunAnimationTag nimmt den Maus-Ziel-Tag (nur lokal), Zustand=%d"),
				(int32)State);
		}
	}

	// 1. Transition: Remove RotateToMouse
	EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): den Sperr-Tag zusammen mit dem Ziel-Tag entfernen.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
	EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);

	if (FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity))
	{
		if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(ActorFrag->GetMutable()))
		{
			SpawnerUnit->ActiveRotationPlayerId = -1;
		}
	}

	// 2. Add RunAnimation
	EntityManager.Defer().AddTag<FRunAnimationTag>(Entity);
	
	FRunAnimationFragment RAF;
	RAF.Duration = Duration; 
	RAF.AnimationState = State;
	EntityManager.Defer().PushCommand<FMassCommandAddFragmentInstances<FRunAnimationFragment>>(Entity, RAF);
	
	// Reset StateTimer for the new state
	if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
	{
		StateFrag->StateTimer = 0.f;
	}
}

void AExtendedControllerBase::Client_ApplyCustomizations_Implementation(USoundBase* InWaypointSound,
	USoundBase* InRunSound, USoundBase* InAbilitySound, USoundBase* InAttackSound,
	USoundBase* InDropWorkAreaFailedSound, USoundBase* InDropWorkAreaSound)
{
	WaypointSound = InWaypointSound;
	RunSound = InRunSound;
	AbilitySound = InAbilitySound;
	AttackSound = InAttackSound;
	DropWorkAreaFailedSound = InDropWorkAreaFailedSound;
	DropWorkAreaSound = InDropWorkAreaSound;
}

void AExtendedControllerBase::Client_PlaySound2D_Implementation(USoundBase* Sound, float VolumeMultiplier, float PitchMultiplier)
{
	if (Sound)
	{
		UGameplayStatics::PlaySound2D(this, Sound, VolumeMultiplier * GetSoundMultiplier(), PitchMultiplier);
	}
}

void AExtendedControllerBase::ActivateAbilitiesByIndex_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, int32 InAbilityArrayIndex, const FHitResult& HitResult)
{
	if (!UnitBase)
	{
		return;
	}

	// Die StartAbility zuerst - aber nur der KI gegenueber.
	//
	// Der BroodHive traegt GA_UpgradeBuildingExtension_Slime_Free als StartAbility. Die KI drueckt
	// eigene Faehigkeiten auf demselben Gebaeude, sobald sie Rohstoffe hat, und weil
	// ActivateAbilityByInputID jede weitere ablehnt, solange eine laeuft, kam die StartAbility
	// nicht zum Zug. Sie soll EINMAL durchlaufen.
	//
	// Nur fuer bIsAi: einen menschlichen Spieler unangekuendigt fuer ein paar Sekunden
	// auszusperren waere schlimmer als das Problem. AreStartAbilitiesPending() traegt ein
	// Zeitfenster in sich, damit eine nie aktivierende StartAbility die KI nicht dauerhaft
	// aussperrt.
	if (bIsAi)
	{
		if (const AAbilityUnit* AbilityUnit = Cast<AAbilityUnit>(UnitBase))
		{
			if (AbilityUnit->AreStartAbilitiesPending())
			{
				UE_LOG(LogTemp, Verbose,
					TEXT("[StartAbility] %s: KI-Faehigkeit InputID=%d zurueckgestellt, StartAbility laeuft noch"),
					*UnitBase->GetName(), (int32)InputID);
				return;
			}
		}
	}

	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	// Ability Indicator Spawning
	int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayForUnit(UnitBase, InAbilityArrayIndex);
	if (AbilityArray.IsValidIndex(AbilityIndex))
	{
		TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityArray[AbilityIndex];
		// [Queue-on-cooldown] A click-targeted ability can only be queued if the player can still aim it,
		// so the indicator must spawn during cooldown too when UseAbilityQue is set.
		const bool bCooldownBlocksIndicator = AbilityClass
			&& UnitBase->IsAbilityOnCooldownByClass(AbilityClass)
			&& !AbilityClass->GetDefaultObject<UGameplayAbilityBase>()->UseAbilityQue;
		if (AbilityClass && !bCooldownBlocksIndicator)
		{
			const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			// Don't spawn the mouse-follow indicator for abilities that can't be activated.
			// Ask the same key gate CanActivateAbility uses -- NOT bDisabled directly: an ability that is
			// force-enabled for the team/owner (i.e. unlocked by research) still has bDisabled=true on its
			// asset, and reading the raw flag here hid the indicator for every such ability.
			// Safe on clients: the force/disable registries are replicated via
			// Client_ApplyTeamAbilityKeyToggle / Client_ApplyOwnerAbilityKeyToggle.
			// NUR fuer den eigenen Spieler zeichnen. AAbilityIndicator hat bReplicates=false
			// (AbilityIndicator.cpp), der Aktor existiert also ausschliesslich auf der Maschine, die ihn
			// spawnt. Diese Funktion ist ein Server-RPC: auf einem Listen-Server laeuft sie auch fuer die
			// Controller ANDERER Spieler, und der Host haette deren Zielmarker in seiner eigenen Welt
			// gesehen - also auch die des Gegnerteams. Fuer entfernte Clients aendert der Waechter nichts:
			// ein hier gespawnter Aktor war fuer sie ohnehin unsichtbar, ihren eigenen Marker setzt der
			// Client-Pfad in ActivateAbilities.
			if (AbilityCDO && AbilityCDO->AbilityIndicatorClass && IsLocalController() && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(AbilityCDO, UnitBase))
			{
				HandleAbilityIndicatorStart(AbilityCDO->AbilityIndicatorClass, UnitBase);
			}
		}
	}

	switch (InAbilityArrayIndex)
	{
	case 0:
		ActivateDefaultAbilities(UnitBase, InputID, HitResult);
		break;
	case 1:
		ActivateSecondAbilities(UnitBase, InputID, HitResult);
		break;
	case 2:
		ActivateThirdAbilities(UnitBase, InputID, HitResult);
		break;
	case 3:
		ActivateFourthAbilities(UnitBase, InputID, HitResult);
		break;
	default:
		break;
	}
}

void AExtendedControllerBase::ActivateDefaultAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	if (!UnitBase) return;

	// Server-side throttle to prevent spamming from clients
	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if(UnitBase->DefaultAbilities.Num())
	{
		UnitBase->ActivateAbilityByInputID(InputID, UnitBase->DefaultAbilities, HitResult, this);
	}
}

void AExtendedControllerBase::ActivateSecondAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	if (!UnitBase) return;

	// Server-side throttle to prevent spamming from clients
	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (UnitBase->SecondAbilities.Num() > 0)
	{
		UnitBase->ActivateAbilityByInputID(InputID, UnitBase->SecondAbilities, HitResult, this);
	}
}

void AExtendedControllerBase::ActivateThirdAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	if (!UnitBase) return;

	// Server-side throttle to prevent spamming from clients
	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (UnitBase->ThirdAbilities.Num() > 0)
	{
		UnitBase->ActivateAbilityByInputID(InputID, UnitBase->ThirdAbilities, HitResult, this);
	}
}

void AExtendedControllerBase::ActivateFourthAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	if (!UnitBase) return;

	// Server-side throttle to prevent spamming from clients
	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (UnitBase->FourthAbilities.Num() > 0)
	{
		UnitBase->ActivateAbilityByInputID(InputID, UnitBase->FourthAbilities, HitResult, this);
	}
}

void AExtendedControllerBase::ActivateAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>& Abilities)
{
	if (!UnitBase)
	{
		return;
	}

	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (UnitBase && Abilities.Num() > 0)
	{
		// Indicator management
		TSubclassOf<UGameplayAbility> AbilityToActivate = UnitBase->GetAbilityForInputID(InputID, Abilities);
		if (AbilityToActivate)
		{
			if (UGameplayAbilityBase* AbilityCDO = Cast<UGameplayAbilityBase>(AbilityToActivate->GetDefaultObject()))
			{
				// Skip the mouse-follow indicator for unusable abilities (see ActivateAbilitiesByIndex).
				// IsLocalController(): siehe Begruendung dort - der Marker gehoert nur dem eigenen Spieler.
				if (AbilityCDO->AbilityIndicatorClass && IsLocalController() && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(AbilityCDO, UnitBase))
				{
					HandleAbilityIndicatorStart(AbilityCDO->AbilityIndicatorClass, UnitBase);
					
					// On client, manually set the snapshot to prevent safety cleanup from destroying the indicator
					// before the server replication arrives.
					if (!HasAuthority())
					{
						UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
						UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
					}
				}
			}
		}

		UnitBase->ActivateAbilityByInputID(InputID, Abilities, FHitResult(), this);
	}
}

void AExtendedControllerBase::ActivateDefaultAbilitiesByTag(EGASAbilityInputID InputID, FGameplayTag Tag)
{
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitTags.HasAnyExact(FGameplayTagContainer(Tag)) && (Unit->TeamId == SelectableTeamId))
		{
			ActivateDefaultAbilities_Implementation(Unit, InputID, FHitResult());
		}
	}
}


TArray<TSubclassOf<UGameplayAbilityBase>> AExtendedControllerBase::GetAbilityArrayForUnit(AGASUnit* Unit, int32 InAbilityArrayIndex)
{
	if (!Unit) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	
	int32 IndexToUse = (InAbilityArrayIndex != -1) ? InAbilityArrayIndex : AbilityArrayIndex;

	switch (IndexToUse)
	{
	case 0:
		return Unit->DefaultAbilities;
	case 1:
		return Unit->SecondAbilities;
	case 2:
		return Unit->ThirdAbilities;
	case 3:
		return Unit->FourthAbilities;
	default:
		return Unit->DefaultAbilities;
	}
}

TArray<TSubclassOf<UGameplayAbilityBase>> AExtendedControllerBase::GetAbilityArrayByIndex()
{

	if (!SelectedUnits.Num()) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	
	return GetAbilityArrayForUnit(SelectedUnits[CurrentUnitWidgetIndex]);
}

TArray<UGameplayAbilityBase*> AExtendedControllerBase::GetAbilityObjectArrayByIndex()
{
	if (!SelectedUnits.Num()) return TArray<UGameplayAbilityBase*>();
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return TArray<UGameplayAbilityBase*>();
	if (!SelectedUnits[CurrentUnitWidgetIndex]) return TArray<UGameplayAbilityBase*>();

	AGASUnit* Unit = Cast<AGASUnit>(SelectedUnits[CurrentUnitWidgetIndex]);
	if (!Unit) return TArray<UGameplayAbilityBase*>();

	TArray<UGameplayAbilityBase*> AbilityObjects;
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityClasses = GetAbilityArrayByIndex();

	for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : AbilityClasses)
	{
		if (UGameplayAbilityBase* Obj = Unit->GetAbilityDisplayObject(AbilityClass))
		{
			AbilityObjects.Add(Obj);
		}
	}

	return AbilityObjects;
}

void AExtendedControllerBase::AddAbilityIndex(int Add)
{
	if (!SelectedUnits.Num()) return;
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return;
	if (!SelectedUnits[CurrentUnitWidgetIndex]) return;

	// The player scrolls by hand: an armed auto scroll must not jump somewhere else afterwards.
	DisarmAutoAbilityScroll();

	int NewIndex = AbilityArrayIndex+=Add;


	if (NewIndex < 0)
	{
		NewIndex = MaxAbilityArrayIndex;
		AddToCurrentUnitWidgetIndex(Add);
	}

	if (NewIndex == 0 && !SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num())
		NewIndex+=Add;
	
	if (NewIndex == 1 && !SelectedUnits[CurrentUnitWidgetIndex]->SecondAbilities.Num())
		NewIndex+=Add;
	 
	if (NewIndex == 2 && !SelectedUnits[CurrentUnitWidgetIndex]->ThirdAbilities.Num())
		NewIndex+=Add;
	
	if (NewIndex == 3 && !SelectedUnits[CurrentUnitWidgetIndex]->FourthAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 2 && !SelectedUnits[CurrentUnitWidgetIndex]->ThirdAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 1 && !SelectedUnits[CurrentUnitWidgetIndex]->SecondAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 0 && !SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num())
		NewIndex+=Add;

	if (NewIndex > MaxAbilityArrayIndex)
	{
		NewIndex = 0;
		AddToCurrentUnitWidgetIndex(Add);
	}
	
	AbilityArrayIndex=NewIndex;
}


// Hotkey without a selection picks a worker near the camera. Busy workers only come second: a worker that is
// repairing (or on its way to) would be pulled off the repair by the build key. Preferred are workers that
// gather (or walk to a resource / back to base with cargo) and idle ones; within a tier the closest wins.
static AUnitBase* PickWorkerForHotkey(UWorld* World, const TArray<AActor*>& AllUnits, const FVector& Position, int32 PlayerTeamId)
{
	const FMassEntityManager* EM = nullptr;
	if (UMassEntitySubsystem* MassSubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr)
	{
		EM = &MassSubsystem->GetEntityManager();
	}
	auto HasTag = [EM](const AUnitBase* Unit, const UScriptStruct* Tag)
	{
		if (!EM || !Unit->MassActorBindingComponent)
		{
			return false;
		}
		const FMassEntityHandle H = Unit->MassActorBindingComponent->GetMassEntityHandle();
		return EM->IsEntityValid(H) && DoesEntityHaveTag(*EM, H, Tag);
	};

	AUnitBase* Best = nullptr;
	int32 BestTier = MAX_int32;
	float BestDistSq = FLT_MAX;
	for (AActor* UnitActor : AllUnits)
	{
		AUnitBase* Unit = Cast<AUnitBase>(UnitActor);
		// cargo in a transporter is not selectable
		if (!Unit || !Unit->IsWorker || Unit->TeamId != PlayerTeamId || Unit->BuildArea || !Unit->CanBeSelected
			|| Unit->IsInsideTransport || Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		const UnitData::EState S = Unit->GetUnitState();
		int32 Tier = 1; // idle or anything else
		if (S == UnitData::Build || S == UnitData::GoToBuild || Unit->CurrentDraggedWorkArea
			|| HasTag(Unit, FMassStateBuildTag::StaticStruct()) || HasTag(Unit, FMassStateGoToBuildTag::StaticStruct()))
		{
			Tier = 3;
		}
		else if (S == UnitData::Repair || S == UnitData::GoToRepair
			|| HasTag(Unit, FMassStateRepairTag::StaticStruct()) || HasTag(Unit, FMassStateGoToRepairTag::StaticStruct()))
		{
			Tier = 2;
		}
		else if (S == UnitData::ResourceExtraction || S == UnitData::GoToResourceExtraction || S == UnitData::GoToBase
			|| HasTag(Unit, FMassStateResourceExtractionTag::StaticStruct())
			|| HasTag(Unit, FMassStateGoToResourceExtractionTag::StaticStruct())
			|| HasTag(Unit, FMassStateGoToBaseTag::StaticStruct()))
		{
			Tier = 0;
		}
		const float DistSq = FVector::DistSquared(Position, Unit->GetMassActorLocation());
		if (Tier < BestTier || (Tier == BestTier && DistSq < BestDistSq))
		{
			Best = Unit;
			BestTier = Tier;
			BestDistSq = DistSq;
		}
	}
	return Best;
}

void AExtendedControllerBase::GetClosestUnitTo(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID)
{
		if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

		AUnitBase* ClosestUnit = PickWorkerForHotkey(GetWorld(), RTSGameMode->AllUnits, Position, PlayerTeamId);

		if (ClosestUnit)
		{
	
			if (!bIsAi) ClosestUnit->SetSelected();
			SelectedUnits.Emplace(ClosestUnit);
			HUDBase->SetUnitSelected(ClosestUnit, bIsAi);
			AbilityArrayIndex = 0;
		}
}

void AExtendedControllerBase::ServerGetClosestUnitTo_Implementation(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID)
{
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AUnitBase* ClosestUnit = PickWorkerForHotkey(GetWorld(), RTSGameMode->AllUnits, Position, PlayerTeamId);

	// After finding the closest unit, notify the client
	ClientReceiveClosestUnit(ClosestUnit, InputID);
	//ActivateDefaultAbilities_Implementation(ClosestUnit, InputID, FHitResult());
}

void AExtendedControllerBase::ClientReceiveClosestUnit_Implementation(AUnitBase* ClosestUnit, EGASAbilityInputID InputID)
{
	if (bIsAi) return;

	if (ClosestUnit)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(ClosestUnit))
		{
			if (GASUnit->IsAnyAbilityActive())
			{
				return;
			}
		}

		ClosestUnit->SetSelected();
		SelectedUnits.Emplace(ClosestUnit);
		HUDBase->SetUnitSelected(ClosestUnit, bIsAi);

		// Check if the ability being activated requires rotation
		int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
		TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayForUnit(ClosestUnit);

		bool bIsOnCooldown = false;
		if (AbilityArray.IsValidIndex(AbilityIndex))
		{
			if (AGASUnit* GASUnit = Cast<AGASUnit>(ClosestUnit))
			{
				bIsOnCooldown = GASUnit->IsAbilityOnCooldownByClass(AbilityArray[AbilityIndex]);
			}
		}

		if (AbilityArray.IsValidIndex(AbilityIndex) && AbilityArray[AbilityIndex] && AbilityArray[AbilityIndex].GetDefaultObject()->bRotateUnitsToMouse && !bIsOnCooldown)
		{
			TArray<AUnitBase*> TargetUnits = { ClosestUnit };
			BatchSetRotateToMouseTagLocally(TargetUnits, true);
			Server_BatchSetRotateToMouseTag(TargetUnits, true);
		}
	}
	// Update your local CloseUnit reference with ClosestUnit here.
	// Example:
	// CloseUnit = ClosestUnit;
}

void AExtendedControllerBase::ActivateKeyboardAbilitiesOnCloseUnits(EGASAbilityInputID InputID, FVector CameraLocation, int PlayerTeamId, AHUDBase* HUD)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;


	if (HasAuthority())
	{
		GetClosestUnitTo(CameraLocation, PlayerTeamId, InputID);
	}
	else
	{
		// If we are on the client, request it from the server.
		ServerGetClosestUnitTo(CameraLocation, PlayerTeamId, InputID);
	}
}

void AExtendedControllerBase::ClearMassStateTagsLocally(FMassEntityHandle Entity, FMassEntityManager& EntityManager)
{
	if (!Entity.IsValid()) return;

	// Update StoredLocation to prevent the unit from running back to an old location on the client
	if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
	{
		if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
		{
			StateFrag->StoredLocation = TransformFrag->GetTransform().GetLocation();
		}
	}

	EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateBuildTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateRepairTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateEvasionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateChargingTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateCastingTag>(Entity);
	// Pause MUST be stripped before parking the unit in Idle. Idle+Pause matches NEITHER
	// UIdleStateProcessor (excludes Pause, IdleStateProcessor.cpp:59) NOR UPauseStateProcessor
	// (excludes Idle, PauseStateProcessor.cpp:64), and UZeroStateTagRecoveryProcessor excludes both
	// (:43-44) -> the entity matches no query at all, StateTimer never advances and the unit is frozen
	// permanently, with UnitClientTagSyncProcessor pinning the actor state (and therefore the animation)
	// to Pause every frame. See the same analysis at UnitMassTag.h:1917. That comment assumed every
	// Idle+Pause producer was a Pause producer; this function is the mirror case - an Idle producer that
	// did not strip Pause - and it runs on EVERY ability activation with bStopMovementOnActivation.
	EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);

	EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
}

TArray<AUnitBase*> AExtendedControllerBase::GetAndPrepareAbilityTargets(TSubclassOf<UGameplayAbilityBase> AbilityClass, int32 AbilityIndex)
{
	TArray<AUnitBase*> PotentialUnits;
	if (!AbilityClass || SelectedUnits.Num() == 0) return PotentialUnits;

	const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
    
	// 1. Filtering & Client-Side Prediction Reset
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (Unit && Unit->CanActivateAbilities && !Unit->IsWorker)
		{
			bool bUnitOnCooldown = false;
			AGASUnit* GASUnit = Cast<AGASUnit>(Unit);
			if (GASUnit)
			{
				TArray<TSubclassOf<UGameplayAbilityBase>> UnitAbilityArray = GetAbilityArrayForUnit(Unit);
				if (UnitAbilityArray.IsValidIndex(AbilityIndex))
				{
					bUnitOnCooldown = GASUnit->IsAbilityOnCooldownByClass(UnitAbilityArray[AbilityIndex]);
				}
			}

			// [Queue-on-cooldown] With UseAbilityQue the press must still reach the unit while the
			// ability is on cooldown: AGASUnit::ActivateAbilityByInputID enqueues it when
			// TryActivateAbilityByClass fails and retries after AbilityReactivationThrottle. Filtering
			// the unit out here left TargetUnits empty, so the press never arrived anywhere at all.
			if (!bUnitOnCooldown || AbilityCDO->UseAbilityQue)
			{
				PotentialUnits.Add(Unit);

				// A press that only gets QUEUED must not run the client-side prediction reset below -
				// the unit keeps doing what it is doing until the queued ability actually starts.
				// Cooldown counts as "queued for later" too.
				const bool bWillQueue = GASUnit && AbilityCDO->UseAbilityQue
					&& (GASUnit->IsAnyAbilityActive() || bUnitOnCooldown);

				// [Cast-reset fix] Neither may a press that will be DROPPED. With UseAbilityQue == false
				// and an ability already running, ActivateAbilityByInputID returns early and the caller
				// drops the press - but ClearMassStateTagsLocally has by then already stripped
				// FMassStateCastingTag and parked the entity in Idle, so the RUNNING cast loses its
				// state and its StateTimer restarts once the tag returns. Measured on GA_Siege_Tank_AH
				// (CastTime 3.5 s): 3.70 s for a single press, 5.49 s with 4 extra presses, 6.27 s with 10.
				const bool bWillBeDropped = GASUnit && !AbilityCDO->UseAbilityQue
					&& !AbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive();

				// Beside the slot nothing stops: clearing the state tags here wiped the running production cast.
				if (!bWillQueue && !bWillBeDropped && AbilityCDO->bStopMovementOnActivation && !AbilityCDO->bRunsBesideAbilitySlot && Unit->MassActorBindingComponent)
				{
					FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						ClearMassStateTagsLocally(Entity, MassSubsystem->GetMutableEntityManager());
					}
				}
			}
		}
	}

	// 2. Filter by AbilitySelectionTag
	TArray<AUnitBase*> FinalUnits;
	if (PotentialUnits.Num() > 0)
	{
		AUnitBase* CurrentUnit = SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) ? SelectedUnits[CurrentUnitWidgetIndex] : SelectedUnits[0];
		
		for (AUnitBase* Unit : PotentialUnits)
		{
			if (Unit->AbilitySelectionTag == CurrentUnit->AbilitySelectionTag)
			{
				FinalUnits.Add(Unit);
			}
		}

		// Fallback: if no unit matches the tag (or all do), take the filtered potential units
		if (FinalUnits.Num() == 0) FinalUnits = PotentialUnits;
	}

	// 3. Apply Batch Rotation Tag if defined in CDO
	if (AbilityCDO->bRotateUnitsToMouse && FinalUnits.Num() > 0)
	{
		BatchSetRotateToMouseTagLocally(FinalUnits, true);
		Server_BatchSetRotateToMouseTag(FinalUnits, true);
	}

	return FinalUnits;
}

bool AExtendedControllerBase::GetAbilityHitResultForAI(FHitResult& OutHit) const
{
	const APawn* AgentPawn = GetPawn();
	UWorld* World = GetWorld();
	if (!AgentPawn || !World)
	{
		return false;
	}

	const FVector Origin = AgentPawn->GetActorLocation();
	const FVector Start = Origin + FVector(0.f, 0.f, 1000.f);
	const FVector End = Origin - FVector(0.f, 0.f, 100000.f);

	FCollisionQueryParams Params;
	Params.AddIgnoredActor(AgentPawn);

	if (World->LineTraceSingleByChannel(OutHit, Start, End, ECC_Visibility, Params) && OutHit.bBlockingHit)
	{
		return true;
	}

	// No ground below the agent (it can drift past the landscape edge). Hand back its own position as a
	// blocking hit anyway: the placement checks in DropWorkAreaForUnit then reject it properly, instead of
	// the ability silently doing nothing because the hit was invalid.
	OutHit = FHitResult();
	OutHit.bBlockingHit = true;
	OutHit.Location = Origin;
	OutHit.ImpactPoint = Origin;
	OutHit.TraceStart = Start;
	OutHit.TraceEnd = End;
	return true;
}

void AExtendedControllerBase::ActivateKeyboardAbilitiesOnMultipleUnits(EGASAbilityInputID InputID)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (AltIsPressed || IsCtrlPressed)
	{
		// DIAGNOSE Hotkey-Klemmer (28.11.2026, bleibt bis abbestellt): eine Zahl-Taste, die wegen eines
		// Modifikator-Flags nichts tut. Siehe LogHotkeyNoEffect.
		if (IsLocalController() && !bIsAi)
		{
			UE_LOG(LogTemp, Warning, TEXT("[HotkeyDiag] Key %d blocked: Alt=%d Ctrl=%d"), static_cast<int32>(InputID), AltIsPressed ? 1 : 0, IsCtrlPressed ? 1 : 0);
		}
		return;
	}

	// 1. Identify the ability class from the current selection and InputID
	int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayByIndex();
	TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityArray.IsValidIndex(AbilityIndex) ? AbilityArray[AbilityIndex] : nullptr;

	FHitResult Hit;
	if (bIsAi)
	{
		// The agent has no cursor, so the ground under its pawn stands in for the click position.
		// That is the same spot ARLAgent drops the work area at, so decision and placement agree.
		GetAbilityHitResultForAI(Hit);
	}
	else if (IsLocalController())
	{
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
	}
	else
	{
		Hit.ImpactPoint = ReplicatedMouseLocation;
		Hit.Location = ReplicatedMouseLocation;
	}

	if (IsLocalController() && AbilitySound)
	{
		UGameplayStatics::PlaySound2D(this, AbilitySound, GetSoundMultiplier());
	}
	
	bool bActivatedAny = false;

	if (SelectedUnits.Num() > 0)
	{
		// Validate CurrentUnitWidgetIndex is within bounds
		if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num())
		{
			CurrentUnitWidgetIndex = 0;
		}

		AUnitBase* CurrentUnit = SelectedUnits[CurrentUnitWidgetIndex];

		// A human picks WHICH worker builds by focusing it, so the single-unit path below is right for a
		// player and stays untouched. The agent has no focus: it selects every worker it owns and the
		// press always landed on SelectedUnits[0] - the same worker every single time. Whenever that one
		// worker was walking, mining or already carrying a build order, EVERY build attempt failed
		// silently while dozens of idle workers stood next to it. That is why whole factions produced
		// nothing: no pod, so CtrlQ stays 0, so the worker AND combat rules are all blocked at once.
		if (bIsAi && CurrentUnit && CurrentUnit->IsWorker)
		{
			for (AUnitBase* Candidate : SelectedUnits)
			{
				if (!IsValid(Candidate) || !Candidate->IsWorker || !Candidate->CanActivateAbilities)
				{
					continue;
				}
				// Skip anyone already committed to a build. A worker that is dragging a ghost OR already
				// assigned to a site must not be handed a second order: taking it re-points its BuildArea,
				// which purges it from the previous site, and that site then stands at zero workers and is
				// abandoned. That is how sites piled up unmanned while the agent kept ordering more.
				if (Candidate->CurrentDraggedWorkArea || Candidate->BuildArea ||
					Candidate->GetUnitState() == UnitData::Dead)
				{
					continue;
				}

				CurrentUnit = Candidate;
				break;
			}
		}
		else if (CurrentUnit && CurrentUnit->IsWorker && SelectedUnits.Num() > 1)
		{
			// A player with several workers selected: the build key goes to the focused worker - unless that
			// one is busy building (it would leave its site) or repairing. Then take a free worker of the
			// selection, a repairing one only when no free one is there.
			// The Mass state tag is the truth: a worker sent to repair while a placeholder state ran gets the
			// GoToRepair TAG at once, but its actor UnitState keeps the old value for a while - it then looked
			// free, was picked first and the build key pulled it off the repair. Check both.
			UMassEntitySubsystem* StateMassSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
			auto HasStateTag = [StateMassSubsystem](const AUnitBase* W, const UScriptStruct* Tag)
			{
				if (!StateMassSubsystem || !W->MassActorBindingComponent)
				{
					return false;
				}
				const FMassEntityManager& EM = StateMassSubsystem->GetEntityManager();
				const FMassEntityHandle H = W->MassActorBindingComponent->GetMassEntityHandle();
				return EM.IsEntityValid(H) && DoesEntityHaveTag(EM, H, Tag);
			};
			auto IsBuilding = [&HasStateTag](const AUnitBase* W)
			{
				const UnitData::EState S = W->GetUnitState();
				return W->CurrentDraggedWorkArea || W->BuildArea || S == UnitData::Build || S == UnitData::GoToBuild
					|| HasStateTag(W, FMassStateBuildTag::StaticStruct()) || HasStateTag(W, FMassStateGoToBuildTag::StaticStruct());
			};
			auto IsRepairing = [&HasStateTag](const AUnitBase* W)
			{
				const UnitData::EState S = W->GetUnitState();
				return S == UnitData::Repair || S == UnitData::GoToRepair
					|| HasStateTag(W, FMassStateRepairTag::StaticStruct()) || HasStateTag(W, FMassStateGoToRepairTag::StaticStruct());
			};
			if (IsBuilding(CurrentUnit) || IsRepairing(CurrentUnit))
			{
				AUnitBase* Repairing = nullptr;
				AUnitBase* Free = nullptr;
				for (AUnitBase* Candidate : SelectedUnits)
				{
					if (!IsValid(Candidate) || !Candidate->IsWorker || !Candidate->CanActivateAbilities
						|| Candidate->GetUnitState() == UnitData::Dead || IsBuilding(Candidate))
					{
						continue;
					}
					if (!IsRepairing(Candidate))
					{
						Free = Candidate;
						break;
					}
					if (!Repairing)
					{
						Repairing = Candidate;
					}
				}
				if (Free)
				{
					CurrentUnit = Free;
				}
				else if (Repairing && IsBuilding(CurrentUnit))
				{
					CurrentUnit = Repairing;
				}
			}
		}

		// Special case: if the currently focused unit is a worker, we only activate for it
		if (CurrentUnit && CurrentUnit->IsWorker && CurrentUnit->CanActivateAbilities)
		{
			if (AGASUnit* GASUnit = Cast<AGASUnit>(CurrentUnit))
			{
				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
			}
			bActivatedAny = true;
			if (IsLocalController() && HUDBase)
			{
				HUDBase->SetUnitSelected(CurrentUnit, bIsAi);
				CurrentUnitWidgetIndex = 0;
				SelectedUnits = HUDBase->SelectedUnits;
			}
		}
		else if (bIsAi)
		{
			// The batch path below resolves ONE ability class from the focused unit and then only
			// activates units that own exactly that class. A player focuses deliberately, so that is
			// correct for him - but the agent selects a whole tag group at once. With a CarapacePod first
			// in the selection the class became "build NeedleWing", and the LarvalPods - the only thing
			// that makes workers - were never pressed at all. Measured: BroodMite_Priority fired 114
			// times, every LarvalPod sat Idle with timer 0, and the Xeno ran down to ZERO workers.
			// Resolve the ability per unit instead, so every producer runs its own slot.
			for (AUnitBase* Unit : SelectedUnits)
			{
				if (!IsValid(Unit) || Unit->IsWorker || !Unit->CanActivateAbilities ||
					Unit->GetUnitState() == UnitData::Dead)
				{
					continue;
				}

				const TArray<TSubclassOf<UGameplayAbilityBase>> UnitAbilities = GetAbilityArrayForUnit(Unit);
				if (!UnitAbilities.IsValidIndex(AbilityIndex) || !UnitAbilities[AbilityIndex])
				{
					continue;
				}

				AGASUnit* GASUnit = Cast<AGASUnit>(Unit);
				if (!GASUnit)
				{
					continue;
				}

				const UGameplayAbilityBase* UnitAbilityCDO = UnitAbilities[AbilityIndex]->GetDefaultObject<UGameplayAbilityBase>();
				if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle)
				{
					continue;
				}
				if (UnitAbilityCDO && !UnitAbilityCDO->UseAbilityQue && !UnitAbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive())
				{
					continue;
				}

				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
				bActivatedAny = true;
			}
		}
		else
		{
			// Batch activation logic for non-workers
			TArray<AUnitBase*> TargetUnits = GetAndPrepareAbilityTargets(AbilityClass, AbilityIndex);

			if (TargetUnits.Num() > 0)
			{
				const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				
				for (AUnitBase* Unit : TargetUnits)
				{
					if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
					{
						// Strict throttle for re-activation to ensure consistency between host and client
						if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle)
						{
							continue;
						}

						if (!AbilityCDO->UseAbilityQue && !AbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive())
						{
							continue;
						}

						GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
						GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
						ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
						bActivatedAny = true;
					}
				}
			}

			// A player fired a combat unit's ability: from now on the page may move on to the next group
			// as soon as this one has nothing left to fire (TickAutoAbilityScroll, every widget update).
			if (bActivatedAny && bAutoAbilityScroll && IsLocalController() && CurrentUnit && !CurrentUnit->IsWorker && !CurrentUnit->bIsBuilding)
			{
				AutoAbilityScrollArmedUntil = GetWorld()->GetTimeSeconds() + AutoAbilityScrollWindow;
				AutoAbilityScrollFrom = CurrentUnit;
			}
		}
	}
	else if (CameraUnitWithTag && CameraUnitWithTag->CanActivateAbilities)
	{
		if (IsLocalController())
		{
			if (!bIsAi) CameraUnitWithTag->SetSelected();
			SelectedUnits.Emplace(CameraUnitWithTag);
			if (HUDBase) HUDBase->SetUnitSelected(CameraUnitWithTag, bIsAi);
		}

		TArray<TSubclassOf<UGameplayAbilityBase>> CameraAbilityArray = GetAbilityArrayForUnit(CameraUnitWithTag);

		if (CameraAbilityArray.IsValidIndex(AbilityIndex) && CameraAbilityArray[AbilityIndex])
		{
			TSubclassOf<UGameplayAbilityBase> CameraAbilityClass = CameraAbilityArray[AbilityIndex];
			const UGameplayAbilityBase* AbilityCDO = CameraAbilityClass->GetDefaultObject<UGameplayAbilityBase>();

			if (AGASUnit* GASUnit = Cast<AGASUnit>(CameraUnitWithTag))
			{
				// Strict throttle for re-activation to ensure consistency between host and client
				if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle) return;

				if (!AbilityCDO->UseAbilityQue && GASUnit->IsAnyAbilityActive()) return;
				// [Queue-on-cooldown] With UseAbilityQue the press must reach AGASUnit::ActivateAbilityByInputID
				// even while the ability is on cooldown: TryActivateAbilityByClass fails there and the ability
				// is enqueued + retried (GASUnit.cpp). Returning here skipped the queue entirely.
				if (!AbilityCDO->UseAbilityQue && GASUnit->IsAbilityOnCooldownByClass(CameraAbilityClass)) return;
				
				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
				bActivatedAny = true;
			}
		}
	}
	else if (IsLocalController() && HUDBase)
	{
		FVector CameraLocation = GetPawn()->GetActorLocation();
		ActivateKeyboardAbilitiesOnCloseUnits(InputID, CameraLocation, SelectableTeamId, HUDBase);
	}

	if (bActivatedAny)
	{
		bUsedKeyboardAbilityBeforeClick = true;
	}
	else if (IsLocalController() && !bIsAi)
	{
		LogHotkeyNoEffect(InputID, AbilityClass);
	}
}

void AExtendedControllerBase::LogHotkeyNoEffect(EGASAbilityInputID InputID, TSubclassOf<UGameplayAbilityBase> AbilityClass) const
{
	// DIAGNOSE Hotkey-Klemmer (28.11.2026, Nutzer: "1,2,3,4 haengt manchmal, Tab repariert es"). Bleibt stehen
	// bis abbestellt. Schreibt nur, wenn eine Zahl-Taste NICHTS ausgeloest hat - zusammen mit der Tab-Zeile
	// ([HotkeyDiag] Tab ...) zeigt das, welcher Zustand klemmt: Auswahl Controller gegen HUD, Seite, Fokus.
	const AUnitBase* Focused = SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) ? SelectedUnits[CurrentUnitWidgetIndex] : nullptr;
	UE_LOG(LogTemp, Warning,
		TEXT("[HotkeyDiag] Key %d no effect: Ability=%s Sel=%d HudSel=%d WidgetIdx=%d Page=%d Unit=%s Worker=%d CanAct=%d State=%d Shift=%d"),
		static_cast<int32>(InputID), AbilityClass ? *AbilityClass->GetName() : TEXT("none"),
		SelectedUnits.Num(), HUDBase ? HUDBase->SelectedUnits.Num() : -1, CurrentUnitWidgetIndex, AbilityArrayIndex,
		Focused ? *Focused->GetName() : TEXT("none"), Focused && Focused->IsWorker ? 1 : 0,
		Focused && Focused->CanActivateAbilities ? 1 : 0, Focused ? static_cast<int32>(Focused->GetUnitState()) : -1,
		IsShiftPressed ? 1 : 0);
}

void AExtendedControllerBase::SetAbilityInputHeld(EGASAbilityInputID InputID, bool bIsHeld)
{
	if (bIsHeld)
	{
		HeldAbilityInputs.Add(InputID);
	}
	else
	{
		HeldAbilityInputs.Remove(InputID);
		Server_StopContinuousAbility(InputID, SelectedUnits);
	}
}

void AExtendedControllerBase::ClearHeldAbilityInputs()
{
	if (HeldAbilityInputs.IsEmpty()) return;

	// Copy first: SetAbilityInputHeld mutates the set while we iterate.
	TArray<EGASAbilityInputID> StillHeld = HeldAbilityInputs.Array();
	for (EGASAbilityInputID InputID : StillHeld)
	{
		SetAbilityInputHeld(InputID, false);
	}
	HeldAbilityInputs.Empty();
}

void AExtendedControllerBase::FlushPressedKeys()
{
	ClearHeldAbilityInputs();
	Super::FlushPressedKeys();
}

void AExtendedControllerBase::Server_StopContinuousAbility_Implementation(EGASAbilityInputID InputID, const TArray<AUnitBase*>& Units)
{
	for (AUnitBase* Unit : Units)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
		{
			if (GASUnit->ActivatedAbilityInstance && 
				GASUnit->ActivatedAbilityInstance->AbilityInputID == InputID &&
				GASUnit->ActivatedAbilityInstance->bIsContinuousAbility) 
			{
				GASUnit->NotifyInputReleased(InputID);
			}
		}
	}
}

void AExtendedControllerBase::SetWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform)
{
   if (!DraggedArea) return;
	
    UStaticMeshComponent* MeshComponent = DraggedArea->FindComponentByClass<UStaticMeshComponent>();
    if (!MeshComponent)
    {
        DraggedArea->SetActorTransform(NewActorTransform);
        return;
    }

    // 1) Apply transform (Location and Rotation)
    DraggedArea->SetActorTransform(NewActorTransform);
	
    // 2) Bounds neu holen (jetzt mit richtiger Weltposition und Rotation)
    FBoxSphereBounds MeshBounds = MeshComponent->Bounds;
    // „halbe Höhe“ des Meshes (inkl. Scale & Rotation, da in Weltkoordinaten)
    float HalfHeight = MeshBounds.BoxExtent.Z;

    // 3) LineTrace von etwas über dem Bodensatz des Meshes nach unten
    FVector MeshBottomWorld = MeshBounds.Origin - FVector(0.f, 0.f, HalfHeight);
    FVector TraceStart = MeshBottomWorld + FVector(0.f, 0.f, 1000.f);
    FVector TraceEnd   = MeshBottomWorld - FVector(0.f, 0.f, 100000.f);

    FHitResult HitResult;
    FCollisionQueryParams TraceParams(FName(TEXT("WorkAreaGroundTrace")), true, DraggedArea);
    //TraceParams.AddIgnoredActor(DraggedArea);
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		TraceParams.AddIgnoredActor(*It);
	}

    {
        // Iteratively ignore non-landscape hits until we find Landscape or no hit
        FHitResult LocalHit;
        FCollisionQueryParams LocalParams = TraceParams;
        FVector LocalStart = TraceStart;
        FVector LocalEnd = TraceEnd;
        const int32 MaxTries = 8;
        int32 Tries = 0;
        bool bFoundLandscape = false;
        FVector AdjustedLocation = NewActorTransform.GetLocation();
        while (Tries < MaxTries && GetWorld()->LineTraceSingleByChannel(LocalHit, LocalStart, LocalEnd, ECC_Visibility, LocalParams))
        {
            if (RTSGround::IsGround(LocalHit.GetActor()))
            {
                // Setze die neue Z-Position so, dass MeshBottomWorld auf dem Boden liegt
                float DeltaZ = LocalHit.ImpactPoint.Z - MeshBottomWorld.Z;
                AdjustedLocation.Z += DeltaZ;
                bFoundLandscape = true;
                break;
            }
            LocalParams.AddIgnoredActor(LocalHit.GetActor());
            LocalStart = LocalHit.ImpactPoint - FVector(0.f, 0.f, 1.f);
            ++Tries;
        }
        if (bFoundLandscape)
        {
            DraggedArea->SetActorLocation(AdjustedLocation);
        }
        else
        {
            UE_LOG(LogTemp, Warning, TEXT("SetWorkAreaPosition_Implementation: Kein Landscape-Boden getroffen!"));
        }
    }
	
	DraggedArea->ForceNetUpdate();
}

void AExtendedControllerBase::BroadcastWorkAreaPositionToTeam(AWorkArea* DraggedArea, const FTransform& FinalTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;
	
	UWorld* World = GetWorld();
	if (World)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(PC);
			if (!ExtPC) continue;

			// Compare the controller's selectable team against the WorkArea's team
			if (ExtPC->SelectableTeamId == DraggedArea->TeamId)
			{
				ExtPC->Client_UpdateWorkAreaPosition(DraggedArea, FinalTransform, UnitBase);
			}
		}
	}
}

void AExtendedControllerBase::Server_FinalizeWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;

	DraggedArea->AreaDropped = true;

	FTransform FinalTransform = NewActorTransform;

	if (!DraggedArea->IsExtensionArea)
	{
		// Compute grounded position on the server to ensure mesh bottom sits on ground
		FinalTransform.SetLocation(ComputeGroundedLocation(DraggedArea, NewActorTransform.GetLocation()));
	}
	
	// Only delay if both IsExtensionArea and InstantDrop are true
	if (DraggedArea->IsExtensionArea && DraggedArea->InstantDrop)
	{
		// Delay the client update by 1 second
		FTimerHandle TimerHandle;
		TWeakObjectPtr<AWorkArea> WeakDraggedArea = DraggedArea;
		TWeakObjectPtr<AUnitBase> WeakUnitBase = UnitBase;
		
		GetWorldTimerManager().SetTimer(TimerHandle, [this, WeakDraggedArea, FinalTransform, WeakUnitBase]()
		{
			if (!WeakDraggedArea.IsValid()) return;
			BroadcastWorkAreaPositionToTeam(WeakDraggedArea.Get(), FinalTransform, WeakUnitBase.Get());
		}, 1.0f, false);
	}
	else
	{
		// Execute immediately without delay
		BroadcastWorkAreaPositionToTeam(DraggedArea, FinalTransform, UnitBase);
	}
}

void AExtendedControllerBase::Multicast_ApplyWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;

	DraggedArea->SetActorTransform(NewActorTransform);

	//UnitBase->ShowWorkAreaIfNoFog(DraggedArea);
}

void AExtendedControllerBase::Client_UpdateWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea || !UnitBase) return;
	DraggedArea->SetActorTransform(NewActorTransform);

	UnitBase->ShowWorkAreaIfNoFog_Implementation(DraggedArea);
	
}

FVector AExtendedControllerBase::ComputeGroundedLocation(AWorkArea* DraggedArea, const FVector& DesiredLocation) const
{
	if (!DraggedArea) return DesiredLocation;

	UStaticMeshComponent* MeshComponent = DraggedArea->FindComponentByClass<UStaticMeshComponent>();
	if (!MeshComponent)
	{
		return DesiredLocation; // No mesh, use desired location as-is
	}

	// Use current bounds to understand bottom offset from actor location
	const FBoxSphereBounds MeshBounds = MeshComponent->CalcBounds(MeshComponent->GetComponentTransform());
	const float HalfHeight = MeshBounds.BoxExtent.Z;
	const float CurrentBottomZ = MeshBounds.Origin.Z - HalfHeight;
	const float OffsetActorToBottom = CurrentBottomZ - DraggedArea->GetActorLocation().Z; // how far below actor loc the mesh bottom currently is

	// Trace straight down from above the desired XY to find ground (Landscape only)
	const FVector TraceStart = FVector(DesiredLocation.X, DesiredLocation.Y, DesiredLocation.Z + 2000.f);
	const FVector TraceEnd   = FVector(DesiredLocation.X, DesiredLocation.Y, DesiredLocation.Z - 10000.f);

	FHitResult Hit;
	FVector Result = DesiredLocation;
	if (UWorld* World = DraggedArea->GetWorld())
	{
		FCollisionQueryParams Params(FName(TEXT("WorkArea_GroundTrace")), true, DraggedArea);
		// Ignore all WorkAreas so we hit world
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			Params.AddIgnoredActor(*It);
		}

		// Iteratively ignore non-landscape hits until we find Landscape or no hit
		const int32 MaxTries = 8;
		int32 Tries = 0;
		FCollisionQueryParams LocalParams = Params;
		FVector LocalStart = TraceStart;
		FVector LocalEnd = TraceEnd;
		FString ZuletztGetroffen = TEXT("nichts");
		while (Tries < MaxTries && World->LineTraceSingleByChannel(Hit, LocalStart, LocalEnd, ECC_Visibility, LocalParams))
		{
			if (RTSGround::IsGround(Hit.GetActor()))
			{
				Result.Z = Hit.ImpactPoint.Z - OffsetActorToBottom;
				return Result;
			}
			// Not a landscape: ignore and continue tracing further down from just below this hit
			ZuletztGetroffen = Hit.GetActor() ? Hit.GetActor()->GetClass()->GetName() : TEXT("<ohne Aktor>");
			LocalParams.AddIgnoredActor(Hit.GetActor());
			LocalStart = Hit.ImpactPoint - FVector(0.f, 0.f, 1.f);
			++Tries;
		}

		// RUECKFALL: kein Landschaftstreffer in MaxTries Versuchen.
		//
		// Vorher wurde hier DesiredLocation unveraendert zurueckgegeben - damit landet der
		// AKTORPUNKT auf der Wunschhoehe statt der Mesh-UNTERKANTE, und der Mesh steckt um
		// OffsetActorToBottom im Boden. Genau das ist das gemeldete "zu tief gestartet": es
		// trifft nur zu, wenn der Strahl versagt, deshalb sass die Vorschau meistens richtig.
		// Ein Strahl versagt hier, wenn acht Nicht-Landschaft-Treffer uebereinanderliegen -
		// PCG-Volumen fangen ECC_Visibility ab und sind der bekannte Fall dafuer.
		//
		// Jetzt wird wenigstens dieselbe Rechnung wie beim Treffer angewandt, nur mit der
		// Wunschhoehe als Boden. Das ist nicht so gut wie ein echter Treffer, aber es setzt die
		// Unterkante auf den Boden statt den Pivot.
		Result.Z = DesiredLocation.Z - OffsetActorToBottom;

	}
	return Result;
}


AActor* AExtendedControllerBase::CheckForSnapOverlap(AWorkArea* DraggedActor, const FVector& TestLocation)
{
	if (!DraggedActor) return nullptr;

	// Get the bounding box of DraggedActor’s mesh
	UStaticMeshComponent* DraggedMesh = DraggedActor->FindComponentByClass<UStaticMeshComponent>();
	if (!DraggedMesh) return nullptr;

	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size
	// We'll test with a BoxOverlap at the new position
	TArray<AActor*> OverlappedActors;

	// Ueber die Geometrie statt ueber die Kollision - siehe GatherBlockersByBounds.
	GatherBlockersByBounds(GetWorld(), TestLocation, Extent, TArray<AActor*>(), OverlappedActors);
	const bool bAnyOverlap = OverlappedActors.Num() > 0;

	if (bAnyOverlap)
	{
		for (AActor* Overlapped : OverlappedActors)
		{
			if (!Overlapped || Overlapped == DraggedActor)
				continue;

			// If it’s a WorkArea or Building, it's a snap-relevant overlap
			if (Cast<AWorkArea>(Overlapped) || Cast<ABuildingBase>(Overlapped))
			{
				return Overlapped; // Return the first relevant overlap
			}
		}
	}

	return nullptr; // No relevant overlaps
}


void AExtendedControllerBase::SnapToActor(AWorkArea* DraggedActor, AActor* OtherActor, UStaticMeshComponent* OtherMesh)
{
    if (!DraggedActor || !OtherActor || DraggedActor == OtherActor)
        return;

    // Throttle initiating a new snap target to avoid flicker
    const float Now = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
    const bool bTryingNewTarget = (CurrentSnapActor != OtherActor);
    if (bTryingNewTarget && Now < NextAllowedSnapTime)
    {
        return;
    }

    // 1) Get the dragged mesh
    UStaticMeshComponent* DraggedMesh = DraggedActor->Mesh;
    if (!DraggedMesh)
    {
        UE_LOG(LogTemp, Warning, TEXT("DraggedActor has no StaticMeshComponent!"));
        return;
    }

    // 2) Compute each actor's bounds in world space
    const FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
    const FVector DraggedCenter = DraggedBounds.Origin;
    const FVector DraggedExtent = DraggedBounds.BoxExtent; // half-size in X, Y, Z
    const FVector CenterToActorOffset = DraggedCenter - DraggedActor->GetActorLocation(); // place actor so mesh center lands where we compute

    FVector OtherCenter, OtherExtent;
    if (OtherMesh)
    {
        const FBoxSphereBounds OtherBounds = OtherMesh->CalcBounds(OtherMesh->GetComponentTransform());
        OtherCenter = OtherBounds.Origin;
        OtherExtent = OtherBounds.BoxExtent;
    }
    else
    {
        if (!GetActorBoundsForSnap(OtherActor, OtherCenter, OtherExtent))
        {
            UE_LOG(LogTemp, Warning, TEXT("SnapToActor: Could not derive bounds for OtherActor %s"), *OtherActor->GetName());
            return;
        }
    }

    // Determine effective gap (allow per-building adjustment)
    float EffectiveGap = SnapGap;
    ABuildingBase* TargetBuilding = Cast<ABuildingBase>(OtherActor);
    if (TargetBuilding)
    {
        EffectiveGap = FMath::Max(0.f, SnapGap + TargetBuilding->SnapGapAdjustment);

        // Treat the building like a cube with length/width = CapsuleRadius*2.
        // Use the capsule as the footprint when available and take actor location as center.
        if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
        {
            float R = Capsule->GetScaledCapsuleRadius();
            if (TargetBuilding->MassActorBindingComponent)
            {
                R += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
            }
            OtherExtent.X = R;
            OtherExtent.Y = R;
            OtherCenter = TargetBuilding->GetMassActorLocation();
        }
    }

    // Prevent vertical/on-top stacking: compute a "too close" threshold based on target footprint
    float TooCloseThreshold = 0.f;
    {
        float CandidateRadius = FMath::Max(OtherExtent.X, OtherExtent.Y);
        if (TargetBuilding)
        {
            if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
            {
                CandidateRadius = Capsule->GetScaledCapsuleRadius();
                if (TargetBuilding->MassActorBindingComponent)
                {
                    CandidateRadius += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
                }
            }
        }
        TooCloseThreshold = CandidateRadius * (2.f / 3.f);
    }

    // 3) Mouse reference on ground
    FVector Ref = DraggedActor->GetActorLocation();
    {
        FHitResult CursorHit;
        if (GetHitResultUnderCursor(ECC_Visibility, false, CursorHit))
        {
            Ref = CursorHit.Location;
        }
        else
        {
            // Fallback: deproject and trace to ground
            FVector MousePos, MouseDir;
            if (DeprojectMousePositionToWorld(MousePos, MouseDir))
            {
                const FVector TraceStart = MousePos;
                const FVector TraceEnd = TraceStart + MouseDir * 1000000.f;
                FCollisionQueryParams Params;
                for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
                {
                    Params.AddIgnoredActor(*It);
                }
                FHitResult GroundHit;
                if (GetWorld() && GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params))
                {
                    Ref = GroundHit.Location;
                }
            }
        }
    }

    // Constrain reference to NavMesh; if not on nav, do not move (freeze)
    if (UWorld* World = GetWorld())
    {
        if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
        {
            FNavLocation NavLoc;
            if (NavSys->ProjectPointToNavigation(Ref, NavLoc, FVector(100.f,100.f,300.f)))
            {
                Ref = NavLoc.Location;
            }
            else
            {
                return; // cursor not over navmesh; stop snapping/moving
            }
        }
    }

    // 4) Dynamic release: based on MOUSE to TARGET center
    const float DragXY = FMath::Max(DraggedExtent.X, DraggedExtent.Y);
    const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
    const float ReleaseThreshold = DragXY + OtherXY + 150.f;
    const float MouseToTarget = FVector::Dist2D(Ref, OtherCenter);
    const float NowTime = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);

    // Debounced unsnap: require sustained time beyond release threshold
    if (MouseToTarget > ReleaseThreshold)
    {
        if (LastBeyondReleaseTime < 0.f)
        {
            LastBeyondReleaseTime = NowTime;
        }
        const float Elapsed = NowTime - LastBeyondReleaseTime;
        if (Elapsed >= UnsnapGraceSeconds)
        {
            if (CurrentSnapActor == OtherActor) { CurrentSnapActor = nullptr; }
            WorkAreaIsSnapped = false;
            LastBeyondReleaseTime = -1.f;
            // Immediately move dragged area to follow the cursor so it visually releases this frame
            FVector Desired = FVector(Ref.X, Ref.Y, DraggedActor->GetActorLocation().Z + DraggedAreaZOffset);
            const FVector GroundedFree = ComputeGroundedLocation(DraggedActor, Desired);
            DraggedActor->SetActorLocation(GroundedFree);
            return;
        }
        else
        {
            // Keep snapping while grace period not elapsed
            // Fall through to compute snap position
        }
    }
    else
    {
        // Back within threshold, reset timer
        LastBeyondReleaseTime = -1.f;
    }

    // If this is a new target, apply an acquire hysteresis (tighter threshold) to commit the snap
    const float AcquireThreshold = ReleaseThreshold * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
    if (bTryingNewTarget && MouseToTarget > AcquireThreshold)
    {
        return;
    }

    // 5) Axis-aligned snapping (consistent gap, corrected for actor/center offset)
    FVector SnappedActorLocation = DraggedActor->GetActorLocation();

    const float XOffset = DraggedExtent.X + OtherExtent.X + EffectiveGap;
    const float YOffset = DraggedExtent.Y + OtherExtent.Y + EffectiveGap;

    const float dx = FMath::Abs(Ref.X - OtherCenter.X);
    const float dy = FMath::Abs(Ref.Y - OtherCenter.Y);

    FVector DesiredCenter = DraggedCenter; // start from current center
    if (dx < dy)
    {
        // Closer on X, keep same X to align columns
        DesiredCenter.X = OtherCenter.X;
        // Offset Y so they’re side-by-side, choose side from reference point
        const float SignY = (Ref.Y >= OtherCenter.Y) ? 1.f : -1.f;
        DesiredCenter.Y = OtherCenter.Y + SignY * YOffset;
    }
    else
    {
        // Closer on Y, keep same Y to align rows
        DesiredCenter.Y = OtherCenter.Y;
        // Offset X side from reference point
        const float SignX = (Ref.X >= OtherCenter.X) ? 1.f : -1.f;
        DesiredCenter.X = OtherCenter.X + SignX * XOffset;
    }

    // Convert desired center to actor location
    SnappedActorLocation.X = DesiredCenter.X - CenterToActorOffset.X;
    SnappedActorLocation.Y = DesiredCenter.Y - CenterToActorOffset.Y;

    // Safety: if the resulting center is still too close to the target center, push out along the dominant axis
    {
        const FVector ResultingCenter = FVector(
            SnappedActorLocation.X + CenterToActorOffset.X,
            SnappedActorLocation.Y + CenterToActorOffset.Y,
            0.f);
        const float CenterDist2D = FVector::Dist2D(ResultingCenter, FVector(OtherCenter.X, OtherCenter.Y, 0.f));
        if (CenterDist2D < TooCloseThreshold)
        {
            if (dx < dy)
            {
                // We aligned X to target; push along Y further
                const float SignY = (Ref.Y >= OtherCenter.Y) ? 1.f : -1.f;
                DesiredCenter.Y = OtherCenter.Y + SignY * (YOffset + (TooCloseThreshold - CenterDist2D));
            }
            else
            {
                // We aligned Y to target; push along X further
                const float SignX = (Ref.X >= OtherCenter.X) ? 1.f : -1.f;
                DesiredCenter.X = OtherCenter.X + SignX * (XOffset + (TooCloseThreshold - CenterDist2D));
            }
            SnappedActorLocation.X = DesiredCenter.X - CenterToActorOffset.X;
            SnappedActorLocation.Y = DesiredCenter.Y - CenterToActorOffset.Y;
        }
    }

    // Ensure snapped position lies on NavMesh; if not, do not move (freeze)
    if (UWorld* World = GetWorld())
    {
        if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
        {
            FNavLocation NavLoc;
            if (NavSys->ProjectPointToNavigation(SnappedActorLocation, NavLoc, FVector(100.f,100.f,300.f)))
            {
                // Use projected XY from navmesh
                SnappedActorLocation.X = NavLoc.Location.X;
                SnappedActorLocation.Y = NavLoc.Location.Y;
            }
            else
            {
                return; // final snapped spot not on navmesh
            }
        }
    }

    const FVector GroundedSnap = ComputeGroundedLocation(DraggedActor, SnappedActorLocation);

    // ---- Validate collision BEFORE committing placement ----
    // Prepare arrays for overlap query
    TArray<AActor*> ActorsToIgnore;
    ActorsToIgnore.Add(DraggedActor);
    ActorsToIgnore.Add(OtherActor);

    TArray<AActor*> OverlappingActors;
    bool bWouldOverlap = false;

    // Perform box overlap at the prospective snapped position using the dragged actor's half-extents
    {
        // Inflate extents by SnapGap so we respect the required clearance in XY
        const FVector InflatedExtent(DraggedExtent.X + SnapGap, DraggedExtent.Y + SnapGap, DraggedExtent.Z);
        // Build explicit object type filters (WorldStatic, WorldDynamic, PhysicsBody, Pawn)
        TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

        // Test around the prospective mesh center (actor location + center offset)
        const FVector ProspectiveCenter = GroundedSnap + CenterToActorOffset;

        // Ueber die Geometrie statt ueber die Kollision - siehe GatherBlockersByBounds.
        GatherBlockersByBounds(GetWorld(), ProspectiveCenter, InflatedExtent, ActorsToIgnore, OverlappingActors);
        const bool bSuccess = OverlappingActors.Num() > 0;

        if (bSuccess)
        {
            for (AActor* Overlapped : OverlappingActors)
            {
                if (!Overlapped || Overlapped == DraggedActor || Overlapped == OtherActor || RTSGround::IsGround(Overlapped))
                {
                    continue;
                }
                if (Cast<AWorkArea>(Overlapped) || Cast<ABuildingBase>(Overlapped))
                {
                    bWouldOverlap = true;
                    break;
                }
            }
        }
    }

    if (!bWouldOverlap)
    {
        // Safe to place: commit the snapped location
        DraggedActor->SetActorLocation(GroundedSnap);
        WorkAreaIsSnapped = true;

        const bool bWasDifferentTarget = (CurrentSnapActor != OtherActor);
        CurrentSnapActor = OtherActor;
        if (bWasDifferentTarget)
        {
            const float NowLocal = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
            NextAllowedSnapTime = NowLocal + FMath::Max(0.f, SnapCooldownSeconds);
        }
    }
    else
    {
        // Invalid snap: immediately unsnap and move to a free, grounded cursor position
        WorkAreaIsSnapped = false;
        if (CurrentSnapActor == OtherActor)
        {
            CurrentSnapActor = nullptr;
        }

        // Follow the cursor without snapping so we never leave the actor overlapping this frame
        FVector FreeDesired = FVector(Ref.X, Ref.Y, DraggedActor->GetActorLocation().Z + DraggedAreaZOffset);
        const FVector FreeGrounded = ComputeGroundedLocation(DraggedActor, FreeDesired);
        DraggedActor->SetActorLocation(FreeGrounded);
    }
}


// ---------------- Simplified helper implementations for MoveWorkArea_Local ----------------

bool AExtendedControllerBase::TraceMouseToGround(FVector& OutMouseGround, FHitResult& OutHit) const
{
    OutMouseGround = FVector::ZeroVector;

    FVector MousePosition, MouseDirection;
    if (!DeprojectMousePositionToWorld(MousePosition, MouseDirection))
    {
        return false;
    }

    const FVector Start = MousePosition;
    const FVector End = Start + MouseDirection * 1000000.f;

    FCollisionQueryParams Params(SCENE_QUERY_STAT(MoveWorkAreaTrace), true);
    Params.bTraceComplex = true;

    // Ignore all actors of class AWorkArea
    for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
    {
        Params.AddIgnoredActor(*It);
    }

    if (!GetWorld()->LineTraceSingleByChannel(OutHit, Start, End, ECC_Visibility, Params))
    {
        return false;
    }

    if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
    {
        FNavLocation NavLoc;
        if (NavSys->ProjectPointToNavigation(OutHit.Location, NavLoc, FVector(100.f, 100.f, 300.f)))
        {
            OutMouseGround = NavLoc.Location;
            return true;
        }
    }

    return false;
}

bool AExtendedControllerBase::TraceMouseToLandscape(FVector& OutPoint, FHitResult& OutHit, ECollisionChannel Kanal) const
{
	OutPoint = FVector::ZeroVector;
	UWorld* Welt = GetWorld();
	if (!Welt) return false;

	FVector MausPos, MausRichtung;
	if (!DeprojectMousePositionToWorld(MausPos, MausRichtung)) return false;

	FCollisionQueryParams Params(SCENE_QUERY_STAT(TraceMouseToLandscape), true);
	Params.bTraceComplex = true;
	for (TActorIterator<AWorkArea> It(Welt); It; ++It) { Params.AddIgnoredActor(*It); }

	// Schleife statt LineTraceMultiByChannel: das Multi hoert beim ERSTEN blockierenden Treffer auf,
	// die Landschaft dahinter taucht also nie in der Liste auf. Gemessen: Treffer=0 Getroffen=None,
	// sobald der Zeiger ueber dem Gebaeude stand - und weil der Aufrufer dann mit return aussteigt,
	// blieb der Marker am Gebaeude stehen. Jeder Nicht-Landschafts-Treffer wandert deshalb auf die
	// Ignorierliste und der Strahl laeuft weiter.
	const FVector Ende = MausPos + MausRichtung * 1000000.f;
	for (int32 Versuch = 0; Versuch < 12; ++Versuch)
	{
		FHitResult Treffer;
		if (!Welt->LineTraceSingleByChannel(Treffer, MausPos, Ende, Kanal, Params))
		{
			return false;
		}
		if (RTSGround::IsGround(Treffer.GetActor()))
		{
			OutHit = Treffer;
			OutPoint = Treffer.Location;
			return true;
		}
		if (!Treffer.GetActor())
		{
			return false;
		}
		Params.AddIgnoredActor(Treffer.GetActor());
	}
	return false;
}

bool AExtendedControllerBase::SnapPointToLandscape(FVector InPoint, FVector& OutPoint, ECollisionChannel Kanal) const
{
	OutPoint = InPoint;
	UWorld* Welt = GetWorld();
	if (!Welt)
	{
		return false;
	}

	// Senkrecht von oben nach unten statt entlang des Mausstrahls: steht der Zeiger ueber einer
	// Einheit, liegt der Treffer auf DEREN Dach - der Punkt darunter ist genau die Stelle, die der
	// Spieler meint. Mehrfachtreffer, weil zwischen Start und Boden noch Einheiten liegen koennen.
	const FVector Start = InPoint + FVector(0.f, 0.f, 20000.f);
	const FVector Ende  = InPoint - FVector(0.f, 0.f, 50000.f);

	FCollisionQueryParams Params(SCENE_QUERY_STAT(SnapPointToLandscape), true);
	Params.bTraceComplex = true;

	// Gleiche Schleife wie in TraceMouseToLandscape - aus demselben Grund: ein Multi-Trace endet am
	// ersten Blocker, und von oben ist das das Dach der Einheit, nicht der Boden darunter.
	for (int32 Versuch = 0; Versuch < 12; ++Versuch)
	{
		FHitResult Treffer;
		if (!Welt->LineTraceSingleByChannel(Treffer, Start, Ende, Kanal, Params))
		{
			return false;
		}
		if (RTSGround::IsGround(Treffer.GetActor()))
		{
			OutPoint = Treffer.Location;
			return true;
		}
		if (!Treffer.GetActor())
		{
			return false;
		}
		Params.AddIgnoredActor(Treffer.GetActor());
	}

	return false;
}

bool AExtendedControllerBase::TraceMouseToHorizontalPlane(float PlaneZ, FVector& OutPoint) const
{
	// Schnittpunkt des Mausstrahls mit einer WAAGERECHTEN Ebene statt mit dem Gelaende.
	//
	// TraceMouseToGround schiesst gegen die Landschaft: auf erhoehtem Boden trifft der Strahl
	// frueher, der Punkt wandert also zur Kamera hin. Beim Ziehen einer Formation ueber einen
	// Huegel verschob sich die gezeichnete Linie dadurch mit der Gelaendehoehe. Eine feste Ebene
	// haelt die XY-Lage genau dort, wo der Mauszeiger steht.
	FVector MausOrt, MausRichtung;
	if (!DeprojectMousePositionToWorld(MausOrt, MausRichtung))
	{
		return false;
	}

	// Blickt der Strahl (fast) parallel zur Ebene, gibt es keinen brauchbaren Schnittpunkt.
	if (FMath::IsNearlyZero(MausRichtung.Z, 1e-4f))
	{
		return false;
	}

	const float Strecke = (PlaneZ - MausOrt.Z) / MausRichtung.Z;
	if (Strecke <= 0.f)
	{
		return false;
	}

	OutPoint = MausOrt + MausRichtung * Strecke;
	return true;
}

bool AExtendedControllerBase::MaintainOrReleaseCurrentSnap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, bool bHit)
{
    if (!CurrentSnapActor)
    {
        return false; // nothing to maintain
    }

    if (!IsValid(CurrentSnapActor))
    {
        CurrentSnapActor = nullptr;
        WorkAreaIsSnapped = false;
        return false;
    }

    if (!bHit)
    {
        return false;
    }

    FVector OtherCenter, OtherExtent;
    if (!GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
    {
        CurrentSnapActor = nullptr;
        WorkAreaIsSnapped = false;
        return false;
    }

    const UStaticMeshComponent* DragMesh = DraggedWorkArea ? DraggedWorkArea->Mesh : nullptr;
    const FBoxSphereBounds DragBounds = DragMesh ? DragMesh->CalcBounds(DragMesh->GetComponentTransform()) : FBoxSphereBounds();
    const FVector DragExtent = DragBounds.BoxExtent;

    const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);
    const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
    const float ReleaseThreshold = DragXY + OtherXY + 150.f;

    const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
    const float NowTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;

    if (MouseToSnapTarget > ReleaseThreshold)
    {
        if (LastBeyondReleaseTime < 0.f)
        {
            LastBeyondReleaseTime = NowTime;
        }
        if ((NowTime - LastBeyondReleaseTime) >= UnsnapGraceSeconds)
        {
            CurrentSnapActor = nullptr;
            WorkAreaIsSnapped = false;
            LastBeyondReleaseTime = -1.f;
        }
        return false;
    }

    LastBeyondReleaseTime = -1.f;
    SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
    return true; // keep snapping this frame
}

bool AExtendedControllerBase::TrySnapViaOverlap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult)
{
    if (!DraggedWorkArea || !DraggedWorkArea->Mesh)
    {
        return false;
    }

    const FBoxSphereBounds DraggedBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const FVector Extent = DraggedBounds.BoxExtent;

    const float DraggedBoxExtentSize = Extent.Size() * 2.f;

    const float Distance = FVector::Dist(MouseGround, DraggedWorkArea->GetActorLocation());
    if (Distance >= (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        return false;
    }

    const FBoxSphereBounds MeshBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const float OverlapRadius = MeshBounds.SphereRadius;

    TArray<AActor*> OverlappedActors;
    const bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
        this,
        HitResult.Location,
        OverlapRadius,
        TArray<TEnumAsByte<EObjectTypeQuery>>(),
        AActor::StaticClass(),
        TArray<AActor*>(),
        OverlappedActors);

    if (!bAnyOverlap || OverlappedActors.Num() == 0)
    {
        return false;
    }

    for (AActor* OverlappedActor : OverlappedActors)
    {
        if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
        {
            continue;
        }

        AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
        ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
        if (!(OverlappedWorkArea || OverlappedBuilding))
        {
            continue;
        }

        // resource/no-build checks
        if (OverlappedWorkArea)
        {
            if (OverlappedWorkArea->IsNoBuildZone)
            {
                DraggedWorkArea->TemporarilyChangeMaterial();
                break;
            }
            if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
                OverlappedWorkArea->Type == WorkAreaData::Secondary ||
                OverlappedWorkArea->Type == WorkAreaData::Tertiary ||
                OverlappedWorkArea->Type == WorkAreaData::Rare ||
                OverlappedWorkArea->Type == WorkAreaData::Epic ||
                OverlappedWorkArea->Type == WorkAreaData::Legendary)
            {
                break;
            }
        }

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(OverlappedActor, OtherCenter, OtherExtent))
        {
            continue;
        }

        const float DragXY = FMath::Max(Extent.X, Extent.Y);
        const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
        const float AcquireThreshold = (DragXY + OtherXY + 150.f) * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
        const float MouseToCandidate = FVector::Dist2D(MouseGround, OtherCenter);
        if (MouseToCandidate > AcquireThreshold)
        {
            continue;
        }

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), OverlappedActor->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold)
        {
            UStaticMeshComponent* OverlappedMesh = OverlappedWorkArea ? OverlappedWorkArea->Mesh : nullptr;
            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
            return true;
        }
    }

    return false;
}

bool AExtendedControllerBase::TrySnapViaProximity(AWorkArea* DraggedWorkArea, const FVector& MouseGround)
{
    if (!DraggedWorkArea || !DraggedWorkArea->Mesh)
    {
        return false;
    }

    const FBoxSphereBounds DraggedBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const FVector Extent = DraggedBounds.BoxExtent;

    AActor* BestCandidate = nullptr;
    UStaticMeshComponent* BestCandidateMesh = nullptr;
    float BestCandidateDist = TNumericLimits<float>::Max();

    // Scan WorkAreas
    for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
    {
        AWorkArea* Candidate = *It;
        if (!Candidate || Candidate == DraggedWorkArea) continue;

        if (Candidate->IsNoBuildZone)
        {
            DraggedWorkArea->TemporarilyChangeMaterial();
            continue;
        }
        if (Candidate->Type == WorkAreaData::Primary ||
            Candidate->Type == WorkAreaData::Secondary ||
            Candidate->Type == WorkAreaData::Tertiary ||
            Candidate->Type == WorkAreaData::Rare ||
            Candidate->Type == WorkAreaData::Epic ||
            Candidate->Type == WorkAreaData::Legendary)
        {
            continue;
        }

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
            continue;

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
        {
            BestCandidate = Candidate;
            BestCandidateMesh = Candidate->Mesh;
            BestCandidateDist = XYDistance;
        }
    }

    // Scan Buildings
    for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
    {
        ABuildingBase* Candidate = *ItB;
        if (!Candidate) continue;

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
            continue;

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
        {
            BestCandidate = Candidate;
            BestCandidateMesh = nullptr;
            BestCandidateDist = XYDistance;
        }
    }

    if (BestCandidate)
    {
        SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
        return true;
    }

    return false;
}

void AExtendedControllerBase::MoveDraggedAreaFreely(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult)
{
    if (!DraggedWorkArea)
    {
        return;
    }

    CurrentDraggedGround = HitResult.GetActor();

    FVector NewActorPosition = MouseGround;
    NewActorPosition.Z += DraggedAreaZOffset;

    FVector GroundedPos = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);

    if (UStaticMeshComponent* FreeMesh = DraggedWorkArea->Mesh)
    {
        const FBoxSphereBounds DragBounds = FreeMesh->CalcBounds(FreeMesh->GetComponentTransform());
        const FVector DragExtent = DragBounds.BoxExtent;
        const FVector DragCenter = DragBounds.Origin;
        const FVector CenterToActorOffset = DragCenter - DraggedWorkArea->GetActorLocation();

        TArray<AActor*> Ignored; Ignored.Add(DraggedWorkArea);
        TArray<AActor*> Hits;

        const FVector InflatedExtent(DragExtent.X + SnapGap, DragExtent.Y + SnapGap, DragExtent.Z);

        TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

        const FVector TestCenter = FVector(GroundedPos.X + CenterToActorOffset.X, GroundedPos.Y + CenterToActorOffset.Y, GroundedPos.Z + CenterToActorOffset.Z);

        // Ueber die Geometrie statt ueber die Kollision - siehe GatherBlockersByBounds.
        GatherBlockersByBounds(GetWorld(), TestCenter, InflatedExtent, Ignored, Hits);
        const bool bOverlap = Hits.Num() > 0;

        if (bOverlap)
        {
            for (AActor* A : Hits)
            {
                if (!A || A == DraggedWorkArea) continue;
                if (RTSGround::IsGround(A)) continue;
                if (Cast<AWorkArea>(A) || Cast<ABuildingBase>(A))
                {
                    GroundedPos = DraggedWorkArea->GetActorLocation();
                    break;
                }
            }
        }
    }

    DraggedWorkArea->SetActorLocation(GroundedPos);
    WorkAreaIsSnapped = false;
}

bool AExtendedControllerBase::MoveWorkArea_Local_Simplified(float DeltaSeconds)
{
    // Distance-only implementation for dragging WorkArea; no overlap checks
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0]) return true; // treat as handled
    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea) return true;

    SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

    FVector MouseGround; FHitResult HitResult;
    if (!TraceMouseToGround(MouseGround, HitResult)) return true;

    // Compute desired grounded location for the dragged area
    const FVector DesiredGrounded = ComputeGroundedLocation(DraggedWorkArea, MouseGround);

    // Beacon visual feedback: if this WorkArea needs a beacon and we are outside any beacon range, flash material
    if (DraggedWorkArea->NeedsBeacon)
    {
        UWorld* WorldCtx = GetWorld();
        if (WorldCtx && !ABuildingBase::IsLocationInBeaconRange(WorldCtx, DesiredGrounded))
        {
            DraggedWorkArea->TemporarilyChangeMaterial();
        }
    }

    // An area that stands ON a resource (CollectOnlyWithoutWorker) skips the side-by-side snapping and
    // the spacing pass below - both push it AWAY from resources. It sits on the free resource place of
    // its type nearest to the cursor - only one the player can see on screen; with none there it follows
    // the cursor and flashes, and the drop cancels it.
    if (DraggedWorkArea->bPlaceOnResource)
    {
        int32 ViewX = 0, ViewY = 0;
        GetViewportSize(ViewX, ViewY);
        auto IsOnScreen = [this, ViewX, ViewY](const AWorkArea* Place)
        {
            FVector2D Screen;
            return ProjectWorldLocationToScreen(Place->GetActorLocation(), Screen)
                && Screen.X >= 0.f && Screen.Y >= 0.f && Screen.X <= ViewX && Screen.Y <= ViewY;
        };
        if (AWorkArea* Place = AWorkArea::FindFreeResourcePlace(GetWorld(), MouseGround,
                DraggedWorkArea->RequiredResourceType, 0.f, DraggedWorkArea, IsOnScreen))
        {
            DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Place->GetActorLocation()));
            WorkAreaIsSnapped = true;
            CurrentSnapActor = Place;
        }
        else
        {
            DraggedWorkArea->SetActorLocation(DesiredGrounded);
            DraggedWorkArea->TemporarilyChangeMaterial();
            WorkAreaIsSnapped = false;
            CurrentSnapActor = nullptr;
        }
        return true;
    }

    // Persist last safe location per dragged area (function-local static state to avoid header changes)
    static TWeakObjectPtr<AWorkArea> LastAreaRef = nullptr;
    static FVector LastSafeLoc = FVector::ZeroVector;
    static bool bHasLastSafe = false;
    if (LastAreaRef.Get() != DraggedWorkArea)
    {
        LastAreaRef = DraggedWorkArea;
        bHasLastSafe = false;
    }

    // Get dragged extents (XY) using its mesh or bounds
    FVector DragCenter, DragExtent;
    if (!GetActorBoundsForSnap(DraggedWorkArea, DragCenter, DragExtent))
    {
        // Fallback: just place at desired grounded
        DraggedWorkArea->SetActorLocation(DesiredGrounded);
        WorkAreaIsSnapped = false;
        CurrentSnapActor = nullptr;
        LastSafeLoc = DesiredGrounded; bHasLastSafe = true;
        return true;
    }
    const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);

    // Scan close candidates: other WorkAreas and Buildings
    AActor* BestCandidate = nullptr;
    float BestDist = TNumericLimits<float>::Max();
    FVector BestOtherCenter(0,0,0); FVector BestOtherExtent(0,0,0);

    UWorld* World = GetWorld();
    if (!World)
    {
        DraggedWorkArea->SetActorLocation(DesiredGrounded);
        WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
        LastSafeLoc = DesiredGrounded; bHasLastSafe = true;
        return true;
    }

    auto ConsiderActor = [&](AActor* Candidate)
    {
        if (!Candidate || Candidate == DraggedWorkArea) return;
        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent)) return;
        const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
        const float Threshold = DragXY + OtherXY; // no extra overlap margin here
        const float Dist2D = FVector::Dist2D(DesiredGrounded, OtherCenter);
        if (Dist2D < Threshold && Dist2D < BestDist)
        {
            BestDist = Dist2D;
            BestCandidate = Candidate;
            BestOtherCenter = OtherCenter; BestOtherExtent = OtherExtent;
        }
    };

    for (TActorIterator<AWorkArea> It(World); It; ++It)
    {
        ConsiderActor(*It);
    }
    for (TActorIterator<ABuildingBase> ItB(World); ItB; ++ItB)
    {
        ConsiderActor(*ItB);
    }

    // Helper: iterative push-away to satisfy distances vs all neighbors
    auto ResolveDistances = [&](FVector& InOutLocation, bool& bOutAllGood)
    {
        const int32 MaxIterations = 12;
        const float Padding = 1.0f; // small gap to avoid re-trigger
        const float MinStep = 0.1f;
        bOutAllGood = false;

        // Build neighbor list once
        TArray<AActor*> Neighbors;
        for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA)
        {
            if (*ItWA && *ItWA != DraggedWorkArea) Neighbors.Add(*ItWA);
        }
        for (TActorIterator<ABuildingBase> ItBD(World); ItBD; ++ItBD)
        {
            if (*ItBD) Neighbors.Add(*ItBD);
        }

        FVector WorkingLoc = InOutLocation;
        bool bSolved = false;
        for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
        {
            // Place tentatively at working location
            DraggedWorkArea->SetActorLocation(WorkingLoc);

            FVector DragC, DragE;
            if (!GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
            {
                break; // cannot evaluate; treat as failure
            }
            const float DragR = FMath::Max(DragE.X, DragE.Y);

            bool bAnyViolation = false;
            FVector AccumulatedPush = FVector::ZeroVector;

            for (AActor* N : Neighbors)
            {
                if (!N) continue;
                FVector NC, NE;
                if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                const float NR = FMath::Max(NE.X, NE.Y);
                float Required = FMath::Max(DragR + NR + SnapGap, ConverterStockSpacing(DraggedWorkArea, N, DragR, NR));
                // Resource distance (DenyPlacementCloseToResources): ResourcePlacementDistance between the footprints.
                Required = FMath::Max(Required, ResourceSpacing(DraggedWorkArea, N, DragR, NR));
                const float D = FVector::Dist2D(DragC, NC);
                if (D < Required)
                {
                    bAnyViolation = true;
                    FVector Dir = (DragC - NC);
                    Dir.Z = 0.f;
                    if (Dir.IsNearlyZero(1e-3f))
                    {
                        Dir = FVector(1.f, 0.f, 0.f);
                    }
                    Dir.Normalize();
                    const float Push = (Required - D) + Padding;
                    AccumulatedPush += Dir * Push;
                }
            }

            if (!bAnyViolation)
            {
                bSolved = true;
                break;
            }

            if (AccumulatedPush.Size2D() < MinStep)
            {
                // no meaningful progress possible
                break;
            }

            WorkingLoc += FVector(AccumulatedPush.X, AccumulatedPush.Y, 0.f);
        }

        // Final placement for evaluation result
        DraggedWorkArea->SetActorLocation(WorkingLoc);
        // Confirm no violations remain
        if (!bSolved)
        {
            // one last check
            FVector DragC2, DragE2;
            if (GetActorBoundsForSnap(DraggedWorkArea, DragC2, DragE2))
            {
                const float DragR2 = FMath::Max(DragE2.X, DragE2.Y);
                bool bStillBad = false;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    FVector NC, NE;
                    if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    float Required = FMath::Max(DragR2 + NR + SnapGap, ConverterStockSpacing(DraggedWorkArea, N, DragR2, NR));
                    Required = FMath::Max(Required, ResourceSpacing(DraggedWorkArea, N, DragR2, NR));
                    const float D = FVector::Dist2D(DragC2, NC);
                    if (D < Required)
                    {
                        bStillBad = true; break;
                    }
                }
                if (!bStillBad)
                {
                    bSolved = true;
                }
            }
        }

        bOutAllGood = bSolved;
        InOutLocation = WorkingLoc;
    };

    if (BestCandidate)
    {
        // Try to snap to the best candidate
        AActor* PrevSnap = CurrentSnapActor;
        CurrentSnapActor = BestCandidate;
        SnapToActor(DraggedWorkArea, BestCandidate, nullptr);
        WorkAreaIsSnapped = true;

        // After snapping, iteratively resolve distances to all neighbors
        bool bAllGood = false;
        FVector StartLoc = DraggedWorkArea->GetActorLocation();
        ResolveDistances(StartLoc, bAllGood);
        if (!bAllGood)
        {
            // Revert if we can
            if (bHasLastSafe)
            {
                DraggedWorkArea->SetActorLocation(LastSafeLoc);
            }
            WorkAreaIsSnapped = false;
            CurrentSnapActor = nullptr;
        }
        else
        {
            // Accept final resolved position and update last safe
            DraggedWorkArea->SetActorLocation(StartLoc);
            LastSafeLoc = StartLoc;
            bHasLastSafe = true;
        }

        return true;
    }

    // No candidate close -> free move, then resolve against neighbors
    {
        FVector Proposed = DesiredGrounded;
        DraggedWorkArea->SetActorLocation(Proposed);
        bool bAllGood = false;
        ResolveDistances(Proposed, bAllGood);
        if (!bAllGood)
        {
            if (bHasLastSafe)
            {
                DraggedWorkArea->SetActorLocation(LastSafeLoc);
            }
        }
        else
        {
            DraggedWorkArea->SetActorLocation(Proposed);
            LastSafeLoc = Proposed; bHasLastSafe = true;
        }
    }

    WorkAreaIsSnapped = false;
    CurrentSnapActor = nullptr;
    return true;
}

void AExtendedControllerBase::PerformWorkAreaDistanceResolution(AWorkArea* DraggedWorkArea, bool bWorkAreaIsSnapped)
{
    if (!DraggedWorkArea) return;

    const int32 MaxIterations = 12;
    const float Padding = 1.0f; // small gap to avoid re-trigger
    const float MinStep = 0.1f;
    UWorld* World = GetWorld();
    if (!World) return;

    // Build neighbor list once
    TArray<AActor*> Neighbors;
    for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA)
    {
        if (*ItWA && *ItWA != DraggedWorkArea) Neighbors.Add(*ItWA);
    }
    for (TActorIterator<ABuildingBase> ItBD(World); ItBD; ++ItBD)
    {
        if (*ItBD) Neighbors.Add(*ItBD);
    }

    FVector WorkingLoc = DraggedWorkArea->GetActorLocation();
    for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
    {
        DraggedWorkArea->SetActorLocation(WorkingLoc);

        FVector DragC, DragE;
        if (!GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
        {
            break; // cannot evaluate
        }
        const float DragR = FMath::Max(DragE.X, DragE.Y);

        bool bAnyViolation = false;
        FVector AccumulatedPush = FVector::ZeroVector;

        for (AActor* N : Neighbors)
        {
            if (!N) continue;
            FVector NC, NE;
            if (!GetActorBoundsForSnap(N, NC, NE)) continue;
            const float NR = FMath::Max(NE.X, NE.Y);
            
            // Required distance: if snapped, we allow zero clearance; otherwise use SnapGap
            float Required = DragR + NR + (bWorkAreaIsSnapped ? 0.f : SnapGap);
            Required = FMath::Max(Required, ConverterStockSpacing(DraggedWorkArea, N, DragR, NR));

            // Resource distance (DenyPlacementCloseToResources): ResourcePlacementDistance between the footprints.
            Required = FMath::Max(Required, ResourceSpacing(DraggedWorkArea, N, DragR, NR));
            const float D = FVector::Dist2D(DragC, NC);
            if (D < Required)
            {
                bAnyViolation = true;
                FVector Dir = (DragC - NC);
                Dir.Z = 0.f;
                if (Dir.IsNearlyZero(1e-3f))
                {
                    Dir = FVector(1.f, 0.f, 0.f);
                }
                Dir.Normalize();
                const float Push = (Required - D) + Padding;
                AccumulatedPush += Dir * Push;
            }
        }

        if (!bAnyViolation)
        {
            break;
        }

        if (AccumulatedPush.Size2D() < MinStep)
        {
            break;
        }

        WorkingLoc += FVector(AccumulatedPush.X, AccumulatedPush.Y, 0.f);
    }

    DraggedWorkArea->SetActorLocation(WorkingLoc);
}

// ------------------------------------------------------------------------------------------

// The snap math of GetSnappedExtensionTransform with the host's location and bounds passed in, so the
// placement preview can evaluate thousands of cursor cells without fetching the bounds for each one.
static void ComputeSnappedExtension(const ABuildingBase* Unit, const FVector& UnitLoc, float AbsX, float AbsY,
	const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, const float* SideDist = nullptr,
	float MirrorSideOffsetY = 0.f);

// Sideways mesh offset (ISM relative Y) of the extension an area builds - for ABuildingBase::bExtensionMirrorSideOffset.
static float ExtensionMeshSideOffset(TSubclassOf<AWorkArea> ExtensionArea)
{
	const AWorkArea* AreaCDO = ExtensionArea ? ExtensionArea->GetDefaultObject<AWorkArea>() : nullptr;
	const AMassUnitBase* Ext = AreaCDO && AreaCDO->BuildingClass ? Cast<AMassUnitBase>(AreaCDO->BuildingClass->GetDefaultObject()) : nullptr;
	return Ext && Ext->ISMComponent ? static_cast<float>(Ext->ISMComponent->GetRelativeLocation().Y) : 0.f;
}

void AExtendedControllerBase::GetSnappedExtensionTransform(ABuildingBase* Unit, const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, TSubclassOf<AWorkArea> ExtensionArea)
{
    if (!Unit) return;
    const FVector UnitLoc = Unit->GetMassActorLocation();
    FVector UnitCenterBounds, UnitExtentBounds;
    GetActorBoundsForSnap(Unit, UnitCenterBounds, UnitExtentBounds);

    const float AbsX = Unit->ExtensionOffset.X + UnitExtentBounds.X;
    const float AbsY = Unit->ExtensionOffset.Y + UnitExtentBounds.Y;
    // bExtensionAutoDistance: distance per side from the real meshes (ABuildingBase::GetExtensionSideDistances).
    float SideDist[4];
    const bool bSides = Unit->bExtensionAutoDistance && Unit->GetExtensionSideDistances(ExtensionArea, SideDist);
    ComputeSnappedExtension(Unit, UnitLoc, AbsX, AbsY, MouseLocation, OutLocation, OutRotation, bSides ? SideDist : nullptr,
        Unit->bExtensionMirrorSideOffset ? ExtensionMeshSideOffset(ExtensionArea) : 0.f);
}

static void ComputeSnappedExtension(const ABuildingBase* Unit, const FVector& UnitLoc, float AbsX, float AbsY,
	const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, const float* SideDist,
	float MirrorSideOffsetY)
{
    // Per side (+X, -X, +Y, -Y) when the host computes it from the meshes, else the one value per axis.
    auto DistX = [&](float Sign) { return SideDist ? (Sign >= 0.f ? SideDist[0] : SideDist[1]) : AbsX; };
    auto DistY = [&](float Sign) { return SideDist ? (Sign >= 0.f ? SideDist[2] : SideDist[3]) : AbsY; };
    FVector2D Delta2D(MouseLocation.X - UnitLoc.X, MouseLocation.Y - UnitLoc.Y);
    const float MouseDist = Delta2D.Size();

    float DesiredYaw = 0.f;
    FVector Offset(0.f, 0.f, 0.f);

    switch (Unit->ExtensionSnapMethod)
    {
        case EExtensionSnapMethod::Snap8Way:
            // 8-Wege (45°) Logik
            {
                float AngleDeg = FMath::RadiansToDegrees(FMath::Atan2(Delta2D.Y, Delta2D.X));
                if (AngleDeg < 0) AngleDeg += 360.f;
                float SnappedAngle = FMath::RoundToFloat(AngleDeg / 45.f) * 45.f;
                DesiredYaw = (SnappedAngle >= 360.f) ? 0.f : SnappedAngle;
                
                float SnappedRad = FMath::DegreesToRadians(DesiredYaw);
                float CosA = FMath::Cos(SnappedRad), SinA = FMath::Sin(SnappedRad);
                float TargetX = (FMath::Abs(CosA) > 0.1f) ? (FMath::Sign(CosA) * DistX(CosA)) : 0.f;
                float TargetY = (FMath::Abs(SinA) > 0.1f) ? (FMath::Sign(SinA) * DistY(SinA)) : 0.f;

                float Dist = Unit->ExtensionMovementAllowed ? FMath::Min(MouseDist, FVector2D(TargetX, TargetY).Size()) : FVector2D(TargetX, TargetY).Size();
                Offset = FVector(CosA * Dist, SinA * Dist, 0.f);
            }
            break;

        case EExtensionSnapMethod::Snap4Way:
            // 4-Wege (90°) Logik
            if (FMath::Abs(Delta2D.X) >= FMath::Abs(Delta2D.Y)) {
                float SignX = (Delta2D.X >= 0.f) ? 1.f : -1.f;
                Offset.X = SignX * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.X), DistX(SignX)) : DistX(SignX));
                DesiredYaw = (SignX > 0.f) ? 0.f : 180.f;
            } else {
                float SignY = (Delta2D.Y >= 0.f) ? 1.f : -1.f;
                Offset.Y = SignY * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.Y), DistY(SignY)) : DistY(SignY));
                DesiredYaw = (SignY > 0.f) ? 90.f : 270.f;
            }
            break;

        case EExtensionSnapMethod::Snap2Way:
        case EExtensionSnapMethod::Snap1Way:
            // Achs-Snap basierend auf dominantem ExtensionOffset
            {
                bool bIsXAxis = FMath::Abs(Unit->ExtensionOffset.X) >= FMath::Abs(Unit->ExtensionOffset.Y);
                if (bIsXAxis) {
                    float SignX = (Unit->ExtensionSnapMethod == EExtensionSnapMethod::Snap1Way) 
                        ? FMath::Sign(Unit->ExtensionOffset.X) 
                        : ((Delta2D.X >= 0.f) ? 1.f : -1.f);
                    if (SignX == 0.f) SignX = 1.f;
                    Offset.X = SignX * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.X), DistX(SignX)) : DistX(SignX));
                    DesiredYaw = (SignX > 0.f) ? 0.f : 180.f;
                } else {
                    float SignY = (Unit->ExtensionSnapMethod == EExtensionSnapMethod::Snap1Way) 
                        ? FMath::Sign(Unit->ExtensionOffset.Y) 
                        : ((Delta2D.Y >= 0.f) ? 1.f : -1.f);
                    if (SignY == 0.f) SignY = 1.f;
                    Offset.Y = SignY * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.Y), DistY(SignY)) : DistY(SignY));
                    DesiredYaw = (SignY > 0.f) ? 90.f : 270.f;
                }
            }
            break;

        case EExtensionSnapMethod::None:
        default:
            Offset = Unit->ExtensionOffset;
            DesiredYaw = 0.f;
            break;
    }

    // ExtensionRotationOffset gilt in BEIDEN Pfaden.
    //
    // Er wurde bisher nur im Arbeiterpfad angewandt (WorkingUnitBase.cpp, "DesiredYaw +=
    // Unit->ExtensionRotationOffset"), nicht hier im Spielerpfad. Die vom Spieler gezogene
    // Bauflaeche stand dadurch um genau diesen Offset verdreht, waehrend das daraus entstehende
    // Gebaeude richtig stand - dessen Drehung laeuft ueber den Arbeiterpfad.
    DesiredYaw += Unit->ExtensionRotationOffset;

    OutLocation = UnitLoc + Offset;
    OutRotation = FRotator(0.f, DesiredYaw, 0.f);

    // bExtensionMirrorSideOffset: on the turned sides (-X, -Y) the mesh's sideways offset would point the other way -
    // move the extension back by twice that offset, so it lies in the same world direction on both sides.
    if (!FMath::IsNearlyZero(MirrorSideOffsetY))
    {
        const float Side = FRotator::NormalizeAxis(DesiredYaw - Unit->ExtensionRotationOffset);
        const bool bTurnedSide = FMath::Abs(Side) > 135.f || (Side < -45.f && Side > -135.f);
        if (bTurnedSide)
        {
            OutLocation -= OutRotation.RotateVector(FVector::RightVector) * (2.f * MirrorSideOffsetY);
        }
    }
}

void AExtendedControllerBase::UpdateExtensionWorkAreaPosition(AWorkArea* DraggedWorkArea, ABuildingBase* Unit, float DeltaSeconds)
{
	if (!DraggedWorkArea || !Unit) return;

	Unit->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

	// EIN Sperrzustand fuer Flaeche UND Linie (01.10.2026). Bisher faerbten Hoehenunterschied und
	// Ueberlappung nur die Flaeche ein, die Linie hing allein an der Pfadpruefung - gemeldet als
	// "die Wall ist gruen, die WorkArea aber ausgeblendet" (Sperrmaterial).
	bool bVorschauGesperrt = false;
	auto SperreVorschau = [&bVorschauGesperrt, DraggedWorkArea]()
	{
		bVorschauGesperrt = true;
		DraggedWorkArea->TemporarilyChangeMaterial();
	};

	// 1. Stable Cursor Trace
	FVector PlacementTraceStart, TraceDir;
	if (!DeprojectMousePositionToWorld(PlacementTraceStart, TraceDir)) return;

	FVector PlacementTraceEnd = PlacementTraceStart + TraceDir * 100000.f;
	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(ExtensionPlacementTrace), true);
	TraceParams.AddIgnoredActor(Unit);
	TraceParams.AddIgnoredActor(DraggedWorkArea); // Prevent ghost from blocking its own trace

	FHitResult Hit;
	bool bHitOccurred = GetWorld()->LineTraceSingleByChannel(Hit, PlacementTraceStart, PlacementTraceEnd, ECC_Visibility, TraceParams);

	// Calculate a stable ground-plane projection at the initiator building's base level.
	// This prevents "jumps" in world position when the trace hits building tops vs. ground.
	FVector UnitCenter, UnitExtent(100.f, 100.f, 100.f);
	float PlaneZ = Unit->GetMassActorLocation().Z;
	if (GetActorBoundsForSnap(Unit, UnitCenter, UnitExtent))
	{
		PlaneZ = UnitCenter.Z - UnitExtent.Z;
	}

	// DIE BEZUGSEBENE AUF DAS GELAENDE UNTER DEM ZEIGER NACHZIEHEN.
	//
	// Die Ebene lag fest auf der Sockelhoehe des AUSGANGSTURMS. Das haelt die Vorschau ruhig,
	// wenn der Mausstrahl mal ein Gebaeudedach und mal den Boden trifft - aber nur, solange das
	// Gelaende unter dem Zeiger auf derselben Hoehe liegt wie der Turm.
	//
	// GEMESSEN am 22.09.2026 auf Level_6_Survive: Turmsockel 512.1, Zeiger auf der unteren
	// Terrasse bei 190.2. Der Strahl trifft die zu hoch liegende Ebene 1396 bis 1792 uu ZU WEIT
	// AUSSEN - die Flaeche wird also an einem ganz anderen Ort gesetzt und nimmt dort die
	// Bodenhoehe. Der Fehler ist nicht gedeckelt, er waechst mit dem Hoehenunterschied und mit
	// dem Abstand zum Turm; deshalb faellt er bei kleinen Stufen nicht auf. Mit Einrasten hat er
	// nichts zu tun - er sitzt davor.
	//
	// Loesung ohne die Ruhe aufzugeben: dieselbe Ebenenprojektion, aber die Ebene wandert in zwei
	// bis drei Runden auf die Gelaendehoehe am zuletzt getroffenen Punkt. Auf ebenem Grund ist
	// nach der ersten Runde Schluss, an einer Stufe nach der zweiten.
	auto GelaendehoeheBei = [&](const FVector& Punkt, float& OutZ) -> bool
	{
		FHitResult BodenTreffer;
		FCollisionQueryParams BodenParams(SCENE_QUERY_STAT(ExtensionPlaneGround), true);
		BodenParams.AddIgnoredActor(Unit);
		BodenParams.AddIgnoredActor(DraggedWorkArea);
		const FVector Von(Punkt.X, Punkt.Y, Punkt.Z + 5000.f);
		const FVector Bis(Punkt.X, Punkt.Y, Punkt.Z - 5000.f);

		// Gebaeude und Bauflaechen sind kein Gelaende - sonst kaeme das Dachspringen zurueck,
		// gegen das die feste Ebene urspruenglich eingefuehrt wurde.
		for (int32 Versuch = 0; Versuch < 8; ++Versuch)
		{
			if (!GetWorld()->LineTraceSingleByChannel(BodenTreffer, Von, Bis, ECC_Visibility, BodenParams))
			{
				return false;
			}
			AActor* Getroffen = BodenTreffer.GetActor();
			if (Getroffen && (Getroffen->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(Getroffen) != nullptr))
			{
				BodenParams.AddIgnoredActor(Getroffen);
				continue;
			}
			OutZ = BodenTreffer.Location.Z;
			return true;
		}
		return false;
	};

	// WENN DER STRAHL DAS GELAENDE TRIFFT, IST DAS DER PUNKT. Keine Ebene, keine Iteration.
	//
	// GEMESSEN am 22.09.2026 im Dev-Paket: die Ebenen-Iteration konvergiert NICHT innerhalb eines
	// Bildes. Sie startet je Bild auf der Turmsockelhoehe und hatte drei Runden; ueber die Stufe
	// von 512 auf 190 reicht das nicht. Gemessene Restabweichung im ersten Bild 368 uu in XY und
	// 278 in Z, danach 245/183, 112/83, 7/5, 0/0 - sie pendelt sich erst ueber mehrere BILDER ein,
	// und solange steht die Vorschauflaeche sichtbar daneben.
	//
	// Der Mausstrahl wird oben ohnehin schon getract. Trifft er Gelaende, ist sein Treffer der
	// exakte Punkt unter dem Zeiger - ohne Naeherung und ohne Konvergenzfrage. Die Ebene bleibt
	// nur fuer den Fall, gegen den sie eingefuehrt wurde: der Strahl landet auf einem Gebaeude
	// oder einer Bauflaeche, wo ein Sprung zwischen Dach und Boden das Ziel zittern liesse.
	bool bZeigerAufGelaende = false;
	if (bHitOccurred)
	{
		const AActor* GetroffenerAktor = Hit.GetActor();
		bZeigerAufGelaende = !GetroffenerAktor
			|| (!GetroffenerAktor->IsA(AWorkArea::StaticClass())
			    && GetBuildingBaseFromActor(const_cast<AActor*>(GetroffenerAktor)) == nullptr);
	}

	FVector StableMouseLocation = bHitOccurred ? Hit.Location : PlacementTraceEnd;
	if (bZeigerAufGelaende)
	{
		PlaneZ = Hit.Location.Z;   // damit die Diagnose die tatsaechlich benutzte Hoehe meldet
	}
	// Mehr Runden als zuvor: wo die Ebene noch gebraucht wird, soll sie wenigstens ankommen.
	else if (!FMath::IsNearlyZero(TraceDir.Z))
	{
		for (int32 Runde = 0; Runde < 8; ++Runde)
		{
			const float t = (PlaneZ - PlacementTraceStart.Z) / TraceDir.Z;
			if (t <= 0.f)
			{
				break; // Ebene liegt hinter der Kamera - der alte Punkt bleibt stehen.
			}
			StableMouseLocation = PlacementTraceStart + TraceDir * t;

			float NeueEbeneZ = PlaneZ;
			if (!GelaendehoeheBei(StableMouseLocation, NeueEbeneZ))
			{
				break; // Kein Gelaende gefunden: bei der Sockelebene bleiben.
			}
			const bool bEingependelt = FMath::IsNearlyEqual(NeueEbeneZ, PlaneZ, 1.f);
			PlaneZ = NeueEbeneZ;
			if (bEingependelt)
			{
				// Noch einmal mit der endgueltigen Ebene schneiden, sonst bliebe der Punkt aus
				// der vorletzten Runde stehen.
				const float tEnd = (PlaneZ - PlacementTraceStart.Z) / TraceDir.Z;
				if (tEnd > 0.f)
				{
					StableMouseLocation = PlacementTraceStart + TraceDir * tEnd;
				}
				break;
			}
		}
	}
	
	// Fallback for distance checks if no hit occurred
	if (!bHitOccurred) { Hit.Location = StableMouseLocation; }

	FVector TargetLoc;
	FRotator TargetRot;
	GetSnappedExtensionTransform(Unit, StableMouseLocation, TargetLoc, TargetRot, DraggedWorkArea->GetClass());

	// Woher stammt die Hoehe in DIESEM Bild?
	//
	// Der gemeldete Fehler rastet ein: war die Maus einmal auf einer tieferen Landschaftsebene,
	// bleibt der Versatz. Ein je Bild neu gerechneter Wert kann das nicht - also schleppt eine
	// der Quellen Zustand mit. Die Spur zeigt, welche zum Zeitpunkt des Einrastens gewonnen hat.
	// FString statt const TCHAR*, damit die Unterkanten-Korrektur ANHAENGEN kann statt zu
	// ueberschreiben. Vorher loeschte sie die eigentliche Quelle - ein fehlgeschlagener Bodenstrahl
	// meldete sich dadurch als "freier Pfad" und war im Log nicht von einem Erfolg zu unterscheiden.

	// Rotation anwenden
	DraggedWorkArea->SetActorRotation(TargetRot);
	DraggedWorkArea->ServerMeshRotationBuilding = TargetRot;

	bool bFoundCompatible = false;
	ABuildingBase* TargetBuilding = nullptr;

	// Reach limit check helper
	FVector UnitCenterBounds, UnitExtentBounds(100.f, 100.f, 100.f);
	GetActorBoundsForSnap(Unit, UnitCenterBounds, UnitExtentBounds);
	float AbsX = Unit->ExtensionOffset.X + UnitExtentBounds.X;
	float AbsY = Unit->ExtensionOffset.Y + UnitExtentBounds.Y;
	{
		float SideDist[4];
		if (Unit->bExtensionAutoDistance && Unit->GetExtensionSideDistances(DraggedWorkArea->GetClass(), SideDist))
		{
			AbsX = FMath::Max(SideDist[0], SideDist[1]);
			AbsY = FMath::Max(SideDist[2], SideDist[3]);
		}
	}
	const float SnapBuffer = 200.f;

	auto IsWithinSnapReach = [&](ABuildingBase* Target) -> bool
	{
		if (!Target || !Unit) return false;
		const FVector UnitLoc = Unit->GetMassActorLocation();
		const FVector TargetLocPos = Target->GetMassActorLocation();
		const FVector2D Dir = FVector2D(TargetLocPos.X - UnitLoc.X, TargetLocPos.Y - UnitLoc.Y);
		const float ActualDist = Dir.Size();
		float MaxDist = 0.f;

		switch (Unit->ExtensionSnapMethod)
		{
			case EExtensionSnapMethod::Snap8Way:
			{
				float AngleRad = FMath::Atan2(Dir.Y, Dir.X);
				float AngleDeg = FMath::RadiansToDegrees(AngleRad);
				if (AngleDeg < 0) AngleDeg += 360.f;
				float SnappedAngle = FMath::RoundToFloat(AngleDeg / 45.f) * 45.f;
				if (SnappedAngle >= 360.f) SnappedAngle -= 360.f;
				float SnappedRad = FMath::DegreesToRadians(SnappedAngle);
				float CosA = FMath::Cos(SnappedRad);
				float SinA = FMath::Sin(SnappedRad);
				float TargetX = (FMath::Abs(CosA) > 0.1f) ? (FMath::Sign(CosA) * AbsX) : 0.f;
				float TargetY = (FMath::Abs(SinA) > 0.1f) ? (FMath::Sign(SinA) * AbsY) : 0.f;
				MaxDist = FVector2D(TargetX, TargetY).Size();
			}
			break;

			case EExtensionSnapMethod::Snap4Way:
			{
				if (FMath::Abs(Dir.X) >= FMath::Abs(Dir.Y)) MaxDist = AbsX;
				else MaxDist = AbsY;
			}
			break;

			case EExtensionSnapMethod::Snap2Way:
			case EExtensionSnapMethod::Snap1Way:
			{
				bool bIsXAxis = FMath::Abs(Unit->ExtensionOffset.X) >= FMath::Abs(Unit->ExtensionOffset.Y);
				MaxDist = bIsXAxis ? AbsX : AbsY;
			}
			break;

			case EExtensionSnapMethod::None:
			default:
				MaxDist = Unit->ExtensionOffset.Size();
				break;
		}

		return ActualDist <= (MaxDist + SnapBuffer);
	};

	if (Unit->ExtensionMovementAllowed)
	{
		const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
		const float ReleaseDist = SnapReleaseDistance; // controller setting
		const float AcquireDist = FMath::Max(50.f, ReleaseDist * AcquireHysteresisFactor);

		// 1) Prefer to maintain the current snap target with hysteresis
		ABuildingBase* CurrentBB = Cast<ABuildingBase>(CurrentSnapActor);
		if (CurrentBB && (!IsValid(CurrentBB) || !IsCompatibleForEnergyWall(Unit, CurrentBB)))
		{
			CurrentSnapActor = nullptr;
			CurrentBB = nullptr;
			LastBeyondReleaseTime = -1.f;
		}

		if (CurrentBB)
		{
			if (!IsWithinSnapReach(CurrentBB))
			{
				CurrentSnapActor = nullptr;
				CurrentBB = nullptr;
				LastBeyondReleaseTime = -1.f;
			}
			else
			{
				// Abstand zum GRUNDRISS des Ziels, nicht zu seinem Aktorpunkt (siehe RTSUnitGeometry).
				RTSUnitGeometry::FShapeSet ZielFormen;
				const float DistToCurrent = RTSUnitGeometry::BuildForUnit(CurrentBB, ZielFormen)
					? RTSUnitGeometry::DistanceToFootprint2D(ZielFormen, FVector2D(StableMouseLocation))
					: FVector::Dist2D(StableMouseLocation, CurrentBB->GetMassActorLocation());
				if (DistToCurrent <= ReleaseDist)
				{
					TargetBuilding = CurrentBB;
					bFoundCompatible = true;
					LastBeyondReleaseTime = -1.f; // we’re back inside the release radius
				}
				else
				{
					// Start/advance the unsnap grace timer; only unsnap if we’ve stayed beyond the radius long enough
					if (LastBeyondReleaseTime < 0.f) { LastBeyondReleaseTime = Now; }
					else if ((Now - LastBeyondReleaseTime) >= UnsnapGraceSeconds)
					{
						CurrentSnapActor = nullptr; // actually release
						LastBeyondReleaseTime = -1.f;
					}
				}
			}
		}

		// 2) If we don’t keep the current, try to acquire the best nearby compatible building
		if (!bFoundCompatible)
		{
			ABuildingBase* Best = nullptr; float BestD = TNumericLimits<float>::Max();

			// EINRASTEN UEBER DIE GEOMETRIE (01.10.2026, zweiter Durchgang).
			//
			// Vorher kamen Kandidaten nur aus dem Cursor-Strahl (ECC_Visibility - Gebaeude haben
			// dort keine Kollision mehr) oder aus der Ueberlappung der gezogenen Flaeche mit den
			// AKTOR-Boxen der Gebaeude. Die Flaeche ist aber auf die Reichweite des Wirtsturms
			// begrenzt und laeuft der Maus hinterher, und die Aktorbox eines ISM-Gebaeudes steht
			// nicht zwingend dort, wo sein Bild ist - gemeldet: "ich bekomme nie einen Snap".
			//
			// Jetzt zaehlt der Abstand des ZEIGERS zum Grundriss jedes passenden Turms, gemessen an
			// derselben Geometrie wie Hover und Pfadpruefung.
			const FVector2D Zeiger(StableMouseLocation.X, StableMouseLocation.Y);
			for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
			{
				ABuildingBase* BB = *It;
				if (!IsValid(BB) || BB == Unit || !IsCompatibleForEnergyWall(Unit, BB) || !IsWithinSnapReach(BB))
				{
					continue;
				}
				RTSUnitGeometry::FShapeSet Formen;
				const float D = RTSUnitGeometry::BuildForUnit(BB, Formen)
					? RTSUnitGeometry::DistanceToFootprint2D(Formen, Zeiger)
					: FVector::Dist2D(StableMouseLocation, BB->GetMassActorLocation());
				if (D < BestD)
				{
					Best = BB; BestD = D;
				}
			}

			// c) Acquire only within tighter radius and respect snap cooldown for switching
			// Gemessen wird jetzt zum Grundriss, nicht zur Mitte: SnapDistance (Rand) genuegt, die
			// alte Mittelpunktsgrenze AcquireDist bleibt als grosszuegigere Obergrenze erhalten.
			if (Best && BestD <= FMath::Max(SnapDistance, AcquireDist) && Now >= NextAllowedSnapTime)
			{
				TargetBuilding = Best;
				bFoundCompatible = true;
				CurrentSnapActor = Best;
				NextAllowedSnapTime = Now + SnapCooldownSeconds;
			}
		}
	}

	// Ergebnis der geometrischen Streckenpruefung, damit Abschnitt 7 es mitbenutzt.
	bool bStreckeGeometrischBlockiert = false;

	// 2a. Liegt etwas auf der STRECKE der kuenftigen Wand? Dann ist sie unmoeglich - Vorschau rot.
	//
	// ERWEITERT 22.09.2026: die Pruefung lief vorher NUR mit eingerastetem Zielturm. Zieht man die
	// Vorschau ohne Snap durch ein Gebaeude, sah sie niemand - im Log standen deshalb 0 Treffer,
	// waehrend sich die Wand sichtbar durch Gebaeude ziehen liess. Jetzt wird immer die Strecke
	// vom Wirtsturm zur aktuellen Vorschauposition geprueft; ein eingerasteter Zielturm ersetzt
	// nur den Endpunkt.
	//
	// Kollisionsfrei ueber GatherBlockersByBounds - die Gebaeudekollision ist abgeschaltet, ein
	// Strahl oder Overlap wuerde also nichts mehr finden. Der Suchbereich ist der Kasten ueber die
	// Verbindung, es werden also ohnehin nur Aktoren in Reichweite des naechsten Turms angefasst.
	if (Unit->ExtensionMovementAllowed)
	{
		const FVector StreckenEnde = (bFoundCompatible && TargetBuilding)
			? TargetBuilding->GetActorLocation()
			: DraggedWorkArea->GetActorLocation();
		ABuildingBase* EndpunktGebaeude = (bFoundCompatible && TargetBuilding) ? TargetBuilding : nullptr;
		// Breite der WAND, nicht der Bauflaeche: die Flaeche ist mehrere hundert Einheiten breit,
		// die Wand nicht - mit Flaechenbreite galt jedes Gebaeude neben der Strecke als Sperre.
		const float SpannBreite = WallPathHalfWidth * 2.f;

		TArray<AActor*> Ignorieren;
		Ignorieren.Add(DraggedWorkArea);
		Ignorieren.Add(Unit);
		if (EndpunktGebaeude) { Ignorieren.Add(EndpunktGebaeude); }

		if (const AActor* Sperre = FindBlockerAlongWallSpan(GetWorld(), Unit->GetMassActorLocation(),
		                                                    StreckenEnde,
		                                                    SpannBreite, Ignorieren, Unit->GetClass(),
		                                                    WallSpanClearance))
		{
			bStreckeGeometrischBlockiert = true;
			SperreVorschau();

		}
	}

	// 2b. Rueckmeldung, wenn der Bodenhoehenunterschied das Ablegen verhindert.
	//
	// KORREKTUR 22.09.2026: hier stand vorher EnergyWallMaxHeightDifference - die falsche Groesse.
	// Die entscheidet, ob zwei FERTIGE Gebaeude eine Wand bilden. Was das Ablegen verhindert, ist
	// ExtensionGroundZThreshold in DropWorkAreaForUnit; wird er ueberschritten, wird die Flaeche
	// zerstoert und die Faehigkeit abgebrochen. Weil die Rotfaerbung an der falschen Groesse hing,
	// blieb sie aus, waehrend der Spieler trotzdem nicht setzen konnte.
	//
	// Dieselbe Rechnung wie dort: Bodenhoehe unter dem Ausgangsgebaeude gegen Bodenhoehe unter der
	// gezogenen Flaeche, beim Einrasten mit doppeltem Spielraum.
	{
		FHitResult UnitHit, AreaHit;
		const FVector Hoch(0, 0, 1000.f), Runter(0, 0, -2000.f);
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Unit);
		Params.AddIgnoredActor(DraggedWorkArea);

		float UnitGroundZ = Unit->GetMassActorLocation().Z;
		float AreaGroundZ = DraggedWorkArea->GetActorLocation().Z;

		if (GetWorld()->LineTraceSingleByChannel(UnitHit, Unit->GetMassActorLocation() + Hoch,
		                                         Unit->GetMassActorLocation() + Runter, ECC_WorldStatic, Params))
		{
			UnitGroundZ = UnitHit.Location.Z;
		}
		if (GetWorld()->LineTraceSingleByChannel(AreaHit, DraggedWorkArea->GetActorLocation() + Hoch,
		                                         DraggedWorkArea->GetActorLocation() + Runter, ECC_WorldStatic, Params))
		{
			AreaGroundZ = AreaHit.Location.Z;
		}

		const float Basis = GetEffectiveExtensionGroundZThreshold(Unit);
		const float Grenze = bFoundCompatible ? (Basis * 2.f) : Basis;
		const float Unterschied = FMath::Abs(UnitGroundZ - AreaGroundZ);

		if (Unterschied > Grenze)
		{
			SperreVorschau();

		}
	}

	// 3. Boden-Logik & Z-Korrektur (NUR wenn NICHT an Gebäude gesnappt)
	if (!bFoundCompatible)
	{
		if (Unit->ExtensionGroundTrace)
		{
			const FVector TraceStart = TargetLoc + FVector(0, 0, 2000.f);
			const FVector TraceEnd   = TargetLoc - FVector(0, 0, 2000.f);
			FCollisionQueryParams Params(SCENE_QUERY_STAT(MoveExtensionAreaGround), true);
			Params.AddIgnoredActor(Unit);
			Params.AddIgnoredActor(DraggedWorkArea);
			
			
			FHitResult GroundHit;
			const int32 MaxTries = 10;
			bool bFoundValidGround = false;
			for (int32 Try = 0; Try < MaxTries; ++Try)
			{
				if (!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params)) break;
				
				AActor* HitActor = GroundHit.GetActor();
				if (HitActor && (HitActor->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(HitActor) != nullptr))
				{
					Params.AddIgnoredActor(HitActor);
					continue;
				}
				bFoundValidGround = true;
				break;
			}
			
			if (bFoundValidGround)
			{
				TargetLoc.Z = GroundHit.Location.Z;
			}
			else
			{
				// STILLER RUECKFALL BESEITIGT.
				//
				// Hier stand KEIN else. Fand die Bodenspur nichts, behielt TargetLoc.Z den Wert aus
				// GetSnappedExtensionTransform - also die MASS-POSITION DES TURMS plus Offset. Auf
				// einer anderen Gelaendestufe ist das um die volle Stufenhoehe daneben, und die
				// Unterkanten-Korrektur darunter trug den Fehler unveraendert weiter.
				//
				// GEMESSEN am 23.09.2026 im Dev-Paket ueber 6869 Bilder: im freien Pfad standen nur
				// 77,7 % der Vorschauen richtig, Spanne -567 bis +150. Der Snap-Pfad, der diesen
				// Rueckfall nicht hat, lag bei 98,8 %. Eine Race-Condition ist ausgeschlossen -
				// 3575 verschiedene Zeigerstellen ergaben je genau EIN Ergebnis.
				//
				// Der Fehlschlag war zudem UNSICHTBAR: HoehenQuelle wird weiter unten von der
				// Unterkanten-Korrektur ueberschrieben, das Log meldete also "freier Pfad" wie im
				// Erfolgsfall. Deshalb steht die Quelle jetzt VOR der Ueberschreibung fest und es
				// gibt eine eigene Zeile.
				//
				// Als Ersatz der Boden unter dem ZEIGER: der ist belegtes Gelaende (bHitOccurred)
				// und liegt in der Naehe, waehrend die Turmhoehe eine ganz andere Stufe sein kann.
				// Den verworfenen Wert VOR dem Ueberschreiben sichern - sonst meldet die Zeile
				// unten zweimal denselben Wert und die Aussage geht verloren.
				const float VerworfeneTurmhoehe = TargetLoc.Z;

				TargetLoc.Z = Hit.Location.Z;

			}

			// Wirtshoehe schlaegt den Boden - siehe ABuildingBase::bExtensionFollowsHostHeight.
			if (Unit->bExtensionFollowsHostHeight)
			{
				FVector WirtMitte, WirtAusdehnung;
				if (GetActorBoundsForSnap(Unit, WirtMitte, WirtAusdehnung))
				{
					TargetLoc.Z = WirtMitte.Z - WirtAusdehnung.Z;
				}
			}
		}
		else
		{
			TargetLoc.Z += Unit->ExtensionOffset.Z + UnitExtentBounds.Z;
		}

		// Z-Korrektur für Mesh-Bodenabstand (Nur bei Bodenplatzierung)
		if (UStaticMeshComponent* MeshComp = DraggedWorkArea->FindComponentByClass<UStaticMeshComponent>())
		{
			const FBoxSphereBounds Bounds = MeshComp->CalcBounds(MeshComp->GetComponentTransform());
			const float BottomZ = Bounds.Origin.Z - Bounds.BoxExtent.Z;
			const float CurrentActorZ = DraggedWorkArea->GetActorLocation().Z;
			const float Clearance = 2.f;
			// Berechnet die neue Z-Position so, dass die Unterkante des Meshes auf Bodenhöhe + Clearance liegt
			//
			// SELBSTBEZUG: die neue Hoehe wird aus der AKTUELLEN Aktorhoehe gerechnet. Algebraisch
			// kuerzt sich CurrentActorZ gegen BottomZ weg - ABER nur, solange die Bounds zur
			// aktuellen Transformation passen. Tun sie das nicht, traegt dieser Schritt den Fehler
			// des Vorbildes weiter, und genau so sieht ein Einrasten aus.
			TargetLoc.Z = CurrentActorZ + ((TargetLoc.Z + Clearance) - BottomZ);
		}

		// 4. Overlap Snap Check (An der nun korrigierten Bodenposition)
		FVector PreOverlapCheckLoc = DraggedWorkArea->GetActorLocation();
		DraggedWorkArea->SetActorLocation(TargetLoc);
		DraggedWorkArea->UpdateOverlaps();

		// Ueber die Geometrie statt ueber registrierte Overlap-Ereignisse: so wird auch eine
		// WorkArea zwischen den Tuermen erkannt (Punkt 3) und es funktioniert ohne Kollision.
		TArray<AActor*> Overlaps;
		{
			FVector PruefMitte, PruefAusdehnung;
			GetDraggedTestBox(DraggedWorkArea, TargetLoc, PruefMitte, PruefAusdehnung);
			TArray<AActor*> Ignorieren; Ignorieren.Add(DraggedWorkArea);
			GatherBlockersByBounds(GetWorld(), PruefMitte, PruefAusdehnung, Ignorieren, Overlaps);

		}
		
		// Priorität 1: Kompatible Gebäude suchen
		if (Unit->ExtensionMovementAllowed)
		{
			for (AActor* OA : Overlaps)
			{
				if (!OA || OA == Unit) continue;
				ABuildingBase* BB = GetBuildingBaseFromActor(OA);
				if (BB && IsCompatibleForEnergyWall(Unit, BB) && IsWithinSnapReach(BB))
				{
					TargetBuilding = BB;
					bFoundCompatible = true;
					break;
				}
			}
		}
		
		// Priorität 2: Visuelles Feedback für blockierende Overlaps (wenn kein Snap gefunden)
		if (!bFoundCompatible)
		{
			for (AActor* OA : Overlaps)
			{
				if (!OA) continue;

				// Feedback bei Überlappung mit Initiator
				if (Unit->ExtensionMovementAllowed && OA == Unit)
				{
					SperreVorschau();
					break;
				}

				if (OA == Unit) continue;

				if (OA->IsA(AWorkArea::StaticClass()) || OA->IsA(ABuildingBase::StaticClass()))
				{
					SperreVorschau();
					break;
				}
			}
			// Position für die folgende Interpolation zurücksetzen, um Sprünge zu vermeiden
			DraggedWorkArea->SetActorLocation(PreOverlapCheckLoc);
		}
	}

	// 5. Finalisierung: Bei Snapping exakt die Gebäudeposition übernehmen
	if (bFoundCompatible && TargetBuilding)
	{
		FVector BuildingLoc = TargetBuilding->GetMassActorLocation();
		TargetLoc.X = BuildingLoc.X;
		TargetLoc.Y = BuildingLoc.Y;

		// KEINE NEIGUNG DER WORKAREA. Eine Bauflaeche liegt auf dem Boden - sie uebernimmt dessen
		// HOEHE, nicht dessen Neigung.
		//
		// Hier stand ein Nickwinkel aus dem Hoehenunterschied zum Zielturm, damit die Vorschau
		// dieselbe Neigung zeigt wie die spaetere Wand. Zwei Gruende, warum er weg ist:
		//
		// 1. Die Begruendung ist hinfaellig. AEnergyWall dreht sich seit dem 22.09.2026 nur noch im
		//    Gierwinkel, das Gefaelle macht die Scherung im Material. Die Vorschau versprach also
		//    eine Neigung, die die Wand gar nicht mehr hat.
		// 2. Er blieb nicht in der Vorschau. Er ging nach ServerMeshRotationBuilding, und
		//    HandleSpawnBuildingRequest reicht den als SpawnParameter.ServerMeshRotation mit
		//    bOverrideServerMeshRotation=true an das fertige Gebaeude weiter - ein ueber eine
		//    Steigung eingerasteter WallTower wurde dadurch SCHIEF gebaut.
		//
		// Der Gierwinkel aus GetSnappedExtensionTransform steht bereits in Zeile ~3134 und bleibt.

		bool bGroundSet = false;

		// Use a LineTrace to find the ground/floor at the snapped building's position
		if (Unit->ExtensionGroundTrace)
		{
			const FVector TraceStart = BuildingLoc + FVector(0.f, 0.f, 1000.f);
			const FVector TraceEnd   = BuildingLoc - FVector(0.f, 0.f, 2000.f);
			FHitResult GroundHit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(SnapGroundTrace), true);
			Params.AddIgnoredActor(Unit);
			Params.AddIgnoredActor(DraggedWorkArea);

			// Iteratively ignore buildings and work areas to hit the actual ground/static floor
			for (int32 Try = 0; Try < 5; ++Try)
			{
				// Try WorldStatic first (for floors/platforms), then Visibility (for Landscapes)
				if (!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_WorldStatic, Params) &&
					!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params))
				{
					break;
				}

				AActor* HitActor = GroundHit.GetActor();
				if (HitActor && (HitActor->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(HitActor)))
				{
					Params.AddIgnoredActor(HitActor);
					continue;
				}

				TargetLoc.Z = GroundHit.Location.Z;
				bGroundSet = true;
				break;
			}
		}

		if (!bGroundSet)
		{
			// Fallback: Adjust Z to the bottom of the target building's capsule (using helper)
			FVector TB_Center, TB_Extent;
			const bool bBoundsOk = GetActorBoundsForSnap(TargetBuilding, TB_Center, TB_Extent);
			if (bBoundsOk)
			{
				TargetLoc.Z = TB_Center.Z - TB_Extent.Z;
			}
			else
			{
				// If bounds fail, fall back to building center (pivot)
				TargetLoc.Z = BuildingLoc.Z;
			}

		}

		// Apply Z-Correction for WorkArea mesh bottom alignment
		if (UStaticMeshComponent* MeshComp = DraggedWorkArea->FindComponentByClass<UStaticMeshComponent>())
		{
			const FBoxSphereBounds Bounds = MeshComp->CalcBounds(MeshComp->GetComponentTransform());
			const float BottomZ = Bounds.Origin.Z - Bounds.BoxExtent.Z;
			const float CurrentActorZ = DraggedWorkArea->GetActorLocation().Z;
			const float Clearance = 2.f; // Match the clearance used in non-snapped logic
			TargetLoc.Z = CurrentActorZ + ((TargetLoc.Z + Clearance) - BottomZ);
		}
	}

	// 6. Finale Bewegung
	//
	// Welcher Zweig gelaufen ist, wird gemerkt: die Diagnose stand frueher NUR im weichen Zweig
	// und schwieg beim harten Snap komplett. Zwei Schweigepfade in einem Messwerkzeug sind einer
	// zu viel - man kann dann nicht mehr unterscheiden, ob nichts passiert ist oder nichts
	// gemessen wurde.
	const TCHAR* GenutzterZweig = TEXT("weich");
	float InterpSpeed = 0.f;

	if (bFoundCompatible || Unit->ExtensionSnapMethod == EExtensionSnapMethod::None)
	{
		// Harter Snap ohne Verzögerung an das Gebäude oder wenn kein Snap-Lag gewünscht ist
		GenutzterZweig = bFoundCompatible ? TEXT("harter Snap an Gebaeude") : TEXT("Snap aus");
		DraggedWorkArea->SetActorLocation(TargetLoc);
	}
	else
	{
		// Weiche Interpolation ("Lag") zur Bodenposition.
		//
		// Genau hier entsteht der gemeldete Versatz: die Vorschauflaeche laeuft der Maus
		// hinterher, statt unter ihr zu sitzen. Bei 15 als Geschwindigkeit und schneller
		// Mausbewegung bleibt sie dauerhaft zurueck. Die Geschwindigkeit ist deshalb ueber
		// rts.wallpreview.interpspeed einstellbar; 0 schaltet die Verzoegerung ganz ab und setzt
		// die Flaeche hart unter den Zeiger.
		InterpSpeed = CVarRTS_WallPreviewInterpSpeed.GetValueOnGameThread();
		FVector CurrentLoc = DraggedWorkArea->GetActorLocation();

		if (InterpSpeed <= 0.f)
		{
			DraggedWorkArea->SetActorLocation(TargetLoc);
		}
		else
		{
			DraggedWorkArea->SetActorLocation(FMath::VInterpTo(CurrentLoc, TargetLoc, DeltaSeconds, InterpSpeed));
		}

	}

	// DREIMAL GESCHEITERT - NICHT WIEDER VERSUCHEN, OHNE DEN GRUND ZU KENNEN.
	//
	// Versuch 3 (22.09.2026): die Flaeche NEIGEN statt anheben, damit sie am Turm auf dessen
	// Sockelhoehe ansetzt. Beruhte auf der Annahme, die Vorschauflaeche sei ein langes Band vom
	// Turm bis zur Maus. FALSCH: die eigene Diagnose sagt "Meshmitte 28 uu neben dem Aktorpunkt",
	// die Flaeche ist also kompakt und um ihren Aktorpunkt zentriert. Eine Drehung um die Mitte
	// hebt sie deshalb um den halben Hoehenunterschied an, statt nur ihr Nahende zu heben -
	// Turm oben ergibt eine schwebende Flaeche, Turm unten eine im Boden steckende, und der
	// Fehler waechst mit dem Hoehenunterschied. Vollstaendig zurueckgenommen.
	//
	// LEHRE: bevor eine Flaeche geneigt wird, gehoert gemessen, WIE LANG sie ist. Die Zahl stand
	// die ganze Zeit im Log.
	//
	// NACHTRAG: Versuch 3 hatte eine zweite, laenger unentdeckte Nebenwirkung. Zur Absicherung
	// setzte er die RELATIVE Drehung des Vorschau-Meshes je Bild auf null - in der Annahme, die
	// Ausgangslage sei identisch null. Der Blueprint hat dort aber eine gestaltete Drehung stehen,
	// die dadurch fortlaufend geloescht wurde: die Bauflaeche stand um 90 Grad verdreht, waehrend
	// das daraus entstehende Gebaeude richtig stand (es nimmt ServerMeshRotationBuilding).
	// Eine "Wache", die einen Wert auf einen ANGENOMMENEN Ausgangszustand zurueckstellt, ist keine
	// Wache, sondern eine stille Ueberschreibung.
	//
	// Versuch 1: Mesh anheben. Die Unterkanten-Korrektur las die Anhebung im naechsten Bild als
	// echte Meshausdehnung und senkte den Aktor um denselben Betrag - die Flaeche sank, statt zu
	// steigen.
	//
	// Versuch 2: Mesh anheben und zu Beginn jedes Bildes zuruecksetzen. Damit war die Rueckkopplung
	// weg, ABER die Anhebung schlug in die Platzierung durch: gesetzte Tuerme schwebten in der
	// Luft, und die EnergyWall uebernahm den falschen Anschluss.
	//
	// Die Vorschauflaeche und das, was gebaut wird, haengen enger zusammen als es von aussen
	// aussieht. Wer das trennen will, muss zuerst herausfinden, WELCHE Stelle die Meshlage in die
	// Platzierung uebernimmt - nicht erneut am Mesh drehen.
	//
	// Frueherer Hinweis: hier stand kurzzeitig eine Anhebung des Vorschau-Meshes auf
	// Kapselmitte des Ausgangsturms. Sie ist ZURUECKGENOMMEN - sie hat die Flaeche am ZIELende
	// nach unten versetzt und damit ein neues Problem erzeugt, statt das alte zu loesen.
	//
	// Der gemeldete Fehler sitzt am ANFANG der Strecke, nicht am Ziel: dort, wo die Flaeche
	// beginnt, wird sie zum Gebaeude hin nach unten versetzt. Eine pauschale Anhebung des ganzen
	// Meshes trifft diesen Fall nicht - sie verschiebt beide Enden gleich.


	if (bFoundCompatible && TargetBuilding)
	{
		CurrentSnapActor = TargetBuilding;
		WorkAreaIsSnapped = true;
	}
	else
	{
		WorkAreaIsSnapped = false;
		if (!CurrentSnapActor)
		{
			LastBeyondReleaseTime = -1.f; // reset grace if we’re fully free
		}
	}

	if (DraggedWorkArea->InstantDrop && !DraggedWorkArea->AreaDropped)
	{
		if (HasAuthority())
		{
			DropWorkAreaForUnit(Unit, true, DropWorkAreaFailedSound);
		}
		else
		{
			Server_DropWorkAreaForUnit(Unit, true, DropWorkAreaFailedSound, DraggedWorkArea->GetActorTransform());
			DraggedWorkArea->AreaDropped = true;
		}
	}

	
	// 7. Pfad-Blockierungs-Check (LineTrace)
	if (Unit->ExtensionMovementAllowed)
	{
		FVector TraceStart, TraceEnd;
		float TraceZOffset = 0.f;
		// WallTrace liefert nur noch die Endpunkte der Vorschaulinie. Als SPERRE taugt er nicht: der
		// Sichtbarkeitsstrahl traf Einheiten, Felsen und Vegetation und machte die Wand rot, obwohl
		// kein Gebaeude im Weg stand. Gesperrt wird ueber die Geometrie (Abschnitt 2a).
		WallTrace(Unit, DraggedWorkArea, TraceStart, TraceEnd, TraceZOffset, TargetBuilding);
		bool bPathBlocked = false;

		// DIE GEOMETRISCHE PRUEFUNG MUSS HIER MIT EINFLIESSEN.
		//
		// WallTrace ist ein LineTrace auf ECC_Visibility. Seit die Gebaeudekollision abgeschaltet
		// ist, findet er GAR NICHTS mehr - der Strich blieb deshalb gruen, obwohl die Wand sichtbar
		// durch ein Gebaeude lief. Die Streckenpruefung aus Abschnitt 2a arbeitet ohne Kollision
		// und hat die Treffer laengst; sie wurden nur nicht hierher weitergereicht.
		bPathBlocked = bPathBlocked || bStreckeGeometrischBlockiert;

		// Preview only: the WorkArea (new-tower) end sits at its GROUND pivot, so the wall/line ends at the
		// floor there, while the tower end sits at the tower's mid (center pivot). Lift the WorkArea end up
		// by the initiator tower's capsule half-height so it rises to the tower body instead of the ground.
		// Does NOT touch the path trace above, which has already run with the original endpoints.
		if (UCapsuleComponent* PreviewCapsule = Unit->FindComponentByClass<UCapsuleComponent>())
		{
			TraceEnd.Z += PreviewCapsule->GetScaledCapsuleHalfHeight();
		}

		// Visualisierung im HUD via Puffer
		if (AHUDBase* HUD = Cast<AHUDBase>(GetHUD()))
		{
			FColor LineColor = (bPathBlocked || bVorschauGesperrt) ? FColor::Red : FColor::Green;

			HUD->SetExtensionPreviewLine(TraceStart, TraceEnd, LineColor, TraceZOffset);
		}

		if (bPathBlocked)
		{
			SperreVorschau();
		}
	}
}

void AExtendedControllerBase::ShowWorkAreaPlacementHookFeedback()
{
	// Only feedback: a project rule (AWorkArea::IsPlacementAllowed) that says "no" flashes the area like
	// the built-in rules. Position, snapping and the drop itself are untouched; the drop asks again.
	if (!IsLocalController() || SelectedUnits.Num() == 0 || !SelectedUnits[0])
	{
		return;
	}
	AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
	if (!DraggedWorkArea || DraggedWorkArea->AreaDropped || DraggedWorkArea->PlannedBuilding || !DraggedWorkArea->TemporaryHighlightMaterial)
	{
		return;
	}
	FText Reason;
	if (!DraggedWorkArea->IsPlacementAllowed(Reason))
	{
		DraggedWorkArea->TemporarilyChangeMaterial();
	}
}

void AExtendedControllerBase::MoveWorkArea_Local(float DeltaSeconds)
{
    // Ensure we have a unit and a dragged work area
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
    {
        return;
    }
    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea || DraggedWorkArea->AreaDropped)
    {
        return;
    }

    // Special handling for Extension Areas: mimic UExtensionAbility::UpdatePreviewFollow
    if (DraggedWorkArea->IsExtensionArea)
    {
        ABuildingBase* Unit = Cast<ABuildingBase>(SelectedUnits[0]);
        if (!Unit)
        {
            if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[0]))
            {
                Unit = Worker->Base;
            }
        }

        if (Unit)
        {
            UpdateExtensionWorkAreaPosition(DraggedWorkArea, Unit, DeltaSeconds);

            if (Unit->ExtensionSnapMethod == EExtensionSnapMethod::None && !DraggedWorkArea->AreaDropped)
            {
                if (HasAuthority())
                {
                    DropWorkAreaForUnit(SelectedUnits[0], WorkAreaIsSnapped, DropWorkAreaFailedSound);
                }
                else
                {
                    Server_DropWorkAreaForUnit(SelectedUnits[0], WorkAreaIsSnapped, DropWorkAreaFailedSound, DraggedWorkArea->GetActorTransform());
                    DraggedWorkArea->AreaDropped = true;
                }
            }
        }
        return;
    }

    // Non-extension areas: use simplified path first
    if (MoveWorkArea_Local_Simplified(DeltaSeconds))
    {
        return;
    }

    SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);
	
    FVector MousePosition, MouseDirection;
    DeprojectMousePositionToWorld(MousePosition, MouseDirection);

    // Raycast from the mouse into the scene
    FVector Start = MousePosition;
    FVector End   = Start + MouseDirection * 1000000.f;

    FHitResult HitResult;
    FCollisionQueryParams CollisionParams;
    CollisionParams.bTraceComplex = true;
    //CollisionParams.AddIgnoredActor(DraggedWorkArea);

	// Ignore all actors of class AWorkArea
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		CollisionParams.AddIgnoredActor(*It);
	}
	
	bool bHit = GetWorld()->LineTraceSingleByChannel(
		HitResult,
		Start,
		End,
		ECC_Visibility,
		CollisionParams
	);

	// Compute distance from the drag’s current location to the raycast hit, constrained to NavMesh
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!bHit || !NavSys)
	{
		return; // no valid ground hit or nav system; freeze movement
	}
	FNavLocation NavLoc;
	const bool bOnNav = NavSys->ProjectPointToNavigation(HitResult.Location, NavLoc, FVector(100.f,100.f,300.f));
	if (!bOnNav)
	{
		return; // Mouse not over NavMesh: stop moving until it is
	}
	const FVector MouseGround = NavLoc.Location;
	// Beacon visual feedback in legacy path
	if (DraggedWorkArea->NeedsBeacon)
	{
		UWorld* WorldCtx = GetWorld();
		if (WorldCtx)
		{
			const FVector DesiredGrounded = ComputeGroundedLocation(DraggedWorkArea, MouseGround);
			if (!ABuildingBase::IsLocationInBeaconRange(WorldCtx, DesiredGrounded))
			{
				DraggedWorkArea->TemporarilyChangeMaterial();
			}
		}
	}
	float Distance = FVector::Dist(
		MouseGround,
		DraggedWorkArea->GetActorLocation()
	);

	// If currently snapped, keep updating snap while mouse stays within release distance; otherwise release
	if (CurrentSnapActor)
	{
		if (!IsValid(CurrentSnapActor))
		{
			CurrentSnapActor = nullptr;
			WorkAreaIsSnapped = false;
		}
  else if (bHit)
  {
      // Dynamic release threshold: half-extent(Dragged) + half-extent(Target) + 150, using MOUSE->TARGET distance
      FVector OtherCenter, OtherExtent;
      if (GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
      {
          UStaticMeshComponent* DragMeshLocal = DraggedWorkArea->Mesh;
          const FBoxSphereBounds DragBoundsLocal = DragMeshLocal ? DragMeshLocal->CalcBounds(DragMeshLocal->GetComponentTransform()) : FBoxSphereBounds();
          const FVector DragExtentLocal = DragBoundsLocal.BoxExtent;

          const float DragXY = FMath::Max(DragExtentLocal.X, DragExtentLocal.Y);
          const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
          const float ReleaseThreshold = DragXY + OtherXY + 150.f;

          const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
          const float NowTime = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
          if (MouseToSnapTarget > ReleaseThreshold)
          {
              if (LastBeyondReleaseTime < 0.f)
              {
                  LastBeyondReleaseTime = NowTime;
              }
              if ((NowTime - LastBeyondReleaseTime) >= UnsnapGraceSeconds)
              {
                  CurrentSnapActor = nullptr;
                  WorkAreaIsSnapped = false;
                  LastBeyondReleaseTime = -1.f;
              }
          }
          else
          {
              LastBeyondReleaseTime = -1.f;
              SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
              return;
          }
      }
      else
      {
          CurrentSnapActor = nullptr;
          WorkAreaIsSnapped = false;
      }
  }
	}

    //---------------------------------------
    // Get DraggedWorkArea bounding box info
    //---------------------------------------
	UStaticMeshComponent* DraggedMesh = DraggedWorkArea->Mesh;

	if (!DraggedMesh)
	{
		// If there's no mesh on the dragged work area, bail out or handle gracefully
		return;
	}
	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size

    // Decide how you want to incorporate the bounding box size into your 
    // check. For example, add the length of the bounding box’s diagonal 
    // to your snap threshold, or just the largest dimension, or X/Y extents, etc.
    // Here, we do a quick example adding the entire box extent size.
    float DraggedBoxExtentSize = Extent.Size() * 2.f; 
    // e.g. can consider just .X/.Y if ignoring Z

    // If the distance < SnapDistance + SnapGap + "some factor of the box size"
	//  + SnapGap + DraggedBoxExtentSize
    if (Distance < (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        // Try to overlap to see if we’re near something we can snap to
        if (UStaticMeshComponent* Mesh = DraggedWorkArea->Mesh)
        {
            // Use the sphere radius as an overlap check
            FBoxSphereBounds MeshBounds = Mesh->CalcBounds(Mesh->GetComponentTransform());
            float OverlapRadius = MeshBounds.SphereRadius;

            TArray<AActor*> OverlappedActors;
            bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
                this,
                HitResult.Location,
                OverlapRadius,
                TArray<TEnumAsByte<EObjectTypeQuery>>(),
                AActor::StaticClass(),
                TArray<AActor*>(),  // Actors to ignore
                OverlappedActors
            );

            if (bAnyOverlap && OverlappedActors.Num() > 0)
            {
                for (AActor* OverlappedActor : OverlappedActors)
                {
                    // Ignore if the overlapped actor is invalid 
                    // or the same as the dragged one
                    if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
                    {
                        continue;
                    }

                    AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
                    ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
                    if (OverlappedWorkArea || OverlappedBuilding)
                    {
                        // Gate by mouse distance using dynamic release threshold (sum half-XY extents + 150)
                        {
                            FVector TmpCenter, TmpExtent;
                            if (GetActorBoundsForSnap(OverlappedActor, TmpCenter, TmpExtent))
                            {
                                const float DragXY = FMath::Max(Extent.X, Extent.Y);
                                const float OtherXY = FMath::Max(TmpExtent.X, TmpExtent.Y);
                                const float ReleaseThreshold = DragXY + OtherXY + 150.f;
                                const float AcquireThreshold = ReleaseThreshold * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
                                const float MouseToCandidate = FVector::Dist2D(MouseGround, TmpCenter);
                                if (MouseToCandidate > AcquireThreshold)
                                {
                                    continue;
                                }
                            }
                        }
						bool StopLoop = false;
                        UStaticMeshComponent* OverlappedMesh = nullptr;
                        if (OverlappedWorkArea)
                        {
                            OverlappedMesh = OverlappedWorkArea->Mesh;
                            if (OverlappedWorkArea->IsNoBuildZone)
                            {
                                DraggedWorkArea->TemporarilyChangeMaterial();
                                break;
                            }
                            else if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Secondary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Tertiary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Rare ||
                                     OverlappedWorkArea->Type == WorkAreaData::Epic ||
                                     OverlappedWorkArea->Type == WorkAreaData::Legendary)
                            {
                                break;
                            }
                        }

                        FVector OtherCenter, OtherExtent;
                        if (!GetActorBoundsForSnap(OverlappedActor, OtherCenter, OtherExtent))
                        {
                            continue;
                        }

                        float XYDistance = FVector::Dist2D(
                            DraggedWorkArea->GetActorLocation(),
                            OverlappedActor->GetActorLocation()
                        );

                        float CombinedXYExtent = (Extent.X + OtherExtent.X +
                                                  Extent.Y + OtherExtent.Y) * 0.5f;

                        float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;

                        if (XYDistance < SnapThreshold)
                        {
                            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
                            return;
                        }
                    }
                }
            }
        }
    }
    //---------------------------------
    // If no snap from overlap, try a fallback proximity scan (works with ISMs without overlaps)
    //---------------------------------
    {
        AActor* BestCandidate = nullptr;
        UStaticMeshComponent* BestCandidateMesh = nullptr;
        float BestCandidateDist = TNumericLimits<float>::Max();

        // Scan WorkAreas
        for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
        {
            AWorkArea* Candidate = *It;
            if (!Candidate || Candidate == DraggedWorkArea) continue;

            if (Candidate->IsNoBuildZone)
            {
                // Visual feedback only; don't snap to no-build zones
                DraggedWorkArea->TemporarilyChangeMaterial();
                continue;
            }
            if (Candidate->Type == WorkAreaData::Primary ||
                Candidate->Type == WorkAreaData::Secondary ||
                Candidate->Type == WorkAreaData::Tertiary ||
                Candidate->Type == WorkAreaData::Rare ||
                Candidate->Type == WorkAreaData::Epic ||
                Candidate->Type == WorkAreaData::Legendary)
            {
                continue; // resources are not snap targets
            }

            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
                continue;

            const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
            const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
            const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
            if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
            {
                BestCandidate = Candidate;
                BestCandidateMesh = Candidate->Mesh; // may be null; SnapToActor can handle
                BestCandidateDist = XYDistance;
            }
        }

        // Scan Buildings
        for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
        {
            ABuildingBase* Candidate = *ItB;
            if (!Candidate) continue;

            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
                continue;

            const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
            const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
            const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
            if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
            {
                BestCandidate = Candidate;
                BestCandidateMesh = nullptr; // buildings may be ISM; let SnapToActor resolve bounds
                BestCandidateDist = XYDistance;
            }
        }

        if (BestCandidate)
        {
            SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
            return;
        }
    }

    //---------------------------------
    // If no snap, move the WorkArea
    //---------------------------------
    if (bHit && HitResult.GetActor() != nullptr) // && !bAnyOverlap
    {
        CurrentDraggedGround = HitResult.GetActor();

        FVector NewActorPosition = MouseGround;
        // Adjust Z if needed
        NewActorPosition.Z += DraggedAreaZOffset; 
        // Client-only preview move during drag with grounded Z
        FVector GroundedPos = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);

        // Enforce no-overlap during free movement, honoring SnapGap to all WorkAreas/Buildings
        if (UStaticMeshComponent* FreeMesh = DraggedWorkArea->Mesh)
        {
            const FBoxSphereBounds DragBounds = FreeMesh->CalcBounds(FreeMesh->GetComponentTransform());
            const FVector DragExtent = DragBounds.BoxExtent;
            const FVector DragCenter = DragBounds.Origin;
            const FVector CenterToActorOffset = DragCenter - DraggedWorkArea->GetActorLocation();

            // Strict no-overlap policy: if proposed position would overlap, do not move (freeze at previous location)
            {
                TArray<AActor*> Ignored;
                Ignored.Add(DraggedWorkArea);
                TArray<AActor*> Hits;

                const FVector InflatedExtent(DragExtent.X + SnapGap, DragExtent.Y + SnapGap, DragExtent.Z);
                // Build explicit object types for reliable overlap detection
                TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

                // Use the prospective mesh center as overlap center
                const FVector TestCenter = FVector(GroundedPos.X + CenterToActorOffset.X, GroundedPos.Y + CenterToActorOffset.Y, GroundedPos.Z + CenterToActorOffset.Z);

                // Ueber die Geometrie statt ueber die Kollision - siehe GatherBlockersByBounds.
                GatherBlockersByBounds(GetWorld(), TestCenter, InflatedExtent, Ignored, Hits);
                const bool bOverlap = Hits.Num() > 0;

                if (bOverlap)
                {
                    for (AActor* A : Hits)
                    {
                        if (!A || A == DraggedWorkArea) continue;
                        if (RTSGround::IsGround(A)) continue; // ignore ground
                        if (Cast<AWorkArea>(A) || Cast<ABuildingBase>(A))
                        {
                            // stop movement immediately; keep last safe position
                            GroundedPos = DraggedWorkArea->GetActorLocation();
                            break;
                        }
                    }
                }
            }
        }

        DraggedWorkArea->SetActorLocation(GroundedPos);

        WorkAreaIsSnapped = false;
    }
}


void AExtendedControllerBase::SetWorkArea(FTransform AreaTransform)
{
    // Sanity check that we have at least one "SelectedUnit"
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
    {
        return;
    }

    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea)
    {
        return;
    }
	
	SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

    const FVector AreaLocation = AreaTransform.GetLocation();
    // Raycast from the mouse into the scene
    FVector Start = AreaLocation+FVector(0.f, 0.f, 1000.f);
    FVector End   = AreaLocation-FVector(0.f, 0.f, 1000.f);

    FHitResult HitResult;
    FCollisionQueryParams CollisionParams;
    CollisionParams.bTraceComplex = true;
    CollisionParams.AddIgnoredActor(DraggedWorkArea);

    bool bHit = GetWorld()->LineTraceSingleByChannel(
        HitResult,
        Start,
        End,
        ECC_Visibility,
        CollisionParams
    );

    // Compute distance from the drag’s current location to the raycast hit, constrained to NavMesh
    UNavigationSystemV1* NavSys2 = UNavigationSystemV1::GetCurrent(GetWorld());
    if (!bHit || !NavSys2)
    {
        return; // freeze when no valid ground hit or nav system not available
    }
    FNavLocation NavLoc2;
    const bool bOnNav2 = NavSys2->ProjectPointToNavigation(HitResult.Location, NavLoc2, FVector(100.f,100.f,300.f));
    if (!bOnNav2)
    {
        return; // mouse not over NavMesh: stop moving until it is
    }
    const FVector MouseGround = NavLoc2.Location;
    float Distance = FVector::Dist(
        MouseGround,
        DraggedWorkArea->GetActorLocation()
    );

    // If currently snapped, keep updating snap while mouse stays within release distance; otherwise release
    if (CurrentSnapActor)
    {
        if (!IsValid(CurrentSnapActor))
        {
            CurrentSnapActor = nullptr;
            WorkAreaIsSnapped = false;
        }
        else if (bHit)
        {
            // Dynamic release threshold: half-extent(Dragged) + half-extent(Target) + 150, using MOUSE->TARGET distance
            FVector OtherCenter, OtherExtent;
            if (GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
            {
                UStaticMeshComponent* DragMeshLocal = DraggedWorkArea->Mesh;
                const FBoxSphereBounds DragBoundsLocal = DragMeshLocal ? DragMeshLocal->CalcBounds(DragMeshLocal->GetComponentTransform()) : FBoxSphereBounds();
                const FVector DragExtentLocal = DragBoundsLocal.BoxExtent;

                const float DragXY = FMath::Max(DragExtentLocal.X, DragExtentLocal.Y);
                const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
                const float ReleaseThreshold = DragXY + OtherXY + 150.f;

                const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
                if (MouseToSnapTarget > ReleaseThreshold)
                {
                    UE_LOG(LogTemp, Warning, TEXT("[SetWorkArea] Release: MouseDist=%.1f > Threshold=%.1f. DragXY=%.1f OtherXY=%.1f Target=%s"),
                        MouseToSnapTarget, ReleaseThreshold, DragXY, OtherXY, *CurrentSnapActor->GetName());
                    CurrentSnapActor = nullptr;
                    WorkAreaIsSnapped = false;
                }
                else
                {
                    SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
                    return;
                }
            }
            else
            {
                CurrentSnapActor = nullptr;
                WorkAreaIsSnapped = false;
            }
        }
    }

    //---------------------------------------
    // Get DraggedWorkArea bounding box info
    //---------------------------------------
	UStaticMeshComponent* DraggedMesh = DraggedWorkArea->Mesh;

	if (!DraggedMesh)
	{
		// If there's no mesh on the dragged work area, bail out or handle gracefully
		return;
	}
	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size

    // Decide how you want to incorporate the bounding box size into your 
    // check. For example, add the length of the bounding box’s diagonal 
    // to your snap threshold, or just the largest dimension, or X/Y extents, etc.
    // Here, we do a quick example adding the entire box extent size.
    float DraggedBoxExtentSize = Extent.Size() * 2.f; 
    // e.g. can consider just .X/.Y if ignoring Z

    // If the distance < SnapDistance + SnapGap + "some factor of the box size"
	//  + SnapGap + DraggedBoxExtentSize
    if (Distance < (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        // Try to overlap to see if we’re near something we can snap to
        if (UStaticMeshComponent* Mesh = DraggedWorkArea->Mesh)
        {
            // Use the sphere radius as an overlap check
            FBoxSphereBounds MeshBounds = Mesh->CalcBounds(Mesh->GetComponentTransform());
            float OverlapRadius = MeshBounds.SphereRadius;

            TArray<AActor*> OverlappedActors;
            bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
                this,
                HitResult.Location,
                OverlapRadius,
                TArray<TEnumAsByte<EObjectTypeQuery>>(),
                AActor::StaticClass(),
                TArray<AActor*>(),  // Actors to ignore
                OverlappedActors
            );

            if (bAnyOverlap && OverlappedActors.Num() > 0)
            {
                for (AActor* OverlappedActor : OverlappedActors)
                {
                    // Ignore if the overlapped actor is invalid 
                    // or the same as the dragged one
                    if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
                    {
                        continue;
                    }

                    AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
                    ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
                    if (OverlappedWorkArea || OverlappedBuilding)
                    {
                        // Gate by mouse distance using dynamic release threshold (sum half-XY extents + 150)
                        {
                            FVector TmpCenter, TmpExtent;
                            if (GetActorBoundsForSnap(OverlappedActor, TmpCenter, TmpExtent))
                            {
                                const FVector DraggedExtentLocal2 = DraggedBounds.BoxExtent;
                                const float DragXY = FMath::Max(Extent.X, Extent.Y);
                                const float OtherXY = FMath::Max(TmpExtent.X, TmpExtent.Y);
                                const float ReleaseThreshold = DragXY + OtherXY + 150.f;
                                const float MouseToCandidate = FVector::Dist2D(MouseGround, TmpCenter);
                                if (MouseToCandidate > ReleaseThreshold)
                                {
                                    continue;
                                }
                            }
                        }
                        UStaticMeshComponent* OverlappedMesh = nullptr;
                        if (OverlappedWorkArea)
                        {
                            OverlappedMesh = OverlappedWorkArea->Mesh;
                            if (OverlappedWorkArea->IsNoBuildZone)
                            {
                                DraggedWorkArea->TemporarilyChangeMaterial();
                                break;
                            }
                            else if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Secondary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Tertiary ||
                                     OverlappedWorkArea->Type == WorkAreaData::Rare ||
                                     OverlappedWorkArea->Type == WorkAreaData::Epic ||
                                     OverlappedWorkArea->Type == WorkAreaData::Legendary)
                            {
                                break;
                            }
                        }

                        FVector OtherCenter, OtherExtent;
                        if (!GetActorBoundsForSnap(OverlappedActor, OtherCenter, OtherExtent))
                        {
                            continue;
                        }

                        float XYDistance = FVector::Dist2D(
                            DraggedWorkArea->GetActorLocation(),
                            OverlappedActor->GetActorLocation()
                        );

                        float CombinedXYExtent = (Extent.X + OtherExtent.X +
                                                  Extent.Y + OtherExtent.Y) * 0.5f;

                        float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;

                        if (XYDistance < SnapThreshold)
                        {
                            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
                            return;
                        }
                    }
                }
            }
        }
    }
    //---------------------------------
    // If no snap from overlap, try a fallback proximity scan (works with ISMs without overlaps)
    //---------------------------------
    {
        AActor* BestCandidate = nullptr;
        UStaticMeshComponent* BestCandidateMesh = nullptr;
        float BestCandidateDist = TNumericLimits<float>::Max();

        // Scan WorkAreas
        for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
        {
            AWorkArea* Candidate = *It;
            if (!Candidate || Candidate == DraggedWorkArea) continue;

            if (Candidate->IsNoBuildZone)
            {
                // Visual feedback only; don't snap to no-build zones
                DraggedWorkArea->TemporarilyChangeMaterial();
                continue;
            }
            if (Candidate->Type == WorkAreaData::Primary ||
                Candidate->Type == WorkAreaData::Secondary ||
                Candidate->Type == WorkAreaData::Tertiary ||
                Candidate->Type == WorkAreaData::Rare ||
                Candidate->Type == WorkAreaData::Epic ||
                Candidate->Type == WorkAreaData::Legendary)
            {
                continue; // resources are not snap targets
            }

            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
                continue;

            const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
            const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
            const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
            if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
            {
                BestCandidate = Candidate;
                BestCandidateMesh = Candidate->Mesh; // may be null; SnapToActor can handle
                BestCandidateDist = XYDistance;
            }
        }

        // Scan Buildings
        for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
        {
            ABuildingBase* Candidate = *ItB;
            if (!Candidate) continue;

            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
                continue;

            const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
            const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
            const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
            if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
            {
                BestCandidate = Candidate;
                BestCandidateMesh = nullptr; // buildings may be ISM; let SnapToActor resolve bounds
                BestCandidateDist = XYDistance;
            }
        }

        if (BestCandidate)
        {
            SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
            return;
        }
    }

    //---------------------------------
    // If no snap, move the WorkArea
    //---------------------------------
    if (bHit && HitResult.GetActor() != nullptr) // && !bAnyOverlap
    {
        CurrentDraggedGround = HitResult.GetActor();

        FVector NewActorPosition = MouseGround;
        // Adjust Z if needed
        NewActorPosition.Z += DraggedAreaZOffset; 
        // Client-only preview move during drag with grounded Z
        const FVector GroundedPos2 = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);
        DraggedWorkArea->SetActorLocation(GroundedPos2);

        WorkAreaIsSnapped = false;
    }
}

void AExtendedControllerBase::Server_ClearAbilityIndicator_Implementation()
{
	while (AbilityIndicatorRefCount > 0)
	{
		HandleAbilityIndicatorEnd();
	}
}

void AExtendedControllerBase::HandleAbilityIndicatorStart(TSubclassOf<AAbilityIndicator> IndicatorClass, AGASUnit* Unit)
{
	if (!IndicatorClass) return;

	if (AbilityIndicatorRefCount == 0)
	{
		FActorSpawnParameters SpawnParams;
		SpawnParams.Owner = this;
		SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

		CurrentDraggedAbilityIndicator = GetWorld()->SpawnActor<AAbilityIndicator>(IndicatorClass, FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
		if (CurrentDraggedAbilityIndicator)
		{
			CurrentDraggedAbilityIndicator->SetActorHiddenInGame(false);
		}
		else
		{
		}
	}

	if (Unit && CurrentDraggedAbilityIndicator)
	{
		if (!CurrentDraggedAbilityIndicator->AssociatedUnits.Contains(Unit))
		{
			CurrentDraggedAbilityIndicator->AssociatedUnits.Add(Unit);
			AbilityIndicatorRefCount++;
		}
	}
	else if (!Unit)
	{
		// Fallback for when no unit is provided (legacy behavior or special cases)
		AbilityIndicatorRefCount++;
	}
}

void AExtendedControllerBase::HandleAbilityIndicatorEnd(AGASUnit* Unit)
{
	
	if (CurrentDraggedAbilityIndicator && CurrentDraggedAbilityIndicator->AssociatedUnits.Contains(Unit))
	{
		CurrentDraggedAbilityIndicator->AssociatedUnits.Remove(Unit);
		AbilityIndicatorRefCount--;
	}
	else
	{
		// Fallback for when no unit is provided, unit is not in array, or indicator is null
		AbilityIndicatorRefCount--;
	}

	if (AbilityIndicatorRefCount <= 0)
	{
		if (CurrentDraggedAbilityIndicator)
		{
			CurrentDraggedAbilityIndicator->Destroy();
			CurrentDraggedAbilityIndicator = nullptr;
		}
		AbilityIndicatorRefCount = 0;
	}
}

void AExtendedControllerBase::MoveAbilityIndicator_Local(float DeltaSeconds)
{
    // Follow-mouse and snap/pushback like WorkArea, but only when DetectOverlapWithWorkArea is enabled
    if (!CurrentDraggedAbilityIndicator)
    {
        return;
    }

    // Die Einstellungen muessen VOR dem Trace feststehen: bei bTargetLandscapeOnly darf gar nicht
    // erst TraceMouseToGround laufen. Der nimmt den ersten Treffer (das Gebaeudedach) und
    // projiziert ihn aufs Navmesh - scheitert das, verlaesst die Funktion sich hier mit return und
    // der Marker bleibt stehen, wo er war. Genau das sah aus, als klebte er am DataCenter.
    bool bNurLandschaft = CurrentDraggedAbilityIndicator->bTargetLandscapeOnly;
    ECollisionChannel MarkerKanal = CurrentDraggedAbilityIndicator->TraceChannel.GetValue();
    if (!bNurLandschaft)
    {
        for (const AUnitBase* Unit : SelectedUnits)
        {
            if (!Unit || !Unit->CurrentSnapshot.AbilityClass) continue;
            if (const UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
            {
                bNurLandschaft = AbilityCDO->bTargetLandscapeOnly;
                MarkerKanal = AbilityCDO->IndicatorTraceChannel.GetValue();
                break;
            }
        }
    }

    FVector MouseGround;
    FHitResult HitResult;
    bool bHit = false;

    if (IsLocalController())
    {
        bHit = bNurLandschaft
            ? TraceMouseToLandscape(MouseGround, HitResult, MarkerKanal)
            : TraceMouseToGround(MouseGround, HitResult);
        if (!bHit)
        {
            return;
        }
    }
    else
    {
        MouseGround = ReplicatedMouseLocation;
        bHit = true; 
    }
    
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    // Einstellungen der LAUFENDEN Faehigkeit einmal holen. Sie muessen bis ganz unten gelten:
    // die spaeteren Bodentraces schiessen von MouseGround.Z + 2000 nach unten und wuerden den
    // Marker sonst wieder auf das Dach der Einheit heben, ueber der die Maus steht.

    // Consolidated Range Check: If ANY selected unit is out of range, blink
    bool bAnyOutOfRange = false;
    for (AUnitBase* Unit : SelectedUnits)
    {
        if (!Unit) continue;
        
        float AbilityRange = 0.f;
        if (Unit->CurrentSnapshot.AbilityClass)
        {
            if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
            {
                AbilityRange = AbilityCDO->Range;
            }
        }

        if (AbilityRange > 0.f)
        {
            const float Distance = FVector::Dist(MouseGround, Unit->GetMassActorLocation());
            if (Distance > AbilityRange)
            {
                bAnyOutOfRange = true;
                break;
            }
        }
    }

    // Blink Logic
    if (bAnyOutOfRange)
    {
        AbilityIndicatorBlinkTimer += DeltaSeconds;
        if (AbilityIndicatorBlinkTimer > 0.25f)
        {
            AbilityIndicatorBlinkTimer = 0.0f;
            CurrentDraggedAbilityIndicator->SetActorHiddenInGame(!CurrentDraggedAbilityIndicator->IsHidden());
        }
    }
    else
    {
        CurrentDraggedAbilityIndicator->SetActorHiddenInGame(false);
    }

    AAbilityIndicator* CurrentIndicator = CurrentDraggedAbilityIndicator;

    // Helper: apply optional rotation to face from reference unit (the first one) to indicator location (yaw only)
    auto ApplyRotationIfNeeded = [&](AAbilityIndicator* Indicator)
    {
        if (!Indicator || !Indicator->RotatesToDirection || SelectedUnits.Num() == 0 || !SelectedUnits[0]) return;
        const FVector From = SelectedUnits[0]->GetActorLocation();
        FVector To = Indicator->GetActorLocation();
        FVector Dir = To - From; Dir.Z = 0.f;
        if (!Dir.IsNearlyZero(1e-3f))
        {
            FRotator Rot = Dir.Rotation();
            Rot.Pitch = 0.f; Rot.Roll = 0.f;
            Indicator->SetActorRotation(Rot);
        }
    };

        // Handle range check for first unit (simplified as representative)
        if (SelectedUnits.Num() > 0 && SelectedUnits[0])
        {
            AUnitBase* Unit = SelectedUnits[0];
            const FVector ALocation = Unit->GetMassActorLocation();
            const float Distance = FVector::Dist(MouseGround, ALocation);
            if (Unit->CurrentSnapshot.AbilityClass)
            {
                if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
                {
                    if (AbilityCDO->Range != 0.f && Distance > AbilityCDO->Range)
                    {
                        // Blinking already handled above by bAnyOutOfRange
                    }
                }
            }
        }

        // If DetectOverlapWithWorkArea is disabled OR mesh is missing, just follow mouse (grounded)
        if (!CurrentIndicator->DetectOverlapWithWorkArea || !CurrentIndicator->IndicatorMesh)
        {
            // Ground to landscape keeping mesh bottom on ground
            const FBoxSphereBounds MeshBounds = CurrentIndicator->IndicatorMesh ? CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform()) : FBoxSphereBounds(CurrentIndicator->GetActorLocation(), FVector::ZeroVector, 0.f);
            const float HalfH = MeshBounds.BoxExtent.Z;
            const float BottomZ = MeshBounds.Origin.Z - HalfH;
            // An anchored mesh stands on the caster, not under the actor - its height says nothing about the mouse point.
            const float OffsetActorToBottom = CurrentIndicator->bAnchorMeshAtCaster ? 0.f : BottomZ - CurrentIndicator->GetActorLocation().Z;
            FHitResult GroundHit;
            FCollisionQueryParams Params(FName(TEXT("AbilityIndicator_MouseFollowGround")), true, CurrentIndicator);
            Params.AddIgnoredActor(CurrentIndicator);
            // wird nach dem Ressourcen-Schub anhand von FinalLoc gesetzt
            FVector TraceStart, TraceEnd;
            FVector FinalLoc = MouseGround;

            // Mindestabstand zu Ressourcen. Die Pruefung stand bisher NUR im Snap-Zweig und war
            // zusaetzlich an DetectOverlapWithWorkArea gebunden - schaltet man den Zweig ab (weil
            // er den Marker an Gebaeude klebt), fiel sie ersatzlos weg. Hier wird nur in X/Y
            // weggeschoben, die Hoehe kommt danach ohnehin neu vom Boden.
            if (CurrentIndicator->DenyPlacementCloseToResources && CurrentIndicator->ResourcePlacementDistance > 0.f)
            {
                for (int32 Runde = 0; Runde < 8; ++Runde)
                {
                    FVector Schub = FVector::ZeroVector;
                    bool bVerletzt = false;
                    for (TActorIterator<AWorkArea> It(World); It; ++It)
                    {
                        AWorkArea* WA = *It;
                        if (!WA) continue;
                        const WorkAreaData::WorkAreaType T = WA->Type;
                        const bool bIstRessource = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary
                            || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare
                            || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
                        if (!bIstRessource) continue;

                        const FVector Res = WA->GetActorLocation();
                        const float D = FVector::Dist2D(FinalLoc, Res);
                        if (D < CurrentIndicator->ResourcePlacementDistance)
                        {
                            bVerletzt = true;
                            FVector Richtung = FinalLoc - Res;
                            Richtung.Z = 0.f;
                            if (Richtung.IsNearlyZero(1e-3f)) Richtung = FVector(1.f, 0.f, 0.f);
                            Richtung.Normalize();
                            Schub += Richtung * (CurrentIndicator->ResourcePlacementDistance - D + 1.f);
                        }
                    }
                    if (!bVerletzt) break;
                    FinalLoc += FVector(Schub.X, Schub.Y, 0.f);
                }
            }

            FVector NurBoden;
            if (bNurLandschaft && SnapPointToLandscape(FinalLoc, NurBoden, MarkerKanal))
            {
                // Nur die Landschaft zaehlt: der Einzeltrace unten wuerde an der ersten Einheit
                // haengenbleiben, die zwischen Startpunkt und Boden steht.
                FinalLoc.Z = NurBoden.Z - OffsetActorToBottom;
            }
            else
            {
                TraceStart = FVector(FinalLoc.X, FinalLoc.Y, FinalLoc.Z + 2000.f);
                TraceEnd   = FVector(FinalLoc.X, FinalLoc.Y, FinalLoc.Z - 10000.f);
                if (World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, MarkerKanal, Params))
                {
                    FinalLoc.Z = GroundHit.ImpactPoint.Z - OffsetActorToBottom;
                }
            }
            CurrentIndicator->SetActorLocation(FinalLoc);
            ApplyRotationIfNeeded(CurrentIndicator);
            return;
        }

        // Distance-only logic with recursive pushback (including SnapGap), same as WorkArea
        auto GroundToLandscape = [&](const FVector& InLoc)
        {
            FVector Grounded = InLoc;
            const FBoxSphereBounds MeshBoundsNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
            const float HalfH = MeshBoundsNow.BoxExtent.Z;
            const float BottomZ = MeshBoundsNow.Origin.Z - HalfH;
            // An anchored mesh stands on the caster, not under the actor - its height says nothing about the mouse point.
            const float OffsetActorToBottom = CurrentIndicator->bAnchorMeshAtCaster ? 0.f : BottomZ - CurrentIndicator->GetActorLocation().Z;
            FHitResult GroundHit;
            FCollisionQueryParams Params(FName(TEXT("AbilityIndicator_GroundTrace")), true, CurrentIndicator);
            Params.AddIgnoredActor(CurrentIndicator);
            const FVector TraceStart(InLoc.X, InLoc.Y, InLoc.Z + 2000.f);
            const FVector TraceEnd  (InLoc.X, InLoc.Y, InLoc.Z - 10000.f);
            FVector NurBoden;
            if (bNurLandschaft && SnapPointToLandscape(InLoc, NurBoden, MarkerKanal))
            {
                Grounded.Z = NurBoden.Z - OffsetActorToBottom;
            }
            else if (World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, MarkerKanal, Params))
            {
                Grounded.Z = GroundHit.ImpactPoint.Z - OffsetActorToBottom;
            }
            return Grounded;
        };

        FVector DesiredGrounded = GroundToLandscape(MouseGround);

        // Last safe position per-indicator
        static TWeakObjectPtr<AAbilityIndicator> LastIndRef = nullptr;
        static FVector LastSafeLoc = FVector::ZeroVector;
        static bool bHasLastSafe = false;
        if (LastIndRef.Get() != CurrentIndicator)
        {
            LastIndRef = CurrentIndicator;
            bHasLastSafe = false;
        }

        // Drag extents
        const FBoxSphereBounds DragBounds = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
        const FVector DragExtent = DragBounds.BoxExtent;
        const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);

        // Pick best candidate
        AActor* BestCandidate = nullptr;
        float BestDist = TNumericLimits<float>::Max();
        auto ConsiderActor = [&](AActor* Candidate)
        {
            if (!Candidate || Candidate == CurrentIndicator) return;
            // Do not consider the owner units/buildings as a blocking/snap target
            if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
            {
                for (AUnitBase* U : SelectedUnits)
                {
                    if (Candidate == U) return;
                    if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (Candidate == OwnerBuilding) return; }
                }
            }
            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent)) return;
            const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
            const float Threshold = DragXY + OtherXY;
            const float D = FVector::Dist2D(DesiredGrounded, OtherCenter);
            if (D < Threshold && D < BestDist)
            {
                BestDist = D; BestCandidate = Candidate;
            }
        };
        for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA) { ConsiderActor(*ItWA); }
        for (TActorIterator<ABuildingBase> ItBD(World); ItBD; ++ItBD) { ConsiderActor(*ItBD); }

        auto ComputeSnapForIndicator = [&](AActor* OtherActor, FVector& OutLoc)
        {
            if (!OtherActor) return false;
            const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
            const FVector DragCenter = DragNow.Origin;
            const FVector DragExt = DragNow.BoxExtent;
            const FVector CenterToActorOffset = DragCenter - CurrentIndicator->GetActorLocation();
            FVector OtherCenter, OtherExt;
            if (!GetActorBoundsForSnap(OtherActor, OtherCenter, OtherExt)) return false;
            float EffectiveGap = SnapGap;
            if (ABuildingBase* TargetBuilding = Cast<ABuildingBase>(OtherActor))
            {
                EffectiveGap = FMath::Max(0.f, SnapGap + TargetBuilding->SnapGapAdjustment);
                if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
                {
                    float R = Capsule->GetScaledCapsuleRadius();
                    if (TargetBuilding->MassActorBindingComponent)
                    {
                        R += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
                    }
                    OtherExt.X = R; OtherExt.Y = R;
                    OtherCenter = TargetBuilding->GetMassActorLocation();
                }
            }
            const FVector2D ToTarget(MouseGround.X - OtherCenter.X, MouseGround.Y - OtherCenter.Y);
            FVector NewCenter = DragCenter;
            if (FMath::Abs(ToTarget.X) >= FMath::Abs(ToTarget.Y))
            {
                const float Sign = (ToTarget.X >= 0.f) ? 1.f : -1.f;
                NewCenter.X = OtherCenter.X + Sign * (OtherExt.X + DragExt.X + EffectiveGap);
                NewCenter.Y = OtherCenter.Y;
            }
            else
            {
                const float Sign = (ToTarget.Y >= 0.f) ? 1.f : -1.f;
                NewCenter.Y = OtherCenter.Y + Sign * (OtherExt.Y + DragExt.Y + EffectiveGap);
                NewCenter.X = OtherCenter.X;
            }
            OutLoc = GroundToLandscape(NewCenter - CenterToActorOffset);
            return true;
        };

        auto ResolveDistances = [&](FVector& InOutLoc, bool& bOutAllGood)
        {
            const int32 MaxIterations = 12;
            const float Padding = 1.0f;
            const float MinStep = 0.1f;
            bOutAllGood = false;
            TArray<AActor*> Neighbors;
            for (TActorIterator<AWorkArea> ItWA2(World); ItWA2; ++ItWA2) { if (*ItWA2) Neighbors.Add(*ItWA2); }
            for (TActorIterator<ABuildingBase> ItBD2(World); ItBD2; ++ItBD2) { if (*ItBD2) Neighbors.Add(*ItBD2); }
            FVector Working = InOutLoc;
            bool bSolved = false;
            for (int32 Iter=0; Iter<MaxIterations; ++Iter)
            {
                CurrentIndicator->SetActorLocation(Working);
                const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
                const FVector DragExtNow = DragNow.BoxExtent;
                const float DragR = FMath::Max(DragExtNow.X, DragExtNow.Y);
                bool bAnyViolation = false;
                FVector Accum = FVector::ZeroVector;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    // Do not be blocked by the owning units/buildings
                    if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
                    {
                        bool bIsSelected = false;
                        for (AUnitBase* U : SelectedUnits)
                        {
                            if (N == U) { bIsSelected = true; break; }
                            if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (N == OwnerBuilding) { bIsSelected = true; break; } }
                        }
                        if (bIsSelected) continue;
                    }
                    FVector NC, NE; if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    float Required = DragR + NR + SnapGap;
                    if (CurrentIndicator->DetectOverlapWithWorkArea && CurrentIndicator->DenyPlacementCloseToResources)
                    {
                        if (AWorkArea* NeighborWA = Cast<AWorkArea>(N))
                        {
                            const WorkAreaData::WorkAreaType T = NeighborWA->Type;
                            const bool bIsResourceType = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
                            if (bIsResourceType)
                            {
                                Required = FMath::Max(Required, CurrentIndicator->ResourcePlacementDistance);
                            }
                        }
                    }
                    const float D = FVector::Dist2D(DragNow.Origin, NC);
                    if (D < Required)
                    {
                        bAnyViolation = true;
                        FVector Dir = (DragNow.Origin - NC); Dir.Z = 0.f;
                        if (Dir.IsNearlyZero(1e-3f)) Dir = FVector(1,0,0);
                        Dir.Normalize();
                        const float Push = (Required - D) + Padding;
                        Accum += Dir * Push;
                    }
                }
                if (!bAnyViolation) { bSolved = true; break; }
                if (Accum.Size2D() < MinStep) break;
                Working += FVector(Accum.X, Accum.Y, 0.f);
            }
            CurrentIndicator->SetActorLocation(Working);
            if (!bSolved)
            {
                const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
                const FVector DragExtNow = DragNow.BoxExtent;
                const float DragR = FMath::Max(DragExtNow.X, DragExtNow.Y);
                bool bStillBad = false;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    // Do not be blocked by the owning units/buildings
                    if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
                    {
                        bool bIsSelected = false;
                        for (AUnitBase* U : SelectedUnits)
                        {
                            if (N == U) { bIsSelected = true; break; }
                            if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (N == OwnerBuilding) { bIsSelected = true; break; } }
                        }
                        if (bIsSelected) continue;
                    }
                    FVector NC, NE; if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    const float Required = DragR + NR + SnapGap;
                    const float D = FVector::Dist2D(DragNow.Origin, NC);
                    if (D < Required) { bStillBad = true; break; }
                }
                if (!bStillBad) bSolved = true;
            }
            bOutAllGood = bSolved;
            InOutLoc = Working;
        };

        if (BestCandidate)
        {
            FVector SnapLoc;
            if (ComputeSnapForIndicator(BestCandidate, SnapLoc))
            {
                CurrentIndicator->SetActorLocation(SnapLoc);
                bool bAllGood = false; FVector Corrected = SnapLoc; ResolveDistances(Corrected, bAllGood);
                if (!bAllGood)
                {
                    if (bHasLastSafe) { CurrentIndicator->SetActorLocation(LastSafeLoc); ApplyRotationIfNeeded(CurrentIndicator); }
                    WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
                }
                else
                {
                    CurrentIndicator->SetActorLocation(Corrected);
                    ApplyRotationIfNeeded(CurrentIndicator);
                    LastSafeLoc = Corrected; bHasLastSafe = true; WorkAreaIsSnapped = true; CurrentSnapActor = BestCandidate;
                }
                return;
            }
        }

        // No snap -> free move then resolve
        {
            FVector Proposed = DesiredGrounded;
            CurrentIndicator->SetActorLocation(Proposed);
            bool bAllGood = false; ResolveDistances(Proposed, bAllGood);
            if (!bAllGood)
            {
                if (bHasLastSafe) { CurrentIndicator->SetActorLocation(LastSafeLoc); ApplyRotationIfNeeded(CurrentIndicator); }
                WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
            }
            else
            {
                CurrentIndicator->SetActorLocation(Proposed);
                ApplyRotationIfNeeded(CurrentIndicator);
                LastSafeLoc = Proposed; bHasLastSafe = true; WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
            }
        }
}

void AExtendedControllerBase::Server_SpawnExtensionConstructionUnit_Implementation(AUnitBase* Unit, AWorkArea* WA)
{
	if (!WA || !Unit) return;
	if (!WA->IsExtensionArea) return;
	
	UWorld* World = GetWorld();
	if (!World) return;

	if (WA->ConstructionUnitClass)
	{
 	// Determine desired yaw for extension based on WA position relative to the initiating Unit
	FRotator DesiredRot = WA->ServerMeshRotationBuilding;
	if (Unit)
	{
		const FVector UnitLoc = Unit->GetMassActorLocation();
		const FVector WLoc = WA->GetActorLocation();
		const FVector2D Delta2D(WLoc.X - UnitLoc.X, WLoc.Y - UnitLoc.Y);
		if (FMath::Abs(Delta2D.X) >= FMath::Abs(Delta2D.Y))
		{
			DesiredRot = FRotator(0.f, (Delta2D.X >= 0.f) ? 0.f : 180.f, 0.f);
		}
		else
		{
			DesiredRot = FRotator(0.f, (Delta2D.Y >= 0.f) ? 90.f : 270.f, 0.f);
		}
	}
	WA->ServerMeshRotationBuilding = DesiredRot;

		FVector CASpawnLoc = WA->GetActorLocation();
	const FTransform SpawnTM(DesiredRot, CASpawnLoc);
	AUnitBase* NewConstruction = World->SpawnActorDeferred<AUnitBase>(WA->ConstructionUnitClass, SpawnTM, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (NewConstruction)
	{
		NewConstruction->SetCharacterVisibility(false);
		// Ground trace at the area center to find floor Z
		FBox AreaBox = WA->Mesh ? WA->Mesh->Bounds.GetBox() : WA->GetComponentsBoundingBox(true);
		const FVector AreaSize = AreaBox.GetSize();
		FHitResult Hit;
		// Ground trace at the WA actor pivot — the same reference the finished building
		// spawns at — so site and building derive one GroundZ (mirrors the worker path).
		FVector Start = CASpawnLoc + FVector(0, 0, 10000.f);
		FVector End = CASpawnLoc - FVector(0, 0, 10000.f);
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(WA);
		Params.AddIgnoredActor(NewConstruction);
		Params.AddIgnoredActor(Unit);
		bool bHit = GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Params);
		float GroundZ = bHit ? Hit.Location.Z : WA->GetActorLocation().Z;

		NewConstruction->FlyHeight = WA->GetActorLocation().Z - GroundZ;
		NewConstruction->TeamId = Unit->TeamId;

		// Ensure every runtime-spawned construction unit gets a unique UnitIndex on the server
		// (level-placed units are assigned in ARTSGameModeBase::FillUnitArrays).
		if (ARTSGameModeBase* GM = World->GetAuthGameMode<ARTSGameModeBase>())
		{
			if (NewConstruction->UnitIndex <= 0)
			{
				GM->AddUnitIndexAndAssignToAllUnitsArrayWithIndex(NewConstruction, INDEX_NONE, FUnitSpawnParameter());
			}
			else
			{
				// Make sure the unit is tracked by the authoritative unit list as well
				if (!GM->AllUnits.Contains(NewConstruction))
				{
					GM->AllUnits.Add(NewConstruction);
				}
			}
		}

		if (WA->BuildingClass)
		{
			if (ABuildingBase* BuildingCDO = WA->BuildingClass->GetDefaultObject<ABuildingBase>())
			{
				NewConstruction->DefaultAttributeEffect = BuildingCDO->DefaultAttributeEffect;
				// The building's talent effects too (see UUnitStateProcessor::HandleWorkerOrBuildingCastProgress).
				NewConstruction->StaminaInvestmentEffect = BuildingCDO->StaminaInvestmentEffect;
				NewConstruction->AttackPowerInvestmentEffect = BuildingCDO->AttackPowerInvestmentEffect;
				NewConstruction->WillpowerInvestmentEffect = BuildingCDO->WillpowerInvestmentEffect;
				NewConstruction->HasteInvestmentEffect = BuildingCDO->HasteInvestmentEffect;
				NewConstruction->ArmorInvestmentEffect = BuildingCDO->ArmorInvestmentEffect;
				NewConstruction->MagicResistanceInvestmentEffect = BuildingCDO->MagicResistanceInvestmentEffect;
			}
		}
		if (AConstructionUnit* CU = Cast<AConstructionUnit>(NewConstruction))
		{
			CU->Worker = Unit;
			CU->WorkArea = WA;
			CU->CastTime = WA->BuildTime;

			// Seed the HUD-indicator footprint from the finished building BEFORE
			// FinishSpawning, so the values ride in the initial spawn bunch to clients.
			CU->SeedIndicatorFootprint(WA);

			// Direkt danach und ebenfalls VOR FinishSpawning: die Baustelle auf den Grundriss
			// des kuenftigen Gebaeudes skalieren. Liest die Werte, die die Zeile darueber setzt.
			CU->ApplyBuildingFootprintScale(WA);

			if (CU->SetOffsetsDueToWorkAreaBounds && WA->Mesh)
			{
				const FBoxSphereBounds MeshBounds = WA->Mesh->CalcBounds(WA->Mesh->GetRelativeTransform());
				CU->DefaultOscOffsetA.Z = MeshBounds.Origin.Z - MeshBounds.BoxExtent.Z;
				CU->DefaultOscOffsetB.Z = MeshBounds.Origin.Z + MeshBounds.BoxExtent.Z;
			}
		}
		NewConstruction->ServerMeshRotation = DesiredRot;
		NewConstruction->FinishSpawning(SpawnTM);
		if (NewConstruction->AbilitySystemComponent)
		{
			NewConstruction->AbilitySystemComponent->InitAbilityActorInfo(NewConstruction, NewConstruction);
			NewConstruction->InitializeAttributes();
			
			// Start construction with minimal health/shield so it progresses over time
			if (NewConstruction->Attributes)
			{
				// As a fraction: the Mass binding resets the attributes to the building's full values later.
				NewConstruction->ApplySpawnHealthFraction(0.05f, 0.05f);
				NewConstruction->OpenHealthWidget = true;
				NewConstruction->bShowLevelOnly = false;
				NewConstruction->UpdateWidget();
			}
		}
		NewConstruction->SetMeshRotationServer();
		// Fit/ground-align and visuals same as before
			{
				FBox PreBox = NewConstruction->GetComponentsBoundingBox(true);
				FVector UnitSize = PreBox.GetSize();
				if (/* drones must NOT be area-fit-scaled: a large/non-uniform base scale applied after FinishSpawning with replication off races the client-side drone-param capture and destabilizes the orbiting ISM */ (!Cast<AConstructionUnit>(NewConstruction) || !Cast<AConstructionUnit>(NewConstruction)->DroneBehavior) && !UnitSize.IsNearlyZero(1e-3f) && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
				{
					const float Margin = 0.98f;
					const float ScaleX = (AreaSize.X * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.X);
					const float ScaleY = (AreaSize.Y * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.Y);
					const float ScaleZComp = (AreaSize.Z * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.Z);
					const float Uniform = FMath::Max(FMath::Min(ScaleX, ScaleY), 0.1f);
					FVector NewScale = NewConstruction->GetActorScale3D();
					NewScale.X = Uniform;
					NewScale.Y = Uniform;
					NewScale.Z = Uniform;
					if (AConstructionUnit* CU_ScaleCheck = Cast<AConstructionUnit>(NewConstruction))
					{
						if (CU_ScaleCheck->ScaleZ)
						{
							NewScale.Z = ScaleZComp;
						}
					}
					// Grenzen der Baustelle (MinConstructionScale/MaxConstructionScale), wie im BuildStateProcessor.
					FVector BauScale = NewScale * 2.f * WA->ScaleConstructionUnit;
					if (const AConstructionUnit* GrenzCU = Cast<AConstructionUnit>(NewConstruction))
					{
						BauScale = GrenzCU->ClampConstructionScale(BauScale);
					}
					NewConstruction->SetActorScale3D(BauScale);
				}
				else if (Cast<AConstructionUnit>(NewConstruction) && Cast<AConstructionUnit>(NewConstruction)->DroneBehavior && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
				{
					if (UCapsuleComponent* Capsule = Cast<AConstructionUnit>(NewConstruction)->GetCapsuleComponent())
					{
						const float CapMargin = 0.98f;
						const float NewRadius = FMath::Max(AreaSize.X, AreaSize.Y) * 0.5f * CapMargin;
						const float NewHalfHeight = FMath::Max(AreaSize.Z * 0.5f, NewRadius);
						Capsule->SetCapsuleSize(NewRadius, NewHalfHeight, true);
					}

					// Impact-VFX surface fix: the resized capsule is a large CIRCLE (radius = half the
					// WorkArea's LONGEST side). Projecting the projectile impact onto that circle put the VFX
					// ~100-500u off the actual (thin) wall mesh -- and because the drone's effective capsule
					// radius (GetScaledCapsuleRadius + AdditionalCapsuleRadius) came out NEGATIVE, the point
					// even flipped to the FAR side. Fix: give the drone CU a tagged BoxCollision component
					// matching the WorkArea mesh's ORIENTED bounds. ComputeImpactSurfaceXY then takes the box
					// branch, which clamps the impact onto the NEAREST wall face (correct side + wall shape).
					// Server-only is sufficient: the impact is computed server-side (MassProjectileImpactProcessor
					// -> HandleProjectileImpact is a Server RPC) and the final VFX position is multicast with the
					// baked location (FireEffectsAtLocation is NetMulticast). NoCollision so it never perturbs
					// the physics/projectile hit detection -- it's purely a geometry marker for the surface math.
					AConstructionUnit* DroneCU = Cast<AConstructionUnit>(NewConstruction);
					if (WA->Mesh)
					{
						FVector BoxHalfExtent(FMath::Max(AreaSize.X, 1.f) * 0.5f, FMath::Max(AreaSize.Y, 1.f) * 0.5f, FMath::Max(AreaSize.Z, 1.f) * 0.5f);
						FVector BoxWorldLoc = WA->Mesh->GetComponentLocation();
						const FRotator BoxWorldRot = WA->Mesh->GetComponentRotation();
						if (const UStaticMesh* WASM = WA->Mesh->GetStaticMesh())
						{
							const FBoxSphereBounds LocalB = WASM->GetBounds();
							BoxHalfExtent = LocalB.BoxExtent * WA->Mesh->GetComponentScale();
							BoxWorldLoc = WA->Mesh->GetComponentTransform().TransformPosition(LocalB.Origin);
						}
						if (UBoxComponent* ImpactBox = NewObject<UBoxComponent>(DroneCU))
						{
							ImpactBox->RegisterComponent();
							ImpactBox->AttachToComponent(DroneCU->GetRootComponent(), FAttachmentTransformRules::KeepWorldTransform);
							ImpactBox->SetBoxExtent(BoxHalfExtent, false);
							ImpactBox->SetWorldLocationAndRotation(BoxWorldLoc, BoxWorldRot);
							ImpactBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
							ImpactBox->ComponentTags.Add(AUnitBase::BoxCollisionTag);
							DroneCU->BoxCollisionComponent = ImpactBox;
						}
					}
				}

				// Recenter (was disabled here, making extension sites the one path that never
				// centered): anchor the VISUAL bounds on the WA actor pivot — the same reference
				// the finished building spawns at — mirroring the worker-build path
				// (UnitStateProcessor). Runs in the spawn frame, so the corrected location still
				// rides in the initial replication bunch. Drones stay exempt like the fit-scale
				// above: they never moved in this path before, and post-FinishSpawning transform
				// changes race the client-side drone-param capture.
				if (!Cast<AConstructionUnit>(NewConstruction) || !Cast<AConstructionUnit>(NewConstruction)->DroneBehavior)
				{
					AConstructionUnit::AlignConstructionToArea(NewConstruction, CASpawnLoc, GroundZ);
				}
			}
			if (AConstructionUnit* CU_Anim = Cast<AConstructionUnit>(NewConstruction))
			{
				if (!CU_Anim->DroneBehavior)
				{
					const float AnimDuration = WA->BuildTime * 0.95f;
					CU_Anim->MulticastStartRotateVisual(CU_Anim->DefaultRotateAxis, CU_Anim->DefaultRotateDegreesPerSecond, AnimDuration);
					CU_Anim->MulticastStartOscillateVisual(CU_Anim->DefaultOscOffsetA, CU_Anim->DefaultOscOffsetB, CU_Anim->DefaultOscillationCyclesPerSecond, AnimDuration);
					if (CU_Anim->bPulsateScaleDuringBuild)
					{
						CU_Anim->MulticastPulsateScale(CU_Anim->PulsateMinMultiplier, CU_Anim->PulsateMaxMultiplier, CU_Anim->PulsateTimeMinToMax, true);
					}
				}
			}
			// Reconcile the Mass base transform (PositionedTransform) to the final actor transform
				// and re-capture the ISM BaseOffset, mirroring the proven-stable normal WorkArea path
				// (UnitStateProcessor.cpp). Without this the drone's frozen base and captured BaseOffset
				// can stay stale/un-scaled on the client, so the orbiting ISM composes against a wrong
				// base. SyncTranslation does not move the actor; it only writes the current actor
				// loc/rot/scale into the transform fragment + PositionedTransform.
				NewConstruction->SyncTranslation();
				if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(NewConstruction))
				{
					if (FMassUnitVisualFragment* VF = MassUnit->GetMutableVisualFragment())
					{
						for (FMassUnitVisualInstance& Inst : VF->VisualInstances)
						{
							if (Inst.TemplateISM.IsValid())
							{
								Inst.BaseOffset = Inst.TemplateISM->GetRelativeTransform();
								Inst.CurrentRelativeTransform = Inst.BaseOffset;
							}
						}
					}
				}
				WA->ConstructionUnit = NewConstruction;
			WA->bConstructionUnitSpawned = true;
			NewConstruction->BuildArea = WA;
			if (AConstructionUnit* CU = Cast<AConstructionUnit>(NewConstruction))
			{
				// The CU's Mass entity may not be bound yet here (esp. on a ListenServer), so
				// SwitchEntityTagByState below can no-op; set the persistent state so the post-binding
				// UnitSpawned handler (UnitClientTagSyncProcessor) applies Casting once the entity is valid.
				CU->UnitState = UnitData::Casting;
				CU->UnitStatePlaceholder = UnitData::Idle;
				CU->StoredUnitState = UnitData::Casting;
				CU->SwitchEntityTagByState(UnitData::Casting, UnitData::Idle);

				// Extension builds are driven by THIS ConstructionUnit sitting in Casting (not via a GAS
				// ability), so it never receives the casting-watchdog tag the GAS path adds. Give it
				// FMassCastingFallbackTag so UCastingFallBackProcessor re-forces Casting each tick until the
				// cast completes (the processor self-removes the tag near completion), so the server "initial
				// kick" (Batch_KickUnits) stripping FMassStateCastingTag can't lock the site into Idle before
				// the cast finishes. Scoped to this path: server authority, extension WorkArea, CU-driven.
				if (CU->MassActorBindingComponent)
				{
					const FMassEntityHandle CUEntity = CU->MassActorBindingComponent->GetMassEntityHandle();
					if (CUEntity.IsValid())
					{
						if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
						{
							MassSubsystem->GetMutableEntityManager().Defer().AddTag<FMassCastingFallbackTag>(CUEntity);
						}
					}
				}
				UE_LOG(LogTemp, Warning, TEXT("[JUNIE] Spawned ConstructionUnit %s, DroneBehavior=%d"), *CU->GetName(), (int)CU->DroneBehavior);
			}
			
				if (!Unit->CurrentDraggedWorkArea)
				{
					return;
				}
				
					// Third and last assignment path that handed out a BuildArea raw. Like the other two it
					// has to give the deposit its slot back and register on the site, otherwise the node keeps
					// counting a worker that is off building an extension.
					if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(Unit))
					{
						WorkerUnit->ReleaseResourcePlace();
					}

					Unit->BuildArea = Unit->CurrentDraggedWorkArea;
					Unit->BuildArea->TeamId = Unit->TeamId;
					Unit->BuildArea->PlannedBuilding = true;
					Unit->BuildArea->ControlTimer = 0.f;
					if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(Unit))
					{
						Unit->BuildArea->AddWorkerToArray(WorkerUnit);
					}
					Unit->BuildArea->AddAreaToGroup();
					AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode);

					if(ResourceGameMode && Unit->BuildArea->IsPaid)
					{
						ResourceGameMode->ModifyResource(EResourceType::Primary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.PrimaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Secondary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.SecondaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Tertiary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.TertiaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Rare, Unit->TeamId, -Unit->BuildArea->ConstructionCost.RareCost);
						ResourceGameMode->ModifyResource(EResourceType::Epic, Unit->TeamId, -Unit->BuildArea->ConstructionCost.EpicCost);
						ResourceGameMode->ModifyResource(EResourceType::Legendary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.LegendaryCost);
					}
				 Unit->CurrentDraggedWorkArea = nullptr;
		}
	}
}

void AExtendedControllerBase::SendWorkerToWork_Implementation(AUnitBase* Worker)
{

	if (!Worker)
	{
		UE_LOG(LogTemp, Error, TEXT("Worker is null! Cannot proceed."));
		return;
	}

	if (!Worker->CurrentDraggedWorkArea)
	{
		UE_LOG(LogTemp, Error, TEXT("Worker->CurrentDraggedWorkArea is null! Cannot assign to Worker."));
		return;
	}
	
		// Switching to construction duty: give the deposit's mining slot back (see SendWorkerToWorkArea).
		Worker->ReleaseResourcePlace();

		Worker->BuildArea = Worker->CurrentDraggedWorkArea;
		Worker->BuildArea->TeamId = Worker->TeamId;
		Worker->BuildArea->PlannedBuilding = true;
		Worker->BuildArea->ControlTimer = 0.f;
		Worker->BuildArea->AddAreaToGroup();

		// REINE DIAGNOSE, kein Eingriff - Nutzerpunkte 2 und 4.
		//
		// Der Pruefsatz in DropWorkAreaForUnit (Zeile ~5241 ff.) kontrolliert ausschliesslich den
		// BAUPLATZ SELBST: Navmesh, Steigung, Klippennaehe, Sperrzone, Ressourcennaehe,
		// Ueberlappung. Was er NICHT prueft, ist die ERREICHBARKEIT vom Arbeiter aus. Ein Platz
		// kann alle Pruefungen bestehen und trotzdem auf einer Navmesh-Insel liegen, zu der es
		// keinen Weg gibt - oder der Weg wurde inzwischen zugebaut. Das sind zwei verschiedene
		// Fehler, und diese Zeile trennt sie:
		//   Ergebnis=Fehlgeschlagen -> gar kein Weg (Insel / abgeschnitten)
		//   Ergebnis=Teilweise      -> Weg endet unterwegs, RestZumPlatz zeigt wie weit davor
		//   Ergebnis=Voll           -> Platz ist erreichbar, das Problem liegt woanders
		if (UWorld* DiagWorld = GetWorld())
		{
			if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(DiagWorld))
			{
				const FVector Von = Worker->GetMassActorLocation();
				const FVector Nach = Worker->BuildArea->GetActorLocation();
				if (const ANavigationData* NavData = NavSys->GetDefaultNavDataInstance())
				{
					FPathFindingQuery Query(nullptr, *NavData, Von, Nach);
					Query.SetAllowPartialPaths(true);
					const FPathFindingResult Ergebnis = NavSys->FindPathSync(Query, EPathFindingMode::Regular);

					const TCHAR* Lage = TEXT("Fehlgeschlagen");
					float RestZumPlatz = -1.f;
					if (Ergebnis.IsSuccessful() && Ergebnis.Path.IsValid())
					{
						const FVector Ende = Ergebnis.Path->GetEndLocation();
						RestZumPlatz = FVector::Dist2D(Ende, Nach);
						Lage = Ergebnis.Path->IsPartial() ? TEXT("Teilweise") : TEXT("Voll");
					}

					// BEIDE ENDEN messen, nicht nur das Ergebnis.
					//
					// In Runde 94 habe ich aus fehlgeschlagenen Pfaden geschlossen, die BAUPLAETZE
					// seien unerreichbar, und daraufhin abgelehnt - die Xeno brachen komplett
					// zusammen (165 Ablehnungen, 0 Gebaeude). Tatsaechlich stand der ARBEITER
					// neben dem Navmesh, und von dort schlaegt jeder Pfad fehl, egal wohin.
					// Eine Pfadsuche misst immer BEIDE Enden. Deshalb hier getrennt:
					//   ArbeiterAbw gross -> der Arbeiter steht daneben, der Platz ist unschuldig
					//   PlatzAbw gross    -> der Bauplatz liegt daneben
					//   beide klein       -> beide auf dem Navmesh, es gibt schlicht keine Verbindung
					const FVector Suchbox(500.f, 500.f, 500.f);
					FNavLocation ProjArbeiter, ProjPlatz;
					const bool bArbeiterAufNav = NavSys->ProjectPointToNavigation(Von, ProjArbeiter, Suchbox);
					const bool bPlatzAufNav   = NavSys->ProjectPointToNavigation(Nach, ProjPlatz, Suchbox);
					const float ArbeiterAbw = bArbeiterAufNav ? FVector::Dist(Von, ProjArbeiter.Location) : -1.f;
					const float PlatzAbw    = bPlatzAufNav   ? FVector::Dist(Nach, ProjPlatz.Location)   : -1.f;

					UE_LOG(LogTemp, Warning,
						TEXT("[BauplatzWeg] Team=%d Platz=(%.0f, %.0f) Arbeiter=(%.0f, %.0f) Luftlinie=%.0f Ergebnis=%s RestZumPlatz=%.0f ArbeiterAufNav=%d ArbeiterAbw=%.0f PlatzAufNav=%d PlatzAbw=%.0f"),
						Worker->TeamId, Nach.X, Nach.Y, Von.X, Von.Y,
						FVector::Dist2D(Von, Nach), Lage, RestZumPlatz,
						bArbeiterAufNav ? 1 : 0, ArbeiterAbw,
						bPlatzAufNav ? 1 : 0, PlatzAbw);
				}
			}
		}
		// Register on the site like the other two dispatch paths do (SendWorkerToWorkArea, SwitchBuildArea).
		// Without it the area reports zero workers while someone is walking to it, so it reads as unmanned
		// and other logic that counts Workers.Num() treats the site as free.
		Worker->BuildArea->AddWorkerToArray(Worker);
		AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode);

		if(ResourceGameMode && Worker->BuildArea->IsPaid)
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare, Worker->TeamId, -Worker->BuildArea->ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic, Worker->TeamId, -Worker->BuildArea->ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.LegendaryCost);
		}

		// --- NEU: Sofortiges Update der Mass-Fragmente ---
		FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (Worker->GetMassEntityData(EntityManager, EntityHandle))
		{
			FMassWorkerStatsFragment* WorkerStats = EntityManager->GetFragmentDataPtr<FMassWorkerStatsFragment>(EntityHandle);
			const FMassAgentCharacteristicsFragment* CharFragment = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle);
			FMassAIStateFragment* StateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);

			if (WorkerStats && Worker->BuildArea)
			{
				WorkerStats->BuildingAreaAvailable = true;

				FVector WorkerLoc = Worker->GetMassActorLocation();
				FVector AreaLoc = Worker->BuildArea->GetActorLocation();
				FVector DirToWorker = (WorkerLoc - AreaLoc);
				DirToWorker.Z = 0.f;
				DirToWorker = DirToWorker.GetSafeNormal();

				float AreaRadius = Worker->BuildArea->GetCollisionRadiusInDirection(DirToWorker);
				float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, Worker->GetMassActorRotation()) : 0.f;

				FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
				TargetXY = ProjectLocationToNavMeshOnEdge(Worker->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);

				WorkerStats->BuildAreaRadius = AreaRadius;
				WorkerStats->BuildAreaArrivalDistance = 5.f * Worker->MovementAcceptanceRadius; 
				WorkerStats->BuildingAvailable = Worker->BuildArea->Building ? true : false;
				WorkerStats->BuildAreaPosition = FindGroundLocationAtPosition(this, TargetXY, {Worker, Worker->BuildArea});
				WorkerStats->BuildTime = Worker->BuildArea->BuildTime;
			}

			if (StateFrag)
			{
				StateFrag->StateTimer = 0.f;
				StateFrag->SwitchingState = false; // Setzen auf false, damit der neue State im Processor sofort greift
			}
		}
	
		// Check if the worker is overlapping with the build area
		if (Worker->IsOverlappingActor(Worker->BuildArea))
		{
			// If they are overlapping, set the state to 'Build'
			if (AUnitBase* UnitBase = Cast<AUnitBase>(Worker))
			{
				UnitBase->CastTime = Worker->BuildArea->BuildTime;
			}
			Worker->SetUnitState(UnitData::Build);
			Worker->SwitchEntityTagByState(UnitData::Build, Worker->UnitStatePlaceholder);
			Worker->SetUEPathfinding = true;
		}
		else
		{
			// If they are not overlapping, set the state to 'GoToBuild'
			Worker->SetUnitState(UnitData::GoToBuild);
			Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
			Worker->SetUEPathfinding = true;
		}
	

	

	
	 Worker->CurrentDraggedWorkArea = nullptr;
}


void AExtendedControllerBase::SendWorkerToBase_Implementation(AUnitBase* Worker)
{
	if (!Worker)
	{
		UE_LOG(LogTemp, Error, TEXT("Worker is null! Cannot proceed."));
		return;
	}
	
	Worker->SetUnitState(UnitData::GoToBase);
	Worker->SwitchEntityTagByState(UnitData::GoToBase, Worker->UnitStatePlaceholder);
}



void AExtendedControllerBase::SetAbilityEnabledByKey(AUnitBase* UnitBase, const FString& Key, bool bEnable)
{
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	
	if (UnitBase && UnitBase->HasAuthority())
	{
		if (UWorld* World = GetWorld())
		{
			int32 SentCount = 0;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
				if (!CustomPC) continue;
				if (CustomPC->SelectableTeamId == UnitBase->TeamId)
				{
					CustomPC->Client_ApplyOwnerAbilityKeyToggle(UnitBase, NormalizedKey, bEnable);
					++SentCount;
				}
			}
		}
	}
}

// DIE LETZTE SPERRE vor dem Setzen (12.11.2026, Nutzerbefund "in Ausnahmefaellen liess sich eine Buildarea auf
// Ressourcen oder andere Gebaeude setzen"). Die Regeln in DropWorkAreaForUnit decken sich gegenseitig nicht ab: ein
// gesnappter Drop toleriert in EvaluatePlacement JEDE Ueberlappung, die Erstpruefung misst gesnappt nur 35 % der
// Reichweite, Erweiterungen laufen gar nicht durch EvaluatePlacement (Ressourcenplaetze ungeprueft), und die
// Korrektursuche schiebt die Flaeche bis 1000 weit und bewertet sie ueber die Ueberlappungsliste der Engine. Hier
// zaehlt nur die Geometrie, fuer alle Wege gleich: steckt die Grundflaeche deutlich in einem lebenden Gebaeude, einer
// anderen Baustelle oder einem Ressourcenplatz, wird nicht gesetzt. Randkontakt (Snap) bleibt erlaubt.
static const AActor* FindPlacementIntruder(UWorld* World, AWorkArea* Area, const ABuildingBase* Host, float Tolerance)
{
	FVector Mitte, Mass;
	if (!World || !Area || !GetActorBoundsForSnap(Area, Mitte, Mass))
	{
		return nullptr;
	}
	auto Steckt = [&](AActor* Other) -> bool
	{
		FVector AndereMitte, AndereMass;
		if (!GetActorBoundsForSnap(Other, AndereMitte, AndereMass))
		{
			return false;
		}
		const float X = (Mass.X + AndereMass.X) - FMath::Abs(Mitte.X - AndereMitte.X);
		const float Y = (Mass.Y + AndereMass.Y) - FMath::Abs(Mitte.Y - AndereMitte.Y);
		// Die Huellkaesten schraeg stehender Gebaeude sind groesser als der Grundriss - wer nur deren Rand streift,
		// steckt nicht darin. Es muss mindestens ein Viertel der kleineren Breite sein.
		const float Kleinere = FMath::Min(FMath::Min(Mass.X, Mass.Y), FMath::Min(AndereMass.X, AndereMass.Y));
		return FMath::Min(X, Y) > FMath::Max(Tolerance, 0.5f * Kleinere);
	};
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Other = *It;
		if (!IsValid(Other) || IsDeadForPlacement(Other) || (Host && (Other == Host || Other == Host->Origin)))
		{
			continue;
		}
		if (Steckt(Other))
		{
			return Other;
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Area || (Other->Type != WorkAreaData::BuildArea && !IsResourcePlace(Other)))
		{
			continue;
		}
		if (Steckt(Other))
		{
			return Other;
		}
	}
	return nullptr;
}

bool AExtendedControllerBase::GetBuildCliffRule(const AWorkArea* DraggedWorkArea, FVector2D& OutBoundsOffset,
	FVector2D& OutReach, TArray<FBox2D>& OutObstacles) const
{
	OutObstacles.Reset();
	AWorkArea* Dragged = const_cast<AWorkArea*>(DraggedWorkArea);
	UWorld* World = GetWorld();
	if (!Dragged || !World || PlayerCliffClearance <= 0.f || BuildCliffCellSize <= 0.f
		|| Dragged->IsExtensionArea || Dragged->bPlaceOnResource)
	{
		return false;
	}

	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragC = Dragged->GetActorLocation();
		DragE = FVector(100.f);
	}
	OutBoundsOffset = FVector2D(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);
	OutReach = FVector2D(DragE.X + PlayerCliffClearance, DragE.Y + PlayerCliffClearance);

	// Buildings and work areas cut their own holes into the navmesh; building next to them stays allowed.
	auto AddObstacle = [&](AActor* Other)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE))
		{
			return;
		}
		const FVector2D Half(OE.X + BuildCliffObstacleMargin, OE.Y + BuildCliffObstacleMargin);
		OutObstacles.Add(FBox2D(FVector2D(OC.X, OC.Y) - Half, FVector2D(OC.X, OC.Y) + Half));
	};
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			AddObstacle(*It);
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		if (IsValid(*It) && *It != Dragged)
		{
			AddObstacle(*It);
		}
	}
	return true;
}

bool AExtendedControllerBase::IsTooCloseToBuildCliff(const AWorkArea* DraggedWorkArea) const
{
	FVector2D Offset, Reach;
	TArray<FBox2D> Obstacles;
	if (!GetBuildCliffRule(DraggedWorkArea, Offset, Reach, Obstacles))
	{
		return false;
	}
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!NavSys)
	{
		return false;
	}

	// Same lattice and the same probe as the placement grid (UBuildPlacementPreviewComponent::ProbeNavigation):
	// every lattice point whose centre lies in footprint + clearance must be on the navmesh.
	const float S = BuildCliffCellSize;
	const FVector Loc = DraggedWorkArea->GetActorLocation();
	const FVector2D C(Loc.X + Offset.X, Loc.Y + Offset.Y);
	const int32 X0 = FMath::CeilToInt((C.X - Reach.X) / S - 0.5f);
	const int32 X1 = FMath::FloorToInt((C.X + Reach.X) / S - 0.5f);
	const int32 Y0 = FMath::CeilToInt((C.Y - Reach.Y) / S - 0.5f);
	const int32 Y1 = FMath::FloorToInt((C.Y + Reach.Y) / S - 0.5f);
	const FVector Extent(S * 0.5f, S * 0.5f, 1000.f);

	for (int32 Y = Y0; Y <= Y1; ++Y)
	{
		for (int32 X = X0; X <= X1; ++X)
		{
			const FVector2D P((X + 0.5f) * S, (Y + 0.5f) * S);
			bool bObstacle = false;
			for (const FBox2D& Box : Obstacles)
			{
				if (Box.IsInside(P))
				{
					bObstacle = true;
					break;
				}
			}
			if (bObstacle)
			{
				continue;
			}
			FNavLocation NavLoc;
			if (!NavSys->ProjectPointToNavigation(FVector(P.X, P.Y, Loc.Z), NavLoc, Extent))
			{
				return true;
			}
		}
	}
	return false;
}

bool AExtendedControllerBase::ComputeBuildPlacementMask(const AWorkArea* InDragged, const AUnitBase* Initiator,
	const FVector2D& GridOrigin, int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutResourceOnly,
	bool& bOutNavIncluded) const
{
	// Read-only mirror of the rules in DropWorkAreaForUnit for a HUMAN drop (the player cliff margin is applied by
	// UBuildPlacementPreviewComponent::UploadMask from its nav cache; the slope/cliff tests there are
	// agent-only). Obstacles are stamped into the mask instead of testing every cell against every actor:
	// cost = obstacles x cells they cover. Keep this in step with DropWorkAreaForUnit / EvaluatePlacement.
	bOutResourceOnly = false;
	bOutNavIncluded = false;
	AWorkArea* Dragged = const_cast<AWorkArea*>(InDragged);
	UWorld* World = GetWorld();
	if (!Dragged || !World || Cells <= 0 || CellSize <= 0.f)
	{
		return false;
	}

	const int32 Num = Cells * Cells;
	OutMask.SetNumUninitialized(Num);

	// Fog: only what the local player sees or has seen (IsVisibleEnemy keeps buildings once seen).
	const int32 LocalTeam = SelectableTeamId;
	auto IsKnownBuilding = [LocalTeam](const ABuildingBase* B)
	{
		return !B->EnableFog || B->IsMyTeam || B->IsVisibleEnemy || B->TeamId == LocalTeam;
	};
	auto IsKnownArea = [LocalTeam](const AWorkArea* A)
	{
		if (A->TeamId == LocalTeam || A->IsNoBuildZone || A->IsResourcePlace())
		{
			return true;
		}
		return A->Mesh && !A->Mesh->bHiddenInGame;
	};

	if (Dragged->IsExtensionArea)
	{
		return ComputeExtensionPlacementMask(Dragged, Initiator, GridOrigin, Cells, CellSize, OutMask, bOutNavIncluded);
	}

	// Cell (X, Y) has its centre at GridOrigin + (X + 0.5, Y + 0.5) * CellSize.
	auto CellRange = [&](float Min, float Max, float Orig, int32& OutA, int32& OutB)
	{
		OutA = FMath::Max(0, FMath::CeilToInt((Min - Orig) / CellSize - 0.5f));
		OutB = FMath::Min(Cells - 1, FMath::FloorToInt((Max - Orig) / CellSize - 0.5f));
	};
	auto StampBox = [&](const FVector2D& Centre, const FVector2D& Half, uint8 Value)
	{
		if (Half.X <= 0.f || Half.Y <= 0.f) return;
		int32 X0, X1, Y0, Y1;
		CellRange(Centre.X - Half.X, Centre.X + Half.X, GridOrigin.X, X0, X1);
		CellRange(Centre.Y - Half.Y, Centre.Y + Half.Y, GridOrigin.Y, Y0, Y1);
		if (X1 < X0) return;
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			FMemory::Memset(OutMask.GetData() + Y * Cells + X0, Value, X1 - X0 + 1);
		}
	};
	auto StampCircle = [&](const FVector2D& Centre, float Radius, uint8 Value)
	{
		if (Radius <= 0.f) return;
		int32 X0, X1, Y0, Y1;
		CellRange(Centre.X - Radius, Centre.X + Radius, GridOrigin.X, X0, X1);
		CellRange(Centre.Y - Radius, Centre.Y + Radius, GridOrigin.Y, Y0, Y1);
		const float RadiusSq = Radius * Radius;
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			const float DY = GridOrigin.Y + (Y + 0.5f) * CellSize - Centre.Y;
			for (int32 X = X0; X <= X1; ++X)
			{
				const float DX = GridOrigin.X + (X + 0.5f) * CellSize - Centre.X;
				if (DX * DX + DY * DY < RadiusSq)
				{
					OutMask[Y * Cells + X] = Value;
				}
			}
		}
	};

	// Resource-bound areas: only free places of the required type are green, nothing else applies
	// (DropWorkAreaForUnit puts the area on the place and skips the spacing rules).
	if (Dragged->bPlaceOnResource)
	{
		bOutResourceOnly = true;
		FMemory::Memset(OutMask.GetData(), 0, Num);
		FVector PlaceC, PlaceE;
		const float PlaceRadius = GetActorBoundsForSnap(Dragged, PlaceC, PlaceE)
			? FMath::Max(150.f, FMath::Max(PlaceE.X, PlaceE.Y)) : 150.f;
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			AWorkArea* Place = *It;
			if (!IsValid(Place) || !Place->IsResourcePlace() || ConvertToResourceType(Place->Type) != Dragged->RequiredResourceType
				|| Place->AvailableResourceAmount <= 0.f)
			{
				continue;
			}
			const bool bOccupiedByOther = Place->IsOccupiedByBuilding()
				&& !(Place->OccupyingBuildArea == Dragged && !IsValid(Place->OccupyingBuilding));
			if (!bOccupiedByOther)
			{
				StampCircle(FVector2D(Place->GetActorLocation()), PlaceRadius, 1);
			}
		}
		return true;
	}

	FMemory::Memset(OutMask.GetData(), 1, Num);

	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragC = Dragged->GetActorLocation();
		DragE = FVector(100.f);
	}
	const float DragR = FMath::Max(DragE.X, DragE.Y);
	// The rules measure from the bounds centre, a cell stands for the actor location.
	const FVector2D BoundsOffset(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);
	const FVector2D Window0 = GridOrigin;
	const FVector2D Window1 = GridOrigin + FVector2D(Cells * CellSize);
	auto NearWindow = [&](const FVector& C, float Reach)
	{
		return C.X + Reach >= Window0.X && C.X - Reach <= Window1.X && C.Y + Reach >= Window0.Y && C.Y - Reach <= Window1.Y;
	};

	// Would GetOverlappingActors report Other against the dragged area at all (EvaluatePlacement)?
	const UPrimitiveComponent* DragPrim = Dragged->Mesh;
	auto CanOverlap = [DragPrim](AActor* Other)
	{
		if (!DragPrim)
		{
			return true;
		}
		for (UActorComponent* Comp : Other->GetComponents())
		{
			const UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp);
			if (!Prim || !Prim->GetGenerateOverlapEvents() || !Prim->IsQueryCollisionEnabled())
			{
				continue;
			}
			if (Prim->GetCollisionResponseToChannel(DragPrim->GetCollisionObjectType()) == ECR_Ignore
				|| DragPrim->GetCollisionResponseToChannel(Prim->GetCollisionObjectType()) == ECR_Ignore)
			{
				continue;
			}
			return true;
		}
		return false;
	};

	// Footprints may not interpenetrate by more than PlacementOverlapTolerance on both axes
	// (RestBlocker in DropWorkAreaForUnit, overlap test in EvaluatePlacement).
	auto StampFootprint = [&](AActor* Other, float Tolerance)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE)) return;
		const FVector2D Half(DragE.X + OE.X - Tolerance, DragE.Y + OE.Y - Tolerance);
		if (!NearWindow(OC, FMath::Max(Half.X, Half.Y))) return;
		StampBox(FVector2D(OC.X, OC.Y) - BoundsOffset, Half, 0);
	};
	// Centre distance rules (resource spacing, converter/stock spacing).
	auto StampSpacing = [&](AActor* Other, bool bResource, bool bStock)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE)) return;
		const float OtherR = FMath::Max(OE.X, OE.Y);
		float Required = 0.f;
		if (bResource) Required = FMath::Max(Required, ResourceSpacing(Dragged, Other, DragR, OtherR));
		if (bStock) Required = FMath::Max(Required, ConverterStockSpacing(Dragged, Other, DragR, OtherR));
		Required -= PlacementSpacingTolerance;
		if (Required <= 0.f || !NearWindow(OC, Required)) return;
		StampCircle(FVector2D(OC.X, OC.Y) - BoundsOffset, Required, 0);
	};

	const bool bResourceRule = Dragged->DenyPlacementCloseToResources;
	const bool bStockRule = (Dragged->ConverterStockGap > 0.f || Dragged->StockCollectorGap > 0.f)
		&& PlacementBaseType(Dragged) != EBaseType::None;

	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Building = *It;
		if (!IsValid(Building) || !IsKnownBuilding(Building))
		{
			continue;
		}
		if (!IsDeadForPlacement(Building))
		{
			StampFootprint(Building, PlacementOverlapTolerance);
		}
		if (bStockRule)
		{
			StampSpacing(Building, false, true);
		}
	}

	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Dragged || !IsKnownArea(Other))
		{
			continue;
		}
		if (Other->IsNoBuildZone)
		{
			// No-Build zones are strict: touching the edge already counts.
			FVector OC, OE;
			if (GetActorBoundsForSnap(Other, OC, OE))
			{
				StampBox(FVector2D(OC.X, OC.Y) - BoundsOffset, FVector2D(DragE.X + OE.X, DragE.Y + OE.Y), 0);
			}
			continue;
		}
		if (Other->Type == WorkAreaData::BuildArea || CanOverlap(Other))
		{
			StampFootprint(Other, PlacementOverlapTolerance);
		}
		const bool bIsResource = IsResourcePlace(Other);
		if ((bResourceRule && bIsResource) || bStockRule)
		{
			StampSpacing(Other, bResourceRule && bIsResource, bStockRule);
		}
	}

	if (Dragged->NeedsBeacon)
	{
		if (const URTSBeaconSubsystem* Beacons = World->GetSubsystem<URTSBeaconSubsystem>())
		{
			for (int32 Y = 0; Y < Cells; ++Y)
			{
				for (int32 X = 0; X < Cells; ++X)
				{
					uint8& Cell = OutMask[Y * Cells + X];
					if (Cell && !Beacons->IsLocationInBeaconRange(FVector(GridOrigin.X + (X + 0.5f) * CellSize,
						GridOrigin.Y + (Y + 0.5f) * CellSize, 0.f)))
					{
						Cell = 0;
					}
				}
			}
		}
		else
		{
			FMemory::Memset(OutMask.GetData(), 0, Num);
		}
	}

	return true;
}

bool AExtendedControllerBase::ComputeExtensionPlacementMask(AWorkArea* Dragged, const AUnitBase* Initiator,
	const FVector2D& GridOrigin, int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutNavIncluded) const
{
	// The host the extension snaps to - the same resolution as MoveWorkArea_Local.
	ABuildingBase* Host = Cast<ABuildingBase>(const_cast<AUnitBase*>(Initiator));
	if (!Host)
	{
		if (const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Initiator))
		{
			Host = Worker->Base;
		}
	}
	UWorld* World = GetWorld();
	if (!IsValid(Host) || !World)
	{
		return false;
	}
	bOutNavIncluded = true;

	const int32 LocalTeam = SelectableTeamId;
	auto IsKnownBuilding = [LocalTeam](const ABuildingBase* B)
	{
		return !B->EnableFog || B->IsMyTeam || B->IsVisibleEnemy || B->TeamId == LocalTeam;
	};

	// Everything per host and per pass is fetched once; per spot only arithmetic, one trace and one nav query.
	const FVector HostLoc = Host->GetMassActorLocation();
	FVector HostC, HostE;
	if (!GetActorBoundsForSnap(Host, HostC, HostE))
	{
		HostE = FVector(100.f);
	}
	float AbsX = Host->ExtensionOffset.X + HostE.X;
	float AbsY = Host->ExtensionOffset.Y + HostE.Y;
	float HostSideDist[4];
	const bool bHostSides = Host->bExtensionAutoDistance && Host->GetExtensionSideDistances(Dragged->GetClass(), HostSideDist);
	if (bHostSides)
	{
		AbsX = FMath::Max(HostSideDist[0], HostSideDist[1]);
		AbsY = FMath::Max(HostSideDist[2], HostSideDist[3]);
	}
	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragE = FVector(100.f);
	}
	// Farthest any snapped spot can be from the host, plus the footprint - obstacles beyond do not matter.
	const float Reach = FVector2D(AbsX, AbsY).Size() + FMath::Max(DragE.X, DragE.Y) + 600.f;
	auto NearHost = [&](const FVector& C, float R)
	{
		return FVector2D::DistSquared(FVector2D(C.X, C.Y), FVector2D(HostLoc.X, HostLoc.Y)) <= FMath::Square(Reach + R);
	};

	// Ground under the host, measured like DropWorkAreaForUnit (corpses are not ground).
	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(BuildPreviewExtensionGround), false);
	TraceParams.AddIgnoredActor(Host);
	TraceParams.AddIgnoredActor(Dragged);
	for (TActorIterator<ABuildingBase> ItDead(World); ItDead; ++ItDead)
	{
		if (IsDeadForPlacement(*ItDead)) TraceParams.AddIgnoredActor(*ItDead);
	}
	auto GroundZAt = [&](const FVector& At, float Fallback)
	{
		FHitResult Hit;
		if (World->LineTraceSingleByChannel(Hit, At + FVector(0.f, 0.f, 1000.f), At - FVector(0.f, 0.f, 2000.f),
			ECC_WorldStatic, TraceParams))
		{
			return (float)Hit.Location.Z;
		}
		return Fallback;
	};
	const float HostGroundZ = GroundZAt(HostLoc, HostLoc.Z);
	const float ZThreshold = GetEffectiveExtensionGroundZThreshold(Host);
	const float CurrentYaw = Dragged->GetActorRotation().Yaw;
	const FVector2D BoundsOffset(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);

	UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);
	const bool bHaveNav = NavSys && NavSys->GetDefaultNavDataInstance(FNavigationSystem::DontCreate);
	const FVector NavExtent(CellSize * 0.5f, CellSize * 0.5f, 1000.f);

	// Footprints for the FindPlacementIntruder test (host and its origin excluded, fog respected).
	struct FFootprint { FVector2D C; FVector2D E; };
	TArray<FFootprint> Footprints;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Other = *It;
		if (!IsValid(Other) || IsDeadForPlacement(Other) || Other == Host || Other == Host->Origin || !IsKnownBuilding(Other))
		{
			continue;
		}
		FVector OC, OE;
		if (GetActorBoundsForSnap(Other, OC, OE) && NearHost(OC, FMath::Max(OE.X, OE.Y)))
		{
			Footprints.Add({ FVector2D(OC.X, OC.Y), FVector2D(OE.X, OE.Y) });
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Dragged || (Other->Type != WorkAreaData::BuildArea && !IsResourcePlace(Other)))
		{
			continue;
		}
		if (Other->TeamId != LocalTeam && !IsResourcePlace(Other) && !(Other->Mesh && !Other->Mesh->bHiddenInGame))
		{
			continue;
		}
		FVector OC, OE;
		if (GetActorBoundsForSnap(Other, OC, OE) && NearHost(OC, FMath::Max(OE.X, OE.Y)))
		{
			Footprints.Add({ FVector2D(OC.X, OC.Y), FVector2D(OE.X, OE.Y) });
		}
	}
	auto Intrudes = [&](const FVector2D& Centre, const FVector2D& Half) -> bool
	{
		for (const FFootprint& F : Footprints)
		{
			const float X = (Half.X + F.E.X) - FMath::Abs(Centre.X - F.C.X);
			const float Y = (Half.Y + F.E.Y) - FMath::Abs(Centre.Y - F.C.Y);
			const float Kleinere = FMath::Min(FMath::Min(Half.X, Half.Y), FMath::Min(F.E.X, F.E.Y));
			if (FMath::Min(X, Y) > FMath::Max(PlacementOverlapTolerance, 0.5f * Kleinere))
			{
				return true;
			}
		}
		return false;
	};

	// Wall towers: the wall from the host to the spot may not run through a building (FindBlockerAlongWallSpan).
	TArray<WallSpan::FObstacle> WallObstacles;
	const float WallGrenze = FMath::Max(0.f, WallPathHalfWidth + WallSpanClearance);
	if (Host->ExtensionMovementAllowed)
	{
		TArray<AActor*> SpanIgnore;
		SpanIgnore.Add(Dragged);
		SpanIgnore.Add(Host);
		WallSpan::Collect(World, SpanIgnore, Host->GetClass(), WallObstacles);
		WallObstacles.RemoveAllSwap([&](const WallSpan::FObstacle& O)
		{
			return !O.Shapes.bValid || !NearHost(O.Shapes.BroadStart, O.Shapes.BroadRadius);
		});
	}

	// A cell stands for the cursor. Every cursor cell maps to a snapped spot; the snap methods only reach a
	// few rays around the host, so the spots repeat - evaluate each spot cell once per pass.
	TMap<FIntPoint, uint8> SpotVerdict;
	const FVector2D WallStart(HostLoc.X, HostLoc.Y);
	for (int32 Y = 0; Y < Cells; ++Y)
	{
		for (int32 X = 0; X < Cells; ++X)
		{
			const FVector Cursor(GridOrigin.X + (X + 0.5f) * CellSize, GridOrigin.Y + (Y + 0.5f) * CellSize, HostGroundZ);
			FVector Spot;
			FRotator SpotRot;
			ComputeSnappedExtension(Host, HostLoc, AbsX, AbsY, Cursor, Spot, SpotRot, bHostSides ? HostSideDist : nullptr);
			const FIntPoint SpotCell(FMath::FloorToInt(Spot.X / CellSize), FMath::FloorToInt(Spot.Y / CellSize));
			if (const uint8* Known = SpotVerdict.Find(SpotCell))
			{
				OutMask[Y * Cells + X] = *Known;
				continue;
			}

			bool bFree = true;
			FVector Ground(Spot.X, Spot.Y, HostGroundZ);
			if (bHaveNav)
			{
				FNavLocation NavLoc;
				bFree = NavSys->ProjectPointToNavigation(Ground, NavLoc, NavExtent);
				if (bFree)
				{
					Ground.Z = NavLoc.Location.Z;
				}
			}
			if (bFree)
			{
				Ground.Z = GroundZAt(Ground, Ground.Z);
				bFree = FMath::Abs(HostGroundZ - Ground.Z) <= ZThreshold;
			}
			if (bFree)
			{
				const float YawDelta = FMath::Abs(FRotator::NormalizeAxis(SpotRot.Yaw - CurrentYaw));
				const bool bSwap = YawDelta > 45.f && YawDelta < 135.f;
				const FVector2D Half = bSwap ? FVector2D(DragE.Y, DragE.X) : FVector2D(DragE.X, DragE.Y);
				const FVector2D Off = bSwap ? FVector2D(BoundsOffset.Y, BoundsOffset.X) : BoundsOffset;
				bFree = !Intrudes(FVector2D(Spot.X, Spot.Y) + Off, Half);
			}
			if (bFree)
			{
				const FVector2D WallEnd(Ground.X, Ground.Y);
				for (const WallSpan::FObstacle& O : WallObstacles)
				{
					if (WallSpan::Hits(O.Shapes, WallStart, WallEnd, WallGrenze))
					{
						bFree = false;
						break;
					}
				}
			}
			const uint8 Verdict = bFree ? 1 : 0;
			SpotVerdict.Add(SpotCell, Verdict);
			OutMask[Y * Cells + X] = Verdict;
		}
	}
	return true;
}

bool AExtendedControllerBase::DropWorkAreaForUnit(AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound)
{
	if (!UnitBase)
	{
		UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because UnitBase is NULL."));
		return false;
	}

	AWorkArea* DraggedWorkArea = UnitBase->CurrentDraggedWorkArea;

	if (!DraggedWorkArea)
	{
		UE_LOG(LogTemp, Verbose, TEXT("DropWorkAreaForUnit: Aborted because Unit has no CurrentDraggedWorkArea."));
		return false;
	}

	// Spaetestens beim Ablegen zurueck auf das Originalmaterial. Die Hervorhebung ist ein
	// Ablehnungssignal WAEHREND des Ziehens; sie laeuft ueber einen Zeitgeber (HighlightDuration)
	// und wuerde ohne das hier nach dem Drop noch stehenbleiben - bei laengerer Anzeigedauer
	// faellt genau das auf.
	DraggedWorkArea->RevertMaterial();

	if (DraggedWorkArea->PlannedBuilding == true)
	{
		UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because WorkArea is already a PlannedBuilding."));
		return false;
	}

	if (DraggedWorkArea && DraggedWorkArea->PlannedBuilding == false)
	{
		// Project placement rules (AWorkArea::IsPlacementAllowed, default true = no effect). A "no"
		// is rejected exactly like the built-in rules further down.
		FText PlacementDeniedReason;
		if (!DraggedWorkArea->IsPlacementAllowed(PlacementDeniedReason))
		{
			UE_LOG(LogTemp, Log, TEXT("DropWorkAreaForUnit: rejected by IsPlacementAllowed of %s: %s"),
			       *DraggedWorkArea->GetName(), *PlacementDeniedReason.ToString());
			if (InDropWorkAreaFailedSound)
			{
				Client_PlaySound2D(InDropWorkAreaFailedSound);
			}
			DraggedWorkArea->Destroy();
			UnitBase->BuildArea = nullptr;
			UnitBase->CurrentDraggedWorkArea = nullptr;
			CancelCurrentAbility(UnitBase);
			SendWorkerToBase(UnitBase);
			return true;
		}

		const bool bIsExtensionArea = DraggedWorkArea->IsExtensionArea;

		// Defense areas belong at the FRONT of the base. The AI drops buildings under its camera, and the
		// camera sits back with the workers - measured, ThresherRoot/VenomCyst ended up ~2300 units
		// BEHIND the base centre while the rest of the base reached ~930 forward. Push them toward the
		// nearest ENEMY BASE (not AverageEnemyPosition: that unit centroid points into the middle when
		// enemies stand on two sides). Runs BEFORE the overlap guard so the pushed spot is the one checked.
		// Logged BEFORE the branch: the first attempt logged only inside the success path, so when the
		// push never happened there was no way to tell WHICH condition rejected it.
		// Feuert bei JEDEM Ablegen. Steht normalerweise auf Verbose, damit kein Spiel vollgespammt
		// wird - fuer die laufende Messung "KI baut in der Spielmitte" (29.09.2026) voruebergehend
		// auf Warning, weil der Schub eine der drei Verdaechtigen ist. Danach zurueck auf Verbose.
		UE_LOG(LogTemp, Verbose, TEXT("[Defense] drop %s: isDefense=%d push=%.0f unit=%d bIsAi=%d vorher=(%.0f,%.0f)"),
		       *DraggedWorkArea->GetName(), DraggedWorkArea->bIsDefenseArea ? 1 : 0,
		       DefenseAreaForwardPush, UnitBase ? 1 : 0, bIsAi ? 1 : 0,
		       DraggedWorkArea->GetActorLocation().X, DraggedWorkArea->GetActorLocation().Y);

		// NUR fuer die KI. Der Schub raeumt den Fehler der KI-Kamera aus - ein MENSCH waehlt den
		// Platz dagegen bewusst aus, und 5000 Einheiten Versatz Richtung Gegnerbasis machen aus
		// seinem Klick einen anderen Ort. Danach laufen alle Pruefungen gegen DIESEN Ort: die
		// Vorschau am Mauszeiger meldet gruen, der Drop scheitert am verschobenen Platz und spielt
		// den Ablehnungston. Betroffen waren genau die zwei Xeno-Flaechen mit bIsDefenseArea
		// (ThresherRoot, VenomCyst); alle neun anderen haben das Flag nicht und liessen sich setzen.
		if (bIsAi && DraggedWorkArea->bIsDefenseArea && DefenseAreaForwardPush > 0.f && UnitBase)
		{
			const FVector From = DraggedWorkArea->GetActorLocation();
			const ABuildingBase* NearestEnemy = nullptr;
			double BestSq = TNumericLimits<double>::Max();
			for (TActorIterator<ABuildingBase> ItE(GetWorld()); ItE; ++ItE)
			{
				ABuildingBase* Enemy = *ItE;
				if (!IsValid(Enemy) || Enemy->TeamId == UnitBase->TeamId) continue;
				const double DistSq = FVector::DistSquared2D(From, Enemy->GetActorLocation());
				if (DistSq < BestSq) { BestSq = DistSq; NearestEnemy = Enemy; }
			}

			if (NearestEnemy)
			{
				const FVector Dir = (NearestEnemy->GetActorLocation() - From).GetSafeNormal2D();
				if (!Dir.IsNearlyZero())
				{
					if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
					{
						FNavLocation Projected;
						if (NavSys->ProjectPointToNavigation(From + Dir * DefenseAreaForwardPush,
						                                     Projected, FVector(600.f, 600.f, 600.f)))
						{
							DraggedWorkArea->SetActorLocation(Projected.Location);
							UE_LOG(LogTemp, Log, TEXT("[Defense] %s pushed %.0f toward %s."),
							       *DraggedWorkArea->GetName(), DefenseAreaForwardPush, *NearestEnemy->GetName());
						}
					}
				}
			}
		}

		// WANDVERBINDUNG ZUERST (01.10.2026). Eine eingerastete Flaeche liegt per Bauart genau auf dem
		// Zielturm - die Ueberlappungssperre direkt darunter hielt den Zielturm deshalb fuer ein
		// Hindernis, schob die Flaeche weg oder verwarf sie, und TryConnectEnergyWall fand danach
		// keinen Turm mehr. Ergebnis: der Snap "funktionierte nie".
		if (bIsExtensionArea && TryConnectEnergyWall(UnitBase, DraggedWorkArea, bWorkAreaIsSnapped))
		{
			return true;
		}

		// An area that must stand ON a resource place (CollectOnlyWithoutWorker). The client snapped the
		// ghost already; the server decides again from where the ghost was dropped - for the AI, which
		// drops wherever its camera is, this is the snap. Then none of the spacing rules below apply:
		// they all treat the resource underneath as an obstacle.
		const bool bResourceArea = !bIsExtensionArea && DraggedWorkArea->bPlaceOnResource;
		if (bResourceArea)
		{
			// A player's ghost sits exactly on the place it snapped to (on screen only); not snapped = not on a
			// place = cancel. The AI drops anywhere and gets the nearest place.
			FVector PlaceSearchOrigin = DraggedWorkArea->GetActorLocation();
			float PlaceSearchRange = bIsAi ? 0.f : 150.f;
			if (bIsAi)
			{
				// The camera hover spot says nothing about where an extractor makes sense: with "nearest to the
				// drop" the AI would grab a deposit in the middle of the map (or one beside the enemy base), far
				// from any storing base its logistics units could haul to. Search around the own storing base
				// nearest to the worker instead, and only within AIExtractorMaxDistFromBase of it.
				const FVector WorkerLoc = UnitBase->GetMassActorLocation();
				double BestBaseSq = TNumericLimits<double>::Max();
				for (TActorIterator<ABuildingBase> ItStore(GetWorld()); ItStore; ++ItStore)
				{
					const ABuildingBase* Store = *ItStore;
					if (!IsValid(Store) || Store->TeamId != UnitBase->TeamId) continue;
					if (Store->BaseType != EBaseType::CollectAndStore && Store->BaseType != EBaseType::StoreOnly) continue;
					if (Store->GetUnitState() == UnitData::Dead) continue;
					const double DistSq = FVector::DistSquared2D(Store->GetActorLocation(), WorkerLoc);
					if (DistSq < BestBaseSq)
					{
						BestBaseSq = DistSq;
						PlaceSearchOrigin = Store->GetActorLocation();
						PlaceSearchRange = AIExtractorMaxDistFromBase;
					}
				}
			}
			AWorkArea* Place = AWorkArea::FindFreeResourcePlace(GetWorld(), PlaceSearchOrigin,
				DraggedWorkArea->RequiredResourceType, PlaceSearchRange, DraggedWorkArea);
			if (!Place)
			{
				UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because no free resource place of the required type is there."));
				if (InDropWorkAreaFailedSound)
				{
					Client_PlaySound2D(InDropWorkAreaFailedSound);
				}
				DraggedWorkArea->Destroy();
				UnitBase->BuildArea = nullptr;
				UnitBase->CurrentDraggedWorkArea = nullptr;
				CancelCurrentAbility(UnitBase);
				SendWorkerToBase(UnitBase);
				return true;
			}
			DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Place->GetActorLocation()));
			DraggedWorkArea->SetTargetResourcePlace(Place);
		}
		// A work area must NEVER come down on top of an existing building or another work area - not on
		// one's own team's, and least of all on an enemy's. Extension areas used to skip the whole rule
		// set below, which is how Singularian extensions ended up sitting on Xeno BroodHives; base areas
		// had no such check at all, which is how a Xeno BroodHive area landed on a Singularian DataCenter.
		// The single legitimate exception is an extension overlapping the building it attaches to.
		if (!bResourceArea)
		{
			ABuildingBase* ParentBuilding = nullptr;
			if (bIsExtensionArea)
			{
				ParentBuilding = Cast<ABuildingBase>(UnitBase);
				if (!ParentBuilding)
				{
					if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase)) ParentBuilding = Worker->Base;
				}
			}

			const FVector DropLoc = DraggedWorkArea->GetActorLocation();
			// Buildings get the generous reach (they occupy real footprint); work areas only need to be
			// kept from literally overlapping, otherwise dense resource fields would block all building.
			// 120 was far too small: a building's footprint is much larger than that, so an area dropped
			// ~200 units away passed the check and still sat visually on top of the building - reported
			// for enemy buildings and especially for extension sites. Use the building's own bounds when
			// available and never go below MinBuildingClearance.
			float BuildingReach = FMath::Max(MinBuildingClearance,
			                                 DraggedWorkArea->ResourcePlacementDistance * 0.5f);

			// Ein SNAP legt die Flaeche absichtlich an ein Gebaeude an - genau das ist seine Aufgabe.
			// Die Reichweitenpruefung unten misst gegen die vollen Gebaeudemasse, also schlaegt sie nach
			// einem Snap zwangslaeufig an und die Flaeche wurde beim Droppen zerstoert. Ist gesnappt
			// worden, darf nur noch ein WIRKLICH extremer Overlap ablehnen: die Flaeche mitten im
			// Grundriss statt an seiner Kante. Ohne Snap bleibt die Pruefung unveraendert streng - die
			// KI ruft hier immer mit bWorkAreaIsSnapped == false herein.
			const float SnapUeberlappFaktor = 0.35f;
			const float ReichweitenFaktor = bWorkAreaIsSnapped ? SnapUeberlappFaktor : 1.f;
			const AActor* Blocker = nullptr;

			for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
			{
				ABuildingBase* Other = *ItB;
				if (!IsValid(Other) || Other == ParentBuilding || IsDeadForPlacement(Other)) continue;

				// The building's real footprint beats any fixed radius: a BroodHive and a Tesla are not
				// the same size, and a single constant is wrong for one of them.
				FVector Origin, Extent;
				Other->GetActorBounds(true, Origin, Extent);

				// Geschwister-Extensions desselben Wirts bekommen ein engeres Mass. Sie sitzen
				// absichtlich dicht am Gebaeude, und MinBuildingClearance ist mit 400 groesser als der
				// Abstand, den zwei Extensions desselben Gebaeudes ueberhaupt haben koennen - eine
				// zweite liess sich deshalb nicht mehr setzen, obwohl sie auf der gegenueberliegenden
				// Seite voellig frei stand. Ganz durchwinken darf man sie aber auch nicht, sonst landen
				// beide auf demselben Fleck: es zaehlt die tatsaechliche Ausdehnung des Geschwisters.
				const bool bGeschwister = ParentBuilding
					&& (Other->Origin == ParentBuilding || ParentBuilding->Origin == Other);

				const float Reach = bGeschwister
					? FMath::Max(Extent.X, Extent.Y)
					: FMath::Max(BuildingReach, FMath::Max(Extent.X, Extent.Y));

				if (FVector::Dist2D(DropLoc, Other->GetActorLocation()) < Reach * ReichweitenFaktor) { Blocker = Other; break; }
			}

			if (!Blocker)
			{
				for (TActorIterator<AWorkArea> ItW(GetWorld()); ItW; ++ItW)
				{
					AWorkArea* Other = *ItW;
					if (!IsValid(Other) || Other == DraggedWorkArea) continue;
					// ONLY other BUILD areas block. Resource places are not obstacles - blocking against
					// them stopped the AI from building near resources at all (measured: Xeno pods fell
					// to 0-1 and the ratio dropped from 137% to 53%, with
					// "LarvalPod would sit on BP_WorkArea_ResourcePlace_Primary" in the log).
					if (Other->Type != WorkAreaData::BuildArea) continue;
					// Gleiche Regel fuer das Anlegen an eine andere BuildArea: nach einem Snap zaehlt nur
					// der extreme Overlap, sonst waere das Snappen an Flaechen genauso unbrauchbar.
					// GEOMETRIE statt Mittelpunktabstand.
					//
					// Frueher stand hier ein reiner Abstandstest gegen WorkAreaBlockRadius, beim Snap
					// zusaetzlich auf 35 % geschrumpft. Waehrend des Ziehens prueft
					// GatherBlockersByBounds dagegen die echten Ausdehnungen - zwei Verfahren, die
					// auseinanderlaufen. Eine WorkArea, die den Bauplatz beruehrt, ihren Mittelpunkt
					// aber weiter weg hat, fiel durch das Ablage-Raster und liess sich ueberbauen.
					// Jetzt entscheidet an beiden Stellen dasselbe.
					FVector AndereMitte, AndereAusdehnung;
					if (!GetActorBoundsForSnap(Other, AndereMitte, AndereAusdehnung))
					{
						if (FVector::Dist2D(DropLoc, Other->GetActorLocation()) < WorkAreaBlockRadius * ReichweitenFaktor) { Blocker = Other; break; }
						continue;
					}

					FVector EigeneMitte, EigeneAusdehnung;
					const FVector AblageOrt = DraggedWorkArea->GetActorLocation();
				GetDraggedTestBox(DraggedWorkArea, AblageOrt, EigeneMitte, EigeneAusdehnung);
					EigeneAusdehnung *= ReichweitenFaktor;

					// BERUEHRUNG IST ERLAUBT, nur echte Ueberlappung sperrt.
					//
					// Die erste Fassung liess schon eine Beruehrung der Meshkaesten sperren und war
					// damit STRENGER als der alte Abstandstest, nicht nur anders - gemeldet als
					// "kann bei kleinsten Hoehenunterschieden nicht mehr droppen". Bauplaetze
					// duerfen dicht nebeneinander stehen; dafuer gibt es PlacementOverlapTolerance,
					// und genau um diesen Betrag werden beide Kaesten vorher geschrumpft.
					const FVector Nachlass(PlacementOverlapTolerance, PlacementOverlapTolerance, 0.f);
					const FVector EigeneEng = EigeneAusdehnung - Nachlass;
					const FVector AndereEng = AndereAusdehnung - Nachlass;
					if (EigeneEng.X <= 0.f || EigeneEng.Y <= 0.f || AndereEng.X <= 0.f || AndereEng.Y <= 0.f)
					{
						continue; // zu klein fuer eine sinnvolle Ueberlappungspruefung
					}

					if (FBox::BuildAABB(EigeneMitte, EigeneEng).Intersect(FBox::BuildAABB(AndereMitte, AndereEng)))
					{
						Blocker = Other;
						break;
					}
				}
			}

			if (Blocker)
			{
				// Hier wurde die Flaeche frueher SOFORT zerstoert - und das war aus Spielersicht das
				// falsche Ergebnis. Waehrend des Ziehens laesst das System eine unmoegliche Position
				// ohnehin kaum zu (Snap und PerformWorkAreaDistanceResolution korrigieren laufend mit),
				// also ist eine Ablehnung genau im Moment des Loslassens fast immer ein Fehlalarm - der
				// Spieler verliert dann seinen Bauauftrag, obwohl die Flaeche sichtbar frei stand.
				// Besonders beim Anlegen an ein bestehendes Gebaeude: ohne eingerastetes Snap gilt die
				// volle Sperrweite von MinBuildingClearance (400), und die ist groesser als jeder
				// vernuenftige Abstand zweier benachbarter Bauplaetze.
				//
				// Deshalb: erst freischieben - genau die Aufloesung, die weiter unten ohnehin laeuft,
				// nur eben rechtzeitig -, dann neu bewerten. Die zweite Bewertung misst die
				// tatsaechliche Durchdringung der Grundflaechen statt der Pauschale, denn nach dem
				// Schieben liegt die Flaeche per Konstruktion um SnapGap neben ihrem Nachbarn und
				// wuerde an der Pauschale trotzdem scheitern.
				const FVector VorherLoc = DraggedWorkArea->GetActorLocation();
				PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
				const FVector NachherLoc = DraggedWorkArea->GetActorLocation();

				const AActor* RestBlocker = nullptr;
				FVector EigenMitte, EigenMass;
				if (GetActorBoundsForSnap(DraggedWorkArea, EigenMitte, EigenMass))
				{
					// Nur echtes Ineinanderstecken zaehlt: beide Achsen muessen sich um mehr als die
					// Toleranz durchdringen. Ein Randkontakt ist kein Grund, einen Auftrag zu loeschen.
					auto StecktIneinander = [&](AActor* Fremd) -> bool
					{
						FVector FremdMitte, FremdMass;
						if (!GetActorBoundsForSnap(Fremd, FremdMitte, FremdMass)) return false;
						const float DurchdringungX = (EigenMass.X + FremdMass.X) - FMath::Abs(EigenMitte.X - FremdMitte.X);
						const float DurchdringungY = (EigenMass.Y + FremdMass.Y) - FMath::Abs(EigenMitte.Y - FremdMitte.Y);
						return FMath::Min(DurchdringungX, DurchdringungY) > PlacementOverlapTolerance;
					};

					for (TActorIterator<ABuildingBase> ItB2(GetWorld()); ItB2 && !RestBlocker; ++ItB2)
					{
						ABuildingBase* Other2 = *ItB2;
						if (!IsValid(Other2) || Other2 == ParentBuilding || IsDeadForPlacement(Other2)) continue;
						if (StecktIneinander(Other2)) RestBlocker = Other2;
					}
					for (TActorIterator<AWorkArea> ItW2(GetWorld()); ItW2 && !RestBlocker; ++ItW2)
					{
						AWorkArea* Other2 = *ItW2;
						if (!IsValid(Other2) || Other2 == DraggedWorkArea) continue;
						if (Other2->Type != WorkAreaData::BuildArea) continue;
						if (StecktIneinander(Other2)) RestBlocker = Other2;
					}
				}

				UE_LOG(LogTemp, Warning,
				       TEXT("[Drop] %s: %s war im Weg (gesnappt=%d), um %.0f freigeschoben -> %s"),
				       *DraggedWorkArea->GetName(), *Blocker->GetName(), bWorkAreaIsSnapped ? 1 : 0,
				       FVector::Dist2D(VorherLoc, NachherLoc),
				       RestBlocker ? TEXT("steckt weiter fest") : TEXT("frei, wird gesetzt"));

				if (RestBlocker)
				{
					UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: rejected, %s would sit on %s (gesnappt=%d)."),
					       *DraggedWorkArea->GetName(), *RestBlocker->GetName(), bWorkAreaIsSnapped ? 1 : 0);
					DraggedWorkArea->Destroy();
					UnitBase->BuildArea = nullptr;
					UnitBase->CurrentDraggedWorkArea = nullptr;
					CancelCurrentAbility(UnitBase);
					return true;
				}
			}
		}

		// 1. Ensure grounded and resolve distances (move if colliding or too close to resources)
		if (bResourceArea)
		{
			// Checked and placed above: it stands on its resource place, which every rule below
			// would count as an obstacle.
		}
		else if (!bIsExtensionArea)
		{
			// 2. Final check for valid placement.
			bool bIsOverlappingWithValidArea = false;
			bool bIsNoBuildZone = false;
			bool bTooCloseToResources = false;
			bool bTooCloseToStock = false;
			bool bNeedsBeaconOutOfRange = false;
			bool bOffNavMesh = false;
			bool bOnSlope = false;
			bool bTooCloseToCliff = false;
			ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);

			// Runs the full rule set against wherever the area currently sits. Returns true when the spot is
			// legal; the individual flags stay set so the rejection path can still say what was wrong.
			auto EvaluatePlacement = [&]() -> bool
			{
				bIsOverlappingWithValidArea = false;
				bIsNoBuildZone = false;
				bTooCloseToResources = false;
				bTooCloseToStock = false;
				bNeedsBeaconOutOfRange = false;
				bOffNavMesh = false;
				bOnSlope = false;
				bTooCloseToCliff = false;

				// The agent moves the area and validates it in the same breath, and the cached overlap set is
				// only refreshed when the engine gets around to it - so query it explicitly, otherwise the
				// check reads a stale (often empty) set and waves a stacked building through. A human drags
				// over many frames and already has an up-to-date set, so leave that path exactly as it was.
				if (bIsAi)
				{
					DraggedWorkArea->UpdateOverlaps(false);
				}

				TArray<AActor*> OverlappingActors;
				DraggedWorkArea->GetOverlappingActors(OverlappingActors);

				for (AActor* OverlappedActor : OverlappingActors)
				{
					if (bIsExtensionArea && InitiatingBuilding && OverlappedActor == InitiatingBuilding)
					{
						continue;
					}
					if (OverlappedActor && (OverlappedActor->IsA(AWorkArea::StaticClass()) || OverlappedActor->IsA(ABuildingBase::StaticClass())))
					{
						AWorkArea* NoBuildZone = Cast<AWorkArea>(OverlappedActor);
						if (NoBuildZone && NoBuildZone->IsNoBuildZone == true)
						{
							// No-Build-Zonen bleiben streng: dort ist schon der Rand die Grenze.
							bIsNoBuildZone = true;
						}
						else if (PlacementOverlapTolerance > 0.f && !bIsExtensionArea)
						{
							// Eine blosse Beruehrung ist kein Ueberlappen. GetOverlappingActors meldet
							// bereits einen Kontakt von Millimetern, und genau daran scheiterte das
							// Setzen einer Baustelle dicht neben einem Gebaeude, obwohl sie sichtbar
							// frei stand. Gemessen wird deshalb die tatsaechliche Durchdringung der
							// beiden Grundflaechen in XY - die kleinere der beiden Achsen entscheidet,
							// denn nur wenn BEIDE sich durchdringen, stecken die Koerper ineinander.
							FVector EigenMitte, EigenMass, FremdMitte, FremdMass;
							if (GetActorBoundsForSnap(DraggedWorkArea, EigenMitte, EigenMass)
								&& GetActorBoundsForSnap(OverlappedActor, FremdMitte, FremdMass))
							{
								const float DurchdringungX = (EigenMass.X + FremdMass.X) - FMath::Abs(EigenMitte.X - FremdMitte.X);
								const float DurchdringungY = (EigenMass.Y + FremdMass.Y) - FMath::Abs(EigenMitte.Y - FremdMitte.Y);
								const float Durchdringung = FMath::Min(DurchdringungX, DurchdringungY);

								if (Durchdringung <= PlacementOverlapTolerance)
								{
									// Nur Randkontakt - zaehlt nicht als Ueberlappung.
									continue;
								}
							}
						}

						bIsOverlappingWithValidArea = true;
						// After resolution, we do NOT tolerate any overlap if not explicitly snapped
						if (!bWorkAreaIsSnapped) break;
					}
				}

				// DIESELBE MESSUNG WIE BEIM ZIEHEN. Hier stand frueher der Abstand der Aktor-Mittelpunkte, beim
				// Ziehen (und in PerformWorkAreaDistanceResolution) schob dagegen die Mitte der Mesh-Grenzen
				// frei. Liegen Mesh und Aktorursprung auseinander, war die korrigierte Position fuer die eine
				// Rechnung gueltig und fuer die andere nicht - die Baustelle wurde beim Loslassen zerstoert,
				// obwohl der Geist sichtbar an der korrigierten Stelle stand (31.10.2026).
				if (DraggedWorkArea->DenyPlacementCloseToResources)
				{
					FVector DragC, DragE;
					if (GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
					{
						const float DragR = FMath::Max(DragE.X, DragE.Y);
						for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA && !bTooCloseToResources; ++ItWA)
						{
							AWorkArea* ResWA = *ItWA;
							FVector RC, RE;
							if (!ResWA || ResWA == DraggedWorkArea || !IsResourcePlace(ResWA) || !GetActorBoundsForSnap(ResWA, RC, RE))
							{
								continue;
							}
							const float Required = ResourceSpacing(DraggedWorkArea, ResWA, DragR, FMath::Max(RE.X, RE.Y));
							bTooCloseToResources = Required > 0.f && FVector::Dist2D(DragC, RC) < Required - PlacementSpacingTolerance;
						}
					}
				}

				// Converter <-> storing base (ConverterStockGap) and stock <-> collecting place (StockCollectorGap).
				if ((DraggedWorkArea->ConverterStockGap > 0.f || DraggedWorkArea->StockCollectorGap > 0.f) && PlacementBaseType(DraggedWorkArea) != EBaseType::None)
				{
					FVector DragC, DragE;
					if (GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
					{
						const float DragR = FMath::Max(DragE.X, DragE.Y);
						auto TooClose = [&](AActor* Other)
						{
							FVector OC, OE;
							if (!Other || Other == DraggedWorkArea || !GetActorBoundsForSnap(Other, OC, OE))
							{
								return false;
							}
							const float Required = ConverterStockSpacing(DraggedWorkArea, Other, DragR, FMath::Max(OE.X, OE.Y));
							return Required > 0.f && FVector::Dist2D(DragC, OC) < Required - PlacementSpacingTolerance;
						};
						for (TActorIterator<ABuildingBase> It(GetWorld()); It && !bTooCloseToStock; ++It)
						{
							bTooCloseToStock = TooClose(*It);
						}
						for (TActorIterator<AWorkArea> It(GetWorld()); It && !bTooCloseToStock; ++It)
						{
							bTooCloseToStock = TooClose(*It);
						}
					}
				}

				if (DraggedWorkArea->NeedsBeacon)
				{
					if (UWorld* WorldCtx = GetWorld())
					{
						const FVector Pos = DraggedWorkArea->GetActorLocation();
						bNeedsBeaconOutOfRange = !ABuildingBase::IsLocationInBeaconRange(WorldCtx, Pos);
					}
				}

				UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
				if (NavSys)
				{
					FNavLocation NavLoc;
					if (!NavSys->ProjectPointToNavigation(DraggedWorkArea->GetActorLocation(), NavLoc, FVector(200.f, 200.f, 1000.f)))
					{
						bOffNavMesh = true;
					}
				}

				// Terrain quality, agent only. A player sees a slope or a cliff edge and moves the ghost; the
				// agent does not, and a building wedged onto a ramp or hard against a drop seals off the route
				// past it. Probe the ground around the footprint for height variation, and require the navmesh
				// to still reach a little beyond the footprint in every direction.
				if (bIsAi && !bOffNavMesh)
				{
					const FVector Centre = DraggedWorkArea->GetActorLocation();

					FVector AreaOrigin, AreaExtent;
					DraggedWorkArea->GetActorBounds(true, AreaOrigin, AreaExtent);
					const float Footprint = FMath::Max(FMath::Max(AreaExtent.X, AreaExtent.Y), 200.f);

					float MinGroundZ = TNumericLimits<float>::Max();
					float MaxGroundZ = TNumericLimits<float>::Lowest();

					for (int32 Step = 0; Step < 8; ++Step)
					{
						const float Angle = FMath::DegreesToRadians(45.f * Step);
						const FVector Dir(FMath::Cos(Angle), FMath::Sin(Angle), 0.f);

						FHitResult GroundHit;
						FCollisionQueryParams GroundParams;
						GroundParams.AddIgnoredActor(DraggedWorkArea);
						const FVector Probe = Centre + Dir * Footprint;
						if (GetWorld()->LineTraceSingleByChannel(GroundHit, Probe + FVector(0.f, 0.f, 2000.f),
							Probe - FVector(0.f, 0.f, 4000.f), ECC_Visibility, GroundParams))
						{
							MinGroundZ = FMath::Min(MinGroundZ, (float)GroundHit.ImpactPoint.Z);
							MaxGroundZ = FMath::Max(MaxGroundZ, (float)GroundHit.ImpactPoint.Z);
						}

						if (NavSys)
						{
							FNavLocation EdgeNav;
							const FVector Edge = Centre + Dir * (Footprint + AICliffClearance);
							if (!NavSys->ProjectPointToNavigation(Edge, EdgeNav, FVector(150.f, 150.f, 600.f)))
							{
								bTooCloseToCliff = true;
							}
						}
					}

					if (MaxGroundZ > MinGroundZ && (MaxGroundZ - MinGroundZ) > AIMaxGroundStep)
					{
						bOnSlope = true;
					}
				}

				// Player: keep a margin to cliff edges (the agent has its own test above). Mirrored in the grid.
				if (!bIsAi && !bOffNavMesh && IsTooCloseToBuildCliff(DraggedWorkArea))
				{
					bTooCloseToCliff = true;
				}

				return !((bIsOverlappingWithValidArea && !bWorkAreaIsSnapped) || bIsNoBuildZone
					|| bNeedsBeaconOutOfRange || bTooCloseToResources || bTooCloseToStock || bOffNavMesh
					|| bOnSlope || bTooCloseToCliff);
			};

			// Bound how many sites the agent may run at once. Without this every decision starts another
			// build, because the rules' unit caps only count FINISHED buildings - measured: 38 open sites,
			// 17 pods against a cap of 6, workers morphed down to 5 and the whole Primary income gone, so
			// no combat unit was ever affordable.
			if (bIsAi && AIMaxConcurrentBuildSites > 0)
			{
				// Count only sites somebody is ACTUALLY working on. Counting every planned site deadlocked
				// the agent: abandoned sites keep PlannedBuilding set with zero workers, so three of them
				// occupied the whole budget for good and no further order could ever be issued. A site with
				// no worker and no progress is not costing the team anything, so it must not block.
				int32 OpenSites = 0;
				for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA; ++ItWA)
				{
					AWorkArea* Site = *ItWA;
					if (!IsValid(Site) || Site == DraggedWorkArea ||
						Site->Type != WorkAreaData::BuildArea || !Site->PlannedBuilding ||
						Site->TeamId != UnitBase->TeamId)
					{
						continue;
					}

					const bool bBeingWorked = Site->Workers.Num() > 0 || Site->CurrentBuildTime > 0.f ||
					                          Site->bConstructionUnitSpawned;
					if (bBeingWorked)
					{
						++OpenSites;
					}
				}

				if (OpenSites >= AIMaxConcurrentBuildSites)
				{
					// Von Verbose auf Warning: das war der EINZIGE Zerstoerungspfad in dieser Funktion
					// ohne sichtbare Meldung - und genau er hat am 18.08. einen ganzen Abend gekostet.
					// Von 32 gefeuerten Pod-Regeln wurden nur 20 zu einem Bauplatz; die 12 fehlenden
					// starben hier, mit der Signatur ArbeiterMax=0 / Lebensdauer≈0s / Grund=Destroyed.
					// In den Logs war davon nichts zu sehen, weshalb der Reihe nach Regelbewertung,
					// Ability-Aktivierung, KeyTag-Traeger, Verdraengung und Drop-Ablehnung geprueft und
					// ausgeschlossen wurden. Erst ein Callstack in AWorkArea::EndPlay hat hierher
					// gezeigt. Welche Klasse verworfen wird, steht jetzt mit dabei - der Deckel trifft
					// naemlich nicht gleichmaessig, sondern was gerade dran ist.
					UE_LOG(LogTemp, Warning,
					       TEXT("[Build] Team=%d Bauauftrag VERWORFEN: %d offene Baustellen (Deckel %d), Klasse=%s"),
					       UnitBase->TeamId, OpenSites, AIMaxConcurrentBuildSites,
					       *GetNameSafe(DraggedWorkArea->GetClass()));
					DraggedWorkArea->Destroy();
					UnitBase->BuildArea = nullptr;
					UnitBase->CurrentDraggedWorkArea = nullptr;
					CancelCurrentAbility(UnitBase);
					return true;
				}
			}

			DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, DraggedWorkArea->GetActorLocation()));
			PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);

			bool bPlacementValid = EvaluatePlacement();

			// A main base must go through the marker logic EVERY time, not only as a rescue when the
			// first guess is illegal. While this ran as a fallback, any spot that happened to be legal
			// was kept - which is how bases ended up scattered 1200-3700 units from the sites that were
			// authored for them, even though the marker code itself worked.
			bool bForceAiRelocation = false;
			if (bIsAi && !bPlacementValid) bForceAiRelocation = true;
			if (bIsAi && DraggedWorkArea && DraggedWorkArea->BuildingClass)
			{
				if (const ABuildingBase* CheckCDO = DraggedWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
				{
					if (CheckCDO->IsBase) bForceAiRelocation = true;
				}
			}

			// BASISBINDUNG (20.10.2026, Nutzerbefund "die Singularianer bauen in der Kartenmitte").
			// Gemessen mit der [Bauplatz]-Zeile: fast jede Ablage lief als "KeineUmsetzung" durch - der
			// Kamerapunkt war gueltig, also blieb er stehen. Die Kamera driftet aber Richtung Gegner, und so
			// wanderten die Gebaeude Stueck fuer Stueck von 0.7k auf 5.5k Abstand zur eigenen Basis aus der
			// Startbasis heraus. Nur "ungueltig" loeste eine Umsetzung aus. Jetzt gilt zusaetzlich: ein
			// gewoehnliches Gebaeude muss innerhalb von AIMaxBuildDistFromBase einer eigenen Basis stehen,
			// sonst wird es um diese Basis herum neu gesucht. Ausgenommen: Hauptbasen (Marker-Logik),
			// Extraktoren (sitzen auf Lagerstaetten), Verteidigung (steht absichtlich vorn), Erweiterungen.
			const bool bBaseRangeApplies = bIsAi && AIMaxBuildDistFromBase > 0.f && DraggedWorkArea
				&& !DraggedWorkArea->bPlaceOnResource && !DraggedWorkArea->bIsDefenseArea && !DraggedWorkArea->IsExtensionArea;
			auto NearestOwnStoreBase = [this, UnitBase](const FVector& Loc, FVector* OutBaseLoc) -> float
			{
				double BestSq = TNumericLimits<double>::Max();
				for (TActorIterator<ABuildingBase> ItSB(GetWorld()); ItSB; ++ItSB)
				{
					const ABuildingBase* SB = *ItSB;
					if (!IsValid(SB) || SB->TeamId != UnitBase->TeamId || SB->BaseType != EBaseType::CollectAndStore) continue;
					if (SB->GetUnitState() == UnitData::Dead) continue;
					const double DistSq = FVector::DistSquared2D(SB->GetActorLocation(), Loc);
					if (DistSq < BestSq)
					{
						BestSq = DistSq;
						if (OutBaseLoc) *OutBaseLoc = SB->GetActorLocation();
					}
				}
				return BestSq == TNumericLimits<double>::Max() ? -1.f : FMath::Sqrt((float)BestSq);
			};
			if (bBaseRangeApplies && !bForceAiRelocation)
			{
				const float DistToBase = NearestOwnStoreBase(DraggedWorkArea->GetActorLocation(), nullptr);
				if (DistToBase > AIMaxBuildDistFromBase)
				{
					bForceAiRelocation = true;
					UE_LOG(LogTemp, Warning, TEXT("[Basisbindung] Team=%d %s liegt %.0f von der naechsten eigenen Basis (Grenze %.0f) - wird neu gesucht."),
					       UnitBase->TeamId, *GetNameSafe(DraggedWorkArea->GetClass()), DistToBase, AIMaxBuildDistFromBase);
				}
			}

			// Nur fuer die [Bauplatz]-Diagnose weiter unten: der Umsetzblock hat einen eigenen
			// Gueltigkeitsbereich, seine Werte sind danach nicht mehr erreichbar.
			FVector DiagDropOrigin  = DraggedWorkArea ? DraggedWorkArea->GetActorLocation() : FVector::ZeroVector;
			FVector DiagAnchor      = DiagDropOrigin;
			bool    bDiagUsedMarker = false;
			bool    bDiagMainBase   = false;
			bool    bDiagRelocated  = false;

			if (bForceAiRelocation)
			{
				// A human drags the ghost around until it turns valid. The agent only ever offers the single
				// spot its camera happens to hover over - usually inside its own base or next to a deposit -
				// so without a search almost every build attempt is thrown away. Walk outwards in rings and
				// take the first legal spot instead.
				//
				// Search around the nearest friendly building rather than the camera: buildings that need a
				// beacon are only legal near the team's own structures, and the agent's camera roams. Anchoring
				// the search to the base also stops it from smearing the base across the map.
				const FVector DropOrigin = DraggedWorkArea->GetActorLocation();
				FVector Origin = DropOrigin;

				// A main base is the building workers hand resources in at, so it belongs next to an
				// unclaimed deposit, not next to the base we already have. Everything else stays close to
				// existing structures (and inside beacon range).
				bool bIsMainBase = false;
				if (DraggedWorkArea->BuildingClass)
				{
					if (const ABuildingBase* BuildingCDO = DraggedWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
					{
						bIsMainBase = BuildingCDO->IsBase;
					}
				}

				// Hand-placed markers win over any heuristic: an actor tagged "AIExpansionSite" says "put a
				// base exactly here", which is the only way to guarantee a spot that is both close to the
				// deposits and actually good ground. Falls back to the search below when a level has none.
				bool bUsedMarker = false;
				int32 ExpansionMarkerCount = 0;
				if (bIsMainBase)
				{
					TArray<AActor*> Markers;
					UGameplayStatics::GetAllActorsWithTag(GetWorld(), AAIExpansionSite::ExpansionSiteTag, Markers);

					// Nur Plaetze zaehlen, die DIESES Team benutzen darf. Der Zaehler steuert weiter
					// unten die Sperre "alle Plaetze belegt"; wuerde er fremde Marker mitzaehlen, waere
					// ein Team mit eigenen freien Plaetzen faelschlich blockiert - und umgekehrt duerfte
					// es auf den Plaetzen des Gegners bauen.
					Markers.RemoveAll([this, UnitBase](const AActor* Marker)
					{
						return !AAIExpansionSite::IsTeamAllowedForActor(Marker, UnitBase->TeamId);
					});
					ExpansionMarkerCount = Markers.Num();

					const float ClaimedRadiusSq = ExpansionClaimedRadius * ExpansionClaimedRadius;
					double BestDistSq = TNumericLimits<double>::Max();

					UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());

					for (AActor* Marker : Markers)
					{
						if (!IsValid(Marker)) continue;

						// Marker ausserhalb des Navigationsnetzes ueberspringen.
						//
						// Gemessen am 19.08.: von drei Markern in Level_AITest_Xeno_AH liegen zwei
						// AUSSERHALB des einzigen NavMeshBoundsVolume (X -12455..11945, Y -12034..12966) -
						// AIExpansionSite_Xeno_A bei (13000,-9000) um 1055 in X, _B bei (2500,-12500) um
						// 466 in Y. Dorthin fuehrt kein Weg, aber die KI schickte trotzdem Arbeiter los:
						// die Pfadsuche scheitert (gueltiges Pfadobjekt, null Punkte), wird jeden Takt
						// wiederholt - ~28500 Fehlanfragen je Partie - und der Arbeiter steht mit vollem
						// Wunschtempo still, bis das Spiel endet.
						//
						// Bewusst KEIN Balance-Eingriff: diese Plaetze waren nie nutzbar, sie haben nur
						// Bauauftraege und Arbeiter verschluckt. Wird das Level spaeter korrigiert (Volumen
						// vergroessern oder Marker hineinziehen), greift der Marker wieder von selbst.
						if (NavSys)
						{
							FNavLocation Projiziert;
							// Toleranz in XY klein, in Z gross: die Hoehe darf abweichen (die Marker stehen
							// auf Z=172, der Boden liegt bei ~7), die LAGE nicht. Mit 500 in XY rutschte
							// AIExpansionSite_Xeno_B durch - der Marker liegt 466 ausserhalb des
							// NavMeshBoundsVolume, die Projektion fand also 466 entfernt noch Netz und
							// meldete Erfolg. Die Baustelle entsteht aber am Marker, nicht am projizierten
							// Punkt, und dorthin fuehrt weiterhin kein Weg.
							if (!NavSys->ProjectPointToNavigation(Marker->GetActorLocation(), Projiziert,
							                                      FVector(100.f, 100.f, 1000.f)))
							{
								UE_LOG(LogTemp, Warning,
									TEXT("[Expansion] Marker '%s' bei (%.0f, %.0f) liegt nicht auf dem Navigationsnetz - uebersprungen"),
									*Marker->GetName(), Marker->GetActorLocation().X, Marker->GetActorLocation().Y);
								continue;
							}
						}

						double NearestBaseDistSq = TNumericLimits<double>::Max();
						for (TActorIterator<ABuildingBase> ItBD(GetWorld()); ItBD; ++ItBD)
						{
							ABuildingBase* Building = *ItBD;
							// KEIN Teamfilter: ein Platz ist auch dann belegt, wenn dort eine FREMDE Basis
							// steht. Vorher stand hier "Building->TeamId != UnitBase->TeamId", womit jede
							// Fraktion nur ihre eigenen Basen sah - Xeno und Singularianer bauten dadurch
							// uebereinander. Die WorkArea-Schleife daneben filtert ebenfalls nicht nach
							// Team, war also schon richtig.
							if (!IsValid(Building) || !Building->IsBase) continue;
							NearestBaseDistSq = FMath::Min(NearestBaseDistSq, (double)FVector::DistSquared2D(Building->GetActorLocation(), Marker->GetActorLocation()));
						}

						// A site is also taken while a base is still GOING UP there. Counting only finished
						// bases meant a marker stayed "free" for the whole build time, and the AI queued
						// another expansion onto it every cooldown - measured 8 bases on 4 markers.
						for (TActorIterator<AWorkArea> ItSite(GetWorld()); ItSite; ++ItSite)
						{
							AWorkArea* Site = *ItSite;
							if (!IsValid(Site) || Site == DraggedWorkArea) continue;
							if (Site->Type != WorkAreaData::BuildArea) continue;
							if (!Site->BuildingClass) continue;

							const ABuildingBase* SiteCDO = Site->BuildingClass->GetDefaultObject<ABuildingBase>();
							if (!SiteCDO || !SiteCDO->IsBase) continue;

							NearestBaseDistSq = FMath::Min(NearestBaseDistSq,
								(double)FVector::DistSquared2D(Site->GetActorLocation(), Marker->GetActorLocation()));
						}

						// Already taken by one of our bases.
						if (NearestBaseDistSq <= ClaimedRadiusSq) continue;

						// Nearest to home, so the AI expands outwards step by step instead of leaping across
						// the map to a site it cannot defend.
						const double DistSq = FVector::DistSquared2D(Marker->GetActorLocation(), DropOrigin);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							Origin = Marker->GetActorLocation();
							bUsedMarker = true;
						}
					}
				}

				// Basen entstehen AUSSCHLIESSLICH auf handgesetzten Plaetzen.
				//
				// Vorher galt das nur, wenn das Level ueberhaupt Marker hatte; ohne Marker griff die
				// Lagerstaetten-Suche darunter und die KI setzte Basen ueber die ganze Karte. Jetzt ist
				// ein fuer dieses Team freigegebener Marker Voraussetzung: kein Marker, keine Expansion.
				// Die Suche darunter bleibt fuer alles andere zustaendig, was keine Basis ist.
				// Ohne Marker greift die Lagerstaetten-Suche nur, wenn das ausdruecklich erlaubt ist.
				// Sobald ein Level Marker fuer dieses Team mitbringt, bleibt es in JEDEM Fall streng
				// auf diese begrenzt - der Schalter oeffnet nur den markerlosen Fall.
				const bool bExpansionSitesExhausted = bIsMainBase && !bUsedMarker
					&& (bRequireExpansionSiteMarkers || ExpansionMarkerCount > 0);
				if (bExpansionSitesExhausted)
				{
					UE_LOG(LogTemp, Warning,
					       TEXT("[Expansion] Team %d bricht ab: %d freigegebene AIExpansionSite-Marker, keiner davon frei."),
					       UnitBase->TeamId, ExpansionMarkerCount);
				}

				if (bIsMainBase && !bUsedMarker && !bExpansionSitesExhausted)
				{
					// Take the CLOSEST deposit that no base of ours already covers. Picking the furthest one
					// instead sends the AI across the map, where the expansion is undefendable and the
					// workers walk forever; nearest-unclaimed keeps the economy compact while still opening
					// a new field rather than crowding the one we are already mining.
					const float ClaimedRadiusSq = ExpansionClaimedRadius * ExpansionClaimedRadius;
					double BestDistSq = TNumericLimits<double>::Max();

					for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA; ++ItWA)
					{
						AWorkArea* ResWA = *ItWA;
						if (!IsValid(ResWA) || ResWA == DraggedWorkArea) continue;

						const WorkAreaData::WorkAreaType T = ResWA->Type;
						const bool bIsResourceType = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
						if (!bIsResourceType) continue;

						double NearestBaseDistSq = TNumericLimits<double>::Max();
						for (TActorIterator<ABuildingBase> ItBD(GetWorld()); ItBD; ++ItBD)
						{
							ABuildingBase* Building = *ItBD;
							// KEIN Teamfilter: ein Platz ist auch dann belegt, wenn dort eine FREMDE Basis
							// steht. Vorher stand hier "Building->TeamId != UnitBase->TeamId", womit jede
							// Fraktion nur ihre eigenen Basen sah - Xeno und Singularianer bauten dadurch
							// uebereinander. Die WorkArea-Schleife daneben filtert ebenfalls nicht nach
							// Team, war also schon richtig.
							if (!IsValid(Building) || !Building->IsBase) continue;
							NearestBaseDistSq = FMath::Min(NearestBaseDistSq, (double)FVector::DistSquared2D(Building->GetActorLocation(), ResWA->GetActorLocation()));
						}

						// Already served by one of our bases - no reason to put another one here.
						if (NearestBaseDistSq <= ClaimedRadiusSq) continue;

						if (NearestBaseDistSq < BestDistSq)
						{
							BestDistSq = NearestBaseDistSq;
							Origin = ResWA->GetActorLocation();
						}
					}
				}
				else if (!bIsMainBase)
				{
					// Note the !bIsMainBase: a plain "else" also caught the case where a marker HAD been
					// picked above, and promptly overwrote Origin with the nearest own building - so the
					// markers were read, then thrown away, and expansions kept landing next to home.
					double BestDistSq = TNumericLimits<double>::Max();
					for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
					{
						ABuildingBase* Building = *It;
						if (!IsValid(Building) || Building->TeamId != UnitBase->TeamId) continue;

						const double DistSq = FVector::DistSquared2D(Building->GetActorLocation(), DropOrigin);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							Origin = Building->GetActorLocation();
						}
					}

					// Das naechste beliebige eigene Gebaeude ist ein Kriechanker: steht das letzte Gebaeude schon
					// am Rand, rutscht der Anker mit jedem Bau weiter nach aussen. Mit Basisbindung ist es die
					// naechste eigene BASIS.
					if (bBaseRangeApplies)
					{
						FVector StoreBaseLoc;
						if (NearestOwnStoreBase(DropOrigin, &StoreBaseLoc) >= 0.f)
						{
							Origin = StoreBaseLoc;
						}
					}
				}

				// A main base has to end up next to the deposit it is claiming, or its workers walk the whole
				// distance every trip. Start much closer and grow slowly; ordinary buildings can afford the
				// wider spacing that keeps a base from becoming a solid block.
				static const float BaseSearchRadii[] = { 350.f, 550.f, 800.f, 1100.f, 1500.f };
				static const float NormalSearchRadii[] = { 900.f, 1500.f, 2200.f, 3000.f, 4000.f };
				// A hand-placed site means "here". Searching 1500 units outwards from it is how bases
				// ended up scattered across the map even though a marker was picked - so when the anchor
				// IS a marker, allow only enough slack to dodge a rock, never enough to leave the spot.
				static const float MarkerSearchRadii[] = { 150.f, 250.f, 350.f, 350.f, 350.f };

				const float* SearchRadii = bUsedMarker ? MarkerSearchRadii
				                                       : (bIsMainBase ? BaseSearchRadii : NormalSearchRadii);

				if (bIsMainBase)
				{
					// Expansions were failing with nothing in the log to say where. Name the anchor that
					// was picked so a failed expansion can be told apart from one that never started.
					UE_LOG(LogTemp, Warning, TEXT("[Expansion] team %d anchor=%s origin=%s (drop was %s)"),
					       UnitBase->TeamId, bUsedMarker ? TEXT("marker") : TEXT("deposit/fallback"),
					       *Origin.ToCompactString(), *DropOrigin.ToCompactString());
				}

				// Try the anchor itself before any ring. For a hand-placed marker this is the whole point -
				// the spot was chosen deliberately, and the smallest ring (350) would already push the base
				// off it. For the deposit fallback it is only a first guess that fails harmlessly (a base
				// on top of the deposit trips the too-close-to-resources check) and the rings take over.
				if (bExpansionSitesExhausted)
				{
					// Nothing to search: leaving bPlacementValid false makes the caller drop the ghost
					// instead of putting a base down off-marker.
					bPlacementValid = false;
				}
				else if (bUsedMarker)
				{
					// A hand-placed site is authoritative and is deliberately put NEXT TO a deposit -
					// which is exactly what the spacing pass and the too-close-to-resources check push a
					// base away from. Measured: the ghost was shoved 1076 units off the marker every
					// single time, so either the base landed somewhere else or nothing was built at all.
					// The designer already decided this spot is good, so drop it there and skip both.
					// Nah ist erlaubt, DRAUF nicht.
					//
					// Der Freibrief oben galt bisher uneingeschraenkt, also auch fuer einen Marker, der
					// mitten auf der Lagerstaette steht. Gemessen am 09.09.2026 in
					// Helix_Basin_KITraining_AH: alle sechs Marker liegen 190-255 uu von einem
					// Primary-Vorkommen - die Basen wuchsen darauf und begruben es.
					//
					// Statt den Marker zu verwerfen wird die Basis nur so weit abgerueckt, wie noetig:
					// zuerst der Marker selbst, dann Kreise in 200er-Schritten um ihn herum. Der erste
					// Punkt, der MarkerMinResourceDistance einhaelt, gewinnt - der Marker bleibt damit
					// bestimmend, das Vorkommen aber frei.
					auto RessourceZuNah = [this](const FVector& Ort, float MindestAbstand) -> bool
					{
						if (MindestAbstand <= 0.f)
						{
							return false;
						}

						for (TActorIterator<AWorkArea> ItRes(GetWorld()); ItRes; ++ItRes)
						{
							const AWorkArea* ResWA = *ItRes;
							if (!IsValid(ResWA))
							{
								continue;
							}

							const WorkAreaData::WorkAreaType T = ResWA->Type;
							const bool bIstRessource = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary
								|| T == WorkAreaData::Tertiary || T == WorkAreaData::Rare
								|| T == WorkAreaData::Epic || T == WorkAreaData::Legendary);

							if (bIstRessource && FVector::Dist2D(Ort, ResWA->GetActorLocation()) < MindestAbstand)
							{
								return true;
							}
						}
						return false;
					};

					FVector Platz = ComputeGroundedLocation(DraggedWorkArea, Origin);
					float Abgerueckt = 0.f;

					if (RessourceZuNah(Platz, MarkerMinResourceDistance))
					{
						bool bGefunden = false;
						for (int32 RingIndex = 1; RingIndex <= 6 && !bGefunden; ++RingIndex)
						{
							const float Radius = 200.f * RingIndex;
							for (int32 Schritt = 0; Schritt < 8 && !bGefunden; ++Schritt)
							{
								const float Winkel = FMath::DegreesToRadians(45.f * Schritt);
								const FVector Kandidat = Origin
									+ FVector(FMath::Cos(Winkel) * Radius, FMath::Sin(Winkel) * Radius, 0.f);
								const FVector Geerdet = ComputeGroundedLocation(DraggedWorkArea, Kandidat);

								if (!RessourceZuNah(Geerdet, MarkerMinResourceDistance))
								{
									Platz = Geerdet;
									Abgerueckt = Radius;
									bGefunden = true;
								}
							}
						}

						if (!bGefunden)
						{
							// Rundherum alles belegt: lieber am Marker bauen als gar nicht - das war der
							// Zustand vor dieser Sperre, und ohne Basis steht die ganze Wirtschaft.
							UE_LOG(LogTemp, Warning,
								TEXT("[Expansion] Team %d: um den Marker herum ist kein Platz mit %.0f uu Abstand zu einem Vorkommen - baue trotzdem am Marker."),
								UnitBase->TeamId, MarkerMinResourceDistance);
						}
					}

					DraggedWorkArea->SetActorLocation(Platz);
					bPlacementValid = true;
					UE_LOG(LogTemp, Warning, TEXT("[Expansion] team %d placed on marker at %s (spacing pass skipped, %.0f uu vom Marker abgerueckt)."),
					       UnitBase->TeamId, *DraggedWorkArea->GetActorLocation().ToCompactString(), Abgerueckt);
				}
				else
				{
				// Nutzerregel: gewoehnliche Gebaeude duerfen nur auf der HOEHE/Ebene einer bereits
				// stehenden eigenen MainBase landen. Ohne das setzt die KI Baustellen auf Felsen und
				// Plateaus, die vom Navmesh abgeschnitten sind - gemessen in #110/#111, wo Arbeiter
				// 330-481 Einheiten ERHOEHT ueber dem begehbaren Boden standen und jede Pfadsuche
				// scheiterte. Die MainBase selbst ist ausgenommen: sie definiert die Ebene erst.
				// Rueckfall: steht noch keine eigene Basis, greift die Regel nicht (sonst koennte die
				// KI ueberhaupt nicht anfangen zu bauen).
				static constexpr float AiBuildHeightTolerance = 400.f;
				auto IsOnOwnBaseLevel = [this, UnitBase](const FVector& Loc, bool& bOutHadBase) -> bool
				{
					bOutHadBase = false;
					for (TActorIterator<ABuildingBase> ItLvl(GetWorld()); ItLvl; ++ItLvl)
					{
						ABuildingBase* Base = *ItLvl;
						if (!IsValid(Base) || !Base->IsBase || Base->TeamId != UnitBase->TeamId) continue;
						bOutHadBase = true;
						if (FMath::Abs(Loc.Z - Base->GetActorLocation().Z) <= AiBuildHeightTolerance)
						{
							return true;
						}
					}
					return false;
				};
				auto HeightRuleOk = [&](const FVector& Loc) -> bool
				{
					if (bIsMainBase) return true;
					if (bBaseRangeApplies)
					{
						const float DistToBase = NearestOwnStoreBase(Loc, nullptr);
						if (DistToBase > AIMaxBuildDistFromBase) return false;
					}
					bool bHadBase = false;
					const bool bOk = IsOnOwnBaseLevel(Loc, bHadBase);
					return bHadBase ? bOk : true;
				};

				DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Origin));
				PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
				bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());

				for (int32 RadiusIndex = 0; RadiusIndex < 5 && !bPlacementValid; ++RadiusIndex)
				{
					const float Radius = SearchRadii[RadiusIndex];
					for (int32 Step = 0; Step < 8 && !bPlacementValid; ++Step)
					{
						const float Angle = FMath::DegreesToRadians(45.f * Step);
						const FVector Candidate = Origin + FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, 0.f);
						DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Candidate));
						PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
						bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());
					}
					if (bPlacementValid) break;
				}

				// Zweiter Anlauf um das naechste Beacon.
				//
				// Der Umkreis oben dreht sich um den Punkt, den die Regel vorgeschlagen hat. Verlangt die
				// Flaeche ein Beacon und liegt dort keines, ist JEDER Kandidat ungueltig - gemessen: die
				// Xeno-Produktionsflaechen (LarvalPod, CarapacePod, TitanPod, AerialPod ...) wurden 15-mal
				// je Partie mit "beacon required but out of range" abgewiesen und kein einziges dieser
				// Gebaeude entstand je. Ohne Produktionsgebaeude ist die gesamte Einheiten-Produktion
				// gesperrt, und die Fraktion verliert jede Partie 0:100.
				//
				// Nur fuer die KI und nur, wenn die Flaeche das Beacon ueberhaupt braucht: der Spieler
				// bekommt weiterhin die Ablehnung, damit die Bauregel fuer ihn bestehen bleibt.
				if (!bPlacementValid && DraggedWorkArea->NeedsBeacon)
				{
					if (URTSBeaconSubsystem* Beacons = GetWorld()->GetSubsystem<URTSBeaconSubsystem>())
					{
						FVector BeaconLoc = FVector::ZeroVector;
						float BeaconRange = 0.f;
						if (Beacons->GetNearestBeacon(Origin, BeaconLoc, BeaconRange))
						{
							// Innerhalb der Reichweite bleiben, aber nicht mitten auf das Beacon setzen -
							// dort steht das Gebaeude selbst.
							const float Innen = FMath::Max(200.f, BeaconRange * 0.45f);
							const float Aussen = FMath::Max(Innen + 100.f, BeaconRange * 0.85f);
							const float BeaconRadien[2] = { Innen, Aussen };

							for (int32 RingIndex = 0; RingIndex < 2 && !bPlacementValid; ++RingIndex)
							{
								for (int32 Step = 0; Step < 12 && !bPlacementValid; ++Step)
								{
									const float Angle = FMath::DegreesToRadians(30.f * Step);
									const FVector Candidate = BeaconLoc + FVector(
										FMath::Cos(Angle) * BeaconRadien[RingIndex],
										FMath::Sin(Angle) * BeaconRadien[RingIndex], 0.f);
									DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Candidate));
									PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
									bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());
								}
							}

							UE_LOG(LogTemp, Warning,
								TEXT("[Bauwahl] Team=%d Beacon-Suche fuer %s um (%.0f, %.0f) R=%.0f -> %s"),
								UnitBase->TeamId, *GetNameSafe(DraggedWorkArea->GetClass()),
								BeaconLoc.X, BeaconLoc.Y, BeaconRange,
								bPlacementValid ? TEXT("Platz gefunden") : TEXT("nichts frei"));
						}
					}
				}
				}

				// Choosing the marker is not enough: PerformWorkAreaDistanceResolution runs after every
				// candidate and pushes the ghost clear of neighbours and deposits, which measured up to
				// 5900 units away from the marker it started on. A base that far off is not on the site
				// any more, so treat it as no placement at all.
				if (bUsedMarker && bPlacementValid)
				{
					const float DriftSq = FVector::DistSquared2D(DraggedWorkArea->GetActorLocation(), Origin);
					// The marker pass may push a base clear of the nearby deposit by up to MarkerMinResourceDistance
					// (it walks rings of 200 until the distance holds). A fixed 450 rejected every base that had
					// to move 600: on Helix_Basin_KITraining_AH all six markers sit 190-255 from a Primary place,
					// so NO expansion was ever built (measured 20.10.2026: "placed on marker ... 600 uu abgerueckt"
					// directly followed by "rejected: drifted 600" in every match, 0 hives / 0 DataCenters).
					const float MaxDrift = FMath::Max(450.f, MarkerMinResourceDistance + 250.f);
					if (DriftSq > MaxDrift * MaxDrift)
					{
						UE_LOG(LogTemp, Warning, TEXT("[Expansion] team %d rejected: drifted %.0f from its marker."),
						       UnitBase->TeamId, FMath::Sqrt(DriftSq));
						bPlacementValid = false;
					}
				}

				if (bIsMainBase)
				{
					UE_LOG(LogTemp, Warning, TEXT("[Expansion] team %d search %s at %s"),
					       UnitBase->TeamId, bPlacementValid ? TEXT("SUCCEEDED") : TEXT("FAILED"),
					       *DraggedWorkArea->GetActorLocation().ToCompactString());
				}

				// Werte aus diesem Block nach draussen reichen, damit die [Bauplatz]-Zeile weiter
				// unten sie noch hat - dort sind DropOrigin/Origin/bUsedMarker nicht mehr sichtbar.
				DiagDropOrigin = DropOrigin;
				DiagAnchor     = Origin;
				bDiagUsedMarker = bUsedMarker;
				bDiagMainBase   = bIsMainBase;
				bDiagRelocated  = true;
			}

			// ERREICHBARKEIT - die Pruefung, die bisher fehlte (Nutzerpunkte 2 und 4).
			//
			// Alle Pruefungen darueber betreffen den BAUPLATZ SELBST: Navmesh, Steigung,
			// Klippennaehe, Sperrzone, Ressourcennaehe, Ueberlappung. Keine davon fragt, ob der
			// Arbeiter da ueberhaupt HINKOMMT. Ein Platz kann auf sauberem Navmesh liegen und
			// trotzdem auf einer Insel sein, zu der kein Weg fuehrt.
			//
			// Gemessen am 2026-08-14 ueber einen vollen Lauf mit der Zeile [BauplatzWeg]:
			//   Singularianer 30 Bauplaetze, davon 30 voll erreichbar - kein einziger Ausfall.
			//   Xeno          36 Bauplaetze, davon 11 OHNE JEDEN WEG und 1 nur teilweise.
			// Ein Drittel der Xeno-Bauplaetze war also von vornherein unerreichbar. Die
			// bestehenden Pruefungen fingen davon nichts ab (3 Ablehnungen im ganzen Lauf).
			//
			// Abgelehnt wird NUR der Totalausfall (gar kein Pfad). Teilpfade bleiben zulaessig:
			// ein Bauplatz hat Kollision, der Pfad endet also regelmaessig davor - das ist der
			// Normalfall und keine Stoerung (siehe die Ankunftskorrektur in #106).
			if (bPlacementValid && bCheckBuildSiteReachability && DraggedWorkArea && UnitBase)
			{
				if (UWorld* ReachWorld = GetWorld())
				{
					if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(ReachWorld))
					{
						if (const ANavigationData* NavData = NavSys->GetDefaultNavDataInstance())
						{
							const FVector Von = UnitBase->GetMassActorLocation();
							const FVector Nach = DraggedWorkArea->GetActorLocation();
							FPathFindingQuery Query(nullptr, *NavData, Von, Nach);
							Query.SetAllowPartialPaths(true);
							const FPathFindingResult Ergebnis = NavSys->FindPathSync(Query, EPathFindingMode::Regular);

							if (!Ergebnis.IsSuccessful() || !Ergebnis.Path.IsValid())
							{
								UE_LOG(LogTemp, Warning,
									TEXT("[BauplatzUnerreichbar] Team=%d Platz=(%.0f, %.0f) Arbeiter=(%.0f, %.0f) Luftlinie=%.0f - abgelehnt, kein Weg"),
									UnitBase->TeamId, Nach.X, Nach.Y, Von.X, Von.Y, FVector::Dist2D(Von, Nach));
								bPlacementValid = false;
							}
						}
					}
				}
			}

			// DIAGNOSE (29.09.2026, Nutzerbefund "die Singularianer bauen in der Spielmitte"):
			// eine Zeile je KI-Ablage, damit sich die drei moeglichen Ursachen trennen lassen -
			// der Anker (Marker gegen Lagerstaette gegen naechstes eigenes Gebaeude), der
			// Ringsuchlauf (NormalSearchRadii bis 4000) und der Defense-Schub (5000). Bisher gab
			// es nur fuer Hauptbasen eine Zeile, gewoehnliche Gebaeude liefen voellig stumm.
			// Gemessen wird der Weg vom urspruenglichen Ablegepunkt bis zum Endstand und der
			// Abstand zur naechsten EIGENEN Basis: baut die KI wirklich mittig, ist der zweite
			// Wert gross, obwohl eine eigene Basis existiert.
			if (bIsAi && DraggedWorkArea && UnitBase)
			{
				const FVector Endstand = DraggedWorkArea->GetActorLocation();
				double NaechsteEigeneBasisSq = TNumericLimits<double>::Max();
				for (TActorIterator<ABuildingBase> ItDiag(GetWorld()); ItDiag; ++ItDiag)
				{
					ABuildingBase* EigeneBasis = *ItDiag;
					if (!IsValid(EigeneBasis) || !EigeneBasis->IsBase || EigeneBasis->TeamId != UnitBase->TeamId) continue;
					NaechsteEigeneBasisSq = FMath::Min(NaechsteEigeneBasisSq,
						(double)FVector::DistSquared2D(EigeneBasis->GetActorLocation(), Endstand));
				}
				const float ZurBasis = (NaechsteEigeneBasisSq == TNumericLimits<double>::Max())
					? -1.f : FMath::Sqrt((float)NaechsteEigeneBasisSq);

				const TCHAR* AnkerArt = !bDiagRelocated ? TEXT("KeineUmsetzung")
					: (bDiagUsedMarker ? TEXT("Marker")
					: (bDiagMainBase ? TEXT("Lagerstaette") : TEXT("EigenesGebaeude")));

				UE_LOG(LogTemp, Warning,
					TEXT("[Bauplatz] Team=%d %s Anker=%s Haupt=%d Defense=%d | Ablage=(%.0f,%.0f) AnkerPos=(%.0f,%.0f) Ende=(%.0f,%.0f) | verschoben=%.0f zurEigenenBasis=%.0f gueltig=%d"),
					UnitBase->TeamId, *GetNameSafe(DraggedWorkArea->GetClass()), AnkerArt,
					bDiagMainBase ? 1 : 0, DraggedWorkArea->bIsDefenseArea ? 1 : 0,
					DiagDropOrigin.X, DiagDropOrigin.Y, DiagAnchor.X, DiagAnchor.Y, Endstand.X, Endstand.Y,
					FVector::Dist2D(DiagDropOrigin, Endstand), ZurBasis, bPlacementValid ? 1 : 0);
			}

			// SPIELER: KORRIGIEREN STATT VERWERFEN (31.10.2026). Scheitert die Ablage nur an Abstaenden -
			// zu nah an einer Ressource, an einem Lager, an einem Nachbarn -, wird die Flaeche dorthin
			// geschoben, wo die Regeln erfuellt sind, und dort gesetzt. Frueher verlor der Spieler den
			// Bauauftrag, wenn die Maus beim Loslassen zu nah an einer Ressource stand, obwohl der Geist
			// schon an der korrigierten Stelle zu sehen war. No-Build-Zone und Beacon bleiben harte Gruende.
			if (!bPlacementValid && !bIsAi && !bIsNoBuildZone && !bNeedsBeaconOutOfRange)
			{
				const FVector Ausgang = DraggedWorkArea->GetActorLocation();
				for (int32 Durchgang = 0; Durchgang < 4 && !bPlacementValid; ++Durchgang)
				{
					PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
					DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, DraggedWorkArea->GetActorLocation()));
					bPlacementValid = EvaluatePlacement();
				}
				// Steckt die Flaeche zwischen mehreren Nachbarn fest, den naechsten freien Platz im Umkreis suchen.
				const FVector Geschoben = DraggedWorkArea->GetActorLocation();
				static const float Radien[] = { 100.f, 200.f, 350.f, 500.f, 700.f, 1000.f };
				for (int32 R = 0; R < (int32)UE_ARRAY_COUNT(Radien) && !bPlacementValid; ++R)
				{
					for (int32 Step = 0; Step < 12 && !bPlacementValid; ++Step)
					{
						const float Angle = FMath::DegreesToRadians(30.f * Step);
						const FVector Probe = Geschoben + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * Radien[R];
						DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Probe));
						bPlacementValid = EvaluatePlacement();
					}
				}
				UE_LOG(LogTemp, Warning, TEXT("[Drop] %s: Ablage korrigiert um %.0f -> %s"), *DraggedWorkArea->GetName(),
				       FVector::Dist2D(Ausgang, DraggedWorkArea->GetActorLocation()), bPlacementValid ? TEXT("gesetzt") : TEXT("kein Platz"));
				if (!bPlacementValid)
				{
					DraggedWorkArea->SetActorLocation(Ausgang);
					EvaluatePlacement(); // Flags fuer die Meldungen unten
				}
			}

			if (!bPlacementValid)
			{
				if (bIsOverlappingWithValidArea && !bWorkAreaIsSnapped) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because overlapping with valid area and not snapped."));
				if (bIsNoBuildZone) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because in No-Build Zone."));
				if (bNeedsBeaconOutOfRange) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because beacon required but out of range."));
				if (bTooCloseToResources) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because too close to resources."));
				if (bTooCloseToStock) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because a Converter is too close to a storing base, or a stock to a collecting place."));
				if (bOffNavMesh) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because location is off NavMesh."));
				if (bOnSlope) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because ground is too steep."));
				if (bTooCloseToCliff) UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because too close to a NavMesh edge (cliff)."));

 				if (InDropWorkAreaFailedSound)
				{
					Client_PlaySound2D(InDropWorkAreaFailedSound);
				}

				DraggedWorkArea->Destroy();
				UnitBase->BuildArea = nullptr;
				UnitBase->CurrentDraggedWorkArea = nullptr;
				CancelCurrentAbility(UnitBase);
				SendWorkerToBase(UnitBase);
				return true;
			}
			
		}
		else
		{
			
			ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);
			if (!InitiatingBuilding)
			{
				if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
				{
					InitiatingBuilding = Worker->Base;
				}
			}

			if (InitiatingBuilding)
			{
				const float SavedZ = DraggedWorkArea->GetActorLocation().Z;
				FVector SnappedLoc;
				FRotator SnappedRot;
				// Erzwungener Snap basierend auf der aktuellen Geister-Position
				GetSnappedExtensionTransform(InitiatingBuilding, DraggedWorkArea->GetActorLocation(), SnappedLoc, SnappedRot, DraggedWorkArea->GetClass());
				
				SnappedLoc.Z = SavedZ; // Behalte die Bodenhöhe bei
				DraggedWorkArea->SetActorLocation(SnappedLoc);
				DraggedWorkArea->SetActorRotation(SnappedRot);
				DraggedWorkArea->ServerMeshRotationBuilding = SnappedRot;
			}

			// Abbruch bei Überlappung mit Initiator
			if (InitiatingBuilding && InitiatingBuilding->ExtensionMovementAllowed)
			{
				TArray<AActor*> OverlappingActors;
				DraggedWorkArea->GetOverlappingActors(OverlappingActors);
				for (AActor* OA : OverlappingActors)
				{
					if (OA == InitiatingBuilding)
					{
						UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: Aborted because Extension overlaps with initiating building."));
						if (InDropWorkAreaFailedSound) Client_PlaySound2D(InDropWorkAreaFailedSound);
						DraggedWorkArea->Destroy();
						UnitBase->BuildArea = nullptr;
						UnitBase->CurrentDraggedWorkArea = nullptr;
						CancelCurrentAbility(UnitBase);
						SendWorkerToBase(UnitBase);
						return true;
					}
				}
			}

			// Der fruehere Pfad-Check ueber WallTrace (Sichtbarkeitsstrahl) ist entfernt: er sperrte
			// auch bei Einheiten, Felsen und Vegetation. Die Wandstrecke prueft unten
			// FindBlockerAlongWallSpan ueber die Gebaeudegeometrie, das Verbinden mit einem
			// Zielturm prueft TryConnectEnergyWall selbst.
			if (TryConnectEnergyWall(UnitBase, DraggedWorkArea, bWorkAreaIsSnapped))
			{
				return true;
			}

			// Height difference check for extensions
			FHitResult UnitHit, WAHit;
			FVector TraceStartOffset(0, 0, 1000.f);
			FVector TraceEndOffset(0, 0, -2000.f);
			FCollisionQueryParams TraceParams;
			TraceParams.AddIgnoredActor(UnitBase);
			TraceParams.AddIgnoredActor(DraggedWorkArea);
			// A corpse still standing on the spot would otherwise become the "ground" and fail the height check.
			for (TActorIterator<ABuildingBase> ItDead(GetWorld()); ItDead; ++ItDead)
			{
				if (IsDeadForPlacement(*ItDead)) TraceParams.AddIgnoredActor(*ItDead);
			}

			float UnitGroundZ = UnitBase->GetMassActorLocation().Z;
			float WAGroundZ = DraggedWorkArea->GetActorLocation().Z;

			if (GetWorld()->LineTraceSingleByChannel(UnitHit, UnitBase->GetMassActorLocation() + TraceStartOffset, UnitBase->GetMassActorLocation() + TraceEndOffset, ECC_WorldStatic, TraceParams))
			{
				UnitGroundZ = UnitHit.Location.Z;
			}

			if (GetWorld()->LineTraceSingleByChannel(WAHit, DraggedWorkArea->GetActorLocation() + TraceStartOffset, DraggedWorkArea->GetActorLocation() + TraceEndOffset, ECC_WorldStatic, TraceParams))
			{
				WAGroundZ = WAHit.Location.Z;
			}

			// DIE WANDSTRECKE AUCH BEIM ABLEGEN PRUEFEN.
			//
			// Die Vorschau faerbte sich rot, gesetzt werden konnte der Turm trotzdem - die
			// Rotfaerbung ist reine Optik, sie verhindert nichts. Gemeldet am 22.09.2026.
			//
			// Kollisionsfrei, weil die Gebaeudekollision abgeschaltet ist: derselbe Helfer wie
			// beim Ziehen, damit Anzeige und Ablehnung nicht wieder auseinanderlaufen.
			if (ABuildingBase* WirtsTurm = Cast<ABuildingBase>(UnitBase))
			{
				const FVector AblageOrt = DraggedWorkArea->GetActorLocation();
				const float SpannBreite = WallPathHalfWidth * 2.f;

				TArray<AActor*> Ignorieren;
				Ignorieren.Add(DraggedWorkArea);
				Ignorieren.Add(WirtsTurm);

				if (const AActor* Sperre = FindBlockerAlongWallSpan(GetWorld(),
					WirtsTurm->GetMassActorLocation(), AblageOrt, SpannBreite, Ignorieren,
					WirtsTurm->GetClass(), WallSpanClearance))
				{
					UE_LOG(LogTemp, Warning,
						TEXT("[WandVorschau] ABLAGE ABGELEHNT: %s liegt auf der Wandstrecke"),
						*Sperre->GetName());

					if (InDropWorkAreaFailedSound)
					{
						Client_PlaySound2D(InDropWorkAreaFailedSound);
					}

					DraggedWorkArea->Destroy();
					UnitBase->BuildArea = nullptr;
					UnitBase->CurrentDraggedWorkArea = nullptr;
					CancelCurrentAbility(UnitBase);
					SendWorkerToBase(UnitBase);
					return true;
				}
			}

			// Denselben effektiven Wert wie die Rotfaerbung benutzen - siehe
			// GetEffectiveExtensionGroundZThreshold. Getrennte Rechnungen liefen hier schon einmal
			// auseinander, mit dem Ergebnis, dass die Vorschau gruen blieb und der Drop trotzdem
			// verworfen wurde.
			const ABuildingBase* AusgangsGebaeude = Cast<ABuildingBase>(UnitBase);
			float ZThreshold = GetEffectiveExtensionGroundZThreshold(AusgangsGebaeude);
			if (bWorkAreaIsSnapped) { ZThreshold *= 2.f; }
 			if (FMath::Abs(UnitGroundZ - WAGroundZ) > ZThreshold)
 			{
 				if (InDropWorkAreaFailedSound)
				{
					Client_PlaySound2D(InDropWorkAreaFailedSound);
				}

				DraggedWorkArea->Destroy();
				UnitBase->BuildArea = nullptr;
				UnitBase->CurrentDraggedWorkArea = nullptr;
				CancelCurrentAbility(UnitBase);
				SendWorkerToBase(UnitBase);
				return true;
			}
		}
	
		if (!bResourceArea)
		{
			const ABuildingBase* Wirt = nullptr;
			if (bIsExtensionArea)
			{
				Wirt = Cast<ABuildingBase>(UnitBase);
				if (!Wirt)
				{
					if (const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase)) Wirt = Worker->Base;
				}
			}
			if (const AActor* Eindringling = FindPlacementIntruder(GetWorld(), DraggedWorkArea, Wirt, PlacementOverlapTolerance))
			{
				UE_LOG(LogTemp, Warning, TEXT("DropWorkAreaForUnit: rejected at the last check, %s would sit on %s (gesnappt=%d)."),
				       *DraggedWorkArea->GetName(), *Eindringling->GetName(), bWorkAreaIsSnapped ? 1 : 0);
				if (InDropWorkAreaFailedSound)
				{
					Client_PlaySound2D(InDropWorkAreaFailedSound);
				}
				DraggedWorkArea->Destroy();
				UnitBase->BuildArea = nullptr;
				UnitBase->CurrentDraggedWorkArea = nullptr;
				CancelCurrentAbility(UnitBase);
				SendWorkerToBase(UnitBase);
				return true;
			}
		}

		if (UnitBase->IsWorker)
		{
			if (DropWorkAreaSound)
			{
				Client_PlaySound2D(DropWorkAreaSound);
			}

			// Capture the placement parameters BEFORE the worker is committed, so a Shift-chain
			// can re-arm an identical WorkArea (SpawnWorkAreaReplicated needs the same 7 params).
			TSubclassOf<AWorkArea> ChainWorkAreaClass         = DraggedWorkArea->GetClass();
			AWaypoint*             ChainWaypoint              = DraggedWorkArea->NextWaypoint;
			const FVector          ChainSpawnLocation         = DraggedWorkArea->GetActorLocation();
			const FBuildingCost    ChainConstructionCost      = DraggedWorkArea->ConstructionCost;
			const bool             ChainIsPaid                = DraggedWorkArea->IsPaid;
			TSubclassOf<AUnitBase> ChainConstructionUnitClass = DraggedWorkArea->ConstructionUnitClass;
			// Ghosts re-armed by a previous Shift-chain step do NOT dispatch the placing worker:
			// only the FIRST area of the chain sends the worker; the rest are auto-assigned.
			const bool             bChainedNoDispatch         = DraggedWorkArea->bSkipWorkerDispatchOnDrop;

			if (UnitBase->CurrentDraggedWorkArea)
			{
				Server_FinalizeWorkAreaPosition(UnitBase->CurrentDraggedWorkArea,
					UnitBase->CurrentDraggedWorkArea->GetActorTransform(), UnitBase);
			}

			if (bChainedNoDispatch)
			{
				// Shift-chain continuation: don't send THIS worker (it stays on the first area).
				// Enqueue the area into the build group with PlannedBuilding=false so the normal
				// ReachedBase -> HandleBaseArea -> SwitchBuildArea auto-assignment services it.
				// Mirror SendWorkerToWork's area commit + upfront pay (IsPaid areas charge at
				// placement; deferred !IsPaid areas charge at build start in HandleBuildArea).
				DraggedWorkArea->TeamId          = UnitBase->TeamId;
				DraggedWorkArea->PlannedBuilding = false; // keep claimable by SwitchBuildArea
				DraggedWorkArea->ControlTimer    = 0.f;
				DraggedWorkArea->AddAreaToGroup();
				if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode))
				{
					if (DraggedWorkArea->IsPaid)
					{
						ResourceGameMode->ModifyResource(EResourceType::Primary,   UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.PrimaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Secondary, UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.SecondaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Tertiary,  UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.TertiaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Rare,      UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.RareCost);
						ResourceGameMode->ModifyResource(EResourceType::Epic,      UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.EpicCost);
						ResourceGameMode->ModifyResource(EResourceType::Legendary, UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.LegendaryCost);
					}
				}
				UnitBase->CurrentDraggedWorkArea = nullptr;
			}
			else
			{
				SendWorkerToWork(UnitBase); // first area: dispatch worker, pay (if IsPaid), null CurrentDraggedWorkArea
			}

			// Shift-chain: immediately re-arm another WorkArea of the same type so the player can
			// keep placing. Stops when Shift is released or the team can no longer afford the next.
			// CurrentDraggedWorkArea is null here (cleared above), so SpawnWorkAreaReplicated spawns
			// a fresh ghost without destroying the placed area. The new ghost is flagged so its own
			// drop is treated as a chain continuation (worker not re-dispatched).
			if (IsShiftPressed && !bIsExtensionArea)
			{
				bool bCanAfford = true;
				if (ChainIsPaid)
				{
					if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode))
					{
						bCanAfford = ResourceGameMode->CanAffordConstruction(ChainConstructionCost, UnitBase->TeamId);
					}
				}

				if (bCanAfford)
				{
					if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(UnitBase))
					{
						AWorkArea* NewGhost = WorkerUnit->SpawnWorkAreaReplicated(ChainWorkAreaClass, ChainWaypoint, ChainSpawnLocation,
							ChainConstructionCost, ChainIsPaid, ChainConstructionUnitClass, /*IsExtensionArea=*/false);
						if (NewGhost)
						{
							NewGhost->bSkipWorkerDispatchOnDrop = true;
						}
					}
				}
			}
			return true;
		}

		if (UnitBase->CurrentDraggedWorkArea && UnitBase->CurrentDraggedWorkArea->IsExtensionArea)
		{
			Server_FinalizeWorkAreaPosition(UnitBase->CurrentDraggedWorkArea,
				UnitBase->CurrentDraggedWorkArea->GetActorTransform(), UnitBase);
			Server_SpawnExtensionConstructionUnit(UnitBase, UnitBase->CurrentDraggedWorkArea);
			// Waende bauende Tuerme sperren nicht pauschal: sie duerfen bis MaxEnergyWalls
			// Verbindungen (fertige Waende plus laufende Baustellen) gleichzeitig anlegen.
			ABuildingBase* WandTurm = Cast<ABuildingBase>(UnitBase);
			if (WandTurm && WandTurm->EnergyWallClass && WandTurm->MaxEnergyWalls > 0)
			{
				WandTurm->RefreshEnergyWallBuildAbility();
			}
			else
			{
				SetAbilityEnabledByKey(UnitBase, "ExtensionAbility", false);
			}
			return true;
		}

	}
	return false;
}

bool AExtendedControllerBase::TryConnectEnergyWall(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsSnapped)
{
	if (!UnitBase || !DraggedWorkArea || !DraggedWorkArea->IsExtensionArea)
	{
		return false;
	}

	ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);
	if (!InitiatingBuilding || !InitiatingBuilding->ExtensionMovementAllowed)
	{
		return false;
	}

	ABuildingBase* TargetBuilding = nullptr;

	// 1. Der Turm, an dem die Vorschau eingerastet war - der Spieler hat ihn gesehen.
	if (bIsSnapped)
	{
		ABuildingBase* Gemerkt = Cast<ABuildingBase>(CurrentSnapActor);
		if (IsValid(Gemerkt) && Gemerkt != InitiatingBuilding && IsCompatibleForEnergyWall(InitiatingBuilding, Gemerkt))
		{
			TargetBuilding = Gemerkt;
		}
	}

	// 2. Sonst ueber die Geometrie: ein passender Turm, auf dessen Grundriss die Flaeche liegt.
	//    Laeuft auch auf dem Server, wo CurrentSnapActor im Mehrspieler nicht gesetzt ist. Die
	//    fruehere Suche ueber GetOverlappingActors brauchte Kollision, die Gebaeude nicht mehr haben.
	if (!TargetBuilding)
	{
		const FVector2D Ablage(DraggedWorkArea->GetActorLocation().X, DraggedWorkArea->GetActorLocation().Y);
		const float Fang = bIsSnapped ? FMath::Max(SnapDistance, 250.f) : 0.f;
		float BestD = TNumericLimits<float>::Max();
		for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
		{
			ABuildingBase* BB = *It;
			if (!IsValid(BB) || BB == InitiatingBuilding || !IsCompatibleForEnergyWall(InitiatingBuilding, BB))
			{
				continue;
			}
			RTSUnitGeometry::FShapeSet Formen;
			if (!RTSUnitGeometry::BuildForUnit(BB, Formen))
			{
				continue;
			}
			const float D = RTSUnitGeometry::DistanceToFootprint2D(Formen, Ablage);
			if (D <= Fang && D < BestD)
			{
				TargetBuilding = BB;
				BestD = D;
			}
		}
	}

	// 3. Steht ein Gebaeude zwischen den beiden Tuermen, entsteht keine Wand - dieselbe Pruefung
	//    wie die Vorschau (Abschnitt 2a in UpdateExtensionWorkAreaPosition).
	if (TargetBuilding)
	{
		TArray<AActor*> Ignorieren;
		Ignorieren.Add(DraggedWorkArea);
		Ignorieren.Add(InitiatingBuilding);
		Ignorieren.Add(TargetBuilding);
		if (const AActor* Sperre = FindBlockerAlongWallSpan(GetWorld(), InitiatingBuilding->GetMassActorLocation(),
			TargetBuilding->GetMassActorLocation(), WallPathHalfWidth * 2.f, Ignorieren,
			InitiatingBuilding->GetClass(), WallSpanClearance))
		{
			UE_LOG(LogTemp, Warning, TEXT("[WandVorschau] VERBINDUNG ABGELEHNT: %s liegt zwischen %s und %s"),
				*Sperre->GetName(), *InitiatingBuilding->GetName(), *TargetBuilding->GetName());
			if (DropWorkAreaFailedSound) Client_PlaySound2D(DropWorkAreaFailedSound);
			DraggedWorkArea->Destroy();
			UnitBase->BuildArea = nullptr;
			UnitBase->CurrentDraggedWorkArea = nullptr;
			CancelCurrentAbility(UnitBase);
			SendWorkerToBase(UnitBase);
			return true;
		}
	}

	if (TargetBuilding)
	{
		if (HasAuthority())
		{
			// Spawn the wall connecting the buildings. 
			TargetBuilding->SpawnEnergyWall(InitiatingBuilding->EnergyWallClass, InitiatingBuilding);
		}

		// Cancel the WorkArea placement as we converted it to a wall connection
		DraggedWorkArea->Destroy();
		UnitBase->BuildArea = nullptr;
		UnitBase->CurrentDraggedWorkArea = nullptr;
		CancelCurrentAbility(UnitBase);
		SendWorkerToBase(UnitBase);
		return true;
	}

	return false;
}

float AExtendedControllerBase::GetEffectiveExtensionGroundZThreshold(const ABuildingBase* Initiator) const
{
	if (Initiator && Initiator->ExtensionGroundZThresholdOverride >= 0.f)
	{
		return Initiator->ExtensionGroundZThresholdOverride;
	}
	return ExtensionGroundZThreshold;
}

bool AExtendedControllerBase::IsCompatibleForEnergyWall(ABuildingBase* Initiator, ABuildingBase* Target) const
{
	bool bNurHoehe = false;
	float HoehenDiff = 0.f;
	return IsCompatibleForEnergyWallDetailed(Initiator, Target, bNurHoehe, HoehenDiff);
}

bool AExtendedControllerBase::IsCompatibleForEnergyWallDetailed(ABuildingBase* Initiator, ABuildingBase* Target,
                                                                bool& bOutOnlyHeightFailed, float& OutHeightDiff) const
{
	if (!Initiator || !Target || Initiator == Target || IsDeadForPlacement(Target))
	{
		return false;
	}

	// Check if they already have a connection
	for (AEnergyWall* Wall : Initiator->EnergyWallArray)
	{
		if (Wall && (Wall->GetBuildingA() == Target || Wall->GetBuildingB() == Target))
		{
			return false;
		}
	}

	// Requirement 2: Prevent connecting buildings of different teams
	if (Initiator->TeamId != Target->TeamId)
	{
		return false;
	}

	bool bSameClass = Initiator->EnergyWallClass && Initiator->EnergyWallClass == Target->EnergyWallClass;
	bool bInitiatorHasSpace = Initiator->GetEnergyWallCount() < FMath::Max(1, Initiator->MaxEnergyWalls);
	bool bTargetHasSpace = Target->GetEnergyWallCount() < FMath::Max(1, Target->MaxEnergyWalls);

	float ZDiff = 0.f;
	FVector InitC, InitE, TargetC, TargetE;

	// Use the helper to find the physical bottom of both buildings
	if (GetActorBoundsForSnap(Initiator, InitC, InitE) && GetActorBoundsForSnap(Target, TargetC, TargetE))
	{
		float InitBottomZ = InitC.Z - InitE.Z;
		float TargetBottomZ = TargetC.Z - TargetE.Z;
		ZDiff = FMath::Abs(InitBottomZ - TargetBottomZ);
	}
	else
	{
		// Fallback if bounds fail
		ZDiff = FMath::Abs(Target->GetMassActorLocation().Z - Initiator->GetActorLocation().Z);
	}

	const bool bZValid = ZDiff < EnergyWallMaxHeightDifference;

	OutHeightDiff = ZDiff;

	// Allein die Hoehe gescheitert? Nur dieser Fall rechtfertigt eine rote Vorschau - er ist der
	// einzige, bei dem der Spieler etwas falsch macht, das er auch aendern kann.
	bOutOnlyHeightFailed = (!bZValid && bSameClass && bInitiatorHasSpace && bTargetHasSpace);

	if (!bSameClass || !bInitiatorHasSpace || !bTargetHasSpace || !bZValid)
	{
		return false;
	}

	return true;
}

bool AExtendedControllerBase::WallTrace(ABuildingBase* Unit, AActor* TargetActor, FVector& OutStart, FVector& OutEnd, float& OutTraceZOffset, AActor* IgnoreBuilding)
{
	OutTraceZOffset = 0.f;
	if (!Unit || !TargetActor) return false;

	if (UCapsuleComponent* Capsule = Unit->FindComponentByClass<UCapsuleComponent>())
	{
		OutTraceZOffset = Capsule->GetScaledCapsuleHalfHeight() / 2.f;
	}

	OutStart = Unit->GetMassActorLocation() - FVector(0, 0, OutTraceZOffset);

	// DEN MASS-REFERENZWERT NEHMEN, NICHT DAS FTransformFragment (24.09.2026).
	//
	// GetMassActorLocation liefert bei ISM-Einheiten das FTransformFragment, und das steht bei
	// einem Teil der Gebaeude dauerhaft falsch: gemessen ueber rund 280.000 Zeilen haelt es
	// Bodenhoehen ohne den Hoehenversatz (190.2 statt 389.2, 512.1 statt 711.1) und pendelt sogar
	// um diese Werte. Wer den Wert dort verstellt, ist trotz 23 Messstellen nicht gefunden;
	// dreiundzwanzig Prozessoren und Aktorstellen melden keine Schreibung.
	//
	// PositionedTransform ist in DERSELBEN Messung in keiner einzigen Zeile abgewichen. Es wird in
	// UMassActorBindingComponent als LastGroundLocation + CapsuleHeight (Kapselhalbhoehe) gebildet,
	// traegt den Hoehenversatz also bereits, und es ist derselbe Wert, aus dem die sichtbare ISM
	// gezeichnet wird - die Vorschau deckt sich damit per Bauart mit dem Bild.
	//
	// Bewusst KEIN Rueckgriff auf GetActorLocation: der Wert bleibt ein Mass-Fragment.
	if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
	{
		const FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle EntityHandle;
		if (MassUnit->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
		{
			if (const FMassAgentCharacteristicsFragment* CharFragment =
					EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				OutStart = CharFragment->PositionedTransform.GetLocation() - FVector(0, 0, OutTraceZOffset);
			}
		}
	}
	OutEnd = TargetActor->GetActorLocation() - FVector(0, 0, OutTraceZOffset);

	TArray<FHitResult> Hits;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(ExtensionPathTrace), true);
	Params.AddIgnoredActor(Unit);
	Params.AddIgnoredActor(TargetActor);
	
	// Add all attached actors of initiator and ghost to ignore list
	TArray<AActor*> InitiatorAttached;
	Unit->GetAttachedActors(InitiatorAttached, true);
	Params.AddIgnoredActors(InitiatorAttached);
	
	TArray<AActor*> GhostAttached;
	TargetActor->GetAttachedActors(GhostAttached, true);
	Params.AddIgnoredActors(GhostAttached);

	if (IgnoreBuilding)
	{
		Params.AddIgnoredActor(IgnoreBuilding);
		TArray<AActor*> TargetAttached;
		IgnoreBuilding->GetAttachedActors(TargetAttached, true);
		Params.AddIgnoredActors(TargetAttached);
	}

	ABuildingBase* IgnoreBuildingBase = GetBuildingBaseFromActor(IgnoreBuilding);

	// Perform Multi-Trace to filter hits manually
	if (GetWorld()->LineTraceMultiByChannel(Hits, OutStart, OutEnd, ECC_Visibility, Params))
	{
		for (const FHitResult& Hit : Hits)
		{
			AActor* HitActor = Hit.GetActor();
			if (!HitActor) continue;

			// Skip landscape/ground
			if (RTSGround::IsGround(HitActor)) continue;

			// Skip ALL WorkAreas to prevent blocking by foundation actors
			//if (HitActor->IsA<AWorkArea>()) continue;

			// Skip Energy Walls connected to the involved buildings
			if (AEnergyWall* Wall = Cast<AEnergyWall>(HitActor))
			{
				if (Wall->GetBuildingA() == Unit || Wall->GetBuildingB() == Unit ||
					(IgnoreBuildingBase && (Wall->GetBuildingA() == IgnoreBuildingBase || Wall->GetBuildingB() == IgnoreBuildingBase)))
				{
					continue;
				}
			}

			// Check if it belongs to a building we should ignore
			ABuildingBase* HitBuilding = GetBuildingBaseFromActor(HitActor);
			if (HitBuilding)
			{
				if (HitBuilding == Unit) continue;
				if (IsDeadForPlacement(HitBuilding)) continue;
				if (IgnoreBuildingBase && HitBuilding == IgnoreBuildingBase) continue;
				// Fallback if IgnoreBuildingBase was not resolvable but IgnoreBuilding matches
				if (IgnoreBuilding && (HitBuilding == GetBuildingBaseFromActor(IgnoreBuilding))) continue;
			}

			// Final fallback: check direct equality and attachment
			if (HitActor == Unit || HitActor == IgnoreBuilding) continue;
			if (HitActor->IsAttachedTo(Unit) || (IgnoreBuilding && HitActor->IsAttachedTo(IgnoreBuilding))) continue;

			// If we got here, we hit something that is not ground, not the initiator building, 
			// not the target building, not a work area, and not a connected energy wall. 
			// This is a real obstruction (mobile units, rocks, other buildings).
			return true;
		}
	}
	return false;
}

ABuildingBase* AExtendedControllerBase::GetBuildingBaseFromActor(AActor* Actor) const
{
	if (!Actor) return nullptr;
	
	AActor* Current = Actor;
	// Limit iterations to prevent infinite loops in weird hierarchies
	for (int32 i = 0; i < 10; ++i)
	{
		if (ABuildingBase* Building = Cast<ABuildingBase>(Current))
		{
			return Building;
		}

		if (AWorkArea* WA = Cast<AWorkArea>(Current))
		{
			if (WA->Building) return WA->Building;
		}

		AActor* Next = Current->GetOwner();
		
		// If owner is same as current or null, try attach parent
		if (!Next || Next == Current)
		{
			Next = Current->GetAttachParentActor();
		}

		// If still nothing, try to find owner of parent component (for ChildActorComponents)
		if (!Next || Next == Current)
		{
			if (UChildActorComponent* CAC = Current->GetParentComponent())
			{
				Next = CAC->GetOwner();
			}
		}

		if (!Next || Next == Current) break;
		Current = Next;
	}
	return nullptr;
}

void AExtendedControllerBase::Server_DropWorkAreaForUnit_Implementation(AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound, FTransform ClientWorkAreaTransform)
{
	if (!UnitBase || !UnitBase->CurrentDraggedWorkArea || UnitBase->CurrentDraggedWorkArea->AreaDropped) return;
	
	UnitBase->CurrentDraggedWorkArea->SetActorTransform(ClientWorkAreaTransform);
	DropWorkAreaForUnit(UnitBase, bWorkAreaIsSnapped, InDropWorkAreaFailedSound);
}

void AExtendedControllerBase::MoveDraggedUnit_Implementation(float DeltaSeconds)
{
	// Optionally, attach the actor to the cursor
	if(CurrentDraggedUnitBase)
	{
		FVector MousePosition, MouseDirection;
		DeprojectMousePositionToWorld(MousePosition, MouseDirection);

		// Raycast from the mouse position into the scene to find the ground
		FVector Start = MousePosition;
		FVector End = Start + MouseDirection * 1000000.f; // Extend to a maximum reasonable distance

		FHitResult HitResult;
		FCollisionQueryParams CollisionParams;
		CollisionParams.bTraceComplex = true; // Use complex collision for precise tracing
		CollisionParams.AddIgnoredActor(CurrentDraggedUnitBase); // Ignore the dragged actor in the raycast

		// Perform the raycast
		bool bHit = GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility, CollisionParams);

		// Check if something was hit
		if (bHit && HitResult.GetActor() != nullptr)
		{
			CurrentDraggedGround = HitResult.GetActor();
			// Update the actor's position to the hit location
			FVector NewActorPosition = HitResult.Location;
			NewActorPosition.Z += 50.f;
			CurrentDraggedUnitBase->SetActorLocation(NewActorPosition);
		}

	}
}

void AExtendedControllerBase::DragUnitBase(AUnitBase* UnitToDrag)
{
	if(UnitToDrag->IsOnPlattform && SpawnPlatform)
	{
		if(SpawnPlatform->GetEnergy() >= UnitToDrag->EnergyCost)
		{
			CurrentDraggedUnitBase = UnitToDrag;
			CurrentDraggedUnitBase->IsDragged = true;
			SpawnPlatform->SetEnergy(SpawnPlatform->Energy-UnitToDrag->EnergyCost);
		}
	}
}

void AExtendedControllerBase::DropUnitBase()
{
	AUnitSpawnPlatform* CurrentSpawnPlatform = Cast<AUnitSpawnPlatform>(CurrentDraggedGround);
	if (CurrentDraggedUnitBase && CurrentDraggedUnitBase->IsOnPlattform && !CurrentSpawnPlatform && SpawnPlatform)
	{
		CurrentDraggedUnitBase->IsOnPlattform = false;
		CurrentDraggedUnitBase->IsDragged = false;
		CurrentDraggedUnitBase->SetUnitState(UnitData::PatrolRandom);
		CurrentDraggedUnitBase = nullptr;
	}
	else if (CurrentDraggedUnitBase && CurrentDraggedUnitBase->IsOnPlattform && SpawnPlatform)
	{
		SpawnPlatform->SetEnergy(SpawnPlatform->Energy + CurrentDraggedUnitBase->EnergyCost);
		CurrentDraggedUnitBase->IsDragged = false;
		CurrentDraggedUnitBase->SetUnitState(UnitData::Idle);
		CurrentDraggedUnitBase = nullptr;
	}
}

void AExtendedControllerBase::DestroyWorkAreaOnServer_Implementation(AWorkArea* WorkArea)
{
	if (WorkArea) WorkArea->Destroy();;
}

void AExtendedControllerBase::DestroyWorkArea()
{
	// Use Hit (FHitResult) and GetHitResultUnderCursor
	// If you hit AWorkArea with WorkArea->Type == BuildArea
	// Destory the WorkArea
	
	 FHitResult HitResult;

	// Get the hit result under the cursor
	if (GetHitResultUnderCursor(ECC_Visibility, false, HitResult))
	{
		// Check if the hit actor is of type AWorkArea
		AWorkArea* WorkArea = Cast<AWorkArea>(HitResult.GetActor());

		if (WorkArea && WorkArea->Type == WorkAreaData::BuildArea && WorkArea->TeamId == SelectableTeamId) // Assuming EWorkAreaType is an enum with 'BuildArea'
		{
			// Destroy the WorkArea
			//WorkArea->Destroy();
			DestroyWorkAreaOnServer(WorkArea);
		}
	}
	
}

void AExtendedControllerBase::CancelAbilitiesIfNoBuilding(AUnitBase* Unit)
{

		if (Unit)
		{
			if (Unit->CurrentSnapshot.AbilityClass)
			{
				UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				if (AbilityCDO && AbilityCDO->AbilityCanBeCanceled)
				{
					ABuildingBase* BuildingBase = Cast<ABuildingBase>(Unit);
					
					if (!BuildingBase || BuildingBase->CanMove)
					{
						if (AbilityCDO->AbilityIndicatorClass)
						{
							HandleAbilityIndicatorEnd(Unit);
						}
						CancelCurrentAbility(Unit);
					}
				}
			}
		}
}

void AExtendedControllerBase::DestroyDraggedArea_Implementation(AWorkingUnitBase* Worker)
{
	if(!Worker->CurrentDraggedWorkArea)
	{
		UE_LOG(LogTemp, Error, TEXT("DraggedArea is null! Cannot Destroy."));
		return;
	}

	Worker->CurrentDraggedWorkArea->PlannedBuilding = true;
	Worker->CurrentDraggedWorkArea->ControlTimer = 0.f;
	Worker->CurrentDraggedWorkArea->RemoveAreaFromGroup();
	Worker->CurrentDraggedWorkArea->Destroy();
	Worker->CurrentDraggedWorkArea = nullptr;
	AUnitBase* Unit = Cast<AUnitBase>(Worker);
	
	if (Unit && Unit->IsWorker)
	{
		CancelCurrentAbility(Unit);
	}
}

void AExtendedControllerBase::StopWork_Implementation(AWorkingUnitBase* Worker)
{
	if(Worker && (Worker->GetUnitState() == UnitData::Build || Worker->GetUnitState() == UnitData::GoToBuild) && Worker->BuildArea)
	{
		Worker->BuildArea->SetStartedBuilding(false);
		Worker->BuildArea->PlannedBuilding = false;
		Worker->BuildArea->RemoveWorkerFromArray(Worker);
		
		AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
		if(ResourceGameMode && Worker->BuildArea->IsPaid)
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary, Worker->TeamId, Worker->BuildArea->ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, Worker->TeamId, Worker->BuildArea->ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary, Worker->TeamId, Worker->BuildArea->ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare, Worker->TeamId, Worker->BuildArea->ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic, Worker->TeamId, Worker->BuildArea->ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, Worker->TeamId, Worker->BuildArea->ConstructionCost.LegendaryCost);
		}
		
		Worker->BuildArea = nullptr;

		// NOTE: Do NOT switch state/tags to Idle here. StopWork is always followed by the action that
		// owns the next state: CheckClickOnWorkArea either reassigns work (SwitchEntityTagByState(GoToX))
		// or the right-click falls through to RunUnitsAndSetWaypointsMass -> Batch_CorrectSetUnitMoveTargets
		// (+Run). If StopWork ALSO queued SwitchEntityTagByState(Idle) in the same frame, the two deferred
		// tag sets collided in one Mass flush (AddTag<Idle>+RemoveTag<Idle> and AddTag<Run>+RemoveTag<Run>
		// -> Remove wins -> the entity ended up with NO state tag at all, so no processor moved it and it
		// snapped back to Build). Cleanup + refund stay here; the follow-up action sets the state cleanly.
		// (A standalone StopWork with no follow-up leaves the now-BuildArea-less worker tagged Build for one
		// tick; BuildStateProcessor then routes it out via !BuildingAreaAvailable -> GoToBase -> Idle.)
	}
}

void AExtendedControllerBase::StopWorkOnSelectedUnit()
{
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit))
		{
			// CheckClickOnWorkArea calls this before it even looks at what was clicked, so for the AI -
			// which always has its whole worker tag group selected - every single work-area click wiped
			// the build assignment of every builder that was still walking to its site (and refunded it).
			// Measured in a developed match: 67 build targets handed out, 59 dropped before a single
			// Build tick, 4 sites left standing untouched for the whole run. A human clicks a deliberate
			// selection and means "stop what you are doing", so the player keeps the old behaviour.
			if (bIsAi && IsWorkerCommittedToBuild(Worker))
			{
				continue;
			}

			StopWork(Worker);
		}
	}
}

bool AExtendedControllerBase::IsWorkerCommittedToBuild(const AWorkingUnitBase* Worker) const
{
	if (!IsValid(Worker)) return false;

	return Worker->BuildArea != nullptr
		|| Worker->GetUnitState() == UnitData::GoToBuild
		|| Worker->GetUnitState() == UnitData::Build;
}


void AExtendedControllerBase::SelectUnitsWithTag_Implementation(FGameplayTag Tag, int TeamId)
{
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AbilityArrayIndex = 0;
	
	TArray<AUnitBase*> NewSelection;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		// !IsForeignCameraUnit: eine Kontrollgruppe darf die CameraUnit eines anderen Spielers
		// nicht mit einsammeln (siehe AControllerBase::IsForeignCameraUnit).
		if (Unit && Unit->CanBeSelected && Unit->GetUnitState() != UnitData::Dead && !IsForeignCameraUnit(Unit) && Unit->UnitTags.HasAnyExact(FGameplayTagContainer(Tag)) && Unit->TeamId == TeamId)
		{
			NewSelection.Add(Unit);
		}
	}

	// Check if there are units to sort
	if (NewSelection.Num() > 1)
	{
		// Every unit here carries the tag (filtered above), so the order is SelectionOrder, then the name.
		// The name alone put OrbitalUplink (T4) in front of BioIntegrator (T1) - the ability pages are
		// scrolled in this order, so T1 -> T4 needs the explicit tier.
		NewSelection.Sort([](const AUnitBase& A, const AUnitBase& B) -> bool
		{
			return ASpawnerUnit::IsBeforeInSelection(A, B);
		});
	}

	// Update the controller's selected units on the server immediately
	// so that subsequent actions in the same frame/sequence (like Ability execution) can see it.
	SelectedUnits = NewSelection;
	// First page: a unit with a usable ability (see GetHighestPriorityWidgetIndex), not blindly the first one.
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();

	// Update the HUD with the sorted selection
	// Call this on Server to sync to Client
	Client_UpdateHUDSelection(NewSelection, TeamId);
}

void AExtendedControllerBase::SelectAllCombatUnits_Implementation(int TeamId)
{
	if (!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AbilityArrayIndex = 0;

	static const FGameplayTag CameraUnitRoot =
		FGameplayTag::RequestGameplayTag(FName("Character.CameraUnit"), /*ErrorIfNotFound=*/false);

	TArray<AUnitBase*> NewSelection;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (!Unit || Unit->TeamId != TeamId || !Unit->CanBeSelected || Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		if (Unit->IsWorker || Unit->bIsBuilding || Unit->IsA(AConstructionUnit::StaticClass()))
		{
			continue;
		}
		// Logistics units haul cargo and must not be sent into a fight with the army.
		if (Unit->IsLogisticsUnit())
		{
			continue;
		}
		if (CameraUnitRoot.IsValid() && Unit->UnitTags.HasTag(CameraUnitRoot))
		{
			continue;
		}
		NewSelection.Add(Unit);
	}

	if (NewSelection.Num() > 1)
	{
		// Same order as the control groups: tier first, then the name (see SelectUnitsWithTag).
		NewSelection.Sort([](const AUnitBase& A, const AUnitBase& B) -> bool
		{
			return ASpawnerUnit::IsBeforeInSelection(A, B);
		});
	}

	UE_LOG(LogTemp, Log, TEXT("[SelectAllCombat] %d units of team %d."), NewSelection.Num(), TeamId);

	SelectedUnits = NewSelection;
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();
	Client_UpdateHUDSelection(NewSelection, TeamId);
}

void AExtendedControllerBase::Server_AssignTagToSelectedUnits_Implementation(FGameplayTag Tag, const TArray<AUnitBase*>& Units, int TeamId)
{
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->TeamId == TeamId)
		{
			if (Units.Contains(Unit))
			{
				Unit->UnitTags.AddTag(Tag);
			}
			else
			{
				Unit->UnitTags.RemoveTag(Tag);
			}
		}
	}
}

void AExtendedControllerBase::Client_UpdateHUDSelection_Implementation(const TArray<AUnitBase*>& NewSelection, int TeamId)
{

	if (SelectableTeamId != TeamId)
	{
		return;
	}
	
	if (!HUDBase)
	{
		return;
	}
	
	HUDBase->DeselectAllUnits();

	for (AUnitBase* NewUnit : NewSelection)
	{
		if (!bIsAi) NewUnit->SetSelected();
		HUDBase->SelectedUnits.Emplace(NewUnit);
		HUDBase->SelectedUnitsSet.Add(NewUnit);
	}
	SelectedUnits = HUDBase->SelectedUnits;
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();
}

void AExtendedControllerBase::Client_DeselectSingleUnit_Implementation(AUnitBase* UnitToDeselect)
{
	if (bIsAi) return;

	if (!HUDBase || !UnitToDeselect)
	{
		return;
	}

	// Notify server to remove rotation tag
	TArray<AUnitBase*> Units = { UnitToDeselect };
	Server_BatchSetRotateToMouseTag(Units, false);

	// Deselect the unit visually
	UnitToDeselect->SetDeselected();

	// Remove the unit from the HUD's selected units array
	HUDBase->SelectedUnits.Remove(UnitToDeselect);
	HUDBase->SelectedUnitsSet.Remove(UnitToDeselect);

	// Update the controller's selected units
	SelectedUnits = HUDBase->SelectedUnits;
}

void AExtendedControllerBase::AddToCurrentUnitWidgetIndex(int Add)
{
	const int NumUnits = SelectedUnits.Num();
	if (NumUnits == 0 || !SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex))
	{
		return;
	}

	const int StartIndex = CurrentUnitWidgetIndex;
	if (!SelectedUnits[StartIndex]) return;
	const FGameplayTag CurrentTag = SelectedUnits[StartIndex]->AbilitySelectionTag;

	int visited = 0;       // how many units (including empty‑ability ones) we've stepped past
	int defaultHits = 0;   // how many times we've landed on a unit with DefaultAbilities.Num() > 0

	// Single loop over at most 'NumUnits' steps:
	while (visited < NumUnits)
	{
		// advance & wrap
 	CurrentUnitWidgetIndex = (CurrentUnitWidgetIndex + Add + NumUnits) % NumUnits;

		// if this unit has no default abilities, skip it
		if (!SelectedUnits[CurrentUnitWidgetIndex] || SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num() == 0)
		{
			visited++;
			continue;
		}

		// we found one with at least DefaultAbilities
		defaultHits++;

		// if the tag changed, or we looped all the way back to where we started, stop here
		if (SelectedUnits[CurrentUnitWidgetIndex] && (SelectedUnits[CurrentUnitWidgetIndex]->AbilitySelectionTag != CurrentTag ||
			CurrentUnitWidgetIndex == StartIndex))
		{
			break;
		}

		// otherwise it was the same-tag unit, count it and keep going
		visited++;
	}

	// if we never encountered *any* unit with DefaultAbilities, undo the move
	if (defaultHits == 0)
	{
		CurrentUnitWidgetIndex = StartIndex;
	}
}

float AExtendedControllerBase::GetAbilityCooldownRemaining(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	if (!Unit || !AbilityClass)
	{
		return 0.f;
	}
	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC || !ASC->AbilityActorInfo.IsValid())
	{
		return 0.f;
	}
	FGameplayAbilitySpec* Spec = ASC->FindAbilitySpecFromClass(AbilityClass);
	if (!Spec)
	{
		return 0.f;
	}
	float Remaining = 0.f;
	float Duration = 0.f;
	// The instance knows its own WeaponComponent (custom cooldowns); the CDO is the fallback.
	TArray<UGameplayAbility*> Instances = Spec->GetAbilityInstances();
	const UGameplayAbility* Source = Instances.Num() > 0 ? Instances[0] : AbilityClass->GetDefaultObject<UGameplayAbility>();
	if (Source)
	{
		Source->GetCooldownTimeRemainingAndDuration(Spec->Handle, ASC->AbilityActorInfo.Get(), Remaining, Duration);
	}
	return FMath::Max(0.f, Remaining);
}

bool AExtendedControllerBase::IsDefaultAbilityReady(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	if (!Unit || !AbilityClass)
	{
		return false;
	}
	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC || !ASC->FindAbilitySpecFromClass(AbilityClass))
	{
		return false;
	}
	// A locked ability (research not done yet) has no cooldown, but it cannot be fired either. Counting it
	// as ready would keep the page on a unit whose only free buttons are greyed out.
	if (!UGameplayAbilityBase::IsAbilityKeyGateOpen(AbilityClass->GetDefaultObject<UGameplayAbilityBase>(), Unit->TeamId, ASC))
	{
		return false;
	}
	return GetAbilityCooldownRemaining(Unit, AbilityClass) <= KINDA_SMALL_NUMBER;
}

int32 AExtendedControllerBase::FindAutoAbilityScrollTarget(const TArray<AUnitBase*>& Units, int32 CurrentIndex) const
{
	// Workers and buildings never take part: neither as the page we leave nor as a target.
	if (!Units.IsValidIndex(CurrentIndex) || !IsValid(Units[CurrentIndex]) || Units[CurrentIndex]->IsWorker || Units[CurrentIndex]->bIsBuilding)
	{
		return INDEX_NONE;
	}
	auto IsCandidate = [](const AUnitBase* U)
	{
		return IsValid(U) && !U->IsWorker && !U->bIsBuilding && U->CanActivateAbilities
			&& U->GetUnitState() != UnitData::Dead && U->DefaultAbilities.Num() > 0;
	};
	// A group is what one page shows: all units with the same AbilitySelectionTag (AddToCurrentUnitWidgetIndex
	// steps over them as one). It has something to fire when ANY of its units has ANY DefaultAbility ready.
	auto GroupHasReady = [&Units, &IsCandidate](const FGameplayTag& GroupTag)
	{
		for (AUnitBase* U : Units)
		{
			if (!IsCandidate(U) || U->AbilitySelectionTag != GroupTag)
			{
				continue;
			}
			for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : U->DefaultAbilities)
			{
				if (AbilityClass && IsDefaultAbilityReady(U, AbilityClass))
				{
					return true;
				}
			}
		}
		return false;
	};

	const FGameplayTag CurrentTag = Units[CurrentIndex]->AbilitySelectionTag;
	if (GroupHasReady(CurrentTag))
	{
		return INDEX_NONE;
	}

	// Same walking order as the mouse wheel (+1): the first unit of the next group that can fire.
	const int32 Num = Units.Num();
	TSet<FGameplayTag> Checked;
	Checked.Add(CurrentTag);
	for (int32 Step = 1; Step < Num; ++Step)
	{
		const int32 Index = (CurrentIndex + Step) % Num;
		AUnitBase* U = Units[Index];
		if (!IsCandidate(U) || Checked.Contains(U->AbilitySelectionTag))
		{
			continue;
		}
		Checked.Add(U->AbilitySelectionTag);
		if (GroupHasReady(U->AbilitySelectionTag))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

void AExtendedControllerBase::DisarmAutoAbilityScroll()
{
	AutoAbilityScrollArmedUntil = -1.f;
	AutoAbilityScrollFrom.Reset();
}

void AExtendedControllerBase::TickAutoAbilityScroll()
{
	if (AutoAbilityScrollArmedUntil < 0.f || !IsLocalController() || bIsAi)
	{
		return;
	}
	const UWorld* World = GetWorld();
	if (!World || World->GetTimeSeconds() > AutoAbilityScrollArmedUntil)
	{
		DisarmAutoAbilityScroll();
		return;
	}
	// The player moved on (other unit shown, new selection): nothing to do any more.
	if (!SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex)
		|| SelectedUnits[CurrentUnitWidgetIndex] != AutoAbilityScrollFrom.Get())
	{
		DisarmAutoAbilityScroll();
		return;
	}
	Server_RequestAutoAbilityScroll(SelectedUnits, CurrentUnitWidgetIndex);
}

void AExtendedControllerBase::Server_RequestAutoAbilityScroll_Implementation(const TArray<AUnitBase*>& Units, int32 CurrentIndex)
{
	const int32 Target = FindAutoAbilityScrollTarget(Units, CurrentIndex);
	if (Target != INDEX_NONE)
	{
		Client_ApplyAutoAbilityScroll(Target, Units[CurrentIndex], Units[Target]);
	}
}

void AExtendedControllerBase::Client_ApplyAutoAbilityScroll_Implementation(int32 TargetIndex, AUnitBase* FromUnit, AUnitBase* TargetUnit)
{
	// Only if nothing changed while the answer was on its way: same unit shown, same selection order.
	if (AutoAbilityScrollArmedUntil < 0.f
		|| !SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) || SelectedUnits[CurrentUnitWidgetIndex] != FromUnit
		|| !SelectedUnits.IsValidIndex(TargetIndex) || SelectedUnits[TargetIndex] != TargetUnit)
	{
		return;
	}
	UE_LOG(LogTemp, Log, TEXT("[AutoAbilityScroll] %s -> %s (index %d)"), *GetNameSafe(FromUnit), *GetNameSafe(TargetUnit), TargetIndex);
	CurrentUnitWidgetIndex = TargetIndex;
	AbilityArrayIndex = 0;
	DisarmAutoAbilityScroll();
}

void AExtendedControllerBase::SendWorkerToResource_Implementation(AWorkingUnitBase* Worker, AWorkArea* WorkArea)
{
	if (!Worker || !Worker->IsWorker) return;

	// Honour the worker's resource permissions (AWorkingUnitBase::MineableResourceTypes) even for a
	// direct player order - otherwise a right-click would hand the worker a deposit its AI is not
	// allowed to work, and the next automatic re-assignment would silently undo the command.
	// A null WorkArea is still allowed through: that is the "clear the assignment" call.
	if (IsValid(WorkArea) && !Worker->CanMineWorkArea(WorkArea)) return;

	// Server-side capacity check, mirroring SendWorkerToWorkArea. Without it a right-click could stack
	// any number of workers onto a full deposit; they walked there and were then bounced by
	// ReserveMiningSlotOrReassign into Idle, which reads as "they just stand there".
	if (IsValid(WorkArea) && !AWorkArea::HasFreeMiningSlotFor(WorkArea, Worker)) return;

	// SetResourcePlace (not a raw assignment) so the deposit the worker is leaving gets its slot back -
	// otherwise the old node keeps counting this worker and shows a phantom "N/Max" forever.
	Worker->SetResourcePlace(WorkArea, /*bRegisterOnNewPlace=*/true);
	// Re-enable auto-mining: a deliberate right-click on a resource node restarts the continuous
	// gather cycle. A prior move command sets AutoMining=false (CustomControllerBase) and nothing
	// else turns it back on, so without this the worker mines exactly once and then idles forever
	// (the idle->GoToResourceExtraction trigger in UUnitStateProcessor keys off Worker->AutoMining).
	Worker->AutoMining = true;
	Worker->SetUnitState(UnitData::GoToResourceExtraction);
	Worker->SwitchEntityTagByState(UnitData::GoToResourceExtraction, Worker->UnitStatePlaceholder);

}

void AExtendedControllerBase::SendWorkerToWorkArea_Implementation(AWorkingUnitBase* Worker, AWorkArea* WorkArea)
{
	if (!Worker || !Worker->IsWorker || !WorkArea) return;
	
	// Server-side capacity check to prevent overcrowding due to network latency or multiple clicks
	if (WorkArea->Workers.Num() >= WorkArea->MaxWorkerCount && !WorkArea->Workers.Contains(Worker))
	{
		return; 
	}

	// Going to build means it stops mining: hand the deposit's slot back. The BuildArea side of this
	// hand-over was always cleaned up (StopWork, move orders, death), the resource side never was, so a
	// miner sent to a construction site kept occupying its deposit indefinitely.
	Worker->ReleaseResourcePlace();

	Worker->BuildArea = WorkArea;
	// Ensure the worker is registered in the area's worker list on the server
	WorkArea->AddWorkerToArray(Worker);

	// Check if the worker is overlapping with the build area
	if (Worker->IsOverlappingActor(Worker->BuildArea))
	{
		// If they are overlapping, set the state to 'Build'
		if (AUnitBase* UnitBase = Cast<AUnitBase>(Worker))
		{
			UnitBase->CastTime = Worker->BuildArea->BuildTime;
		}
		Worker->SetUnitState(UnitData::Build);
		Worker->SwitchEntityTagByState(UnitData::Build, Worker->UnitStatePlaceholder);
	}
	else
	{
		// If they are not overlapping, set the state to 'GoToBuild'
		Worker->SetUnitState(UnitData::GoToBuild);
		Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
	}
}

void AExtendedControllerBase::LoadUnits_Implementation(const TArray<AUnitBase*>& UnitsToLoad, AUnitBase* Transporter)
{
		if (Transporter && Transporter->IsATransporter) // Transporter->IsATransporter
		{

			// Set up start and end points for the line trace (downward direction)
			FVector Start = Transporter->GetActorLocation();
			FVector End = Start - FVector(0.f, 0.f, 10000.f); // Trace far enough downwards

			FHitResult HitResult;
			FCollisionQueryParams QueryParams;
			// Ignore the transporter itself
			QueryParams.AddIgnoredActor(Transporter);

			// Perform the line trace on a suitable collision channel, e.g., ECC_Visibility or a custom one
			bool DidHit = GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility, QueryParams);
			
			
			for (int32 i = 0; i < UnitsToLoad.Num(); i++)
			{
				if (UnitsToLoad[i] && UnitsToLoad[i]->UnitState != UnitData::Dead && UnitsToLoad[i]->CanBeTransported)
				{
					UnitsToLoad[i]->RemoveFocusEntityTarget();
					
					// Calculate the distance between the selected unit and the transport unit in X/Y space only.
					float Distance = FVector::Dist2D(UnitsToLoad[i]->GetActorLocation(), Transporter->GetActorLocation());

					// If the unit is within 250 units, load it instantly.
					if (Distance <= Transporter->InstantLoadRange && !Transporter->LandsToLoad())
					{
						Transporter->LoadUnit(UnitsToLoad[i]);
					}
					else
					{
						// Otherwise, set it as ready for transport so it can move towards the transporter.
						UnitsToLoad[i]->SetRdyForTransport(true);
					}
					// Perform the line trace on a suitable collision channel, e.g., ECC_Visibility or a custom one
					if (DidHit)
					{
						// Use the hit location's Z coordinate and keep X and Y from the transporter
						FVector NewRunLocation = Transporter->GetActorLocation();
						NewRunLocation.Z = HitResult.Location.Z+50.f;
						UnitsToLoad[i]->RunLocation = NewRunLocation;
					}
					else
					{
						// Fallback: if no hit, subtract a default fly height
						UnitsToLoad[i]->RunLocation = Transporter->GetActorLocation();
					}

				
					RightClickRunUEPF(UnitsToLoad[i], UnitsToLoad[i]->RunLocation, true);
				}
			}
			
			SetUnitState_Replication(Transporter,0);
				Transporter->BeginLandForLoad(UnitsToLoad);

		}else
		{
			for (int32 i = 0; i < UnitsToLoad.Num(); i++)
			{
				if (UnitsToLoad[i] && UnitsToLoad[i]->UnitState != UnitData::Dead && UnitsToLoad[i]->CanBeTransported)
				{
					UnitsToLoad[i]->SetRdyForTransport(false);
				}
			}
		}
	
}

bool AExtendedControllerBase::CheckClickOnTransportUnit(FHitResult Hit_Pawn)
{
	if (!Hit_Pawn.bBlockingHit) return false;


		AActor* HitActor = Hit_Pawn.GetActor();
		
		AUnitBase* UnitBase = Cast<AUnitBase>(HitActor);
	
		LoadUnits(SelectedUnits, UnitBase);
	
		if (UnitBase && UnitBase->IsATransporter){
		
			TArray<AUnitBase*> NewSelection;

			NewSelection.Emplace(UnitBase);
			
			FTimerHandle TimerHandle;
			GetWorld()->GetTimerManager().SetTimer(
				TimerHandle,
				[this, NewSelection]()
				{
					Client_UpdateHUDSelection(NewSelection, SelectableTeamId);
				},
				1.0f,  // Delay time in seconds (change as needed)
				false  // Do not loop
			);
			return true;
		}
	return false;
}


bool AExtendedControllerBase::CheckClickOnWorkArea(FHitResult Hit_Pawn)
{
	// Der pauschale Stopp stand frueher hier - er traf JEDE ausgewaehlte Einheit, auch die, die
	// anschliessend gar keinen Auftrag bekamen (etwa weil der Bauplatz schon voll war). Die standen
	// danach untaetig herum. Jeder Zweig stoppt jetzt selbst, und der Bauzweig nur die, die er auch
	// wirklich losschickt.
	bool bGestoppt = false;
	auto StoppeEinmal = [this, &bGestoppt]() { if (!bGestoppt) { bGestoppt = true; StopWorkOnSelectedUnit(); } };

	if (Hit_Pawn.bBlockingHit && HUDBase)
	{
		AActor* HitActor = Hit_Pawn.GetActor();

		ABuildingBase* Base = Cast<ABuildingBase>(HitActor);
		if (Base && Base->IsBase)
		{
			StoppeEinmal();
			for (int32 i = 0; i < SelectedUnits.Num(); i++) {
				// Skip workers this base refuses (ABuildingBase::AcceptsResourceType): sending them
				// there would only have them bounce off on arrival.
				if (SelectedUnits[i] && SelectedUnits[i]->IsWorker && SelectedUnits[i]->CanDeliverToBase(Base))
				{
					SelectedUnits[i]->RemoveFocusEntityTarget();
					SelectedUnits[i]->Base = Base;
					SelectedUnits[i]->SetUnitState(UnitData::GoToBase);
					//SelectedUnits[i]->SwitchEntityTag(FMassStateGoToBaseTag::StaticStruct());
					SelectedUnits[i]->SwitchEntityTagByState(UnitData::GoToBase, SelectedUnits[i]->UnitStatePlaceholder);
				}
			}
			return true;
		}
		
		AWorkArea* WorkArea = Cast<AWorkArea>(HitActor);

		if (!WorkArea)
		{
			AConstructionUnit* ConstructionUnit = Cast<AConstructionUnit>(HitActor);

			// Mass-Einheiten werden ueber gepoolte ISM-Instanzen des UnitVisualManager gezeichnet.
			// Der Klick trifft dann die Komponente des Managers, nicht den Bauplatzhalter selbst,
			// und der rohe Cast oben ging leer aus: die Aufloesung scheiterte, StopWorkOnSelectedUnit()
			// oben hatte die Arbeiter aber schon angehalten, und der Aufrufer schickte sie nur noch als
			// Laufbefehl los - genau das "laufen hin und bleiben stehen". GetUnitFromHitResult loest
			// denselben Fall an anderer Stelle bereits so auf.
			if (!ConstructionUnit)
			{
				if (UInstancedStaticMeshComponent* HitISM = Cast<UInstancedStaticMeshComponent>(Hit_Pawn.Component.Get()))
				{
					if (UUnitVisualManager* VisualManager = GetWorld() ? GetWorld()->GetSubsystem<UUnitVisualManager>() : nullptr)
					{
						ConstructionUnit = Cast<AConstructionUnit>(VisualManager->GetUnitFromInstance(HitISM, Hit_Pawn.Item));
					}
				}
			}

			if (ConstructionUnit && ConstructionUnit->WorkArea && !ConstructionUnit->WorkArea->IsExtensionArea)
			{
				WorkArea = ConstructionUnit->WorkArea;
			}
		}

		// Fallback over the footprint: once a site has started, its mesh is hidden (bHideMeshOnBuildStart) and a
		// trace goes straight through to the ground - measured 10.12.2026: 49 of 49 traces over a running
		// Singularian site hit only the Landscape. The workers then got a plain move order and stood next to the
		// site. A click inside the footprint of an own, unfinished build site counts as a click on that site.
		if (!WorkArea && !Base)
		{
			const FVector ClickPoint = Hit_Pawn.ImpactPoint;
			float BestDistSq = TNumericLimits<float>::Max();
			for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
			{
				AWorkArea* Candidate = *It;
				if (!IsValid(Candidate) || Candidate->Type != WorkAreaData::BuildArea || Candidate->IsExtensionArea
					|| Candidate->Building || Candidate->bFinalBuildingSpawned
					|| (Candidate->TeamId != 0 && Candidate->TeamId != SelectableTeamId))
				{
					continue;
				}
				float Half = 150.f;
				if (const UStaticMeshComponent* FlaechenMesh = Candidate->Mesh)
				{
					const FVector Extent = FlaechenMesh->Bounds.BoxExtent;
					Half = FMath::Max(Half, FMath::Max(Extent.X, Extent.Y));
				}
				const float DistSq = FVector::DistSquared2D(ClickPoint, Candidate->GetActorLocation());
				if (DistSq <= FMath::Square(Half) && DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					WorkArea = Candidate;
				}
			}
		}

		if(WorkArea && !WorkArea->IsNoBuildZone)
		{
			TEnumAsByte<WorkAreaData::WorkAreaType> Type = WorkArea->Type;
		
			bool isResourceExtractionArea = Type == WorkAreaData::Primary || Type == WorkAreaData::Secondary || 
									 Type == WorkAreaData::Tertiary || Type == WorkAreaData::Rare ||
									 Type == WorkAreaData::Epic || Type == WorkAreaData::Legendary;


			if(WorkArea && isResourceExtractionArea)
			{
				StoppeEinmal();
				for (int32 i = 0; i < SelectedUnits.Num(); i++)
				{
					if (SelectedUnits[i] && SelectedUnits[i]->UnitState != UnitData::Dead)
					{
						// A selected building cannot walk to a deposit, so for it the click means
						// "workers you produce start mining here". This also stops the cast below from
						// dereferencing null, which is what a building in the selection used to do.
						if (ABuildingBase* Building = Cast<ABuildingBase>(SelectedUnits[i]))
						{
							Building->SetRallyPoint(WorkArea->GetActorLocation(), WorkArea);
							continue;
						}

						AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[i]);
						if (!Worker) continue;

						// The AI always selects the whole worker tag group, so every resource order used to
						// yank the builders that were still walking to a site off their job. Measured over
						// 60s: 112 build assignments, 100 of them dropped again before a single Build tick,
						// only 12 finished - the sites then stand around unbuilt forever. A human clicks a
						// deliberate selection, so the override stays intact for the player.
						if (bIsAi && IsWorkerCommittedToBuild(Worker))
						{
							continue;
						}

						Worker->RemoveFocusEntityTarget();
						SendWorkerToResource(Worker, WorkArea);
					}
				}
			} else if(WorkArea && WorkArea->Type == WorkAreaData::BuildArea && !WorkArea->IsExtensionArea)
			{
				int NumberSended = 0;
				int CurrentWorkers = WorkArea->Workers.Num();
				int MaxAllowed = WorkArea->MaxWorkerCount;

				for (int32 i = 0; i < SelectedUnits.Num() && (CurrentWorkers + NumberSended) < MaxAllowed; i++) {
					if (!SelectedUnits[i] || !SelectedUnits[i]->IsWorker)
					{
						continue;
					}

					AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[i]);
					if (Worker && (Worker->TeamId == WorkArea->TeamId || WorkArea->TeamId == 0))
					{
						// Nur die Arbeiter anhalten, die auch wirklich einen Auftrag bekommen - alle
						// anderen aus der Auswahl arbeiten unveraendert weiter.
						StopWork(Worker);
						Worker->RemoveFocusEntityTarget();
						// Reserve the spot immediately on the server
						WorkArea->AddWorkerToArray(Worker);
						SendWorkerToWorkArea(Worker, WorkArea);
						NumberSended++;
					}
				}
			}

			if(WorkArea) return true;
		}
		
	}

	StoppeEinmal();
	return false;
}

void AExtendedControllerBase::CastEndsEvent(AUnitBase* UnitBase)
{
	if (!UnitBase) return;

	// Ensure this logic runs only on the server
	if (!UnitBase->HasAuthority()) return;
	
		FHitResult Hit;
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
		if (UnitBase->ActivatedAbilityInstance)
		{
			UnitBase->ActivatedAbilityInstance->HandleCastComplete(Hit);
		}
}

// --- Squad selection: forward to server in PC and apply on client ---
void AExtendedControllerBase::Server_SelectUnitsFromSameSquad_Implementation(AUnitBase* SelectedUnit)
{

	if (!SelectedUnit)
	{
		return;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
	if (!GameMode)
	{
		return;
	}

	const int32 SquadId = SelectedUnit->SquadId;
	TArray<AUnitBase*> UnitsToSelect;

	if (SquadId == 0)
	{
	}
	else
	{
		for (int32 i = 0; i < GameMode->AllUnits.Num(); ++i)
		{
			AUnitBase* Unit = Cast<AUnitBase>(GameMode->AllUnits[i]);
			if (Unit && Unit->SquadId == SquadId)
			{
				// Optional team gate: only same team as this controller, unless controller TeamId == 0 (spectator/admin)
				if (Unit->TeamId == SelectableTeamId || SelectableTeamId == 0)
				{
					UnitsToSelect.Emplace(Unit);
				}
			}
		}
	}

	Client_SelectUnitsFromSameSquad(UnitsToSelect);
}

void AExtendedControllerBase::Client_SelectUnitsFromSameSquad_Implementation(const TArray<AUnitBase*>& Units)
{
	if (bIsAi) return;

	AHUDBase* HUD = Cast<AHUDBase>(GetHUD());
	if (!HUD)
	{
		return;
	}
	for (AUnitBase* Unit : Units)
	{
		if (!Unit) continue;
		Unit->SetSelected();
		HUD->SelectedUnits.AddUnique(Unit);
		HUD->SelectedUnitsSet.Add(Unit);
	}
}


void AExtendedControllerBase::HandleExtractionSignal(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	if (!IsLocalController()) return;

	APawn* CurrentPawn = GetPawn();
	FVector CameraLocation = FVector::ZeroVector;
	if (CurrentPawn)
	{
		CameraLocation = CurrentPawn->GetActorLocation();
	}
	else
	{
		FRotator CameraRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(CameraLocation, CameraRotation);
	}

	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const float CurrentTime = GetWorld()->GetTimeSeconds();

	// Temporary map to find the best (closest) source in this specific signal batch
	TMap<EResourceType, FExtractionAudioData> BestInThisSignal;

	for (const FMassEntityHandle& Entity : Entities)
	{
		if (!EntityManager.IsEntityValid(Entity)) continue;

		FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
		if (!ActorFrag) continue;

		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(ActorFrag->GetMutable());
		if (!Worker || !Worker->ResourcePlace) continue;

		AWorkArea* Area = Worker->ResourcePlace;
		EResourceType ResType = Area->ConvertWorkAreaTypeToResourceType(Area->Type);
		if (ResType == EResourceType::MAX) continue;

		float Distance = FVector::Dist(CameraLocation, Area->GetActorLocation());
		
		float DistanceMultiplier = FMath::Clamp(1.0f - (Distance / ExtractionSoundDistance), 0.0f, 1.0f);
		float Volume = Area->ExtractionSoundVolume * DistanceMultiplier;

		FExtractionAudioData* ExistingBest = BestInThisSignal.Find(ResType);
		if (!ExistingBest || Distance < ExistingBest->Distance)
		{
			BestInThisSignal.Add(ResType, FExtractionAudioData(Area, Distance, Volume, CurrentTime));
		}
	}
	
	// Update the persistent signaled extractions map with results from this signal batch
	// This ensures LastSignalTime is updated for all active resource types, preventing premature timeouts.
	for (auto& Entry : BestInThisSignal)
	{
		SignaledExtractions.Add(Entry.Key, Entry.Value);
	}
}

void AExtendedControllerBase::LogSelectedUnitsMassTags()
{
	if (!LogSelectedTags)
	{
		return;
	}

	// Only log for the local human player. This runs in Tick() before the
	// IsLocalController() guard, so without this check it would also fire for
	// server-spawned AI controllers (which own their own HUDBase + SelectedUnits)
	// and for remote player-controller proxies. Note: AI PCs have no remote
	// NetConnection, so IsLocalController() returns true for them too - bIsAi is
	// what actually filters them out. Result otherwise: tags get logged even when
	// the local player has nothing selected.
	if (!IsLocalController() || bIsAi)
	{
		return;
	}

	if (UWorld* World = GetWorld())
	{
		const float CurrentTime = World->GetTimeSeconds();
		if (CurrentTime - LastDebugLogTime >= 1.f)
		{
			if (UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
			{
				const FMassEntityManager& EntityManager = MassSubsystem->GetEntityManager();
				const UEnum* UnitStateEnum = StaticEnum<UnitData::EState>();

				// The "true" selection is stored in HUDBase
				const TArray<AUnitBase*>& UnitsToLog = (HUDBase) ? HUDBase->SelectedUnits : SelectedUnits;

				for (AUnitBase* Unit : UnitsToLog)
				{
					if (Unit && Unit->MassActorBindingComponent)
					{
						FString UnitStateStr = UnitStateEnum ? UnitStateEnum->GetNameStringByValue(Unit->GetUnitState().GetValue()) : TEXT("Unknown");
						UE_LOG(LogTemp, Log, TEXT("Unit: %s | State: %s"), *Unit->Name, *UnitStateStr);

						FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetEntityHandle();
						if (Entity.IsValid() && EntityManager.IsEntityValid(Entity))
						{
							UE::Mass::Debug::LogEntityTags(Entity, EntityManager, this);

							const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntityUnsafe(Entity);
							const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
							const FMassArchetypeCompositionDescriptor& Fragments = Composition;

							FString FragLog = TEXT("Fragments:");
							bool bFound = false;
							if (Fragments.Contains<FMassAIStateFragment>()) { FragLog += TEXT(" AIState"); bFound = true; }
							if (Fragments.Contains<FMassAITargetFragment>()) { FragLog += TEXT(" AITarget"); bFound = true; }
							if (Fragments.Contains<FTransformFragment>()) { FragLog += TEXT(" Transform"); bFound = true; }
							if (Fragments.Contains<FMassCombatStatsFragment>()) { FragLog += TEXT(" CombatStats"); bFound = true; }
							if (Fragments.Contains<FMassAgentCharacteristicsFragment>()) { FragLog += TEXT(" AgentCharacteristics"); bFound = true; }
							if (Fragments.Contains<FMassMoveTargetFragment>()) { FragLog += TEXT(" MoveTarget"); bFound = true; }
							if (Fragments.Contains<FMassVelocityFragment>()) { FragLog += TEXT(" Velocity"); bFound = true; }
							if (Fragments.Contains<FMassActorFragment>()) { FragLog += TEXT(" Actor"); bFound = true; }
							if (Fragments.Contains<FMassNetworkIDFragment>()) { FragLog += TEXT(" NetworkID"); bFound = true; }

							if (!bFound) { FragLog += TEXT(" [None Found]"); }

							UE_LOG(LogTemp, Log, TEXT("Entity [%d:%d] %s"), Entity.Index, Entity.SerialNumber, *FragLog);
						}
						else
						{
							UE_LOG(LogTemp, Warning, TEXT("Unit %s has an invalid Mass Entity handle!"), *Unit->Name);
						}
					}
				}
				LastDebugLogTime = CurrentTime;
			}
		}
	}
}

void AExtendedControllerBase::UpdateExtractionSounds(float DeltaSeconds)
{
	if (!IsLocalController()) return;

	UWorld* World = GetWorld();
	if (!World) return;

	float CurrentSoundMultiplier = GetSoundMultiplier();
	const float CurrentTime = World->GetTimeSeconds();
	const float SignalTimeout = 0.5f; // Keep the sound for a bit longer than the signal interval

	// Now handle the audio components
	for (uint8 i = 0; i < (uint8)EResourceType::MAX; ++i)
	{
		EResourceType Type = (EResourceType)i;
		FExtractionAudioData* SignaledData = SignaledExtractions.Find(Type);
		UAudioComponent* AudioComp = ExtractionAudioComponents.FindRef(Type);

		// Check if we have recent signaled data
		bool bIsRecentlySignaled = SignaledData && (CurrentTime - SignaledData->LastSignalTime) < SignalTimeout;

		if (bIsRecentlySignaled && IsValid(SignaledData->WorkArea) && IsValid(SignaledData->WorkArea->ExtractionSound))
		{
			float FinalVolume = CurrentSoundMultiplier * SignaledData->Volume;
			AWorkArea* WorkArea = SignaledData->WorkArea;
			USoundBase* Sound = WorkArea->ExtractionSound;

			if (!IsValid(AudioComp))
			{
				AudioComp = UGameplayStatics::SpawnSound2D(this, Sound, 0.f, 1.f, 0.f, nullptr, false, true);
				if (AudioComp)
				{
					ExtractionAudioComponents.Add(Type, AudioComp);
					AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
				}
			}
			else
			{
				if (AudioComp->Sound != Sound)
				{
					AudioComp->FadeOut(WorkArea->ExtractionSoundFadeOutDuration, 0.f);
					AudioComp = UGameplayStatics::SpawnSound2D(this, Sound, 0.f, 1.f, 0.f, nullptr, false, true);
					if (AudioComp)
					{
						ExtractionAudioComponents.Add(Type, AudioComp);
						AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
					}
				}
				else if (!AudioComp->IsPlaying())
				{
					AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
				}
				else
				{
					AudioComp->SetVolumeMultiplier(FinalVolume);
				}
			}
		}
		else if (IsValid(AudioComp))
		{
			// If we don't have signaled data, fade out if playing and then remove from management
			if (AudioComp->IsPlaying())
			{
				AudioComp->FadeOut(1.0f, 0.f);
			}
			ExtractionAudioComponents.Remove(Type);
		}
	}

	// We don't empty SignaledExtractions here because it's used as a cache across frames 
	// until SignalTimeout is reached.
}

// Server RPC to mirror ability indicator overlap state from client to server
void AExtendedControllerBase::Server_SetIndicatorOverlap_Implementation(AAbilityIndicator* Indicator, bool bOverlapping)
{
	if (!Indicator)
	{
		return;
	}
	Indicator->IsOverlappedWithNoBuildZone = bOverlapping;
}

void AExtendedControllerBase::ProcessHeldAbilities()
{
	if (!IsLocalController() || HeldAbilityInputs.IsEmpty()) return;

	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityClasses = GetAbilityArrayByIndex();

	for (EGASAbilityInputID InputID : HeldAbilityInputs)
	{
		int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);

		if (AbilityClasses.IsValidIndex(AbilityIndex))
		{
			TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityClasses[AbilityIndex];
			if (AbilityClass && AbilityClass->GetDefaultObject<UGameplayAbilityBase>()->bExecuteOnPressed)
			{
				const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				bool bAnyUnitCanExecute = false;

				for (AUnitBase* Unit : SelectedUnits)
				{
					if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
					{
						// Check Cooldown and Queue status
						// [Queue-on-cooldown] UseAbilityQue means "let it be queued": neither an active cooldown
						// nor an already non-empty queue may block the press here, otherwise it never reaches
						// ActivateKeyboardAbilitiesOnMultipleUnits and the queue stays empty.
						const bool bQueueAllowed = AbilityCDO && AbilityCDO->UseAbilityQue
							&& GASUnit->GetQueuedAbilities().Num() < GASUnit->MaxAbilityQueueSize;
						if (bQueueAllowed || (!GASUnit->IsAbilityOnCooldownByClass(AbilityClass) && GASUnit->GetQueuedAbilities().Num() == 0))
						{
							// Check if unit is ready for a NEW activation request
							bool bThrottled = (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle);

							if (AbilityCDO->bIsContinuousAbility && GASUnit->IsAnyAbilityActive())
							{
								// If it's the SAME ability already running, don't restart it
								if (GASUnit->ActivatedAbilityInstance && GASUnit->ActivatedAbilityInstance->GetClass() == AbilityClass)
								{
									continue;
								}
							}
							
							if (AbilityCDO->UseAbilityQue || (!GASUnit->IsAnyAbilityActive() && !bThrottled))
							{
								bAnyUnitCanExecute = true;
								break;
							}
						}
					}
				}

				if (bAnyUnitCanExecute)
				{
					// ONLY trigger if the client-side validation passes
					ActivateKeyboardAbilitiesOnMultipleUnits(InputID);
				}
			}
		}
	}
}
