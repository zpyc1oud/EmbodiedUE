#pragma once

#include "CoreMinimal.h"
#include "UERLProvider.h"
#include "UERLTerrainAtlas.h"
#include "UERLTerrainTypes.h"

class AActor;
class UWorld;

class UERLWORKER_API FUERLTerrainGenerator
{
public:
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

	bool Generate(
		UWorld& World,
		const FUERLTerrainConfig& Config,
		TArray<FUERLSlotContext>& SlotContexts,
		FString& OutError);
	bool GenerateShared(
		UWorld& World,
		const FUERLTerrainConfig& Config,
		TArray<FUERLSlotContext>& SlotContexts,
		FString& OutError);

	void Destroy();

	bool TryGetSample(int32 Level, int32 SlotId, FUERLTerrainSpawnSample& OutSample) const;

	const TArray<FUERLTerrainTierPlan>& TierPlans() const { return Plans; }

private:
	bool SpawnPlans(
		UWorld& World,
		const TArray<FUERLTerrainTierPlan>& InPlans,
		TArray<FUERLSlotContext>& SlotContexts,
		FString& OutError);
	bool SpawnSharedPlans(
		UWorld& World,
		const TArray<FUERLTerrainTierPlan>& InPlans,
		TArray<FUERLSlotContext>& SlotContexts,
		FString& OutError);

	TArray<TWeakObjectPtr<AActor>> TerrainActors;
	TArray<FUERLTerrainTierPlan> Plans;
	bool bPhysicsCollision = true;
};
