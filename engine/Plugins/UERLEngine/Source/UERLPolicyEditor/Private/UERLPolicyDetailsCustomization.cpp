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
#include "IPropertyUtilities.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UERLPhysicalControlComponent.h"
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
		TWeakObjectPtr<TComponent> WeakComponent, FString StatusHeader, FLinearColor StatusColor, bool bDeploymentReady)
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

	void BindRefreshOnPropertyChanged(IDetailLayoutBuilder& DetailBuilder, FName PropertyName)
	{
		TSharedRef<IPropertyHandle> Handle = DetailBuilder.GetProperty(PropertyName);
		if (Handle->IsValidHandle())
		{
			const TWeakPtr<IPropertyUtilities> WeakUtilities = DetailBuilder.GetPropertyUtilities();
			Handle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakUtilities]()
			{
				if (const TSharedPtr<IPropertyUtilities> Utilities = WeakUtilities.Pin())
				{
					Utilities->RequestForceRefresh();
				}
			}));
		}
	}

	void UseCentimetersPerSecond(IDetailLayoutBuilder& DetailBuilder, FName PropertyName)
	{
		DetailBuilder.GetProperty(PropertyName)->SetInstanceMetaData(TEXT("ForceUnits"), TEXT("cm/s"));
	}
}

// === FUERLPolicyAssetDetails ===

TSharedRef<IDetailCustomization> FUERLPolicyAssetDetails::MakeInstance()
{
	return MakeShared<FUERLPolicyAssetDetails>();
}

void FUERLPolicyAssetDetails::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder)
{
	WeakDetailBuilder = DetailBuilder;
	if (DetailBuilder.IsValid())
	{
		CustomizeDetails(*DetailBuilder);
	}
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

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, TargetMesh));
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxTurnRate));

	IDetailCategoryBuilder& StatusCategory = DetailBuilder.EditCategory(
		TEXT("Policy Status"),
		NSLOCTEXT("UERL", "PolicyStatusCategory", "Policy Status"),
		ECategoryPriority::Important);

	FString DeployError;
	const bool bDeployValid = WeakAsset->ValidateForDeployment(DeployError);
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
	FString PhysicsDetail;
	if (bDeployValid)
	{
		if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
		{
			PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakAsset, PhysicsDetail);
		}
	}

	FLinearColor BadgeColor = FLinearColor(0.15f, 0.75f, 0.35f);
	FString StatusText;
	if (!bDeployValid)
	{
		BadgeColor = FLinearColor(0.90f, 0.25f, 0.25f);
		StatusText = FString::Printf(TEXT("[ACTION REQUIRED] %s"), *DeployError);
	}
	else if (PhysicsTier != EUERLPhysicsCompatibilityTier::Ready)
	{
		BadgeColor = ColorForPhysicsTier(PhysicsTier);
		StatusText = FString::Printf(
			TEXT("[%s] %s (%s) — Project physics timing differs from training (%.1f ms). "
				"Non-blocking unless Strict Physics Timing Check is enabled."),
			FUERLPhysicsGateReport::TierToString(PhysicsTier),
			*WeakAsset->Overview.TaskId.ToString(),
			*WeakAsset->Overview.RobotId.ToString(),
			WeakAsset->Overview.TrainingPhysicsStepMs);
	}
	else
	{
		BadgeColor = FLinearColor(0.15f, 0.75f, 0.35f);
		StatusText = FString::Printf(
			TEXT("[READY] %s (%s) | TargetMesh validated & project physics matched."),
			*WeakAsset->Overview.TaskId.ToString(),
			*WeakAsset->Overview.RobotId.ToString());
	}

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
						.Text(NSLOCTEXT("UERL", "AutoMatchTargetMeshBtn", "Auto-Match TargetMesh"))
						.OnClicked_Lambda([WeakAsset, WeakBuilderCopy]()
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
						.Text(NSLOCTEXT("UERL", "ReimportPolicyBtn", "Reimport .uerlpol"))
						.OnClicked_Lambda([WeakAsset, WeakBuilderCopy]()
						{
							if (UUERLPolicyAsset* Asset = WeakAsset.Get())
							{
								const bool bOk = FReimportManager::Instance()->Reimport(Asset, false, true);
								NotifyDetailsAction(
									bOk ? TEXT("Reimported .uerlpol policy asset.") : TEXT("Failed to reimport .uerlpol policy asset."),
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
						.Text(NSLOCTEXT("UERL", "AssetFixPhysicsBtn", "Apply Recommended Physics Settings"))
						.Visibility(bShowFixPhysicsButton ? EVisibility::Visible : EVisibility::Collapsed)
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

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, DefaultBehavior));
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, InputMode));

	IDetailCategoryBuilder& BehaviorCategory = DetailBuilder.EditCategory(
		TEXT("Behavior"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString StatusHeader;
	FLinearColor StatusColor = FLinearColor(0.15f, 0.75f, 0.35f);
	bool bHasPhysicsIssues = false;
	bool bDeploymentReady = false;

	FString OrtError;
	const AActor* Owner = WeakComp->GetOwner();
	const bool bHasInvalidRoot = Owner && !Cast<USkeletalMeshComponent>(Owner->GetRootComponent());
	if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtError))
	{
		StatusHeader = FString::Printf(TEXT("[ERROR] %s"), *OrtError);
		StatusColor = FLinearColor(0.90f, 0.25f, 0.25f);
	}
	else if (bHasInvalidRoot)
	{
		StatusHeader = TEXT("[ERROR] Owner RootComponent must be a USkeletalMeshComponent (inherit AUERLRobotPawn or use UUERLPhysicalControlComponent for fixed-base actors).");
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
		else if (!WeakComp->DefaultBehavior->HasPlanarLocomotion()
			&& WeakComp->InputMode == EUERLRobotInputMode::StandardMovement)
		{
			StatusHeader = TEXT("[WARNING] Assigned policy uses custom channels instead of planar_locomotion. Switch InputMode to Manual or use UUERLPhysicalControlComponent.");
			StatusColor = FLinearColor(0.95f, 0.70f, 0.15f);
		}
		else
		{
			EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
			FString PhysicsDetail;
			if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
			{
				PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakComp->DefaultBehavior, PhysicsDetail);
			}
			bHasPhysicsIssues = (PhysicsTier != EUERLPhysicsCompatibilityTier::Ready);
			if (bHasPhysicsIssues)
			{
				StatusColor = ColorForPhysicsTier(PhysicsTier);
				StatusHeader = FString::Printf(
					TEXT("[%s] Deploy physics timing advisory for %s (non-blocking unless Strict Physics Timing Check is enabled)."),
					FUERLPhysicsGateReport::TierToString(PhysicsTier),
					*WeakComp->DefaultBehavior->Overview.TaskId.ToString());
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
				[
					MakeComponentStatusText(WeakComp, MoveTemp(StatusHeader), StatusColor, bDeploymentReady)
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
						.Text(NSLOCTEXT("UERL", "CompFixPhysicsBtn", "Apply Recommended Physics Settings"))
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

void FUERLPhysicalControlComponentDetails::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder)
{
	WeakDetailBuilder = DetailBuilder;
	if (DetailBuilder.IsValid())
	{
		CustomizeDetails(*DetailBuilder);
	}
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

	TWeakPtr<IDetailLayoutBuilder> WeakBuilderCopy = WeakDetailBuilder;
	BindRefreshOnPropertyChanged(DetailBuilder, GET_MEMBER_NAME_CHECKED(UUERLPhysicalControlComponent, PolicyAsset));

	IDetailCategoryBuilder& BehaviorCategory = DetailBuilder.EditCategory(
		TEXT("Behavior"),
		FText::GetEmpty(),
		ECategoryPriority::Important);

	FString StatusHeader;
	FLinearColor StatusColor = FLinearColor(0.15f, 0.75f, 0.35f);
	bool bHasPhysicsIssues = false;
	bool bDeploymentReady = false;

	FString OrtError;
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
			FString PhysicsDetail;
			if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
			{
				PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*EditorWorld, *WeakComp->PolicyAsset, PhysicsDetail);
			}
			bHasPhysicsIssues = (PhysicsTier != EUERLPhysicsCompatibilityTier::Ready);
			if (bHasPhysicsIssues)
			{
				StatusColor = ColorForPhysicsTier(PhysicsTier);
				StatusHeader = FString::Printf(
					TEXT("[%s] Deploy physics timing advisory for %s (non-blocking unless Strict Physics Timing Check is enabled)."),
					FUERLPhysicsGateReport::TierToString(PhysicsTier),
					*WeakComp->PolicyAsset->Overview.TaskId.ToString());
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
				[
					MakeComponentStatusText(WeakComp, MoveTemp(StatusHeader), StatusColor, bDeploymentReady)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 6.0f, 0.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhysControlFixPhysicsBtn", "Apply Recommended Physics Settings"))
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
