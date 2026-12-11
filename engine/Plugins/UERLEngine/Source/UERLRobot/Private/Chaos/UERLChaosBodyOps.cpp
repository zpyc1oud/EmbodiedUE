#include "Chaos/UERLChaosBodyOps.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"

FBodyInstance* FindUERLChaosBody(USkeletalMeshComponent* Component, FName BodyName)
{
	return Component ? Component->GetBodyInstance(BodyName) : nullptr;
}

void SetUERLChaosAllBodiesSimulatePhysics(USkeletalMeshComponent& Component, bool bSimulate)
{
	Component.SetAllBodiesSimulatePhysics(bSimulate);
}

void SetUERLChaosAllBodiesPhysicsBlendWeight(USkeletalMeshComponent& Component, float Weight)
{
	Component.SetAllBodiesPhysicsBlendWeight(Weight);
}

void ExecuteUERLChaosPhysicsRead(USkeletalMeshComponent* Component, TFunctionRef<void()> Fn)
{
	ExecuteUERLChaosPhysicsRead(Component ? Component->GetWorld() : nullptr, Fn);
}

void ExecuteUERLChaosPhysicsRead(UWorld* World, TFunctionRef<void()> Fn)
{
	FPhysicsCommand::ExecuteRead(World ? World->GetPhysicsScene() : nullptr, Fn);
}
