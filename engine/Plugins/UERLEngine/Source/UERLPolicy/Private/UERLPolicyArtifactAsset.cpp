#include "UERLPolicyArtifactAsset.h"

#include "Engine/SkeletalMesh.h"
#include "Misc/DataValidation.h"
#include "UERLTopologyReflector.h"

void FUERLPolicyArtifactSummary::Reset()
{
	TaskId = NAME_None;
	RobotId = NAME_None;
	PhysicsDt = 0.0;
	DecimationMin = 0;
	DecimationMax = 0;
	CommandChannels.Reset();
	CommandWidths.Reset();
	OnnxBytes = 0;
}

void FUERLPolicyArtifactSummary::ReadFrom(const FUERLPolicyArtifact& Artifact)
{
	TaskId = Artifact.TaskId();
	RobotId = Artifact.RobotId();
	PhysicsDt = Artifact.Timing().PhysicsDt;
	DecimationMin = Artifact.Timing().DecimationMin;
	DecimationMax = Artifact.Timing().DecimationMax;
	OnnxBytes = Artifact.OnnxBytes().Num();
	CommandChannels.Reset();
	CommandWidths.Reset();
	for (const FUERLPlanOp& Op : Artifact.ObservationPlan().Ops)
	{
		if (Op.Op != FName(TEXT("command")))
		{
			continue;
		}
		const FString* Channel = Op.Params.Strings.Find(TEXT("channel"));
		if (!Channel || Channel->IsEmpty())
		{
			continue;
		}
		const FName ChannelName(*Channel);
		const int32 Existing = CommandChannels.IndexOfByKey(ChannelName);
		if (Existing == INDEX_NONE)
		{
			CommandChannels.Add(ChannelName);
			CommandWidths.Add(Op.Width);
		}
	}
}

bool UUERLPolicyArtifactAsset::LoadArtifact(FUERLPolicyArtifact& OutArtifact, FString& OutError) const
{
	if (ArtifactBytes.IsEmpty())
	{
		OutError = TEXT("policy asset has no ArtifactBytes");
		return false;
	}
	return OutArtifact.LoadFromBytes(ArtifactBytes, OutError);
}

bool UUERLPolicyArtifactAsset::SetImportedBytes(TConstArrayView<uint8> Bytes, FString& OutError)
{
	FUERLPolicyArtifact Parsed;
	if (!Parsed.LoadFromBytes(Bytes, OutError))
	{
		return false;
	}
	ArtifactBytes.Reset(Bytes.Num());
	ArtifactBytes.Append(Bytes.GetData(), Bytes.Num());
	Summary.ReadFrom(Parsed);
	OutError.Reset();
	return true;
}

bool UUERLPolicyArtifactAsset::ValidateCandidateMesh(
	const FUERLPolicyArtifact& ParsedArtifact,
	USkeletalMesh* CandidateMesh,
	FString& OutError)
{
	OutError.Reset();
	if (!CandidateMesh)
	{
		OutError = TEXT("policy asset requires a RobotMesh reference");
		return false;
	}
	if (!CandidateMesh->GetPhysicsAsset())
	{
		OutError = FString::Printf(TEXT("RobotMesh '%s' has no PhysicsAsset"), *CandidateMesh->GetPathName());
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
				TEXT("RobotMesh '%s' is missing required 1-DOF actuator joint '%s'"),
				*CandidateMesh->GetPathName(),
				*Actuator.JointName.ToString());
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
					TEXT("RobotMesh '%s' is missing declared input attachment body '%s'"),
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
					TEXT("RobotMesh '%s' is missing required observation joint '%s'"),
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
					TEXT("RobotMesh '%s' is missing required observation body '%s'"),
					*CandidateMesh->GetPathName(),
					*Parts[2]);
				return false;
			}
		}
	}
	return true;
}

bool UUERLPolicyArtifactAsset::ValidateRobotMesh(FString& OutError) const
{
	OutError.Reset();
	if (!RobotMesh)
	{
		OutError = TEXT("policy asset requires a RobotMesh reference");
		return false;
	}
	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!ArtifactBytes.IsEmpty() && LoadArtifact(Parsed, ParseError))
	{
		return ValidateCandidateMesh(Parsed, RobotMesh, OutError);
	}
	return ValidateCandidateMesh(Parsed, RobotMesh, OutError);
}

bool UUERLPolicyArtifactAsset::ValidateForDeployment(FString& OutError) const
{
	FUERLPolicyArtifact Parsed;
	if (!LoadArtifact(Parsed, OutError))
	{
		OutError += TEXT("; reimport the .uerlpol source to repair the asset");
		return false;
	}
	if (!RobotMesh)
	{
		OutError = FString::Printf(
			TEXT("policy asset '%s' has no resolvable RobotMesh; assign the deployment SkeletalMesh in the asset editor, or migrate the mesh assets to the path the artifact references"),
			*GetPathName());
		return false;
	}
	if (!ValidateRobotMesh(OutError))
	{
		return false;
	}
	OutError.Reset();
	return true;
}

#if WITH_EDITOR
EDataValidationResult UUERLPolicyArtifactAsset::IsDataValid(FDataValidationContext& Context) const
{
	FString Error;
	if (!ValidateForDeployment(Error))
	{
		Context.AddError(FText::FromString(Error));
		return EDataValidationResult::Invalid;
	}
	return EDataValidationResult::Valid;
}
#endif
