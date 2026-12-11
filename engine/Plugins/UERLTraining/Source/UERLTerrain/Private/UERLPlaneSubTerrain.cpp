#include "UERLTerrainInternal.h"

TSharedRef<IUERLSubTerrainGenerator> MakePlaneSubTerrainGenerator()
{
	return UERLTerrainInternal::MakeSubTerrainGenerator(
		FName(TEXT("plane")),
		&UERLTerrainInternal::ValidatePlaneParams,
		&UERLTerrainInternal::GeneratePlanePatch);
}
