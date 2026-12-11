#include "UERLTerrainInternal.h"

TSharedRef<IUERLSubTerrainGenerator> MakeBoxesSubTerrainGenerator()
{
	return UERLTerrainInternal::MakeSubTerrainGenerator(
		FName(TEXT("boxes")),
		&UERLTerrainInternal::ValidateBoxesParams,
		&UERLTerrainInternal::GenerateBoxesPatch);
}
