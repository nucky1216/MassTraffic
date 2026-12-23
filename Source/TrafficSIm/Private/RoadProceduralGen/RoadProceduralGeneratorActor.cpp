#include "RoadProceduralGen/RoadProceduralGeneratorActor.h"

#include "Blueprint/UserWidget.h"
#include "Components/SceneComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeLock.h"
#include "ProceduralMeshComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"
#include "RoadProceduralGen/RoadMarkingCPDDriver.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"
#include "RoadProceduralGen/TrafficSignalEdgeHUDWidget.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"
#if WITH_EDITOR
#include "ZoneGraphBuilder.h"
#include "ZoneGraphDelegates.h"
#include "ZoneGraphSubsystem.h"
#endif

static TAutoConsoleVariable<int32> CVarRoadProceduralEnable(
	TEXT("r.Traffic.RoadProcedural.Enable"),
	1,
	TEXT("程序化道路生成总开关 (1=启用, 0=禁用)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRoadProceduralDebugAnchors(
	TEXT("r.Traffic.RoadProcedural.DebugAnchors"),
	0,
	TEXT("是否绘制路段槽位与路口边锚点辅助调试标记 (0=关, 1=开)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRoadProceduralHeatmapOverlay(
	TEXT("r.Traffic.RoadProcedural.HeatmapOverlay"),
	0,
	TEXT("观察态等待热力图叠加模式 (0=关闭, 1=开启)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarScreenSignalHUD(
	TEXT("r.Traffic.RoadProcedural.ScreenSignalHUD"),
	1,
	TEXT("俯视角入口边相位与倒计时屏幕控件总开关 (1=启用, 0=禁用)"),
	ECVF_Default);

ARoadProceduralGeneratorActor::ARoadProceduralGeneratorActor()
{
	PrimaryActorTick.bCanEverTick = false;

	ProceduralRoot = CreateDefaultSubobject<USceneComponent>(TEXT("ProceduralRoot"));
	SetRootComponent(ProceduralRoot);
}

void ARoadProceduralGeneratorActor::BeginPlay()
{
	Super::BeginPlay();

	ResolveSceneReferences();
	BindDrawActorDelegates();

	if (UWorld* World = GetWorld())
	{
		if (UTrafficLightSubsystem* LightSub = World->GetSubsystem<UTrafficLightSubsystem>())
		{
			if (!SignalStateChangedHandle.IsValid())
			{
				SignalStateChangedHandle = LightSub->OnIntersectionSignalStateChanged.AddUObject(
					this,
					&ARoadProceduralGeneratorActor::HandleIntersectionSignalStateChanged);
			}
			if (!SignalCountdownSecondHandle.IsValid())
			{
				SignalCountdownSecondHandle = LightSub->OnSignalCountdownSecondChanged.AddUObject(
					this,
					&ARoadProceduralGeneratorActor::HandleSignalCountdownSecondChanged);
			}
		}
	}

	if (bRebuildOnBeginPlay && CVarRoadProceduralEnable.GetValueOnGameThread() != 0)
	{
		RebuildProceduralRoads();
	}
}

void ARoadProceduralGeneratorActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (SignalStateChangedHandle.IsValid() || SignalCountdownSecondHandle.IsValid())
	{
		if (UWorld* World = GetWorld())
		{
			if (UTrafficLightSubsystem* LightSub = World->GetSubsystem<UTrafficLightSubsystem>())
			{
				if (SignalStateChangedHandle.IsValid())
				{
					LightSub->OnIntersectionSignalStateChanged.Remove(SignalStateChangedHandle);
				}
				if (SignalCountdownSecondHandle.IsValid())
				{
					LightSub->OnSignalCountdownSecondChanged.Remove(SignalCountdownSecondHandle);
				}
			}
		}
		SignalStateChangedHandle.Reset();
		SignalCountdownSecondHandle.Reset();
	}
	UnbindDrawActorDelegates();
#if WITH_EDITOR
	UnbindEditorZoneGraphDelegates();
#endif
	Super::EndPlay(EndPlayReason);
}

void ARoadProceduralGeneratorActor::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
#if WITH_EDITOR
	RefreshEditorPreviewIfAllowed();
#endif
}

void ARoadProceduralGeneratorActor::PostRegisterAllComponents()
{
	Super::PostRegisterAllComponents();
#if WITH_EDITOR
	BindEditorZoneGraphDelegates();
	RefreshEditorPreviewIfAllowed();
#endif
}

void ARoadProceduralGeneratorActor::BeginDestroy()
{
#if WITH_EDITOR
	UnbindEditorZoneGraphDelegates();
#endif
	Super::BeginDestroy();
}

#if WITH_EDITOR
void ARoadProceduralGeneratorActor::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	RefreshEditorPreviewIfAllowed();
}

void ARoadProceduralGeneratorActor::BindEditorZoneGraphDelegates()
{
	UWorld* World = GetWorld();
	if (!World || World->IsGameWorld() || HasAnyFlags(RF_ClassDefaultObject) || IsTemplate())
	{
		return;
	}
	if (!EditorZoneGraphBuildHandle.IsValid())
	{
		EditorZoneGraphBuildHandle = UE::ZoneGraphDelegates::OnZoneGraphDataBuildDone.AddUObject(
			this,
			&ARoadProceduralGeneratorActor::HandleEditorZoneGraphBuildDone);
	}
}

void ARoadProceduralGeneratorActor::UnbindEditorZoneGraphDelegates()
{
	if (EditorZoneGraphBuildHandle.IsValid())
	{
		UE::ZoneGraphDelegates::OnZoneGraphDataBuildDone.Remove(EditorZoneGraphBuildHandle);
		EditorZoneGraphBuildHandle.Reset();
	}
}

void ARoadProceduralGeneratorActor::HandleEditorZoneGraphBuildDone(const FZoneGraphBuildData& BuildData)
{
	RefreshEditorPreviewIfAllowed();
}

void ARoadProceduralGeneratorActor::RefreshEditorPreviewIfAllowed()
{
	UWorld* World = GetWorld();
	if (!World || World->IsGameWorld() || HasAnyFlags(RF_ClassDefaultObject) || IsTemplate() || bIsRebuildingProcedural)
	{
		return;
	}

	if (bPreviewInEditor && CVarRoadProceduralEnable.GetValueOnGameThread() != 0)
	{
		RebuildProceduralRoads();
	}
	else
	{
		ClearProceduralRoads();
	}
}
#endif

void ARoadProceduralGeneratorActor::ResolveSceneReferences()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	if (!StyleDataAsset)
	{
		StyleDataAsset = LoadObject<URoadProceduralStyleDataAsset>(
			nullptr,
			TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	}

	if (!LinkedDrawActor)
	{
		for (TActorIterator<AZoneGraphDrawActor> It(World); It; ++It)
		{
			LinkedDrawActor = *It;
			break;
		}
	}

	if (!TargetZoneGraphData)
	{
		for (TActorIterator<AZoneGraphData> It(World); It; ++It)
		{
			TargetZoneGraphData = *It;
			break;
		}
	}
}

void ARoadProceduralGeneratorActor::BindDrawActorDelegates()
{
	if (!bDelegatesBound && LinkedDrawActor)
	{
		LinkedDrawActor->OnEditDraftChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorDraftChanged);
		LinkedDrawActor->OnRebuildFinished.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorRebuildFinished);
		LinkedDrawActor->OnSelectionChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorSelectionChanged);
		LinkedDrawActor->OnSignalFocusedEdgeChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorSignalFocusedEdgeChanged);
		LinkedDrawActor->OnEditModeChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorEditModeChanged);
		bDelegatesBound = true;
	}

	if (!bPhaseDelegateBound && GetWorld())
	{
		if (URoadTrafficEditSubsystem* EditSubsystem = GetWorld()->GetSubsystem<URoadTrafficEditSubsystem>())
		{
			EditSubsystem->OnPhaseChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleRoadEditPhaseChanged);
			bPhaseDelegateBound = true;
		}
	}

	if (!bSimStateDelegateBound && GetWorld())
	{
		if (UTrafficSimSubsystem* SimSubsystem = GetWorld()->GetSubsystem<UTrafficSimSubsystem>())
		{
			SimSubsystem->OnManagedSimulationStateChanged.AddDynamic(this, &ARoadProceduralGeneratorActor::HandleManagedSimulationStateChanged);
			bSimStateDelegateBound = true;
		}
	}
}

void ARoadProceduralGeneratorActor::UnbindDrawActorDelegates()
{
	if (bDelegatesBound && LinkedDrawActor)
	{
		LinkedDrawActor->OnEditDraftChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorDraftChanged);
		LinkedDrawActor->OnRebuildFinished.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorRebuildFinished);
		LinkedDrawActor->OnSelectionChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorSelectionChanged);
		LinkedDrawActor->OnSignalFocusedEdgeChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorSignalFocusedEdgeChanged);
		LinkedDrawActor->OnEditModeChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleDrawActorEditModeChanged);
	}
	bDelegatesBound = false;

	if (bPhaseDelegateBound && GetWorld())
	{
		if (URoadTrafficEditSubsystem* EditSubsystem = GetWorld()->GetSubsystem<URoadTrafficEditSubsystem>())
		{
			EditSubsystem->OnPhaseChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleRoadEditPhaseChanged);
		}
	}
	bPhaseDelegateBound = false;

	if (bSimStateDelegateBound && GetWorld())
	{
		if (UTrafficSimSubsystem* SimSubsystem = GetWorld()->GetSubsystem<UTrafficSimSubsystem>())
		{
			SimSubsystem->OnManagedSimulationStateChanged.RemoveDynamic(this, &ARoadProceduralGeneratorActor::HandleManagedSimulationStateChanged);
		}
	}
	bSimStateDelegateBound = false;
}

bool ARoadProceduralGeneratorActor::RebuildProceduralRoads()
{
	if (bIsRebuildingProcedural || CVarRoadProceduralEnable.GetValueOnGameThread() == 0)
	{
		return false;
	}
	TGuardValue<bool> ReentryGuard(bIsRebuildingProcedural, true);

	ResolveSceneReferences();

	TArray<FZoneShapeSnapshot> SnapshotCopy;
	if (bPreferDraftSnapshots && LinkedDrawActor && LinkedDrawActor->HasPendingZoneGraphEdits())
	{
		TConstArrayView<FZoneShapeSnapshot> DraftView = LinkedDrawActor->GetActiveOrDraftSnapshots(true);
		SnapshotCopy.Append(DraftView.GetData(), DraftView.Num());
	}
	else if (TargetZoneGraphData)
	{
#if WITH_EDITOR
		if (UWorld* World = GetWorld(); World && !World->IsGameWorld())
		{
			bool bNeedsEditorBake = false;
			{
				FScopeLock Lock(&TargetZoneGraphData->GetStorageLock());
				bNeedsEditorBake = TargetZoneGraphData->GetShapeSnapshots().IsEmpty();
			}
			if (bNeedsEditorBake)
			{
				if (UZoneGraphSubsystem* ZGSub = World->GetSubsystem<UZoneGraphSubsystem>())
				{
					ZGSub->GetBuilder().BuildAll({ TargetZoneGraphData.Get() }, true);
				}
			}
		}
#endif
		// 在局部锁内深拷贝只读快照后立即释锁，严禁跨几何构建阶段持有 StorageLock
		FScopeLock Lock(&TargetZoneGraphData->GetStorageLock());
		SnapshotCopy = TargetZoneGraphData->GetShapeSnapshots();
	}
	else if (LinkedDrawActor)
	{
		TConstArrayView<FZoneShapeSnapshot> ActiveView = LinkedDrawActor->GetActiveOrDraftSnapshots(false);
		SnapshotCopy.Append(ActiveView.GetData(), ActiveView.Num());
	}

	if (SnapshotCopy.IsEmpty())
	{
		UE_LOG(LogRoadProceduralGen, Warning, TEXT("RebuildProceduralRoads: 未找到可用的 FZoneShapeSnapshot。"));
		return false;
	}

	return RebuildFromSnapshots(SnapshotCopy);
}

bool ARoadProceduralGeneratorActor::RebuildFromSnapshotArray(const TArray<FZoneShapeSnapshot>& Snapshots)
{
	return RebuildFromSnapshots(Snapshots);
}

bool ARoadProceduralGeneratorActor::RebuildFromSnapshots(TConstArrayView<FZoneShapeSnapshot> Snapshots)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_BuildBaseGeometry);

	if (CVarRoadProceduralEnable.GetValueOnGameThread() == 0)
	{
		return false;
	}

	if (!StyleDataAsset)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("RebuildFromSnapshots: StyleDataAsset 未配置，中止构建。"));
		return false;
	}

	ClearProceduralRoads();

	if (Snapshots.GetData() != CachedWorkingSnapshots.GetData())
	{
		CachedWorkingSnapshots.Reset(Snapshots.Num());
		CachedWorkingSnapshots.Append(Snapshots.GetData(), Snapshots.Num());
	}

	FRoadGraphTopologyExtractor::ExtractTopology(
		Snapshots,
		StyleDataAsset->LayoutParams,
		ExtractedSegments,
		ExtractedIntersections,
		LinkGroupRegistry,
		&ExtractedTransitions);

	// 局部渠化拆分后原 Spline 下标会被红框段保留、蓝框段追加到末尾，全量重建时必须按当前选中路口边重新解析高亮路段
	ActiveHighlightedSplineSnapIdx = INDEX_NONE;
	if (SelectedPolyZoneIndex != INDEX_NONE && SelectedEdgeIndex != INDEX_NONE)
	{
		for (const FIntersectionPolygonTopology& Poly : ExtractedIntersections)
		{
			if (Poly.ZoneIndex == SelectedPolyZoneIndex)
			{
				ActiveHighlightedSplineSnapIdx = LinkGroupRegistry.FindSplineForPolygonEdge(Poly.SnapshotIndex, SelectedEdgeIndex);
				break;
			}
		}
	}

	BuiltSegments.Reserve(ExtractedSegments.Num());

	const bool bUseHeatmap = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	for (const FRoadSegmentTopology& Segment : ExtractedSegments)
	{
		FRoadMarkingCPDValues BaseCPD;
		const FRoadSegmentSpecialMasks* Masks = SegmentSpecialMasks.Find(Segment.SnapshotIndex);
		const int32 BusBits = Masks ? Masks->BusLaneBits : 0;
		const int32 VarBits = Masks ? Masks->VariableLaneBits : 0;
		const float HighlightAlpha = ResolveSegmentHighlightMode(Segment.SnapshotIndex);
		const float SegHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(Segment.SnapshotIndex), 0.0f, 1.0f) : 0.0f;
		FRoadMarkingCPDDriver::ComputeSegmentCPD(Segment, BusBits, VarBits, HighlightAlpha, SegHeat, BaseCPD);

		const bool* TrussOverridePtr = BridgeTrussOverrideBySplineSnap.Find(Segment.SnapshotIndex);
		const bool bForceBridgeTruss = (TrussOverridePtr != nullptr) && *TrussOverridePtr;

		FRoadSegmentBuiltComponents& BuiltRec = BuiltSegments.AddDefaulted_GetRef();
		FRoadBaseMeshBuilder::BuildSegmentBase(
			this,
			ProceduralRoot,
			Segment,
			StyleDataAsset.Get(),
			BaseCPD,
			BuiltRec,
			GeneratedComponents,
			LastBaseMeshStats,
			bForceBridgeTruss);

		SplineSnapToBuiltIndex.Add(Segment.SnapshotIndex, BuiltSegments.Num() - 1);
	}

	for (const FIntersectionPolygonTopology& Intersection : ExtractedIntersections)
	{
		FRoadBaseMeshBuilder::BuildIntersectionDeck(
			this,
			ProceduralRoot,
			Intersection,
			StyleDataAsset.Get(),
			GeneratedComponents);
	}

	for (const FRoadTransitionTopology& Transition : ExtractedTransitions)
	{
		FRoadBaseMeshBuilder::BuildTransitionDeck(
			this,
			ProceduralRoot,
			Transition,
			StyleDataAsset.Get(),
			GeneratedComponents);
	}

	// L3a 路面标符 + L3b 中国国标设施装配
	FRoadSurfaceMarkingISMBuilder::EnsureComponents(this, ProceduralRoot, StyleDataAsset.Get(), MarkingISMSet, GeneratedComponents);
	FCNRoadFacilityAssembler::EnsureComponents(this, ProceduralRoot, StyleDataAsset.Get(), FacilityISMSet, GeneratedComponents);

	FRoadSurfaceMarkingISMBuilder::RebuildMarkings(
		Snapshots,
		ExtractedSegments,
		ExtractedIntersections,
		StyleDataAsset.Get(),
		SegmentSpecialMasks,
		CurrentVisualMode,
		SelectedPolyZoneIndex,
		SelectedEdgeIndex,
		LinkedDrawActor.Get(),
		TargetZoneGraphData.Get(),
		MarkingISMSet,
		LastMarkingStats);

	FCNRoadFacilityAssembler::RebuildFacilities(
		Snapshots,
		ExtractedSegments,
		ExtractedIntersections,
		StyleDataAsset.Get(),
		SegmentSpecialMasks,
		FacilityISMSet,
		LastFacilityStats,
		SignalBindings,
		&CountdownBindings,
		DistrictSeed);

	FCNRoadFacilityAssembler::UpdateDebugSignalIndicatorVisibility(FacilityISMSet, bShowDebugSignalIndicator);
	RebuildEdgeSignalHUDComponents();
	if (GetWorld() && GetWorld()->IsGameWorld())
	{
		SyncTrafficLightVisualStates();
	}

	// L4 两层确定性 Seed 沿路建筑与街景拼装
	RebuildRoadsideDistrict();

	ApplyDrawActorLineConvergence(StyleDataAsset->LayoutParams.bConvergeDrawActorLines);

	if (CVarRoadProceduralDebugAnchors.GetValueOnGameThread() != 0 && GetWorld())
	{
		for (const FIntersectionPolygonTopology& Intersection : ExtractedIntersections)
		{
			for (const FIntersectionEdgeAnchor& Edge : Intersection.Edges)
			{
				DrawDebugDirectionalArrow(
					GetWorld(),
					Edge.CenterPos + FVector(0, 0, 30.0f),
					Edge.CenterPos + Edge.IntoPolyForward * 260.0f + FVector(0, 0, 30.0f),
					45.0f,
					FColor::Cyan,
					false,
					10.0f,
					0,
					4.0f);
			}
		}
	}

	UE_LOG(LogRoadProceduralGen, Log,
		TEXT("程序化道路构建完成: %d 路段, %d 路口, 箭头=%d(警示=%d), 斑马线=%d, 护栏=%d, 门架=%d, 信号灯=%d, L4建筑=%d(路灯=%d,树=%d)。"),
		ExtractedSegments.Num(),
		ExtractedIntersections.Num(),
		LastMarkingStats.TurnArrowCount,
		LastMarkingStats.WarningTurnArrowCount,
		LastMarkingStats.CrosswalkBarCount,
		LastFacilityStats.MedianFenceCount,
		LastFacilityStats.GantryGroupCount,
		LastFacilityStats.SignalHeadCount,
		LastDistrictStats.BuildingCount,
		LastDistrictStats.StreetLampCount,
		LastDistrictStats.StreetTreeCount);

	return true;
}

void ARoadProceduralGeneratorActor::RandomizeDistrictSeed()
{
	DistrictSeed = FMath::RandRange(100000, 9999999);
	Modify();
	if (ExtractedSegments.Num() > 0)
	{
		RebuildRoadsideDistrict();
	}
	else
	{
		RebuildProceduralRoads();
	}
}

bool ARoadProceduralGeneratorActor::RebuildRoadsideDistrict()
{
	if (!bEnableRoadsideDistrict || !StyleDataAsset || ExtractedSegments.IsEmpty())
	{
		DistrictISMSet.ClearAllInstances();
		LastDistrictStats = FRoadsideDistrictStats();
		return false;
	}

	TArray<FRoadExclusionBox> ExclusionBoxes;
	TArray<FRoadSightlineKeepOutZone> SightlineZones;
	ExportSpatialExclusionZones(ExclusionBoxes, SightlineZones);

	FRoadsideDistrictBuildConfig Config;
	Config.DistrictSeed = DistrictSeed;
	Config.DistrictTheme = DistrictTheme;
	Config.MaxBuildingFloors = MaxBuildingFloors;
	Config.LotOverrides = &LotOverrides;
	Config.bEnableBuildings = true;
	Config.bEnableStreetFurniture = bEnableDistrictStreetFurniture;

	FRoadsideDistrictAssembler::RebuildDistrict(
		this,
		ProceduralRoot,
		ExtractedSegments,
		ExtractedIntersections,
		StyleDataAsset.Get(),
		SegmentSpecialMasks,
		ExclusionBoxes,
		SightlineZones,
		Config,
		DistrictISMSet,
		GeneratedComponents,
		LastDistrictStats);

	return true;
}

bool ARoadProceduralGeneratorActor::SyncMarkingsAndFacilitiesFromSnapshots(TConstArrayView<FZoneShapeSnapshot> Snapshots)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_SyncAllFromSnapshots);

	if (CVarRoadProceduralEnable.GetValueOnGameThread() == 0 || !StyleDataAsset)
	{
		return false;
	}

	if (ExtractedSegments.Num() == 0)
	{
		return RebuildFromSnapshots(Snapshots);
	}

	// 重算路段 effective lane profile 与路口边投影；若发现任意路段总宽变化 (>1cm) 或拓扑数量改变，立即回退整组 L1 路基重建
	TArray<FRoadSegmentTopology> UpdatedSegments;
	TArray<FIntersectionPolygonTopology> UpdatedIntersections;
	TArray<FRoadTransitionTopology> UpdatedTransitions;
	FRoadLinkGroupRegistry UpdatedRegistry;
	FRoadGraphTopologyExtractor::ExtractTopology(
		Snapshots,
		StyleDataAsset->LayoutParams,
		UpdatedSegments,
		UpdatedIntersections,
		UpdatedRegistry,
		&UpdatedTransitions);

	bool bRequiresFullBaseRebuild = (UpdatedSegments.Num() != ExtractedSegments.Num())
		|| (UpdatedIntersections.Num() != ExtractedIntersections.Num())
		|| (UpdatedTransitions.Num() != ExtractedTransitions.Num());
	if (!bRequiresFullBaseRebuild)
	{
		for (const FRoadSegmentTopology& NewSeg : UpdatedSegments)
		{
			const FRoadSegmentTopology* OldSeg = ExtractedSegments.FindByPredicate(
				[SnapIdx = NewSeg.SnapshotIndex](const FRoadSegmentTopology& S) { return S.SnapshotIndex == SnapIdx; });
			if (!OldSeg || !FMath::IsNearlyEqual(OldSeg->TotalWidthCm, NewSeg.TotalWidthCm, 1.0f))
			{
				bRequiresFullBaseRebuild = true;
				break;
			}
		}
	}
	if (!bRequiresFullBaseRebuild)
	{
		for (const FRoadTransitionTopology& NewTrans : UpdatedTransitions)
		{
			const FRoadTransitionTopology* OldTrans = ExtractedTransitions.FindByPredicate(
				[SnapIdx = NewTrans.SnapshotIndex](const FRoadTransitionTopology& T) { return T.SnapshotIndex == SnapIdx; });
			if (!OldTrans
				|| !FMath::IsNearlyEqual(OldTrans->TotalWidthCm, NewTrans.TotalWidthCm, 1.0f)
				|| !FMath::IsNearlyEqual(OldTrans->StartDividerVMin, NewTrans.StartDividerVMin, 0.01f)
				|| !FMath::IsNearlyEqual(OldTrans->EndDividerVMin, NewTrans.EndDividerVMin, 0.01f))
			{
				bRequiresFullBaseRebuild = true;
				break;
			}
		}
	}
	if (bRequiresFullBaseRebuild)
	{
		TArray<FZoneShapeSnapshot> SnapshotCopy(Snapshots.GetData(), Snapshots.Num());
		return RebuildFromSnapshots(SnapshotCopy);
	}

	if (Snapshots.GetData() != CachedWorkingSnapshots.GetData())
	{
		CachedWorkingSnapshots.Reset(Snapshots.Num());
		CachedWorkingSnapshots.Append(Snapshots.GetData(), Snapshots.Num());
	}

	ExtractedSegments = MoveTemp(UpdatedSegments);
	ExtractedIntersections = MoveTemp(UpdatedIntersections);
	ExtractedTransitions = MoveTemp(UpdatedTransitions);
	LinkGroupRegistry = MoveTemp(UpdatedRegistry);

	const bool bUseHeatmap = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	for (const FRoadSegmentTopology& Seg : ExtractedSegments)
	{
		const float HighlightAlpha = ResolveSegmentHighlightMode(Seg.SnapshotIndex);
		const float SegHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(Seg.SnapshotIndex), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(Seg.SnapshotIndex, HighlightAlpha, SegHeat);
	}

	FRoadSurfaceMarkingISMBuilder::EnsureComponents(this, ProceduralRoot, StyleDataAsset.Get(), MarkingISMSet, GeneratedComponents);
	FCNRoadFacilityAssembler::EnsureComponents(this, ProceduralRoot, StyleDataAsset.Get(), FacilityISMSet, GeneratedComponents);

	FRoadSurfaceMarkingISMBuilder::RebuildMarkings(
		Snapshots,
		ExtractedSegments,
		ExtractedIntersections,
		StyleDataAsset.Get(),
		SegmentSpecialMasks,
		CurrentVisualMode,
		SelectedPolyZoneIndex,
		SelectedEdgeIndex,
		LinkedDrawActor.Get(),
		TargetZoneGraphData.Get(),
		MarkingISMSet,
		LastMarkingStats);

	FCNRoadFacilityAssembler::RebuildFacilities(
		Snapshots,
		ExtractedSegments,
		ExtractedIntersections,
		StyleDataAsset.Get(),
		SegmentSpecialMasks,
		FacilityISMSet,
		LastFacilityStats,
		SignalBindings,
		&CountdownBindings,
		DistrictSeed);

	FCNRoadFacilityAssembler::UpdateDebugSignalIndicatorVisibility(FacilityISMSet, bShowDebugSignalIndicator);
	RebuildEdgeSignalHUDComponents();
	if (GetWorld() && GetWorld()->IsGameWorld())
	{
		SyncTrafficLightVisualStates();
	}

	return true;
}

void ARoadProceduralGeneratorActor::ClearProceduralRoads()
{
	MarkingISMSet.ResetPointers();
	FacilityISMSet.ResetPointers();
	DistrictISMSet.ResetPointers();

	for (UActorComponent* Comp : GeneratedComponents)
	{
		if (IsValid(Comp))
		{
			RemoveInstanceComponent(Comp);
			Comp->DestroyComponent();
		}
	}

	if (IsValid(ProceduralRoot))
	{
		TArray<USceneComponent*> ResidualChildren;
		ProceduralRoot->GetChildrenComponents(true, ResidualChildren);
		for (USceneComponent* Child : ResidualChildren)
		{
			if (IsValid(Child) && Child != ProceduralRoot)
			{
				RemoveInstanceComponent(Child);
				Child->DestroyComponent();
			}
		}
	}

	GeneratedComponents.Reset();
	BuiltSegments.Reset();
	SplineSnapToBuiltIndex.Reset();
	SignalFocusedSplineSnapIdx = INDEX_NONE;
	SignalFocusedHighlightMode = 0.0f;
	ExtractedSegments.Reset();
	ExtractedIntersections.Reset();
	ExtractedTransitions.Reset();
	LinkGroupRegistry.Reset();
	SignalBindings.Reset();
	CountdownBindings.Reset();
	EdgeSignalHUDComponents.Reset();
	CachedWorkingSnapshots.Reset();
	LastBaseMeshStats = FRoadBaseMeshStats();
	LastMarkingStats = FRoadSurfaceMarkingStats();
	LastFacilityStats = FCNRoadFacilityStats();
	LastDistrictStats = FRoadsideDistrictStats();
}

bool ARoadProceduralGeneratorActor::RefreshSegmentCPD(
	const int32 SplineSnapshotIndex,
	const float DraftHighlightAlpha,
	const float WaitHeatmapIntensity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_SyncLinkGroupDraft);

	const int32* BuiltIdxPtr = SplineSnapToBuiltIndex.Find(SplineSnapshotIndex);
	if (!BuiltIdxPtr || !BuiltSegments.IsValidIndex(*BuiltIdxPtr))
	{
		return false;
	}

	const FRoadSegmentTopology* FoundTopology = nullptr;
	for (const FRoadSegmentTopology& Seg : ExtractedSegments)
	{
		if (Seg.SnapshotIndex == SplineSnapshotIndex)
		{
			FoundTopology = &Seg;
			break;
		}
	}
	if (!FoundTopology)
	{
		return false;
	}

	const FRoadSegmentSpecialMasks* Masks = SegmentSpecialMasks.Find(SplineSnapshotIndex);
	const int32 BusBits = Masks ? Masks->BusLaneBits : 0;
	const int32 VarBits = Masks ? Masks->VariableLaneBits : 0;

	FRoadMarkingCPDValues BaseCPD;
	FRoadMarkingCPDDriver::ComputeSegmentCPD(*FoundTopology, BusBits, VarBits, DraftHighlightAlpha, WaitHeatmapIntensity, BaseCPD);

	FRoadSegmentBuiltComponents& BuiltSeg = BuiltSegments[*BuiltIdxPtr];
	for (int32 i = 0; i < BuiltSeg.AsphaltSplineMeshes.Num(); ++i)
	{
		if (USplineMeshComponent* MeshComp = BuiltSeg.AsphaltSplineMeshes[i].Get())
		{
			const float StartArc = BuiltSeg.ChunkStartArcsM.IsValidIndex(i) ? BuiltSeg.ChunkStartArcsM[i] : 0.0f;
			const float ChunkLen = BuiltSeg.ChunkLengthsM.IsValidIndex(i) ? BuiltSeg.ChunkLengthsM[i] : FoundTopology->TotalLengthM;
			FRoadMarkingCPDDriver::ApplyToSplineMeshChunk(MeshComp, BaseCPD, StartArc, ChunkLen);
		}
	}

	return true;
}

bool ARoadProceduralGeneratorActor::SetSegmentSpecialLaneMasks(
	const int32 SplineSnapshotIndex,
	const int32 BusLaneBits,
	const int32 VariableLaneBits)
{
	FRoadSegmentSpecialMasks& Masks = SegmentSpecialMasks.FindOrAdd(SplineSnapshotIndex);
	Masks.BusLaneBits = BusLaneBits;
	Masks.VariableLaneBits = VariableLaneBits;

	if (CachedWorkingSnapshots.Num() > 0)
	{
		TArray<FZoneShapeSnapshot> SnapshotCopy = CachedWorkingSnapshots;
		return SyncMarkingsAndFacilitiesFromSnapshots(SnapshotCopy);
	}
	return RefreshSegmentCPD(SplineSnapshotIndex, 0.0f, 0.0f);
}

void ARoadProceduralGeneratorActor::ApplyDrawActorLineConvergence(const bool bConverge)
{
	if (IsValid(LinkedDrawActor.Get()))
	{
		LinkedDrawActor->SetLayerEnabled(EZGVisualizeLayer::IntersectionOnly, bConverge);
	}
}

void ARoadProceduralGeneratorActor::SetVisualMode(const ERoadProceduralVisualMode NewMode)
{
	CurrentVisualMode = NewMode;
	FRoadSurfaceMarkingISMBuilder::UpdateVisualModeVisibility(MarkingISMSet, CurrentVisualMode);
	UpdateEdgeSignalHUDVisibility();
}

int32 ARoadProceduralGeneratorActor::SyncTrafficLightVisualStates()
{
	FCNRoadFacilityAssembler::UpdateDebugSignalIndicatorVisibility(FacilityISMSet, bShowDebugSignalIndicator);
	const UWorld* World = GetWorld();
	const UTrafficLightSubsystem* LightSub = World ? World->GetSubsystem<UTrafficLightSubsystem>() : nullptr;
	const int32 HeadUpdated = FCNRoadFacilityAssembler::SyncTrafficLightVisualStates(LightSub, FacilityISMSet, SignalBindings);
	SyncCountdownAndHUDStates();
	return HeadUpdated;
}

void ARoadProceduralGeneratorActor::SetDebugSignalIndicatorVisible(const bool bVisible)
{
	bShowDebugSignalIndicator = bVisible;
	FCNRoadFacilityAssembler::UpdateDebugSignalIndicatorVisibility(FacilityISMSet, bShowDebugSignalIndicator);
}

void ARoadProceduralGeneratorActor::SetScreenSignalHUDVisible(const bool bVisible)
{
	bShowScreenSignalHUD = bVisible;
	UpdateEdgeSignalHUDVisibility();
}

void ARoadProceduralGeneratorActor::HandleIntersectionSignalStateChanged(int32 /*ZoneIndex*/)
{
	SyncTrafficLightVisualStates();
}

void ARoadProceduralGeneratorActor::HandleSignalCountdownSecondChanged(int32 /*ZoneIndex*/)
{
	SyncCountdownAndHUDStates();
}

void ARoadProceduralGeneratorActor::ReleaseEdgeSignalHUDComponents()
{
	for (UWidgetComponent* Comp : EdgeSignalHUDComponents)
	{
		if (IsValid(Comp))
		{
			GeneratedComponents.Remove(Comp);
			RemoveInstanceComponent(Comp);
			Comp->DestroyComponent();
		}
	}
	EdgeSignalHUDComponents.Reset();
}

void ARoadProceduralGeneratorActor::RebuildEdgeSignalHUDComponents()
{
	ReleaseEdgeSignalHUDComponents();

	UWorld* World = GetWorld();
	UGameInstance* GameInst = World ? World->GetGameInstance() : nullptr;
	APlayerController* FirstPC = World ? World->GetFirstPlayerController() : nullptr;
	ULocalPlayer* LocalPlayer = FirstPC
		? FirstPC->GetLocalPlayer()
		: (GameInst ? GameInst->GetFirstGamePlayer() : nullptr);
	if (!World || !World->IsGameWorld() || !GameInst || !LocalPlayer || !IsValid(ProceduralRoot))
	{
		return;
	}

	EdgeSignalHUDComponents.Reserve(CountdownBindings.Num());
	for (const FProceduralSignalCountdownBinding& Bind : CountdownBindings)
	{
		UTrafficSignalEdgeHUDWidget* HUDWidget = CreateWidget<UTrafficSignalEdgeHUDWidget>(World);
		if (!HUDWidget)
		{
			continue;
		}
		HUDWidget->ConfigureAllowedTurns(Bind.CombinedAllowedTurns);

		UWidgetComponent* Comp = NewObject<UWidgetComponent>(this, NAME_None, RF_Transient);
		Comp->SetWidgetSpace(EWidgetSpace::Screen);
		Comp->SetDrawAtDesiredSize(true);
		Comp->SetPivot(FVector2D(0.5f, 1.0f));
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetCastShadow(false);
		if (LocalPlayer)
		{
			Comp->SetOwnerPlayer(LocalPlayer);
		}
		Comp->SetInitialSharedLayerName(TEXT("TrafficEdgeSignalHUD"));
		Comp->SetInitialLayerZOrder(5);
		Comp->SetupAttachment(ProceduralRoot);
		AddInstanceComponent(Comp);
		Comp->RegisterComponent();
		Comp->SetWidget(HUDWidget);
		Comp->SetWorldLocation(Bind.HUDAnchorWorldPos);

		EdgeSignalHUDComponents.Add(Comp);
		GeneratedComponents.Add(Comp);
	}

	UpdateEdgeSignalHUDVisibility();
}

void ARoadProceduralGeneratorActor::SyncCountdownAndHUDStates()
{
	const UWorld* World = GetWorld();
	const UTrafficLightSubsystem* LightSub = World ? World->GetSubsystem<UTrafficLightSubsystem>() : nullptr;
	FCNRoadFacilityAssembler::SyncTrafficLightCountdowns(LightSub, StyleDataAsset.Get(), FacilityISMSet, CountdownBindings);

	for (int32 Idx = 0; Idx < CountdownBindings.Num() && Idx < EdgeSignalHUDComponents.Num(); ++Idx)
	{
		UWidgetComponent* Comp = EdgeSignalHUDComponents[Idx].Get();
		UTrafficSignalEdgeHUDWidget* HUDWidget = Comp ? Cast<UTrafficSignalEdgeHUDWidget>(Comp->GetUserWidgetObject()) : nullptr;
		if (!HUDWidget)
		{
			continue;
		}

		const FProceduralSignalCountdownBinding& Bind = CountdownBindings[Idx];
		HUDWidget->ConfigureAllowedTurns(Bind.CombinedAllowedTurns);

		FEdgeSignalCountdownSnapshot Snapshot;
		if (LightSub)
		{
			LightSub->QueryEdgeSignalCountdownState(Bind.IntersectionZoneIndex, Bind.EntryId, Bind.CombinedAllowedTurns, Snapshot);
		}
		HUDWidget->UpdateSignalSnapshot(Snapshot);
	}

	UpdateEdgeSignalHUDVisibility();
}

bool ARoadProceduralGeneratorActor::ShouldShowEdgeSignalHUD() const
{
	const UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || !bShowScreenSignalHUD || CVarScreenSignalHUD.GetValueOnGameThread() == 0)
	{
		return false;
	}

	const UTrafficSimSubsystem* SimSub = World->GetSubsystem<UTrafficSimSubsystem>();
	if (!SimSub || !SimSub->IsManagedSimulationRunning())
	{
		return false;
	}

	if (CurrentVisualMode == ERoadProceduralVisualMode::DraftEditing)
	{
		return false;
	}

	if (const AZoneGraphDrawActor* DrawActorPtr = LinkedDrawActor.Get())
	{
		if (DrawActorPtr->IsEdgeViewActive()
			|| DrawActorPtr->IsEdgePanelVisible()
			|| DrawActorPtr->IsSignalPanelVisible()
			|| DrawActorPtr->ActiveEditMode == ERoadEditorToolMode::SignalPhase
			|| DrawActorPtr->HasPendingZoneGraphEdits())
		{
			return false;
		}
	}

	return true;
}

void ARoadProceduralGeneratorActor::UpdateEdgeSignalHUDVisibility()
{
	const bool bShouldShow = ShouldShowEdgeSignalHUD();
	for (UWidgetComponent* Comp : EdgeSignalHUDComponents)
	{
		if (IsValid(Comp))
		{
			Comp->SetVisibility(bShouldShow, false);
			Comp->SetHiddenInGame(!bShouldShow, false);
		}
	}
}

void ARoadProceduralGeneratorActor::SetGlobalWaitHeatmapEnabled(const bool bEnabled)
{
	bGlobalWaitHeatmapEnabled = bEnabled;
	const bool bActive = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	for (const FRoadSegmentTopology& Seg : ExtractedSegments)
	{
		const float HighlightAlpha = ResolveSegmentHighlightMode(Seg.SnapshotIndex);
		const float SegHeat = bActive ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(Seg.SnapshotIndex), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(Seg.SnapshotIndex, HighlightAlpha, SegHeat);
	}
}

void ARoadProceduralGeneratorActor::UpdateSegmentWaitHeatmaps(const TMap<int32, float>& WaitIntensityBySplineSnap)
{
	const bool bActive = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	for (const TPair<int32, float>& Pair : WaitIntensityBySplineSnap)
	{
		const float ClampedHeat = FMath::Clamp(Pair.Value, 0.0f, 1.0f);
		SegmentWaitHeatmapValues.Add(Pair.Key, ClampedHeat);
		if (bActive)
		{
			const float HighlightAlpha = ResolveSegmentHighlightMode(Pair.Key);
			RefreshSegmentCPD(Pair.Key, HighlightAlpha, ClampedHeat);
		}
	}
}

bool ARoadProceduralGeneratorActor::SetSegmentBridgeTrussOverride(const int32 SplineSnapshotIndex, const bool bEnableTruss)
{
	BridgeTrussOverrideBySplineSnap.Add(SplineSnapshotIndex, bEnableTruss);
	if (CachedWorkingSnapshots.Num() > 0)
	{
		TArray<FZoneShapeSnapshot> SnapshotCopy = CachedWorkingSnapshots;
		return RebuildFromSnapshots(SnapshotCopy);
	}
	return RebuildProceduralRoads();
}

void ARoadProceduralGeneratorActor::ExportSpatialExclusionZones(
	TArray<FRoadExclusionBox>& OutExclusionBoxes,
	TArray<FRoadSightlineKeepOutZone>& OutSightlineZones,
	const float ExtraSideMarginCm,
	const float SightlineKeepOutRadiusCm) const
{
	OutExclusionBoxes.Reset();
	OutSightlineZones.Reset();

	const float SidewalkAllowanceCm = StyleDataAsset
		? (StyleDataAsset->LayoutParams.CurbWidthCm + StyleDataAsset->LayoutParams.SidewalkWidthCm)
		: 220.0f;
	const float StopSetbackCm = StyleDataAsset ? StyleDataAsset->LayoutParams.StopLineSetbackCm : 350.0f;

	for (const FRoadSegmentTopology& Seg : ExtractedSegments)
	{
		if (Seg.Samples.IsEmpty())
		{
			continue;
		}
		FBox Bounds(ForceInit);
		for (const FRoadSplineSample& Sample : Seg.Samples)
		{
			Bounds += Sample.WorldPos;
		}
		const float PadXY = Seg.TotalWidthCm * 0.5f + ExtraSideMarginCm + (Seg.bIsElevated ? 60.0f : SidewalkAllowanceCm);
		Bounds = Bounds.ExpandBy(FVector(PadXY, PadXY, 0.0f));
		Bounds.Min.Z -= 100.0f;
		Bounds.Max.Z += 700.0f;

		FRoadExclusionBox& Box = OutExclusionBoxes.AddDefaulted_GetRef();
		Box.SegmentSnapshotIndex = Seg.SnapshotIndex;
		Box.WorldBounds = Bounds;
		Box.Center = Bounds.GetCenter();
		Box.Extent = Bounds.GetExtent();
		Box.bIsElevated = Seg.bIsElevated;
	}

	for (const FRoadTransitionTopology& Trans : ExtractedTransitions)
	{
		if (Trans.Samples.IsEmpty())
		{
			continue;
		}
		FBox Bounds(ForceInit);
		for (const FRoadSplineSample& Sample : Trans.Samples)
		{
			Bounds += Sample.WorldPos;
		}
		const float PadXY = Trans.TotalWidthCm * 0.5f + ExtraSideMarginCm + (Trans.bIsElevated ? 60.0f : SidewalkAllowanceCm);
		Bounds = Bounds.ExpandBy(FVector(PadXY, PadXY, 0.0f));
		Bounds.Min.Z -= 100.0f;
		Bounds.Max.Z += 700.0f;

		FRoadExclusionBox& Box = OutExclusionBoxes.AddDefaulted_GetRef();
		Box.SegmentSnapshotIndex = Trans.SnapshotIndex;
		Box.WorldBounds = Bounds;
		Box.Center = Bounds.GetCenter();
		Box.Extent = Bounds.GetExtent();
		Box.bIsElevated = Trans.bIsElevated;
	}

	for (const FIntersectionPolygonTopology& Poly : ExtractedIntersections)
	{
		FBox PolyBounds(ForceInit);
		for (const FVector& Pt : Poly.BoundaryPolygonWorld)
		{
			PolyBounds += Pt;
		}
		if (!PolyBounds.IsValid)
		{
			PolyBounds = FBox(Poly.CenterPos - FVector(300.0f), Poly.CenterPos + FVector(300.0f));
		}
		PolyBounds = PolyBounds.ExpandBy(FVector(ExtraSideMarginCm, ExtraSideMarginCm, 0.0f));
		PolyBounds.Min.Z = Poly.BaseZ - 100.0f;
		PolyBounds.Max.Z = Poly.BaseZ + 700.0f;

		FRoadExclusionBox& PolyBox = OutExclusionBoxes.AddDefaulted_GetRef();
		PolyBox.IntersectionSnapshotIndex = Poly.SnapshotIndex;
		PolyBox.WorldBounds = PolyBounds;
		PolyBox.Center = PolyBounds.GetCenter();
		PolyBox.Extent = PolyBounds.GetExtent();

		for (const FIntersectionEdgeAnchor& Edge : Poly.Edges)
		{
			const FVector StopPos = Edge.CenterPos - Edge.IntoPolyForward * StopSetbackCm;
			FRoadSightlineKeepOutZone& KeepOut = OutSightlineZones.AddDefaulted_GetRef();
			KeepOut.IntersectionZoneIndex = Poly.ZoneIndex;
			KeepOut.EntryId = Edge.EntryId;
			KeepOut.StopLineCenter = StopPos;
			KeepOut.LookForward = Edge.IntoPolyForward;
			KeepOut.KeepOutRadiusCm = SightlineKeepOutRadiusCm;
			KeepOut.KeepOutBounds = FBox(
				StopPos - FVector(SightlineKeepOutRadiusCm, SightlineKeepOutRadiusCm, 100.0f),
				StopPos + FVector(SightlineKeepOutRadiusCm, SightlineKeepOutRadiusCm, 750.0f));
		}
	}
}

bool ARoadProceduralGeneratorActor::IsWorldPointClearForBuilding(const FVector& WorldPoint, const float BuildingRadiusCm) const
{
	TArray<FRoadExclusionBox> Boxes;
	TArray<FRoadSightlineKeepOutZone> SightZones;
	ExportSpatialExclusionZones(Boxes, SightZones);

	const float ClampedRadius = FMath::Max(0.0f, BuildingRadiusCm);
	for (const FRoadExclusionBox& Box : Boxes)
	{
		const FBox ExpandedXY = Box.WorldBounds.ExpandBy(FVector(ClampedRadius, ClampedRadius, 0.0f));
		if (ExpandedXY.IsInsideXY(WorldPoint))
		{
			return false;
		}
	}

	for (const FRoadSightlineKeepOutZone& SightZone : SightZones)
	{
		if (FVector::Dist2D(WorldPoint, SightZone.StopLineCenter) < (SightZone.KeepOutRadiusCm + ClampedRadius))
		{
			return false;
		}
	}

	return true;
}

bool ARoadProceduralGeneratorActor::QueryEffectiveRoadMarkingBoundsCm(
	float& OutSolidApproachLenCm,
	float& OutStopLineSetbackCm) const
{
	if (!IsValid(StyleDataAsset))
	{
		return false;
	}

	OutSolidApproachLenCm = FMath::Max(0.0f, StyleDataAsset->LayoutParams.SolidApproachLineLengthCm);
	OutStopLineSetbackCm = FMath::Max(0.0f, StyleDataAsset->LayoutParams.StopLineSetbackCm);

	if (const UMaterialInterface* AsphaltMat = StyleDataAsset->BaseMesh.AsphaltMarkingMaterial.Get())
	{
		float MatSolidM = 0.0f;
		if (AsphaltMat->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("SolidApproachLengthM")), MatSolidM))
		{
			OutSolidApproachLenCm = FMath::Max(0.0f, MatSolidM * 100.0f);
		}
		float MatSetbackM = 0.0f;
		if (AsphaltMat->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("StopLineSetbackM")), MatSetbackM))
		{
			OutStopLineSetbackCm = FMath::Max(0.0f, MatSetbackM * 100.0f);
		}
	}
	return true;
}

bool ARoadProceduralGeneratorActor::FindEffectiveRoadMarkingBoundsInWorld(
	const UWorld* World,
	float& OutSolidApproachLenCm,
	float& OutStopLineSetbackCm)
{
	if (!World)
	{
		return false;
	}
	for (TActorIterator<ARoadProceduralGeneratorActor> It(World); It; ++It)
	{
		const ARoadProceduralGeneratorActor* Gen = *It;
		if (IsValid(Gen) && !Gen->IsActorBeingDestroyed()
			&& Gen->QueryEffectiveRoadMarkingBoundsCm(OutSolidApproachLenCm, OutStopLineSetbackCm))
		{
			return true;
		}
	}
	return false;
}

int32 ARoadProceduralGeneratorActor::GetBuiltSplineMeshCount() const
{
	int32 Count = 0;
	for (const UActorComponent* Comp : GeneratedComponents)
	{
		if (Comp && Comp->IsA<USplineMeshComponent>())
		{
			++Count;
		}
	}
	return Count;
}

int32 ARoadProceduralGeneratorActor::GetBuiltProcMeshCount() const
{
	int32 Count = 0;
	for (const UActorComponent* Comp : GeneratedComponents)
	{
		if (Comp && Comp->IsA<UProceduralMeshComponent>())
		{
			++Count;
		}
	}
	return Count;
}

void ARoadProceduralGeneratorActor::HandleDrawActorDraftChanged()
{
	if (!LinkedDrawActor || !StyleDataAsset)
	{
		return;
	}

	if (LinkedDrawActor->HasPendingZoneGraphEdits())
	{
		CurrentVisualMode = ERoadProceduralVisualMode::DraftEditing;
		TConstArrayView<FZoneShapeSnapshot> DraftSnapshots = LinkedDrawActor->GetActiveOrDraftSnapshots(true);
		if (DraftSnapshots.Num() > 0)
		{
			SyncMarkingsAndFacilitiesFromSnapshots(DraftSnapshots);
		}
	}
	else
	{
		CurrentVisualMode = ERoadProceduralVisualMode::RuntimeReadOnly;
		TConstArrayView<FZoneShapeSnapshot> ActiveSnapshots = LinkedDrawActor->GetActiveOrDraftSnapshots(false);
		if (ActiveSnapshots.Num() > 0)
		{
			SyncMarkingsAndFacilitiesFromSnapshots(ActiveSnapshots);
		}
	}
	UpdateEdgeSignalHUDVisibility();
}

void ARoadProceduralGeneratorActor::HandleDrawActorRebuildFinished(const bool bSuccess, const FString& Error)
{
	if (bSuccess)
	{
		ActiveHighlightedSplineSnapIdx = INDEX_NONE;
		SignalFocusedSplineSnapIdx = INDEX_NONE;
		SignalFocusedHighlightMode = 0.0f;
		SelectedPolyZoneIndex = INDEX_NONE;
		SelectedEdgeIndex = INDEX_NONE;
		CurrentVisualMode = ERoadProceduralVisualMode::RuntimeReadOnly;
		RebuildProceduralRoads();
	}
}

float ARoadProceduralGeneratorActor::ResolveSegmentHighlightMode(const int32 SplineSnapshotIndex) const
{
	if (SplineSnapshotIndex == INDEX_NONE)
	{
		return 0.0f;
	}
	if (SplineSnapshotIndex == SignalFocusedSplineSnapIdx && SignalFocusedHighlightMode > 1.5f)
	{
		return SignalFocusedHighlightMode;
	}
	if (SplineSnapshotIndex == ActiveHighlightedSplineSnapIdx)
	{
		return 1.0f;
	}
	return 0.0f;
}

void ARoadProceduralGeneratorActor::HandleDrawActorSelectionChanged(const int32 ZoneIndex, const int32 EdgeIndex)
{
	SelectedPolyZoneIndex = ZoneIndex;
	SelectedEdgeIndex = EdgeIndex;

	const int32 PrevHighlighted = ActiveHighlightedSplineSnapIdx;
	ActiveHighlightedSplineSnapIdx = INDEX_NONE;

	if (ZoneIndex != INDEX_NONE && EdgeIndex != INDEX_NONE)
	{
		for (const FIntersectionPolygonTopology& Poly : ExtractedIntersections)
		{
			if (Poly.ZoneIndex == ZoneIndex)
			{
				ActiveHighlightedSplineSnapIdx = LinkGroupRegistry.FindSplineForPolygonEdge(Poly.SnapshotIndex, EdgeIndex);
				break;
			}
		}
	}

	const bool bUseHeatmap = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	if (PrevHighlighted != INDEX_NONE && PrevHighlighted != ActiveHighlightedSplineSnapIdx)
	{
		const float PrevHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(PrevHighlighted), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(PrevHighlighted, ResolveSegmentHighlightMode(PrevHighlighted), PrevHeat);
	}
	if (ActiveHighlightedSplineSnapIdx != INDEX_NONE)
	{
		const float CurHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(ActiveHighlightedSplineSnapIdx), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(ActiveHighlightedSplineSnapIdx, ResolveSegmentHighlightMode(ActiveHighlightedSplineSnapIdx), CurHeat);
	}

	if (CachedWorkingSnapshots.Num() > 0 && StyleDataAsset)
	{
		FRoadSurfaceMarkingISMBuilder::RebuildMarkings(
			CachedWorkingSnapshots,
			ExtractedSegments,
			ExtractedIntersections,
			StyleDataAsset.Get(),
			SegmentSpecialMasks,
			CurrentVisualMode,
			SelectedPolyZoneIndex,
			SelectedEdgeIndex,
			LinkedDrawActor.Get(),
			TargetZoneGraphData.Get(),
			MarkingISMSet,
			LastMarkingStats);
	}
	UpdateEdgeSignalHUDVisibility();
}

void ARoadProceduralGeneratorActor::HandleDrawActorEditModeChanged(ERoadEditorToolMode /*NewMode*/)
{
	UpdateEdgeSignalHUDVisibility();
}

void ARoadProceduralGeneratorActor::HandleManagedSimulationStateChanged(const bool bIsRunning)
{
	if (bIsRunning)
	{
		SyncTrafficLightVisualStates();
	}
	else
	{
		UpdateEdgeSignalHUDVisibility();
	}
}

void ARoadProceduralGeneratorActor::HandleDrawActorSignalFocusedEdgeChanged(const int32 ZoneIndex, const int32 EdgeIndex)
{
	const int32 PrevSignalSnap = SignalFocusedSplineSnapIdx;
	SignalFocusedSplineSnapIdx = INDEX_NONE;
	SignalFocusedHighlightMode = 0.0f;

	if (ZoneIndex != INDEX_NONE && EdgeIndex != INDEX_NONE)
	{
		for (const FIntersectionPolygonTopology& Poly : ExtractedIntersections)
		{
			if (Poly.ZoneIndex == ZoneIndex)
			{
				const int32 CandidateSplineSnap = LinkGroupRegistry.FindSplineForPolygonEdge(Poly.SnapshotIndex, EdgeIndex);
				if (CandidateSplineSnap != INDEX_NONE)
				{
					for (const FRoadSegmentTopology& Seg : ExtractedSegments)
					{
						if (Seg.SnapshotIndex == CandidateSplineSnap)
						{
							if (Seg.StartPolygonSnapIdx == Poly.SnapshotIndex && Seg.StartEntryId == EdgeIndex)
							{
								SignalFocusedSplineSnapIdx = CandidateSplineSnap;
								SignalFocusedHighlightMode = 2.0f;
							}
							else if (Seg.EndPolygonSnapIdx == Poly.SnapshotIndex && Seg.EndEntryId == EdgeIndex)
							{
								SignalFocusedSplineSnapIdx = CandidateSplineSnap;
								SignalFocusedHighlightMode = 3.0f;
							}
							break;
						}
					}
				}
				break;
			}
		}
	}

	const bool bUseHeatmap = bGlobalWaitHeatmapEnabled || (CVarRoadProceduralHeatmapOverlay.GetValueOnGameThread() != 0);
	if (PrevSignalSnap != INDEX_NONE && PrevSignalSnap != SignalFocusedSplineSnapIdx)
	{
		const float PrevHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(PrevSignalSnap), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(PrevSignalSnap, ResolveSegmentHighlightMode(PrevSignalSnap), PrevHeat);
	}
	if (SignalFocusedSplineSnapIdx != INDEX_NONE)
	{
		const float CurHeat = bUseHeatmap ? FMath::Clamp(SegmentWaitHeatmapValues.FindRef(SignalFocusedSplineSnapIdx), 0.0f, 1.0f) : 0.0f;
		RefreshSegmentCPD(SignalFocusedSplineSnapIdx, ResolveSegmentHighlightMode(SignalFocusedSplineSnapIdx), CurHeat);
	}
}

void ARoadProceduralGeneratorActor::HandleRoadEditPhaseChanged(const ERoadTrafficEditPhase NewPhase, const FString& Error)
{
	switch (NewPhase)
	{
	case ERoadTrafficEditPhase::DraftEditing:
	case ERoadTrafficEditPhase::Preparing:
		SetVisualMode(ERoadProceduralVisualMode::DraftEditing);
		if (LinkedDrawActor && LinkedDrawActor->HasPendingZoneGraphEdits())
		{
			TConstArrayView<FZoneShapeSnapshot> DraftSnaps = LinkedDrawActor->GetActiveOrDraftSnapshots(true);
			if (DraftSnaps.Num() > 0)
			{
				SyncMarkingsAndFacilitiesFromSnapshots(DraftSnaps);
			}
		}
		break;

	case ERoadTrafficEditPhase::Unmanaged:
	default:
		SetVisualMode(ERoadProceduralVisualMode::RuntimeReadOnly);
		SyncTrafficLightVisualStates();
		break;
	}
}
