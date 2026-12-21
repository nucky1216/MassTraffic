#include "IntersectionConflictSolver.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficTypes.h"
#include "ZoneGraphQuery.h"

namespace
{
	int32 MapTurnFlagToPriority(const int32 TurnMask)
	{
		if (TurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight))
		{
			return 3;
		}
		if (TurnMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn))
		{
			return 2;
		}
		if (TurnMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn))
		{
			return 1;
		}
		return 0;
	}

	bool ComputeLanePolylineIntersection(
		const FZoneGraphStorage& Storage,
		const int32 LaneA,
		const int32 LaneB,
		float& OutDistOnA,
		float& OutDistOnB,
		FVector& OutPoint)
	{
		const FZoneLaneData& DataA = Storage.Lanes[LaneA];
		const FZoneLaneData& DataB = Storage.Lanes[LaneB];
		const int32 CountA = DataA.PointsEnd - DataA.PointsBegin;
		const int32 CountB = DataB.PointsEnd - DataB.PointsBegin;
		if (CountA < 2 || CountB < 2
			|| !Storage.LanePoints.IsValidIndex(DataA.PointsEnd - 1)
			|| !Storage.LanePoints.IsValidIndex(DataB.PointsEnd - 1)
			|| !Storage.LanePointProgressions.IsValidIndex(DataA.PointsEnd - 1)
			|| !Storage.LanePointProgressions.IsValidIndex(DataB.PointsEnd - 1))
		{
			return false;
		}

		const FVector StartA = Storage.LanePoints[DataA.PointsBegin];
		const FVector StartB = Storage.LanePoints[DataB.PointsBegin];
		const FVector EndA = Storage.LanePoints[DataA.PointsEnd - 1];
		const FVector EndB = Storage.LanePoints[DataB.PointsEnd - 1];
		const bool bSameEndEntry = (DataA.EndEntryId == DataB.EndEntryId);

		for (int32 ia = DataA.PointsBegin; ia < DataA.PointsEnd - 1; ++ia)
		{
			const FVector P0 = Storage.LanePoints[ia];
			const FVector P1 = Storage.LanePoints[ia + 1];
			const FVector P0_2D(P0.X, P0.Y, 0.0);
			const FVector P1_2D(P1.X, P1.Y, 0.0);
			for (int32 ib = DataB.PointsBegin; ib < DataB.PointsEnd - 1; ++ib)
			{
				const FVector Q0 = Storage.LanePoints[ib];
				const FVector Q1 = Storage.LanePoints[ib + 1];
				const FVector Q0_2D(Q0.X, Q0.Y, 0.0);
				const FVector Q1_2D(Q1.X, Q1.Y, 0.0);
				FVector Hit2D = FVector::ZeroVector;
				if (!FMath::SegmentIntersection2D(P0_2D, P1_2D, Q0_2D, Q1_2D, Hit2D))
				{
					continue;
				}
				const double AvgZ = (P0.Z + P1.Z + Q0.Z + Q1.Z) * 0.25;
				const FVector Candidate(Hit2D.X, Hit2D.Y, AvgZ);
				if (FVector::DistSquared2D(Candidate, StartA) <= FMath::Square(10.0)
					|| FVector::DistSquared2D(Candidate, StartB) <= FMath::Square(10.0))
				{
					continue;
				}
				// 同出口合流端点重合交于出口终点时，让 DoLanesMergeSameExit 接管并标记 bIsMergeConflict=true
				if (bSameEndEntry
					&& FVector::DistSquared2D(Candidate, EndA) <= FMath::Square(15.0)
					&& FVector::DistSquared2D(Candidate, EndB) <= FMath::Square(15.0))
				{
					continue;
				}

				const double SegLenA = FVector::Dist2D(P0_2D, P1_2D);
				const float AlphaA = (SegLenA > 1.0)
					? static_cast<float>(FMath::Clamp(FVector::Dist2D(P0_2D, FVector(Hit2D.X, Hit2D.Y, 0.0)) / SegLenA, 0.0, 1.0))
					: 0.0f;
				const double SegLenB = FVector::Dist2D(Q0_2D, Q1_2D);
				const float AlphaB = (SegLenB > 1.0)
					? static_cast<float>(FMath::Clamp(FVector::Dist2D(Q0_2D, FVector(Hit2D.X, Hit2D.Y, 0.0)) / SegLenB, 0.0, 1.0))
					: 0.0f;

				OutDistOnA = FMath::Lerp(Storage.LanePointProgressions[ia], Storage.LanePointProgressions[ia + 1], AlphaA);
				OutDistOnB = FMath::Lerp(Storage.LanePointProgressions[ib], Storage.LanePointProgressions[ib + 1], AlphaB);
				OutPoint = Candidate;
				return true;
			}
		}
		return false;
	}

	bool DoLanesMergeSameExit(
		const FZoneGraphStorage& Storage,
		const int32 LaneA,
		const int32 LaneB,
		float& OutDistOnA,
		float& OutDistOnB,
		FVector& OutPoint)
	{
		const FZoneLaneData& DataA = Storage.Lanes[LaneA];
		const FZoneLaneData& DataB = Storage.Lanes[LaneB];
		if (DataA.EndEntryId != DataB.EndEntryId)
		{
			return false;
		}
		if (!Storage.LanePoints.IsValidIndex(DataA.PointsEnd - 1) || !Storage.LanePoints.IsValidIndex(DataB.PointsEnd - 1))
		{
			return false;
		}

		bool bSharedOutgoing = false;
		for (int32 LinkA = DataA.LinksBegin; LinkA < DataA.LinksEnd; ++LinkA)
		{
			if (!Storage.LaneLinks.IsValidIndex(LinkA) || Storage.LaneLinks[LinkA].Type != EZoneLaneLinkType::Outgoing)
			{
				continue;
			}
			const int32 DestA = Storage.LaneLinks[LinkA].DestLaneIndex;
			for (int32 LinkB = DataB.LinksBegin; LinkB < DataB.LinksEnd; ++LinkB)
			{
				if (Storage.LaneLinks.IsValidIndex(LinkB)
					&& Storage.LaneLinks[LinkB].Type == EZoneLaneLinkType::Outgoing
					&& Storage.LaneLinks[LinkB].DestLaneIndex == DestA)
				{
					bSharedOutgoing = true;
					break;
				}
			}
			if (bSharedOutgoing)
			{
				break;
			}
		}

		const FVector EndA = Storage.LanePoints[DataA.PointsEnd - 1];
		const FVector EndB = Storage.LanePoints[DataB.PointsEnd - 1];
		if (!bSharedOutgoing && FVector::DistSquared2D(EndA, EndB) >= FMath::Square(120.0))
		{
			return false;
		}

		float LenA = 0.0f;
		float LenB = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(Storage, LaneA, LenA);
		UE::ZoneGraph::Query::GetLaneLength(Storage, LaneB, LenB);
		OutDistOnA = LenA;
		OutDistOnB = LenB;
		OutPoint = (EndA + EndB) * 0.5;
		return true;
	}

	FVector2D GetLaneStartForward2D(const FZoneGraphStorage& Storage, const int32 LaneIndex)
	{
		if (!Storage.Lanes.IsValidIndex(LaneIndex))
		{
			return FVector2D::ZeroVector;
		}
		const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
		if ((Lane.PointsEnd - Lane.PointsBegin) < 2)
		{
			return FVector2D::ZeroVector;
		}
		if (Storage.LaneTangentVectors.IsValidIndex(Lane.PointsBegin))
		{
			const FVector& Tan = Storage.LaneTangentVectors[Lane.PointsBegin];
			const FVector2D Tan2D(Tan.X, Tan.Y);
			if (!Tan2D.IsNearlyZero())
			{
				return Tan2D.GetSafeNormal();
			}
		}
		if (Storage.LanePoints.IsValidIndex(Lane.PointsBegin) && Storage.LanePoints.IsValidIndex(Lane.PointsBegin + 1))
		{
			const FVector Delta = Storage.LanePoints[Lane.PointsBegin + 1] - Storage.LanePoints[Lane.PointsBegin];
			const FVector2D Delta2D(Delta.X, Delta.Y);
			if (!Delta2D.IsNearlyZero())
			{
				return Delta2D.GetSafeNormal();
			}
		}
		return FVector2D::ZeroVector;
	}

	EIntersectionConflictSeverity ClassifyConflictSeverity(
		const FZoneGraphStorage& Storage,
		const int32 LaneA,
		const int32 LaneB,
		const int32 PriorityA,
		const int32 PriorityB,
		const bool bIsMerge,
		bool& bOutOppositeEntries)
	{
		bOutOppositeEntries = false;
		const FZoneLaneData& DataA = Storage.Lanes[LaneA];
		const FZoneLaneData& DataB = Storage.Lanes[LaneB];

		if (DataA.StartEntryId != DataB.StartEntryId)
		{
			const FVector2D FwdA = GetLaneStartForward2D(Storage, LaneA);
			const FVector2D FwdB = GetLaneStartForward2D(Storage, LaneB);
			if (!FwdA.IsNearlyZero() && !FwdB.IsNearlyZero() && FVector2D::DotProduct(FwdA, FwdB) <= -0.70)
			{
				bOutOppositeEntries = true;
			}
		}

		if (bIsMerge || DataA.StartEntryId == DataB.StartEntryId || bOutOppositeEntries)
		{
			return EIntersectionConflictSeverity::PermissiveYield;
		}

		// 非对向不同进口边：右转参与的交汇按许行让行处理，其余（正交直行、跨向左转等）视为严重信号冲突
		if (PriorityA == 2 || PriorityB == 2)
		{
			return EIntersectionConflictSeverity::PermissiveYield;
		}

		return EIntersectionConflictSeverity::SevereSignalConflict;
	}
}

int32 FIntersectionConflictSolver::ResolveLaneConflictPriority(const FZoneGraphStorage& Storage, const int32 LaneIndex)
{
	if (!Storage.Lanes.IsValidIndex(LaneIndex))
	{
		return 0;
	}
	const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
	if (Lane.StartEntryId == Lane.EndEntryId)
	{
		return 0;
	}

	const int32 TurnMask = TrafficSignalUtils::SlotTypeToTurnFlags(Lane.TurnType);
	if (TurnMask != 0 && FMath::CountBits(static_cast<uint32>(TurnMask)) == 1)
	{
		return MapTurnFlagToPriority(TurnMask);
	}

	if (Lane.PointsEnd - Lane.PointsBegin >= 2
		&& Storage.LanePoints.IsValidIndex(Lane.PointsEnd - 1)
		&& Storage.LaneTangentVectors.IsValidIndex(Lane.PointsBegin))
	{
		const FVector StartPos = Storage.LanePoints[Lane.PointsBegin];
		const FVector EndPos = Storage.LanePoints[Lane.PointsEnd - 1];
		const FVector StartFwd = Storage.LaneTangentVectors[Lane.PointsBegin].GetSafeNormal();
		const FVector StartUp = Storage.LaneUpVectors.IsValidIndex(Lane.PointsBegin)
			? Storage.LaneUpVectors[Lane.PointsBegin].GetSafeNormal()
			: FVector::UpVector;
		const FVector DirToDest = (EndPos - StartPos).GetSafeNormal();
		if (!StartFwd.IsNearlyZero() && !DirToDest.IsNearlyZero())
		{
			const float StraightCos = FMath::Cos(FMath::DegreesToRadians(30.0f));
			if (FVector::DotProduct(StartFwd, DirToDest) >= StraightCos)
			{
				return 3;
			}
			const FVector LeftAxis = FVector::CrossProduct(StartFwd, StartUp);
			return (FVector::DotProduct(LeftAxis, DirToDest) > 0.0f) ? 1 : 2;
		}
	}

	return (TurnMask != 0) ? MapTurnFlagToPriority(TurnMask) : 3;
}

int32 FIntersectionConflictSolver::BuildConflictTable(
	const FZoneGraphStorage& Storage,
	TArray<FIntersectionConflictPair>& OutConflicts,
	TMap<int32, TArray<int32>>& OutLaneToConflictIndices,
	const TArray<FZoneShapeSnapshot>* OptionalSnapshots)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FIntersectionConflictSolver_BuildConflictTable);
	OutConflicts.Reset();
	OutLaneToConflictIndices.Reset();

	TMap<int32, FZoneShapeType> ZoneToShapeType;
	if (OptionalSnapshots)
	{
		for (int32 SnapIdx = 0; SnapIdx < OptionalSnapshots->Num(); ++SnapIdx)
		{
			const FZoneShapeSnapshot& Snap = (*OptionalSnapshots)[SnapIdx];
			const int32 MappedZone = (Snap.ZoneIndex != INDEX_NONE) ? Snap.ZoneIndex : SnapIdx;
			ZoneToShapeType.Add(MappedZone, Snap.ShapeType);
		}
	}

	for (int32 ZoneIdx = 0; ZoneIdx < Storage.Zones.Num(); ++ZoneIdx)
	{
		const FZoneData& ZoneData = Storage.Zones[ZoneIdx];
		bool bIsIntersection = false;
		if (const FZoneShapeType* ShapeType = ZoneToShapeType.Find(ZoneIdx))
		{
			bIsIntersection = (*ShapeType == FZoneShapeType::Polygon);
		}
		else
		{
			TSet<uint16> DistinctEntries;
			for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
			{
				if (Storage.Lanes.IsValidIndex(LaneIdx))
				{
					DistinctEntries.Add(Storage.Lanes[LaneIdx].StartEntryId);
					if (DistinctEntries.Num() >= 3)
					{
						bIsIntersection = true;
						break;
					}
				}
			}
		}

		if (!bIsIntersection)
		{
			continue;
		}

		for (int32 LaneA = ZoneData.LanesBegin; LaneA < ZoneData.LanesEnd; ++LaneA)
		{
			if (!Storage.Lanes.IsValidIndex(LaneA))
			{
				continue;
			}
			const FZoneLaneData& DataA = Storage.Lanes[LaneA];
			for (int32 LaneB = LaneA + 1; LaneB < ZoneData.LanesEnd; ++LaneB)
			{
				if (!Storage.Lanes.IsValidIndex(LaneB))
				{
					continue;
				}
				const FZoneLaneData& DataB = Storage.Lanes[LaneB];
				// 同入口边同源槽位的分流由分流跟驰走廊接管；同边不同槽位之间的交叉/合流仍纳入路口冲突仲裁
				if (DataA.StartEntryId == DataB.StartEntryId && DataA.SourceSlotIndex == DataB.SourceSlotIndex)
				{
					continue;
				}

				float DistOnA = 0.0f;
				float DistOnB = 0.0f;
				FVector Point = FVector::ZeroVector;
				bool bIsMerge = false;
				if (!ComputeLanePolylineIntersection(Storage, LaneA, LaneB, DistOnA, DistOnB, Point))
				{
					if (!DoLanesMergeSameExit(Storage, LaneA, LaneB, DistOnA, DistOnB, Point))
					{
						continue;
					}
					bIsMerge = true;
				}

				const int32 ConflictIdx = OutConflicts.Num();
				FIntersectionConflictPair& Pair = OutConflicts.AddDefaulted_GetRef();
				Pair.ConflictId = ConflictIdx;
				Pair.ZoneIndex = ZoneIdx;
				Pair.LaneA = LaneA;
				Pair.LaneB = LaneB;
				Pair.DistOnA = DistOnA;
				Pair.DistOnB = DistOnB;
				Pair.ConflictPoint = Point;
				Pair.bIsMergeConflict = bIsMerge;
				Pair.PriorityA = ResolveLaneConflictPriority(Storage, LaneA);
				Pair.PriorityB = ResolveLaneConflictPriority(Storage, LaneB);
				bool bOppositeEntries = false;
				Pair.Severity = ClassifyConflictSeverity(
					Storage,
					LaneA,
					LaneB,
					Pair.PriorityA,
					Pair.PriorityB,
					bIsMerge,
					bOppositeEntries);
				Pair.bOppositeEntries = bOppositeEntries;

				OutLaneToConflictIndices.FindOrAdd(LaneA).Add(ConflictIdx);
				OutLaneToConflictIndices.FindOrAdd(LaneB).Add(ConflictIdx);
			}
		}
	}

	return OutConflicts.Num();
}

bool FIntersectionConflictSolver::Check2DOBBOverlap(
	const FVector& PosA,
	const FVector& DirA,
	const float HalfLenA,
	const float HalfWidthA,
	const FVector& PosB,
	const FVector& DirB,
	const float HalfLenB,
	const float HalfWidthB,
	const float MarginCm)
{
	const float EffHalfLenA = FMath::Max(10.0f, HalfLenA + MarginCm);
	const float EffHalfWidthA = FMath::Max(10.0f, HalfWidthA + MarginCm);
	const float EffHalfLenB = FMath::Max(10.0f, HalfLenB + MarginCm);
	const float EffHalfWidthB = FMath::Max(10.0f, HalfWidthB + MarginCm);

	const FVector2D FwdA(DirA.X, DirA.Y);
	const FVector2D UnitFwdA = FwdA.GetSafeNormal();
	const FVector2D SafeFwdA = UnitFwdA.IsNearlyZero() ? FVector2D(1.0, 0.0) : UnitFwdA;
	const FVector2D RightA(-SafeFwdA.Y, SafeFwdA.X);

	const FVector2D FwdB(DirB.X, DirB.Y);
	const FVector2D UnitFwdB = FwdB.GetSafeNormal();
	const FVector2D SafeFwdB = UnitFwdB.IsNearlyZero() ? FVector2D(1.0, 0.0) : UnitFwdB;
	const FVector2D RightB(-SafeFwdB.Y, SafeFwdB.X);

	const FVector2D Delta(PosB.X - PosA.X, PosB.Y - PosA.Y);
	const FVector2D Axes[4] = { SafeFwdA, RightA, SafeFwdB, RightB };

	for (const FVector2D& Axis : Axes)
	{
		const double CenterProj = FMath::Abs(FVector2D::DotProduct(Delta, Axis));
		const double RadiusA = FMath::Abs(FVector2D::DotProduct(SafeFwdA, Axis)) * EffHalfLenA
			+ FMath::Abs(FVector2D::DotProduct(RightA, Axis)) * EffHalfWidthA;
		const double RadiusB = FMath::Abs(FVector2D::DotProduct(SafeFwdB, Axis)) * EffHalfLenB
			+ FMath::Abs(FVector2D::DotProduct(RightB, Axis)) * EffHalfWidthB;
		if (CenterProj >= RadiusA + RadiusB)
		{
			return false;
		}
	}
	return true;
}

float FIntersectionConflictSolver::ComputeHullBoundingRadius2D(TConstArrayView<FVector2D> LocalHull)
{
	double MaxDistSq = 0.0;
	for (const FVector2D& Pt : LocalHull)
	{
		MaxDistSq = FMath::Max(MaxDistSq, Pt.SizeSquared());
	}
	return static_cast<float>(FMath::Sqrt(MaxDistSq));
}

void FIntersectionConflictSolver::BuildFallbackChamferedHull2D(
	const float VehicleLengthCm,
	const float VehicleWidthCm,
	const float CenterOffsetXCm,
	TArray<FVector2D>& OutHullCCW,
	float& OutBoundingRadiusCm)
{
	OutHullCCW.Reset(8);
	// 扣除常见后视镜外扩（每侧约 6%，整宽 0.88x），并在四角做保险杠圆角斜切，消除 90° 矩形虚空尖角
	const double HalfL = FMath::Max(45.0, static_cast<double>(VehicleLengthCm) * 0.5 - 3.0);
	const double HalfW = FMath::Max(35.0, static_cast<double>(VehicleWidthCm) * 0.5 * 0.88);
	const double ChamferX = FMath::Clamp(HalfL * 0.14, 14.0, 38.0);
	const double ChamferY = FMath::Clamp(HalfW * 0.24, 12.0, 28.0);
	const double Cx = static_cast<double>(CenterOffsetXCm);

	// 严格逆时针 CCW 排列（+X前 / +Y右 -> 标准 XY 平面内 (X, Y) 逆时针）
	OutHullCCW.Add(FVector2D(Cx + HalfL, -(HalfW - ChamferY)));
	OutHullCCW.Add(FVector2D(Cx + HalfL, +(HalfW - ChamferY)));
	OutHullCCW.Add(FVector2D(Cx + (HalfL - ChamferX), +HalfW));
	OutHullCCW.Add(FVector2D(Cx - (HalfL - ChamferX), +HalfW));
	OutHullCCW.Add(FVector2D(Cx - HalfL, +(HalfW - ChamferY)));
	OutHullCCW.Add(FVector2D(Cx - HalfL, -(HalfW - ChamferY)));
	OutHullCCW.Add(FVector2D(Cx - (HalfL - ChamferX), -HalfW));
	OutHullCCW.Add(FVector2D(Cx + (HalfL - ChamferX), -HalfW));

	OutBoundingRadiusCm = ComputeHullBoundingRadius2D(OutHullCCW);
}

bool FIntersectionConflictSolver::BuildWaistSliceConvexHull2D(
	TConstArrayView<FVector> MeshVertices,
	TArray<FVector2D>& OutHullCCW,
	float& OutBoundingRadiusCm,
	const int32 MaxVertices,
	const float InsetCm)
{
	OutHullCCW.Reset();
	OutBoundingRadiusCm = 0.0f;
	if (MeshVertices.Num() < 3)
	{
		return false;
	}

	FBox Bounds(ForceInit);
	for (const FVector& V : MeshVertices)
	{
		Bounds += V;
	}
	const FVector Size = Bounds.GetSize();
	if (Size.X < 50.0 || Size.Y < 40.0 || Size.Z < 30.0)
	{
		return false;
	}

	// 1. 仅截取保险杠到车门腰线高度带 (Z ∈ [MinZ + 0.24H, MinZ + 0.54H])，自动过滤车顶天线、高位后视镜与底盘/轮胎凸出
	const double SliceMinZ = Bounds.Min.Z + Size.Z * 0.24;
	const double SliceMaxZ = Bounds.Min.Z + Size.Z * 0.54;

	TArray<FVector2D> SlicePts;
	SlicePts.Reserve(MeshVertices.Num() / 3);
	TArray<double> AbsYValues;
	AbsYValues.Reserve(MeshVertices.Num() / 3);

	for (const FVector& V : MeshVertices)
	{
		if (V.Z >= SliceMinZ && V.Z <= SliceMaxZ)
		{
			SlicePts.Emplace(V.X, V.Y);
			AbsYValues.Add(FMath::Abs(V.Y));
		}
	}

	// 若极端车型在腰线带顶点过少，退回全车身除顶部 30% 以外区域
	if (SlicePts.Num() < 16)
	{
		SlicePts.Reset();
		AbsYValues.Reset();
		const double FallbackMaxZ = Bounds.Min.Z + Size.Z * 0.68;
		for (const FVector& V : MeshVertices)
		{
			if (V.Z <= FallbackMaxZ)
			{
				SlicePts.Emplace(V.X, V.Y);
				AbsYValues.Add(FMath::Abs(V.Y));
			}
		}
	}
	if (SlicePts.Num() < 3)
	{
		return false;
	}

	// 2. 96% 分位横向离群裁剪：过滤残留在腰线带边缘的低位外伸后视镜/踏板支架耳片
	AbsYValues.Sort();
	const int32 P96Idx = FMath::Clamp(static_cast<int32>(AbsYValues.Num() * 0.96), 0, AbsYValues.Num() - 1);
	const double MaxAllowedAbsY = AbsYValues[P96Idx] + 4.0;

	TArray<FVector2D> FilteredPts;
	FilteredPts.Reserve(SlicePts.Num());
	for (const FVector2D& Pt : SlicePts)
	{
		if (FMath::Abs(Pt.Y) <= MaxAllowedAbsY)
		{
			FilteredPts.Add(Pt);
		}
	}
	if (FilteredPts.Num() < 3)
	{
		FilteredPts = MoveTemp(SlicePts);
	}

	// 3. Andrew's Monotone Chain 精确求 2D CCW 凸包
	FilteredPts.Sort([](const FVector2D& A, const FVector2D& B)
	{
		if (!FMath::IsNearlyEqual(A.X, B.X, 1e-3))
		{
			return A.X < B.X;
		}
		return A.Y < B.Y;
	});

	auto Cross2D = [](const FVector2D& O, const FVector2D& A, const FVector2D& B) -> double
	{
		return (A.X - O.X) * (B.Y - O.Y) - (A.Y - O.Y) * (B.X - O.X);
	};

	TArray<FVector2D> Lower;
	TArray<FVector2D> Upper;
	Lower.Reserve(64);
	Upper.Reserve(64);

	for (const FVector2D& P : FilteredPts)
	{
		if (!Lower.IsEmpty() && FVector2D::DistSquared(Lower.Last(), P) < 0.25)
		{
			continue;
		}
		while (Lower.Num() >= 2 && Cross2D(Lower[Lower.Num() - 2], Lower[Lower.Num() - 1], P) <= 0.0)
		{
			Lower.Pop(false);
		}
		Lower.Add(P);
	}
	for (int32 i = FilteredPts.Num() - 1; i >= 0; --i)
	{
		const FVector2D& P = FilteredPts[i];
		if (!Upper.IsEmpty() && FVector2D::DistSquared(Upper.Last(), P) < 0.25)
		{
			continue;
		}
		while (Upper.Num() >= 2 && Cross2D(Upper[Upper.Num() - 2], Upper[Upper.Num() - 1], P) <= 0.0)
		{
			Upper.Pop(false);
		}
		Upper.Add(P);
	}

	if (Lower.Num() + Upper.Num() < 5)
	{
		return false;
	}
	Lower.Pop(false);
	Upper.Pop(false);

	TArray<FVector2D> Hull;
	Hull.Reserve(Lower.Num() + Upper.Num());
	Hull.Append(Lower);
	Hull.Append(Upper);

	// 4. 最小三角形面积迭代简化至 <= MaxVertices（略微内贴圆角曲线，误差 < 1~2cm，绝不外扩出空气角）
	const int32 TargetVerts = FMath::Clamp(MaxVertices, 4, 16);
	while (Hull.Num() > TargetVerts)
	{
		int32 DropIdx = 0;
		double MinArea2 = DBL_MAX;
		const int32 N = Hull.Num();
		for (int32 i = 0; i < N; ++i)
		{
			const FVector2D& Prev = Hull[(i + N - 1) % N];
			const FVector2D& Cur = Hull[i];
			const FVector2D& Next = Hull[(i + 1) % N];
			const double Area2 = FMath::Abs(Cross2D(Prev, Cur, Next));
			if (Area2 < MinArea2)
			{
				MinArea2 = Area2;
				DropIdx = i;
			}
		}
		Hull.RemoveAt(DropIdx);
	}

	if (Hull.Num() < 3)
	{
		return false;
	}

	// 5. 保凸仿射内缩 InsetCm（严格保持凸性，防止镀铬饰条/车漆薄边造成视觉隔空误判）
	if (InsetCm > KINDA_SMALL_NUMBER)
	{
		FVector2D MinP(DBL_MAX, DBL_MAX);
		FVector2D MaxP(-DBL_MAX, -DBL_MAX);
		for (const FVector2D& P : Hull)
		{
			MinP.X = FMath::Min(MinP.X, P.X);
			MinP.Y = FMath::Min(MinP.Y, P.Y);
			MaxP.X = FMath::Max(MaxP.X, P.X);
			MaxP.Y = FMath::Max(MaxP.Y, P.Y);
		}
		const FVector2D Center = (MinP + MaxP) * 0.5;
		const double HalfX = FMath::Max(25.0, (MaxP.X - MinP.X) * 0.5);
		const double HalfY = FMath::Max(20.0, (MaxP.Y - MinP.Y) * 0.5);
		const double ScaleX = FMath::Clamp(1.0 - static_cast<double>(InsetCm) / HalfX, 0.85, 1.0);
		const double ScaleY = FMath::Clamp(1.0 - static_cast<double>(InsetCm) / HalfY, 0.85, 1.0);

		for (FVector2D& P : Hull)
		{
			P.X = Center.X + (P.X - Center.X) * ScaleX;
			P.Y = Center.Y + (P.Y - Center.Y) * ScaleY;
		}
	}

	OutHullCCW = MoveTemp(Hull);
	OutBoundingRadiusCm = ComputeHullBoundingRadius2D(OutHullCCW);
	return true;
}

bool FIntersectionConflictSolver::Check2DConvexHullSAT(
	const FVector2D& PosA,
	const FVector2D& FwdA,
	TConstArrayView<FVector2D> LocalHullA,
	const FVector2D& PosB,
	const FVector2D& FwdB,
	TConstArrayView<FVector2D> LocalHullB,
	FVehicleCollisionHit2D& OutHit)
{
	OutHit = FVehicleCollisionHit2D();
	const int32 NumA = LocalHullA.Num();
	const int32 NumB = LocalHullB.Num();
	if (NumA < 3 || NumB < 3)
	{
		return false;
	}

	const FVector2D SafeFwdA = FwdA.IsNearlyZero() ? FVector2D(1.0, 0.0) : FwdA.GetSafeNormal();
	const FVector2D RightA(-SafeFwdA.Y, SafeFwdA.X);
	const FVector2D SafeFwdB = FwdB.IsNearlyZero() ? FVector2D(1.0, 0.0) : FwdB.GetSafeNormal();
	const FVector2D RightB(-SafeFwdB.Y, SafeFwdB.X);

	TArray<FVector2D, TInlineAllocator<16>> WorldA;
	TArray<FVector2D, TInlineAllocator<16>> WorldB;
	WorldA.SetNumUninitialized(NumA);
	WorldB.SetNumUninitialized(NumB);

	FVector2D CentroidA = FVector2D::ZeroVector;
	for (int32 i = 0; i < NumA; ++i)
	{
		const FVector2D& L = LocalHullA[i];
		const FVector2D W = PosA + SafeFwdA * L.X + RightA * L.Y;
		WorldA[i] = W;
		CentroidA += W;
	}
	CentroidA /= static_cast<double>(NumA);

	FVector2D CentroidB = FVector2D::ZeroVector;
	for (int32 i = 0; i < NumB; ++i)
	{
		const FVector2D& L = LocalHullB[i];
		const FVector2D W = PosB + SafeFwdB * L.X + RightB * L.Y;
		WorldB[i] = W;
		CentroidB += W;
	}
	CentroidB /= static_cast<double>(NumB);

	double MinOverlap = DBL_MAX;
	FVector2D BestAxis(1.0, 0.0);
	bool bAxisFromA = true;

	auto TestPolyAxes = [&](TConstArrayView<FVector2D> Poly, const bool bIsA) -> bool
	{
		const int32 N = Poly.Num();
		for (int32 i = 0; i < N; ++i)
		{
			const FVector2D Edge = Poly[(i + 1) % N] - Poly[i];
			const double EdgeLenSq = Edge.SizeSquared();
			if (EdgeLenSq < 1e-8)
			{
				continue;
			}
			const double InvLen = FMath::InvSqrt(EdgeLenSq);
			const FVector2D Axis(Edge.Y * InvLen, -Edge.X * InvLen);

			double MinA = DBL_MAX, MaxA = -DBL_MAX;
			for (const FVector2D& V : WorldA)
			{
				const double Proj = FVector2D::DotProduct(V, Axis);
				MinA = FMath::Min(MinA, Proj);
				MaxA = FMath::Max(MaxA, Proj);
			}

			double MinB = DBL_MAX, MaxB = -DBL_MAX;
			for (const FVector2D& V : WorldB)
			{
				const double Proj = FVector2D::DotProduct(V, Axis);
				MinB = FMath::Min(MinB, Proj);
				MaxB = FMath::Max(MaxB, Proj);
			}

			const double Overlap = FMath::Min(MaxA, MaxB) - FMath::Max(MinA, MinB);
			if (Overlap <= 0.0)
			{
				return false;
			}
			if (Overlap < MinOverlap)
			{
				MinOverlap = Overlap;
				BestAxis = Axis;
				bAxisFromA = bIsA;
			}
		}
		return true;
	};

	if (!TestPolyAxes(WorldA, true) || !TestPolyAxes(WorldB, false))
	{
		return false;
	}

	// 统一将法线朝向调整为 A -> B
	if (FVector2D::DotProduct(BestAxis, CentroidB - CentroidA) < 0.0)
	{
		BestAxis = -BestAxis;
	}

	// 计算真实表面接触点：取穿透进参考多边形最深的入射顶点均值，再沿法线回移半穿透量落于两车接触面上
	FVector2D ContactSum = FVector2D::ZeroVector;
	int32 ContactCount = 0;
	if (bAxisFromA)
	{
		// B 入射进入 A：寻找 B 上沿 BestAxis 投影最小的顶点集合
		double MinProjB = DBL_MAX;
		for (const FVector2D& V : WorldB)
		{
			MinProjB = FMath::Min(MinProjB, FVector2D::DotProduct(V, BestAxis));
		}
		for (const FVector2D& V : WorldB)
		{
			if (FVector2D::DotProduct(V, BestAxis) <= MinProjB + 4.0)
			{
				ContactSum += V;
				++ContactCount;
			}
		}
		if (ContactCount > 0)
		{
			OutHit.ContactPointWorld = (ContactSum / static_cast<double>(ContactCount)) + BestAxis * (MinOverlap * 0.5);
		}
	}
	else
	{
		// A 入射进入 B：寻找 A 上沿 BestAxis 投影最大的顶点集合
		double MaxProjA = -DBL_MAX;
		for (const FVector2D& V : WorldA)
		{
			MaxProjA = FMath::Max(MaxProjA, FVector2D::DotProduct(V, BestAxis));
		}
		for (const FVector2D& V : WorldA)
		{
			if (FVector2D::DotProduct(V, BestAxis) >= MaxProjA - 4.0)
			{
				ContactSum += V;
				++ContactCount;
			}
		}
		if (ContactCount > 0)
		{
			OutHit.ContactPointWorld = (ContactSum / static_cast<double>(ContactCount)) - BestAxis * (MinOverlap * 0.5);
		}
	}
	if (ContactCount == 0)
	{
		OutHit.ContactPointWorld = (CentroidA + CentroidB) * 0.5;
	}

	OutHit.bHit = true;
	OutHit.TimeOfImpact = 1.0f;
	OutHit.PenetrationDepthCm = static_cast<float>(MinOverlap);
	OutHit.NormalAtoB = BestAxis;
	return true;
}

bool FIntersectionConflictSolver::Check2DConvexHullSweptTOI(
	const FVector& PrevPosA,
	const FVector& PrevDirA,
	const FVector& CurPosA,
	const FVector& CurDirA,
	TConstArrayView<FVector2D> LocalHullA,
	const float BoundingRadiusA,
	const FVector& PrevPosB,
	const FVector& PrevDirB,
	const FVector& CurPosB,
	const FVector& CurDirB,
	TConstArrayView<FVector2D> LocalHullB,
	const float BoundingRadiusB,
	FVehicleCollisionHit2D& OutHit)
{
	OutHit = FVehicleCollisionHit2D();
	if (LocalHullA.Num() < 3 || LocalHullB.Num() < 3)
	{
		return false;
	}

	const FVector2D P0A(PrevPosA.X, PrevPosA.Y);
	const FVector2D P1A(CurPosA.X, CurPosA.Y);
	const FVector2D P0B(PrevPosB.X, PrevPosB.Y);
	const FVector2D P1B(CurPosB.X, CurPosB.Y);

	// L1 粗筛：用覆盖整帧轨迹的外接圆距离平方在 ~15ns 内直接淘汰 98%+ 无关车对
	const FVector2D MidA = (P0A + P1A) * 0.5;
	const FVector2D MidB = (P0B + P1B) * 0.5;
	const double TravelHalfA = FVector2D::Distance(P0A, P1A) * 0.5;
	const double TravelHalfB = FVector2D::Distance(P0B, P1B) * 0.5;
	const double SumBroadRadius = static_cast<double>(BoundingRadiusA) + static_cast<double>(BoundingRadiusB) + TravelHalfA + TravelHalfB + 4.0;
	if (FVector2D::DistSquared(MidA, MidB) > SumBroadRadius * SumBroadRadius)
	{
		return false;
	}

	auto SafeNorm2D = [](const FVector2D& Vec, const FVector2D& Fallback) -> FVector2D
	{
		const double LenSq = Vec.SizeSquared();
		return (LenSq > UE_SMALL_NUMBER * UE_SMALL_NUMBER) ? (Vec / FMath::Sqrt(LenSq)) : Fallback;
	};

	const FVector2D D0A = SafeNorm2D(FVector2D(PrevDirA.X, PrevDirA.Y), FVector2D(1.0, 0.0));
	const FVector2D D1A = SafeNorm2D(FVector2D(CurDirA.X, CurDirA.Y), D0A);
	const FVector2D D0B = SafeNorm2D(FVector2D(PrevDirB.X, PrevDirB.Y), FVector2D(1.0, 0.0));
	const FVector2D D1B = SafeNorm2D(FVector2D(CurDirB.X, CurDirB.Y), D0B);

	auto EvalAtT = [&](const float T, FVehicleCollisionHit2D& StepHit) -> bool
	{
		const FVector2D PosA = FMath::Lerp(P0A, P1A, T);
		const FVector2D PosB = FMath::Lerp(P0B, P1B, T);
		const double BroadSum = static_cast<double>(BoundingRadiusA + BoundingRadiusB) + 2.0;
		if (FVector2D::DistSquared(PosA, PosB) > BroadSum * BroadSum)
		{
			return false;
		}
		const FVector2D DirA = SafeNorm2D(FMath::Lerp(D0A, D1A, T), D1A);
		const FVector2D DirB = SafeNorm2D(FMath::Lerp(D0B, D1B, T), D1B);
		return Check2DConvexHullSAT(PosA, DirA, LocalHullA, PosB, DirB, LocalHullB, StepHit);
	};

	// L3 连续扫掠步数：按相对位移自动分步，常态 1 步，高速或 4x 倍速自动 2~6 步防穿透
	const double RelTravelCm = ((P1A - P0A) - (P1B - P0B)).Size();
	const int32 NumSteps = FMath::Clamp(FMath::CeilToInt(static_cast<float>(RelTravelCm) / 22.0f), 1, 6);

	bool bHitFound = false;
	float PrevClearT = 0.0f;
	float FirstHitT = 1.0f;
	FVehicleCollisionHit2D BestHit;

	// 先检查 t=0（若初始生成或上帧已重叠则立即以 TOI=0 报告）
	if (NumSteps > 1)
	{
		FVehicleCollisionHit2D Hit0;
		if (EvalAtT(0.0f, Hit0))
		{
			Hit0.TimeOfImpact = 0.0f;
			OutHit = Hit0;
			return true;
		}
	}

	for (int32 s = 1; s <= NumSteps; ++s)
	{
		const float T = static_cast<float>(s) / static_cast<float>(NumSteps);
		FVehicleCollisionHit2D StepHit;
		if (EvalAtT(T, StepHit))
		{
			bHitFound = true;
			FirstHitT = T;
			BestHit = StepHit;
			break;
		}
		PrevClearT = T;
	}

	if (!bHitFound)
	{
		return false;
	}

	// 二分精修 3 轮，将 TOI 定位到约 1~2cm 表面首次接触瞬间（若单步位移极小且已命中也执行以精确贴面）
	float LoT = PrevClearT;
	float HiT = FirstHitT;
	if (RelTravelCm > 2.0)
	{
		// 检查 LoT=0 是否未碰撞；若 LoT=0 已碰撞说明本来就接触，直接取 0
		FVehicleCollisionHit2D LoHit;
		if (LoT <= KINDA_SMALL_NUMBER && EvalAtT(0.0f, LoHit))
		{
			LoHit.TimeOfImpact = 0.0f;
			OutHit = LoHit;
			return true;
		}
		for (int32 Iter = 0; Iter < 4; ++Iter)
		{
			const float MidT = (LoT + HiT) * 0.5f;
			FVehicleCollisionHit2D MidHit;
			if (EvalAtT(MidT, MidHit))
			{
				HiT = MidT;
				BestHit = MidHit;
			}
			else
			{
				LoT = MidT;
			}
		}
	}

	BestHit.TimeOfImpact = HiT;
	OutHit = BestHit;
	return true;
}

bool FIntersectionConflictSolver::ShouldVehicleYieldDeterministic(
	const int32 Seed,
	const uint64 SerialA,
	const uint64 SerialB,
	const int32 ConflictId,
	const float YieldProbability)
{
	if (YieldProbability >= 1.0f - KINDA_SMALL_NUMBER)
	{
		return true;
	}
	if (YieldProbability <= KINDA_SMALL_NUMBER)
	{
		return false;
	}
	const uint64 LoSerial = FMath::Min(SerialA, SerialB);
	const uint64 HiSerial = FMath::Max(SerialA, SerialB);
	uint32 H = static_cast<uint32>(Seed);
	H = HashCombine(H, GetTypeHash(LoSerial));
	H = HashCombine(H, GetTypeHash(HiSerial));
	H = HashCombine(H, GetTypeHash(ConflictId));
	const float Roll01 = static_cast<float>(H % 10000u) / 10000.0f;
	return Roll01 < YieldProbability;
}

FIntersectionConflictEvalResult FIntersectionConflictSolver::EvaluateSingleConflictYield(const FIntersectionConflictEvalInput& Input)
{
	FIntersectionConflictEvalResult Result;

	// 1. 若对向车已发生碰撞并停留在交点占用区，未越过交点的来车必须停住防止二次穿模撞击
	const float AccidentOccupyForward = Input.OtherHalfLengthCm + 260.0f;
	const float AccidentOccupyPast = -(Input.OtherHalfLengthCm + 180.0f);
	if (Input.bOtherCollided
		&& Input.OtherDistToConflictCm <= AccidentOccupyForward
		&& Input.OtherDistToConflictCm >= AccidentOccupyPast
		&& Input.SelfDistToConflictCm > Input.SelfHalfLengthCm + 20.0f)
	{
		Result.bShouldYield = true;
		Result.bBlockedByAccident = true;
		Result.YieldConflictId = Input.ConflictId;
		Result.VirtualStopGapCm = FMath::Max(1.0f, Input.SelfDistToConflictCm - Input.SelfHalfLengthCm - Input.OtherHalfWidthCm - 150.0f);
		return Result;
	}

	// 2. 有效区间过滤：已驶过交点或距离交点过远不再让行
	if (Input.SelfDistToConflictCm < -20.0f || Input.SelfDistToConflictCm > 2600.0f)
	{
		return Result;
	}
	if (Input.OtherDistToConflictCm > 2600.0f || Input.OtherDistToConflictCm < -(Input.OtherHalfLengthCm + 140.0f))
	{
		return Result;
	}

	// 3. 严格互斥的核心占用区判定（彻底消除对称互锁重叠区间）
	const bool bOtherInCore = (Input.OtherDistToConflictCm <= Input.OtherHalfLengthCm + 40.0f)
		&& (Input.OtherDistToConflictCm >= -(Input.OtherHalfLengthCm + 100.0f));
	const bool bSelfInCore = (Input.SelfDistToConflictCm <= Input.SelfHalfLengthCm + 40.0f)
		&& (Input.SelfDistToConflictCm >= -(Input.SelfHalfLengthCm + 100.0f));

	if (bSelfInCore && !bOtherInCore)
	{
		return Result;
	}

	// 4. 静止僵持 / 多车环锁破除判定
	constexpr float StoppedSpeedCm = 30.0f;
	const bool bOtherStopped = (Input.OtherSpeedCmPerSec <= StoppedSpeedCm);

	auto IsSelfLowerPrecedenceThanOther = [&Input]() -> bool
	{
		if (Input.SelfPriority != Input.OtherPriority)
		{
			return Input.SelfPriority < Input.OtherPriority;
		}
		if (Input.SelfLaneIndex != Input.OtherLaneIndex)
		{
			return Input.SelfLaneIndex > Input.OtherLaneIndex;
		}
		return Input.SelfSerial > Input.OtherSerial;
	};

	if (!bOtherInCore && bOtherStopped)
	{
		if (!IsSelfLowerPrecedenceThanOther()
			|| (Input.DeadlockBreakWaitSec > 0.0f && Input.SelfYieldWaitTimeSec >= Input.DeadlockBreakWaitSec))
		{
			return Result;
		}
	}

	// 5. 严格单向决定礼让方
	bool bSelfIsYieldSide = false;
	if (bOtherInCore && !bSelfInCore)
	{
		bSelfIsYieldSide = true;
	}
	else if (bSelfInCore && bOtherInCore)
	{
		bSelfIsYieldSide = IsSelfLowerPrecedenceThanOther();
	}
	else
	{
		const float EffSelfV = FMath::Max(300.0f, Input.SelfSpeedCmPerSec);
		const float EffOtherV = FMath::Max(300.0f, Input.OtherSpeedCmPerSec);
		const float SelfArrivalSec = FMath::Max(0.0f, Input.SelfDistToConflictCm - Input.SelfHalfLengthCm) / EffSelfV;
		const float OtherArrivalSec = FMath::Max(0.0f, Input.OtherDistToConflictCm - Input.OtherHalfLengthCm) / EffOtherV;

		if (FMath::Abs(SelfArrivalSec - OtherArrivalSec) > 2.2f)
		{
			return Result;
		}

		if (OtherArrivalSec + 0.45f < SelfArrivalSec)
		{
			bSelfIsYieldSide = true;
		}
		else if (SelfArrivalSec + 0.45f < OtherArrivalSec)
		{
			bSelfIsYieldSide = false;
		}
		else
		{
			bSelfIsYieldSide = IsSelfLowerPrecedenceThanOther();
		}
	}

	if (!bSelfIsYieldSide)
	{
		return Result;
	}

	// 6. 冲突严重度决定有效礼让概率（严重信号冲突仅对换相位清场残余移动车保护，其余放行暴露真实碰撞）
	float EffectiveYieldProb = Input.SelfYieldProbability;
	if (Input.Severity == EIntersectionConflictSeverity::SevereSignalConflict)
	{
		const bool bYieldToClearingVehicle = bOtherInCore && !Input.bSelfInsideIntersection && !bOtherStopped;
		if (!bYieldToClearingVehicle)
		{
			EffectiveYieldProb = Input.SevereConflictYieldProbability;
		}
	}

	if (!ShouldVehicleYieldDeterministic(Input.RandomSeed, Input.SelfSerial, Input.OtherSerial, Input.ConflictId, EffectiveYieldProb))
	{
		return Result;
	}

	// 7. 输出安全停车净距
	Result.bShouldYield = true;
	Result.YieldConflictId = Input.ConflictId;
	Result.VirtualStopGapCm = FMath::Max(1.0f, Input.SelfDistToConflictCm - Input.SelfHalfLengthCm - Input.OtherHalfWidthCm - 150.0f);
	return Result;
}
