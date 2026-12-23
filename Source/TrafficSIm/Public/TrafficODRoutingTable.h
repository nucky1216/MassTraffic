// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "TrafficODTypes.h"
#include "ZoneGraphTypes.h"

/**
 * 纯数据层确定性 OD（Origin-Destination）路由与反向可达表：
 * - 将关卡红框外缘出入口定义稳定绑定至 FZoneGraphStorage 外围入口/出口车道；
 * - 离线/重建后执行一次多源反向 BFS，构建扁平连续数组 MinHopsFlat 与 NextIntersectionTurnMaskFlat；
 * - 运行期提供 O(1) 可达性查询、红框多车道确定性发车选道、过渡段/路口下一跳确定性寻路与波次排班展开。
 */
class TRAFFICSIM_API FTrafficODRoutingTable
{
public:
	static constexpr uint16 UnreachableHops = MAX_uint16;

	/** 运行时调试与回退 CVar 开关查询 */
	static bool IsScheduledDemandEnabled();
	static bool IsDebugDrawGatesAndRoutesEnabled();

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

	/** O(1) 查询从 LaneIndex 到 TargetGateIndex 的最短车道跳数（不可达返回 UnreachableHops） */
	uint16 GetMinHopsToGate(int32 LaneIndex, int32 TargetGateIndex) const;

	/** O(1) 查询从 LaneIndex 能否合法抵达 TargetGateIndex */
	bool IsLaneReachableToGate(int32 LaneIndex, int32 TargetGateIndex) const
	{
		return GetMinHopsToGate(LaneIndex, TargetGateIndex) != UnreachableHops;
	}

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

	/** 长度为 CachedLaneCount * ResolvedGates.Num() 的扁平连续查找表 */
	TArray<uint16> MinHopsFlat;
	TArray<int32> NextIntersectionTurnMaskFlat;
};
