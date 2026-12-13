#include "Misc/AutomationTest.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "GameFramework/Actor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "NNEModelData.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PreviewScene.h"
#include "UERLInputProvider.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLPhysicalControlTestsPrivate
{
	struct FSyncPhysicsGuard
	{
		FSyncPhysicsGuard(float SubstepDt = 0.005f, int32 Substeps = 10)
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			OldAsync = Settings->bTickPhysicsAsync;
			OldSubstepping = Settings->bSubstepping;
			OldSubsteppingAsync = Settings->bSubsteppingAsync;
			OldSubstepDt = Settings->MaxSubstepDeltaTime;
			OldMaxSubsteps = Settings->MaxSubsteps;
			OldMinDt = Settings->MinPhysicsDeltaTime;
			Settings->bTickPhysicsAsync = false;
			Settings->bSubstepping = true;
			Settings->bSubsteppingAsync = false;
			Settings->MaxSubstepDeltaTime = SubstepDt;
			Settings->MaxSubsteps = Substeps;
			Settings->MinPhysicsDeltaTime = 0.0f;
		}
		~FSyncPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			Settings->bTickPhysicsAsync = OldAsync;
			Settings->bSubstepping = OldSubstepping;
			Settings->bSubsteppingAsync = OldSubsteppingAsync;
			Settings->MaxSubstepDeltaTime = OldSubstepDt;
			Settings->MaxSubsteps = OldMaxSubsteps;
			Settings->MinPhysicsDeltaTime = OldMinDt;
		}
		bool OldAsync = false;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
		float OldMinDt = 0.0f;
	};

	inline UUERLPolicyAsset* LoadCartPoleAsset(FAutomationTestBase& Test, const TCHAR* FileName)
	{
		const TArray<FString> Candidates = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"), FileName)),
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"), FileName)),
		};
		TArray<uint8> Bytes;
		bool bLoaded = false;
		for (const FString& Candidate : Candidates)
		{
			if (FFileHelper::LoadFileToArray(Bytes, *Candidate))
			{
				bLoaded = true;
				break;
			}
		}
		if (!bLoaded)
		{
			Test.AddError(FString::Printf(TEXT("CartPole artifact not found: %s"), FileName));
			return nullptr;
		}
		UUERLPolicyAsset* Asset = NewObject<UUERLPolicyAsset>(GetTransientPackage());
		FString Error;
		if (!Asset->SetImportedBytes(Bytes, Error))
		{
			Test.AddError(Error);
			return nullptr;
		}
		Asset->TargetMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
		if (!Asset->TargetMesh)
		{
			Test.AddError(TEXT("CartPole SkeletalMesh unavailable"));
			return nullptr;
		}
		return Asset;
	}

	inline void TickWorld(UWorld* World, float DeltaSeconds)
	{
		World->Tick(ELevelTick::LEVELTICK_All, DeltaSeconds);
		++GFrameCounter;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicalControlCartPoleTest,
	"UERL.Integration.Policy.PhysicalControl.FixedBaseChannelsResetAndTraceHook",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicalControlCartPoleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPhysicalControlTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	UUERLPolicyAsset* CmdAsset = LoadCartPoleAsset(*this, TEXT("cartpole_controller.uerlpol"));
	UUERLPolicyAsset* NoCmdAsset = LoadCartPoleAsset(*this, TEXT("cartpole_no_commands.uerlpol"));
	if (!CmdAsset || !NoCmdAsset)
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World))
	{
		return false;
	}

	// Non-Pawn fixed-base Actor holding a child SkeletalMeshComponent (must NOT detach from parent!).
	AActor* RigActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector(100.0, 50.0, 25.0), FRotator::ZeroRotator);
	USceneComponent* RootScene = NewObject<USceneComponent>(RigActor, TEXT("MountRoot"));
	RigActor->SetRootComponent(RootScene);
	RootScene->RegisterComponent();

	USkeletalMeshComponent* CartMesh = NewObject<USkeletalMeshComponent>(RigActor, TEXT("CartPoleMesh"));
	CartMesh->SetSkeletalMesh(CmdAsset->TargetMesh);
	CartMesh->SetupAttachment(RootScene);
	CartMesh->RegisterComponent();

	UUERLPhysicalControlComponent* Control = NewObject<UUERLPhysicalControlComponent>(RigActor, TEXT("PhysicalControl"));
	RigActor->AddInstanceComponent(Control);
	Control->PolicyAsset = CmdAsset;
	Control->TargetMesh = CartMesh;
	Control->RegisterComponent();

	Control->Activate(false);
	TestTrue(TEXT("UUERLPhysicalControlComponent activates on fixed-base non-Pawn actor"), Control->IsActive());
	TestEqual(TEXT("child SkeletalMesh stays attached to MountRoot (no DetachFromComponent)"),
		CartMesh->GetAttachParent(), RootScene);

	// Verify UE->SI unit conversion helper across all supported SI unit families.
	TestTrue(TEXT("ConvertUEToSIValue m/s converts cm/s -> m/s"),
		FMath::IsNearlyEqual(FUERLPolicyRuntimeHost::ConvertUEToSIValue(50.0f, TEXT("m/s")), 0.5f, 1e-5f));
	TestTrue(TEXT("ConvertUEToSIValue m converts cm -> m"),
		FMath::IsNearlyEqual(FUERLPolicyRuntimeHost::ConvertUEToSIValue(25.0f, TEXT("m")), 0.25f, 1e-5f));
	TestTrue(TEXT("ConvertUEToSIValue rad/s converts deg/s -> rad/s"),
		FMath::IsNearlyEqual(FUERLPolicyRuntimeHost::ConvertUEToSIValue(90.0f, TEXT("rad/s")), PI * 0.5f, 1e-5f));
	TestTrue(TEXT("ConvertUEToSIValue rad converts deg -> rad"),
		FMath::IsNearlyEqual(FUERLPolicyRuntimeHost::ConvertUEToSIValue(180.0f, TEXT("rad")), PI, 1e-5f));
	TestTrue(TEXT("ConvertUEToSIValue scalar passes through unchanged"),
		FMath::IsNearlyEqual(FUERLPolicyRuntimeHost::ConvertUEToSIValue(0.5f, TEXT("scalar")), 0.5f, 1e-5f));

	// cartpole_controller.uerlpol declares velocity channel with unit "scalar" -> 0.5 passes through unchanged.
	TestTrue(TEXT("SetChannelScalar succeeds for width-1 scalar channel"),
		Control->SetChannelScalar(TEXT("velocity"), 0.5f));
	TestFalse(TEXT("SetChannelVector2D fails width check on width-1 channel"),
		Control->SetChannelVector2D(TEXT("velocity"), FVector2D(10.0, 20.0)));
	TestFalse(TEXT("SetChannelScalar rejects NaN"),
		Control->SetChannelScalar(TEXT("velocity"), NAN));

	int32 TracedCount = 0;
	float LastTracedVelocity = -999.0f;
	Control->GetPolicyController().SetTraceStepCallback(
		[&TracedCount, &LastTracedVelocity](const FUERLPolicyStepTrace& Trace)
		{
			++TracedCount;
			if (Trace.Commands)
			{
				if (const TArray<float>* Vel = Trace.Commands->Find(TEXT("velocity")))
				{
					if (Vel->Num() == 1)
					{
						LastTracedVelocity = (*Vel)[0];
					}
				}
			}
		});

	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("trace hook captured CartPole control frames"), TracedCount >= 3);
	TestTrue(
		FString::Printf(TEXT("scalar channel 0.5 traced cleanly (actual=%.4f)"), LastTracedVelocity),
		FMath::IsNearlyEqual(LastTracedVelocity, 0.5f, 1e-4f));

	TestTrue(TEXT("SoftReset succeeds"), Control->SoftReset());
	TestTrue(TEXT("ResetPose succeeds on fixed-base rig"), Control->ResetPose());

	// Switch to 0-channel self-balancing policy cleanly.
	TestTrue(TEXT("SwitchBehavior to 0-channel CartPole policy succeeds"), Control->SwitchBehavior(NoCmdAsset, 0.0f));
	TestEqual(TEXT("ActiveBehavior updated"), Control->GetActiveBehavior(), NoCmdAsset);
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestEqual(TEXT("remains Active after 0-channel hot-swap"), Control->GetRobotState(), EUERLRobotState::Active);

	// Hot-swap to a policy with user-edited CustomChannelDefaults and verify the custom default takes effect.
	UUERLPolicyAsset* CustomDefaultAsset = DuplicateObject(CmdAsset, GetTransientPackage());
	if (TestFalse(TEXT("duplicated CmdAsset has custom channel defaults"), CustomDefaultAsset->CustomChannelDefaults.IsEmpty()))
	{
		CustomDefaultAsset->CustomChannelDefaults[0].DefaultValues[0] = 0.75f;
		TracedCount = 0;
		LastTracedVelocity = -999.0f;
		Control->GetPolicyController().SetTraceStepCallback(
			[&TracedCount, &LastTracedVelocity](const FUERLPolicyStepTrace& Trace)
			{
				++TracedCount;
				if (Trace.Commands)
				{
					if (const TArray<float>* Vel = Trace.Commands->Find(TEXT("velocity")))
					{
						if (Vel->Num() == 1)
						{
							LastTracedVelocity = (*Vel)[0];
						}
					}
				}
			});
		TestTrue(TEXT("SwitchBehavior from 0-channel to edited CustomChannelDefaults asset succeeds"),
			Control->SwitchBehavior(CustomDefaultAsset, 0.0f));
		for (int32 Frame = 0; Frame < 4; ++Frame)
		{
			TickWorld(World, 0.010f);
		}
		TestTrue(TEXT("SwitchBehavior captured traced steps"), TracedCount >= 2);
		TestTrue(
			FString::Printf(TEXT("SwitchBehavior applies edited CustomChannelDefaults (actual=%.4f)"), LastTracedVelocity),
			FMath::IsNearlyEqual(LastTracedVelocity, 0.75f, 1e-4f));
	}

	Control->Deactivate();
	TestEqual(TEXT("Deactivate returns to Idle"), Control->GetRobotState(), EUERLRobotState::Idle);

	// Early activation fault on missing TargetMesh must set Faulted + LastError cleanly.
	UUERLPolicyAsset* NoMeshAsset = DuplicateObject(CmdAsset, GetTransientPackage());
	NoMeshAsset->TargetMesh = nullptr;
	Control->PolicyAsset = NoMeshAsset;
	AddExpectedError(TEXT("PolicyAsset has no TargetMesh assigned"), EAutomationExpectedErrorFlags::Contains, 1);
	Control->Activate(false);
	TestFalse(TEXT("missing TargetMesh keeps component inactive"), Control->IsActive());
	TestEqual(TEXT("missing TargetMesh sets Faulted state"), Control->GetRobotState(), EUERLRobotState::Faulted);
	TestTrue(TEXT("missing TargetMesh records TargetMesh in LastError"),
		Control->GetLastError().Contains(TEXT("TargetMesh")));

	// Verify FUERLPolicyRuntimeHost OnCommandTimeout fires once on expiry and resets cleanly on channel update.
	{
		FUERLPolicyRuntimeHost TimeoutHost;
		FUERLPolicyRuntimeSettings TimeoutSettings;
		TimeoutSettings.CommandTimeout = 0.025f;
		int32 TimeoutCount = 0;
		FName TimedOutChannel = NAME_None;
		FUERLPolicyRuntimeCallbacks TimeoutCallbacks;
		TimeoutCallbacks.OnCommandTimeout = [&TimeoutCount, &TimedOutChannel](FName Channel, float)
		{
			++TimeoutCount;
			TimedOutChannel = Channel;
		};
		FString StartError;
		if (TestTrue(TEXT("command timeout host starts"),
			TimeoutHost.Start(*World, *RigActor, *CartMesh, *CmdAsset, TimeoutSettings, TimeoutCallbacks, StartError)))
		{
			for (int32 Frame = 0; Frame < 4; ++Frame)
			{
				TickWorld(World, 0.010f);
				TimeoutHost.Tick(*World, *RigActor, 0.010f, Frame == 0, TimeoutSettings);
			}
			TestEqual(TEXT("OnCommandTimeout fires once after CommandTimeout elapses"), TimeoutCount, 1);
			TestEqual(TEXT("OnCommandTimeout names stalled velocity channel"), TimedOutChannel, FName(TEXT("velocity")));

			FString CmdError;
			TestTrue(TEXT("writing channel resets command age"),
				TimeoutHost.SetChannelValuesUE(TEXT("velocity"), { 0.2f }, CmdError));
			TimeoutHost.Tick(*World, *RigActor, 0.010f, false, TimeoutSettings);
			TestEqual(TEXT("freshly updated channel does not re-fire timeout immediately"), TimeoutCount, 1);
			TimeoutHost.Stop();
		}
	}

	// Verify repeated Start/Tick/Stop cycles leave no stale running/faulted state or timeout carryover.
	{
		FUERLPolicyRuntimeHost CycleHost;
		FUERLPolicyRuntimeSettings CycleSettings;
		CycleSettings.CommandTimeout = 0.025f;
		int32 CycleTimeouts = 0;
		FUERLPolicyRuntimeCallbacks CycleCallbacks;
		CycleCallbacks.OnCommandTimeout = [&CycleTimeouts](FName, float) { ++CycleTimeouts; };

		for (int32 Cycle = 0; Cycle < 3; ++Cycle)
		{
			FString CycleError;
			if (!TestTrue(FString::Printf(TEXT("lifecycle cycle %d starts"), Cycle),
				CycleHost.Start(*World, *RigActor, *CartMesh, *CmdAsset, CycleSettings, CycleCallbacks, CycleError)))
			{
				break;
			}
			TestTrue(FString::Printf(TEXT("lifecycle cycle %d is running"), Cycle), CycleHost.IsRunning());
			for (int32 Frame = 0; Frame < 4; ++Frame)
			{
				TickWorld(World, 0.010f);
				CycleHost.Tick(*World, *RigActor, 0.010f, Frame == 0, CycleSettings);
			}
			CycleHost.Stop();
			TestFalse(FString::Printf(TEXT("lifecycle cycle %d stops cleanly"), Cycle), CycleHost.IsRunning());
			TestFalse(FString::Printf(TEXT("lifecycle cycle %d not faulted"), Cycle), CycleHost.IsFaulted());
			TestEqual(FString::Printf(TEXT("lifecycle cycle %d returns to Idle"), Cycle),
				CycleHost.GetState(), EUERLRobotState::Idle);
		}
		TestEqual(TEXT("each Start/Tick/Stop cycle re-arms command timeout exactly once"), CycleTimeouts, 3);
	}

	AddInfo(TEXT("[VERIFY] UUERLPhysicalControlComponent fixed-base non-Pawn control, UE->SI channels, ResetPose, SwitchBehavior, fault state, and CommandTimeout verified"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicalControlSwitchBehaviorFaultPropagationTest,
	"UERL.Integration.Policy.PhysicalControl.SwitchBehaviorRejectionVsRollbackShutdownFault",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicalControlSwitchBehaviorFaultPropagationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPhysicalControlTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	// Load CartPole artifact with declared uerl.input.ray_ground v1 + CartPole no-command artifact with bad NNE model.
	const FString InputArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("inputs"), TEXT("controller_inputs.uerlpol")));
	TArray<uint8> InputBytes;
	if (!TestTrue(TEXT("Loaded controller_inputs.uerlpol"), FFileHelper::LoadFileToArray(InputBytes, *InputArtifactPath)))
	{
		return false;
	}
	UUERLPolicyAsset* ActiveAsset = NewObject<UUERLPolicyAsset>(GetTransientPackage());
	FString AssetErr;
	if (!TestTrue(TEXT("Import ActiveAsset"), ActiveAsset->SetImportedBytes(InputBytes, AssetErr)))
	{
		AddError(AssetErr);
		return false;
	}
	ActiveAsset->TargetMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	UUERLPolicyAsset* BadOnnxAsset = LoadCartPoleAsset(*this, TEXT("cartpole_no_commands.uerlpol"));
	if (!ActiveAsset->TargetMesh || !BadOnnxAsset)
	{
		return false;
	}
	BadOnnxAsset->CookedModelData = NewObject<UNNEModelData>(GetTransientPackage());

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World)) { return false; }

	AStaticMeshActor* Ground = World->SpawnActor<AStaticMeshActor>(
		AStaticMeshActor::StaticClass(), FVector(0.0, 0.0, -75.0), FRotator::ZeroRotator);
	UStaticMeshComponent* GroundMesh = Ground ? Ground->GetStaticMeshComponent() : nullptr;
	if (GroundMesh)
	{
		GroundMesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		GroundMesh->SetMobility(EComponentMobility::Static);
		GroundMesh->SetWorldScale3D(FVector(10.0, 10.0, 1.0));
		GroundMesh->SetCollisionObjectType(ECC_WorldStatic);
		GroundMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	}

	AActor* RigActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector(0.0, 0.0, 0.0), FRotator::ZeroRotator);
	USkeletalMeshComponent* CartMesh = NewObject<USkeletalMeshComponent>(RigActor, TEXT("CartPoleMesh"));
	RigActor->SetRootComponent(CartMesh);
	CartMesh->SetSkeletalMesh(ActiveAsset->TargetMesh);
	CartMesh->RegisterComponent();

	UUERLPhysicalControlComponent* Control = NewObject<UUERLPhysicalControlComponent>(RigActor, TEXT("PhysicalControl"));
	RigActor->AddInstanceComponent(Control);
	Control->PolicyAsset = ActiveAsset;
	Control->TargetMesh = CartMesh;
	Control->RegisterComponent();
	Control->Activate(false);
	if (!TestTrue(TEXT("PhysicalControl activates with input-backed policy"), Control->IsActive()))
	{
		return false;
	}
	TickWorld(World, 0.010f);
	TickWorld(World, 0.010f);

	// Subcase 1: Candidate compile fails, rollback succeeds -> component stays Active and continues ticking cleanly.
	AddExpectedError(TEXT("Cannot create"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("rollback also failed; controller shut down"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("SwitchBehavior rejects candidate with invalid CookedModelData"),
		Control->SwitchBehavior(BadOnnxAsset, 0.0f));
	TestEqual(TEXT("Normal SwitchBehavior rejection keeps state Active"),
		Control->GetRobotState(), EUERLRobotState::Active);
	TestTrue(TEXT("Normal SwitchBehavior rejection keeps component active"), Control->IsActive());
	TickWorld(World, 0.010f);
	TickWorld(World, 0.010f);
	TestEqual(TEXT("Old policy still ticks cleanly after normal rejection"),
		Control->GetRobotState(), EUERLRobotState::Active);

	// Subcase 2: Candidate compile fails AND rollback fails -> controller calls Shutdown(), so component must Fault.
	FString ResolveErr;
	TSharedPtr<IUERLInputFactory> SavedFactory = FUERLInputRegistry::Get().Resolve(TEXT("uerl.ray_ground"), 1, ResolveErr);
	if (!TestTrue(TEXT("Resolved uerl.ray_ground v1"), SavedFactory.IsValid()))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		if (SavedFactory.IsValid())
		{
			FString RestoreErr;
			FUERLInputRegistry::Get().RegisterFactory(SavedFactory.ToSharedRef(), RestoreErr);
		}
	};
	FUERLInputRegistry::Get().UnregisterFactory(TEXT("uerl.ray_ground"), 1);

	TestFalse(TEXT("SwitchBehavior fails when both candidate compile and rollback fail"),
		Control->SwitchBehavior(BadOnnxAsset, 0.0f));
	TestEqual(TEXT("Rollback-shutdown failure moves PhysicalControl to Faulted"),
		Control->GetRobotState(), EUERLRobotState::Faulted);
	TestFalse(TEXT("Rollback-shutdown failure deactivates PhysicalControl"), Control->IsActive());
	TestFalse(TEXT("Rollback-shutdown failure populates LastError"), Control->GetLastError().IsEmpty());

	// Also verify FUERLPolicyRuntimeHost directly fires OnFault callback exactly once on rollback shutdown (and 0 on normal reject).
	{
		FString ReRegErr;
		FUERLInputRegistry::Get().RegisterFactory(SavedFactory.ToSharedRef(), ReRegErr);

		AActor* HostActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector(200.0, 0.0, 0.0), FRotator::ZeroRotator);
		USkeletalMeshComponent* HostMesh = NewObject<USkeletalMeshComponent>(HostActor, TEXT("HostCartMesh"));
		HostActor->SetRootComponent(HostMesh);
		HostMesh->SetSkeletalMesh(ActiveAsset->TargetMesh);
		HostMesh->RegisterComponent();

		int32 FaultCount = 0;
		FString FaultMsg;
		FUERLPolicyRuntimeCallbacks Callbacks;
		Callbacks.OnFault = [&](const FString& Err) { ++FaultCount; FaultMsg = Err; };
		FUERLPolicyRuntimeHost Host;
		FUERLPolicyRuntimeSettings Settings;
		FString StartErr;
		if (!TestTrue(TEXT("RuntimeHost starts for OnFault check"),
			Host.Start(*World, *HostActor, *HostMesh, *ActiveAsset, Settings, Callbacks, StartErr)))
		{
			return false;
		}
		FString SwErr;
		TestFalse(TEXT("Host normal rejection returns false"), Host.SwitchBehavior(*World, *HostActor, *BadOnnxAsset, 0.0f, Settings, SwErr));
		TestEqual(TEXT("Host normal rejection does not fire OnFault"), FaultCount, 0);
		TestTrue(TEXT("Host normal rejection stays running"), Host.IsRunning());

		FUERLInputRegistry::Get().UnregisterFactory(TEXT("uerl.ray_ground"), 1);
		SwErr.Reset();
		TestFalse(TEXT("Host rollback-shutdown failure returns false"), Host.SwitchBehavior(*World, *HostActor, *BadOnnxAsset, 0.0f, Settings, SwErr));
		TestEqual(TEXT("Host rollback-shutdown failure fires OnFault exactly once"), FaultCount, 1);
		TestFalse(TEXT("Host rollback-shutdown failure stops running"), Host.IsRunning());
		TestTrue(TEXT("Host rollback-shutdown failure sets IsFaulted"), Host.IsFaulted());
		TestFalse(TEXT("Host OnFault delivers non-empty error"), FaultMsg.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicalControlSwitchAfterForcedReinitTest,
	"UERL.Integration.Policy.PhysicalControl.SwitchBehaviorAfterForcedReinitFaultsImmediately",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicalControlSwitchAfterForcedReinitTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLPhysicalControlTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	UUERLPolicyAsset* CmdAsset = LoadCartPoleAsset(*this, TEXT("cartpole_controller.uerlpol"));
	UUERLPolicyAsset* NoCmdAsset = LoadCartPoleAsset(*this, TEXT("cartpole_no_commands.uerlpol"));
	if (!CmdAsset || !NoCmdAsset)
	{
		return false;
	}
	UUERLPolicyAsset* BadOnnxAsset = DuplicateObject(NoCmdAsset, GetTransientPackage());
	BadOnnxAsset->CookedModelData = NewObject<UNNEModelData>(GetTransientPackage());

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World)) { return false; }

	// Component path (BlendTime = 0): normal bad candidate keeps Active; valid candidate after forced reinit faults immediately.
	AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator);
	USkeletalMeshComponent* CartMesh = NewObject<USkeletalMeshComponent>(Actor, TEXT("CartPoleMesh"));
	Actor->SetRootComponent(CartMesh);
	CartMesh->SetSkeletalMesh(CmdAsset->TargetMesh);
	CartMesh->RegisterComponent();

	UUERLPhysicalControlComponent* Control = NewObject<UUERLPhysicalControlComponent>(Actor, TEXT("PhysicalControl"));
	Actor->AddInstanceComponent(Control);
	Control->PolicyAsset = CmdAsset;
	Control->TargetMesh = CartMesh;
	Control->RegisterComponent();
	Control->Activate(false);
	if (!TestTrue(TEXT("PhysicalControl activates"), Control->IsActive())) { return false; }
	TickWorld(World, 0.010f);
	TickWorld(World, 0.010f);

	AddExpectedError(TEXT("Cannot create"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("Fault:"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("Bad candidate rejection keeps component Active"), Control->SwitchBehavior(BadOnnxAsset, 0.0f));
	TestEqual(TEXT("Bad candidate keeps EUERLRobotState::Active"), Control->GetRobotState(), EUERLRobotState::Active);

	CartMesh->SetPhysicsAsset(CartMesh->GetPhysicsAsset(), true);
	TestFalse(TEXT("SwitchBehavior with valid candidate after forced reinit returns false"),
		Control->SwitchBehavior(NoCmdAsset, 0.0f));
	TestEqual(TEXT("Forced reinit switch moves PhysicalControl immediately to Faulted"),
		Control->GetRobotState(), EUERLRobotState::Faulted);
	TestFalse(TEXT("Forced reinit switch deactivates PhysicalControl"), Control->IsActive());
	TestFalse(TEXT("Forced reinit switch populates LastError"), Control->GetLastError().IsEmpty());
	TickWorld(World, 0.010f);
	TestEqual(TEXT("Subsequent tick stays Faulted"), Control->GetRobotState(), EUERLRobotState::Faulted);

	// Host callback path: verify OnFault fires once (not on normal reject, and once for both instant and crossfade switches).
	for (const float BlendTime : { 0.0f, 0.05f })
	{
		AActor* HostActor = World->SpawnActor<AActor>(
			AActor::StaticClass(), FVector(200.0 + BlendTime * 1000.0, 0.0, 0.0), FRotator::ZeroRotator);
		USkeletalMeshComponent* HostMesh = NewObject<USkeletalMeshComponent>(HostActor, TEXT("HostCartMesh"));
		HostActor->SetRootComponent(HostMesh);
		HostMesh->SetSkeletalMesh(CmdAsset->TargetMesh);
		HostMesh->RegisterComponent();

		int32 FaultCount = 0;
		FUERLPolicyRuntimeCallbacks Callbacks;
		Callbacks.OnFault = [&FaultCount](const FString&) { ++FaultCount; };
		FUERLPolicyRuntimeHost Host;
		FUERLPolicyRuntimeSettings Settings;
		FString StartErr;
		if (!TestTrue(TEXT("RuntimeHost starts for forced-reinit SwitchBehavior check"),
			Host.Start(*World, *HostActor, *HostMesh, *CmdAsset, Settings, Callbacks, StartErr)))
		{
			return false;
		}
		TickWorld(World, 0.010f);
		FString SwErr;
		TestFalse(TEXT("Host normal bad-candidate rejection fails cleanly"),
			Host.SwitchBehavior(*World, *HostActor, *BadOnnxAsset, BlendTime, Settings, SwErr));
		TestEqual(TEXT("Host normal rejection fires 0 OnFault"), FaultCount, 0);
		TestTrue(TEXT("Host normal rejection stays running"), Host.IsRunning());

		HostMesh->SetPhysicsAsset(HostMesh->GetPhysicsAsset(), true);
		SwErr.Reset();
		TestFalse(TEXT("Host valid SwitchBehavior after forced reinit returns false"),
			Host.SwitchBehavior(*World, *HostActor, *NoCmdAsset, BlendTime, Settings, SwErr));
		TestEqual(TEXT("Host forced-reinit SwitchBehavior fires OnFault exactly once"), FaultCount, 1);
		TestFalse(TEXT("Host stops running immediately"), Host.IsRunning());
		TestTrue(TEXT("Host sets IsFaulted immediately"), Host.IsFaulted());
		Host.Tick(*World, *HostActor, 0.010f, false, Settings);
		TestEqual(TEXT("Subsequent Host Tick does not fire duplicate OnFault"), FaultCount, 1);
	}
	return true;
}

#endif
