#include "UERLActuatorLaw.h"

namespace UERLRobot
{
	double ComputeUnifiedActuatorEffort(
		const FUERLActuatorLawConfig& Config,
		double Target,
		double Position,
		double Velocity,
		double Feedforward)
	{
		double RawEffort = -Config.Damping * Velocity + Feedforward;
		if (Config.Mode == EUERLActuatorLawMode::Position)
		{
			RawEffort += Config.Stiffness * (Target - Position);
		}
		else if (Config.Mode == EUERLActuatorLawMode::Effort)
		{
			RawEffort += Target;
		}
		const double Limit = FMath::Max(0.0, Config.EffortLimit);
		return FMath::Clamp(RawEffort, -Limit, Limit);
	}
}
