#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "PreviewScene.h"

#include "Misc/Paths.h"
#include "UERLPolicyController.h"
#include "../UERLPolicyControllerTestSupport.h"
#include "UERLSkeletalMeshRobotRuntime.h"
#include "Misc/FileHelper.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyControllerInternalTraceHookTest,
	"UERL.Unit.Policy.Controller.InternalTraceHook",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerInternalTraceHookTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPolicyControllerTestsPrivate;

	const FString ArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectContentDir() / TEXT("UERLHost/Policies/PhantomXContinuousSmooth.uerlpol"));
	if (!TestTrue(TEXT("PhantomX deploy artifact exists"), FPaths::FileExists(ArtifactPath)))
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("trace hook test world created"), World))
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	if (!TestNotNull(TEXT("WorldStatic ground created"), Ground))
	{
		return false;
	}

	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = ArtifactPath;
	Config.AssetPath = TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX");
	Config.GroundOrigin = FVector(0.0, 0.0, 0.0);
	Config.GroundNormal = FVector::UpVector;
	Config.TerrainQueryActors.Add(Ground);
	Config.InitialRootHeightMeters = 0.18;
	Config.bClaimAuthoredActor = false;

	FString Error;
	FUERLPolicyController Controller;
	if (!TestTrue(TEXT("controller initializes"), Controller.Initialize(*World, Config, Error)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("trace callback is initially unbound"), Controller.HasTraceStepCallback());

	FUERLPolicyCommands Commands;
	const float Vel0[] = { 0.25f, -0.1f, 0.05f };
	Commands.Set(TEXT("velocity"), Vel0);

	// Step without callback and bCaptureDiagnostics=false: zero diagnostic retention.
	TestTrue(TEXT("fast-path step succeeds without callback"),
		Controller.Step(Commands, FUERLControlTiming{ 0.02, 0.0 }, Error, false, true));
	TestTrue(TEXT("fast-path leaves LastPreviousAction empty"), Controller.LastPreviousAction().IsEmpty());
	TestTrue(TEXT("fast-path leaves LastCommands empty"), Controller.LastCommands().IsEmpty());

	struct FRecordedTrace
	{
		double ObsDt = 0.0;
		double SolverDt = 0.0;
		double Elapsed = 0.0;
		double InferenceMs = -1.0;
		bool bBootstrap = false;
		TArray<float> RawState;
		TArray<float> Observation;
		TArray<float> PreviousAction;
		TArray<float> Action;
		TArray<float> Targets;
		TArray<float> VelocityCmd;
	};
	TArray<FRecordedTrace> Recorded;
	Controller.SetTraceStepCallback([&Recorded](const FUERLPolicyStepTrace& Trace)
	{
		FRecordedTrace& Entry = Recorded.AddDefaulted_GetRef();
		Entry.ObsDt = Trace.ObservationDtSeconds;
		Entry.SolverDt = Trace.LastSolverStepSeconds;
		Entry.Elapsed = Trace.EpisodeElapsedSeconds;
		Entry.InferenceMs = Trace.InferenceTimeMs;
		Entry.bBootstrap = Trace.bBootstrap;
		Entry.RawState.Append(Trace.RawState.GetData(), Trace.RawState.Num());
		Entry.Observation.Append(Trace.Observation.GetData(), Trace.Observation.Num());
		Entry.PreviousAction.Append(Trace.PreviousAction.GetData(), Trace.PreviousAction.Num());
		Entry.Action.Append(Trace.Action.GetData(), Trace.Action.Num());
		Entry.Targets.Append(Trace.ActuatorTargets.GetData(), Trace.ActuatorTargets.Num());
		if (Trace.Commands)
		{
			if (const TArray<float>* Vel = Trace.Commands->Find(TEXT("velocity")))
			{
				Entry.VelocityCmd = *Vel;
			}
		}
	});
	TestTrue(TEXT("trace callback is bound"), Controller.HasTraceStepCallback());

	// Reset must preserve the callback while clearing history buffers.
	Controller.Reset();
	TestTrue(TEXT("Reset preserves trace callback"), Controller.HasTraceStepCallback());

	TestTrue(TEXT("bootstrap step succeeds with callback"),
		Controller.Step(Commands, FUERLControlTiming{ 0.02, 0.0 }, Error, false, true));
	TestTrue(TEXT("step 1 succeeds with callback"),
		Controller.Step(Commands, FUERLControlTiming{ 0.02, 0.005 }, Error, false, false));
	TestTrue(TEXT("step 2 succeeds with callback"),
		Controller.Step(Commands, FUERLControlTiming{ 0.02, 0.005 }, Error, false, false));

	if (!TestEqual(TEXT("3 trace snapshots captured"), Recorded.Num(), 3))
	{
		return false;
	}
	TestTrue(TEXT("snapshot 0 is bootstrap"), Recorded[0].bBootstrap);
	TestFalse(TEXT("snapshot 1 is not bootstrap"), Recorded[1].bBootstrap);
	TestFalse(TEXT("snapshot 2 is not bootstrap"), Recorded[2].bBootstrap);
	TestTrue(TEXT("bootstrap elapsed is 0"), FMath::IsNearlyEqual(Recorded[0].Elapsed, 0.0, 1.0e-9));
	TestTrue(TEXT("step 1 elapsed is 0.02"), FMath::IsNearlyEqual(Recorded[1].Elapsed, 0.02, 1.0e-9));
	TestTrue(TEXT("step 2 elapsed is 0.04"), FMath::IsNearlyEqual(Recorded[2].Elapsed, 0.04, 1.0e-9));
	TestTrue(TEXT("inference timing is non-negative"), Recorded[0].InferenceMs >= 0.0 && Recorded[1].InferenceMs >= 0.0);
	TestEqual(TEXT("commands propagated to trace"), Recorded[0].VelocityCmd.Num(), 3);
	if (Recorded[0].VelocityCmd.Num() == 3)
	{
		TestTrue(TEXT("command values match supplied velocity"),
			FMath::IsNearlyEqual(Recorded[0].VelocityCmd[0], 0.25f)
			&& FMath::IsNearlyEqual(Recorded[0].VelocityCmd[1], -0.1f)
			&& FMath::IsNearlyEqual(Recorded[0].VelocityCmd[2], 0.05f));
	}

	bool bBootstrapPrevZero = !Recorded[0].PreviousAction.IsEmpty();
	for (float Value : Recorded[0].PreviousAction)
	{
		bBootstrapPrevZero = bBootstrapPrevZero && Value == 0.0f;
	}
	TestTrue(TEXT("bootstrap trace PreviousAction is all zeros"), bBootstrapPrevZero);
	TestEqual(TEXT("step 1 PreviousAction matches step 0 Action before overwrite"),
		Recorded[1].PreviousAction, Recorded[0].Action);
	TestEqual(TEXT("step 2 PreviousAction matches step 1 Action before overwrite"),
		Recorded[2].PreviousAction, Recorded[1].Action);
	TestEqual(TEXT("step 2 RawState matches LastRawState"), Recorded[2].RawState, Controller.LastRawState());
	TestEqual(TEXT("step 2 Observation matches LastObservation"), Recorded[2].Observation, Controller.LastObservation());
	TestEqual(TEXT("step 2 Action matches LastAction"), Recorded[2].Action, Controller.LastAction());
	TestEqual(TEXT("step 2 Targets match LastActuatorTargets"), Recorded[2].Targets, Controller.LastActuatorTargets());
	TestTrue(TEXT("bCaptureDiagnostics=false still keeps LastPreviousAction empty"),
		Controller.LastPreviousAction().IsEmpty());

	// Unbinding stops invocation cleanly.
	Controller.SetTraceStepCallback(nullptr);
	TestFalse(TEXT("trace callback is unbound after nullptr"), Controller.HasTraceStepCallback());
	TestTrue(TEXT("step after unbind succeeds"),
		Controller.Step(Commands, FUERLControlTiming{ 0.02, 0.005 }, Error, false, false));
	TestEqual(TEXT("no additional trace captured after unbind"), Recorded.Num(), 3);

	// Shutdown clears any bound callback.
	Controller.SetTraceStepCallback([&Recorded](const FUERLPolicyStepTrace&) { Recorded.AddDefaulted(); });
	TestTrue(TEXT("rebound callback active before Shutdown"), Controller.HasTraceStepCallback());
	Controller.Shutdown();
	TestFalse(TEXT("Shutdown clears trace callback"), Controller.HasTraceStepCallback());
	return true;
}

#endif
