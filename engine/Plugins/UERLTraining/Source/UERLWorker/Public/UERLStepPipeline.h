#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineBaseTypes.h"
#include "Subsystems/WorldSubsystem.h"
#include "UERLViewportObserver.h"
#include "UERLStepPipeline.generated.h"

class UUERLStepPipeline;

struct FUERLPrePhysicsTickFunction final : public FTickFunction
{
	UUERLStepPipeline* Owner = nullptr;
	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread,
		const FGraphEventRef& MyCompletionGraphEvent) override;
	virtual FString DiagnosticMessage() override;
};

struct FUERLPostPhysicsTickFunction final : public FTickFunction
{
	UUERLStepPipeline* Owner = nullptr;
	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread,
		const FGraphEventRef& MyCompletionGraphEvent) override;
	virtual FString DiagnosticMessage() override;
};

/**
 * Own only physics Tick integration and fixed-step diagnostics for one World.
 *
 * The pipeline does not advance training time by itself; the Worker frame gate
 * and runtime request pump decide when an accepted Step may consume frames.
 */
UCLASS()
class UERLWORKER_API UUERLStepPipeline final : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	UUERLStepPipeline();
	~UUERLStepPipeline();

	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;

	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	bool ActivateForWorker();
	void DeactivateForWorker();

	void OnPrePhysics();
	void OnPostPhysics();
	bool IsReady() const { return bReady; }
	bool DidStartupGatePass() const { return bGatePassed; }
	const FString& GetGateFailure() const { return GateFailure; }
	UWorld* GetBoundWorld() const { return BoundWorld.Get(); }
	bool ValidateRequestedPhysics(double PhysicsDt, FString& OutError) const;
	bool CaptureSolverBaseline(FString& OutError);

private:
	void RunStartupGateChecks();
	void RegisterPhysicsTicks();
	void UnregisterPhysicsTicks();
	bool ReadSolverFrameTime(int32& OutFrame, double& OutTime) const;
	bool BeginStepMeasurement(FString& OutError);
	bool EndStepMeasurement(FString& OutError);
	bool CanRunSingleFrameSubsteps() const;

	UPROPERTY(Transient)
	TObjectPtr<UWorld> BoundWorld = nullptr;

	FUERLPrePhysicsTickFunction PrePhysicsTick;
	FUERLPostPhysicsTickFunction PostPhysicsTick;
	bool bReady = false;
	bool bGatePassed = false;
	bool bTicksRegistered = false;
	FString GateFailure;

	int64 PhysicsFrameCount = 0;
	int64 StepStartPhysicsFrame = 0;
	int32 StepStartSolverFrame = 0;
	double StepStartSolverTime = 0.0;
	int32 LastAckSolverFrame = 0;
	double LastAckSolverTime = 0.0;
	int64 CompletedSteps = 0;
	int32 PendingBatchFrames = 0;

	TUniquePtr<FUERLViewportObserver> ViewportObserver;
};
