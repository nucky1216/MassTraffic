#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "TrafficSimulationStepProcessor.generated.h"

class UTrafficLightSubsystem;
class UTrafficSimSubsystem;

/**
 * 统一交通仿真固定步长子步协调处理器：
 * 以 1/60s 确定性步长按严格管线顺序驱动信号、收集、发车、控速、移动与销毁清理，
 * 支持 0x 暂停与 1x/2x/4x/8x 无损确定性倍速，同时保持相机与 UI 帧率手感独立流畅。
 */
UCLASS()
class TRAFFICSIM_API UTrafficSimulationStepProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UTrafficSimulationStepProcessor();

	virtual void ConfigureQueries() override;
	virtual void Initialize(UObject& Owner) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** 以确定性步长 StepDt 执行一次完整交通逻辑子步（供协调器与自动化测试直调） */
	void ExecuteSingleStep(FMassEntityManager& EntityManager, FMassExecutionContext& ParentContext, float StepDt);

private:
	UPROPERTY(Transient)
	TObjectPtr<UTrafficSimSubsystem> TrafficSimSubsystem = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTrafficLightSubsystem> TrafficLightSubsystem = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> TrafficLightCountingProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> CollectLaneVehiclesProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> ManagedTrafficSpawnProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> VehicleLaneChangeProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> SpeedControlProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> VehicleMovementProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMassProcessor> VehDeletorProcessor = nullptr;
};
