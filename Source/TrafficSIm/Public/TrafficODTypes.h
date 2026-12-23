// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "TrafficODTypes.generated.h"

class UMassEntityConfigAsset;

/** 车辆面向编辑摆车、发车台与读题系统的主行为角色分类 */
UENUM(BlueprintType)
enum class ETrafficVehicleRole : uint8
{
	StandardCommuter   UMETA(DisplayName = "常规通勤车"),
	PlayerHero         UMETA(DisplayName = "主角通勤车"),
	SlowHeavyTruck     UMETA(DisplayName = "龟速重卡/慢车"),
	AggressiveCutter   UMETA(DisplayName = "爱变道加塞车"),
	NoviceDriver       UMETA(DisplayName = "实习新手车"),
	YellowLightRunner  UMETA(DisplayName = "抢黄灯激进车"),
	EmergencyAmbulance UMETA(DisplayName = "紧急救护车")
};

/** 可自由多选叠加的车辆驾驶个性标签（位掩码，支持编辑器一键勾选并透传至运行时仿真行为） */
UENUM(BlueprintType, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class ETrafficVehicleBehaviorTags : uint8
{
	None              = 0        UMETA(Hidden),
	AggressiveCutter  = 1 << 0   UMETA(DisplayName = "爱加塞"),
	NoviceDriver      = 1 << 1   UMETA(DisplayName = "新手/实习车"),
	SlowVehicle       = 1 << 2   UMETA(DisplayName = "龟速慢车"),
	YellowLightRunner = 1 << 3   UMETA(DisplayName = "抢黄灯"),
	EmergencyPriority = 1 << 4   UMETA(DisplayName = "紧急优先"),
	VeteranDriver     = 1 << 5   UMETA(DisplayName = "老司机"),
	SelfishDriver     = 1 << 6   UMETA(DisplayName = "自私车"),
	CourteousDriver   = 1 << 7   UMETA(DisplayName = "礼让车")
};
ENUM_CLASS_FLAGS(ETrafficVehicleBehaviorTags);

/**
 * 相邻车道变道主动拉链式礼让配置（数据驱动，支持全局基准概率与按车辆个性标签叠加调制）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficLaneChangeYieldConfig
{
	GENERATED_BODY()

	/** 是否启用相邻车道后车主动拉链式变道礼让 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "启用变道主动礼让"))
	bool bEnableCooperativeYield = true;

	/** 无特殊个性标签的常规通勤车默认变道礼让概率 [0=绝不礼让, 1=必然礼让] */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "常规车默认变道礼让概率", ClampMin = "0.0", ClampMax = "1.0"))
	float DefaultYieldProbability = 0.65f;

	/** [新手/实习车] 礼让概率修正增量（可正可负，叠加后钳位至 [0,1]；默认偏保守礼让） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "新手/实习车礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float NoviceDriverYieldDelta = 0.25f;

	/** [老司机] 礼让概率修正增量（默认懂得有序拉链交替通行） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "老司机礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float VeteranDriverYieldDelta = 0.15f;

	/** [礼让车] 礼让概率修正增量（默认文明礼貌几乎必然让行） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "礼让车礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float CourteousDriverYieldDelta = 0.35f;

	/** [自私车] 礼让概率修正增量（默认强烈拒绝让行） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "自私车礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float SelfishDriverYieldDelta = -0.58f;

	/** [爱加塞] 礼让概率修正增量（默认排斥他人并入自己前方） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "爱加塞礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float AggressiveCutterYieldDelta = -0.45f;

	/** [抢黄灯] 礼让概率修正增量（默认赶时间较低礼让意愿） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "抢黄灯礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float YellowLightRunnerYieldDelta = -0.25f;

	/** [龟速慢车] 礼让概率修正增量（默认平稳略愿意让行） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "龟速慢车礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float SlowVehicleYieldDelta = 0.10f;

	/** [紧急优先] 礼让概率修正增量（紧急任务车辆不主动减速让普通社会车并入） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "紧急优先礼让修正", ClampMin = "-1.0", ClampMax = "1.0"))
	float EmergencyPriorityYieldDelta = -0.65f;

	/** 当打灯求变道车辆带有[紧急优先]标签时，普通社会车为其让行的额外礼让概率加成 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "对紧急车变道的额外让行加成", ClampMin = "0.0", ClampMax = "1.0"))
	float YieldToEmergencySeekerBonus = 0.35f;

	/** 后车最远响应相邻车道打灯变道车的前瞻距离 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "礼让响应前瞻距离(cm)", ClampMin = "400.0", Units = "cm"))
	float MaxLookaheadDistanceCm = 1600.0f;

	/** 后车主动让行时在变道车投影车尾后方额外预留的拉链切入净空 (cm，保证满足安全后距) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "礼让预留切入净空(cm)", ClampMin = "150.0", Units = "cm"))
	float YieldStopBufferCm = 260.0f;

	/** 单次主动礼让最长等待时长 (秒，超时后放弃让行并进入冷却防僵持死锁) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "礼让最长等待时长(秒)", ClampMin = "0.5", Units = "s"))
	float MaxYieldWaitSeconds = 3.5f;

	/** 礼让超时放弃后的冷却时长 (秒，防反复刹停抖动) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LaneChangeYield", meta = (DisplayName = "礼让超时冷却时长(秒)", ClampMin = "0.5", Units = "s"))
	float YieldCooldownSeconds = 2.5f;

	/** 根据后车个性标签与打灯变道车个性标签，确定性计算最终变道礼让概率 [0.0, 1.0] */
	float ComputeEffectiveYieldProbability(const int32 YielderBehaviorTagFlags, const int32 SeekerBehaviorTagFlags = 0) const
	{
		float Prob = DefaultYieldProbability;
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)) != 0)
		{
			Prob += NoviceDriverYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)) != 0)
		{
			Prob += VeteranDriverYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver)) != 0)
		{
			Prob += CourteousDriverYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver)) != 0)
		{
			Prob += SelfishDriverYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0)
		{
			Prob += AggressiveCutterYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::YellowLightRunner)) != 0)
		{
			Prob += YellowLightRunnerYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle)) != 0)
		{
			Prob += SlowVehicleYieldDelta;
		}
		if ((YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0)
		{
			Prob += EmergencyPriorityYieldDelta;
		}
		if ((SeekerBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0
			&& (YielderBehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) == 0)
		{
			Prob += YieldToEmergencySeekerBonus;
		}
		return FMath::Clamp(Prob, 0.0f, 1.0f);
	}
};

namespace TrafficVehicleTagUtil
{
	inline FString FormatBehaviorTagsShort(const int32 TagFlags)
	{
		TArray<FString> Parts;
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0)
		{
			Parts.Add(TEXT("爱加塞"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)) != 0)
		{
			Parts.Add(TEXT("实习车"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle)) != 0)
		{
			Parts.Add(TEXT("慢车"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::YellowLightRunner)) != 0)
		{
			Parts.Add(TEXT("抢黄灯"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0)
		{
			Parts.Add(TEXT("紧急"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)) != 0)
		{
			Parts.Add(TEXT("老司机"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver)) != 0)
		{
			Parts.Add(TEXT("自私车"));
		}
		if ((TagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver)) != 0)
		{
			Parts.Add(TEXT("礼让车"));
		}
		return FString::Join(Parts, TEXT("·"));
	}
}

/**
 * 单个外围发车点的后续稳态随机补充车流独立流控配置（方案 A：分口流控）
 * - 支持按入口独立开关、独立发车间隔覆写、目标出口去向权重与车型权重覆写；
 * - 全留空时保持 100% 向后兼容默认均匀补充车流行为。
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficGateSupplementFlowConfig
{
	GENERATED_BODY()

	/** 是否允许该发车点在开跑后继续补充发车（关闭则本口仅保留 t=0 路面车与显式波次） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "启用本口后续发车"))
	bool bEnableSupplementSpawn = true;

	/** 本口专属发车间隔（秒；<=0 表示沿用关卡全局 SupplementSpawnIntervalSeconds） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "本口发车间隔覆写(秒,0用全局)", ClampMin = "0.0", Units = "s"))
	float SpawnIntervalOverrideSeconds = 0.0f;

	/** 本口目标出口去向权重（TargetGateId -> 权重 > 0；留空或全 <= 0 表示对全部可达异口等权均匀分配） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "目标出口去向权重"))
	TMap<FName, float> TargetGateWeights;

	/** 本口车型权重覆写（VehicleTypeIndex -> 权重 > 0；留空或全 <= 0 表示沿用 SimulationConfig 全局权重） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "车型权重覆写"))
	TMap<int32, float> VehicleTypeWeights;

	bool HasPositiveTargetWeights() const
	{
		for (const TPair<FName, float>& Pair : TargetGateWeights)
		{
			if (Pair.Value > KINDA_SMALL_NUMBER)
			{
				return true;
			}
		}
		return false;
	}

	bool HasPositiveVehicleTypeWeights() const
	{
		for (const TPair<int32, float>& Pair : VehicleTypeWeights)
		{
			if (Pair.Value > KINDA_SMALL_NUMBER)
			{
				return true;
			}
		}
		return false;
	}
};

namespace TrafficSupplementFlowUtil
{
	/** 确定性按权重抽样一个候选下标（传入的 CandidateWeights 必须与 CandidateIds 同长且为非负值；无正权重时返回 INDEX_NONE） */
	inline int32 PickWeightedIndexDeterministic(
		const TConstArrayView<int32> CandidateIds,
		const TConstArrayView<float> CandidateWeights,
		FRandomStream& Stream)
	{
		if (CandidateIds.IsEmpty() || CandidateIds.Num() != CandidateWeights.Num())
		{
			return INDEX_NONE;
		}
		double TotalWeight = 0.0;
		for (const float W : CandidateWeights)
		{
			if (W > 0.0f)
			{
				TotalWeight += static_cast<double>(W);
			}
		}
		if (TotalWeight <= KINDA_SMALL_NUMBER)
		{
			return INDEX_NONE;
		}
		const double Sample = static_cast<double>(Stream.GetFraction()) * TotalWeight;
		double Accum = 0.0;
		int32 LastPositiveId = INDEX_NONE;
		for (int32 i = 0; i < CandidateIds.Num(); ++i)
		{
			const float W = CandidateWeights[i];
			if (W <= 0.0f)
			{
				continue;
			}
			LastPositiveId = CandidateIds[i];
			Accum += static_cast<double>(W);
			if (Sample <= Accum)
			{
				return CandidateIds[i];
			}
		}
		return LastPositiveId;
	}
}

/**
 * 关卡外部出入口定义（锚定在红框固定段外缘，跨蓝框渠化重建与多关拼接 100% 稳定）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficGateDefinition
{
	GENERATED_BODY()

	/** 关卡内唯一稳定标识（如 "East"、"Gate_A"、"BlockB_East"） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "出入口唯一标识"))
	FName GateId = NAME_None;

	/** 面向编辑器视口标牌与目的地选择的唯一短标签代号（如 "A"、"B"、"C"、"D"、"公司"） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "终点标签代号"))
	FString ShortCode;

	/** 面向玩家显示的中文方位或地名 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "显示名称"))
	FText DisplayName;

	/** 用于读题面板、视口终点标牌与去向色标的主题色 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "方向辨识色"))
	FLinearColor AccentColor = FLinearColor(0.12f, 0.48f, 0.88f, 1.0f);

	/** 红框固定段外缘锚点世界坐标 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "红框外缘锚点坐标"))
	FVector WorldAnchorLocation = FVector::ZeroVector;

	/** 锚点匹配半径容差（cm，默认覆盖标准双向 4~8 车道红框断面宽度） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "锚点匹配半径(cm)", ClampMin = "200.0", Units = "cm"))
	float AnchorMatchRadiusCm = 2500.0f;

	/** 本发车点的后续稳态补充车流独立流控配置（开关 / 间隔覆写 / 去向权重 / 车型权重） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "后续发车流控配置"))
	FTrafficGateSupplementFlowConfig SupplementFlow;

	FText GetFormattedLabel() const
	{
		const FText BaseName = DisplayName.IsEmpty() ? FText::FromName(GateId) : DisplayName;
		if (!ShortCode.IsEmpty())
		{
			return FText::FromString(FString::Printf(TEXT("[%s] %s"), *ShortCode, *BaseName.ToString()));
		}
		return BaseName;
	}
};

/**
 * 红框外围单条入口车道的精确几何锚点（供红框预置先头部队与外缘发车台严格对齐真实车道中心线）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficGateEntryLaneAnchor
{
	GENERATED_BODY()

	/** 对应 FZoneGraphStorage::Lanes 下标 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "入口车道索引"))
	int32 LaneIndex = INDEX_NONE;

	/** 该车道起点世界坐标（LanePoints[PointsBegin]） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车道起点坐标"))
	FVector StartPosition = FVector::ZeroVector;

	/** 该车道起点单位水平驶入切线 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车道驶入切线"))
	FVector StartForward = FVector::ForwardVector;

	/** 该车道物理宽度（cm） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车道宽度(cm)"))
	float LaneWidthCm = 350.0f;

	/** 该红框入口车道物理总长（cm） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车道总长(cm)"))
	float LaneLengthCm = 0.0f;

	/** 允许在入口路段安全停放预置车辆的最远沿线距离（cm，仅距停止线留安全距，其余全段可填满） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "安全预置终点距离(cm)"))
	float SafePreplaceEndDistCm = 0.0f;

	/** 从外围入口车道起点一路向路口停止线推进的连续路段车道链（未切分时为单元素；已切分红框->过渡->蓝框时按序串接） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "进路口连续车道链"))
	TArray<int32> ApproachChainLaneIndices;

	/** 整条进路口连续车道链可供预置排车的累计总长度（cm，已扣除停止线前安全缓冲） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "进路口可用总长(cm)"))
	float ApproachTotalLengthCm = 0.0f;
};

/**
 * 路网构建或发布后，运行时解析得到的外部出入口物理车道绑定
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficResolvedGateBinding
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "出入口标识"))
	FName GateId = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "终点标签代号"))
	FString ShortCode;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "显示名称"))
	FText DisplayName;

	FText GetFormattedLabel() const
	{
		const FText BaseName = DisplayName.IsEmpty() ? FText::FromName(GateId) : DisplayName;
		if (!ShortCode.IsEmpty())
		{
			return FText::FromString(FString::Printf(TEXT("[%s] %s"), *ShortCode, *BaseName.ToString()));
		}
		return BaseName;
	}

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "方向辨识色"))
	FLinearColor AccentColor = FLinearColor::White;

	/** 锚定到的红框固定段 ZoneIndex */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "所属红框路段索引"))
	int32 FixedTrunkZoneIndex = INDEX_NONE;

	/** 解析后的整条横断面外缘参考世界坐标 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "解析外缘坐标"))
	FVector ResolvedAnchorLocation = FVector::ZeroVector;

	/** 仅包含进口道半幅的外缘中心世界坐标（用于半幅发车台，彻底避开对向出口道） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "进口道半幅中心坐标"))
	FVector EntryHalfAnchorLocation = FVector::ZeroVector;

	/** 仅包含进口道半幅的物理总宽度（cm） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "进口道半幅宽度(cm)"))
	float EntryHalfWidthCm = 700.0f;

	/** 车辆从该 Gate 驶入路网的单位水平方向（入口车道起点切线均值） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "驶入方向"))
	FVector InwardDirection = FVector::ForwardVector;

	/** 沿该 Gate 横断面的右侧单位方向（Cross(Up, InwardDirection)） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "横断面右向"))
	FVector CrossSectionRight = FVector::RightVector;

	/** 该外围红框断面的估算物理总宽（cm） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "红框断面总宽(cm)"))
	float EstimatedSectionWidthCm = 1400.0f;

	/** 该 Gate 上无 Incoming 链接的外围发车入口车道列表（按固定槽位序升序） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "入口发车车道列表"))
	TArray<int32> EntryLaneIndices;

	/** 按横断面右向轴有序排列的入口车道精确几何锚点列表（列下标直接对应发车台车道列） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "入口车道几何锚点列表"))
	TArray<FTrafficGateEntryLaneAnchor> EntryLaneAnchors;

	/** 该 Gate 上无 Outgoing 链接的外围到达出口车道列表（按固定槽位序升序） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "出口到达车道列表"))
	TArray<int32> ExitLaneIndices;

	/** 从 FTrafficGateDefinition 透传的本发车点后续稳态流控配置 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "后续发车流控配置"))
	FTrafficGateSupplementFlowConfig SupplementFlow;

	bool HasEntryLanes() const { return !EntryLaneIndices.IsEmpty(); }
	bool HasExitLanes() const { return !ExitLaneIndices.IsEmpty(); }
	bool IsValidBinding() const { return GateId != NAME_None && (HasEntryLanes() || HasExitLanes()); }
};

/**
 * 单条 OD（起点-目标出口）发车波次需求
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficODWaveEntry
{
	GENERATED_BODY()

	/** 起点出入口标识（Origin） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "起点入口(O)"))
	FName OriginGateId = NAME_None;

	/** 目标出口标识（Destination） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "目标出口(D)"))
	FName TargetGateId = NAME_None;

	/** 车型下标（对应 UTrafficSimulationConfig::VehicleTypes；<0 表示按权重确定性抽样） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "车型下标(-1按权重)"))
	int32 VehicleTypeIndex = -1;

	/** 可选的波次车型资产软引用（VehicleTypeIndex >= 0 时优先按资产路径匹配防换表错位） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "波次车型资产引用"))
	TSoftObjectPtr<UMassEntityConfigAsset> VehicleConfigAsset;

	/** 本波次发车总辆数 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "车辆数量", ClampMin = "1"))
	int32 VehicleCount = 10;

	/** 本波次首车发车逻辑时刻（秒，相对运行开始 t=0） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "起始发车时刻(秒)", ClampMin = "0.0", Units = "s"))
	float StartTimeSeconds = 0.0f;

	/** 本波次内相邻发车逻辑间隔（秒） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "发车间隔(秒)", ClampMin = "0.5", Units = "s"))
	float IntervalSeconds = 2.0f;

	/** 可多选叠加的波次车辆个性标签位掩码（爱加塞 / 实习车 / 龟速慢车 / 抢黄灯 / 紧急优先） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "波次车辆个性标签", Bitmask, BitmaskEnum = "/Script/TrafficSIm.ETrafficVehicleBehaviorTags"))
	int32 BehaviorTagFlags = 0;

	/** 波次展示标签（供读题时间轴与高峰脉冲提示使用） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "波次标签"))
	FText WaveLabel;
};

/**
 * 展开后的确定性逐车排班条目（按 ScheduledSpawnTime -> WaveIndex -> IndexInWave 严格排序）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficScheduledVehicle
{
	GENERATED_BODY()

	/** 本轮运行唯一稳定编号（1..TotalScheduledCount，严禁复用） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车辆运行编号"))
	int32 VehicleRunId = INDEX_NONE;

	/** 是否为本关专属主角通勤车 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "是否主角通勤车"))
	bool bIsPlayerHeroVehicle = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "起点入口标识"))
	FName OriginGateId = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "目标出口标识"))
	FName TargetGateId = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "起点出入口索引"))
	int32 OriginGateIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "目标出口索引"))
	int32 TargetGateIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "车型下标"))
	int32 VehicleTypeIndex = 0;

	/** 预定发车逻辑时刻（秒）；若入口净空暂时不足则顺延至首个可用固定子步 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "预定发车时刻(秒)"))
	float ScheduledSpawnTime = 0.0f;

	/** 来源波次下标（用于排序平手决胜与读题高亮） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "来源波次下标"))
	int32 WaveIndex = INDEX_NONE;

	/** 波次内序号（0-based） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "波次内序号"))
	int32 IndexInWave = 0;

	/** 确定性车漆采样值 [0.05..0.95]（编辑态预摆 ISM 与运行态 Mass ISM 共享同一值，零变色） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|OD", meta = (DisplayName = "固定车漆色阶"))
	float PaintRandomFraction = 0.5f;

	/** 若来源于编辑器手动摆放列表，记录其在 ExplicitPlacedVehicles 中的下标（否则 INDEX_NONE） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "显式摆车源下标"))
	int32 ExplicitPlacementIndex = INDEX_NONE;

	/** 可叠加的车辆个性标签位掩码（ETrafficVehicleBehaviorTags） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "行为个性标签"))
	int32 BehaviorTagFlags = 0;
};

/**
 * 由关卡车辆可视化摆放编辑器烘焙产出的单辆显式摆车纯数据规格：
 * - 不持久化易变的 ZoneGraph ZoneIndex/LaneIndex；
 * - 通过 (OriginGateId, LockedLaneColumnIndex, DistBackFromStopLineCm) 语义锚点 + AuthoredWorldLocation 几何兜底，
 *   实现跨路网重建与组合关拼接 100% 稳定重绑。
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficPlacedVehicleSpec
{
	GENERATED_BODY()

	/** 编辑器内唯一稳定标识（用于反向还原 Marker、差量更新与日志定位） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "摆放槽位GUID"))
	FGuid PlacementGuid;

	/** 是否为本关唯一主角通勤车 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "是否主角通勤车"))
	bool bIsPlayerHeroVehicle = false;

	/** 车型下标（对应 UTrafficSimulationConfig::VehicleTypes） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "车型下标", ClampMin = "0"))
	int32 VehicleTypeIndex = 0;

	/** 可选的车型资产软引用（防止调整 VehicleTypes 顺序错位，优先按路径匹配回退下标） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "车型资产引用"))
	TSoftObjectPtr<UMassEntityConfigAsset> VehicleConfigAsset;

	/** 所在入口出入口标识（摆在内部非入口路段时可为空，运行时按几何坐标近邻吸附） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "所属起点入口(O)"))
	FName OriginGateId = NAME_None;

	/** 目的地出口标识（对应 FTrafficGateDefinition::GateId） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "目的地出口(D)"))
	FName TargetGateId = NAME_None;

	/** 语义锚点 1：在 OriginGate 入口断面中的有序车道列下标 [0..EntryLaneCount-1] */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "锁定进口道列下标"))
	int32 LockedLaneColumnIndex = INDEX_NONE;

	/** 语义锚点 2：距该进口道停止线前缘的倒推距离（cm） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "距停止线倒推距离(cm)", ClampMin = "0.0", Units = "cm"))
	float DistBackFromStopLineCm = 500.0f;

	/** 几何兜底锚点：编辑器中最终吸附后的世界坐标与朝向 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "烘焙世界坐标"))
	FVector AuthoredWorldLocation = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "烘焙世界朝向"))
	FRotator AuthoredWorldRotation = FRotator::ZeroRotator;

	/** 确定性固定车漆色阶 [0.05..0.95]（编辑器、游戏编辑态与运行态三端一致） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "固定车漆色阶", ClampMin = "0.05", ClampMax = "0.95"))
	float PaintRandomFraction = 0.5f;

	/** 车辆行为角色覆盖 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "车辆行为角色"))
	ETrafficVehicleRole VehicleRoleOverride = ETrafficVehicleRole::StandardCommuter;

	/** 可多选叠加的个性标签位掩码（爱加塞 / 实习车 / 龟速慢车 / 抢黄灯 / 紧急优先） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "车辆个性标签", Bitmask, BitmaskEnum = "/Script/TrafficSIm.ETrafficVehicleBehaviorTags"))
	int32 BehaviorTagFlags = 0;

	/** 策划备注 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "策划备注"))
	FString AuthorNote;
};

/**
 * 本关专属主角通勤车配置（独立显式声明，便于配置出发口、目标出口与夹入车流的发车时刻）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficHeroVehicleSpec
{
	GENERATED_BODY()

	/** 是否启用主角通勤车（战役解谜关为 true；默认 false 保持纯社会车配置与旧测试兼容） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "启用主角通勤车"))
	bool bEnabled = false;

	/** 主角出发入口标识（Origin） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角出发入口(O)"))
	FName OriginGateId = NAME_None;

	/** 公司方向目标出口标识（Destination） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角目标出口(D)"))
	FName TargetGateId = NAME_None;

	/** 主角专属车型下标（对应 UTrafficSimulationConfig::VehicleTypes） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角车型下标", ClampMin = "0"))
	int32 VehicleTypeIndex = 0;

	/** 主角发车逻辑时刻（秒，相对运行开始 t=0） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角发车时刻(秒)", ClampMin = "0.0", Units = "s"))
	float ScheduledSpawnTime = 12.0f;

	/** 面向玩家显示的称号（如 "我的通勤车"） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角车显示名称"))
	FText DisplayName;

	/** 主角专属高亮色（默认清晨暖琥珀黄 #F5A623） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角标识色"))
	FLinearColor HeroAccentColor = FLinearColor(0.96f, 0.65f, 0.14f, 1.0f);

	/** 主角车漆采样值 [0.05..0.95]（预览与实车严格锁定同一车漆） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角固定车漆色阶", ClampMin = "0.05", ClampMax = "0.95"))
	float HeroPaintFraction = 0.16f;
};

/**
 * 由玩法层配置并下发给 TrafficSIm 的完整单轮 OD 需求排班包
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficDemandSchedule
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "确定性随机种子"))
	int32 RandomSeed = 1337;

	/** 初始路面车阵起步后，是否按固定随机种子持续在各外围入口生成确定性补充社会车流（无需发车台，重跑 100% 一致） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "启用确定性种子后续补充车流"))
	bool bEnableDeterministicSupplementFlow = true;

	/** 后续补充社会车的单口基础发车间隔（秒） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "后续补充车流间隔(秒)", ClampMin = "0.6", Units = "s"))
	float SupplementSpawnIntervalSeconds = 2.8f;

	/** 单辆社会车因玩家改道被迫偏离导航驶入错误出口时的扣分值 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Scoring", meta = (DisplayName = "单车偏航扣分", ClampMin = "0"))
	int32 DetourPenaltyPerVehicle = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "外部出入口定义"))
	TArray<FTrafficGateDefinition> Gates;

	/** 主角通勤车配置（启用时自动合入确定性总排班序列） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Hero", meta = (DisplayName = "主角通勤车配置"))
	FTrafficHeroVehicleSpec HeroVehicle;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|OD", meta = (DisplayName = "OD发车波次列表"))
	TArray<FTrafficODWaveEntry> Waves;

	/** 由关卡摆车编辑器自动烘焙生成的显式手动摆车列表（优先作为 t=0 精准初始路面车阵） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "编辑器显式摆车列表"))
	TArray<FTrafficPlacedVehicleSpec> ExplicitPlacedVehicles;

	/** 当 ExplicitPlacedVehicles 非空时，优先使用手动摆放的精确路面车阵 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "优先使用显式摆车车阵"))
	bool bPreferExplicitPlacedVehicles = true;

	/** 使用显式摆车车阵时，是否同时叠加 Waves 中的定时波次车（默认关闭以免干扰手摆关卡节奏） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|LevelAuthoring", meta = (DisplayName = "显式摆车后叠加定时波次"))
	bool bIncludeWavesAfterExplicitVehicles = false;
};

/**
 * 车辆生命周期终结原因（严格互斥，每辆车有且仅有一次主终态归属）
 */
UENUM(BlueprintType)
enum class ETrafficVehicleFinishReason : uint8
{
	/** 正常抵达预设目标出口（唯一计入已到达的合法状态） */
	ArrivedAtTarget      UMETA(DisplayName = "抵达目标出口"),

	/** 偏离导航：因玩家改道迫使车辆按当前车道箭头驶离了非原目标出口（社会车计扣分，主角车判打卡失败） */
	DetouredWrongExit    UMETA(DisplayName = "偏离导航(误入出口)"),

	/** 断路受阻：所在车道彻底无合法出向转向路径（如整边封死），停在路口停止线 */
	BlockedByBrokenRoute UMETA(DisplayName = "断路受阻"),

	/** 死锁滞留：路径连通但因队列溢回或互锁超时停滞（FreezeTime >= MaxFreezeTime） */
	DeadlockedStall      UMETA(DisplayName = "死锁滞留"),

	/** 冲突事故：路口内发生 2D OBB 碰撞并触发物理事故接管 */
	CrashedInConflict    UMETA(DisplayName = "冲突碰撞事故"),

	/** 受控清理：玩家中断运行或切回编辑态触发清场（严禁计入到达或异常） */
	ClearedByEditReset   UMETA(DisplayName = "编辑重置清理")
};

/**
 * 单辆车进入终态时的结构化上报事件
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficVehicleFinishEvent
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "车辆运行编号"))
	int32 VehicleRunId = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "是否主角通勤车"))
	bool bIsPlayerHeroVehicle = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "车辆ID"))
	FName VehID = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "终结原因"))
	ETrafficVehicleFinishReason Reason = ETrafficVehicleFinishReason::ClearedByEditReset;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "起点入口"))
	FName OriginGateId = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "目标出口"))
	FName TargetGateId = NAME_None;

	/** 实际驶离的外部出口标识（偏航时与 TargetGateId 不同） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "实际驶离出口"))
	FName ActualExitGateId = NAME_None;

	/** 本次事件产生的积分扣除（如社会车偏离导航扣分） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "事件扣分"))
	int32 ScorePenalty = 0;

	/** 发生终态时的逻辑仿真时刻（秒，t=0 为开跑时刻） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "终结逻辑时刻(秒)"))
	float FinishLogicalTime = 0.0f;

	/** 该车累计等待时长（等红灯 + 排队低速静止时长，秒） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "累计等待时长(秒)"))
	float TotalWaitTime = 0.0f;

	/** 该车全程启停次数 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "启停次数"))
	int32 StopStartCount = 0;

	/** 异常或到达发生位置（供卡牌/结算点击聚焦镜头） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "事件世界坐标"))
	FVector WorldLocation = FVector::ZeroVector;

	/** 异常发生所在路口 ZoneIndex（无法定位时为 INDEX_NONE） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "所在路口索引"))
	int32 IntersectionZoneIndex = INDEX_NONE;

	/** 异常发生所在路口边 EntryId（无法定位时为 INDEX_NONE） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "所在路口边索引"))
	int32 EdgeEntryId = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "事件说明"))
	FText DetailMessage;
};

/**
 * 本轮运行的实时遥测聚合快照（由 UTrafficSimSubsystem 维护并对外广播）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficRunTelemetrySnapshot
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "已推进逻辑时长(秒)"))
	float ElapsedSimTime = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "计划总车数"))
	int32 TotalScheduledCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "尚未发车数"))
	int32 PendingSpawnCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "正常在途车数"))
	int32 ActiveInWorldCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "合法抵达目标出口数"))
	int32 ArrivedCount = 0;

	/** 因玩家修改车道箭头被迫驶入非目标出口的社会车数 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "偏离导航车辆数"))
	int32 DetouredCount = 0;

	/** 本轮因社会车偏离导航累计扣除的总积分 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "偏航累计扣分"))
	int32 TotalDetourPenaltyPoints = 0;

	/** 主角通勤车是否因偏航驶入非公司目标出口导致打卡失败 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "主角是否偏航失败"))
	bool bHeroDetouredWrongExit = false;

	/** 主角通勤车是否已合法抵达公司目标出口 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "主角是否已打卡"))
	bool bHeroArrivedAtTarget = false;

	/** 主角打卡用时 T_hero（秒，<0 表示尚未抵达） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "主角打卡耗时T_hero(秒)"))
	float HeroArrivalTime = -1.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "断路受阻车数"))
	int32 BrokenRouteCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "死锁滞留车数"))
	int32 DeadlockedCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "冲突碰撞涉事车数"))
	int32 CrashedCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "首车到达时刻(秒)"))
	float FirstArrivalTime = -1.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "末车到达时刻T_last(秒)"))
	float LastArrivalTime = -1.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "全车累计等待时长(秒)"))
	float CumulativeWaitTime = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "单车最长等待时长(秒)"))
	float MaxSingleVehicleWaitTime = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "全车总启停次数"))
	int32 TotalStopStartCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Telemetry", meta = (DisplayName = "异常事件明细"))
	TArray<FTrafficVehicleFinishEvent> IncidentRecords;

	void Reset(const int32 InTotalScheduledCount = 0)
	{
		ElapsedSimTime = 0.0f;
		TotalScheduledCount = FMath::Max(0, InTotalScheduledCount);
		PendingSpawnCount = TotalScheduledCount;
		ActiveInWorldCount = 0;
		ArrivedCount = 0;
		DetouredCount = 0;
		TotalDetourPenaltyPoints = 0;
		bHeroDetouredWrongExit = false;
		bHeroArrivedAtTarget = false;
		HeroArrivalTime = -1.0f;
		BrokenRouteCount = 0;
		DeadlockedCount = 0;
		CrashedCount = 0;
		FirstArrivalTime = -1.0f;
		LastArrivalTime = -1.0f;
		CumulativeWaitTime = 0.0f;
		MaxSingleVehicleWaitTime = 0.0f;
		TotalStopStartCount = 0;
		IncidentRecords.Reset();
	}

	/** 守恒校验：全部非清理归属车辆之和必须严格等于计划总车数 */
	bool IsAccountingConsistent() const
	{
		return (PendingSpawnCount + ActiveInWorldCount + ArrivedCount + DetouredCount
			+ BrokenRouteCount + DeadlockedCount + CrashedCount) == TotalScheduledCount;
	}

	/** 全部计划车辆是否均已落入终态 */
	bool AreAllVehiclesResolved() const
	{
		return TotalScheduledCount > 0 && PendingSpawnCount == 0 && ActiveInWorldCount == 0;
	}

	bool HasAnyIncident() const
	{
		return BrokenRouteCount > 0 || DeadlockedCount > 0 || CrashedCount > 0 || bHeroDetouredWrongExit;
	}
};
