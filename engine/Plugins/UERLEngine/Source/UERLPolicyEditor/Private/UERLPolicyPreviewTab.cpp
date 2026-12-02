#include "UERLPolicyPreviewTab.h"

#include "AdvancedPreviewScene.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Notifications/NotificationManager.h"
#include "PrimitiveDrawingUtils.h"
#include "SEditorViewport.h"
#include "Styling/AppStyle.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyEditorSubsystem.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

const FName FUERLPolicyPreviewTab::TabId(TEXT("UERLPolicyBehaviorPreview"));
TWeakPtr<SUERLPolicyPreviewTab> FUERLPolicyPreviewTab::ActiveTabWidget;

namespace
{
	const TCHAR* StateLabel(EUERLRobotState State)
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

	void ShowPreviewNotification(const FString& Message, bool bSuccess)
	{
		if (IsRunningCommandlet() || !FSlateApplication::IsInitialized())
		{
			return;
		}
		FNotificationInfo Info(FText::FromString(Message));
		Info.bFireAndForget = true;
		Info.ExpireDuration = 5.0f;
		if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
		}
	}
}

class FUERLPolicyPreviewViewportClient final : public FEditorViewportClient
{
public:
	FUERLPolicyPreviewViewportClient(
		FPreviewScene* InPreviewScene,
		const TWeakPtr<SEditorViewport>& InEditorViewport,
		SUERLPolicyPreviewTab* InOwnerTab)
		: FEditorViewportClient(nullptr, InPreviewScene, InEditorViewport)
		, OwnerTab(InOwnerTab)
	{
		SetViewLocation(FVector(-180.0, -140.0, 95.0));
		SetViewRotation(FRotator(-20.0f, 38.0f, 0.0f));
		SetLookAtLocation(FVector(0.0, 0.0, 25.0));
		SetRealtime(true);
		EngineShowFlags.SetGrid(true);
	}

	virtual void Tick(float DeltaSeconds) override
	{
		FEditorViewportClient::Tick(DeltaSeconds);
		if (!OwnerTab)
		{
			return;
		}
		FUERLBehaviorVerificationSession* Session = OwnerTab->GetSession();
		if (Session && OwnerTab->IsPlaying() && Session->IsInitialized() && !Session->IsFinished())
		{
			Session->Step(FMath::Min(DeltaSeconds, 0.033f));
		}
		if (Session)
		{
			if (const AActor* PreviewActor = Session->GetPreviewActor())
			{
				const FVector ActorLoc = PreviewActor->GetActorLocation();
				if (TrackedActor.Get() != PreviewActor || !bHasTrackedActorLoc)
				{
					TrackedActor = PreviewActor;
					LastTrackedActorLoc = ActorLoc;
					bHasTrackedActorLoc = true;
					SetLookAtLocation(FVector(ActorLoc.X, ActorLoc.Y, 25.0));
				}
				else if (OwnerTab->IsPlaying())
				{
					const FVector DeltaXY(ActorLoc.X - LastTrackedActorLoc.X, ActorLoc.Y - LastTrackedActorLoc.Y, 0.0);
					if (!DeltaXY.IsNearlyZero(1e-3))
					{
						SetViewLocation(GetViewLocation() + DeltaXY);
						SetLookAtLocation(GetLookAtLocation() + DeltaXY);
					}
					LastTrackedActorLoc = ActorLoc;
				}
			}
			else
			{
				TrackedActor.Reset();
				bHasTrackedActorLoc = false;
			}
		}
	}

	virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI) override
	{
		FEditorViewportClient::Draw(View, PDI);
		if (!PDI || !OwnerTab)
		{
			return;
		}
		FUERLBehaviorVerificationSession* Session = OwnerTab->GetSession();
		if (!Session || !Session->IsInitialized())
		{
			return;
		}
		const AUERLRobotPawn* Pawn = Session->GetRobotPawn();
		if (!Pawn || !Pawn->RobotMovement)
		{
			return;
		}

		const FVector ActorLoc = Pawn->GetActorLocation();
		const FVector FeetLoc = Pawn->RobotMovement->GetActorFeetLocation();
		if (FMath::IsFinite(FeetLoc.X) && FMath::IsFinite(FeetLoc.Y) && FMath::IsFinite(FeetLoc.Z))
		{
			DrawWireSphere(PDI, FeetLoc, FLinearColor(0.1f, 0.9f, 1.0f), 6.0, 12, SDPG_Foreground, 1.5f);
		}

		const FUERLLocomotionCommandUE TargetCmd = Pawn->RobotMovement->GetCurrentLocomotionCommandUE();
		const float YawRad = FMath::DegreesToRadians(Pawn->GetActorRotation().Yaw);
		const FVector ForwardDir(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0);
		const FVector RightDir(-ForwardDir.Y, ForwardDir.X, 0.0);
		const FVector TargetWorldVel = ForwardDir * TargetCmd.ForwardCmPerSec + RightDir * TargetCmd.StrafeCmPerSec;
		if (TargetWorldVel.Size() > 3.0)
		{
			const FVector Start = ActorLoc + FVector(0.0, 0.0, 26.0);
			const FMatrix ArrowTM = FRotationMatrix::MakeFromX(TargetWorldVel.GetSafeNormal()) * FTranslationMatrix(Start);
			DrawDirectionalArrow(
				PDI,
				ArrowTM,
				FLinearColor(1.0f, 0.85f, 0.1f),
				static_cast<float>(TargetWorldVel.Size()),
				10.0f,
				SDPG_Foreground,
				2.0f);
		}

		const FVector ActualPlanar(Pawn->RobotMovement->Velocity.X, Pawn->RobotMovement->Velocity.Y, 0.0);
		if (ActualPlanar.Size() > 3.0)
		{
			const FVector Start = ActorLoc + FVector(0.0, 0.0, 20.0);
			const FMatrix ArrowTM = FRotationMatrix::MakeFromX(ActualPlanar.GetSafeNormal()) * FTranslationMatrix(Start);
			DrawDirectionalArrow(
				PDI,
				ArrowTM,
				FLinearColor(0.2f, 0.95f, 0.35f),
				static_cast<float>(ActualPlanar.Size()),
				10.0f,
				SDPG_Foreground,
				2.0f);
		}
	}

private:
	SUERLPolicyPreviewTab* OwnerTab = nullptr;
	TWeakObjectPtr<const AActor> TrackedActor;
	FVector LastTrackedActorLoc = FVector::ZeroVector;
	bool bHasTrackedActorLoc = false;
};

class SUERLPolicyPreviewViewport final : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SUERLPolicyPreviewViewport) {}
		SLATE_ARGUMENT(FPreviewScene*, PreviewScene)
		SLATE_ARGUMENT(SUERLPolicyPreviewTab*, OwnerTab)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		PreviewScene = InArgs._PreviewScene;
		OwnerTab = InArgs._OwnerTab;
		SEditorViewport::Construct(SEditorViewport::FArguments());
	}

protected:
	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override
	{
		return MakeShared<FUERLPolicyPreviewViewportClient>(
			PreviewScene,
			SharedThis(this),
			OwnerTab);
	}

private:
	FPreviewScene* PreviewScene = nullptr;
	SUERLPolicyPreviewTab* OwnerTab = nullptr;
};

void FUERLPolicyPreviewTab::RegisterTabSpawner()
{
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
		TabId,
		FOnSpawnTab::CreateStatic(&FUERLPolicyPreviewTab::SpawnTab))
		.SetDisplayName(NSLOCTEXT("UERL", "PolicyPreviewTabTitle", "UERL Policy Behavior Preview"))
		.SetTooltipText(NSLOCTEXT("UERL", "PolicyPreviewTabTooltip", "Preview and verify a UERL policy asset through repeatable Stand / Forward / Turn / Stop phases."))
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Viewports"));
}

void FUERLPolicyPreviewTab::UnregisterTabSpawner()
{
	if (FSlateApplication::IsInitialized())
	{
		FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(TabId);
	}
	ActiveTabWidget.Reset();
}

void FUERLPolicyPreviewTab::OpenForAsset(UUERLPolicyAsset* Asset)
{
	if (TSharedPtr<SDockTab> Tab = FGlobalTabmanager::Get()->TryInvokeTab(TabId))
	{
		if (TSharedPtr<SUERLPolicyPreviewTab> Widget = ActiveTabWidget.Pin())
		{
			Widget->SetPolicyAsset(Asset);
		}
	}
}

TSharedRef<SDockTab> FUERLPolicyPreviewTab::SpawnTab(const FSpawnTabArgs& SpawnTabArgs)
{
	(void)SpawnTabArgs;
	TSharedRef<SUERLPolicyPreviewTab> Widget = SNew(SUERLPolicyPreviewTab);
	ActiveTabWidget = Widget;
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		[
			Widget
		];
}

void SUERLPolicyPreviewTab::Construct(const FArguments& InArgs)
{
	PreviewScene = MakeUnique<FAdvancedPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(true)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	PreviewScene->SetFloorVisibility(false, /*bDirect=*/true);
	if (UStaticMeshComponent* DefaultFloor = const_cast<UStaticMeshComponent*>(PreviewScene->GetFloorMeshComponent()))
	{
		DefaultFloor->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}

	Session = MakeUnique<FUERLBehaviorVerificationSession>();

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			.Padding(6.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 10.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &SUERLPolicyPreviewTab::GetAssetLabelText)
					.Font(FAppStyle::Get().GetFontStyle("BoldFont"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(this, &SUERLPolicyPreviewTab::GetPlayPauseButtonText)
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePlayPauseClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PreviewRestartBtn", "Restart"))
					.OnClicked(this, &SUERLPolicyPreviewTab::HandleRestartClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhaseAllBtn", "All Phases"))
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePhaseClicked, static_cast<int32>(INDEX_NONE))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhaseStandBtn", "Stand"))
					.Visibility(this, &SUERLPolicyPreviewTab::GetLocomotionPhaseButtonsVisibility)
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePhaseClicked, 0)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhaseForwardBtn", "Forward"))
					.Visibility(this, &SUERLPolicyPreviewTab::GetLocomotionPhaseButtonsVisibility)
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePhaseClicked, 1)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhaseTurnBtn", "Turn"))
					.Visibility(this, &SUERLPolicyPreviewTab::GetLocomotionPhaseButtonsVisibility)
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePhaseClicked, 2)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "PhaseStopBtn", "Stop"))
					.Visibility(this, &SUERLPolicyPreviewTab::GetLocomotionPhaseButtonsVisibility)
					.OnClicked(this, &SUERLPolicyPreviewTab::HandlePhaseClicked, 3)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.Text(NSLOCTEXT("UERL", "RecordCheckBtn", "Run & Record Check"))
					.OnClicked(this, &SUERLPolicyPreviewTab::HandleRecordVerificationClicked)
				]
			]
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(ViewportWidget, SUERLPolicyPreviewViewport)
			.PreviewScene(PreviewScene.Get())
			.OwnerTab(this)
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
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
					.Text(this, &SUERLPolicyPreviewTab::GetTelemetryText)
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 3.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &SUERLPolicyPreviewTab::GetPhaseStatusText)
					.AutoWrapText(true)
				]
			]
		]
	];

	if (InArgs._InitialAsset)
	{
		SetPolicyAsset(InArgs._InitialAsset);
	}
}

SUERLPolicyPreviewTab::~SUERLPolicyPreviewTab()
{
	if (Session)
	{
		Session->Shutdown();
		Session.Reset();
	}
	ViewportWidget.Reset();
	PreviewScene.Reset();
}

void SUERLPolicyPreviewTab::SetPolicyAsset(UUERLPolicyAsset* InAsset)
{
	CurrentAsset = InAsset;
	SelectedSinglePhaseIndex = INDEX_NONE;
	bPlaying = true;
	RestartSession(INDEX_NONE);
}

void SUERLPolicyPreviewTab::RestartSession(int32 SinglePhaseIndex)
{
	SelectedSinglePhaseIndex = SinglePhaseIndex;
	LastStatusBanner.Reset();
	if (!Session || !PreviewScene)
	{
		return;
	}
	UUERLPolicyAsset* Asset = CurrentAsset.Get();
	if (!Asset)
	{
		Session->Shutdown();
		LastStatusBanner = TEXT("Select a UERLPolicyAsset and click 'Open Behavior Preview' in its Details panel.");
		return;
	}
	FString Error;
	if (!Session->Start(*Asset, PreviewScene->GetWorld(), false, SinglePhaseIndex, Error))
	{
		LastStatusBanner = FString::Printf(TEXT("[FAILED TO START] %s"), *Error);
		bPlaying = false;
	}
	else
	{
		bPlaying = true;
	}
}

FReply SUERLPolicyPreviewTab::HandlePlayPauseClicked()
{
	bPlaying = !bPlaying;
	return FReply::Handled();
}

FReply SUERLPolicyPreviewTab::HandleRestartClicked()
{
	RestartSession(SelectedSinglePhaseIndex);
	return FReply::Handled();
}

FReply SUERLPolicyPreviewTab::HandlePhaseClicked(int32 PhaseIndex)
{
	RestartSession(PhaseIndex);
	return FReply::Handled();
}

FReply SUERLPolicyPreviewTab::HandleRecordVerificationClicked()
{
	UUERLPolicyAsset* Asset = CurrentAsset.Get();
	if (!Asset)
	{
		ShowPreviewNotification(TEXT("No policy asset loaded in Behavior Preview."), false);
		return FReply::Handled();
	}
	UUERLPolicyEditorSubsystem* Subsystem = GEditor
		? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
		: nullptr;
	if (!Subsystem)
	{
		return FReply::Handled();
	}

	FUERLBehaviorVerificationReport Report;
	if (Session && Session->IsInitialized() && Session->IsFinished() && SelectedSinglePhaseIndex == INDEX_NONE)
	{
		Report = Session->BuildReport();
		Subsystem->RecordBehaviorVerificationReport(*Asset, Report);
	}
	else
	{
		Report = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
	}
	const FUERLBehaviorVerificationReport* Latest = nullptr;
	const FUERLBehaviorVerificationReport* Previous = nullptr;
	Subsystem->GetVerificationStatus(*Asset, Latest, Previous);
	LastStatusBanner = Report.FormatMultilineSummary(Previous);
	ShowPreviewNotification(
		Report.Headline,
		Report.Status == EUERLBehaviorVerificationStatus::Passed);
	return FReply::Handled();
}

FText SUERLPolicyPreviewTab::GetAssetLabelText() const
{
	const UUERLPolicyAsset* Asset = CurrentAsset.Get();
	if (!Asset)
	{
		return NSLOCTEXT("UERL", "PreviewNoAsset", "Policy Preview: (none)");
	}
	return FText::FromString(FString::Printf(
		TEXT("Policy Preview: %s (%s)"),
		*Asset->GetName(),
		*Asset->Overview.TaskId.ToString()));
}

FText SUERLPolicyPreviewTab::GetPlayPauseButtonText() const
{
	return bPlaying
		? NSLOCTEXT("UERL", "PreviewPauseBtn", "Pause")
		: NSLOCTEXT("UERL", "PreviewPlayBtn", "Play");
}

FText SUERLPolicyPreviewTab::GetTelemetryText() const
{
	if (!Session || !Session->IsInitialized())
	{
		return FText::FromString(LastStatusBanner.IsEmpty()
			? TEXT("Preview idle. Open a valid UERLPolicyAsset to start live Chaos preview.")
			: LastStatusBanner);
	}
	const FUERLRobotTelemetry T = Session->GetLiveTelemetry();
	const FUERLBehaviorPhaseSpec Spec = Session->GetCurrentPhaseSpec();
	return FText::FromString(FString::Printf(
		TEXT("Phase: %s (%.1f / %.1f s)  |  State: %s  |  Target: Fwd %.0f cm/s, Yaw %.0f deg/s  |  Actual Speed: %.1f cm/s  |  Tilt: %.1f deg  |  Clearance: %.1f cm  |  Contacts: %d  |  Inference: %.2f ms"),
		*Spec.Name.ToString(),
		Session->GetCurrentPhaseElapsed(),
		Session->GetCurrentPhaseDuration(),
		StateLabel(T.State),
		Spec.TargetForwardCmPerSec,
		Spec.TargetYawRateDegPerSec,
		T.SpeedCmPerSec,
		T.TiltAngleDegrees,
		T.BodyClearanceCm,
		T.ActiveContactCount,
		T.InferenceTimeMs));
}

FText SUERLPolicyPreviewTab::GetPhaseStatusText() const
{
	if (!LastStatusBanner.IsEmpty())
	{
		return FText::FromString(LastStatusBanner);
	}
	if (!Session || !Session->IsInitialized())
	{
		return FText::GetEmpty();
	}
	if (Session->IsFinished())
	{
		const FUERLBehaviorVerificationReport Report = Session->BuildReport();
		return FText::FromString(Report.FormatMultilineSummary());
	}
	return NSLOCTEXT(
		"UERL",
		"PreviewArrowsLegend",
		"3D Markers: Yellow arrow = target velocity, Green arrow = actual velocity, Cyan sphere = feet anchor. Drag RMB/LMB to orbit.");
}

EVisibility SUERLPolicyPreviewTab::GetLocomotionPhaseButtonsVisibility() const
{
	const UUERLPolicyAsset* Asset = CurrentAsset.Get();
	return (Asset && Asset->HasPlanarLocomotion()) ? EVisibility::Visible : EVisibility::Collapsed;
}
