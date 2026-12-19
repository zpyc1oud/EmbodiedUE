#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS
class UWorld;
class FUERLBatchBinding;
struct FUERLBridgeRequest;
struct FUERLSlotContext;
bool CaptureUERLPhysicalFeedback(UWorld* World, const FUERLBridgeRequest& Request,
    const FUERLBatchBinding& Binding, const FUERLSlotContext* Slot, FString& OutError);
#endif
