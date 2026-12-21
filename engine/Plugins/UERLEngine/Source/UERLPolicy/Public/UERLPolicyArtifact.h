#pragma once

#include "CoreMinimal.h"
#include "UERLPlan.h"
#include "UERLSkeletalMeshRobotRuntime.h"
#include "UERLPolicyArtifact.generated.h"

/** Game-facing control interface classification carried in the artifact ``control_interface`` segment. */
UENUM(BlueprintType)
enum class EUERLControlInterfaceKind : uint8
{
	Custom,
	PlanarLocomotion,
};

struct UERLPOLICY_API FUERLControlChannelSpec
{
	FName Name;
	int32 Width = 0;
	TArray<float> DefaultValues;
	TArray<float> RecommendedMin;
	TArray<float> RecommendedMax;
	TArray<FName> Units;
};

struct UERLPOLICY_API FUERLLocomotionMapping
{
	FName Channel;
	int32 ForwardIndex = INDEX_NONE;
	int32 LateralIndex = INDEX_NONE;
	int32 YawRateIndex = INDEX_NONE;
	bool bHasLateral = false;

	void Reset()
	{
		Channel = NAME_None;
		ForwardIndex = INDEX_NONE;
		LateralIndex = INDEX_NONE;
		YawRateIndex = INDEX_NONE;
		bHasLateral = false;
	}
};

struct UERLPOLICY_API FUERLControlInterface
{
	EUERLControlInterfaceKind Kind = EUERLControlInterfaceKind::Custom;
	FName CoordinateFrame;
	TArray<FUERLControlChannelSpec> Channels;
	FUERLLocomotionMapping Locomotion;

	bool IsPlanarLocomotion() const { return Kind == EUERLControlInterfaceKind::PlanarLocomotion; }
	const FUERLControlChannelSpec* FindChannel(FName Name) const;
	void Reset();
};

using FUERLPolicyRobotRuntimeActuator = FUERLSkeletalMeshRuntimeActuator;

struct UERLPOLICY_API FUERLPolicyRobotRuntime
{
	TArray<FUERLPolicyRobotRuntimeActuator> Actuators;

	void Reset() { Actuators.Reset(); }
};

struct UERLPOLICY_API FUERLPolicyArtifactTiming
{
	double PhysicsDt = 0.0;
	int32 DecimationMin = 0;
	int32 DecimationMax = 0;

	double DtMin() const { return PhysicsDt * static_cast<double>(DecimationMin); }
	double DtMax() const { return PhysicsDt * static_cast<double>(DecimationMax); }
};

enum class EUERLFrameSlotKind : uint8
{
	State,
	Command,
	PreviousAction,
	ControlFrameDt,
	PhaseClock,
};

struct UERLPOLICY_API FUERLFrameSlot
{
	FName Name;
	EUERLFrameSlotKind Kind = EUERLFrameSlotKind::State;
	int32 Offset = 0;
	int32 Width = 0;
	FName Source;
	FName Unit;
	double FrequencyHz = 0.0;
};

struct UERLPOLICY_API FUERLOutputColumn
{
	int32 Index = 0;
	FName Joint;
	FName Field;
	FName TargetMode;
	FName Unit;
	int32 Source = 0;
};

class UERLPOLICY_API FUERLPolicyArtifact
{
public:
	bool Load(const FString& Path, FString& OutError);
	bool LoadFromBytes(TConstArrayView<uint8> Bytes, FString& OutError);

	const FUERLObservationPlan& ObservationPlan() const { return Observation; }
	const FUERLActionPlan& ActionPlan() const { return Action; }
	const FUERLPolicyRobotRuntime& RobotRuntime() const { return Runtime; }
	const FUERLControlInterface& ControlInterface() const { return Control; }
	const FUERLPolicyArtifactTiming& Timing() const { return ArtifactTiming; }
	const TArray<FUERLResolvedInput>& InputRequirements() const { return Inputs; }
	TConstArrayView<uint8> OnnxBytes() const { return Onnx; }
	FName TaskId() const { return Task; }
	FName RobotId() const { return Robot; }
	const TArray<FUERLFrameSlot>& FrameLayout() const { return FrameSlots; }
	const TArray<FUERLOutputColumn>& OutputLayout() const { return OutputColumns; }
	int32 FrameWidth() const { return CachedFrameWidth; }
	bool IsLoaded() const { return bLoaded; }

	void Reset();

private:
	bool bLoaded = false;
	FName Task;
	FName Robot;
	FUERLObservationPlan Observation;
	FUERLActionPlan Action;
	FUERLPolicyRobotRuntime Runtime;
	FUERLControlInterface Control;
	FUERLPolicyArtifactTiming ArtifactTiming;
	TArray<uint8> Onnx;
	TArray<FUERLResolvedInput> Inputs;
	TArray<FUERLFrameSlot> FrameSlots;
	TArray<FUERLOutputColumn> OutputColumns;
	int32 CachedFrameWidth = 0;
};
