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
#include "UERLPolicyComponent.h"
#include "UERLPolicyEditorChecks.h"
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

TSharedRef<IDetailCustomization> FUERLPolicyComponentDetails::MakeInstance()
{
	return MakeShared<FUERLPolicyComponentDetails>();
}

void FUERLPolicyComponentDetails::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder)
{
	WeakDetailBuilder = DetailBuilder;
	if (DetailBuilder.IsValid())
	{
		CustomizeDetails(*DetailBuilder);
	}
}

void FUERLPolicyComponentDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLPolicyComponent> WeakComp =
		Objects.Num() == 1 ? Cast<UUERLPolicyComponent>(Objects[0].Get()) : nullptr;
	if (!WeakComp.IsValid())
	{
		return;
	}

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	TSharedRef<IPropertyHandle> ArtifactHandle = DetailBuilder.GetProperty(
		GET_MEMBER_NAME_CHECKED(UUERLPolicyComponent, Artifact));
	ArtifactHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakBuilderCopy]()
	{
		if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
		{
			Builder->ForceRefreshDetails();
		}
	}));

	IDetailCategoryBuilder& PolicyCategory = DetailBuilder.EditCategory(
		TEXT("Policy"),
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
	else if (!WeakComp->Artifact)
	{
		StatusHeader = TEXT("[ACTION REQUIRED] Assign a Policy Artifact (.uerlpol asset) below.");
		StatusColor = FLinearColor(0.95f, 0.70f, 0.15f);
	}
	else
	{
		FString ArtifactError;
		if (!WeakComp->Artifact->ValidateForDeployment(ArtifactError))
		{
			StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *ArtifactError);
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
					*WeakComp->Artifact->Summary.TaskId.ToString(),
					*WeakComp->Artifact->Summary.RobotId.ToString());
			}
		}
	}

	PolicyCategory.AddCustomRow(NSLOCTEXT("UERL", "ComponentStatusFilter", "Policy Status"))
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
						.Text(NSLOCTEXT("UERL", "AutoPickOwnerMeshBtn", "Auto-Pick Owner Mesh"))
						.OnClicked_Lambda([WeakComp, WeakBuilderCopy]()
						{
							UUERLPolicyComponent* Comp = WeakComp.Get();
							if (!Comp || !Comp->Artifact || !Comp->Artifact->RobotMesh || !Comp->GetOwner())
							{
								NotifyDetailsAction(
									TEXT("Assign an Artifact with RobotMesh on a placed Actor first."),
									SNotificationItem::CS_Fail);
								return FReply::Handled();
							}
							TInlineComponentArray<USkeletalMeshComponent*> Meshes(Comp->GetOwner());
							USkeletalMeshComponent* Match = nullptr;
							int32 Count = 0;
							for (USkeletalMeshComponent* Mesh : Meshes)
							{
								if (Mesh && Mesh->GetSkeletalMeshAsset() == Comp->Artifact->RobotMesh)
								{
									Match = Mesh;
									++Count;
								}
							}
							if (Count == 1 && Match)
							{
								const FScopedTransaction Tx(NSLOCTEXT("UERL", "AutoPickOwnerMeshTx", "Auto-Pick OwnerMesh"));
								Comp->Modify();
								Comp->OwnerMesh = Match;
								NotifyDetailsAction(
									FString::Printf(TEXT("Selected OwnerMesh '%s'."), *Match->GetName()),
									SNotificationItem::CS_Success);
								if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilderCopy.Pin())
								{
									Builder->ForceRefreshDetails();
								}
							}
							else
							{
								NotifyDetailsAction(
									FString::Printf(TEXT("Found %d matching SkeletalMeshComponent(s) on owner; select OwnerMesh manually."), Count),
									SNotificationItem::CS_Fail);
							}
							return FReply::Handled();
						})
					]
				]
			]
		];

	if (WeakComp->Artifact)
	{
		PolicyCategory.AddCustomRow(NSLOCTEXT("UERL", "CompChannelsFilter", "Required Command Channels"))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(NSLOCTEXT("UERL", "RequiredCommandsLabel", "Required Command Channels"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			.MinDesiredWidth(260.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(FormatChannelsList(WeakComp->Artifact->Summary)))
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.AutoWrapText(true)
			];
	}

	// PIE-only runtime action bar.
	UWorld* CompWorld = WeakComp->GetWorld();
	if (CompWorld && CompWorld->IsGameWorld())
	{
		PolicyCategory.AddCustomRow(NSLOCTEXT("UERL", "CompPieControlsFilter", "Runtime Controls"))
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
					.Text(NSLOCTEXT("UERL", "PieStartBtn", "Start"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPolicyComponent* Comp = WeakComp.Get()) { Comp->StartPolicy(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieStopBtn", "Stop"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPolicyComponent* Comp = WeakComp.Get()) { Comp->StopPolicy(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieSoftResetBtn", "SoftReset"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPolicyComponent* Comp = WeakComp.Get()) { Comp->SoftReset(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PiePoseResetBtn", "Reset Pose"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPolicyComponent* Comp = WeakComp.Get()) { Comp->ResetToReferencePose(); }
						return FReply::Handled();
					})
				]
			];
	}
}
