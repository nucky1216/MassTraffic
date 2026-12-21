// Fill out your copyright notice in the Description page of Project Settings.


#include "VehicleMovementProcessor.h"
#include "MassVehicleMovementFragment.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "ZoneGraphQuery.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
#include "MassLODTypes.h"
#include "VehicleKinematicsFragment.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarTrafficSimSmoothSteeringMode(
	TEXT("TrafficSim.Movement.SmoothSteeringMode"),
	2,
	TEXT("Vehicle steering pose smoothing mode: 0 = Legacy Direction, 1 = Interpolated Tangent + Slerp, 2 = Dual-axle wheelbase sampling + Slerp."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficSimWheelbaseRatio(
	TEXT("TrafficSim.Movement.WheelbaseRatio"),
	0.62f,
	TEXT("Ratio of effective wheelbase to VehicleLength used for dual-axle steering sampling."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficSimRotInterpSpeed(
	TEXT("TrafficSim.Movement.RotInterpSpeed"),
	14.0f,
	TEXT("Exponential rotational smoothing speed (1/s) applied to vehicle visual orientation."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSimKinematicsEnable(
	TEXT("TrafficSim.Kinematics.Enable"),
	1,
	TEXT("Enable per-vehicle visual kinematics evaluation (wheel roll, front steer, pitch/roll) (1=Enabled, 0=Disabled)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSimKinematicsMaxLOD(
	TEXT("TrafficSim.Kinematics.MaxLOD"),
	0,
	TEXT("Maximum EMassLOD value for kinematics evaluation (0=High near-view only, 1=Medium, 2=Low)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficSimKinematicsPitchGain(
	TEXT("TrafficSim.Kinematics.PitchGain"),
	0.00009f,
	TEXT("Gain mapping longitudinal deceleration (cm/s^2) to body pitch (rad)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficSimKinematicsRollGain(
	TEXT("TrafficSim.Kinematics.RollGain"),
	0.00010f,
	TEXT("Gain mapping lateral acceleration (cm/s^2) to body roll (rad)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSimKinematicsDebugLog(
	TEXT("TrafficSim.Kinematics.DebugLog"),
	0,
	TEXT("Log vehicle kinematics & wheel ISM diagnostics every 2s (1=Enabled, 0=Disabled)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSimBodySuspensionEnable(
	TEXT("TrafficSim.Kinematics.BodySuspensionEnable"),
	1,
	TEXT("Enable visual pitch/roll suspension transform on vehicle body ISM (1=Enabled, 0=Disabled)."),
	ECVF_Default);

UVehicleMovementProcessor::UVehicleMovementProcessor():EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add("VehicleParamsInitProcessor");
	bAutoRegisterWithProcessingPhases = false;
}

void UVehicleMovementProcessor::Initialize(UObject& Owner)
{
	TrafficSimSubsystem = UWorld::GetSubsystem<UTrafficSimSubsystem>(GetWorld());
	if(!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("TrafficSimSubsystem is not initialized! Cannot execute VehicleMovementProcessor."));
		return;
	}
}

void UVehicleMovementProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FVehicleKinematicsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddConstSharedRequirement<FVehicleWheelRigSharedFragment>(EMassFragmentPresence::Optional);
	// ��ѡ���� Chunk ���ˣ�������֡����¿��ӻ�ʱ��д�����������Բ��룩
}

void UVehicleMovementProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UVehicleMovementProcessor_Execute);

	if (!TrafficSimSubsystem || !TrafficSimSubsystem->ZoneGraphStorage)
	{
		return;
	}
	UE_LOG(LogTrafficSim, VeryVerbose, TEXT("Executing VehicleMovementProcessor..."));
	const float DeltaTime = Context.GetDeltaTimeSeconds();
	const int32 SteeringMode = CVarTrafficSimSmoothSteeringMode.GetValueOnGameThread();
	const float WheelbaseRatio = CVarTrafficSimWheelbaseRatio.GetValueOnGameThread();
	const float RotInterpSpeed = CVarTrafficSimRotInterpSpeed.GetValueOnGameThread();
	const bool bKinematicsEnabled = (CVarTrafficSimKinematicsEnable.GetValueOnGameThread() != 0);
	const bool bBodySuspensionEnabled = (CVarTrafficSimBodySuspensionEnable.GetValueOnGameThread() != 0);
	const int32 MaxKinematicsLOD = FMath::Clamp(CVarTrafficSimKinematicsMaxLOD.GetValueOnGameThread(), 0, static_cast<int32>(EMassLOD::Off));
	const float PitchGain = CVarTrafficSimKinematicsPitchGain.GetValueOnGameThread();
	const float RollGain = CVarTrafficSimKinematicsRollGain.GetValueOnGameThread();
	const bool bDebugLog = (CVarTrafficSimKinematicsDebugLog.GetValueOnGameThread() != 0);
	int32 DebugTotalEntities = 0;
	int32 DebugWithKinematics = 0;
	int32 DebugActiveLODCount = 0;
	bool bHasSample = false;
	float SampleSpeed = 0.0f;
	int32 SampleLOD = -1;
	FVehicleKinematicsFragment SampleFrag;
	TArray<FMassEntityHandle> DestroyedEntities;

	const FZoneGraphStorage& Storage = *TrafficSimSubsystem->ZoneGraphStorage;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& Context)
		{
			const int32 NumEntities = Context.GetNumEntities();
			TArrayView<FMassVehicleMovementFragment> VehicleMovementFragments = Context.GetMutableFragmentView<FMassVehicleMovementFragment>();
			const TArrayView<FTransformFragment> TransformFragments = Context.GetMutableFragmentView<FTransformFragment>();
			TArrayView<FVehicleKinematicsFragment> KinematicsFragments = Context.GetMutableFragmentView<FVehicleKinematicsFragment>();
			const TConstArrayView<FMassRepresentationLODFragment> LODFragments = Context.GetFragmentView<FMassRepresentationLODFragment>();
			const FVehicleWheelRigSharedFragment* WheelRig = Context.GetConstSharedFragmentPtr<FVehicleWheelRigSharedFragment>();
			const float SuspensionPivotZ = WheelRig ? WheelRig->SuspensionPivotZCm : 40.0f;
			const bool bRigAllowsSuspension = bBodySuspensionEnabled && (!WheelRig || WheelRig->bEnableBodySuspension);
			const bool bHasKinematics = !KinematicsFragments.IsEmpty();
			const bool bHasLOD = !LODFragments.IsEmpty();
			DebugTotalEntities += NumEntities;
			for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
			{
				FMassVehicleMovementFragment& VehicleMovementFragment = VehicleMovementFragments[EntityIndex];
				FTransformFragment& TransformFragment = TransformFragments[EntityIndex];

				FZoneGraphLaneLocation& CurLaneLocation = VehicleMovementFragment.LaneLocation;

				const float Speed = VehicleMovementFragment.Speed;
				// 1 km/h = 100000 / 3600 cm/s = 27.777778 cm/s
				float TargetDist = CurLaneLocation.DistanceAlongLane + Speed * DeltaTime * 27.777778f;
				int32 QueryLaneIndex = CurLaneLocation.LaneHandle.Index;
				float CurLaneDistance = 0.0f;

				// д�� Per-Instance Custom Data������ʵ�� SerialNumber �ȣ�
				if (VehicleMovementFragment.bPendingDestroy || VehicleMovementFragment.bHasCollided || VehicleMovementFragment.bRouteBrokenAtStopLine)
				{
					if (VehicleMovementFragment.bDetachedToCrashActor)
					{
						// 已被 Chaos 物理事故车 Actor 原地接管，将原 Mass ISM 实例移至不可见尺度防止重叠
						TransformFragment.SetTransform(FTransform(FQuat::Identity, FVector(0.0, 0.0, -500000.0), FVector::ZeroVector));
					}
					continue;
				}

				if (VehicleMovementFragment.FreezeTime >= VehicleMovementFragment.MaxFreezeTime)
				{
					VehicleMovementFragment.bPendingDestroy = true;
					DestroyedEntities.Add(Context.GetEntity(EntityIndex));
					TrafficSimSubsystem->UnRegisterVehiPlateID(VehicleMovementFragment.VehID);
					if (VehicleMovementFragment.VehicleRunId != INDEX_NONE)
					{
						TrafficSimSubsystem->ReportVehicleFinished(
							VehicleMovementFragment.VehicleRunId,
							VehicleMovementFragment.bIsPlayerHeroVehicle,
							VehicleMovementFragment.VehID,
							static_cast<int32>(VehicleMovementFragment.OriginGateIndex),
							static_cast<int32>(VehicleMovementFragment.TargetGateIndex),
							ETrafficVehicleFinishReason::DeadlockedStall,
							TransformFragment.GetTransform().GetLocation(),
							QueryLaneIndex);
					}
					continue;
				}

				if (QueryLaneIndex < 0 || !Storage.Lanes.IsValidIndex(QueryLaneIndex))
				{
					continue;
				}

				UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(QueryLaneIndex), CurLaneDistance);

				// ���������ǰ�������ȣ�����Ҫ�л�����һ������
				bool bDestroyed = false;
				int32 HopCount = 0;
				while (TargetDist > CurLaneDistance && QueryLaneIndex >= 0 && HopCount < 4)
				{
					if (VehicleMovementFragment.NextLane < 0 || !Storage.Lanes.IsValidIndex(VehicleMovementFragment.NextLane))
					{
						const bool bHasODTarget = (VehicleMovementFragment.TargetGateIndex != INDEX_NONE)
							&& TrafficSimSubsystem->HasActiveDemandSchedule();
						if (bHasODTarget)
						{
							const int32 ExitGateIdx = TrafficSimSubsystem->GetODRoutingTable().GetExitGateIndexForLane(QueryLaneIndex);
							const int32 TargetGateIdx = static_cast<int32>(VehicleMovementFragment.TargetGateIndex);
							if (ExitGateIdx == TargetGateIdx)
							{
								TrafficSimSubsystem->ReportVehicleFinished(
									VehicleMovementFragment.VehicleRunId,
									VehicleMovementFragment.bIsPlayerHeroVehicle,
									VehicleMovementFragment.VehID,
									static_cast<int32>(VehicleMovementFragment.OriginGateIndex),
									TargetGateIdx,
									ETrafficVehicleFinishReason::ArrivedAtTarget,
									TransformFragment.GetTransform().GetLocation(),
									QueryLaneIndex,
									ExitGateIdx);
								VehicleMovementFragment.bPendingDestroy = true;
								DestroyedEntities.Add(Context.GetEntity(EntityIndex));
								TrafficSimSubsystem->UnRegisterVehiPlateID(VehicleMovementFragment.VehID);
								bDestroyed = true;
								break;
							}
							if (ExitGateIdx == INDEX_NONE)
							{
								VehicleMovementFragment.bRouteBrokenAtStopLine = true;
								VehicleMovementFragment.Speed = 0.0f;
								VehicleMovementFragment.TargetSpeed = 0.0f;
								TargetDist = CurLaneDistance;
								TrafficSimSubsystem->ReportVehicleFinished(
									VehicleMovementFragment.VehicleRunId,
									VehicleMovementFragment.bIsPlayerHeroVehicle,
									VehicleMovementFragment.VehID,
									static_cast<int32>(VehicleMovementFragment.OriginGateIndex),
									TargetGateIdx,
									ETrafficVehicleFinishReason::BlockedByBrokenRoute,
									TransformFragment.GetTransform().GetLocation(),
									QueryLaneIndex,
									INDEX_NONE);
								break;
							}
							// 已按改道后的合法车道驶出街区，但出口与原目标不符 -> 上报偏离导航（社会车扣分 / 主角车失败）
							TrafficSimSubsystem->ReportVehicleFinished(
								VehicleMovementFragment.VehicleRunId,
								VehicleMovementFragment.bIsPlayerHeroVehicle,
								VehicleMovementFragment.VehID,
								static_cast<int32>(VehicleMovementFragment.OriginGateIndex),
								TargetGateIdx,
								ETrafficVehicleFinishReason::DetouredWrongExit,
								TransformFragment.GetTransform().GetLocation(),
								QueryLaneIndex,
								ExitGateIdx);
						}

						VehicleMovementFragment.bPendingDestroy = true;
						DestroyedEntities.Add(Context.GetEntity(EntityIndex));
						TrafficSimSubsystem->UnRegisterVehiPlateID(VehicleMovementFragment.VehID);
						bDestroyed = true;
						break;
					}

					VehicleMovementFragment.PrevLane = QueryLaneIndex;
					VehicleMovementFragment.PrevLaneLength = CurLaneDistance;

					TargetDist -= CurLaneDistance;
					QueryLaneIndex = VehicleMovementFragment.NextLane;

					const FZoneLaneData& NewLane = Storage.Lanes[QueryLaneIndex];
					TArray<int32> NextLanes;
					if (TrafficSimSubsystem->IsManagedSimulationConfigured())
					{
						VehicleMovementFragment.CruiseSpeed = TrafficSimSubsystem->GetLaneSpeedByTagDeterministic(
							NewLane.Tags,
							VehicleMovementFragment.MaxSpeed,
							VehicleMovementFragment.MinSpeed,
							VehicleMovementFragment.LaneSpeedTag);
						if (VehicleMovementFragment.TargetGateIndex != INDEX_NONE && TrafficSimSubsystem->HasActiveDemandSchedule())
						{
							bool bStepDetour = false;
							VehicleMovementFragment.NextLane = TrafficSimSubsystem->ChooseNextLaneForOD(
								QueryLaneIndex,
								static_cast<int32>(VehicleMovementFragment.TargetGateIndex),
								VehicleMovementFragment.DesiredTurnMask,
								VehicleMovementFragment.VehicleRunId,
								&bStepDetour);
							if (bStepDetour)
							{
								VehicleMovementFragment.bForcedDetour = true;
							}
						}
						else
						{
							VehicleMovementFragment.NextLane = TrafficSimSubsystem->ChooseNextLaneDeterministic(QueryLaneIndex, NextLanes, VehicleMovementFragment.DesiredTurnMask);
						}
					}
					else
					{
						TrafficSimSubsystem->GetLaneSpeedByTag(NewLane.Tags, VehicleMovementFragment.MaxSpeed, VehicleMovementFragment.MinSpeed, VehicleMovementFragment.LaneSpeedTag);
						VehicleMovementFragment.CruiseSpeed = FMath::RandRange(VehicleMovementFragment.MinSpeed, VehicleMovementFragment.MaxSpeed);
						VehicleMovementFragment.NextLane = TrafficSimSubsystem->ChooseNextLane(QueryLaneIndex, NextLanes, VehicleMovementFragment.DesiredTurnMask);
					}

					CurLaneDistance = 0.0f;
					UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(QueryLaneIndex), CurLaneDistance);
					++HopCount;
				}

				if (bDestroyed || QueryLaneIndex < 0 || !Storage.Lanes.IsValidIndex(QueryLaneIndex))
				{
					continue;
				}

				TargetDist = FMath::Clamp(TargetDist, 0.0f, CurLaneDistance);
				UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(QueryLaneIndex), TargetDist, CurLaneLocation);

				VehicleMovementFragment.DistanceAlongLane = TargetDist;
				VehicleMovementFragment.LeftDistance = FMath::Max(0.0f, CurLaneDistance - TargetDist);
				
				// �ȶ���д�룺�ٶȽ�����λ�� / �Ƕȱ仯������ֵʱ����д Transform�����ⶶ��
				if (VehicleMovementFragment.bHasVisualTransform
					&& (VehicleMovementFragment.FreezeTime > UE_KINDA_SMALL_NUMBER * 100
						|| (VehicleMovementFragment.bWaitingForSignal && VehicleMovementFragment.Speed <= KINDA_SMALL_NUMBER)))
				{
					if (bHasKinematics)
					{
						FVehicleKinematicsFragment& KinFrag = KinematicsFragments[EntityIndex];
						if (!KinFrag.bHasGroundTransform)
						{
							KinFrag.GroundTransform = TransformFragment.GetTransform();
							KinFrag.PrevGroundTransform = KinFrag.GroundTransform;
							KinFrag.bHasGroundTransform = true;
						}
						else
						{
							KinFrag.PrevGroundTransform = KinFrag.GroundTransform;
						}

						const bool bActiveKinematicsLOD = bKinematicsEnabled
							&& (!bHasLOD || static_cast<int32>(LODFragments[EntityIndex].LOD) <= MaxKinematicsLOD);
						uint8 TurnHintFlags = static_cast<uint8>(EVehicleLightFlags::None);
						if (bActiveKinematicsLOD)
						{
							TurnHintFlags = FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(Storage.Lanes[QueryLaneIndex].TurnType);
							if (TurnHintFlags == 0
								&& VehicleMovementFragment.NextLane != INDEX_NONE
								&& Storage.Lanes.IsValidIndex(VehicleMovementFragment.NextLane)
								&& VehicleMovementFragment.LeftDistance < 1200.0f)
							{
								TurnHintFlags = FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(Storage.Lanes[VehicleMovementFragment.NextLane].TurnType);
							}
						}
						const FTransform& StaticGround = KinFrag.GroundTransform;
						FVehicleKinematicsEvalInput KinInput;
						KinInput.DeltaTime = DeltaTime;
						KinInput.SpeedCmPerSec = 0.0f;
						KinInput.BodyForward = StaticGround.GetUnitAxis(EAxis::X);
						KinInput.BodyRight = StaticGround.GetUnitAxis(EAxis::Y);
						KinInput.FrontAxleTangent = FVector::ZeroVector; // 静止等灯保持当前已打轮方向
						KinInput.CurrentHeadingYawRad = FMath::DegreesToRadians(StaticGround.Rotator().Yaw);
						KinInput.bWaitingForSignal = VehicleMovementFragment.bWaitingForSignal;
						KinInput.bHasCollided = VehicleMovementFragment.bHasCollided;
						KinInput.bActiveKinematicsLOD = bActiveKinematicsLOD;
						KinInput.TurnHintFlags = TurnHintFlags;
						KinInput.PitchGain = PitchGain;
						KinInput.RollGain = RollGain;
						FVehicleKinematicsSolver::StepKinematics(KinFrag, KinInput);

						// 静止期间悬架倾角平滑回弹，同时保持 GroundTransform 与车轮纹丝不动
						if (bActiveKinematicsLOD && bRigAllowsSuspension)
						{
							TransformFragment.SetTransform(FVehicleKinematicsSolver::ApplyBodySuspensionTransform(
								StaticGround, KinFrag.PitchAngle, KinFrag.RollAngle, SuspensionPivotZ));
						}
						else
						{
							TransformFragment.SetTransform(StaticGround);
						}
					}
					continue;
				}

				FVehiclePoseSampleInput PoseInput;
				PoseInput.CurrentLaneIndex = QueryLaneIndex;
				PoseInput.DistanceAlongCurrentLane = TargetDist;
				PoseInput.CurrentLaneLength = CurLaneDistance;
				PoseInput.PrevLaneIndex = VehicleMovementFragment.PrevLane;
				PoseInput.PrevLaneLength = VehicleMovementFragment.PrevLaneLength;
				PoseInput.NextLaneIndex = VehicleMovementFragment.NextLane;
				PoseInput.VehicleLength = VehicleMovementFragment.VehicleLength;
				PoseInput.FallbackCenterLocation = CurLaneLocation;

				FVector FrontAxleTangent = FVector::ZeroVector;
				const FTransform TargetPose = ComputeVehiclePoseWithFrontTangent(Storage, PoseInput, SteeringMode, WheelbaseRatio, FrontAxleTangent);
				const FTransform& CurrentTransform = TransformFragment.GetTransform();
				const FQuat BaseCurrentRot = (bHasKinematics && KinematicsFragments[EntityIndex].bHasGroundTransform)
					? KinematicsFragments[EntityIndex].GroundTransform.GetRotation()
					: CurrentTransform.GetRotation();
				const bool bSnapImmediate = !VehicleMovementFragment.bHasVisualTransform || SteeringMode == 0;
				const FQuat SmoothedRot = SmoothVehicleRotation(
					BaseCurrentRot,
					TargetPose.GetRotation(),
					DeltaTime,
					RotInterpSpeed,
					bSnapImmediate);

				const FTransform NewGroundTransform(SmoothedRot, TargetPose.GetLocation(), FVector::OneVector);
				VehicleMovementFragment.bHasVisualTransform = true;

				if (bHasKinematics)
				{
					FVehicleKinematicsFragment& KinFrag = KinematicsFragments[EntityIndex];
					KinFrag.PrevGroundTransform = KinFrag.bHasGroundTransform ? KinFrag.GroundTransform : NewGroundTransform;
					KinFrag.GroundTransform = NewGroundTransform;
					KinFrag.bHasGroundTransform = true;

					const bool bActiveKinematicsLOD = bKinematicsEnabled
						&& (!bHasLOD || static_cast<int32>(LODFragments[EntityIndex].LOD) <= MaxKinematicsLOD);
					uint8 TurnHintFlags = static_cast<uint8>(EVehicleLightFlags::None);
					if (bActiveKinematicsLOD)
					{
						TurnHintFlags = FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(Storage.Lanes[QueryLaneIndex].TurnType);
						if (TurnHintFlags == 0
							&& VehicleMovementFragment.NextLane != INDEX_NONE
							&& Storage.Lanes.IsValidIndex(VehicleMovementFragment.NextLane)
							&& VehicleMovementFragment.LeftDistance < 1200.0f)
						{
							TurnHintFlags = FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(Storage.Lanes[VehicleMovementFragment.NextLane].TurnType);
						}
					}

					FVehicleKinematicsEvalInput KinInput;
					KinInput.DeltaTime = DeltaTime;
					KinInput.SpeedCmPerSec = FMath::Max(0.0f, Speed) * 27.777778f;
					KinInput.BodyForward = SmoothedRot.GetAxisX();
					KinInput.BodyRight = SmoothedRot.GetAxisY();
					KinInput.FrontAxleTangent = FrontAxleTangent;
					KinInput.CurrentHeadingYawRad = FMath::DegreesToRadians(SmoothedRot.Rotator().Yaw);
					KinInput.bWaitingForSignal = VehicleMovementFragment.bWaitingForSignal;
					KinInput.bHasCollided = VehicleMovementFragment.bHasCollided;
					KinInput.bActiveKinematicsLOD = bActiveKinematicsLOD;
					KinInput.TurnHintFlags = TurnHintFlags;
					KinInput.PitchGain = PitchGain;
					KinInput.RollGain = RollGain;
					FVehicleKinematicsSolver::StepKinematics(KinFrag, KinInput);

					if (bActiveKinematicsLOD && bRigAllowsSuspension)
					{
						TransformFragment.SetTransform(FVehicleKinematicsSolver::ApplyBodySuspensionTransform(
							NewGroundTransform, KinFrag.PitchAngle, KinFrag.RollAngle, SuspensionPivotZ));
					}
					else
					{
						TransformFragment.SetTransform(NewGroundTransform);
					}

					++DebugWithKinematics;
					if (bActiveKinematicsLOD)
					{
						++DebugActiveLODCount;
					}
					if (bDebugLog && !bHasSample)
					{
						bHasSample = true;
						SampleSpeed = Speed;
						SampleLOD = bHasLOD ? static_cast<int32>(LODFragments[EntityIndex].LOD) : -1;
						SampleFrag = KinFrag;
					}
				}
				else
				{
					TransformFragment.SetTransform(NewGroundTransform);
				}
				
			}
		});

	if (bDebugLog)
	{
		static double LastMoveLogTime = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (Now - LastMoveLogTime >= 2.0)
		{
			LastMoveLogTime = Now;
			UE_LOG(LogTrafficSim, Log,
				TEXT("[KinematicsMove] Total=%d WithKin=%d ActiveLOD=%d (MaxLOD=%d) | Sample(LOD=%d Speed=%.1f WheelRoll=%.2f Steer=%.2fdeg Pitch=%.2fdeg Roll=%.2fdeg)"),
				DebugTotalEntities, DebugWithKinematics, DebugActiveLODCount, MaxKinematicsLOD,
				SampleLOD, SampleSpeed,
				SampleFrag.WheelRollAngle,
				FMath::RadiansToDegrees(SampleFrag.FrontSteerAngle),
				FMath::RadiansToDegrees(SampleFrag.PitchAngle),
				FMath::RadiansToDegrees(SampleFrag.RollAngle));
		}
	}

	// Destroy entities that have no lane to switch to
	for (const FMassEntityHandle& Entity : DestroyedEntities)
	{
		//EntityManager.Defer().DestroyEntity(Entity);
		EntityManager.Defer().AddTag<FVehicleDeleteTag>(Entity);
	}
}

FVector UVehicleMovementProcessor::GetSafeLaneForward(const FZoneGraphLaneLocation& Loc)
{
	if (!Loc.Tangent.IsNearlyZero())
	{
		return Loc.Tangent.GetSafeNormal();
	}
	if (!Loc.Direction.IsNearlyZero())
	{
		return Loc.Direction.GetSafeNormal();
	}
	return FVector::ForwardVector;
}

FVector UVehicleMovementProcessor::GetSafeLaneUp(const FZoneGraphLaneLocation& Loc)
{
	if (!Loc.Up.IsNearlyZero())
	{
		return Loc.Up.GetSafeNormal();
	}
	return FVector::UpVector;
}

FQuat UVehicleMovementProcessor::MakeLaneOrientation(const FVector& Forward, const FVector& Up)
{
	const FVector SafeFwd = Forward.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
	const FVector SafeUp = Up.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	if (FMath::Abs(FVector::DotProduct(SafeFwd, SafeUp)) > 0.99f)
	{
		return FRotationMatrix::MakeFromX(SafeFwd).ToQuat().GetNormalized();
	}
	return FRotationMatrix::MakeFromXZ(SafeFwd, SafeUp).ToQuat().GetNormalized();
}

bool UVehicleMovementProcessor::SamplePointAlongLaneChain(
	const FZoneGraphStorage& Storage,
	const FVehiclePoseSampleInput& Input,
	float SampleDistOnCurrentLane,
	FVector& OutPosition,
	FVector& OutUp,
	FVector* OutForward)
{
	if (!Storage.Lanes.IsValidIndex(Input.CurrentLaneIndex))
	{
		return false;
	}

	const FZoneLaneData& CurLaneData = Storage.Lanes[Input.CurrentLaneIndex];
	if ((CurLaneData.PointsEnd - CurLaneData.PointsBegin) < 2)
	{
		return false;
	}

	float CurLen = Input.CurrentLaneLength;
	if (CurLen <= KINDA_SMALL_NUMBER)
	{
		if (!UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(Input.CurrentLaneIndex), CurLen))
		{
			return false;
		}
	}

	auto SampleAndExtrapolate = [&Storage, OutForward](int32 LaneIdx, float AnchorDist, float ExtrapolateSignedDist, FVector& Pos, FVector& Up) -> bool
	{
		FZoneGraphLaneLocation AnchorLoc;
		if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(LaneIdx), AnchorDist, AnchorLoc))
		{
			return false;
		}
		const FVector AnchorFwd = GetSafeLaneForward(AnchorLoc);
		Pos = AnchorLoc.Position + AnchorFwd * ExtrapolateSignedDist;
		Up = GetSafeLaneUp(AnchorLoc);
		if (OutForward)
		{
			*OutForward = AnchorFwd;
		}
		return true;
	};

	if (SampleDistOnCurrentLane >= 0.0f && SampleDistOnCurrentLane <= CurLen)
	{
		return SampleAndExtrapolate(Input.CurrentLaneIndex, SampleDistOnCurrentLane, 0.0f, OutPosition, OutUp);
	}

	if (SampleDistOnCurrentLane < 0.0f)
	{
		const float BackDist = -SampleDistOnCurrentLane;
		if (Input.PrevLaneIndex != INDEX_NONE && Storage.Lanes.IsValidIndex(Input.PrevLaneIndex))
		{
			const FZoneLaneData& PrevLaneData = Storage.Lanes[Input.PrevLaneIndex];
			if ((PrevLaneData.PointsEnd - PrevLaneData.PointsBegin) >= 2)
			{
				float PrevLen = Input.PrevLaneLength;
				if (PrevLen <= KINDA_SMALL_NUMBER)
				{
					UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(Input.PrevLaneIndex), PrevLen);
				}

				if (BackDist <= PrevLen)
				{
					return SampleAndExtrapolate(Input.PrevLaneIndex, PrevLen - BackDist, 0.0f, OutPosition, OutUp);
				}
				return SampleAndExtrapolate(Input.PrevLaneIndex, 0.0f, -(BackDist - PrevLen), OutPosition, OutUp);
			}
		}
		return SampleAndExtrapolate(Input.CurrentLaneIndex, 0.0f, -BackDist, OutPosition, OutUp);
	}

	const float ForwardDist = SampleDistOnCurrentLane - CurLen;
	if (Input.NextLaneIndex != INDEX_NONE && Storage.Lanes.IsValidIndex(Input.NextLaneIndex))
	{
		const FZoneLaneData& NextLaneData = Storage.Lanes[Input.NextLaneIndex];
		if ((NextLaneData.PointsEnd - NextLaneData.PointsBegin) >= 2)
		{
			float NextLen = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(Input.NextLaneIndex), NextLen);
			if (ForwardDist <= NextLen)
			{
				return SampleAndExtrapolate(Input.NextLaneIndex, ForwardDist, 0.0f, OutPosition, OutUp);
			}
			return SampleAndExtrapolate(Input.NextLaneIndex, NextLen, ForwardDist - NextLen, OutPosition, OutUp);
		}
	}
	return SampleAndExtrapolate(Input.CurrentLaneIndex, CurLen, ForwardDist, OutPosition, OutUp);
}

FTransform UVehicleMovementProcessor::ComputeVehiclePose(
	const FZoneGraphStorage& Storage,
	const FVehiclePoseSampleInput& Input,
	int32 SteeringMode,
	float WheelbaseRatio)
{
	FVector UnusedFrontTangent = FVector::ZeroVector;
	return ComputeVehiclePoseWithFrontTangent(Storage, Input, SteeringMode, WheelbaseRatio, UnusedFrontTangent);
}

FTransform UVehicleMovementProcessor::ComputeVehiclePoseWithFrontTangent(
	const FZoneGraphStorage& Storage,
	const FVehiclePoseSampleInput& Input,
	int32 SteeringMode,
	float WheelbaseRatio,
	FVector& OutFrontAxleTangent)
{
	OutFrontAxleTangent = GetSafeLaneForward(Input.FallbackCenterLocation);

	if (SteeringMode == 0)
	{
		const FVector LegacyDir = Input.FallbackCenterLocation.Direction.IsNearlyZero()
			? FVector::ForwardVector
			: Input.FallbackCenterLocation.Direction.GetSafeNormal();
		OutFrontAxleTangent = LegacyDir;
		return FTransform(FRotationMatrix::MakeFromX(LegacyDir).ToQuat().GetNormalized(), Input.FallbackCenterLocation.Position, FVector::OneVector);
	}

	if (SteeringMode >= 2)
	{
		const float ClampedRatio = FMath::Clamp(WheelbaseRatio, 0.25f, 0.85f);
		const float Wheelbase = FMath::Clamp(Input.VehicleLength * ClampedRatio, 120.0f, 800.0f);
		const float HalfWB = Wheelbase * 0.5f;

		FVector FrontPos = FVector::ZeroVector;
		FVector FrontUp = FVector::UpVector;
		FVector FrontFwd = FVector::ZeroVector;
		FVector RearPos = FVector::ZeroVector;
		FVector RearUp = FVector::UpVector;

		const bool bFrontValid = SamplePointAlongLaneChain(Storage, Input, Input.DistanceAlongCurrentLane + HalfWB, FrontPos, FrontUp, &FrontFwd);
		const bool bRearValid = SamplePointAlongLaneChain(Storage, Input, Input.DistanceAlongCurrentLane - HalfWB, RearPos, RearUp);
		if (bFrontValid && bRearValid)
		{
			if (!FrontFwd.IsNearlyZero())
			{
				OutFrontAxleTangent = FrontFwd;
			}
			const FVector AxleVec = FrontPos - RearPos;
			if (AxleVec.SizeSquared() >= 100.0f)
			{
				const FVector CenterPos = (FrontPos + RearPos) * 0.5f;
				const FVector AvgUp = (FrontUp + RearUp).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
				const FQuat TargetRot = MakeLaneOrientation(AxleVec.GetSafeNormal(), AvgUp);
				return FTransform(TargetRot, CenterPos, FVector::OneVector);
			}
		}
	}

	const FQuat FallbackRot = MakeLaneOrientation(
		GetSafeLaneForward(Input.FallbackCenterLocation),
		GetSafeLaneUp(Input.FallbackCenterLocation));
	return FTransform(FallbackRot, Input.FallbackCenterLocation.Position, FVector::OneVector);
}

FQuat UVehicleMovementProcessor::SmoothVehicleRotation(
	const FQuat& CurrentRot,
	const FQuat& TargetRot,
	float DeltaTime,
	float InterpSpeed,
	bool bSnapImmediate)
{
	const FQuat SafeTarget = TargetRot.GetNormalized();
	if (bSnapImmediate || InterpSpeed <= 0.0f || DeltaTime <= 0.0f)
	{
		return SafeTarget;
	}

	const FQuat SafeCurrent = CurrentRot.GetNormalized();
	if (SafeCurrent.AngularDistance(SafeTarget) > FMath::DegreesToRadians(90.0f))
	{
		return SafeTarget;
	}

	const float Alpha = FMath::Clamp(1.0f - FMath::Exp(-InterpSpeed * DeltaTime), 0.0f, 1.0f);
	return FQuat::Slerp(SafeCurrent, SafeTarget, Alpha).GetNormalized();
}