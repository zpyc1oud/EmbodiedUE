#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class USkeletalMeshComponent;
class UWorld;
struct FBodyInstance;

/**
 * Confined Chaos body-state and physics-lock helpers used by UERLRobot/Private
 * so all direct Chaos::, FPhysicsCommand, GetBodyInstance, and SetAllBodies*
 * calls stay strictly under UERLRobot/Private/Chaos/.
 */
FBodyInstance* FindUERLChaosBody(USkeletalMeshComponent* Component, FName BodyName = NAME_None);

void SetUERLChaosAllBodiesSimulatePhysics(USkeletalMeshComponent& Component, bool bSimulate);

void SetUERLChaosAllBodiesPhysicsBlendWeight(USkeletalMeshComponent& Component, float Weight);

void ExecuteUERLChaosPhysicsRead(USkeletalMeshComponent* Component, TFunctionRef<void()> Fn);

void ExecuteUERLChaosPhysicsRead(UWorld* World, TFunctionRef<void()> Fn);
