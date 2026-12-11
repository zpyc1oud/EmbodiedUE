#include "UERLTerrainInternal.h"

TSharedRef<IUERLSubTerrainGenerator> MakeHeightfieldSubTerrainGenerator()
{
	return UERLTerrainInternal::MakeSubTerrainGenerator(
		FName(TEXT("heightfield")),
		&UERLTerrainInternal::ValidateHeightfieldParams,
		&UERLTerrainInternal::GenerateHeightfieldPatch);
}
