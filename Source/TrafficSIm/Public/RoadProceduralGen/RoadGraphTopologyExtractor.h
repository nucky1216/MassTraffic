#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"

/**
 * 从本地 Fork ZoneGraph 的 FZoneShapeSnapshot 提取精确路段曲线采样、路口边锚点、
 * 物理槽位归一化投影（与 ZoneShapeUtilities 100% 同向）、关联路段组索引及 2D Ear-Clipping 三角剖分。
 */
class TRAFFICSIM_API FRoadGraphTopologyExtractor
{
public:
	/** 按 ZoneShapeUtilities::BuildLanesBetweenPoints 同向口径计算每条车道在 [0,1] 的 VMin/VMax、1-based DisplayIndex 与双黄线区间。 */
	static void ComputeLaneProjections(
		const FZoneLaneProfile& EffectiveProfile,
		TArray<FRoadLaneSlotProjection>& OutProjections,
		float& OutTotalWidthCm,
		float& OutDividerVMin,
		float& OutDividerVMax);

	/** 从全部作者层快照抽取路段、路口多边形、可选过渡段及 O(1) 关联路段组索引。 */
	static void ExtractTopology(
		TConstArrayView<FZoneShapeSnapshot> Snapshots,
		const FRoadProceduralLayoutParams& LayoutParams,
		TArray<FRoadSegmentTopology>& OutSegments,
		TArray<FIntersectionPolygonTopology>& OutIntersections,
		FRoadLinkGroupRegistry& OutLinkRegistry,
		TArray<FRoadTransitionTopology>* OutTransitions = nullptr);

	/**
	 * 2D 简单多边形 Ear-Clipping 三角剖分。
	 * 输出三角形绕序严格保证在 UE 左手系中正面法向朝向 +Z（与 CreateGridMeshTriangles 一致）。
	 */
	static bool TriangulatePolygon2D_EarClipping(
		TConstArrayView<FVector2D> PolygonXY,
		TArray<int32>& OutTriangles);

	/** 按物理弧长（米）在路段采样列上线性插值世界坐标并正交化坐标轴。 */
	static bool SampleSplineAtArcLengthM(
		TConstArrayView<FRoadSplineSample> Samples,
		float TargetArcM,
		FVector& OutWorldPos,
		FVector& OutForward,
		FVector& OutRight,
		FVector& OutUp);
};
