#include "Misc/AutomationTest.h"

#include "UERLPolicyPhysicsGate.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLPolicyPhysicsGateTestsPrivate
{
	FUERLPhysicsSnapshot GoodSnapshot()
	{
		FUERLPhysicsSnapshot Snapshot;
		Snapshot.SolverPath = FName(TEXT("Chaos"));
		Snapshot.bHasSolver = true;
		Snapshot.bTickPhysicsAsync = false;
		Snapshot.AsyncFixedTimeStepSize = 0.005;
		Snapshot.bSubstepping = true;
		Snapshot.MaxSubstepDeltaTime = 0.005;
		Snapshot.MaxSubsteps = 7;
		Snapshot.MinPhysicsDeltaTime = 0.0;
		Snapshot.MaxPhysicsDeltaTime = 1.0 / 30.0;
		Snapshot.WorldTimeDilation = 1.0;
		Snapshot.OwnerTimeDilation = 1.0;
		Snapshot.bOwnerTimeDilationKnown = true;
		Snapshot.GravityZ = -980.0;
		return Snapshot;
	}

	FUERLPolicyArtifactTiming GoodTiming()
	{
		FUERLPolicyArtifactTiming Timing;
		Timing.PhysicsDt = 0.005;
		Timing.DecimationMin = 1;
		Timing.DecimationMax = 7;
		return Timing;
	}

	const FUERLPhysicsGateItem* FindDiagnostic(
		const FUERLPhysicsGateReport& Report,
		FName Item)
	{
		return Report.Diagnostics.FindByPredicate([Item](const FUERLPhysicsGateItem& Entry)
		{
			return Entry.Item == Item;
		});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateBaselineTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_001.SynchronousAndAsyncDeploymentPassReady",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateBaselineTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;
	const FUERLPhysicsGateReport SyncReport = CheckDeployPhysicsRequirements(GoodSnapshot(), GoodTiming());
	TestTrue(TEXT("synchronous deployment baseline passes"), SyncReport.bPassed);
	TestEqual(TEXT("synchronous deployment tier is Ready"), SyncReport.Tier, EUERLPhysicsCompatibilityTier::Ready);
	TestTrue(TEXT("sync baseline has no failures"), SyncReport.Failures.IsEmpty());
	TestTrue(TEXT("sync baseline has no warnings"), SyncReport.Warnings.IsEmpty());

	FUERLPhysicsSnapshot AsyncSnapshot = GoodSnapshot();
	AsyncSnapshot.bTickPhysicsAsync = true;
	AsyncSnapshot.AsyncFixedTimeStepSize = 0.005;
	AsyncSnapshot.bSubstepping = false;
	const FUERLPhysicsGateReport AsyncNonStrict = CheckDeployPhysicsRequirements(AsyncSnapshot, GoodTiming(), false);
	TestFalse(TEXT("async deployment is rejected even in non-strict mode"), AsyncNonStrict.bPassed);
	TestEqual(TEXT("async deployment tier is Unsupported"), AsyncNonStrict.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("async deployment failure names bTickPhysicsAsync"), AsyncNonStrict.FindFailure(TEXT("bTickPhysicsAsync")));

	const FUERLPhysicsGateReport AsyncStrict = CheckDeployPhysicsRequirements(AsyncSnapshot, GoodTiming(), true);
	TestFalse(TEXT("async deployment is rejected in strict mode"), AsyncStrict.bPassed);
	TestEqual(TEXT("strict async deployment tier is Unsupported"), AsyncStrict.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("strict async deployment failure names bTickPhysicsAsync"), AsyncStrict.FindFailure(TEXT("bTickPhysicsAsync")));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-001: synchronous deployment passes Ready and async physics is rejected as Unsupported"));
	return SyncReport.bPassed && !AsyncNonStrict.bPassed && !AsyncStrict.bPassed;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateTieredWarningAndRiskTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_002.TieredWarningAndInstabilityRisk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateTieredWarningAndRiskTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;

	// 1. TimingWarning: synchronous substep solver_step_dt = 0.008 (1.6x of 0.005, <= DtMax=0.035).
	FUERLPhysicsSnapshot WarnSnapshot = GoodSnapshot();
	WarnSnapshot.bTickPhysicsAsync = false;
	WarnSnapshot.bSubstepping = true;
	WarnSnapshot.MaxSubstepDeltaTime = 0.008;
	const FUERLPhysicsGateReport WarnNonStrict = CheckDeployPhysicsRequirements(WarnSnapshot, GoodTiming(), false);
	TestTrue(TEXT("TimingWarning passes in non-strict mode"), WarnNonStrict.bPassed);
	TestEqual(TEXT("tier is TimingWarning"), WarnNonStrict.Tier, EUERLPhysicsCompatibilityTier::TimingWarning);
	TestNotNull(TEXT("solver_step_dt reported in warnings"), WarnNonStrict.FindWarning(TEXT("solver_step_dt")));
	TestTrue(TEXT("non-strict has no failures"), WarnNonStrict.Failures.IsEmpty());

	const FUERLPhysicsGateReport WarnStrict = CheckDeployPhysicsRequirements(WarnSnapshot, GoodTiming(), true);
	TestFalse(TEXT("TimingWarning fails in strict mode"), WarnStrict.bPassed);
	TestNotNull(TEXT("solver_step_dt promoted to failure in strict mode"), WarnStrict.FindFailure(TEXT("solver_step_dt")));

	// 2. InstabilityRisk: synchronous substep 1/30s (33.33ms vs 5ms -> 6.67x > 2x).
	FUERLPhysicsSnapshot RiskSnapshot = GoodSnapshot();
	RiskSnapshot.bTickPhysicsAsync = false;
	RiskSnapshot.bSubstepping = true;
	RiskSnapshot.MaxSubstepDeltaTime = 1.0 / 30.0;
	const FUERLPhysicsGateReport RiskNonStrict = CheckDeployPhysicsRequirements(RiskSnapshot, GoodTiming(), false);
	TestTrue(TEXT("InstabilityRisk still passes in non-strict mode"), RiskNonStrict.bPassed);
	TestEqual(TEXT("tier is InstabilityRisk"), RiskNonStrict.Tier, EUERLPhysicsCompatibilityTier::InstabilityRisk);
	TestNotNull(TEXT("solver_step_dt warning names risk"), RiskNonStrict.FindWarning(TEXT("solver_step_dt")));
	TestTrue(TEXT("formatted report includes tier and actual/requirement/change"),
		RiskNonStrict.ToString().Contains(TEXT("tier=InstabilityRisk"))
			&& RiskNonStrict.ToString().Contains(TEXT("actual="))
			&& RiskNonStrict.ToString().Contains(TEXT("change=Project Settings")));

	const FUERLPhysicsGateReport RiskStrict = CheckDeployPhysicsRequirements(RiskSnapshot, GoodTiming(), true);
	TestFalse(TEXT("InstabilityRisk fails in strict mode"), RiskStrict.bPassed);
	TestNotNull(TEXT("InstabilityRisk promotes solver_step_dt to failure in strict mode"),
		RiskStrict.FindFailure(TEXT("solver_step_dt")));

	// 3. Disabled substepping with 1/30 MaxPhysicsDeltaTime is InstabilityRisk (non-strict passes, strict fails).
	FUERLPhysicsSnapshot NoSubstepSnapshot = GoodSnapshot();
	NoSubstepSnapshot.bSubstepping = false;
	NoSubstepSnapshot.MaxPhysicsDeltaTime = 1.0 / 30.0;
	const FUERLPhysicsGateReport NoSubstepNonStrict = CheckDeployPhysicsRequirements(NoSubstepSnapshot, GoodTiming(), false);
	TestTrue(TEXT("disabled substepping runs in non-strict mode with InstabilityRisk"), NoSubstepNonStrict.bPassed);
	TestEqual(TEXT("disabled substepping tier is InstabilityRisk"),
		NoSubstepNonStrict.Tier, EUERLPhysicsCompatibilityTier::InstabilityRisk);
	const FUERLPhysicsGateReport NoSubstepStrict = CheckDeployPhysicsRequirements(NoSubstepSnapshot, GoodTiming(), true);
	TestFalse(TEXT("disabled substepping fails in strict mode"), NoSubstepStrict.bPassed);
	TestNotNull(TEXT("strict disabled substepping fails solver_step_dt"),
		NoSubstepStrict.FindFailure(TEXT("solver_step_dt")));

	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-002: Option A TimingWarning and InstabilityRisk pass non-strict and fail strict"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateCapacityAndDilationTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_003.CapacityDilationAndFloatBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateCapacityAndDilationTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;

	// Non-positive substep dt is Unsupported even in non-strict mode.
	FUERLPhysicsSnapshot Snapshot = GoodSnapshot();
	Snapshot.MaxSubstepDeltaTime = 0.0;
	FUERLPhysicsGateReport Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), false);
	TestFalse(TEXT("illegal substep dt is rejected as Unsupported"), Report.bPassed);
	TestEqual(TEXT("illegal substep dt tier is Unsupported"), Report.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("illegal substep dt names MaxSubstepDeltaTime"), Report.FindFailure(TEXT("MaxSubstepDeltaTime")));

	// Insufficient MaxSubsteps is TimingWarning (passes non-strict, fails strict).
	Snapshot = GoodSnapshot();
	Snapshot.MaxSubsteps = 6;
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), false);
	TestTrue(TEXT("insufficient MaxSubsteps passes non-strict"), Report.bPassed);
	TestEqual(TEXT("insufficient MaxSubsteps tier is TimingWarning"), Report.Tier, EUERLPhysicsCompatibilityTier::TimingWarning);
	TestNotNull(TEXT("insufficient MaxSubsteps warning reported"), Report.FindWarning(TEXT("MaxSubsteps")));
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), true);
	TestFalse(TEXT("insufficient MaxSubsteps fails strict"), Report.bPassed);
	TestNotNull(TEXT("insufficient MaxSubsteps fails in strict mode"), Report.FindFailure(TEXT("MaxSubsteps")));

	// WorldTimeDilation >= 0.0 (paused=0.0, slow-mo=0.5, fast=2.0) is Ready even in strict mode.
	for (const double Dilation : { 0.0, 0.5, 2.0 })
	{
		Snapshot = GoodSnapshot();
		Snapshot.WorldTimeDilation = Dilation;
		Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), true);
		TestTrue(FString::Printf(TEXT("WorldTimeDilation=%.2f passes strict"), Dilation), Report.bPassed);
		TestEqual(FString::Printf(TEXT("WorldTimeDilation=%.2f tier is Ready"), Dilation),
			Report.Tier, EUERLPhysicsCompatibilityTier::Ready);
	}

	// Negative WorldTimeDilation is Unsupported.
	Snapshot = GoodSnapshot();
	Snapshot.WorldTimeDilation = -0.5;
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), false);
	TestFalse(TEXT("negative WorldTimeDilation is Unsupported"), Report.bPassed);
	TestEqual(TEXT("negative WorldTimeDilation tier"), Report.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("negative WorldTimeDilation failure item"), Report.FindFailure(TEXT("world_time_dilation")));

	// OwnerTimeDilation != 1.0 is TimingWarning (never hard-fails non-strict).
	Snapshot = GoodSnapshot();
	Snapshot.OwnerTimeDilation = 0.5;
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), false);
	TestTrue(TEXT("owner CustomTimeDilation passes non-strict"), Report.bPassed);
	TestEqual(TEXT("owner CustomTimeDilation tier is TimingWarning"), Report.Tier, EUERLPhysicsCompatibilityTier::TimingWarning);
	TestNotNull(TEXT("owner CustomTimeDilation warning item"), Report.FindWarning(TEXT("owner_time_dilation")));

	// 35ms / 5ms float boundary must not require an 8th substep.
	Snapshot = GoodSnapshot();
	Snapshot.MaxSubstepDeltaTime = 0.005f;
	Snapshot.MaxSubsteps = 7;
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), true);
	TestTrue(TEXT("35ms/5ms float boundary passes with seven substeps"), Report.bPassed);
	TestEqual(TEXT("35ms/5ms float boundary tier is Ready"), Report.Tier, EUERLPhysicsCompatibilityTier::Ready);
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-003: capacity, WorldTimeDilation, owner dilation, and float boundary verified"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateAsyncSolverTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_004.UnsupportedSolverAndTiming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateAsyncSolverTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;
	FUERLPhysicsSnapshot Snapshot = GoodSnapshot();
	Snapshot.SolverPath = FName(TEXT("Unsupported"));
	FUERLPhysicsGateReport Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), false);
	TestFalse(TEXT("unsupported solver path fails even non-strict"), Report.bPassed);
	TestEqual(TEXT("unsupported solver path tier"), Report.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("unsupported solver path item"), Report.FindFailure(TEXT("solver_path")));

	FUERLPolicyArtifactTiming BadTiming = GoodTiming();
	BadTiming.PhysicsDt = 0.0;
	Report = CheckDeployPhysicsRequirements(GoodSnapshot(), BadTiming, false);
	TestFalse(TEXT("non-positive artifact physics_dt fails even non-strict"), Report.bPassed);
	TestEqual(TEXT("non-positive artifact physics_dt tier"), Report.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
	TestNotNull(TEXT("non-positive artifact physics_dt item"), Report.FindFailure(TEXT("timing.physics_dt")));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-004: unsupported solver path and invalid artifact timing always fail"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateReadOnlyTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_005.ReadOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateReadOnlyTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;
	const FUERLPhysicsSnapshot Before = GoodSnapshot();
	FUERLPhysicsSnapshot After = Before;
	const FUERLPhysicsGateReport Report = CheckDeployPhysicsRequirements(After, GoodTiming());
	TestTrue(TEXT("baseline still passes"), Report.bPassed);
	TestEqual(TEXT("solver path is unchanged"), After.SolverPath, Before.SolverPath);
	TestEqual(TEXT("async flag is unchanged"), After.bTickPhysicsAsync, Before.bTickPhysicsAsync);
	TestEqual(TEXT("async fixed dt is unchanged"), After.AsyncFixedTimeStepSize, Before.AsyncFixedTimeStepSize);
	TestEqual(TEXT("substep flag is unchanged"), After.bSubstepping, Before.bSubstepping);
	TestEqual(TEXT("substep dt is unchanged"), After.MaxSubstepDeltaTime, Before.MaxSubstepDeltaTime);
	TestEqual(TEXT("substep capacity is unchanged"), After.MaxSubsteps, Before.MaxSubsteps);
	TestEqual(TEXT("min dt is unchanged"), After.MinPhysicsDeltaTime, Before.MinPhysicsDeltaTime);
	TestEqual(TEXT("world dilation is unchanged"), After.WorldTimeDilation, Before.WorldTimeDilation);
	TestEqual(TEXT("owner dilation is unchanged"), After.OwnerTimeDilation, Before.OwnerTimeDilation);
	TestEqual(TEXT("gravity is unchanged"), After.GravityZ, Before.GravityZ);
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-005: deployment gate is read-only"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPhysicsGateMaxDeltaTest,
	"UERL.Unit.Policy.PhysicsGate.AC_UE_UNIT_BASELINE_007.MaxPhysicsDeltaIsDiagnosticWhenSubstepping",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPhysicsGateMaxDeltaTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPhysicsGateTestsPrivate;
	FUERLPhysicsSnapshot Snapshot = GoodSnapshot();
	Snapshot.MaxPhysicsDeltaTime = 1.0 / 30.0;
	FUERLPhysicsGateReport Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), true);
	TestTrue(TEXT("default 1/30 max physics dt does not reject valid substeps"), Report.bPassed);
	TestNotNull(TEXT("max physics dt is reported as a diagnostic"), FindDiagnostic(Report, TEXT("MaxPhysicsDeltaTime")));

	Snapshot.MaxSubsteps = 6;
	Report = CheckDeployPhysicsRequirements(Snapshot, GoodTiming(), true);
	TestFalse(TEXT("changing substep capacity changes strict gate"), Report.bPassed);
	TestNotNull(TEXT("capacity failure is explicit in strict mode"), Report.FindFailure(TEXT("MaxSubsteps")));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-BASELINE-007: MaxPhysicsDeltaTime is diagnostic while substep capacity remains decisive"));
	return true;
}

#endif
