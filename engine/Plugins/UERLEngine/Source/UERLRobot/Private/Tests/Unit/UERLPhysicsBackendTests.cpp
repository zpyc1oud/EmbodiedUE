#include "Misc/AutomationTest.h"

#include "Chaos/UERLChaosTestStepHelper.h"
#include "UERLBoundRobotBatch.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicsBackendContractTest,
	"UERL.Unit.Robot.PhysicsBackend.Contract",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicsBackendContractTest::RunTest(const FString& Parameters)
{
	const FUERLSolverIterationSpec DefaultIters;
	TestTrue(
		TEXT("Default position iteration floor is at least 32"),
		DefaultIters.MinPositionIterations >= 32);
	TestTrue(
		TEXT("Default velocity iteration floor is at least 8"),
		DefaultIters.MinVelocityIterations >= 8);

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

	FUERLBoundRobotBatch ChaosBatch(nullptr);
	TestFalse(TEXT("Unbound FUERLBoundRobotBatch reports IsBound() == false"), ChaosBatch.IsBound());
	TestEqual(TEXT("Unbound FUERLBoundRobotBatch state buffer starts empty"), ChaosBatch.LatestFrame().State.NumSlots, 0);
	TestEqual(TEXT("Unbound FUERLBoundRobotBatch contacts buffer starts empty"), ChaosBatch.LatestFrame().Contacts.NumSlots, 0);

	FString Error;
	FUERLCompiledRobotModel EmptyModel;
	if (UWorld* NullWorld = nullptr)
	{
		ChaosBatch.Bind(*NullWorld, EmptyModel, {}, Error);
	}

	Error.Reset();
	TestFalse(
		TEXT("Unbound Chaos batch rejects UpdateModel cleanly"),
		ChaosBatch.UpdateModel(EUERLPhysicsModelFlags::Solver, EmptyModel, Error));
	TestFalse(TEXT("UpdateModel failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TArray<float> DummyTargets;
	TestFalse(
		TEXT("Unbound Chaos batch rejects WriteTargets cleanly"),
		ChaosBatch.WriteTargets(DummyTargets, {}, Error));
	TestFalse(TEXT("WriteTargets failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TArray<float> DummyTorqueScales;
	TestFalse(
		TEXT("Unbound Chaos batch rejects SetTorqueScales cleanly"),
		ChaosBatch.SetTorqueScales(DummyTorqueScales, {}, Error));
	TestFalse(TEXT("SetTorqueScales failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	const int32 ImpulseSlots[1] = { 0 };
	const FVector ImpulseDeltas[1] = { FVector(1.0, 0.0, 0.0) };
	TestFalse(
		TEXT("Unbound Chaos batch rejects ApplyRootDeltaVelocity cleanly"),
		ChaosBatch.ApplyRootDeltaVelocity(ImpulseSlots, ImpulseDeltas, Error));
	TestFalse(TEXT("ApplyRootDeltaVelocity failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	const float StaticFrics[1] = { 0.8f };
	const float DynFrics[1] = { 0.6f };
	TestFalse(
		TEXT("Unbound Chaos batch rejects SetSlotFriction cleanly"),
		ChaosBatch.SetSlotFriction(ImpulseSlots, StaticFrics, DynFrics, Error));
	TestFalse(TEXT("SetSlotFriction failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLSlotResetBatch ResetBatch;
	TestFalse(
		TEXT("Null-world Chaos batch rejects ResetSlots cleanly"),
		ChaosBatch.ResetSlots(ResetBatch, Error));
	TestFalse(TEXT("ResetSlots failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestFalse(
		TEXT("Null-world Chaos test stepper rejects null World cleanly"),
		AdvanceUERLTestWorldChaosSubsteps(nullptr, 1, 0.005, Error));
	TestFalse(TEXT("Chaos test stepper failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestTrue(
		TEXT("Chaos test stepper with zero substeps is a no-op"),
		AdvanceUERLTestWorldChaosSubsteps(nullptr, 0, 0.005, Error));

	Error.Reset();
	TestFalse(
		TEXT("Null-world Chaos batch rejects CaptureState cleanly"),
		ChaosBatch.CaptureState({0}, Error));
	TestFalse(TEXT("CaptureState failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	TestFalse(
		TEXT("Null-world Chaos batch rejects SampleContacts cleanly"),
		ChaosBatch.SampleContacts({0}, 0.005, Error));
	TestFalse(TEXT("SampleContacts failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLTerrainQueryBatchRequest TerrainReq;
	FUERLTerrainQueryBatchResult TerrainRes;
	TestFalse(
		TEXT("Null-world Chaos batch rejects QueryBatchTerrain cleanly"),
		ChaosBatch.QueryBatchTerrain(TerrainReq, TerrainRes, Error));
	TestFalse(TEXT("QueryBatchTerrain failure populates OutError"), Error.IsEmpty());

	Error.Reset();
	FUERLSolverClockSnapshot Clock;
	TestFalse(
		TEXT("Null-world Chaos batch rejects ReadStepClock cleanly"),
		ChaosBatch.ReadStepClock(Clock, Error));
	TestFalse(TEXT("ReadStepClock failure populates OutError"), Error.IsEmpty());

	ChaosBatch.Unbind();
	AddInfo(TEXT("[VERIFY] FUERLBoundRobotBatch contract, default iteration floor, and Chaos unbound error handling verified"));
	return true;
}

#endif
