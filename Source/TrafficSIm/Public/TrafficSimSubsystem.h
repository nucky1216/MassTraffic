// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "ZoneGraphTypes.h"
#include "Subsystems/WorldSubsystem.h"
#include "ZoneGraphSubsystem.h"
#include "MassEntityConfigAsset.h"
#include "MassVehicleMovementFragment.h"
#include "MassSpawnerTypes.h"
#include "MassEntityTemplate.h"
#include "Engine/DataTable.h"
#include "TrafficTypes.h"
#include "TrafficODRoutingTable.h"
#include "TrafficScheduledDispatchRuntime.h"
#include "TrafficSimulationConfig.h"
#include "TrafficStagingTypes.h"
#include "IntersectionConflictTypes.h"
#include "TimerManager.h"
#include "Templates/Atomic.h"

class ACesiumGeoreference;
// Forward declare congestion enum (defined in LaneCongestionAdjustProcessor.h)
enum class ELaneCongestionMetric : uint8;
class URoadTrafficEditSubsystem;
class UMassSimulationSubsystem;
class UTrafficSimulationStepProcessor;
struct FVehicleKinematicsFragment;

#include "TrafficSimSubsystem.generated.h"


DECLARE_LOG_CATEGORY_EXTERN(LogTrafficSim, Log, All);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FOnEntitySpawned, 
	const TArray<FName>&,VehIDs,
	const TArray<int32>&,VehTypes,
	const TArray<FVector>&,VehPositions);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnEntityDestroy,
	const TArray<FName>&, VehIDs);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnManagedSimulationStateChanged,
	bool, bIsRunning);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTrafficCollisionOccurred,
	const FTrafficCollisionEvent&, CollisionEvent);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnTrafficSimSpeedChanged,
	float, EffectiveTimeScale,
	bool, bIsPaused);

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnTrafficDispatchScheduleChanged);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTrafficGateDispatchQueueUpdated,
	const FTrafficGateDispatchQueueSnapshot&, GateSnapshot);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTrafficHeroTrackingUpdated,
	const FHeroVehicleTrackingSnapshot&, HeroSnapshot);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTrafficVehicleFinished,
	const FTrafficVehicleFinishEvent&, FinishEvent);

DECLARE_DYNAMIC_DELEGATE_OneParam(FEntityActorReady, AActor*, VeActor);



/** 处于 Seeking（打转向灯寻隙）状态的车辆向目标相邻车道发布的瞬时拉链礼让请求（单子步生命周期） */
struct TRAFFICSIM_API FLaneChangeYieldRequest
{
	FMassEntityHandle SeekerHandle;
	/** 确定性稳定序列号（优先取 VehicleRunId，否则取 EntityHandle.Index 高位编码） */
	uint64 SeekerSerial = 0;
	int32 SourceLaneIndex = INDEX_NONE;
	int32 TargetLaneIndex = INDEX_NONE;
	/** 打灯车中心投影到目标相邻车道后的沿线弧长 (cm) */
	float ProjectedDistOnTargetCm = 0.0f;
	/** 打灯车半长 (cm) */
	float SeekerHalfLengthCm = 210.0f;
	/** 打灯车当前车速 (km/h) */
	float SeekerSpeedKmh = 0.0f;
	/** 打灯车个性行为标签位掩码（ETrafficVehicleBehaviorTags） */
	int32 SeekerBehaviorTagFlags = 0;
	bool bSeekerIsPlayerHero = false;
};

USTRUCT()
struct FLaneVehicle
{
	GENERATED_BODY()

	FMassEntityHandle EntityHandle;
	FMassVehicleMovementFragment VehicleMovementFragment;

	FLaneVehicle() = default;

	FLaneVehicle(FMassEntityHandle InEntity, const FMassVehicleMovementFragment& InFrag)
		: EntityHandle(InEntity)
	{

		VehicleMovementFragment.Accelaration = InFrag.Accelaration;
		VehicleMovementFragment.CrossStopDistance = InFrag.CrossStopDistance;
		VehicleMovementFragment.Decelaration = InFrag.Decelaration;
		VehicleMovementFragment.DistanceAlongLane = InFrag.DistanceAlongLane;
		VehicleMovementFragment.LaneFilter = InFrag.LaneFilter;
		VehicleMovementFragment.LaneLocation = InFrag.LaneLocation;
		VehicleMovementFragment.LeftDistance = InFrag.LeftDistance;
		VehicleMovementFragment.MaxGap = InFrag.MaxGap;
		VehicleMovementFragment.MaxSpeed = InFrag.MaxSpeed;
		VehicleMovementFragment.MinGap = InFrag.MinGap;
		VehicleMovementFragment.MinSpeed = InFrag.MinSpeed;
		VehicleMovementFragment.NextLane = InFrag.NextLane;
		VehicleMovementFragment.QueryExtent = InFrag.QueryExtent;
		VehicleMovementFragment.Speed = InFrag.Speed;
		VehicleMovementFragment.TargetSpeed = InFrag.TargetSpeed;
		VehicleMovementFragment.VehicleHandle = InFrag.VehicleHandle;
		VehicleMovementFragment.VehicleLength = InFrag.VehicleLength;
		VehicleMovementFragment.VehicleWidth = InFrag.VehicleWidth;
		VehicleMovementFragment.bWaitingForSignal = InFrag.bWaitingForSignal;
		VehicleMovementFragment.SignalWaitTime = InFrag.SignalWaitTime;
		VehicleMovementFragment.FreezeTime = InFrag.FreezeTime;
		VehicleMovementFragment.bHasCollided = InFrag.bHasCollided;
		VehicleMovementFragment.CollisionTimer = InFrag.CollisionTimer;
		VehicleMovementFragment.bYieldingAtConflict = InFrag.bYieldingAtConflict;
		VehicleMovementFragment.ConflictYieldProbability = InFrag.ConflictYieldProbability;
		VehicleMovementFragment.BehaviorTagFlags = InFrag.BehaviorTagFlags;
		VehicleMovementFragment.bYieldingForLaneChange = InFrag.bYieldingForLaneChange;
		VehicleMovementFragment.LaneChangeState = InFrag.LaneChangeState;
		VehicleMovementFragment.LaneChangeTargetLane = InFrag.LaneChangeTargetLane;
		VehicleMovementFragment.bIsPlayerHeroVehicle = InFrag.bIsPlayerHeroVehicle;
		VehicleMovementFragment.VehicleRunId = InFrag.VehicleRunId;
		VehicleMovementFragment.VehID = InFrag.VehID;
	}
};
UCLASS()
class TRAFFICSIM_API UTrafficSimSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()
public:
	int32 ChooseNextLane(int32 CurLaneIndex, TArray<int32>& NextLanes, int32 DesiredTurnMask = 0) const;
	void FindEntityLaneByQuery(FBox QueryBox, FZoneGraphTagFilter& TagFilter, FZoneGraphLaneLocation& OutLaneLocation);
	void InitOnPostLoadMap(const UWorld::FActorsInitializedParams& Params);
	void InitOnPostEditorWorld(UWorld* InWorld, UWorld::InitializationValues IVS);
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Event")
	FOnEntitySpawned OnEntitySpawned;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Event")
	FOnEntityDestroy OnEntityDestroied;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Runtime")
	FOnManagedSimulationStateChanged OnManagedSimulationStateChanged;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Runtime")
	FOnTrafficCollisionOccurred OnTrafficCollisionOccurred;

	/** 关卡 OD 排班或发车台整体重置时广播（供 3D 发车台与读题/队列 UI 全量刷新） */
	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Staging", meta = (DisplayName = "排班计划变更回调"))
	FOnTrafficDispatchScheduleChanged OnDispatchScheduleChanged;

	/** 某个外围发车台发车、顺延或倒计时刷新时广播 */
	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Staging", meta = (DisplayName = "单口发车队列更新回调"))
	FOnTrafficGateDispatchQueueUpdated OnGateDispatchQueueUpdated;

	/** 主角通勤车位置/状态更新时广播（3D 信标、屏外雷达与顶栏胶囊唯一数据源） */
	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Hero", meta = (DisplayName = "主角追踪快照更新回调"))
	FOnTrafficHeroTrackingUpdated OnHeroTrackingUpdated;

	/** 车辆进入终态（抵达目标出口 / 断路受阻 / 死锁滞留 / 碰撞）时广播 */
	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Telemetry", meta = (DisplayName = "车辆终态事件回调"))
	FOnTrafficVehicleFinished OnVehicleFinished;

	/** 应用关卡确定性 OD 排班包（立即构建红框锚点、分口待发队列与主角待发状态） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "应用关卡OD发车排班"))
	bool ApplyDemandSchedule(const FTrafficDemandSchedule& Schedule, FString& OutError);

	/** 清除当前 OD 排班包，恢复无限沙盒发车模式 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "清除关卡OD发车排班"))
	void ClearDemandSchedule();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Staging", meta = (DisplayName = "是否已启用确定性OD排班"))
	bool HasActiveDemandSchedule() const { return bHasActiveDemandSchedule && DispatchRuntime.HasSchedule(); }

	/** 获取全部有发车任务的外围发车台只读队列快照（天然过滤纯出口门与内部拼接段） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "获取全部发车台队列快照"))
	void GetStagingDockSnapshots(TArray<FTrafficGateDispatchQueueSnapshot>& OutSnapshots, int32 MaxUpcomingPerGate = 12) const;

	/** 获取单个外围发车台队列快照 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "获取单个发车台队列快照"))
	bool GetGateDispatchQueueSnapshot(int32 GateIndex, FTrafficGateDispatchQueueSnapshot& OutSnapshot, int32 MaxUpcomingPerGate = 12) const;

	/** 获取主角通勤车全周期实时追踪快照 */
	UFUNCTION(BlueprintPure, Category = "TrafficSim|Hero", meta = (DisplayName = "获取主角追踪快照"))
	FHeroVehicleTrackingSnapshot GetHeroTrackingSnapshot() const { return DispatchRuntime.GetHeroTrackingSnapshot(); }

	/** 3D 发车台完成主角槽位摆放后回传其世界变换，供待发态追踪与 F 键定位使用 */
	void NotifyHeroStagingSlotTransform(const FTransform& SlotTransform);

	/** 读取某车型的路线 C 完整预览网格（车身 + 四轮挂载点） */
	bool GetVehiclePreviewMeshDesc(int32 TypeIndex, FTrafficVehiclePreviewMeshDesc& OutDesc) const;

	/** 解析某车型的展示名称、角色与悬停习性元数据 */
	UFUNCTION(BlueprintPure, Category = "TrafficSim|Staging", meta = (DisplayName = "解析车型展示元数据"))
	FTrafficVehicleDisplayMeta ResolveVehicleDisplayMeta(int32 TypeIndex) const;

	/** 编辑草稿变更后，基于候选路网刷新全部发车台的断路可达性预检（不触碰活动路网） */
	void RefreshDraftReachabilityForStaging(
		const FZoneGraphStorage& CandidateStorage,
		TConstArrayView<FZoneShapeSnapshot> CandidateSnapshots);

	/** 获取本轮运行的实时遥测聚合快照（含到达数、偏航车数与累计扣分、主角打卡状态与事件明细） */
	UFUNCTION(BlueprintPure, Category = "TrafficSim|Telemetry", meta = (DisplayName = "获取运行态遥测与偏航扣分快照"))
	FTrafficRunTelemetrySnapshot GetRunTelemetrySnapshot() const { return RunTelemetrySnapshot; }

	/** OD 车辆下一跳确定性选道：优先走目标出口最短路；若当前车道因玩家改箭头已无法去原目标但仍有合法转向，则按当前车道被迫偏航行驶 */
	int32 ChooseNextLaneForOD(
		int32 CurLaneIndex,
		int32 TargetGateIndex,
		int32& InOutDesiredTurnMask,
		int32 TieBreakSeed = 0,
		bool* OutForcedDetour = nullptr) const;

	/** 上报单辆车辆进入终态（由 VehicleMovementProcessor / 碰撞回调调用） */
	void ReportVehicleFinished(
		int32 VehicleRunId,
		bool bIsPlayerHero,
		FName VehID,
		int32 OriginGateIndex,
		int32 TargetGateIndex,
		ETrafficVehicleFinishReason Reason,
		const FVector& WorldLocation,
		int32 CurrentLaneIndex = INDEX_NONE,
		int32 ActualExitGateIndex = INDEX_NONE);

	/** 帧末 O(1) 同步主角追踪快照并对外广播 */
	void SyncHeroTrackingFrame(FMassEntityManager* OptionalEntityManager = nullptr);

	const FTrafficODRoutingTable& GetODRoutingTable() const { return ODRoutingTable; }
	const FTrafficScheduledDispatchRuntime& GetDispatchRuntime() const { return DispatchRuntime; }
	const UTrafficSimulationConfig* GetActiveSimulationConfig() const { return ActiveSimulationConfig; }
	EStagingDockRuntimeMode GetEffectiveStagingDockRuntimeMode() const;
	int32 GetEffectiveMaxVisibleStagingSlotsPerGate() const;

	/** 重建路口内部交叉/合流冲突静态索引表 */
	int32 RebuildIntersectionConflictTable();

	/** 查询某条转向路径在静态冲突表中的关联冲突索引 */
	const TArray<int32>* GetConflictIndicesForLane(int32 LaneIndex) const;

	/** 去重登记并广播路口碰撞事故 */
	void ReportTrafficCollision(const FTrafficCollisionEvent& Event, uint64 EntityPairKey);

	/** 清空本轮运行记录的碰撞事故 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Runtime", meta = (DisplayName = "清空碰撞事故记录"))
	void ClearRecordedCollisions();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Runtime", meta = (DisplayName = "获取已记录碰撞事故数"))
	int32 GetRecordedCollisionCount() const { return RecordedCollisions.Num(); }

	int32 GetActiveRandomSeed() const;
	bool IsIntersectionConflictYieldEnabled() const;
	bool IsLaneChangeCooperativeYieldEnabled() const;
	FTrafficLaneChangeYieldConfig GetEffectiveLaneChangeYieldConfig() const;
	float GetGlobalLaneChangeYieldProbabilityOverride() const;
	float ResolveLaneChangeYieldProbability(int32 YielderBehaviorTagFlags, int32 SeekerBehaviorTagFlags = 0, float PerVehicleOverride = -1.0f) const;
	void ResetActiveLaneChangeYieldRequests();
	void RegisterLaneChangeYieldRequest(const FLaneChangeYieldRequest& Request);
	const TArray<FLaneChangeYieldRequest>* GetLaneChangeYieldRequestsForLane(int32 TargetLaneIndex) const;
	bool IsIntersectionCollisionDetectionEnabled() const;
	ETrafficCollisionDetectionMode GetEffectiveCollisionDetectionMode() const;
	float GetAccidentClearDurationSeconds() const;

	/** 统一初始化交通仿真运行时（零 AMassSpawner 模式入口） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Runtime", meta = (DisplayName = "初始化统一交通仿真运行时"))
	bool InitializeSimulationRuntime(const UTrafficSimulationConfig* Config, FString& OutError);

	/** 启动托管确定性交通仿真与周期发车 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Runtime", meta = (DisplayName = "启动托管交通仿真"))
	bool StartManagedSimulation(FString& OutError);

	/** 停止托管交通仿真并可选清理所有已生成车辆 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Runtime", meta = (DisplayName = "停止托管交通仿真"))
	void StopManagedSimulation(bool bClearVehicles = true);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Runtime", meta = (DisplayName = "是否已配置统一仿真"))
	bool IsManagedSimulationConfigured() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Runtime", meta = (DisplayName = "托管仿真是否运行中"))
	bool IsManagedSimulationRunning() const { return bManagedSimulationRunning; }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Runtime", meta = (DisplayName = "获取轻量化生成源数量"))
	int32 GetManagedSpawnSourceCount() const { return ManagedSpawnSources.Num(); }

	/** 按当前 ZoneGraphStorage 重建轻量化外围入口生成源 */
	int32 RebuildManagedSpawnSources();

	/** 路网重建发布后刷新存储指针与生成源 */
	void RefreshManagedSpawnSourcesAfterGraphRebuild();

	/** 单一确定性车辆批量生成工厂 */
	bool SpawnVehiclesBatch(const TArray<FManagedVehicleSpawnSpec>& Specs, TArray<FMassEntityHandle>* OutSpawned = nullptr);

	/** 由托管发车处理器每帧推进周期发车 */
	void TickManagedSpawning(float DeltaSeconds, FMassEntityManager& EntityManager);


	UFUNCTION(BlueprintCallable, Category = "TrafficSim| RoadToLane| Utilities")
	void RoadToLaneIndice(UPARAM(ref)UDataTable* RoadToLaneIndiceMap,FName RoadID,TArray<FVector> RoadPoints , FZoneGraphTagMask NotTag, float Height);


	UFUNCTION(BlueprintCallable, Category = "TrafficSim")
	void GetZonesSeg(TArray<FVector> Points, FZoneGraphTag AnyTag, float Height, FDTRoadLanes& ZoneSegLanes);

	UFUNCTION(BlueprintCallable, Category="TrafficSim")
	void FillVehsOnLane(TArray<int32> LaneIndice, TArray<float> StartDist, TArray<float> EndDist,float CruiseSpeed, UPARAM(ref) FTagLaneFillGap& TagLaneFillGap,
		UPARAM(ref)TArray<FName>& VehIDs, UPARAM(ref)TArray<int32>& VehTypeIndice, TArray<FName>& UsedVehIDs, TArray<int32>& UsedVehTypes);

	UFUNCTION(BlueprintCallable, Category="TrafficSim")
	void DeleteMassEntities(int32 TargeLaneIndex);
	UFUNCTION(BlueprintCallable, Category="TrafficSim| Debug")
	void PrintLaneVehicles(int32 TargetLaneIndex);
	UFUNCTION(BlueprintCallable, Category="TrafficSim| Debug")
	void PrintLaneLinks(int32 TargetLaneIndex);
	UFUNCTION(BlueprintCallable, Category="TrafficSim| Debug")
	void InitializeManual();

	UFUNCTION(BlueprintCallable, Category="TrafficSim| Test")
	void DebugEntity(int32 TargetLane, int32 EntitySN);

	UFUNCTION(BlueprintCallable,Category="TrafficSim| Convert")
	void RoadToLanes(UDataTable* UpdatedRoadStatus, UDataTable* StaticRoadGeos, UPARAM(ref)UDataTable*& LanesMap, ACesiumGeoreference* GeoRef, FZoneGraphTag AnyTag, float QueryHeight);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim| Congestion")
	void BathSetCongestionByDT(UPARAM(ref)UDataTable*& LanesMap, float TagetValue, TMap<int32,float> CongestionIndex);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim| LaneMapping")
	int32 GetZoneLaneIndexByPoints(TArray<FVector> Points, FZoneGraphTag NotTag, float Height);


	UFUNCTION(BlueprintCallable, Category = "TrafficSim| Clear")
	void ClearAllEntities();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim| SpawnPoint")
	void AddSpawnPointAtLane(int32 LaneIndex, float DistanceAlongLane, float CruiseSpeed,UMassEntityConfigAsset* EntityConfigAsset,TArray<FName> VehIDs,TArray<int32> VehTypes, UPARAM(ref)FTagLaneFillGap TagLaneFillGap);

	UFUNCTION(BlueprintCallable, Category = "Traffic|Mass")
	FName GetVehIDFromActor(AActor* ClickedActor);


	UFUNCTION(BlueprintCallable, Category = "TrafficSim| ManualSim")
	void SetManualSimMode(bool bInManualSim);

	void LineTraceEntity(FVector Start, FVector End);

	bool SwitchToNextLane(FZoneGraphLaneLocation& LaneLocation, float NewDist);
	bool FindFrontVehicle(int32 LaneIndex, int32 NextLaneIndex, FMassEntityHandle CurVehicle, const FMassVehicleMovementFragment*& FrontVehicle);
	/** 在指定单条车道上沿弧长查找某查询点前方的最近车辆（忽略 IgnoreEntity），供变道切出防刮蹭与空隙检测使用 */
	bool FindFrontVehicleOnSpecificLane(
		int32 QueryLaneIndex,
		float QueryDistAlongLaneCm,
		float QueryHalfLengthCm,
		FMassEntityHandle IgnoreEntity,
		const FMassVehicleMovementFragment*& OutFrontVehicle,
		float& OutGapCm) const;
	bool WaitForMergeVehilce(FMassVehicleMovementFragment* CurVehicle, const FMassVehicleMovementFragment*& AheadVehicle);
	void CollectAdjMergeLanes();
	bool AreLanesSplittingSiblings(int32 LaneA, int32 LaneB) const;

	void InitializeLaneToEntitiesMap();
	void CollectLaneVehicles(
		FMassEntityHandle EntityHandle,
		const FMassVehicleMovementFragment& VehicleFragment,
		const FVehicleKinematicsFragment* OptionalKinematics = nullptr);
	/** 只读检测指定入口车道在当前占用表下是否具备足够发车净空（自动计入变道物理跨道占位） */
	bool IsEntryLaneClearForScheduledSpawn(int32 LaneIndex, int32 VehicleTypeIndex, float ClearanceCm) const;
	void GetLaneVehicles(int32 LaneIndex, TConstArrayView<FLaneVehicle>& Vehilces);

	void InitializeTrafficTypes(TConstArrayView<FMassSpawnedEntityType> InTrafficTypes, FZoneGraphTag IntersectionTagIn);
	void GetVehicleConfigs(TArray<float>& VehicleLenth, TArray<float>& PrefixSum);
	uint64 GetTrafficSpawnGeneration() const;
	bool IsTrafficSpawnRequestCurrent(uint64 Generation) const;
	void ResumeTrafficSpawning();
	void BroadcastEntitySpawnedEvent(const TArray<FName>& VehIDs,
		const TArray<int32>& VehTypes,
		const TArray<FVector>& VehPositions);

	void BroadcastEntityDestoryEvent(const TArray<FName>& VehIDs);

	UFUNCTION(BlueprintCallable, Category="TrafficSim|Control")
	void AdjustLaneCongestion(int32 LaneIndex, ELaneCongestionMetric MetricType, float TargetValue, UMassEntityConfigAsset* OptionalConfig, float StartDist,float EndDist,float MinSafetyGap = 200.f);




	void TagLaneSpeedGapSetup(const TMap<FZoneGraphTag, FTagLaneSpeed>& InTagLaneSpeed,
		const TMap<FZoneGraphTag, FTagLaneGap>& InTagLaneGap);
	float GetLaneSpeedByTag(FZoneGraphTagMask LaneTagMask, float& OutMaxSpeed, float& OutMinSpeed, FZoneGraphTag& ZoneLaneTag);

	void RegisterVehPlateID(FName VehID,FMassEntityHandle EntityHandle);
	void UnRegisterVehiPlateID(FName VehID);
	void GetEntityHandleByVehID(FName VehID, FMassEntityHandle& OutEntityHandle) const;
	
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|GetFocus")
	FTransform GetEntityTransformByVehID(FName VehID,bool& bSuccess);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|GetFocus")
	void CheckEntityActorReady(FName VehID,float TimeOut, FEntityActorReady OnEntityActorReady);



	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZoneGraphQuery")
	void GetZonesByViewBounds(TArray<FVector> BoundPoints, FZoneGraphTag AnyTag, float Height, TArray<int32>& OutZoneIndices);

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|Time", meta = (DisplayName = "仿真倍速变化回调"))
	FOnTrafficSimSpeedChanged OnSimulationSpeedChanged;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Time", meta = (DisplayName = "设置仿真倍速"))
	void SetSimulationTimeScale(float NewScale);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Time", meta = (DisplayName = "获取仿真倍速"))
	float GetSimulationTimeScale() const { return SimulationTimeScale; }

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Time", meta = (DisplayName = "设置仿真暂停状态"))
	void SetSimulationPaused(bool bPause);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Time", meta = (DisplayName = "仿真是否已暂停"))
	bool IsSimulationPaused() const { return bSimulationPaused; }

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Time", meta = (DisplayName = "切换仿真暂停状态"))
	void ToggleSimulationPaused();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Time", meta = (DisplayName = "循环切换仿真倍速"))
	float CycleSimulationTimeScale();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Time", meta = (DisplayName = "获取有效仿真倍速"))
	float GetEffectiveSimulationTimeScale() const { return bSimulationPaused ? 0.0f : SimulationTimeScale; }

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Time", meta = (DisplayName = "重置仿真倍速控制"))
	void ResetSimulationTimeControl();

	int32 ConsumeFixedSimulationSteps(float RealDeltaSeconds, float FixedStepDt, int32 MaxStepsPerFrame);
	void StepFixedSimulationFrame(float RealDeltaSeconds);
	int32 ChooseNextLaneDeterministic(int32 CurLaneIndex, TArray<int32>& NextLanes, int32 DesiredTurnMask = 0);
	float GetLaneSpeedByTagDeterministic(FZoneGraphTagMask LaneTagMask, float& OutMaxSpeed, float& OutMinSpeed, FZoneGraphTag& ZoneLaneTag);

	const UWorld* World = nullptr;
	const UZoneGraphSubsystem* ZoneGraphSubsystem = nullptr;
	const FZoneGraphStorage* ZoneGraphStorage = nullptr;
	FZoneGraphStorage* mutableZoneGraphSotrage = nullptr;
	AZoneGraphData* ZoneGraphData = nullptr;

	TMap<int32, TArray<int32>> AdjMergeLanes;
	TMap<int32, TArray<int32>> AdjSplitLanes;
	TMap<int32, TArray<int32>> AdjProximityLanes;
	TMap<int32, TArray<FLaneVehicle>> LaneToEntitiesMap;
	/** 当前固定步中按目标车道分桶的变道主动礼让请求表（由 VehicleLaneChangeProcessor 清空写入、SpeedControlProcessor 只读消费） */
	TMap<int32, TArray<FLaneChangeYieldRequest>> ActiveLaneChangeYieldRequests;
	TArray<FIntersectionConflictPair> IntersectionConflicts;
	TMap<int32, TArray<int32>> LaneToConflictIndices;
	TArray<FTrafficCollisionEvent> RecordedCollisions;
	TConstArrayView<FMassSpawnedEntityType> VehicleConfigTypes;
	TArray<const FMassEntityTemplate*> EntityTemplates;
	FZoneGraphTag ConnectorTag;

	TMap<FZoneGraphTag, FTagLaneSpeed> TagLaneSpeed;
	TMap<FZoneGraphTag, FTagLaneGap> TagLaneGap;
private:
	friend class URoadTrafficEditSubsystem;
	void SuspendTrafficSpawning();
	void HandleMassPrePhysicsStart(float DeltaSeconds);
	void ClearRemovedTrafficState(const TArray<FName>& RemovedVehicleIds);
	int32 PickVehicleTypeIndexDeterministic();
	int32 PickVehicleTypeIndexFromStream(FRandomStream& Stream) const;
	float GetCachedVehicleLengthForType(int32 TypeIndex) const;
	bool TryBuildManagedSpawnSpecForSource(const FTrafficSpawnSource& Source, float ClearanceCm, float InitialSpeedRatio, float YieldProb, FManagedVehicleSpawnSpec& OutSpec);
	bool TryBuildScheduledSpawnSpecForLane(int32 LaneIndex, const FTrafficDispatchSpawnOrder& Order, float ClearanceCm, float InitialSpeedRatio, float YieldProb, FManagedVehicleSpawnSpec& OutSpec) const;
	void TickDeterministicSupplementFlow(float DeltaSeconds, float ClearanceCm, float InitialSpeedRatio, float YieldProb);
	int32 GetLaneQueueCountForRouting(int32 LaneIndex) const;
	int32 SpawnInitialWave();
	void ResolveActiveZoneGraphPointers();
	void RebuildODRoutingForActiveGraph(FString* OutError = nullptr);
	void BroadcastAllGateSnapshots();

	TAtomic<uint64> TrafficSpawnGeneration{0};
	bool bManualSim = false;
	bool bManagedSimulationRunning = false;
	float SimulationTimeScale = 1.0f;
	bool bSimulationPaused = false;
	double FixedStepAccumulator = 0.0;
	uint64 NextManagedVehicleSerial = 1;
	FRandomStream ManagedRandomStream;
	TArray<float> CachedVehicleLengths;
	TArray<float> CachedVehicleWidths;
	TArray<FTrafficVehiclePreviewMeshDesc> CachedVehiclePreviewMeshes;
	TSet<uint64> ReportedCollisionEntityPairs;

	FTrafficODRoutingTable ODRoutingTable;
	FTrafficScheduledDispatchRuntime DispatchRuntime;
	FTrafficDemandSchedule ActiveDemandSchedule;
	FTrafficRunTelemetrySnapshot RunTelemetrySnapshot;
	bool bHasActiveDemandSchedule = false;
	double LastCountdownBroadcastRealTime = 0.0;
	FRandomStream SupplementRandomStream;
	TArray<float> SupplementGateCooldowns;
	int32 NextSupplementVehicleSerial = 1;

	FDelegateHandle PrePhysicsPhaseStartHandle;
	TWeakObjectPtr<UMassSimulationSubsystem> MassSimulationSubsystem;

	UPROPERTY(Transient)
	TObjectPtr<UTrafficSimulationStepProcessor> StepProcessor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTrafficSimulationConfig> ActiveSimulationConfig = nullptr;

	UPROPERTY(Transient)
	TArray<FMassSpawnedEntityType> OwnedVehicleConfigTypes;

	TArray<FTrafficSpawnSource> ManagedSpawnSources;
	TMap<FName, FMassEntityHandle> VehIDToEntityMap;


	// Handle for the timer that checks if an entity's actor is ready
	FTimerHandle CheckActorReadyTimerHandle;
	float TimerStartTime;
	FEntityActorReady OnEntityActorReadyDelegate;
	float PendingPollInterval = 0.1f;


};
