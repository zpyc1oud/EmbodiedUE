#pragma once

#include "CoreMinimal.h"

class USkeletalMeshComponent;
class UWorld;
struct FBodyInstance;
struct FUERLGenericRobotClaimedIterations;

/**
 * Confined Chaos body-state helpers (sleep type, kinematic target clearing,
 * and solver iteration floor enforcement) used by UERLGenericRobotAssetLoader.
 */
void RestoreUERLChaosBodySleepTypes(
	USkeletalMeshComponent& Component,
	TConstArrayView<TPair<FName, uint8>> SavedSleepTypes);

void ConfigureUERLChaosBodyForControl(
	UWorld& World,
	FBodyInstance& Body,
	FName BodyName,
	bool bSaveClaimedSettings,
	TArray<TPair<FName, uint8>>& OutSavedSleepTypes,
	TArray<FUERLGenericRobotClaimedIterations>& OutSavedIterations);
