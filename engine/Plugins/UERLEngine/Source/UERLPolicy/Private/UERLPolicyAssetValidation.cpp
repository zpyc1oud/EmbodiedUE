#include "UERLPolicyAssetValidation.h"

#include "Engine/SkeletalMesh.h"
#include "UERLPolicyArtifact.h"
#include "UERLTopologyReflector.h"

namespace UERLPolicyAssetValidation
{
	bool ValidateCandidateMeshTopology(
		const FUERLPolicyArtifact& ParsedArtifact,
		USkeletalMesh* CandidateMesh,
		const TCHAR* MeshPropertyLabel,
		FString& OutError)
	{
		OutError.Reset();
		if (!CandidateMesh)
		{
			OutError = FString::Printf(TEXT("policy asset requires a %s reference"), MeshPropertyLabel);
			return false;
		}
		if (!CandidateMesh->GetPhysicsAsset())
		{
			OutError = FString::Printf(
				TEXT("%s '%s' has no PhysicsAsset"),
				MeshPropertyLabel,
				*CandidateMesh->GetPathName());
			return false;
		}

		FUERLRobotTopology Topology;
		if (!FUERLTopologyReflector::ReflectSkeletalMesh(CandidateMesh, Topology, OutError))
		{
			return false;
		}
		if (!ParsedArtifact.IsLoaded())
		{
			return true;
		}

		const FUERLPolicyRobotRuntime& Runtime = ParsedArtifact.RobotRuntime();
		for (const FUERLPolicyRobotRuntimeActuator& Actuator : Runtime.Actuators)
		{
			const FUERLJointTopology* FoundJoint = Topology.Joints.FindByPredicate(
				[&Actuator](const FUERLJointTopology& Joint)
				{
					return Joint.Name == Actuator.JointName;
				});
			if (!FoundJoint || FoundJoint->DegreesOfFreedom != 1)
			{
				OutError = FString::Printf(
					TEXT("%s '%s' is missing required 1-DOF actuator joint '%s'"),
					MeshPropertyLabel,
					*CandidateMesh->GetPathName(),
					*Actuator.JointName.ToString());
				return false;
			}
			if (Actuator.Coordinate != UERLJointCoordinateName(FoundJoint->Coordinate))
			{
				OutError = FString::Printf(TEXT("robot_runtime joint %s.coordinate expected %s, got %s"),
					*Actuator.JointName.ToString(), UERLJointCoordinateName(FoundJoint->Coordinate), *Actuator.Coordinate);
				return false;
			}
		}

		const TArray<FUERLResolvedInput>& Inputs = ParsedArtifact.InputRequirements();
		TSet<FName> DeclaredInputFields;
		for (const FUERLResolvedInput& Input : Inputs)
		{
			if (!Input.Spec.Attachment.IsEmpty() && Input.Spec.Attachment != TEXT("root"))
			{
				const FName AttachBody(*Input.Spec.Attachment);
				if (!Topology.BodyNames.Contains(AttachBody))
				{
					OutError = FString::Printf(
						TEXT("%s '%s' is missing declared input attachment body '%s'"),
						MeshPropertyLabel,
						*CandidateMesh->GetPathName(),
						*Input.Spec.Attachment);
					return false;
				}
			}
			for (const FUERLFieldDescriptor& Field : Input.Fields)
			{
				DeclaredInputFields.Add(Field.Name);
			}
		}

		for (const FName FieldName : ParsedArtifact.ObservationPlan().StateRequirements)
		{
			if (DeclaredInputFields.Contains(FieldName))
			{
				continue;
			}
			TArray<FString> Parts;
			FieldName.ToString().ParseIntoArray(Parts, TEXT("."), true);
			if (Parts.Num() != 4 || Parts[0] != TEXT("robot"))
			{
				continue;
			}
			const FName PartName(*Parts[2]);
			if (Parts[1] == TEXT("joint"))
			{
				const FUERLJointTopology* FoundJoint = Topology.Joints.FindByPredicate(
					[PartName](const FUERLJointTopology& Joint)
					{
						return Joint.Name == PartName;
					});
				if (!FoundJoint || FoundJoint->DegreesOfFreedom != 1)
				{
					OutError = FString::Printf(
						TEXT("%s '%s' is missing required observation joint '%s'"),
						MeshPropertyLabel,
						*CandidateMesh->GetPathName(),
						*Parts[2]);
					return false;
				}
			}
			else if (Parts[1] == TEXT("body"))
			{
				if (!Topology.BodyNames.Contains(PartName))
				{
					OutError = FString::Printf(
						TEXT("%s '%s' is missing required observation body '%s'"),
						MeshPropertyLabel,
						*CandidateMesh->GetPathName(),
						*Parts[2]);
					return false;
				}
			}
		}
		return true;
	}
}
