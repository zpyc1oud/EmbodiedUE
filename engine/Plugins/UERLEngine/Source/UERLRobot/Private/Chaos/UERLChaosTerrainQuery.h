#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsTypes.h"

class FUERLChaosSlotRegistry;
class UWorld;

/**
 * Execute batch SI terrain raycasts for bound slots, reusing lock-free
 * Chaos FImplicitObject targets for training slots and channel traces for deployment.
 */
bool ExecuteChaosTerrainQuery(
	UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
	FString& OutError);
