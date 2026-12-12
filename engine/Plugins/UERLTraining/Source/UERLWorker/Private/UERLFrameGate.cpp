#include "UERLFrameGate.h"

#include "UERLWorkerLog.h"
#include "UERLWorkerRuntime.h"

#include "Engine/Engine.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CoreMisc.h"

bool UUERLFrameGate::Initialize(UEngine* InEngine)
{
	UnregisterExitHook();
	bClosed = false;
	bExitRequested.Store(false);
	SyncState = ECustomTimeStepSynchronizationState::Synchronized;
	PreExitHandle = FCoreDelegates::OnEnginePreExit.AddUObject(this, &UUERLFrameGate::NotifyEngineExit);
	UE_LOG(LogUERLWorker, Display, TEXT("[FLOW] request-driven Frame Gate installed"));
	return true;
}

void UUERLFrameGate::Shutdown(UEngine* InEngine)
{
	UnregisterExitHook();
	Close();
}

void UUERLFrameGate::BeginDestroy()
{
	UnregisterExitHook();
	Super::BeginDestroy();
}

void UUERLFrameGate::UnregisterExitHook()
{
	if (PreExitHandle.IsValid())
	{
		FCoreDelegates::OnEnginePreExit.Remove(PreExitHandle);
		PreExitHandle.Reset();
	}
}

void UUERLFrameGate::Close()
{
	if (!bClosed)
	{
		bClosed = true;
		SyncState = ECustomTimeStepSynchronizationState::Closed;
		UE_LOG(LogUERLWorker, Display, TEXT("[FLOW] request-driven Frame Gate closed"));
	}
}

void UUERLFrameGate::NotifyEngineExit()
{
	bExitRequested.Store(true);
	FUERLWorkerRuntime::Get().WakeRequestWaiter();
}

bool UUERLFrameGate::ShouldExitImmediately() const
{
	return bClosed || bExitRequested.Load() || IsEngineExitRequested();
}

ECustomTimeStepSynchronizationState UUERLFrameGate::GetSynchronizationState() const
{
	return SyncState;
}

FString UUERLFrameGate::GetDisplayName() const
{
	return TEXT("UERL Frame Gate");
}

void UUERLFrameGate::AdvanceAppTimeFixed(double PhysicsDt)
{
	UEngineCustomTimeStep::UpdateApplicationLastTime();
	FApp::SetDeltaTime(PhysicsDt);
	FApp::SetCurrentTime(FApp::GetLastTime() + PhysicsDt);
}

bool UUERLFrameGate::UpdateTimeStep(UEngine* InEngine)
{
	if (ShouldExitImmediately())
	{
		Close();
		return true;
	}
	FUERLWorkerRuntime& Runtime = FUERLWorkerRuntime::Get();
	if (!Runtime.IsActive())
	{
		return true;
	}

	const EUERLWorkerPhase Phase = Runtime.GetPhase();
	if (Phase == EUERLWorkerPhase::Booting)
	{
		return true;
	}
	if (Phase == EUERLWorkerPhase::ShuttingDown)
	{
		Close();
		return true;
	}
	if (Runtime.IsBridgeDisconnected())
	{
		Runtime.StopForBridgeDisconnect();
		return true;
	}
	if (Phase == EUERLWorkerPhase::Failed && !Runtime.StopForWorkerFailure())
	{
		return true;
	}
	if ((Phase == EUERLWorkerPhase::ActiveStep && Runtime.GetRemainingFrames() > 0)
		|| Phase == EUERLWorkerPhase::StabilizingInitialize)
	{
		AdvanceAppTimeFixed(Runtime.GetPhysicsDt());
		return false;
	}

	return WaitForNextFrame(Runtime);
}

bool UUERLFrameGate::WaitForNextFrame(FUERLWorkerRuntime& Runtime)
{
	for (;;)
	{
		if (ShouldExitImmediately())
		{
			Close();
			return true;
		}
		if (Runtime.IsBridgeDisconnected())
		{
			Runtime.StopForBridgeDisconnect();
			return true;
		}
		if (Runtime.GetPhase() == EUERLWorkerPhase::Failed)
		{
			if (!Runtime.StopForWorkerFailure())
			{
				return true;
			}
			Runtime.WaitForRequest(10);
			continue;
		}

		FUERLBridgeRequest Request;
		if (Runtime.TryTakeRequest(Request))
		{
			bool bReleaseFrame = false;
			bool bExit = false;
			Runtime.ProcessRequestGameThread(Request, bReleaseFrame, bExit);
			if (bExit)
			{
				return true;
			}
			if (bReleaseFrame)
			{
				AdvanceAppTimeFixed(Runtime.GetPhysicsDt());
				return false;
			}
			continue;
		}

		Runtime.WaitForRequest(10);
	}
}
