#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"

class AActor;
class UActorComponent;
class UInstancedStaticMeshComponent;
class USceneComponent;
class UTrafficLightSubsystem;

struct TRAFFICSIM_API FCNRoadFacilityISMSet
{
	TObjectPtr<UInstancedStaticMeshComponent> MedianFenceISM;
	TObjectPtr<UInstancedStaticMeshComponent> MedianFenceEndCapISM;
	TObjectPtr<UInstancedStaticMeshComponent> GantryPostISM;
	TObjectPtr<UInstancedStaticMeshComponent> GantryCrossbeamISM;
	TObjectPtr<UInstancedStaticMeshComponent> LaneSignStaticISM;
	TObjectPtr<UInstancedStaticMeshComponent> LaneSignVariableLEDISM;
	TObjectPtr<UInstancedStaticMeshComponent> CameraEnforcementISM;
	TObjectPtr<UInstancedStaticMeshComponent> CameraStrobeISM;
	TObjectPtr<UInstancedStaticMeshComponent> CameraDomePTZISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalCantileverPoleISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalAuxPoleISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalVehHeadISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalPedHeadISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalLensIndicatorISM;
	TObjectPtr<UInstancedStaticMeshComponent> RoadsideSignPoleISM;
	TObjectPtr<UInstancedStaticMeshComponent> RoadsideSignCircleISM;
	TObjectPtr<UInstancedStaticMeshComponent> RoadsideSignRectISM;

	void ClearAllInstances();
	void ResetPointers();
};

/**
 * L3b 中国路口模组化设施装配器：
 * 1. 中央白蓝隔离护栏（随 DividerV 平移，单行道自动撤除）；
 * 2. 3.5m 模组化门架 + 6.5m 立柱 + 静态蓝牌/可变LED屏同抱箍 Pivot(0,0,0) 原位互换 + 电警三件套（NoCollision/无阴影）；
 * 3. 中国国标信号灯（安全枚举转换，零整数强转）、灯盘自发光状态同期与单行/禁转路侧牌联动。
 */
class TRAFFICSIM_API FCNRoadFacilityAssembler
{
public:
	static void EnsureComponents(
		AActor* Owner,
		USceneComponent* RootComp,
		const URoadProceduralStyleDataAsset* Style,
		FCNRoadFacilityISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents);

	static void RebuildFacilities(
		TConstArrayView<FZoneShapeSnapshot> Snapshots,
		TConstArrayView<FRoadSegmentTopology> Segments,
		TConstArrayView<FIntersectionPolygonTopology> Intersections,
		const URoadProceduralStyleDataAsset* Style,
		const TMap<int32, FRoadSegmentSpecialMasks>& SpecialMasksBySplineSnap,
		FCNRoadFacilityISMSet& InOutSet,
		FCNRoadFacilityStats& OutStats,
		TArray<FProceduralSignalHeadBinding>& OutSignalBindings);

	/** 手动更新单个程序化信号灯的灯盘自发光状态。 */
	static void ApplySignalHeadVisualState(
		FCNRoadFacilityISMSet& InOutSet,
		FProceduralSignalHeadBinding& InOutBinding,
		EProceduralSignalVisualState NewState,
		bool bMarkRenderStateDirty = true);

	/** 从 UTrafficLightSubsystem 读取各路口 OpenLanes 并批量刷新信号灯自发光面片。 */
	static int32 SyncTrafficLightVisualStates(
		const UTrafficLightSubsystem* LightSubsystem,
		FCNRoadFacilityISMSet& InOutSet,
		TArray<FProceduralSignalHeadBinding>& InOutBindings);
};
