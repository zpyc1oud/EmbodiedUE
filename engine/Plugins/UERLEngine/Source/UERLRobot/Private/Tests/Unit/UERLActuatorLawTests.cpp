#include "Misc/AutomationTest.h"

#include "UERLActuatorLaw.h"

#if WITH_DEV_AUTOMATION_TESTS

using namespace UERLRobot;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLActuatorLawPositionTest,
	"UERL.Unit.Robot.ActuatorLaw.PositionPD",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLActuatorLawPositionTest::RunTest(const FString& Parameters)
{
	const FUERLActuatorLawConfig Config{ 10.0, 2.0, 100.0, EUERLActuatorLawMode::Position };
	const double Effort = ComputeUnifiedActuatorEffort(Config, 1.0, 0.25, 0.5);

	TestTrue(TEXT("position PD effort is correct"), FMath::IsNearlyEqual(Effort, 6.5));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ACTUATOR-001: position PD uses target position and measured velocity"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLActuatorLawEffortTest,
	"UERL.Unit.Robot.ActuatorLaw.EffortFeedForward",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLActuatorLawEffortTest::RunTest(const FString& Parameters)
{
	const FUERLActuatorLawConfig DampedEffort{ 0.0, 5.0, 100.0, EUERLActuatorLawMode::Effort };
	const double Effort = ComputeUnifiedActuatorEffort(DampedEffort, 3.0, 99.0, 0.2);
	TestTrue(TEXT("damped effort mode subtracts velocity damping"), FMath::IsNearlyEqual(Effort, 2.0));

	const FUERLActuatorLawConfig PureTorque{ 0.0, 0.0, 100.0, EUERLActuatorLawMode::Effort };
	const double PureEffort = ComputeUnifiedActuatorEffort(PureTorque, 12.5, 99.0, 4.0);
	TestTrue(TEXT("zero-damping pure torque effort is preserved"), FMath::IsNearlyEqual(PureEffort, 12.5));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ACTUATOR-002: explicit effort mode supports both damped and zero-damping pure torque"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLActuatorLawPassiveAndClampTest,
	"UERL.Unit.Robot.ActuatorLaw.PassiveAndClamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLActuatorLawPassiveAndClampTest::RunTest(const FString& Parameters)
{
	const FUERLActuatorLawConfig PassiveZero{ 0.0, 0.0, 10.0, EUERLActuatorLawMode::Passive };
	TestTrue(
		TEXT("passive zero-damping produces no effort"),
		FMath::IsNearlyEqual(ComputeUnifiedActuatorEffort(PassiveZero, 100.0, -20.0, 5.0), 0.0));

	const FUERLActuatorLawConfig PassiveDamped{ 0.0, 2.0, 10.0, EUERLActuatorLawMode::Passive };
	TestTrue(
		TEXT("passive damped ignores target and damps velocity"),
		FMath::IsNearlyEqual(ComputeUnifiedActuatorEffort(PassiveDamped, 100.0, -20.0, 3.0), -6.0));

	const FUERLActuatorLawConfig Limited{ 10.0, 0.0, 3.0, EUERLActuatorLawMode::Position };
	TestTrue(
		TEXT("positive effort is clamped"),
		FMath::IsNearlyEqual(ComputeUnifiedActuatorEffort(Limited, 1.0, -1.0, 0.0), 3.0));
	TestTrue(
		TEXT("negative effort is clamped"),
		FMath::IsNearlyEqual(ComputeUnifiedActuatorEffort(Limited, -1.0, 1.0, 0.0), -3.0));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ACTUATOR-003: passive output and effort limits are unified"));
	return true;
}

#endif
