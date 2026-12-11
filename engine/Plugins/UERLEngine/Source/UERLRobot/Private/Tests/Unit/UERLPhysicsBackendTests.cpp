#include "Misc/AutomationTest.h"

#include "UERLPhysicsBackend.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicsBackendContractTest,
	"UERL.Unit.Robot.PhysicsBackend.Contract",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicsBackendContractTest::RunTest(const FString& Parameters)
{
	// 1. Default solver iteration floor must preserve (32, 8) convergence guarantees.
	const FUERLSolverIterationSpec DefaultIters;
	TestTrue(
		TEXT("Default position iteration floor is at least 32"),
		DefaultIters.MinPositionIterations >= 32);
	TestTrue(
		TEXT("Default velocity iteration floor is at least 8"),
		DefaultIters.MinVelocityIterations >= 8);

	// 2. Orthogonal collision isolation modes distinguish authored preservation from shared/isolated training.
	FUERLCollisionIsolation Preserved;
	Preserved.Mode = EUERLCollisionIsolationMode::PreserveAuthored;
	FUERLCollisionIsolation Shared;
	Shared.Mode = EUERLCollisionIsolationMode::SharedWorldGroup;
	Shared.CollisionGroup = 2;
	FUERLCollisionIsolation Isolated;
	Isolated.Mode = EUERLCollisionIsolationMode::SlotIsolatedChannel;
	Isolated.Channel = ECC_GameTraceChannel1;
	TestTrue(TEXT("PreserveAuthored mode is distinct from SharedWorldGroup"), Preserved.Mode != Shared.Mode);
	TestTrue(TEXT("SlotIsolatedChannel mode is distinct from SharedWorldGroup"), Isolated.Mode != Shared.Mode);

	// 3. FUERLPhysicsState idempotent Resize preserves previously written slot entries.
	FUERLPhysicsState State;
	State.Resize(2, 2, 1);
	State.BodyPosMeters[State.BodyOffset(1, 0)] = FVector(1.5, 2.5, 0.5);
	State.JointPos[State.JointOffset(1, 0)] = 0.75f;
	State.Resize(2, 2, 1);
	TestTrue(
		TEXT("Idempotent FUERLPhysicsState::Resize preserves Slot 1 body position"),
		State.BodyPosMeters[State.BodyOffset(1, 0)].Equals(FVector(1.5, 2.5, 0.5), 1.0e-6));
	TestTrue(
		TEXT("Idempotent FUERLPhysicsState::Resize preserves Slot 1 joint position"),
		FMath::IsNearlyEqual(State.JointPos[State.JointOffset(1, 0)], 0.75f, 1.0e-6f));

	// 4. Null-world / unbound Chaos backend fails every operation cleanly without crashing.
	TUniquePtr<IUERLPhysicsBackend> ChaosBackend = CreateUERLChaosPhysicsBackend(nullptr);
	TestTrue(TEXT("CreateUERLChaosPhysicsBackend returns a valid instance"), ChaosBackend.IsValid());
	if (!ChaosBackend.IsValid())
	{
		return false;
	}

	FString Error;
	FUERLPhysicsModel EmptyModel;
	TestFalse(
		TEXT("Null-world Chaos backend rejects BindSlots cleanly"),
		ChaosBackend->BindSlots(EmptyModel, {}, Error));
	TestFalse(TEXT("BindSlots failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestFalse(
		TEXT("Unbound Chaos backend rejects NotifyModelChanged cleanly"),
		ChaosBackend->NotifyModelChanged(EUERLPhysicsModelFlags::Solver, EmptyModel, Error));
	TestFalse(TEXT("NotifyModelChanged failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLPhysicsControl Control;
	TestFalse(
		TEXT("Unbound Chaos backend rejects WriteControl cleanly"),
		ChaosBackend->WriteControl(Control, Error));
	TestFalse(TEXT("WriteControl failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	const int32 ImpulseSlots[1] = { 0 };
	const FVector ImpulseDeltas[1] = { FVector(1.0, 0.0, 0.0) };
	TestFalse(
		TEXT("Unbound Chaos backend rejects ApplyRootImpulses cleanly"),
		ChaosBackend->ApplyRootImpulses(ImpulseSlots, ImpulseDeltas, Error));
	TestFalse(TEXT("ApplyRootImpulses failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	const float StaticFrics[1] = { 0.8f };
	const float DynFrics[1] = { 0.6f };
	TestFalse(
		TEXT("Unbound Chaos backend rejects SetSlotFriction cleanly"),
		ChaosBackend->SetSlotFriction(ImpulseSlots, StaticFrics, DynFrics, Error));
	TestFalse(TEXT("SetSlotFriction failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLSlotResetBatch ResetBatch;
	TestFalse(
		TEXT("Null-world Chaos backend rejects ResetSlots cleanly"),
		ChaosBackend->ResetSlots(ResetBatch, Error));
	TestFalse(TEXT("ResetSlots failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestFalse(
		TEXT("Null-world Chaos backend rejects StepSubsteps cleanly"),
		ChaosBackend->StepSubsteps(1, 0.005, Error));
	TestFalse(TEXT("StepSubsteps failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestTrue(
		TEXT("StepSubsteps with zero substeps is a no-op"),
		ChaosBackend->StepSubsteps(0, 0.005, Error));

	Error.Reset();
	FUERLPhysicsState OutState;
	TestFalse(
		TEXT("Null-world Chaos backend rejects ReadBatchState cleanly"),
		ChaosBackend->ReadBatchState({0}, OutState, Error));
	TestFalse(TEXT("ReadBatchState failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLPhysicsContacts OutContacts;
	TestFalse(
		TEXT("Null-world Chaos backend rejects ReadBatchContacts cleanly"),
		ChaosBackend->ReadBatchContacts({0}, 0.005, OutContacts, Error));
	TestFalse(TEXT("ReadBatchContacts failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLTerrainQueryBatchRequest TerrainReq;
	FUERLTerrainQueryBatchResult TerrainRes;
	TestFalse(
		TEXT("Null-world Chaos backend rejects QueryBatchTerrain cleanly"),
		ChaosBackend->QueryBatchTerrain(TerrainReq, TerrainRes, Error));
	TestFalse(TEXT("QueryBatchTerrain failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLSolverClockSnapshot Clock;
	TestFalse(
		TEXT("Null-world Chaos backend rejects ReadStepClock cleanly"),
		ChaosBackend->ReadStepClock(Clock, Error));
	TestFalse(TEXT("ReadStepClock failure populates OutError"), Error.IsEmpty());

	ChaosBackend->UnbindSlots();
	AddInfo(TEXT("[VERIFY] IUERLPhysicsBackend contract, default iteration floor, and Chaos unbound error handling verified"));
	return true;
}

#endif
