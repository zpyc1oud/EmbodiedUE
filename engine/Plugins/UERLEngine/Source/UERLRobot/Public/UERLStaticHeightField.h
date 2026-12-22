#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "GameFramework/Actor.h"
#include "UERLStaticHeightField.generated.h"

class AStaticMeshActor;

USTRUCT()
struct UERLROBOT_API FUERLBakedHeightGrid
{
	GENERATED_BODY()

	// Axis-aligned in world XY. Origin is the lower corner of cell (0,0), not its centre.
	UPROPERTY() FVector OriginCm = FVector::ZeroVector;
	UPROPERTY() FIntPoint Cells = FIntPoint::ZeroValue;
	UPROPERTY() double CellSizeCm = 0.0;
	UPROPERTY() TArray<float> HeightsCm; // relative to OriginCm.Z
	UPROPERTY() TArray<uint8> ValidBits; // X varies first; holes have no value
	UPROPERTY() FString BakerPath;
	UPROPERTY() TArray<FString> Sources;

	bool TryGetWorldHeightCm(FVector2D WorldXYCm, double& OutZCm) const;
};

UCLASS(BlueprintType)
class UERLROBOT_API UUERLStaticHeightField : public UDataAsset
{
	GENERATED_BODY()
public:
	UPROPERTY() FUERLBakedHeightGrid Grid;
};

// One map-owned binding to a cooked data asset. Never ticks or queries collision in game.
UCLASS()
class UERLROBOT_API AUERLHeightFieldBaker : public AActor
{
	GENERATED_BODY()
public:
	AUERLHeightFieldBaker();

	UPROPERTY(EditInstanceOnly, Category="KineGen|Height Field") TObjectPtr<UUERLStaticHeightField> HeightField;

	// Snapshot of successfully baked actors; object references remap correctly in PIE and cooked levels.
	UPROPERTY() TArray<TObjectPtr<AStaticMeshActor>> BakedGroundSources;

#if WITH_EDITORONLY_DATA
	// For terrain with stacked solid steps, never for traversable underpasses.
	UPROPERTY(EditInstanceOnly, Category="KineGen|Height Field") bool bUseTopSurface = false;
	UPROPERTY(EditInstanceOnly, Category="KineGen|Height Field") TArray<TObjectPtr<AStaticMeshActor>> GroundSources;
	UPROPERTY(EditInstanceOnly, Category="KineGen|Height Field") FIntPoint Cells = FIntPoint(80, 80);
	UPROPERTY(EditInstanceOnly, Category="KineGen|Height Field", meta=(ClampMin="0.001")) double CellSizeCm = 5.0;
#endif
	UFUNCTION(CallInEditor, Category="KineGen|Height Field") void BakeHeightField();
#if WITH_EDITOR
	bool Bake(FString& OutError);
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
private:
	bool BuildGrid(FUERLBakedHeightGrid& OutGrid, FString& OutError) const;
#endif
};
