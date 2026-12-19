#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "PreviewScene.h"

#include "Misc/Paths.h"
#include "UERLPolicyController.h"
#include "../UERLPolicyControllerTestSupport.h"
#include "../UERLPolicyArtifactFixture.h"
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
	Mesh->SetWorldScale3D(FVector(10, 10, 1));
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

	FUERLPolicyCommands EmptyCommands;
	TestFalse(TEXT("Step rejects missing command channel"), Controller.Step(EmptyCommands, Timing, Error));
	TestTrue(TEXT("missing-channel error names velocity"), Error.Contains(TEXT("velocity")));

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
	FUERLPolicyControllerHotSwapFailureAtomicityTest,
	"UERL.Integration.Policy.Controller.HotSwapFailureDoesNotCorruptOrReportCleanRecovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyControllerHotSwapFailureAtomicityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPolicyControllerTestsPrivate;

	const FString ArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectContentDir() / TEXT("UERLHost/Policies/PhantomXContinuousSmooth.uerlpol"));
	TArray<uint8> ValidBytes;
	if (!TestTrue(TEXT("Loaded PhantomX artifact bytes"), FFileHelper::LoadFileToArray(ValidBytes, *ArtifactPath)))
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
	if (!TestNotNull(TEXT("world created"), World)) { return false; }
	AActor* Ground = SpawnGround(*World);
	if (!TestNotNull(TEXT("ground created"), Ground)) { return false; }

	USkeletalMesh* PhantomXMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX"));
	if (!TestNotNull(TEXT("Loaded PhantomX mesh"), PhantomXMesh)) { return false; }
	AActor* RobotActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector(0.0, 0.0, 20.0), FRotator::ZeroRotator);
	USkeletalMeshComponent* MeshComp = NewObject<USkeletalMeshComponent>(RobotActor);
	RobotActor->SetRootComponent(MeshComp);
	MeshComp->SetSkeletalMeshAsset(PhantomXMesh);
	MeshComp->SetPhysicsAsset(PhantomXMesh->GetPhysicsAsset(), true);
	MeshComp->SetMobility(EComponentMobility::Movable);
	MeshComp->SetWorldLocation(FVector(0.0, 0.0, 20.0));
	MeshComp->RegisterComponent();

	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = ArtifactPath;
	Config.AssetPath = TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX");
	Config.GroundOrigin = FVector(0.0, 0.0, 0.0);
	Config.GroundNormal = FVector::UpVector;
	Config.TerrainQueryActors.Add(Ground);
	Config.InitialRootHeightMeters = 0.18;
	Config.bClaimAuthoredActor = true;
	Config.ClaimedMesh = MeshComp;

	FString Error;
	FUERLPolicyController Controller;
	if (!TestTrue(TEXT("Initialize succeeds"), Controller.Initialize(*World, Config, Error)))
	{
		AddError(Error);
		return false;
	}
	FUERLPolicyCommands Commands;
	const float Vel[] = { 0.2f, 0.0f, 0.0f };
	Commands.Set(TEXT("velocity"), Vel);
	if (!TestTrue(TEXT("Bootstrap succeeds"), Controller.Step(Commands, { 0.02, 0.0 }, Error, true, true)))
	{
		AddError(Error);
		return false;
	}

	const TArray<uint8> InvalidBytes = { 0x01, 0x02, 0x03 };
	FString RejectErr;
	TestFalse(
		TEXT("HotSwap rejects malformed candidate bytes atomically"),
		Controller.HotSwap(*World, InvalidBytes, Config, RejectErr));
	TestTrue(TEXT("Rejected HotSwap keeps controller initialized"), Controller.IsInitialized());
	TestTrue(
		TEXT("Active controller continues stepping after rejected HotSwap"),
		Controller.Step(Commands, { 0.02, 0.005 }, Error, true, false));

	if (!TestTrue(TEXT("ResetPose captures original reference"), Controller.ResetToReferencePose(Error)))
	{
		AddError(Error);
		return false;
	}
	TArray<float> OriginalPose;
	if (!TestTrue(TEXT("Read original reference state"), Controller.CollectState(OriginalPose, Error)))
	{
		AddError(Error);
		return false;
	}
	const TArray<FUERLFieldDescriptor> OriginalFields = Controller.GetSelectedStateFields();
	using namespace UERLPolicyArtifactTestsPrivate;
	for (const bool bChangeMode : { false, true })
	{
		TSharedPtr<FJsonObject> Root;
		if (!TestTrue(TEXT("Read valid candidate manifest"), ReadArtifactJson(ValidBytes, Root, Error)))
		{
			AddError(Error);
			return false;
		}
		const auto& Runtime = Root->GetObjectField(TEXT("robot_runtime"));
		TArray<TSharedPtr<FJsonValue>> CandidateActuators = Runtime->GetArrayField(TEXT("actuators"));
		if (!TestTrue(TEXT("PhantomX has distinct actuator slots"), CandidateActuators.Num() >= 2))
		{
			return false;
		}
		if (bChangeMode)
		{
			CandidateActuators[0]->AsObject()->SetNumberField(TEXT("stiffness"), 0.0);
			CandidateActuators[0]->AsObject()->SetStringField(TEXT("target_mode"), TEXT("effort"));
			CandidateActuators[0]->AsObject()->SetStringField(TEXT("unit"), TEXT("N*m"));
		}
		else
		{
			CandidateActuators.Swap(0, 1);
			CandidateActuators[0]->AsObject()->SetNumberField(TEXT("index"), 0);
			CandidateActuators[1]->AsObject()->SetNumberField(TEXT("index"), 1);
			const auto& Columns = Root->GetArrayField(TEXT("action_columns"));
			for (int32 Index = 0; Index < 2; ++Index)
			{
				Columns[Index]->AsObject()->SetStringField(TEXT("joint"),
					CandidateActuators[Index]->AsObject()->GetStringField(TEXT("joint")));
			}
		}
		Runtime->SetArrayField(TEXT("actuators"), MoveTemp(CandidateActuators));
		TArray<uint8> CandidateBytes;
		if (!TestTrue(TEXT("Repack valid candidate manifest with the original ONNX"),
			RewriteArtifactJson(ValidBytes, Root.ToSharedRef(), CandidateBytes, Error)))
		{
			AddError(Error);
			return false;
		}
		if (!TestTrue(TEXT("Original policy drives robot before incompatible swap"),
			Controller.Step(Commands, { 0.02, 0.0 }, Error, true, true)))
		{
			AddError(Error);
			return false;
		}
		const TArray<float> OriginalTargets = Controller.LastActuatorTargets();
		const bool bSwapped = Controller.HotSwap(*World, CandidateBytes, Config, Error);
		TestFalse(bChangeMode ? TEXT("HotSwap rejects switching position to effort")
			: TEXT("HotSwap rejects a permutation of the same joints"), bSwapped);
		TestTrue(TEXT("Rejection identifies actuator incompatibility"), Error.Contains(TEXT("actuator")));
		TestTrue(TEXT("Rejected candidate preserves the active targets"), Controller.LastActuatorTargets() == OriginalTargets);
		if (!TestTrue(TEXT("ResetPose works after incompatible candidate"), Controller.ResetToReferencePose(Error)))
		{
			AddError(Error);
			return false;
		}
		TArray<float> Current;
		if (!TestTrue(TEXT("Read rejected-swap reference state"), Controller.CollectState(Current, Error))
			|| !TestEqual(TEXT("State layout remains the original one"), Current.Num(), OriginalPose.Num()))
		{
			return false;
		}
		int32 Offset = 0;
		int32 CheckedJoints = 0;
		for (const FUERLFieldDescriptor& Field : OriginalFields)
		{
			if (Field.Observation.Type == EUERLObservationType::JointPosition)
			{
				TestTrue(*FString::Printf(TEXT("ResetPose retains %s"), *Field.Name.ToString()),
					FMath::IsNearlyEqual(OriginalPose[Offset], Current[Offset], 1.0e-4f));
				++CheckedJoints;
			}
			Offset += Field.Width;
		}
		TestTrue(TEXT("ResetPose compared multiple articulated joint positions"), CheckedJoints > 1);
		if (bSwapped && !Controller.HotSwap(*World, ValidBytes, Config, Error))
		{
			AddError(Error);
			return false;
		}
	}
	TestTrue(TEXT("Original policy still evaluates after both rejections"),
		Controller.Step(Commands, { 0.02, 0.0 }, Error, true, true));

	RobotActor->Destroy();
	FString SwapErr;
	const bool bSwapOk = Controller.HotSwap(*World, ValidBytes, Config, SwapErr);
	TestFalse(TEXT("HotSwap fails when live binding was destroyed before reconfigure"), bSwapOk);
	TestFalse(TEXT("Failed HotSwap shuts down controller instead of claiming recovery"),
		Controller.IsInitialized());
	return true;
}

#endif
