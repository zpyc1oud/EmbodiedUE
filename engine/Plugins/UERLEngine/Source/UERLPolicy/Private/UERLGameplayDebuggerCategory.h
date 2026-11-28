#pragma once

#include "CoreMinimal.h"

#if WITH_GAMEPLAY_DEBUGGER
#include "GameplayDebuggerCategory.h"

class AActor;
class APlayerController;

/**
 * Runtime GameplayDebugger category ("UERL") for inspecting live UUERLRobotMovementComponent
 * and UUERLPhysicalControlComponent telemetry, velocity vectors, feet anchors, and timing
 * in both Editor PIE and Development standalone builds.
 */
class FGameplayDebuggerCategory_UERL final : public FGameplayDebuggerCategory
{
public:
	FGameplayDebuggerCategory_UERL();

	static TSharedRef<FGameplayDebuggerCategory> MakeInstance();

	virtual void CollectData(APlayerController* OwnerPC, AActor* DebugActor) override;
	virtual void DrawData(APlayerController* OwnerPC, FGameplayDebuggerCanvasContext& CanvasContext) override;
};

#endif // WITH_GAMEPLAY_DEBUGGER
