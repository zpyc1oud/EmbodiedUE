#include "UERLWorkerRuntime.h"
#include "UERLHostInputs.h"

#include "UERLRegistry.h"
#include "UERLFrameGate.h"
#include "UERLStepPipeline.h"
#include "UERLWorkerLog.h"

#include "Engine/World.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

#include <limits>

namespace
{
	bool WritePortFileAtomic(const FString& PortFilePath, int32 BoundPort, FString& OutError)
	{
		const FString ParentDir = FPaths::GetPath(PortFilePath);
		if (!ParentDir.IsEmpty() && !IFileManager::Get().MakeDirectory(*ParentDir, /*Tree=*/true))
		{
			OutError = FString::Printf(TEXT("cannot create parent directory '%s'"), *ParentDir);
			return false;
		}
		const FString TempPath = PortFilePath + TEXT(".tmp");
		const FString Content = FString::Printf(TEXT("%d\n"), BoundPort);
		if (!FFileHelper::SaveStringToFile(
			Content,
			*TempPath,
			FFileHelper::EEncodingOptions::ForceAnsi))
		{
			IFileManager::Get().Delete(*TempPath, /*RequireExists=*/false, /*EvenReadOnly=*/true, /*Quiet=*/true);
			OutError = FString::Printf(TEXT("failed to write temporary port file '%s'"), *TempPath);
			return false;
		}
		if (!IFileManager::Get().Move(
			*PortFilePath,
			*TempPath,
			/*bReplace=*/true,
			/*bEvenIfReadOnly=*/true))
		{
			IFileManager::Get().Delete(*TempPath, /*RequireExists=*/false, /*EvenReadOnly=*/true, /*Quiet=*/true);
			OutError = FString::Printf(TEXT("failed to rename '%s' to '%s'"), *TempPath, *PortFilePath);
			return false;
		}
		return true;
	}
}

FUERLWorkerRuntime& FUERLWorkerRuntime::Get()
{
	static FUERLWorkerRuntime Instance;
	return Instance;
}

FUERLWorkerRuntime::~FUERLWorkerRuntime()
{
	Deactivate();
}

bool FUERLWorkerRuntime::Activate(const FUERLWorkerLaunchConfig& Config, FSessionEnded OnSessionEnded)
{
	if (bActive)
	{
		UE_LOG(LogUERLWorker, Warning, TEXT("[FLOW] Worker Runtime is already active"));
		return true;
	}
	if (!Config.IsValid())
	{
		UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] invalid Worker launch configuration"));
		return false;
	}

	LaunchConfig = Config;
	{
		FScopeLock Guard(&SessionEndMutex);
		SessionEndedCallback = MoveTemp(OnSessionEnded);
		bSessionEndNotified = false;
	}
	ActiveProjection = FUERLWorkerProjection();
	ActiveProjection.PhysicsDt = UERLWorkerDefaults::PhysicsDt;
	ActiveProjection.DecimationMin = UERLWorkerDefaults::Decimation;
	ActiveProjection.DecimationMax = UERLWorkerDefaults::Decimation;
	Phase.Store(EUERLWorkerPhase::Booting);
	bBridgeDisconnected.Store(false);
	bRequestTimedOut.Store(false);
	bFatalResponsePending.Store(false);
	bRequestPending.Store(false);
	RemainingFrames = 0;
	ActiveStepDecimation = UERLWorkerDefaults::Decimation;
	RequestEvent = FPlatformProcess::GetSynchEventFromPool(false);
	DoneEvent = FPlatformProcess::GetSynchEventFromPool(true);
	if (!RequestEvent || !DoneEvent)
	{
		UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] failed to allocate Worker synchronization events"));
		Deactivate();
		return false;
	}

	FString Error;
	bActive = true;
	FUERLBridgeCapabilities Capabilities;
	Capabilities.ActivePresentationMode = LaunchConfig.PresentationMode == EUERLPresentationMode::None
		? TEXT("none")
		: LaunchConfig.PresentationMode == EUERLPresentationMode::Viewport
			? TEXT("viewport")
			: TEXT("gameplay");
	if (!BridgeServer.Start(LaunchConfig.Bridge, Capabilities, *this, Error))
	{
		UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] Bridge activation failed: %s"), *Error);
		Deactivate();
		return false;
	}

	const int32 BoundPort = BridgeServer.GetBoundPort();
	if (BoundPort <= 0)
	{
		UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] Bridge activation resolved invalid bound port %d"), BoundPort);
		Deactivate();
		return false;
	}
	if (!LaunchConfig.PortFilePath.IsEmpty())
	{
		FString PortFileError;
		if (!WritePortFileAtomic(LaunchConfig.PortFilePath, BoundPort, PortFileError))
		{
			UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] Port file handoff failed for '%s': %s"),
				*LaunchConfig.PortFilePath, *PortFileError);
			Deactivate();
			return false;
		}
	}

	UE_LOG(LogUERLWorker, Display, TEXT("[FLOW] Worker Runtime activated bound_port=%d; awaiting wire config"),
		BoundPort);
	return true;
}

void FUERLWorkerRuntime::Deactivate()
{
	if (!bActive && !RequestEvent && !DoneEvent)
	{
		return;
	}

	Phase.Store(EUERLWorkerPhase::ShuttingDown);
	bBridgeDisconnected.Store(true);
	bRequestTimedOut.Store(true);
	CloseFrameGate();
	{
		FScopeLock Guard(&RequestMutex);
		if (RequestEvent) { RequestEvent->Trigger(); }
		if (bRequestPending.Load())
		{
			PendingRequest.Fail(UERLBridgeError::ShuttingDown, TEXT("Worker is shutting down"));
			bRequestPending.Store(false);
		}
		if (DoneEvent) { DoneEvent->Trigger(); }
	}

	DestroyTrainingResources();
	BridgeServer.Stop();
	FrameGate.Reset();
	StepPipeline.Reset();
	{
		FScopeLock Guard(&SessionEndMutex);
		SessionEndedCallback = nullptr;
	}

	{
		FScopeLock Guard(&RequestMutex);
		if (RequestEvent)
		{
			FPlatformProcess::ReturnSynchEventToPool(RequestEvent);
			RequestEvent = nullptr;
		}
		if (DoneEvent)
		{
			FPlatformProcess::ReturnSynchEventToPool(DoneEvent);
			DoneEvent = nullptr;
		}
	}
	bActive = false;
}

bool FUERLWorkerRuntime::BindPipeline(UUERLStepPipeline* Pipeline)
{
	if (!Pipeline)
	{
		return false;
	}
	if (StepPipeline.IsValid() && StepPipeline.Get() != Pipeline)
	{
		UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] a Worker World is already bound; rejecting a second World"));
		return false;
	}
	StepPipeline = Pipeline;
	Phase.Store(EUERLWorkerPhase::WaitingInitialize);
	return true;
}

void FUERLWorkerRuntime::UnbindPipeline(UUERLStepPipeline* Pipeline)
{
	if (StepPipeline.Get() == Pipeline)
	{
		StepPipeline.Reset();
		if (bActive && Phase.Load() != EUERLWorkerPhase::ShuttingDown)
		{
			Phase.Store(EUERLWorkerPhase::Failed);
		}
	}
}

bool FUERLWorkerRuntime::AllocateStagingBuffers(const FUERLWorkerProjection& Projection)
{
	const int64 ActionCount = static_cast<int64>(Projection.NumSlots) * Projection.ActionWidth;
	const int64 StateCount = static_cast<int64>(Projection.NumSlots) * Projection.StateWidth;
	if (Projection.NumSlots <= 0 || ActionCount <= 0 || ActionCount > MAX_int32
		|| StateCount <= 0 || StateCount > MAX_int32)
	{
		return false;
	}
	StagedActions.SetNumZeroed(static_cast<int32>(ActionCount));
	StagedStates.SetNumZeroed(static_cast<int32>(StateCount));
	StagedFaults.SetNumZeroed(Projection.NumSlots);
	StagedResetMask.SetNumZeroed(Projection.NumSlots);
	StagedEpisodes.SetNumZeroed(Projection.NumSlots);
	return true;
}

void FUERLWorkerRuntime::ResetStagingBuffers()
{
	FScopeLock Guard(&RequestMutex);
	StagedActions.Reset();
	StagedStates.Reset();
	StagedFaults.Reset();
	StagedResetMask.Reset();
	StagedEpisodes.Reset();
}

bool FUERLWorkerRuntime::HasBatchOutput(EUERLBridgeRequestType Type)
{
	return Type == EUERLBridgeRequestType::CommitInitialize
		|| Type == EUERLBridgeRequestType::Step
		|| Type == EUERLBridgeRequestType::Reset;
}

void FUERLWorkerRuntime::BindStagedOutputViewsLocked(
	const FUERLBridgeRequest& InRequest,
	FUERLBridgeRequest& OutStagedRequest)
{
	if (!HasBatchOutput(InRequest.Type))
	{
		return;
	}
	if (InRequest.States.IsValid()
		&& static_cast<int64>(InRequest.States.NumRows) * InRequest.States.NumColumns == StagedStates.Num())
	{
		OutStagedRequest.States = { StagedStates.GetData(), InRequest.States.NumRows, InRequest.States.NumColumns };
	}
	if (InRequest.Faults.IsValid() && InRequest.Faults.NumRows == StagedFaults.Num())
	{
		OutStagedRequest.Faults = { StagedFaults.GetData(), InRequest.Faults.NumRows };
	}
}

void FUERLWorkerRuntime::StageRequestInputsLocked(
	const FUERLBridgeRequest& InRequest,
	FUERLBridgeRequest& OutStagedRequest)
{
	OutStagedRequest = InRequest;
	OutStagedRequest.Actions = { nullptr, InRequest.Actions.NumRows, InRequest.Actions.NumColumns };
	OutStagedRequest.States = { nullptr, InRequest.States.NumRows, InRequest.States.NumColumns };
	OutStagedRequest.Faults = { nullptr, InRequest.Faults.NumRows };

	if (InRequest.Type == EUERLBridgeRequestType::CommitInitialize && InRequest.Projection.IsValid())
	{
		AllocateStagingBuffers(InRequest.Projection);
	}
	if (InRequest.Type == EUERLBridgeRequestType::Step
		&& InRequest.Actions.IsValid()
		&& static_cast<int64>(InRequest.Actions.NumRows) * InRequest.Actions.NumColumns == StagedActions.Num())
	{
		FMemory::Memcpy(
			StagedActions.GetData(),
			InRequest.Actions.Data,
			static_cast<SIZE_T>(StagedActions.Num()) * sizeof(float));
		OutStagedRequest.Actions = { StagedActions.GetData(), InRequest.Actions.NumRows, InRequest.Actions.NumColumns };
	}
	if (InRequest.Type == EUERLBridgeRequestType::Reset && StagedResetMask.Num() > 0)
	{
		FMemory::Memzero(StagedResetMask.GetData(), StagedResetMask.Num());
		for (const int32 SlotId : InRequest.ResetSlots)
		{
			if (SlotId >= 0 && SlotId < StagedResetMask.Num())
			{
				StagedResetMask[SlotId] = 1;
			}
		}
	}
	BindStagedOutputViewsLocked(InRequest, OutStagedRequest);
}

void FUERLWorkerRuntime::CopyStagedOutputsLocked(
	const FUERLBridgeRequest& Completed,
	FUERLBridgeRequest& InOutRequest) const
{
	const FUERLConstBatchView CallerActions = InOutRequest.Actions;
	const FUERLMutableBatchView CallerStates = InOutRequest.States;
	const FUERLFaultBatchView CallerFaults = InOutRequest.Faults;

	InOutRequest = Completed;
	InOutRequest.Actions = CallerActions;
	InOutRequest.States = CallerStates;
	InOutRequest.Faults = CallerFaults;

	if (!InOutRequest.bOk)
	{
		return;
	}
	if (HasBatchOutput(InOutRequest.Type))
	{
		if (CallerStates.IsValid()
			&& static_cast<int64>(CallerStates.NumRows) * CallerStates.NumColumns == StagedStates.Num())
		{
			FMemory::Memcpy(
				CallerStates.Data,
				StagedStates.GetData(),
				static_cast<SIZE_T>(StagedStates.Num()) * sizeof(float));
		}
		if (CallerFaults.IsValid() && CallerFaults.NumRows == StagedFaults.Num())
		{
			FMemory::Memcpy(
				CallerFaults.Data,
				StagedFaults.GetData(),
				static_cast<SIZE_T>(StagedFaults.Num()) * sizeof(uint8));
		}
	}
	if ((InOutRequest.Type == EUERLBridgeRequestType::CommitInitialize
		|| InOutRequest.Type == EUERLBridgeRequestType::Reset
		|| InOutRequest.Type == EUERLBridgeRequestType::Shutdown)
		&& StagedEpisodes.Num() > 0 && Completed.EpisodeIndices.Num() == StagedEpisodes.Num())
	{
		InOutRequest.EpisodeIndices = StagedEpisodes;
	}
}

void FUERLWorkerRuntime::AbortActiveStepForCancel()
{
	RemainingFrames = 0;
	ActiveStepRequest = FUERLBridgeRequest();
	if (Phase.Load() != EUERLWorkerPhase::ShuttingDown)
	{
		Phase.Store(EUERLWorkerPhase::Failed);
	}
}

bool FUERLWorkerRuntime::EnqueueRequestLocked(FUERLBridgeRequest& InOutRequest)
{
	if (bRequestPending.Load())
	{
		InOutRequest.Fail(UERLBridgeError::AlreadyInflight, TEXT("a Worker request is already pending"));
		return false;
	}
	if (bBridgeDisconnected.Load())
	{
		InOutRequest.Fail(UERLBridgeError::TransportFailure, TEXT("Worker session is disconnected"));
		return false;
	}
	bRequestTimedOut.Store(false);
	StageRequestInputsLocked(InOutRequest, PendingRequest);
	PendingRequest.bOk = false;
	PendingRequest.ErrorCode = UERLBridgeError::WorkerFatal;
	PendingRequest.ErrorMessage.Reset();
	DoneEvent->Reset();
	bRequestPending.Store(true);
	return true;
}

void FUERLWorkerRuntime::SubmitAndWait(FUERLBridgeRequest& InOutRequest)
{
	checkf(!IsInGameThread(), TEXT("Bridge requests must enter the Worker from its I/O thread"));
	if (!RequestEvent || !DoneEvent || !bActive)
	{
		InOutRequest.Fail(UERLBridgeError::ShuttingDown, TEXT("Worker Runtime is inactive"));
		return;
	}
	if (bBridgeDisconnected.Load() || IsEngineExitRequested())
	{
		InOutRequest.Fail(UERLBridgeError::TransportFailure, TEXT("Worker session is disconnected or exiting"));
		return;
	}
	if (InOutRequest.Type == EUERLBridgeRequestType::Step)
	{
		InOutRequest.StepTiming.SubmittedAtSeconds = FPlatformTime::Seconds();
	}
	else if (InOutRequest.Type == EUERLBridgeRequestType::Reset)
	{
		InOutRequest.ResetTiming.SubmittedAtSeconds = FPlatformTime::Seconds();
	}

	{
		FScopeLock Guard(&RequestMutex);
		if (!EnqueueRequestLocked(InOutRequest))
		{
			return;
		}
	}
	RequestEvent->Trigger();

	bool bCompleted = false;
	const double Deadline = FPlatformTime::Seconds() + FMath::Max(1u, InOutRequest.TimeoutMs) / 1000.0;
	while (!(bCompleted = DoneEvent->Wait(FTimespan::FromMilliseconds(10))))
	{
		if (bBridgeDisconnected.Load() || IsEngineExitRequested() || FPlatformTime::Seconds() >= Deadline)
		{
			break;
		}
	}

	FScopeLock Guard(&RequestMutex);
	FinalizeSubmittedRequestLocked(bCompleted, InOutRequest);
}

void FUERLWorkerRuntime::FinalizeSubmittedRequestLocked(bool bCompleted, FUERLBridgeRequest& InOutRequest)
{
	if ((bCompleted || !bRequestPending.Load()) && !IsRequestCancelled())
	{
		CopyStagedOutputsLocked(PendingRequest, InOutRequest);
		return;
	}
	bRequestTimedOut.Store(true);
	bBridgeDisconnected.Store(true);
	bRequestPending.Store(false);
	InOutRequest.Fail(UERLBridgeError::TransportFailure, TEXT("Worker request deadline expired or session stopped"));
	if (RequestEvent) { RequestEvent->Trigger(); }
}

void FUERLWorkerRuntime::NotifyBridgeDisconnected()
{
	bBridgeDisconnected.Store(true);
	WakeRequestWaiter();
}

void FUERLWorkerRuntime::WakeRequestWaiter()
{
	FScopeLock Guard(&RequestMutex);
	if (RequestEvent) { RequestEvent->Trigger(); }
}

bool FUERLWorkerRuntime::BindFrameGate(UUERLFrameGate* InFrameGate)
{
	if (!InFrameGate || (FrameGate.IsValid() && FrameGate.Get() != InFrameGate))
	{
		return false;
	}
	FrameGate = InFrameGate;
	return true;
}

void FUERLWorkerRuntime::UnbindFrameGate(UUERLFrameGate* InFrameGate)
{
	if (FrameGate.Get() == InFrameGate)
	{
		FrameGate.Reset();
	}
}

void FUERLWorkerRuntime::NotifyBridgeShutdownComplete()
{
	NotifySessionEnded(EUERLSessionEndReason::GracefulShutdown);
}

bool FUERLWorkerRuntime::TryTakeRequest(FUERLBridgeRequest& OutRequest)
{
	if (!bRequestPending.Load() || IsRequestCancelled())
	{
		return false;
	}
	FScopeLock Guard(&RequestMutex);
	if (!bRequestPending.Load() || IsRequestCancelled())
	{
		return false;
	}
	OutRequest = PendingRequest;
	return true;
}

void FUERLWorkerRuntime::WaitForRequest(uint32 TimeoutMs)
{
	if (IsEngineExitRequested() || bBridgeDisconnected.Load())
	{
		return;
	}
	if (RequestEvent) { RequestEvent->Wait(TimeoutMs); }
}

void FUERLWorkerRuntime::CompleteRequest(const FUERLBridgeRequest& Response)
{
	{
		FScopeLock Guard(&RequestMutex);
		if (IsRequestCancelled())
		{
			bRequestPending.Store(false);
			return;
		}
		PendingRequest = Response;
		if (Response.EpisodeIndices.Num() > 0)
		{
			StagedEpisodes = Response.EpisodeIndices;
		}
		bRequestPending.Store(false);
	}
	if (DoneEvent) { DoneEvent->Trigger(); }
}

void FUERLWorkerRuntime::FailPendingRequest(int32 ErrorCode, const FString& Message)
{
	FUERLBridgeRequest Request;
	if (TryTakeRequest(Request))
	{
		Request.Fail(ErrorCode, Message);
		CompleteRequest(Request);
	}
}

void FUERLWorkerRuntime::StopForBridgeDisconnect()
{
	const bool bWorkerFatal = Phase.Load() == EUERLWorkerPhase::Failed;
	const int32 StoppedFrames = RemainingFrames;
	FailPendingRequest(UERLBridgeError::ShuttingDown, TEXT("Bridge disconnected or request deadline expired"));
	CloseFrameGate();
	DestroyTrainingResources();
	if (Phase.Load() != EUERLWorkerPhase::ShuttingDown)
	{
		Phase.Store(EUERLWorkerPhase::Failed);
	}
	UE_LOG(LogUERLWorker, Display,
		TEXT("[VERIFY] Bridge failure stopped Worker with remaining_frames=%d"), StoppedFrames);
	NotifySessionEnded(bWorkerFatal
		? EUERLSessionEndReason::WorkerFatal
		: EUERLSessionEndReason::BridgeDisconnected);
}

bool FUERLWorkerRuntime::StopForWorkerFailure()
{
	const bool bAwaitTransport = bFatalResponsePending.Load() || bRequestPending.Load();
	if (bRequestPending.Load())
	{
		bFatalResponsePending.Store(true);
	}
	FailPendingRequest(UERLBridgeError::WorkerFatal, TEXT("Worker is in Failed state"));
	CloseFrameGate();
	DestroyTrainingResources();
	if (!bAwaitTransport)
	{
		NotifySessionEnded(EUERLSessionEndReason::WorkerFatal);
	}
	return bAwaitTransport;
}

void FUERLWorkerRuntime::ProcessRequestGameThread(
	FUERLBridgeRequest& Request,
	bool& bOutReleaseFrame,
	bool& bOutExit)
{
	check(IsInGameThread());
	bOutReleaseFrame = false;
	bOutExit = false;
	bool bExitAfterCompletion = false;
	if (Request.Type == EUERLBridgeRequestType::Step)
	{
		Request.StepTiming.QueueWaitSeconds =
			FPlatformTime::Seconds() - Request.StepTiming.SubmittedAtSeconds;
	}
	else if (Request.Type == EUERLBridgeRequestType::Reset)
	{
		Request.ResetTiming.QueueWaitSeconds =
			FPlatformTime::Seconds() - Request.ResetTiming.SubmittedAtSeconds;
	}

	switch (Request.Type)
	{
	case EUERLBridgeRequestType::PrepareInitialize:
		PrepareInitialize(Request);
		break;
	case EUERLBridgeRequestType::CommitInitialize:
		CommitInitialize(Request);
		bOutReleaseFrame = Request.bOk
			&& Phase.Load() == EUERLWorkerPhase::StabilizingInitialize;
		break;
	case EUERLBridgeRequestType::AbortInitialize:
		AbortInitialize(Request);
		break;
	case EUERLBridgeRequestType::Ready:
		ExecuteReady(Request);
		break;
	case EUERLBridgeRequestType::Step:
		BeginStep(Request);
		bOutReleaseFrame = Request.bOk;
		break;
	case EUERLBridgeRequestType::Event:
		ExecuteEvent(Request);
		break;
	case EUERLBridgeRequestType::Reset:
		ExecuteReset(Request);
		break;
	case EUERLBridgeRequestType::Shutdown:
		ExecuteShutdown(Request);
		bExitAfterCompletion = true;
		break;
	default:
		Request.Fail(UERLBridgeError::ProtocolViolation, TEXT("unknown Worker request"));
		break;
	}

	if (!bOutReleaseFrame)
	{
		CompleteRequest(Request);
	}
	bOutExit = bExitAfterCompletion;
}

void FUERLWorkerRuntime::PrepareInitialize(FUERLBridgeRequest& Request)
{
	if (!RequirePhase(EUERLWorkerPhase::WaitingInitialize, TEXT("PrepareInitialize"), Request))
	{
		return;
	}
	FString Error;
	if (!Request.Projection.IsWorkerConfigValid())
	{
		FailWorker(
			TEXT("Initialize worker_config is incomplete or invalid"),
			&Request,
			UERLBridgeError::ConfigRejected);
		return;
	}
	if (!Request.Projection.EnvironmentConfig.ResetDistributions.IsEmpty()
		|| !Request.Projection.RobotConfig.ResetDistributions.IsEmpty())
	{
		FailWorker(
			TEXT("UE provider reset distributions are unsupported; Python must supply sampled reset values"),
			&Request,
			UERLBridgeError::ConfigRejected);
		return;
	}
	UUERLStepPipeline* Pipeline = StepPipeline.Get();
	if (!Pipeline || !Pipeline->IsReady())
	{
		FailWorker(TEXT("training World is not ready"), &Request);
		return;
	}
	UWorld* World = Pipeline->GetBoundWorld();
	check(World);
	const FString LoadedWorldMap = UWorld::RemovePIEPrefix(World->GetOutermost()->GetName());
	if (LoadedWorldMap != Request.Projection.WorldMap)
	{
		FailWorker(
			FString::Printf(
				TEXT("loaded World '%s' does not match worker_config.world_map '%s'"),
				*LoadedWorldMap,
				*Request.Projection.WorldMap),
			&Request,
			UERLBridgeError::ConfigRejected);
		return;
	}
	if (!Pipeline->DidStartupGatePass() || !Pipeline->ValidateRequestedPhysics(Request.Projection.PhysicsDt, Error))
	{
		FailWorker(
			Error.IsEmpty() ? Pipeline->GetGateFailure() : Error,
			&Request,
			UERLBridgeError::ConfigRejected);
		return;
	}

	PreparedEnvironmentFactory = FUERLEnvironmentRegistry::Get().Resolve(Request.Projection.EnvironmentId, Error);
	if (!PreparedEnvironmentFactory)
	{
		FailWorker(Error, &Request, UERLBridgeError::ConfigRejected);
		return;
	}
	PreparedRobotFactory = FUERLRobotRegistry::Get().Resolve(Request.Projection.RobotId, Error);
	if (!PreparedRobotFactory)
	{
		ClearPreparedState();
		FailWorker(Error, &Request, UERLBridgeError::ConfigRejected);
		return;
	}
	if (!PreparedEnvironmentFactory->ValidateConfig(Request.Projection.EnvironmentConfig, EffectiveEnvironmentConfig, Error)
		|| !PreparedRobotFactory->ValidateConfig(Request.Projection.RobotConfig, EffectiveRobotConfig, Error))
	{
		ClearPreparedState();
		FailWorker(Error, &Request, UERLBridgeError::ConfigRejected);
		return;
	}

	AvailableActionFields = PreparedRobotFactory->Describe().ActionFields;
	AvailableStateFields = PreparedEnvironmentFactory->Describe().StateFields;
	AvailableStateFields.Append(PreparedRobotFactory->Describe().StateFields);
	if (!ResolveUERLHostInputs(Request.Projection.Inputs, AvailableStateFields, Error))
	{
		ClearPreparedState(); FailWorker(Error, &Request, UERLBridgeError::ConfigRejected); return;
	}
	for (const FUERLResolvedInput& Input : Request.Projection.Inputs)
	{
		for (const FUERLFieldDescriptor& Field : Input.Fields)
		{
			if (!AvailableStateFields.ContainsByPredicate([&](const auto& F) { return F.Name == Field.Name; }))
			{ AvailableStateFields.Add(Field); }
		}
	}
	Request.Projection.EnvironmentConfig = EffectiveEnvironmentConfig;
	Request.Projection.RobotConfig = EffectiveRobotConfig;
	Request.AvailableActionFields = AvailableActionFields;
	Request.AvailableStateFields = AvailableStateFields;
	Request.AvailableTopology = PreparedRobotFactory->Describe().Topology;
	ActiveProjection = Request.Projection;
	Request.Succeed();
	Phase.Store(EUERLWorkerPhase::Prepared);
}

void FUERLWorkerRuntime::CommitInitialize(FUERLBridgeRequest& Request)
{
	if (!RequirePhase(EUERLWorkerPhase::Prepared, TEXT("CommitInitialize"), Request))
	{
		return;
	}
	checkf(PreparedEnvironmentFactory && PreparedRobotFactory,
		TEXT("Prepared Worker is missing its provider factories"));
	FString Error;
	if (!Request.Projection.IsValid())
	{
		FailWorker(TEXT("CommitInitialize projection is incomplete or invalid"), &Request);
		return;
	}
	if (!PreparedEnvironmentFactory->ValidateConfig(Request.Projection.EnvironmentConfig, EffectiveEnvironmentConfig, Error)
		|| !PreparedRobotFactory->ValidateConfig(Request.Projection.RobotConfig, EffectiveRobotConfig, Error))
	{
		ClearPreparedState();
		FailWorker(Error, &Request, UERLBridgeError::ConfigRejected);
		return;
	}
	AvailableActionFields = PreparedRobotFactory->Describe().ActionFields;
	AvailableStateFields = PreparedEnvironmentFactory->Describe().StateFields;
	AvailableStateFields.Append(PreparedRobotFactory->Describe().StateFields);
	if (!ResolveUERLHostInputs(Request.Projection.Inputs, AvailableStateFields, Error))
	{
		ClearPreparedState(); FailWorker(Error, &Request, UERLBridgeError::ConfigRejected); return;
	}
	for (const FUERLResolvedInput& Input : Request.Projection.Inputs)
	{
		for (const FUERLFieldDescriptor& Field : Input.Fields)
		{
			if (!AvailableStateFields.ContainsByPredicate([&](const auto& F) { return F.Name == Field.Name; }))
			{ AvailableStateFields.Add(Field); }
		}
	}
	Request.Projection.EnvironmentConfig = EffectiveEnvironmentConfig;
	Request.Projection.RobotConfig = EffectiveRobotConfig;
	Request.AvailableActionFields = AvailableActionFields;
	Request.AvailableStateFields = AvailableStateFields;
	Request.AvailableTopology = PreparedRobotFactory->Describe().Topology;
	ActiveProjection = Request.Projection;
	if (!BatchBinding.Compile(Request.SelectedSchema, AvailableActionFields, AvailableStateFields, Error))
	{
		ClearPreparedState();
		FailWorker(Error, &Request);
		return;
	}
	if (!ValidateStateBatch(Request, Request.Projection, Error))
	{
		ClearPreparedState();
		FailWorker(Error, &Request);
		return;
	}
	UUERLStepPipeline* Pipeline = StepPipeline.Get();
	UWorld* World = Pipeline ? Pipeline->GetBoundWorld() : nullptr;
	if (!World)
	{
		FailWorker(TEXT("training World disappeared during CommitInitialize"), &Request);
		return;
	}

	TArray<FUERLFieldDescriptor> SelectedStateFields;
	SelectedStateFields.Reserve(Request.SelectedSchema.StateFields.Num());
	for (const FUERLBatchFieldBinding& Binding : Request.SelectedSchema.StateFields)
	{
		SelectedStateFields.Add(Binding.Field);
	}
	Pool = MakeUnique<FUERLEnvironmentPool>();
	if (!Pool->Create(*World, Request.Projection.NumSlots,
		PreparedEnvironmentFactory.ToSharedRef(), EffectiveEnvironmentConfig,
		PreparedRobotFactory.ToSharedRef(), EffectiveRobotConfig, SelectedStateFields,
		Request.Projection.TerrainConfig, Error, Request.Projection.Inputs))
	{
		FailWorker(Error, &Request);
		return;
	}
#if WITH_DEV_AUTOMATION_TESTS
	if (FParse::Param(FCommandLine::Get(), TEXT("uerltestinitializefailure")))
	{
		FailWorker(TEXT("test-only forced Initialize failure after Pool creation"), &Request);
		return;
	}
#endif

	if (!Pool->InitializeSlots(Request.TerrainLevels, Error))
	{
		FailWorker(Error, &Request);
		return;
	}

	Safety.Initialize(Request.Projection.NumSlots, Request.SelectedSchema.StateWidth);
	{
		FScopeLock Guard(&RequestMutex);
		if (StagedStates.Num() != static_cast<int64>(Request.Projection.NumSlots) * Request.Projection.StateWidth)
		{
			AllocateStagingBuffers(Request.Projection);
		}
	}
	ActiveInitializeRequest = Request;
	ActiveInitializeRequest.States = { StagedStates.GetData(), Request.Projection.NumSlots, Request.Projection.StateWidth };
	ActiveInitializeRequest.Faults = { StagedFaults.GetData(), Request.Projection.NumSlots };
	ActiveInitializeRequest.Succeed();
	ClearPreparedState();
	Request.Succeed();
	Phase.Store(EUERLWorkerPhase::StabilizingInitialize);
	UE_LOG(LogUERLWorker, Display,
		TEXT("[FLOW] Worker spawned slots=%d -> StabilizingInitialize"), Pool->Num());
}

void FUERLWorkerRuntime::FinishInitializeStabilization()
{
	if (IsRequestCancelled())
	{
		ActiveInitializeRequest = FUERLBridgeRequest();
		if (Phase.Load() != EUERLWorkerPhase::ShuttingDown)
		{
			Phase.Store(EUERLWorkerPhase::Failed);
		}
		return;
	}
	if (Phase.Load() != EUERLWorkerPhase::StabilizingInitialize || !Pool)
	{
		return;
	}
	FString Error;
	const TArray<int32>& AllSlots = Pool->AllSlotIds();
	FUERLNamedStateWriter Writer(BatchBinding, ActiveInitializeRequest.States);
	Writer.FillAll(std::numeric_limits<float>::quiet_NaN());
	if (!Pool->CollectState(AllSlots, Writer, Error))
	{
		FailWorker(Error, &ActiveInitializeRequest);
		CompleteRequest(ActiveInitializeRequest);
		return;
	}
	Pool->ValidateSlots(AllSlots, ProviderFaults);
	if (!Safety.AcceptInitial(
		ActiveInitializeRequest.States,
		ProviderFaults,
		ActiveInitializeRequest.Faults,
		Error))
	{
		FailWorker(Error, &ActiveInitializeRequest);
		CompleteRequest(ActiveInitializeRequest);
		return;
	}
	UUERLStepPipeline* Pipeline = StepPipeline.Get();
	if (!Pipeline || !Pipeline->CaptureSolverBaseline(Error))
	{
		FailWorker(
			Error.IsEmpty() ? TEXT("training World disappeared during Initialize stabilization") : Error,
			&ActiveInitializeRequest);
		CompleteRequest(ActiveInitializeRequest);
		return;
	}
	ActiveInitializeRequest.EpisodeIndices = Pool->EpisodeIndices();
	ActiveInitializeRequest.Succeed();
	Phase.Store(EUERLWorkerPhase::WaitingReady);
	CompleteRequest(ActiveInitializeRequest);
	ActiveInitializeRequest = FUERLBridgeRequest();
	UE_LOG(LogUERLWorker, Display,
		TEXT("[FLOW] Worker physics stabilized -> WaitingReady"));
}

void FUERLWorkerRuntime::ExecuteReady(FUERLBridgeRequest& Request)
{
	if (!RequirePhase(EUERLWorkerPhase::WaitingReady, TEXT("Ready"), Request))
	{
		return;
	}
	checkf(Pool, TEXT("WaitingReady Worker is missing its Environment Pool"));
	Phase.Store(EUERLWorkerPhase::Idle);
	Request.Succeed();
	UE_LOG(LogUERLWorker, Display, TEXT("[FLOW] Ready manifest acknowledged -> Idle"));
}

void FUERLWorkerRuntime::AbortInitialize(FUERLBridgeRequest& Request)
{
	if (!RequirePhase(EUERLWorkerPhase::Prepared, TEXT("AbortInitialize"), Request))
	{
		return;
	}
	ClearPreparedState();
	Phase.Store(EUERLWorkerPhase::WaitingInitialize);
	Request.Succeed();
}

bool FUERLWorkerRuntime::RequirePhase(
	EUERLWorkerPhase Expected,
	const TCHAR* Operation,
	FUERLBridgeRequest& Request)
{
	const EUERLWorkerPhase Actual = Phase.Load();
	if (Actual == Expected)
	{
		return true;
	}
	FailWorker(FString::Printf(
		TEXT("%s is invalid in Worker phase %d; expected phase %d"),
		Operation, static_cast<int32>(Actual), static_cast<int32>(Expected)), &Request);
	return false;
}

bool FUERLWorkerRuntime::ValidateStateBatch(
	const FUERLBridgeRequest& Request,
	const FUERLWorkerProjection& Projection,
	FString& OutError) const
{
	if (!Request.States.IsValid() || !Request.Faults.IsValid()
		|| Request.States.NumRows != Projection.NumSlots
		|| Request.States.NumColumns != Projection.StateWidth
		|| Request.Faults.NumRows != Projection.NumSlots)
	{
		OutError = TEXT("Worker State/Fault batch does not match the selected Schema");
		return false;
	}
	return true;
}

void FUERLWorkerRuntime::FailWorker(
	const FString& Message,
	FUERLBridgeRequest* Request,
	int32 ErrorCode)
{
	UE_LOG(LogUERLWorker, Error, TEXT("[VERIFY] Worker Session-fatal: %s"), *Message);
	Phase.Store(EUERLWorkerPhase::Failed);
	RemainingFrames = 0;
	if (Request)
	{
		bFatalResponsePending.Store(true);
		Request->Fail(ErrorCode, Message);
	}
}

void FUERLWorkerRuntime::ClearPreparedState()
{
	PreparedEnvironmentFactory.Reset();
	PreparedRobotFactory.Reset();
	EffectiveEnvironmentConfig = FUERLProviderConfig();
	EffectiveRobotConfig = FUERLProviderConfig();
	AvailableActionFields.Reset();
	AvailableStateFields.Reset();
}

void FUERLWorkerRuntime::CloseFrameGate()
{
	if (UUERLFrameGate* Gate = FrameGate.Get())
	{
		Gate->Close();
	}
}

void FUERLWorkerRuntime::DestroyTrainingResources()
{
	const int32 DestroyedSlots = Pool ? Pool->Num() : 0;
	const int32 StoppedFrames = RemainingFrames;
	if (UUERLStepPipeline* Pipeline = StepPipeline.Get())
	{
		Pipeline->DeactivateForWorker();
	}
	RemainingFrames = 0;
	ActiveStepDecimation = UERLWorkerDefaults::Decimation;
	ActiveInitializeRequest = FUERLBridgeRequest();
	ActiveStepRequest = FUERLBridgeRequest();
	ResetStagingBuffers();
	if (Pool)
	{
		Pool->Destroy();
		Pool.Reset();
	}
	Safety.Reset();
	ProviderFaults.Reset();
	BatchBinding.Reset();
	ClearPreparedState();
	UE_LOG(LogUERLWorker, Display,
		TEXT("[VERIFY] Worker training resources destroyed slots=%d remaining_frames=%d"),
		DestroyedSlots, StoppedFrames);
}

void FUERLWorkerRuntime::NotifySessionEnded(EUERLSessionEndReason Reason)
{
	FSessionEnded Callback;
	{
		FScopeLock Guard(&SessionEndMutex);
		if (bSessionEndNotified)
		{
			return;
		}
		bSessionEndNotified = true;
		Callback = SessionEndedCallback;
	}
	if (Callback)
	{
		Callback(Reason);
	}
}

#if WITH_DEV_AUTOMATION_TESTS
void FUERLWorkerRuntime::ConfigureStagingForTest(const FUERLWorkerProjection& Projection, EUERLWorkerPhase InitialPhase)
{
	FScopeLock Guard(&RequestMutex);
	ActiveProjection = Projection;
	AllocateStagingBuffers(Projection);
	Phase.Store(InitialPhase);
}

void FUERLWorkerRuntime::StageActiveStepForTest(const FUERLBridgeRequest& Request, int32 InRemainingFrames)
{
	ActiveStepRequest = Request;
	ActiveStepDecimation = FMath::Max(1, InRemainingFrames);
	RemainingFrames = ActiveStepDecimation;
	Phase.Store(EUERLWorkerPhase::ActiveStep);
}

void FUERLWorkerRuntime::CompleteRequestForTest(const FUERLBridgeRequest& Response)
{
	CompleteRequest(Response);
}
#endif
