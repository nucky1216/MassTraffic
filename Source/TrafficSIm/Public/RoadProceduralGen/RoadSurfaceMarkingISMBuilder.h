#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"

class AActor;
class AZoneGraphData;
class AZoneGraphDrawActor;
class UActorComponent;
class UInstancedStaticMeshComponent;
class USceneComponent;

struct TRAFFICSIM_API FRoadSurfaceMarkingISMSet
{
	TObjectPtr<UInstancedStaticMeshComponent> TurnArrowISM;
	TObjectPtr<UInstancedStaticMeshComponent> LaneNumberISM;
	TObjectPtr<UInstancedStaticMeshComponent> CrosswalkISM;
	TObjectPtr<UInstancedStaticMeshComponent> BusLaneMarkISM;
	TObjectPtr<UInstancedStaticMeshComponent> VariableSawtoothISM;
	TObjectPtr<UInstancedStaticMeshComponent> WaitBoxDashISM;
	TObjectPtr<UInstancedStaticMeshComponent> WaitBoxStopLineISM;

	void ClearAllInstances();
	void ResetPointers();
};

/**
 * L3a 路面离散标符 ISM 装配器：
 * 负责组合转向箭头、1-based 进口道编号、斑马线、公交专用道标符、可变导向 45 度锯齿标线、左转待行区虚线与停止线。
 * 所有标符强制 +0.8cm 抬高、NoCollision、bCastShadow = false，并与草稿态 0ms 同步。
 */
class TRAFFICSIM_API FRoadSurfaceMarkingISMBuilder
{
public:
	static void EnsureComponents(
		AActor* Owner,
		USceneComponent* RootComp,
		const URoadProceduralStyleDataAsset* Style,
		FRoadSurfaceMarkingISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents);

	static void RebuildMarkings(
		TConstArrayView<FZoneShapeSnapshot> Snapshots,
		TConstArrayView<FRoadSegmentTopology> Segments,
		TConstArrayView<FIntersectionPolygonTopology> Intersections,
		const URoadProceduralStyleDataAsset* Style,
		const TMap<int32, FRoadSegmentSpecialMasks>& SpecialMasksBySplineSnap,
		ERoadProceduralVisualMode VisualMode,
		int32 SelectedPolyZoneIndex,
		int32 SelectedEdgeIndex,
		const AZoneGraphDrawActor* LinkedDrawActor,
		const AZoneGraphData* TargetZoneGraphData,
		FRoadSurfaceMarkingISMSet& InOutSet,
		FRoadSurfaceMarkingStats& OutStats);

	static void UpdateVisualModeVisibility(
		FRoadSurfaceMarkingISMSet& InOutSet,
		ERoadProceduralVisualMode VisualMode);
};
