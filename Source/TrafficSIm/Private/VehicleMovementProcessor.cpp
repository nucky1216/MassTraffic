// Fill out your copyright notice in the Description page of Project Settings.


#include "VehicleMovementProcessor.h"
#include "MassVehicleMovementFragment.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "ZoneGraphQuery.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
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

UVehicleMovementProcessor::UVehicleMovementProcessor():EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add("VehicleParamsInitProcessor");
	bAutoRegisterWithProcessingPhases = true;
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
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);;
	EntityQuery.AddRequirement<FMassRepresentationFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassRepresentationLODFragment >(EMassFragmentAccess::ReadOnly);
	// ��ѡ���� Chunk ���ˣ�������֡����¿��ӻ�ʱ��д�����������Բ��룩
	EntityQuery.AddChunkRequirement<FMassVisualizationChunkFragment>(EMassFragmentAccess::ReadOnly);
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
	TArray<FMassEntityHandle> DestroyedEntities;

	UMassRepresentationSubsystem* RepSubsystem = UWorld::GetSubsystem<UMassRepresentationSubsystem>(GetWorld());
	if (!RepSubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("No RepresentationSubsystem found"));
		return;
	}
	auto SMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();

	const FZoneGraphStorage& Storage = *TrafficSimSubsystem->ZoneGraphStorage;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& Context)
		{
			const int32 NumEntities = Context.GetNumEntities();
			TArrayView<FMassVehicleMovementFragment> VehicleMovementFragments = Context.GetMutableFragmentView<FMassVehicleMovementFragment>();
			const TArrayView<FTransformFragment> TransformFragments = Context.GetMutableFragmentView<FTransformFragment>();
			const TArrayView<FMassRepresentationFragment> RepresentationList = Context.GetMutableFragmentView<FMassRepresentationFragment>();
			const TArrayView<FMassRepresentationLODFragment> RepresentationLODList = Context.GetMutableFragmentView<FMassRepresentationLODFragment>();
			for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
			{
				FMassVehicleMovementFragment& VehicleMovementFragment = VehicleMovementFragments[EntityIndex];
				FTransformFragment& TransformFragment = TransformFragments[EntityIndex];
				FMassRepresentationFragment& Representation = RepresentationList[EntityIndex];

				FZoneGraphLaneLocation& CurLaneLocation = VehicleMovementFragment.LaneLocation;

				const float Speed = VehicleMovementFragment.Speed;
				// 1 km/h = 100000 / 3600 cm/s = 27.777778 cm/s
				float TargetDist = CurLaneLocation.DistanceAlongLane + Speed * DeltaTime * 27.777778f;
				int32 QueryLaneIndex = CurLaneLocation.LaneHandle.Index;
				float CurLaneDistance = 0.0f;

				// д�� Per-Instance Custom Data������ʵ�� SerialNumber �ȣ�
				if (0)
				{
					FMassEntityHandle Entity = Context.GetEntity(EntityIndex);
					const int32 EntitySN = Entity.SerialNumber;

					const int32 StaticMeshInstanceIndex = Representation.StaticMeshDescIndex;
					if (StaticMeshInstanceIndex == INDEX_NONE)
					{
						continue;
					}

					FMassInstancedStaticMeshInfo& MeshInfo = SMInfos[StaticMeshInstanceIndex];
					const float LODSignificance = RepresentationLODList[EntityIndex].LODSignificance;
					struct FVehicleISMCustomData
					{
						float SerialNumber;
						float EntityId;
						float Speed;
					};
					static_assert((sizeof(FVehicleISMCustomData) % sizeof(float)) == 0, "custom data must be float-packed");
					const FVehicleISMCustomData Custom{
						static_cast<float>(EntitySN),
						VehicleMovementFragment.TargetSpeed,
						VehicleMovementFragment.Speed
					};
					MeshInfo.AddBatchedCustomData(Custom, LODSignificance);
				}

				if (VehicleMovementFragment.bHasCollided)
				{
					continue;
				}

				if (VehicleMovementFragment.FreezeTime >= VehicleMovementFragment.MaxFreezeTime)
				{
					DestroyedEntities.Add(Context.GetEntity(EntityIndex));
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
					TrafficSimSubsystem->GetLaneSpeedByTag(NewLane.Tags, VehicleMovementFragment.MaxSpeed, VehicleMovementFragment.MinSpeed, VehicleMovementFragment.LaneSpeedTag);
					VehicleMovementFragment.CruiseSpeed = FMath::RandRange(VehicleMovementFragment.MinSpeed, VehicleMovementFragment.MaxSpeed);

					TArray<int32> NextLanes;
					VehicleMovementFragment.NextLane = TrafficSimSubsystem->ChooseNextLane(QueryLaneIndex, NextLanes);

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

				const FTransform TargetPose = ComputeVehiclePose(Storage, PoseInput, SteeringMode, WheelbaseRatio);
				const FTransform& CurrentTransform = TransformFragment.GetTransform();
				const bool bSnapImmediate = !VehicleMovementFragment.bHasVisualTransform || SteeringMode == 0;
				const FQuat SmoothedRot = SmoothVehicleRotation(
					CurrentTransform.GetRotation(),
					TargetPose.GetRotation(),
					DeltaTime,
					RotInterpSpeed,
					bSnapImmediate);

				TransformFragment.SetTransform(FTransform(SmoothedRot, TargetPose.GetLocation(), FVector::OneVector));
				VehicleMovementFragment.bHasVisualTransform = true;
				
			}
		});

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
	FVector& OutUp)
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

	auto SampleAndExtrapolate = [&Storage](int32 LaneIdx, float AnchorDist, float ExtrapolateSignedDist, FVector& Pos, FVector& Up) -> bool
	{
		FZoneGraphLaneLocation AnchorLoc;
		if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(LaneIdx), AnchorDist, AnchorLoc))
		{
			return false;
		}
		Pos = AnchorLoc.Position + GetSafeLaneForward(AnchorLoc) * ExtrapolateSignedDist;
		Up = GetSafeLaneUp(AnchorLoc);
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
	if (SteeringMode == 0)
	{
		const FVector LegacyDir = Input.FallbackCenterLocation.Direction.IsNearlyZero()
			? FVector::ForwardVector
			: Input.FallbackCenterLocation.Direction.GetSafeNormal();
		return FTransform(FRotationMatrix::MakeFromX(LegacyDir).ToQuat().GetNormalized(), Input.FallbackCenterLocation.Position, FVector::OneVector);
	}

	if (SteeringMode >= 2)
	{
		const float ClampedRatio = FMath::Clamp(WheelbaseRatio, 0.25f, 0.85f);
		const float Wheelbase = FMath::Clamp(Input.VehicleLength * ClampedRatio, 120.0f, 800.0f);
		const float HalfWB = Wheelbase * 0.5f;

		FVector FrontPos = FVector::ZeroVector;
		FVector FrontUp = FVector::UpVector;
		FVector RearPos = FVector::ZeroVector;
		FVector RearUp = FVector::UpVector;

		const bool bFrontValid = SamplePointAlongLaneChain(Storage, Input, Input.DistanceAlongCurrentLane + HalfWB, FrontPos, FrontUp);
		const bool bRearValid = SamplePointAlongLaneChain(Storage, Input, Input.DistanceAlongCurrentLane - HalfWB, RearPos, RearUp);
		if (bFrontValid && bRearValid)
		{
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