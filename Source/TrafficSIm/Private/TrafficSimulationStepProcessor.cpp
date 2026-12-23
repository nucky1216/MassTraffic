#include "TrafficSimulationStepProcessor.h"
#include "CollectLaneVehiclesProcessor.h"
#include "ManagedTrafficSpawnProcessor.h"
#include "MassCommandBuffer.h"
#include "MassExecutionContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SpeedControlProcessor.h"
#include "TrafficLightCountingProcessor.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "VehDeletorProcessor.h"
#include "VehicleLaneChangeProcessor.h"
#include "VehicleMovementProcessor.h"

UTrafficSimulationStepProcessor::UTrafficSimulationStepProcessor()
{
	bAutoRegisterWithProcessingPhases = false;
	bRequiresGameThreadExecution = true;
}

void UTrafficSimulationStepProcessor::ConfigureQueries()
{
	// 协调器本身不注册 EntityQuery，确保场景 0 辆车时仍可驱动信号灯与托管发车
}

void UTrafficSimulationStepProcessor::Initialize(UObject& Owner)
{
	Super::Initialize(Owner);
	if (UWorld* World = Owner.GetWorld())
	{
		TrafficSimSubsystem = World->GetSubsystem<UTrafficSimSubsystem>();
		TrafficLightSubsystem = World->GetSubsystem<UTrafficLightSubsystem>();
	}

	auto InitSubProcessor = [&Owner](UMassProcessor* Proc) -> UMassProcessor*
	{
		if (Proc)
		{
			Proc->Initialize(Owner);
		}
		return Proc;
	};

	TrafficLightCountingProcessor = InitSubProcessor(NewObject<UTrafficLightCountingProcessor>(&Owner));
	CollectLaneVehiclesProcessor = InitSubProcessor(NewObject<UCollectLaneVehiclesProcessor>(&Owner));
	ManagedTrafficSpawnProcessor = InitSubProcessor(NewObject<UManagedTrafficSpawnProcessor>(&Owner));
	VehicleLaneChangeProcessor = InitSubProcessor(NewObject<UVehicleLaneChangeProcessor>(&Owner));
	SpeedControlProcessor = InitSubProcessor(NewObject<USpeedControlProcessor>(&Owner));
	VehicleMovementProcessor = InitSubProcessor(NewObject<UVehicleMovementProcessor>(&Owner));
	VehDeletorProcessor = InitSubProcessor(NewObject<UVehDeletorProcessor>(&Owner));
}

void UTrafficSimulationStepProcessor::ExecuteSingleStep(
	FMassEntityManager& EntityManager,
	FMassExecutionContext& ParentContext,
	const float StepDt)
{
	if (StepDt <= 0.0f)
	{
		return;
	}

	FMassExecutionContext StepContext(EntityManager, StepDt, /*bInFlushDeferredCommands=*/false);
	StepContext.SetDeferredCommandBuffer(MakeShared<FMassCommandBuffer>());
	StepContext.SetExecutionType(EMassExecutionContextType::Processor);

	UMassProcessor* Pipeline[7] = {
		TrafficLightCountingProcessor.Get(),
		CollectLaneVehiclesProcessor.Get(),
		ManagedTrafficSpawnProcessor.Get(),
		VehicleLaneChangeProcessor.Get(),
		SpeedControlProcessor.Get(),
		VehicleMovementProcessor.Get(),
		VehDeletorProcessor.Get()
	};

	for (UMassProcessor* SubProc : Pipeline)
	{
		if (SubProc)
		{
			SubProc->CallExecute(EntityManager, StepContext);
		}
	}

	ParentContext.Defer().MoveAppend(StepContext.Defer());
}

void UTrafficSimulationStepProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimulationStepProcessor_Execute);

	if (TrafficLightSubsystem)
	{
		TrafficLightSubsystem->MarkProcessorTickedThisFrame();
	}

	if (!TrafficSimSubsystem || TrafficSimSubsystem->IsSimulationPaused())
	{
		return;
	}

	ExecuteSingleStep(EntityManager, Context, Context.GetDeltaTimeSeconds());
}
