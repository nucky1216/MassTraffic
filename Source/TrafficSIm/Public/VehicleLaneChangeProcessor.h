// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "TrafficODTypes.h"
#include "VehicleLaneChangeProcessor.generated.h"

class UTrafficSimSubsystem;
struct FLaneChangeYieldRequest;

/** 并排双车双向互换车道时的协同破锁角色 */
enum class EMutualLaneSwapRole : uint8
{
	/** 非双向互换冲突 */
	None = 0,
	/** 错位先行方：解除实线前刹停与低速压制，利落前移拉开纵向空隙腾位 */
	AdvanceFirst = 1,
	/** 留位让行方：在虚线区内柔和降速/短停守位，待先行方腾出空隙后立刻切入 */
	HoldAndWait = 2
};

/** 双向互换车道协同破锁评估输入（纯结构，支持自动化测试直调） */
struct TRAFFICSIM_API FMutualLaneSwapEvalInput
{
	FMassEntityHandle SelfHandle;
	uint64 SelfSerial = 0;
	int32 SelfLaneIndex = INDEX_NONE;
	int32 SelfTargetLaneIndex = INDEX_NONE;
	float SelfProjectedDistOnTargetCm = 0.0f;
	float SelfHalfLengthCm = 210.0f;
	float SelfDistToSolidStartCm = FLT_MAX;
	bool bSelfIsPlayerHero = false;
};

/** 目标相邻车道潜在互换对手快照 */
struct TRAFFICSIM_API FMutualLaneSwapPeer
{
	FMassEntityHandle PeerHandle;
	uint64 PeerSerial = 0;
	float DistanceAlongLaneCm = 0.0f;
	float HalfLengthCm = 210.0f;
	uint8 LaneChangeState = 0;
	int32 LaneChangeTargetLane = INDEX_NONE;
	bool bIsPlayerHero = false;
};

/** 目标相邻车道安全空隙评估输入（纯数据结构，支持自动化测试直调） */
struct TRAFFICSIM_API FLaneChangeGapEvalInput
{
	/** 本车投影到目标相邻车道后的弧长位置 (cm) */
	float ProjectedDistOnTargetCm = 0.0f;

	/** 本车车长 (cm) */
	float SelfLengthCm = 420.0f;

	/** 本车当前速度 (km/h) */
	float SelfSpeedKmh = 0.0f;

	/** 车辆个性标签位掩码（ETrafficVehicleBehaviorTags） */
	int32 BehaviorTagFlags = 0;

	/** 基础前车最小净空 (cm) */
	float BaseMinFrontGapCm = 160.0f;

	/** 基础后车最小净空 (cm) */
	float BaseMinRearGapCm = 200.0f;
};

/** 目标相邻车道简明障碍车描述 */
struct TRAFFICSIM_API FLaneChangeNeighborVehicle
{
	float DistanceAlongLaneCm = 0.0f;
	float VehicleLengthCm = 420.0f;
	float SpeedKmh = 0.0f;
};

/** 目标相邻车道安全空隙评估结果 */
struct TRAFFICSIM_API FLaneChangeGapEvalResult
{
	bool bIsSafe = true;
	float MinFrontGapCm = FLT_MAX;
	float MinRearGapCm = FLT_MAX;
};

/** 目标车道后车评估是否对相邻车道打灯车执行主动拉链式礼让的纯输入结构 */
struct TRAFFICSIM_API FCoopLaneChangeYieldEvalInput
{
	FMassEntityHandle SelfHandle;
	uint64 SelfSerial = 0;
	int32 CurrentLaneIndex = INDEX_NONE;
	float SelfDistAlongLaneCm = 0.0f;
	float SelfHalfLengthCm = 210.0f;
	int32 SelfBehaviorTagFlags = 0;
	/** 单车礼让概率显式覆写（<0 时按 YieldConfig + BehaviorTagFlags 自动计算） */
	float SelfYieldProbOverride = -1.0f;
	/** 全局 CVar 礼让概率覆写（<0 时不生效） */
	float GlobalYieldProbOverride = -1.0f;
	int32 RandomSeed = 1337;
	FTrafficLaneChangeYieldConfig YieldConfig;
};

/** 目标车道后车主动拉链式礼让评估结果 */
struct TRAFFICSIM_API FCoopLaneChangeYieldEvalResult
{
	bool bShouldYield = false;
	/** 决定礼让的打灯车 Entity Index（INDEX_NONE 表示不礼让） */
	int32 TargetSeekerEntityIndex = INDEX_NONE;
	/** 本次仲裁使用的最终有效礼让概率 [0..1] */
	float EffectiveYieldProbability = 0.0f;
	/** 输出给 IDM 控速器的虚拟礼让目标净距 (cm) */
	float VirtualYieldGapCm = FLT_MAX;
	/** 输出给 IDM 控速器的虚拟参考前车速度 (km/h) */
	float VirtualYieldFrontSpeedKmh = 0.0f;
};

/**
 * 分区自主变道决策处理器（接入 UTrafficSimulationStepProcessor，位于 CollectLaneVehicles 之后、SpeedControl 之前）：
 * - 消费 FTrafficODRoutingTable 的 O(1) 分区变道建议（虚线区允许自主寻隙变道，近路口实线区锁死普通车，爱加塞车可突破实线）；
 * - 采用 MOBIL / Gap Acceptance 模型评估目标相邻车道前后安全净空与相对逼近速度；
 * - 获准切入瞬间完成逻辑车道投影切换、重算 NextLane 并立刻回填 LaneToEntitiesMap，杜绝同帧双车抢空档穿模；
 * - 寻隙遇阻时向目标相邻车道发布零延迟拉链礼让请求，供 SpeedControlProcessor 按礼让概率与车辆标签驱动后车主动让隙，并在实线起点前柔性减速等隙避免假性死锁。
 */
UCLASS()
class TRAFFICSIM_API UVehicleLaneChangeProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UVehicleLaneChangeProcessor();

	virtual void ConfigureQueries() override;
	virtual void Initialize(UObject& Owner) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** 无状态纯函数：评估目标相邻车道是否存在足够安全的切入空档（支持单元测试直接调用） */
	static FLaneChangeGapEvalResult EvaluateTargetLaneGapSafety(
		const FLaneChangeGapEvalInput& Input,
		TConstArrayView<FLaneChangeNeighborVehicle> TargetLaneVehicles);

	/** 无状态纯函数：有向确定性变道礼让概率掷骰（严格保证 1x/4x 重跑一致，Yielder->Seeker 非对称） */
	static bool ShouldYieldForLaneChangeDeterministic(
		int32 Seed,
		uint64 YielderSerial,
		uint64 SeekerSerial,
		int32 TargetLaneIndex,
		float YieldProbability);

	/** 无状态纯函数：目标车道后车对同车道所有打灯寻隙请求执行礼让仲裁与虚拟减速约束计算 */
	static FCoopLaneChangeYieldEvalResult EvaluateCooperativeYieldForTrailingVehicle(
		const FCoopLaneChangeYieldEvalInput& Input,
		TConstArrayView<FLaneChangeYieldRequest> Requests);

	/** 无状态纯函数：检测并排双向互换车道冲突并严格反对称分配「错位先行 / 留位等待」角色 */
	static EMutualLaneSwapRole EvaluateMutualLaneSwapRole(
		const FMutualLaneSwapEvalInput& Input,
		TConstArrayView<FMutualLaneSwapPeer> TargetLanePeers);

	/** 根据驾驶个性标签返回安全净空倍率（爱加塞/老司机 < 1.0，常规 = 1.0，实习车 > 1.0） */
	static float GetGapMultiplierForBehaviorTags(int32 BehaviorTagFlags);

	/** 根据驾驶个性标签返回横向变道耗时倍率 */
	static float GetDurationMultiplierForBehaviorTags(int32 BehaviorTagFlags);

	/** 计算 C2 连续五次 S 曲线 (SmootherStep) 的插值权重 s(u) 与导数 s'(u) */
	static void EvaluateSmootherStep(float Progress01, float& OutAlpha, float& OutDerivative);

	/** 获取两次连续变道之间的最短冷却间隔 (秒) */
	static float GetLaneChangeCooldownSeconds();

private:
	FMassEntityQuery EntityQuery;

	UPROPERTY(Transient)
	TObjectPtr<UTrafficSimSubsystem> TrafficSimSubsystem = nullptr;
};
