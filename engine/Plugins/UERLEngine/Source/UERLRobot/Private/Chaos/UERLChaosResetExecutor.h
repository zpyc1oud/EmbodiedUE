#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsTypes.h"

class FUERLChaosSlotRegistry;
class UWorld;

/**
 * Atomically validate and apply one multi-slot physics reset batch
 * (teleports bodies, writes SI velocities, resets drive caches and contact ages).
 */
bool ExecuteChaosResetSlots(
	UWorld& World,
	FUERLChaosSlotRegistry& Registry,
	const FUERLSlotResetBatch& Batch,
	FString& OutError);
