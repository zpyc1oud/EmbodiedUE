#include "Misc/AutomationTest.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/TargetPoint.h"
#include "GameFramework/Actor.h"
#include "PreviewScene.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyComponent.h"
#include "UERLPolicyComponentTestEvents.h"
#include "UERLPolicyComponentTestFixtures.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentTier1CommandsTest,
	"UERL.Integration.Policy.Component.Tier1.TypedCommandSettersAndSpeedClamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentTier1CommandsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	FString Error;
	UUERLPolicyArtifactAsset* CartPoleAsset = MakeTransientAsset(Error);
	if (!TestNotNull(TEXT("CartPole asset"), CartPoleAsset))
	{
		AddError(Error);
		return false;
	}
	FComponentTestRig CartRig;
	if (!CartRig.Build(*this, CartPoleAsset))
	{
		return false;
	}
	TestTrue(TEXT("SetCommandScalar succeeds on width-1 channel"),
		CartRig.Component->SetCommandScalar(TEXT("velocity"), 0.5f));
	TestFalse(TEXT("SetCommandVector2D fails on width-1 channel"),
		CartRig.Component->SetCommandVector2D(TEXT("velocity"), FVector2D(0.5, 0.2)));
	TestFalse(TEXT("SetCommandScalar rejects NaN"),
		CartRig.Component->SetCommandScalar(TEXT("velocity"), NAN));

	UUERLPolicyArtifactAsset* PhantomAsset = RequirePhantomXAsset(*this);
	if (!PhantomAsset)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, PhantomAsset))
	{
		return false;
	}
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	Rig.Component->MaxLinearSpeedMps = 0.5f;
	TestTrue(TEXT("SetPlanarVelocityCommand packs and clamps 2D linear speed"),
		Rig.Component->SetPlanarVelocityCommand(3.0f, 4.0f, 0.25f));

	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(
		Rig.Component->OnControlStepCompleted,
		Recorder,
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnControlFrameCompleted));
	TestTrue(TEXT("StartPolicy succeeds"), Rig.Component->StartPolicy());
	Rig.Component->TickComponent(0.0f, ELevelTick::LEVELTICK_All, nullptr);

	TestEqual(TEXT("bootstrap frame captured"), Recorder->ControlFrameCount, 1);
	if (Recorder->ControlFrames.Num() == 1 && Recorder->ControlFrames[0].Commands.Num() == 1)
	{
		const TArray<float>& Values = Recorder->ControlFrames[0].Commands[0].Values;
		TestEqual(TEXT("velocity width is 3"), Values.Num(), 3);
		if (Values.Num() == 3)
		{
			// (3, 4) normalized to magnitude 0.5 -> (0.3, 0.4), yaw rate untouched at 0.25.
			TestTrue(TEXT("forward clamped proportionally"), FMath::IsNearlyEqual(Values[0], 0.3f, 1.0e-4f));
			TestTrue(TEXT("lateral clamped proportionally"), FMath::IsNearlyEqual(Values[1], 0.4f, 1.0e-4f));
			TestTrue(TEXT("yaw rate preserved"), FMath::IsNearlyEqual(Values[2], 0.25f, 1.0e-4f));
		}
	}

	// Raw SetCommandVector must bypass MaxLinearSpeedMps.
	TestTrue(TEXT("SetCommandVector accepts raw 3D values"),
		Rig.Component->SetCommandVector(TEXT("velocity"), FVector(2.0, 0.0, -0.5)));
	TickPolicyWorld(Rig.World(), 0.005f);
	if (Recorder->ControlFrames.Num() >= 2 && Recorder->ControlFrames.Last().Commands.Num() == 1)
	{
		const TArray<float>& RawValues = Recorder->ControlFrames.Last().Commands[0].Values;
		TestTrue(TEXT("raw SetCommandVector is not clamped by MaxLinearSpeedMps"),
			RawValues.Num() == 3 && FMath::IsNearlyEqual(RawValues[0], 2.0f, 1.0e-4f));
	}

	Rig.Component->StopPolicy();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentTier2BlendingAndHotSwapTest,
	"UERL.Integration.Policy.Component.Tier2.ActionWeightTorqueScaleHotSwapAndTelemetry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentTier2BlendingAndHotSwapTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* AssetA = RequirePhantomXAsset(*this);
	UUERLPolicyArtifactAsset* AssetB = RequirePhantomXAsset(*this);
	if (!AssetA || !AssetB)
	{
		return false;
	}
	FComponentTestRig Rig;
	if (!Rig.Build(*this, AssetA))
	{
		return false;
	}
	FDeployPhysicsSettingsGuard Guard(0.005f, 10);

	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(Rig.Component->OnPolicyStarted, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnStarted));
	BindRecorderEvent(Rig.Component->OnPolicyStopped, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnStopped));
	BindRecorderEvent(Rig.Component->OnPolicyHotSwapped, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnHotSwapped));
	BindRecorderEvent(Rig.Component->OnControlStepCompleted, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnControlFrameCompleted));

	TestEqual(TEXT("stopped before start"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Stopped);
	if (!StartWithZeroCommand(*this, Rig.Component))
	{
		return false;
	}
	TestEqual(TEXT("OnPolicyStarted fired once"), Recorder->StartedCount, 1);
	TestEqual(TEXT("state is Bootstrapping after StartPolicy"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Bootstrapping);

	// Step 1: nominal ActionWeight=1, TorqueScale=1.
	TickPolicyWorld(Rig.World(), 0.005f);
	TestEqual(TEXT("state is Active after bootstrap"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Active);
	FUERLPolicyTelemetrySummary Telemetry;
	Rig.Component->GetTelemetrySummary(Telemetry);
	TestEqual(TEXT("telemetry state is Active"), Telemetry.State, EUERLPolicyRuntimeState::Active);
	TestTrue(TEXT("telemetry sequence advanced"), Telemetry.ControlFrameSequence >= 1);
	TestTrue(TEXT("telemetry inference time is finite and non-negative"),
		FMath::IsFinite(Telemetry.LastInferenceTimeMs) && Telemetry.LastInferenceTimeMs >= 0.0f);

	// ActionWeight = 0.0 must drive decoded targets to baseline reference targets.
	TestTrue(TEXT("SetActionWeight(0) succeeds"), Rig.Component->SetActionWeight(0.0f, 0.0f));
	TickPolicyWorld(Rig.World(), 0.010f);
	TestTrue(TEXT("SetActionWeight(1) succeeds"), Rig.Component->SetActionWeight(1.0f, 0.0f));

	// TorqueScale 0.0 (ragdoll) -> 0.5 -> 1.0 transitions cleanly.
	TestTrue(TEXT("SetTorqueScale(0) succeeds"), Rig.Component->SetTorqueScale(0.0f, 0.0f));
	TickPolicyWorld(Rig.World(), 0.005f);
	TestTrue(TEXT("SetTorqueScale(0.5, 0.02) enters Blending"), Rig.Component->SetTorqueScale(0.5f, 0.02f));
	TestEqual(TEXT("state is Blending during torque ramp"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Blending);
	TickPolicyWorld(Rig.World(), 0.010f);
	TickPolicyWorld(Rig.World(), 0.015f);
	TestTrue(TEXT("SetTorqueScale(1) succeeds"), Rig.Component->SetTorqueScale(1.0f, 0.0f));

	// HotSwapPolicy crossfade must preserve live pose (no teleport) and emit OnPolicyHotSwapped.
	FTransform PoseBeforeSwap;
	TestTrue(TEXT("robot transform before swap"), Rig.Component->GetRobotTransform(PoseBeforeSwap));
	TestTrue(TEXT("HotSwapPolicy crossfade begins"), Rig.Component->HotSwapPolicy(AssetB, 0.015f, true));
	TestEqual(TEXT("state is Crossfading"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Crossfading);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("still crossfading at 10ms of 15ms"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Crossfading);
	TickPolicyWorld(Rig.World(), 0.010f);
	TestEqual(TEXT("crossfade completes and returns to Active"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Active);
	TestEqual(TEXT("OnPolicyHotSwapped fired once"), Recorder->HotSwappedCount, 1);
	TestTrue(TEXT("Artifact updated to AssetB"), Rig.Component->Artifact == AssetB);
	FTransform PoseAfterSwap;
	TestTrue(TEXT("robot transform after swap"), Rig.Component->GetRobotTransform(PoseAfterSwap));
	TestTrue(TEXT("HotSwapPolicy preserved live pose without teleporting"),
		FVector::Dist(PoseBeforeSwap.GetLocation(), PoseAfterSwap.GetLocation()) < 50.0);

	// Instant HotSwap back to AssetA.
	TestTrue(TEXT("instant HotSwap succeeds"), Rig.Component->HotSwapPolicy(AssetA, 0.0f, true));
	TestEqual(TEXT("OnPolicyHotSwapped fired twice"), Recorder->HotSwappedCount, 2);
	TestTrue(TEXT("Artifact restored to AssetA"), Rig.Component->Artifact == AssetA);

	Rig.Component->StopPolicy();
	TestEqual(TEXT("OnPolicyStopped fired once"), Recorder->StoppedCount, 1);
	TestEqual(TEXT("state is Stopped"), Rig.Component->GetRuntimeState(), EUERLPolicyRuntimeState::Stopped);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyComponentTier3HooksAndSafetyTest,
	"UERL.Integration.Policy.Component.Tier3.SubclassHooksFallDetectionAndNaNGuard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyComponentTier3HooksAndSafetyTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyComponentTestsPrivate;
	UUERLPolicyArtifactAsset* Asset = RequirePhantomXAsset(*this);
	if (!Asset)
	{
		return false;
	}
	FPreviewScene Scene(FPreviewScene::ConstructionValues()
		.SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true)
		.ShouldSimulatePhysics(true));
	UWorld* World = Scene.GetWorld();
	AActor* Host = World->SpawnActor<ATargetPoint>(ATargetPoint::StaticClass(), FTransform(FVector(0.0, 0.0, 25.0)));
	AActor* Ground = SpawnGround(*World);
	if (!TestNotNull(TEXT("host"), Host) || !TestNotNull(TEXT("ground"), Ground))
	{
		return false;
	}

	UUERLTestCustomPolicyComponent* CustomComp = NewObject<UUERLTestCustomPolicyComponent>(Host);
	Host->AddInstanceComponent(CustomComp);
	CustomComp->Artifact = Asset;
	CustomComp->bClaimOwnerMesh = false;
	CustomComp->bEnableFallDetection = true;
	CustomComp->TargetOffset = 0.01f;
	CustomComp->RegisterComponent();

	FDeployPhysicsSettingsGuard Guard(0.005f, 10);
	UUERLPolicyComponentTestEventRecorder* Recorder = NewObject<UUERLPolicyComponentTestEventRecorder>();
	BindRecorderEvent(CustomComp->OnRobotFallen, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFallen));
	BindRecorderEvent(CustomComp->OnPolicyFault, Recorder, GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponentTestEventRecorder, OnFault));

	if (!StartWithZeroCommand(*this, CustomComp))
	{
		return false;
	}
	TickPolicyWorld(World, 0.005f);
	TestTrue(TEXT("subclass PostProcessActionTargets invoked"), CustomComp->PostProcessCallCount >= 1);
	TestEqual(TEXT("not fallen before forced fall"), Recorder->FallenCount, 0);

	CustomComp->bForceFall = true;
	TickPolicyWorld(World, 0.010f);
	TestTrue(TEXT("subclass EvaluateFallCondition invoked"), CustomComp->FallEvalCallCount >= 1);
	TestEqual(TEXT("OnRobotFallen fires on rising edge"), Recorder->FallenCount, 1);
	TestEqual(TEXT("custom fall reason propagated"), Recorder->LastFallReason, TEXT("custom_subclass_fall"));

	// Rising-edge only: staying fallen does not re-fire.
	TickPolicyWorld(World, 0.010f);
	TestEqual(TEXT("OnRobotFallen does not re-fire while continuously fallen"), Recorder->FallenCount, 1);

	// NaN injection in PostProcessActionTargets must fault the component safely before Chaos sees NaN.
	CustomComp->bInjectNaNTarget = true;
	TickPolicyWorld(World, 0.010f);
	TestEqual(TEXT("NaN injection raises OnPolicyFault"), Recorder->FaultCount, 1);
	TestEqual(TEXT("component transitions to Faulted"), CustomComp->GetRuntimeState(), EUERLPolicyRuntimeState::Faulted);
	TestFalse(TEXT("component stops running after NaN fault"), CustomComp->IsRunning());

	CustomComp->StopPolicy();
	return true;
}

#endif
