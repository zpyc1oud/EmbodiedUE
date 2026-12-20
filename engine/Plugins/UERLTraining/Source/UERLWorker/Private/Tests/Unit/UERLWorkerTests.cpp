#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#include "PhysicsEngine/PhysicsSettings.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "UERLBatchBinding.h"
#include "UERLFrameGate.h"
#include "UERLSafetyMonitor.h"
#include "UERLTerrainGenerator.h"
#include "UERLSessionSubsystem.h"
#include "UERLWorkerRuntime.h"

#include "Engine/Engine.h"
#include "Misc/App.h"

#include <limits>

#if WITH_EDITOR
#include "Editor.h"
#include "Engine/GameInstance.h"
#include "Tests/AutomationEditorCommon.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLVariableDtWorkerContractTest,
	"UERL.Unit.Worker.VariableDt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLVariableDtWorkerContractTest::RunTest(const FString& Parameters)
{
	FUERLWorkerProjection Projection;
	Projection.NumSlots = 2;
	Projection.ActionWidth = 1;
	Projection.StateWidth = 1;
	Projection.CommandWidth = 1;
	Projection.WorldMap = TEXT("/Game/Maps/Test");
	Projection.EnvironmentId = FName(TEXT("test.environment"));
	Projection.RobotId = FName(TEXT("test.robot"));
	Projection.PhysicsDt = 0.005;
	Projection.DecimationMin = 1;
	Projection.DecimationMax = 7;
	TestTrue(TEXT("variable decimation projection is valid"), Projection.IsValid());

	FUERLWorkerProjection Reversed = Projection;
	Reversed.DecimationMin = 7;
	Reversed.DecimationMax = 1;
	TestFalse(TEXT("reversed decimation range is rejected"), Reversed.IsWorkerConfigValid());
	FUERLWorkerProjection Zero = Projection;
	Zero.DecimationMin = 0;
	TestFalse(TEXT("zero decimation range is rejected"), Zero.IsWorkerConfigValid());
	AddInfo(TEXT("[VERIFY] AC_UE_INT_WORKER_DT_001/003: Worker projection validates the inclusive decimation range"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSafetyFallbackTest,
	"UERL.Unit.Worker.SafetyFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSafetyFallbackTest::RunTest(const FString& Parameters)
{
	float StateData[] = { 1.0f, 2.0f, 3.0f, 4.0f };
	uint8 FaultData[] = { 0, 0 };
	FUERLMutableBatchView States{ StateData, 2, 2 };
	FUERLFaultBatchView Faults{ FaultData, 2 };
	TArray<EUERLSlotFaultCode> ProviderFaults = {
		EUERLSlotFaultCode::None,
		EUERLSlotFaultCode::None,
	};
	FUERLSafetyMonitor Safety;
	Safety.Initialize(2, 2);
	FString Error;
	TestTrue(TEXT("finite Initial State is accepted"), Safety.AcceptInitial(States, ProviderFaults, Faults, Error));

	StateData[2] = std::numeric_limits<float>::quiet_NaN();
	StateData[3] = 99.0f;
	TestTrue(TEXT("fault row is sanitized"), Safety.SanitizeTransition(States, ProviderFaults, Faults, Error));
	TestEqual(TEXT("last-valid first value restored"), StateData[2], 3.0f);
	TestEqual(TEXT("last-valid second value restored"), StateData[3], 4.0f);
	TestEqual(TEXT("fault code is explicit"), FaultData[1], static_cast<uint8>(EUERLSlotFaultCode::NonFiniteStagingState));
	TestEqual(TEXT("another Slot remains unchanged"), StateData[0], 1.0f);
	StateData[2] = std::numeric_limits<float>::quiet_NaN();
	TestFalse(TEXT("a non-finite sparse reset cannot recover the selected Slot"),
		Safety.AcceptReset({ StateData, 2, 2 }, { 1 }, ProviderFaults, { FaultData, 2 }, Error));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-WORKER-002: non-finite staging state is sanitized"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLBatchBindingTest,
	"UERL.Unit.Worker.BatchBinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLBatchBindingTest::RunTest(const FString& Parameters)
{
	FUERLFieldDescriptor Action;
	Action.Name = TEXT("robot.force");
	Action.Unit = TEXT("N");
	Action.CoordinateFrame = TEXT("world-x");
	Action.Semantic = TEXT("force");
	Action.Source = TEXT("test.robot");
	FUERLFieldDescriptor State;
	State.Name = TEXT("robot.position");
	State.Unit = TEXT("m");
	State.CoordinateFrame = TEXT("world-x");
	State.Semantic = TEXT("position");
	State.Source = TEXT("test.robot");
	FUERLBatchSchema Schema;
	Schema.ActionWidth = 1;
	Schema.StateWidth = 1;
	Schema.ActionFields.Add({ Action, 0 });
	Schema.StateFields.Add({ State, 0 });

	FUERLBatchBinding Binding;
	FString Error;
	TestTrue(TEXT("Bridge-selected fields bind by exact metadata"),
		Binding.Compile(Schema, { Action }, { State }, Error));
	float ActionData[] = { 2.5f };
	FUERLNamedActionReader Reader(Binding, { ActionData, 1, 1 });
	float Value = 0.0f;
	TestTrue(TEXT("named Action can be read"), Reader.ReadScalar(0, TEXT("robot.force"), Value));
	TestEqual(TEXT("named Action value"), Value, 2.5f);
	float ScalarStateData[] = { 0.0f };
	FUERLNamedStateWriter ScalarWriter(Binding, { ScalarStateData, 1, 1 });
	TestTrue(TEXT("named scalar State can be written"),
		ScalarWriter.WriteScalar(0, TEXT("robot.position"), 4.5f));
	TestEqual(TEXT("named scalar State value"), ScalarStateData[0], 4.5f);

	FUERLFieldDescriptor VectorAction = Action;
	VectorAction.Name = TEXT("robot.actuator.target");
	VectorAction.Shape = { 3 };
	VectorAction.Width = 3;
	FUERLFieldDescriptor VectorState = State;
	VectorState.Name = TEXT("robot.body.2.body_linear_velocity");
	VectorState.Shape = { 3 };
	VectorState.Width = 3;
	VectorState.Unit = TEXT("m/s");
	VectorState.Semantic = TEXT("body_linear_velocity");
	VectorState.Observation.Type = EUERLObservationType::BodyLinearVelocity;
	VectorState.Observation.BodyName = TEXT("pole");
	VectorState.Observation.BodyIndex = 2;
	FUERLBatchSchema VectorSchema;
	VectorSchema.ActionWidth = 3;
	VectorSchema.StateWidth = 3;
	VectorSchema.ActionFields.Add({ VectorAction, 0 });
	VectorSchema.StateFields.Add({ VectorState, 0 });
	FUERLBatchBinding VectorBinding;
	TestTrue(TEXT("vector fields bind by exact metadata"),
		VectorBinding.Compile(VectorSchema, { VectorAction }, { VectorState }, Error));
	float VectorActions[] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
	FUERLNamedActionReader VectorReader(VectorBinding, { VectorActions, 2, 3 });
	float ReadValues[3] = {};
	TestTrue(TEXT("named vector Action can be read"),
		VectorReader.ReadVector(1, TEXT("robot.actuator.target"), TArrayView<float>(ReadValues, 3)));
	TestEqual(TEXT("vector Action value 0"), ReadValues[0], 4.0f);
	TestEqual(TEXT("vector Action value 2"), ReadValues[2], 6.0f);
	float VectorStates[6] = {};
	FUERLNamedStateWriter VectorWriter(VectorBinding, { VectorStates, 2, 3 });
	const float StateValues[] = { -1.0f, -2.0f, -3.0f };
	TestTrue(TEXT("named vector State can be written"),
		VectorWriter.WriteVector(0, TEXT("robot.body.2.body_linear_velocity"), TConstArrayView<float>(StateValues, 3)));
	TestEqual(TEXT("vector State value 1"), VectorStates[1], -2.0f);
	TestFalse(TEXT("vector write rejects a wrong span width"),
		VectorWriter.WriteVector(0, TEXT("robot.body.2.body_linear_velocity"), TConstArrayView<float>(StateValues, 2)));
	TestFalse(TEXT("null State span rejects vector write"),
		VectorWriter.WriteVector(0, TEXT("robot.body.2.body_linear_velocity"), TConstArrayView<float>(static_cast<const float*>(nullptr), 3)));
	TestFalse(TEXT("vector Action rejects a wrong span width"),
		VectorReader.ReadVector(0, TEXT("robot.actuator.target"), TArrayView<float>(ReadValues, 2)));
	TestFalse(TEXT("null Action span rejects vector read"),
		VectorReader.ReadVector(0, TEXT("robot.actuator.target"), TArrayView<float>(static_cast<float*>(nullptr), 3)));

	FUERLFieldDescriptor MismatchedVectorState = VectorState;
	MismatchedVectorState.Observation.BodyIndex = 1;
	TestFalse(TEXT("observation binding drift rejects selected schema"),
		VectorBinding.Compile(VectorSchema, { VectorAction }, { MismatchedVectorState }, Error));
	TestEqual(TEXT("failed compile clears Action width"), VectorBinding.ActionWidth(), 0);
	TestEqual(TEXT("failed compile clears State width"), VectorBinding.StateWidth(), 0);
	TestFalse(TEXT("failed compile is not marked compiled"), VectorBinding.IsCompiled());
	FUERLNamedStateWriter InvalidViewWriter(VectorBinding, { nullptr, 1, 3 });
	InvalidViewWriter.FillRows({ 0 }, 99.0f);

	FUERLBatchSchema OverflowSchema = VectorSchema;
	OverflowSchema.ActionFields[0].Column = MAX_int32;
	TestFalse(TEXT("field column overflow is rejected"), OverflowSchema.IsValid());
	OverflowSchema.ActionFields[0].Column = 0;
	OverflowSchema.ActionWidth = 2;
	TestFalse(TEXT("field width overflow is rejected"), OverflowSchema.IsValid());
	FUERLFieldDescriptor ShapeOverflowField = VectorAction;
	ShapeOverflowField.Shape = { 65537, 65537 };
	ShapeOverflowField.Width = 131073;
	FUERLBatchSchema ShapeOverflowSchema = VectorSchema;
	ShapeOverflowSchema.ActionFields[0].Field = ShapeOverflowField;
	ShapeOverflowSchema.ActionWidth = 131073;
	TestFalse(TEXT("shape width overflow is rejected"), ShapeOverflowSchema.IsValid());
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-WORKER-003: named scalar/vector fields bind by descriptor"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLClosedFrameGateTest,
	"UERL.Unit.Worker.ClosedFrameGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLClosedFrameGateTest::RunTest(const FString& Parameters)
{
	const double OriginalDeltaTime = FApp::GetDeltaTime();
	UUERLFrameGate* Gate = NewObject<UUERLFrameGate>();
	TestTrue(TEXT("Frame Gate initializes"), Gate->Initialize(GEngine));
	Gate->Close();
	FApp::SetDeltaTime(0.25);
	TestTrue(TEXT("a closed Frame Gate returns control to the host Engine"), Gate->UpdateTimeStep(GEngine));
	Gate->Shutdown(GEngine);
	FApp::SetDeltaTime(OriginalDeltaTime);
	AddInfo(TEXT("[VERIFY] AC-U5-UNIT-002: closed Frame Gate returns timing ownership to the host"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSessionCommandLineTest,
	"UERL.Unit.Worker.SessionCommandLine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSessionCommandLineTest::RunTest(const FString& Parameters)
{
	FUERLWorkerLaunchConfig Config;
	FString Error;
	TestEqual(TEXT("ordinary UE process stays inactive"),
		UUERLSessionSubsystem::ParseCommandLine(TEXT("-game"), Config, Error),
		EUERLCommandLineParseResult::Inactive);

	TestEqual(TEXT("NONE launch contract is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7777 -uerlpresentation=none -nullrhi -unattended -nosound"), Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("NONE presentation selected"), Config.PresentationMode, EUERLPresentationMode::None);
	TestEqual(TEXT("command-line Worker owns its process"), Config.Ownership, EUERLSessionOwnership::Process);

	TestEqual(TEXT("performance output path is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7777 -uerlpresentation=none -nullrhi -unattended -nosound "
				"-uerlperformancepath=C:/run/worker_stage_latency.jsonl"), Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("performance output path is retained"), Config.Bridge.PerformancePath,
		FString(TEXT("C:/run/worker_stage_latency.jsonl")));

	TestEqual(TEXT("VIEWPORT launch contract is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7778 -uerlpresentation=viewport -windowed"), Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("VIEWPORT presentation selected"), Config.PresentationMode, EUERLPresentationMode::Viewport);

	TestEqual(TEXT("GAMEPLAY launch contract is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7782 -uerlpresentation=gameplay -windowed"), Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("GAMEPLAY preserves the map PlayerController"),
		Config.PresentationMode, EUERLPresentationMode::Gameplay);
	TestEqual(TEXT("GAMEPLAY rejects NullRHI"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7782 -uerlpresentation=gameplay -nullrhi"), Config, Error),
		EUERLCommandLineParseResult::Invalid);

	TestEqual(TEXT("explicit attach ownership is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=7779 -uerlpresentation=viewport -uerlattach"), Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("attach does not own the host process"), Config.Ownership, EUERLSessionOwnership::Attached);
	TestFalse(TEXT("ordinary attach does not auto-reattach"), Config.bAutoReattach);

	TestEqual(TEXT("explicit reattach with attach is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=0 -uerlportfile=C:/run/worker.port -uerlpresentation=none -nullrhi -unattended -nosound -uerlattach -uerlreattach"),
			Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("reattach keeps Attached ownership"), Config.Ownership, EUERLSessionOwnership::Attached);
	TestTrue(TEXT("reattach flag is retained"), Config.bAutoReattach);
	TestTrue(TEXT("reattach config is valid"), Config.IsValid());

	TestEqual(TEXT("reattach without attach is rejected"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=0 -uerlpresentation=none -nullrhi -unattended -nosound -uerlreattach"),
			Config, Error),
		EUERLCommandLineParseResult::Invalid);
	TestFalse(TEXT("process-owned reattach config is invalid"), Config.IsValid());

	TestEqual(TEXT("VIEWPORT rejects NullRHI"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-uerlport=7780 -uerlpresentation=viewport -nullrhi -uerlattach"), Config, Error),
		EUERLCommandLineParseResult::Invalid);
	TestEqual(TEXT("invalid attach still reports Attached ownership"),
		Config.Ownership, EUERLSessionOwnership::Attached);
	TestEqual(TEXT("NONE requires the complete process contract"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-uerlport=7781 -uerlpresentation=none -nullrhi"), Config, Error),
		EUERLCommandLineParseResult::Invalid);

	TestEqual(TEXT("ephemeral port 0 with -uerlportfile is accepted"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=0 -uerlportfile=C:/run/worker.port -uerlpresentation=none -nullrhi -unattended -nosound"),
			Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("ephemeral port 0 is retained"), Config.Bridge.Port, 0);
	TestEqual(TEXT("port file path is retained"), Config.PortFilePath, FString(TEXT("C:/run/worker.port")));

	TestEqual(TEXT("whole-token quoted Windows -uerlportfile with spaces is parsed"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=0 \"-uerlportfile=C:/Users/John Doe/AppData/Local/Temp/bridge.port\" -uerlpresentation=none -nullrhi -unattended -nosound"),
			Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("whole-token quoted port file path preserves spaces"),
		Config.PortFilePath, FString(TEXT("C:/Users/John Doe/AppData/Local/Temp/bridge.port")));

	TestEqual(TEXT("value-quoted -uerlportfile with spaces is parsed"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=0 -uerlportfile=\"C:/Users/Jane Doe/bridge.port\" -uerlpresentation=none -nullrhi -unattended -nosound"),
			Config, Error),
		EUERLCommandLineParseResult::Valid);
	TestEqual(TEXT("value-quoted port file path preserves spaces"),
		Config.PortFilePath, FString(TEXT("C:/Users/Jane Doe/bridge.port")));

	TestEqual(TEXT("negative port is rejected"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=-1 -uerlpresentation=none -nullrhi -unattended -nosound"), Config, Error),
		EUERLCommandLineParseResult::Invalid);
	TestEqual(TEXT("port above 65535 is rejected"),
		UUERLSessionSubsystem::ParseCommandLine(
			TEXT("-game -uerlport=65536 -uerlpresentation=none -nullrhi -unattended -nosound"), Config, Error),
		EUERLCommandLineParseResult::Invalid);
	AddInfo(TEXT("[VERIFY] AC-U5-UNIT-001: launch, viewport, and attach contracts are explicit"));
	return true;
}

#endif
