#pragma once

#include "CoreMinimal.h"

namespace UERLRobot
{
	/** Explicit control law mode so pure-effort (kp=0, kd=0) never aliases passive joints. */
	enum class EUERLActuatorLawMode : uint8
	{
		Position,
		Effort,
		Passive,
	};

	/** Configure one scalar actuator in SI units for the unified control law. */
	struct FUERLActuatorLawConfig
	{
		/** Position stiffness gain in effort per position unit. */
		double Stiffness = 0.0;
		/** Velocity damping gain in effort per velocity unit. */
		double Damping = 0.0;
		/** Absolute effort clamp. */
		double EffortLimit = 0.0;
		/** Control mode determining how Target is interpreted. */
		EUERLActuatorLawMode Mode = EUERLActuatorLawMode::Position;
	};

	/**
	 * Compute one clamped effort from one indexed target and measured joint state.
	 *
	 * Position mode applies Stiffness * (Target - Position) - Damping * Velocity.
	 * Effort mode applies Target - Damping * Velocity (including pure torque when Damping == 0).
	 * Passive mode ignores Target and applies -Damping * Velocity.
	 */
	UERLROBOT_API double ComputeUnifiedActuatorEffort(
		const FUERLActuatorLawConfig& Config,
		double Target,
		double Position,
		double Velocity,
		double Feedforward = 0.0);
}
