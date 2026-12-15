// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "ZGVisualize/ZGVisualizeTypes.h"

class ULineBatchComponent;
struct FZoneGraphStorage;
struct FZoneGraphTagInfo;

/**
 * 把 FZoneGraphStorage 的几何画成 ULineBatchComponent 里的一批线。
 *
 * 每条线都带一个来自 FZGVisualizeBatchID 的批次号，这是"按边刷新"的前提：
 * 清掉某条边的批次再重画，不会动到路网的其它部分。
 * 绝不调用 Flush()：持久线 batcher 是和世界里其它持久调试线共用的，
 * 只清理本渲染器自己发出过的批次。
 */
class TRAFFICSIM_API FZGVisualizeLineRenderer
{
public:
	void Initialize(ULineBatchComponent* InLineBatch);
	void Shutdown();

	bool IsReady() const { return LineBatch != nullptr; }

	/** 清掉本渲染器发过的所有批次，然后整张路网重画一遍。 */
	void RebuildNetwork(const FZoneGraphStorage& Storage,
		const FZGVisualizeSettings& Settings,
		TConstArrayView<FZGVisualizeZoneEntry> Zones,
		TConstArrayView<FZoneGraphTagInfo> TagInfos);

	/** 当前持有本渲染器所画线条的批次号集合。 */
	const TSet<uint32>& GetIssuedBatchIDs() const { return IssuedBatchIDs; }

	/**
	 * 重画某条边，用于选中/取消选中：先清掉这条边自己的批次，再按新颜色重画。
	 * 因为原线是被清掉的，不存在两条线重合打架的问题，也不需要额外的 Z 偏移。
	 */
	void SetEdgeHighlighted(const FZoneGraphStorage& Storage, const FZGVisualizeZoneEntry& Zone, const FZGVisualizeEdgeEntry& Edge,
		bool bHighlighted, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos);

	/** 重画某个 Zone 已生成的边界，用于选中/取消选中及显示扫描结果。 */
	void SetZoneBoundaryHighlighted(const FZoneGraphStorage& Storage, int32 ZoneIndex, bool bHighlighted, bool bIsIntersection,
		const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos);

	void DrawLanePolyline(const FZoneGraphStorage& Storage, int32 LaneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	void DrawLanePolylineWithArrows(const FZoneGraphStorage& Storage, int32 LaneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings, bool bDoubleArrows = true);

	void DrawStopBar(const FVector& Start, const FVector& End, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	void DrawConflictMarker(const FVector& WorldPos, float Radius, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

private:
	void DrawZoneBoundary(const FZoneGraphStorage& Storage, int32 ZoneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);
	void DrawEdgeLanes(const FZoneGraphStorage& Storage, const FZGVisualizeZoneEntry& Zone, const FZGVisualizeEdgeEntry& Edge, bool bHighlighted, uint32 BatchID, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos);
	void DrawEdgeAnchor(const FVector& Anchor, const FLinearColor& Color, uint32 BatchID, const FZGVisualizeSettings& Settings);
	void DrawSegment(const FVector& Start, const FVector& End, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	/** 在 Tip 处画一个指向 Direction 的箭头（两条翼线拼成的 V）。 */
	void DrawArrowHead(const FVector& Tip, const FVector& Direction, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	FLinearColor ResolveColor(const FZoneGraphStorage& Storage, int32 ZoneIndex, int32 EdgeIndex, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos) const;

	void ClearIssuedBatches();
	void RefreshBounds();

	/** 不持有。可以为 null（专用服务器），此时所有调用都是空操作。 */
	ULineBatchComponent* LineBatch = nullptr;
	TSet<uint32> IssuedBatchIDs;
};
