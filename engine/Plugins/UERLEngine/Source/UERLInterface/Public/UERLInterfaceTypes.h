#pragma once

#include "CoreMinimal.h"

class USkeletalMeshComponent;

class FJsonObject;

enum class EUERLDistributionType : uint8
{
	Constant,
	Uniform,
};

struct FUERLDistributionConfig
{
	EUERLDistributionType Type = EUERLDistributionType::Constant;
	double Lower = 0.0;
	double Upper = 0.0;
	FName StreamId;

	static FUERLDistributionConfig Constant(double Value, FName Stream = NAME_None)
	{
		FUERLDistributionConfig Result;
		Result.Lower = Value;
		Result.Upper = Value;
		Result.StreamId = Stream;
		return Result;
	}

	static FUERLDistributionConfig Uniform(double Min, double Max, FName Stream)
	{
		FUERLDistributionConfig Result;
		Result.Type = EUERLDistributionType::Uniform;
		Result.Lower = Min;
		Result.Upper = Max;
		Result.StreamId = Stream;
		return Result;
	}

	bool IsValid() const
	{
		return FMath::IsFinite(Lower) && FMath::IsFinite(Upper) && Lower <= Upper
			&& (Type == EUERLDistributionType::Constant || !StreamId.IsNone());
	}
};

struct FUERLActuatorConfig
{
	int32 Index = INDEX_NONE;
	int32 JointIndex = INDEX_NONE;
	FName JointName;
	FString CoordinateType;
	FString Coordinate;
	FString Unit;
	FString TargetMode;
	double Stiffness = 0.0;
	double Damping = 0.0;
	double EffortLimit = 0.0;
	double DefaultPosition = 0.0;

	bool IsValid() const
	{
		return Index >= 0 && JointIndex >= 0 && !JointName.IsNone()
			&& !CoordinateType.IsEmpty() && !Coordinate.IsEmpty() && !Unit.IsEmpty()
			&& (TargetMode == TEXT("position") || TargetMode == TEXT("effort"))
			&& FMath::IsFinite(Stiffness) && FMath::IsFinite(Damping)
			&& FMath::IsFinite(EffortLimit) && FMath::IsFinite(DefaultPosition)
			&& Stiffness >= 0.0 && Damping >= 0.0 && EffortLimit > 0.0;
	}
};

struct FUERLResetBinding
{
	int32 Index = INDEX_NONE;
	FName Name;
	FString TargetType;
	int32 JointIndex = INDEX_NONE;
	int32 BodyIndex = INDEX_NONE;
	int32 ComponentIndex = 0;
	FString Coordinate;
	FString Unit;

	bool IsValid() const
	{
		const bool bJoint = TargetType == TEXT("joint_position") || TargetType == TEXT("joint_velocity");
		const bool bRoot = TargetType == TEXT("root_pose") || TargetType == TEXT("root_velocity");
		const int32 ComponentCount = TargetType == TEXT("root_pose") ? 7 : 6;
		return Index >= 0 && !Name.IsNone() && (bJoint || bRoot)
			&& ((bJoint && JointIndex >= 0 && ComponentIndex == 0)
				|| (bRoot && BodyIndex >= 0 && ComponentIndex >= 0 && ComponentIndex < ComponentCount))
			&& !Unit.IsEmpty();
	}
};

struct FUERLActuatorColumnDescriptor
{
	int32 Index = INDEX_NONE;
	FName JointName;
	int32 JointIndex = INDEX_NONE;
	FString CoordinateType;
	FString Unit;
	FString TargetMode;

	bool IsValid() const
	{
		return Index >= 0 && !JointName.IsNone() && JointIndex >= 0
			&& !CoordinateType.IsEmpty() && !Unit.IsEmpty()
			&& (TargetMode == TEXT("position") || TargetMode == TEXT("effort"));
	}

	bool operator==(const FUERLActuatorColumnDescriptor& Other) const
	{
		return Index == Other.Index && JointName == Other.JointName && JointIndex == Other.JointIndex
			&& CoordinateType == Other.CoordinateType && Unit == Other.Unit && TargetMode == Other.TargetMode;
	}
};

struct FUERLProviderConfig
{
	TMap<FName, double> Scalars;
	TMap<FName, FUERLDistributionConfig> ResetDistributions;
	FString AssetPath;
	TArray<struct FUERLActuatorConfig> Actuators;
	TArray<struct FUERLResetBinding> ResetBindings;
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	FTransform PlacementTransform = FTransform::Identity;
	bool bHasPlacementTransform = false;

	static bool IsValidAssetPath(const FString& Path)
	{
		return Path.IsEmpty() || (Path.StartsWith(TEXT("/")) && !Path.Contains(TEXT("\\")));
	}
};

enum class EUERLEventKind : uint8
{
	GroundFriction,
	TerrainTierParams,
	RootPush,
};

inline const TCHAR* UERLEventKindName(EUERLEventKind Kind)
{
	switch (Kind)
	{
	case EUERLEventKind::GroundFriction: return TEXT("ground_friction");
	case EUERLEventKind::TerrainTierParams: return TEXT("terrain_tier_params");
	case EUERLEventKind::RootPush: return TEXT("root_push");
	default: return TEXT("unknown");
	}
}

struct FUERLEventBatch
{
	EUERLEventKind Kind = EUERLEventKind::GroundFriction;
	TArray<int32> SlotIds;
	TArray<FVector> Values;
	TArray<uint16> AppliedTerrainLevels;
};

enum class EUERLTerrainPrimitive : uint8
{
	Plane,
	Heightfield,
	Boxes,
};

struct FUERLTerrainTierConfig
{
	int32 Level = 0;
	EUERLTerrainPrimitive Primitive = EUERLTerrainPrimitive::Plane;
	uint64 Seed = 0;
	double PlatformWidth = 0.0;
	TSharedPtr<FJsonObject> Params;
};

struct FUERLTerrainConfig
{
	int32 NumLevels = 0;
	double CellSize[2] = { 0.0, 0.0 };
	double BorderWidth = 0.0;
	bool bPhysicsCollision = true;
	TArray<FUERLTerrainTierConfig> Tiers;

	bool IsValid() const
	{
		if (NumLevels < 1 || Tiers.Num() != NumLevels
			|| !FMath::IsFinite(CellSize[0]) || CellSize[0] <= 0.0
			|| !FMath::IsFinite(CellSize[1]) || CellSize[1] <= 0.0
			|| !FMath::IsFinite(BorderWidth) || BorderWidth < 0.0)
		{
			return false;
		}
		for (int32 Index = 0; Index < Tiers.Num(); ++Index)
		{
			const FUERLTerrainTierConfig& Tier = Tiers[Index];
			if (Tier.Level != Index || !FMath::IsFinite(Tier.PlatformWidth) || Tier.PlatformWidth < 0.0)
			{
				return false;
			}
		}
		return true;
	}
};

enum class EUERLObservationType : uint8
{
	None,
	JointPosition,
	JointVelocity,
	BodyPose,
	BodyLinearVelocity,
	BodyAngularVelocity,
	GroundClearance,
	Contact,
	ContactForce,
	TerrainHeight,
};

constexpr int32 UERLTerrainHeightScanForwardCount = 7;

constexpr int32 UERLTerrainHeightScanLateralCount = 5;

constexpr int32 UERLTerrainHeightScanWidth =
	UERLTerrainHeightScanForwardCount * UERLTerrainHeightScanLateralCount;

struct FUERLObservationBinding
{
	EUERLObservationType Type = EUERLObservationType::None;
	FName BodyName;
	int32 BodyIndex = INDEX_NONE;
	FName JointName;
	int32 JointIndex = INDEX_NONE;

	bool IsValid() const
	{
		if (BodyName.IsNone() || BodyIndex < 0)
		{
			return false;
		}
		const bool bJointObservation = Type == EUERLObservationType::JointPosition
			|| Type == EUERLObservationType::JointVelocity;
		if (!bJointObservation && Type != EUERLObservationType::BodyPose
			&& Type != EUERLObservationType::BodyLinearVelocity
			&& Type != EUERLObservationType::BodyAngularVelocity
			&& Type != EUERLObservationType::GroundClearance
			&& Type != EUERLObservationType::Contact
			&& Type != EUERLObservationType::ContactForce
			&& Type != EUERLObservationType::TerrainHeight)
		{
			return false;
		}
		return (bJointObservation && JointIndex >= 0 && !JointName.IsNone())
			|| (!bJointObservation && JointIndex == INDEX_NONE && JointName.IsNone());
	}

	bool operator==(const FUERLObservationBinding& Other) const
	{
		return Type == Other.Type && BodyName == Other.BodyName
			&& BodyIndex == Other.BodyIndex && JointName == Other.JointName
			&& JointIndex == Other.JointIndex;
	}
};

inline const TCHAR* UERLObservationTypeName(EUERLObservationType Type)
{
	switch (Type)
	{
	case EUERLObservationType::JointPosition: return TEXT("joint_position");
	case EUERLObservationType::JointVelocity: return TEXT("joint_velocity");
	case EUERLObservationType::BodyPose: return TEXT("body_pose");
	case EUERLObservationType::BodyLinearVelocity: return TEXT("body_linear_velocity");
	case EUERLObservationType::BodyAngularVelocity: return TEXT("body_angular_velocity");
	case EUERLObservationType::GroundClearance: return TEXT("ground_clearance");
	case EUERLObservationType::Contact: return TEXT("contact");
	case EUERLObservationType::ContactForce: return TEXT("contact_force");
	case EUERLObservationType::TerrainHeight: return TEXT("terrain_height");
	default: return TEXT("none");
	}
}

struct FUERLFieldDescriptor
{
	FName Name;
	FString DType = TEXT("float32");
	TArray<int32> Shape;
	FString Unit;
	FString CoordinateFrame;
	FString Semantic;
	FString Source;
	int32 Width = 1;
	FUERLObservationBinding Observation;
	TArray<FUERLActuatorColumnDescriptor> ActuatorColumns;

	bool IsValid() const
	{
		const bool bHasObservation = Observation.Type != EUERLObservationType::None
			|| !Observation.BodyName.IsNone() || Observation.BodyIndex != INDEX_NONE
			|| Observation.JointIndex != INDEX_NONE;
		if (Name.IsNone() || DType != TEXT("float32") || Width <= 0 || Unit.IsEmpty()
			|| CoordinateFrame.IsEmpty() || Semantic.IsEmpty() || Source.IsEmpty()
			|| (bHasObservation && !Observation.IsValid()))
		{
			return false;
		}
		if (!ActuatorColumns.IsEmpty())
		{
			if (ActuatorColumns.Num() != Width)
			{
				return false;
			}
			for (int32 Index = 0; Index < ActuatorColumns.Num(); ++Index)
			{
				if (!ActuatorColumns[Index].IsValid() || ActuatorColumns[Index].Index != Index)
				{
					return false;
				}
			}
		}
		int64 ShapeWidth = 1;
		for (int32 Dimension : Shape)
		{
			if (Dimension <= 0 || ShapeWidth > MAX_int32 / Dimension)
			{
				return false;
			}
			ShapeWidth *= Dimension;
		}
		return ShapeWidth == Width;
	}
};

enum class EUERLJointCoordinate : uint8
{
	None,
	LinearX,
	LinearY,
	LinearZ,
	Swing1,
	Swing2,
	Twist,
};

enum class EUERLJointCoordinateType : uint8
{
	None,
	Prismatic,
	Revolute,
};

enum class EUERLBodyMotionType : uint8
{
	Simulated,
	Kinematic,
};

inline const TCHAR* UERLJointCoordinateName(EUERLJointCoordinate Coordinate)
{
	switch (Coordinate)
	{
	case EUERLJointCoordinate::LinearX: return TEXT("linear_x");
	case EUERLJointCoordinate::LinearY: return TEXT("linear_y");
	case EUERLJointCoordinate::LinearZ: return TEXT("linear_z");
	case EUERLJointCoordinate::Swing1: return TEXT("swing1");
	case EUERLJointCoordinate::Swing2: return TEXT("swing2");
	case EUERLJointCoordinate::Twist: return TEXT("twist");
	default: return TEXT("none");
	}
}

inline FString UERLJointAxis(const FString& Coordinate)
{
	if (Coordinate == TEXT("linear_x") || Coordinate == TEXT("twist")) { return TEXT("x"); }
	if (Coordinate == TEXT("linear_y") || Coordinate == TEXT("swing2")) { return TEXT("y"); }
	if (Coordinate == TEXT("linear_z") || Coordinate == TEXT("swing1")) { return TEXT("z"); }
	return FString();
}

inline const TCHAR* UERLJointCoordinateTypeName(EUERLJointCoordinateType Type)
{
	switch (Type)
	{
	case EUERLJointCoordinateType::Prismatic: return TEXT("prismatic");
	case EUERLJointCoordinateType::Revolute: return TEXT("revolute");
	default: return TEXT("none");
	}
}

inline const TCHAR* UERLJointCoordinateUnit(EUERLJointCoordinateType Type)
{
	switch (Type)
	{
	case EUERLJointCoordinateType::Prismatic: return TEXT("m");
	case EUERLJointCoordinateType::Revolute: return TEXT("rad");
	default: return TEXT("native");
	}
}

struct FUERLConstraintFrame
{
	bool bValid = false;
	FVector PositionMetres = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
};

struct FUERLJointTopology
{
	FName Name;
	int32 ParentBodyIndex = INDEX_NONE;
	int32 ChildBodyIndex = INDEX_NONE;
	int32 DegreesOfFreedom = 0;
	EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
	bool bHasPositionLimit = false;
	double LowerLimit = 0.0;
	double UpperLimit = 0.0;
	double DefaultPosition = 0.0;
	EUERLJointCoordinateType CoordinateType = EUERLJointCoordinateType::None;
	FUERLConstraintFrame ChildFrame;
	FUERLConstraintFrame ParentFrame;
};

struct FUERLRobotTopology
{
	TArray<FName> BodyNames;
	TArray<EUERLBodyMotionType> BodyMotionTypes;
	int32 RootBodyIndex = INDEX_NONE;
	bool bFixedBase = false;
	TArray<FUERLJointTopology> Joints;
};
