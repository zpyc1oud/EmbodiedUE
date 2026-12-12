#include "Async/Async.h"
#include "Engine/Engine.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Templates/Atomic.h"
#include "Templates/UniquePtr.h"
#include "UERLFrameGate.h"
#include "UERLWorkerRuntime.h"

#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLWorkerConcurrencyTestsPrivate
{
	bool ActivateRuntimeOnFreePort(FUERLWorkerRuntime& Runtime, const FString& PortFilePath = FString())
	{
		Runtime.Deactivate();
		FUERLWorkerLaunchConfig Config;
		Config.Bridge.Port = 0;
		Config.Bridge.HandshakeTimeoutMs = 5000;
		Config.Bridge.RequestTimeoutMs = 5000;
		Config.PresentationMode = EUERLPresentationMode::None;
		Config.Ownership = EUERLSessionOwnership::Attached;
		Config.PortFilePath = PortFilePath;
		return Runtime.Activate(Config, [](EUERLSessionEndReason) {}) && Runtime.GetBoundPort() > 0;
	}

	FUERLWorkerProjection MakeTestProjection(int32 NumSlots, int32 ActionWidth, int32 StateWidth)
	{
		FUERLWorkerProjection Projection;
		Projection.NumSlots = NumSlots;
		Projection.ActionWidth = ActionWidth;
		Projection.StateWidth = StateWidth;
		Projection.CommandWidth = ActionWidth;
		Projection.WorldMap = TEXT("/Game/Maps/Test");
		Projection.EnvironmentId = FName(TEXT("test.environment"));
		Projection.RobotId = FName(TEXT("test.robot"));
		Projection.PhysicsDt = 1.0 / 60.0;
		Projection.DecimationMin = 1;
		Projection.DecimationMax = 4;
		return Projection;
	}

	bool WaitForPendingRequest(FUERLWorkerRuntime& Runtime, FUERLBridgeRequest& OutRequest, double TimeoutSeconds)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (FPlatformTime::Seconds() < Deadline)
		{
			if (Runtime.TryTakeRequest(OutRequest))
			{
				return true;
			}
			FPlatformProcess::Sleep(0.002f);
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLWorkerStagingRoundTripTest,
	"UERL.Unit.Worker.StagingRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLWorkerStagingRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UERLWorkerConcurrencyTestsPrivate;

	FUERLWorkerRuntime& Runtime = FUERLWorkerRuntime::Get();
	if (!TestTrue(TEXT("Worker runtime activates"), ActivateRuntimeOnFreePort(Runtime)))
	{
		return false;
	}

	const FUERLWorkerProjection Projection = MakeTestProjection(2, 3, 4);
	Runtime.ConfigureStagingForTest(Projection, EUERLWorkerPhase::Idle);

	TArray<float> CallerActions = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
	TArray<float> CallerStates;
	CallerStates.SetNumZeroed(8);
	TArray<uint8> CallerFaults = { 0, 0 };

	const float* const CallerActionsPtr = CallerActions.GetData();
	float* const CallerStatesPtr = CallerStates.GetData();
	uint8* const CallerFaultsPtr = CallerFaults.GetData();

	TAtomic<bool> bCallerOk{ false };
	TAtomic<bool> bCallerViewsPreserved{ false };
	TFuture<void> WorkerCall = Async(EAsyncExecution::Thread, [&]()
	{
		FUERLBridgeRequest Request;
		Request.Type = EUERLBridgeRequestType::Step;
		Request.Sequence = 1;
		Request.TimeoutMs = 2000;
		Request.StepDecimation = 1;
		Request.Actions = { CallerActions.GetData(), 2, 3 };
		Request.States = { CallerStates.GetData(), 2, 4 };
		Request.Faults = { CallerFaults.GetData(), 2 };
		Runtime.SubmitAndWait(Request);
		bCallerOk.Store(Request.bOk);
		bCallerViewsPreserved.Store(
			Request.Actions.Data == CallerActionsPtr
			&& Request.States.Data == CallerStatesPtr
			&& Request.Faults.Data == CallerFaultsPtr);
	});

	FUERLBridgeRequest TakenRequest;
	if (TestTrue(TEXT("GameThread takes staged Step request"), WaitForPendingRequest(Runtime, TakenRequest, 2.0)))
	{
		TestTrue(TEXT("staged Actions does not alias caller buffer"), TakenRequest.Actions.Data != CallerActionsPtr);
		TestTrue(TEXT("staged States does not alias caller buffer"), TakenRequest.States.Data != CallerStatesPtr);
		TestTrue(TEXT("staged Faults does not alias caller buffer"), TakenRequest.Faults.Data != CallerFaultsPtr);
		TestEqual(TEXT("staged Action[1,2] copied from caller"), TakenRequest.Actions.At(1, 2), 6.0f);

		TakenRequest.States.At(0, 0) = 42.0f;
		TakenRequest.States.At(1, 3) = -7.5f;
		TakenRequest.Faults.At(1) = 3;
		TakenRequest.Succeed();
		Runtime.CompleteRequestForTest(TakenRequest);
	}

	WorkerCall.Wait();
	TestTrue(TEXT("SubmitAndWait succeeded"), bCallerOk.Load());
	TestTrue(TEXT("SubmitAndWait preserved caller views"), bCallerViewsPreserved.Load());
	TestEqual(TEXT("caller State[0] received staged output"), CallerStates[0], 42.0f);
	TestEqual(TEXT("caller State[7] received staged output"), CallerStates[7], -7.5f);
	TestEqual(TEXT("caller Fault[1] received staged output"), CallerFaults[1], static_cast<uint8>(3));

	Runtime.Deactivate();
	AddInfo(TEXT("[VERIFY] PR-2: SubmitAndWait stages inputs and copies outputs via runtime-owned buffers"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLWorkerSubmitAndWaitTimeoutSafetyTest,
	"UERL.Unit.Worker.SubmitAndWaitTimeoutSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLWorkerSubmitAndWaitTimeoutSafetyTest::RunTest(const FString& Parameters)
{
	using namespace UERLWorkerConcurrencyTestsPrivate;

	FUERLWorkerRuntime& Runtime = FUERLWorkerRuntime::Get();
	if (!TestTrue(TEXT("Worker runtime activates"), ActivateRuntimeOnFreePort(Runtime)))
	{
		return false;
	}

	const FUERLWorkerProjection Projection = MakeTestProjection(2, 3, 4);
	Runtime.ConfigureStagingForTest(Projection, EUERLWorkerPhase::Idle);

	FEvent* CallerDestroyedEvent = FPlatformProcess::GetSynchEventFromPool(true);
	std::atomic<const float*> CallerActionsRaw{ nullptr };
	std::atomic<float*> CallerStatesRaw{ nullptr };
	std::atomic<uint8*> CallerFaultsRaw{ nullptr };
	TAtomic<bool> bTimedOutOk{ true };
	TAtomic<int32> TimeoutErrorCode{ UERLBridgeError::Ok };

	TFuture<void> WorkerCall = Async(EAsyncExecution::Thread, [&]()
	{
		TUniquePtr<TArray<float>> CallerActions = MakeUnique<TArray<float>>(TArray<float>{ 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, 6.5f });
		TUniquePtr<TArray<float>> CallerStates = MakeUnique<TArray<float>>();
		CallerStates->SetNumZeroed(8);
		TUniquePtr<TArray<uint8>> CallerFaults = MakeUnique<TArray<uint8>>(TArray<uint8>{ 0, 0 });

		CallerActionsRaw.store(CallerActions->GetData());
		CallerStatesRaw.store(CallerStates->GetData());
		CallerFaultsRaw.store(CallerFaults->GetData());

		FUERLBridgeRequest Request;
		Request.Type = EUERLBridgeRequestType::Step;
		Request.Sequence = 2;
		Request.TimeoutMs = 200;
		Request.StepDecimation = 1;
		Request.Actions = { CallerActions->GetData(), 2, 3 };
		Request.States = { CallerStates->GetData(), 2, 4 };
		Request.Faults = { CallerFaults->GetData(), 2 };
		Runtime.SubmitAndWait(Request);

		bTimedOutOk.Store(Request.bOk);
		TimeoutErrorCode.Store(Request.ErrorCode);

		// Poison and destroy caller-owned buffers immediately after timeout.
		FMemory::Memset(CallerActions->GetData(), 0xDD, CallerActions->Num() * sizeof(float));
		FMemory::Memset(CallerStates->GetData(), 0xDD, CallerStates->Num() * sizeof(float));
		FMemory::Memset(CallerFaults->GetData(), 0xDD, CallerFaults->Num() * sizeof(uint8));
		CallerActions.Reset();
		CallerStates.Reset();
		CallerFaults.Reset();
		CallerDestroyedEvent->Trigger();
	});

	FUERLBridgeRequest TakenRequest;
	if (TestTrue(TEXT("GameThread takes Step request before timeout"), WaitForPendingRequest(Runtime, TakenRequest, 2.0)))
	{
		TestTrue(TEXT("ActiveStep Actions uses runtime staging"), TakenRequest.Actions.Data != CallerActionsRaw.load());
		TestTrue(TEXT("ActiveStep States uses runtime staging"), TakenRequest.States.Data != CallerStatesRaw.load());
		TestTrue(TEXT("ActiveStep Faults uses runtime staging"), TakenRequest.Faults.Data != CallerFaultsRaw.load());
		Runtime.StageActiveStepForTest(TakenRequest, 1);
	}

	TestTrue(TEXT("caller timed out and destroyed buffers"), CallerDestroyedEvent->Wait(2000));
	WorkerCall.Wait();
	FPlatformProcess::ReturnSynchEventToPool(CallerDestroyedEvent);

	TestFalse(TEXT("timed-out SubmitAndWait reports failure"), bTimedOutOk.Load());
	TestEqual(TEXT("timed-out SubmitAndWait reports TransportFailure"),
		TimeoutErrorCode.Load(), UERLBridgeError::TransportFailure);
	TestTrue(TEXT("runtime marks request cancelled after timeout"), Runtime.IsRequestCancelled());
	TestTrue(TEXT("runtime marks bridge disconnected after timeout"), Runtime.IsBridgeDisconnected());

	// Advance GameThread frame after caller buffers are destroyed: must abort cleanly without writing back.
	TestFalse(TEXT("ApplyActiveCommands aborts cleanly after timeout"), Runtime.ApplyActiveCommands());
	Runtime.FinishActiveStep();
	Runtime.CompleteRequestForTest(TakenRequest);
	TestEqual(TEXT("Worker transitions cleanly to Failed phase"), Runtime.GetPhase(), EUERLWorkerPhase::Failed);

	Runtime.Deactivate();
	AddInfo(TEXT("[VERIFY] PR-2: SubmitAndWait timeout safely isolates destroyed caller buffers from GameThread"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLFrameGateExitWakeupTest,
	"UERL.Unit.Worker.FrameGateExitWakeup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLFrameGateExitWakeupTest::RunTest(const FString& Parameters)
{
	using namespace UERLWorkerConcurrencyTestsPrivate;

	const double OriginalDeltaTime = FApp::GetDeltaTime();
	FUERLWorkerRuntime& Runtime = FUERLWorkerRuntime::Get();
	if (!TestTrue(TEXT("Worker runtime activates"), ActivateRuntimeOnFreePort(Runtime)))
	{
		return false;
	}

	Runtime.ConfigureStagingForTest(MakeTestProjection(1, 1, 1), EUERLWorkerPhase::WaitingInitialize);
	UUERLFrameGate* Gate = NewObject<UUERLFrameGate>();
	TestTrue(TEXT("FrameGate initializes"), Gate->Initialize(GEngine));

	TFuture<void> ExitTrigger = Async(EAsyncExecution::Thread, [Gate]()
	{
		FPlatformProcess::Sleep(0.03f);
		Gate->NotifyEngineExit();
	});

	const double WaitStart = FPlatformTime::Seconds();
	const bool bWokeAndReturned = Gate->UpdateTimeStep(GEngine);
	const double WaitElapsed = FPlatformTime::Seconds() - WaitStart;
	ExitTrigger.Wait();

	TestTrue(TEXT("UpdateTimeStep wakes and returns true on engine exit"), bWokeAndReturned);
	TestTrue(TEXT("FrameGate closes when waking for engine exit"), Gate->IsClosed());
	TestTrue(TEXT("UpdateTimeStep wakeup completes promptly"), WaitElapsed < 2.0);
	TestTrue(TEXT("subsequent UpdateTimeStep returns true immediately"), Gate->UpdateTimeStep(GEngine));

	Gate->Shutdown(GEngine);
	Runtime.Deactivate();
	FApp::SetDeltaTime(OriginalDeltaTime);
	AddInfo(TEXT("[VERIFY] PR-2: UUERLFrameGate wakes immediately and returns true on engine exit"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLWorkerAtomicPortFileTest,
	"UERL.Unit.Worker.AtomicPortFileHandoff",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLWorkerAtomicPortFileTest::RunTest(const FString& Parameters)
{
	using namespace UERLWorkerConcurrencyTestsPrivate;

	const FString TestDir = FPaths::Combine(
		FPlatformProcess::UserTempDir(),
		FString::Printf(TEXT("uerl_portfile_test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	const FString PortFilePath = FPaths::Combine(TestDir, TEXT("bridge.port"));
	const FString TempFilePath = PortFilePath + TEXT(".tmp");

	FUERLWorkerRuntime& Runtime = FUERLWorkerRuntime::Get();
	const bool bActivated = ActivateRuntimeOnFreePort(Runtime, PortFilePath);
	TestTrue(TEXT("Worker runtime activates with Port=0 and PortFilePath"), bActivated);

	if (bActivated)
	{
		const int32 BoundPort = Runtime.GetBoundPort();
		TestTrue(TEXT("Runtime exposes positive bound port"), BoundPort > 0 && BoundPort <= 65535);
		TestTrue(TEXT("Port file exists after Activate"), IFileManager::Get().FileExists(*PortFilePath));
		TestFalse(TEXT("Temporary .tmp file is not left behind"), IFileManager::Get().FileExists(*TempFilePath));

		FString RawContent;
		TestTrue(TEXT("Port file is readable"), FFileHelper::LoadFileToString(RawContent, *PortFilePath));
		const int32 ParsedPort = FCString::Atoi(*RawContent.TrimStartAndEnd());
		TestEqual(TEXT("Port file content matches GetBoundPort()"), ParsedPort, BoundPort);
	}

	Runtime.Deactivate();
	TestEqual(TEXT("GetBoundPort resets to 0 after Deactivate"), Runtime.GetBoundPort(), 0);
	IFileManager::Get().DeleteDirectory(*TestDir, /*RequireExists=*/false, /*Tree=*/true);
	AddInfo(TEXT("[VERIFY] PR-3: Worker runtime publishes Port=0 bound port atomically via -uerlportfile"));
	return true;
}

#endif
