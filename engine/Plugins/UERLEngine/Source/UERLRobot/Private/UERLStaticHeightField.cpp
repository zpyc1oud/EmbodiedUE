#include "UERLStaticHeightField.h"
#include "UERLHeightFieldMath.h"

#include "Components/SceneComponent.h"

AUERLHeightFieldBaker::AUERLHeightFieldBaker()
{
	PrimaryActorTick.bCanEverTick = false;
	USceneComponent* Origin = CreateDefaultSubobject<USceneComponent>(TEXT("GridOrigin"));
	Origin->SetMobility(EComponentMobility::Static);
	SetRootComponent(Origin);
}

bool FUERLBakedHeightGrid::TryGetWorldHeightCm(FVector2D XY, double& OutZCm) const
{
	const int64 Count = int64(Cells.X) * Cells.Y;
	if (Cells.X <= 0 || Cells.Y <= 0 || Count != HeightsCm.Num()
		|| (Count + 7) / 8 != ValidBits.Num() || !(CellSizeCm > 0.0)
		|| !FMath::IsFinite(CellSizeCm) || OriginCm.ContainsNaN())
	{
		return false;
	}
	const double GX = (XY.X - OriginCm.X) / CellSizeCm;
	const double GY = (XY.Y - OriginCm.Y) / CellSizeCm;
	const int32 Index = UERLHeightFieldMath::CellIndex(GX, GY, Cells.X, Cells.Y);
	if (Index == INDEX_NONE)
	{
		return false;
	}
	if ((ValidBits[Index / 8] & (1u << (Index % 8))) == 0 || !FMath::IsFinite(HeightsCm[Index]))
	{
		return false;
	}
	OutZCm = OriginCm.Z + HeightsCm[Index];
	return true;
}


void AUERLHeightFieldBaker::BakeHeightField()
{
#if WITH_EDITOR
	FString Error;
	if (!Bake(Error)) { UE_LOG(LogTemp, Error, TEXT("Height field bake failed: %s"), *Error); }
#endif
}
