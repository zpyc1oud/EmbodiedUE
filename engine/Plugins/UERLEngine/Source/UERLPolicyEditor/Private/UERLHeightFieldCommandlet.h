#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "UERLHeightFieldCommandlet.generated.h"

UCLASS()
class UERLPOLICYEDITOR_API UUERLHeightFieldCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UUERLHeightFieldCommandlet(const FObjectInitializer& ObjectInitializer);
	int32 Main(const FString& Params) override;
};
