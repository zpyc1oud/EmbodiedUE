#pragma once

#include "Commandlets/Commandlet.h"
#include "UERLPolicyVerifyCommandlet.generated.h"

/**
 * Headless commandlet running the repeatable physical behavior verification
 * (Stand / Forward / Turn / Stop or HoldDefaults) for a UUERLPolicyAsset.
 */
UCLASS()
class UUERLPolicyVerifyCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	explicit UUERLPolicyVerifyCommandlet(const FObjectInitializer& ObjectInitializer);

	virtual int32 Main(const FString& Params) override;
};
