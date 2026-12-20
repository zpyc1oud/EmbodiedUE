#pragma once

#include "CoreMinimal.h"

namespace UERLRobot
{
	enum class EUERLActuatorLawMode : uint8
	{
		Position,
		Effort,
		Passive,
	};

	struct FUERLActuatorLawConfig
	{
		double Stiffness = 0.0;
		double Damping = 0.0;
		double EffortLimit = 0.0;
		EUERLActuatorLawMode Mode = EUERLActuatorLawMode::Position;
	};

	UERLROBOT_API double ComputeUnifiedActuatorEffort(
		const FUERLActuatorLawConfig& Config,
		double Target,
		double Position,
		double Velocity,
		double Feedforward = 0.0);
}
