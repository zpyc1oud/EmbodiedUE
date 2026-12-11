#include "Misc/AutomationTest.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Actor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PreviewScene.h"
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

#endif
