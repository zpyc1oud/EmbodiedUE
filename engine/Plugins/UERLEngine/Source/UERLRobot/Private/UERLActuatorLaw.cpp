#include "UERLActuatorLaw.h"

namespace UERLRobot
{
	double ComputeUnifiedActuatorEffort(
		const FUERLActuatorLawConfig& Config,
		double Target,
		double Position,
		double Velocity)
	{
		double RawEffort = -Config.Damping * Velocity;
		if (Config.Mode == EUERLActuatorLawMode::Position)
		{
			RawEffort += Config.Stiffness * (Target - Position);
		}
		else if (Config.Mode == EUERLActuatorLawMode::Effort)
		{
			RawEffort += Target;
		}
		return FMath::Clamp(RawEffort, -Config.EffortLimit, Config.EffortLimit);
	}
}
