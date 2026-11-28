#pragma once

#include "CoreMinimal.h"

class SLevelViewport;
class SWidget;

/**
 * Attaches a lightweight preflight warning banner to active Level Viewports whenever
 * the current level contains a UUERLRobotMovementComponent or UUERLPhysicalControlComponent and deployment prerequisites fail.
 * Completely inactive in commandlets, unattended runs, and levels without UERL components.
 */
class FUERLPolicyViewportOverlayController
{
public:
	void Startup();
	void Shutdown();

private:
	void AttachToActiveViewports();
	void DetachAllOverlays();
	void RefreshCachedStatusIfNeeded(bool bForce = false) const;
	EVisibility GetOverlayVisibility() const;
	FText GetOverlaySummaryText() const;
	bool HasFixablePhysicsIssues() const;
	FReply HandleApplyPhysicsClicked();
	FReply HandleHideSessionClicked();

	TArray<TPair<TWeakPtr<SLevelViewport>, TSharedPtr<SWidget>>> AttachedOverlays;
	FDelegateHandle PostEngineInitHandle;
	FDelegateHandle LevelEditorCreatedHandle;
	FDelegateHandle TabContentChangedHandle;
	bool bHiddenForSession = false;

	mutable double LastRefreshSeconds = -1.0;
	mutable TWeakObjectPtr<UWorld> LastEvaluatedWorld;
	mutable bool bCachedHasIssues = false;
	mutable bool bCachedHasPhysicsIssue = false;
	mutable FText CachedSummaryText;
};
