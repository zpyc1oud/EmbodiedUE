#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

class UWorld;

bool AdvanceUERLTestWorldChaosSubsteps(UWorld* World, int32 NumSubsteps, double DtSeconds, FString& OutError);

#endif
