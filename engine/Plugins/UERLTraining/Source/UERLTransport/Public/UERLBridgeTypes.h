#pragma once

#include "UERLBatchStaging.h"
#include "UERLInterfaceTypes.h"
#include "UERLInputContract.h"
#include "UERLProtocolGenerated.h"

struct FUERLFaultBatchView
{
	uint8* Data = nullptr;
	int32 NumRows = 0;

	bool IsValid() const { return Data && NumRows > 0; }
	uint8& At(int32 Row) const { return Data[Row]; }
};

struct FUERLWorkerProjection
{
	int32 NumSlots = 0;
	int32 ActionWidth = 0;
	int32 StateWidth = 0;
	int32 CommandWidth = 0;
	uint64 RunSeed = 0;
	FString WorldMap;
	double PhysicsDt = 1.0 / 60.0;
	int32 DecimationMin = 1;
	int32 DecimationMax = 1;
	FName EnvironmentId;
	FName RobotId;
	FUERLProviderConfig EnvironmentConfig;
	FUERLProviderConfig RobotConfig;
	FUERLTerrainConfig TerrainConfig;
	TArray<FUERLResolvedInput> Inputs;

	bool IsValid() const
	{
		return IsWorkerConfigValid() && ActionWidth > 0 && StateWidth > 0 && CommandWidth >= 0;
	}

	bool IsWorkerConfigValid() const
	{
		return NumSlots > 0 && FMath::IsFinite(PhysicsDt) && PhysicsDt > 0.0
			&& DecimationMin > 0 && DecimationMax >= DecimationMin
			&& FMath::IsFinite(PhysicsDt * static_cast<double>(DecimationMax))
			&& !WorldMap.IsEmpty()
			&& !EnvironmentId.IsNone() && !RobotId.IsNone()
			&& (TerrainConfig.NumLevels == 0 || TerrainConfig.IsValid());
	}
};

enum class EUERLBridgeRequestType : uint8
{
	PrepareInitialize,
	CommitInitialize,
	AbortInitialize,
	Ready,
	Step,
	Reset,
	Event,
	Shutdown,
};

struct FUERLStepTiming
{
	double SubmittedAtSeconds = 0.0;
	double ActionDecodeSeconds = 0.0;
	double QueueWaitSeconds = 0.0;
	double ActionApplySeconds = 0.0;
	int32 ActionApplyCount = 0;
	double PhysicsFrameSeconds = 0.0;
	double ContactSampleSeconds = 0.0;
	double StateCollectSeconds = 0.0;
};

struct FUERLResetTiming
{
	double SubmittedAtSeconds = 0.0;
	double RequestDecodeSeconds = 0.0;
	double QueueWaitSeconds = 0.0;
	double ResetSlotsSeconds = 0.0;
	double StateCollectSeconds = 0.0;
	double ValidateSlotsSeconds = 0.0;
	double SafetySeconds = 0.0;
	double EpisodeCopySeconds = 0.0;
};

struct FUERLBridgeRequest
{
	EUERLBridgeRequestType Type = EUERLBridgeRequestType::PrepareInitialize;
	uint64 Sequence = 0;
	uint32 TimeoutMs = 30000;
	FUERLWorkerProjection Projection;
	FUERLBatchSchema SelectedSchema;
	FUERLConstBatchView Actions;
	int32 StepDecimation = 0;
	FUERLMutableBatchView States;
	FUERLFaultBatchView Faults;
	TArray<int32> ResetSlots;
	TArray<uint16> TerrainLevels;
	TArray<float> ResetValues;
	FUERLEventBatch Event;
	TArray<uint64> EpisodeIndices;
	TArray<float> AtlasPlacements;
	FString ManifestHash;
	FUERLStepTiming StepTiming;
	FUERLResetTiming ResetTiming;

	TArray<FUERLFieldDescriptor> AvailableActionFields;
	TArray<FUERLFieldDescriptor> AvailableStateFields;
	FUERLRobotTopology AvailableTopology;

	bool bOk = false;
	int32 ErrorCode = UERLBridgeError::WorkerFatal;
	FString ErrorMessage;

	void Succeed()
	{
		bOk = true;
		ErrorCode = UERLBridgeError::Ok;
		ErrorMessage.Reset();
	}

	void Fail(int32 Code, const FString& Message)
	{
		bOk = false;
		ErrorCode = Code;
		ErrorMessage = Message;
	}
};

class UERLTRANSPORT_API IBridgeRequestHandler
{
public:
	virtual ~IBridgeRequestHandler() = default;
	virtual void SubmitAndWait(FUERLBridgeRequest& InOutRequest) = 0;
	virtual void NotifyBridgeDisconnected() = 0;
	virtual void NotifyBridgeShutdownComplete() = 0;
};
