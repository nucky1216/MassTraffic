#include "TrafficLightSubsystem.h"
#include "RoadChannelizationSplitter.h"
#include "TrafficSimSubsystem.h"
#include "EngineUtils.h"
#include "Misc/ScopeLock.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphRenderingUtilities.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "MassEntitySubsystem.h"
#include "MassSimulationSubsystem.h"
#include "CrossPhaseSetProcessor.h"
#include "MassExecutor.h"
#include "MassActorSubsystem.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficLightFragment.h"

static TAutoConsoleVariable<int32> CVarTrafficSignalSubsystemFallbackTick(
	TEXT("TrafficSim.Signal.EnableSubsystemFallbackTick"),
	1,
	TEXT("在无 TrafficLightGenerator 或无 Mass 信号实体时，是否允许 UTrafficLightSubsystem 按需驱动已应用路口的周期运行 (1=启用, 0=关闭)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSignalEnableSnapshotLookup(
	TEXT("TrafficSim.Signal.EnableSnapshotLookup"),
	1,
	TEXT("是否启用基于扁平数组的 O(1) 信号快照查询 (1=启用, 0=回退到 TMap 查询)"),
	ECVF_Default);

namespace
{
	int32 ResolveIntersectionLaneTurnMask(
		const FZoneGraphStorage& Storage,
		const FIntersectionData& LocalIntersection,
		const int32 LaneIdx)
	{
		if (!Storage.Lanes.IsValidIndex(LaneIdx))
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		if (Lane.StartEntryId == Lane.EndEntryId)
		{
			return static_cast<int32>(EZoneLaneTurnFlags::TurnAround);
		}

		const int32 SingleSlotMask = TrafficSignalUtils::SlotTypeToTurnFlags(Lane.TurnType);
		if (SingleSlotMask != 0 && FMath::CountBits(static_cast<uint32>(SingleSlotMask)) == 1)
		{
			return SingleSlotMask;
		}

		if (LocalIntersection.Sides.IsValidIndex(Lane.StartEntryId))
		{
			int32 MappedMask = 0;
			const FSide& Side = LocalIntersection.Sides[Lane.StartEntryId];
			for (auto It = Side.TurnTypeToLanes.CreateConstIterator(); It; ++It)
			{
				if (It.Value() == LaneIdx)
				{
					MappedMask |= TrafficSignalUtils::TurnTypeToTurnFlags(It.Key());
				}
			}
			if (MappedMask != 0)
			{
				return MappedMask;
			}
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
					return static_cast<int32>(EZoneLaneTurnFlags::Straight);
				}
				const FVector LeftAxis = FVector::CrossProduct(StartFwd, StartUp);
				return (FVector::DotProduct(LeftAxis, DirToDest) > 0.0f)
					? static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)
					: static_cast<int32>(EZoneLaneTurnFlags::RightTurn);
			}
		}

		return SingleSlotMask != 0 ? SingleSlotMask : static_cast<int32>(EZoneLaneTurnFlags::Straight);
	}

	bool DoLanesGeometricallyConflict(
		const FZoneGraphStorage& Storage,
		const int32 LaneIdxA,
		const int32 LaneIdxB,
		FVector& OutIntersectionPoint)
	{
		if (!Storage.Lanes.IsValidIndex(LaneIdxA) || !Storage.Lanes.IsValidIndex(LaneIdxB) || LaneIdxA == LaneIdxB)
		{
			return false;
		}
		const FZoneLaneData& LaneA = Storage.Lanes[LaneIdxA];
		const FZoneLaneData& LaneB = Storage.Lanes[LaneIdxB];
		if (LaneA.StartEntryId == LaneB.StartEntryId)
		{
			return false;
		}
		const int32 CountA = LaneA.PointsEnd - LaneA.PointsBegin;
		const int32 CountB = LaneB.PointsEnd - LaneB.PointsBegin;
		if (CountA < 2 || CountB < 2
			|| !Storage.LanePoints.IsValidIndex(LaneA.PointsEnd - 1)
			|| !Storage.LanePoints.IsValidIndex(LaneB.PointsEnd - 1))
		{
			return false;
		}

		const FVector StartA = Storage.LanePoints[LaneA.PointsBegin];
		const FVector EndA = Storage.LanePoints[LaneA.PointsEnd - 1];
		const FVector StartB = Storage.LanePoints[LaneB.PointsBegin];
		const FVector EndB = Storage.LanePoints[LaneB.PointsEnd - 1];

		// 1. 二维折线内部求交（排除靠近起点 10cm 内的无效端点贴合）
		for (int32 ia = LaneA.PointsBegin; ia < LaneA.PointsEnd - 1; ++ia)
		{
			const FVector P0 = Storage.LanePoints[ia];
			const FVector P1 = Storage.LanePoints[ia + 1];
			const FVector P0_2D(P0.X, P0.Y, 0.0);
			const FVector P1_2D(P1.X, P1.Y, 0.0);
			for (int32 ib = LaneB.PointsBegin; ib < LaneB.PointsEnd - 1; ++ib)
			{
				const FVector Q0 = Storage.LanePoints[ib];
				const FVector Q1 = Storage.LanePoints[ib + 1];
				const FVector Q0_2D(Q0.X, Q0.Y, 0.0);
				const FVector Q1_2D(Q1.X, Q1.Y, 0.0);
				FVector Hit2D = FVector::ZeroVector;
				if (FMath::SegmentIntersection2D(P0_2D, P1_2D, Q0_2D, Q1_2D, Hit2D))
				{
					const double AvgZ = (P0.Z + P1.Z + Q0.Z + Q1.Z) * 0.25;
					const FVector Candidate(Hit2D.X, Hit2D.Y, AvgZ);
					if (FVector::DistSquared2D(Candidate, StartA) > FMath::Square(10.0)
						&& FVector::DistSquared2D(Candidate, StartB) > FMath::Square(10.0))
					{
						OutIntersectionPoint = Candidate;
						return true;
					}
				}
			}
		}

		// 2. 同出口道合流冲突检测（两条不同进口边汇入同一出口槽位/近距离终点）
		if (LaneA.EndEntryId == LaneB.EndEntryId)
		{
			bool bSharedOutgoingDest = false;
			for (int32 LinkA = LaneA.LinksBegin; LinkA < LaneA.LinksEnd; ++LinkA)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkA) || Storage.LaneLinks[LinkA].Type != EZoneLaneLinkType::Outgoing)
				{
					continue;
				}
				const int32 DestA = Storage.LaneLinks[LinkA].DestLaneIndex;
				for (int32 LinkB = LaneB.LinksBegin; LinkB < LaneB.LinksEnd; ++LinkB)
				{
					if (Storage.LaneLinks.IsValidIndex(LinkB)
						&& Storage.LaneLinks[LinkB].Type == EZoneLaneLinkType::Outgoing
						&& Storage.LaneLinks[LinkB].DestLaneIndex == DestA)
					{
						bSharedOutgoingDest = true;
						break;
					}
				}
				if (bSharedOutgoingDest)
				{
					break;
				}
			}

			if (bSharedOutgoingDest || FVector::DistSquared2D(EndA, EndB) < FMath::Square(90.0))
			{
				OutIntersectionPoint = (EndA + EndB) * 0.5;
				return true;
			}
		}

		return false;
	}
}

void UTrafficLightSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	UE_LOG(LogTrafficLight, Log, TEXT("TrafficLightSubsystem Initialized"));

	if(GetWorld()->IsGameWorld())
	{
		//BeginPlayʱ��ȡZoneGraphData
		FWorldDelegates::OnWorldInitializedActors.AddUObject(this, &UTrafficLightSubsystem::HandleRunWorldInitialized);
		if (UMassSimulationSubsystem* Simulation = Collection.InitializeDependency<UMassSimulationSubsystem>())
		{
			MassFrameEndHandle = Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd)
				.AddUObject(this, &UTrafficLightSubsystem::HandleMassFrameEnd);
		}
	}

	
	//if (GetWorld()->IsEditorWorld())
	//{
	//	//Editor only
	//	FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &UTrafficLightSubsystem::HandleEditorWorldInitialized);
	//}
}

void UTrafficLightSubsystem::Deinitialize()
{
	if (GetWorld())
	{
		if (UMassSimulationSubsystem* Simulation = GetWorld()->GetSubsystem<UMassSimulationSubsystem>())
		{
			Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd).Remove(MassFrameEndHandle);
		}
	}
	MassFrameEndHandle.Reset();
	LaneSignalSnapshots.Empty();
	ZoneClearanceStates.Empty();
	PendingSignalPlanUpdates.Empty();
	ActiveSignalPlans.Empty();
	ActiveSignalPlanRevisions.Empty();
	PreviewLampOverrides.Empty();
	SubsystemDrivenZones.Empty();
	LastSubsystemRuntimeStates.Empty();
	ZoneEntityHandleMap.Empty();
	FWorldDelegates::OnWorldInitializedActors.RemoveAll(this);
	Super::Deinitialize();
}

TStatId UTrafficLightSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UTrafficLightSubsystem, STATGROUP_Tickables);
}

void UTrafficLightSubsystem::MarkProcessorTickedThisFrame()
{
	LastProcessorTickFrame = GFrameCounter;
}

void UTrafficLightSubsystem::Tick(const float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (CVarTrafficSignalSubsystemFallbackTick.GetValueOnGameThread() == 0
		|| SubsystemDrivenZones.IsEmpty()
		|| !IsInGameThread())
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsPaused())
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficLightSubsystem_Tick);

	if (LastProcessorTickFrame == GFrameCounter)
	{
		return;
	}

	AdvanceSignalSimTime(DeltaTime);
	EvaluateSubsystemDrivenZonesAtCurrentTime();
}

void UTrafficLightSubsystem::EvaluateSubsystemDrivenZonesAtCurrentTime()
{
	if (SubsystemDrivenZones.IsEmpty() || !IsInGameThread())
	{
		return;
	}

	UWorld* World = GetWorld();
	const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage();
	if (!Storage)
	{
		return;
	}

	UMassEntitySubsystem* MassEntities = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	const FMassEntityManager* EntityManager = MassEntities ? &MassEntities->GetEntityManager() : nullptr;

	for (const int32 ZoneIndex : SubsystemDrivenZones)
	{
		// 若该路口已存在激活的 Mass 信号实体且交由 CountingProcessor 驱动，则跳过兜底重复计算
		if (EntityManager)
		{
			if (const FMassEntityHandle* Handle = ZoneEntityHandleMap.Find(ZoneIndex))
			{
				if (EntityManager->IsEntityValid(*Handle) && EntityManager->IsEntityActive(*Handle))
				{
					continue;
				}
			}
		}

		const FIntersectionSignalPlan* Plan = ActiveSignalPlans.Find(ZoneIndex);
		if (!Plan)
		{
			continue;
		}
		if (!IntersectionDatas.Contains(ZoneIndex) && !EnsureLazyIntersectionDataForZone(ZoneIndex))
		{
			continue;
		}

		TArray<FResolvedSignalPhase> Resolved;
		if (!ResolvePhaseOpenLanes(*Storage, *Plan, Resolved))
		{
			continue;
		}

		FIntersectionSignalRuntimeState RuntimeState;
		TArray<int32> OpenLanes;
		if (!EvaluateSignalPlanAtTime(*Plan, Resolved, SignalSimTimeSeconds, RuntimeState, OpenLanes))
		{
			continue;
		}

		const FIntersectionSignalRuntimeState* PrevState = LastSubsystemRuntimeStates.Find(ZoneIndex);
		const bool bPhaseChanged = (PrevState == nullptr)
			|| !PrevState->bValid
			|| PrevState->ActivePhaseIndex != RuntimeState.ActivePhaseIndex
			|| PrevState->bInClearance != RuntimeState.bInClearance;
		const int32 PrevCeilSec = (PrevState && PrevState->bValid) ? FMath::CeilToInt(PrevState->RemainingSeconds) : INDEX_NONE;
		const int32 CurCeilSec = RuntimeState.bValid ? FMath::CeilToInt(RuntimeState.RemainingSeconds) : INDEX_NONE;

		LastSubsystemRuntimeStates.Add(ZoneIndex, RuntimeState);
		if (bPhaseChanged)
		{
			SetPhaseLanesOpenedWithState(ZoneIndex, OpenLanes, RuntimeState.bInClearance);
			NotifyIntersectionSignalStateChanged(ZoneIndex);
		}
		else if (PrevCeilSec != CurCeilSec)
		{
			OnSignalCountdownSecondChanged.Broadcast(ZoneIndex);
		}
	}
}

void UTrafficLightSubsystem::HandleRunWorldInitialized(const UWorld::FActorsInitializedParams& Params)
{
	if (Params.World != GetWorld())
	{
		return;
	}
	GetZoneGraphaData();
	UE_LOG(LogTrafficLight, Log, TEXT("TrafficLightSubsystem World Initialized"));
}

void UTrafficLightSubsystem::HandleEditorWorldInitialized(UWorld* InWorld, const UWorld::InitializationValues IVS)
{
	GetZoneGraphaData();
	UE_LOG(LogTrafficLight, Log, TEXT("TrafficLightSubsystem Editor World Initialized"));
}

void UTrafficLightSubsystem::GetZoneGraphaData()
{
	TrafficSimSubsystem = UWorld::GetSubsystem<UTrafficSimSubsystem>(GetWorld());
	if(!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TrafficSimSubsystem is not initialized! Cannot get ZoneGraphData."));
		return;
	}
	ZoneGraphStorage = TrafficSimSubsystem->ZoneGraphStorage;
	if(!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot get ZoneGraphData."));
		return;
	}
}

void UTrafficLightSubsystem::BuildIntersectionsData(FZoneGraphTagFilter IntersectionTag)
{
	IntersectionTagFilter = IntersectionTag;
	CrossEntityHandleMap.Empty();
	ZoneEntityHandleMap.Empty();


	GetZoneGraphaData();
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot build intersections data."));
		return;
	}
	IntersectionDatas.Empty(); // Clear previous data
	ZoneClearanceStates.Empty();

	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));

	int32 ZoneNum= ZoneGraphStorage->Zones.Num();
	for(int32 i = 0; i < ZoneNum; ++i)
	{
		const FZoneData& ZoneData = ZoneGraphStorage->Zones[i];
		if (TransitionTag.IsValid() && ZoneData.Tags.Contains(TransitionTag))
		{
			continue;
		}
		// Check if the zone is an intersection
		if (IntersectionTag.Pass(ZoneData.Tags))
		{
			FIntersectionData IntersectionData;
						
			UE_LOG(LogTrafficLight, Log, TEXT("Zone %d has lane num: %d "), i,ZoneData.GetLaneCount());
			
			for(int32 laneIndex=ZoneData.LanesBegin; laneIndex < ZoneData.LanesEnd; ++laneIndex)
			{
				IntersectionData.SideAddLane(ZoneGraphStorage,laneIndex);
			}
			IntersectionData.SideSortLanes(ZoneGraphStorage);
			IntersectionDatas.Add(i,IntersectionData);
		}
			
	}
	RebuildSignalSnapshotTable(ZoneGraphStorage);

	//Debug
	for (auto Pair : IntersectionDatas)
	{
		UE_LOG(LogTrafficLight, Log, TEXT("Intersection %d has %d sides"), Pair.Key, Pair.Value.Sides.Num());
		for(auto side: Pair.Value.Sides)
		{
			UE_LOG(LogTrafficLight, Log, TEXT("  Side has %d lanes with aloneSide:%d"), side.Lanes.Num(), side.bIsAloneSide);
			TArray<ETurnType> TurnTypes;
			side.TurnTypeToLanes.GetKeys(TurnTypes);
			for(auto type:TurnTypes)
			{

				FColor Color = FColor::Red;

				if (side.bIsAloneSide)
						Color = FColor::Black;
				DrawDebugDirectionalArrow(GetWorld(), side.SlotPoitions[0], side.SlotPoitions[0] + side.SideDirection * 500.f,
						150, Color, false, 10.0f, 0, 5.0f);
				

				FString TurnTypeStr = UEnum::GetValueAsString(type);
				TArray<int32> Lanes;
				side.TurnTypeToLanes.MultiFind(type, Lanes);
				UE_LOG(LogTrafficLight, Log, TEXT("    Turn Type: %s"), *TurnTypeStr);
				for(auto lane:Lanes)
				{
					UE_LOG(LogTrafficLight, Log, TEXT("------LaneIndex: %d"), lane);
				}
			}
		}
	}
	

}

void UTrafficLightSubsystem::LookUpIntersection(int32 ZoneIndex)
{
	FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex);
	if(!IntersectionData)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("No intersection data found for ZoneIndex: %d"), ZoneIndex);
		return;
	}
	// Process the intersection data as needed
	for (int32 i=0;i<IntersectionData->Sides.Num();i++)
	{
		const FSide& side = IntersectionData->Sides[i];
		UE_LOG(LogTrafficLight, Log, TEXT("Side %d has %d lanes with aloneSide:%d"), i, side.Lanes.Num(),side.bIsAloneSide);
		TArray<ETurnType> TurnTypes;
		side.TurnTypeToLanes.GetKeys(TurnTypes);;

		for(auto type:TurnTypes)
		{
			FString TurnTypeStr = UEnum::GetValueAsString(type);
			TArray<int32> Lanes;
			side.TurnTypeToLanes.MultiFind(type, Lanes);
			UE_LOG(LogTrafficLight, Log, TEXT("  Turn Type: %s"), *TurnTypeStr);
			for(auto lane:Lanes)
			{
				UE_LOG(LogTrafficLight, Log, TEXT("------LaneIndex: %d"), lane);
			}
		}
	}
}

void UTrafficLightSubsystem::DebugDrawState(int32 ZoneIndex,float DebugTime)
{
	FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex);
	if(!IntersectionData)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("No intersection data found for ZoneIndex: %d"), ZoneIndex);
		return;
	}
	TArray<int32> OpenLanes = IntersectionData->GetOpenLaneIndex();
	for(auto laneIndex:OpenLanes)
	{
		int32 PointBegin = ZoneGraphStorage->Lanes[laneIndex].PointsBegin;
		int32 PointEnd = ZoneGraphStorage->Lanes[laneIndex].PointsEnd;
		int32 PointMid = (PointBegin + PointEnd) / 2;
		PointEnd--;
		DrawDebugLine(GetWorld(), ZoneGraphStorage->LanePoints[PointBegin]+FVector(0,0,30), ZoneGraphStorage->LanePoints[PointMid] + FVector(0, 0, 30), FColor::Green, false, DebugTime);
		DrawDebugLine(GetWorld(), ZoneGraphStorage->LanePoints[PointMid] + FVector(0, 0, 30), ZoneGraphStorage->LanePoints[PointEnd] + FVector(0, 0, 30), FColor::Green, false, DebugTime);
	}
}

void UTrafficLightSubsystem::SetOpenLanes(int32 ZoneIndex, int32 SideIndex, ETurnType TurnType, bool Reset)
{
	FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex);
	if(!IntersectionData)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("No intersection data found for ZoneIndex: %d"), ZoneIndex);
		return;
	}
	
	IntersectionData->SetSideOpenLanes(SideIndex, TurnType, Reset);
	ZoneClearanceStates.Add(ZoneIndex, false);
	UpdateZoneSignalSnapshot(ZoneIndex, false);
}

void UTrafficLightSubsystem::QueryLaneOpenState(int32 LaneIndex, bool& OpenState, bool& IntersectionLane)
{
	IntersectionLane = false;
	OpenState = true;

	if (LaneIndex < 0)
	{
		UE_LOG(LogTrafficLight, VeryVerbose, TEXT("Invalid LaneIndex %d! Cannot query lane open state."), LaneIndex);
		return;
	}

	if (CVarTrafficSignalEnableSnapshotLookup.GetValueOnAnyThread() != 0 && LaneSignalSnapshots.IsValidIndex(LaneIndex))
	{
		const ELaneSignalState SnapshotState = LaneSignalSnapshots[LaneIndex];
		IntersectionLane = (SnapshotState != ELaneSignalState::Uncontrolled);
		OpenState = (SnapshotState == ELaneSignalState::Uncontrolled || SnapshotState == ELaneSignalState::Green);
		return;
	}

	const FZoneGraphStorage* ActiveStorage = ResolveActiveZoneGraphStorage();
	if(!ActiveStorage)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot query lane open state."));
		return ;
	}
	if (!ActiveStorage->Lanes.IsValidIndex(LaneIndex))
	{
		return;
	}
	const FZoneLaneData& LaneData = ActiveStorage->Lanes[LaneIndex];

	const bool bHasTagFilter =
		IntersectionTagFilter.AnyTags != FZoneGraphTagMask::None
		|| IntersectionTagFilter.AllTags != FZoneGraphTagMask::None
		|| IntersectionTagFilter.NotTags != FZoneGraphTagMask::None;
	if (bHasTagFilter)
	{
		if (!IntersectionTagFilter.Pass(LaneData.Tags))
		{
			return;
		}
	}
	else if (!IntersectionDatas.Contains(LaneData.ZoneIndex))
	{
		// 无 Generator 关卡未设置 IntersectionTagFilter 时，只放行已登记为路口的 Zone，普通路段直接视作非路口通行
		return;
	}
	IntersectionLane = true;

	int32 ZoneIndex = LaneData.ZoneIndex;
	FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex);
	if (!IntersectionData)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("No intersection data found for ZoneIndex: %d"), ZoneIndex);
		return;
	}
	OpenState = IntersectionData->OpenLanes.FindRef(LaneIndex);

	return;
}

TArray<FZoneLaneSlotType> GetTurnTypesByName(FName TurnTypes)
{
	TArray<FZoneLaneSlotType> TurnTypeArr;
	FString StrTurnType = TurnTypes.ToString();
	if (StrTurnType.Contains(FString(TEXT("S"))))
	{
		TurnTypeArr.Add(FZoneLaneSlotType::Straight);
	}
	if (StrTurnType.Contains(FString(TEXT("L"))))
	{
		TurnTypeArr.Add(FZoneLaneSlotType::LeftTurn);
	}
	if (StrTurnType.Contains(FString(TEXT("R"))))
	{
		TurnTypeArr.Add(FZoneLaneSlotType::RightTurn);
	}
	if (StrTurnType.Contains(FString(TEXT("U"))))
	{
		TurnTypeArr.Add(FZoneLaneSlotType::TurnAround);
	}

	return TurnTypeArr;
}
void UTrafficLightSubsystem::InitialCrossPhaseRow(UDataTable* DataTable, const FName& RowName, FCrossPhaseLaneData RowData)
{
	//CrossPhaseLaneInfor.Empty();

	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot initialize cross phase row."));
		return;
	}

	
	TArray<int32> LaneIndices;
	for (int32 i=0;i< RowData.ControlledLaneIndice.Num();i++)
	{
		TArray<int32> NextLaneIndices ;

		TArray<FZoneLaneSlotType> TurnTypes= GetTurnTypesByName(RowData.TurnType[i]);
		GetNextLanesFromPhaseLane(RowData.ControlledLaneIndice[i], TurnTypes, NextLaneIndices);
		LaneIndices.Append(NextLaneIndices);

	}
	RowData.LaneIndices = LaneIndices;

	if (RowData.LaneIndices.Num() > 0 && RowData.LaneIndices[0] >= 0)
	{
		RowData.ZoneIndex = ZoneGraphStorage->Lanes[RowData.LaneIndices[0]].ZoneIndex;
		//UE_LOG(LogTrafficLight, Log, TEXT("CrossID:%s ZoneIndex: % d from Lane : % d"), *RowData.CrossID.ToString(), RowData.ZoneIndex, RowData.LaneIndices[0]);
	}
	else
		RowData.ZoneIndex = -1;

	if (RowData.LaneIndices.Contains(-1))
	{
		RowData.ZoneIndex = -1;
	}

	DataTable->AddRow(RowName,RowData);

}

void UTrafficLightSubsystem::DebugCrossPhase(TArray<int32> Lanes)
{
	
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot debug cross phase."));
		return;
	}
	
	for(auto laneIndex: Lanes)
	{

		int32 PointBegin = ZoneGraphStorage->Lanes[laneIndex].PointsBegin;
		int32 PointEnd = ZoneGraphStorage->Lanes[laneIndex].PointsEnd;
		int32 PointMid = (PointBegin + PointEnd) / 2;
		PointEnd--;
		DrawDebugLine(GetWorld(), ZoneGraphStorage->LanePoints[PointBegin] + FVector(0, 0, 30), ZoneGraphStorage->LanePoints[PointMid] + FVector(0, 0, 30), FColor::Red, false, 10.0f);
		DrawDebugLine(GetWorld(), ZoneGraphStorage->LanePoints[PointMid] + FVector(0, 0, 30), ZoneGraphStorage->LanePoints[PointEnd] + FVector(0, 0, 30), FColor::Red, false, 10.0f);
	}
}

void UTrafficLightSubsystem::SetCrossBySignalState(int32 ZoneIndex, ETrafficSignalType SignalType, int32 SideIndex)
{
	FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex);
	if(!IntersectionData)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("No intersection data found for ZoneIndex: %d"), ZoneIndex);
		return;
	}
	
	int32 SideNum=IntersectionData->Sides.Num();
	int32 OppositeSideIndex = IntersectionData->Sides[SideIndex].OppositeSideIndex;
	if (SideNum == 4)
	{
		switch (SignalType) {

		case ETrafficSignalType::Straight:
			SetOpenLanes(ZoneIndex, SideIndex, ETurnType::Straight, true);
			SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::Straight, false);
			break;

		case ETrafficSignalType::StraightAndRight:
			SetOpenLanes(ZoneIndex,SideIndex, ETurnType::Straight,true);
			SetOpenLanes(ZoneIndex, SideIndex, ETurnType::RightTurn, false);

			SetOpenLanes(ZoneIndex, (SideIndex + 2) % 4, ETurnType::Straight, false);
			SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::RightTurn, false);
			break;
		case ETrafficSignalType::Left:
			SetOpenLanes(ZoneIndex, SideIndex, ETurnType::LeftTurn, true);
			SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::LeftTurn, false);
			break;

		default:
			SetOpenLanes(ZoneIndex, -1, ETurnType::LeftTurn, true);
			break;
		}
	}
	else if (SideNum == 3)
	{
		FSide& side = IntersectionData->Sides[SideIndex];
		int32 AloneSide = IntersectionData->AloneSide;
		if (!side.bIsAloneSide)
		{
			switch (SignalType) {
			case ETrafficSignalType::Straight:
				SetOpenLanes(ZoneIndex, SideIndex, ETurnType::Straight, true);
				SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::Straight, false);

				//SetOpenLanes(ZoneIndex, AloneSide, ETurnType::RightTurn, false);
				break;
			case ETrafficSignalType::StraightAndRight:
				SetOpenLanes(ZoneIndex, SideIndex, ETurnType::Straight, true);
				SetOpenLanes(ZoneIndex, SideIndex, ETurnType::RightTurn, false);

				SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::Straight, false);
				SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::RightTurn, false);

				//SetOpenLanes(ZoneIndex, AloneSide, ETurnType::RightTurn, false);
				break;
			case ETrafficSignalType::Left:
				SetOpenLanes(ZoneIndex, SideIndex, ETurnType::LeftTurn, true);

				SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::LeftTurn, false);
				SetOpenLanes(ZoneIndex, OppositeSideIndex, ETurnType::RightTurn, false);

				SetOpenLanes(ZoneIndex, AloneSide, ETurnType::RightTurn, false);
				break;
			}
		}
		else {
			SetOpenLanes(ZoneIndex, SideIndex, ETurnType::LeftTurn, true);
			SetOpenLanes(ZoneIndex, SideIndex, ETurnType::RightTurn, false);
		}
	}

	const bool bIsYellow = (SignalType == ETrafficSignalType::StraightYellow || SignalType == ETrafficSignalType::LeftYellow);
	ZoneClearanceStates.Add(ZoneIndex, bIsYellow);
	UpdateZoneSignalSnapshot(ZoneIndex, bIsYellow);
}

void UTrafficLightSubsystem::GetPhaseLanesByZoneIndex(int32 ZoneIndex, TMap<FName, TArray<int32>>& PhaseLanes, TMap<FName, FPhaseLanes>& ControlledLanes, FName& CrossID)
{
	if (CrossPhaseLaneInfor.Num() == 0)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("GetPhaseLanesByZoneIndex: Empty CrossPhaseLaneInfor!"));
		return;
	}
	UE_LOG(LogTrafficLight, Log, TEXT("GetPhaseLanesByZoneIndex: Searching for ZoneIndex:%d in CrossPhaseLaneInfor"), ZoneIndex);
	for (auto Pair : CrossPhaseLaneInfor)
	{
		if (Pair.Value.ZoneIndex == ZoneIndex)
		{
			PhaseLanes.Add(Pair.Value.PhaseName, Pair.Value.PhaseLanes);
			ControlledLanes.Add(Pair.Value.PhaseName, Pair.Value);
			CrossID = Pair.Value.CrossID;
			UE_LOG(LogTrafficLight, Log, TEXT("GetPhaseLanesByZoneIndex: Found PhaseName:%s with %d lanes for ZoneIndex:%d as CrossID:%s"), 
				*Pair.Value.PhaseName.ToString(), Pair.Value.PhaseLanes.Num(), ZoneIndex, *CrossID.ToString());
		}
	}
}

void UTrafficLightSubsystem::RegisterCrossEntity(FName CrossName, FMassEntityHandle EntityHandle)
{
	CrossEntityHandleMap.Add(CrossName, EntityHandle);
	UE_LOG(LogTrafficLight, Log, TEXT("Registered Cross Entity: %s"), *CrossName.ToString());
}

void UTrafficLightSubsystem::InitializeCrossPhaseLaneInfor(UDataTable* DataTable)
{
	CrossPhaseLaneInfor.Empty();
	//UE_LOG(LogTrafficLight, Log, TEXT("Initializing CrossPhaseLaneInfor from DataTable: %s RowStructName:%s"), *DataTable->GetName(), *DataTable->GetRowStructPathName().ToString());
	

	for(auto& Row : DataTable->GetRowMap())
	{
		FCrossPhaseLaneData* RowData = (FCrossPhaseLaneData*)(Row.Value);
		if(!RowData)
		{
			continue;
		}
		FPhaseLanes PhaseLanes;
		PhaseLanes.PhaseName = RowData->PhaseName;
		PhaseLanes.CrossID = RowData->CrossID;
		PhaseLanes.ZoneIndex = RowData->ZoneIndex;
		PhaseLanes.PhaseLanes = RowData->LaneIndices;
		PhaseLanes.LaneSectIDs = RowData->CtrLaneSectIDs;
		PhaseLanes.LaneTurnTypes = RowData->TurnType;
		PhaseLanes.ControlledLaneIndice = RowData->ControlledLaneIndice;
		FName Key = Row.Key;
		CrossPhaseLaneInfor.Add(Key,PhaseLanes);
		UE_LOG(LogTrafficLight, Log, TEXT("  Added CrossPhaseLaneInfor Key:%s CrossID:%s ZoneIndex:%d PhaseName:%s with %d lanes"), *Key.ToString(), *PhaseLanes.CrossID.ToString(), PhaseLanes.ZoneIndex, *PhaseLanes.PhaseName.ToString(), PhaseLanes.PhaseLanes.Num());
	}
}

void UTrafficLightSubsystem::SetCrossPhaseQueue(FString JsonStr)
{
	TSharedPtr<FJsonObject> JsonObject;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonStr);
	if(!FJsonSerializer::Deserialize(Reader,JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TraffiLightSubsystem::SetCrossPhaseQueue: Failed to deserialize JSON string"));
		return;
	}


	TSharedPtr<FJsonValue> CrossIDValue=JsonObject->TryGetField(FString(TEXT("cross_id")));
	if (!CrossIDValue)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("TraffiLightSubsystem::SetCrossPhaseQueue: Failed to Get Value by Key:cross_id"));
		return;
	}
	FName CrossID = FName(*CrossIDValue->AsString());

	const TArray<TSharedPtr<FJsonValue>>* PhaseArrayValue = nullptr;
	if (!JsonObject->TryGetArrayField(TEXT("phase_queue"), PhaseArrayValue) || !PhaseArrayValue)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("TraffiLightSubsystem::SetCrossPhaseQueue: Failed to Get Value by Key:phase_queue"));
		return;
	}
	
	TArray<TTuple<FName, double, double>> PhaseArray;
	for (auto& Elem : *PhaseArrayValue)
	{
		FString PhaseName = Elem->AsObject()->GetStringField("phase");
		FString StartTimeStr = Elem->AsObject()->GetStringField("phase_start_time");
		FString EndTimeStr = Elem->AsObject()->GetStringField("phase_end_time");

		FDateTime StartTime;
		FDateTime::Parse(StartTimeStr, StartTime);
		double StartTimeUnix = StartTime.ToUnixTimestampDecimal();

		FDateTime EndTime;
		FDateTime::Parse(EndTimeStr, EndTime);
		double EndTimeUnix = EndTime.ToUnixTimestampDecimal();	

		PhaseArray.Add(MakeTuple(FName(PhaseName), StartTimeUnix, EndTimeUnix));
	}

	UMassEntitySubsystem* EntitySubysem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if(!EntitySubysem)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TraffiLightSubsystem::SetCrossPhaseQueue: Failed to get MassEntitySubsystem"));
		return;
	}
	UCrossPhaseSetProcessor* Processor = NewObject<UCrossPhaseSetProcessor>(this);
	if(CrossEntityHandleMap.Find(CrossID)==nullptr)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("TraffiLightSubsystem::SetCrossPhaseQueue: No EntityHandle found for CrossID:%s"), *CrossID.ToString());
		return;
	}
	Processor->EntityHandle=CrossEntityHandleMap[CrossID];
	Processor->PhaseArray = PhaseArray;

	FMassEntityManager& EntityManager = EntitySubysem->GetMutableEntityManager();
	FMassProcessingContext ProcessingContext(EntityManager, 0.f);
	UE::Mass::Executor::Run(*Processor, ProcessingContext);
}

void UTrafficLightSubsystem::GetCrossPhaseState(AActor* CrossActor, FName& Phase, float& LeftTime, TArray<FPhaseCtlInfo>& CtlLaneInfor)
{
	Phase = TEXT("None");
	LeftTime = 0.f;
	if(IsValid(CrossActor)==false)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("TraffiLightSubsystem::GetCrossPhaseState: Invalid CrossActor!"));
		return;
	}
	// ��ȡMassActorSubsystem
	UMassActorSubsystem* MassActorSubsystem = CrossActor->GetWorld()->GetSubsystem<UMassActorSubsystem>();
	if (!MassActorSubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: MassActorSubsystem not found"));
		return ;
	}
	// ��ȡMassEntitySubsystem
	UMassEntitySubsystem* MassEntitySubsystem = CrossActor->GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassEntitySubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: MassEntitySubsystem not found"));
		return;
	}

	FMassEntityHandle EntityHandle = MassActorSubsystem->GetEntityHandleFromActor(CrossActor);
	if (!EntityHandle.IsValid())
	{
		UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: No valid entity handle found for actor %s"),
			*CrossActor->GetName());
		return ;
	}
	const FTrafficLightFragment* PhaseFragment =MassEntitySubsystem->GetEntityManager().GetFragmentDataPtr<FTrafficLightFragment>(EntityHandle);
	if (!PhaseFragment)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: No FTrafficLightFragment found for actor %s"),
			*CrossActor->GetName());
		return ;
	}
	LeftTime = PhaseFragment->TimeInDuration;
	if(PhaseFragment->PhaseControll==false)
	{
		//UE_LOG(LogTrafficLight, Warning, TEXT("TraffiLightSubsystem::GetCrossPhaseState: PhaseControll is false for actor %s"),
		//	*CrossActor->GetName());
		return;
	}
	Phase = PhaseFragment->CurrentPhase;
	//TODO:: Only Collect LaneInfor when Phase Changed
	const FPhaseLanes* CtlLanesInfor=PhaseFragment->PhaseControlledLanes.Find(Phase);
	if(CtlLanesInfor)
	{
		for(int32 i=0;i<CtlLanesInfor->LaneSectIDs.Num();i++)
		{
			FPhaseCtlInfo Info;
			Info.LaneSectID = CtlLanesInfor->LaneSectIDs[i];
			if(i < CtlLanesInfor->LaneTurnTypes.Num())
			{
				Info.TurnType = CtlLanesInfor->LaneTurnTypes[i];
			}
			else
			{
				Info.TurnType = FName(TEXT("Unknown"));
			}
			if(i<CtlLanesInfor->RoadIDs.Num())
			{
				Info.RoadID = CtlLanesInfor->RoadIDs[i];
			}
			else
			{
				Info.RoadID = FName(TEXT("Unknown"));
			}
			if(i<CtlLanesInfor->LaneGroups.Num())
			{
				Info.LaneGroup = CtlLanesInfor->LaneGroups[i];
			}
			else
			{
				Info.LaneGroup = -1;
			}

			CtlLaneInfor.Add(Info);
		}
	}
	
}

void UTrafficLightSubsystem::GetCrossPhaseCtlLanes(AActor* CrossActor, TMap<int32, FTransform>& CtlLanes, TMap<FName, FArrayInt>& PhaseToCtlLanes, TMap<FName, FCtlLaneInfor>& CtlLaneInfors)
{
 
	if (IsValid(CrossActor) == false)
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("GetCrossPhaseCtlLanes::GetCrossPhaseState: Invalid CrossActor!"));
		return;
	}
	// ��ȡMassActorSubsystem
	UMassActorSubsystem* MassActorSubsystem = CrossActor->GetWorld()->GetSubsystem<UMassActorSubsystem>();
	if (!MassActorSubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetCrossPhaseCtlLanes: MassActorSubsystem not found"));
		return;
	}
	// ��ȡMassEntitySubsystem
	UMassEntitySubsystem* MassEntitySubsystem = CrossActor->GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassEntitySubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetCrossPhaseCtlLanes: MassEntitySubsystem not found"));
		return;
	}

	FMassEntityHandle EntityHandle = MassActorSubsystem->GetEntityHandleFromActor(CrossActor);
	if (!EntityHandle.IsValid())
	{
		UE_LOG(LogTemp, Warning, TEXT("GetCrossPhaseCtlLanes: No valid entity handle found for actor %s"),
			*CrossActor->GetName());
		return;
	}
	const FTrafficLightFragment* PhaseFragment = MassEntitySubsystem->GetEntityManager().GetFragmentDataPtr<FTrafficLightFragment>(EntityHandle);
	if (!PhaseFragment)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetCrossPhaseCtlLanes: No FTrafficLightFragment found for actor %s"),
			*CrossActor->GetName());
		return;
	}
	CtlLanes = PhaseFragment->CtlLaneTransforms;
	for (auto Pair : PhaseFragment->PhaseControlledLanes)
	{
		PhaseToCtlLanes.Add(Pair.Key, FArrayInt(Pair.Value.ControlledLaneIndice));
	}

	
	//PhaseFragment->CtlLaneTransforms;
	for (auto Pair : PhaseFragment->PhaseControlledLanes)
	{
		const TArray<FName>& SectIDs = Pair.Value.LaneSectIDs;
		const TArray<FName>& TurnType = Pair.Value.LaneTurnTypes;

		for(int32 i=0; i< SectIDs.Num(); i++)
		{
			FCtlLaneInfor* SectInfor = CtlLaneInfors.Find(SectIDs[i]);
			if(SectInfor)
			{
				SectInfor->PhaseTurnType.Add(Pair.Value.PhaseName, TurnType[i]);
			}
			else
			{
				FCtlLaneInfor NewInfor;
				NewInfor.LaneSectID = SectIDs[i];
				NewInfor.RoadID=Pair.Value.RoadIDs[i];

				if(Pair.Value.ControlledLaneIndice.IsValidIndex(i))
					NewInfor.LaneTransform = CtlLanes.FindRef(Pair.Value.ControlledLaneIndice[i]);
				else {
					UE_LOG(LogTrafficLight, Warning, TEXT("GetCrossPhaseCtlLanes: Invalid ControlledLaneIndice index %d for SectID:%s at Cross:%d"), i, *SectIDs[i].ToString(), Pair.Value.CrossID);
				}

				NewInfor.LaneGroup=Pair.Value.LaneGroups[i];
				NewInfor.PhaseTurnType.Add(Pair.Value.PhaseName, TurnType[i]);
				
				CtlLaneInfors.Add(SectIDs[i], NewInfor);
			}
		}
	}


}

void UTrafficLightSubsystem::GetNextLanesFromPhaseLane(int32 CurLaneIndex, TArray<FZoneLaneSlotType> TurnTypes,TArray<int32>& NextLanes)
{
	if(ZoneGraphStorage==nullptr)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("ZoneGraphStorage is not initialized! Cannot get next lanes from phase lane."));
		return;
	}
	if(CurLaneIndex<0 || CurLaneIndex>=ZoneGraphStorage->Lanes.Num())
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("Invalid CurLaneIndex %d! Cannot get next lanes from phase lane."), CurLaneIndex);
		return;
	}

	FZoneLaneData LaneData = ZoneGraphStorage->Lanes[CurLaneIndex];
	for (int32 i = LaneData.LinksBegin;i<LaneData.LinksEnd; ++i)
	{
		FZoneLaneLinkData LinkData = ZoneGraphStorage->LaneLinks[i];
		FZoneLaneData NextLaneData = ZoneGraphStorage->Lanes[LinkData.DestLaneIndex];

		if(LinkData.Type==EZoneLaneLinkType::Outgoing&& TurnTypes.Contains(NextLaneData.TurnType))
		{
			NextLanes.Add(LinkData.DestLaneIndex);

		}
	}
}

void UTrafficLightSubsystem::SetPhaseLanesOpened(int32 ZoneIndex, TArray<int32> PhaseLanes)
{
	SetPhaseLanesOpenedWithState(ZoneIndex, PhaseLanes, false);
}

ELaneSignalState UTrafficLightSubsystem::QueryLaneSignalStateFast(const int32 LaneIndex) const
{
	if (LaneSignalSnapshots.IsValidIndex(LaneIndex))
	{
		return LaneSignalSnapshots[LaneIndex];
	}
	return ELaneSignalState::Uncontrolled;
}

void UTrafficLightSubsystem::SetPhaseLanesOpenedWithState(const int32 ZoneIndex, const TArray<int32>& PhaseLanes, const bool bInClearance)
{
	FIntersectionData* IntersectData = IntersectionDatas.Find(ZoneIndex);
	if (IntersectData)
	{
		IntersectData->SetOpenLanes(PhaseLanes);
		ZoneClearanceStates.Add(ZoneIndex, bInClearance);
		UpdateZoneSignalSnapshot(ZoneIndex, bInClearance);
	}
	else
	{
		UE_LOG(LogTrafficLight, Warning, TEXT("SetPhaseLaneOpened: No intersection data found for ZoneIndex: %d"), ZoneIndex);
	}
}

void UTrafficLightSubsystem::RebuildSignalSnapshotTable(const FZoneGraphStorage* StorageOverride)
{
	const FZoneGraphStorage* Storage = StorageOverride ? StorageOverride : ResolveActiveZoneGraphStorage();
	if (!Storage)
	{
		LaneSignalSnapshots.Reset();
		return;
	}

	LaneSignalSnapshots.Init(ELaneSignalState::Uncontrolled, Storage->Lanes.Num());
	for (const TPair<int32, FIntersectionData>& Pair : IntersectionDatas)
	{
		const bool bInClearance = ZoneClearanceStates.FindRef(Pair.Key);
		UpdateZoneSignalSnapshot(Pair.Key, bInClearance, Storage);
	}
}

void UTrafficLightSubsystem::UpdateZoneSignalSnapshot(const int32 ZoneIndex, const bool bInClearance, const FZoneGraphStorage* StorageOverride)
{
	const FZoneGraphStorage* Storage = StorageOverride ? StorageOverride : ResolveActiveZoneGraphStorage();
	if (Storage && LaneSignalSnapshots.Num() != Storage->Lanes.Num())
	{
		RebuildSignalSnapshotTable(Storage);
		return;
	}
	if (LaneSignalSnapshots.IsEmpty())
	{
		return;
	}

	const FIntersectionData* Intersection = IntersectionDatas.Find(ZoneIndex);
	if (!Intersection)
	{
		return;
	}

	for (const FSide& Side : Intersection->Sides)
	{
		for (const int32 LaneIdx : Side.Lanes)
		{
			if (LaneSignalSnapshots.IsValidIndex(LaneIdx))
			{
				const bool bIsOpen = Intersection->OpenLanes.FindRef(LaneIdx);
				LaneSignalSnapshots[LaneIdx] = bIsOpen
					? ELaneSignalState::Green
					: (bInClearance ? ELaneSignalState::Yellow : ELaneSignalState::Red);
			}
		}
	}
	for (const TPair<int32, bool>& Pair : Intersection->OpenLanes)
	{
		if (LaneSignalSnapshots.IsValidIndex(Pair.Key))
		{
			LaneSignalSnapshots[Pair.Key] = Pair.Value
				? ELaneSignalState::Green
				: (bInClearance ? ELaneSignalState::Yellow : ELaneSignalState::Red);
		}
	}
}

void UTrafficLightSubsystem::RegisterZoneEntity(int32 ZoneIndex, FMassEntityHandle EntityHandle)
{
	ZoneEntityHandleMap.Add(ZoneIndex, EntityHandle);
}

void UTrafficLightSubsystem::AdvanceSignalSimTime(double DeltaSeconds)
{
	if (DeltaSeconds > 0.0)
	{
		SignalSimTimeSeconds += DeltaSeconds;
	}
}

void UTrafficLightSubsystem::ResetSignalSimTime(double NewTime)
{
	SignalSimTimeSeconds = FMath::Max(0.0, NewTime);
}

void UTrafficLightSubsystem::NotifyIntersectionSignalStateChanged(int32 ZoneIndex)
{
	OnIntersectionSignalStateChanged.Broadcast(ZoneIndex);
}

void UTrafficLightSubsystem::HandleMassFrameEnd(float /*DeltaSeconds*/)
{
	if (!IsInGameThread() || PendingSignalPlanUpdates.IsEmpty())
	{
		return;
	}
	UWorld* World = GetWorld();
	UMassEntitySubsystem* MassEntities = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	FMassEntityManager* EntityManager = MassEntities ? &MassEntities->GetMutableEntityManager() : nullptr;
	if (EntityManager && EntityManager->IsProcessing())
	{
		return;
	}
	FlushPendingSignalPlanUpdates(EntityManager);
}

const FZoneGraphStorage* UTrafficLightSubsystem::ResolveActiveZoneGraphStorage() const
{
	if (ZoneGraphStorage)
	{
		return ZoneGraphStorage;
	}
	if (const UWorld* World = GetWorld())
	{
		if (const UTrafficSimSubsystem* SimSub = UWorld::GetSubsystem<UTrafficSimSubsystem>(World))
		{
			if (SimSub->ZoneGraphStorage)
			{
				return SimSub->ZoneGraphStorage;
			}
		}
		for (TActorIterator<AZoneGraphData> It(World); It; ++It)
		{
			if (IsValid(*It) && !It->IsActorBeingDestroyed())
			{
				const FZoneGraphStorage& Storage = (*It)->GetStorage();
				if (Storage.Zones.Num() > 0)
				{
					return &Storage;
				}
			}
		}
	}
	return nullptr;
}

bool UTrafficLightSubsystem::EnsureLazyIntersectionDataForZone(const int32 ZoneIndex)
{
	if (IntersectionDatas.Contains(ZoneIndex))
	{
		return true;
	}
	const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage();
	if (!Storage || !Storage->Zones.IsValidIndex(ZoneIndex))
	{
		return false;
	}
	ZoneGraphStorage = Storage;
	const FZoneData& ZoneData = Storage->Zones[ZoneIndex];
	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
	if (TransitionTag.IsValid() && ZoneData.Tags.Contains(TransitionTag))
	{
		return false;
	}
	FIntersectionData IntersectionData;
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		IntersectionData.SideAddLane(Storage, LaneIdx);
	}
	IntersectionData.SideSortLanes(Storage);
	IntersectionDatas.Add(ZoneIndex, MoveTemp(IntersectionData));
	RebuildSignalSnapshotTable(Storage);
	return true;
}

bool UTrafficLightSubsystem::ExtractIntersectionSideTopology(
	int32 ZoneIndex,
	int32& OutSideCount,
	TArray<int32>& OutOppositeSides,
	int32& OutAloneSide,
	const FZoneGraphStorage* StorageOverride) const
{
	OutSideCount = 0;
	OutOppositeSides.Reset();
	OutAloneSide = INDEX_NONE;

	if (!StorageOverride)
	{
		if (const FIntersectionData* Existing = IntersectionDatas.Find(ZoneIndex))
		{
			OutSideCount = Existing->Sides.Num();
			OutAloneSide = Existing->AloneSide;
			OutOppositeSides.Reserve(OutSideCount);
			for (const FSide& Side : Existing->Sides)
			{
				OutOppositeSides.Add(Side.OppositeSideIndex);
			}
			return OutSideCount > 0;
		}
	}

	auto ExtractFromStorage = [ZoneIndex, &OutSideCount, &OutOppositeSides, &OutAloneSide](const FZoneGraphStorage& Storage) -> bool
	{
		if (!Storage.Zones.IsValidIndex(ZoneIndex))
		{
			return false;
		}
		const FZoneData& ZoneData = Storage.Zones[ZoneIndex];
		FIntersectionData TempIntersection;
		for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
		{
			TempIntersection.SideAddLane(&Storage, LaneIdx);
		}
		TempIntersection.SideSortLanes(&Storage);

		OutSideCount = TempIntersection.Sides.Num();
		OutAloneSide = TempIntersection.AloneSide;
		OutOppositeSides.Reserve(OutSideCount);
		for (const FSide& Side : TempIntersection.Sides)
		{
			OutOppositeSides.Add(Side.OppositeSideIndex);
		}

		// 若该路口因部分边为 0进N出 单行道导致 Sides 数不足，按 Zone 多边形 EntryId 上界补齐
		int32 MaxEntryId = OutSideCount - 1;
		for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
		{
			MaxEntryId = FMath::Max(MaxEntryId, static_cast<int32>(Storage.Lanes[LaneIdx].StartEntryId));
			MaxEntryId = FMath::Max(MaxEntryId, static_cast<int32>(Storage.Lanes[LaneIdx].EndEntryId));
		}
		if (MaxEntryId + 1 > OutSideCount)
		{
			OutSideCount = MaxEntryId + 1;
			OutOppositeSides.SetNum(OutSideCount);
			for (int32 SideIdx = 0; SideIdx < OutSideCount; ++SideIdx)
			{
				if (OutOppositeSides[SideIdx] < 0 && OutSideCount == 4)
				{
					OutOppositeSides[SideIdx] = (SideIdx + 2) % 4;
				}
			}
		}
		return OutSideCount > 0;
	};

	if (StorageOverride && ExtractFromStorage(*StorageOverride))
	{
		return true;
	}

	if (ZoneGraphStorage && ExtractFromStorage(*ZoneGraphStorage))
	{
		return true;
	}

	if (const UWorld* World = GetWorld())
	{
		for (TActorIterator<AZoneGraphData> It(World); It; ++It)
		{
			if (!IsValid(*It) || It->IsActorBeingDestroyed())
			{
				continue;
			}
			FScopeLock Lock(&(*It)->GetStorageLock());
			if (ExtractFromStorage((*It)->GetStorage()))
			{
				return true;
			}
		}
	}
	return false;
}

bool UTrafficLightSubsystem::GetIntersectionEdgeAvailableTurns(const int32 ZoneIndex, TArray<FSignalEdgeAvailableTurns>& OutEdges) const
{
	OutEdges.Reset();
	const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage();
	return Storage ? GetIntersectionEdgeAvailableTurns(*Storage, ZoneIndex, OutEdges) : false;
}

bool UTrafficLightSubsystem::GetIntersectionEdgeAvailableTurns(
	const FZoneGraphStorage& Storage,
	const int32 ZoneIndex,
	TArray<FSignalEdgeAvailableTurns>& OutEdges) const
{
	OutEdges.Reset();
	if (!Storage.Zones.IsValidIndex(ZoneIndex))
	{
		return false;
	}

	const FZoneData& ZoneData = Storage.Zones[ZoneIndex];
	FIntersectionData LocalIntersection;
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		LocalIntersection.SideAddLane(&Storage, LaneIdx);
	}
	LocalIntersection.SideSortLanes(&Storage);

	struct FEdgeAccum
	{
		int32 AvailableMask = 0;
		TSet<int32> SlotIndices;
		int32 LaneCount = 0;
	};
	TMap<int32, FEdgeAccum> AccumBySide;

	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		const int32 SideIndex = static_cast<int32>(Lane.StartEntryId);
		const int32 TurnMask = ResolveIntersectionLaneTurnMask(Storage, LocalIntersection, LaneIdx);
		if (TurnMask == 0)
		{
			continue;
		}
		FEdgeAccum& Accum = AccumBySide.FindOrAdd(SideIndex);
		Accum.AvailableMask |= TurnMask;
		Accum.SlotIndices.Add(static_cast<int32>(Lane.SourceSlotIndex));
		++Accum.LaneCount;
	}

	TArray<int32> SideIndices;
	AccumBySide.GetKeys(SideIndices);
	SideIndices.Sort();

	for (const int32 SideIdx : SideIndices)
	{
		const FEdgeAccum& Accum = AccumBySide.FindChecked(SideIdx);
		if (Accum.AvailableMask == 0)
		{
			continue;
		}
		FSignalEdgeAvailableTurns& Entry = OutEdges.AddDefaulted_GetRef();
		Entry.SideIndex = SideIdx;
		Entry.AvailableTurnMask = Accum.AvailableMask;
		Entry.IncomingSlotCount = FMath::Max(1, Accum.SlotIndices.Num());
		Entry.TotalLaneCount = Accum.LaneCount;
	}

	return !OutEdges.IsEmpty();
}

bool UTrafficLightSubsystem::SanitizeSignalPlanForStorage(const FZoneGraphStorage& Storage, FIntersectionSignalPlan& InOutPlan) const
{
	if (!Storage.Zones.IsValidIndex(InOutPlan.ZoneIndex))
	{
		return false;
	}

	TArray<FSignalEdgeAvailableTurns> AvailableEdges;
	GetIntersectionEdgeAvailableTurns(Storage, InOutPlan.ZoneIndex, AvailableEdges);
	TMap<int32, int32> AvailableBySide;
	for (const FSignalEdgeAvailableTurns& Edge : AvailableEdges)
	{
		AvailableBySide.Add(Edge.SideIndex, Edge.AvailableTurnMask);
	}

	bool bModified = false;
	for (FSignalPhaseConfig& Phase : InOutPlan.Phases)
	{
		for (int32 RuleIdx = Phase.Movements.Num() - 1; RuleIdx >= 0; --RuleIdx)
		{
			FSignalPhaseMovementRule& Rule = Phase.Movements[RuleIdx];
			const int32 AvailMask = AvailableBySide.FindRef(Rule.SideIndex);
			const int32 ClampedMask = Rule.AllowedTurnMask & AvailMask;
			if (ClampedMask != Rule.AllowedTurnMask)
			{
				Rule.AllowedTurnMask = ClampedMask;
				bModified = true;
			}
			if (Rule.AllowedTurnMask == 0)
			{
				Phase.Movements.RemoveAt(RuleIdx);
				bModified = true;
			}
		}
	}
	return bModified;
}

bool UTrafficLightSubsystem::BuildDefaultLegalSignalPlan(int32 ZoneIndex, FIntersectionSignalPlan& OutPlan) const
{
	return BuildSignalPlanFromTemplate(ZoneIndex, ESignalPlanTemplate::SymmetricThreePhase_GroupA, OutPlan, nullptr);
}

bool UTrafficLightSubsystem::BuildSignalPlanFromTemplate(
	const int32 ZoneIndex,
	const ESignalPlanTemplate Template,
	FIntersectionSignalPlan& OutPlan) const
{
	return BuildSignalPlanFromTemplate(ZoneIndex, Template, OutPlan, nullptr);
}

bool UTrafficLightSubsystem::BuildSignalPlanFromTemplate(
	const int32 ZoneIndex,
	const ESignalPlanTemplate Template,
	FIntersectionSignalPlan& OutPlan,
	const FZoneGraphStorage* StorageOverride) const
{
	if (ZoneIndex < 0)
	{
		return false;
	}

	const ESignalPlanTemplate EffectiveTemplate = (Template == ESignalPlanTemplate::Custom)
		? ESignalPlanTemplate::SymmetricTwoPhase
		: Template;

	int32 SideCount = 0;
	TArray<int32> OppositeSides;
	int32 AloneSide = INDEX_NONE;
	ExtractIntersectionSideTopology(ZoneIndex, SideCount, OppositeSides, AloneSide, StorageOverride);
	if (SideCount <= 0)
	{
		SideCount = 4;
	}

	const FZoneGraphStorage* ActiveStorage = StorageOverride ? StorageOverride : ResolveActiveZoneGraphStorage();
	TMap<int32, int32> AvailableMaskBySide;
	TArray<FSignalEdgeAvailableTurns> AvailableEdges;
	if (ActiveStorage && GetIntersectionEdgeAvailableTurns(*ActiveStorage, ZoneIndex, AvailableEdges))
	{
		for (const FSignalEdgeAvailableTurns& Edge : AvailableEdges)
		{
			AvailableMaskBySide.Add(Edge.SideIndex, Edge.AvailableTurnMask);
		}
	}

	auto AddSideRuleIfValid = [&AvailableMaskBySide](FSignalPhaseConfig& Phase, const int32 SideIdx, const int32 DesiredMask)
	{
		const int32 FinalMask = AvailableMaskBySide.IsEmpty()
			? DesiredMask
			: (DesiredMask & AvailableMaskBySide.FindRef(SideIdx));
		if (FinalMask != 0)
		{
			Phase.SetSideAllowedTurnMask(SideIdx, FinalMask);
		}
	};

	OutPlan = FIntersectionSignalPlan();
	OutPlan.ZoneIndex = ZoneIndex;
	OutPlan.Template = EffectiveTemplate;
	OutPlan.CycleOffset = 0.0f;

	const int32 StraightRightMask = static_cast<int32>(EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::RightTurn);
	const int32 LeftTurnMask = static_cast<int32>(EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::TurnAround);
	const int32 AllTurnsMask = StraightRightMask | LeftTurnMask;

	if (EffectiveTemplate == ESignalPlanTemplate::SingleSideRoundRobin)
	{
		TArray<int32> ActiveSides;
		if (!AvailableEdges.IsEmpty())
		{
			for (const FSignalEdgeAvailableTurns& Edge : AvailableEdges)
			{
				ActiveSides.Add(Edge.SideIndex);
			}
		}
		else
		{
			for (int32 SideIdx = 0; SideIdx < SideCount; ++SideIdx)
			{
				ActiveSides.Add(SideIdx);
			}
		}

		for (int32 Idx = 0; Idx < ActiveSides.Num() && Idx < 6; ++Idx)
		{
			const int32 SideIdx = ActiveSides[Idx];
			FSignalPhaseConfig Phase;
			Phase.PhaseId = *FString::Printf(TEXT("Phase_%c"), TEXT('A') + Idx);
			Phase.DisplayName = FText::FromString(FString::Printf(TEXT("相位 %c · 边 %d 单边放行"), TEXT('A') + Idx, SideIdx));
			Phase.Description = FText::FromString(FString::Printf(TEXT("单独放行路口边 %d 的有效转向"), SideIdx));
			Phase.GreenDuration = 16.0f;
			Phase.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(Phase, SideIdx, AllTurnsMask);
			OutPlan.Phases.Add(MoveTemp(Phase));
		}
		return !OutPlan.Phases.IsEmpty();
	}

	if (SideCount >= 4)
	{
		const int32 GroupASide0 = 0;
		const int32 GroupASide1 = (OppositeSides.IsValidIndex(0) && OppositeSides[0] >= 0 && OppositeSides[0] < SideCount && OppositeSides[0] != GroupASide0)
			? OppositeSides[0]
			: (2 % SideCount);

		TArray<int32> GroupBSides;
		for (int32 SideIdx = 0; SideIdx < SideCount; ++SideIdx)
		{
			if (SideIdx != GroupASide0 && SideIdx != GroupASide1)
			{
				GroupBSides.Add(SideIdx);
			}
		}

		if (EffectiveTemplate == ESignalPlanTemplate::SymmetricTwoPhase)
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_GroupA");
			PhaseA.DisplayName = FText::FromString(FString::Printf(TEXT("相位 A · 边 %d / 边 %d 全向"), GroupASide0, GroupASide1));
			PhaseA.Description = FText::FromString(TEXT("对向双向混行放行"));
			PhaseA.GreenDuration = 26.0f;
			PhaseA.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseA, GroupASide0, AllTurnsMask);
			AddSideRuleIfValid(PhaseA, GroupASide1, AllTurnsMask);
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_GroupB");
			PhaseB.DisplayName = FText::FromString(TEXT("相位 B · 横向对向全向"));
			PhaseB.Description = FText::FromString(TEXT("横向双向混行放行"));
			PhaseB.GreenDuration = 24.0f;
			PhaseB.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : GroupBSides)
			{
				AddSideRuleIfValid(PhaseB, SideIdx, AllTurnsMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseB));
		}
		else if (EffectiveTemplate == ESignalPlanTemplate::SymmetricThreePhase_GroupB)
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_GroupA");
			PhaseA.DisplayName = FText::FromString(FString::Printf(TEXT("相位 A · 边 %d / 边 %d 全向"), GroupASide0, GroupASide1));
			PhaseA.Description = FText::FromString(TEXT("主干双向直左混行放行"));
			PhaseA.GreenDuration = 24.0f;
			PhaseA.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseA, GroupASide0, AllTurnsMask);
			AddSideRuleIfValid(PhaseA, GroupASide1, AllTurnsMask);
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_GroupB_SR");
			PhaseB.DisplayName = FText::FromString(TEXT("相位 B · 横向直行与右转"));
			PhaseB.Description = FText::FromString(TEXT("横向对向直右放行"));
			PhaseB.GreenDuration = 22.0f;
			PhaseB.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : GroupBSides)
			{
				AddSideRuleIfValid(PhaseB, SideIdx, StraightRightMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseB));

			FSignalPhaseConfig PhaseC;
			PhaseC.PhaseId = TEXT("PhaseC_GroupB_Left");
			PhaseC.DisplayName = FText::FromString(TEXT("相位 C · 横向独立左转"));
			PhaseC.Description = FText::FromString(TEXT("横向保护左转相位"));
			PhaseC.bCanToggle = false;
			PhaseC.bEnabled = true;
			PhaseC.GreenDuration = 14.0f;
			PhaseC.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : GroupBSides)
			{
				AddSideRuleIfValid(PhaseC, SideIdx, LeftTurnMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseC));
		}
		else if (EffectiveTemplate == ESignalPlanTemplate::SymmetricFourPhase)
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_GroupA_SR");
			PhaseA.DisplayName = FText::FromString(FString::Printf(TEXT("相位 A · 边 %d / 边 %d 直右"), GroupASide0, GroupASide1));
			PhaseA.GreenDuration = 24.0f;
			PhaseA.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseA, GroupASide0, StraightRightMask);
			AddSideRuleIfValid(PhaseA, GroupASide1, StraightRightMask);
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_GroupA_Left");
			PhaseB.DisplayName = FText::FromString(FString::Printf(TEXT("相位 B · 边 %d / 边 %d 左转"), GroupASide0, GroupASide1));
			PhaseB.GreenDuration = 14.0f;
			PhaseB.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseB, GroupASide0, LeftTurnMask);
			AddSideRuleIfValid(PhaseB, GroupASide1, LeftTurnMask);
			OutPlan.Phases.Add(MoveTemp(PhaseB));

			FSignalPhaseConfig PhaseC;
			PhaseC.PhaseId = TEXT("PhaseC_GroupB_SR");
			PhaseC.DisplayName = FText::FromString(TEXT("相位 C · 横向直右"));
			PhaseC.GreenDuration = 20.0f;
			PhaseC.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : GroupBSides)
			{
				AddSideRuleIfValid(PhaseC, SideIdx, StraightRightMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseC));

			FSignalPhaseConfig PhaseD;
			PhaseD.PhaseId = TEXT("PhaseD_GroupB_Left");
			PhaseD.DisplayName = FText::FromString(TEXT("相位 D · 横向左转"));
			PhaseD.GreenDuration = 12.0f;
			PhaseD.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : GroupBSides)
			{
				AddSideRuleIfValid(PhaseD, SideIdx, LeftTurnMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseD));
		}
		else // SymmetricThreePhase_GroupA
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_NS");
			PhaseA.DisplayName = FText::FromString(TEXT("相位 A · 主干双向直行与右转"));
			PhaseA.Description = FText::FromString(TEXT("放行主干对向直行与右转转向路径"));
			PhaseA.bCanToggle = false;
			PhaseA.bEnabled = true;
			PhaseA.GreenDuration = 28.0f;
			PhaseA.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseA, GroupASide0, StraightRightMask);
			AddSideRuleIfValid(PhaseA, GroupASide1, StraightRightMask);
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_NSLeft");
			PhaseB.DisplayName = FText::FromString(TEXT("相位 B · 独立左转转向信号灯"));
			PhaseB.Description = FText::FromString(TEXT("保护相位：专放主干左转转向路径"));
			PhaseB.bCanToggle = false;
			PhaseB.bEnabled = true;
			PhaseB.GreenDuration = 14.0f;
			PhaseB.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseB, GroupASide0, LeftTurnMask);
			AddSideRuleIfValid(PhaseB, GroupASide1, LeftTurnMask);
			OutPlan.Phases.Add(MoveTemp(PhaseB));

			FSignalPhaseConfig PhaseC;
			PhaseC.PhaseId = TEXT("PhaseC_EW");
			PhaseC.DisplayName = FText::FromString(TEXT("相位 C · 横向双向放行"));
			PhaseC.Description = FText::FromString(TEXT("放行横向路口边合法转向路径"));
			PhaseC.bCanToggle = false;
			PhaseC.bEnabled = true;
			PhaseC.GreenDuration = 22.0f;
			PhaseC.ClearanceDuration = 3.0f;
			for (const int32 CrossSide : GroupBSides)
			{
				AddSideRuleIfValid(PhaseC, CrossSide, AllTurnsMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseC));
		}
	}
	else if (SideCount == 3)
	{
		const int32 SafeAlone = (AloneSide >= 0 && AloneSide < 3) ? AloneSide : 2;
		TArray<int32> MainSides;
		for (int32 SideIdx = 0; SideIdx < 3; ++SideIdx)
		{
			if (SideIdx != SafeAlone)
			{
				MainSides.Add(SideIdx);
			}
		}

		if (EffectiveTemplate == ESignalPlanTemplate::SymmetricTwoPhase)
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_MainAll");
			PhaseA.DisplayName = FText::FromString(TEXT("相位 A · 干道双向全向"));
			PhaseA.GreenDuration = 28.0f;
			PhaseA.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : MainSides)
			{
				AddSideRuleIfValid(PhaseA, SideIdx, AllTurnsMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_Branch");
			PhaseB.DisplayName = FText::FromString(FString::Printf(TEXT("相位 B · 支路 边 %d"), SafeAlone));
			PhaseB.GreenDuration = 20.0f;
			PhaseB.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseB, SafeAlone, AllTurnsMask);
			OutPlan.Phases.Add(MoveTemp(PhaseB));
		}
		else
		{
			FSignalPhaseConfig PhaseA;
			PhaseA.PhaseId = TEXT("PhaseA_Main");
			PhaseA.DisplayName = FText::FromString(TEXT("相位 A · 干道直行与右转"));
			PhaseA.Description = FText::FromString(TEXT("放行丁字路口干道对向直右转向路径"));
			PhaseA.GreenDuration = 28.0f;
			PhaseA.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : MainSides)
			{
				AddSideRuleIfValid(PhaseA, SideIdx, StraightRightMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseA));

			FSignalPhaseConfig PhaseB;
			PhaseB.PhaseId = TEXT("PhaseB_MainLeft");
			PhaseB.DisplayName = FText::FromString(TEXT("相位 B · 干道独立左转保护"));
			PhaseB.Description = FText::FromString(TEXT("保护相位：专放干道左转转向路径"));
			PhaseB.bCanToggle = false;
			PhaseB.bEnabled = true;
			PhaseB.GreenDuration = 14.0f;
			PhaseB.ClearanceDuration = 3.0f;
			for (const int32 SideIdx : MainSides)
			{
				AddSideRuleIfValid(PhaseB, SideIdx, LeftTurnMask);
			}
			OutPlan.Phases.Add(MoveTemp(PhaseB));

			FSignalPhaseConfig PhaseC;
			PhaseC.PhaseId = TEXT("PhaseC_Branch");
			PhaseC.DisplayName = FText::FromString(TEXT("相位 C · 支路放行"));
			PhaseC.Description = FText::FromString(TEXT("放行支路路口边合法转向路径"));
			PhaseC.GreenDuration = 22.0f;
			PhaseC.ClearanceDuration = 3.0f;
			AddSideRuleIfValid(PhaseC, SafeAlone, AllTurnsMask);
			OutPlan.Phases.Add(MoveTemp(PhaseC));
		}
	}
	else
	{
		FSignalPhaseConfig PhaseA;
		PhaseA.PhaseId = TEXT("PhaseA_All");
		PhaseA.DisplayName = FText::FromString(TEXT("相位 A · 双向放行"));
		PhaseA.Description = FText::FromString(TEXT("放行当前路口全部合法转向路径"));
		PhaseA.GreenDuration = 24.0f;
		PhaseA.ClearanceDuration = 3.0f;
		for (int32 SideIdx = 0; SideIdx < SideCount; ++SideIdx)
		{
			AddSideRuleIfValid(PhaseA, SideIdx, AllTurnsMask);
		}
		OutPlan.Phases.Add(MoveTemp(PhaseA));
	}

	return true;
}

bool UTrafficLightSubsystem::GetOrBuildIntersectionSignalPlan(int32 ZoneIndex, FIntersectionSignalPlan& OutPlan)
{
	if (const FIntersectionSignalPlan* Existing = ActiveSignalPlans.Find(ZoneIndex))
	{
		OutPlan = *Existing;
		return true;
	}
	if (!BuildDefaultLegalSignalPlan(ZoneIndex, OutPlan))
	{
		return false;
	}
	ActiveSignalPlans.Add(ZoneIndex, OutPlan);
	if (!ActiveSignalPlanRevisions.Contains(ZoneIndex))
	{
		ActiveSignalPlanRevisions.Add(ZoneIndex, NextSignalPlanRevision++);
	}
	RefreshZoneConflictCollisionCache(ZoneIndex);
	return true;
}

bool UTrafficLightSubsystem::DoesZoneNeedConflictCollisionCheck(const int32 ZoneIndex) const
{
	if (!ActiveSignalPlans.Contains(ZoneIndex))
	{
		// 无信号控制的路口始终存在交叉抢行风险，必须开启碰撞检测
		return true;
	}
	if (const bool* CachedNeed = ZoneConflictCollisionNeedMap.Find(ZoneIndex))
	{
		return *CachedNeed;
	}
	return true;
}

void UTrafficLightSubsystem::RefreshZoneConflictCollisionCache(const int32 ZoneIndex)
{
	const FIntersectionSignalPlan* Plan = ActiveSignalPlans.Find(ZoneIndex);
	if (!Plan)
	{
		ZoneConflictCollisionNeedMap.Remove(ZoneIndex);
		return;
	}

	// 检查是否存在清空期过短 (<1.5s) 的启用相位，避免换相尾车残留导致碰撞漏判
	bool bNeedsCheck = false;
	int32 EnabledPhaseCount = 0;
	for (const FSignalPhaseConfig& Phase : Plan->Phases)
	{
		if (!Phase.bEnabled)
		{
			continue;
		}
		++EnabledPhaseCount;
		if (Phase.ClearanceDuration < 1.5f)
		{
			bNeedsCheck = true;
			break;
		}
	}
	if (EnabledPhaseCount == 0)
	{
		bNeedsCheck = true;
	}

	if (!bNeedsCheck)
	{
		if (const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage())
		{
			FSignalPlanDiagnostics Diag;
			if (AnalyzeSignalPlanDiagnostics(*Storage, *Plan, Diag))
			{
				bNeedsCheck = Diag.HasConflicts();
			}
			else
			{
				bNeedsCheck = true;
			}
		}
		else
		{
			bNeedsCheck = true;
		}
	}

	ZoneConflictCollisionNeedMap.Add(ZoneIndex, bNeedsCheck);
}

bool UTrafficLightSubsystem::ValidateSignalPlan(const FIntersectionSignalPlan& Plan, FString& OutError) const
{
	OutError.Reset();
	if (Plan.ZoneIndex < 0)
	{
		OutError = TEXT("无效路口编号，无法应用信号方案。");
		return false;
	}
	if (!FMath::IsFinite(Plan.CycleOffset))
	{
		OutError = TEXT("绿波相位差数值非法。");
		return false;
	}
	int32 EnabledCount = 0;
	for (const FSignalPhaseConfig& Phase : Plan.Phases)
	{
		if (!Phase.bEnabled)
		{
			continue;
		}
		++EnabledCount;
		if (!FMath::IsFinite(Phase.GreenDuration) || Phase.GreenDuration < 4.0f || Phase.GreenDuration > 90.0f)
		{
			OutError = FString::Printf(TEXT("%s 绿灯时长需在 4~90 秒之间。"), *Phase.DisplayName.ToString());
			return false;
		}
		if (!FMath::IsFinite(Phase.ClearanceDuration) || Phase.ClearanceDuration < 0.0f || Phase.ClearanceDuration > 10.0f)
		{
			OutError = FString::Printf(TEXT("%s 清空期时长需在 0~10 秒之间。"), *Phase.DisplayName.ToString());
			return false;
		}
	}
	if (EnabledCount <= 0)
	{
		OutError = TEXT("至少需要保留 1 个启用的信号相位。");
		return false;
	}
	if (Plan.GetTotalCycleDuration() <= 0.5f)
	{
		OutError = TEXT("信号总周期过短，请增加绿灯时长。");
		return false;
	}
	return true;
}

bool UTrafficLightSubsystem::ResolvePhaseOpenLanes(
	const FZoneGraphStorage& Storage,
	const FIntersectionSignalPlan& Plan,
	TArray<FResolvedSignalPhase>& OutResolved,
	TArray<int32>* OutAllControlledLanes) const
{
	OutResolved.Reset();
	if (OutAllControlledLanes)
	{
		OutAllControlledLanes->Reset();
	}

	if (!Storage.Zones.IsValidIndex(Plan.ZoneIndex))
	{
		return false;
	}

	const FZoneData& ZoneData = Storage.Zones[Plan.ZoneIndex];
	FIntersectionData LocalIntersection;
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		LocalIntersection.SideAddLane(&Storage, LaneIdx);
	}
	LocalIntersection.SideSortLanes(&Storage);

	TMap<int32, int32> LaneTurnMaskMap;
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		LaneTurnMaskMap.Add(LaneIdx, ResolveIntersectionLaneTurnMask(Storage, LocalIntersection, LaneIdx));
		if (OutAllControlledLanes)
		{
			OutAllControlledLanes->Add(LaneIdx);
		}
	}

	// 兼容旧版可开关独立保护相位（bCanToggle）：关闭时将左转规则合并至主相位
	TMap<int32, int32> DisabledToggleMasksBySide;
	for (const FSignalPhaseConfig& Phase : Plan.Phases)
	{
		if (Phase.bCanToggle && !Phase.bEnabled)
		{
			for (const FSignalPhaseMovementRule& Rule : Phase.Movements)
			{
				DisabledToggleMasksBySide.FindOrAdd(Rule.SideIndex, 0) |= Rule.AllowedTurnMask;
			}
		}
	}

	bool bMergedDisabledIntoFirstEnabled = false;
	for (int32 PhaseIdx = 0; PhaseIdx < Plan.Phases.Num(); ++PhaseIdx)
	{
		const FSignalPhaseConfig& Phase = Plan.Phases[PhaseIdx];
		if (!Phase.bEnabled)
		{
			continue;
		}

		FResolvedSignalPhase& Resolved = OutResolved.AddDefaulted_GetRef();
		Resolved.PhaseId = Phase.PhaseId;
		Resolved.SourcePhaseIndex = PhaseIdx;
		Resolved.GreenDuration = FMath::Max(0.0f, Phase.GreenDuration);
		Resolved.ClearanceDuration = FMath::Max(0.0f, Phase.ClearanceDuration);

		TMap<int32, int32> EffectiveMaskBySide;
		for (const FSignalPhaseMovementRule& Rule : Phase.Movements)
		{
			EffectiveMaskBySide.FindOrAdd(Rule.SideIndex, 0) |= Rule.AllowedTurnMask;
		}

		if (!bMergedDisabledIntoFirstEnabled && !DisabledToggleMasksBySide.IsEmpty())
		{
			bMergedDisabledIntoFirstEnabled = true;
			for (const TPair<int32, int32>& DisabledPair : DisabledToggleMasksBySide)
			{
				if (EffectiveMaskBySide.Contains(DisabledPair.Key))
				{
					EffectiveMaskBySide[DisabledPair.Key] |= DisabledPair.Value;
				}
			}
		}

		for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
		{
			const FZoneLaneData& LaneData = Storage.Lanes[LaneIdx];
			const int32* AllowedMask = EffectiveMaskBySide.Find(static_cast<int32>(LaneData.StartEntryId));
			if (AllowedMask == nullptr || *AllowedMask == 0)
			{
				continue;
			}
			const int32 LaneTurnMask = LaneTurnMaskMap.FindRef(LaneIdx);
			if ((LaneTurnMask & *AllowedMask) != 0)
			{
				Resolved.OpenLaneIndices.Add(LaneIdx);
			}
		}
	}

	return true;
}

bool UTrafficLightSubsystem::AnalyzeSignalPlanDiagnostics(
	const FZoneGraphStorage& Storage,
	const FIntersectionSignalPlan& Plan,
	FSignalPlanDiagnostics& OutDiagnostics,
	TArray<FResolvedSignalPhase>* OutResolved,
	TArray<int32>* OutAllControlledLanes) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficLightSubsystem_AnalyzeDiagnostics);
	OutDiagnostics = FSignalPlanDiagnostics();

	if (!Storage.Zones.IsValidIndex(Plan.ZoneIndex))
	{
		return false;
	}

	GetIntersectionEdgeAvailableTurns(Storage, Plan.ZoneIndex, OutDiagnostics.AvailableEdges);

	TArray<FResolvedSignalPhase> LocalResolved;
	TArray<int32> LocalAllControlled;
	if (!ResolvePhaseOpenLanes(Storage, Plan, LocalResolved, &LocalAllControlled))
	{
		return false;
	}
	if (OutResolved)
	{
		*OutResolved = LocalResolved;
	}
	if (OutAllControlledLanes)
	{
		*OutAllControlledLanes = LocalAllControlled;
	}

	const FZoneData& ZoneData = Storage.Zones[Plan.ZoneIndex];
	FIntersectionData LocalIntersection;
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		LocalIntersection.SideAddLane(&Storage, LaneIdx);
	}
	LocalIntersection.SideSortLanes(&Storage);

	TMap<int32, int32> LaneTurnMaskMap;
	TMap<FIntPoint, int32> SlotTurnMaskMap; // (SideIndex, SourceSlotIndex) -> SlotAvailableMask
	for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
	{
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		const int32 TurnMask = ResolveIntersectionLaneTurnMask(Storage, LocalIntersection, LaneIdx);
		LaneTurnMaskMap.Add(LaneIdx, TurnMask);
		if (TurnMask != 0)
		{
			SlotTurnMaskMap.FindOrAdd(FIntPoint(static_cast<int32>(Lane.StartEntryId), static_cast<int32>(Lane.SourceSlotIndex)), 0) |= TurnMask;
		}
	}

	// 1. 几何冲突检测（两两放行转向路径求交）
	TSet<FString> DeduplicatedConflictKeys;
	for (const FResolvedSignalPhase& Resolved : LocalResolved)
	{
		const int32 PhaseIdx = Resolved.SourcePhaseIndex;
		const TArray<int32>& OpenLanes = Resolved.OpenLaneIndices;
		for (int32 i = 0; i < OpenLanes.Num(); ++i)
		{
			const int32 LaneIdxA = OpenLanes[i];
			const FZoneLaneData& LaneA = Storage.Lanes[LaneIdxA];
			const int32 TurnA = LaneTurnMaskMap.FindRef(LaneIdxA);
			const int32 SideA = static_cast<int32>(LaneA.StartEntryId);

			for (int32 j = i + 1; j < OpenLanes.Num(); ++j)
			{
				const int32 LaneIdxB = OpenLanes[j];
				const FZoneLaneData& LaneB = Storage.Lanes[LaneIdxB];
				const int32 SideB = static_cast<int32>(LaneB.StartEntryId);
				if (SideA == SideB)
				{
					continue;
				}
				const int32 TurnB = LaneTurnMaskMap.FindRef(LaneIdxB);
				FVector HitPoint = FVector::ZeroVector;
				if (!DoLanesGeometricallyConflict(Storage, LaneIdxA, LaneIdxB, HitPoint))
				{
					continue;
				}

				const int32 LoSide = (SideA < SideB || (SideA == SideB && TurnA <= TurnB)) ? SideA : SideB;
				const int32 LoTurn = (SideA < SideB || (SideA == SideB && TurnA <= TurnB)) ? TurnA : TurnB;
				const int32 HiSide = (SideA < SideB || (SideA == SideB && TurnA <= TurnB)) ? SideB : SideA;
				const int32 HiTurn = (SideA < SideB || (SideA == SideB && TurnA <= TurnB)) ? TurnB : TurnA;
				const FString Key = FString::Printf(TEXT("%d_%d_%d_%d_%d"), PhaseIdx, LoSide, LoTurn, HiSide, HiTurn);

				FSignalPhaseConflictInfo& Info = OutDiagnostics.Conflicts.AddDefaulted_GetRef();
				Info.PhaseIndex = PhaseIdx;
				Info.SideA = SideA;
				Info.TurnFlagA = TurnA;
				Info.SideB = SideB;
				Info.TurnFlagB = TurnB;
				Info.LaneIndexA = LaneIdxA;
				Info.LaneIndexB = LaneIdxB;
				Info.WorldIntersectionPoint = HitPoint;

				if (!DeduplicatedConflictKeys.Contains(Key))
				{
					DeduplicatedConflictKeys.Add(Key);
					const TCHAR PhaseLetter = static_cast<TCHAR>(TEXT('A') + PhaseIdx);
					OutDiagnostics.WarningMessages.Add(FText::FromString(FString::Printf(
						TEXT("⚠ 冲突警告：相位 %c 中 边%d%s × 边%d%s 交叉/合流，应用运行可能引发碰撞"),
						PhaseLetter,
						SideA,
						*TrafficSignalUtils::GetSingleTurnFlagDisplayName(TurnA),
						SideB,
						*TrafficSignalUtils::GetSingleTurnFlagDisplayName(TurnB))));
				}
			}
		}

		// 2. 混行进口道阻塞提醒
		if (Plan.Phases.IsValidIndex(PhaseIdx))
		{
			const FSignalPhaseConfig& PhaseCfg = Plan.Phases[PhaseIdx];
			for (const TPair<FIntPoint, int32>& SlotPair : SlotTurnMaskMap)
			{
				const int32 SlotAvail = SlotPair.Value;
				if (FMath::CountBits(static_cast<uint32>(SlotAvail)) < 2)
				{
					continue;
				}
				const int32 SideIdx = SlotPair.Key.X;
				const int32 PhaseSideMask = PhaseCfg.GetSideAllowedTurnMask(SideIdx);
				const int32 OpenOnSlot = PhaseSideMask & SlotAvail;
				if (OpenOnSlot != 0 && OpenOnSlot != SlotAvail)
				{
					FSignalSharedLaneWarning& Warn = OutDiagnostics.SharedLaneWarnings.AddDefaulted_GetRef();
					Warn.PhaseIndex = PhaseIdx;
					Warn.SideIndex = SideIdx;
					Warn.SourceSlotIndex = SlotPair.Key.Y;
					Warn.SlotAvailableMask = SlotAvail;
					Warn.PhaseAllowedMask = PhaseSideMask;

					const TCHAR PhaseLetter = static_cast<TCHAR>(TEXT('A') + PhaseIdx);
					OutDiagnostics.WarningMessages.Add(FText::FromString(FString::Printf(
						TEXT("● 混行提醒：相位 %c 边%d 进口道%d(%s)仅放行部分转向，禁行队首车可能阻塞后车"),
						PhaseLetter,
						SideIdx,
						SlotPair.Key.Y + 1,
						*TrafficSignalUtils::FormatTurnMaskSummary(SlotAvail))));
				}
			}
		}
	}

	// 3. 全周期漏放覆盖提醒
	TMap<int32, int32> CycleCoveredMaskBySide;
	for (const FSignalPhaseConfig& Phase : Plan.Phases)
	{
		if (!Phase.bEnabled)
		{
			continue;
		}
		for (const FSignalPhaseMovementRule& Rule : Phase.Movements)
		{
			CycleCoveredMaskBySide.FindOrAdd(Rule.SideIndex, 0) |= Rule.AllowedTurnMask;
		}
	}
	for (const FSignalEdgeAvailableTurns& Edge : OutDiagnostics.AvailableEdges)
	{
		const int32 Covered = CycleCoveredMaskBySide.FindRef(Edge.SideIndex);
		const int32 Uncovered = Edge.AvailableTurnMask & (~Covered);
		if (Uncovered != 0)
		{
			FSignalUncoveredTurnWarning& Uncov = OutDiagnostics.UncoveredTurns.AddDefaulted_GetRef();
			Uncov.SideIndex = Edge.SideIndex;
			Uncov.UncoveredTurnMask = Uncovered;
			OutDiagnostics.WarningMessages.Add(FText::FromString(FString::Printf(
				TEXT("● 覆盖提醒：边%d·%s 在整个周期内从未放行，来车将持续滞留"),
				Edge.SideIndex,
				*TrafficSignalUtils::FormatTurnMaskSummary(Uncovered))));
		}
	}

	return true;
}

void UTrafficLightSubsystem::SetIntersectionSignalPreviewOverride(
	const int32 ZoneIndex,
	const TMap<int32, int32>& OpenTurnMaskBySide,
	const bool bInClearance)
{
	if (ZoneIndex < 0)
	{
		return;
	}
	FSignalPreviewLampOverride& Override = PreviewLampOverrides.FindOrAdd(ZoneIndex);
	Override.bActive = true;
	Override.bInClearance = bInClearance;
	Override.OpenTurnMaskBySide = OpenTurnMaskBySide;
	NotifyIntersectionSignalStateChanged(ZoneIndex);
}

void UTrafficLightSubsystem::ClearIntersectionSignalPreviewOverride(const int32 ZoneIndex)
{
	if (ZoneIndex == INDEX_NONE)
	{
		TArray<int32> ClearedZones;
		PreviewLampOverrides.GetKeys(ClearedZones);
		PreviewLampOverrides.Empty();
		for (const int32 ZoneIdx : ClearedZones)
		{
			NotifyIntersectionSignalStateChanged(ZoneIdx);
		}
		return;
	}

	if (PreviewLampOverrides.Remove(ZoneIndex) > 0)
	{
		NotifyIntersectionSignalStateChanged(ZoneIndex);
	}
}

bool UTrafficLightSubsystem::GetIntersectionSignalPreviewOverride(const int32 ZoneIndex, FSignalPreviewLampOverride& OutOverride) const
{
	if (const FSignalPreviewLampOverride* Found = PreviewLampOverrides.Find(ZoneIndex))
	{
		if (Found->bActive)
		{
			OutOverride = *Found;
			return true;
		}
	}
	return false;
}

bool UTrafficLightSubsystem::EvaluateSignalPlanAtTime(
	const FIntersectionSignalPlan& Plan,
	const TArray<FResolvedSignalPhase>& ResolvedPhases,
	double SimTime,
	FIntersectionSignalRuntimeState& OutState,
	TArray<int32>& OutOpenLanes)
{
	OutOpenLanes.Reset();
	OutState = FIntersectionSignalRuntimeState();
	OutState.ZoneIndex = Plan.ZoneIndex;

	double TotalCycle = 0.0;
	for (const FResolvedSignalPhase& Phase : ResolvedPhases)
	{
		TotalCycle += static_cast<double>(FMath::Max(0.0f, Phase.GreenDuration))
			+ static_cast<double>(FMath::Max(0.0f, Phase.ClearanceDuration));
	}
	if (ResolvedPhases.IsEmpty() || TotalCycle <= 1e-4)
	{
		return false;
	}

	const double RawOffsetTime = SimTime - static_cast<double>(Plan.CycleOffset);
	double CyclePos = FMath::Fmod(FMath::Fmod(RawOffsetTime, TotalCycle) + TotalCycle, TotalCycle);
	if (CyclePos >= TotalCycle)
	{
		CyclePos = 0.0;
	}

	OutState.TotalCycleSeconds = static_cast<float>(TotalCycle);
	double Cursor = 0.0;
	for (int32 Index = 0; Index < ResolvedPhases.Num(); ++Index)
	{
		const FResolvedSignalPhase& Phase = ResolvedPhases[Index];
		const double Green = static_cast<double>(FMath::Max(0.0f, Phase.GreenDuration));
		const double Clearance = static_cast<double>(FMath::Max(0.0f, Phase.ClearanceDuration));
		const double SegmentTotal = Green + Clearance;

		if (CyclePos < Cursor + SegmentTotal || Index == ResolvedPhases.Num() - 1)
		{
			const double LocalPos = FMath::Max(0.0, CyclePos - Cursor);
			OutState.ActivePhaseIndex = Phase.SourcePhaseIndex;
			OutState.ActivePhaseId = Phase.PhaseId;
			OutState.bValid = true;
			if (LocalPos < Green || Clearance <= 1e-4)
			{
				OutState.bInClearance = false;
				OutState.RemainingSeconds = static_cast<float>(FMath::Max(0.0, Green - LocalPos));
				OutOpenLanes = Phase.OpenLaneIndices;
			}
			else
			{
				OutState.bInClearance = true;
				OutState.RemainingSeconds = static_cast<float>(FMath::Max(0.0, SegmentTotal - LocalPos));
			}
			return true;
		}
		Cursor += SegmentTotal;
	}
	return false;
}

bool UTrafficLightSubsystem::RequestApplyIntersectionSignalPlan(int32 ZoneIndex, const FIntersectionSignalPlan& NewPlan, FString& OutError)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("信号配时更新必须在游戏线程提交。");
		return false;
	}

	FIntersectionSignalPlan SanitizedPlan = NewPlan;
	SanitizedPlan.ZoneIndex = ZoneIndex;
	if (!ValidateSignalPlan(SanitizedPlan, OutError))
	{
		return false;
	}

	PendingSignalPlanUpdates.Add(ZoneIndex, MoveTemp(SanitizedPlan));

	UWorld* World = GetWorld();
	UMassEntitySubsystem* MassEntities = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	FMassEntityManager* EntityManager = MassEntities ? &MassEntities->GetMutableEntityManager() : nullptr;
	if (!EntityManager || !EntityManager->IsProcessing())
	{
		FlushPendingSignalPlanUpdates(EntityManager);
	}
	return true;
}

void UTrafficLightSubsystem::FlushPendingSignalPlanUpdates(FMassEntityManager* EntityManager)
{
	if (PendingSignalPlanUpdates.IsEmpty() || !IsInGameThread())
	{
		return;
	}

	if (!ZoneGraphStorage)
	{
		ZoneGraphStorage = ResolveActiveZoneGraphStorage();
	}

	TMap<int32, FIntersectionSignalPlan> Updates = MoveTemp(PendingSignalPlanUpdates);
	PendingSignalPlanUpdates.Empty();

	for (TPair<int32, FIntersectionSignalPlan>& Pair : Updates)
	{
		const int32 ZoneIndex = Pair.Key;
		FIntersectionSignalPlan& Plan = Pair.Value;
		if (ZoneGraphStorage)
		{
			SanitizeSignalPlanForStorage(*ZoneGraphStorage, Plan);
		}
		const uint64 NewRevision = NextSignalPlanRevision++;
		ActiveSignalPlans.Add(ZoneIndex, Plan);
		ActiveSignalPlanRevisions.Add(ZoneIndex, NewRevision);
		RefreshZoneConflictCollisionCache(ZoneIndex);

		TArray<FResolvedSignalPhase> Resolved;
		if (ZoneGraphStorage)
		{
			ResolvePhaseOpenLanes(*ZoneGraphStorage, Plan, Resolved);
			EnsureLazyIntersectionDataForZone(ZoneIndex);
			SubsystemDrivenZones.Add(ZoneIndex);
		}

		FIntersectionSignalRuntimeState RuntimeState;
		TArray<int32> OpenLanes;
		const bool bHasRuntimeState = EvaluateSignalPlanAtTime(Plan, Resolved, SignalSimTimeSeconds, RuntimeState, OpenLanes);

		if (EntityManager)
		{
			if (const FMassEntityHandle* Handle = ZoneEntityHandleMap.Find(ZoneIndex))
			{
				if (EntityManager->IsEntityValid(*Handle) && EntityManager->IsEntityActive(*Handle))
				{
					if (FTrafficLightFragment* Frag = EntityManager->GetFragmentDataPtr<FTrafficLightFragment>(*Handle))
					{
						Frag->bUseSignalPlan = true;
						Frag->ActiveSignalPlan = Plan;
						Frag->ResolvedPhases = Resolved;
						Frag->AppliedPlanRevision = NewRevision;
						if (bHasRuntimeState)
						{
							Frag->ActivePlanPhaseIndex = RuntimeState.ActivePhaseIndex;
							Frag->bActivePlanInClearance = RuntimeState.bInClearance;
							Frag->TimeInDuration = RuntimeState.RemainingSeconds;
							Frag->CurrentPhase = RuntimeState.ActivePhaseId;
						}
					}
				}
			}
		}

		if (bHasRuntimeState && IntersectionDatas.Contains(ZoneIndex))
		{
			LastSubsystemRuntimeStates.Add(ZoneIndex, RuntimeState);
			SetPhaseLanesOpenedWithState(ZoneIndex, OpenLanes, RuntimeState.bInClearance);
			NotifyIntersectionSignalStateChanged(ZoneIndex);
		}

		OnIntersectionSignalPlanApplied.Broadcast(ZoneIndex);
	}
}

bool UTrafficLightSubsystem::GetIntersectionRuntimeState(int32 ZoneIndex, FIntersectionSignalRuntimeState& OutState) const
{
	OutState = FIntersectionSignalRuntimeState();
	const FIntersectionSignalPlan* Plan = ActiveSignalPlans.Find(ZoneIndex);
	const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage();
	if (!Plan || !Storage)
	{
		return false;
	}
	TArray<FResolvedSignalPhase> Resolved;
	if (!ResolvePhaseOpenLanes(*Storage, *Plan, Resolved))
	{
		return false;
	}
	TArray<int32> OpenLanes;
	return EvaluateSignalPlanAtTime(*Plan, Resolved, SignalSimTimeSeconds, OutState, OpenLanes);
}

bool UTrafficLightSubsystem::QueryEdgeSignalCountdownState(
	const int32 ZoneIndex,
	const int32 EntryId,
	const int32 AllowedTurnsMask,
	FEdgeSignalCountdownSnapshot& OutSnapshot) const
{
	OutSnapshot = FEdgeSignalCountdownSnapshot();
	const int32 EffectiveAllowedMask = (AllowedTurnsMask != 0)
		? AllowedTurnsMask
		: (static_cast<int32>(EZoneLaneTurnFlags::Straight)
			| static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)
			| static_cast<int32>(EZoneLaneTurnFlags::RightTurn));

	FSignalPreviewLampOverride PreviewOverride;
	if (GetIntersectionSignalPreviewOverride(ZoneIndex, PreviewOverride))
	{
		OutSnapshot.bValid = true;
		OutSnapshot.bIsPreview = true;
		OutSnapshot.bInClearance = PreviewOverride.bInClearance;
		OutSnapshot.PrimaryRemainingSeconds = -1;
		if (PreviewOverride.bInClearance)
		{
			OutSnapshot.PrimaryState = ELaneSignalState::Yellow;
			OutSnapshot.OpenTurnMask = 0;
		}
		else
		{
			OutSnapshot.OpenTurnMask = PreviewOverride.OpenTurnMaskBySide.FindRef(EntryId) & EffectiveAllowedMask;
			OutSnapshot.PrimaryState = (OutSnapshot.OpenTurnMask != 0)
				? ELaneSignalState::Green
				: ELaneSignalState::Red;
		}
		return true;
	}

	if (const FIntersectionSignalPlan* Plan = ActiveSignalPlans.Find(ZoneIndex))
	{
		struct FEnabledPhaseRef
		{
			int32 SourceIndex = INDEX_NONE;
			const FSignalPhaseConfig* Config = nullptr;
			double Green = 0.0;
			double Clearance = 0.0;
		};

		TArray<FEnabledPhaseRef, TInlineAllocator<8>> EnabledPhases;
		double TotalCycle = 0.0;
		for (int32 Idx = 0; Idx < Plan->Phases.Num(); ++Idx)
		{
			const FSignalPhaseConfig& Phase = Plan->Phases[Idx];
			if (!Phase.bEnabled)
			{
				continue;
			}
			const double Green = static_cast<double>(FMath::Max(0.0f, Phase.GreenDuration));
			const double Clearance = static_cast<double>(FMath::Max(0.0f, Phase.ClearanceDuration));
			const double SegTotal = Green + Clearance;
			if (SegTotal <= 1e-4)
			{
				continue;
			}
			FEnabledPhaseRef& Ref = EnabledPhases.AddDefaulted_GetRef();
			Ref.SourceIndex = Idx;
			Ref.Config = &Phase;
			Ref.Green = Green;
			Ref.Clearance = Clearance;
			TotalCycle += SegTotal;
		}

		if (EnabledPhases.Num() > 0 && TotalCycle > 1e-4)
		{
			const double RawOffsetTime = SignalSimTimeSeconds - static_cast<double>(Plan->CycleOffset);
			double CyclePos = FMath::Fmod(FMath::Fmod(RawOffsetTime, TotalCycle) + TotalCycle, TotalCycle);
			if (CyclePos >= TotalCycle)
			{
				CyclePos = 0.0;
			}

			double Cursor = 0.0;
			int32 ActiveEnabledIdx = 0;
			double LocalPos = 0.0;
			for (int32 EIdx = 0; EIdx < EnabledPhases.Num(); ++EIdx)
			{
				const double SegTotal = EnabledPhases[EIdx].Green + EnabledPhases[EIdx].Clearance;
				if (CyclePos < Cursor + SegTotal || EIdx == EnabledPhases.Num() - 1)
				{
					ActiveEnabledIdx = EIdx;
					LocalPos = FMath::Max(0.0, CyclePos - Cursor);
					break;
				}
				Cursor += SegTotal;
			}

			const FEnabledPhaseRef& ActiveRef = EnabledPhases[ActiveEnabledIdx];
			const double SegTotal = ActiveRef.Green + ActiveRef.Clearance;
			const bool bInClearance = (LocalPos >= ActiveRef.Green) && (ActiveRef.Clearance > 1e-4);

			OutSnapshot.bValid = true;
			OutSnapshot.ActivePhaseIndex = ActiveRef.SourceIndex;
			OutSnapshot.ActivePhaseId = ActiveRef.Config->PhaseId;
			OutSnapshot.bInClearance = bInClearance;

			const int32 ActiveEdgeOpenMask = ActiveRef.Config->GetSideAllowedTurnMask(EntryId) & EffectiveAllowedMask;
			if (bInClearance)
			{
				OutSnapshot.PrimaryState = ELaneSignalState::Yellow;
				OutSnapshot.OpenTurnMask = 0;
				OutSnapshot.PrimaryRemainingSeconds = FMath::Clamp(FMath::CeilToInt(FMath::Max(0.0, SegTotal - LocalPos)), 0, 99);
				return true;
			}

			if (ActiveEdgeOpenMask != 0)
			{
				OutSnapshot.PrimaryState = ELaneSignalState::Green;
				OutSnapshot.OpenTurnMask = ActiveEdgeOpenMask;
				OutSnapshot.PrimaryRemainingSeconds = FMath::Clamp(FMath::CeilToInt(FMath::Max(0.0, ActiveRef.Green - LocalPos)), 0, 99);
				return true;
			}

			// 红灯期间：累计当前相位剩余时间（绿剩余+清空）与后续连续未放行相位直到下一次放行
			OutSnapshot.PrimaryState = ELaneSignalState::Red;
			OutSnapshot.OpenTurnMask = 0;
			double WaitSeconds = FMath::Max(0.0, SegTotal - LocalPos);
			bool bFoundFutureGreen = false;
			for (int32 Step = 1; Step < EnabledPhases.Num(); ++Step)
			{
				const FEnabledPhaseRef& NextRef = EnabledPhases[(ActiveEnabledIdx + Step) % EnabledPhases.Num()];
				if ((NextRef.Config->GetSideAllowedTurnMask(EntryId) & EffectiveAllowedMask) != 0)
				{
					bFoundFutureGreen = true;
					break;
				}
				WaitSeconds += NextRef.Green + NextRef.Clearance;
			}
			OutSnapshot.PrimaryRemainingSeconds = bFoundFutureGreen
				? FMath::Clamp(FMath::CeilToInt(WaitSeconds), 0, 99)
				: -1;
			return true;
		}
	}

	// 兜底：无 ActiveSignalPlans 时退化为直接从 IntersectionDatas + 快照读取红/黄/绿灯与开放流向
	if (const FIntersectionData* IntersectionData = IntersectionDatas.Find(ZoneIndex))
	{
		const FSide* MatchedSide = nullptr;
		for (const FSide& CandidateSide : IntersectionData->Sides)
		{
			if (CandidateSide.EntryIndex.Contains(static_cast<uint8>(EntryId)))
			{
				MatchedSide = &CandidateSide;
				break;
			}
		}
		if (!MatchedSide && IntersectionData->Sides.IsValidIndex(EntryId))
		{
			MatchedSide = &IntersectionData->Sides[EntryId];
		}

		if (MatchedSide && MatchedSide->Lanes.Num() > 0)
		{
			bool bAnyGreen = false;
			bool bAnyYellow = false;
			for (const int32 LaneIdx : MatchedSide->Lanes)
			{
				const ELaneSignalState FastState = QueryLaneSignalStateFast(LaneIdx);
				if (FastState == ELaneSignalState::Green || (FastState == ELaneSignalState::Uncontrolled && IntersectionData->OpenLanes.FindRef(LaneIdx)))
				{
					bAnyGreen = true;
				}
				else if (FastState == ELaneSignalState::Yellow)
				{
					bAnyYellow = true;
				}
			}

			int32 OpenMask = 0;
			for (auto It = MatchedSide->TurnTypeToLanes.CreateConstIterator(); It; ++It)
			{
				const int32 LaneIdx = It.Value();
				const ELaneSignalState FastState = QueryLaneSignalStateFast(LaneIdx);
				if (FastState == ELaneSignalState::Green || (FastState == ELaneSignalState::Uncontrolled && IntersectionData->OpenLanes.FindRef(LaneIdx)))
				{
					OpenMask |= TrafficSignalUtils::TurnTypeToTurnFlags(It.Key());
				}
			}

			OutSnapshot.bValid = true;
			OutSnapshot.bInClearance = (!bAnyGreen && bAnyYellow);
			OutSnapshot.OpenTurnMask = OpenMask & EffectiveAllowedMask;
			OutSnapshot.PrimaryState = bAnyGreen
				? ELaneSignalState::Green
				: (bAnyYellow ? ELaneSignalState::Yellow : ELaneSignalState::Red);
			OutSnapshot.PrimaryRemainingSeconds = -1;
			return true;
		}
	}

	return false;
}

void UTrafficLightSubsystem::RebindActiveSignalPlansAfterGraphRebuild()
{
	if (!IsInGameThread())
	{
		return;
	}

	ZoneGraphStorage = ResolveActiveZoneGraphStorage();
	if (!ZoneGraphStorage)
	{
		return;
	}

	TMap<int32, FMassEntityHandle> SavedZoneEntities = ZoneEntityHandleMap;
	const bool bHasTagFilter =
		IntersectionTagFilter.AnyTags != FZoneGraphTagMask::None
		|| IntersectionTagFilter.AllTags != FZoneGraphTagMask::None
		|| IntersectionTagFilter.NotTags != FZoneGraphTagMask::None;
	if (!IntersectionDatas.IsEmpty())
	{
		if (bHasTagFilter)
		{
			BuildIntersectionsData(IntersectionTagFilter);
		}
		else
		{
			TArray<int32> PreviousZones;
			IntersectionDatas.GetKeys(PreviousZones);
			IntersectionDatas.Empty();
			for (const int32 ZoneIdx : PreviousZones)
			{
				EnsureLazyIntersectionDataForZone(ZoneIdx);
			}
		}
		ZoneEntityHandleMap = MoveTemp(SavedZoneEntities);
	}

	UWorld* World = GetWorld();
	UMassEntitySubsystem* MassEntities = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	FMassEntityManager* EntityManager = MassEntities ? &MassEntities->GetMutableEntityManager() : nullptr;

	for (TPair<int32, FIntersectionSignalPlan>& Pair : ActiveSignalPlans)
	{
		const int32 ZoneIndex = Pair.Key;
		FIntersectionSignalPlan& Plan = Pair.Value;
		SanitizeSignalPlanForStorage(*ZoneGraphStorage, Plan);
		TArray<FResolvedSignalPhase> Resolved;
		ResolvePhaseOpenLanes(*ZoneGraphStorage, Plan, Resolved);

		FIntersectionSignalRuntimeState RuntimeState;
		TArray<int32> OpenLanes;
		const bool bHasRuntimeState = EvaluateSignalPlanAtTime(Plan, Resolved, SignalSimTimeSeconds, RuntimeState, OpenLanes);

		if (EntityManager && !EntityManager->IsProcessing())
		{
			if (const FMassEntityHandle* Handle = ZoneEntityHandleMap.Find(ZoneIndex))
			{
				if (EntityManager->IsEntityValid(*Handle) && EntityManager->IsEntityActive(*Handle))
				{
					if (FTrafficLightFragment* Frag = EntityManager->GetFragmentDataPtr<FTrafficLightFragment>(*Handle))
					{
						Frag->bUseSignalPlan = true;
						Frag->ActiveSignalPlan = Plan;
						Frag->ResolvedPhases = Resolved;
						if (bHasRuntimeState)
						{
							Frag->ActivePlanPhaseIndex = RuntimeState.ActivePhaseIndex;
							Frag->bActivePlanInClearance = RuntimeState.bInClearance;
							Frag->TimeInDuration = RuntimeState.RemainingSeconds;
							Frag->CurrentPhase = RuntimeState.ActivePhaseId;
						}
					}
				}
			}
		}

		if (bHasRuntimeState)
		{
			if (!IntersectionDatas.Contains(ZoneIndex) && SubsystemDrivenZones.Contains(ZoneIndex))
			{
				EnsureLazyIntersectionDataForZone(ZoneIndex);
			}
			if (IntersectionDatas.Contains(ZoneIndex))
			{
				LastSubsystemRuntimeStates.Add(ZoneIndex, RuntimeState);
				SetPhaseLanesOpenedWithState(ZoneIndex, OpenLanes, RuntimeState.bInClearance);
				NotifyIntersectionSignalStateChanged(ZoneIndex);
			}
		}
		RefreshZoneConflictCollisionCache(ZoneIndex);
	}
	RebuildSignalSnapshotTable(ZoneGraphStorage);
}

bool UTrafficLightSubsystem::HasLegacyUnrebindableSignalBindings() const
{
	if (!CrossPhaseLaneInfor.IsEmpty() || !CrossEntityHandleMap.IsEmpty())
	{
		return true;
	}
	for (const TPair<int32, FIntersectionData>& Pair : IntersectionDatas)
	{
		if (!SubsystemDrivenZones.Contains(Pair.Key))
		{
			return true;
		}
	}
	return false;
}

int32 UTrafficLightSubsystem::EnsureAllIntersectionsSignalPlansActive(const FZoneGraphTagFilter& TagFilter)
{
	if (!IsInGameThread())
	{
		return 0;
	}

	const FZoneGraphStorage* Storage = ResolveActiveZoneGraphStorage();
	if (!Storage)
	{
		return 0;
	}
	ZoneGraphStorage = Storage;

	const bool bHasTagFilter =
		TagFilter.AnyTags != FZoneGraphTagMask::None
		|| TagFilter.AllTags != FZoneGraphTagMask::None
		|| TagFilter.NotTags != FZoneGraphTagMask::None;
	if (bHasTagFilter)
	{
		IntersectionTagFilter = TagFilter;
	}

	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
	TMap<int32, FZoneShapeType> ZoneToShapeType;
	TSet<int32> TransitionZones;
	if (UWorld* OwnerWorld = GetWorld())
	{
		for (TActorIterator<AZoneGraphData> It(OwnerWorld); It; ++It)
		{
			const AZoneGraphData* GraphData = *It;
			if (IsValid(GraphData) && &GraphData->GetStorage() == Storage)
			{
				const TArray<FZoneShapeSnapshot>& Snapshots = GraphData->GetShapeSnapshots();
				for (int32 SnapIdx = 0; SnapIdx < Snapshots.Num(); ++SnapIdx)
				{
					const int32 MappedZoneIdx = (Snapshots[SnapIdx].ZoneIndex != INDEX_NONE) ? Snapshots[SnapIdx].ZoneIndex : SnapIdx;
					ZoneToShapeType.Add(MappedZoneIdx, Snapshots[SnapIdx].ShapeType);
					if (Snapshots[SnapIdx].IsTransitionPolygon()
						|| (TransitionTag.IsValid() && Snapshots[SnapIdx].Tags.Contains(TransitionTag)))
					{
						TransitionZones.Add(MappedZoneIdx);
					}
				}
				break;
			}
		}
	}

	int32 ActivatedCount = 0;
	for (int32 ZoneIndex = 0; ZoneIndex < Storage->Zones.Num(); ++ZoneIndex)
	{
		const FZoneData& ZoneData = Storage->Zones[ZoneIndex];
		if (TransitionZones.Contains(ZoneIndex) || (TransitionTag.IsValid() && ZoneData.Tags.Contains(TransitionTag)))
		{
			continue;
		}
		bool bIsIntersection = false;
		if (bHasTagFilter)
		{
			bIsIntersection = TagFilter.Pass(ZoneData.Tags);
		}
		else if (const FZoneShapeType* ShapeType = ZoneToShapeType.Find(ZoneIndex))
		{
			bIsIntersection = (*ShapeType == FZoneShapeType::Polygon);
		}
		else
		{
			TSet<uint16> DistinctEntries;
			for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
			{
				if (Storage->Lanes.IsValidIndex(LaneIdx))
				{
					DistinctEntries.Add(Storage->Lanes[LaneIdx].StartEntryId);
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

		if (!ActiveSignalPlans.Contains(ZoneIndex))
		{
			FIntersectionSignalPlan Plan;
			if (BuildDefaultLegalSignalPlan(ZoneIndex, Plan))
			{
				FString ApplyError;
				if (RequestApplyIntersectionSignalPlan(ZoneIndex, Plan, ApplyError))
				{
					++ActivatedCount;
				}
			}
		}
		else
		{
			EnsureLazyIntersectionDataForZone(ZoneIndex);
			SubsystemDrivenZones.Add(ZoneIndex);
			++ActivatedCount;
		}
	}

	RebuildSignalSnapshotTable(Storage);
	return ActivatedCount;
}

