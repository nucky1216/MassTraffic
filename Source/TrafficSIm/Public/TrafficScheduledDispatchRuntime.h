// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "Templates/Function.h"
#include "TrafficODRoutingTable.h"
#include "TrafficODTypes.h"
#include "TrafficStagingTypes.h"

struct FMassEntityManager;
struct FZoneGraphStorage;
class UTrafficCollisionCrashSubsystem;

/** 单次固定步长内由排班运行时决策出的待生成车辆条目 */
struct TRAFFICSIM_API FTrafficDispatchSpawnOrder
{
	int32 ScheduleIndex = INDEX_NONE;
	int32 VehicleRunId = INDEX_NONE;
	bool bIsPlayerHeroVehicle = false;
	int32 VehicleTypeIndex = 0;
	int32 OriginGateIndex = INDEX_NONE;
	int32 TargetGateIndex = INDEX_NONE;
	int32 SpawnLaneIndex = INDEX_NONE;
	int32 DesiredTurnMask = 0;
	bool bRouteReachable = true;
	/** 路面预置车辆在 t=0 原地起步时使用精确沿线距离与零初速 */
	bool bUseExplicitSpawnDistance = false;
	float ExplicitSpawnDistanceCm = 0.0f;
	bool bZeroInitialSpeed = false;
	/** 确定性车漆色阶（与编辑态预置车 100% 一致） */
	float PaintRandomFraction = 0.5f;
	/** 车辆个性行为标签位掩码（ETrafficVehicleBehaviorTags） */
	int32 BehaviorTagFlags = 0;
};

/**
 * 确定性分口排班发车与主角追踪状态机（纯 C++ 组合组件，由 UTrafficSimSubsystem 持有，避免 Subsystem 膨胀为上帝类）：
 * - 按 OriginGateIndex 维护分口队列游标，O(K) 构建每个发车台的“接下来待发车辆”与编辑态归并阵容快照；
 * - 按 60Hz 固定子步推进发车逻辑时钟，支持入口净空不足顺延（不丢车、显式标记拥堵卡口）；
 * - 维护主角通勤车全周期 5 态位置快照（发车台待发 / 卡口顺延 / 路网在途 / 事故脱管 / 终态）。
 */
class TRAFFICSIM_API FTrafficScheduledDispatchRuntime
{
public:
	struct FGateDispatchBucket
	{
		int32 GateIndex = INDEX_NONE;
		TArray<int32> ScheduleIndices;
		int32 NextCursor = 0;
		bool bHeadDelayedByCongestion = false;
	};

	void Reset();

	bool HasSchedule() const { return !AllScheduledVehicles.IsEmpty(); }
	float GetElapsedSimTime() const { return ElapsedSimTime; }
	int32 GetTotalScheduledCount() const { return AllScheduledVehicles.Num(); }
	int32 GetHeroScheduleIndex() const { return HeroScheduleIndex; }
	int32 GetHeroVehicleRunId() const { return HeroTrackingSnapshot.VehicleRunId; }
	FMassEntityHandle GetHeroEntityHandle() const { return HeroEntityHandle; }
	const FHeroVehicleTrackingSnapshot& GetHeroTrackingSnapshot() const { return HeroTrackingSnapshot; }
	const TArray<FTrafficScheduledVehicle>& GetAllScheduledVehicles() const { return AllScheduledVehicles; }

	/** 展开需求排班包并构建分口待发桶与主角初始待发态（支持显式手摆车精确落位） */
	bool BuildFromSchedule(
		const FTrafficDemandSchedule& Schedule,
		const FTrafficODRoutingTable& RoutingTable,
		TConstArrayView<float> VehicleTypeWeights,
		FString& OutError,
		const FZoneGraphStorage* OptionalStorage = nullptr,
		TFunctionRef<float(int32)> GetVehicleLengthCm = [](int32) { return 480.0f; },
		TFunctionRef<int32(const TSoftObjectPtr<UMassEntityConfigAsset>&, int32)> ResolveExplicitVehicleType =
			[](const TSoftObjectPtr<UMassEntityConfigAsset>&, const int32 FallbackIdx) { return FallbackIdx; });

	/** 重置回运行起点（t=0，所有游标归零，主角回到发车台/红框待发态） */
	void ResetForNewRun(
		const FTrafficODRoutingTable& RoutingTable,
		const FZoneGraphStorage* OptionalStorage = nullptr,
		TFunctionRef<float(int32)> GetVehicleLengthCm = [](int32) { return 480.0f; });

	/** 路网发布重建后重绑锚点信息，保持初始已停放车辆原地锁死并重检偏航状态（仅被取消的车道做安全回流） */
	void RebindAfterGraphRebuild(
		const FTrafficODRoutingTable& ActiveRoutingTable,
		const FTrafficODRoutingTable* OptionalDraftRoutingTable = nullptr,
		const FZoneGraphStorage* OptionalStorage = nullptr,
		TFunctionRef<float(int32)> GetVehicleLengthCm = [](int32) { return 480.0f; });

	/**
	 * 点击「开始运行」t=0 瞬间消费全部已预置停放在进口道路面上的早高峰车阵（含队尾主角车），
	 * 输出精确的 (LaneIndex, ExplicitSpawnDistanceCm, ZeroInitialSpeed, PaintRandomFraction) 供原地无缝生成 Mass 实车。
	 */
	void ConsumePreplacedVehiclesForRunStart(
		const FTrafficODRoutingTable& RoutingTable,
		TArray<FTrafficDispatchSpawnOrder>& OutSpawnOrders);

	static bool IsFixedTrunkPreplaceEnabled();

	/** 仅更新草稿断路与路面预置车偏航预检缓存（不改变当前运行游标，不挪动已锁死车位） */
	void RefreshDraftReachability(
		const FTrafficODRoutingTable& ActiveRoutingTable,
		const FTrafficODRoutingTable* CandidateDraftRoutingTable,
		const FZoneGraphStorage* OptionalQueryStorage = nullptr);

	/** 同步本轮社会车偏航计数与扣分至主角追踪快照（供顶部胶囊实时提示） */
	void SyncDetourSummary(int32 InDetouredSocialCount, int32 InTotalDetourPenaltyPoints);

	/** 3D 发车台摆放好主角代表车后回传精确槽位变换，供待发态追踪与 F 键定位使用 */
	void SetHeroStagingSlotTransform(const FTransform& SlotTransform);

	/**
	 * 以确定性逻辑步长 StepDt 推进一次发车调度：
	 * 返回本子步需生成的车辆列表，以及状态发生变化（发车或顺延状态翻转）的发车台 GateIndex 列表。
	 */
	void AdvanceFixedStep(
		float StepDt,
		const FTrafficODRoutingTable& RoutingTable,
		TFunctionRef<bool(int32 /*LaneIndex*/, int32 /*VehicleTypeIndex*/)> IsLaneClearForSpawn,
		TFunctionRef<int32(int32 /*LaneIndex*/)> GetLaneQueueCount,
		TArray<FTrafficDispatchSpawnOrder>& OutSpawnOrders,
		TArray<int32>& OutDirtyGateIndices);

	/** 在 SpawnVehiclesBatch 真正创建 Mass 实体后回填实体句柄，若为主角车则立即切入在途态 */
	void NotifyVehicleSpawned(
		int32 VehicleRunId,
		FName VehID,
		FMassEntityHandle EntityHandle,
		int32 SpawnLaneIndex,
		const FTrafficODRoutingTable& RoutingTable);

	/** 车辆进入终态（到达/断路/死锁/碰撞/清理）时更新主角追踪状态 */
	void NotifyVehicleFinished(
		int32 VehicleRunId,
		ETrafficVehicleFinishReason Reason,
		const FVector& WorldLocation);

	/** 碰撞事故发生时按 VehID 或 EntityHandle 同步主角事故态 */
	void NotifyVehicleCollided(
		FName VehID,
		const FVector& ImpactLocation);

	/**
	 * 帧末 O(1) 同步主角车实时位置与进度快照：
	 * - 待发态/顺延态：更新倒计时、排队位次与发车台槽位坐标；
	 * - 在途态：直接读取 HeroEntityHandle 的 Transform/Movement Fragment 计算进度；
	 * - 碰撞态：通过 UTrafficCollisionCrashSubsystem 读取物理事故车实时坐标。
	 */
	bool UpdateHeroTrackingSnapshot(
		const FZoneGraphStorage* Storage,
		const FTrafficODRoutingTable& RoutingTable,
		FMassEntityManager* EntityManager,
		const UTrafficCollisionCrashSubsystem* CrashSubsystem);

	/** O(K) 构建单个外围发车台的完整只读视图快照 */
	bool BuildGateSnapshot(
		int32 GateIndex,
		const FTrafficODRoutingTable& RoutingTable,
		TFunctionRef<FTrafficVehicleDisplayMeta(int32 /*TypeIndex*/)> ResolveDisplayMeta,
		int32 MaxUpcomingPreviewCount,
		FTrafficGateDispatchQueueSnapshot& OutSnapshot) const;

	/** 构建全部有发车任务的外围发车台快照（天然过滤纯出口门与内部拼接段） */
	void BuildAllActiveGateSnapshots(
		const FTrafficODRoutingTable& RoutingTable,
		TFunctionRef<FTrafficVehicleDisplayMeta(int32 /*TypeIndex*/)> ResolveDisplayMeta,
		int32 MaxUpcomingPreviewCount,
		TArray<FTrafficGateDispatchQueueSnapshot>& OutSnapshots) const;

private:
	struct FScheduledLanePlan
	{
		int32 AssignedEntryLaneIndex = INDEX_NONE;
		int32 AssignedEntryColumnIndex = 0;
		bool bPreplacedOnFixedTrunk = false;
		/** 实际停靠的具体车道索引（支持红框/过渡/蓝框多段连续链） */
		int32 PreplacedLaneIndex = INDEX_NONE;
		float PreplacedDistanceAlongLane = 0.0f;
		/** 距停止线前的锁定倒推距离（cm），用于在改箭头或微调车道时原地锁死车位 */
		float LockedDistBackFromStopLineCm = 0.0f;
		FVector PreplacedWorldLocation = FVector::ZeroVector;
		FRotator PreplacedWorldRotation = FRotator::ZeroRotator;
		EPreplacedVehicleRouteStatus RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;
		FText RouteHintText;
	};

	void RecomputeLanePlansAndPreplacements(
		const FZoneGraphStorage* Storage,
		const FTrafficODRoutingTable& RoutingTable,
		TFunctionRef<float(int32)> GetVehicleLengthCm,
		bool bPreserveLockedInitialSlots);
	void EvaluatePreplacedRouteStatuses(
		const FZoneGraphStorage* Storage,
		const FTrafficODRoutingTable& QueryRoutingTable);
	void PopulateUpcomingEntry(
		int32 SchedIdx,
		int32 QueuePosition1Based,
		bool bDelayedByCongestion,
		const FTrafficODRoutingTable& RoutingTable,
		TFunctionRef<FTrafficVehicleDisplayMeta(int32)> ResolveDisplayMeta,
		FTrafficUpcomingVehicleEntry& OutEntry) const;
	void RefreshHeroWaitingBriefText();
	void RefreshHeroActiveBriefText();
	FVector ComputeFallbackHeroDockLocation(const FTrafficODRoutingTable& RoutingTable) const;

	FTrafficHeroVehicleSpec CachedHeroSpec;
	int32 CachedDetourPenaltyPerVehicle = 50;
	TArray<FTrafficPlacedVehicleSpec> CachedExplicitPlacements;
	TArray<FTrafficScheduledVehicle> AllScheduledVehicles;
	TArray<FScheduledLanePlan> PlannedLaneAssignments;
	TBitArray<> ScheduleDispatchedBits;
	bool bHasLockedInitialPreplacement = false;
	TArray<FGateDispatchBucket> GateBuckets;
	TMap<int32, int32> GateIndexToBucketIndex;
	/** 摆放在非入口内部连接路段（OriginGateIndex == INDEX_NONE）的显式摆车调度下标 */
	TArray<int32> InternalExplicitScheduleIndices;

	/** 按 (OriginGateIndex, TargetGateIndex) 缓存当前草稿可达性（key = (Origin << 16) | Target） */
	TMap<uint32, bool> DraftReachabilityByGatePair;

	float ElapsedSimTime = 0.0f;

	int32 HeroScheduleIndex = INDEX_NONE;
	int32 HeroOriginGateIndex = INDEX_NONE;
	int32 HeroIndexInGateBucket = INDEX_NONE;
	FMassEntityHandle HeroEntityHandle;
	bool bHasHeroStagingSlotTransform = false;
	FTransform HeroStagingSlotTransform = FTransform::Identity;
	FHeroVehicleTrackingSnapshot HeroTrackingSnapshot;
};
