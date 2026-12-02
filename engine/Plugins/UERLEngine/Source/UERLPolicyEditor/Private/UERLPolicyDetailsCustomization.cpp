#include "UERLPolicyDetailsCustomization.h"

#include "Components/SkeletalMeshComponent.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "EditorReimportHandler.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GameFramework/Actor.h"
#include "IPropertyUtilities.h"
#include "Misc/App.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLPolicyEditorSubsystem.h"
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
		if (IsRunningCommandlet() || FApp::IsUnattended() || !FSlateApplication::IsInitialized())
		{
			return;
		}
		FNotificationInfo Info(FText::FromString(Message));
		Info.bFireAndForget = true;
		Info.ExpireDuration = 5.0f;
		if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(State);
		}
	}

	const TCHAR* RobotStateToLabel(EUERLRobotState State)
	{
		switch (State)
		{
		case EUERLRobotState::Idle: return TEXT("Idle");
		case EUERLRobotState::Active: return TEXT("Active");
		case EUERLRobotState::Fallen: return TEXT("Fallen");
		case EUERLRobotState::Ragdoll: return TEXT("Ragdoll");
		case EUERLRobotState::Faulted: return TEXT("Faulted");
		default: return TEXT("Unknown");
		}
	}

	template <typename TComponent>
	TSharedRef<STextBlock> MakeComponentStatusText(
		TWeakObjectPtr<TComponent> WeakComponent,
		FString StatusHeader,
		FLinearColor StatusColor,
		bool bDeploymentReady,
		FString ToolTipText = FString())
	{
		return SNew(STextBlock)
			.Text_Lambda([WeakComponent, StatusHeader = MoveTemp(StatusHeader), bDeploymentReady]()
			{
				if (const TComponent* Component = WeakComponent.Get())
				{
					const EUERLRobotState State = Component->GetRobotState();
					if (State == EUERLRobotState::Faulted)
					{
						FString FaultText = FString::Printf(TEXT("[FAULTED] %s"), *Component->GetLastError());
						if (!bDeploymentReady)
						{
							FaultText += TEXT("\n") + StatusHeader;
						}
						return FText::FromString(MoveTemp(FaultText));
					}
					if (bDeploymentReady)
					{
						return FText::FromString(FString::Printf(TEXT("%s | State: %s"), *StatusHeader, RobotStateToLabel(State)));
					}
				}
				return FText::FromString(StatusHeader);
			})
			.ColorAndOpacity_Lambda([WeakComponent, StatusColor]()
			{
				const TComponent* Component = WeakComponent.Get();
				return FSlateColor(Component && Component->GetRobotState() == EUERLRobotState::Faulted
					? FLinearColor(0.90f, 0.25f, 0.25f) : StatusColor);
			})
			.ToolTipText(ToolTipText.IsEmpty() ? FText::GetEmpty() : FText::FromString(MoveTemp(ToolTipText)))
			.AutoWrapText(true);
	}

	FLinearColor ColorForPhysicsTier(EUERLPhysicsCompatibilityTier Tier)
	{
		switch (Tier)
		{
		case EUERLPhysicsCompatibilityTier::Ready:
			return FLinearColor(0.15f, 0.75f, 0.35f);
		case EUERLPhysicsCompatibilityTier::TimingWarning:
			return FLinearColor(0.95f, 0.70f, 0.15f);
		case EUERLPhysicsCompatibilityTier::InstabilityRisk:
			return FLinearColor(0.95f, 0.45f, 0.15f);
		case EUERLPhysicsCompatibilityTier::Unsupported:
		default:
			return FLinearColor(0.90f, 0.25f, 0.25f);
		}
	}

	FLinearColor ColorForVerificationStatus(EUERLBehaviorVerificationStatus Status)
	{
		switch (Status)
		{
		case EUERLBehaviorVerificationStatus::Passed:
			return FLinearColor(0.15f, 0.75f, 0.35f);
		case EUERLBehaviorVerificationStatus::Warning:
		case EUERLBehaviorVerificationStatus::Stale:
		case EUERLBehaviorVerificationStatus::NotVerified:
			return FLinearColor(0.95f, 0.70f, 0.15f);
		case EUERLBehaviorVerificationStatus::Failed:
		default:
			return FLinearColor(0.90f, 0.25f, 0.25f);
		}
	}

	FString FormatCustomChannelsList(const TArray<FUERLPolicyChannelDefault>& Channels)
	{
		if (Channels.IsEmpty())
		{
			return TEXT("(none)");
		}
		TArray<FString> Lines;
		Lines.Reserve(Channels.Num());
		for (const FUERLPolicyChannelDefault& Entry : Channels)
		{
			TArray<FString> UnitStrings;
			for (const FName Unit : Entry.Units)
			{
				UnitStrings.Add(Unit.ToString());
			}
			TArray<FString> DefaultStrings;
			for (float Val : Entry.DefaultValues)
			{
				DefaultStrings.Add(FString::Printf(TEXT("%.2f"), Val));
			}
			Lines.Add(FString::Printf(
				TEXT("%s [%d] | units: (%s) | default: (%s)"),
				*Entry.Name.ToString(),
				Entry.DefaultValues.Num(),
				*FString::Join(UnitStrings, TEXT(", ")),
				*FString::Join(DefaultStrings, TEXT(", "))));
		}
		return FString::Join(Lines, TEXT("\n"));
	}

	FString FormatCapabilitySummary(const UUERLPolicyAsset& Asset)
	{
		const FUERLPolicyAssetOverview& O = Asset.Overview;
		const TCHAR* KindLabel = O.ControlKind == EUERLControlInterfaceKind::PlanarLocomotion
			? (O.bSupportsStrafe ? TEXT("Planar Locomotion (3-DOF: Forward / Strafe / Yaw)") : TEXT("Planar Locomotion (2-DOF: Forward / Yaw)"))
			: TEXT("Custom Channels");

		TArray<FString> Features;
		Features.Add(O.bFloatingBase ? TEXT("Floating Base") : TEXT("Fixed Base"));
		Features.Add(FString::Printf(TEXT("%d Actuated Joints"), O.JointCount));
		if (O.bUsesTerrainScan)
		{
			Features.Add(TEXT("Terrain Height Scan"));
		}
		if (O.bUsesFootContact)
		{
			Features.Add(TEXT("Foot Contact Sensing"));
		}

		FString Summary = FString::Printf(
			TEXT("Control: %s\nTopology: %s\nTiming: %.1f ms physics step | %.1f-%.1f ms control window | %.1f KB payload"),
			KindLabel,
			*FString::Join(Features, TEXT(", ")),
			O.TrainingPhysicsStepMs,
			O.ControlWindowMinMs,
			O.ControlWindowMaxMs,
			static_cast<double>(Asset.ArtifactBytes.Num()) / 1024.0);

		if (O.ControlKind == EUERLControlInterfaceKind::PlanarLocomotion)
		{
			if (O.bSupportsStrafe)
			{
				Summary += FString::Printf(
					TEXT("\nTrained Bounds: Forward <= %.0f cm/s | Strafe <= %.0f cm/s | Turn <= %.0f deg/s"),
					O.RecommendedMaxForwardSpeedCmPerSec,
					O.RecommendedMaxStrafeSpeedCmPerSec,
					O.RecommendedMaxTurnRateDegPerSec);
			}
			else
			{
				Summary += FString::Printf(
					TEXT("\nTrained Bounds: Forward <= %.0f cm/s | Turn <= %.0f deg/s (non-holonomic)"),
					O.RecommendedMaxForwardSpeedCmPerSec,
					O.RecommendedMaxTurnRateDegPerSec);
			}
		}
		return Summary;
	}

	void RequestDetailsRefresh(const TWeakPtr<IPropertyUtilities>& WeakUtilities)
	{
		if (const TSharedPtr<IPropertyUtilities> Utilities = WeakUtilities.Pin())
		{
			Utilities->RequestForceRefresh();
		}
	}

	void BindRefreshOnPropertyChanged(
		IDetailLayoutBuilder& DetailBuilder,
		FName PropertyName,
		const TWeakPtr<IPropertyUtilities>& WeakUtilities)
	{
		TSharedRef<IPropertyHandle> Handle = DetailBuilder.GetProperty(PropertyName);
		if (Handle->IsValidHandle())
		{
			Handle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakUtilities]()
			{
				RequestDetailsRefresh(WeakUtilities);
			}));
		}
	}

	void UseCentimetersPerSecond(IDetailLayoutBuilder& DetailBuilder, FName PropertyName)
	{
		TSharedRef<IPropertyHandle> Handle = DetailBuilder.GetProperty(PropertyName);
		if (Handle->IsValidHandle())
		{
			Handle->SetInstanceMetaData(TEXT("ForceUnits"), TEXT("cm/s"));
		}
	}

	TSharedRef<SWidget> MakeApplyRecommendedPhysicsButton(
		TWeakObjectPtr<UUERLPolicyAsset> WeakFocusedAsset,
		const TWeakPtr<IPropertyUtilities>& WeakUtilities,
		bool bVisible)
	{
		return SNew(SButton)
			.Text(NSLOCTEXT("UERL", "ApplyRecommendedPhysicsDetailsBtn", "Review & Apply Physics Settings..."))
			.ToolTipText(NSLOCTEXT(
				"UERL",
				"ApplyRecommendedPhysicsTooltip",
				"Preview the exact Config/DefaultEngine.ini diff and project-wide Chaos impact before applying."))
			.Visibility(bVisible ? EVisibility::Visible : EVisibility::Collapsed)
			.OnClicked_Lambda([WeakFocusedAsset, WeakUtilities]()
			{
				FString Summary;
				const bool bOk = UERLPolicyEditorChecks::ConfirmAndApplyRecommendedDeployPhysicsSettings(
					WeakFocusedAsset.Get(),
					Summary);
				NotifyDetailsAction(
					Summary,
					bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
				RequestDetailsRefresh(WeakUtilities);
				return FReply::Handled();
			});
	}
}

// === FUERLPolicyAssetDetails ===

TSharedRef<IDetailCustomization> FUERLPolicyAssetDetails::MakeInstance()
{
	return MakeShared<FUERLPolicyAssetDetails>();
}

void FUERLPolicyAssetDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	// Hide raw byte payload to keep Slate responsive on multi-hundred-KB policy payloads.
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, ArtifactBytes));
	UseCentimetersPerSecond(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	UseCentimetersPerSecond(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));

	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLPolicyAsset> WeakAsset =
		Objects.Num() == 1 ? Cast<UUERLPolicyAsset>(Objects[0].Get()) : nullptr;
	if (!WeakAsset.IsValid())
	{
		return;
	}

	const TWeakPtr<IPropertyUtilities> WeakUtilities = DetailBuilder.GetPropertyUtilities();
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, TargetMesh), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxTurnRate), WeakUtilities);

	IDetailCategoryBuilder& StatusCategory = DetailBuilder.EditCategory(
		TEXT("Policy Status"),
		NSLOCTEXT("UERL", "PolicyStatusCategory", "Policy Status"),
		ECategoryPriority::Important);

	// 1. Binding status (strictly separated from behavior quality).
	FString DeployError;
	const bool bDeployValid = WeakAsset->ValidateForDeployment(DeployError);
	const FLinearColor BindingColor = bDeployValid
		? FLinearColor(0.15f, 0.75f, 0.35f)
		: FLinearColor(0.90f, 0.25f, 0.25f);
	const FString BindingText = bDeployValid
		? FString::Printf(
			TEXT("Binding: Valid (%s | %s -> %s)"),
			*WeakAsset->Overview.TaskId.ToString(),
			*WeakAsset->Overview.RobotId.ToString(),
			*GetNameSafe(WeakAsset->TargetMesh))
		: FString::Printf(TEXT("Binding: Action Required — %s"), *DeployError);

	// 2. Project Physics timing status (non-intrusive diagnostic + PIE usability note).
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
	FString PhysicsDetail;
	if (bDeployValid)
	{
		if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
		{
			PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakAsset, PhysicsDetail);
		}
	}
	const FLinearColor PhysicsColor = bDeployValid
		? ColorForPhysicsTier(PhysicsTier)
		: FLinearColor(0.65f, 0.65f, 0.65f);
	FString PhysicsStatusText;
	if (!bDeployValid)
	{
		PhysicsStatusText = TEXT("Project Physics: Pending valid policy binding.");
	}
	else if (PhysicsTier == EUERLPhysicsCompatibilityTier::Ready)
	{
		PhysicsStatusText = FString::Printf(
			TEXT("Project Physics: Ready (matches trained %.1f ms step)."),
			WeakAsset->Overview.TrainingPhysicsStepMs);
	}
	else
	{
		PhysicsStatusText = FString::Printf(
			TEXT("Project Physics: %s (policy trained at %.1f ms). PIE still runs in non-strict mode; click 'Review & Apply Physics Settings...' to preview Config/DefaultEngine.ini diff."),
			FUERLPhysicsGateReport::TierToString(PhysicsTier),
			WeakAsset->Overview.TrainingPhysicsStepMs);
	}

	// 3. Behavior verification status (dynamic via EditorSubsystem + fingerprint staleness detection).
	auto GetBehaviorTextLambda = [WeakAsset]() -> FText
	{
		const UUERLPolicyAsset* Asset = WeakAsset.Get();
		if (!Asset)
		{
			return FText::GetEmpty();
		}
		const UUERLPolicyEditorSubsystem* Subsystem = GEditor
			? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
			: nullptr;
		if (!Subsystem)
		{
			return NSLOCTEXT("UERL", "VerifySubsystemMissing", "Behavior Verification: Not Verified.");
		}
		const FUERLBehaviorVerificationReport* Latest = nullptr;
		const FUERLBehaviorVerificationReport* Previous = nullptr;
		const EUERLBehaviorVerificationStatus Status = Subsystem->GetVerificationStatus(*Asset, Latest, Previous);
		switch (Status)
		{
		case EUERLBehaviorVerificationStatus::NotVerified:
			return NSLOCTEXT(
				"UERL",
				"BehaviorNotVerifiedLine",
				"Behavior Verification: Not Verified — mesh binding alone does not confirm standing, turning, or stopping. Click 'Run Behavior Check' or 'Open Behavior Preview'.");
		case EUERLBehaviorVerificationStatus::Stale:
			return FText::FromString(FString::Printf(
				TEXT("Behavior Verification: Stale — policy bytes, TargetMesh, PhysicsAsset, or project physics changed since last check. Re-run before shipping.\nPrevious run: %s"),
				Latest ? *Latest->Headline : TEXT("")));
		case EUERLBehaviorVerificationStatus::Passed:
		case EUERLBehaviorVerificationStatus::Warning:
		case EUERLBehaviorVerificationStatus::Failed:
		default:
			return FText::FromString(FString::Printf(
				TEXT("Behavior Verification: %s\n%s"),
				FUERLBehaviorVerificationReport::StatusToString(Status),
				Latest ? *Latest->FormatMultilineSummary(Previous) : TEXT("")));
		}
	};

	auto GetBehaviorColorLambda = [WeakAsset]() -> FSlateColor
	{
		const UUERLPolicyAsset* Asset = WeakAsset.Get();
		const UUERLPolicyEditorSubsystem* Subsystem = (Asset && GEditor)
			? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
			: nullptr;
		if (!Subsystem || !Asset)
		{
			return FSlateColor(FLinearColor(0.95f, 0.70f, 0.15f));
		}
		const FUERLBehaviorVerificationReport* Latest = nullptr;
		const FUERLBehaviorVerificationReport* Previous = nullptr;
		return FSlateColor(ColorForVerificationStatus(Subsystem->GetVerificationStatus(*Asset, Latest, Previous)));
	};

	const bool bShowFixPhysicsButton = bDeployValid && PhysicsTier != EUERLPhysicsCompatibilityTier::Ready;
	StatusCategory.AddCustomRow(NSLOCTEXT("UERL", "PolicyAssetStatusFilter", "Policy Status"))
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
					.Text(FText::FromString(BindingText))
					.ColorAndOpacity(BindingColor)
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 3.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(PhysicsStatusText))
					.ColorAndOpacity(PhysicsColor)
					.ToolTipText(PhysicsDetail.IsEmpty() ? FText::GetEmpty() : FText::FromString(PhysicsDetail))
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 3.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda(GetBehaviorTextLambda)
					.ColorAndOpacity_Lambda(GetBehaviorColorLambda)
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
						.Text(NSLOCTEXT("UERL", "AutoMatchTargetMeshBtn", "Auto-Match TargetMesh"))
						.OnClicked_Lambda([WeakAsset, WeakUtilities]()
						{
							if (UUERLPolicyAsset* Asset = WeakAsset.Get())
							{
								const FScopedTransaction Tx(NSLOCTEXT("UERL", "AutoMatchTargetMeshTx", "Auto-Match UERL TargetMesh"));
								Asset->Modify();
								FString Status;
								const bool bOk = UUERLPolicyArtifactFactory::AutoMatchTargetMesh(Asset, Status);
								if (bOk)
								{
									Asset->MarkPackageDirty();
								}
								NotifyDetailsAction(
									Status,
									bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
								RequestDetailsRefresh(WeakUtilities);
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "ReimportPolicyBtn", "Reimport .uerlpol"))
						.OnClicked_Lambda([WeakAsset, WeakUtilities]()
						{
							if (UUERLPolicyAsset* Asset = WeakAsset.Get())
							{
								const bool bOk = FReimportManager::Instance()->Reimport(Asset, false, true);
								NotifyDetailsAction(
									bOk ? TEXT("Reimported .uerlpol policy asset.") : TEXT("Failed to reimport .uerlpol policy asset."),
									bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
								RequestDetailsRefresh(WeakUtilities);
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "RunBehaviorCheckBtn", "Run Behavior Check"))
						.IsEnabled(bDeployValid)
						.OnClicked_Lambda([WeakAsset, WeakUtilities]()
						{
							if (UUERLPolicyAsset* Asset = WeakAsset.Get())
							{
								if (UUERLPolicyEditorSubsystem* Subsystem = GEditor
									? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
									: nullptr)
								{
									const FUERLBehaviorVerificationReport Report = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
									NotifyDetailsAction(
										Report.Headline,
										Report.Status == EUERLBehaviorVerificationStatus::Passed
											? SNotificationItem::CS_Success
											: SNotificationItem::CS_Fail);
									RequestDetailsRefresh(WeakUtilities);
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
						.Text(NSLOCTEXT("UERL", "OpenBehaviorPreviewBtn", "Open Behavior Preview"))
						.IsEnabled(bDeployValid)
						.OnClicked_Lambda([WeakAsset]()
						{
							if (UUERLPolicyAsset* Asset = WeakAsset.Get())
							{
								if (UUERLPolicyEditorSubsystem* Subsystem = GEditor
									? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
									: nullptr)
								{
									Subsystem->OpenBehaviorPreview(Asset);
								}
							}
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						MakeApplyRecommendedPhysicsButton(WeakAsset, WeakUtilities, bShowFixPhysicsButton)
					]
				]
			]
		];

	StatusCategory.AddCustomRow(NSLOCTEXT("UERL", "PolicyCapabilitiesFilter", "Capabilities"))
		.NameContent()
		[
			SNew(STextBlock)
			.Text(NSLOCTEXT("UERL", "PolicyCapabilitiesLabel", "Capabilities"))
			.Font(IDetailLayoutBuilder::GetDetailFont())
		]
		.ValueContent()
		.MinDesiredWidth(280.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(FormatCapabilitySummary(*WeakAsset)))
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.AutoWrapText(true)
		];

	// Soft warning when editable locomotion defaults exceed trained recommended bounds.
	if (WeakAsset->HasPlanarLocomotion())
	{
		TArray<FString> Exceeded;
		if (WeakAsset->Overview.RecommendedMaxForwardSpeedCmPerSec > 0.0f
			&& WeakAsset->DefaultMaxForwardSpeed > WeakAsset->Overview.RecommendedMaxForwardSpeedCmPerSec + 0.5f)
		{
			Exceeded.Add(FString::Printf(
				TEXT("Forward %.0f > trained %.0f cm/s"),
				WeakAsset->DefaultMaxForwardSpeed,
				WeakAsset->Overview.RecommendedMaxForwardSpeedCmPerSec));
		}
		if (WeakAsset->HasStrafeLocomotion()
			&& WeakAsset->Overview.RecommendedMaxStrafeSpeedCmPerSec > 0.0f
			&& WeakAsset->DefaultMaxStrafeSpeed > WeakAsset->Overview.RecommendedMaxStrafeSpeedCmPerSec + 0.5f)
		{
			Exceeded.Add(FString::Printf(
				TEXT("Strafe %.0f > trained %.0f cm/s"),
				WeakAsset->DefaultMaxStrafeSpeed,
				WeakAsset->Overview.RecommendedMaxStrafeSpeedCmPerSec));
		}
		if (WeakAsset->Overview.RecommendedMaxTurnRateDegPerSec > 0.0f
			&& WeakAsset->DefaultMaxTurnRate > WeakAsset->Overview.RecommendedMaxTurnRateDegPerSec + 0.5f)
		{
			Exceeded.Add(FString::Printf(
				TEXT("Turn %.0f > trained %.0f deg/s"),
				WeakAsset->DefaultMaxTurnRate,
				WeakAsset->Overview.RecommendedMaxTurnRateDegPerSec));
		}
		if (!Exceeded.IsEmpty())
		{
			IDetailCategoryBuilder& LocoCategory = DetailBuilder.EditCategory(TEXT("Locomotion"));
			LocoCategory.AddCustomRow(NSLOCTEXT("UERL", "LocoRangeWarnFilter", "Speed Warning"))
				.WholeRowContent()
				[
					SNew(STextBlock)
					.Text(FText::FromString(FString::Printf(
						TEXT("[WARNING] Exceeds trained range (%s); policy may lose stability at higher speeds."),
						*FString::Join(Exceeded, TEXT("; ")))))
					.ColorAndOpacity(FLinearColor(0.95f, 0.70f, 0.15f))
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.AutoWrapText(true)
				];
		}
	}

	if (!WeakAsset->CustomChannelDefaults.IsEmpty())
	{
		IDetailCategoryBuilder& CommandsCategory = DetailBuilder.EditCategory(TEXT("Commands"));
		CommandsCategory.AddCustomRow(NSLOCTEXT("UERL", "CustomChannelsSummaryFilter", "Declared Channels"))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(NSLOCTEXT("UERL", "CustomChannelsSummaryLabel", "Channel Summary"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			.MinDesiredWidth(280.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(FormatCustomChannelsList(WeakAsset->CustomChannelDefaults)))
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.AutoWrapText(true)
			];
	}
}

// === FUERLRobotMovementComponentDetails ===

TSharedRef<IDetailCustomization> FUERLRobotMovementComponentDetails::MakeInstance()
{
	return MakeShared<FUERLRobotMovementComponentDetails>();
}

void FUERLRobotMovementComponentDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	UseCentimetersPerSecond(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxForwardSpeed));
	UseCentimetersPerSecond(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxStrafeSpeed));

	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLRobotMovementComponent> WeakComp =
		Objects.Num() == 1 ? Cast<UUERLRobotMovementComponent>(Objects[0].Get()) : nullptr;
	if (!WeakComp.IsValid())
	{
		return;
	}

	const TWeakPtr<IPropertyUtilities> WeakUtilities = DetailBuilder.GetPropertyUtilities();
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, DefaultBehavior), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, InputMode), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, bOverrideSpeedLimits), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxForwardSpeed), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxTurnRate), WeakUtilities);

	IDetailCategoryBuilder& BehaviorCategory = DetailBuilder.EditCategory(
		TEXT("Behavior"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString StatusHeader;
	FString PhysicsDetail;
	FLinearColor StatusColor = FLinearColor(0.15f, 0.75f, 0.35f);
	bool bHasPhysicsIssues = false;
	bool bDeploymentReady = false;

	FString OrtError;
	FUERLHostCompatibilityReport HostReport;
	UERLPolicyEditorChecks::EvaluateMovementComponentHost(*WeakComp, HostReport);

	if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtError))
	{
		StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *OrtError);
		StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
	}
	else if (!HostReport.bCompatible)
	{
		StatusHeader = HostReport.Guidance.IsEmpty()
			? HostReport.Summary
			: FString::Printf(TEXT("%s\n%s"), *HostReport.Summary, *HostReport.Guidance);
		StatusColor = HostReport.bIsError
			? FLinearColor(0.90f, 0.25f, 0.25f)
			: FLinearColor(0.95f, 0.70f, 0.15f);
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
		else if (!WeakComp->DefaultBehavior->HasPlanarLocomotion()
			&& WeakComp->InputMode == EUERLRobotInputMode::StandardMovement)
		{
			StatusHeader = TEXT("[WARNING] Assigned policy uses custom channels instead of planar_locomotion. Switch InputMode to Manual or use UUERLPhysicalControlComponent.");
			StatusColor = FLinearColor(0.95f, 0.70f, 0.15f);
		}
		else
		{
			EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
			if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
			{
				PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakComp->DefaultBehavior, PhysicsDetail);
			}
			bHasPhysicsIssues = (PhysicsTier != EUERLPhysicsCompatibilityTier::Ready);
			if (bHasPhysicsIssues)
			{
				StatusColor = ColorForPhysicsTier(PhysicsTier);
				StatusHeader = FString::Printf(
					TEXT("[%s] Project physics differs from %s training step (%.1f ms). %s."),
					FUERLPhysicsGateReport::TierToString(PhysicsTier),
					*WeakComp->DefaultBehavior->Overview.TaskId.ToString(),
					WeakComp->DefaultBehavior->Overview.TrainingPhysicsStepMs,
					WeakComp->bStrictPhysicsTimingCheck
						? TEXT("Blocked by Strict Physics Timing Check")
						: TEXT("PIE still runs in non-strict mode; click 'Review & Apply Physics Settings...' to inspect diff"));
			}
			else
			{
				bDeploymentReady = true;
				StatusHeader = FString::Printf(
					TEXT("[READY] %s (%s) | Max: %.0f cm/s, %.0f deg/s"),
					*WeakComp->DefaultBehavior->Overview.TaskId.ToString(),
					*WeakComp->DefaultBehavior->Overview.RobotId.ToString(),
					WeakComp->GetEffectiveMaxForwardSpeed(),
					WeakComp->GetEffectiveMaxTurnRate());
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
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(NSLOCTEXT(
						"UERL",
						"MovementRoleSubtitle",
						"Role: Autonomous Physical Pawn (full-body Chaos locomotion on USkeletalMeshComponent root; use AUERLRobotPawn)"))
					.Font(IDetailLayoutBuilder::GetDetailFontItalic())
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeComponentStatusText(WeakComp, MoveTemp(StatusHeader), StatusColor, bDeploymentReady, MoveTemp(PhysicsDetail))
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
						MakeApplyRecommendedPhysicsButton(WeakComp->DefaultBehavior.Get(), WeakUtilities, bHasPhysicsIssues)
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.Text(NSLOCTEXT("UERL", "EstimateNavPropsBtn", "Estimate Nav Props"))
						.OnClicked_Lambda([WeakComp, WeakUtilities]()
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
								RequestDetailsRefresh(WeakUtilities);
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
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PiePoseResetBtn", "Reset Pose"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->ResetPose(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieRagdollBtn", "Ragdoll"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->EnterRagdoll(0.0f); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PieRecoverBtn", "Recover"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLRobotMovementComponent* Comp = WeakComp.Get()) { Comp->RecoverFromRagdoll(0.25f); }
						return FReply::Handled();
					})
				]
			];
	}
}

// === FUERLPhysicalControlComponentDetails ===

TSharedRef<IDetailCustomization> FUERLPhysicalControlComponentDetails::MakeInstance()
{
	return MakeShared<FUERLPhysicalControlComponentDetails>();
}

void FUERLPhysicalControlComponentDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	TWeakObjectPtr<UUERLPhysicalControlComponent> WeakComp =
		Objects.Num() == 1 ? Cast<UUERLPhysicalControlComponent>(Objects[0].Get()) : nullptr;
	if (!WeakComp.IsValid())
	{
		return;
	}

	const TWeakPtr<IPropertyUtilities> WeakUtilities = DetailBuilder.GetPropertyUtilities();
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPhysicalControlComponent, PolicyAsset), WeakUtilities);
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPhysicalControlComponent, TargetMesh), WeakUtilities);

	IDetailCategoryBuilder& BehaviorCategory = DetailBuilder.EditCategory(
		TEXT("Behavior"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString StatusHeader;
	FString PhysicsDetail;
	FLinearColor StatusColor = FLinearColor(0.15f, 0.75f, 0.35f);
	bool bHasPhysicsIssues = false;
	bool bDeploymentReady = false;

	FString OrtError;
	FUERLHostCompatibilityReport HostReport;
	UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(*WeakComp, HostReport);

	if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtError))
	{
		StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *OrtError);
		StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
	}
	else if (!WeakComp->PolicyAsset)
	{
		StatusHeader = TEXT("[ACTION REQUIRED] Assign a PolicyAsset (UUERLPolicyAsset) below.");
		StatusColor = FLinearColor(0.95f, 0.70f, 0.15f);
	}
	else if (!HostReport.bCompatible)
	{
		StatusHeader = HostReport.Guidance.IsEmpty()
			? HostReport.Summary
			: FString::Printf(TEXT("%s\n%s"), *HostReport.Summary, *HostReport.Guidance);
		StatusColor = HostReport.bIsError
			? FLinearColor(0.90f, 0.25f, 0.25f)
			: FLinearColor(0.95f, 0.70f, 0.15f);
	}
	else
	{
		FString AssetError;
		if (!WeakComp->PolicyAsset->ValidateForDeployment(AssetError))
		{
			StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *AssetError);
			StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
		}
		else
		{
			EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
			if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
			{
				PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakComp->PolicyAsset, PhysicsDetail);
			}
			bHasPhysicsIssues = (PhysicsTier != EUERLPhysicsCompatibilityTier::Ready);
			if (bHasPhysicsIssues)
			{
				StatusColor = ColorForPhysicsTier(PhysicsTier);
				StatusHeader = FString::Printf(
					TEXT("[%s] Project physics differs from %s training step (%.1f ms). %s."),
					FUERLPhysicsGateReport::TierToString(PhysicsTier),
					*WeakComp->PolicyAsset->Overview.TaskId.ToString(),
					WeakComp->PolicyAsset->Overview.TrainingPhysicsStepMs,
					WeakComp->bStrictPhysicsTimingCheck
						? TEXT("Blocked by Strict Physics Timing Check")
						: TEXT("PIE still runs in non-strict mode; click 'Review & Apply Physics Settings...' to inspect diff"));
			}
			else
			{
				bDeploymentReady = true;
				StatusHeader = FString::Printf(
					TEXT("[READY] %s (%s)"),
					*WeakComp->PolicyAsset->Overview.TaskId.ToString(),
					*WeakComp->PolicyAsset->Overview.RobotId.ToString());
			}
		}
	}

	BehaviorCategory.AddCustomRow(NSLOCTEXT("UERL", "PhysControlStatusFilter", "Control Status"))
		.WholeRowContent()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			.Padding(6.0f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(NSLOCTEXT(
						"UERL",
						"PhysControlRoleSubtitle",
						"Role: Local / Attached Physical Mechanism (drives designated TargetMesh; host Actor keeps its own movement)"))
					.Font(IDetailLayoutBuilder::GetDetailFontItalic())
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeComponentStatusText(WeakComp, MoveTemp(StatusHeader), StatusColor, bDeploymentReady, MoveTemp(PhysicsDetail))
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 6.0f, 0.0f, 0.0f)
				[
					MakeApplyRecommendedPhysicsButton(WeakComp->PolicyAsset.Get(), WeakUtilities, bHasPhysicsIssues)
				]
			]
		];

	if (WeakComp->PolicyAsset && !WeakComp->PolicyAsset->CustomChannelDefaults.IsEmpty())
	{
		BehaviorCategory.AddCustomRow(NSLOCTEXT("UERL", "PhysControlChannelsFilter", "Declared Channels"))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(NSLOCTEXT("UERL", "PhysControlChannelsLabel", "Declared Channels"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			.MinDesiredWidth(260.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(FormatCustomChannelsList(WeakComp->PolicyAsset->CustomChannelDefaults)))
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.AutoWrapText(true)
			];
	}

	UWorld* CompWorld = WeakComp->GetWorld();
	if (CompWorld && CompWorld->IsGameWorld())
	{
		BehaviorCategory.AddCustomRow(NSLOCTEXT("UERL", "PhysControlPieFilter", "Runtime Controls"))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(NSLOCTEXT("UERL", "PhysControlPieLabel", "PIE Controls"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhysPieActivateBtn", "Activate"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPhysicalControlComponent* Comp = WeakComp.Get()) { Comp->Activate(false); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhysPieDeactivateBtn", "Deactivate"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPhysicalControlComponent* Comp = WeakComp.Get()) { Comp->Deactivate(); }
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhysPieResetBtn", "Reset Pose"))
					.OnClicked_Lambda([WeakComp]()
					{
						if (UUERLPhysicalControlComponent* Comp = WeakComp.Get()) { Comp->ResetPose(); }
						return FReply::Handled();
					})
				]
			];
	}
}
