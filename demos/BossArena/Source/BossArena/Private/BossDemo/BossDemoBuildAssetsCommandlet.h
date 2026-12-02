#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"

#include "BossDemoBuildAssetsCommandlet.generated.h"

/** Editor commandlet to build 10.0x PhantomX Boss assets and the BossArena demo map. */
UCLASS()
class UBossDemoBuildAssetsCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	explicit UBossDemoBuildAssetsCommandlet(const FObjectInitializer& ObjectInitializer);

	virtual int32 Main(const FString& Params) override;
};
