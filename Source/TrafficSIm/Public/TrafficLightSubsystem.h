#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Tickable.h"
#include "ZoneGraphTypes.h"
#include "TrafficTypes.h"
#include "TagFilter.h"
#include "ZoneGraphData.h"
#include "TrafficLightSubsystem.generated.h"



class UMassEntitySubsystem;
class UMassSimulationSubsystem;
class UTrafficSimSubsystem;
struct FMassEntityManager;

DECLARE_MULTICAST_DELEGATE_OneParam(FOnIntersectionSignalStateChanged, int32 /*ZoneIndex*/);
DECLARE_MULTICAST_DELEGATE_OneParam(FOnIntersectionSignalPlanApplied, int32 /*ZoneIndex*/);
DECLARE_MULTICAST_DELEGATE_OneParam(FOnSignalCountdownSecondChanged, int32 /*ZoneIndex*/);

UCLASS()
class TRAFFICSIM_API UTrafficLightSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:


	virtual void  Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void  Deinitialize() override;
	virtual void  Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickableInEditor() const override { return false; }


	void HandleRunWorldInitialized(const UWorld::FActorsInitializedParams& Params);
	void HandleEditorWorldInitialized(UWorld* InWorld,const UWorld::InitializationValues IVS);
	void GetZoneGraphaData();

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim",meta=(ToolTip="Build Intersecion Data"))
	void BuildIntersectionsData(UTagFilter* DAFilter) { BuildIntersectionsData(DAFilter->TagFilter); };
	
	void BuildIntersectionsData(FZoneGraphTagFilter IntersectionTagFilter);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim", meta = (ToolTip = "Build Intersecion Data"))
	void LookUpIntersection(int32 ZoneIndex);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim", meta = (ToolTip = "Build Intersecion Data"))
	void DebugDrawState(int32 ZoneIndex, float DebugTime=5.0f);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim", meta = (ToolTip = "Build Intersecion Data"))
	void SetOpenLanes(int32 ZoneIndex,int32 SideIndex, ETurnType TurnType,bool Reset=false);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim", meta = (ToolTip = "Build Intersecion Data"))
	void QueryLaneOpenState(int32 LaneIndex,bool& OpenState,bool & IntersectionLane);

	UFUNCTION(BlueprintCallable,Category="TrafficLightSim| CrossPhase")
	void InitialCrossPhaseRow(UDataTable* DataTable, const FName& RowName, FCrossPhaseLaneData RowData);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void DebugCrossPhase(TArray<int32> Lanes);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void GetNextLanesFromPhaseLane(int32 CurLaneIndex, TArray<FZoneLaneSlotType> TurnTypes, TArray<int32>& NextLanes);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void SetPhaseLanesOpened(int32 ZoneIndex, TArray<int32> PhaseLanes);

	/** O(1) 无锁查询车道的帧级信号状态快照 */
	ELaneSignalState QueryLaneSignalStateFast(int32 LaneIndex) const;

	/** 更新指定路口放行路径与清空期状态，并同步刷新信号快照 */
	void SetPhaseLanesOpenedWithState(int32 ZoneIndex, const TArray<int32>& PhaseLanes, bool bInClearance);

	/** 按当前 ZoneGraphStorage 重建全体车道信号快照表 */
	void RebuildSignalSnapshotTable(const FZoneGraphStorage* StorageOverride = nullptr);

	/** 刷新单个路口的信号快照 */
	void UpdateZoneSignalSnapshot(int32 ZoneIndex, bool bInClearance, const FZoneGraphStorage* StorageOverride = nullptr);

	/** 供单元测试注入隔离的 ZoneGraphStorage */
	void SetZoneGraphStorageForTesting(const FZoneGraphStorage* InStorage) { ZoneGraphStorage = InStorage; }

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void InitializeCrossPhaseLaneInfor(UDataTable* DataTable);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void SetCrossPhaseQueue(FString JsonStr);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void GetCrossPhaseState(AActor* CrossActor, FName& Phase, float& LeftTime, TArray<FPhaseCtlInfo>& CtlLaneInfor);

	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim| CrossPhase")
	void GetCrossPhaseCtlLanes(AActor* CrossActor, TMap<int32, FTransform>& CtlLanes, TMap<FName, FArrayInt>& PhaseToCtlLanes, TMap<FName, FCtlLaneInfor>& CtlLaneInfors);

	void SetCrossBySignalState(int32 ZoneIndex,ETrafficSignalType SignalType,int32 SideIndex);

	void GetPhaseLanesByZoneIndex(int32 ZoneIndex, TMap<FName, TArray<int32>>& PhaseLanes,TMap<FName, FPhaseLanes>& ControlledLanes, FName& CrossID);

	void RegisterCrossEntity(FName CrossName,FMassEntityHandle EntityHandle);
	void RegisterZoneEntity(int32 ZoneIndex, FMassEntityHandle EntityHandle);

	/** 构建指定路口的默认预设合法相位方案（不修改 IntersectionDatas） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "构建默认合法信号相位方案"))
	bool BuildDefaultLegalSignalPlan(int32 ZoneIndex, FIntersectionSignalPlan& OutPlan) const;

	/** 根据模板（2相位/3相位A/3相位B/4相位/单边轮放）构建信号相位方案，按实际连通转向自动收敛（不修改 IntersectionDatas） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "按模板构建信号相位方案"))
	bool BuildSignalPlanFromTemplate(int32 ZoneIndex, ESignalPlanTemplate Template, FIntersectionSignalPlan& OutPlan) const;

	bool BuildSignalPlanFromTemplate(int32 ZoneIndex, ESignalPlanTemplate Template, FIntersectionSignalPlan& OutPlan, const FZoneGraphStorage* StorageOverride) const;

	/** 查询指定路口每条路口边当前实际配置并连通的有效转向掩码（自动跳过0进N出单行出口边） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "获取路口边实际连通转向"))
	bool GetIntersectionEdgeAvailableTurns(int32 ZoneIndex, TArray<FSignalEdgeAvailableTurns>& OutEdges) const;

	bool GetIntersectionEdgeAvailableTurns(const FZoneGraphStorage& Storage, int32 ZoneIndex, TArray<FSignalEdgeAvailableTurns>& OutEdges) const;

	/** 根据指定路网裁剪已失效转向掩码，保留有效配置 */
	bool SanitizeSignalPlanForStorage(const FZoneGraphStorage& Storage, FIntersectionSignalPlan& InOutPlan) const;

	/** 对信号方案进行三类诊断（几何冲突交点、混行进口道阻塞、全周期漏放）；全部作为软警告返回，不拦截应用 */
	bool AnalyzeSignalPlanDiagnostics(
		const FZoneGraphStorage& Storage,
		const FIntersectionSignalPlan& Plan,
		FSignalPlanDiagnostics& OutDiagnostics,
		TArray<FResolvedSignalPhase>* OutResolved = nullptr,
		TArray<int32>* OutAllControlledLanes = nullptr) const;

	/** 读取当前已激活的信号方案；若不存在则构建并缓存默认方案（不污染 IntersectionDatas） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "获取或创建路口信号相位方案"))
	bool GetOrBuildIntersectionSignalPlan(int32 ZoneIndex, FIntersectionSignalPlan& OutPlan);

	/** 校验相位方案结构合法性（时长范围、至少 1 个启用相位、周期有效；不拦截信号冲突） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "校验信号相位方案"))
	bool ValidateSignalPlan(const FIntersectionSignalPlan& Plan, FString& OutError) const;

	/** 编辑态 3D 信号灯面片临时预览覆盖 */
	void SetIntersectionSignalPreviewOverride(int32 ZoneIndex, const TMap<int32, int32>& OpenTurnMaskBySide, bool bInClearance);
	void ClearIntersectionSignalPreviewOverride(int32 ZoneIndex = INDEX_NONE);
	bool GetIntersectionSignalPreviewOverride(int32 ZoneIndex, FSignalPreviewLampOverride& OutOverride) const;

	/** 标记本帧 Mass CountingProcessor 已推进过信号时钟 */
	void MarkProcessorTickedThisFrame();

	/** 在指定 ZoneGraphStorage（活动图或候选图）上解析每个启用相位的放行转向路径索引 */
	bool ResolvePhaseOpenLanes(
		const FZoneGraphStorage& Storage,
		const FIntersectionSignalPlan& Plan,
		TArray<FResolvedSignalPhase>& OutResolved,
		TArray<int32>* OutAllControlledLanes = nullptr) const;

	/** 根据共享逻辑时间 SimTime 与相位差 CycleOffset 计算当前相位与应放行路径 */
	static bool EvaluateSignalPlanAtTime(
		const FIntersectionSignalPlan& Plan,
		const TArray<FResolvedSignalPhase>& ResolvedPhases,
		double SimTime,
		FIntersectionSignalRuntimeState& OutState,
		TArray<int32>& OutOpenLanes);

	/** 运行时请求热更新路口信号配时：写入安全队列，在 Mass 非处理窗口或 FrameEnd 屏障生效 */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "运行时热更新路口信号方案"))
	bool RequestApplyIntersectionSignalPlan(int32 ZoneIndex, const FIntersectionSignalPlan& NewPlan, FString& OutError);

	/** 排空待生效的信号配时更新（必须在游戏线程且非 Mass 并行处理期执行） */
	void FlushPendingSignalPlanUpdates(FMassEntityManager* EntityManager = nullptr);

	/** 查询指定路口的当前运行时信号状态 */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "获取路口运行时信号状态"))
	bool GetIntersectionRuntimeState(int32 ZoneIndex, FIntersectionSignalRuntimeState& OutState) const;

	/** 查询指定路口边当前的放行转向与主倒计时秒数（3D 倒计时屏与俯视角 HUD 统一数据源） */
	UFUNCTION(BlueprintCallable, Category = "TrafficLightSim|SignalPlan", meta = (DisplayName = "查询路口边当前通行相位与倒计时"))
	bool QueryEdgeSignalCountdownState(int32 ZoneIndex, int32 EntryId, int32 AllowedTurnsMask, FEdgeSignalCountdownSnapshot& OutSnapshot) const;

	/** 路网重建并发布后，保留既有信号配时方案并重新绑定到新路网的 LaneIndex */
	void RebindActiveSignalPlansAfterGraphRebuild();

	/** 检查是否仍存在无法通过 ActiveSignalPlans 重绑的旧版遗留信号绑定 */
	bool HasLegacyUnrebindableSignalBindings() const;

	/** 查询指定路口是否需要执行冲突碰撞检测（无信号控制 / 存在冲突放行相位 / 存在清空期不足<1.5s相位时返回 true；合法无冲突方案返回 false 实现 0 开销早退） */
	bool DoesZoneNeedConflictCollisionCheck(int32 ZoneIndex) const;

	/** 刷新指定路口的信号冲突碰撞检测需求缓存 */
	void RefreshZoneConflictCollisionCache(int32 ZoneIndex);

	/** 确保当前世界内所有匹配条件的路口激活默认信号方案并刷新信号快照表 */
	int32 EnsureAllIntersectionsSignalPlansActive(const FZoneGraphTagFilter& TagFilter);

	/** 推进或重置确定性信号逻辑时钟 */
	void AdvanceSignalSimTime(double DeltaSeconds);
	void ResetSignalSimTime(double NewTime = 0.0);
	double GetSignalSimTimeSeconds() const { return SignalSimTimeSeconds; }

	void NotifyIntersectionSignalStateChanged(int32 ZoneIndex);
	void EvaluateSubsystemDrivenZonesAtCurrentTime();

	FOnIntersectionSignalStateChanged OnIntersectionSignalStateChanged;
	FOnIntersectionSignalPlanApplied OnIntersectionSignalPlanApplied;
	FOnSignalCountdownSecondChanged OnSignalCountdownSecondChanged;

	FZoneGraphTagFilter IntersectionTagFilter;
	TMap<FName, FPhaseLanes> CrossPhaseLaneInfor;
	TMap<int32, FIntersectionData> IntersectionDatas;
	TMap<FName, FMassEntityHandle> CrossEntityHandleMap;
	TMap<int32, FMassEntityHandle> ZoneEntityHandleMap;
	TMap<int32, FIntersectionSignalPlan> ActiveSignalPlans;
	TMap<int32, uint64> ActiveSignalPlanRevisions;


private:
	void HandleMassFrameEnd(float DeltaSeconds);
	bool ExtractIntersectionSideTopology(int32 ZoneIndex, int32& OutSideCount, TArray<int32>& OutOppositeSides, int32& OutAloneSide, const FZoneGraphStorage* StorageOverride = nullptr) const;
	const FZoneGraphStorage* ResolveActiveZoneGraphStorage() const;
	bool EnsureLazyIntersectionDataForZone(int32 ZoneIndex);

	const FZoneGraphStorage* ZoneGraphStorage = nullptr;
	const UTrafficSimSubsystem* TrafficSimSubsystem = nullptr;
	TArray<ELaneSignalState> LaneSignalSnapshots;
	TMap<int32, bool> ZoneClearanceStates;
	TMap<int32, bool> ZoneConflictCollisionNeedMap;
	TMap<int32, FIntersectionSignalPlan> PendingSignalPlanUpdates;
	TMap<int32, FSignalPreviewLampOverride> PreviewLampOverrides;
	TSet<int32> SubsystemDrivenZones;
	TMap<int32, FIntersectionSignalRuntimeState> LastSubsystemRuntimeStates;
	FDelegateHandle MassFrameEndHandle;
	double SignalSimTimeSeconds = 0.0;
	uint64 NextSignalPlanRevision = 1;
	uint64 LastProcessorTickFrame = MAX_uint64;
	


};
