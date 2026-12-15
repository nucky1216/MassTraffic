// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZoneGraphLineRenderer.h"
#include "Components/LineBatchComponent.h"
#include "ZoneGraphRenderingUtilities.h"

void FZGVisualizeLineRenderer::Initialize(ULineBatchComponent* InLineBatch)
{
	ClearIssuedBatches();
	LineBatch = InLineBatch;
}

void FZGVisualizeLineRenderer::Shutdown()
{
	ClearIssuedBatches();
	LineBatch = nullptr;
}

void FZGVisualizeLineRenderer::RebuildNetwork(const FZoneGraphStorage& Storage, const FZGVisualizeSettings& Settings, TConstArrayView<FZGVisualizeZoneEntry> Zones, TConstArrayView<FZoneGraphTagInfo> TagInfos)
{
	// 清理代价是每个批次 O(线数)。整网重画是给手动触发和改设置用的，不是每帧路径：
	// 只切换单条边的显示时，只清理那一条边的批次。
	ClearIssuedBatches();

	if (LineBatch == nullptr)
	{
		return;
	}

	const bool bDrawBoundary = Settings.HasLayer(EZGVisualizeLayer::ZoneBoundary);
	const bool bDrawLanes = Settings.HasLayer(EZGVisualizeLayer::LaneCenterlines);
	const bool bDrawAnchors = Settings.HasLayer(EZGVisualizeLayer::EdgeAnchors);
	const bool bIntersectionOnly = Settings.HasLayer(EZGVisualizeLayer::IntersectionOnly);

	if (!bDrawBoundary && !bDrawLanes && !bDrawAnchors)
	{
		return;
	}

	for (const FZGVisualizeZoneEntry& ZoneEntry : Zones)
	{
		if ((bIntersectionOnly && !ZoneEntry.bIsIntersection) || !Storage.Zones.IsValidIndex(ZoneEntry.ZoneIndex))
		{
			continue;
		}

		// 路口独占一个批次块，好让选择 UI 单独刷新它。
		const uint32 ZoneBatchID = ZoneEntry.bIsIntersection ? FZGVisualizeBatchID::ForZone(ZoneEntry.ZoneIndex) : FZGVisualizeBatchID::Network;

		if (bDrawBoundary)
		{
			const FLinearColor BoundaryColor = ResolveColor(Storage, ZoneEntry.ZoneIndex, INDEX_NONE, Settings, TagInfos);

			DrawZoneBoundary(Storage, ZoneEntry.ZoneIndex, BoundaryColor, Settings.BoundaryThickness, ZoneBatchID, Settings);
		}

		if (!bDrawLanes && !bDrawAnchors)
		{
			continue;
		}

		if (ZoneEntry.bIsIntersection)
		{
			for (const FZGVisualizeEdgeEntry& Edge : ZoneEntry.Edges)
			{
				const uint32 EdgeBatchID = (Edge.EdgeIndex <= FZGVisualizeBatchID::MaxEdgeIndex)
					? FZGVisualizeBatchID::ForEdge(ZoneEntry.ZoneIndex, Edge.EdgeIndex)
					: ZoneBatchID;

				if (bDrawLanes)
				{
					DrawEdgeLanes(Storage, ZoneEntry, Edge, /*bHighlighted*/ false, EdgeBatchID, Settings, TagInfos);
				}

				if (bDrawAnchors)
				{
					DrawEdgeAnchor(Edge.Anchor, ResolveColor(Storage, ZoneEntry.ZoneIndex, Edge.EdgeIndex, Settings, TagInfos), EdgeBatchID, Settings);
				}
			}
		}
		else if (bDrawLanes)
		{
			const FZoneData& Zone = Storage.Zones[ZoneEntry.ZoneIndex];
			const FLinearColor ZoneColor = ResolveColor(Storage, ZoneEntry.ZoneIndex, INDEX_NONE, Settings, TagInfos);

			for (int32 LaneIndex = Zone.LanesBegin; LaneIndex < Zone.LanesEnd; ++LaneIndex)
			{
				DrawLanePolyline(Storage, LaneIndex, ZoneColor, Settings.LaneThickness, ZoneBatchID, Settings);
			}
		}
	}
	RefreshBounds();
}

void FZGVisualizeLineRenderer::SetEdgeHighlighted(const FZoneGraphStorage& Storage, const FZGVisualizeZoneEntry& Zone, const FZGVisualizeEdgeEntry& Edge, const bool bHighlighted, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos)
{
	if (LineBatch == nullptr || !Storage.Zones.IsValidIndex(Zone.ZoneIndex) || Zone.ZoneIndex > FZGVisualizeBatchID::MaxZoneIndex)
	{
		return;
	}

	const uint32 BatchID = (Edge.EdgeIndex <= FZGVisualizeBatchID::MaxEdgeIndex)
		? FZGVisualizeBatchID::ForEdge(Zone.ZoneIndex, Edge.EdgeIndex)
		: FZGVisualizeBatchID::ForZone(Zone.ZoneIndex);

	// 先清掉这条边原来的线；本来没画过的话这里是空操作。
	LineBatch->ClearBatch(BatchID);

	// 取消高亮时，如果"车道中心线"图层本来就没开，清掉即可，不用重画。
	if (bHighlighted || Settings.HasLayer(EZGVisualizeLayer::LaneCenterlines))
	{
		DrawEdgeLanes(Storage, Zone, Edge, bHighlighted, BatchID, Settings, TagInfos);
	}
	RefreshBounds();
}

void FZGVisualizeLineRenderer::SetZoneBoundaryHighlighted(const FZoneGraphStorage& Storage, const int32 ZoneIndex, const bool bHighlighted, const bool, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos)
{
	if (LineBatch == nullptr || !Storage.Zones.IsValidIndex(ZoneIndex) || ZoneIndex > FZGVisualizeBatchID::MaxZoneIndex)
	{
		return;
	}

	const uint32 BatchID = FZGVisualizeBatchID::ForZone(ZoneIndex);
	LineBatch->ClearBatch(BatchID);

	if (bHighlighted)
	{
		DrawZoneBoundary(Storage, ZoneIndex, Settings.HighlightColor, Settings.SelectionThickness, BatchID, Settings);
	}
	else if (Settings.HasLayer(EZGVisualizeLayer::ZoneBoundary))
	{
		DrawZoneBoundary(Storage, ZoneIndex, ResolveColor(Storage, ZoneIndex, INDEX_NONE, Settings, TagInfos), Settings.BoundaryThickness, BatchID, Settings);
	}
	RefreshBounds();
}

void FZGVisualizeLineRenderer::DrawEdgeLanes(const FZoneGraphStorage& Storage, const FZGVisualizeZoneEntry& Zone, const FZGVisualizeEdgeEntry& Edge, const bool bHighlighted, const uint32 BatchID, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos)
{
	const FLinearColor Color = bHighlighted ? Settings.HighlightColor : ResolveColor(Storage, Zone.ZoneIndex, Edge.EdgeIndex, Settings, TagInfos);
	const float Thickness = bHighlighted ? Settings.SelectionThickness : Settings.LaneThickness;

	for (const int32 LaneIndex : Edge.Lanes)
	{
		DrawLanePolyline(Storage, LaneIndex, Color, Thickness, BatchID, Settings);
	}
}

void FZGVisualizeLineRenderer::DrawZoneBoundary(const FZoneGraphStorage& Storage, const int32 ZoneIndex, const FLinearColor& Color, const float Thickness, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	if (!Storage.Zones.IsValidIndex(ZoneIndex))
	{
		return;
	}

	const FZoneData& Zone = Storage.Zones[ZoneIndex];
	const int32 Count = Zone.BoundaryPointsEnd - Zone.BoundaryPointsBegin;

	if (Count < 2 || !Storage.BoundaryPoints.IsValidIndex(Zone.BoundaryPointsEnd - 1))
	{
		return;
	}

	FVector Previous = Storage.BoundaryPoints[Zone.BoundaryPointsBegin];
	for (int32 Index = 1; Index <= Count; ++Index)
	{
		// 最后一段绕回起点：多边形 Zone 的边界是一条闭合折线。
		const FVector Current = Storage.BoundaryPoints[Zone.BoundaryPointsBegin + (Index % Count)];
		DrawSegment(Previous, Current, Color, Thickness, BatchID, Settings);
		Previous = Current;
	}
}


void FZGVisualizeLineRenderer::DrawLanePolyline(const FZoneGraphStorage& Storage, const int32 LaneIndex, const FLinearColor& Color, const float Thickness, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	if (!Storage.Lanes.IsValidIndex(LaneIndex))
	{
		return;
	}

	const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
	const int32 Count = Lane.PointsEnd - Lane.PointsBegin;

	if (Count < 2 || !Storage.LanePoints.IsValidIndex(Lane.PointsEnd - 1))
	{
		return;
	}

	FVector Previous = Storage.LanePoints[Lane.PointsBegin];
	for (int32 Index = 1; Index < Count; ++Index)
	{
		const FVector Current = Storage.LanePoints[Lane.PointsBegin + Index];
		DrawSegment(Previous, Current, Color, Thickness, BatchID, Settings);
		Previous = Current;
	}

	// 方向箭头画在中点上，朝向取那一段的切向（车道点是有序的，从起点指向终点）。
	if (Settings.bDrawLaneArrows)
	{
		const int32 MidIndex = Count / 2;
		const FVector MidStart = Storage.LanePoints[Lane.PointsBegin + MidIndex - 1];
		const FVector MidEnd = Storage.LanePoints[Lane.PointsBegin + MidIndex];

		DrawArrowHead(MidEnd, MidEnd - MidStart, Color, Thickness, BatchID, Settings);
	}
}

void FZGVisualizeLineRenderer::DrawLanePolylineWithArrows(
	const FZoneGraphStorage& Storage,
	const int32 LaneIndex,
	const FLinearColor& Color,
	const float Thickness,
	const uint32 BatchID,
	const FZGVisualizeSettings& Settings,
	const bool bDoubleArrows)
{
	if (!Storage.Lanes.IsValidIndex(LaneIndex))
	{
		return;
	}

	const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
	const int32 Count = Lane.PointsEnd - Lane.PointsBegin;
	if (Count < 2 || !Storage.LanePoints.IsValidIndex(Lane.PointsEnd - 1))
	{
		return;
	}

	FVector Previous = Storage.LanePoints[Lane.PointsBegin];
	for (int32 Index = 1; Index < Count; ++Index)
	{
		const FVector Current = Storage.LanePoints[Lane.PointsBegin + Index];
		DrawSegment(Previous, Current, Color, Thickness, BatchID, Settings);
		Previous = Current;
	}

	if (Settings.bDrawLaneArrows)
	{
		if (bDoubleArrows && Count >= 4)
		{
			const int32 Idx1 = FMath::Clamp(Count / 3, 1, Count - 1);
			const int32 Idx2 = FMath::Clamp((Count * 2) / 3, 1, Count - 1);
			DrawArrowHead(
				Storage.LanePoints[Lane.PointsBegin + Idx1],
				Storage.LanePoints[Lane.PointsBegin + Idx1] - Storage.LanePoints[Lane.PointsBegin + Idx1 - 1],
				Color, Thickness, BatchID, Settings);
			if (Idx2 != Idx1)
			{
				DrawArrowHead(
					Storage.LanePoints[Lane.PointsBegin + Idx2],
					Storage.LanePoints[Lane.PointsBegin + Idx2] - Storage.LanePoints[Lane.PointsBegin + Idx2 - 1],
					Color, Thickness, BatchID, Settings);
			}
		}
		else
		{
			const int32 MidIndex = Count / 2;
			const FVector MidStart = Storage.LanePoints[Lane.PointsBegin + MidIndex - 1];
			const FVector MidEnd = Storage.LanePoints[Lane.PointsBegin + MidIndex];
			DrawArrowHead(MidEnd, MidEnd - MidStart, Color, Thickness, BatchID, Settings);
		}
	}
}

void FZGVisualizeLineRenderer::DrawStopBar(
	const FVector& Start,
	const FVector& End,
	const FLinearColor& Color,
	const float Thickness,
	const uint32 BatchID,
	const FZGVisualizeSettings& Settings)
{
	DrawSegment(Start, End, Color, Thickness, BatchID, Settings);
}

void FZGVisualizeLineRenderer::DrawConflictMarker(
	const FVector& WorldPos,
	const float Radius,
	const FLinearColor& Color,
	const float Thickness,
	const uint32 BatchID,
	const FZGVisualizeSettings& Settings)
{
	const float SafeRadius = FMath::Max(Radius, 10.0f);
	const float CrossExtent = SafeRadius * 0.72f;
	// 居中 X 叉线
	DrawSegment(
		WorldPos + FVector(-CrossExtent, -CrossExtent, 0.0),
		WorldPos + FVector(CrossExtent, CrossExtent, 0.0),
		Color, Thickness, BatchID, Settings);
	DrawSegment(
		WorldPos + FVector(-CrossExtent, CrossExtent, 0.0),
		WorldPos + FVector(CrossExtent, -CrossExtent, 0.0),
		Color, Thickness, BatchID, Settings);

	// 外围八边形警示环
	constexpr int32 RingSides = 8;
	for (int32 i = 0; i < RingSides; ++i)
	{
		const float Angle0 = (2.0f * PI * i) / RingSides;
		const float Angle1 = (2.0f * PI * (i + 1)) / RingSides;
		const FVector P0 = WorldPos + FVector(FMath::Cos(Angle0) * SafeRadius, FMath::Sin(Angle0) * SafeRadius, 0.0);
		const FVector P1 = WorldPos + FVector(FMath::Cos(Angle1) * SafeRadius, FMath::Sin(Angle1) * SafeRadius, 0.0);
		DrawSegment(P0, P1, Color, Thickness * 0.75f, BatchID, Settings);
	}
}

void FZGVisualizeLineRenderer::DrawArrowHead(const FVector& Tip, const FVector& Direction, const FLinearColor& Color, const float Thickness, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	const FVector Dir = Direction.GetSafeNormal();
	if (Dir.IsNearlyZero())
	{
		return;
	}

	// 旋转轴取**竖直轴**，这样两条翼躺在水平面里 —— 引擎自己的
	// ULineBatchComponent::DrawDirectionalArrow 就是这么构造的（两翼的 z 分量为 0）。
	// 反过来绕水平轴（Dir 与 Up 的叉积）转的话，两翼会带上 Z 分量、落在竖直平面内，
	// 从正上方或远处俯视时投影和主干线重合，箭头看起来就"消失"了。
	//
	// 方向接近竖直的车道（掉头）绕竖直轴转会退化，改用 Forward 兜住。
	const FVector RotationAxis = FMath::Abs(Dir.Z) > 0.9 ? FVector::ForwardVector : FVector::UpVector;

	// 两条翼都是从箭尖往回、各偏 ±30 度，长度共用 LaneArrowSize。
	constexpr float WingAngleDegrees = 30.0f;
	const FVector WingA = -Dir.RotateAngleAxis(WingAngleDegrees, RotationAxis) * Settings.LaneArrowSize;
	const FVector WingB = -Dir.RotateAngleAxis(-WingAngleDegrees, RotationAxis) * Settings.LaneArrowSize;

	DrawSegment(Tip, Tip + WingA, Color, Thickness, BatchID, Settings);
	DrawSegment(Tip, Tip + WingB, Color, Thickness, BatchID, Settings);
}

void FZGVisualizeLineRenderer::DrawEdgeAnchor(const FVector& Anchor, const FLinearColor& Color, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	const float Size = Settings.EdgeAnchorSize;
	DrawSegment(Anchor - FVector(Size, 0.0f, 0.0f), Anchor + FVector(Size, 0.0f, 0.0f), Color, Settings.BoundaryThickness, BatchID, Settings);
	DrawSegment(Anchor - FVector(0.0f, Size, 0.0f), Anchor + FVector(0.0f, Size, 0.0f), Color, Settings.BoundaryThickness, BatchID, Settings);
	DrawSegment(Anchor - FVector(0.0f, 0.0f, Size), Anchor + FVector(0.0f, 0.0f, Size), Color, Settings.BoundaryThickness, BatchID, Settings);
}

void FZGVisualizeLineRenderer::DrawSegment(const FVector& Start, const FVector& End, const FLinearColor& Color, const float Thickness, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	if (LineBatch == nullptr)
	{
		return;
	}

	const FVector Offset(0.0f, 0.0f, Settings.WorldZOffset);
	const uint8 DepthPriority = Settings.bDrawThroughGeometry ? SDPG_Foreground : SDPG_World;

	// LifeTime 传 0：线会一直保留，直到它所在的批次被清理。
	LineBatch->DrawLine(Start + Offset, End + Offset, Color, DepthPriority, Thickness, 0.0f, BatchID);
	IssuedBatchIDs.Add(BatchID);
}

FLinearColor FZGVisualizeLineRenderer::ResolveColor(const FZoneGraphStorage& Storage, const int32 ZoneIndex, const int32 EdgeIndex, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos) const
{
	if (!Storage.Zones.IsValidIndex(ZoneIndex))
	{
		return Settings.UniformColor;
	}

	switch (Settings.ColorMode)
	{
	case EZGVisualizeColorMode::ByZoneTag:
		return FLinearColor(UE::ZoneGraph::RenderingUtilities::GetTagMaskColor(Storage.Zones[ZoneIndex].Tags, TagInfos));

	case EZGVisualizeColorMode::ByZoneIndex:
		return FLinearColor::MakeFromHSV8((uint8)((ZoneIndex * 37) & 0xFF), 200, 255);

	case EZGVisualizeColorMode::ByEdgeIndex:
		{
			const int32 Hash = (EdgeIndex == INDEX_NONE) ? (ZoneIndex * 37) : (ZoneIndex * 7 + EdgeIndex * 89);
			return FLinearColor::MakeFromHSV8((uint8)(Hash & 0xFF), 220, 255);
		}

	case EZGVisualizeColorMode::Uniform:
	default:
		return Settings.UniformColor;
	}
}

void FZGVisualizeLineRenderer::ClearIssuedBatches()
{
	if (LineBatch != nullptr)
	{
		for (const uint32 BatchID : IssuedBatchIDs)
		{
			LineBatch->ClearBatch(BatchID);
		}
	}

	IssuedBatchIDs.Reset();
	RefreshBounds();
}

void FZGVisualizeLineRenderer::RefreshBounds()
{
	if (LineBatch != nullptr)
	{
		LineBatch->UpdateBounds();
		LineBatch->MarkRenderTransformDirty();
	}
}
