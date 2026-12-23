// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "TrafficODTypes.h"
#include "ZoneGraphTypes.h"

/** 单车当前位置经分区自主变道规则评估后的目标可达性状态 */
enum class EODLaneChangeFeasibility : uint8
{
	/** 当前车道沿 Outgoing 即可直达目标出口，无需变道 */
	DirectReachable = 0,
	/** 当前车道不可直达，但处于虚线允许变道区（或爱加塞权限内）且剩余距离足以自主变道切入可达车道 */
	ReachableViaLaneChange,
	/** 同路段存在可达相邻车道，但当前已进入实线禁止变道区或剩余变道距离不足，发车后将偏航 */
	BlockedBySolidLineOrDistance,
	/** 整条路段所有同向车道均无法通往目标出口（方向被封死），将偏航或死胡同 */
	UnreachableOnRoad
};

/** O(1) 车道级导航与分区变道建议查询结果 */
struct TRAFFICSIM_API FTrafficLaneChangeAdvice
{
	/** 最少需要变道次数（0=当前车道直达；1..N=需跨道次数；255=整条路不可达） */
	uint8 RequiredLaneChanges = MAX_uint8;

	/** 当前路段推荐的一步横向变道方向（-1=向左变道，0=保持当前车道或不可达，+1=向右变道） */
	int8 RecommendedShiftDir = 0;

	/** 推荐切入的相邻同向车道索引（无推荐时为 INDEX_NONE） */
	int32 NextAdjacentLaneIndex = INDEX_NONE;

	/** 本车道末端至前方最近路口边界的下游累计距离（cm；出口段无前方路口时为 FLT_MAX） */
	float DistToIntersectionFromEndCm = FLT_MAX;

	/** 车辆当前位置至前方最近路口边界的纵向总距离（cm；无前方路口时为 FLT_MAX） */
	float TotalDistToIntersectionCm = FLT_MAX;

	/** 本车在当前位置下的有效实线禁变道边界距离（cm，已计入停止线退让与爱加塞个性标签） */
	float EffectiveSolidBoundaryCm = 0.0f;

	/** 分区变道可行性结论 */
	EODLaneChangeFeasibility Feasibility = EODLaneChangeFeasibility::UnreachableOnRoad;
};

/**
 * 纯数据层确定性 OD（Origin-Destination）路由与车道级导航反向可达表：
 * - 将关卡红框外缘出入口定义稳定绑定至 FZoneGraphStorage 外围入口/出口车道；
 * - 离线/重建后执行多源反向 BFS（直达跳数）与分层变道代价反向搜索（同向相邻换道导航）；
 * - 运行期提供 O(1) 可达性查询、分区自主变道建议、红框多车道确定性发车选道、过渡段/路口下一跳寻路与波次排班展开。
 */
class TRAFFICSIM_API FTrafficODRoutingTable
{
public:
	static constexpr uint16 UnreachableHops = MAX_uint16;
	static constexpr uint8 UnreachableLaneChanges = MAX_uint8;

	/** 运行时调试与回退 CVar 开关查询 */
	static bool IsScheduledDemandEnabled();
	static bool IsDebugDrawGatesAndRoutesEnabled();

	/** 分区自主变道全局规则参数（CVar 统一真源，运行期与编辑器诊断共用） */
	static bool IsAutonomousLaneChangeEnabled();
	static float GetSolidApproachLineLengthCm();
	static float GetStopLineSetbackCm();
	static float GetMinDistPerLaneChangeCm();
	static float GetAggressiveCutterKeepOutCm();

	/** 生成唯一默认终点短代号（0->A, 1->B, ..., 25->Z, 26->G1） */
	static FString MakeDefaultGateShortCode(int32 GateIndex);

	/** 返回 12 色高区分度出入口辨识色 */
	static FLinearColor GetDefaultGatePaletteColor(int32 GateIndex);

	void Reset();

	bool IsBuilt() const { return bIsBuilt; }
	int32 GetLaneCount() const { return CachedLaneCount; }
	int32 GetGateCount() const { return ResolvedGates.Num(); }

	const TArray<FTrafficResolvedGateBinding>& GetResolvedGates() const { return ResolvedGates; }
	const FTrafficResolvedGateBinding* GetResolvedGate(int32 GateIndex) const;
	int32 FindGateIndexById(FName GateId) const;

	/**
	 * 从 FZoneGraphStorage 的外围红框端点自动聚类发现默认出入口定义（按东南西北方位命名），
	 * 供关卡初始建档或未显式手填 Gates 时兜底使用。
	 */
	static void AutoDiscoverDefaultGates(
		const FZoneGraphStorage& Storage,
		TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots,
		TArray<FTrafficGateDefinition>& OutGates,
		FZoneGraphTag OptionalConnectorTag = FZoneGraphTag::None,
		const FZoneGraphTagFilter* OptionalIntersectionFilter = nullptr,
		float EndpointClusterRadiusCm = 2500.0f);

	/**
	 * 基于当前路网与外部出入口定义构建 Gate 绑定与全图反向可达表（毫秒级、零每帧寻路开销）。
	 * 若 InGates 为空，将自动调用 AutoDiscoverDefaultGates 生成默认出入口。
	 */
	bool Rebuild(
		const FZoneGraphStorage& Storage,
		TConstArrayView<FTrafficGateDefinition> InGates,
		TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots = TConstArrayView<FZoneShapeSnapshot>(),
		FZoneGraphTag OptionalConnectorTag = FZoneGraphTag::None,
		const FZoneGraphTagFilter* OptionalIntersectionFilter = nullptr,
		FString* OutError = nullptr);

	/** O(1) 查询某条车道是否为外围到达出口车道；若是则返回其所属 GateIndex，否则返回 INDEX_NONE */
	int32 GetExitGateIndexForLane(int32 LaneIndex) const;

	/** O(1) 查询某条车道是否为外围发车入口车道；若是则返回其所属 GateIndex，否则返回 INDEX_NONE */
	int32 GetEntryGateIndexForLane(int32 LaneIndex) const;

	/** O(1) 查询某条车道是否位于路口多边形 Zone 内部 */
	bool IsIntersectionLane(int32 LaneIndex) const;

	/** O(1) 查询某条车道是否位于红框/蓝框 2 点过渡段 Polygon 内部 */
	bool IsTransitionLane(int32 LaneIndex) const;

	/** O(1) 查询指定车道的缓存长度（cm） */
	float GetCachedLaneLength(int32 LaneIndex) const;

	/** O(1) 查询指定车道的同向相邻车道（ShiftDir < 0 为左，> 0 为右；无则返回 INDEX_NONE） */
	int32 GetAdjacentSameDirLane(int32 LaneIndex, int8 ShiftDir) const;

	/** O(1) 查询指定车道末端至最近前方路口边界的下游累计长度（cm；下游无路口时返回 FLT_MAX） */
	float GetDistToNextIntersectionFromEnd(int32 LaneIndex) const;

	/** O(1) 查询从 LaneIndex 到 TargetGateIndex 的最短车道跳数（不可达返回 UnreachableHops） */
	uint16 GetMinHopsToGate(int32 LaneIndex, int32 TargetGateIndex) const;

	/** O(1) 查询从 LaneIndex 能否不经变道直接合法抵达 TargetGateIndex */
	bool IsLaneReachableToGate(int32 LaneIndex, int32 TargetGateIndex) const
	{
		return GetMinHopsToGate(LaneIndex, TargetGateIndex) != UnreachableHops;
	}

	/** O(1) 查询从 LaneIndex 抵达 TargetGateIndex 最少需要的同向变道次数（0=直达，UnreachableLaneChanges=全路不可达） */
	uint8 GetMinLaneChangesToGate(int32 LaneIndex, int32 TargetGateIndex) const;

	/** O(1) 查询从 LaneIndex 抵达 TargetGateIndex 在当前路段推荐的一步变道方向（-1=左，0=保持/不可达，+1=右） */
	int8 GetRecommendedLaneShiftDir(int32 LaneIndex, int32 TargetGateIndex) const;

	/**
	 * 可选绑定场景材质实测的实线长度与停止线退让距离（cm，传 <0 则清除覆写并回退全局 CVar 默认值），
	 * 实现画面白实线与自主变道禁区的厘米级单源同步。
	 */
	void SetRoadMarkingBoundsOverrideCm(float InSolidApproachLenCm, float InStopLineSetbackCm);
	float GetEffectiveSolidApproachLineLengthCm() const;
	float GetEffectiveStopLineSetbackCm() const;

	/**
	 * O(1) 综合评估某辆车在 (LaneIndex, LeftDistanceCm) 处的分区自主变道可行性与一步目标车道。
	 * 运行期变道处理器、编辑器摆车校验与编辑态草稿预览统一调用此真源，避免逻辑漂移。
	 */
	FTrafficLaneChangeAdvice EvaluateLaneChangeAdvice(
		int32 LaneIndex,
		float LeftDistanceCm,
		int32 TargetGateIndex,
		int32 BehaviorTagFlags = 0) const;

	/**
	 * O(1) 查询从 LaneIndex 出发前往 TargetGateIndex 时，在前方最近路口需要执行的允许转向掩码
	 * （EZoneLaneTurnFlags 位组合；不可达或无需经过路口时返回 0），可直接赋值给 DesiredTurnMask。
	 */
	int32 GetNextIntersectionTurnMask(int32 LaneIndex, int32 TargetGateIndex) const;

	/**
	 * 确定性选择当前车道的下一跳车道以抵达 TargetGateIndex：
	 * - 严格只保留可达 TargetGateIndex 的 Outgoing 候选；
	 * - 优先最短跳数层（MinHops 最小），同层按队列负载最少 -> 确定性 TieBreakSeed 唯一决胜；
	 * - 若无任何可达后继则返回 INDEX_NONE（由调用方判定为停止线断路受阻）。
	 */
	int32 ChooseNextLaneForTargetGate(
		const FZoneGraphStorage& Storage,
		int32 CurLaneIndex,
		int32 TargetGateIndex,
		TFunctionRef<int32(int32)> GetLaneQueueCount,
		int32 TieBreakSeed = 0,
		TArray<int32>* OutReachableCandidates = nullptr) const;

	/**
	 * 红框外围入口多车道确定性发车选道：
	 * - 优先从可合法抵达 TargetGateIndex 的入口车道中挑选有净空且排队最短的车道（平手取槽位下标最小）；
	 * - 若整条入口均无法抵达目标出口（被蓝框禁转封死），置 OutIsRouteReachable = false，
	 *   但仍从全部有净空的入口车道按最短队列发出车辆，使车辆在断路路口停止线显性驻停暴露问题；
	 * - 若当前所有合格入口均净空不足，返回 INDEX_NONE 顺延至下一个固定子步。
	 */
	int32 ChooseSpawnLaneForOriginGate(
		int32 OriginGateIndex,
		int32 TargetGateIndex,
		TFunctionRef<bool(int32)> IsLaneClearForSpawn,
		TFunctionRef<int32(int32)> GetLaneQueueCount,
		bool& OutIsRouteReachable) const;

	/**
	 * 将关卡显式摆车与 OD 波次需求确定性展开为逐车排班序列（分配 1..N 连续 VehicleRunId）。
	 */
	static bool ExpandDemandSchedule(
		const FTrafficDemandSchedule& Schedule,
		const FTrafficODRoutingTable& RoutingTable,
		TConstArrayView<float> VehicleTypeWeights,
		TArray<FTrafficScheduledVehicle>& OutScheduledVehicles,
		FString& OutError,
		TFunctionRef<int32(const TSoftObjectPtr<UMassEntityConfigAsset>&, int32)> ResolveExplicitVehicleType =
			[](const TSoftObjectPtr<UMassEntityConfigAsset>&, const int32 FallbackIdx) { return FallbackIdx; });

private:
	int32 FlatIndex(const int32 LaneIndex, const int32 GateIndex) const
	{
		return LaneIndex * ResolvedGates.Num() + GateIndex;
	}

	static void IdentifyIntersectionAndTransitionZones(
		const FZoneGraphStorage& Storage,
		TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots,
		FZoneGraphTag OptionalConnectorTag,
		const FZoneGraphTagFilter* OptionalIntersectionFilter,
		TBitArray<>& OutIsIntersectionZone,
		TBitArray<>& OutIsTransitionZone);

	bool bIsBuilt = false;
	int32 CachedLaneCount = 0;

	TArray<FTrafficResolvedGateBinding> ResolvedGates;
	TMap<FName, int32> GateIdToIndex;

	/** 长度为 CachedLaneCount 的扁平只读辅助表 */
	TArray<int32> LaneToEntryGateIndex;
	TArray<int32> LaneToExitGateIndex;
	TBitArray<> LaneIsIntersectionBits;
	TBitArray<> LaneIsTransitionBits;
	TArray<int32> LaneLeftAdjacent;
	TArray<int32> LaneRightAdjacent;
	TArray<float> LaneLengthCache;
	TArray<float> LaneDistToNextIntersectionFromEnd;

	/** 长度为 CachedLaneCount * ResolvedGates.Num() 的扁平连续查找表 */
	TArray<uint16> MinHopsFlat;
	TArray<int32> NextIntersectionTurnMaskFlat;
	TArray<uint8> MinLaneChangesFlat;
	TArray<int8> RecommendedShiftDirFlat;

	/** 场景材质实测覆写值（<0 表示未设置，自动回退全局 CVar） */
	float OverrideSolidApproachLengthCm = -1.0f;
	float OverrideStopLineSetbackCm = -1.0f;
};
