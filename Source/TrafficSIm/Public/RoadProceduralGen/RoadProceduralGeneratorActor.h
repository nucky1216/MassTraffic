#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "RoadProceduralGen/CNRoadFacilityAssembler.h"
#include "RoadProceduralGen/RoadBaseMeshBuilder.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadSurfaceMarkingISMBuilder.h"
#include "RoadProceduralGen/RoadsideDistrictAssembler.h"
#include "RoadTrafficEditSubsystem.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "RoadProceduralGeneratorActor.generated.h"

class AZoneGraphData;
class AZoneGraphDrawActor;
class URoadProceduralStyleDataAsset;
class USceneComponent;
class UWidgetComponent;

/**
 * 模型联动 ZoneGraph 程序化道路生成协调入口 Actor。
 * 零逐帧 Tick，严格按事件驱动或编辑器按钮触发；对 AZoneGraphData 读取均使用局部 StorageLock。
 */
UCLASS(Blueprintable, ClassGroup = (TrafficSim), meta = (DisplayName = "程序化道路生成器"))
class TRAFFICSIM_API ARoadProceduralGeneratorActor : public AActor
{
	GENERATED_BODY()

public:
	ARoadProceduralGeneratorActor();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural", meta = (DisplayName = "目标 ZoneGraph 数据"))
	TObjectPtr<AZoneGraphData> TargetZoneGraphData;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural", meta = (DisplayName = "道路样式资产配置表"))
	TObjectPtr<URoadProceduralStyleDataAsset> StyleDataAsset;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural", meta = (DisplayName = "关联路网可视化/编辑 Actor"))
	TObjectPtr<AZoneGraphDrawActor> LinkedDrawActor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural", meta = (DisplayName = "BeginPlay 自动重建"))
	bool bRebuildOnBeginPlay = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural", meta = (DisplayName = "优先读取编辑草稿快照"))
	bool bPreferDraftSnapshots = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|Editor", meta = (DisplayName = "编辑器实时预览"))
	bool bPreviewInEditor = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|Debug", meta = (DisplayName = "显示信号灯下方调试箭头牌"))
	bool bShowDebugSignalIndicator = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|HUD", meta = (DisplayName = "显示俯视角入口边相位倒计时HUD"))
	bool bShowScreenSignalHUD = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "启用L4沿路建筑与街景生成"))
	bool bEnableRoadsideDistrict = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "关卡街区随机种子(DistrictSeed)"))
	int32 DistrictSeed = 202601;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "默认街区主题分区"))
	EProceduralDistrictTheme DistrictTheme = EProceduralDistrictTheme::Mixed;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "商业/住宅最大层数", ClampMin = "1", ClampMax = "4"))
	int32 MaxBuildingFloors = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "是否生成人行道路灯与行道树"))
	bool bEnableDistrictStreetFurniture = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural|District", meta = (DisplayName = "指定地块语义覆写表(1m量化坐标)"))
	TMap<FIntPoint, EProceduralLotOverrideKind> LotOverrides;

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "重建程序化道路"))
	bool RebuildProceduralRoads();

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "随机换一批L4街景并锁定Seed"))
	void RandomizeDistrictSeed();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "仅重建L4沿路建筑与街景"))
	bool RebuildRoadsideDistrict();

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "清空程序化道路"))
	void ClearProceduralRoads();

	bool RebuildFromSnapshotArray(const TArray<FZoneShapeSnapshot>& Snapshots);

	bool RebuildFromSnapshots(TConstArrayView<FZoneShapeSnapshot> Snapshots);

	/**
	 * 不重建 L1 路基，仅从快照刷新 L2 CPD + L3a 路面标符 + L3b 中国国标设施。
	 * 用于编辑草稿切换 LaneProfile/转向/放弃回滚的 0ms-毫秒级实时响应。
	 */
	bool SyncMarkingsAndFacilitiesFromSnapshots(TConstArrayView<FZoneShapeSnapshot> Snapshots);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "刷新单段路面CPD参数"))
	bool RefreshSegmentCPD(int32 SplineSnapshotIndex, float DraftHighlightAlpha = 0.0f, float WaitHeatmapIntensity = 0.0f);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "设置路段公交与可变车道掩码"))
	bool SetSegmentSpecialLaneMasks(int32 SplineSnapshotIndex, int32 BusLaneBits, int32 VariableLaneBits);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "应用DrawActor调试线收敛"))
	void ApplyDrawActorLineConvergence(bool bConverge);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "切换道路视觉显示模式"))
	void SetVisualMode(ERoadProceduralVisualMode NewMode);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "同步信号灯自发光状态"))
	int32 SyncTrafficLightVisualStates();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural|Debug", meta = (DisplayName = "切换信号灯下方调试箭头牌可见性"))
	void SetDebugSignalIndicatorVisible(bool bVisible);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural|HUD", meta = (DisplayName = "切换俯视角入口边相位倒计时HUD可见性"))
	void SetScreenSignalHUDVisible(bool bVisible);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural|HUD")
	bool ShouldShowEdgeSignalHUD() const;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "全局开关等待热力图"))
	void SetGlobalWaitHeatmapEnabled(bool bEnabled);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "批量刷新路段等待热力图强度"))
	void UpdateSegmentWaitHeatmaps(const TMap<int32, float>& WaitIntensityBySplineSnap);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "切换单段钢桁架桥形态"))
	bool SetSegmentBridgeTrussOverride(int32 SplineSnapshotIndex, bool bEnableTruss);

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "导出L4建筑避让禁建盒与视线净空区"))
	void ExportSpatialExclusionZones(
		TArray<FRoadExclusionBox>& OutExclusionBoxes,
		TArray<FRoadSightlineKeepOutZone>& OutSightlineZones,
		float ExtraSideMarginCm = 150.0f,
		float SightlineKeepOutRadiusCm = 600.0f) const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "检测世界坐标是否允许L4建筑生成"))
	bool IsWorldPointClearForBuilding(const FVector& WorldPoint, float BuildingRadiusCm = 250.0f) const;

	/**
	 * 读取当前场景实际生效的停止线前白色实线长度与停止线退让距离（cm）：
	 * 优先实测读取 AsphaltMarkingMaterial 材质标量参数 SolidApproachLengthM / StopLineSetbackM，
	 * 未命中时回退 StyleDataAsset->LayoutParams，实现画面白实线与自主变道禁止区的厘米级单源对齐。
	 */
	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural", meta = (DisplayName = "读取当前实线与停止线边界(cm)"))
	bool QueryEffectiveRoadMarkingBoundsCm(float& OutSolidApproachLenCm, float& OutStopLineSetbackCm) const;

	/** 从指定 World 中的程序化道路生成器读取实际生效的实线长度与停止线退让距离（cm） */
	static bool FindEffectiveRoadMarkingBoundsInWorld(
		const UWorld* World,
		float& OutSolidApproachLenCm,
		float& OutStopLineSetbackCm);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	int32 GetBuiltSegmentCount() const { return ExtractedSegments.Num(); }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	int32 GetBuiltIntersectionCount() const { return ExtractedIntersections.Num(); }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	int32 GetBuiltTransitionCount() const { return ExtractedTransitions.Num(); }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	int32 GetBuiltSplineMeshCount() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	int32 GetBuiltProcMeshCount() const;

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	ERoadProceduralVisualMode GetVisualMode() const { return CurrentVisualMode; }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	const FRoadBaseMeshStats& GetLastBaseMeshStats() const { return LastBaseMeshStats; }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	const FRoadSurfaceMarkingStats& GetLastMarkingStats() const { return LastMarkingStats; }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	const FCNRoadFacilityStats& GetLastFacilityStats() const { return LastFacilityStats; }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadProcedural")
	const FRoadsideDistrictStats& GetLastDistrictStats() const { return LastDistrictStats; }

	const FRoadLinkGroupRegistry& GetLinkGroupRegistry() const { return LinkGroupRegistry; }
	const TArray<FRoadSegmentTopology>& GetExtractedSegments() const { return ExtractedSegments; }
	const TArray<FIntersectionPolygonTopology>& GetExtractedIntersections() const { return ExtractedIntersections; }
	const TArray<FRoadTransitionTopology>& GetExtractedTransitions() const { return ExtractedTransitions; }
	const TArray<FProceduralSignalHeadBinding>& GetSignalHeadBindings() const { return SignalBindings; }
	const TArray<FProceduralSignalCountdownBinding>& GetSignalCountdownBindings() const { return CountdownBindings; }
	const TArray<TObjectPtr<UWidgetComponent>>& GetEdgeSignalHUDComponents() const { return EdgeSignalHUDComponents; }
	const FRoadSurfaceMarkingISMSet& GetSurfaceMarkingISMSet() const { return MarkingISMSet; }
	const FCNRoadFacilityISMSet& GetCNFacilityISMSet() const { return FacilityISMSet; }
	const FRoadsideDistrictISMSet& GetRoadsideDistrictISMSet() const { return DistrictISMSet; }

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void PostRegisterAllComponents() override;
	virtual void BeginDestroy() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

private:
	void ResolveSceneReferences();
	void BindDrawActorDelegates();
	void UnbindDrawActorDelegates();
#if WITH_EDITOR
	void BindEditorZoneGraphDelegates();
	void UnbindEditorZoneGraphDelegates();
	void HandleEditorZoneGraphBuildDone(const struct FZoneGraphBuildData& BuildData);
	void RefreshEditorPreviewIfAllowed();
#endif

	UFUNCTION()
	void HandleDrawActorDraftChanged();

	UFUNCTION()
	void HandleDrawActorRebuildFinished(bool bSuccess, const FString& Error);

	UFUNCTION()
	void HandleDrawActorSelectionChanged(int32 ZoneIndex, int32 EdgeIndex);

	UFUNCTION()
	void HandleDrawActorSignalFocusedEdgeChanged(int32 ZoneIndex, int32 EdgeIndex);

	UFUNCTION()
	void HandleDrawActorEditModeChanged(ERoadEditorToolMode NewMode);

	float ResolveSegmentHighlightMode(int32 SplineSnapshotIndex) const;

	UFUNCTION()
	void HandleRoadEditPhaseChanged(ERoadTrafficEditPhase NewPhase, const FString& Error);

	UFUNCTION()
	void HandleManagedSimulationStateChanged(bool bIsRunning);

	void HandleIntersectionSignalStateChanged(int32 ZoneIndex);
	void HandleSignalCountdownSecondChanged(int32 ZoneIndex);
	void RebuildEdgeSignalHUDComponents();
	void ReleaseEdgeSignalHUDComponents();
	void SyncCountdownAndHUDStates();
	void UpdateEdgeSignalHUDVisibility();

	UPROPERTY(VisibleAnywhere, Category = "RoadProcedural")
	TObjectPtr<USceneComponent> ProceduralRoot;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UActorComponent>> GeneratedComponents;

	FRoadSurfaceMarkingISMSet MarkingISMSet;
	FCNRoadFacilityISMSet FacilityISMSet;
	FRoadsideDistrictISMSet DistrictISMSet;
	FRoadBaseMeshStats LastBaseMeshStats;
	FRoadSurfaceMarkingStats LastMarkingStats;
	FCNRoadFacilityStats LastFacilityStats;
	FRoadsideDistrictStats LastDistrictStats;
	TArray<FProceduralSignalHeadBinding> SignalBindings;
	TArray<FProceduralSignalCountdownBinding> CountdownBindings;
	UPROPERTY(Transient)
	TArray<TObjectPtr<UWidgetComponent>> EdgeSignalHUDComponents;
	TMap<int32, FRoadSegmentSpecialMasks> SegmentSpecialMasks;
	TMap<int32, float> SegmentWaitHeatmapValues;
	TMap<int32, bool> BridgeTrussOverrideBySplineSnap;
	TArray<FZoneShapeSnapshot> CachedWorkingSnapshots;

	TArray<FRoadSegmentBuiltComponents> BuiltSegments;
	TMap<int32, int32> SplineSnapToBuiltIndex;
	TArray<FRoadSegmentTopology> ExtractedSegments;
	TArray<FIntersectionPolygonTopology> ExtractedIntersections;
	TArray<FRoadTransitionTopology> ExtractedTransitions;
	FRoadLinkGroupRegistry LinkGroupRegistry;
	ERoadProceduralVisualMode CurrentVisualMode = ERoadProceduralVisualMode::RuntimeReadOnly;
	int32 SelectedPolyZoneIndex = INDEX_NONE;
	int32 SelectedEdgeIndex = INDEX_NONE;
	int32 ActiveHighlightedSplineSnapIdx = INDEX_NONE;
	int32 SignalFocusedSplineSnapIdx = INDEX_NONE;
	float SignalFocusedHighlightMode = 0.0f;
	bool bGlobalWaitHeatmapEnabled = false;
	bool bDelegatesBound = false;
	bool bPhaseDelegateBound = false;
	bool bSimStateDelegateBound = false;
	bool bIsRebuildingProcedural = false;
	FDelegateHandle SignalStateChangedHandle;
	FDelegateHandle SignalCountdownSecondHandle;
#if WITH_EDITOR
	FDelegateHandle EditorZoneGraphBuildHandle;
#endif
};
