// Copyright Epic Games, Inc. All Rights Reserved.

#include "TrafficScheduledDispatchRuntime.h"
#include "HAL/IConsoleManager.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassVehicleMovementFragment.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficCollisionCrashSubsystem.h"
#include "ZoneGraphQuery.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarTrafficStagingEnableFixedTrunkPreplace(
		TEXT("TrafficSim.StagingDock.EnableFixedTrunkPreplace"),
		1,
		TEXT("是否将先头部队直接静置摆放在红框固定段真实路面上并在开始运行 t=0 原地无缝起步 (1=启用方案C, 0=仅外缘半幅发车台)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficStagingMaxPreplacedRowsPerLane(
		TEXT("TrafficSim.StagingDock.MaxPreplacedRowsPerLane"),
		24,
		TEXT("每条入口车道最多允许预置停放的纵向车排数 (默认24，即按真实车长自然填满整条入口路段)"),
		ECVF_Default);

	uint32 MakeGatePairKey(const int32 OriginGateIndex, const int32 TargetGateIndex)
	{
		return (static_cast<uint32>(OriginGateIndex & 0xFFFF) << 16) | static_cast<uint32>(TargetGateIndex & 0xFFFF);
	}

	/** 将整条进路口连续车道链上的沿线距离 ChainDistFromStartCm 精确映射到具体车道索引与世界坐标/朝向 */
	bool ResolvePositionAlongApproachChain(
		const FZoneGraphStorage& Storage,
		const FTrafficGateEntryLaneAnchor& Anchor,
		const float ChainDistFromStartCm,
		int32& OutLaneIndex,
		float& OutDistInLane,
		FVector& OutWorldLocation,
		FRotator& OutWorldRotation)
	{
		OutLaneIndex = INDEX_NONE;
		OutDistInLane = 0.0f;

		TArray<int32, TInlineAllocator<4>> Chain;
		if (!Anchor.ApproachChainLaneIndices.IsEmpty())
		{
			Chain.Append(Anchor.ApproachChainLaneIndices);
		}
		else if (Anchor.LaneIndex != INDEX_NONE)
		{
			Chain.Add(Anchor.LaneIndex);
		}
		if (Chain.IsEmpty())
		{
			return false;
		}

		float Remaining = FMath::Max(0.0f, ChainDistFromStartCm);
		for (int32 SegIdx = 0; SegIdx < Chain.Num(); ++SegIdx)
		{
			const int32 SegLaneIdx = Chain[SegIdx];
			if (!Storage.Lanes.IsValidIndex(SegLaneIdx))
			{
				continue;
			}
			float SegLen = 0.0f;
			if (!UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(SegLaneIdx), SegLen) || SegLen <= KINDA_SMALL_NUMBER)
			{
				continue;
			}

			if (Remaining <= SegLen || SegIdx == Chain.Num() - 1)
			{
				const float ClampedDist = FMath::Clamp(Remaining, 0.0f, SegLen);
				FZoneGraphLaneLocation LaneLoc;
				if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(SegLaneIdx), ClampedDist, LaneLoc))
				{
					return false;
				}
				OutLaneIndex = SegLaneIdx;
				OutDistInLane = ClampedDist;
				OutWorldLocation = LaneLoc.Position;
				const FVector SafeFwd = LaneLoc.Tangent.IsNearlyZero() ? Anchor.StartForward : LaneLoc.Tangent.GetSafeNormal();
				const FVector SafeUp = LaneLoc.Up.IsNearlyZero() ? FVector::UpVector : LaneLoc.Up.GetSafeNormal();
				OutWorldRotation = FRotationMatrix::MakeFromXZ(SafeFwd, SafeUp).Rotator();
				return true;
			}
			Remaining -= SegLen;
		}
		return false;
	}

	/** 判断从某条车道沿其下游进路口链走到停止线时，是否至少存在 1 条合法的 Outgoing 转向路径 */
	bool HasAnyOutgoingTurnFromLaneOrApproachTail(
		const FZoneGraphStorage& Storage,
		const int32 StartLaneIndex)
	{
		if (!Storage.Lanes.IsValidIndex(StartLaneIndex))
		{
			return false;
		}
		int32 CurLane = StartLaneIndex;
		for (int32 Hop = 0; Hop < 4; ++Hop)
		{
			const FZoneLaneData& Lane = Storage.Lanes[CurLane];
			int32 FirstOutgoing = INDEX_NONE;
			for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}
				const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
				if (Link.Type == EZoneLaneLinkType::Outgoing && Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
				{
					FirstOutgoing = Link.DestLaneIndex;
					break;
				}
			}
			if (FirstOutgoing == INDEX_NONE)
			{
				return false;
			}
			// 若直接有出向且下游进入路口或另一段车道，继续校验末端不悬空即可
			return true;
		}
		return false;
	}
}

bool FTrafficScheduledDispatchRuntime::IsFixedTrunkPreplaceEnabled()
{
	return CVarTrafficStagingEnableFixedTrunkPreplace.GetValueOnAnyThread() != 0;
}

void FTrafficScheduledDispatchRuntime::Reset()
{
	CachedHeroSpec = FTrafficHeroVehicleSpec();
	CachedDetourPenaltyPerVehicle = 50;
	CachedExplicitPlacements.Reset();
	AllScheduledVehicles.Reset();
	PlannedLaneAssignments.Reset();
	ScheduleDispatchedBits.Empty();
	bHasLockedInitialPreplacement = false;
	GateBuckets.Reset();
	GateIndexToBucketIndex.Reset();
	InternalExplicitScheduleIndices.Reset();
	DraftReachabilityByGatePair.Reset();
	ElapsedSimTime = 0.0f;
	HeroScheduleIndex = INDEX_NONE;
	HeroOriginGateIndex = INDEX_NONE;
	HeroIndexInGateBucket = INDEX_NONE;
	HeroEntityHandle = FMassEntityHandle();
	bHasHeroStagingSlotTransform = false;
	HeroStagingSlotTransform = FTransform::Identity;
	HeroTrackingSnapshot = FHeroVehicleTrackingSnapshot();
}

bool FTrafficScheduledDispatchRuntime::BuildFromSchedule(
	const FTrafficDemandSchedule& Schedule,
	const FTrafficODRoutingTable& RoutingTable,
	const TConstArrayView<float> VehicleTypeWeights,
	FString& OutError,
	const FZoneGraphStorage* OptionalStorage,
	TFunctionRef<float(int32)> GetVehicleLengthCm,
	TFunctionRef<int32(const TSoftObjectPtr<UMassEntityConfigAsset>&, int32)> ResolveExplicitVehicleType)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrafficSim_BuildDispatchRuntime);
	Reset();

	TArray<FTrafficScheduledVehicle> Expanded;
	if (!FTrafficODRoutingTable::ExpandDemandSchedule(
		Schedule, RoutingTable, VehicleTypeWeights, Expanded, OutError, ResolveExplicitVehicleType))
	{
		return false;
	}

	CachedHeroSpec = Schedule.HeroVehicle;
	CachedDetourPenaltyPerVehicle = FMath::Max(0, Schedule.DetourPenaltyPerVehicle);
	if (Schedule.bPreferExplicitPlacedVehicles && !Schedule.ExplicitPlacedVehicles.IsEmpty())
	{
		CachedExplicitPlacements = Schedule.ExplicitPlacedVehicles;
	}
	AllScheduledVehicles = MoveTemp(Expanded);
	PlannedLaneAssignments.SetNum(AllScheduledVehicles.Num());
	ScheduleDispatchedBits.Init(false, AllScheduledVehicles.Num());
	bHasLockedInitialPreplacement = false;

	// 按 OriginGateIndex 归入分口排班桶（非入口内部路段显式摆车归入 InternalExplicitScheduleIndices）
	const int32 NumGates = RoutingTable.GetGateCount();
	GateBuckets.Reserve(NumGates);
	for (int32 SchedIdx = 0; SchedIdx < AllScheduledVehicles.Num(); ++SchedIdx)
	{
		const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
		if (Entry.OriginGateIndex == INDEX_NONE)
		{
			InternalExplicitScheduleIndices.Add(SchedIdx);
			if (Entry.bIsPlayerHeroVehicle)
			{
				HeroScheduleIndex = SchedIdx;
				HeroOriginGateIndex = INDEX_NONE;
				HeroIndexInGateBucket = INDEX_NONE;
			}
			continue;
		}
		int32* BucketIdxPtr = GateIndexToBucketIndex.Find(Entry.OriginGateIndex);
		int32 BucketIdx = INDEX_NONE;
		if (!BucketIdxPtr)
		{
			BucketIdx = GateBuckets.Num();
			FGateDispatchBucket NewBucket;
			NewBucket.GateIndex = Entry.OriginGateIndex;
			GateBuckets.Add(MoveTemp(NewBucket));
			GateIndexToBucketIndex.Add(Entry.OriginGateIndex, BucketIdx);
		}
		else
		{
			BucketIdx = *BucketIdxPtr;
		}

		FGateDispatchBucket& Bucket = GateBuckets[BucketIdx];
		const int32 PosInBucket = Bucket.ScheduleIndices.Add(SchedIdx);

		if (Entry.bIsPlayerHeroVehicle)
		{
			HeroScheduleIndex = SchedIdx;
			HeroOriginGateIndex = Entry.OriginGateIndex;
			HeroIndexInGateBucket = PosInBucket;
		}
	}

	// 按 GateIndex 升序稳定排序分口桶，保障确定性遍历顺序
	GateBuckets.Sort([](const FGateDispatchBucket& A, const FGateDispatchBucket& B)
	{
		return A.GateIndex < B.GateIndex;
	});
	GateIndexToBucketIndex.Reset();
	for (int32 BucketIdx = 0; BucketIdx < GateBuckets.Num(); ++BucketIdx)
	{
		GateIndexToBucketIndex.Add(GateBuckets[BucketIdx].GateIndex, BucketIdx);
	}

	RefreshDraftReachability(RoutingTable, nullptr, OptionalStorage);
	ResetForNewRun(RoutingTable, OptionalStorage, GetVehicleLengthCm);
	return true;
}

void FTrafficScheduledDispatchRuntime::ResetForNewRun(
	const FTrafficODRoutingTable& RoutingTable,
	const FZoneGraphStorage* OptionalStorage,
	TFunctionRef<float(int32)> GetVehicleLengthCm)
{
	ElapsedSimTime = 0.0f;
	HeroEntityHandle = FMassEntityHandle();
	ScheduleDispatchedBits.Init(false, AllScheduledVehicles.Num());

	for (FGateDispatchBucket& Bucket : GateBuckets)
	{
		Bucket.NextCursor = 0;
		Bucket.bHeadDelayedByCongestion = false;
	}

	// 首次排布锁定初始早高峰路面车阵；后续重跑或返回编辑态均保留锁死原位，仅重新评估改道偏航状态
	RecomputeLanePlansAndPreplacements(OptionalStorage, RoutingTable, GetVehicleLengthCm, bHasLockedInitialPreplacement);

	HeroTrackingSnapshot = FHeroVehicleTrackingSnapshot();
	if (AllScheduledVehicles.IsValidIndex(HeroScheduleIndex))
	{
		const FTrafficScheduledVehicle& HeroEntry = AllScheduledVehicles[HeroScheduleIndex];
		const FTrafficResolvedGateBinding* OriginGate = RoutingTable.GetResolvedGate(HeroEntry.OriginGateIndex);
		const FTrafficResolvedGateBinding* TargetGate = RoutingTable.GetResolvedGate(HeroEntry.TargetGateIndex);

		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::WaitingOnStagingDock;
		HeroTrackingSnapshot.VehicleRunId = HeroEntry.VehicleRunId;
		HeroTrackingSnapshot.DisplayName = CachedHeroSpec.DisplayName.IsEmpty()
			? FText::FromString(TEXT("我的通勤车"))
			: CachedHeroSpec.DisplayName;
		HeroTrackingSnapshot.HeroAccentColor = CachedHeroSpec.HeroAccentColor;
		HeroTrackingSnapshot.OriginGateIndex = HeroEntry.OriginGateIndex;
		HeroTrackingSnapshot.OriginGateId = HeroEntry.OriginGateId;
		HeroTrackingSnapshot.OriginGateDisplayName = OriginGate ? OriginGate->GetFormattedLabel() : FText::FromName(HeroEntry.OriginGateId);
		HeroTrackingSnapshot.TargetGateIndex = HeroEntry.TargetGateIndex;
		HeroTrackingSnapshot.TargetGateId = HeroEntry.TargetGateId;
		HeroTrackingSnapshot.TargetGateDisplayName = TargetGate ? TargetGate->GetFormattedLabel() : FText::FromName(HeroEntry.TargetGateId);
		HeroTrackingSnapshot.ScheduledSpawnTime = HeroEntry.ScheduledSpawnTime;
		HeroTrackingSnapshot.SecondsUntilSpawn = HeroEntry.ScheduledSpawnTime;
		HeroTrackingSnapshot.QueuePositionInOriginGate = (HeroIndexInGateBucket != INDEX_NONE) ? (HeroIndexInGateBucket + 1) : 1;

		if (PlannedLaneAssignments.IsValidIndex(HeroScheduleIndex) && PlannedLaneAssignments[HeroScheduleIndex].bPreplacedOnFixedTrunk)
		{
			const FScheduledLanePlan& HeroPlan = PlannedLaneAssignments[HeroScheduleIndex];
			HeroTrackingSnapshot.WorldLocation = HeroPlan.PreplacedWorldLocation;
			HeroTrackingSnapshot.WorldRotation = HeroPlan.PreplacedWorldRotation;
			HeroTrackingSnapshot.CurrentLaneIndex = HeroPlan.PreplacedLaneIndex;
			HeroTrackingSnapshot.bWillDetourInCurrentDraft = (HeroPlan.RouteStatus != EPreplacedVehicleRouteStatus::OnRoute);
		}
		else if (bHasHeroStagingSlotTransform)
		{
			HeroTrackingSnapshot.WorldLocation = HeroStagingSlotTransform.GetLocation();
			HeroTrackingSnapshot.WorldRotation = HeroStagingSlotTransform.Rotator();
		}
		else
		{
			HeroTrackingSnapshot.WorldLocation = ComputeFallbackHeroDockLocation(RoutingTable);
			if (OriginGate && !OriginGate->InwardDirection.IsNearlyZero())
			{
				HeroTrackingSnapshot.WorldRotation = OriginGate->InwardDirection.Rotation();
			}
		}

		RefreshHeroWaitingBriefText();
	}
}

void FTrafficScheduledDispatchRuntime::RebindAfterGraphRebuild(
	const FTrafficODRoutingTable& ActiveRoutingTable,
	const FTrafficODRoutingTable* OptionalDraftRoutingTable,
	const FZoneGraphStorage* OptionalStorage,
	TFunctionRef<float(int32)> GetVehicleLengthCm)
{
	// 保持已停放在路面上的车辆原地锁死，仅当某进口道被改配比取消时回流越界车，并即时刷新偏航状态
	RecomputeLanePlansAndPreplacements(OptionalStorage, ActiveRoutingTable, GetVehicleLengthCm, bHasLockedInitialPreplacement);
	RefreshDraftReachability(ActiveRoutingTable, OptionalDraftRoutingTable, OptionalStorage);

	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock
		|| HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::DelayedAtBlockedGate)
	{
		if (PlannedLaneAssignments.IsValidIndex(HeroScheduleIndex) && PlannedLaneAssignments[HeroScheduleIndex].bPreplacedOnFixedTrunk)
		{
			const FScheduledLanePlan& HeroPlan = PlannedLaneAssignments[HeroScheduleIndex];
			HeroTrackingSnapshot.WorldLocation = HeroPlan.PreplacedWorldLocation;
			HeroTrackingSnapshot.WorldRotation = HeroPlan.PreplacedWorldRotation;
			HeroTrackingSnapshot.CurrentLaneIndex = HeroPlan.PreplacedLaneIndex;
			HeroTrackingSnapshot.bWillDetourInCurrentDraft = (HeroPlan.RouteStatus != EPreplacedVehicleRouteStatus::OnRoute);
		}
		else if (bHasHeroStagingSlotTransform)
		{
			HeroTrackingSnapshot.WorldLocation = HeroStagingSlotTransform.GetLocation();
			HeroTrackingSnapshot.WorldRotation = HeroStagingSlotTransform.Rotator();
		}
		else
		{
			HeroTrackingSnapshot.WorldLocation = ComputeFallbackHeroDockLocation(ActiveRoutingTable);
		}
		RefreshHeroWaitingBriefText();
	}
}

void FTrafficScheduledDispatchRuntime::RecomputeLanePlansAndPreplacements(
	const FZoneGraphStorage* Storage,
	const FTrafficODRoutingTable& RoutingTable,
	TFunctionRef<float(int32)> GetVehicleLengthCm,
	const bool bPreserveLockedInitialSlots)
{
	if (!RoutingTable.IsBuilt())
	{
		return;
	}

	const bool bAllowPreplace = IsFixedTrunkPreplaceEnabled() && (Storage != nullptr);
	const int32 MaxRowsPerLane = FMath::Clamp(CVarTrafficStagingMaxPreplacedRowsPerLane.GetValueOnAnyThread(), 1, 64);
	constexpr float PreplaceInterVehicleGapCm = 220.0f;
	constexpr float PreplaceTailClearanceFromStartCm = 100.0f;

	if (PlannedLaneAssignments.Num() != AllScheduledVehicles.Num())
	{
		PlannedLaneAssignments.SetNum(AllScheduledVehicles.Num());
	}

	const bool bDoLockedPreserve = bPreserveLockedInitialSlots && bHasLockedInitialPreplacement && bAllowPreplace;

	for (const FGateDispatchBucket& Bucket : GateBuckets)
	{
		const FTrafficResolvedGateBinding* OriginBinding = RoutingTable.GetResolvedGate(Bucket.GateIndex);
		if (!OriginBinding || OriginBinding->EntryLaneAnchors.IsEmpty())
		{
			continue;
		}

		const TArray<FTrafficGateEntryLaneAnchor>& Anchors = OriginBinding->EntryLaneAnchors;
		const int32 NumCols = Anchors.Num();

		TArray<float> ColTotalAvailCm;
		ColTotalAvailCm.SetNum(NumCols);
		TArray<float> ColNextFrontDist;
		ColNextFrontDist.SetNum(NumCols);
		TArray<int32> ColPreplacedRows;
		ColPreplacedRows.Init(0, NumCols);
		TArray<int32> ColumnLoad;
		ColumnLoad.Init(0, NumCols);

		for (int32 c = 0; c < NumCols; ++c)
		{
			const float AvailLen = (Anchors[c].ApproachTotalLengthCm > KINDA_SMALL_NUMBER)
				? Anchors[c].ApproachTotalLengthCm
				: Anchors[c].SafePreplaceEndDistCm;
			ColTotalAvailCm[c] = AvailLen;
			ColNextFrontDist[c] = AvailLen;
		}

		if (bDoLockedPreserve)
		{
			// 锁位保留模式：改箭头时所有在有效列上的路面预置车纹丝不动锁死原车道；
			// 仅当玩家改车道配比把某条进口道收回成对向出口道时，才把那几辆越界车回流到剩余进口道队尾。
			TArray<int32> OrphanPreplacedIndices;
			for (const int32 SchedIdx : Bucket.ScheduleIndices)
			{
				FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
				const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
				const float VehLen = FMath::Max(280.0f, GetVehicleLengthCm(Entry.VehicleTypeIndex));
				const float HalfLen = VehLen * 0.5f;

				if (!Plan.bPreplacedOnFixedTrunk)
				{
					// 非路面预置的后续队列车更新一下安全列映射即可
					const int32 SafeCol = FMath::Clamp(Plan.AssignedEntryColumnIndex, 0, NumCols - 1);
					Plan.AssignedEntryColumnIndex = SafeCol;
					Plan.AssignedEntryLaneIndex = Anchors[SafeCol].LaneIndex;
					continue;
				}

				if (Anchors.IsValidIndex(Plan.AssignedEntryColumnIndex))
				{
					const int32 LockedCol = Plan.AssignedEntryColumnIndex;
					const float TargetChainDist = FMath::Clamp(
						ColTotalAvailCm[LockedCol] - Plan.LockedDistBackFromStopLineCm,
						HalfLen + 40.0f,
						FMath::Max(HalfLen + 40.0f, ColTotalAvailCm[LockedCol] - HalfLen));

					int32 ResLaneIdx = INDEX_NONE;
					float ResDistInLane = 0.0f;
					FVector ResLoc = FVector::ZeroVector;
					FRotator ResRot = FRotator::ZeroRotator;
					if (ResolvePositionAlongApproachChain(*Storage, Anchors[LockedCol], TargetChainDist, ResLaneIdx, ResDistInLane, ResLoc, ResRot))
					{
						Plan.AssignedEntryLaneIndex = Anchors[LockedCol].LaneIndex;
						Plan.PreplacedLaneIndex = ResLaneIdx;
						Plan.PreplacedDistanceAlongLane = ResDistInLane;
						Plan.PreplacedWorldLocation = ResLoc;
						Plan.PreplacedWorldRotation = ResRot;
						ColNextFrontDist[LockedCol] = FMath::Min(ColNextFrontDist[LockedCol], TargetChainDist - HalfLen - PreplaceInterVehicleGapCm);
						++ColPreplacedRows[LockedCol];
						++ColumnLoad[LockedCol];
						continue;
					}
				}

				// 原所在进口道已被改配比取消，归入越界回流表
				Plan.bPreplacedOnFixedTrunk = false;
				Plan.PreplacedLaneIndex = INDEX_NONE;
				OrphanPreplacedIndices.Add(SchedIdx);
			}

			for (const int32 SchedIdx : OrphanPreplacedIndices)
			{
				FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
				const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
				const float VehLen = FMath::Max(280.0f, GetVehicleLengthCm(Entry.VehicleTypeIndex));
				const float HalfLen = VehLen * 0.5f;

				int32 BestCol = INDEX_NONE;
				float BestRemainingSpace = -1.0f;
				for (int32 c = 0; c < NumCols; ++c)
				{
					const float CenterDist = ColNextFrontDist[c] - HalfLen;
					if (ColPreplacedRows[c] < MaxRowsPerLane && CenterDist >= HalfLen + 40.0f && ColNextFrontDist[c] > BestRemainingSpace)
					{
						BestRemainingSpace = ColNextFrontDist[c];
						BestCol = c;
					}
				}

				if (BestCol != INDEX_NONE)
				{
					const float CenterDist = ColNextFrontDist[BestCol] - HalfLen;
					int32 ResLaneIdx = INDEX_NONE;
					float ResDistInLane = 0.0f;
					FVector ResLoc = FVector::ZeroVector;
					FRotator ResRot = FRotator::ZeroRotator;
					if (ResolvePositionAlongApproachChain(*Storage, Anchors[BestCol], CenterDist, ResLaneIdx, ResDistInLane, ResLoc, ResRot))
					{
						Plan.bPreplacedOnFixedTrunk = true;
						Plan.AssignedEntryColumnIndex = BestCol;
						Plan.AssignedEntryLaneIndex = Anchors[BestCol].LaneIndex;
						Plan.PreplacedLaneIndex = ResLaneIdx;
						Plan.PreplacedDistanceAlongLane = ResDistInLane;
						Plan.LockedDistBackFromStopLineCm = FMath::Max(0.0f, ColTotalAvailCm[BestCol] - CenterDist);
						Plan.PreplacedWorldLocation = ResLoc;
						Plan.PreplacedWorldRotation = ResRot;
						ColNextFrontDist[BestCol] = CenterDist - HalfLen - PreplaceInterVehicleGapCm;
						++ColPreplacedRows[BestCol];
						++ColumnLoad[BestCol];
						continue;
					}
				}

				const int32 FallbackCol = FMath::Clamp(Plan.AssignedEntryColumnIndex, 0, NumCols - 1);
				Plan.AssignedEntryColumnIndex = FallbackCol;
				Plan.AssignedEntryLaneIndex = Anchors[FallbackCol].LaneIndex;
			}
			continue;
		}

		// =========================================================================
		// 首次排阵分支 A：只要整张关卡采用了编辑器显式摆车模式（!CachedExplicitPlacements.IsEmpty()），
		// 所有入口均严格遵循「所见即所得」：只有设计师手动摆出的车辆才会停放在 t=0 路面，
		// 任何口上的定时增援波次（Waves）一律不提前铺满路面，而是等待运行后按 ScheduledSpawnTime 从发车口驶出！
		// =========================================================================
		const bool bLevelUsesExplicitPlacements = !CachedExplicitPlacements.IsEmpty();

		if (bLevelUsesExplicitPlacements)
		{
			for (const int32 SchedIdx : Bucket.ScheduleIndices)
			{
				PlannedLaneAssignments[SchedIdx] = FScheduledLanePlan();
			}

			for (const int32 SchedIdx : Bucket.ScheduleIndices)
			{
				const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
				FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];

				if (CachedExplicitPlacements.IsValidIndex(Entry.ExplicitPlacementIndex))
				{
					const FTrafficPlacedVehicleSpec& Placed = CachedExplicitPlacements[Entry.ExplicitPlacementIndex];
					const float VehLen = FMath::Max(280.0f, GetVehicleLengthCm(Entry.VehicleTypeIndex));
					const float HalfLen = VehLen * 0.5f;

					bool bPlacedResolved = false;
					if (bAllowPreplace && Storage && Anchors.IsValidIndex(Placed.LockedLaneColumnIndex))
					{
						const int32 ColIdx = Placed.LockedLaneColumnIndex;
						const float TargetChainDist = FMath::Clamp(
							ColTotalAvailCm[ColIdx] - FMath::Max(0.0f, Placed.DistBackFromStopLineCm),
							HalfLen + 20.0f,
							FMath::Max(HalfLen + 20.0f, ColTotalAvailCm[ColIdx] - HalfLen));

						int32 ResLaneIdx = INDEX_NONE;
						float ResDistInLane = 0.0f;
						FVector ResLoc = FVector::ZeroVector;
						FRotator ResRot = FRotator::ZeroRotator;
						if (ResolvePositionAlongApproachChain(*Storage, Anchors[ColIdx], TargetChainDist, ResLaneIdx, ResDistInLane, ResLoc, ResRot))
						{
							Plan.bPreplacedOnFixedTrunk = true;
							Plan.AssignedEntryColumnIndex = ColIdx;
							Plan.AssignedEntryLaneIndex = Anchors[ColIdx].LaneIndex;
							Plan.PreplacedLaneIndex = ResLaneIdx;
							Plan.PreplacedDistanceAlongLane = ResDistInLane;
							Plan.LockedDistBackFromStopLineCm = FMath::Max(0.0f, ColTotalAvailCm[ColIdx] - TargetChainDist);
							Plan.PreplacedWorldLocation = ResLoc;
							Plan.PreplacedWorldRotation = ResRot;
							++ColPreplacedRows[ColIdx];
							++ColumnLoad[ColIdx];
							bPlacedResolved = true;
						}
					}

					// 几何兜底：若原车道列越界或未指定列，按 AuthoredWorldLocation 空间近邻重绑至最新 ZoneGraph 车道
					if (!bPlacedResolved && bAllowPreplace && Storage && !Placed.AuthoredWorldLocation.IsNearlyZero())
					{
						FZoneGraphLaneLocation NearestLoc;
						float DistSq = 0.0f;
						const FBox QueryBox = FBox::BuildAABB(Placed.AuthoredWorldLocation, FVector(900.0, 900.0, 400.0));
						if (UE::ZoneGraph::Query::FindNearestLane(*Storage, QueryBox, FZoneGraphTagFilter(), NearestLoc, DistSq)
							&& Storage->Lanes.IsValidIndex(NearestLoc.LaneHandle.Index))
						{
							Plan.bPreplacedOnFixedTrunk = true;
							Plan.AssignedEntryColumnIndex = FMath::Clamp(Placed.LockedLaneColumnIndex, 0, NumCols - 1);
							Plan.AssignedEntryLaneIndex = Anchors[Plan.AssignedEntryColumnIndex].LaneIndex;
							Plan.PreplacedLaneIndex = NearestLoc.LaneHandle.Index;
							Plan.PreplacedDistanceAlongLane = NearestLoc.DistanceAlongLane;
							Plan.LockedDistBackFromStopLineCm = FMath::Max(0.0f, Placed.DistBackFromStopLineCm);
							Plan.PreplacedWorldLocation = NearestLoc.Position;
							const FVector SafeFwd = NearestLoc.Tangent.IsNearlyZero() ? Placed.AuthoredWorldRotation.Vector() : NearestLoc.Tangent.GetSafeNormal();
							const FVector SafeUp = NearestLoc.Up.IsNearlyZero() ? FVector::UpVector : NearestLoc.Up.GetSafeNormal();
							Plan.PreplacedWorldRotation = FRotationMatrix::MakeFromXZ(SafeFwd, SafeUp).Rotator();
							bPlacedResolved = true;
						}
					}

					if (!bPlacedResolved)
					{
						const int32 SafeCol = FMath::Clamp(Placed.LockedLaneColumnIndex, 0, NumCols - 1);
						Plan.AssignedEntryColumnIndex = SafeCol;
						Plan.AssignedEntryLaneIndex = Anchors[SafeCol].LaneIndex;
					}
					continue;
				}

				// 同口若还叠加了后续 Waves 波次车，分配可达列等待运行后按时刻发车
				int32 ChosenCol = 0;
				int32 BestLoad = MAX_int32;
				for (int32 c = 0; c < NumCols; ++c)
				{
					if (RoutingTable.IsLaneReachableToGate(Anchors[c].LaneIndex, Entry.TargetGateIndex) && ColumnLoad[c] < BestLoad)
					{
						BestLoad = ColumnLoad[c];
						ChosenCol = c;
					}
				}
				Plan.AssignedEntryColumnIndex = ChosenCol;
				Plan.AssignedEntryLaneIndex = Anchors[ChosenCol].LaneIndex;
				++ColumnLoad[ChosenCol];
			}
			continue;
		}

		// =========================================================================
		// 首次全路段早高峰排阵（波次自动填充模式）：按每辆车真实长度从停止线前倒推填满所有进口车道，
		// 并为主角通勤车专属预留所在入口道某可达列的「队尾」实景车位（100% 在场景路面上可见）！
		// =========================================================================
		for (const int32 SchedIdx : Bucket.ScheduleIndices)
		{
			PlannedLaneAssignments[SchedIdx] = FScheduledLanePlan();
		}

		const bool bBucketOwnsHero = (Bucket.GateIndex == HeroOriginGateIndex && AllScheduledVehicles.IsValidIndex(HeroScheduleIndex));
		int32 HeroReservedCol = INDEX_NONE;
		float HeroReservedTailSpanCm = 0.0f;
		float HeroVehLen = 480.0f;

		if (bBucketOwnsHero)
		{
			const FTrafficScheduledVehicle& HeroEntry = AllScheduledVehicles[HeroScheduleIndex];
			HeroVehLen = FMath::Max(280.0f, GetVehicleLengthCm(HeroEntry.VehicleTypeIndex));
			HeroReservedTailSpanCm = HeroVehLen + PreplaceInterVehicleGapCm;

			// 为主角挑选一条初始可通往公司目标出口的进口车道列（优先中间/靠右且长度充足的可达列）
			float BestColAvail = -1.0f;
			for (int32 c = 0; c < NumCols; ++c)
			{
				if (RoutingTable.IsLaneReachableToGate(Anchors[c].LaneIndex, HeroEntry.TargetGateIndex)
					&& ColTotalAvailCm[c] > BestColAvail)
				{
					BestColAvail = ColTotalAvailCm[c];
					HeroReservedCol = c;
				}
			}
			if (HeroReservedCol == INDEX_NONE)
			{
				HeroReservedCol = 0;
			}
		}

		// 1. 先按真实车长从停止线前倒推，填满全部进口道社会车（在主角所属列自动留出队尾给主角）
		for (const int32 SchedIdx : Bucket.ScheduleIndices)
		{
			if (bBucketOwnsHero && SchedIdx == HeroScheduleIndex)
			{
				continue;
			}

			const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
			const float VehLen = FMath::Max(280.0f, GetVehicleLengthCm(Entry.VehicleTypeIndex));
			const float HalfLen = VehLen * 0.5f;

			TArray<int32, TInlineAllocator<8>> ReachableCols;
			for (int32 c = 0; c < NumCols; ++c)
			{
				if (RoutingTable.IsLaneReachableToGate(Anchors[c].LaneIndex, Entry.TargetGateIndex))
				{
					ReachableCols.Add(c);
				}
			}
			TArray<int32, TInlineAllocator<8>> CandidateCols;
			if (!ReachableCols.IsEmpty())
			{
				CandidateCols = ReachableCols;
			}
			else
			{
				for (int32 c = 0; c < NumCols; ++c)
				{
					CandidateCols.Add(c);
				}
			}

			auto CanColAcceptSocialPreplace = [&](const int32 ColIdx) -> bool
			{
				if (!bAllowPreplace || ColPreplacedRows[ColIdx] >= MaxRowsPerLane)
				{
					return false;
				}
				const float MinRearLimit = PreplaceTailClearanceFromStartCm
					+ ((ColIdx == HeroReservedCol) ? HeroReservedTailSpanCm : 0.0f);
				const float CenterDist = ColNextFrontDist[ColIdx] - HalfLen;
				return (CenterDist - HalfLen) >= MinRearLimit
					&& (CenterDist + HalfLen) <= ColTotalAvailCm[ColIdx] + 1.0f;
			};

			int32 ChosenCol = INDEX_NONE;
			float BestFrontDist = -1.0f;
			bool bChosenCanPreplace = false;

			// 优先从仍有路面空位且队尾最靠前的可达列中填充（视觉上齐头并进填满所有进口道）
			if (bAllowPreplace)
			{
				for (const int32 ColIdx : CandidateCols)
				{
					if (CanColAcceptSocialPreplace(ColIdx) && ColNextFrontDist[ColIdx] > BestFrontDist)
					{
						BestFrontDist = ColNextFrontDist[ColIdx];
						ChosenCol = ColIdx;
						bChosenCanPreplace = true;
					}
				}
			}

			if (ChosenCol == INDEX_NONE)
			{
				int32 BestLoad = MAX_int32;
				for (const int32 ColIdx : CandidateCols)
				{
					if (ColumnLoad[ColIdx] < BestLoad)
					{
						BestLoad = ColumnLoad[ColIdx];
						ChosenCol = ColIdx;
					}
				}
			}
			if (ChosenCol == INDEX_NONE)
			{
				ChosenCol = 0;
			}

			FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
			Plan.AssignedEntryLaneIndex = Anchors[ChosenCol].LaneIndex;
			Plan.AssignedEntryColumnIndex = ChosenCol;
			++ColumnLoad[ChosenCol];

			if (bChosenCanPreplace && Storage)
			{
				const float CenterDist = ColNextFrontDist[ChosenCol] - HalfLen;
				int32 ResLaneIdx = INDEX_NONE;
				float ResDistInLane = 0.0f;
				FVector ResLoc = FVector::ZeroVector;
				FRotator ResRot = FRotator::ZeroRotator;
				if (ResolvePositionAlongApproachChain(*Storage, Anchors[ChosenCol], CenterDist, ResLaneIdx, ResDistInLane, ResLoc, ResRot))
				{
					Plan.bPreplacedOnFixedTrunk = true;
					Plan.PreplacedLaneIndex = ResLaneIdx;
					Plan.PreplacedDistanceAlongLane = ResDistInLane;
					Plan.LockedDistBackFromStopLineCm = FMath::Max(0.0f, ColTotalAvailCm[ChosenCol] - CenterDist);
					Plan.PreplacedWorldLocation = ResLoc;
					Plan.PreplacedWorldRotation = ResRot;
					ColNextFrontDist[ChosenCol] = CenterDist - HalfLen - PreplaceInterVehicleGapCm;
					++ColPreplacedRows[ChosenCol];
				}
			}
		}

		// 2. 最后将主角通勤车安放在 HeroReservedCol 的路面队尾（紧贴最后一辆社会车后面，100% 停在真实场景路面上）
		if (bBucketOwnsHero)
		{
			const int32 ColIdx = FMath::Clamp(HeroReservedCol, 0, NumCols - 1);
			const float HeroHalfLen = HeroVehLen * 0.5f;
			FScheduledLanePlan& HeroPlan = PlannedLaneAssignments[HeroScheduleIndex];
			HeroPlan.AssignedEntryLaneIndex = Anchors[ColIdx].LaneIndex;
			HeroPlan.AssignedEntryColumnIndex = ColIdx;
			++ColumnLoad[ColIdx];

			if (bAllowPreplace && Storage && ColTotalAvailCm[ColIdx] >= HeroVehLen * 0.8f)
			{
				const float DesiredCenter = ColNextFrontDist[ColIdx] - HeroHalfLen;
				const float SafeMinCenter = FMath::Min(HeroHalfLen + 40.0f, ColTotalAvailCm[ColIdx] * 0.5f);
				const float SafeMaxCenter = FMath::Max(SafeMinCenter, ColTotalAvailCm[ColIdx] - HeroHalfLen);
				const float CenterDist = FMath::Clamp(DesiredCenter, SafeMinCenter, SafeMaxCenter);

				int32 ResLaneIdx = INDEX_NONE;
				float ResDistInLane = 0.0f;
				FVector ResLoc = FVector::ZeroVector;
				FRotator ResRot = FRotator::ZeroRotator;
				if (ResolvePositionAlongApproachChain(*Storage, Anchors[ColIdx], CenterDist, ResLaneIdx, ResDistInLane, ResLoc, ResRot))
				{
					HeroPlan.bPreplacedOnFixedTrunk = true;
					HeroPlan.PreplacedLaneIndex = ResLaneIdx;
					HeroPlan.PreplacedDistanceAlongLane = ResDistInLane;
					HeroPlan.LockedDistBackFromStopLineCm = FMath::Max(0.0f, ColTotalAvailCm[ColIdx] - CenterDist);
					HeroPlan.PreplacedWorldLocation = ResLoc;
					HeroPlan.PreplacedWorldRotation = ResRot;
					ColNextFrontDist[ColIdx] = CenterDist - HeroHalfLen - PreplaceInterVehicleGapCm;
					++ColPreplacedRows[ColIdx];
				}
			}
		}
	}

	// 处理摆放在非入口内部连接路段或出口车道（OriginGateIndex == INDEX_NONE）的显式摆车：
	// 每次路网重建均按几何坐标与同向切线重绑至最新非路口车道，严防跨护栏误吸对向车道
	if (bAllowPreplace && Storage && !InternalExplicitScheduleIndices.IsEmpty())
	{
		for (const int32 SchedIdx : InternalExplicitScheduleIndices)
		{
			if (!AllScheduledVehicles.IsValidIndex(SchedIdx) || !PlannedLaneAssignments.IsValidIndex(SchedIdx))
			{
				continue;
			}
			const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
			if (!CachedExplicitPlacements.IsValidIndex(Entry.ExplicitPlacementIndex))
			{
				continue;
			}
			const FTrafficPlacedVehicleSpec& Placed = CachedExplicitPlacements[Entry.ExplicitPlacementIndex];
			FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];

			const FBox QueryBox = FBox::BuildAABB(Placed.AuthoredWorldLocation, FVector(900.0, 900.0, 400.0));
			const FVector AuthoredFwd = Placed.AuthoredWorldRotation.Vector().GetSafeNormal2D();
			TArray<FZoneGraphLaneHandle> CandidateLanes;
			UE::ZoneGraph::Query::FindOverlappingLanes(*Storage, QueryBox, FZoneGraphTagFilter(), CandidateLanes);

			int32 BestLaneIdx = INDEX_NONE;
			FZoneGraphLaneLocation BestLoc;
			double BestWeightedSq = TNumericLimits<double>::Max();

			for (const FZoneGraphLaneHandle& Handle : CandidateLanes)
			{
				const int32 CandLaneIdx = Handle.Index;
				if (!Storage->Lanes.IsValidIndex(CandLaneIdx) || RoutingTable.IsIntersectionLane(CandLaneIdx))
				{
					continue;
				}
				FZoneGraphLaneLocation CandLoc;
				float CandDistSq = 0.0f;
				if (!UE::ZoneGraph::Query::FindNearestLocationOnLane(*Storage, Handle, Placed.AuthoredWorldLocation, 1200.0f, CandLoc, CandDistSq))
				{
					continue;
				}
				double ScoreSq = static_cast<double>(CandDistSq);
				const FVector CandFwd = CandLoc.Tangent.GetSafeNormal2D();
				if (!AuthoredFwd.IsNearlyZero() && !CandFwd.IsNearlyZero() && FVector::DotProduct(AuthoredFwd, CandFwd) < 0.25)
				{
					// 对向车道施加惩罚，优先锁定原摆放行驶方向
					ScoreSq += 600.0 * 600.0;
				}
				if (ScoreSq < BestWeightedSq)
				{
					BestWeightedSq = ScoreSq;
					BestLaneIdx = CandLaneIdx;
					BestLoc = CandLoc;
				}
			}

			if (BestLaneIdx == INDEX_NONE)
			{
				float DistSq = 0.0f;
				if (UE::ZoneGraph::Query::FindNearestLane(*Storage, QueryBox, FZoneGraphTagFilter(), BestLoc, DistSq)
					&& Storage->Lanes.IsValidIndex(BestLoc.LaneHandle.Index))
				{
					BestLaneIdx = BestLoc.LaneHandle.Index;
				}
			}

			if (BestLaneIdx != INDEX_NONE)
			{
				Plan.bPreplacedOnFixedTrunk = true;
				Plan.AssignedEntryColumnIndex = 0;
				Plan.AssignedEntryLaneIndex = BestLaneIdx;
				Plan.PreplacedLaneIndex = BestLaneIdx;
				Plan.PreplacedDistanceAlongLane = BestLoc.DistanceAlongLane;
				Plan.PreplacedWorldLocation = BestLoc.Position;
				const FVector SafeFwd = BestLoc.Tangent.IsNearlyZero() ? Placed.AuthoredWorldRotation.Vector() : BestLoc.Tangent.GetSafeNormal();
				const FVector SafeUp = BestLoc.Up.IsNearlyZero() ? FVector::UpVector : BestLoc.Up.GetSafeNormal();
				Plan.PreplacedWorldRotation = FRotationMatrix::MakeFromXZ(SafeFwd, SafeUp).Rotator();
			}
		}
	}

	if (bAllowPreplace)
	{
		bHasLockedInitialPreplacement = true;
	}

	EvaluatePreplacedRouteStatuses(Storage, RoutingTable);
}

void FTrafficScheduledDispatchRuntime::EvaluatePreplacedRouteStatuses(
	const FZoneGraphStorage* Storage,
	const FTrafficODRoutingTable& QueryRoutingTable)
{
	if (!QueryRoutingTable.IsBuilt())
	{
		return;
	}

	for (int32 SchedIdx = 0; SchedIdx < AllScheduledVehicles.Num(); ++SchedIdx)
	{
		if (!PlannedLaneAssignments.IsValidIndex(SchedIdx))
		{
			continue;
		}
		FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
		Plan.RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;
		Plan.RouteHintText = FText::GetEmpty();

		if (!Plan.bPreplacedOnFixedTrunk)
		{
			continue;
		}

		const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
		const int32 QueryOriginIdx = QueryRoutingTable.FindGateIndexById(Entry.OriginGateId);
		const int32 QueryTargetIdx = QueryRoutingTable.FindGateIndexById(Entry.TargetGateId);
		const FTrafficResolvedGateBinding* QueryOrigin = QueryRoutingTable.GetResolvedGate(QueryOriginIdx);
		const FTrafficResolvedGateBinding* QueryTarget = QueryRoutingTable.GetResolvedGate(QueryTargetIdx);
		const FText TargetName = QueryTarget ? QueryTarget->DisplayName : FText::FromName(Entry.TargetGateId);

		int32 CheckLaneIdx = Plan.PreplacedLaneIndex;
		float LeftDistOnCheckLaneCm = Plan.LockedDistBackFromStopLineCm;
		if (QueryOrigin && QueryOrigin->EntryLaneAnchors.IsValidIndex(Plan.AssignedEntryColumnIndex))
		{
			const FTrafficGateEntryLaneAnchor& ColAnchor = QueryOrigin->EntryLaneAnchors[Plan.AssignedEntryColumnIndex];
			if (!ColAnchor.ApproachChainLaneIndices.IsEmpty())
			{
				// 沿停止线倒推定位车辆所在精确路段（未拆分单段路直接落本段；红框->过渡->蓝框拆分链自动落入对应分段）
				float RemainingBackCm = FMath::Max(0.0f, Plan.LockedDistBackFromStopLineCm);
				CheckLaneIdx = ColAnchor.ApproachChainLaneIndices.Last();
				LeftDistOnCheckLaneCm = RemainingBackCm;
				for (int32 ChainIdx = ColAnchor.ApproachChainLaneIndices.Num() - 1; ChainIdx >= 0; --ChainIdx)
				{
					const int32 SegLaneIdx = ColAnchor.ApproachChainLaneIndices[ChainIdx];
					const float SegLenCm = QueryRoutingTable.GetCachedLaneLength(SegLaneIdx);
					if (ChainIdx == 0 || RemainingBackCm <= SegLenCm + 1.0f)
					{
						CheckLaneIdx = SegLaneIdx;
						LeftDistOnCheckLaneCm = FMath::Clamp(RemainingBackCm, 0.0f, SegLenCm > 0.0f ? SegLenCm : RemainingBackCm);
						break;
					}
					RemainingBackCm -= SegLenCm;
				}
			}
			else if (ColAnchor.LaneIndex != INDEX_NONE)
			{
				CheckLaneIdx = ColAnchor.LaneIndex;
			}
		}

		if (QueryTargetIdx != INDEX_NONE && CheckLaneIdx != INDEX_NONE)
		{
			const FTrafficLaneChangeAdvice Advice = QueryRoutingTable.EvaluateLaneChangeAdvice(
				CheckLaneIdx, LeftDistOnCheckLaneCm, QueryTargetIdx, Entry.BehaviorTagFlags);
			if (Advice.Feasibility == EODLaneChangeFeasibility::DirectReachable)
			{
				Plan.RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;
				Plan.RouteHintText = FText::GetEmpty();
				continue;
			}
			if (Advice.Feasibility == EODLaneChangeFeasibility::ReachableViaLaneChange)
			{
				Plan.RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;
				const FString DirText = (Advice.RecommendedShiftDir < 0)
					? TEXT("向左")
					: ((Advice.RecommendedShiftDir > 0) ? TEXT("向右") : TEXT("在下游路段"));
				Plan.RouteHintText = FText::Format(
					NSLOCTEXT("TrafficSim", "PreplacedWillLaneChangeHintFmt", "⇄ 将在虚线区自主{0}变道 {1} 次前往 {2}"),
					FText::FromString(DirText),
					FText::AsNumber(static_cast<int32>(Advice.RequiredLaneChanges)),
					TargetName);
				continue;
			}
		}

		const bool bHasOtherLegalTurn = (Storage != nullptr)
			&& HasAnyOutgoingTurnFromLaneOrApproachTail(*Storage, CheckLaneIdx);
		if (bHasOtherLegalTurn)
		{
			Plan.RouteStatus = EPreplacedVehicleRouteStatus::ForcedDetour;
			if (Entry.bIsPlayerHeroVehicle)
			{
				Plan.RouteHintText = FText::Format(
					NSLOCTEXT("TrafficSim", "HeroWillDetourHintFmt", "⚠ 当前车道无法去往 {0}，发车后将偏航导致打卡失败！"),
					TargetName);
			}
			else
			{
				Plan.RouteHintText = FText::Format(
					NSLOCTEXT("TrafficSim", "SocialWillDetourHintFmt", "⚠ 偏离导航：原定去往 {0}，当前车道将被迫绕路（-{1}分）"),
					TargetName,
					FText::AsNumber(CachedDetourPenaltyPerVehicle));
			}
		}
		else
		{
			Plan.RouteStatus = EPreplacedVehicleRouteStatus::BrokenDeadEnd;
			Plan.RouteHintText = NSLOCTEXT("TrafficSim", "PreplacedBrokenDeadEndHint", "✕ 当前车道前方无任何可通行转向（断路受阻）！");
		}
	}

	if (PlannedLaneAssignments.IsValidIndex(HeroScheduleIndex))
	{
		HeroTrackingSnapshot.bWillDetourInCurrentDraft =
			(PlannedLaneAssignments[HeroScheduleIndex].RouteStatus != EPreplacedVehicleRouteStatus::OnRoute);
		if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock)
		{
			RefreshHeroWaitingBriefText();
		}
	}
}

void FTrafficScheduledDispatchRuntime::ConsumePreplacedVehiclesForRunStart(
	const FTrafficODRoutingTable& RoutingTable,
	TArray<FTrafficDispatchSpawnOrder>& OutSpawnOrders)
{
	OutSpawnOrders.Reset();
	if (!HasSchedule() || !RoutingTable.IsBuilt() || !IsFixedTrunkPreplaceEnabled())
	{
		return;
	}

	if (ScheduleDispatchedBits.Num() != AllScheduledVehicles.Num())
	{
		ScheduleDispatchedBits.Init(false, AllScheduledVehicles.Num());
	}

	for (FGateDispatchBucket& Bucket : GateBuckets)
	{
		for (int32 BucketPos = 0; BucketPos < Bucket.ScheduleIndices.Num(); ++BucketPos)
		{
			const int32 SchedIdx = Bucket.ScheduleIndices[BucketPos];
			if (ScheduleDispatchedBits[SchedIdx])
			{
				continue;
			}
			if (!PlannedLaneAssignments.IsValidIndex(SchedIdx) || !PlannedLaneAssignments[SchedIdx].bPreplacedOnFixedTrunk)
			{
				continue;
			}

			const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
			const FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
			const int32 SpawnLaneIdx = (Plan.PreplacedLaneIndex != INDEX_NONE)
				? Plan.PreplacedLaneIndex
				: Plan.AssignedEntryLaneIndex;
			if (SpawnLaneIdx == INDEX_NONE)
			{
				continue;
			}

			FTrafficDispatchSpawnOrder Order;
			Order.ScheduleIndex = SchedIdx;
			Order.VehicleRunId = Entry.VehicleRunId;
			Order.bIsPlayerHeroVehicle = Entry.bIsPlayerHeroVehicle;
			Order.VehicleTypeIndex = Entry.VehicleTypeIndex;
			Order.OriginGateIndex = Entry.OriginGateIndex;
			Order.TargetGateIndex = Entry.TargetGateIndex;
			Order.SpawnLaneIndex = SpawnLaneIdx;
			Order.DesiredTurnMask = RoutingTable.GetNextIntersectionTurnMask(SpawnLaneIdx, Entry.TargetGateIndex);
			Order.bRouteReachable = RoutingTable.IsLaneReachableToGate(SpawnLaneIdx, Entry.TargetGateIndex);
			Order.bUseExplicitSpawnDistance = true;
			Order.ExplicitSpawnDistanceCm = Plan.PreplacedDistanceAlongLane;
			Order.bZeroInitialSpeed = true;
			Order.PaintRandomFraction = Entry.PaintRandomFraction;
			Order.BehaviorTagFlags = Entry.BehaviorTagFlags;
			OutSpawnOrders.Add(Order);

			ScheduleDispatchedBits[SchedIdx] = true;
			Bucket.bHeadDelayedByCongestion = false;
		}

		// 推进 NextCursor 跳过所有已在 t=0 原地起步的路面车
		while (Bucket.NextCursor < Bucket.ScheduleIndices.Num()
			&& ScheduleDispatchedBits[Bucket.ScheduleIndices[Bucket.NextCursor]])
		{
			++Bucket.NextCursor;
		}

		if (Bucket.GateIndex == HeroOriginGateIndex
			&& HeroIndexInGateBucket != INDEX_NONE
			&& HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock)
		{
			if (AllScheduledVehicles.IsValidIndex(HeroScheduleIndex) && ScheduleDispatchedBits[HeroScheduleIndex])
			{
				HeroTrackingSnapshot.QueuePositionInOriginGate = INDEX_NONE;
			}
			else if (Bucket.NextCursor <= HeroIndexInGateBucket)
			{
				HeroTrackingSnapshot.QueuePositionInOriginGate = (HeroIndexInGateBucket - Bucket.NextCursor) + 1;
			}
		}
	}
	// 同样消费摆放在非入口内部连接路段的显式摆车，在 t=0 原地零初速起步
	for (const int32 SchedIdx : InternalExplicitScheduleIndices)
	{
		if (ScheduleDispatchedBits.IsValidIndex(SchedIdx) && ScheduleDispatchedBits[SchedIdx])
		{
			continue;
		}
		if (!PlannedLaneAssignments.IsValidIndex(SchedIdx) || !PlannedLaneAssignments[SchedIdx].bPreplacedOnFixedTrunk)
		{
			continue;
		}
		const FTrafficScheduledVehicle& Entry = AllScheduledVehicles[SchedIdx];
		const FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
		if (Plan.PreplacedLaneIndex == INDEX_NONE)
		{
			continue;
		}

		FTrafficDispatchSpawnOrder Order;
		Order.ScheduleIndex = SchedIdx;
		Order.VehicleRunId = Entry.VehicleRunId;
		Order.bIsPlayerHeroVehicle = Entry.bIsPlayerHeroVehicle;
		Order.VehicleTypeIndex = Entry.VehicleTypeIndex;
		Order.OriginGateIndex = INDEX_NONE;
		Order.TargetGateIndex = Entry.TargetGateIndex;
		Order.SpawnLaneIndex = Plan.PreplacedLaneIndex;
		Order.DesiredTurnMask = RoutingTable.GetNextIntersectionTurnMask(Plan.PreplacedLaneIndex, Entry.TargetGateIndex);
		Order.bRouteReachable = RoutingTable.IsLaneReachableToGate(Plan.PreplacedLaneIndex, Entry.TargetGateIndex);
		Order.bUseExplicitSpawnDistance = true;
		Order.ExplicitSpawnDistanceCm = Plan.PreplacedDistanceAlongLane;
		Order.bZeroInitialSpeed = true;
		Order.PaintRandomFraction = Entry.PaintRandomFraction;
		Order.BehaviorTagFlags = Entry.BehaviorTagFlags;
		OutSpawnOrders.Add(Order);

		if (ScheduleDispatchedBits.IsValidIndex(SchedIdx))
		{
			ScheduleDispatchedBits[SchedIdx] = true;
		}
	}
}

void FTrafficScheduledDispatchRuntime::RefreshDraftReachability(
	const FTrafficODRoutingTable& ActiveRoutingTable,
	const FTrafficODRoutingTable* CandidateDraftRoutingTable,
	const FZoneGraphStorage* OptionalQueryStorage)
{
	DraftReachabilityByGatePair.Reset();
	const FTrafficODRoutingTable& QueryTable = (CandidateDraftRoutingTable && CandidateDraftRoutingTable->IsBuilt())
		? *CandidateDraftRoutingTable
		: ActiveRoutingTable;

	if (!QueryTable.IsBuilt())
	{
		return;
	}

	for (const FGateDispatchBucket& Bucket : GateBuckets)
	{
		const FTrafficResolvedGateBinding* OriginBinding = ActiveRoutingTable.GetResolvedGate(Bucket.GateIndex);
		if (!OriginBinding)
		{
			continue;
		}
		const int32 QueryOriginIdx = QueryTable.FindGateIndexById(OriginBinding->GateId);
		const FTrafficResolvedGateBinding* QueryOriginBinding = QueryTable.GetResolvedGate(QueryOriginIdx);

		TSet<int32> UniqueTargets;
		for (const int32 SchedIdx : Bucket.ScheduleIndices)
		{
			UniqueTargets.Add(AllScheduledVehicles[SchedIdx].TargetGateIndex);
		}

		for (const int32 TargetGateIdx : UniqueTargets)
		{
			const FTrafficResolvedGateBinding* TargetBinding = ActiveRoutingTable.GetResolvedGate(TargetGateIdx);
			bool bReachable = false;
			if (TargetBinding && QueryOriginBinding)
			{
				const int32 QueryTargetIdx = QueryTable.FindGateIndexById(TargetBinding->GateId);
				if (QueryTargetIdx != INDEX_NONE)
				{
					for (const int32 EntryLane : QueryOriginBinding->EntryLaneIndices)
					{
						if (QueryTable.IsLaneReachableToGate(EntryLane, QueryTargetIdx))
						{
							bReachable = true;
							break;
						}
					}
				}
			}
			DraftReachabilityByGatePair.Add(MakeGatePairKey(Bucket.GateIndex, TargetGateIdx), bReachable);
		}
	}

	EvaluatePreplacedRouteStatuses(OptionalQueryStorage, QueryTable);
}

void FTrafficScheduledDispatchRuntime::SyncDetourSummary(const int32 InDetouredSocialCount, const int32 InTotalDetourPenaltyPoints)
{
	HeroTrackingSnapshot.DetouredSocialCount = FMath::Max(0, InDetouredSocialCount);
	HeroTrackingSnapshot.TotalDetourPenaltyPoints = FMath::Max(0, InTotalDetourPenaltyPoints);
}

void FTrafficScheduledDispatchRuntime::SetHeroStagingSlotTransform(const FTransform& SlotTransform)
{
	bHasHeroStagingSlotTransform = true;
	HeroStagingSlotTransform = SlotTransform;
	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock
		|| HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::DelayedAtBlockedGate)
	{
		HeroTrackingSnapshot.WorldLocation = SlotTransform.GetLocation();
		HeroTrackingSnapshot.WorldRotation = SlotTransform.Rotator();
	}
}

void FTrafficScheduledDispatchRuntime::AdvanceFixedStep(
	const float StepDt,
	const FTrafficODRoutingTable& RoutingTable,
	TFunctionRef<bool(int32, int32)> IsLaneClearForSpawn,
	TFunctionRef<int32(int32)> GetLaneQueueCount,
	TArray<FTrafficDispatchSpawnOrder>& OutSpawnOrders,
	TArray<int32>& OutDirtyGateIndices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrafficSim_ScheduledDispatchTick);
	OutSpawnOrders.Reset();
	OutDirtyGateIndices.Reset();

	if (!HasSchedule() || !RoutingTable.IsBuilt() || StepDt < 0.0f)
	{
		return;
	}

	ElapsedSimTime += StepDt;

	// 记录同一固定步长内已经计划发车的车道，防止同口或同车道在单步内重叠生成两辆车
	TSet<int32> ReservedLanesThisStep;

	for (FGateDispatchBucket& Bucket : GateBuckets)
	{
		while (Bucket.NextCursor < Bucket.ScheduleIndices.Num()
			&& ScheduleDispatchedBits.IsValidIndex(Bucket.ScheduleIndices[Bucket.NextCursor])
			&& ScheduleDispatchedBits[Bucket.ScheduleIndices[Bucket.NextCursor]])
		{
			++Bucket.NextCursor;
		}
		if (Bucket.NextCursor >= Bucket.ScheduleIndices.Num())
		{
			continue;
		}

		const int32 SchedIdx = Bucket.ScheduleIndices[Bucket.NextCursor];
		const FTrafficScheduledVehicle& Head = AllScheduledVehicles[SchedIdx];
		if (Head.ScheduledSpawnTime > ElapsedSimTime + KINDA_SMALL_NUMBER)
		{
			continue;
		}

		// 优先使用该车预分配的入口车道，若该道净空不足再按负载均衡选同口其他可达车道
		bool bRouteReachable = false;
		int32 ChosenLane = INDEX_NONE;
		if (PlannedLaneAssignments.IsValidIndex(SchedIdx))
		{
			const int32 PreferredLane = PlannedLaneAssignments[SchedIdx].AssignedEntryLaneIndex;
			if (PreferredLane != INDEX_NONE
				&& !ReservedLanesThisStep.Contains(PreferredLane)
				&& IsLaneClearForSpawn(PreferredLane, Head.VehicleTypeIndex))
			{
				const bool bPreferredReachable = RoutingTable.IsLaneReachableToGate(PreferredLane, Head.TargetGateIndex);
				if (bPreferredReachable)
				{
					ChosenLane = PreferredLane;
					bRouteReachable = true;
				}
			}
		}

		if (ChosenLane == INDEX_NONE)
		{
			ChosenLane = RoutingTable.ChooseSpawnLaneForOriginGate(
				Head.OriginGateIndex,
				Head.TargetGateIndex,
				[&](const int32 LaneIndex) -> bool
				{
					return !ReservedLanesThisStep.Contains(LaneIndex)
						&& IsLaneClearForSpawn(LaneIndex, Head.VehicleTypeIndex);
				},
				GetLaneQueueCount,
				bRouteReachable);
		}

		if (ChosenLane != INDEX_NONE)
		{
			ReservedLanesThisStep.Add(ChosenLane);

			FTrafficDispatchSpawnOrder Order;
			Order.ScheduleIndex = SchedIdx;
			Order.VehicleRunId = Head.VehicleRunId;
			Order.bIsPlayerHeroVehicle = Head.bIsPlayerHeroVehicle;
			Order.VehicleTypeIndex = Head.VehicleTypeIndex;
			Order.OriginGateIndex = Head.OriginGateIndex;
			Order.TargetGateIndex = Head.TargetGateIndex;
			Order.SpawnLaneIndex = ChosenLane;
			Order.DesiredTurnMask = RoutingTable.GetNextIntersectionTurnMask(ChosenLane, Head.TargetGateIndex);
			Order.bRouteReachable = bRouteReachable;
			Order.PaintRandomFraction = Head.PaintRandomFraction;
			Order.BehaviorTagFlags = Head.BehaviorTagFlags;
			OutSpawnOrders.Add(Order);

			if (ScheduleDispatchedBits.IsValidIndex(SchedIdx))
			{
				ScheduleDispatchedBits[SchedIdx] = true;
			}
			++Bucket.NextCursor;
			while (Bucket.NextCursor < Bucket.ScheduleIndices.Num()
				&& ScheduleDispatchedBits.IsValidIndex(Bucket.ScheduleIndices[Bucket.NextCursor])
				&& ScheduleDispatchedBits[Bucket.ScheduleIndices[Bucket.NextCursor]])
			{
				++Bucket.NextCursor;
			}
			Bucket.bHeadDelayedByCongestion = false;
			OutDirtyGateIndices.AddUnique(Bucket.GateIndex);

			// 若本口主角仍在队列中，立即更新其 1-based 排位
			if (Bucket.GateIndex == HeroOriginGateIndex
				&& HeroIndexInGateBucket != INDEX_NONE
				&& HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock)
			{
				if (Bucket.NextCursor <= HeroIndexInGateBucket)
				{
					HeroTrackingSnapshot.QueuePositionInOriginGate = (HeroIndexInGateBucket - Bucket.NextCursor) + 1;
				}
				else
				{
					HeroTrackingSnapshot.QueuePositionInOriginGate = INDEX_NONE;
				}
			}
		}
		else
		{
			if (!Bucket.bHeadDelayedByCongestion)
			{
				Bucket.bHeadDelayedByCongestion = true;
				OutDirtyGateIndices.AddUnique(Bucket.GateIndex);
			}
			if (Head.bIsPlayerHeroVehicle
				&& HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock)
			{
				HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::DelayedAtBlockedGate;
				HeroTrackingSnapshot.SecondsUntilSpawn = 0.0f;
				HeroTrackingSnapshot.QueuePositionInOriginGate = 1;
				RefreshHeroWaitingBriefText();
			}
		}
	}
}

void FTrafficScheduledDispatchRuntime::NotifyVehicleSpawned(
	const int32 VehicleRunId,
	const FName VehID,
	const FMassEntityHandle EntityHandle,
	const int32 SpawnLaneIndex,
	const FTrafficODRoutingTable& RoutingTable)
{
	if (VehicleRunId == INDEX_NONE || VehicleRunId != HeroTrackingSnapshot.VehicleRunId)
	{
		return;
	}

	HeroEntityHandle = EntityHandle;
	HeroTrackingSnapshot.VehID = VehID;
	HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::ActiveOnRoadNetwork;
	HeroTrackingSnapshot.CurrentLaneIndex = SpawnLaneIndex;
	HeroTrackingSnapshot.SecondsUntilSpawn = 0.0f;
	HeroTrackingSnapshot.QueuePositionInOriginGate = INDEX_NONE;

	const uint16 InitHops = RoutingTable.GetMinHopsToGate(SpawnLaneIndex, HeroTrackingSnapshot.TargetGateIndex);
	HeroTrackingSnapshot.InitialHopsToTarget = (InitHops != FTrafficODRoutingTable::UnreachableHops) ? static_cast<int32>(InitHops) : 1;
	HeroTrackingSnapshot.RemainingHopsToTarget = HeroTrackingSnapshot.InitialHopsToTarget;
	HeroTrackingSnapshot.NormalizedRouteProgress = 0.0f;
	RefreshHeroActiveBriefText();
}

void FTrafficScheduledDispatchRuntime::NotifyVehicleFinished(
	const int32 VehicleRunId,
	const ETrafficVehicleFinishReason Reason,
	const FVector& WorldLocation)
{
	if (VehicleRunId == INDEX_NONE || VehicleRunId != HeroTrackingSnapshot.VehicleRunId)
	{
		return;
	}

	if (Reason == ETrafficVehicleFinishReason::ClearedByEditReset)
	{
		return;
	}

	if (!WorldLocation.IsNearlyZero())
	{
		HeroTrackingSnapshot.WorldLocation = WorldLocation;
	}
	HeroTrackingSnapshot.SpeedKmh = 0.0f;
	HeroTrackingSnapshot.bWaitingForSignal = false;

	switch (Reason)
	{
	case ETrafficVehicleFinishReason::ArrivedAtTarget:
		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::ArrivedAtTarget;
		HeroTrackingSnapshot.RemainingHopsToTarget = 0;
		HeroTrackingSnapshot.NormalizedRouteProgress = 1.0f;
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroArrivedBrief", "已抵达 {0}"),
			HeroTrackingSnapshot.TargetGateDisplayName);
		HeroEntityHandle = FMassEntityHandle();
		break;
	case ETrafficVehicleFinishReason::DetouredWrongExit:
		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::DetouredWrongExit;
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroDetouredWrongExitBrief", "偏离导航误入其他出口（原目标：{0}），打卡失败！"),
			HeroTrackingSnapshot.TargetGateDisplayName);
		HeroEntityHandle = FMassEntityHandle();
		break;
	case ETrafficVehicleFinishReason::BlockedByBrokenRoute:
		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::BrokenRoute;
		HeroTrackingSnapshot.LocationBriefText = NSLOCTEXT("TrafficSim", "HeroBrokenBrief", "前方断路受阻！");
		break;
	case ETrafficVehicleFinishReason::DeadlockedStall:
		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::Deadlocked;
		HeroTrackingSnapshot.LocationBriefText = NSLOCTEXT("TrafficSim", "HeroDeadlockBrief", "路口死锁滞留！");
		break;
	case ETrafficVehicleFinishReason::CrashedInConflict:
		HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::Crashed;
		HeroTrackingSnapshot.LocationBriefText = NSLOCTEXT("TrafficSim", "HeroCrashBrief", "发生交叉口碰撞！");
		break;
	default:
		break;
	}
}

void FTrafficScheduledDispatchRuntime::NotifyVehicleCollided(const FName VehID, const FVector& ImpactLocation)
{
	if (VehID == NAME_None || VehID != HeroTrackingSnapshot.VehID)
	{
		return;
	}
	NotifyVehicleFinished(HeroTrackingSnapshot.VehicleRunId, ETrafficVehicleFinishReason::CrashedInConflict, ImpactLocation);
}

bool FTrafficScheduledDispatchRuntime::UpdateHeroTrackingSnapshot(
	const FZoneGraphStorage* Storage,
	const FTrafficODRoutingTable& RoutingTable,
	FMassEntityManager* EntityManager,
	const UTrafficCollisionCrashSubsystem* CrashSubsystem)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrafficHeroTracker_SyncFrame);

	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::NotConfigured)
	{
		return false;
	}

	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::WaitingOnStagingDock
		|| HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::DelayedAtBlockedGate)
	{
		HeroTrackingSnapshot.SecondsUntilSpawn = FMath::Max(0.0f, HeroTrackingSnapshot.ScheduledSpawnTime - ElapsedSimTime);
		if (const int32* BucketIdx = GateIndexToBucketIndex.Find(HeroOriginGateIndex))
		{
			const FGateDispatchBucket& Bucket = GateBuckets[*BucketIdx];
			if (HeroIndexInGateBucket != INDEX_NONE && Bucket.NextCursor <= HeroIndexInGateBucket)
			{
				HeroTrackingSnapshot.QueuePositionInOriginGate = (HeroIndexInGateBucket - Bucket.NextCursor) + 1;
			}
		}
		if (bHasHeroStagingSlotTransform)
		{
			HeroTrackingSnapshot.WorldLocation = HeroStagingSlotTransform.GetLocation();
			HeroTrackingSnapshot.WorldRotation = HeroStagingSlotTransform.Rotator();
		}
		else
		{
			HeroTrackingSnapshot.WorldLocation = ComputeFallbackHeroDockLocation(RoutingTable);
		}
		RefreshHeroWaitingBriefText();
		return true;
	}

	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::Crashed)
	{
		if (CrashSubsystem && HeroEntityHandle.IsValid())
		{
			FVector CrashLoc = FVector::ZeroVector;
			if (CrashSubsystem->GetCrashActorWorldLocation(HeroEntityHandle, CrashLoc))
			{
				HeroTrackingSnapshot.WorldLocation = CrashLoc;
			}
		}
		return true;
	}

	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::ActiveOnRoadNetwork
		&& EntityManager
		&& HeroEntityHandle.IsValid()
		&& EntityManager->IsEntityValid(HeroEntityHandle))
	{
		if (const FTransformFragment* TransformFrag = EntityManager->GetFragmentDataPtr<FTransformFragment>(HeroEntityHandle))
		{
			const FTransform& WorldTM = TransformFrag->GetTransform();
			HeroTrackingSnapshot.WorldLocation = WorldTM.GetLocation();
			HeroTrackingSnapshot.WorldRotation = WorldTM.Rotator();
		}

		if (const FMassVehicleMovementFragment* MoveFrag = EntityManager->GetFragmentDataPtr<FMassVehicleMovementFragment>(HeroEntityHandle))
		{
			if (MoveFrag->bDetachedToCrashActor && CrashSubsystem)
			{
				FVector CrashLoc = FVector::ZeroVector;
				if (CrashSubsystem->GetCrashActorWorldLocation(HeroEntityHandle, CrashLoc))
				{
					HeroTrackingSnapshot.WorldLocation = CrashLoc;
				}
				HeroTrackingSnapshot.LocationState = EHeroVehicleLocationState::Crashed;
				HeroTrackingSnapshot.SpeedKmh = 0.0f;
				HeroTrackingSnapshot.LocationBriefText = NSLOCTEXT("TrafficSim", "HeroCrashBrief", "发生交叉口碰撞！");
				return true;
			}

			HeroTrackingSnapshot.SpeedKmh = FMath::Max(0.0f, MoveFrag->Speed);
			HeroTrackingSnapshot.bWaitingForSignal = MoveFrag->bWaitingForSignal;
			HeroTrackingSnapshot.CurrentSignalWaitSeconds = MoveFrag->SignalWaitTime;

			const int32 CurLane = MoveFrag->LaneLocation.LaneHandle.Index;
			HeroTrackingSnapshot.CurrentLaneIndex = CurLane;
			if (Storage && Storage->Lanes.IsValidIndex(CurLane))
			{
				HeroTrackingSnapshot.CurrentZoneIndex = Storage->Lanes[CurLane].ZoneIndex;
			}

			HeroTrackingSnapshot.bInIntersection = RoutingTable.IsIntersectionLane(CurLane);
			const uint16 RemHops = RoutingTable.GetMinHopsToGate(CurLane, HeroTrackingSnapshot.TargetGateIndex);
			if (RemHops != FTrafficODRoutingTable::UnreachableHops)
			{
				HeroTrackingSnapshot.RemainingHopsToTarget = static_cast<int32>(RemHops);
				HeroTrackingSnapshot.bOnFinalApproachToTarget = (RemHops == 0);

				float LaneFraction = 0.0f;
				if (Storage && Storage->Lanes.IsValidIndex(CurLane))
				{
					float LaneLen = 0.0f;
					if (UE::ZoneGraph::Query::GetLaneLength(*Storage, static_cast<uint32>(CurLane), LaneLen) && LaneLen > KINDA_SMALL_NUMBER)
					{
						LaneFraction = FMath::Clamp(MoveFrag->DistanceAlongLane / LaneLen, 0.0f, 1.0f);
					}
				}
				const int32 TotalSegments = FMath::Max(1, HeroTrackingSnapshot.InitialHopsToTarget + 1);
				const float CompletedHops = static_cast<float>(FMath::Max(0, HeroTrackingSnapshot.InitialHopsToTarget - HeroTrackingSnapshot.RemainingHopsToTarget));
				HeroTrackingSnapshot.NormalizedRouteProgress = FMath::Clamp((CompletedHops + LaneFraction) / static_cast<float>(TotalSegments), 0.0f, 1.0f);
			}
			else
			{
				HeroTrackingSnapshot.bOnFinalApproachToTarget = false;
			}
		}

		RefreshHeroActiveBriefText();
		return true;
	}

	return HeroTrackingSnapshot.HasValidWorldLocation();
}

bool FTrafficScheduledDispatchRuntime::BuildGateSnapshot(
	const int32 GateIndex,
	const FTrafficODRoutingTable& RoutingTable,
	TFunctionRef<FTrafficVehicleDisplayMeta(int32)> ResolveDisplayMeta,
	const int32 MaxUpcomingPreviewCount,
	FTrafficGateDispatchQueueSnapshot& OutSnapshot) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrafficSim_BuildStagingDockSnapshots);

	const int32* BucketIdxPtr = GateIndexToBucketIndex.Find(GateIndex);
	const FTrafficResolvedGateBinding* OriginBinding = RoutingTable.GetResolvedGate(GateIndex);
	if (!BucketIdxPtr || !OriginBinding)
	{
		return false;
	}

	const FGateDispatchBucket& Bucket = GateBuckets[*BucketIdxPtr];
	const int32 TotalInGate = Bucket.ScheduleIndices.Num();
	int32 DispatchedInGate = 0;
	int32 PreplacedRemaining = 0;
	int32 ForcedDetourPreviewCount = 0;
	TArray<int32> RemainingSchedIndices;
	RemainingSchedIndices.Reserve(TotalInGate);

	for (int32 Idx = 0; Idx < TotalInGate; ++Idx)
	{
		const int32 SchedIdx = Bucket.ScheduleIndices[Idx];
		const bool bDispatched = ScheduleDispatchedBits.IsValidIndex(SchedIdx) && ScheduleDispatchedBits[SchedIdx];
		if (bDispatched)
		{
			++DispatchedInGate;
		}
		else
		{
			RemainingSchedIndices.Add(SchedIdx);
			if (PlannedLaneAssignments.IsValidIndex(SchedIdx) && PlannedLaneAssignments[SchedIdx].bPreplacedOnFixedTrunk)
			{
				++PreplacedRemaining;
				if (PlannedLaneAssignments[SchedIdx].RouteStatus == EPreplacedVehicleRouteStatus::ForcedDetour)
				{
					++ForcedDetourPreviewCount;
				}
			}
		}
	}

	OutSnapshot = FTrafficGateDispatchQueueSnapshot();
	OutSnapshot.GateIndex = GateIndex;
	OutSnapshot.GateId = OriginBinding->GateId;
	OutSnapshot.ShortCode = OriginBinding->ShortCode;
	OutSnapshot.DisplayName = OriginBinding->GetFormattedLabel();
	OutSnapshot.AccentColor = OriginBinding->AccentColor;
	OutSnapshot.AnchorLocation = OriginBinding->ResolvedAnchorLocation;
	OutSnapshot.EntryHalfAnchorLocation = OriginBinding->EntryHalfAnchorLocation;
	OutSnapshot.EntryHalfWidthCm = OriginBinding->EntryHalfWidthCm;
	OutSnapshot.InwardDirection = OriginBinding->InwardDirection;
	OutSnapshot.CrossSectionRight = OriginBinding->CrossSectionRight;
	OutSnapshot.RoadSectionWidthCm = OriginBinding->EstimatedSectionWidthCm;
	OutSnapshot.EntryLaneCount = OriginBinding->EntryLaneIndices.Num();
	OutSnapshot.EntryLaneAnchors = OriginBinding->EntryLaneAnchors;
	OutSnapshot.TotalScheduledCount = TotalInGate;
	OutSnapshot.DispatchedCount = DispatchedInGate;
	OutSnapshot.RemainingCount = RemainingSchedIndices.Num();
	OutSnapshot.bHeadDelayedByCongestion = Bucket.bHeadDelayedByCongestion;
	OutSnapshot.bOwnsHeroVehicle = (GateIndex == HeroOriginGateIndex && HeroScheduleIndex != INDEX_NONE);
	OutSnapshot.PreplacedOnRoadCount = PreplacedRemaining;
	OutSnapshot.ForcedDetourPreviewCount = ForcedDetourPreviewCount;

	const int32 HeroPosInRemaining = OutSnapshot.bOwnsHeroVehicle ? RemainingSchedIndices.IndexOfByKey(HeroScheduleIndex) : INDEX_NONE;
	if (HeroPosInRemaining != INDEX_NONE)
	{
		OutSnapshot.HeroQueuePositionInGate = HeroPosInRemaining + 1;
		const FTrafficScheduledVehicle& HeroItem = AllScheduledVehicles[HeroScheduleIndex];
		OutSnapshot.HeroCountdownSeconds = FMath::Max(0.0f, HeroItem.ScheduledSpawnTime - ElapsedSimTime);
	}

	// 1. 填充待发车辆列表（包含全部已预置在路面的车辆 + 后续排班车）
	const int32 UpcomingLimit = FMath::Max(PreplacedRemaining + 4, FMath::Max(1, MaxUpcomingPreviewCount));
	const int32 UpcomingCount = FMath::Min(RemainingSchedIndices.Num(), UpcomingLimit);
	OutSnapshot.UpcomingVehicles.Reserve(UpcomingCount);
	bool bHeroIncludedInUpcoming = false;
	for (int32 Offset = 0; Offset < RemainingSchedIndices.Num(); ++Offset)
	{
		const int32 SchedIdx = RemainingSchedIndices[Offset];
		const bool bIsPreplaced = PlannedLaneAssignments.IsValidIndex(SchedIdx) && PlannedLaneAssignments[SchedIdx].bPreplacedOnFixedTrunk;
		if (!bIsPreplaced && OutSnapshot.UpcomingVehicles.Num() >= UpcomingCount)
		{
			continue;
		}
		FTrafficUpcomingVehicleEntry Upcoming;
		PopulateUpcomingEntry(
			SchedIdx,
			Offset + 1,
			(Offset == 0) && Bucket.bHeadDelayedByCongestion,
			RoutingTable,
			ResolveDisplayMeta,
			Upcoming);
		if (Upcoming.bIsPlayerHeroVehicle)
		{
			bHeroIncludedInUpcoming = true;
		}
		OutSnapshot.UpcomingVehicles.Add(MoveTemp(Upcoming));
	}

	// 若主角属于本口且排在可视队列窗口之后，单独附带其条目，确保主角绝不丢失
	if (OutSnapshot.bOwnsHeroVehicle && HeroPosInRemaining != INDEX_NONE && !bHeroIncludedInUpcoming)
	{
		OutSnapshot.bHasHeroTailPreviewEntry = true;
		PopulateUpcomingEntry(
			HeroScheduleIndex,
			HeroPosInRemaining + 1,
			false,
			RoutingTable,
			ResolveDisplayMeta,
			OutSnapshot.HeroTailPreviewEntry);
	}

	// 2. 聚合编辑态归并阵容（RosterGroups）与目标出口分布（TargetSummaries）
	struct FRosterAccumulator
	{
		FTrafficStagingRosterGroup Group;
		TMap<int32, int32> TargetCounts;
	};
	TMap<int32, FRosterAccumulator> RosterMap; // Key: -1 表示主角独立组，否则为 VehicleTypeIndex
	TMap<int32, FTrafficGateTargetDemandSummary> TargetMap;

	for (int32 Idx = 0; Idx < TotalInGate; ++Idx)
	{
		const int32 SchedIdx = Bucket.ScheduleIndices[Idx];
		const bool bIsRemaining = !(ScheduleDispatchedBits.IsValidIndex(SchedIdx) && ScheduleDispatchedBits[SchedIdx]);
		const FTrafficScheduledVehicle& Item = AllScheduledVehicles[SchedIdx];
		const FTrafficResolvedGateBinding* TargetBinding = RoutingTable.GetResolvedGate(Item.TargetGateIndex);

		// 归并目标出口统计
		FTrafficGateTargetDemandSummary& TargetSummary = TargetMap.FindOrAdd(Item.TargetGateIndex);
		if (TargetSummary.TotalCount == 0)
		{
			TargetSummary.TargetGateId = Item.TargetGateId;
			TargetSummary.TargetDisplayName = TargetBinding ? TargetBinding->DisplayName : FText::FromName(Item.TargetGateId);
			TargetSummary.AccentColor = TargetBinding ? TargetBinding->AccentColor : FLinearColor::White;
			TargetSummary.TargetAnchorLocation = TargetBinding ? TargetBinding->ResolvedAnchorLocation : FVector::ZeroVector;
			const bool* ReachPtr = DraftReachabilityByGatePair.Find(MakeGatePairKey(GateIndex, Item.TargetGateIndex));
			TargetSummary.bReachableInCurrentDraft = ReachPtr ? *ReachPtr : true;
		}
		++TargetSummary.TotalCount;
		if (bIsRemaining)
		{
			++TargetSummary.RemainingCount;
		}
		if (Item.bIsPlayerHeroVehicle)
		{
			TargetSummary.bContainsHeroTarget = true;
		}

		// 归并代表车型组
		const int32 RosterKey = Item.bIsPlayerHeroVehicle ? -1 : Item.VehicleTypeIndex;
		FRosterAccumulator& Acc = RosterMap.FindOrAdd(RosterKey);
		if (Acc.Group.TotalCount == 0)
		{
			const FTrafficVehicleDisplayMeta Meta = ResolveDisplayMeta(Item.VehicleTypeIndex);
			Acc.Group.VehicleTypeIndex = Item.VehicleTypeIndex;
			Acc.Group.bIsHeroGroup = Item.bIsPlayerHeroVehicle;
			Acc.Group.VehicleRole = Item.bIsPlayerHeroVehicle ? ETrafficVehicleRole::PlayerHero : Meta.VehicleRole;
			Acc.Group.VehicleDisplayName = Item.bIsPlayerHeroVehicle
				? (CachedHeroSpec.DisplayName.IsEmpty() ? NSLOCTEXT("TrafficSim", "DefaultHeroTitle", "我的通勤车") : CachedHeroSpec.DisplayName)
				: Meta.DisplayName;
			Acc.Group.BehaviorTooltip = Item.bIsPlayerHeroVehicle
				? FText::Format(
					NSLOCTEXT("TrafficSim", "HeroHoverTipFmt", "主角通勤车 · {0}s 后出发，目标：{1}"),
					FText::AsNumber(FMath::RoundToInt(Item.ScheduledSpawnTime)),
					TargetSummary.TargetDisplayName)
				: Meta.BehaviorTooltip;
			Acc.Group.EarliestSpawnTime = Item.ScheduledSpawnTime;
		}
		else
		{
			Acc.Group.EarliestSpawnTime = FMath::Min(Acc.Group.EarliestSpawnTime, Item.ScheduledSpawnTime);
		}
		++Acc.Group.TotalCount;
		if (bIsRemaining)
		{
			++Acc.Group.RemainingCount;
		}
		Acc.TargetCounts.FindOrAdd(Item.TargetGateIndex) += 1;
	}

	OutSnapshot.RosterGroups.Reserve(RosterMap.Num());
	for (TPair<int32, FRosterAccumulator>& Pair : RosterMap)
	{
		TArray<TPair<int32, int32>> SortedTargets;
		for (const TPair<int32, int32>& TargetPair : Pair.Value.TargetCounts)
		{
			SortedTargets.Add(TargetPair);
		}
		SortedTargets.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B)
		{
			if (A.Value != B.Value)
			{
				return A.Value > B.Value;
			}
			return A.Key < B.Key;
		});
		const int32 DotCount = FMath::Min(3, SortedTargets.Num());
		for (int32 d = 0; d < DotCount; ++d)
		{
			if (const FTrafficResolvedGateBinding* TargetBinding = RoutingTable.GetResolvedGate(SortedTargets[d].Key))
			{
				Pair.Value.Group.TopTargetAccentColors.Add(TargetBinding->AccentColor);
			}
		}
		OutSnapshot.RosterGroups.Add(MoveTemp(Pair.Value.Group));
	}

	// 主角独占首位，其余按总车数降序 -> 车型下标升序
	OutSnapshot.RosterGroups.Sort([](const FTrafficStagingRosterGroup& A, const FTrafficStagingRosterGroup& B)
	{
		if (A.bIsHeroGroup != B.bIsHeroGroup)
		{
			return A.bIsHeroGroup;
		}
		if (A.TotalCount != B.TotalCount)
		{
			return A.TotalCount > B.TotalCount;
		}
		return A.VehicleTypeIndex < B.VehicleTypeIndex;
	});

	OutSnapshot.TargetSummaries.Reserve(TargetMap.Num());
	for (TPair<int32, FTrafficGateTargetDemandSummary>& Pair : TargetMap)
	{
		OutSnapshot.TargetSummaries.Add(MoveTemp(Pair.Value));
	}
	OutSnapshot.TargetSummaries.Sort([](const FTrafficGateTargetDemandSummary& A, const FTrafficGateTargetDemandSummary& B)
	{
		if (A.bContainsHeroTarget != B.bContainsHeroTarget)
		{
			return A.bContainsHeroTarget;
		}
		if (A.TotalCount != B.TotalCount)
		{
			return A.TotalCount > B.TotalCount;
		}
		return A.TargetGateId.LexicalLess(B.TargetGateId);
	});

	return true;
}

void FTrafficScheduledDispatchRuntime::BuildAllActiveGateSnapshots(
	const FTrafficODRoutingTable& RoutingTable,
	TFunctionRef<FTrafficVehicleDisplayMeta(int32)> ResolveDisplayMeta,
	const int32 MaxUpcomingPreviewCount,
	TArray<FTrafficGateDispatchQueueSnapshot>& OutSnapshots) const
{
	OutSnapshots.Reset();
	OutSnapshots.Reserve(GateBuckets.Num());
	for (const FGateDispatchBucket& Bucket : GateBuckets)
	{
		if (Bucket.ScheduleIndices.IsEmpty())
		{
			continue;
		}
		const FTrafficResolvedGateBinding* Binding = RoutingTable.GetResolvedGate(Bucket.GateIndex);
		if (!Binding || !Binding->HasEntryLanes())
		{
			continue;
		}
		FTrafficGateDispatchQueueSnapshot Snapshot;
		if (BuildGateSnapshot(Bucket.GateIndex, RoutingTable, ResolveDisplayMeta, MaxUpcomingPreviewCount, Snapshot))
		{
			OutSnapshots.Add(MoveTemp(Snapshot));
		}
	}

	// 将摆放在出口车道与非入口内部路段上的显式预置车也汇总为独立无路牌快照，确保进入 PIE 编辑态时 1:1 可见
	if (!InternalExplicitScheduleIndices.IsEmpty())
	{
		FTrafficGateDispatchQueueSnapshot InternalSnap;
		InternalSnap.GateIndex = INDEX_NONE;
		InternalSnap.GateId = FName(TEXT("InternalAndExitRoad"));
		InternalSnap.DisplayName = NSLOCTEXT("TrafficSim", "InternalAndExitRoadSnapTitle", "出口与内部路段预置车");

		int32 QueuePos = 1;
		for (const int32 SchedIdx : InternalExplicitScheduleIndices)
		{
			if (!AllScheduledVehicles.IsValidIndex(SchedIdx) || !PlannedLaneAssignments.IsValidIndex(SchedIdx))
			{
				continue;
			}
			const bool bDispatched = ScheduleDispatchedBits.IsValidIndex(SchedIdx) && ScheduleDispatchedBits[SchedIdx];
			if (bDispatched)
			{
				++InternalSnap.DispatchedCount;
				++InternalSnap.TotalScheduledCount;
				continue;
			}
			++InternalSnap.TotalScheduledCount;
			++InternalSnap.RemainingCount;
			if (PlannedLaneAssignments[SchedIdx].bPreplacedOnFixedTrunk)
			{
				++InternalSnap.PreplacedOnRoadCount;
				FTrafficUpcomingVehicleEntry Upcoming;
				PopulateUpcomingEntry(SchedIdx, QueuePos++, false, RoutingTable, ResolveDisplayMeta, Upcoming);
				if (Upcoming.bIsPlayerHeroVehicle)
				{
					InternalSnap.bOwnsHeroVehicle = true;
					InternalSnap.HeroQueuePositionInGate = 1;
				}
				InternalSnap.UpcomingVehicles.Add(MoveTemp(Upcoming));
			}
		}

		if (!InternalSnap.UpcomingVehicles.IsEmpty())
		{
			OutSnapshots.Add(MoveTemp(InternalSnap));
		}
	}
}

void FTrafficScheduledDispatchRuntime::PopulateUpcomingEntry(
	const int32 SchedIdx,
	const int32 QueuePosition1Based,
	const bool bDelayedByCongestion,
	const FTrafficODRoutingTable& RoutingTable,
	TFunctionRef<FTrafficVehicleDisplayMeta(int32)> ResolveDisplayMeta,
	FTrafficUpcomingVehicleEntry& OutEntry) const
{
	const FTrafficScheduledVehicle& Item = AllScheduledVehicles[SchedIdx];
	const FTrafficVehicleDisplayMeta Meta = ResolveDisplayMeta(Item.VehicleTypeIndex);
	const FTrafficResolvedGateBinding* TargetBinding = RoutingTable.GetResolvedGate(Item.TargetGateIndex);

	OutEntry = FTrafficUpcomingVehicleEntry();
	OutEntry.VehicleRunId = Item.VehicleRunId;
	OutEntry.bIsPlayerHeroVehicle = Item.bIsPlayerHeroVehicle;
	OutEntry.VehicleTypeIndex = Item.VehicleTypeIndex;
	OutEntry.VehicleRole = Item.bIsPlayerHeroVehicle ? ETrafficVehicleRole::PlayerHero : Meta.VehicleRole;
	OutEntry.VehicleDisplayName = Item.bIsPlayerHeroVehicle
		? (CachedHeroSpec.DisplayName.IsEmpty() ? NSLOCTEXT("TrafficSim", "DefaultHeroTitle", "我的通勤车") : CachedHeroSpec.DisplayName)
		: Meta.DisplayName;
	OutEntry.OriginGateId = Item.OriginGateId;
	OutEntry.TargetGateId = Item.TargetGateId;
	OutEntry.TargetGateDisplayName = TargetBinding ? TargetBinding->GetFormattedLabel() : FText::FromName(Item.TargetGateId);
	OutEntry.TargetAccentColor = TargetBinding ? TargetBinding->AccentColor : FLinearColor::White;
	OutEntry.ScheduledSpawnTime = Item.ScheduledSpawnTime;
	OutEntry.SecondsUntilSpawn = FMath::Max(0.0f, Item.ScheduledSpawnTime - ElapsedSimTime);
	OutEntry.QueuePositionInGate = QueuePosition1Based;
	OutEntry.bDelayedByCongestion = bDelayedByCongestion;
	OutEntry.PaintRandomFraction = Item.PaintRandomFraction;
	OutEntry.BehaviorTagFlags = Item.BehaviorTagFlags;

	if (PlannedLaneAssignments.IsValidIndex(SchedIdx))
	{
		const FScheduledLanePlan& Plan = PlannedLaneAssignments[SchedIdx];
		OutEntry.bPreplacedOnFixedTrunk = Plan.bPreplacedOnFixedTrunk;
		OutEntry.AssignedEntryLaneIndex = Plan.AssignedEntryLaneIndex;
		OutEntry.AssignedEntryColumnIndex = Plan.AssignedEntryColumnIndex;
		OutEntry.PreplacedLaneIndex = Plan.PreplacedLaneIndex;
		OutEntry.PreplacedDistanceAlongLane = Plan.PreplacedDistanceAlongLane;
		OutEntry.PreplacedWorldLocation = Plan.PreplacedWorldLocation;
		OutEntry.PreplacedWorldRotation = Plan.PreplacedWorldRotation;
		OutEntry.PreplacedRouteStatus = Plan.RouteStatus;
		OutEntry.PreplacedRouteHintText = Plan.RouteHintText;
	}
}

void FTrafficScheduledDispatchRuntime::RefreshHeroWaitingBriefText()
{
	if (HeroTrackingSnapshot.LocationState == EHeroVehicleLocationState::DelayedAtBlockedGate)
	{
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroBlockedGateBrief", "{0} 入口拥堵，无法进场！"),
			HeroTrackingSnapshot.OriginGateDisplayName);
		return;
	}

	if (PlannedLaneAssignments.IsValidIndex(HeroScheduleIndex) && PlannedLaneAssignments[HeroScheduleIndex].bPreplacedOnFixedTrunk)
	{
		const FScheduledLanePlan& HeroPlan = PlannedLaneAssignments[HeroScheduleIndex];
		if (HeroPlan.RouteStatus == EPreplacedVehicleRouteStatus::ForcedDetour)
		{
			HeroTrackingSnapshot.LocationBriefText = FText::Format(
				NSLOCTEXT("TrafficSim", "HeroPreplacedDetourBrief", "⚠ 第{0}道已偏离公司出口({1})，开跑将失败！"),
				FText::AsNumber(HeroPlan.AssignedEntryColumnIndex + 1),
				HeroTrackingSnapshot.TargetGateDisplayName);
			return;
		}
		if (HeroPlan.RouteStatus == EPreplacedVehicleRouteStatus::BrokenDeadEnd)
		{
			HeroTrackingSnapshot.LocationBriefText = FText::Format(
				NSLOCTEXT("TrafficSim", "HeroPreplacedDeadEndBrief", "✕ 第{0}道前方断路，无法驶出路口！"),
				FText::AsNumber(HeroPlan.AssignedEntryColumnIndex + 1));
			return;
		}
		if (!HeroPlan.RouteHintText.IsEmpty())
		{
			HeroTrackingSnapshot.LocationBriefText = FText::Format(
				NSLOCTEXT("TrafficSim", "HeroPreplacedLaneChangeBrief", "{0} · 第{1}道待发 · {2}"),
				HeroTrackingSnapshot.OriginGateDisplayName,
				FText::AsNumber(HeroPlan.AssignedEntryColumnIndex + 1),
				HeroPlan.RouteHintText);
			return;
		}
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroPreplacedOnRoadBrief", "{0} · 第{1}道队尾待发"),
			HeroTrackingSnapshot.OriginGateDisplayName,
			FText::AsNumber(HeroPlan.AssignedEntryColumnIndex + 1));
		return;
	}

	const int32 SecInt = FMath::CeilToInt(HeroTrackingSnapshot.SecondsUntilSpawn);
	const int32 LaneColDisplay = PlannedLaneAssignments.IsValidIndex(HeroScheduleIndex)
		? (PlannedLaneAssignments[HeroScheduleIndex].AssignedEntryColumnIndex + 1)
		: 1;
	HeroTrackingSnapshot.LocationBriefText = FText::Format(
		NSLOCTEXT("TrafficSim", "HeroWaitingBrief", "{0} 第{1}道 · 排#{2} · {3}s 后出发"),
		HeroTrackingSnapshot.OriginGateDisplayName,
		FText::AsNumber(LaneColDisplay),
		FText::AsNumber(FMath::Max(1, HeroTrackingSnapshot.QueuePositionInOriginGate)),
		FText::AsNumber(SecInt));
}

void FTrafficScheduledDispatchRuntime::RefreshHeroActiveBriefText()
{
	if (HeroTrackingSnapshot.bOnFinalApproachToTarget)
	{
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroFinalApproachBrief", "冲向 {0}！"),
			HeroTrackingSnapshot.TargetGateDisplayName);
	}
	else if (HeroTrackingSnapshot.bWaitingForSignal)
	{
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroWaitingLightBrief", "等待红灯 · {0}s"),
			FText::AsNumber(FMath::FloorToInt(HeroTrackingSnapshot.CurrentSignalWaitSeconds)));
	}
	else if (HeroTrackingSnapshot.bInIntersection)
	{
		HeroTrackingSnapshot.LocationBriefText = NSLOCTEXT("TrafficSim", "HeroInIntersectionBrief", "正在通过路口");
	}
	else
	{
		HeroTrackingSnapshot.LocationBriefText = FText::Format(
			NSLOCTEXT("TrafficSim", "HeroMovingBrief", "行驶中 · {0} km/h → {1}"),
			FText::AsNumber(FMath::RoundToInt(HeroTrackingSnapshot.SpeedKmh)),
			HeroTrackingSnapshot.TargetGateDisplayName);
	}
}

FVector FTrafficScheduledDispatchRuntime::ComputeFallbackHeroDockLocation(const FTrafficODRoutingTable& RoutingTable) const
{
	if (const FTrafficResolvedGateBinding* Origin = RoutingTable.GetResolvedGate(HeroOriginGateIndex))
	{
		const FVector Outward = -Origin->InwardDirection.GetSafeNormal2D();
		return Origin->ResolvedAnchorLocation + Outward * 450.0f;
	}
	return FVector::ZeroVector;
}
