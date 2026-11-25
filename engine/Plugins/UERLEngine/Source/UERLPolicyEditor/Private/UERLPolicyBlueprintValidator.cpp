#include "UERLPolicyBlueprintValidator.h"

#include "Components/SkeletalMeshComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SimpleConstructionScript.h"
#include "K2Node_CallFunction.h"
#include "K2Node_MakeArray.h"
#include "Kismet2/CompilerResultsLog.h"
#include "KismetCompiler.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyComponent.h"

namespace
{
	int32 ResolveExpectedSetterWidth(const UK2Node_CallFunction& CallNode, FName FunctionName)
	{
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandScalar))
		{
			return 1;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandVector2D))
		{
			return 2;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandVector)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetPlanarVelocityCommand))
		{
			return 3;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommand))
		{
			if (const UEdGraphPin* ValuesPin = CallNode.FindPin(TEXT("Values"), EGPD_Input))
			{
				if (ValuesPin->LinkedTo.Num() == 1 && ValuesPin->LinkedTo[0])
				{
					if (const UK2Node_MakeArray* MakeArrayNode =
						Cast<UK2Node_MakeArray>(ValuesPin->LinkedTo[0]->GetOwningNode()))
					{
						int32 ElementCount = 0;
						for (const UEdGraphPin* ArrayPin : MakeArrayNode->Pins)
						{
							if (ArrayPin && ArrayPin->Direction == EGPD_Input)
							{
								++ElementCount;
							}
						}
						return ElementCount;
					}
				}
			}
		}
		return INDEX_NONE;
	}

	bool IsPolicyCommandSetter(FName FunctionName)
	{
		return FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommand)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandScalar)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandVector2D)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetCommandVector)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, SetPlanarVelocityCommand);
	}
}

void FUERLPolicyBlueprintValidator::Startup()
{
	if (!PreCompileHandle.IsValid())
	{
		PreCompileHandle = FKismetCompilerContext::OnPreCompileBlueprint.AddStatic(
			&FUERLPolicyBlueprintValidator::HandlePreCompileBlueprint);
	}
}

void FUERLPolicyBlueprintValidator::Shutdown()
{
	if (PreCompileHandle.IsValid())
	{
		FKismetCompilerContext::OnPreCompileBlueprint.Remove(PreCompileHandle);
		PreCompileHandle.Reset();
	}
}

void FUERLPolicyBlueprintValidator::HandlePreCompileBlueprint(UBlueprint* Blueprint)
{
	if (!Blueprint || Blueprint->bIsRegeneratingOnLoad || !Blueprint->CurrentMessageLog)
	{
		return;
	}
	ValidateBlueprint(Blueprint, *Blueprint->CurrentMessageLog);
}

void FUERLPolicyBlueprintValidator::ValidateBlueprint(UBlueprint* Blueprint, FCompilerResultsLog& MessageLog)
{
	if (!Blueprint)
	{
		return;
	}

	TArray<const UUERLPolicyComponent*> PolicyTemplates;
	TArray<const USkeletalMeshComponent*> MeshTemplates;

	if (Blueprint->GeneratedClass && Blueprint->GeneratedClass->IsChildOf(UUERLPolicyComponent::StaticClass()))
	{
		if (const UUERLPolicyComponent* Cdo = Cast<UUERLPolicyComponent>(Blueprint->GeneratedClass->GetDefaultObject(false)))
		{
			PolicyTemplates.Add(Cdo);
		}
	}

	if (const USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript)
	{
		for (const USCS_Node* Node : SCS->GetAllNodes())
		{
			if (!Node || !Node->ComponentTemplate)
			{
				continue;
			}
			if (const UUERLPolicyComponent* PolicyComp = Cast<UUERLPolicyComponent>(Node->ComponentTemplate))
			{
				PolicyTemplates.Add(PolicyComp);
			}
			else if (const USkeletalMeshComponent* MeshComp = Cast<USkeletalMeshComponent>(Node->ComponentTemplate))
			{
				MeshTemplates.Add(MeshComp);
			}
		}
	}

	if (PolicyTemplates.IsEmpty())
	{
		return;
	}

	TArray<const UUERLPolicyArtifactAsset*> ValidArtifacts;
	for (const UUERLPolicyComponent* PolicyComp : PolicyTemplates)
	{
		if (!PolicyComp->Artifact)
		{
			MessageLog.Warning(
				TEXT("UERLPolicyComponent '@@' has no Policy Artifact assigned."),
				PolicyComp);
			continue;
		}
		FString DeployError;
		if (!PolicyComp->Artifact->ValidateForDeployment(DeployError))
		{
			MessageLog.Error(
				*FString::Printf(
					TEXT("UERLPolicyComponent '@@' references invalid Artifact '%s': %s"),
					*PolicyComp->Artifact->GetPathName(),
					*DeployError),
				PolicyComp);
			continue;
		}
		ValidArtifacts.Add(PolicyComp->Artifact);

		if (PolicyComp->bClaimOwnerMesh && PolicyComp->Artifact->RobotMesh)
		{
			if (PolicyComp->OwnerMesh)
			{
				if (PolicyComp->OwnerMesh->GetSkeletalMeshAsset() != PolicyComp->Artifact->RobotMesh)
				{
					MessageLog.Error(
						*FString::Printf(
							TEXT("UERLPolicyComponent '@@' OwnerMesh does not match Artifact RobotMesh '%s'."),
							*PolicyComp->Artifact->RobotMesh->GetPathName()),
						PolicyComp);
				}
			}
			else if (!MeshTemplates.IsEmpty())
			{
				int32 MatchCount = 0;
				for (const USkeletalMeshComponent* MeshComp : MeshTemplates)
				{
					if (MeshComp && MeshComp->GetSkeletalMeshAsset() == PolicyComp->Artifact->RobotMesh)
					{
						++MatchCount;
					}
				}
				if (MatchCount > 1)
				{
					MessageLog.Error(
						TEXT("UERLPolicyComponent '@@' has multiple matching SkeletalMeshComponents; assign OwnerMesh explicitly."),
						PolicyComp);
				}
			}
		}
	}

	// Only statically validate command channels when the Blueprint binds a single unambiguous valid Artifact.
	if (ValidArtifacts.Num() != 1)
	{
		return;
	}
	const FUERLPolicyArtifactSummary& Summary = ValidArtifacts[0]->Summary;

	TArray<UEdGraph*> Graphs;
	Graphs.Append(Blueprint->UbergraphPages);
	Graphs.Append(Blueprint->FunctionGraphs);

	bool bSawAnyCommandSetter = false;
	for (UEdGraph* Graph : Graphs)
	{
		if (!Graph)
		{
			continue;
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			const UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node);
			if (!CallNode)
			{
				continue;
			}
			const UFunction* TargetFn = CallNode->GetTargetFunction();
			if (!TargetFn)
			{
				continue;
			}
			const UClass* OwnerClass = TargetFn->GetOwnerClass();
			if (!OwnerClass || !OwnerClass->IsChildOf(UUERLPolicyComponent::StaticClass()))
			{
				continue;
			}
			const FName FnName = TargetFn->GetFName();
			if (!IsPolicyCommandSetter(FnName))
			{
				continue;
			}
			bSawAnyCommandSetter = true;

			const UEdGraphPin* ChannelPin = CallNode->FindPin(TEXT("Channel"), EGPD_Input);
			if (!ChannelPin || !ChannelPin->LinkedTo.IsEmpty())
			{
				continue; // Dynamic channel name; validated at runtime.
			}
			const FString LiteralChannel = ChannelPin->GetDefaultAsString();
			if (LiteralChannel.IsEmpty() || LiteralChannel == TEXT("None"))
			{
				continue;
			}
			const FName ChannelName(*LiteralChannel);
			const int32 ChannelIndex = Summary.CommandChannels.IndexOfByKey(ChannelName);
			if (ChannelIndex == INDEX_NONE)
			{
				MessageLog.Error(
					*FString::Printf(
						TEXT("Node @@ calls %s with unknown command channel '%s' (not declared in policy '%s')."),
						*FnName.ToString(),
						*LiteralChannel,
						*ValidArtifacts[0]->GetName()),
					CallNode);
				continue;
			}
			const int32 ExpectedWidth = ResolveExpectedSetterWidth(*CallNode, FnName);
			const int32 RequiredWidth = Summary.CommandWidths.IsValidIndex(ChannelIndex)
				? Summary.CommandWidths[ChannelIndex]
				: INDEX_NONE;
			if (ExpectedWidth != INDEX_NONE && RequiredWidth != INDEX_NONE && ExpectedWidth != RequiredWidth)
			{
				MessageLog.Error(
					*FString::Printf(
						TEXT("Node @@ calls %s for channel '%s' with width %d, but policy '%s' requires width %d."),
						*FnName.ToString(),
						*LiteralChannel,
						ExpectedWidth,
						*ValidArtifacts[0]->GetName(),
						RequiredWidth),
					CallNode);
			}
		}
	}

	if (!Summary.CommandChannels.IsEmpty() && !bSawAnyCommandSetter)
	{
		MessageLog.Warning(
			*FString::Printf(
				TEXT("Blueprint binds policy '%s' requiring %d command channel(s), but no SetCommand* call was found in its graphs."),
				*ValidArtifacts[0]->GetName(),
				Summary.CommandChannels.Num()));
	}
}
