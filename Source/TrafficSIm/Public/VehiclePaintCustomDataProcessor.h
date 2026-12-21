// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "VehiclePaintCustomDataProcessor.generated.h"

/**
 * 确定性车辆车漆与刹车灯 PerInstanceCustomData 提交处理器：
 * - 在 UMassUpdateISMProcessor 之前执行（读取相同的 LODSignificance 与 PrevLODSignificance），
 *   按 1:1 实例顺序为每个车辆 ISM 写入 1 个 float（对齐 MF_UnpackTrafficVehicleInstanceCustomData::PackedParam1）；
 * - 低 16 位锁定 FMassVehicleMovementFragment::PaintRandomFraction，彻底根治编辑态预置车交棒进场后变色问题；
 * - 高 16 位同步刹车/等红灯尾灯状态（bit 4 & bit 5）。
 */
UCLASS()
class TRAFFICSIM_API UVehiclePaintCustomDataProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UVehiclePaintCustomDataProcessor();

protected:
	virtual void ConfigureQueries() override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;
};
