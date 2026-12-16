#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"

#include "BezierUtilities.h"
#include "ZoneGraphSettings.h"
#include "ZoneShapeUtilities.h"

DEFINE_LOG_CATEGORY(LogRoadProceduralGen);

namespace
{
	const TConstArrayView<FZoneShapePoint> ResolveShapePoints(const FZoneShapeSnapshot& Snapshot)
	{
		if (Snapshot.Points.Num() > 0 && Snapshot.AdjustedPoints.Num() == Snapshot.Points.Num())
		{
			return TConstArrayView<FZoneShapePoint>(Snapshot.AdjustedPoints);
		}
		return TConstArrayView<FZoneShapePoint>(Snapshot.Points);
	}

	FZoneLaneProfile ResolveSplineEffectiveProfile(const FZoneShapeSnapshot& Snapshot)
	{
		if (Snapshot.LaneProfiles.Num() == 0)
		{
			return FZoneLaneProfile();
		}

		FZoneLaneProfile Profile = Snapshot.LaneProfiles[0];
		if (Snapshot.bReverseLaneProfile)
		{
			Profile.ReverseLanes();
		}
		return Profile;
	}

	bool HasZoneTagByName(const FZoneGraphTagMask Mask, const FName TagName)
	{
		if (const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>())
		{
			for (const FZoneGraphTagInfo& Info : Settings->GetTagInfos())
			{
				if (Info.IsValid() && Info.Name == TagName && Mask.Contains(Info.Tag))
				{
					return true;
				}
			}
		}
		return false;
	}

	FVector SafeNormal3D(const FVector& Vec, const FVector& Fallback)
	{
		const FVector Norm = Vec.GetSafeNormal();
		return Norm.IsNearlyZero() ? Fallback : Norm;
	}

	void SampleCubicBezierSegment(
		const FVector& P0,
		const FVector& P1,
		const FVector& P2,
		const FVector& P3,
		const FVector& StartUp,
		const FVector& EndUp,
		const float StepCm,
		const float StartAccumDistCm,
		const int32 SpanIndex,
		const int32 TotalSpans,
		TArray<FRoadSplineSample>& OutSamples,
		float& OutNewAccumDistCm)
	{
		const float ApproxArcCm =
			FVector::Dist(P0, P1) + FVector::Dist(P1, P2) + FVector::Dist(P2, P3);
		const float ChordCm = FVector::Dist(P0, P3);
		const float EffectiveLenCm = 0.5f * (ApproxArcCm + ChordCm);
		const int32 SubDivs = FMath::Clamp(FMath::CeilToInt(EffectiveLenCm / FMath::Max(50.0f, StepCm)), 2, 128);

		float AccumCm = StartAccumDistCm;
		FVector PrevPos = P0;

		const int32 StartStep = (SpanIndex == 0) ? 0 : 1;
		for (int32 Step = StartStep; Step <= SubDivs; ++Step)
		{
			const float T = static_cast<float>(Step) / static_cast<float>(SubDivs);
			const float OneMinusT = 1.0f - T;

			const FVector Pos =
				(OneMinusT * OneMinusT * OneMinusT) * P0
				+ (3.0f * OneMinusT * OneMinusT * T) * P1
				+ (3.0f * OneMinusT * T * T) * P2
				+ (T * T * T) * P3;

			// 三次 Bezier 一阶导数 B'(t)
			FVector Deriv =
				3.0f * (OneMinusT * OneMinusT) * (P1 - P0)
				+ 6.0f * OneMinusT * T * (P2 - P1)
				+ 3.0f * (T * T) * (P3 - P2);

			if (Deriv.IsNearlyZero())
			{
				Deriv = P3 - P0;
			}
			if (Deriv.IsNearlyZero())
			{
				Deriv = FVector::ForwardVector;
			}

			if (Step > 0)
			{
				AccumCm += FVector::Dist(PrevPos, Pos);
			}
			PrevPos = Pos;

			const FVector Forward = Deriv.GetSafeNormal();
			const FVector Up = FMath::Lerp(StartUp, EndUp, T).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
			// 与 ZoneShapeUtilities::CalculateEdgeNormals 一致：Up x Forward = +Right
			const FVector Right = FVector::CrossProduct(Up, Forward).GetSafeNormal(UE_SMALL_NUMBER, FVector::RightVector);

			FRoadSplineSample& Sample = OutSamples.AddDefaulted_GetRef();
			Sample.WorldPos = Pos;
			Sample.Forward = Forward;
			Sample.Up = Up;
			Sample.Right = Right;
			Sample.AccumDistM = AccumCm * 0.01f;
			Sample.SegmentLocalT = (static_cast<float>(SpanIndex) + T) / static_cast<float>(FMath::Max(1, TotalSpans));
		}

		OutNewAccumDistCm = AccumCm;
	}

	bool FindMatchingPolygonEdge(
		const FVector& WorldPos,
		TConstArrayView<FIntersectionPolygonTopology> Intersections,
		int32& OutPolyArrayIdx,
		int32& OutEntryArrayIdx)
	{
		constexpr float StrictTolCmSq = 2.0f * 2.0f;
		constexpr float FallbackTolCmSq = 15.0f * 15.0f;

		float BestDistSq = MAX_flt;
		int32 BestPolyIdx = INDEX_NONE;
		int32 BestEdgeIdx = INDEX_NONE;

		for (int32 PolyIdx = 0; PolyIdx < Intersections.Num(); ++PolyIdx)
		{
			const FIntersectionPolygonTopology& Poly = Intersections[PolyIdx];
			for (int32 EdgeIdx = 0; EdgeIdx < Poly.Edges.Num(); ++EdgeIdx)
			{
				const float DistSq = FVector::DistSquared(WorldPos, Poly.Edges[EdgeIdx].CenterPos);
				if (DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					BestPolyIdx = PolyIdx;
					BestEdgeIdx = EdgeIdx;
				}
			}
		}

		if (BestPolyIdx != INDEX_NONE && BestDistSq <= FallbackTolCmSq)
		{
			if (BestDistSq > StrictTolCmSq)
			{
				UE_LOG(LogRoadProceduralGen, Warning,
					TEXT("路段端点与路口边匹配距离 %.2fcm 超过 2.0cm 严格容差（已容错匹配），请检查快照 AdjustedPoints。"),
					FMath::Sqrt(BestDistSq));
			}
			OutPolyArrayIdx = BestPolyIdx;
			OutEntryArrayIdx = BestEdgeIdx;
			return true;
		}
		return false;
	}

	double Cross2D(const FVector2D& A, const FVector2D& B, const FVector2D& C)
	{
		return static_cast<double>(B.X - A.X) * static_cast<double>(C.Y - A.Y)
			- static_cast<double>(B.Y - A.Y) * static_cast<double>(C.X - A.X);
	}

	bool PointInTriangle2D_CCW(
		const FVector2D& P,
		const FVector2D& A,
		const FVector2D& B,
		const FVector2D& C)
	{
		constexpr double Eps = -1e-5;
		return Cross2D(A, B, P) >= Eps && Cross2D(B, C, P) >= Eps && Cross2D(C, A, P) >= Eps;
	}
}

void FRoadGraphTopologyExtractor::ComputeLaneProjections(
	const FZoneLaneProfile& EffectiveProfile,
	TArray<FRoadLaneSlotProjection>& OutProjections,
	float& OutTotalWidthCm,
	float& OutDividerVMin,
	float& OutDividerVMax)
{
	OutProjections.Reset();
	OutDividerVMin = -1.0f;
	OutDividerVMax = -1.0f;

	const float TotalWidth = EffectiveProfile.GetLanesTotalWidth();
	OutTotalWidthCm = TotalWidth;
	if (TotalWidth <= KINDA_SMALL_NUMBER || EffectiveProfile.Lanes.Num() == 0)
	{
		return;
	}

	int32 ForwardCount = 0;
	for (const FZoneLaneDesc& Lane : EffectiveProfile.Lanes)
	{
		if (Lane.Direction == EZoneLaneDirection::Forward)
		{
			++ForwardCount;
		}
	}

	float AccumWidth = 0.0f;
	int32 RunningForwardSlot = 0;
	for (int32 i = 0; i < EffectiveProfile.Lanes.Num(); ++i)
	{
		const FZoneLaneDesc& Lane = EffectiveProfile.Lanes[i];
		FRoadLaneSlotProjection& Proj = OutProjections.AddDefaulted_GetRef();
		Proj.ProfileLaneIndex = i;
		Proj.Direction = Lane.Direction;
		Proj.WidthCm = Lane.Width;
		Proj.VMin = AccumWidth / TotalWidth;
		Proj.VMax = (AccumWidth + Lane.Width) / TotalWidth;
		Proj.VCenter = (AccumWidth + 0.5f * Lane.Width) / TotalWidth;

		if (Lane.Direction == EZoneLaneDirection::Forward)
		{
			Proj.SlotIndex = RunningForwardSlot++;
			Proj.DisplayIndex = ForwardCount - Proj.SlotIndex;
		}

		AccumWidth += Lane.Width;
	}

	// 计算双黄线/分隔带区间：仅在同时存在正向与反向车流时显示
	bool bHasForward = false;
	bool bHasBackward = false;
	for (const FRoadLaneSlotProjection& Proj : OutProjections)
	{
		if (Proj.Direction == EZoneLaneDirection::Forward)
		{
			bHasForward = true;
		}
		else if (Proj.Direction == EZoneLaneDirection::Backward)
		{
			bHasBackward = true;
		}
	}

	if (!bHasForward || !bHasBackward)
	{
		return;
	}

	// 1) 若存在夹在正反向之间的显式 None 槽位，以其区间作为 Divider
	for (int32 i = 1; i + 1 < OutProjections.Num(); ++i)
	{
		if (OutProjections[i].Direction == EZoneLaneDirection::None)
		{
			OutDividerVMin = OutProjections[i].VMin;
			OutDividerVMax = OutProjections[i].VMax;
			return;
		}
	}

	// 2) 否则定位 Forward 与 Backward 紧邻的唯一交界 V_split
	for (int32 i = 0; i + 1 < OutProjections.Num(); ++i)
	{
		const EZoneLaneDirection CurDir = OutProjections[i].Direction;
		const EZoneLaneDirection NextDir = OutProjections[i + 1].Direction;
		if ((CurDir == EZoneLaneDirection::Forward && NextDir == EZoneLaneDirection::Backward)
			|| (CurDir == EZoneLaneDirection::Backward && NextDir == EZoneLaneDirection::Forward))
		{
			OutDividerVMin = OutProjections[i].VMax;
			OutDividerVMax = OutProjections[i].VMax;
			return;
		}
	}
}

void FRoadGraphTopologyExtractor::ExtractTopology(
	TConstArrayView<FZoneShapeSnapshot> Snapshots,
	const FRoadProceduralLayoutParams& LayoutParams,
	TArray<FRoadSegmentTopology>& OutSegments,
	TArray<FIntersectionPolygonTopology>& OutIntersections,
	FRoadLinkGroupRegistry& OutLinkRegistry,
	TArray<FRoadTransitionTopology>* OutTransitions)
{
	OutSegments.Reset();
	OutIntersections.Reset();
	OutLinkRegistry.Reset();
	if (OutTransitions != nullptr)
	{
		OutTransitions->Reset();
	}

	// 第一步：提取全部 Polygon 路口（并分流 2 点 RoadTransition 过渡段，避免被当成路口）
	for (int32 SnapIdx = 0; SnapIdx < Snapshots.Num(); ++SnapIdx)
	{
		const FZoneShapeSnapshot& Snap = Snapshots[SnapIdx];
		if (Snap.ShapeType != FZoneShapeType::Polygon)
		{
			continue;
		}

		const TConstArrayView<FZoneShapePoint> ShapePoints = ResolveShapePoints(Snap);
		if (ShapePoints.Num() < 2)
		{
			continue;
		}

		const bool bIsTransition = Snap.IsTransitionPolygon() || HasZoneTagByName(Snap.Tags, TEXT("RoadTransition"));
		if (bIsTransition)
		{
			if (OutTransitions != nullptr && ShapePoints.Num() >= 2)
			{
				FRoadTransitionTopology& Trans = OutTransitions->AddDefaulted_GetRef();
				Trans.SnapshotIndex = SnapIdx;
				Trans.ZoneIndex = Snap.ZoneIndex;

				const FMatrix LocalToWorld = Snap.Transform.ToMatrixWithScale();
				const FZoneShapePoint& Pt0 = ShapePoints[0];
				const FZoneShapePoint& Pt1 = ShapePoints[1];

				const FVector P0 = LocalToWorld.TransformPosition(Pt0.Position);
				const FVector P1 = LocalToWorld.TransformPosition(Pt1.Position);
				const FVector F0 = SafeNormal3D(LocalToWorld.TransformVector(Pt0.Rotation.RotateVector(FVector::ForwardVector)), (P1 - P0).GetSafeNormal());
				const FVector F1Into = SafeNormal3D(LocalToWorld.TransformVector(Pt1.Rotation.RotateVector(FVector::ForwardVector)), (P0 - P1).GetSafeNormal());
				const FVector F1Travel = -F1Into;
				const FVector Up0 = SafeNormal3D(LocalToWorld.TransformVector(Pt0.Rotation.RotateVector(FVector::UpVector)), FVector::UpVector);
				const FVector Up1 = SafeNormal3D(LocalToWorld.TransformVector(Pt1.Rotation.RotateVector(FVector::UpVector)), FVector::UpVector);

				const float HandleLen = FVector::Dist(P0, P1) / 3.0f;
				float AccumCm = 0.0f;
				SampleCubicBezierSegment(
					P0,
					P0 + F0 * HandleLen,
					P1 - F1Travel * HandleLen,
					P1,
					Up0,
					Up1,
					LayoutParams.SplineSampleStepCm,
					0.0f,
					0,
					1,
					Trans.Samples,
					AccumCm);
				Trans.TotalLengthM = AccumCm * 0.01f;

				Trans.StartProfile = Snap.GetEffectiveLaneProfile(0);
				Trans.EndProfile = Snap.GetEffectiveLaneProfile(1);
				Trans.EndProfile.ReverseLanes();

				TArray<FRoadLaneSlotProjection> DummyProjs;
				float StartWidthCm = 0.0f;
				float EndWidthCm = 0.0f;
				ComputeLaneProjections(Trans.StartProfile, DummyProjs, StartWidthCm, Trans.StartDividerVMin, Trans.StartDividerVMax);
				ComputeLaneProjections(Trans.EndProfile, DummyProjs, EndWidthCm, Trans.EndDividerVMin, Trans.EndDividerVMax);
				Trans.TotalWidthCm = (StartWidthCm > KINDA_SMALL_NUMBER) ? StartWidthCm : EndWidthCm;

				float MaxZ = -MAX_flt;
				for (const FRoadSplineSample& Sample : Trans.Samples)
				{
					MaxZ = FMath::Max(MaxZ, Sample.WorldPos.Z);
				}
				Trans.bIsElevated = HasZoneTagByName(Snap.Tags, TEXT("Elevated"))
					|| (MaxZ >= LayoutParams.ElevatedHeightThresholdCm);
			}
			continue;
		}

		FIntersectionPolygonTopology& Poly = OutIntersections.AddDefaulted_GetRef();
		Poly.SnapshotIndex = SnapIdx;
		Poly.ZoneIndex = Snap.ZoneIndex;

		const FMatrix LocalToWorld = Snap.Transform.ToMatrixWithScale();
		FVector CenterAccum = FVector::ZeroVector;
		for (int32 EntryId = 0; EntryId < ShapePoints.Num(); ++EntryId)
		{
			const FZoneShapePoint& Pt = ShapePoints[EntryId];
			FIntersectionEdgeAnchor& Edge = Poly.Edges.AddDefaulted_GetRef();
			Edge.EntryId = EntryId;
			Edge.CenterPos = LocalToWorld.TransformPosition(Pt.Position);
			Edge.IntoPolyForward = SafeNormal3D(LocalToWorld.TransformVector(Pt.Rotation.RotateVector(FVector::ForwardVector)), FVector::ForwardVector);
			Edge.UpDir = SafeNormal3D(LocalToWorld.TransformVector(Pt.Rotation.RotateVector(FVector::UpVector)), FVector::UpVector);
			Edge.RightDir = FVector::CrossProduct(Edge.UpDir, Edge.IntoPolyForward).GetSafeNormal(UE_SMALL_NUMBER, FVector::RightVector);
			Edge.EffectiveProfile = Snap.GetEffectiveLaneProfile(EntryId);

			float DummyDivMin = -1.0f;
			float DummyDivMax = -1.0f;
			ComputeLaneProjections(Edge.EffectiveProfile, Edge.LaneProjections, Edge.TotalWidthCm, DummyDivMin, DummyDivMax);

			const float HalfWidth = Edge.TotalWidthCm * 0.5f;
			Edge.RightCornerPos = Edge.CenterPos + Edge.RightDir * HalfWidth;
			Edge.LeftCornerPos = Edge.CenterPos - Edge.RightDir * HalfWidth;
			CenterAccum += Edge.CenterPos;
		}

		Poly.CenterPos = CenterAccum / static_cast<float>(Poly.Edges.Num());
		Poly.BaseZ = Poly.CenterPos.Z;

		// 按极角逆时针排序（从 XY 平面上方俯视）构建不自交闭环轮廓与转角圆弧
		TArray<int32> SortedEdgeOrder;
		SortedEdgeOrder.Reserve(Poly.Edges.Num());
		for (int32 Idx = 0; Idx < Poly.Edges.Num(); ++Idx)
		{
			SortedEdgeOrder.Add(Idx);
		}
		SortedEdgeOrder.Sort([&Poly](const int32 A, const int32 B)
		{
			const FVector DeltaA = Poly.Edges[A].CenterPos - Poly.CenterPos;
			const FVector DeltaB = Poly.Edges[B].CenterPos - Poly.CenterPos;
			return FMath::Atan2(DeltaA.Y, DeltaA.X) < FMath::Atan2(DeltaB.Y, DeltaB.X);
		});

		const int32 EdgeCount = SortedEdgeOrder.Num();
		for (int32 OrderIdx = 0; OrderIdx < EdgeCount; ++OrderIdx)
		{
			const FIntersectionEdgeAnchor& CurEdge = Poly.Edges[SortedEdgeOrder[OrderIdx]];
			const FIntersectionEdgeAnchor& NextEdge = Poly.Edges[SortedEdgeOrder[(OrderIdx + 1) % EdgeCount]];

			const FVector CurRadialDir = (CurEdge.CenterPos - Poly.CenterPos).GetSafeNormal2D();
			const FVector CurSweepCCW(-CurRadialDir.Y, CurRadialDir.X, 0.0f);
			// CurEdge 沿 CCW 扫向 NextEdge 的那一侧角点
			const bool bCurUseRightCorner = FVector::DotProduct(CurEdge.RightCornerPos - CurEdge.CenterPos, CurSweepCCW) >= 0.0f;
			const FVector StartCorner = bCurUseRightCorner ? CurEdge.RightCornerPos : CurEdge.LeftCornerPos;

			const FVector NextRadialDir = (NextEdge.CenterPos - Poly.CenterPos).GetSafeNormal2D();
			const FVector NextSweepCCW(-NextRadialDir.Y, NextRadialDir.X, 0.0f);
			// NextEdge 迎着 CCW 来自 CurEdge 的那一侧角点
			const bool bNextUseRightCorner = FVector::DotProduct(NextEdge.RightCornerPos - NextEdge.CenterPos, NextSweepCCW) < 0.0f;
			const FVector EndCorner = bNextUseRightCorner ? NextEdge.RightCornerPos : NextEdge.LeftCornerPos;

			// 录入当前边内侧起点角
			const FVector CurInnerCorner = bCurUseRightCorner ? CurEdge.LeftCornerPos : CurEdge.RightCornerPos;
			Poly.BoundaryPolygonWorld.Add(CurInnerCorner);
			Poly.BoundaryPolygonWorld.Add(StartCorner);

			// 用三次 Bezier 在两条边外侧角点间生成圆角过渡（同时输出给路缘石圆角铺设）
			const float CornerDist = FVector::Dist(StartCorner, EndCorner);
			const float HandleLen = FMath::Min(LayoutParams.IntersectionCornerFilletRadiusCm * 0.55f, CornerDist * 0.45f);
			const FVector P0 = StartCorner;
			const FVector P1 = StartCorner + CurEdge.IntoPolyForward * HandleLen;
			const FVector P2 = EndCorner + NextEdge.IntoPolyForward * HandleLen;
			const FVector P3 = EndCorner;

			FIntersectionCornerArc& Arc = Poly.CornerArcs.AddDefaulted_GetRef();
			Arc.FromEntryId = CurEdge.EntryId;
			Arc.ToEntryId = NextEdge.EntryId;

			const int32 ArcSteps = FMath::Clamp(FMath::CeilToInt(CornerDist / FMath::Max(50.0f, LayoutParams.CurbSegmentStepCm)), 3, 24);
			for (int32 s = 0; s <= ArcSteps; ++s)
			{
				const float T = static_cast<float>(s) / static_cast<float>(ArcSteps);
				const float OneMinusT = 1.0f - T;
				const FVector ArcPt =
					(OneMinusT * OneMinusT * OneMinusT) * P0
					+ (3.0f * OneMinusT * OneMinusT * T) * P1
					+ (3.0f * OneMinusT * T * T) * P2
					+ (T * T * T) * P3;

				Arc.ArcPoints.Add(ArcPt);
				if (s > 0 && s < ArcSteps)
				{
					Poly.BoundaryPolygonWorld.Add(ArcPt);
				}
			}
		}
	}

	// 第二步：提取全部 Spline 路段并按 2cm 几何容差与 Polygon 路口边双向绑定
	for (int32 SnapIdx = 0; SnapIdx < Snapshots.Num(); ++SnapIdx)
	{
		const FZoneShapeSnapshot& Snap = Snapshots[SnapIdx];
		if (Snap.ShapeType != FZoneShapeType::Spline)
		{
			continue;
		}

		const TConstArrayView<FZoneShapePoint> ShapePoints = ResolveShapePoints(Snap);
		if (ShapePoints.Num() < 2)
		{
			continue;
		}

		FRoadSegmentTopology& Seg = OutSegments.AddDefaulted_GetRef();
		Seg.SnapshotIndex = SnapIdx;
		Seg.ZoneIndex = Snap.ZoneIndex;
		Seg.EffectiveProfile = ResolveSplineEffectiveProfile(Snap);
		ComputeLaneProjections(Seg.EffectiveProfile, Seg.LaneProjections, Seg.TotalWidthCm, Seg.DividerVMin, Seg.DividerVMax);

		Seg.bHasBridgeTruss = HasZoneTagByName(Snap.Tags, TEXT("BridgeTruss"));
		Seg.bHasMedianFence = HasZoneTagByName(Snap.Tags, TEXT("MedianFence"));
		Seg.bHasCNGantry = HasZoneTagByName(Snap.Tags, TEXT("CNGantry"));

		const FMatrix LocalToWorld = Snap.Transform.ToMatrixWithScale();
		const int32 TotalSpans = ShapePoints.Num() - 1;
		float AccumDistCm = 0.0f;

		for (int32 SpanIdx = 0; SpanIdx < TotalSpans; ++SpanIdx)
		{
			const FZoneShapePoint& PtA = ShapePoints[SpanIdx];
			const FZoneShapePoint& PtB = ShapePoints[SpanIdx + 1];

			FVector P0, P1, P2, P3;
			UE::ZoneShape::Utilities::GetCubicBezierPointsFromShapeSegment(PtA, PtB, LocalToWorld, P0, P1, P2, P3);

			const FVector StartUp = SafeNormal3D(LocalToWorld.TransformVector(PtA.Rotation.RotateVector(FVector::UpVector)), FVector::UpVector);
			const FVector EndUp = SafeNormal3D(LocalToWorld.TransformVector(PtB.Rotation.RotateVector(FVector::UpVector)), FVector::UpVector);

			SampleCubicBezierSegment(
				P0, P1, P2, P3,
				StartUp, EndUp,
				LayoutParams.SplineSampleStepCm,
				AccumDistCm,
				SpanIdx, TotalSpans,
				Seg.Samples,
				AccumDistCm);
		}

		Seg.TotalLengthM = AccumDistCm * 0.01f;

		float MaxZ = -MAX_flt;
		for (const FRoadSplineSample& Sample : Seg.Samples)
		{
			MaxZ = FMath::Max(MaxZ, Sample.WorldPos.Z);
		}
		Seg.bIsElevated = HasZoneTagByName(Snap.Tags, TEXT("Elevated"))
			|| (MaxZ >= LayoutParams.ElevatedHeightThresholdCm);

		// 匹配起终点至路口 Polygon 边
		FRoadLinkGroupRecord LinkRec;
		LinkRec.SplineSnapshotIndex = Seg.SnapshotIndex;
		LinkRec.SplineZoneIndex = Seg.ZoneIndex;

		if (Seg.Samples.Num() >= 2)
		{
			int32 MatchedPolyArrayIdx = INDEX_NONE;
			int32 MatchedEdgeArrayIdx = INDEX_NONE;

			if (FindMatchingPolygonEdge(Seg.Samples[0].WorldPos, OutIntersections, MatchedPolyArrayIdx, MatchedEdgeArrayIdx))
			{
				FIntersectionPolygonTopology& Poly = OutIntersections[MatchedPolyArrayIdx];
				FIntersectionEdgeAnchor& Edge = Poly.Edges[MatchedEdgeArrayIdx];
				Seg.StartPolygonSnapIdx = Poly.SnapshotIndex;
				Seg.StartEntryId = Edge.EntryId;
				Edge.ConnectedSplineSnapIdx = Seg.SnapshotIndex;
				Edge.bConnectedAtSplineEnd = false;
				LinkRec.StartPolygonSnapIdx = Poly.SnapshotIndex;
				LinkRec.StartEntryId = Edge.EntryId;
			}

			if (FindMatchingPolygonEdge(Seg.Samples.Last().WorldPos, OutIntersections, MatchedPolyArrayIdx, MatchedEdgeArrayIdx))
			{
				FIntersectionPolygonTopology& Poly = OutIntersections[MatchedPolyArrayIdx];
				FIntersectionEdgeAnchor& Edge = Poly.Edges[MatchedEdgeArrayIdx];
				Seg.EndPolygonSnapIdx = Poly.SnapshotIndex;
				Seg.EndEntryId = Edge.EntryId;
				Edge.ConnectedSplineSnapIdx = Seg.SnapshotIndex;
				Edge.bConnectedAtSplineEnd = true;
				LinkRec.EndPolygonSnapIdx = Poly.SnapshotIndex;
				LinkRec.EndEntryId = Edge.EntryId;
			}
		}

		OutLinkRegistry.RegisterRecord(LinkRec);
	}
}

bool FRoadGraphTopologyExtractor::TriangulatePolygon2D_EarClipping(
	TConstArrayView<FVector2D> PolygonXY,
	TArray<int32>& OutTriangles)
{
	OutTriangles.Reset();
	if (PolygonXY.Num() < 3)
	{
		return false;
	}

	// 记录并过滤连续重合点（保留原始输入下标以便与顶点数组严格对齐）
	TArray<int32> VertexIndices;
	VertexIndices.Reserve(PolygonXY.Num());
	for (int32 i = 0; i < PolygonXY.Num(); ++i)
	{
		const FVector2D& Cur = PolygonXY[i];
		if (VertexIndices.Num() > 0 && FVector2D::DistSquared(Cur, PolygonXY[VertexIndices.Last()]) < 1e-3f)
		{
			continue;
		}
		VertexIndices.Add(i);
	}
	if (VertexIndices.Num() >= 2 && FVector2D::DistSquared(PolygonXY[VertexIndices[0]], PolygonXY[VertexIndices.Last()]) < 1e-3f)
	{
		VertexIndices.Pop();
	}

	if (VertexIndices.Num() < 3)
	{
		return false;
	}

	// 计算 2D 有向面积，确保内部耳切工作序统一为数学逆时针（Cross2D > 0）
	double SignedArea2 = 0.0;
	for (int32 i = 0; i < VertexIndices.Num(); ++i)
	{
		const FVector2D& P0 = PolygonXY[VertexIndices[i]];
		const FVector2D& P1 = PolygonXY[VertexIndices[(i + 1) % VertexIndices.Num()]];
		SignedArea2 += static_cast<double>(P0.X) * static_cast<double>(P1.Y)
			- static_cast<double>(P1.X) * static_cast<double>(P0.Y);
	}

	if (FMath::Abs(SignedArea2) < 1e-4)
	{
		return false;
	}
	if (SignedArea2 < 0.0)
	{
		Algo::Reverse(VertexIndices);
	}

	auto EmitTriangleUpZ = [&OutTriangles](const int32 IA, const int32 IB, const int32 IC)
	{
		// 在数学 CCW 下 Cross(AB, AC) > 0；UE ProceduralMesh 正面绕序为俯视顺时针（A, C, B），
		// 验证于 KismetProceduralMeshLibrary::CreateGridMeshTriangles：(0, NumX, 1) 中
		// V0=(0,0), V1=(0,1), V2=(1,0) -> (V1-V0)x(V2-V0) = (0,1,0)x(1,0,0) = (0,0,-1) 但左手系顺时针即正面朝 +Z。
		OutTriangles.Add(IA);
		OutTriangles.Add(IC);
		OutTriangles.Add(IB);
	};

	const int32 MaxGuardIterations = VertexIndices.Num() * VertexIndices.Num() + 16;
	int32 Guard = 0;
	while (VertexIndices.Num() > 3 && Guard++ < MaxGuardIterations)
	{
		bool bEarFound = false;
		const int32 N = VertexIndices.Num();

		for (int32 i = 0; i < N; ++i)
		{
			const int32 PrevIdx = VertexIndices[(i + N - 1) % N];
			const int32 CurIdx = VertexIndices[i];
			const int32 NextIdx = VertexIndices[(i + 1) % N];

			const FVector2D& A = PolygonXY[PrevIdx];
			const FVector2D& B = PolygonXY[CurIdx];
			const FVector2D& C = PolygonXY[NextIdx];

			const double CrossVal = Cross2D(A, B, C);
			if (CrossVal <= 1e-4)
			{
				continue;
			}

			bool bContainsOtherVertex = false;
			for (int32 j = 0; j < N; ++j)
			{
				const int32 TestIdx = VertexIndices[j];
				if (TestIdx == PrevIdx || TestIdx == CurIdx || TestIdx == NextIdx)
				{
					continue;
				}
				if (PointInTriangle2D_CCW(PolygonXY[TestIdx], A, B, C))
				{
					bContainsOtherVertex = true;
					break;
				}
			}

			if (!bContainsOtherVertex)
			{
				EmitTriangleUpZ(PrevIdx, CurIdx, NextIdx);
				VertexIndices.RemoveAt(i);
				bEarFound = true;
				break;
			}
		}

		if (!bEarFound)
		{
			// 共线/微自交退化兜底：切掉当前最大正叉积角避免死循环
			int32 BestI = 0;
			double BestCross = -MAX_dbl;
			for (int32 i = 0; i < N; ++i)
			{
				const int32 PrevIdx = VertexIndices[(i + N - 1) % N];
				const int32 CurIdx = VertexIndices[i];
				const int32 NextIdx = VertexIndices[(i + 1) % N];
				const double CVal = Cross2D(PolygonXY[PrevIdx], PolygonXY[CurIdx], PolygonXY[NextIdx]);
				if (CVal > BestCross)
				{
					BestCross = CVal;
					BestI = i;
				}
			}

			const int32 PrevIdx = VertexIndices[(BestI + N - 1) % N];
			const int32 CurIdx = VertexIndices[BestI];
			const int32 NextIdx = VertexIndices[(BestI + 1) % N];
			EmitTriangleUpZ(PrevIdx, CurIdx, NextIdx);
			VertexIndices.RemoveAt(BestI);
		}
	}

	if (VertexIndices.Num() == 3)
	{
		EmitTriangleUpZ(VertexIndices[0], VertexIndices[1], VertexIndices[2]);
	}

	return OutTriangles.Num() >= 3 && (OutTriangles.Num() % 3 == 0);
}

bool FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(
	TConstArrayView<FRoadSplineSample> Samples,
	const float TargetArcM,
	FVector& OutWorldPos,
	FVector& OutForward,
	FVector& OutRight,
	FVector& OutUp)
{
	if (Samples.Num() == 0)
	{
		return false;
	}
	if (Samples.Num() == 1 || TargetArcM <= Samples[0].AccumDistM)
	{
		OutWorldPos = Samples[0].WorldPos;
		OutForward = Samples[0].Forward;
		OutRight = Samples[0].Right;
		OutUp = Samples[0].Up;
		return true;
	}

	const FRoadSplineSample& LastSample = Samples.Last();
	if (TargetArcM >= LastSample.AccumDistM)
	{
		OutWorldPos = LastSample.WorldPos;
		OutForward = LastSample.Forward;
		OutRight = LastSample.Right;
		OutUp = LastSample.Up;
		return true;
	}

	for (int32 i = 0; i + 1 < Samples.Num(); ++i)
	{
		const FRoadSplineSample& A = Samples[i];
		const FRoadSplineSample& B = Samples[i + 1];
		if (TargetArcM >= A.AccumDistM && TargetArcM <= B.AccumDistM)
		{
			const float Span = B.AccumDistM - A.AccumDistM;
			const float Alpha = (Span > KINDA_SMALL_NUMBER) ? FMath::Clamp((TargetArcM - A.AccumDistM) / Span, 0.0f, 1.0f) : 0.0f;
			OutWorldPos = FMath::Lerp(A.WorldPos, B.WorldPos, Alpha);
			OutForward = SafeNormal3D(FMath::Lerp(A.Forward, B.Forward, Alpha), A.Forward);
			OutUp = SafeNormal3D(FMath::Lerp(A.Up, B.Up, Alpha), FVector::UpVector);
			OutRight = SafeNormal3D(FVector::CrossProduct(OutUp, OutForward), A.Right);
			return true;
		}
	}

	OutWorldPos = LastSample.WorldPos;
	OutForward = LastSample.Forward;
	OutRight = LastSample.Right;
	OutUp = LastSample.Up;
	return true;
}
