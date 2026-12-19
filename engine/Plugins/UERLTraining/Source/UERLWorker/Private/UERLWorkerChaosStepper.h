#pragma once

#include "CoreMinimal.h"

class UWorld;

bool HasUERLWorkerChaosSolver(UWorld* World);
bool AdvanceUERLWorkerWorldSubsteps(UWorld* World, int32 NumSubsteps, double DtSeconds, FString& OutError);
