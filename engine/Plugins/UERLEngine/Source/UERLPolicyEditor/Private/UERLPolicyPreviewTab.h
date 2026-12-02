#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FAdvancedPreviewScene;
class FUERLBehaviorVerificationSession;
class SDockTab;
class FSpawnTabArgs;
class SUERLPolicyPreviewViewport;
class UUERLPolicyAsset;

/** Nomad tab controller for the live 3D UERL Policy Behavior Preview & Verification viewport. */
class FUERLPolicyPreviewTab
{
public:
	static const FName TabId;

	static void RegisterTabSpawner();
	static void UnregisterTabSpawner();
	static void OpenForAsset(UUERLPolicyAsset* Asset);

private:
	static TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& SpawnTabArgs);
	static TWeakPtr<class SUERLPolicyPreviewTab> ActiveTabWidget;
};

/** Interactive 3D preview + verification widget inside the UERLPolicyBehaviorPreview Nomad tab. */
class SUERLPolicyPreviewTab final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SUERLPolicyPreviewTab) {}
		SLATE_ARGUMENT(UUERLPolicyAsset*, InitialAsset)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SUERLPolicyPreviewTab() override;

	void SetPolicyAsset(UUERLPolicyAsset* InAsset);
	bool IsPlaying() const { return bPlaying; }
	FUERLBehaviorVerificationSession* GetSession() const { return Session.Get(); }

private:
	void RestartSession(int32 SinglePhaseIndex);
	FReply HandlePlayPauseClicked();
	FReply HandleRestartClicked();
	FReply HandlePhaseClicked(int32 PhaseIndex);
	FReply HandleRecordVerificationClicked();

	FText GetAssetLabelText() const;
	FText GetPlayPauseButtonText() const;
	FText GetTelemetryText() const;
	FText GetPhaseStatusText() const;
	EVisibility GetLocomotionPhaseButtonsVisibility() const;

	// Order matters: Session and ViewportWidget must tear down before PreviewScene.
	TUniquePtr<FAdvancedPreviewScene> PreviewScene;
	TSharedPtr<SUERLPolicyPreviewViewport> ViewportWidget;
	TUniquePtr<FUERLBehaviorVerificationSession> Session;

	TWeakObjectPtr<UUERLPolicyAsset> CurrentAsset;
	int32 SelectedSinglePhaseIndex = INDEX_NONE;
	bool bPlaying = true;
	FString LastStatusBanner;
};
