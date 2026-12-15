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
	TObjectPtr<UInstancedStaticMeshComponent> SignalVehHeadVertISM;
	TObjectPtr<UInstancedStaticMeshComponent> SignalCountdownISM;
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
		TArray<FProceduralSignalHeadBinding>& OutSignalBindings,
		TArray<FProceduralSignalCountdownBinding>* OutCountdownBindings = nullptr,
		int32 LayoutSeed = 202601);

	/** 根据样式策略与路口唯一哈希决定该路口统一使用竖排（true）或横排（false）三联信号灯。 */
	static bool ResolveIntersectionUsesVerticalHeads(
		const URoadProceduralStyleDataAsset* Style,
		int32 LayoutSeed,
		int32 ZoneIndex);

	/** 根据入口边合并后的允许转向掩码生成 GB 14886-2016 信号灯组序列（司机视角由左至右）。 */
	static void BuildSignalHeadSpecsForAllowedTurns(
		int32 CombinedAllowedTurns,
		TArray<TPair<ETurnType, EProceduralSignalHeadSymbol>>& OutSpecs);

	/** 将信号灯语义状态编码为 3D 灯盘三通道点亮掩码（Channel0=红, Channel1=黄, Channel2=绿）。 */
	static void EncodeSignalHeadLensMask(
		EProceduralSignalVisualState State,
		float& OutRed,
		float& OutYellow,
		float& OutGreen);

	/** 控制下方调试箭头指示牌（SignalLensIndicatorISM）可见性。 */
	static void UpdateDebugSignalIndicatorVisibility(
		FCNRoadFacilityISMSet& InOutSet,
		bool bForceShow = false);

	/** 手动更新单个程序化信号灯的灯盘自发光状态（主驱上方 3D 信号灯组，同步维护下方调试牌）。 */
	static void ApplySignalHeadVisualState(
		FCNRoadFacilityISMSet& InOutSet,
		FProceduralSignalHeadBinding& InOutBinding,
		EProceduralSignalVisualState NewState,
		bool bMarkRenderStateDirty = true);

	/** 从 UTrafficLightSubsystem 读取各路口 OpenLanes 并批量刷新上方 3D 信号灯组与可选调试牌。 */
	static int32 SyncTrafficLightVisualStates(
		const UTrafficLightSubsystem* LightSubsystem,
		FCNRoadFacilityISMSet& InOutSet,
		TArray<FProceduralSignalHeadBinding>& InOutBindings);

	/** 从 UTrafficLightSubsystem 查询各进口边剩余倒计时秒数并批量更新 3D 倒计时屏 ISM。 */
	static int32 SyncTrafficLightCountdowns(
		const UTrafficLightSubsystem* LightSubsystem,
		const URoadProceduralStyleDataAsset* Style,
		FCNRoadFacilityISMSet& InOutSet,
		TArray<FProceduralSignalCountdownBinding>& InOutCountdowns);
};
