#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineCustomTimeStep.h"
#include "Templates/Atomic.h"
#include "UERLFrameGate.generated.h"

class FUERLWorkerRuntime;

/** Request-driven CustomTimeStep that keeps training time closed between Steps. */
UCLASS()
class UERLWORKER_API UUERLFrameGate final : public UEngineCustomTimeStep
{
	GENERATED_BODY()

public:
	virtual bool Initialize(UEngine* InEngine) override;
	virtual void Shutdown(UEngine* InEngine) override;
	virtual void BeginDestroy() override;
	virtual bool UpdateTimeStep(UEngine* InEngine) override;
	virtual ECustomTimeStepSynchronizationState GetSynchronizationState() const override;
	virtual FString GetDisplayName() const override;
	void Close();
	void NotifyEngineExit();
	bool IsClosed() const { return bClosed; }

private:
	void AdvanceAppTimeFixed(double PhysicsDt);
	bool ShouldExitImmediately() const;
	bool WaitForNextFrame(FUERLWorkerRuntime& Runtime);
	void UnregisterExitHook();

	ECustomTimeStepSynchronizationState SyncState = ECustomTimeStepSynchronizationState::Closed;
	bool bClosed = true;
	TAtomic<bool> bExitRequested{ false };
	FDelegateHandle PreExitHandle;
};
