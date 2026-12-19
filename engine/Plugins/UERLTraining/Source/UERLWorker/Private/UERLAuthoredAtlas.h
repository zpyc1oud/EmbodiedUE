#pragma once
#include "UERLProvider.h"

namespace UERLAuthoredAtlas
{
	extern const FName EnvironmentId;
	TSharedRef<IUERLEnvironmentFactory> MakeFactory();
}
