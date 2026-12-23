// Fill out your copyright notice in the Description page of Project Settings.


#include "CollectLaneVehiclesProcessor.h"
#include "MassExecutionContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "VehicleKinematicsFragment.h"

UCollectLaneVehiclesProcessor::UCollectLaneVehiclesProcessor():EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("VehicleParamsInitProcessor")));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("VehicleMovementProcessor")));
	// P0: 消除对子系统 LaneToEntitiesMap (TMap) 的工作线程并发写竞态；P1 升级扁平只读占用桶后可回归并行收集
	// 由 UTrafficSimulationStepProcessor 按固定步长统一调度
	bAutoRegisterWithProcessingPhases = false;
	bRequiresGameThreadExecution = true;
}

void UCollectLaneVehiclesProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FVehicleKinematicsFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
}

void UCollectLaneVehiclesProcessor::Initialize(UObject& Owner)
{
	TrafficSimSubsystem = GetWorld()->GetSubsystem<UTrafficSimSubsystem>();
}

void UCollectLaneVehiclesProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UCollectLaneVehiclesProcessor_Execute);
	if (!TrafficSimSubsystem || !TrafficSimSubsystem->ZoneGraphStorage)
	{
		return;
	}
	UE_LOG(LogTrafficSim, VeryVerbose, TEXT("CollectLaneVehiclesProcessor Executing..."));
	TrafficSimSubsystem->InitializeLaneToEntitiesMap();

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [this](FMassExecutionContext& Context)
	{
		const TConstArrayView<FMassVehicleMovementFragment> VehicleMovementFragments = Context.GetFragmentView<FMassVehicleMovementFragment>();
		const TConstArrayView<FVehicleKinematicsFragment> KinematicsFragments = Context.GetFragmentView<FVehicleKinematicsFragment>();
		const bool bHasKinematics = !KinematicsFragments.IsEmpty();
		const int32 NumEntities = Context.GetNumEntities();
		for (int32 i = 0; i < NumEntities; ++i)
		{
			if (VehicleMovementFragments[i].bPendingDestroy)
			{
				continue;
			}
			if (TrafficSimSubsystem)
			{
				const FVehicleKinematicsFragment* KinPtr = bHasKinematics ? &KinematicsFragments[i] : nullptr;
				TrafficSimSubsystem->CollectLaneVehicles(Context.GetEntity(i), VehicleMovementFragments[i], KinPtr);
			}
		}
	});
}
