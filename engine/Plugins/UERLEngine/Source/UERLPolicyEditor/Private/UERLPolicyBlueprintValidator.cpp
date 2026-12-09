#include "UERLPolicyBlueprintValidator.h"

#include "Components/SkeletalMeshComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Actor.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "K2Node_CallFunction.h"
#include "K2Node_MakeArray.h"
#include "Kismet2/CompilerResultsLog.h"
#include "KismetCompiler.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLRobotMovementComponent.h"

namespace
{
	int32 ResolveExpectedSetterWidth(const UK2Node_CallFunction& CallNode, FName FunctionName)
	{
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelScalar)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelScalar))
		{
			return 1;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelVector2D))
		{
			return 2;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelVector))
		{
			return 3;
		}
		if (FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelValues)
			|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelValues))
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

	bool IsPolicyCommandSetter(const UClass* OwnerClass, FName FunctionName)
	{
		if (!OwnerClass)
		{
			return false;
		}
		if (OwnerClass->IsChildOf(UUERLPhysicalControlComponent::StaticClass()))
		{
			return FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelValues)
				|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelScalar)
				|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelVector2D)
				|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelVector);
		}
		if (OwnerClass->IsChildOf(UUERLRobotMovementComponent::StaticClass()))
		{
			return FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelValues)
				|| FunctionName == GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelScalar);
		}
		return false;
	}

	void EmitHostReport(
		FCompilerResultsLog& MessageLog,
		const UActorComponent* Component,
		const FUERLHostCompatibilityReport& HostReport)
	{
		if (HostReport.bCompatible)
		{
			return;
		}
		const FString FullMessage = HostReport.Guidance.IsEmpty()
			? HostReport.Summary
			: FString::Printf(TEXT("%s %s"), *HostReport.Summary, *HostReport.Guidance);
		if (HostReport.bIsError)
		{
			MessageLog.Error(*FString::Printf(TEXT("@@: %s"), *FullMessage), Component);
		}
		else
		{
			MessageLog.Warning(*FString::Printf(TEXT("@@: %s"), *FullMessage), Component);
		}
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

	TArray<const UUERLRobotMovementComponent*> MovementTemplates;
	TArray<const UUERLPhysicalControlComponent*> ControlTemplates;
	TArray<const UCharacterMovementComponent*> CharacterMovementTemplates;
	TArray<const USkeletalMeshComponent*> SkeletalMeshTemplates;

	if (const USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript)
	{
		for (const USCS_Node* Node : SCS->GetAllNodes())
		{
			if (!Node || !Node->ComponentTemplate)
			{
				continue;
			}
			if (const UUERLRobotMovementComponent* MoveComp = Cast<UUERLRobotMovementComponent>(Node->ComponentTemplate))
			{
				MovementTemplates.AddUnique(MoveComp);
			}
			else if (const UUERLPhysicalControlComponent* CtrlComp = Cast<UUERLPhysicalControlComponent>(Node->ComponentTemplate))
			{
				ControlTemplates.AddUnique(CtrlComp);
			}
			else if (const UCharacterMovementComponent* CharMove = Cast<UCharacterMovementComponent>(Node->ComponentTemplate))
			{
				CharacterMovementTemplates.AddUnique(CharMove);
			}
			else if (const USkeletalMeshComponent* SkelMesh = Cast<USkeletalMeshComponent>(Node->ComponentTemplate))
			{
				SkeletalMeshTemplates.AddUnique(SkelMesh);
			}
		}
	}
	if (Blueprint->GeneratedClass)
	{
		if (const AActor* CDO = Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject(false)))
		{
			TInlineComponentArray<UActorComponent*> NativeComponents(CDO);
			for (const UActorComponent* Comp : NativeComponents)
			{
				if (const UUERLRobotMovementComponent* MoveComp = Cast<UUERLRobotMovementComponent>(Comp))
				{
					MovementTemplates.AddUnique(MoveComp);
				}
				else if (const UUERLPhysicalControlComponent* CtrlComp = Cast<UUERLPhysicalControlComponent>(Comp))
				{
					ControlTemplates.AddUnique(CtrlComp);
				}
				else if (const UCharacterMovementComponent* CharMove = Cast<UCharacterMovementComponent>(Comp))
				{
					CharacterMovementTemplates.AddUnique(CharMove);
				}
				else if (const USkeletalMeshComponent* SkelMesh = Cast<USkeletalMeshComponent>(Comp))
				{
					SkeletalMeshTemplates.AddUnique(SkelMesh);
				}
			}
		}
	}

	if (MovementTemplates.IsEmpty() && ControlTemplates.IsEmpty())
	{
		return;
	}

	// Only UUERLRobotMovementComponent unconditionally conflicts with UCharacterMovementComponent.
	// UUERLPhysicalControlComponent is allowed on ACharacter when driving an independent child
	// mechanism and is checked with mesh-level precision by EvaluatePhysicalControlComponentHost.
	if (!MovementTemplates.IsEmpty())
	{
		for (const UCharacterMovementComponent* CharMove : CharacterMovementTemplates)
		{
			MessageLog.Warning(
				TEXT("CharacterMovementComponent '@@' conflicts with UERL Chaos locomotion. Use APawn / AUERLRobotPawn without CharacterMovementComponent."),
				CharMove);
		}
	}

	// Collect target SkeletalMesh assets referenced by assigned policies so decorative/non-actuated
	// SkeletalMeshComponents (e.g., capes, weapons, attachments) do not trigger collision warnings.
	TSet<const USkeletalMesh*> ControlledMeshAssets;
	for (const UUERLRobotMovementComponent* MoveComp : MovementTemplates)
	{
		if (MoveComp->DefaultBehavior && MoveComp->DefaultBehavior->TargetMesh)
		{
			ControlledMeshAssets.Add(MoveComp->DefaultBehavior->TargetMesh.Get());
		}
	}
	for (const UUERLPhysicalControlComponent* CtrlComp : ControlTemplates)
	{
		if (CtrlComp->PolicyAsset && CtrlComp->PolicyAsset->TargetMesh)
		{
			ControlledMeshAssets.Add(CtrlComp->PolicyAsset->TargetMesh.Get());
		}
	}

	for (const USkeletalMeshComponent* SkelMesh : SkeletalMeshTemplates)
	{
		const USkeletalMesh* MeshAsset = SkelMesh->GetSkeletalMeshAsset();
		const bool bIsControlledMesh = !ControlledMeshAssets.IsEmpty()
			? (MeshAsset != nullptr && ControlledMeshAssets.Contains(MeshAsset))
			: (SkeletalMeshTemplates.Num() == 1);
		if (!bIsControlledMesh)
		{
			continue;
		}
		const ECollisionEnabled::Type CollisionMode = SkelMesh->GetCollisionEnabled();
		if (CollisionMode == ECollisionEnabled::NoCollision || CollisionMode == ECollisionEnabled::QueryOnly)
		{
			MessageLog.Warning(
				TEXT("SkeletalMeshComponent '@@' has physics collision disabled (NoCollision/QueryOnly); Chaos actuation requires PhysicsOnly or QueryAndPhysics."),
				SkelMesh);
		}
	}

	TArray<const UUERLPolicyAsset*> ValidPolicies;
	for (const UUERLRobotMovementComponent* MoveComp : MovementTemplates)
	{
		FUERLHostCompatibilityReport HostReport;
		if (!UERLPolicyEditorChecks::EvaluateMovementComponentHost(*MoveComp, HostReport))
		{
			EmitHostReport(MessageLog, MoveComp, HostReport);
		}

		if (!MoveComp->DefaultBehavior)
		{
			MessageLog.Warning(
				TEXT("UERLRobotMovementComponent '@@' has no DefaultBehavior assigned."),
				MoveComp);
			continue;
		}
		FString DeployError;
		if (!MoveComp->DefaultBehavior->ValidateForDeployment(DeployError))
		{
			MessageLog.Error(
				*FString::Printf(
					TEXT("UERLRobotMovementComponent '@@' references invalid policy '%s': %s"),
					*MoveComp->DefaultBehavior->GetPathName(),
					*DeployError),
				MoveComp);
			continue;
		}
		ValidPolicies.Add(MoveComp->DefaultBehavior);
	}

	for (const UUERLPhysicalControlComponent* CtrlComp : ControlTemplates)
	{
		FUERLHostCompatibilityReport HostReport;
		if (!UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(*CtrlComp, HostReport))
		{
			EmitHostReport(MessageLog, CtrlComp, HostReport);
		}

		if (!CtrlComp->PolicyAsset)
		{
			MessageLog.Warning(
				TEXT("UERLPhysicalControlComponent '@@' has no PolicyAsset assigned."),
				CtrlComp);
			continue;
		}
		FString DeployError;
		if (!CtrlComp->PolicyAsset->ValidateForDeployment(DeployError))
		{
			MessageLog.Error(
				*FString::Printf(
					TEXT("UERLPhysicalControlComponent '@@' references invalid policy '%s': %s"),
					*CtrlComp->PolicyAsset->GetPathName(),
					*DeployError),
				CtrlComp);
			continue;
		}
		ValidPolicies.Add(CtrlComp->PolicyAsset);
	}

	if (ValidPolicies.Num() != 1)
	{
		return;
	}
	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!ValidPolicies[0]->LoadArtifact(Parsed, ParseError))
	{
		return;
	}
	const FUERLControlInterface& Control = Parsed.ControlInterface();

	TArray<UEdGraph*> Graphs;
	Graphs.Append(Blueprint->UbergraphPages);
	Graphs.Append(Blueprint->FunctionGraphs);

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
			if (!TargetFn || !IsPolicyCommandSetter(TargetFn->GetOwnerClass(), TargetFn->GetFName()))
			{
				continue;
			}
			const FName FnName = TargetFn->GetFName();
			const UEdGraphPin* ChannelPin = CallNode->FindPin(TEXT("ChannelName"), EGPD_Input);
			if (!ChannelPin || !ChannelPin->LinkedTo.IsEmpty())
			{
				continue;
			}
			const FString LiteralChannel = ChannelPin->GetDefaultAsString();
			if (LiteralChannel.IsEmpty() || LiteralChannel == TEXT("None"))
			{
				continue;
			}
			const FName ChannelName(*LiteralChannel);
			const FUERLControlChannelSpec* ChannelSpec = Control.FindChannel(ChannelName);
			if (!ChannelSpec)
			{
				MessageLog.Error(
					*FString::Printf(
						TEXT("Node @@ calls %s with unknown command channel '%s' (not declared in policy '%s')."),
						*FnName.ToString(),
						*LiteralChannel,
						*ValidPolicies[0]->GetName()),
					CallNode);
				continue;
			}
			const int32 ExpectedWidth = ResolveExpectedSetterWidth(*CallNode, FnName);
			if (ExpectedWidth != INDEX_NONE && ExpectedWidth != ChannelSpec->Width)
			{
				MessageLog.Error(
					*FString::Printf(
						TEXT("Node @@ calls %s (width %d) on channel '%s' which requires width %d in policy '%s'."),
						*FnName.ToString(),
						ExpectedWidth,
						*LiteralChannel,
						ChannelSpec->Width,
						*ValidPolicies[0]->GetName()),
					CallNode);
			}
		}
	}
}
