#include <limits>
#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyTestHelpers.h"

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
	FUERLPolicyCoreStepAccumulatorBaselineGuardTest,
	"UERL.Unit.Policy.Core.StepAccumulatorBaselineNotPoisonedOnInvalidAdvance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreStepAccumulatorBaselineGuardTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// Regressing solver time (10, 0.100) -> (11, 0.090) -> (12, 0.110) must not poison baseline.
	FUERLControlStepAccumulator Acc;
	Acc.SetBaseline(10, 0.100);
	TestEqual(
		TEXT("Regressing solver time is ignored"),
		static_cast<uint8>(Acc.AdvanceSolverClock(11, 0.090, 0.005)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::IgnoredStaleOrNonPositive));
	TestEqual(
		TEXT("Subsequent valid advance succeeds"),
		static_cast<uint8>(Acc.AdvanceSolverClock(12, 0.110, 0.005)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::Advanced));
	const FUERLControlStepAccumulator::FStepDecision AfterRegress = Acc.EvaluateStep(false, 0.020, 0.040);
	TestTrue(
		TEXT("Accumulated physics dt stays 0.010s relative to last valid baseline (not poisoned 0.020s)"),
		FMath::IsNearlyEqual(AfterRegress.PhysicsSeconds, 0.010, 1e-6));
	TestFalse(TEXT("0.010s does not prematurely trigger 0.020s step window"), AfterRegress.bShouldStep);

	// Invalid last_dt <= 0 must also leave baseline untouched.
	FUERLControlStepAccumulator AccDt;
	AccDt.SetBaseline(20, 0.200);
	TestEqual(
		TEXT("Non-positive last_dt reports InvalidLastDt"),
		static_cast<uint8>(AccDt.AdvanceSolverClock(21, 0.205, 0.0)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::InvalidLastDt));
	TestEqual(
		TEXT("Subsequent valid advance after InvalidLastDt succeeds"),
		static_cast<uint8>(AccDt.AdvanceSolverClock(22, 0.210, 0.005)),
		static_cast<uint8>(FUERLControlStepAccumulator::EClockAdvanceStatus::Advanced));
	const FUERLControlStepAccumulator::FStepDecision AfterBadDt = AccDt.EvaluateStep(false, 0.020, 0.040);
	TestTrue(
		TEXT("Accumulated physics dt after InvalidLastDt stays 0.010s from valid baseline 0.200s"),
		FMath::IsNearlyEqual(AfterBadDt.PhysicsSeconds, 0.010, 1e-6));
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreGoldenReplayParityTest,
	"UERL.Unit.Policy.Core.GoldenReplayParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreGoldenReplayParityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString FixturePath = FPaths::Combine(
		FPaths::ProjectDir(),
		TEXT("../tests/parity/fixtures/policy_core_replay/golden_trajectory.json"));

	FString RawJson;
	if (!TestTrue(TEXT("Loaded golden_trajectory.json"), FFileHelper::LoadFileToString(RawJson, *FixturePath)))
	{
		return false;
	}

	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RawJson);
	if (!TestTrue(TEXT("Parsed golden_trajectory.json"), FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid()))
	{
		return false;
	}

	const float BlendTarget = static_cast<float>(Root->GetNumberField(TEXT("blend_target")));
	const float BlendDuration = static_cast<float>(Root->GetNumberField(TEXT("blend_duration")));
	const int32 InitialFrame = static_cast<int32>(Root->GetNumberField(TEXT("initial_solver_frame")));
	const double InitialTime = Root->GetNumberField(TEXT("initial_solver_time"));
	const double MinWindow = Root->GetNumberField(TEXT("min_window"));
	const double MaxWindow = Root->GetNumberField(TEXT("max_window"));

	TArray<float> Baseline;
	for (const TSharedPtr<FJsonValue>& Val : Root->GetArrayField(TEXT("baseline_targets")))
	{
		Baseline.Add(static_cast<float>(Val->AsNumber()));
	}

	FUERLScalarBlendRamp Ramp;
	Ramp.BeginBlendIn(BlendTarget, BlendDuration);

	FUERLControlStepAccumulator Accum;
	Accum.SetBaseline(InitialFrame, InitialTime);

	const TArray<TSharedPtr<FJsonValue>>& Steps = Root->GetArrayField(TEXT("steps"));
	TestEqual(TEXT("Golden trajectory has 10 steps"), Steps.Num(), 10);

	for (int32 Idx = 0; Idx < Steps.Num(); ++Idx)
	{
		const TSharedPtr<FJsonObject> StepObj = Steps[Idx]->AsObject();
		const float Dt = static_cast<float>(StepObj->GetNumberField(TEXT("dt")));
		const int32 SolverFrame = static_cast<int32>(StepObj->GetNumberField(TEXT("solver_frame")));
		const double SolverTime = StepObj->GetNumberField(TEXT("solver_time"));
		const double LastDt = StepObj->GetNumberField(TEXT("last_dt"));
		const float CmdUE = static_cast<float>(StepObj->GetNumberField(TEXT("cmd_ue_cm_s")));

		TArray<float> Targets;
		for (const TSharedPtr<FJsonValue>& Val : StepObj->GetArrayField(TEXT("raw_targets")))
		{
			Targets.Add(static_cast<float>(Val->AsNumber()));
		}

		FString FiniteErr;
		TestTrue(
			FString::Printf(TEXT("Step %d raw targets finite"), Idx),
			ValidateUERLFiniteValues(Targets, TEXT("raw_targets"), FiniteErr));

		const auto AdvanceStatus = Accum.AdvanceSolverClock(SolverFrame, SolverTime, LastDt);
		TestEqual(
			FString::Printf(TEXT("Step %d solver clock advanced"), Idx),
			AdvanceStatus,
			FUERLControlStepAccumulator::EClockAdvanceStatus::Advanced);

		const auto Decision = Accum.EvaluateStep(false, MinWindow, MaxWindow);
		Ramp.Advance(Dt);
		BlendUERLTargetsWithBaseline(Baseline, Targets, Ramp.Value());
		const float CmdSI = ConvertUERLValueUEToSI(CmdUE, FName(TEXT("m/s")));

		const TSharedPtr<FJsonObject> Expected = StepObj->GetObjectField(TEXT("expected"));
		TestEqual(
			FString::Printf(TEXT("Step %d should_step"), Idx),
			Decision.bShouldStep,
			Expected->GetBoolField(TEXT("should_step")));
		TestEqual(
			FString::Printf(TEXT("Step %d overrun"), Idx),
			Decision.bOverrun,
			Expected->GetBoolField(TEXT("overrun")));
		TestTrue(
			FString::Printf(TEXT("Step %d blend_weight"), Idx),
			FMath::IsNearlyEqual(Ramp.Value(), static_cast<float>(Expected->GetNumberField(TEXT("blend_weight"))), 1e-4f));
		TestTrue(
			FString::Printf(TEXT("Step %d cmd_si_m_s"), Idx),
			FMath::IsNearlyEqual(CmdSI, static_cast<float>(Expected->GetNumberField(TEXT("cmd_si_m_s"))), 1e-4f));

		const TArray<TSharedPtr<FJsonValue>>& WantTargets = Expected->GetArrayField(TEXT("blended_targets"));
		TestEqual(FString::Printf(TEXT("Step %d target count"), Idx), Targets.Num(), WantTargets.Num());
		for (int32 Ch = 0; Ch < Targets.Num(); ++Ch)
		{
			TestTrue(
				FString::Printf(TEXT("Step %d target[%d]"), Idx, Ch),
				FMath::IsNearlyEqual(Targets[Ch], static_cast<float>(WantTargets[Ch]->AsNumber()), 1e-4f));
		}

		if (Decision.bShouldStep)
		{
			Accum.ResetAccumulators();
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreEndToEndStepTest,
	"UERL.Unit.Policy.Core.EndToEndStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreEndToEndStepTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPolicyTestHelpers;

	const FString CasePath = FPaths::ConvertRelativePathToFull(FPaths::Combine(
		FPaths::ProjectDir(),
		TEXT("../tests/parity/cases/deploy/phantomx/multistep_walk.json")));

	FString Error;
	TSharedPtr<FJsonObject> Root;
	if (!TestTrue(TEXT("Loaded multistep_walk.json"), LoadJsonObject(CasePath, Root, Error)))
	{
		AddError(Error);
		return false;
	}

	FString ArtifactRelative;
	if (!TestTrue(TEXT("Case has artifact path"), Root->TryGetStringField(TEXT("artifact"), ArtifactRelative)))
	{
		return false;
	}
	FString ArtifactPath;
	if (!TestTrue(TEXT("Resolved artifact path"), ResolveArtifactPath(ArtifactRelative, ArtifactPath, Error)))
	{
		AddError(Error);
		return false;
	}
	TArray<uint8> ArtifactBytes;
	if (!TestTrue(TEXT("Read artifact bytes"), FFileHelper::LoadFileToArray(ArtifactBytes, *ArtifactPath)))
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* StepsValues = nullptr;
	if (!TestTrue(TEXT("Case has steps"), Root->TryGetArrayField(TEXT("steps"), StepsValues) && StepsValues && StepsValues->Num() >= 3))
	{
		return false;
	}
	double Tolerance = 2.0e-5;
	Root->TryGetNumberField(TEXT("tolerance"), Tolerance);

	FUERLPolicyCore Core;
	if (!TestTrue(TEXT("Core loads artifact from bytes without UWorld"), Core.LoadArtifactFromBytes(ArtifactBytes, Error)))
	{
		AddError(Error);
		return false;
	}

	const TSharedPtr<FJsonObject> FirstStep = (*StepsValues)[0]->AsObject();
	const TSharedPtr<FJsonObject>* FirstRaw = nullptr;
	if (!TestTrue(TEXT("Step 0 has raw_state"), FirstStep.IsValid() && FirstStep->TryGetObjectField(TEXT("raw_state"), FirstRaw) && FirstRaw && FirstRaw->IsValid()))
	{
		return false;
	}
	TArray<FUERLFieldDescriptor> StateFields;
	TArray<float> FirstRawFlat;
	if (!TestTrue(TEXT("Packed initial raw_state"), PackRawStateFromNamed(Core.Artifact.ObservationPlan(), *FirstRaw, StateFields, FirstRawFlat, Error)))
	{
		AddError(Error);
		return false;
	}

	const int32 ActuatorCount = Core.Artifact.RobotRuntime().Actuators.Num();
	if (!TestTrue(TEXT("Core compiles without UWorld"), Core.Compile(StateFields, ActuatorCount, Error)))
	{
		AddError(Error);
		return false;
	}

	// Negative check 1: missing command channel fails loudly.
	FUERLPolicyCommands EmptyCommands;
	FString MissingCmdErr;
	TestFalse(TEXT("Missing command channel rejected"), Core.Step(FirstRawFlat, EmptyCommands, 0.02, 0.0, MissingCmdErr));
	TestTrue(TEXT("Missing command error mentions missing"), MissingCmdErr.Contains(TEXT("missing")));

	// Negative check 2: non-finite raw_state fails loudly.
	TArray<float> NaNRaw = FirstRawFlat;
	NaNRaw[0] = std::numeric_limits<float>::quiet_NaN();
	FString NaNErr;
	TestFalse(TEXT("NaN raw_state rejected"), Core.Step(NaNRaw, EmptyCommands, 0.02, 0.0, NaNErr));
	TestTrue(TEXT("NaN error mentions raw_state"), NaNErr.Contains(TEXT("raw_state")));

	// Multi-step end-to-end parity directly through FUERLPolicyCore::Step.
	for (int32 StepIndex = 0; StepIndex < StepsValues->Num(); ++StepIndex)
	{
		const TSharedPtr<FJsonObject> Step = (*StepsValues)[StepIndex]->AsObject();
		const TSharedPtr<FJsonObject>* RawObj = nullptr;
		const TSharedPtr<FJsonObject>* CmdObj = nullptr;
		if (!Step.IsValid()
			|| !Step->TryGetObjectField(TEXT("raw_state"), RawObj)
			|| !Step->TryGetObjectField(TEXT("commands"), CmdObj))
		{
			AddError(FString::Printf(TEXT("Step %d missing raw_state or commands"), StepIndex));
			return false;
		}

		TArray<FUERLFieldDescriptor> StepFields;
		TArray<float> RawFlat;
		if (!PackRawStateFromNamed(Core.Artifact.ObservationPlan(), *RawObj, StepFields, RawFlat, Error))
		{
			AddError(Error);
			return false;
		}

		FUERLPolicyCommands StepCommands;
		for (const FUERLPolicyCommandChannel& Channel : Core.RequiredCommandChannels)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			TArray<float> Floats;
			if (!(*CmdObj)->TryGetArrayField(Channel.Name.ToString(), Values)
				|| !ParseFloatArray(Values, Floats, Error))
			{
				AddError(Error);
				return false;
			}
			StepCommands.Set(Channel.Name, Floats);
		}

		if (!TestTrue(
			FString::Printf(TEXT("Core.Step %d succeeds"), StepIndex),
			Core.Step(RawFlat, StepCommands, 0.02, StepIndex * 0.02, Error)))
		{
			AddError(Error);
			return false;
		}

		TArray<float> ExpectedAction;
		TArray<float> ExpectedTargets;
		const TArray<TSharedPtr<FJsonValue>>* ExpActionVals = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* ExpTargetVals = nullptr;
		if (!Step->TryGetArrayField(TEXT("expected_action"), ExpActionVals)
			|| !Step->TryGetArrayField(TEXT("expected_targets"), ExpTargetVals)
			|| !ParseFloatArray(ExpActionVals, ExpectedAction, Error)
			|| !ParseFloatArray(ExpTargetVals, ExpectedTargets, Error))
		{
			AddError(Error);
			return false;
		}

		AssertFloatCloseAtolRtol(*this, FString::Printf(TEXT("Core step %d action"), StepIndex), Core.Action, ExpectedAction, static_cast<float>(Tolerance));
		AssertFloatCloseAtolRtol(*this, FString::Printf(TEXT("Core step %d targets"), StepIndex), Core.Targets, ExpectedTargets, static_cast<float>(Tolerance));
	}

	// Negative check 3: non-finite observation (injected via command channel) is rejected before Network.Evaluate.
	if (Core.RequiredCommandChannels.Num() > 0)
	{
		FUERLPolicyCommands NaNCommands;
		for (const FUERLPolicyCommandChannel& Channel : Core.RequiredCommandChannels)
		{
			TArray<float> Values;
			Values.Init(0.0f, Channel.Width);
			NaNCommands.Set(Channel.Name, Values);
		}
		const FUERLPolicyCommandChannel& FirstChannel = Core.RequiredCommandChannels[0];
		TArray<float> BadValues;
		BadValues.Init(std::numeric_limits<float>::quiet_NaN(), FirstChannel.Width);
		NaNCommands.Set(FirstChannel.Name, BadValues);

		TMap<FName, TArray<float>> UnusedDiag;
		double InferenceMs = 0.0;
		FString NaNObsErr;
		TestFalse(
			TEXT("NaN observation rejected before network inference"),
			Core.Evaluate(NaNCommands, 0.02, 0.0, false, UnusedDiag, InferenceMs, NaNObsErr));
		TestTrue(TEXT("NaN observation error mentions observation"), NaNObsErr.Contains(TEXT("observation")));
		TestEqual(TEXT("Network.Evaluate not called on NaN observation"), InferenceMs, 0.0);
	}

	return true;
}
