// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "TrafficODTypes.h"
#include "TrafficLevelVehicleLayoutAsset.generated.h"

/**
 * 关卡可视化车辆摆放与终点代号布局资产（纯 Runtime 数据资产，0 Editor 依赖）：
 * - 存储街区盒体基准变换、外围出入口终点代号定义、以及编辑器手动摆放的全部车辆规格；
 * - 支持单关直接加载，也支持组合关（如 A+B）按盒体平移/旋转偏移与前缀重命名无损合并，
 *   并在 ZoneGraph 重建后动态重绑至最新 LaneIndex，严禁持久化易变的 ZoneIndex/LaneIndex。
 */
UCLASS(BlueprintType, meta = (DisplayName = "关卡车辆可视化布局资产"))
class TRAFFICSIM_API UTrafficLevelVehicleLayoutAsset : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	/** 单关街区盒体的基准原点变换（组合关拼接时用作局部->世界坐标变换基准） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "盒体基准原点变换"))
	FTransform BlockOriginTransform = FTransform::Identity;

	/** 确定性仿真随机种子（用于补充车流与未指定车漆时的兜底着色） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "确定性随机种子"))
	int32 RandomSeed = 1337;

	/** 初始手摆车阵起步后，是否按固定随机种子持续生成后续补充社会车流 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "启用确定性种子后续补充车流"))
	bool bEnableDeterministicSupplementFlow = true;

	/** 后续补充社会车的单口基础发车间隔（秒） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "后续补充车流间隔(秒)", ClampMin = "0.6", Units = "s"))
	float SupplementSpawnIntervalSeconds = 2.8f;

	/** 单辆社会车因改道偏离导航驶入错误出口时的扣分值 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Scoring", meta = (DisplayName = "单车偏航扣分", ClampMin = "0"))
	int32 DetourPenaltyPerVehicle = 50;

	/** 本关全部外围出入口终点定义（含唯一短代号 ShortCode、中文地名、辨识色与外缘锚点） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "出入口终点代号定义"))
	TArray<FTrafficGateDefinition> Gates;

	/** 本关在编辑器中手动摆放的全部车辆规格（不存 ZoneIndex/LaneIndex） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "手动摆放车辆列表"))
	TArray<FTrafficPlacedVehicleSpec> ExplicitPlacedVehicles;

	/** 可选叠加的定时增援波次 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "可选叠加定时波次"))
	TArray<FTrafficODWaveEntry> AdditionalWaves;

	/** 最近一次由编辑器烘焙同步的时间戳（仅诊断阅读） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "最近烘焙时间"))
	FString LastBakedTimestamp;

	/** 将本布局资产直接转换为单关运行时 FTrafficDemandSchedule（蓝图与 C++ 通用） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "构建单关OD排班包"))
	void BuildDemandSchedule(FTrafficDemandSchedule& OutSchedule) const;

	/** 带组合关盒体偏移变换、前缀与接缝目的地重映射的 C++ 扩展构建接口 */
	void BuildDemandScheduleTransformed(
		FTrafficDemandSchedule& OutSchedule,
		const FTransform& WorldPlacementTransform,
		const FString& GateIdPrefix = FString(),
		const TMap<FName, FName>* OptionalSeamTargetRemap = nullptr) const;

	/** 将本布局合并进一个已有排班包（供 A+B 组合关依次合入多个街区布局资产） */
	void AppendIntoDemandSchedule(
		FTrafficDemandSchedule& InOutSchedule,
		const FTransform& WorldPlacementTransform,
		const FString& GateIdPrefix = FString(),
		const TMap<FName, FName>* OptionalSeamTargetRemap = nullptr) const;
};
