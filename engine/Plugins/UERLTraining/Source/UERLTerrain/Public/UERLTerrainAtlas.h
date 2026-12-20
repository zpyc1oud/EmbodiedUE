#pragma once

#include "CoreMinimal.h"
#include "UERLTerrainTypes.h"

class UERLTERRAIN_API FUERLTerrainAtlas
{
public:
	static double Difficulty(int32 Level, int32 NumLevels);

	static bool ResolveOrigin(
		const FUERLTerrainConfig& Config,
		int32 Level,
		int32 Column,
		FVector& OutOriginMeters,
		FString& OutError);

	static bool BuildPlan(
		const FUERLTerrainConfig& Config,
		const TArray<FVector>& SlotOrigins,
		TArray<FUERLTerrainTierPlan>& OutPlans,
		FString& OutError);

	static bool BuildSharedPlan(
		const FUERLTerrainConfig& Config,
		const TArray<FVector>& SlotOrigins,
		TArray<FUERLTerrainTierPlan>& OutPlans,
		FString& OutError);
};
