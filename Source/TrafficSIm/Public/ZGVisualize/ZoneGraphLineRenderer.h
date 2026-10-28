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

	/** 重画某个路口 Zone 的边界，用于选中/取消选中整个路口，也用于显示扫描结果。
	 *  bIsIntersection 决定走「入口按车道宽度展开」还是普通折线，必须与 RebuildNetwork 里的画法一致，
	 *  否则取消高亮时会画回一个形状不同的轮廓。 */
	void SetZoneBoundaryHighlighted(const FZoneGraphStorage& Storage, int32 ZoneIndex, bool bHighlighted, bool bIsIntersection,
		const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos);

private:
	void DrawZoneBoundary(const FZoneGraphStorage& Storage, int32 ZoneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	/**
	 * 路口 Zone 的边界。多边形顶点本身的位置不动，但每个入口顶点在绘制时
	 * 按该入口车道实际铺出来的宽度展开成左右两个边缘点 —— 这样路口轮廓
	 * 和相接路段的左右边缘能在入口处对齐。
	 *
	 * 宽度来自 Storage 里的 Lane.Width 与 LanePoints，天然跟随 lane profile 变化，
	 * 不需要另行读取快照。没有 lane 的顶点（死路、纯装饰点）保持原位置。
	 */
	void DrawIntersectionBoundary(const FZoneGraphStorage& Storage, int32 ZoneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);
	void DrawLanePolyline(const FZoneGraphStorage& Storage, int32 LaneIndex, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);
	void DrawEdgeLanes(const FZoneGraphStorage& Storage, const FZGVisualizeZoneEntry& Zone, const FZGVisualizeEdgeEntry& Edge, bool bHighlighted, uint32 BatchID, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos);
	void DrawEdgeAnchor(const FVector& Anchor, const FLinearColor& Color, uint32 BatchID, const FZGVisualizeSettings& Settings);
	void DrawSegment(const FVector& Start, const FVector& End, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	/** 在 Tip 处画一个指向 Direction 的箭头（两条翼线拼成的 V）。 */
	void DrawArrowHead(const FVector& Tip, const FVector& Direction, const FLinearColor& Color, float Thickness, uint32 BatchID, const FZGVisualizeSettings& Settings);

	FLinearColor ResolveColor(const FZoneGraphStorage& Storage, int32 ZoneIndex, int32 EdgeIndex, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos) const;

	void ClearIssuedBatches();

	/** 不持有。可以为 null（专用服务器），此时所有调用都是空操作。 */
	ULineBatchComponent* LineBatch = nullptr;
	TSet<uint32> IssuedBatchIDs;
};
