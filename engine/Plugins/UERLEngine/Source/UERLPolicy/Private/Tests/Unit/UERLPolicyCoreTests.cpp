#include <limits>
#include "Misc/AutomationTest.h"
#include "UERLPolicyCore.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreBlendRampTest,
	"UERL.Unit.Policy.Core.BlendRamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreBlendRampTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FUERLScalarBlendRamp Ramp;
	Ramp.BeginBlendIn(1.0f, 0.5f);
	TestTrue(TEXT("Blend-in starts at 0"), FMath::IsNearlyZero(Ramp.Value()));
	TestTrue(TEXT("Blend-in is active"), Ramp.IsBlending());

	Ramp.Advance(0.25f);
	TestTrue(TEXT("Halfway smoothstep equals 0.5"), FMath::IsNearlyEqual(Ramp.Value(), 0.5f, 1e-4f));

	Ramp.Advance(0.25f);
	TestTrue(TEXT("Completed blend-in reaches 1.0"), FMath::IsNearlyEqual(Ramp.Value(), 1.0f, 1e-5f));
	TestFalse(TEXT("Completed blend-in stops blending"), Ramp.IsBlending());

	Ramp.SetTarget(5.0f, 0.0f, 0.0f, 2.0f);
	TestTrue(TEXT("Out-of-range target clamps to 2.0"), FMath::IsNearlyEqual(Ramp.Value(), 2.0f, 1e-5f));

	Ramp.SyncExternalProperty(0.25f, 0.0f, 2.0f);
	TestTrue(TEXT("External property change snaps ramp"), FMath::IsNearlyEqual(Ramp.Value(), 0.25f, 1e-5f));

	// Non-write-back caller: external property stays at target across frames during a blend.
	FUERLScalarBlendRamp NonWriteBackRamp;
	const float ExternalTarget = 1.0f;
	NonWriteBackRamp.BeginBlendIn(ExternalTarget, 0.4f);
	NonWriteBackRamp.SyncExternalProperty(ExternalTarget, 0.0f, 1.0f);
	NonWriteBackRamp.Advance(0.2f);
	TestTrue(TEXT("Non-write-back frame 1 reaches 0.5"), FMath::IsNearlyEqual(NonWriteBackRamp.Value(), 0.5f, 1e-4f));
	TestTrue(TEXT("Non-write-back frame 1 still blending"), NonWriteBackRamp.IsBlending());

	NonWriteBackRamp.SyncExternalProperty(ExternalTarget, 0.0f, 1.0f);
	TestTrue(TEXT("Non-write-back frame 2 sync does not snap"), FMath::IsNearlyEqual(NonWriteBackRamp.Value(), 0.5f, 1e-4f));
	NonWriteBackRamp.Advance(0.2f);
	TestTrue(TEXT("Non-write-back frame 2 completes to 1.0"), FMath::IsNearlyEqual(NonWriteBackRamp.Value(), 1.0f, 1e-5f));
	TestFalse(TEXT("Non-write-back frame 2 finishes blending"), NonWriteBackRamp.IsBlending());

	// Write-back caller (mirrors UERLRobotMovementComponent / UERLPhysicalControlComponent):
	// caller writes CurrentValue back to the external property each frame.
	FUERLScalarBlendRamp WriteBackRamp;
	float ComponentProperty = 1.0f;
	WriteBackRamp.BeginBlendIn(ComponentProperty, 0.4f);
	WriteBackRamp.SyncExternalProperty(ComponentProperty, 0.0f, 1.0f);
	WriteBackRamp.Advance(0.2f);
	ComponentProperty = WriteBackRamp.Value();
	TestTrue(TEXT("Write-back frame 1 reaches 0.5"), FMath::IsNearlyEqual(ComponentProperty, 0.5f, 1e-4f));

	WriteBackRamp.SyncExternalProperty(ComponentProperty, 0.0f, 1.0f);
	TestTrue(TEXT("Write-back frame 2 sync preserves active blend"), WriteBackRamp.IsBlending());
	WriteBackRamp.Advance(0.2f);
	TestTrue(TEXT("Write-back frame 2 completes to 1.0"), FMath::IsNearlyEqual(WriteBackRamp.Value(), 1.0f, 1e-5f));

	// Mid-ramp external edit by user still snaps cleanly.
	FUERLScalarBlendRamp OverrideRamp;
	OverrideRamp.BeginBlendIn(1.0f, 0.4f);
	OverrideRamp.Advance(0.1f);
	OverrideRamp.SyncExternalProperty(0.75f, 0.0f, 1.0f);
	TestTrue(TEXT("Mid-ramp external edit snaps to 0.75"), FMath::IsNearlyEqual(OverrideRamp.Value(), 0.75f, 1e-5f));
	TestFalse(TEXT("Mid-ramp external edit stops blending"), OverrideRamp.IsBlending());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreCommandTimeoutTest,
	"UERL.Unit.Policy.Core.CommandTimeout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreCommandTimeoutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FUERLCommandTimeoutTracker Tracker;
	Tracker.TouchChannel(TEXT("velocity"));

	TestEqual(TEXT("Disabled timeout produces no expirations"), Tracker.Advance(1.0, 0.0f).Num(), 0);
	Tracker.ResetAges();

	const TArray<TPair<FName, double>> Before = Tracker.Advance(0.25, 0.5f);
	TestEqual(TEXT("Before timeout produces no expirations"), Before.Num(), 0);

	const TArray<TPair<FName, double>> First = Tracker.Advance(0.30, 0.5f);
	TestEqual(TEXT("Crossing timeout fires once"), First.Num(), 1);
	TestTrue(TEXT("Channel marked timed out"), Tracker.IsTimedOut(TEXT("velocity")));

	const TArray<TPair<FName, double>> Repeat = Tracker.Advance(0.50, 0.5f);
	TestEqual(TEXT("One-shot timeout does not re-fire without touch"), Repeat.Num(), 0);

	Tracker.TouchChannel(TEXT("velocity"));
	TestFalse(TEXT("Touch clears timed out flag"), Tracker.IsTimedOut(TEXT("velocity")));
	TestEqual(TEXT("Touch resets channel age"), Tracker.GetAge(TEXT("velocity")), 0.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreStepAccumulatorTest,
	"UERL.Unit.Policy.Core.StepAccumulator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreStepAccumulatorTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FUERLControlStepAccumulator Acc;
	Acc.SetBaseline(10, 0.10);

	// Bootstrap always steps at MinimumWindow without overrun.
	const FUERLControlStepAccumulator::FStepDecision Boot = Acc.EvaluateStep(true, 0.02, 0.04);
	TestTrue(TEXT("Bootstrap forces step"), Boot.bShouldStep);
	TestEqual(TEXT("Bootstrap uses MinimumWindow"), Boot.ObservationSeconds, 0.02);
	TestFalse(TEXT("Bootstrap does not flag overrun"), Boot.bOverrun);

	// Stale frame ignored.
	TestEqual(
		TEXT("Stale frame is ignored"),
		static_cast<uint8>(Acc.AdvanceSolverClock(10, 0.10, 0.005)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::IgnoredStaleOrNonPositive));

	// Accumulate 10ms -> below 20ms min window.
	Acc.AddGameDelta(0.01);
	TestEqual(
		TEXT("Valid 10ms advance"),
		static_cast<uint8>(Acc.AdvanceSolverClock(12, 0.11, 0.005)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::Advanced));
	TestFalse(TEXT("10ms does not reach 20ms window"), Acc.EvaluateStep(false, 0.02, 0.04).bShouldStep);

	// Accumulate another 10ms -> 20ms total -> steps without overrun.
	Acc.AddGameDelta(0.01);
	Acc.AdvanceSolverClock(14, 0.12, 0.005);
	const FUERLControlStepAccumulator::FStepDecision Ready = Acc.EvaluateStep(false, 0.02, 0.04);
	TestTrue(TEXT("20ms reaches decimation window"), Ready.bShouldStep);
	TestTrue(TEXT("ObservationDt is ~20ms"), FMath::IsNearlyEqual(Ready.ObservationSeconds, 0.02, 1e-6));
	TestFalse(TEXT("20ms is not overrun"), Ready.bOverrun);

	// Overrun past 40ms clamps observation and flags overrun.
	Acc.AdvanceSolverClock(20, 0.15, 0.005);
	const FUERLControlStepAccumulator::FStepDecision Overrun = Acc.EvaluateStep(false, 0.02, 0.04);
	TestTrue(TEXT("50ms triggers overrun"), Overrun.bOverrun);
	TestTrue(TEXT("ObservationDt clamps to MaximumWindow"), FMath::IsNearlyEqual(Overrun.ObservationSeconds, 0.04, 1e-6));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreUnitAndFallTest,
	"UERL.Unit.Policy.Core.UnitAndFall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreUnitAndFallTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestTrue(TEXT("cm/s -> m/s"), FMath::IsNearlyEqual(ConvertUERLValueUEToSI(150.0f, TEXT("m/s")), 1.5f, 1e-5f));
	TestTrue(TEXT("cm -> m"), FMath::IsNearlyEqual(ConvertUERLValueUEToSI(50.0f, TEXT("m")), 0.5f, 1e-5f));
	TestTrue(TEXT("deg/s -> rad/s"), FMath::IsNearlyEqual(ConvertUERLValueUEToSI(180.0f, TEXT("rad/s")), PI, 1e-5f));
	TestTrue(TEXT("scalar passthrough"), FMath::IsNearlyEqual(ConvertUERLValueUEToSI(0.42f, TEXT("scalar")), 0.42f, 1e-5f));

	FString Reason;
	TestFalse(TEXT("Nominal pose does not fall"),
		EvaluateUERLDefaultFallCondition(true, true, 15.0f, 30.0f, 70.0f, 10.0f, Reason));
	TestTrue(TEXT("Excessive tilt triggers fall"),
		EvaluateUERLDefaultFallCondition(true, true, 75.0f, 30.0f, 70.0f, 10.0f, Reason));
	TestTrue(TEXT("Tilt reason mentions angle"), Reason.Contains(TEXT("Tilt angle")));

	Reason.Reset();
	TestTrue(TEXT("Low clearance triggers fall"),
		EvaluateUERLDefaultFallCondition(true, true, 10.0f, 5.0f, 70.0f, 10.0f, Reason));
	TestTrue(TEXT("Clearance reason mentions clearance"), Reason.Contains(TEXT("Body clearance")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreTargetsAndCrossfadeTest,
	"UERL.Unit.Policy.Core.TargetsAndCrossfade",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreTargetsAndCrossfadeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FString Error;
	const TArray<float> FiniteVals = { 0.0f, -1.5f, 2.25f };
	TestTrue(TEXT("Finite values pass validation"), ValidateUERLFiniteValues(FiniteVals, TEXT("targets"), Error));

	const TArray<float> BadVals = { 0.0f, std::numeric_limits<float>::quiet_NaN() };
	TestFalse(TEXT("NaN fails finite validation"), ValidateUERLFiniteValues(BadVals, TEXT("targets"), Error));
	TestTrue(TEXT("Error identifies index 1"), Error.Contains(TEXT("targets[1]")));

	TestTrue(TEXT("Zero duration crossfade alpha is 1.0"), FMath::IsNearlyEqual(ComputeUERLCrossfadeAlpha(0.0f, 0.0f), 1.0f, 1e-5f));
	TestTrue(TEXT("Halfway crossfade alpha is 0.5"), FMath::IsNearlyEqual(ComputeUERLCrossfadeAlpha(0.25f, 0.5f), 0.5f, 1e-4f));

	const TArray<float> Active = { 0.0f, 10.0f };
	const TArray<float> Pending = { 20.0f, 4.0f };
	const TArray<int32> Remap = { 1, 0 };
	TArray<float> Blended;
	BlendUERLActuatorTargets(Active, Pending, Remap, 0.5f, Blended);
	TestEqual(TEXT("Blended count matches Active"), Blended.Num(), 2);
	TestTrue(TEXT("Remapped target 0 blends 0 -> 4"), FMath::IsNearlyEqual(Blended[0], 2.0f, 1e-5f));
	TestTrue(TEXT("Remapped target 1 blends 10 -> 20"), FMath::IsNearlyEqual(Blended[1], 15.0f, 1e-5f));

	const TArray<float> Baseline = { 1.0f, 2.0f };
	TArray<float> Targets = { 5.0f, 6.0f };
	BlendUERLTargetsWithBaseline(Baseline, Targets, 0.25f);
	TestTrue(TEXT("Baseline blend 0 = 2.0"), FMath::IsNearlyEqual(Targets[0], 2.0f, 1e-5f));
	TestTrue(TEXT("Baseline blend 1 = 3.0"), FMath::IsNearlyEqual(Targets[1], 3.0f, 1e-5f));
	return true;
}
