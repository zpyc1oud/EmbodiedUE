#include "UERLWorkerChaosStepper.h"

#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

namespace
{
	Chaos::FPhysicsSolver* ResolveWorkerChaosSolver(UWorld* World)
	{
		FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
		return Scene ? Scene->GetSolver() : nullptr;
	}
}

bool HasUERLWorkerChaosSolver(UWorld* World)
{
	return ResolveWorkerChaosSolver(World) != nullptr;
}

bool AdvanceUERLWorkerWorldSubsteps(
	UWorld* World,
	int32 NumSubsteps,
	double DtSeconds,
	FString& OutError)
{
	if (NumSubsteps <= 0)
	{
		OutError.Reset();
		return true;
	}
	if (!FMath::IsFinite(DtSeconds) || DtSeconds <= 0.0)
	{
		OutError = TEXT("Chaos stepper requires a positive finite DtSeconds");
		return false;
	}
	Chaos::FPhysicsSolver* Solver = ResolveWorkerChaosSolver(World);
	if (!Solver)
	{
		OutError = TEXT("Chaos stepper has no active solver");
		return false;
	}
	const Chaos::FReal StepDt = static_cast<Chaos::FReal>(static_cast<float>(DtSeconds));
	for (int32 Substep = 0; Substep < NumSubsteps; ++Substep)
	{
		Solver->AdvanceAndDispatch_External(StepDt);
	}
	OutError.Reset();
	return true;
}
