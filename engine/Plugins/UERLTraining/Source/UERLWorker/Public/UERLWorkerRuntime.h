#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "Templates/Atomic.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UERLBatchBinding.h"
#include "UERLBridgeServer.h"
#include "UERLEnvironmentPool.h"
#include "UERLSafetyMonitor.h"
#include "UERLSessionConfig.h"

class FEvent;
class UUERLFrameGate;
class UUERLStepPipeline;

namespace UERLWorkerDefaults
{
	constexpr double PhysicsDt = 1.0 / 120.0;
	constexpr int32 Decimation = 2;
}

enum class EUERLWorkerPhase : uint8
{
	Booting,
	WaitingInitialize,
	Prepared,
	StabilizingInitialize,
	WaitingReady,
	Idle,
	ActiveStep,
	ShuttingDown,
	Failed,
};

class UERLWORKER_API FUERLWorkerRuntime final : public IBridgeRequestHandler
{
public:
	using FSessionEnded = TFunction<void(EUERLSessionEndReason)>;

	static FUERLWorkerRuntime& Get();

	FUERLWorkerRuntime(const FUERLWorkerRuntime&) = delete;
	FUERLWorkerRuntime& operator=(const FUERLWorkerRuntime&) = delete;

	bool Activate(const FUERLWorkerLaunchConfig& Config, FSessionEnded OnSessionEnded);
	void Deactivate();
	bool IsActive() const { return bActive; }
	const FUERLWorkerLaunchConfig& GetConfig() const { return LaunchConfig; }
	int32 GetBoundPort() const { return BridgeServer.GetBoundPort(); }

	EUERLWorkerPhase GetPhase() const { return Phase.Load(); }
	double GetPhysicsDt() const { return ActiveProjection.PhysicsDt; }
	int32 GetDecimationMin() const { return ActiveProjection.DecimationMin; }
	int32 GetDecimationMax() const { return ActiveProjection.DecimationMax; }
	int32 GetActiveStepDecimation() const { return ActiveStepDecimation; }
	int32 GetRemainingFrames() const { return RemainingFrames; }

	bool BindPipeline(UUERLStepPipeline* Pipeline);
	void UnbindPipeline(UUERLStepPipeline* Pipeline);
	bool BindFrameGate(UUERLFrameGate* InFrameGate);
	void UnbindFrameGate(UUERLFrameGate* InFrameGate);

	virtual void SubmitAndWait(FUERLBridgeRequest& InOutRequest) override;
	virtual void NotifyBridgeDisconnected() override;
	virtual void NotifyBridgeShutdownComplete() override;

	bool TryTakeRequest(FUERLBridgeRequest& OutRequest);
	void WaitForRequest(uint32 TimeoutMs);
	void WakeRequestWaiter();
	void ProcessRequestGameThread(FUERLBridgeRequest& Request, bool& bOutReleaseFrame, bool& bOutExit);
	void FailPendingRequest(int32 ErrorCode, const FString& Message);
	void StopForBridgeDisconnect();
	bool StopForWorkerFailure();
	bool IsBridgeDisconnected() const { return bBridgeDisconnected.Load(); }
	bool IsRequestCancelled() const { return bRequestTimedOut.Load() || bBridgeDisconnected.Load(); }

	bool ApplyActiveCommands();
	bool ShouldApplyActiveCommands() const;
	bool RequiresCommandsEveryPhysicsFrame() const;
	void BeginPhysicsFrameTiming();
	void EndPhysicsFrameTiming();
	int32 CompletePhysicsFrames(int32 FrameCount);
	void FinishActiveStep();
	void FailActiveStep(const FString& Message);
	void FinishInitializeStabilization();

#if WITH_DEV_AUTOMATION_TESTS
	void ConfigureStagingForTest(const FUERLWorkerProjection& Projection, EUERLWorkerPhase InitialPhase);
	void StageActiveStepForTest(const FUERLBridgeRequest& Request, int32 InRemainingFrames);
	void CompleteRequestForTest(const FUERLBridgeRequest& Response);
#endif

private:
	FUERLWorkerRuntime() = default;
	~FUERLWorkerRuntime();

	bool AllocateStagingBuffers(const FUERLWorkerProjection& Projection);
	void ResetStagingBuffers();
	static bool HasBatchOutput(EUERLBridgeRequestType Type);
	void BindStagedOutputViewsLocked(const FUERLBridgeRequest& InRequest, FUERLBridgeRequest& OutStagedRequest);
	void StageRequestInputsLocked(const FUERLBridgeRequest& InRequest, FUERLBridgeRequest& OutStagedRequest);
	void CopyStagedOutputsLocked(const FUERLBridgeRequest& Completed, FUERLBridgeRequest& InOutRequest) const;
	bool EnqueueRequestLocked(FUERLBridgeRequest& InOutRequest);
	void FinalizeSubmittedRequestLocked(bool bCompleted, FUERLBridgeRequest& InOutRequest);
	void AbortActiveStepForCancel();

	void CompleteRequest(const FUERLBridgeRequest& Response);
	void PrepareInitialize(FUERLBridgeRequest& Request);
	void CommitInitialize(FUERLBridgeRequest& Request);
	void AbortInitialize(FUERLBridgeRequest& Request);
	void ExecuteReady(FUERLBridgeRequest& Request);
	void ExecuteEvent(FUERLBridgeRequest& Request);
	void ExecuteReset(FUERLBridgeRequest& Request);
	void ExecuteShutdown(FUERLBridgeRequest& Request);
	void BeginStep(FUERLBridgeRequest& Request);
	bool RequirePhase(EUERLWorkerPhase Expected, const TCHAR* Operation, FUERLBridgeRequest& Request);
	bool ValidateStateBatch(
		const FUERLBridgeRequest& Request,
		const FUERLWorkerProjection& Projection,
		FString& OutError) const;
	void FailWorker(
		const FString& Message,
		FUERLBridgeRequest* Request = nullptr,
		int32 ErrorCode = UERLBridgeError::WorkerFatal);
	void ClearPreparedState();
	void CloseFrameGate();
	void DestroyTrainingResources();
	void NotifySessionEnded(EUERLSessionEndReason Reason);

	FUERLWorkerLaunchConfig LaunchConfig;
	FUERLWorkerProjection ActiveProjection;
	bool bActive = false;
	TAtomic<EUERLWorkerPhase> Phase{ EUERLWorkerPhase::Booting };
	TAtomic<bool> bBridgeDisconnected{ false };
	TAtomic<bool> bRequestTimedOut{ false };
	TAtomic<bool> bFatalResponsePending{ false };
	FCriticalSection SessionEndMutex;
	FSessionEnded SessionEndedCallback;
	bool bSessionEndNotified = false;

	FUERLBridgeServer BridgeServer;
	TWeakObjectPtr<UUERLFrameGate> FrameGate;
	TWeakObjectPtr<UUERLStepPipeline> StepPipeline;
	TUniquePtr<FUERLEnvironmentPool> Pool;
	FUERLBatchBinding BatchBinding;
	FUERLSafetyMonitor Safety;
	TArray<EUERLSlotFaultCode> ProviderFaults;

	TSharedPtr<IUERLEnvironmentFactory> PreparedEnvironmentFactory;
	TSharedPtr<IUERLRobotFactory> PreparedRobotFactory;
	FUERLProviderConfig EffectiveEnvironmentConfig;
	FUERLProviderConfig EffectiveRobotConfig;
	TArray<FUERLFieldDescriptor> AvailableActionFields;
	TArray<FUERLFieldDescriptor> AvailableStateFields;

	int32 RemainingFrames = 0;
	int32 ActiveStepDecimation = 1;
	double ActivePhysicsFrameStartSeconds = 0.0;
	FUERLBridgeRequest ActiveInitializeRequest;
	FUERLBridgeRequest ActiveStepRequest;

	FCriticalSection RequestMutex;
	FUERLBridgeRequest PendingRequest;
	TArray<float> StagedActions;
	TArray<float> StagedStates;
	TArray<uint8> StagedFaults;
	TAtomic<bool> bRequestPending{ false };
	FEvent* RequestEvent = nullptr;
	FEvent* DoneEvent = nullptr;
};
