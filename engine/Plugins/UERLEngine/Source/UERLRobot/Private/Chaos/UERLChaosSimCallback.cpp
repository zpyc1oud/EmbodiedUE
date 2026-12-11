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
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;

		TArray<float> Targets;
		TArray<float> SlotTorqueScales;
		TArray<int32> ResetSlotIndices;

		bool bTopologyUpdated = false;
		bool bTargetsUpdated = false;
		bool bTorqueScalesUpdated = false;

		void Reset()
		{
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			TargetsPerSlot = 0;
			BaseSolverFrame = 0;
			BaseSolverTime = 0.0;
			BodyProxies.Reset();
			SlotIsolationModes.Reset();
			DriveActuators.Reset();
			EffortActuators.Reset();
			Targets.Reset();
			SlotTorqueScales.Reset();
			ResetSlotIndices.Reset();
			bTopologyUpdated = false;
			bTargetsUpdated = false;
			bTorqueScalesUpdated = false;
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
		TArray<uint8> bBodyAnyContact;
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
			bBodyAnyContact.Reset();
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
			const double StiffnessScale = Chaos::ConstraintSettings::AngularDriveStiffnessScale();
			const double DampingScale = Chaos::ConstraintSettings::AngularDriveDampingScale();
			const double Scale = (TorqueScale == 1.0f) ? 1.0 : static_cast<double>(TorqueScale);
			const float StiffnessGT = static_cast<float>((Drive.Stiffness * Scale) * 10000.0 / StiffnessScale);
			const float DampingGT = static_cast<float>((Drive.Damping * Scale) * 10000.0 / DampingScale);
			const float MaxTorqueGT = static_cast<float>((Drive.EffortLimit * Scale) * 10000.0);
			Settings.AngularDriveStiffness = StiffnessScale * Chaos::FVec3(StiffnessGT, StiffnessGT, StiffnessGT);
			Settings.AngularDriveDamping = DampingScale * Chaos::FVec3(DampingGT, DampingGT, DampingGT);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(MaxTorqueGT, MaxTorqueGT, MaxTorqueGT);
		}
		HandlePT.SetSettings(Settings);
	}

	float ComputeDriveAppliedTorquePT(const FSimDriveActuator& Drive, float Target, float TorqueScale)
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
		const UERLRobot::FUERLActuatorLawConfig Law{
			Drive.Stiffness, Drive.Damping, Drive.EffortLimit, UERLRobot::EUERLActuatorLawMode::Position
		};
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(Law, Target, Position, Velocity);
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		return static_cast<float>(Effort);
	}

	float ApplyEffortActuatorPT(const FSimEffortActuator& Actuator, float Target, float TorqueScale)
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
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(Actuator.Law, Target, Position, Velocity);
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

	bool AccumulateBodyCollisionsPT(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& SlotParticles,
		EUERLCollisionIsolationMode Mode,
		FVector& OutNetImpulse)
	{
		OutNetImpulse = FVector::ZeroVector;
		if (!Particle)
		{
			return false;
		}
		bool bAnyValidContact = false;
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
				OutNetImpulse += FVector(
					Sign * static_cast<double>(Imp.X),
					Sign * static_cast<double>(Imp.Y),
					Sign * static_cast<double>(Imp.Z));
				bAnyValidContact = true;
				return Chaos::ECollisionVisitorResult::Continue;
			});
		return bAnyValidContact;
	}

	class FUERLChaosSimCallback final
		: public Chaos::TSimCallbackObject<
			FSimInput,
			FSimOutput,
			Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PostSolve>
	{
	public:
		virtual FName GetFNameForStatId() const override
		{
			const static FLazyName StaticName("UERLChaosSimCallback");
			return StaticName;
		}

	private:
		void ConsumeInputPT(const FSimInput& Input)
		{
			if (Input.bTopologyUpdated)
			{
				NumSlots = Input.NumSlots;
				BodiesPerSlot = Input.BodiesPerSlot;
				JointsPerSlot = Input.JointsPerSlot;
				TargetsPerSlot = Input.TargetsPerSlot;
				LatestJointTorques.SetNumZeroed(FMath::Max(0, NumSlots * JointsPerSlot));
				if (!bClockInitialized)
				{
					BaseSolverFrame = Input.BaseSolverFrame;
					BaseSolverTime = Input.BaseSolverTime;
					bClockInitialized = true;
				}
				BodyProxies = Input.BodyProxies;
				SlotIsolationModes = Input.SlotIsolationModes;
				DriveActuators = Input.DriveActuators;
				EffortActuators = Input.EffortActuators;
				LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), DriveActuators.Num());
				bDriveParamsDirty = true;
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
			if (Input.bTargetsUpdated || Input.bTopologyUpdated)
			{
				Targets = Input.Targets;
				bTargetsDirty = true;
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
		}

		void ApplyDrivesPT()
		{
			bool bAllReady = true;
			for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
			{
				const FSimDriveActuator& Drive = DriveActuators[DriveIdx];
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
						}
						if (LatestJointTorques.IsValidIndex(Drive.FlatJointIndex))
						{
							LatestJointTorques[Drive.FlatJointIndex] = ComputeDriveAppliedTorquePT(Drive, Target, TorqueScale);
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
			for (float& Torque : LatestJointTorques)
			{
				Torque = 0.0f;
			}
			ApplyDrivesPT();
			for (const FSimEffortActuator& Actuator : EffortActuators)
			{
				const float TorqueScale = SlotTorqueScales.IsValidIndex(Actuator.SlotIdx)
					? SlotTorqueScales[Actuator.SlotIdx] : 1.0f;
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Actuator.FlatTargetIndex))
				{
					const float Applied = ApplyEffortActuatorPT(Actuator, Targets[Actuator.FlatTargetIndex], TorqueScale);
					if (LatestJointTorques.IsValidIndex(Actuator.FlatJointIndex))
					{
						LatestJointTorques[Actuator.FlatJointIndex] = Applied;
					}
				}
			}
		}

		virtual void OnPostSolve_Internal() override
		{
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
			Output.bBodyAnyContact.SetNumZeroed(TotalBodies);
			if (TotalBodies <= 0 || BodyProxies.Num() < TotalBodies)
			{
				return;
			}

			TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>> SlotParticles;
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				const int32 SlotBase = SlotIdx * BodiesPerSlot;
				const EUERLCollisionIsolationMode Mode = SlotIsolationModes.IsValidIndex(SlotIdx)
					? SlotIsolationModes[SlotIdx]
					: EUERLCollisionIsolationMode::SharedWorldGroup;
				SlotParticles.Reset();
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					if (Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr)
					{
						SlotParticles.Add(Handle);
					}
				}
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr;
					Chaos::FPBDRigidParticleHandle* Rigid = Handle ? Handle->CastToRigidParticle() : nullptr;
					FVector NetImpulse = FVector::ZeroVector;
					const bool bAnyContact = AccumulateBodyCollisionsPT(Rigid, SlotParticles, Mode, NetImpulse);
					Output.BodyImpulses[SlotBase + BodyIdx] = NetImpulse;
					Output.bBodyAnyContact[SlotBase + BodyIdx] = bAnyContact ? 1 : 0;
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
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;
		TArray<float> LastAppliedDriveTargets;
		TArray<float> Targets;
		TArray<float> SlotTorqueScales;
		TArray<float> LatestJointTorques;
		bool bDriveParamsDirty = false;
		bool bTargetsDirty = false;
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
		const FUERLPhysicsModel& Model,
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

	void WriteBodyContactEntry(
		const FVector& NetImpulse,
		bool bAnyContact,
		double InvCmDt,
		const FVector& GroundUp,
		int32 Offset,
		FUERLPhysicsContacts& OutContacts)
	{
		const FVector NetForce = NetImpulse * InvCmDt;
		const float ForceMag = static_cast<float>(NetForce.Size());
		const FVector WeightedNormal = (ForceMag > GroundSupportForceThresholdN)
			? (NetForce / static_cast<double>(ForceMag))
			: FVector::ZeroVector;
		const float NormalForce = static_cast<float>(FVector::DotProduct(NetForce, GroundUp));
		const bool bInContact = bAnyContact || ForceMag > GroundSupportForceThresholdN;
		const bool bSupported = NormalForce > GroundSupportForceThresholdN
			&& FVector::DotProduct(WeightedNormal, GroundUp) >= GroundSupportNormalCosThreshold;

		OutContacts.NetForceNewtons[Offset] = NetForce;
		OutContacts.NormalForceNewtons[Offset] = FMath::Max(0.0f, NormalForce);
		OutContacts.ContactNormal[Offset] = WeightedNormal;
		OutContacts.bInContact[Offset] = bInContact ? 1 : 0;
		OutContacts.bGroundSupported[Offset] = bSupported ? 1 : 0;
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

	// Mutable GT cache drained by either ReadCompletedClock or ConsumeContacts.
	mutable bool bHasCompletedClock = false;
	mutable FUERLSolverClockSnapshot CachedClock;
	mutable TArray<FVector> PendingImpulses;
	mutable TArray<uint8> PendingAnyContact;
	mutable double PendingContactDt = 0.0;
	mutable TArray<FVector> LatestImpulses;
	mutable TArray<uint8> LatestAnyContact;
	mutable double LatestContactDt = 0.0;
	mutable TArray<float> LatestJointTorques;

	void ResetContactBuffers(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		const int32 Total = FMath::Max(0, InNumSlots * InBodiesPerSlot);
		PendingImpulses.SetNumZeroed(Total);
		PendingAnyContact.SetNumZeroed(Total);
		PendingContactDt = 0.0;
		LatestImpulses.SetNumZeroed(Total);
		LatestAnyContact.SetNumZeroed(Total);
		LatestContactDt = 0.0;
		LatestJointTorques.SetNumZeroed(FMath::Max(0, InNumSlots * InJointsPerSlot));
	}

	bool PopulateTopologyInput(
		Chaos::FPhysicsSolver& Solver,
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		FSimInput& Input,
		FString& OutError) const
	{
		const int32 TotalBodies = Model.NumSlots * Model.BodiesPerSlot;
		const int32 TargetsCount = Model.Actuators.Num();
		Input.NumSlots = Model.NumSlots;
		Input.BodiesPerSlot = Model.BodiesPerSlot;
		Input.JointsPerSlot = Model.JointsPerSlot;
		Input.TargetsPerSlot = TargetsCount;
		Input.BaseSolverFrame = Solver.GetCurrentFrame();
		Input.BaseSolverTime = static_cast<double>(Solver.GetSolverTime());
		Input.BodyProxies.SetNumZeroed(TotalBodies);
		Input.SlotIsolationModes.SetNum(Model.NumSlots);
		Input.DriveActuators.Reset();
		Input.EffortActuators.Reset();
		Input.Targets.SetNumZeroed(Model.NumSlots * TargetsCount);
		Input.SlotTorqueScales.SetNum(Model.NumSlots);

		for (int32 SlotIdx = 0; SlotIdx < Model.NumSlots; ++SlotIdx)
		{
			const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
			Input.SlotIsolationModes[SlotIdx] = Slot.CollisionIsolation.Mode;
			Input.SlotTorqueScales[SlotIdx] = Slot.TorqueScale;
			for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
			{
				FBodyInstance* Body = Slot.BodyInstances.IsValidIndex(BodyIdx) ? Slot.BodyInstances[BodyIdx] : nullptr;
				Input.BodyProxies[SlotIdx * Model.BodiesPerSlot + BodyIdx] =
					Body ? Body->GetPhysicsActorHandle() : nullptr;
			}
			if (TargetsCount > 0 && Slot.CachedTargets.Num() >= TargetsCount)
			{
				FMemory::Memcpy(
					Input.Targets.GetData() + SlotIdx * TargetsCount,
					Slot.CachedTargets.GetData(),
					static_cast<SIZE_T>(TargetsCount) * sizeof(float));
			}
			if (!AppendSlotActuators(SlotIdx, Model, Slot, Input.DriveActuators, Input.EffortActuators, OutError))
			{
				return false;
			}
		}

		Input.bTopologyUpdated = true;
		Input.bTargetsUpdated = true;
		Input.bTorqueScalesUpdated = true;
		return true;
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
			if (ExpectedTotal > 0
				&& Output->NumSlots == NumSlots
				&& Output->BodiesPerSlot == BodiesPerSlot
				&& Output->BodyImpulses.Num() == ExpectedTotal
				&& Output->bBodyAnyContact.Num() == ExpectedTotal
				&& Output->StepDt > 0.0)
			{
				PendingContactDt += Output->StepDt;
				for (int32 Idx = 0; Idx < ExpectedTotal; ++Idx)
				{
					PendingImpulses[Idx] += Output->BodyImpulses[Idx];
					PendingAnyContact[Idx] |= Output->bBodyAnyContact[Idx];
				}
			}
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
	const FUERLPhysicsModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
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
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, *Input, OutError))
	{
		Unregister();
		return false;
	}
	OutError.Reset();
	return true;
}

bool FUERLChaosSimCallbackHost::UpdateTopology(
	UWorld& World,
	const FUERLPhysicsModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	FString& OutError)
{
	if (!IsRegistered())
	{
		return Register(World, Model, Slots, OutError);
	}
	Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("Chaos backend UpdateTopology requires an active World Chaos solver");
		return false;
	}
	Impl->NumSlots = Model.NumSlots;
	Impl->BodiesPerSlot = Model.BodiesPerSlot;
	Impl->TargetsPerSlot = Model.Actuators.Num();
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, *Input, OutError))
	{
		return false;
	}
	OutError.Reset();
	return true;
}

void FUERLChaosSimCallbackHost::Unregister()
{
	if (Impl && Impl->Callback)
	{
		if (Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(Impl->World.Get()))
		{
			Solver->UnregisterAndFreeSimCallbackObject_External(Impl->Callback);
		}
		Impl->Callback = nullptr;
	}
	if (Impl)
	{
		Impl->World.Reset();
		Impl->NumSlots = 0;
		Impl->BodiesPerSlot = 0;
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

void FUERLChaosSimCallbackHost::PublishControl(
	TConstArrayView<FUERLChaosSlotCache> Slots,
	int32 TargetsPerSlot,
	bool bTorqueScalesChanged)
{
	if (!IsRegistered())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	const int32 SlotCount = Slots.Num();
	if (TargetsPerSlot > 0)
	{
		Input->Targets.SetNumZeroed(SlotCount * TargetsPerSlot);
		for (int32 SlotIdx = 0; SlotIdx < SlotCount; ++SlotIdx)
		{
			const TArray<float>& Cached = Slots[SlotIdx].CachedTargets;
			if (Cached.Num() >= TargetsPerSlot)
			{
				FMemory::Memcpy(
					Input->Targets.GetData() + SlotIdx * TargetsPerSlot,
					Cached.GetData(),
					static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
			}
		}
		Input->bTargetsUpdated = true;
	}
	if (bTorqueScalesChanged || Input->bTopologyUpdated)
	{
		Input->SlotTorqueScales.SetNum(SlotCount);
		for (int32 SlotIdx = 0; SlotIdx < SlotCount; ++SlotIdx)
		{
			Input->SlotTorqueScales[SlotIdx] = Slots[SlotIdx].TorqueScale;
		}
		Input->bTorqueScalesUpdated = true;
	}
}

void FUERLChaosSimCallbackHost::MarkSlotsReset(TConstArrayView<int32> ResetSlotIndices)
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
			if (Impl->PendingImpulses.IsValidIndex(Off))
			{
				Impl->PendingImpulses[Off] = FVector::ZeroVector;
				Impl->PendingAnyContact[Off] = 0;
			}
			if (Impl->LatestImpulses.IsValidIndex(Off))
			{
				Impl->LatestImpulses[Off] = FVector::ZeroVector;
				Impl->LatestAnyContact[Off] = 0;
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
	TArray<FUERLChaosSlotCache>& Slots,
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
	if (Impl->PendingContactDt > 0.0)
	{
		Impl->LatestImpulses = Impl->PendingImpulses;
		Impl->LatestAnyContact = Impl->PendingAnyContact;
		Impl->LatestContactDt = Impl->PendingContactDt;
		for (FVector& Imp : Impl->PendingImpulses)
		{
			Imp = FVector::ZeroVector;
		}
		for (uint8& Flag : Impl->PendingAnyContact)
		{
			Flag = 0;
		}
		Impl->PendingContactDt = 0.0;
	}

	OutContacts.Resize(Impl->NumSlots, Impl->BodiesPerSlot);
	const double EffectiveDt = (Impl->LatestContactDt > 0.0) ? Impl->LatestContactDt : FallbackStepSeconds;
	const double InvCmDt = 1.0 / (100.0 * EffectiveDt);

	for (const int32 SlotIdx : SlotIndices)
	{
		OutContacts.ClearSlot(SlotIdx);
		FUERLChaosSlotCache& Slot = Slots[SlotIdx];
		const FVector GroundUp = Slot.Frame.GroundRotation.RotateVector(FVector::UpVector).GetSafeNormal();
		for (int32 BodyIdx = 0; BodyIdx < Impl->BodiesPerSlot; ++BodyIdx)
		{
			const int32 Offset = OutContacts.BodyOffset(SlotIdx, BodyIdx);
			const FVector NetImpulse = Impl->LatestImpulses.IsValidIndex(Offset)
				? Impl->LatestImpulses[Offset] : FVector::ZeroVector;
			const bool bAnyContact = Impl->LatestAnyContact.IsValidIndex(Offset)
				&& Impl->LatestAnyContact[Offset] != 0;
			WriteBodyContactEntry(NetImpulse, bAnyContact, InvCmDt, GroundUp, Offset, OutContacts);
			const bool bInContact = OutContacts.bInContact[Offset] != 0;
			Slot.ContactAgeSteps[BodyIdx] = bInContact ? (Slot.ContactAgeSteps[BodyIdx] + 1) : 0;
			OutContacts.ContactAgeSteps[Offset] = Slot.ContactAgeSteps[BodyIdx];
		}
	}

	OutError.Reset();
	return true;
}
