#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "PreviewScene.h"

#include "Misc/Paths.h"
#include "UERLPolicyController.h"
#include "UERLSkeletalMeshRobotRuntime.h"
#include "Misc/FileHelper.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLDeclaredInputGameTest,
	"UERL.Integration.Policy.DeclaredInputs.GameContract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUERLDeclaredInputGameTest::RunTest(const FString&)
{
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	if (!TestNotNull(TEXT("world"), World)) { return false; }
	AStaticMeshActor* Ground = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(),
		FVector(0, 0, -75), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("ground"), Ground)) { return false; }
	auto* Mesh = Ground->GetStaticMeshComponent();
	Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
	Mesh->SetMobility(EComponentMobility::Static);
	Mesh->SetWorldScale3D(FVector(10, 10, 1)); // Top is exactly -25 cm; CartPole root is at zero.
	Mesh->SetCollisionObjectType(ECC_WorldStatic);
	Mesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("../tests/parity/cases/inputs/controller_inputs.uerlpol"));
	Config.AssetPath = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");
	Config.bClaimAuthoredActor = false;
	Config.TerrainQueryActors.Add(Ground);
	FUERLPolicyController Controller;
	FString Error;
	if (!TestTrue(*FString::Printf(TEXT("initialize: %s"), *Error), Controller.Initialize(*World, Config, Error)))
	{ AddError(Error); return false; }
	FUERLPolicyCommands Commands; const float Zero[] = {0}; Commands.Set(TEXT("velocity"), Zero);
	if (!TestTrue(TEXT("bootstrap with declared inputs"), Controller.Step(Commands, {1.0/60.0, 0}, Error, false, true)))
	{ AddError(Error); return false; }
	TestEqual(TEXT("selected raw state width"), Controller.LastRawState().Num(), 2);
	TestTrue(TEXT("ray clearance in metres"), FMath::IsNearlyEqual(Controller.LastRawState()[0], 0.25f, 1.e-5f));
	TestTrue(TEXT("state adapter scalar at reference pose"), FMath::IsNearlyZero(Controller.LastRawState()[1], 1.e-5f));
	TestTrue(TEXT("plan consumes ray"), FMath::IsNearlyEqual(Controller.LastObservation()[0], 0.25f, 1.e-5f));
	TestTrue(TEXT("reviewed ONNX identity output"), FMath::IsNearlyEqual(Controller.LastAction()[0], 0.25f, 2.e-5f));
	Controller.Reset();
	TestTrue(TEXT("reset permits fresh bootstrap"), Controller.Step(Commands, {1.0/60.0, 0}, Error, false, true));
	Controller.Shutdown();
	Config.TerrainQueryActors.Reset();
	Config.GroundTraceChannel = ECC_GameTraceChannel1;
	Mesh->SetCollisionObjectType(ECC_WorldDynamic);
	Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
	Mesh->SetCollisionResponseToChannel(ECC_GameTraceChannel1, ECR_Block);
	Mesh->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
	if (!TestTrue(TEXT("deployment declared inputs bind via GroundTraceChannel when TerrainQueryActors is empty"),
		Controller.Initialize(*World, Config, Error)))
	{ AddError(Error); return false; }
	if (!TestTrue(TEXT("deployment declared inputs sample GroundTraceChannel floor"),
		Controller.Step(Commands, {1.0/60.0, 0}, Error, false, true)))
	{ AddError(Error); return false; }
	TestTrue(TEXT("deployment GroundTraceChannel ray clearance matches 0.25m"),
		FMath::IsNearlyEqual(Controller.LastRawState()[0], 0.25f, 1.e-5f));
	Controller.Shutdown();
	Config.GroundTraceChannel = ECC_GameTraceChannel2;
	if (!TestTrue(TEXT("initialization succeeds before trace sampling even if channel has no floor yet"),
		Controller.Initialize(*World, Config, Error)))
	{ AddError(Error); return false; }
	TestFalse(TEXT("sampling missing GroundTraceChannel ground fails cleanly"),
		Controller.Step(Commands, {1.0/60.0, 0}, Error, false, true));
	Controller.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLFreshExportGameTest,
	"UERL.E2E.Policy.FreshExport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUERLFreshExportGameTest::RunTest(const FString&)
{
	// The owning Python E2E must supply its newly trained/exported CartPole policy.
	FString SmokeArtifact;
	if (!TestTrue(TEXT("fresh artifact argument is required"),
		FParse::Value(FCommandLine::Get(), TEXT("uerlinputartifact="), SmokeArtifact))) { return false; }
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	if (!TestNotNull(TEXT("world"), World)) { return false; }
	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = SmokeArtifact;
	Config.AssetPath = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");
	Config.bClaimAuthoredActor = false;
	FUERLPolicyController Controller;
	FString Error;
	if (!TestTrue(TEXT("fresh training export initializes"), Controller.Initialize(*World, Config, Error)))
	{ AddError(Error); return false; }
	TestTrue(TEXT("fresh policy bootstrap inference"), Controller.Step({}, {1.0/60.0, 0}, Error, false, true));
	TestEqual(TEXT("CartPole observation width"), Controller.LastObservation().Num(), 4);
	TestEqual(TEXT("CartPole action width"), Controller.LastAction().Num(), 1);
	for (float Value : Controller.LastAction()) { TestTrue(TEXT("finite fresh inference"), FMath::IsFinite(Value)); }
	Controller.Shutdown();
	return true;
}

namespace UERLPolicyControllerTestsPrivate
{
	constexpr TCHAR CartPoleRobotAsset[] = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");

	bool ResolveControllerCorpusPath(FString& OutPath, FString& OutError)
	{
		TArray<FString> Candidates;
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(),
			TEXT(".."),
			TEXT("tests"),
			TEXT("parity"),
			TEXT("cases"),
			TEXT("controller"),
			TEXT("cartpole_controller.uerlpol"))));
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(),
			TEXT("tests"),
			TEXT("parity"),
			TEXT("cases"),
			TEXT("controller"),
			TEXT("cartpole_controller.uerlpol"))));

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}

		OutError = TEXT("controller corpus artifact not found; tried:");
		for (const FString& Candidate : Candidates)
		{
			OutError += FString::Printf(TEXT("\n  %s"), *Candidate);
		}
		return false;
	}

	AActor* SpawnGround(UWorld& World)
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return nullptr;
		}
		AStaticMeshActor* Ground = World.SpawnActor<AStaticMeshActor>(
			AStaticMeshActor::StaticClass(), FVector(0.0, 0.0, -50.0), FRotator::ZeroRotator);
		if (!Ground)
		{
			return nullptr;
		}
		UStaticMeshComponent* Component = Ground->GetStaticMeshComponent();
		Component->SetStaticMesh(Cube);
		Component->SetMobility(EComponentMobility::Static);
		Component->SetCollisionObjectType(ECC_WorldStatic);
		Component->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
		Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Component->SetWorldScale3D(FVector(10.0, 10.0, 0.5));
		return Ground;
	}

	/**
	 * Structural proof that the caller cannot enumerate actuators/observations:
	 * FUERLPolicyControllerConfig has only ArtifactPath / AssetPath / placement.
	 * sizeof comparison against a type that *would* carry those lists catches
	 * accidental reintroduction of caller-enumerated fields.
	 */
	struct FForbiddenCallerEnumeratedConfig
	{
		FString ArtifactPath;
		FString AssetPath;
		FVector GroundOrigin = FVector::ZeroVector;
		FVector GroundNormal = FVector::UpVector;
		TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
		double InitialRootHeightMeters = 0.0;
		bool bClaimAuthoredActor = false;
		USkeletalMeshComponent* ClaimedMesh = nullptr;
		FTransform PlacementTransform = FTransform::Identity;
		bool bHasPlacementTransform = false;
		TArray<FUERLSkeletalMeshRuntimeActuator> Actuators;
		TArray<FUERLSkeletalMeshRuntimeObservation> Observations;
	};

	static_assert(
		sizeof(FUERLPolicyControllerConfig) < sizeof(FForbiddenCallerEnumeratedConfig),
		"FUERLPolicyControllerConfig must not grow caller-enumerated actuator/observation lists");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyControllerResetBuffersTest,
	"UERL.Unit.Policy.Controller.ResetClearsPreviousAction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerResetBuffersTest::RunTest(const FString& Parameters)
{
	FUERLPolicyController Controller;
	Controller.ActivePipeline.PreviousAction = {0.75f, -0.25f};

	Controller.Reset();

	if (!TestEqual(TEXT("Reset preserves previous-action width"), Controller.ActivePipeline.PreviousAction.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("Reset clears positive previous action"), Controller.ActivePipeline.PreviousAction[0], 0.0f);
	TestEqual(TEXT("Reset clears negative previous action"), Controller.ActivePipeline.PreviousAction[1], 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyControllerInitializeFromArtifactTest,
	"UERL.Integration.Policy.Controller.AC_UE_INT_POLICY_001.InitializeDerivesRuntimeFromArtifact",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerInitializeFromArtifactTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyControllerTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLPolicy"));
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));

	FString ArtifactPath;
	FString Error;
	TestTrue(TEXT("resolve controller corpus artifact"), ResolveControllerCorpusPath(ArtifactPath, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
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
	TestNotNull(TEXT("controller test world created"), World);
	if (!World)
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("WorldStatic ground created"), Ground);
	if (!Ground)
	{
		return false;
	}

	// Arrange — caller supplies only artifact path + asset path (+ placement).
	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = ArtifactPath;
	Config.AssetPath = CartPoleRobotAsset;
	Config.GroundOrigin = FVector(0.0, 0.0, 0.0);
	Config.GroundNormal = FVector::UpVector;
	Config.TerrainQueryActors.Add(Ground);
	Config.InitialRootHeightMeters = 0.05;

	FUERLPolicyController Controller;
	TestTrue(TEXT("Initialize succeeds from artifact-derived runtime"), Controller.Initialize(*World, Config, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("controller is initialized"), Controller.IsInitialized());

	// Assert — RequiredCommands match artifact command ops (velocity width 1).
	const TArray<FUERLPolicyCommandChannel>& Required = Controller.RequiredCommands();
	TestEqual(TEXT("RequiredCommands count"), Required.Num(), 1);
	if (Required.Num() == 1)
	{
		TestEqual(TEXT("RequiredCommands[0].Name"), Required[0].Name, FName(TEXT("velocity")));
		TestEqual(TEXT("RequiredCommands[0].Width"), Required[0].Width, 1);
	}

	AddInfo(TEXT(
		"[VERIFY] AC_UE_INT_POLICY_001: Initialize derived observations/actuators from "
		"artifact plans + robot_runtime; caller config has no enumeration fields"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyControllerStepFiniteAndCommandsTest,
	"UERL.Integration.Policy.Controller.AC_UE_INT_POLICY_002.StepFiniteAndRequiredCommands",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerStepFiniteAndCommandsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyControllerTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLPolicy"));
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));

	FString ArtifactPath;
	FString Error;
	TestTrue(TEXT("resolve controller corpus artifact"), ResolveControllerCorpusPath(ArtifactPath, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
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
	TestNotNull(TEXT("controller step world created"), World);
	if (!World)
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("WorldStatic ground created"), Ground);
	if (!Ground)
	{
		return false;
	}

	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = ArtifactPath;
	Config.AssetPath = CartPoleRobotAsset;
	Config.GroundOrigin = FVector(0.0, 0.0, 0.0);
	Config.GroundNormal = FVector::UpVector;
	Config.TerrainQueryActors.Add(Ground);
	Config.InitialRootHeightMeters = 0.05;

	FUERLPolicyController Controller;
	TestTrue(TEXT("Initialize succeeds"), Controller.Initialize(*World, Config, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	const TArray<FUERLPolicyCommandChannel>& Required = Controller.RequiredCommands();
	TestEqual(TEXT("RequiredCommands match artifact"), Required.Num(), 1);
	TestTrue(
		TEXT("RequiredCommands reports velocity/1"),
		Required.Num() == 1 && Required[0].Name == FName(TEXT("velocity")) && Required[0].Width == 1);

	FUERLPolicyCommands Commands;
	const float VelocityValues[] = {0.0f};
	Commands.Set(TEXT("velocity"), VelocityValues);
	const FUERLControlTiming Timing{0.0166667, 0.0083333};

	for (int32 StepIndex = 0; StepIndex < 5; ++StepIndex)
	{
		TestTrue(
			*FString::Printf(TEXT("Step %d succeeds with finite state"), StepIndex),
			Controller.Step(Commands, Timing, Error));
		if (!Error.IsEmpty())
		{
			AddError(Error);
			return false;
		}
	}
	TestTrue(
		TEXT("controller records the current observation and solver-step timing"),
		FMath::IsNearlyEqual(Controller.LastControlTiming().ObservationDtSeconds, Timing.ObservationDtSeconds, 1.0e-9)
			&& FMath::IsNearlyEqual(Controller.LastControlTiming().LastSolverStepSeconds, Timing.LastSolverStepSeconds, 1.0e-9));
	TestEqual(TEXT("default control steps do not retain previous-action diagnostics"), Controller.LastPreviousAction().Num(), 0);
	TestEqual(TEXT("default control steps do not retain command diagnostics"), Controller.LastCommands().Num(), 0);
	TestTrue(TEXT("explicit diagnostic capture succeeds"), Controller.Step(Commands, Timing, Error, true));
	TestTrue(TEXT("explicit capture retains the consumed previous-action vector"),
		Controller.LastPreviousAction().Num() == Controller.LastAction().Num());
	TestEqual(TEXT("explicit capture retains the required command channels"),
		Controller.LastCommands().Num(), Required.Num());
	TestTrue(TEXT("a later default step succeeds with diagnostics disabled"), Controller.Step(Commands, Timing, Error));
	TestEqual(TEXT("disabling capture clears the prior action diagnostic"), Controller.LastPreviousAction().Num(), 0);
	TestEqual(TEXT("disabling capture clears prior command diagnostics"), Controller.LastCommands().Num(), 0);

	// Missing command channel must error (no silent zero-fill).
	FUERLPolicyCommands EmptyCommands;
	TestFalse(TEXT("Step rejects missing command channel"), Controller.Step(EmptyCommands, Timing, Error));
	TestTrue(TEXT("missing-channel error names velocity"), Error.Contains(TEXT("velocity")));

	// Wrong width must error.
	FUERLPolicyCommands WideCommands;
	const float WideValues[] = {0.0f, 1.0f};
	WideCommands.Set(TEXT("velocity"), WideValues);
	TestFalse(TEXT("Step rejects wrong command width"), Controller.Step(WideCommands, Timing, Error));
	TestTrue(TEXT("wrong-width error mentions width"), Error.Contains(TEXT("width")));
	FUERLControlTiming InvalidTiming = Timing;
	InvalidTiming.LastSolverStepSeconds = 0.0;
	TestFalse(TEXT("Step rejects missing solver-step timing"), Controller.Step(Commands, InvalidTiming, Error));
	TestTrue(TEXT("invalid timing error is diagnostic"), Error.Contains(TEXT("timing")));

	Controller.Reset();
	TestTrue(TEXT("Reset leaves controller initialized"), Controller.IsInitialized());

	AddInfo(TEXT(
		"[VERIFY] AC_UE_INT_POLICY_002: control steps stay finite-path; RequiredCommands "
		"match artifact; missing/wrong-width commands fail"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyControllerPhantomXPursuitLoopTest,
	"UERL.Integration.Policy.Controller.AC_UE_INT_POLICY_003.PhantomXPursuitControlLoop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerPhantomXPursuitLoopTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyControllerTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLPolicy"));
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));

	const FString ArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectContentDir() / TEXT("UERLHost/Policies/PhantomXContinuousSmooth.uerlpol"));
	TestTrue(TEXT("PhantomX deploy artifact exists"), FPaths::FileExists(ArtifactPath));
	if (!FPaths::FileExists(ArtifactPath))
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
	TestNotNull(TEXT("pursuit controller test world created"), World);
	if (!World)
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("WorldStatic ground created"), Ground);
	if (!Ground)
	{
		return false;
	}

	// Arrange — same host-facing config surface as the deployment component.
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
	TestTrue(TEXT("Initialize succeeds for PhantomX deploy artifact"), Controller.Initialize(*World, Config, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	const TArray<FUERLPolicyCommandChannel>& Required = Controller.RequiredCommands();
	TestEqual(TEXT("RequiredCommands count (subsystem velocity channel)"), Required.Num(), 1);
	TestTrue(
		TEXT("RequiredCommands reports velocity/3 as subsystem provides"),
		Required.Num() == 1 && Required[0].Name == FName(TEXT("velocity")) && Required[0].Width == 3);

	// Act — host supplies pursuit commands (zeros stand in for no player pawn).
	FUERLPolicyCommands Commands;
	const float VelocityValues[] = {0.0f, 0.0f, 0.0f};
	Commands.Set(TEXT("velocity"), VelocityValues);
	const FUERLControlTiming Timing{0.02, 0.0083333};

	for (int32 StepIndex = 0; StepIndex < 5; ++StepIndex)
	{
		TestTrue(
			*FString::Printf(TEXT("PhantomX Step %d succeeds with finite state"), StepIndex),
			Controller.Step(Commands, Timing, Error));
		if (!Error.IsEmpty())
		{
			AddError(Error);
			return false;
		}
	}

	AddInfo(TEXT(
		"[VERIFY] AC_UE_INT_POLICY_003: pursuit demo control loop starts, runs steps with "
		"finite state, and velocity command channel is host-supplied. Visual chase/no-fall "
		"on Stylized_Egypt_Demo is not asserted here."));
	return true;
}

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
