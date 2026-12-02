#include "UERLPolicyViewportOverlay.h"

#include "Editor.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "LevelEditor.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "HAL/PlatformTime.h"
#include "Modules/ModuleManager.h"
#include "SLevelViewport.h"
#include "Styling/AppStyle.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLRobotMovementComponent.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	bool CanAttachEditorViewportOverlay()
	{
		return !IsRunningCommandlet()
			&& GIsEditor
			&& !FApp::IsUnattended()
			&& FSlateApplication::IsInitialized();
	}

	UWorld* GetActiveEditorOrPieWorld()
	{
		if (!GEditor)
		{
			return nullptr;
		}
		if (GEditor->PlayWorld)
		{
			return GEditor->PlayWorld;
		}
		return GEditor->GetEditorWorldContext().World();
	}

	bool CollectActiveWorldPolicyIssues(TArray<FString>& OutIssues, bool& bOutHasPhysicsIssue)
	{
		OutIssues.Reset();
		bOutHasPhysicsIssue = false;
		UWorld* World = GetActiveEditorOrPieWorld();
		if (!World)
		{
			return false;
		}

		bool bHasPolicyComponent = false;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TInlineComponentArray<UUERLRobotMovementComponent*> MoveComponents(*It);
			for (const UUERLRobotMovementComponent* Comp : MoveComponents)
			{
				if (!Comp)
				{
					continue;
				}
				bHasPolicyComponent = true;
				FUERLHostCompatibilityReport HostReport;
				if (!UERLPolicyEditorChecks::EvaluateMovementComponentHost(*Comp, HostReport))
				{
					OutIssues.Add(FString::Printf(
						TEXT("Actor '%s': %s %s"),
						*It->GetActorLabel(),
						*HostReport.Summary,
						*HostReport.Guidance));
				}
				if (!Comp->DefaultBehavior)
				{
					OutIssues.Add(FString::Printf(
						TEXT("Actor '%s' has a UERLRobotMovementComponent without a DefaultBehavior policy."),
						*It->GetActorLabel()));
				}
				else
				{
					FString AssetError;
					if (!Comp->DefaultBehavior->ValidateForDeployment(AssetError))
					{
						OutIssues.Add(FString::Printf(
							TEXT("Actor '%s' DefaultBehavior invalid: %s"),
							*It->GetActorLabel(),
							*AssetError));
					}
				}
			}
			TInlineComponentArray<UUERLPhysicalControlComponent*> ControlComponents(*It);
			for (const UUERLPhysicalControlComponent* Comp : ControlComponents)
			{
				if (!Comp)
				{
					continue;
				}
				bHasPolicyComponent = true;
				FUERLHostCompatibilityReport HostReport;
				if (!UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(*Comp, HostReport))
				{
					OutIssues.Add(FString::Printf(
						TEXT("Actor '%s': %s %s"),
						*It->GetActorLabel(),
						*HostReport.Summary,
						*HostReport.Guidance));
				}
				if (!Comp->PolicyAsset)
				{
					OutIssues.Add(FString::Printf(
						TEXT("Actor '%s' has a UERLPhysicalControlComponent without a PolicyAsset."),
						*It->GetActorLabel()));
				}
				else
				{
					FString AssetError;
					if (!Comp->PolicyAsset->ValidateForDeployment(AssetError))
					{
						OutIssues.Add(FString::Printf(
							TEXT("Actor '%s' PolicyAsset invalid: %s"),
							*It->GetActorLabel(),
							*AssetError));
					}
				}
			}
		}

		if (!bHasPolicyComponent)
		{
			return false;
		}

		FString OrtError;
		if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtError))
		{
			OutIssues.Add(OrtError);
		}

		TArray<FUERLProjectCheckIssue> PhysicsIssues;
		UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, PhysicsIssues);
		if (!PhysicsIssues.IsEmpty())
		{
			bOutHasPhysicsIssue = true;
			EUERLPhysicsCompatibilityTier WorstTier = EUERLPhysicsCompatibilityTier::Ready;
			for (const FUERLProjectCheckIssue& Issue : PhysicsIssues)
			{
				if (static_cast<uint8>(Issue.PhysicsTier) > static_cast<uint8>(WorstTier))
				{
					WorstTier = Issue.PhysicsTier;
				}
			}
			if (WorstTier == EUERLPhysicsCompatibilityTier::TimingWarning)
			{
				OutIssues.Add(TEXT("Physics timing warning: solver step exceeds training physics_dt slightly (policy will run; tune AsyncFixedTimeStepSize or Substepping for tighter parity)."));
			}
			else if (WorstTier == EUERLPhysicsCompatibilityTier::InstabilityRisk)
			{
				OutIssues.Add(TEXT("Physics instability risk: solver step is much larger than training physics_dt (policy will still run in non-strict mode, but consider tuning AsyncFixedTimeStepSize or Substepping)."));
			}
			else
			{
				OutIssues.Add(TEXT("Unsupported Chaos physics configuration for the policy artifact."));
			}
		}

		FString FoundBinary;
		FString PackagingMessage;
		if (!UERLPolicyEditorChecks::EvaluatePackagingReadiness(
			UERLPolicyEditorChecks::HasProjectCppGameTarget(),
			UERLPolicyEditorChecks::HasPrebuiltGameBinaries(FoundBinary),
			PackagingMessage))
		{
			OutIssues.Add(TEXT("Blueprint-only project: add a C++ class or run 'uerl deploy --init-cpp-target' before Win64 packaging."));
		}

		return !OutIssues.IsEmpty();
	}
}

void FUERLPolicyViewportOverlayController::Startup()
{
	if (!CanAttachEditorViewportOverlay())
	{
		return;
	}
	PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(
		this, &FUERLPolicyViewportOverlayController::AttachToActiveViewports);
	if (FModuleManager::Get().IsModuleLoaded(TEXT("LevelEditor")))
	{
		FLevelEditorModule& LevelEditor = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		LevelEditorCreatedHandle = LevelEditor.OnLevelEditorCreated().AddLambda(
			[this](TSharedPtr<ILevelEditor>)
			{
				AttachToActiveViewports();
			});
		TabContentChangedHandle = LevelEditor.OnTabContentChanged().AddRaw(
			this, &FUERLPolicyViewportOverlayController::AttachToActiveViewports);
		AttachToActiveViewports();
	}
}

void FUERLPolicyViewportOverlayController::Shutdown()
{
	if (PostEngineInitHandle.IsValid())
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();
	}
	if (FModuleManager::Get().IsModuleLoaded(TEXT("LevelEditor")))
	{
		FLevelEditorModule& LevelEditor = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		if (LevelEditorCreatedHandle.IsValid())
		{
			LevelEditor.OnLevelEditorCreated().Remove(LevelEditorCreatedHandle);
			LevelEditorCreatedHandle.Reset();
		}
		if (TabContentChangedHandle.IsValid())
		{
			LevelEditor.OnTabContentChanged().Remove(TabContentChangedHandle);
			TabContentChangedHandle.Reset();
		}
	}
	DetachAllOverlays();
}

void FUERLPolicyViewportOverlayController::AttachToActiveViewports()
{
	if (!CanAttachEditorViewportOverlay() || !FModuleManager::Get().IsModuleLoaded(TEXT("LevelEditor")))
	{
		return;
	}
	FLevelEditorModule& LevelEditor = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
	TSharedPtr<SLevelViewport> ActiveViewport = LevelEditor.GetFirstActiveLevelViewport();
	if (!ActiveViewport.IsValid())
	{
		return;
	}

	// Prune expired viewports and skip if already attached.
	AttachedOverlays.RemoveAll([](const TPair<TWeakPtr<SLevelViewport>, TSharedPtr<SWidget>>& Entry)
	{
		return !Entry.Key.IsValid();
	});
	for (const TPair<TWeakPtr<SLevelViewport>, TSharedPtr<SWidget>>& Entry : AttachedOverlays)
	{
		if (Entry.Key.Pin() == ActiveViewport)
		{
			return;
		}
	}

	TSharedRef<SWidget> OverlayWidget =
		SNew(SOverlay)
		.Visibility_Raw(this, &FUERLPolicyViewportOverlayController::GetOverlayVisibility)
		+ SOverlay::Slot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Top)
		.Padding(12.0f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.DarkGroupBorder"))
			.BorderBackgroundColor(FLinearColor(0.18f, 0.08f, 0.04f, 0.88f))
			.Padding(10.0f)
			[
				SNew(SBox)
				.MaxDesiredWidth(440.0f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(NSLOCTEXT("UERL", "ViewportPreflightTitle", "UERLEngine Preflight"))
						.ColorAndOpacity(FLinearColor(1.0f, 0.78f, 0.25f))
						.Font(FAppStyle::Get().GetFontStyle("BoldFont"))
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.0f, 4.0f, 0.0f, 6.0f)
					[
						SNew(STextBlock)
						.Text_Raw(this, &FUERLPolicyViewportOverlayController::GetOverlaySummaryText)
						.ColorAndOpacity(FLinearColor::White)
						.AutoWrapText(true)
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.Padding(0.0f, 0.0f, 6.0f, 0.0f)
						[
							SNew(SButton)
							.Text(NSLOCTEXT("UERL", "ApplyRecommendedPhysicsBtn", "Review & Apply Physics Settings..."))
							.Visibility_Lambda([this]()
							{
								return HasFixablePhysicsIssues() ? EVisibility::Visible : EVisibility::Collapsed;
							})
							.OnClicked_Raw(this, &FUERLPolicyViewportOverlayController::HandleApplyPhysicsClicked)
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							SNew(SButton)
							.Text(NSLOCTEXT("UERL", "HidePreflightSessionBtn", "Hide This Session"))
							.OnClicked_Raw(this, &FUERLPolicyViewportOverlayController::HandleHideSessionClicked)
						]
					]
				]
			]
		];

	ActiveViewport->AddOverlayWidget(OverlayWidget, 100);
	AttachedOverlays.Emplace(ActiveViewport, OverlayWidget);
}

void FUERLPolicyViewportOverlayController::DetachAllOverlays()
{
	if (FSlateApplication::IsInitialized())
	{
		for (const TPair<TWeakPtr<SLevelViewport>, TSharedPtr<SWidget>>& Entry : AttachedOverlays)
		{
			if (TSharedPtr<SLevelViewport> Viewport = Entry.Key.Pin())
			{
				if (Entry.Value.IsValid())
				{
					Viewport->RemoveOverlayWidget(Entry.Value.ToSharedRef());
				}
			}
		}
	}
	AttachedOverlays.Reset();
}

void FUERLPolicyViewportOverlayController::RefreshCachedStatusIfNeeded(bool bForce) const
{
	UWorld* ActiveWorld = GetActiveEditorOrPieWorld();
	const double Now = FPlatformTime::Seconds();
	constexpr double RefreshIntervalSeconds = 1.0;
	if (!bForce
		&& LastRefreshSeconds >= 0.0
		&& (Now - LastRefreshSeconds) < RefreshIntervalSeconds
		&& LastEvaluatedWorld.Get() == ActiveWorld)
	{
		return;
	}
	LastRefreshSeconds = Now;
	LastEvaluatedWorld = ActiveWorld;
	TArray<FString> Issues;
	bCachedHasPhysicsIssue = false;
	bCachedHasIssues = CollectActiveWorldPolicyIssues(Issues, bCachedHasPhysicsIssue);
	CachedSummaryText = bCachedHasIssues
		? FText::FromString(FString::Join(Issues, TEXT("\n")))
		: FText::GetEmpty();
}

EVisibility FUERLPolicyViewportOverlayController::GetOverlayVisibility() const
{
	if (bHiddenForSession)
	{
		return EVisibility::Collapsed;
	}
	RefreshCachedStatusIfNeeded();
	return bCachedHasIssues
		? EVisibility::SelfHitTestInvisible
		: EVisibility::Collapsed;
}

FText FUERLPolicyViewportOverlayController::GetOverlaySummaryText() const
{
	RefreshCachedStatusIfNeeded();
	return CachedSummaryText;
}

bool FUERLPolicyViewportOverlayController::HasFixablePhysicsIssues() const
{
	RefreshCachedStatusIfNeeded();
	return bCachedHasPhysicsIssue;
}

FReply FUERLPolicyViewportOverlayController::HandleApplyPhysicsClicked()
{
	FString Summary;
	const bool bOk = UERLPolicyEditorChecks::ConfirmAndApplyRecommendedDeployPhysicsSettings(nullptr, Summary);
	RefreshCachedStatusIfNeeded(/*bForce=*/true);
	FNotificationInfo Info(FText::FromString(Summary));
	Info.bFireAndForget = true;
	Info.ExpireDuration = 5.0f;
	if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
	{
		Item->SetCompletionState(bOk ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
	}
	return FReply::Handled();
}

FReply FUERLPolicyViewportOverlayController::HandleHideSessionClicked()
{
	bHiddenForSession = true;
	return FReply::Handled();
}
