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

/** Declarative specification for one external command input channel in ``control_interface.channels``. */
struct UERLPOLICY_API FUERLControlChannelSpec
{
	FName Name;
	int32 Width = 0;
	TArray<float> DefaultValues;
	TArray<float> RecommendedMin;
	TArray<float> RecommendedMax;
	TArray<FName> Units;
};

/** Index mapping from a planar locomotion control channel to forward/lateral/yaw axes. */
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

/** Game-facing control interface contract carried in the artifact ``control_interface`` segment. */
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

/** Actuator drive parameters carried in the artifact ``robot_runtime`` segment. */
struct UERLPOLICY_API FUERLPolicyRobotRuntimeActuator
{
	FName JointName;
	double Stiffness = 0.0;
	double Damping = 0.0;
	double EffortLimit = 0.0;
	double DefaultPosition = 0.0;
};

/** Deployment robot-runtime segment: actuator parameters only (no topology map). */
struct UERLPOLICY_API FUERLPolicyRobotRuntime
{
	TArray<FUERLPolicyRobotRuntimeActuator> Actuators;

	void Reset() { Actuators.Reset(); }
};

/** Physics timing contract carried in the artifact ``timing`` segment. */
struct UERLPOLICY_API FUERLPolicyArtifactTiming
{
	double PhysicsDt = 0.0;
	int32 DecimationMin = 0;
	int32 DecimationMax = 0;

	double DtMin() const { return PhysicsDt * static_cast<double>(DecimationMin); }
	double DtMax() const { return PhysicsDt * static_cast<double>(DecimationMax); }
};

/**
 * Load a .uerlpol policy artifact: our observation/action plans plus raw ONNX bytes.
 *
 * This type only splits the container. It does not parse the ONNX graph — that
 * is NNE's job (ticket 14).
 */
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
	uint32 FormatVersion() const { return Version; }
	bool IsLoaded() const { return bLoaded; }

	void Reset();

private:
	bool bLoaded = false;
	uint32 Version = 0;
	FName Task;
	FName Robot;
	FUERLObservationPlan Observation;
	FUERLActionPlan Action;
	FUERLPolicyRobotRuntime Runtime;
	FUERLControlInterface Control;
	FUERLPolicyArtifactTiming ArtifactTiming;
	TArray<uint8> Onnx;
	TArray<FUERLResolvedInput> Inputs;
};
