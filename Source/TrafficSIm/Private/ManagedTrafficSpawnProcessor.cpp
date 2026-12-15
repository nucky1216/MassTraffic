#include "ManagedTrafficSpawnProcessor.h"
#include "MassExecutionContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficSimSubsystem.h"

UManagedTrafficSpawnProcessor::UManagedTrafficSpawnProcessor()
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("CollectLaneVehiclesProcessor")));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("SpeedControlProcessor")));
	bAutoRegisterWithProcessingPhases = false;
	bRequiresGameThreadExecution = true;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::All);
}

void UManagedTrafficSpawnProcessor::ConfigureQueries()
{
	// 无需 EntityQuery：由 TickManagedSpawning 在游戏线程直接检查轻量非实体生成源
}

void UManagedTrafficSpawnProcessor::Initialize(UObject& Owner)
{
	Super::Initialize(Owner);
	if (UWorld* World = Owner.GetWorld())
	{
		TrafficSimSubsystem = World->GetSubsystem<UTrafficSimSubsystem>();
	}
}

void UManagedTrafficSpawnProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UManagedTrafficSpawnProcessor_Execute);
	if (TrafficSimSubsystem && TrafficSimSubsystem->IsManagedSimulationRunning())
	{
		TrafficSimSubsystem->TickManagedSpawning(Context.GetDeltaTimeSeconds(), EntityManager);
	}
}
