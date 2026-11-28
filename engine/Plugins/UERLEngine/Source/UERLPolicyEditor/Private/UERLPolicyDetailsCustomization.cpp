#include "UERLPolicyDetailsCustomization.h"

#include "Components/SkeletalMeshComponent.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "EditorReimportHandler.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GameFramework/Actor.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLRobotMovementComponent.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	void NotifyDetailsAction(const FString& Message, SNotificationItem::ECompletionState State)
	{
		FNotificationInfo Info(FText::FromString(Message));
		Info.bFireAndForget = true;
		Info.ExpireDuration = 5.0f;
		if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(State);
		}
	}

	FString FormatChannelsList(const FUERLPolicyArtifactSummary& Summary)
	{
		if (Summary.CommandChannels.IsEmpty())
		{
			return TEXT("(none)");
		}
		TArray<FString> Parts;
		for (int32 Index = 0; Index < Summary.CommandChannels.Num(); ++Index)
		{
			const int32 Width = Summary.CommandWidths.IsValidIndex(Index) ? Summary.CommandWidths[Index] : 0;
			const TCHAR* Hint = Width == 1
				? TEXT("SetCommandScalar")
				: (Width == 2 ? TEXT("SetCommandVector2D")
					: (Width == 3 ? TEXT("SetCommandVector / SetPlanarVelocityCommand") : TEXT("SetCommand")));
			Parts.Add(FString::Printf(TEXT("%s [%d] -> %s"), *Summary.CommandChannels[Index].ToString(), Width, Hint));
		}
		return FString::Join(Parts, TEXT("\n"));
	}
}

TSharedRef<IDetailCustomization> FUERLPolicyArtifactAssetDetails::MakeInstance()
{
	return MakeShared<FUERLPolicyArtifactAssetDetails>();
}

void FUERLPolicyArtifactAssetDetails::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder)
{
	WeakDetailBuilder = DetailBuilder;
	if (DetailBuilder.IsValid())
	{
		CustomizeDetails(*DetailBuilder);
	}
}

void FUERLPolicyArtifactAssetDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	// Hide raw byte payload to keep Slate responsive on multi-hundred-KB policy payloads.
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UUERLPolicyArtifactAsset, ArtifactBytes));

	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLPolicyArtifactAsset> WeakAsset =
		Objects.Num() == 1 ? Cast<UUERLPolicyArtifactAsset>(Objects[0].Get()) : nullptr;
	if (!WeakAsset.IsValid())
	{
		return;
	}

	IDetailCategoryBuilder& PolicyCategory = DetailBuilder.EditCategory(
		TEXT("Policy"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString DeployError;
	const bool bDeployValid = WeakAsset->ValidateForDeployment(DeployError);
	const FLinearColor BadgeColor = bDeployValid
		? FLinearColor(0.15f, 0.75f, 0.35f)
		: FLinearColor(0.90f, 0.30f, 0.25f);
	const FString StatusText = bDeployValid
		? FString::Printf(
			TEXT("[READY] %s (%s) | %.1f KB payload | dt=%.4fs, decimation=%d..%d"),
			*WeakAsset->Summary.TaskId.ToString(),
			*WeakAsset->Summary.RobotId.ToString(),
			static_cast<double>(WeakAsset->ArtifactBytes.Num()) / 1024.0,
			WeakAsset->Summary.PhysicsDt,
			WeakAsset->Summary.DecimationMin,
			WeakAsset->Summary.DecimationMax)
		: FString::Printf(TEXT("[ACTION REQUIRED] %s"), *DeployError);

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	PolicyCategory.AddCustomRow(NSLOCTEXT("UERL", "ArtifactStatusFilter", "Policy Status"))
		.WholeRowContent()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			.Padding(6.0f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(StatusText))
					.ColorAndOpacity(BadgeColor)
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 6.0f, 0.0f, 0.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "AutoMatchMeshBtn", "Auto-Match RobotMesh"))
						.OnClicked_Lambda([WeakAsset, WeakBuilderCopy]()
						{
							if (UUERLPolicyArtifactAsset* Asset = WeakAsset.Get())
							{
								const FScopedTransaction Tx(NSLOCTEXT("UERL", "AutoMatchMeshTx", "Auto-Match UERL RobotMesh"));
								Asset->Modify();
								FString Status;
								const bool bOk = UUERLPolicyArtifactFactory::AutoMatchRobotMesh(Asset, Status);
								if (bOk)
								{
									Asset->MarkPackageDirty();
								}
								NotifyDetailsAction(
									Status,
									bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
								if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
								{
									Builder->ForceRefreshDetails();
								}
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "ReimportArtifactBtn", "Reimport .uerlpol"))
						.OnClicked_Lambda([WeakAsset, WeakBuilderCopy]()
						{
							if (UUERLPolicyArtifactAsset* Asset = WeakAsset.Get())
							{
								const bool bOk = FReimportManager::Instance()->Reimport(Asset, false, true);
								NotifyDetailsAction(
									bOk ? TEXT("Reimported .uerlpol artifact.") : TEXT("Failed to reimport .uerlpol artifact."),
									bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
								if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
								{
									Builder->ForceRefreshDetails();
								}
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "FixPhysicsBtn", "Fix Physics Settings"))
						.OnClicked_Lambda([WeakBuilderCopy]()
						{
							FString Summary;
							const bool bOk = UERLPolicyEditorChecks::ApplyRecommendedDeployPhysicsSettings(Summary);
							NotifyDetailsAction(
								Summary,
								bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
							if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
							{
								Builder->ForceRefreshDetails();
							}
							return FReply::Handled();
						})
					]
				]
			]
		];

	PolicyCategory.AddCustomRow(NSLOCTEXT("UERL", "ArtifactChannelsFilter", "Command Channels"))
		.NameContent()
		[
			SNew(STextBlock)
			.Text(NSLOCTEXT("UERL", "CommandChannelsLabel", "Command Channels"))
			.Font(IDetailLayoutBuilder::GetDetailFont())
		]
		.ValueContent()
		.MinDesiredWidth(260.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(FormatChannelsList(WeakAsset->Summary)))
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.AutoWrapText(true)
		];
}

TSharedRef<IDetailCustomization> FUERLRobotMovementComponentDetails::MakeInstance()
{
	return MakeShared<FUERLRobotMovementComponentDetails>();
}

void FUERLRobotMovementComponentDetails::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder)
{
	WeakDetailBuilder = DetailBuilder;
	if (DetailBuilder.IsValid())
	{
		CustomizeDetails(*DetailBuilder);
	}
}

void FUERLRobotMovementComponentDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLRobotMovementComponent> WeakComp =
		Objects.Num() == 1 ? Cast<UUERLRobotMovementComponent>(Objects[0].Get()) : nullptr;
	if (!WeakComp.IsValid())
	{
		return;
	}

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	TSharedRef<IPropertyHandle> BehaviorHandle = DetailBuilder.GetProperty(
		GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, DefaultBehavior));
	BehaviorHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakBuilderCopy]()
	{
		if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
		{
			Builder->ForceRefreshDetails();
		}
	}));

	IDetailCategoryBuilder& BehaviorCategory = DetailBuilder.EditCategory(
		TEXT("Behavior"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString StatusHeader;
	FLinearColor StatusColor = FLinearColor(0.15f, 0.75f, 0.35f);
	bool bHasPhysicsIssues = false;

	FString OrtError;
	if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtError))
	{
		StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *OrtError);
		StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
	}
	else if (!WeakComp->DefaultBehavior)
	{
		StatusHeader = TEXT("[ACTION REQUIRED] Assign a DefaultBehavior (UUERLPolicyAsset) below.");
		StatusColor = FLinearColor(0.95f, 0.70f, 0.15f);
	}
	else
	{
		FString AssetError;
		if (!WeakComp->DefaultBehavior->ValidateForDeployment(AssetError))
		{
			StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *AssetError);
			StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
		}
		else
		{
			TArray<FUERLProjectCheckIssue> PhysicsIssues;
			if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
			{
				UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*EditorWorld, PhysicsIssues);
			}
			bHasPhysicsIssues = !PhysicsIssues.IsEmpty();
			if (bHasPhysicsIssues)
			{
				EUERLPhysicsCompatibilityTier WorstTier = EUERLPhysicsCompatibilityTier::Ready;
				for (const FUERLProjectCheckIssue& Issue : PhysicsIssues)
				{
					if (static_cast<uint8>(Issue.PhysicsTier) > static_cast<uint8>(WorstTier))
					{
						WorstTier = Issue.PhysicsTier;
					}
				}
				if (WorstTier == EUERLPhysicsCompatibilityTier::Unsupported)
				{
					StatusHeader = FString::Printf(
						TEXT("[UNSUPPORTED] Deploy physics configuration unsupported (%d issue(s))."),
						PhysicsIssues.Num());
					StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
				}
				else
				{
					StatusHeader = FString::Printf(
						TEXT("[%s] Deploy physics timing advisory (%d issue(s); non-blocking unless Strict Check is enabled)."),
						FUERLPhysicsGateReport::TierToString(WorstTier),
						PhysicsIssues.Num());
					StatusColor = WorstTier == EUERLPhysicsCompatibilityTier::InstabilityRisk
						? FLinearColor(0.95f, 0.45f, 0.15f)
						: FLinearColor(0.95f, 0.70f, 0.15f);
				}
			}
			else
			{
				StatusHeader = FString::Printf(
					TEXT("[READY] %s (%s) | Ready for PIE / Runtime"),
					*WeakComp->DefaultBehavior->Overview.TaskId.ToString(),
					*WeakComp->DefaultBehavior->Overview.RobotId.ToString());
			}
		}
	}

	BehaviorCategory.AddCustomRow(NSLOCTEXT("UERL", "ComponentStatusFilter", "Robot Status"))
		.WholeRowContent()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			.Padding(6.0f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(StatusHeader))
					.ColorAndOpacity(StatusColor)
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 6.0f, 0.0f, 0.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "CompFixPhysicsBtn", "Fix Physics Settings"))
						.Visibility(bHasPhysicsIssues ? EVisibility::Visible : EVisibility::Collapsed)
						.OnClicked_Lambda([WeakBuilderCopy]()
						{
							FString Summary;
							const bool bOk = UERLPolicyEditorChecks::ApplyRecommendedDeployPhysicsSettings(Summary);
							NotifyDetailsAction(
								Summary,
								bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
							if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
							{
								Builder->ForceRefreshDetails();
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "EstimateNavPropsBtn", "Estimate Nav Props"))
						.OnClicked_Lambda([WeakComp, WeakBuilderCopy]()
						{
							UUERLRobotMovementComponent* Comp = WeakComp.Get();
							if (Comp && Comp->EstimateNavPropsFromMesh())
							{
								NotifyDetailsAction(
									FString::Printf(
										TEXT("Estimated NavAgentProps: Radius=%.1f cm, Height=%.1f cm."),
										Comp->NavAgentProps.AgentRadius,
										Comp->NavAgentProps.AgentHeight),
									SNotificationItem::CS_Success);
								if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
								{
									Builder->ForceRefreshDetails();
								}
							}
							else
							{
								NotifyDetailsAction(
									TEXT("Assign a SkeletalMesh or DefaultBehavior with TargetMesh before estimating Nav Props."),
									SNotificationItem::CS_Fail);
							}
							return FReply::Handled();
						})
					]
				]
			]
		];

	UWorld* CompWorld = WeakComp->GetWorld();
	if (CompWorld && CompWorld->IsGameWorld())
	{
		BehaviorCategory.AddCustomRow(NSLOCTEXT("UERL", "CompPieControlsFilter", "Runtime Controls"))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(NSLOCTEXT("UERL", "PieRuntimeControls", "PIE Controls"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieActivateBtn", "Activate"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->Activate(false); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieDeactivateBtn", "Deactivate"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->Deactivate(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PiePoseResetBtn", "Reset Pose"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->ResetPose(); }
						return FReply::Handled();
					})
				]
			];
	}
}
