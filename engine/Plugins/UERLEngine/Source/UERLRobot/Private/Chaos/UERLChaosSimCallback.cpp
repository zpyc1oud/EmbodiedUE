#include "Chaos/UERLChaosSimCallback.h"

#include "Chaos/ChaosConstraintSettings.h"
#include "Chaos/ChaosEngineInterface.h"
#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/Collision/ParticleCollisions.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDJointConstraints.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/SimCallbackObject.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLActuatorLaw.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotKinematics.h"

#include <limits>

namespace
{
	constexpr float GroundSupportForceThresholdN = 1.0e-3f;
	constexpr double GroundSupportNormalCosThreshold = 0.5;

	struct FSimDriveActuator
	{
		int32 SlotIdx = 0;
		int32 FlatJointIndex = INDEX_NONE;
		Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
		FPhysicsActorHandle Child = nullptr;
		FPhysicsActorHandle Parent = nullptr;
		FTransform ChildRefFrame = FTransform::Identity;
		FTransform ParentRefFrame = FTransform::Identity;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		bool bTwist = false;
		double Stiffness = 0.0;
		double Damping = 0.0;
		double EffortLimit = 0.0;
		int32 FlatTargetIndex = INDEX_NONE;
	};

	struct FSimEffortActuator
	{
		int32 SlotIdx = 0;
		int32 FlatJointIndex = INDEX_NONE;
		FPhysicsActorHandle Child = nullptr;
		FPhysicsActorHandle Parent = nullptr;
		bool bParentSimulated = false;
		bool bPrismatic = false;
		FTransform ChildRefFrame = FTransform::Identity;
		FTransform ParentRefFrame = FTransform::Identity;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		UERLRobot::FUERLActuatorLawConfig Law;
		int32 FlatTargetIndex = INDEX_NONE;
	};

	struct FSimInput : public Chaos::FSimCallbackInput
	{
		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		int32 TargetsPerSlot = 0;
		int32 BaseSolverFrame = 0;
		double BaseSolverTime = 0.0;

		TArray<FPhysicsActorHandle> BodyProxies;
		TArray<Chaos::FUniqueIdx> FlatGroundUniqueIds;
		TArray<int32> SlotGroundOffsets;
		TArray<FVector> SlotGroundUps;
		TArray<uint8> SlotRequireGroundWhitelist;
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;

		TArray<float> Targets;
		TArray<float> SlotTorqueScales;
		TArray<int32> ResetSlotIndices;
		TArray<int32> InvalidatedSlotIndices;

		bool bTopologyUpdated = false;
		bool bSlotGroundUpsUpdated = false;
		bool bTargetsUpdated = false;
		bool bTorqueScalesUpdated = false;
		bool bUnregisterRequested = false;

		void Reset()
		{
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			TargetsPerSlot = 0;
			BaseSolverFrame = 0;
			BaseSolverTime = 0.0;
			BodyProxies.Reset();
			FlatGroundUniqueIds.Reset();
			SlotGroundOffsets.Reset();
			SlotGroundUps.Reset();
			SlotRequireGroundWhitelist.Reset();
			SlotIsolationModes.Reset();
			DriveActuators.Reset();
			EffortActuators.Reset();
			Targets.Reset();
			SlotTorqueScales.Reset();
			ResetSlotIndices.Reset();
			InvalidatedSlotIndices.Reset();
			bTopologyUpdated = false;
			bSlotGroundUpsUpdated = false;
			bTargetsUpdated = false;
			bTorqueScalesUpdated = false;
			bUnregisterRequested = false;
		}
	};

	struct FSimOutput : public Chaos::FSimCallbackOutput
	{
		int32 SolverFrame = 0;
		double SolverTime = 0.0;
		double StepDt = 0.0;
		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		TArray<FVector> BodyImpulses;
		TArray<uint8> bBodyGroundSupported;
		TArray<float> JointAppliedTorque;

		void Reset()
		{
			SolverFrame = 0;
			SolverTime = 0.0;
			StepDt = 0.0;
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			BodyImpulses.Reset();
			bBodyGroundSupported.Reset();
			JointAppliedTorque.Reset();
		}
	};

	Chaos::FPhysicsSolver* ResolveWorldSolver(UWorld* World)
	{
		FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
		return Scene ? Scene->GetSolver() : nullptr;
	}

	UERLRobot::FUERLActuatorLawConfig MakeActuatorLawConfig(const FUERLActuatorConfig& Actuator)
	{
		const UERLRobot::EUERLActuatorLawMode Mode = Actuator.TargetMode == TEXT("effort")
			? UERLRobot::EUERLActuatorLawMode::Effort
			: UERLRobot::EUERLActuatorLawMode::Position;
		return { Actuator.Stiffness, Actuator.Damping, Actuator.EffortLimit, Mode };
	}

	bool IsDynamicBody(const Chaos::FRigidBodyHandle_Internal& Body)
	{
		const Chaos::EObjectStateType State = Body.ObjectState();
		return State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping;
	}

	bool IsContactStateAccepted(EUERLCollisionIsolationMode Mode, Chaos::EObjectStateType OtherState)
	{
		if (Mode == EUERLCollisionIsolationMode::SlotIsolatedChannel)
		{
			return true;
		}
		return OtherState == Chaos::EObjectStateType::Static
			|| OtherState == Chaos::EObjectStateType::Kinematic;
	}

	void ApplyDriveParamsPT(
		Chaos::FPBDJointConstraintHandle& HandlePT,
		const FSimDriveActuator& Drive,
		float TorqueScale)
	{
		Chaos::FPBDJointSettings Settings = HandlePT.GetSettings();
		Settings.bAngularSLerpPositionDriveEnabled = false;
		Settings.bAngularSLerpVelocityDriveEnabled = false;
		Settings.AngularDriveForceMode = Chaos::EJointForceMode::Force;
		if (TorqueScale <= 0.0f)
		{
			Settings.bAngularTwistPositionDriveEnabled = false;
			Settings.bAngularSwingPositionDriveEnabled = false;
			Settings.bAngularTwistVelocityDriveEnabled = false;
			Settings.bAngularSwingVelocityDriveEnabled = false;
			Settings.AngularDriveStiffness = Chaos::FVec3(0.0);
			Settings.AngularDriveDamping = Chaos::FVec3(0.0);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(0.0);
		}
		else
		{
			Settings.bAngularTwistPositionDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingPositionDriveEnabled = !Drive.bTwist;
			Settings.bAngularTwistVelocityDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingVelocityDriveEnabled = !Drive.bTwist;
			const FUERLChaosAngularDriveGains Gains = ComputeUERLChaosAngularDriveGains(
				Drive.Stiffness, Drive.Damping, Drive.EffortLimit, TorqueScale);
			Settings.AngularDriveStiffness = Gains.StiffnessScale * Chaos::FVec3(Gains.StiffnessGT, Gains.StiffnessGT, Gains.StiffnessGT);
			Settings.AngularDriveDamping = Gains.DampingScale * Chaos::FVec3(Gains.DampingGT, Gains.DampingGT, Gains.DampingGT);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(Gains.MaxTorqueGT, Gains.MaxTorqueGT, Gains.MaxTorqueGT);
		}
		HandlePT.SetSettings(Settings);
	}

	float ComputeDriveAppliedTorquePT(
		const FSimDriveActuator& Drive,
		float Target,
		float TorqueScale)
	{
		if (TorqueScale <= 0.0f || !FMath::IsFinite(Target) || !Drive.Child || !Drive.Parent)
		{
			return 0.0f;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Drive.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Drive.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return 0.0f;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Drive.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Drive.ParentRefFrame, FTransform(Parent->R(), Parent->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Drive.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return 0.0f;
		}
		const float Position = static_cast<float>(MeasureGenericJointPosition(ChildFrame, ParentFrame, Drive.Coordinate));
		const float Velocity = static_cast<float>(FVector::DotProduct(Child->W() - Parent->W(), AxisWorld));
		const double Raw = Drive.Stiffness * (static_cast<double>(Target) - static_cast<double>(Position))
			- Drive.Damping * static_cast<double>(Velocity);
		const double Limit = FMath::Max(0.0, Drive.EffortLimit);
		double Effort = (Limit > 0.0) ? FMath::Clamp(Raw, -Limit, Limit) : Raw;
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		return static_cast<float>(Effort);
	}

	float ApplyEffortActuatorPT(
		const FSimEffortActuator& Actuator,
		float Target,
		float TorqueScale)
	{
		if (TorqueScale <= 0.0f || !Actuator.Child || !Actuator.Parent)
		{
			return 0.0f;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Actuator.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Actuator.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return 0.0f;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ParentRefFrame, FTransform(Parent->R(), Parent->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Actuator.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return 0.0f;
		}
		const float Position = static_cast<float>(MeasureGenericJointPosition(
			ChildFrame, ParentFrame, Actuator.Coordinate));
		const float Velocity = Actuator.bPrismatic
			? static_cast<float>(FVector::DotProduct(
				FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Child, ChildFrame.GetLocation())
				- FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Parent, ParentFrame.GetLocation()),
				AxisWorld) / 100.0)
			: static_cast<float>(FVector::DotProduct(Child->W() - Parent->W(), AxisWorld));
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(
			Actuator.Law, Target, Position, Velocity, 0.0);
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		const FVector Vector = AxisWorld * static_cast<float>(
			ConvertGenericJointEffortToChaos(Effort, Actuator.Coordinate));
		const bool bApplyParent = Actuator.bParentSimulated && IsDynamicBody(*Parent);
		if (Actuator.bPrismatic)
		{
			const FVector Anchor = (ChildFrame.GetLocation() + ParentFrame.GetLocation()) * 0.5;
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(Actuator.Child, Vector, Anchor, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(Actuator.Parent, -Vector, Anchor, true, false, true);
			}
		}
		else
		{
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Child, Vector, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Parent, -Vector, true, false, true);
			}
		}
		return static_cast<float>(Effort);
	}

	FVector ResolveSlotGroundUp(const FUERLChaosSlotCache& Slot)
	{
		const FVector Up = Slot.Frame.GroundRotation.RotateVector(FVector::UpVector).GetSafeNormal();
		return Up.IsNearlyZero() ? FVector::UpVector : Up;
	}

	bool SlotRequiresGroundWhitelist(const FUERLChaosSlotCache& Slot)
	{
		if (Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic)
		{
			return false;
		}
		if (Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::ExplicitBinding)
		{
			return true;
		}
		const bool bSharedWorld = Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld;
		return bSharedWorld && !Slot.TerrainQueryActors.IsEmpty();
	}

	void AccumulateBodyCollisionsPT(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& SlotParticles,
		TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds,
		EUERLCollisionIsolationMode Mode,
		const FVector& GroundUp,
		bool bRequireGroundWhitelist,
		double InvCmDt,
		FVector& OutNetImpulse,
		bool& bOutGroundSupported)
	{
		OutNetImpulse = FVector::ZeroVector;
		bOutGroundSupported = false;
		if (!Particle)
		{
			return;
		}
		Particle->ParticleCollisions().VisitConstCollisions(
			[&](const Chaos::FPBDCollisionConstraint& Constraint)
			{
				Chaos::FGeometryParticleHandle* P0 = Constraint.GetParticle0();
				Chaos::FGeometryParticleHandle* P1 = Constraint.GetParticle1();
				if (P0 != Particle && P1 != Particle)
				{
					return Chaos::ECollisionVisitorResult::Continue;
				}
				Chaos::FGeometryParticleHandle* Other = (P0 == Particle) ? P1 : P0;
				if (!Other || SlotParticles.Contains(Other)
					|| !IsContactStateAccepted(Mode, Other->ObjectState()))
				{
					return Chaos::ECollisionVisitorResult::Continue;
				}
				const double Sign = (P0 == Particle) ? 1.0 : -1.0;
				const Chaos::FVec3f& Imp = Constraint.AccumulatedImpulse;
				const FVector ImpVec(
					Sign * static_cast<double>(Imp.X),
					Sign * static_cast<double>(Imp.Y),
					Sign * static_cast<double>(Imp.Z));
				OutNetImpulse += ImpVec;
				const bool bPairIsGround = SlotGroundIds.Contains(Other->UniqueIdx());
				if (!bRequireGroundWhitelist || bPairIsGround)
				{
					const FVector PairForce = ImpVec * InvCmDt;
					const double PairForceMag = PairForce.Size();
					const double PairNormalForce = FVector::DotProduct(PairForce, GroundUp);
					if (PairNormalForce > static_cast<double>(GroundSupportForceThresholdN)
						&& PairForceMag > static_cast<double>(GroundSupportForceThresholdN)
						&& (PairNormalForce / PairForceMag) >= GroundSupportNormalCosThreshold)
					{
						bOutGroundSupported = true;
					}
				}
				return Chaos::ECollisionVisitorResult::Continue;
			});
	}

	class FUERLChaosSimCallback final
		: public Chaos::TSimCallbackObject<
			FSimInput,
			FSimOutput,
			Chaos::ESimCallbackOptions::Presimulate
				| Chaos::ESimCallbackOptions::PostSolve
				| Chaos::ESimCallbackOptions::ParticleUnregister>
	{
	public:
		virtual FName GetFNameForStatId() const override
		{
			const static FLazyName StaticName("UERLChaosSimCallback");
			return StaticName;
		}

	private:
		void InvalidateSlotPT(int32 SlotIdx)
		{
			if (SlotIdx < 0 || SlotIdx >= NumSlots)
			{
				return;
			}
			if (!SlotInvalidatedPT.IsValidIndex(SlotIdx))
			{
				SlotInvalidatedPT.SetNumZeroed(NumSlots);
			}
			if (SlotInvalidatedPT[SlotIdx] != 0)
			{
				return;
			}
			SlotInvalidatedPT[SlotIdx] = 1;
			const int32 BodyBase = SlotIdx * BodiesPerSlot;
			for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
			{
				const int32 FlatBody = BodyBase + BodyIdx;
				if (BodyProxies.IsValidIndex(FlatBody)) { BodyProxies[FlatBody] = nullptr; }
			}
			for (FSimDriveActuator& Drive : DriveActuators)
			{
				if (Drive.SlotIdx == SlotIdx)
				{
					Drive.JointProxy = nullptr;
					Drive.Child = nullptr;
					Drive.Parent = nullptr;
				}
			}
			for (FSimEffortActuator& Effort : EffortActuators)
			{
				if (Effort.SlotIdx == SlotIdx)
				{
					Effort.Child = nullptr;
					Effort.Parent = nullptr;
				}
			}
			const int32 JointBase = SlotIdx * JointsPerSlot;
			for (int32 JointIdx = 0; JointIdx < JointsPerSlot; ++JointIdx)
			{
				if (LatestJointTorques.IsValidIndex(JointBase + JointIdx))
				{
					LatestJointTorques[JointBase + JointIdx] = 0.0f;
				}
			}
		}

		void RetirePT()
		{
			bRetiredPT = true;
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			TargetsPerSlot = 0;
			BodyProxies.Reset();
			FlatGroundUniqueIds.Reset();
			SlotGroundOffsets.Reset();
			SlotGroundUps.Reset();
			SlotRequireGroundWhitelist.Reset();
			SlotIsolationModes.Reset();
			DriveActuators.Reset();
			EffortActuators.Reset();
			LastAppliedDriveTargets.Reset();
			Targets.Reset();
			SlotTorqueScales.Reset();
			LatestJointTorques.Reset();
			SlotInvalidatedPT.Reset();
			bDriveParamsDirty = false;
			bTargetsDirty = false;
		}

		void ConsumeInputPT(const FSimInput& Input)
		{
			if (Input.bUnregisterRequested)
			{
				RetirePT();
				return;
			}
			if (Input.bTopologyUpdated)
			{
				NumSlots = Input.NumSlots;
				BodiesPerSlot = Input.BodiesPerSlot;
				JointsPerSlot = Input.JointsPerSlot;
				TargetsPerSlot = Input.TargetsPerSlot;
				LatestJointTorques.SetNumZeroed(FMath::Max(0, NumSlots * JointsPerSlot));
				SlotInvalidatedPT.SetNumZeroed(FMath::Max(0, NumSlots));
				if (!bClockInitialized)
				{
					BaseSolverFrame = Input.BaseSolverFrame;
					BaseSolverTime = Input.BaseSolverTime;
					bClockInitialized = true;
				}
				BodyProxies = Input.BodyProxies;
				FlatGroundUniqueIds = Input.FlatGroundUniqueIds;
				SlotGroundOffsets = Input.SlotGroundOffsets;
				SlotGroundUps = Input.SlotGroundUps;
				SlotRequireGroundWhitelist = Input.SlotRequireGroundWhitelist;
				SlotIsolationModes = Input.SlotIsolationModes;
				DriveActuators = Input.DriveActuators;
				EffortActuators = Input.EffortActuators;
				LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), DriveActuators.Num());
				bDriveParamsDirty = true;
			}
			if (Input.bSlotGroundUpsUpdated && !Input.bTopologyUpdated)
			{
				SlotGroundUps = Input.SlotGroundUps;
			}
			if (!Input.InvalidatedSlotIndices.IsEmpty())
			{
				for (const int32 SlotIdx : Input.InvalidatedSlotIndices)
				{
					InvalidateSlotPT(SlotIdx);
				}
			}
			if (Input.bTorqueScalesUpdated || Input.bTopologyUpdated)
			{
				SlotTorqueScales = Input.SlotTorqueScales;
				for (float& Cached : LastAppliedDriveTargets)
				{
					Cached = std::numeric_limits<float>::quiet_NaN();
				}
				bDriveParamsDirty = true;
			}
			if (!Input.ResetSlotIndices.IsEmpty())
			{
				for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
				{
					if (Input.ResetSlotIndices.Contains(DriveActuators[DriveIdx].SlotIdx))
					{
						LastAppliedDriveTargets[DriveIdx] = std::numeric_limits<float>::quiet_NaN();
					}
				}
				bTargetsDirty = true;
			}
			if (Input.bTargetsUpdated || Input.bTopologyUpdated)
			{
				Targets = Input.Targets;
				bTargetsDirty = true;
			}
		}

		void ApplyDrivesPT()
		{
			bool bAllReady = true;
			for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
			{
				const FSimDriveActuator& Drive = DriveActuators[DriveIdx];
				if (SlotInvalidatedPT.IsValidIndex(Drive.SlotIdx) && SlotInvalidatedPT[Drive.SlotIdx] != 0)
				{
					continue;
				}
				Chaos::FPBDJointConstraintHandle* HandlePT = Drive.JointProxy ? Drive.JointProxy->GetHandle() : nullptr;
				if (!HandlePT)
				{
					bAllReady = false;
					continue;
				}
				const float TorqueScale = SlotTorqueScales.IsValidIndex(Drive.SlotIdx)
					? SlotTorqueScales[Drive.SlotIdx] : 1.0f;
				if (bDriveParamsDirty)
				{
					ApplyDriveParamsPT(*HandlePT, Drive, TorqueScale);
				}
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Drive.FlatTargetIndex))
				{
					const float Target = Targets[Drive.FlatTargetIndex];
					if (FMath::IsFinite(Target))
					{
						float& Cached = LastAppliedDriveTargets[DriveIdx];
						if (bDriveParamsDirty || bTargetsDirty || !FMath::IsFinite(Cached) || Cached != Target)
						{
							Cached = Target;
							HandlePT->SetAngularDrivePositionTarget(
								FQuat(GenericJointCoordinateAxis(Drive.Coordinate), Target));
							HandlePT->SetAngularDriveVelocityTarget(FVector::ZeroVector);
						}
						if (LatestJointTorques.IsValidIndex(Drive.FlatJointIndex))
						{
							LatestJointTorques[Drive.FlatJointIndex] = ComputeDriveAppliedTorquePT(
								Drive, Target, TorqueScale);
						}
					}
				}
			}
			if (bAllReady)
			{
				bDriveParamsDirty = false;
				bTargetsDirty = false;
			}
		}

		virtual void OnPreSimulate_Internal() override
		{
			if (const FSimInput* Input = GetConsumerInput_Internal())
			{
				ConsumeInputPT(*Input);
			}
			if (bRetiredPT)
			{
				return;
			}
			for (float& Torque : LatestJointTorques)
			{
				Torque = 0.0f;
			}
			ApplyDrivesPT();
			for (const FSimEffortActuator& Actuator : EffortActuators)
			{
				if (SlotInvalidatedPT.IsValidIndex(Actuator.SlotIdx) && SlotInvalidatedPT[Actuator.SlotIdx] != 0)
				{
					continue;
				}
				const float TorqueScale = SlotTorqueScales.IsValidIndex(Actuator.SlotIdx)
					? SlotTorqueScales[Actuator.SlotIdx] : 1.0f;
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Actuator.FlatTargetIndex))
				{
					const float Applied = ApplyEffortActuatorPT(
						Actuator, Targets[Actuator.FlatTargetIndex], TorqueScale);
					if (LatestJointTorques.IsValidIndex(Actuator.FlatJointIndex))
					{
						LatestJointTorques[Actuator.FlatJointIndex] = Applied;
					}
				}
			}
		}

		virtual void OnParticleUnregistered_Internal(
			TArray<TTuple<Chaos::FUniqueIdx, Chaos::FSingleParticlePhysicsProxy*>>& UnregisteredProxies) override
		{
			if (bRetiredPT || UnregisteredProxies.IsEmpty() || BodyProxies.IsEmpty() || BodiesPerSlot <= 0 || NumSlots <= 0)
			{
				return;
			}
			TSet<Chaos::FSingleParticlePhysicsProxy*> UnregSet;
			UnregSet.Reserve(UnregisteredProxies.Num());
			for (const auto& Entry : UnregisteredProxies)
			{
				if (Chaos::FSingleParticlePhysicsProxy* Proxy = Entry.Get<1>())
				{
					UnregSet.Add(Proxy);
				}
			}
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				if (SlotInvalidatedPT.IsValidIndex(SlotIdx) && SlotInvalidatedPT[SlotIdx] != 0)
				{
					continue;
				}
				const int32 SlotBase = SlotIdx * BodiesPerSlot;
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					if (BodyProxies.IsValidIndex(SlotBase + BodyIdx)
						&& BodyProxies[SlotBase + BodyIdx]
						&& UnregSet.Contains(BodyProxies[SlotBase + BodyIdx]))
					{
						InvalidateSlotPT(SlotIdx);
						break;
					}
				}
			}
		}

		virtual void OnPostSolve_Internal() override
		{
			if (bRetiredPT)
			{
				return;
			}
			const double StepDt = static_cast<double>(GetDeltaTime_Internal());
			if (!FMath::IsFinite(StepDt) || StepDt <= 0.0)
			{
				return;
			}
			CompletedSteps += 1;
			AccumulatedSolverTime += StepDt;

			int32 Frame = BaseSolverFrame + CompletedSteps;
			double SolverTime = BaseSolverTime + AccumulatedSolverTime;
			if (Chaos::FPhysicsSolver* PhysicsSolver = static_cast<Chaos::FPhysicsSolver*>(GetSolver()))
			{
				Frame = FMath::Max(PhysicsSolver->GetCurrentFrame(), Frame);
				SolverTime = FMath::Max(static_cast<double>(PhysicsSolver->GetSolverTime()), SolverTime);
			}

			FSimOutput& Output = GetProducerOutputData_Internal();
			Output.SolverFrame = Frame;
			Output.SolverTime = SolverTime;
			Output.StepDt = StepDt;
			Output.NumSlots = NumSlots;
			Output.BodiesPerSlot = BodiesPerSlot;
			Output.JointsPerSlot = JointsPerSlot;
			Output.JointAppliedTorque = LatestJointTorques;

			const int32 TotalBodies = NumSlots * BodiesPerSlot;
			Output.BodyImpulses.SetNumZeroed(TotalBodies);
			Output.bBodyGroundSupported.SetNumZeroed(TotalBodies);
			if (TotalBodies <= 0 || BodyProxies.Num() < TotalBodies)
			{
				return;
			}

			const double InvCmDt = 1.0 / (100.0 * StepDt);
			TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>> SlotParticles;
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				if (SlotInvalidatedPT.IsValidIndex(SlotIdx) && SlotInvalidatedPT[SlotIdx] != 0)
				{
					continue;
				}
				const int32 SlotBase = SlotIdx * BodiesPerSlot;
				const EUERLCollisionIsolationMode Mode = SlotIsolationModes.IsValidIndex(SlotIdx)
					? SlotIsolationModes[SlotIdx]
					: EUERLCollisionIsolationMode::SharedWorldGroup;
				const FVector GroundUp = SlotGroundUps.IsValidIndex(SlotIdx)
					? SlotGroundUps[SlotIdx]
					: FVector::UpVector;
				const bool bRequireGroundWhitelist = SlotRequireGroundWhitelist.IsValidIndex(SlotIdx)
					&& SlotRequireGroundWhitelist[SlotIdx] != 0;
				SlotParticles.Reset();
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					if (Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr)
					{
						SlotParticles.Add(Handle);
					}
				}
				TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds;
				if (SlotGroundOffsets.IsValidIndex(SlotIdx + 1))
				{
					const int32 GroundStart = SlotGroundOffsets[SlotIdx];
					const int32 GroundEnd = SlotGroundOffsets[SlotIdx + 1];
					if (GroundStart >= 0 && GroundEnd >= GroundStart && GroundEnd <= FlatGroundUniqueIds.Num())
					{
						SlotGroundIds = MakeArrayView(
							FlatGroundUniqueIds.GetData() + GroundStart,
							GroundEnd - GroundStart);
					}
				}
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr;
					Chaos::FPBDRigidParticleHandle* Rigid = Handle ? Handle->CastToRigidParticle() : nullptr;
					FVector NetImpulse = FVector::ZeroVector;
					bool bGroundSupported = false;
					AccumulateBodyCollisionsPT(
						Rigid,
						SlotParticles,
						SlotGroundIds,
						Mode,
						GroundUp,
						bRequireGroundWhitelist,
						InvCmDt,
						NetImpulse,
						bGroundSupported);
					Output.BodyImpulses[SlotBase + BodyIdx] = NetImpulse;
					Output.bBodyGroundSupported[SlotBase + BodyIdx] = bGroundSupported ? 1 : 0;
				}
			}
		}

		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		int32 TargetsPerSlot = 0;
		int32 BaseSolverFrame = 0;
		double BaseSolverTime = 0.0;
		bool bClockInitialized = false;
		int32 CompletedSteps = 0;
		double AccumulatedSolverTime = 0.0;

		TArray<FPhysicsActorHandle> BodyProxies;
		TArray<Chaos::FUniqueIdx> FlatGroundUniqueIds;
		TArray<int32> SlotGroundOffsets;
		TArray<FVector> SlotGroundUps;
		TArray<uint8> SlotRequireGroundWhitelist;
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;
		TArray<float> LastAppliedDriveTargets;
		TArray<float> Targets;
		TArray<float> SlotTorqueScales;
		TArray<float> LatestJointTorques;
		TArray<uint8> SlotInvalidatedPT;
		bool bDriveParamsDirty = false;
		bool bTargetsDirty = false;
		bool bRetiredPT = false;
	};

	double ResolveActuatorOverride(TConstArrayView<float> Overrides, int32 FlatIndex, double Fallback)
	{
		return Overrides.IsValidIndex(FlatIndex) ? static_cast<double>(Overrides[FlatIndex]) : Fallback;
	}

	Chaos::FJointConstraintPhysicsProxy* ResolveJointProxy(FConstraintInstance& Constraint)
	{
		const FPhysicsConstraintHandle& HandleRef = Constraint.ConstraintHandle;
		if (!HandleRef.IsValid() || !HandleRef.Constraint->IsType(Chaos::EConstraintType::JointConstraintType))
		{
			return nullptr;
		}
		Chaos::FJointConstraint* JointConstraint = static_cast<Chaos::FJointConstraint*>(HandleRef.Constraint);
		return JointConstraint ? JointConstraint->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
	}

	bool AppendSlotActuators(
		int32 SlotIdx,
		const FUERLCompiledRobotModel& Model,
		const FUERLChaosSlotCache& Slot,
		TArray<FSimDriveActuator>& OutDrives,
		TArray<FSimEffortActuator>& OutEfforts,
		FString& OutError)
	{
		const int32 TargetsPerSlot = Model.Actuators.Num();
		for (const FUERLActuatorConfig& Actuator : Model.Actuators)
		{
			const FUERLJointTopology* Joint = Model.Topology.Joints.IsValidIndex(Actuator.JointIndex)
				? &Model.Topology.Joints[Actuator.JointIndex] : nullptr;
			FConstraintInstance* Constraint = Joint && Slot.Constraints.IsValidIndex(Actuator.JointIndex)
				? Slot.Constraints[Actuator.JointIndex] : nullptr;
			if (!Constraint)
			{
				OutError = FString::Printf(
					TEXT("Chaos callback actuator '%s' on Slot %d has no runtime constraint"),
					*Actuator.JointName.ToString(), SlotIdx);
				return false;
			}
			const int32 FlatTargetIndex = SlotIdx * TargetsPerSlot + Actuator.Index;
			const int32 FlatJointIndex = SlotIdx * Model.JointsPerSlot + Actuator.JointIndex;
			const double EffStiffness = ResolveActuatorOverride(Model.ActuatorStiffness, FlatTargetIndex, Actuator.Stiffness);
			const double EffDamping = ResolveActuatorOverride(Model.ActuatorDamping, FlatTargetIndex, Actuator.Damping);
			const double EffLimit = ResolveActuatorOverride(Model.ActuatorEffortLimit, FlatTargetIndex, Actuator.EffortLimit);
			FBodyInstance* ChildBody = Slot.BodyInstances.IsValidIndex(Joint->ChildBodyIndex)
				? Slot.BodyInstances[Joint->ChildBodyIndex] : nullptr;
			FBodyInstance* ParentBody = Slot.BodyInstances.IsValidIndex(Joint->ParentBodyIndex)
				? Slot.BodyInstances[Joint->ParentBodyIndex] : nullptr;
			FPhysicsActorHandle ChildHandle = ChildBody ? ChildBody->GetPhysicsActorHandle() : nullptr;
			FPhysicsActorHandle ParentHandle = ParentBody ? ParentBody->GetPhysicsActorHandle() : nullptr;
			if (IsGenericRobotDriveActuator(Actuator))
			{
				Chaos::FJointConstraintPhysicsProxy* JointProxy = ResolveJointProxy(*Constraint);
				if (!JointProxy)
				{
					OutError = FString::Printf(
						TEXT("Chaos callback drive actuator '%s' on Slot %d has no Chaos joint proxy"),
						*Actuator.JointName.ToString(), SlotIdx);
					return false;
				}
				FSimDriveActuator& Drive = OutDrives.AddDefaulted_GetRef();
				Drive.SlotIdx = SlotIdx;
				Drive.FlatJointIndex = FlatJointIndex;
				Drive.JointProxy = JointProxy;
				Drive.Child = ChildHandle;
				Drive.Parent = ParentHandle;
				Drive.ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
				Drive.ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
				Drive.Coordinate = Joint->Coordinate;
				Drive.bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
				Drive.Stiffness = EffStiffness;
				Drive.Damping = EffDamping;
				Drive.EffortLimit = EffLimit;
				Drive.FlatTargetIndex = FlatTargetIndex;
				continue;
			}
			if (!ChildHandle || !ParentHandle)
			{
				OutError = FString::Printf(
					TEXT("Chaos callback effort actuator '%s' on Slot %d has no physics body handles"),
					*Actuator.JointName.ToString(), SlotIdx);
				return false;
			}
			FSimEffortActuator& Effort = OutEfforts.AddDefaulted_GetRef();
			Effort.SlotIdx = SlotIdx;
			Effort.FlatJointIndex = FlatJointIndex;
			Effort.Child = ChildHandle;
			Effort.Parent = ParentHandle;
			Effort.bParentSimulated = Model.Topology.BodyMotionTypes.IsValidIndex(Joint->ParentBodyIndex)
				&& Model.Topology.BodyMotionTypes[Joint->ParentBodyIndex] == EUERLBodyMotionType::Simulated;
			Effort.bPrismatic = Actuator.CoordinateType == TEXT("prismatic");
			Effort.ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
			Effort.ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
			Effort.Coordinate = Joint->Coordinate;
			Effort.Law = MakeActuatorLawConfig(Actuator);
			Effort.Law.Stiffness = EffStiffness;
			Effort.Law.Damping = EffDamping;
			Effort.Law.EffortLimit = EffLimit;
			Effort.FlatTargetIndex = FlatTargetIndex;
		}
		return true;
	}

}

class FUERLChaosSimCallbackHost::FImpl
{
public:
	TWeakObjectPtr<UWorld> World;
	FUERLChaosSimCallback* Callback = nullptr;

	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;
	int32 TargetsPerSlot = 0;

	mutable bool bHasCompletedClock = false;
	mutable FUERLSolverClockSnapshot CachedClock;
	mutable TArray<FVector> LatestImpulses;
	mutable TArray<uint8> LatestGroundSupported;
	mutable double LatestContactDt = 0.0;
	mutable TArray<float> LatestJointTorques;

	void ResetContactBuffers(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		const int32 Total = FMath::Max(0, InNumSlots * InBodiesPerSlot);
		LatestImpulses.SetNumZeroed(Total);
		LatestGroundSupported.SetNumZeroed(Total);
		LatestContactDt = 0.0;
		LatestJointTorques.SetNumZeroed(FMath::Max(0, InNumSlots * InJointsPerSlot));
	}

	bool PopulateTopologyInput(
		Chaos::FPhysicsSolver& Solver,
		const FUERLCompiledRobotModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		TConstArrayView<float> FlatTargets,
		TConstArrayView<float> FlatTorqueScales,
		FSimInput& Input,
		FString& OutError) const
	{
		const int32 TotalBodies = Model.NumSlots * Model.BodiesPerSlot;
		const int32 TargetsCount = Model.Actuators.Num();
		const int32 TotalTargets = Model.NumSlots * TargetsCount;
		Input.NumSlots = Model.NumSlots;
		Input.BodiesPerSlot = Model.BodiesPerSlot;
		Input.JointsPerSlot = Model.JointsPerSlot;
		Input.TargetsPerSlot = TargetsCount;
		Input.BaseSolverFrame = Solver.GetCurrentFrame();
		Input.BaseSolverTime = static_cast<double>(Solver.GetSolverTime());
		Input.BodyProxies.SetNumZeroed(TotalBodies);
		Input.FlatGroundUniqueIds.Reset();
		Input.SlotGroundOffsets.SetNum(Model.NumSlots + 1);
		Input.SlotGroundUps.SetNum(Model.NumSlots);
		Input.SlotRequireGroundWhitelist.SetNum(Model.NumSlots);
		Input.SlotIsolationModes.SetNum(Model.NumSlots);
		Input.DriveActuators.Reset();
		Input.EffortActuators.Reset();
		if (TotalTargets > 0 && FlatTargets.Num() >= TotalTargets)
		{
			Input.Targets.SetNumUninitialized(TotalTargets);
			FMemory::Memcpy(
				Input.Targets.GetData(),
				FlatTargets.GetData(),
				static_cast<SIZE_T>(TotalTargets) * sizeof(float));
		}
		else
		{
			Input.Targets.SetNumZeroed(TotalTargets);
		}
		Input.SlotTorqueScales.SetNum(Model.NumSlots);

		for (int32 SlotIdx = 0; SlotIdx < Model.NumSlots; ++SlotIdx)
		{
			const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
			Input.SlotGroundOffsets[SlotIdx] = Input.FlatGroundUniqueIds.Num();
			Input.SlotGroundUps[SlotIdx] = ResolveSlotGroundUp(Slot);
			Input.SlotRequireGroundWhitelist[SlotIdx] = SlotRequiresGroundWhitelist(Slot) ? 1 : 0;
			Input.SlotIsolationModes[SlotIdx] = Slot.CollisionIsolation.Mode;
			Input.SlotTorqueScales[SlotIdx] = FlatTorqueScales.IsValidIndex(SlotIdx) ? FlatTorqueScales[SlotIdx] : 1.0f;
			for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
			{
				FBodyInstance* Body = Slot.BodyInstances.IsValidIndex(BodyIdx) ? Slot.BodyInstances[BodyIdx] : nullptr;
				Input.BodyProxies[SlotIdx * Model.BodiesPerSlot + BodyIdx] =
					Body ? Body->GetPhysicsActorHandle() : nullptr;
			}
			for (const TWeakObjectPtr<UPrimitiveComponent>& WeakGround : Slot.PermittedContactGroundComponents)
			{
				UPrimitiveComponent* GroundComp = WeakGround.Get();
				FBodyInstance* GroundBody = GroundComp ? GroundComp->GetBodyInstance() : nullptr;
				if (FPhysicsActorHandle GroundHandle = GroundBody ? GroundBody->GetPhysicsActorHandle() : nullptr)
				{
					Input.FlatGroundUniqueIds.Add(GroundHandle->GetGameThreadAPI().UniqueIdx());
				}
			}
			if (!AppendSlotActuators(SlotIdx, Model, Slot, Input.DriveActuators, Input.EffortActuators, OutError))
			{
				return false;
			}
		}
		Input.SlotGroundOffsets[Model.NumSlots] = Input.FlatGroundUniqueIds.Num();

		Input.bTopologyUpdated = true;
		Input.bSlotGroundUpsUpdated = true;
		Input.bTargetsUpdated = true;
		Input.bTorqueScalesUpdated = true;
		return true;
	}

	void RecordLatestContactOutput(const FSimOutput& Output, int32 ExpectedTotal) const
	{
		if (ExpectedTotal <= 0
			|| Output.NumSlots != NumSlots
			|| Output.BodiesPerSlot != BodiesPerSlot
			|| Output.BodyImpulses.Num() != ExpectedTotal
			|| Output.StepDt <= 0.0)
		{
			return;
		}
		LatestContactDt = Output.StepDt;
		LatestImpulses = Output.BodyImpulses;
		if (Output.bBodyGroundSupported.Num() == ExpectedTotal)
		{
			LatestGroundSupported = Output.bBodyGroundSupported;
		}
		else
		{
			LatestGroundSupported.SetNumZeroed(ExpectedTotal);
		}
	}

	void DrainOutputs() const
	{
		if (!Callback || !World.IsValid())
		{
			return;
		}
		const int32 ExpectedTotal = NumSlots * BodiesPerSlot;
		while (Chaos::TSimCallbackOutputHandle<FSimOutput> Output = Callback->PopOutputData_External())
		{
			if (FMath::IsFinite(Output->SolverTime) && FMath::IsFinite(Output->StepDt))
			{
				if (!bHasCompletedClock || Output->SolverFrame >= CachedClock.Frame)
				{
					CachedClock.Frame = Output->SolverFrame;
					CachedClock.SolverTime = Output->SolverTime;
					CachedClock.LastDt = Output->StepDt;
					bHasCompletedClock = true;
				}
			}
			RecordLatestContactOutput(*Output, ExpectedTotal);
			const int32 ExpectedJoints = NumSlots * JointsPerSlot;
			if (ExpectedJoints > 0
				&& Output->JointsPerSlot == JointsPerSlot
				&& Output->JointAppliedTorque.Num() == ExpectedJoints)
			{
				LatestJointTorques = Output->JointAppliedTorque;
			}
		}
	}
};

FUERLChaosSimCallbackHost::FUERLChaosSimCallbackHost()
	: Impl(MakeUnique<FImpl>())
{
}

FUERLChaosSimCallbackHost::~FUERLChaosSimCallbackHost()
{
	Unregister();
}

bool FUERLChaosSimCallbackHost::Register(
	UWorld& World,
	const FUERLCompiledRobotModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	TConstArrayView<float> FlatTargets,
	TConstArrayView<float> FlatTorqueScales,
	FString& OutError)
{
	Unregister();
	Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("Chaos backend requires an active World Chaos solver");
		return false;
	}

	Impl->World = &World;
	Impl->NumSlots = Model.NumSlots;
	Impl->BodiesPerSlot = Model.BodiesPerSlot;
	Impl->JointsPerSlot = Model.JointsPerSlot;
	Impl->TargetsPerSlot = Model.Actuators.Num();
	Impl->bHasCompletedClock = false;
	Impl->CachedClock = FUERLSolverClockSnapshot();
	Impl->ResetContactBuffers(Model.NumSlots, Model.BodiesPerSlot, Model.JointsPerSlot);

	Impl->Callback = Solver->CreateAndRegisterSimCallbackObject_External<FUERLChaosSimCallback>();
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, FlatTargets, FlatTorqueScales, *Input, OutError))
	{
		Unregister();
		return false;
	}
	OutError.Reset();
	return true;
}

bool FUERLChaosSimCallbackHost::UpdateTopology(
	UWorld& World,
	const FUERLCompiledRobotModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	TConstArrayView<float> FlatTargets,
	TConstArrayView<float> FlatTorqueScales,
	FString& OutError)
{
	if (!IsRegistered())
	{
		return Register(World, Model, Slots, FlatTargets, FlatTorqueScales, OutError);
	}
	Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("Chaos backend UpdateTopology requires an active World Chaos solver");
		return false;
	}
	FSimInput Staged;
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, FlatTargets, FlatTorqueScales, Staged, OutError))
	{
		return false;
	}
	Impl->NumSlots = Model.NumSlots;
	Impl->BodiesPerSlot = Model.BodiesPerSlot;
	Impl->JointsPerSlot = Model.JointsPerSlot;
	Impl->TargetsPerSlot = Model.Actuators.Num();
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	*Input = MoveTemp(Staged);
	OutError.Reset();
	return true;
}

void FUERLChaosSimCallbackHost::Unregister()
{
	if (Impl && Impl->Callback)
	{
		if (Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(Impl->World.Get()))
		{
			if (FSimInput* Input = Impl->Callback->GetProducerInputData_External())
			{
				Input->bUnregisterRequested = true;
			}
			Solver->UnregisterAndFreeSimCallbackObject_External(Impl->Callback);
		}
		Impl->Callback = nullptr;
	}
	if (Impl)
	{
		Impl->World.Reset();
		Impl->NumSlots = 0;
		Impl->BodiesPerSlot = 0;
		Impl->JointsPerSlot = 0;
		Impl->TargetsPerSlot = 0;
		Impl->bHasCompletedClock = false;
		Impl->CachedClock = FUERLSolverClockSnapshot();
		Impl->ResetContactBuffers(0, 0, 0);
	}
}

bool FUERLChaosSimCallbackHost::IsRegistered() const
{
	return Impl && Impl->Callback != nullptr && Impl->World.IsValid();
}

void FUERLChaosSimCallbackHost::PublishTargets(TConstArrayView<float> FlatTargets)
{
	if (!IsRegistered())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	const int32 ExpectedTargets = Impl->NumSlots * Impl->TargetsPerSlot;
	if (ExpectedTargets > 0 && FlatTargets.Num() >= ExpectedTargets)
	{
		Input->Targets.SetNumUninitialized(ExpectedTargets);
		FMemory::Memcpy(
			Input->Targets.GetData(),
			FlatTargets.GetData(),
			static_cast<SIZE_T>(ExpectedTargets) * sizeof(float));
		Input->bTargetsUpdated = true;
	}
}

void FUERLChaosSimCallbackHost::PublishTorqueScales(TConstArrayView<float> SlotTorqueScales)
{
	if (!IsRegistered())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	Input->SlotTorqueScales.SetNum(Impl->NumSlots);
	for (int32 SlotIdx = 0; SlotIdx < Impl->NumSlots; ++SlotIdx)
	{
		Input->SlotTorqueScales[SlotIdx] = SlotTorqueScales.IsValidIndex(SlotIdx) ? SlotTorqueScales[SlotIdx] : 1.0f;
	}
	Input->bTorqueScalesUpdated = true;
}

void FUERLChaosSimCallbackHost::MarkSlotsReset(
	TConstArrayView<int32> ResetSlotIndices,
	TConstArrayView<FUERLChaosSlotCache> Slots)
{
	if (!IsRegistered() || ResetSlotIndices.IsEmpty())
	{
		return;
	}
	Impl->DrainOutputs();
	for (const int32 SlotIdx : ResetSlotIndices)
	{
		if (SlotIdx < 0 || SlotIdx >= Impl->NumSlots)
		{
			continue;
		}
		const int32 Base = SlotIdx * Impl->BodiesPerSlot;
		for (int32 BodyIdx = 0; BodyIdx < Impl->BodiesPerSlot; ++BodyIdx)
		{
			const int32 Off = Base + BodyIdx;
			if (Impl->LatestImpulses.IsValidIndex(Off))
			{
				Impl->LatestImpulses[Off] = FVector::ZeroVector;
				Impl->LatestGroundSupported[Off] = 0;
			}
		}
		const int32 JointBase = SlotIdx * Impl->JointsPerSlot;
		for (int32 JointIdx = 0; JointIdx < Impl->JointsPerSlot; ++JointIdx)
		{
			if (Impl->LatestJointTorques.IsValidIndex(JointBase + JointIdx))
			{
				Impl->LatestJointTorques[JointBase + JointIdx] = 0.0f;
			}
		}
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	for (const int32 SlotIdx : ResetSlotIndices)
	{
		Input->ResetSlotIndices.AddUnique(SlotIdx);
	}
	if (Slots.Num() == Impl->NumSlots)
	{
		Input->SlotGroundUps.SetNum(Impl->NumSlots);
		for (int32 SlotIdx = 0; SlotIdx < Impl->NumSlots; ++SlotIdx)
		{
			Input->SlotGroundUps[SlotIdx] = ResolveSlotGroundUp(Slots[SlotIdx]);
		}
		Input->bSlotGroundUpsUpdated = true;
	}
}

void FUERLChaosSimCallbackHost::InvalidateSlots(TConstArrayView<int32> InvalidatedSlotIndices)
{
	if (!IsRegistered() || InvalidatedSlotIndices.IsEmpty())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	for (const int32 SlotIdx : InvalidatedSlotIndices)
	{
		if (SlotIdx >= 0 && SlotIdx < Impl->NumSlots)
		{
			Input->InvalidatedSlotIndices.AddUnique(SlotIdx);
		}
	}
}

bool FUERLChaosSimCallbackHost::ReadCompletedClock(FUERLSolverClockSnapshot& OutClock) const
{
	if (!IsRegistered())
	{
		return false;
	}
	Impl->DrainOutputs();
	if (!Impl->bHasCompletedClock)
	{
		return false;
	}
	OutClock = Impl->CachedClock;
	return true;
}

void FUERLChaosSimCallbackHost::ReadLatestJointTorques(
	TConstArrayView<int32> SlotIndices,
	TArray<float>& OutJointAppliedTorque) const
{
	if (!IsRegistered() || Impl->JointsPerSlot <= 0)
	{
		return;
	}
	Impl->DrainOutputs();
	for (const int32 SlotIdx : SlotIndices)
	{
		if (SlotIdx < 0 || SlotIdx >= Impl->NumSlots)
		{
			continue;
		}
		const int32 Base = SlotIdx * Impl->JointsPerSlot;
		for (int32 JointIdx = 0; JointIdx < Impl->JointsPerSlot; ++JointIdx)
		{
			const int32 Off = Base + JointIdx;
			if (Impl->LatestJointTorques.IsValidIndex(Off) && OutJointAppliedTorque.IsValidIndex(Off))
			{
				OutJointAppliedTorque[Off] = Impl->LatestJointTorques[Off];
			}
		}
	}
}

bool FUERLChaosSimCallbackHost::ConsumeContacts(
	TConstArrayView<int32> SlotIndices,
	double FallbackStepSeconds,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	FUERLPhysicsContacts& OutContacts,
	FString& OutError)
{
	if (!IsRegistered())
	{
		OutError = TEXT("Chaos backend ReadBatchContacts has no registered solver callback");
		return false;
	}
	if (!FMath::IsFinite(FallbackStepSeconds) || FallbackStepSeconds <= 0.0)
	{
		OutError = TEXT("Chaos backend ReadBatchContacts requires a positive finite SolverStepSeconds");
		return false;
	}
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Slots.IsValidIndex(SlotIdx))
		{
			OutError = FString::Printf(TEXT("Chaos backend ReadBatchContacts invalid SlotIndex %d"), SlotIdx);
			return false;
		}
	}

	Impl->DrainOutputs();

	OutContacts.Resize(Impl->NumSlots, Impl->BodiesPerSlot);
	const double EffectiveDt = (Impl->LatestContactDt > 0.0) ? Impl->LatestContactDt : FallbackStepSeconds;
	const double InvCmDt = 1.0 / (100.0 * EffectiveDt);

	for (const int32 SlotIdx : SlotIndices)
	{
		OutContacts.ClearSlot(SlotIdx);
		for (int32 BodyIdx = 0; BodyIdx < Impl->BodiesPerSlot; ++BodyIdx)
		{
			const int32 Offset = OutContacts.BodyOffset(SlotIdx, BodyIdx);
			const FVector NetImpulse = Impl->LatestImpulses.IsValidIndex(Offset)
				? Impl->LatestImpulses[Offset] : FVector::ZeroVector;
			const bool bGroundSupported = Impl->LatestGroundSupported.IsValidIndex(Offset)
				&& Impl->LatestGroundSupported[Offset] != 0;
			OutContacts.NetForceNewtons[Offset] = NetImpulse * InvCmDt;
			OutContacts.bGroundSupported[Offset] = bGroundSupported ? 1 : 0;
		}
	}

	OutError.Reset();
	return true;
}
