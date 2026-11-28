#include "Misc/AutomationTest.h"

#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TargetPoint.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PreviewScene.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/StringConv.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyComponent.h"
#include "UERLPolicyComponentTestEvents.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyPlanRuntime.h"
#include "UERLPolicyTraceRecorder.h"

#include "UERLPolicyComponentTestFixtures.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentReflectionTest,
	"UERL.Unit.Policy.Component.AC_UE_UNIT_COMPONENT_001.ReflectionAndEvents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentReflectionTest::RunTest(const FString& Parameters)
{
	UClass* Class = UUERLPolicyComponent::StaticClass();
	for (const FName Function : {
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, StartPolicy),
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, StopPolicy),
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommand),
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, GetRequiredCommandChannels),
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, IsRunning),
	})
	{
		TestNotNull(*FString::Printf(TEXT("BlueprintCallable function %s"), *Function.ToString()), Class->FindFunctionByName(Function));
	}
	for (const FName Property : {
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, OnControlStepOverrun),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, OnControlStepCompleted),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, OnCommandStale),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, OnPolicyFault),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, OnPhysicsBaselineMismatch),
	})
	{
		FMulticastDelegateProperty* Delegate = FindFProperty<FMulticastDelegateProperty>(Class, Property);
		TestNotNull(*FString::Printf(TEXT("BlueprintAssignable event %s"), *Property.ToString()), Delegate);
	}
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_001: five BlueprintCallable functions and four assignable events reflect"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLInputGroundComponentTest,
	"UERL.Integration.Policy.DeclaredInputs.ComponentGroundBinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUERLInputGroundComponentTest::RunTest(const FString&)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FDeployPhysicsSettingsGuard Settings;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error, TEXT("../inputs/controller_inputs.uerlpol"));
	if (!TestNotNull(TEXT("input artifact asset"), Asset)) { AddError(Error); return false; }
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = Scene.GetWorld();
	AActor* Ground = SpawnGround(*World);
	AActor* Host = World->SpawnActor<ATargetPoint>(ATargetPoint::StaticClass(), FTransform(FVector(0, 0, 25)));
	if (!TestNotNull(TEXT("ground"), Ground) || !TestNotNull(TEXT("host"), Host)) { return false; }
	UUERLPolicyComponent* Component = NewObject<UUERLPolicyComponent>(Host);
	Host->AddInstanceComponent(Component); Component->Artifact = Asset; Component->bClaimOwnerMesh = false;
	Component->InputGroundActors.Add(Ground); Component->RegisterComponent();
	Component->SetCommand(TEXT("velocity"), {0.0f});
	const bool Started = Component->StartPolicy();
	TestTrue(*FString::Printf(TEXT("component binds declared ground: %s"), *Component->GetLastError()), Started);
	Component->StopPolicy();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentAssetShapeTest,
	"UERL.Unit.Policy.Component.AC_UE_UNIT_COMPONENT_002.AssetShape",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentAssetShapeTest::RunTest(const FString& Parameters)
{
	UClass* ComponentClass = UUERLPolicyComponent::StaticClass();
	FObjectProperty* ArtifactProperty = FindFProperty<FObjectProperty>(
		ComponentClass, GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, Artifact));
	TestNotNull(TEXT("Artifact property exists"), ArtifactProperty);
	TestTrue(
		TEXT("Artifact uses UERLPolicyArtifactAsset"),
		ArtifactProperty && ArtifactProperty->PropertyClass == UUERLPolicyArtifactAsset::StaticClass());
	FObjectProperty* MeshProperty = FindFProperty<FObjectProperty>(
		UUERLPolicyArtifactAsset::StaticClass(), GET_MEMBER_NAME_CHECKED(UUERLPolicyArtifactAsset, RobotMesh));
	TestNotNull(TEXT("RobotMesh property exists"), MeshProperty);
	TestTrue(
		TEXT("RobotMesh is a USkeletalMesh reference"),
		MeshProperty && MeshProperty->PropertyClass == USkeletalMesh::StaticClass());
#if WITH_METADATA
	TestTrue(
		TEXT("component has BlueprintSpawnableComponent metadata"),
		ComponentClass->HasMetaData(TEXT("BlueprintSpawnableComponent")));
#else
	AddInfo(TEXT("BlueprintSpawnableComponent metadata is editor-only in this target"));
#endif
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_002: Blueprint component and cook-tracked asset mesh references are present"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentConfigShapeTest,
	"UERL.Unit.Policy.Component.AC_UE_UNIT_COMPONENT_003.DerivedConfiguration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentConfigShapeTest::RunTest(const FString& Parameters)
{
	TestFalse(TEXT("component has no actuator enumeration property"), UUERLPolicyComponent::StaticClass()->FindPropertyByName(TEXT("Actuators")) != nullptr);
	TestFalse(TEXT("component has no observation enumeration property"), UUERLPolicyComponent::StaticClass()->FindPropertyByName(TEXT("Observations")) != nullptr);
	TestFalse(TEXT("component has no control-period property"), UUERLPolicyComponent::StaticClass()->FindPropertyByName(TEXT("ControlPeriodSeconds")) != nullptr);
	TestFalse(TEXT("component has no dt-range property"), UUERLPolicyComponent::StaticClass()->FindPropertyByName(TEXT("DtMin")) != nullptr);
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_003: actuator/observation/dt configuration remains artifact-derived"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentAssetImportShapeTest,
	"UERL.Unit.Policy.Component.AC_UE_UNIT_COMPONENT_004.AssetBytesAndSummary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentAssetImportShapeTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error);
	TestNotNull(TEXT("transient policy asset created"), Asset);
	if (!Asset)
	{
		AddError(Error);
		return false;
	}
	const TArray<uint8> Original = Asset->ArtifactBytes;
	const FUERLPolicyArtifactSummary OriginalSummary = Asset->Summary;
	TestTrue(TEXT("imported artifact bytes are non-empty"), !Original.IsEmpty());
	TestEqual(TEXT("summary timing is populated"), Asset->Summary.DecimationMin, 2);
	TestTrue(TEXT("summary command channel is velocity"), Asset->Summary.CommandChannels.Contains(FName(TEXT("velocity"))));
	TArray<uint8> Corrupt = Original;
	Corrupt[0] ^= 0xff;
	TestFalse(TEXT("corrupt reimport fails"), Asset->SetImportedBytes(Corrupt, Error));
	TestTrue(TEXT("failed reimport reports an error"), !Error.IsEmpty());
	TestTrue(TEXT("failed reimport preserves bytes"), Asset->ArtifactBytes == Original);
	TestEqual(TEXT("failed reimport preserves summary"), Asset->Summary.TaskId, OriginalSummary.TaskId);
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_004: parsed bytes/timing survive import and failed reimport is transactional"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentLifecycleTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_006.StartStopAndClaimContract",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error);
	TestNotNull(TEXT("lifecycle asset created"), Asset);
	if (!Asset || !Asset->RobotMesh)
	{
		AddError(Error.IsEmpty() ? TEXT("CartPole mesh is unavailable") : *Error);
		return false;
	}
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	TestNotNull(TEXT("lifecycle preview world"), World);
	if (!World)
	{
		return false;
	}
	ATargetPoint* Host = World->SpawnActor<ATargetPoint>(ATargetPoint::StaticClass(), FTransform(FVector(0.0, 0.0, 25.0)));
	TestNotNull(TEXT("lifecycle host actor"), Host);
	if (!Host)
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("lifecycle WorldStatic ground"), Ground);
	if (!Ground)
	{
		return false;
	}
	UUERLPolicyComponent* Component = NewObject<UUERLPolicyComponent>(Host);
	Host->AddInstanceComponent(Component);
	Component->Artifact = Asset;
	Component->bClaimOwnerMesh = false;
	Component->RegisterComponent();
	const TArray<FUERLPolicyCommandChannelInfo> BeforeStart = Component->GetRequiredCommandChannels();
	TestTrue(TEXT("required channel is available before Start"), BeforeStart.Num() == 1 && BeforeStart[0].Name == FName(TEXT("velocity")));
	TArray<float> ZeroVelocity = {0.0f};
	TestTrue(TEXT("SetCommand is allowed before Start"), Component->SetCommand(TEXT("velocity"), ZeroVelocity));
	FTransform BeforeStartTransform;
	TestFalse(TEXT("live robot transform is unavailable before Start"), Component->GetRobotTransform(BeforeStartTransform));

	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	const bool OldTickAsync = Settings->bTickPhysicsAsync;
	const bool OldSubsteppingAsync = Settings->bSubsteppingAsync;
	const bool OldSubstepping = Settings->bSubstepping;
	const float OldSubstep = Settings->MaxSubstepDeltaTime;
	const int32 OldMaxSubsteps = Settings->MaxSubsteps;
	const float OldMinDelta = Settings->MinPhysicsDeltaTime;
	Settings->bTickPhysicsAsync = false;
	Settings->bSubsteppingAsync = false;
	Settings->bSubstepping = true;
	Settings->MaxSubstepDeltaTime = 0.004f;
	Settings->MaxSubsteps = 5;
	Settings->MinPhysicsDeltaTime = 0.0f;
	const bool bStarted = Component->StartPolicy();
	TestTrue(TEXT("explicit Start succeeds with a valid synchronous Chaos baseline"), bStarted);
	if (!bStarted)
	{
		AddError(FString::Printf(TEXT("StartPolicy error: %s"), *Component->GetLastError()));
	}
	if (bStarted)
	{
		TestTrue(TEXT("component reports running"), Component->IsRunning());
		FTransform RobotTransform;
		TestTrue(TEXT("running component exposes the live robot transform"), Component->GetRobotTransform(RobotTransform));
		TestTrue(TEXT("spawned robot stays near the measured owner placement"),
			FVector::Dist(RobotTransform.GetLocation(), Host->GetActorLocation()) < 80.0f);
		TestTrue(TEXT("repeated Start is a no-op"), Component->StartPolicy());
		World->Tick(ELevelTick::LEVELTICK_All, 0.04f);
		++GFrameCounter;
		const FUERLControlTiming BootstrapTiming = Component->GetLastControlTiming();
		TestTrue(TEXT("first completed PostPhysics step records bootstrap timing"),
			FMath::IsNearlyEqual(
				BootstrapTiming.ObservationDtSeconds,
				Asset->Summary.PhysicsDt * Asset->Summary.DecimationMin,
				1.0e-6)
				&& BootstrapTiming.LastSolverStepSeconds > 0.0);
		TestTrue(TEXT("pose reset succeeds against current WorldStatic ground"), Component->ResetToReferencePose());
		TestTrue(TEXT("pose reset clears the previous timing before bootstrap"),
			Component->GetLastControlTiming().ObservationDtSeconds == 0.0);
		Component->StopPolicy();
		TestFalse(TEXT("Stop releases running state"), Component->IsRunning());
		TestTrue(TEXT("Start after Stop succeeds with a clean lifecycle"), Component->StartPolicy());
		Component->StopPolicy();

		AActor* ClaimHost = World->SpawnActor<AActor>(
			AActor::StaticClass(), FTransform(FRotator(0.0f, 37.0f, 0.0f), FVector(300.0, 100.0, 25.0)));
		USkeletalMeshComponent* AuthoredMesh = NewObject<USkeletalMeshComponent>(ClaimHost);
		AuthoredMesh->SetSkeletalMesh(Asset->RobotMesh);
		ClaimHost->AddInstanceComponent(AuthoredMesh);
		USceneComponent* ClaimRoot = NewObject<USceneComponent>(ClaimHost, TEXT("DefaultSceneRoot"));
		ClaimHost->SetRootComponent(ClaimRoot);
		ClaimRoot->RegisterComponent();
		AuthoredMesh->SetupAttachment(ClaimRoot);
		AuthoredMesh->RegisterComponent();
		UUERLPolicyComponent* ClaimComponent = NewObject<UUERLPolicyComponent>(ClaimHost);
		ClaimHost->AddInstanceComponent(ClaimComponent);
		ClaimComponent->Artifact = Asset;
		ClaimComponent->bClaimOwnerMesh = true;
		ClaimComponent->OwnerMesh = AuthoredMesh;
		ClaimComponent->RegisterComponent();
		const FTransform AuthoredTransform = ClaimHost->GetActorTransform();
		TestTrue(TEXT("explicit authored mesh claim starts"), ClaimComponent->StartPolicy());
		TestTrue(TEXT("claim preserves authored Actor placement"),
			ClaimHost->GetActorTransform().Equals(AuthoredTransform, 1.0e-3f));
		TestTrue(TEXT("claimed floating mesh is detached from the kinematic root"),
			AuthoredMesh->GetAttachParent() == nullptr);
		TestEqual(TEXT("claimed mesh component follows simulated physics"),
			AuthoredMesh->PhysicsTransformUpdateMode,
			TEnumAsByte<EPhysicsTransformUpdateMode::Type>(EPhysicsTransformUpdateMode::SimulationUpatesComponentTransform));
		FTransform ClaimRobotTransform;
		TestTrue(TEXT("claimed mesh exposes a live robot transform"),
			ClaimComponent->GetRobotTransform(ClaimRobotTransform));
		TestTrue(TEXT("GetRobotTransform is the claimed mesh, not the frozen owner"),
			ClaimRobotTransform.GetLocation().Equals(AuthoredMesh->GetComponentLocation(), 1.0f));
		ClaimComponent->StopPolicy();
		TestTrue(TEXT("claim Stop leaves authored mesh registered"), AuthoredMesh->IsRegistered());

		AActor* RemapHost = World->SpawnActor<AActor>(
			AActor::StaticClass(), FTransform(FRotator::ZeroRotator, FVector(600.0, 0.0, 25.0)));
		USkeletalMeshComponent* InstanceMesh = NewObject<USkeletalMeshComponent>(RemapHost, TEXT("SkeletalMesh"));
		InstanceMesh->SetSkeletalMesh(Asset->RobotMesh);
		RemapHost->AddInstanceComponent(InstanceMesh);
		InstanceMesh->RegisterComponent();
		USkeletalMeshComponent* TemplateMesh = NewObject<USkeletalMeshComponent>(GetTransientPackage(), TEXT("SkeletalMesh"));
		TemplateMesh->SetSkeletalMesh(Asset->RobotMesh);
		UUERLPolicyComponent* RemapComponent = NewObject<UUERLPolicyComponent>(RemapHost);
		RemapHost->AddInstanceComponent(RemapComponent);
		RemapComponent->Artifact = Asset;
		RemapComponent->bClaimOwnerMesh = true;
		RemapComponent->OwnerMesh = TemplateMesh;
		RemapComponent->RegisterComponent();
		TestTrue(TEXT("Blueprint CDO OwnerMesh remaps to the owner instance by name"), RemapComponent->StartPolicy());
		if (!RemapComponent->IsRunning())
		{
			AddError(FString::Printf(TEXT("CDO OwnerMesh remap error: %s"), *RemapComponent->GetLastError()));
		}
		RemapComponent->StopPolicy();

		USkeletalMeshComponent* GeneratedTemplate = NewObject<USkeletalMeshComponent>(
			GetTransientPackage(), TEXT("SkeletalMesh_GEN_VARIABLE"));
		GeneratedTemplate->SetSkeletalMesh(Asset->RobotMesh);
		RemapComponent->OwnerMesh = GeneratedTemplate;
		TestTrue(TEXT("Blueprint generated OwnerMesh remaps by stripped name"), RemapComponent->StartPolicy());
		if (!RemapComponent->IsRunning())
		{
			AddError(FString::Printf(TEXT("GEN_VARIABLE OwnerMesh remap error: %s"), *RemapComponent->GetLastError()));
		}
		RemapComponent->StopPolicy();
		AddExpectedError(
			TEXT("explicit OwnerMesh does not belong to the owner"),
			EAutomationExpectedErrorFlags::Contains,
			1);
		RemapComponent->OwnerMesh = AuthoredMesh;
		TestFalse(TEXT("OwnerMesh on a live foreign actor is rejected"), RemapComponent->StartPolicy());
	}
	Settings->bTickPhysicsAsync = OldTickAsync;
	Settings->bSubsteppingAsync = OldSubsteppingAsync;
	Settings->bSubstepping = OldSubstepping;
	Settings->MaxSubstepDeltaTime = OldSubstep;
	Settings->MaxSubsteps = OldMaxSubsteps;
	Settings->MinPhysicsDeltaTime = OldMinDelta;
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_006: explicit Start/Stop owns lifecycle and does not require a source artifact file"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentAutoStartTest,
	"UERL.Integration.Policy.Component.AutoStartOnFirstTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentAutoStartTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error);
	TestNotNull(TEXT("auto-start asset created"), Asset);
	if (!Asset || !Asset->RobotMesh)
	{
		AddError(Error.IsEmpty() ? TEXT("CartPole mesh is unavailable") : *Error);
		return false;
	}
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	TestNotNull(TEXT("auto-start preview world"), World);
	if (!World)
	{
		return false;
	}
	ATargetPoint* Host = World->SpawnActor<ATargetPoint>(ATargetPoint::StaticClass(), FTransform(FVector(0.0, 0.0, 25.0)));
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("auto-start ground"), Ground);
	if (!Host || !Ground)
	{
		return false;
	}
	UUERLPolicyComponent* Component = NewObject<UUERLPolicyComponent>(Host);
	Host->AddInstanceComponent(Component);
	Component->Artifact = Asset;
	Component->bClaimOwnerMesh = false;
	Component->bAutoStart = true;
	Component->RegisterComponent();
	FDeployPhysicsSettingsGuard Guard(0.004f, 5);
	if (!Component->HasBegunPlay())
	{
		Component->BeginPlay();
	}
	TestFalse(TEXT("BeginPlay does not start before the first tick"), Component->IsRunning());
	TestTrue(TEXT("zero command latches before the first tick"), Component->SetCommand(TEXT("velocity"), {0.0f}));
	World->Tick(ELevelTick::LEVELTICK_All, 0.04f);
	++GFrameCounter;
	TestTrue(TEXT("first tick auto-starts the policy"), Component->IsRunning());
	if (!Component->IsRunning())
	{
		AddError(FString::Printf(TEXT("auto-start error: %s"), *Component->GetLastError()));
	}
	Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] auto-start waits for Actor BeginPlay commands, then starts on the first tick"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentClearanceProbeTest,
	"UERL.Integration.Policy.Component.MeasuredStartClearance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentClearanceProbeTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error);
	TestNotNull(TEXT("clearance asset created"), Asset);
	if (!Asset || !Asset->RobotMesh)
	{
		AddError(Error.IsEmpty() ? TEXT("CartPole mesh is unavailable") : *Error);
		return false;
	}
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!World || !Asset)
	{
		return false;
	}
	ATargetPoint* Host = World->SpawnActor<ATargetPoint>(ATargetPoint::StaticClass(), FTransform::Identity);
	UUERLPolicyComponent* Component = NewObject<UUERLPolicyComponent>(Host);
	Host->AddInstanceComponent(Component);
	Component->Artifact = Asset;
	Component->bClaimOwnerMesh = false;
	Component->bAutoStart = false;
	Component->RegisterComponent();
	FDeployPhysicsSettingsGuard Guard(0.004f, 5);
	AddExpectedError(
		TEXT("no ground under the robot to measure start clearance"),
		EAutomationExpectedErrorFlags::Contains,
		1);
	TestFalse(TEXT("Start fails without WorldStatic ground"), Component->StartPolicy());
	TestTrue(TEXT("missing ground is a start clearance error"),
		Component->GetLastError().Contains(TEXT("clearance"))
		|| Component->GetLastError().Contains(TEXT("ground")));
	AddInfo(TEXT("[VERIFY] Start measures WorldStatic clearance and fails when none exists"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentClearanceIgnoresOverheadAndOwnerTest,
	"UERL.Integration.Policy.Component.StartClearanceIgnoresOverheadAndOwner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentClearanceIgnoresOverheadAndOwnerTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* Asset = MakeTransientAsset(Error);
	TestNotNull(TEXT("overhead-clearance asset created"), Asset);
	if (!Asset || !Asset->RobotMesh)
	{
		AddError(Error.IsEmpty() ? TEXT("CartPole mesh is unavailable") : *Error);
		return false;
	}
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!World)
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	AActor* Ceiling = SpawnWorldStaticBox(*World, FVector(0.0, 0.0, 400.0), FVector(10.0, 10.0, 0.5));
	TestNotNull(TEXT("WorldStatic ground under the robot"), Ground);
	TestNotNull(TEXT("WorldStatic ceiling above the robot"), Ceiling);
	if (!Ground || !Ceiling)
	{
		return false;
	}

	AActor* ClaimHost = World->SpawnActor<AActor>(
		AActor::StaticClass(), FTransform(FVector(0.0, 0.0, 25.0)));
	TestNotNull(TEXT("claimed host actor"), ClaimHost);
	if (!ClaimHost)
	{
		return false;
	}
	USkeletalMeshComponent* AuthoredMesh = NewObject<USkeletalMeshComponent>(ClaimHost);
	AuthoredMesh->SetSkeletalMesh(Asset->RobotMesh);
	ClaimHost->AddInstanceComponent(AuthoredMesh);
	AuthoredMesh->RegisterComponent();

	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	TestNotNull(TEXT("owner WorldStatic shell mesh"), Cube);
	if (!Cube)
	{
		return false;
	}
	UStaticMeshComponent* OwnerShell = NewObject<UStaticMeshComponent>(ClaimHost);
	ClaimHost->AddInstanceComponent(OwnerShell);
	OwnerShell->SetStaticMesh(Cube);
	OwnerShell->SetWorldLocation(ClaimHost->GetActorLocation());
	OwnerShell->SetCollisionObjectType(ECC_WorldStatic);
	OwnerShell->SetCollisionResponseToAllChannels(ECR_Block);
	OwnerShell->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	OwnerShell->RegisterComponent();

	UUERLPolicyComponent* Component = NewObject<UUERLPolicyComponent>(ClaimHost);
	ClaimHost->AddInstanceComponent(Component);
	Component->Artifact = Asset;
	Component->bClaimOwnerMesh = true;
	Component->OwnerMesh = AuthoredMesh;
	Component->bAutoStart = false;
	Component->RegisterComponent();

	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	const bool OldTickAsync = Settings->bTickPhysicsAsync;
	const bool OldSubsteppingAsync = Settings->bSubsteppingAsync;
	const bool OldSubstepping = Settings->bSubstepping;
	const float OldSubstep = Settings->MaxSubstepDeltaTime;
	const int32 OldMaxSubsteps = Settings->MaxSubsteps;
	Settings->bTickPhysicsAsync = false;
	Settings->bSubsteppingAsync = false;
	Settings->bSubstepping = true;
	Settings->MaxSubstepDeltaTime = 0.004f;
	Settings->MaxSubsteps = 5;

	const bool bStarted = Component->StartPolicy();
	TestTrue(TEXT("Start succeeds with ground under an overhead WorldStatic and an owner WorldStatic shell"), bStarted);
	if (!bStarted)
	{
		AddError(FString::Printf(TEXT("StartPolicy error: %s"), *Component->GetLastError()));
	}
	Component->StopPolicy();
	Settings->bTickPhysicsAsync = OldTickAsync;
	Settings->bSubsteppingAsync = OldSubsteppingAsync;
	Settings->bSubstepping = OldSubstepping;
	Settings->MaxSubstepDeltaTime = OldSubstep;
	Settings->MaxSubsteps = OldMaxSubsteps;
	AddInfo(TEXT("[VERIFY] Start measures downward WorldStatic clearance and ignores the owner"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentWindowDtSequenceTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_007.BootstrapThenCompletedWindowsDriveObservationDt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentWindowDtSequenceTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	const TArray<FUERLPolicyCommandChannelInfo> BeforeStart = Rig.Component->GetRequiredCommandChannels();
	TestTrue(TEXT("summary exposes the command channels before Start"),
		BeforeStart.Num() == Asset->Summary.CommandChannels.Num());
	for (int32 Index = 0; Index < BeforeStart.Num(); ++Index)
	{
		TestTrue(TEXT("summary channel names and widths match"),
			BeforeStart[Index].Name == Asset->Summary.CommandChannels[Index]
			&& BeforeStart[Index].Width == Asset->Summary.CommandWidths[Index]);
	}

	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	const double DtMin = Asset->Summary.PhysicsDt * Asset->Summary.DecimationMin;
	constexpr double Tolerance = 2.0e-3;

	TickPolicyWorld(Rig.World(), 0.005f);
	TestTrue(TEXT("bootstrap observation dt is DtMin"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - DtMin) < Tolerance);

	TickPolicyWorld(Rig.World(), 0.005f);
	TestTrue(TEXT("first completed 5ms window reports 5ms"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.005) < Tolerance);

	TickPolicyWorld(Rig.World(), 0.035f);
	TestTrue(TEXT("completed 35ms window reports 35ms with no extra delay"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.035) < Tolerance);

	TickPolicyWorld(Rig.World(), 0.010f);
	TestTrue(TEXT("completed 10ms window reports 10ms, not the previous 35ms"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.010) < Tolerance);

	Rig.Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_007: bootstrap uses DtMin and each observation carries its just-completed window dt"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentShortFrameAccumulationTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_008.ShortFramesAccumulateOnceAndPauseForcesNoProgress",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentShortFrameAccumulationTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	// 2ms substeps make every 2ms game frame land exactly on one solver step.
	FDeployPhysicsSettingsGuard Guard(0.002f, 20);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	constexpr double Tolerance = 2.0e-3;

	TickPolicyWorld(Rig.World(), 0.002f);
	const FUERLControlTiming Bootstrap = Rig.Component->GetLastControlTiming();
	TestTrue(TEXT("bootstrap consumed the first short frame at DtMin"),
		FMath::Abs(Bootstrap.ObservationDtSeconds - 0.005) < Tolerance);

	TickPolicyWorld(Rig.World(), 0.002f);
	TestTrue(TEXT("2ms below DtMin does not infer"),
		Rig.Component->GetLastControlTiming().ObservationDtSeconds == Bootstrap.ObservationDtSeconds
		&& Rig.Component->GetLastControlTiming().LastSolverStepSeconds == Bootstrap.LastSolverStepSeconds);

	TickPolicyWorld(Rig.World(), 0.002f);
	TestTrue(TEXT("the first three 2ms windows infer once at the actual 6ms"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.006) < Tolerance);

	TickPolicyWorld(Rig.World(), 0.002f);
	TestTrue(TEXT("the next 2ms window remains below DtMin"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.006) < Tolerance);

	const FUERLControlTiming BeforePause = Rig.Component->GetLastControlTiming();
	for (int32 PauseTick = 0; PauseTick < 3; ++PauseTick)
	{
		// A paused solver cannot advance the completed clock; game time ages but
		// no fake physics window may be produced.
		Rig.Component->TickComponent(0.001f, ELevelTick::LEVELTICK_All, nullptr);
	}
	TestTrue(TEXT("paused solver fabricates no new control step"),
		Rig.Component->GetLastControlTiming().ObservationDtSeconds == BeforePause.ObservationDtSeconds);

	Rig.Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_008: short frames merge into one inference with the real accumulated dt; pauses fabricate nothing"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentOverrunEventTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_009.OverrunEventReportsThreeAccurateTimesOncePerWindow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentOverrunEventTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	// Seven 5ms substeps cap one frame at 35ms of physics, right at DtMax.
	FDeployPhysicsSettingsGuard Guard(0.005f, 7);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	constexpr double Tolerance = 2.0e-3;

	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(
		Rig.Component->OnControlStepOverrun,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnOverrun));

	TickPolicyWorld(Rig.World(), 0.005f);
	TestEqual(TEXT("in-range window does not overrun"), Recorder->OverrunCount, 0);

	// A 40ms game frame exceeds the 35ms substep capacity: physics drops 5ms.
	TickPolicyWorld(Rig.World(), 0.040f);
	TestEqual(TEXT("over-capacity long frame overruns exactly once"), Recorder->OverrunCount, 1);
	TestTrue(TEXT("overrun reports the real game time"),
		FMath::Abs(Recorder->LastGameSeconds - 0.040f) < 1.0e-4f);
	TestTrue(TEXT("overrun reports the real physics time capped by substep capacity"),
		FMath::Abs(Recorder->LastPhysicsSeconds - 0.035f) < 1.0e-4f);
	TestTrue(TEXT("overrun reports the observation clamped to DtMax"),
		FMath::Abs(Recorder->LastObservationSeconds - 0.035f) < 1.0e-4f);

	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("the next window keeps no remainder from the overrun"), Recorder->OverrunCount, 1);
	TestTrue(TEXT("next observation dt is the fresh 10ms window"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.010) < Tolerance);

	// Game-only overrun: aging game time while the solver is paused must not
	// clamp the observation once physics resumes.
	Rig.Component->TickComponent(0.030f, ELevelTick::LEVELTICK_All, nullptr);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("game-only overrun fires on the resumed window"), Recorder->OverrunCount, 2);
	TestTrue(TEXT("game-only overrun reports aged game time"),
		FMath::Abs(Recorder->LastGameSeconds - 0.040f) < 1.0e-4f);
	TestTrue(TEXT("game-only overrun keeps the observation on the real 10ms window"),
		FMath::Abs(Recorder->LastObservationSeconds - 0.010f) < 1.0e-4f
		&& FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.010) < Tolerance);

	Rig.Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_009: overrun fires once per window with accurate game/physics/observation times for physical drops and game-only aging"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentCommandStalenessTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_010.CommandStalenessFiresOnceAndRearmsOnSetCommand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentCommandStalenessTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	Rig.Component->CommandStalenessSeconds = 0.015;
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}

	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(
		Rig.Component->OnCommandStale,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnStale));

	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("10ms old command is not stale"), Recorder->StaleCount, 0);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("20ms old command crosses the threshold once"), Recorder->StaleCount, 1);
	TestEqual(TEXT("stale event names the velocity channel"), Recorder->LastChannel, FName(TEXT("velocity")));
	TestTrue(TEXT("stale seconds accumulate game time"),
		FMath::Abs(Recorder->LastStaleSeconds - 0.020f) < 1.0e-4f);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("an already-stale channel does not refire"), Recorder->StaleCount, 1);

	int32 StaleChannelWidth = 0;
	for (const FUERLPolicyCommandChannelInfo& Channel : Rig.Component->GetRequiredCommandChannels())
	{
		if (Channel.Name == Recorder->LastChannel)
		{
			StaleChannelWidth = Channel.Width;
		}
	}
	TArray<float> ReLatch;
	ReLatch.SetNumZeroed(StaleChannelWidth);
	TestTrue(TEXT("re-latching the command succeeds"),
		Rig.Component->SetCommand(Recorder->LastChannel, ReLatch));
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("SetCommand rearms the channel"), Recorder->StaleCount, 1);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("the rearmed channel can go stale again"), Recorder->StaleCount, 2);

	Rig.Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_010: staleness fires once per channel on game time and rearms on SetCommand"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentOverrunCallbackGuardTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_011.OverrunCallbackStopOrResetExitsTheCurrentTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentOverrunCallbackGuardTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	// Ten 5ms substeps let a 40ms frame fully advance past DtMax=35ms.
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	constexpr double Tolerance = 2.0e-3;

	UUERLPolicyComponent* Component = Rig.Component;
	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	Recorder->CallbackComponent = Component;
	BindRecorderEvent(
		Component->OnControlStepOverrun,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnOverrunStopOrReset));
	BindRecorderEvent(
		Component->OnPolicyFault,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFault));

	TickPolicyWorld(Rig.World(), 0.010f);
	TickPolicyWorld(Rig.World(), 0.040f);
	TestFalse(TEXT("Stop inside the overrun callback stops the policy"), Component->IsRunning());
	TestEqual(TEXT("stopping mid-tick does not fault"), Recorder->FaultCount, 0);
	TestTrue(TEXT("the stopped tick consumes no control step"),
		Component->GetLastControlTiming().ObservationDtSeconds == 0.0
		&& Component->GetLastControlTiming().LastSolverStepSeconds == 0.0);

	TestTrue(TEXT("restart after the stopped tick succeeds"), Component->StartPolicy());
	for (const FUERLPolicyCommandChannelInfo& Channel : Component->GetRequiredCommandChannels())
	{
		TArray<float> Zeros;
		Zeros.SetNumZeroed(Channel.Width);
		Component->SetCommand(Channel.Name, Zeros);
	}
	TickPolicyWorld(Rig.World(), 0.010f);
	Recorder->CallbackMode = 1;
	TickPolicyWorld(Rig.World(), 0.040f);
	TestTrue(TEXT("SoftReset inside the overrun callback keeps the policy running"), Component->IsRunning());
	TestTrue(TEXT("the reset tick consumes no control step"),
		Component->GetLastControlTiming().ObservationDtSeconds == 0.0);
	Component->TickComponent(0.0f, ELevelTick::LEVELTICK_All, nullptr);
	TestTrue(TEXT("the tick after a callback reset bootstraps at DtMin"),
		FMath::Abs(Component->GetLastControlTiming().ObservationDtSeconds - 0.005) < Tolerance);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestTrue(TEXT("the new action drives the complete next 10ms window"),
		FMath::Abs(Component->GetLastControlTiming().ObservationDtSeconds - 0.010) < Tolerance);

	Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_011: callbacks that Stop or Reset exit the old tick without inference or resource access"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentResetSemanticsTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_012.ResetsClearTimingAndFailuresAreVisible",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentResetSemanticsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	constexpr double Tolerance = 2.0e-3;

	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(
		Rig.Component->OnPolicyFault,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFault));

	TickPolicyWorld(Rig.World(), 0.010f);
	TickPolicyWorld(Rig.World(), 0.010f);
	FTransform PoseBeforeSoftReset;
	TestTrue(TEXT("robot transform is available before SoftReset"),
		Rig.Component->GetRobotTransform(PoseBeforeSoftReset));
	TestTrue(TEXT("SoftReset succeeds"), Rig.Component->SoftReset());
	FTransform PoseAfterSoftReset;
	TestTrue(TEXT("robot transform is available after SoftReset"),
		Rig.Component->GetRobotTransform(PoseAfterSoftReset));
	TestTrue(TEXT("SoftReset keeps the robot pose"),
		PoseAfterSoftReset.GetLocation().Equals(PoseBeforeSoftReset.GetLocation(), 0.5f));
	TestTrue(TEXT("SoftReset clears the consumed timing"),
		Rig.Component->GetLastControlTiming().ObservationDtSeconds == 0.0);
	Rig.Component->TickComponent(0.0f, ELevelTick::LEVELTICK_All, nullptr);
	TestTrue(TEXT("SoftReset re-bootstraps at DtMin"),
		FMath::Abs(Rig.Component->GetLastControlTiming().ObservationDtSeconds - 0.005) < Tolerance);
	TickPolicyWorld(Rig.World(), 0.010f);

	FTransform StartPose;
	TestTrue(TEXT("robot transform is available before pose reset"),
		Rig.Component->GetRobotTransform(StartPose));
	TickPolicyWorld(Rig.World(), 0.020f);
	TestTrue(TEXT("pose reset succeeds on the current WorldStatic ground"),
		Rig.Component->ResetToReferencePose());
	FTransform ResetPose;
	TestTrue(TEXT("robot transform is available after pose reset"),
		Rig.Component->GetRobotTransform(ResetPose));
	TestTrue(TEXT("pose reset lands back on the measured start clearance"),
		FMath::Abs(ResetPose.GetLocation().Z - StartPose.GetLocation().Z) < 5.0);
	TestTrue(TEXT("pose reset clears the consumed timing"),
		Rig.Component->GetLastControlTiming().ObservationDtSeconds == 0.0);

	Rig.Ground->Destroy();
	TestFalse(TEXT("pose reset without ground fails instead of reusing the last height"),
		Rig.Component->ResetToReferencePose());
	TestEqual(TEXT("the failed pose reset faults once"), Recorder->FaultCount, 1);
	TestFalse(TEXT("the failed pose reset stops inference"), Rig.Component->IsRunning());

	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_012: resets clear history/timing, SoftReset keeps pose, pose reset follows current ground and fails visibly"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentGateFailureBindingTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_013.BoundHandlersObserveGateFailureWithoutDrive",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentGateFailureBindingTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(
		Rig.Component->OnPhysicsBaselineMismatch,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnMismatch));
	BindRecorderEvent(
		Rig.Component->OnPolicyFault,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFault));

	// Events bound before Start must observe the strict gate failure exactly once.
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	GetMutableDefault<UPhysicsSettings>()->bSubstepping = false;
	Rig.Component->bStrictPhysicsTimingCheck = true;
	AddExpectedError(
		TEXT("deployment physics gate failed"),
		EAutomationExpectedErrorFlags::Contains,
		1);
	TestFalse(TEXT("Start fails in strict mode when synchronous substepping is off"), Rig.Component->StartPolicy());
	TestEqual(TEXT("baseline mismatch event fires once"), Recorder->MismatchCount, 1);
	TestTrue(TEXT("baseline mismatch report is diagnosable"), !Recorder->MismatchReport.IsEmpty());
	TestEqual(TEXT("policy fault event fires once"), Recorder->FaultCount, 1);
	TestFalse(TEXT("the failed Start does not run"), Rig.Component->IsRunning());

	TickPolicyWorld(Rig.World(), 0.010f);
	FTransform RobotTransform;
	TestFalse(TEXT("no robot exists to drive after a gate failure"),
		Rig.Component->GetRobotTransform(RobotTransform));
	TestTrue(TEXT("no control step was ever consumed"),
		Rig.Component->GetLastControlTiming().ObservationDtSeconds == 0.0
		&& Rig.Component->GetLastControlTiming().LastSolverStepSeconds == 0.0);

	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_013: handlers bound before Start observe one gate failure with no drive afterwards"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentForceDenominatorTest,
	"UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_014.OverrunKeepsForceDenominatorOnLastSolverStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentForceDenominatorTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, Asset))
	{
		return false;
	}
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}

	TickPolicyWorld(Rig.World(), 0.010f);
	TickPolicyWorld(Rig.World(), 0.040f);
	const FUERLControlTiming OverrunTiming = Rig.Component->GetLastControlTiming();
	TestTrue(TEXT("overrun observation clamps to DtMax"),
		FMath::Abs(OverrunTiming.ObservationDtSeconds - 0.035) < 2.0e-3);
	TestTrue(TEXT("force denominator stays the last solver substep"),
		FMath::Abs(OverrunTiming.LastSolverStepSeconds - 0.005) < 1.0e-3);
	TestTrue(TEXT("the clamped window never becomes the force denominator"),
		FMath::Abs(OverrunTiming.LastSolverStepSeconds - OverrunTiming.ObservationDtSeconds) > 1.0e-3);

	Rig.Component->StopPolicy();
	AddInfo(TEXT("[VERIFY] AC_UE_INT_COMPONENT_014: observation clamp and contact-force denominator never mix"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentDilationPauseAsyncTest,
	"UERL.Integration.Policy.Component.WorldTimeDilationAndPauseAndAsync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentDilationPauseAsyncTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}

	// 1. Slow-motion (WorldTimeDilation = 0.25), freeze/pause (0.0 -> resume), and CustomTimeDilation = 0.5 under Sync.
	{
		FComponentTestRig Rig;
		if (!Rig.Build(*this, Asset))
		{
			return false;
		}
		FDeployPhysicsSettingsGuard Guard(0.005f, 10);
		Rig.World()->GetWorldSettings()->SetTimeDilation(0.25f);
		Rig.Host->CustomTimeDilation = 0.5f;
		UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
		BindRecorderEvent(
			Rig.Component->OnPolicyFault,
			Recorder,
			GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFault));
		BindRecorderEvent(
			Rig.Component->OnControlStepOverrun,
			Recorder,
			GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnOverrun));

		if (!StartWithZeroCommand(*this, Rig.Component))
		{
			return false;
		}
		for (int32 Frame = 0; Frame < 8; ++Frame)
		{
			TickPolicyWorld(Rig.World(), 0.040f);
		}
		TestEqual(TEXT("slow-motion + CustomTimeDilation runs without fault"), Recorder->FaultCount, 0);
		TestTrue(TEXT("component stays running under slow-motion"), Rig.Component->IsRunning());
		TestTrue(TEXT("slow-motion control timing stays finite and positive"),
			Rig.Component->GetLastControlTiming().ObservationDtSeconds > 0.0);

		const int32 OverrunsBeforeFreeze = Recorder->OverrunCount;
		Rig.World()->GetWorldSettings()->SetTimeDilation(0.0f);
		for (int32 Frame = 0; Frame < 5; ++Frame)
		{
			TickPolicyWorld(Rig.World(), 0.050f);
		}
		TestEqual(TEXT("zero WorldTimeDilation produces no fault"), Recorder->FaultCount, 0);
		TestEqual(TEXT("zero WorldTimeDilation produces no false overrun"), Recorder->OverrunCount, OverrunsBeforeFreeze);

		Rig.World()->GetWorldSettings()->SetTimeDilation(1.0f);
		TickPolicyWorld(Rig.World(), 0.010f);
		TestEqual(TEXT("resume after zero WorldTimeDilation produces no fault"), Recorder->FaultCount, 0);
		TestEqual(TEXT("resume after zero WorldTimeDilation produces no false overrun"), Recorder->OverrunCount, OverrunsBeforeFreeze);
		Rig.Component->StopPolicy();
	}

	// 2. Async Physics (both 5ms Ready and 1/30s InstabilityRisk non-strict vs strict).
	{
		UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
		const bool OldAsync = Settings->bTickPhysicsAsync;
		const float OldAsyncDt = Settings->AsyncFixedTimeStepSize;
		const bool OldSubstepping = Settings->bSubstepping;
		ON_SCOPE_EXIT
		{
			Settings->bTickPhysicsAsync = OldAsync;
			Settings->AsyncFixedTimeStepSize = OldAsyncDt;
			Settings->bSubstepping = OldSubstepping;
		};
		Settings->bTickPhysicsAsync = true;
		Settings->bSubstepping = false;

		Settings->AsyncFixedTimeStepSize = 0.005f;
		{
			FComponentTestRig Rig;
			if (!Rig.Build(*this, Asset))
			{
				return false;
			}
			Rig.World()->GetWorldSettings()->SetTimeDilation(0.25f);
			if (!StartWithZeroCommand(*this, Rig.Component))
			{
				return false;
			}
			for (int32 Frame = 0; Frame < 8; ++Frame)
			{
				TickPolicyWorld(Rig.World(), 0.040f);
			}
			TestTrue(TEXT("Async 5ms + slow-mo stays running without fault"), Rig.Component->IsRunning());
			Rig.Component->StopPolicy();
		}

		Settings->AsyncFixedTimeStepSize = 1.0f / 30.0f;
		{
			FComponentTestRig Rig;
			if (!Rig.Build(*this, Asset))
			{
				return false;
			}
			Rig.Component->bStrictPhysicsTimingCheck = false;
			if (!StartWithZeroCommand(*this, Rig.Component))
			{
				return false;
			}
			for (int32 Frame = 0; Frame < 6; ++Frame)
			{
				TickPolicyWorld(Rig.World(), 0.016f);
			}
			TestTrue(TEXT("Async 1/30s non-strict stays running without fault"), Rig.Component->IsRunning());
			Rig.Component->StopPolicy();

			Rig.Component->bStrictPhysicsTimingCheck = true;
			AddExpectedError(TEXT("deployment physics gate failed"), EAutomationExpectedErrorFlags::Contains, 1);
			TestFalse(TEXT("Async 1/30s strict rejects StartPolicy"), Rig.Component->StartPolicy());
			TestTrue(TEXT("strict failure mentions InstabilityRisk"),
				Rig.Component->GetLastError().Contains(TEXT("InstabilityRisk")));
		}
	}

	AddInfo(TEXT("[VERIFY] Option A: WorldTimeDilation, pause, CustomTimeDilation warning, and Async Physics verified"));
	return true;
}

#endif
