#pragma once

#include "Commandlets/Commandlet.h"
#include "UERLRobotImportCommandlet.generated.h"

/** Builds and checks native UE robot assets from the composed USD manifest. */
UCLASS()
class UUERLRobotImportCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UUERLRobotImportCommandlet();
	int32 Main(const FString& Params) override;
};
