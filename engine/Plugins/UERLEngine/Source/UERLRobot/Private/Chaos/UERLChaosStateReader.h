#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsTypes.h"

class FUERLChaosSlotRegistry;
class UWorld;

/**
 * Batch-read SI body/joint state and atomic solver clock for SlotIndices
 * under a single Chaos physics read lock.
 */
bool ReadChaosBatchState(
	const UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	TConstArrayView<int32> SlotIndices,
	FUERLPhysicsState& OutState,
	FString& OutError);

/**
 * Batch-read 3D SI contact forces, weighted normals, ground support flags,
 * and continuous contact ages under a single Chaos physics read lock.
 */
bool ReadChaosBatchContacts(
	const UWorld& World,
	FUERLChaosSlotRegistry& Registry,
	TConstArrayView<int32> SlotIndices,
	double SolverStepSeconds,
	FUERLPhysicsContacts& OutContacts,
	FString& OutError);
