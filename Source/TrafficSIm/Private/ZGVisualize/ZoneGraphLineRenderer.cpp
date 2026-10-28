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

			// 路口用「入口按车道宽度展开」的画法：多边形顶点不动，但每个入口处
			// 按该入口车道实际铺出来的宽度展开成左右两个边缘点，和相接路段的左右边缘对齐。
			// 路段仍用普通折线（它的轮廓本来就是按 profile 宽度挤出的）。
			if (ZoneEntry.bIsIntersection)
			{
				DrawIntersectionBoundary(Storage, ZoneEntry.ZoneIndex, BoundaryColor, Settings.BoundaryThickness, ZoneBatchID, Settings);
			}
			else
			{
				DrawZoneBoundary(Storage, ZoneEntry.ZoneIndex, BoundaryColor, Settings.BoundaryThickness, ZoneBatchID, Settings);
			}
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
}

void FZGVisualizeLineRenderer::SetZoneBoundaryHighlighted(const FZoneGraphStorage& Storage, const int32 ZoneIndex, const bool bHighlighted, const bool bIsIntersection, const FZGVisualizeSettings& Settings, TConstArrayView<FZoneGraphTagInfo> TagInfos)
{
	if (LineBatch == nullptr || !Storage.Zones.IsValidIndex(ZoneIndex) || ZoneIndex > FZGVisualizeBatchID::MaxZoneIndex)
	{
		return;
	}

	const uint32 BatchID = FZGVisualizeBatchID::ForZone(ZoneIndex);
	LineBatch->ClearBatch(BatchID);

	// 画法必须和 RebuildNetwork 里保持一致，否则取消高亮时轮廓会换个形状。
	const auto DrawBoundary = [&](const FLinearColor& Color, const float Thickness)
	{
		if (bIsIntersection)
		{
			DrawIntersectionBoundary(Storage, ZoneIndex, Color, Thickness, BatchID, Settings);
		}
		else
		{
			DrawZoneBoundary(Storage, ZoneIndex, Color, Thickness, BatchID, Settings);
		}
	};

	if (bHighlighted)
	{
		DrawBoundary(Settings.HighlightColor, Settings.SelectionThickness);
	}
	else if (Settings.HasLayer(EZGVisualizeLayer::ZoneBoundary))
	{
		DrawBoundary(ResolveColor(Storage, ZoneIndex, INDEX_NONE, Settings, TagInfos), Settings.BoundaryThickness);
	}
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

void FZGVisualizeLineRenderer::DrawIntersectionBoundary(const FZoneGraphStorage& Storage, const int32 ZoneIndex, const FLinearColor& Color, const float Thickness, const uint32 BatchID, const FZGVisualizeSettings& Settings)
{
	if (!Storage.Zones.IsValidIndex(ZoneIndex))
	{
		return;
	}

	const FZoneData& Zone = Storage.Zones[ZoneIndex];
	const int32 PointCount = Zone.BoundaryPointsEnd - Zone.BoundaryPointsBegin;

	if (PointCount < 3 || !Storage.BoundaryPoints.IsValidIndex(Zone.BoundaryPointsEnd - 1))
	{
		// 退化情况交回普通折线，别在这里重复一遍边界检查。
		DrawZoneBoundary(Storage, ZoneIndex, Color, Thickness, BatchID, Settings);
		return;
	}

	// 每个入口的展开宽度：按 FZoneLaneData::StartEntryId 把车道分到各入口，
	// 每条车道在入口处横跨 [中心 - 宽/2, 中心 + 宽/2]，同一入口取并集。
	// 宽度直接取 Storage 里的车道数据，所以重建换成新 profile 后这里自动跟上。
	struct FLaneSpan
	{
		FVector Start = FVector::ZeroVector;
		FVector Tangent = FVector::ForwardVector;
		double HalfWidth = 0.0;
	};

	TMap<int32, TArray<FLaneSpan>> LaneSpansByEntry;

	for (int32 LaneIndex = Zone.LanesBegin; LaneIndex < Zone.LanesEnd; ++LaneIndex)
	{
		if (!Storage.Lanes.IsValidIndex(LaneIndex))
		{
			break;
		}

		const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
		if (!Storage.LanePoints.IsValidIndex(Lane.PointsBegin))
		{
			continue;
		}

		FLaneSpan LaneSpan;
		LaneSpan.Start = Storage.LanePoints[Lane.PointsBegin];
		LaneSpan.HalfWidth = Lane.Width * 0.5;

		// 切线用起点与下一点求差；单点车道就保持默认前向，横向轴照样能算。
		if (Storage.LanePoints.IsValidIndex(Lane.PointsBegin + 1))
		{
			const FVector Delta = Storage.LanePoints[Lane.PointsBegin + 1] - LaneSpan.Start;
			if (!Delta.IsNearlyZero())
			{
				LaneSpan.Tangent = Delta.GetSafeNormal();
			}
		}

		LaneSpansByEntry.FindOrAdd(Lane.StartEntryId).Add(LaneSpan);
	}

	struct FEntrySpan
	{
		FVector Center = FVector::ZeroVector;   // 入口中心，用来匹配多边形顶点
		FVector EdgeA = FVector::ZeroVector;
		FVector EdgeB = FVector::ZeroVector;
	};

	TArray<FEntrySpan> Spans;
	Spans.Reserve(LaneSpansByEntry.Num());

	for (const TPair<int32, TArray<FLaneSpan>>& Pair : LaneSpansByEntry)
	{
		const TArray<FLaneSpan>& Lanes = Pair.Value;
		if (Lanes.Num() == 0)
		{
			continue;
		}

		// 横向轴取第一条车道的走向 —— 同一入口的车道朝向一致，差别只在横移。
		const FVector Right = FVector::CrossProduct(FVector::UpVector, Lanes[0].Tangent).GetSafeNormal();
		if (Right.IsNearlyZero())
		{
			continue;
		}

		const FVector Origin = Lanes[0].Start;
		double MinProj = TNumericLimits<double>::Max();
		double MaxProj = -TNumericLimits<double>::Max();

		for (const FLaneSpan& Lane : Lanes)
		{
			const double Proj = FVector::DotProduct(Lane.Start - Origin, Right);
			MinProj = FMath::Min(MinProj, Proj - Lane.HalfWidth);
			MaxProj = FMath::Max(MaxProj, Proj + Lane.HalfWidth);
		}

		if (MinProj > MaxProj)
		{
			continue;
		}

		FEntrySpan& Span = Spans.AddDefaulted_GetRef();
		Span.Center = Origin + Right * ((MinProj + MaxProj) * 0.5);
		Span.EdgeA = Origin + Right * MinProj;
		Span.EdgeB = Origin + Right * MaxProj;
	}

	// 沿多边形边界走一遍：命中某个入口的顶点换成它的两个边缘点，其余顶点原样保留。
	// 展开点的先后按「离上一个输出点更近的先」排，否则轮廓会在入口处绕出去再绕回来。
	constexpr double MatchTolerance = 50.0;   // cm，多边形顶点与车道起点之间的容差

	TArray<bool> SpanUsed;
	SpanUsed.Init(false, Spans.Num());

	TArray<FVector> Outline;
	Outline.Reserve(PointCount + Spans.Num() * 2);

	for (int32 Index = Zone.BoundaryPointsBegin; Index < Zone.BoundaryPointsEnd; ++Index)
	{
		const FVector& BoundaryPoint = Storage.BoundaryPoints[Index];

		int32 MatchedSpan = INDEX_NONE;
		double BestDistSq = FMath::Square(MatchTolerance);

		for (int32 SpanIndex = 0; SpanIndex < Spans.Num(); ++SpanIndex)
		{
			if (SpanUsed[SpanIndex])
			{
				continue;
			}

			const double DistSq = FVector::DistSquared(BoundaryPoint, Spans[SpanIndex].Center);
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				MatchedSpan = SpanIndex;
			}
		}

		if (MatchedSpan == INDEX_NONE)
		{
			Outline.Add(BoundaryPoint);
			continue;
		}

		SpanUsed[MatchedSpan] = true;

		const FEntrySpan& Span = Spans[MatchedSpan];
		// 取拷贝：下面 Add 会让数组重新分配，引用会悬空。
		const FVector Reference = Outline.Num() > 0 ? Outline.Last() : Span.Center;

		if (FVector::DistSquared(Span.EdgeA, Reference) <= FVector::DistSquared(Span.EdgeB, Reference))
		{
			Outline.Add(Span.EdgeA);
			Outline.Add(Span.EdgeB);
		}
		else
		{
			Outline.Add(Span.EdgeB);
			Outline.Add(Span.EdgeA);
		}
	}

	if (Outline.Num() < 2)
	{
		return;
	}

	for (int32 Index = 0; Index < Outline.Num(); ++Index)
	{
		DrawSegment(Outline[Index], Outline[(Index + 1) % Outline.Num()], Color, Thickness, BatchID, Settings);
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
}
