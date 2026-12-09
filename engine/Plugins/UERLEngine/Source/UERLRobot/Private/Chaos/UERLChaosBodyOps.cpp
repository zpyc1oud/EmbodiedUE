#include "Chaos/UERLChaosBodyOps.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/RigidParticles.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLGenericRobotAssetLoader.h"
#include "UERLPhysicsBackend.h"
#include "UERLSlotCollisionPlan.h"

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
	FPhysicsCommand::ExecuteRead(Component, Fn);
}

void ExecuteUERLChaosPhysicsRead(UWorld* World, TFunctionRef<void()> Fn)
{
	FPhysicsCommand::ExecuteRead(World ? World->GetPhysicsScene() : nullptr, Fn);
}

void RestoreUERLChaosBodySleepTypes(
	USkeletalMeshComponent& Component,
	TConstArrayView<TPair<FName, uint8>> SavedSleepTypes)
{
	for (const TPair<FName, uint8>& SleepType : SavedSleepTypes)
	{
		const FBodyInstance* Body = Component.GetBodyInstance(SleepType.Key);
		if (FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr)
		{
			Handle->GetGameThreadAPI().SetSleepType(static_cast<Chaos::ESleepType>(SleepType.Value));
		}
	}
}

void ConfigureUERLChaosBodyForControl(
	UWorld& World,
	FBodyInstance& Body,
	FName BodyName,
	bool bSaveClaimedSettings,
	TArray<TPair<FName, uint8>>& OutSavedSleepTypes,
	TArray<FUERLGenericRobotClaimedIterations>& OutSavedIterations)
{
	FPhysicsActorHandle Handle = Body.GetPhysicsActorHandle();
	checkf(Handle, TEXT("generic Robot body '%s' has no physics actor"), *BodyName.ToString());
	if (bSaveClaimedSettings)
	{
		OutSavedSleepTypes.Emplace(BodyName, static_cast<uint8>(Handle->GetGameThreadAPI().SleepType()));
	}
	auto& PhysicsBody = Handle->GetGameThreadAPI();
	const Chaos::EObjectStateType State = PhysicsBody.ObjectState();
	if (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping)
	{
		// A pending kinematic placement can overwrite the initial dynamic
		// pose when Chaos first consumes the actor updates. Publish a None
		// target without advancing the solver or changing kinematic bodies.
		PhysicsBody.SetKinematicTarget(Chaos::FKinematicTarget());
		if (bSaveClaimedSettings)
		{
			OutSavedIterations.Add({BodyName, Body.PositionSolverIterationCount,
				Body.VelocitySolverIterationCount, Body.ProjectionSolverIterationCount,
				Body.GetPositionSolverIterationCount() >= 0});
		}
		const auto* Evolution = World.GetPhysicsScene()->GetSolver()->GetEvolution();
		const bool bOverride = Body.GetPositionSolverIterationCount() >= 0;
		const int32 Position = bOverride ? Body.GetPositionSolverIterationCount() : Evolution->GetNumPositionIterations();
		const int32 Velocity = bOverride ? Body.GetVelocitySolverIterationCount() : Evolution->GetNumVelocityIterations();
		const int32 Projection = bOverride ? Body.GetProjectionSolverIterationCount() : Evolution->GetNumProjectionIterations();
		// Quantitative articulated support requires this solver accuracy.
		// Keep larger authored counts and preserve the projection count.
		Body.SetPositionSolverIterationCount(static_cast<uint8>(FMath::Clamp(Position, 32, 255)));
		Body.SetVelocitySolverIterationCount(static_cast<uint8>(FMath::Clamp(Velocity, 8, 255)));
		Body.SetProjectionSolverIterationCount(static_cast<uint8>(FMath::Clamp(Projection, 0, 255)));
		Body.SetOverrideIterationCounts(true);
	}
	PhysicsBody.SetSleepType(Chaos::ESleepType::NeverSleep);
}

bool ApplyUERLSlotCollisionProfileToBody(
	const FUERLSlotCollisionProfile& Profile,
	FBodyInstance& Body)
{
	checkf(Profile.IsValid(), TEXT("Slot collision profile is not compiled"));
	if (Profile.Scope() == EUERLEnvironmentCollisionScope::SlotIsolated)
	{
		return true;
	}
	FPhysicsActorHandle Handle = Body.GetPhysicsActorHandle();
	if (Handle == nullptr)
	{
		return false;
	}
	auto* BaseParticle = Handle->GetParticle_LowLevel();
	Chaos::FPBDRigidParticle* Particle = BaseParticle ? BaseParticle->CastToRigidParticle() : nullptr;
	if (Particle == nullptr)
	{
		return false;
	}
	Particle->SetCollisionGroup(Profile.CollisionGroup());
	return true;
}
