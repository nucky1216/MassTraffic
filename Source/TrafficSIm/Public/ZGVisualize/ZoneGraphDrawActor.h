// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "RoadChannelizationSplitter.h"
#include "TimerManager.h"
#include "ZoneGraphTypes.h"
#include "ZGVisualize/RoadCameraRequest.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVisualize/ZoneGraphLineRenderer.h"
#include "ZoneGraphDrawActor.generated.h"

class ACameraActor;
class APlayerController;
class AZoneGraphData;
class ULineBatchComponent;
class UProceduralMeshComponent;
class UWidgetComponent;
class UZGVizClickableWidget;
class UZGVizEdgeListWidget;
class UZGVizLaneRowWidget;
class UZGVizOverlayWidget;
struct FZoneGraphStorage;

/** 选择状态变化时广播，UI 层据此刷新自己的高亮。 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnZGVizSelectionChanged, int32, ZoneIndex, int32, EdgeIndex);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnZGVizRebuildFinished, bool, bSuccess, const FString&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnZGVizEditDraftChanged);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnZGVizEditModeChanged, ERoadEditorToolMode, NewMode);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnZGVizSignalFocusedEdgeChanged, int32, ZoneIndex, int32, EdgeIndex);
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnZGVizSignalEdgeMarkerClicked, int32 /*ZoneIndex*/, int32 /*EdgeIndex*/);

/**
 * 把运行期 ZoneGraph 画成线条，并缓存一份"Zone / 边"模型供选择 UI 使用。
 *
 * 这个 Actor 是可视化的唯一真源：线画在这里，标记由它直接挂在路口上，
 * 芯片只回传点击意图，自己不读 ZoneGraph 存储。
 *
 * 入口是 SetVisualizationEnabled(true)（手动触发）；bDrawOnBeginPlay 只用于调试。
 * 画出来的线放在世界的持久线 batcher 里，与其它持久调试线共用，
 * 所以本 Actor 只清理自己发出过的批次。
 *
 * 路口标记是 UWidgetComponent（Screen 空间）：世界坐标锚在多边形控制点的中心，
 * 投影、屏外剔除、按距离排 Z 都由 Slate 的世界部件层每帧自己做，这里不手动刷位置。
 *
 * "边"沿用的是多边形路口的约定：一条边 == 多边形的一个点索引，即
 * FZoneLaneData::StartEntryId 等于该索引的那组车道，与 FIntersectionData::Sides[] 同一套下标。
 */
UCLASS(Blueprintable, ClassGroup = (TrafficSim), meta = (DisplayName = "ZoneGraph Draw Actor"))
class TRAFFICSIM_API AZoneGraphDrawActor : public AActor
{
	GENERATED_BODY()

public:
	AZoneGraphDrawActor();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	FZGVisualizeSettings DrawSettings;

	/** 仅调试用：关卡一开始就画。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	bool bDrawOnBeginPlay = false;

	/** 标记路口 Zone 用的 ZoneGraph 标签名，需在 ZoneGraph 设置里已定义。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	FZoneGraphTag IntersectionTag;

	/** 手动触发：解析数据、重建模型并画出整张路网。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	bool SetVisualizationEnabled(bool bEnabled);

	/**
	 * 手动触发：把当前视角内的路口 Zone 收集到 VisibleIntersectionZones，并把它们高亮出来。
	 * 可以在细节面板上点按钮调用（CallInEditor），方便手动测试。
	 */
	UFUNCTION(CallInEditor, BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void ScanIntersectionsInView();

	/** 上一次 ScanIntersectionsInView() 找到的 Zone 索引。 */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "ZGVisualize")
	TArray<int32> VisibleIntersectionZones;

	/** 扫描距离上限（厘米），用于视线接近地平线的情况。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	float MaxScanDistance = 50000.0f;

	/** 扫描的额外垂直范围（厘米），ZoneGraph 整体包围盒更大时以包围盒为准。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	float ScanHeight = 5000.0f;

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "TrafficSim|ZGVisualize")
	bool IsVisualizationEnabled() const { return bVisualizationEnabled; }

	/** 从当前存储重建缓存的 Zone 模型，并重画所有线条。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void RebuildNetwork();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void SetDrawStyle(EZGVisualizeDrawStyle NewStyle);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void SetLayerEnabled(EZGVisualizeLayer Layer, bool bEnabled);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void SetColorMode(EZGVisualizeColorMode NewColorMode);

	/** 缓存模型里的 Zone 总数，以及其中属于路口的数量。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize")
	void GetCachedZoneCounts(int32& OutZoneCount, int32& OutIntersectionCount) const;

	/** 选中一个路口：高亮它的边界，并清掉之前的边选中。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SelectIntersection(int32 ZoneIndex);

	/** 选中某条边：高亮那组车道，同时保持它所属路口的高亮。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SelectEdge(int32 ZoneIndex, int32 EdgeIndex);

	/** 清空选中，恢复所有线条的普通外观。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	void ClearSelection();

	/** 取某个路口的全部边，用于填充二级面板。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool GetZoneEdges(int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges) const;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool GetEditingZoneEdges(int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges) const;

	/**
	 * 改一条车道的转向（LaneIndex 是 GetZoneEdges() 返回的 Lanes 里的值，即存储下标）。
	 *
	 * 写入待提交的作者层草稿：SlotTypes[StartEntryId].LaneSlots[SourceSlotIndex]。
	 * 不直接写 FZoneLaneData::TurnType —— 那是烘焙时算出来的结果，重建会把它整份重算覆盖。
	 * 调用 RebuildAndApplyZoneGraph() 成功后才会更新活动快照、TurnType 与连接拓扑。
	 *
	 * 影响的是 GetNextLanesFromPhaseLane 那条配时路径，它读 FZoneLaneData::TurnType；
	 * 而 FSide::TurnTypeToLanes 是另一套独立推导的（TrafficTypes.cpp 里按边索引取模算），
	 * 这里影响不到它。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SetLaneTurnType(int32 LaneIndex, FZoneLaneSlotType NewType);

	/**
	 * 直接改某条边上的**物理入口车道**（Slot）的转向约束。
	 *
	 * 这是面板实际使用的接口：面板按物理车道建行，而不是按连接路径建行 ——
	 * 一条物理车道会分叉成多条 FZoneLaneData，按路径改会让用户以为改的是不同的车道。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SetSlotTurnType(int32 ZoneIndex, int32 EntryId, int32 SlotIndex, FZoneLaneSlotType NewType);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SetSlotTurnMask(int32 ZoneIndex, int32 EntryId, int32 SlotIndex,
		UPARAM(meta = (Bitmask, BitmaskEnum = "/Script/ZoneGraph.EZoneLaneTurnFlags")) int32 TurnMask);

	/**
	 * 把某条边所在**整段路**的 lane profile 换成指定的一份。
	 *
	 * 「整段路」= 该入口点 + 与它相接的路段 + 路段另一端连接的路口点。
	 * 只改一端会让另一端因车道数不匹配而断开 —— ConnectLanes 是 2cm 精确匹配，
	 * 连不上时不报错，表现为「车开到那儿就没了」。
	 *
	 * 槽位保留从右起的编号。若任一关联入口将失去本草稿已编辑的车道，整次更换失败。
	 *
	 * @param ProfileID UZoneGraphSettings 里某份 profile 的 ID
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool SetEdgeLaneProfile(int32 ZoneIndex, int32 EdgeIndex, FGuid ProfileID);

	/** 取当前可选的 lane profile 列表（来自 UZoneGraphSettings），供面板初始化下拉框。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	void GetAvailableLaneProfiles(TArray<FGuid>& OutIDs, TArray<FString>& OutNames) const;

	/** 是否启用「红框固定 + 自动平滑过渡 + 蓝框近路口渠化」局部编辑模式（受 CVar 覆写）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "启用蓝框局部渠化编辑"))
	bool bEnableApproachChannelization = false;

	/** 蓝框（近路口渠化段）固定长度（厘米）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "蓝框渠化段固定长度(cm)", ClampMin = "300.0"))
	float ChannelizationApproachLengthCm = 1500.0f;

	/** 自动平滑过渡段固定长度（厘米）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "自动过渡段固定长度(cm)", ClampMin = "300.0"))
	float ChannelizationTransitionLengthCm = 1200.0f;

	/** 红框（固定起始/中段）保底最小长度（厘米）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "红框保底最小长度(cm)", ClampMin = "200.0"))
	float ChannelizationMinFixedTrunkLengthCm = 600.0f;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "当前是否启用蓝框局部渠化"))
	bool IsApproachChannelizationActive() const;

	FRoadChannelizationConfig BuildChannelizationConfig() const;

	/** 在红框固定、自动平滑过渡前提下，仅替换指定路口边蓝框部分的车道配比。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "设置路口边蓝框局部渠化配比"))
	bool SetEdgeChannelizationProfile(int32 ZoneIndex, int32 EdgeIndex, FGuid ProfileID);

	/** 查询在红框可连接限制下，指定路口边允许切换的所有合法蓝框配比。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "查询路口边合法蓝框配比"))
	bool GetAvailableChannelizationProfilesForEdge(int32 ZoneIndex, int32 EdgeIndex, TArray<FGuid>& OutIDs, TArray<FString>& OutNames) const;

	/**
	 * 构建并提交作者层草稿，失败时丢弃草稿并保留活动快照和 storage。
	 * 编辑 UI 打开或草稿由该 UI 持有时会拒绝发布并保留草稿。
	 * 其他调用尚未协调车辆、信号或其他消费者，调用方必须自行保证它们不会使用旧图。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|Selection")
	bool RebuildAndApplyZoneGraph();

	bool ApplyRoadEditorDraft();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|ZGVisualize|Selection")
	bool HasPendingZoneGraphEdits() const { return bHasEditDraft; }

	/** 只读获取当前活动或编辑草稿的作者层快照（仅供外部程序化道路系统读取，不返回可写引用）。 */
	TConstArrayView<FZoneShapeSnapshot> GetActiveOrDraftSnapshots(bool bPreferDraft = true) const;

	/** 查询指定快照、路口边与物理槽位在候选校验中的实际连通转向掩码。 */
	bool QuerySlotCandidateConnectedTurns(int32 SnapshotIndex, int32 EntryId, int32 SlotIndex, int32& OutConnectedTurnsMask) const;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|ZGVisualize|Selection")
	FString LastRebuildError;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|ZGVisualize|Selection")
	FOnZGVizRebuildFinished OnRebuildFinished;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool OpenRoadEditor();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool CloseRoadEditor();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool IsRoadEditorOpen() const { return !RoadEditorSourceData.IsExplicitlyNull(); }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool IsRoadEditorDataSetCurrent() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool HasZoneGraphShapeSnapshots() const;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool ValidateZoneGraphEditDraft();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool DiscardZoneGraphEditDraft();

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|RoadEdit")
	FZGVizDraftValidationResult LastDraftValidation;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|RoadEdit")
	FString LastRoadEditorError;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|RoadEdit")
	FOnZGVizEditDraftChanged OnEditDraftChanged;

	/** 信号相位编辑态下点击场景入口边标签时触发（不切换车道编辑，只交由信号面板切换焦点/网格高亮）。 */
	FOnZGVizSignalEdgeMarkerClicked OnSignalEdgeMarkerClicked;

	/** 信号相位聚焦/取消聚焦入口边时广播（供程序化道路生成器同步着色真实路面）。 */
	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|RoadEdit")
	FOnZGVizSignalFocusedEdgeChanged OnSignalFocusedEdgeChanged;

	/** 面板上的关闭按钮：关面板 + 清选中 + 退出边视图（回到路口视图）。 */
	void HandleEdgePanelCloseRequested();

	void HandleSlotTurnTypeChanged(int32 ZoneIndex, int32 EntryId, int32 SlotIndex, FZoneLaneSlotType NewType);
	void HandleSlotTurnMaskChanged(int32 ZoneIndex, int32 EntryId, int32 SlotIndex, int32 TurnMask);

	void HandleEdgeProfileChanged(int32 ZoneIndex, int32 EdgeIndex, FGuid ProfileID);
	DECLARE_DELEGATE_RetVal_ThreeParams(bool, FPresentRoadPanel, APlayerController*, int32, const FZGVisualizeEdgeEntry&);
	DECLARE_DELEGATE_OneParam(FSetRoadPanelStatus, const FText&);
	FPresentRoadPanel PresentGameplayPanel;
	FSimpleDelegate CloseGameplayPanel;
	FSetRoadPanelStatus SetGameplayPanelStatus;

	DECLARE_DELEGATE_RetVal_TwoParams(bool, FPresentSignalPanel, APlayerController*, int32 /*ZoneIndex*/);
	FPresentSignalPanel PresentSignalPanel;
	FSimpleDelegate CloseSignalPanel;

	DECLARE_DELEGATE_RetVal_OneParam(bool, FOnZGVizStartRunRequested, FString& /*OutError*/);
	FOnZGVizStartRunRequested OnStartRunRequested;
	FSimpleDelegate OnStopRunRequested;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool CanToggleManagedSimulation() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool IsManagedSimulationRunning() const;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool RequestToggleManagedSimulation(FString& OutFeedback);

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|RoadEdit")
	ERoadEditorToolMode ActiveEditMode = ERoadEditorToolMode::RoadLane;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|RoadEdit")
	FOnZGVizEditModeChanged OnEditModeChanged;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "切换编辑器模式"))
	void SetEditMode(ERoadEditorToolMode NewMode);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "打开路口信号相位面板"))
	bool ShowSignalPanel(int32 ZoneIndex);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "关闭路口信号相位面板"))
	void HideSignalPanel();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool IsSignalPanelVisible() const { return SignalPanelZoneIndex != INDEX_NONE; }

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "绘制信号相位转向路径预览"))
	bool SetSignalPreviewLanes(int32 ZoneIndex, const TArray<int32>& GreenLanes, const TArray<int32>& RedLanes);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "绘制信号相位轨迹与冲突预览"))
	bool SetSignalPreviewState(
		int32 ZoneIndex,
		const TArray<int32>& GreenLanes,
		const TArray<int32>& ConflictGreenLanes,
		const TArray<int32>& RedStopEdgeIndices,
		const TArray<FVector>& ConflictPoints,
		bool bInClearance);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "设置空闲隐藏路网辅助线"))
	void SetIdleHideNetworkLines(bool bHide);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "闪烁高亮信号编辑入口边范围"))
	bool SetSignalFocusedEdge(int32 ZoneIndex, int32 EdgeIndex);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "清除入口边闪烁高亮"))
	void ClearSignalFocusedEdge();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "获取入口边闪烁线条数量"))
	int32 GetSignalFocusedEdgeLineCount() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "获取信号预览线条数量"))
	int32 GetSignalPreviewLineCount() const;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "清除信号相位预览线"))
	void ClearSignalPreview();

	/** 只读获取用于信号相位预览的有效 ZoneGraphStorage（有草稿且可重建时优先候选图，否则回退活动图） */
	bool ResolveStorageForSignalPreview(FZoneGraphStorage& OutCandidateStorage, const FZoneGraphStorage*& OutActiveStorage) const;

	FRoadCameraHandler RoadCameraHandler;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	TSubclassOf<UZGVizOverlayWidget> RoadEditorWidgetClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	int32 RoadEditorZOrder = 12;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	bool bShowCandidatePreviewOnValidation = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	bool bAutoPreviewPanelEdits = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	FLinearColor CandidatePreviewColor = FLinearColor(0.0f, 0.8f, 1.0f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	bool bOverlayActiveNetworkInPreview = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI", meta = (EditCondition = "bOverlayActiveNetworkInPreview"))
	float CandidatePreviewHeight = 25.0f;

	UPROPERTY(BlueprintAssignable, Category = "ZGVisualize|Selection")
	FOnZGVizSelectionChanged OnSelectionChanged;

	/**
	 * 显示路口标记：为当前可见的每个路口挂一个标记组件，已经有的就地更新。
	 *
	 * 组件是 UWidgetComponent（Screen 空间），世界坐标锚在路口控制点中心。
	 * 相机怎么转都不用再调一次 —— 投影和屏外隐藏由 Slate 的世界部件层每帧自己做。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	bool ShowIntersectionMarkers();

	/**
	 * 收掉所有标记，并还原鼠标光标。
	 * 只还原光标，不回退输入模式 —— UE 没有读取当前输入模式的接口，
	 * 硬设成 GameOnly 有可能踩坏游戏自己的 HUD 输入模式。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	void HideIntersectionMarkers();

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "TrafficSim|ZGVisualize|UI")
	bool IsMarkerUIEnabled() const { return MarkerComponents.Num() > 0; }

	/**
	 * 进入某个路口的"边视图"：收掉所有路口图标，为该路口的每条边挂一个可点图标。
	 *
	 * 边图标锚在 FZGVisualizeEdgeEntry::Anchor（该边所有车道首点的平均），
	 * 点击走的是和路口图标同一条链路（HandleMarkerPicked → SelectEdge）。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	bool ShowEdgeMarkers(int32 ZoneIndex);

	/** 退出边视图：收掉边图标，并把路口图标放回来。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	void HideEdgeMarkers();

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "TrafficSim|ZGVisualize|UI")
	bool IsEdgeViewActive() const { return EdgeMarkerComponents.Num() > 0; }

	/**
	 * 显示某条边的车道面板：已经开着就就地换内容，没开就新建。
	 * 由 SelectEdge() 自动调用，也可以手动调（幂等）。
	 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	void ShowEdgePanel(int32 ZoneIndex, int32 EdgeIndex);

	/** 收掉车道面板。只销毁面板控件，不动选中态、也不动 3D 高亮。 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|ZGVisualize|UI")
	void HideEdgePanel();

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "TrafficSim|ZGVisualize|UI")
	bool IsEdgePanelVisible() const { return PanelZoneIndex != INDEX_NONE && PanelEdgeIndex != INDEX_NONE; }

	/** 路口图标用哪个控件类；留空则用 C++ 基类（引擎默认按钮外观）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	TSubclassOf<UZGVizClickableWidget> MarkerWidgetClass;

	/** 边图标用哪个控件类；留空则与路口图标同一个 C++ 基类。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	TSubclassOf<UZGVizClickableWidget> EdgeMarkerWidgetClass;

	/**
	 * 边图标在屏幕上的整体尺寸（Slate 单位），零表示不约束。
	 * 比路口图标宽得多 —— 边图标要装下 "Edge 3 - 2 path(s)" 这种横条文字。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	FVector2D EdgeMarkerDrawSize = FVector2D(168.0, 40.0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	bool bFocusCameraOnEdgeClick = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "bFocusCameraOnEdgeClick"))
	float EdgeFocusDistance = 1800.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "bFocusCameraOnEdgeClick"))
	float EdgeFocusHeight = 900.0f;

	/** 车道面板用哪个控件类；留空则用 C++ 基类。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	TSubclassOf<UZGVizEdgeListWidget> EdgeListWidgetClass;

	/** 面板里的车道行用哪个控件类；留空则用 C++ 基类。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	TSubclassOf<UZGVizLaneRowWidget> LaneRowWidgetClass;

	/**
	 * 面板的 viewport ZOrder，默认压在标记（MarkerLayerZOrder=10）之上。
	 *
	 * 这个值和 MarkerLayerZOrder 是同一套排序：UGameViewportWidget 的 AddToViewport 与
	 * UWidgetComponent 的 Screen 空间世界层最终都落到 SGameLayerManager 里
	 * 同一个 PlayerLayer 的 SOverlay 上（见 SGameLayerManager.cpp 的
	 * AddWidgetForPlayer / AddLayerForPlayer，两者都是 Widget->AddSlot(ZOrder)）。
	 *
	 * 取「面板在上」是因为：标记是按钮，压住面板的行时会把点击吃掉，
	 * 表现为「点行没反应」；而面板挡住标记至少看得见，也更容易理解。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	int32 EdgePanelZOrder = 11;

	/**
	 * 标记所在 Slate 图层的 ZOrder，用来压过普通 HUD。
	 * 只在图层首次创建时生效（引擎的限制），运行中改这个值不会重排已有图层。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	int32 MarkerLayerZOrder = 10;

	/**
	 * 钉住标记在屏幕上的整体尺寸（Slate 单位），零表示不约束、用控件自己的期望尺寸。
	 *
	 * 按钮做根时外面没有槽位，尺寸完全由内容撑出来（图片的 Brush.ImageSize），
	 * 图片一大标记就巨大且拖不动，所以这里给一个硬约束。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	FVector2D MarkerDrawSize = FVector2D(64.0, 64.0);

	/** 扫描完成后是否顺手把标记同步出来。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	bool bShowMarkersOnScan = true;

	/** 最多同时挂多少个标记；超出部分按距离从远到近丢弃。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	int32 MaxMarkers = 200;

	/** 超过这个距离的路口不挂标记（厘米），0 表示不限。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize|UI")
	float MaxMarkerDistance = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize|Selection")
	int32 SelectedZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize|Selection")
	int32 SelectedEdgeIndex = INDEX_NONE;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	bool CommitZoneGraph(bool bFromEditor);
	bool ResolveZoneGraphData();
	void BindZoneGraphData(AZoneGraphData* Data);
	void InvalidateZoneGraphData(AActor* Data);
	void ReleaseRoadEditorSessionIfUnused();

	void HandleZoneGraphDataDestroyed(AActor* Data);

	UFUNCTION()
	void HandleZoneGraphDataEndPlay(AActor* Data, EEndPlayReason::Type EndPlayReason);

	void ResolveIntersectionFilter();

	/** 确保渲染器使用当前 Actor 的线批次组件。 */
	bool EnsureRendererReady();
	void ReleaseRenderer();

	/** 撤掉上一次扫描留下的高亮，当前选中的路口会保留。 */
	void ClearScannedHighlights();

	/**
	 * 把上次扫描到的路口筛一遍，结果按距离从近到远。
	 * 只做世界空间的筛选与截断，投影、屏外剔除交给 Slate 的世界部件层。
	 */
	void CollectVisibleZones(TArray<int32>& OutZoneIndices) const;

	/** 为 ZoneIndex 建一个标记组件，已经有的就地更新位置与芯片参数。 */
	void SyncMarkerForZone(int32 ZoneIndex, const FZGVisualizeZoneEntry& Entry, APlayerController* PlayerController);

	/** 销毁所有标记组件；bRestoreMouseCursor 决定是否还原打开前的鼠标光标状态。 */
	void ReleaseMarkers(bool bRestoreMouseCursor);

	/** 把当前选中态写回每个芯片，让外观跟上。 */
	void SyncMarkerSelection();

	void HandleMarkerPicked(const FZGVisualizePick& InPick);
	void FocusCameraOnEdge(int32 ZoneIndex, int32 EdgeIndex);
	void ReleaseEdgeFocusCamera();

	/** 销毁所有边图标组件。不动选中态，也不动路口图标。 */
	void ReleaseEdgeMarkers();

	/** 把当前选中的边刷到每个边图标，让图标的选中态跟上。 */
	void SyncEdgeMarkerSelection();

	/** 按当前活动/草稿快照刷新已展开边图标上的进口道数与提示。 */
	void RefreshEdgeMarkerLabels();

	void BeginEditDraftLocked();
	void RecordEditedSlot(int32 SnapshotIndex, int32 EntryId, int32 SlotIndex);
	void ResetEditDraft();
	bool IsEditBaseCurrentLocked() const;
	void NotifyDraftChanged();
	void SchedulePanelRefresh();
	void RefreshSelectedEdgePanel();
	void UpdatePanelPreviewStatus();
	void RefreshLaneNumberMarkers(int32 ZoneIndex, const FZGVisualizeEdgeEntry& Edge);
	void ReleaseLaneNumberMarkers();
	bool GetZoneEdgesInternal(int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges, bool bUseDraft) const;
	void ReportPanelEditFailure(bool bProfileRequest);
	bool DrawCandidatePreview(const FZoneGraphStorage& Candidate);
	void ClearCandidatePreview();

	/** 一个路口一个标记组件，键是 Zone 索引。只在路口视图下非空。 */
	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<UWidgetComponent>> MarkerComponents;

	/** 一个边一个标记组件，键是 Edge 索引。只在边视图下非空。 */
	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<UWidgetComponent>> EdgeMarkerComponents;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UWidgetComponent>> LaneNumberMarkers;

	/** 车道面板，挂在 viewport 上；没打开时为空。 */
	UPROPERTY(Transient)
	TObjectPtr<UZGVizEdgeListWidget> EdgeListWidget;

	UPROPERTY(Transient)
	TObjectPtr<ACameraActor> EdgeFocusCamera;
	TWeakObjectPtr<APlayerController> EdgeFocusController;
	TWeakObjectPtr<AActor> PreviousEdgeViewTarget;

	UPROPERTY(Transient)
	TObjectPtr<UZGVizOverlayWidget> RoadEditorWidget;

	UPROPERTY(Transient)
	TObjectPtr<ULineBatchComponent> NetworkLineBatch;

	UPROPERTY(Transient)
	TObjectPtr<ULineBatchComponent> CandidatePreviewLineBatch;

	void UpdateNetworkLineVisibility();
	void HandleSignalEdgeBlinkTimer();

	UPROPERTY(Transient)
	TObjectPtr<ULineBatchComponent> SignalPreviewLineBatch;

	UPROPERTY(Transient)
	TObjectPtr<ULineBatchComponent> SignalFocusedEdgeLineBatch;

	UPROPERTY(Transient)
	TObjectPtr<UProceduralMeshComponent> SignalFocusedEdgeGridMesh;

	FTimerHandle SignalEdgeBlinkTimer;
	bool bIdleHideNetworkLines = false;
	bool bSignalFocusedEdgeBlinkOn = true;
	int32 EdgeMarkerZoneIndex = INDEX_NONE;
	int32 SignalFocusedZoneIndex = INDEX_NONE;
	int32 SignalFocusedEdgeIndex = INDEX_NONE;

	void SetPanelStatus(const FText& Status);
	bool bGameplayPanel = false;
	int32 PanelZoneIndex = INDEX_NONE;
	int32 PanelEdgeIndex = INDEX_NONE;
	int32 SignalPanelZoneIndex = INDEX_NONE;
	bool bPanelPreviewPending = false;
	bool bNetworkLineVisibilitySuppressed = false;
	struct FSlotConnections
	{
		int32 Count = 0;
		int32 Turns = 0;
	};
	bool bHasCandidateSlotConnections = false;
	TMap<FIntVector, FSlotConnections> CandidateSlotConnections;

	/** 打开标记之前的鼠标光标状态，关闭时还原。 */
	bool bSavedShowMouseCursor = false;

	/**
	 * bSavedShowMouseCursor 是否已经记过了。
	 *
	 * 不能用 MarkerComponents.Num() == 0 来判"是不是第一次打开" —— 进边视图时会先把它清空，
	 * 等回来重新挂路口图标时那个条件又成立，会把用户原本的光标状态覆盖成 true。
	 */
	bool bMarkerCursorSaved = false;

	/** 取本地玩家 0 号的相机。只在游戏世界（PIE / 打包）里有效。 */
	bool GetViewCameraPOV(FVector& OutLocation, FRotator& OutRotation, float& OutFOVDegrees, float& OutAspectRatio) const;

	/** 视锥与参考平面相交出的地面梯形，压平到同一高度，随后由查询按 Height 向上向下扩。 */
	void ComputeViewBoundsPoints(const FVector& ViewLocation, const FRotator& ViewRotation, float FOVDegrees, float AspectRatio, float ReferenceZ, TArray<FVector>& OutPoints) const;

	/** 存储 -> ZoneEntries，含按边分桶的车道。会加存储锁。 */
	void RebuildModel();

	/** ZoneEntries -> 线批次。会加存储锁。 */
	void RedrawLines();

	/** 把上一次的选中恢复成普通外观，再给当前选中上色。会加存储锁。 */
	void ApplySelectionToLines(int32 PreviousZoneIndex, int32 PreviousEdgeIndex);

	const FZGVisualizeZoneEntry* FindZoneEntry(int32 ZoneIndex) const;
	static const FZGVisualizeEdgeEntry* FindEdgeEntry(const FZGVisualizeZoneEntry& Zone, int32 EdgeIndex);

	TWeakObjectPtr<AZoneGraphData> ZoneGraphData;
	TWeakObjectPtr<AZoneGraphData> RoadEditorSourceData;
	TWeakObjectPtr<UWorld> DataObserverWorld;
	FDelegateHandle DataDestroyedHandle;

	UPROPERTY(Transient)
	TArray<FZoneShapeSnapshot> EditDraftSnapshots;

	UPROPERTY(Transient)
	TArray<FZoneShapeSnapshot> EditBaseSnapshots;

	/** 蓝框局部渠化使用的未拆分基线快照（本轮草稿内），保证幂等重编译。 */
	UPROPERTY(Transient)
	TArray<FZoneShapeSnapshot> ChannelizationBaseSnapshots;

	/** 蓝框局部渠化覆写表（(ZoneIndex, EdgeIndex) -> TargetProfileID）。 */
	TMap<TPair<int32, int32>, FGuid> ChannelizationOverridesByEdge;

	/** 跨提交保留的未拆分基线快照与覆写表，支持发布跑车后回到编辑继续改回或切换配比。 */
	UPROPERTY(Transient)
	TArray<FZoneShapeSnapshot> PersistentChannelizationBaseSnapshots;

	TMap<TPair<int32, int32>, FGuid> PersistentChannelizationOverrides;
	TWeakObjectPtr<AZoneGraphData> PersistentChannelizationSourceData;
	int32 PersistentChannelizationPublishedSnapshotCount = INDEX_NONE;

	void ResolveChannelizationWorkingBaseLocked(
		TArray<FZoneShapeSnapshot>& OutBaseSnapshots,
		TMap<TPair<int32, int32>, FGuid>& OutOverrides,
		bool bSyncSlotsFromActiveOrDraft) const;
	void ClearPersistentChannelizationState();

	UPROPERTY(Transient)
	FZoneGraphStorage EditBaseStorage;

	UPROPERTY(Transient)
	FZoneGraphBuildSettings EditBaseBuildSettings;

	TWeakObjectPtr<AZoneGraphData> EditSourceData;
	uint32 EditBaseShapeHash = 0;
	bool bHasEditDraft = false;
	bool bHasProfileEditDraft = false;
	bool bDraftRequiresCoordinator = false;
	FString LastProfileConflict;
	bool bPanelProfileRefreshPending = false;
	TMap<TPair<int32, int32>, int32> HighestEditedSlotByEntry;
	FTimerHandle PendingPanelUpdateTimer;

	FZGVisualizeLineRenderer Renderer;
	TArray<FZGVisualizeZoneEntry> ZoneEntries;
	FZoneGraphTagFilter IntersectionFilter;
	bool bIntersectionFilterValid = false;
	bool bVisualizationEnabled = false;
	uint32 CachedShapeHash = 0;
};
