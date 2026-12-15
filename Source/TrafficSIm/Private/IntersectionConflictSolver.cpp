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
