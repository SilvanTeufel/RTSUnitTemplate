// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "Components/PostProcessComponent.h"
#include "GameFramework/Actor.h"
#include "FogActor.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API AFogActor : public AActor
{
	GENERATED_BODY()
	
public:	
	AFogActor();

protected:
	virtual void BeginPlay() override;

public:	
	virtual void Tick(float DeltaTime) override;

	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 TeamId = -1;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "FogOfWar")
	UPostProcessComponent* PostProcessComponent;
	
	//UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	//UStaticMeshComponent* FogMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMaterialInterface* FogMaterial;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void InitFogMaskTexture();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void InitializeFogPostProcess();

	UFUNCTION()
	void RetryInitializeFogPostProcess();
	//UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	//void ApplyFogMaskToMesh(UStaticMeshComponent* MeshComponent, UMaterialInterface* BaseMaterial, int32 MaterialIndex);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetFogBounds(const FVector2D& Min, const FVector2D& Max);

	/**
	 * For a map whose size is only known at match start (procedural map): the fog covers +-NewFogSize*50 uu with a
	 * mask of NewTexSize pixels. The mask starts black again and the post process gets the new bounds. Local - call
	 * it on every machine (before or after BeginPlay).
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ResizeFog(int32 NewFogSize, int32 NewTexSize);

	/**
	 * Is this world position inside the LOCAL alliance's current vision?
	 *
	 * UpdateFogMaskWithCircles_Local clears the mask and redraws it from scratch on every update,
	 * so what it holds is live vision, never explored memory - exactly what an actor needs to
	 * decide whether it may be drawn this moment.
	 *
	 * Returns TRUE whenever the answer is unknown (no mask built yet, position outside the fog
	 * bounds). An unknown answer must not hide anything: a dedicated server or a half-initialised
	 * client would otherwise blank out the whole map.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	bool IsWorldPositionRevealed(const FVector& WorldPosition) const;

	/**
	 * The fog that hides things of OwnerTeamId from the local viewer on this machine, or null when nothing is
	 * hidden: dedicated server, no local player, team not known yet, spectator, own team or an ally, level
	 * without fog. Cache keeps the found actor between calls (per caller).
	 */
	static AFogActor* FindMaskingFogFor(const UWorld* World, int32 OwnerTeamId, TWeakObjectPtr<AFogActor>& Cache);
	
	UFUNCTION(NetMulticast, Unreliable, Category = RTSUnitTemplate)
	void Multicast_UpdateFogMaskWithCircles(
		const TArray<FVector_NetQuantize>& Positions,
		const TArray<float>&              WorldRadii,
		const TArray<uint8>&              UnitTeamIds);

	// Local (non-replicated) fog update for client-side execution
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateFogMaskWithCircles_Local(
		const TArray<FVector_NetQuantize>& Positions,
		const TArray<float>&              WorldRadii,
		const TArray<uint8>&              UnitTeamIds);
	//void Multicast_UpdateFogMaskWithCircles(const TArray<FMassEntityHandle>& Entities);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 FogSize = 200.f;
	
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector2D FogMinBounds = FVector2D(-FogSize*50, -FogSize*50);

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector2D FogMaxBounds = FVector2D(FogSize*50, FogSize*50);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 FogTexSize = 0.25*1024;

	/**
	 * For maps without an opaque ground (space, transparent landscape): the fog post process reads
	 * the fog mask at the scene depth, and background pixels are "infinitely" far away - they then
	 * sample the clamped border texels and paint huge bright/dark wedges across the sky. On = such
	 * pixels are cut at the horizontal plane GroundPlaneZ, so the sky shows the fog of the ground
	 * below it. Off = unchanged (material parameter GroundPlaneZ stays far below every map).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bUseFogGroundPlane = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (EditCondition = "bUseFogGroundPlane"))
	float FogGroundPlaneZ = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 CircleRadius = 32;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float FogUpdateRate = 0.1f;

	/**
	 * Solange gesetzt, ignoriert dieser Nebelaktor die Speisung aus den lebenden Einheiten.
	 *
	 * Gebraucht wird das von der Wiedergabe: dort wird die Maske aus der Aufnahme gezeichnet. Laeuft
	 * daneben noch eine Partie - was nach "Aufgeben" und anschliessendem "Replay ansehen" der Fall
	 * ist -, dann schreibt UUnitSightProcessor ueber ACustomControllerBase::UpdateFogMaskWithCircles
	 * weiter in DIESELBE Maske. Zwei Schreiber mit unterschiedlichem Inhalt, zehnmal je Sekunde:
	 * genau das war das gemeldete Flackern des Post-Process. Ueber den Replay-Browser trat es nicht
	 * auf, weil dort beim Start der Wiedergabe noch keine Einheiten leben.
	 *
	 * Bewusst eine schlichte Flagge und keine Abhaengigkeit zum ReplayModule: RTSUnitTemplate darf
	 * das Replay nicht kennen. Wer die Maske selbst fuellt, setzt die Flagge und raeumt sie wieder ab.
	 */
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExternalFogSource = false;
private:
	FTimerHandle FogUpdateTimerHandle;
	
	//UFUNCTION(NetMulticast, Unreliable, Category = RTSUnitTemplate)
	//void Multicast_ApplyFogMask(); // Helper to get controller and call ApplyFogMaskToMesh

	UPROPERTY(VisibleAnywhere, Category = RTSUnitTemplate)
	UTexture2D* FogMaskTexture;

	UPROPERTY(VisibleAnywhere, Category = RTSUnitTemplate)
	TArray<FColor> FogPixels;

	UFUNCTION()
	void OnTeamIdChanged(int32 NewTeamId);

	UPROPERTY()
	UMaterialInstanceDynamic* FogMID;

	int32 InitPPAttempts = 0; // retry counter for PP init on clients
	
};