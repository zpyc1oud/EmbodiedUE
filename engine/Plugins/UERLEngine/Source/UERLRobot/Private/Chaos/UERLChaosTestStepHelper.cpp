#include "Chaos/UERLChaosTestStepHelper.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

bool AdvanceUERLTestWorldChaosSubsteps(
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
		OutError = TEXT("Chaos test stepper requires a positive finite DtSeconds");
		return false;
	}
	FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
	if (!Solver)
	{
		OutError = TEXT("Chaos test stepper has no active solver");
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

#endif
