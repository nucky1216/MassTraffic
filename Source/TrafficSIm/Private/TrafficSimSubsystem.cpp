// Fill out your copyright notice in the Description page of Project Settings.


#include "TrafficSimSubsystem.h"
#include "RoadProceduralGen/RoadProceduralGeneratorActor.h"
#include "VehicleKinematicsFragment.h"
#include "CesiumGeoreference.h"
#include "EngineUtils.h"
#include "MassCommonFragments.h"
#include "ZoneGraphQuery.h"
#include "MassVehicleMovementFragment.h"
#include "MassSpawnerSubsystem.h"
#include "MassSpawnLocationProcessor.h"
#include "MassEntityQuery.h"
#include "MassEntitySubsystem.h"
#include "TrafficLightSubsystem.h"
#include "MassEntitySpawnDataGeneratorBase.h"
#include "VehicleDeletorProcessor.h"
#include "MassExecutor.h"
#include "LaneCongestionAdjustProcessor.h"
#include "ClearTagedEntitiesProcessor.h"
#include "Algo/MaxElement.h" 
#include "MassRepresentationSubsystem.h"
#include "TrafficCommonFragments.h"
#include "Engine/InstancedStaticMesh.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "MassActorSubsystem.h"
#include "MassRepresentationTypes.h"
#include "MassRepresentationFragments.h"
#include "MassVisualizationTrait.h"
#include "IntersectionConflictSolver.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadTrafficEditSubsystem.h"
#include "VehicleMovementProcessor.h"
#include "MassSimulationSubsystem.h"
#include "TrafficCollisionCrashSubsystem.h"
#include "TrafficSimulationStepProcessor.h"
#include "RoadChannelizationSplitter.h"
#include "VehicleKinematicsTrait.h"

static TAutoConsoleVariable<int32> CVarTrafficUseFixedStepSubstepping(
	TEXT("TrafficSim.Time.UseFixedStepSubstepping"),
	1,
	TEXT("是否使用固定步长子步驱动倍速仿真 (1=确定性固定步长子步, 0=单步直接乘倍速回退)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficFixedStepHz(
	TEXT("TrafficSim.Time.FixedStepHz"),
	60.0f,
	TEXT("交通仿真固定逻辑步频 (Hz)，默认 60Hz (StepDt=1/60s)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficMaxSubstepsPerFrame(
	TEXT("TrafficSim.Time.MaxSubstepsPerFrame"),
	16,
	TEXT("单帧允许执行的最大仿真子步数，防止低帧率卡顿引起螺旋积压"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficManagedSpawningEnable(
	TEXT("TrafficSim.ManagedSpawn.Enable"),
	1,
	TEXT("是否启用零 AMassSpawner 架构的托管确定性发车 (1=启用, 0=关闭)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficAutoCalibrateVehicleLength(
	TEXT("TrafficSim.Spawn.AutoCalibrateLengthFromMesh"),
	1,
	TEXT("是否自动从静态网格体 Bounds 校准逻辑车长 (1=启用, 0=仅使用资产手填 VehicleLength)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSplitCorridorAware(
	TEXT("TrafficSim.Follow.SplitCorridorAware"),
	1,
	TEXT("分流同源及极近车道跟驰是否启用真实2D前向投影与2D OBB横向走廊检测 (1=启用, 0=禁用)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficSimTransitionLookahead(
	TEXT("TrafficSim.Routing.TransitionLookahead"),
	1,
	TEXT("进入过渡段分叉口(RoadTransition)时是否启用前瞻选道(避死路/匹配期望转向/按排队长度均衡) (1=启用, 0=关闭)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficStagingDockRuntimeModeOverride(
	TEXT("TrafficSim.StagingDock.RuntimeMode"),
	-1,
	TEXT("运行态 3D 发车台模式覆盖 (-1=跟随配置, 0=FadeOutOnRun淡出隐藏, 1=LiveDispatchQueue实时滚动队列, 2=HeroGateOnly仅保留主角待发口)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarTrafficStagingDockMaxVisibleSlotsOverride(
	TEXT("TrafficSim.StagingDock.MaxVisibleSlotsPerGate"),
	-1,
	TEXT("每座 3D 发车台最大可视排队槽位数覆盖 (-1=跟随配置, >0 覆盖)"),
	ECVF_Default);

namespace
{
	struct FTransitionBranchEval
	{
		int32 LaneIndex = INDEX_NONE;
		int32 ReachabilityTier = 0;
		int32 DownstreamTurnMask = 0;
		int32 QueueLoad = 0;
	};

	bool FilterNextLaneCandidatesWithTransitionLookahead(
		const FZoneGraphStorage& Storage,
		const TMap<int32, TArray<FLaneVehicle>>& LaneToEntitiesMap,
		const TArray<int32>& CandidateLanes,
		const int32 DesiredTurnMask,
		TArray<int32>& OutFilteredCandidates)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(TrafficSim_ChooseNextLaneLookahead);
		OutFilteredCandidates.Reset();

		if (CVarTrafficSimTransitionLookahead.GetValueOnAnyThread() == 0 || CandidateLanes.Num() <= 1)
		{
			return false;
		}

		const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
		bool bHasTransitionCandidate = false;
		if (TransitionTag.IsValid())
		{
			for (const int32 CandIdx : CandidateLanes)
			{
				if (!Storage.Lanes.IsValidIndex(CandIdx))
				{
					continue;
				}
				const int32 ZoneIdx = Storage.Lanes[CandIdx].ZoneIndex;
				if (Storage.Zones.IsValidIndex(ZoneIdx) && Storage.Zones[ZoneIdx].Tags.Contains(TransitionTag))
				{
					bHasTransitionCandidate = true;
					break;
				}
			}
		}

		if (!bHasTransitionCandidate)
		{
			if (DesiredTurnMask != 0)
			{
				for (const int32 CandIdx : CandidateLanes)
				{
					if (!Storage.Lanes.IsValidIndex(CandIdx))
					{
						continue;
					}
					const int32 CandTurnMask = TrafficSignalUtils::SlotTypeToTurnFlags(Storage.Lanes[CandIdx].TurnType);
					if ((CandTurnMask & DesiredTurnMask) != 0)
					{
						OutFilteredCandidates.Add(CandIdx);
					}
				}
				return !OutFilteredCandidates.IsEmpty();
			}
			return false;
		}

		auto GetLaneVehicleCount = [&LaneToEntitiesMap](const int32 LaneIdx) -> int32
		{
			if (const TArray<FLaneVehicle>* Vehicles = LaneToEntitiesMap.Find(LaneIdx))
			{
				return Vehicles->Num();
			}
			return 0;
		};

		TArray<FTransitionBranchEval> Evaluations;
		Evaluations.Reserve(CandidateLanes.Num());
		int32 MaxTier = 0;

		for (const int32 CandIdx : CandidateLanes)
		{
			if (!Storage.Lanes.IsValidIndex(CandIdx))
			{
				continue;
			}

			FTransitionBranchEval Eval;
			Eval.LaneIndex = CandIdx;
			const int32 TransitionQueue = GetLaneVehicleCount(CandIdx);

			int32 ApproachReachableCount = 0;
			int32 MinApproachQueue = MAX_int32;
			bool bHasHop2Continuation = false;

			const FZoneLaneData& CandLane = Storage.Lanes[CandIdx];
			for (int32 LinkIdx = CandLane.LinksBegin; LinkIdx < CandLane.LinksEnd; ++LinkIdx)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}
				const FZoneLaneLinkData& Hop1Link = Storage.LaneLinks[LinkIdx];
				if (Hop1Link.Type != EZoneLaneLinkType::Outgoing || !Storage.Lanes.IsValidIndex(Hop1Link.DestLaneIndex))
				{
					continue;
				}

				const int32 ApproachLaneIdx = Hop1Link.DestLaneIndex;
				++ApproachReachableCount;
				MinApproachQueue = FMath::Min(MinApproachQueue, GetLaneVehicleCount(ApproachLaneIdx));

				const FZoneLaneData& ApproachLane = Storage.Lanes[ApproachLaneIdx];
				for (int32 Hop2LinkIdx = ApproachLane.LinksBegin; Hop2LinkIdx < ApproachLane.LinksEnd; ++Hop2LinkIdx)
				{
					if (!Storage.LaneLinks.IsValidIndex(Hop2LinkIdx))
					{
						continue;
					}
					const FZoneLaneLinkData& Hop2Link = Storage.LaneLinks[Hop2LinkIdx];
					if (Hop2Link.Type == EZoneLaneLinkType::Outgoing && Storage.Lanes.IsValidIndex(Hop2Link.DestLaneIndex))
					{
						bHasHop2Continuation = true;
						const FZoneLaneData& TurnLane = Storage.Lanes[Hop2Link.DestLaneIndex];
						Eval.DownstreamTurnMask |= TrafficSignalUtils::SlotTypeToTurnFlags(TurnLane.TurnType);
					}
				}
			}

			Eval.ReachabilityTier = bHasHop2Continuation ? 2 : ((ApproachReachableCount > 0) ? 1 : 0);
			Eval.QueueLoad = TransitionQueue + ((MinApproachQueue == MAX_int32) ? 0 : MinApproachQueue);
			MaxTier = FMath::Max(MaxTier, Eval.ReachabilityTier);
			Evaluations.Add(Eval);
		}

		if (Evaluations.IsEmpty())
		{
			return false;
		}

		TArray<FTransitionBranchEval> TierFiltered;
		TierFiltered.Reserve(Evaluations.Num());
		for (const FTransitionBranchEval& Eval : Evaluations)
		{
			if (Eval.ReachabilityTier == MaxTier)
			{
				TierFiltered.Add(Eval);
			}
		}

		TArray<FTransitionBranchEval> TurnFiltered;
		if (DesiredTurnMask != 0)
		{
			for (const FTransitionBranchEval& Eval : TierFiltered)
			{
				if ((Eval.DownstreamTurnMask & DesiredTurnMask) != 0)
				{
					TurnFiltered.Add(Eval);
				}
			}
		}
		const TArray<FTransitionBranchEval>& QueuePool = !TurnFiltered.IsEmpty() ? TurnFiltered : TierFiltered;

		int32 MinQueueLoad = MAX_int32;
		for (const FTransitionBranchEval& Eval : QueuePool)
		{
			MinQueueLoad = FMath::Min(MinQueueLoad, Eval.QueueLoad);
		}

		for (const FTransitionBranchEval& Eval : QueuePool)
		{
			if (Eval.QueueLoad == MinQueueLoad)
			{
				OutFilteredCandidates.Add(Eval.LaneIndex);
			}
		}

		return !OutFilteredCandidates.IsEmpty();
	}
}

DEFINE_LOG_CATEGORY(LogTrafficSim);




void UTrafficSimSubsystem::InitializeLaneToEntitiesMap()
{
	//TODO:: 高效的结合Processor来管理车道到车辆映射

	LaneToEntitiesMap.Empty();
	ActiveLaneChangeYieldRequests.Reset();
	if(!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("ZoneGraphStorage is not initialized! Cannot initialize lane to entities map."));
		return;
	}
	for (int32 i = 0;i< ZoneGraphStorage->Lanes.Num();i++)
	{
		LaneToEntitiesMap.Add(i, TArray<FLaneVehicle>());
	}
	CollectAdjMergeLanes();
}

int32 UTrafficSimSubsystem::ChooseNextLane(int32 CurLaneIndex, TArray<int32>& NextLanes, int32 DesiredTurnMask) const
{
	NextLanes.Reset();
	if (CurLaneIndex < 0)
	{
		UE_LOG(LogTrafficSim, VeryVerbose, TEXT("Invalid current lane index: %d"), CurLaneIndex);
		return -1;
	}
	if (!ZoneGraphStorage || !ZoneGraphStorage->Lanes.IsValidIndex(CurLaneIndex))
	{
		return -1;
	}

	const FZoneLaneData& CurLaneData = ZoneGraphStorage->Lanes[CurLaneIndex];
	const int32 FirstLink = CurLaneData.LinksBegin;
	const int32 EndLink = CurLaneData.LinksEnd;
	for (int32 LinkIndex = FirstLink; LinkIndex < EndLink; ++LinkIndex)
	{
		if (ZoneGraphStorage->LaneLinks.IsValidIndex(LinkIndex))
		{
			const FZoneLaneLinkData& LaneLink = ZoneGraphStorage->LaneLinks[LinkIndex];
			if (LaneLink.Type == EZoneLaneLinkType::Outgoing && ZoneGraphStorage->Lanes.IsValidIndex(LaneLink.DestLaneIndex))
			{
				NextLanes.Add(LaneLink.DestLaneIndex);
			}
		}
	}

	if (NextLanes.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Verbose, TEXT("Current lane:%d has no links, cannot choose next lane."), CurLaneIndex);
		return -1;
	}

	TArray<int32> FilteredCandidates;
	const bool bUseFiltered = FilterNextLaneCandidatesWithTransitionLookahead(
		*ZoneGraphStorage,
		LaneToEntitiesMap,
		NextLanes,
		DesiredTurnMask,
		FilteredCandidates)
		&& !FilteredCandidates.IsEmpty();

	const TArray<int32>& SelectionPool = bUseFiltered ? FilteredCandidates : NextLanes;
	if (SelectionPool.Num() == 1)
	{
		return SelectionPool[0];
	}
	return SelectionPool[FMath::RandHelper(SelectionPool.Num())];
}

void UTrafficSimSubsystem::FindEntityLaneByQuery(FBox QueryBox, FZoneGraphTagFilter& TagFilter, FZoneGraphLaneLocation& OutLaneLocation)
{
	float DistSq;

	bool bFound = UE::ZoneGraph::Query::FindNearestLane(
		*ZoneGraphStorage, QueryBox, TagFilter, OutLaneLocation, DistSq);

	if (!bFound)
	{
		UE_LOG(LogTemp, Warning, TEXT("No suitable lane found for QueryBox %s"), *QueryBox.ToString());
	}

}

void UTrafficSimSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	UE_LOG(LogTrafficSim, Log,TEXT("Subsystem Initializing.."));

	if (UMassSimulationSubsystem* MassSim = Collection.InitializeDependency<UMassSimulationSubsystem>())
	{
		MassSimulationSubsystem = MassSim;
		PrePhysicsPhaseStartHandle = MassSim->GetOnProcessingPhaseStarted(EMassProcessingPhase::PrePhysics)
			.AddUObject(this, &UTrafficSimSubsystem::HandleMassPrePhysicsStart);
	}

	//FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &UTrafficSimSubsystem::InitOnPostLoadMap);
	FWorldDelegates::OnWorldInitializedActors.AddUObject(this, &UTrafficSimSubsystem::InitOnPostLoadMap);

	//if(GetWorld()->IsEditorWorld())
	//{
	//	FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &UTrafficSimSubsystem::InitOnPostEditorWorld);
	//}
}

void UTrafficSimSubsystem::Deinitialize()
{
	if (UMassSimulationSubsystem* MassSim = MassSimulationSubsystem.Get())
	{
		MassSim->GetOnProcessingPhaseStarted(EMassProcessingPhase::PrePhysics).Remove(PrePhysicsPhaseStartHandle);
	}
	PrePhysicsPhaseStartHandle.Reset();
	MassSimulationSubsystem.Reset();
	StepProcessor = nullptr;
	bManagedSimulationRunning = false;
	ManagedSpawnSources.Empty();
	OwnedVehicleConfigTypes.Empty();
	CachedVehicleLengths.Empty();
	CachedVehicleWidths.Empty();
	CachedVehiclePreviewMeshes.Empty();
	ODRoutingTable.Reset();
	DispatchRuntime.Reset();
	ActiveDemandSchedule = FTrafficDemandSchedule();
	RunTelemetrySnapshot.Reset(0);
	bHasActiveDemandSchedule = false;
	SupplementGateCooldowns.Empty();
	NextSupplementVehicleSerial = 1;
	IntersectionConflicts.Empty();
	LaneToConflictIndices.Empty();
	RecordedCollisions.Empty();
	ReportedCollisionEntityPairs.Empty();
	EntityTemplates.Empty();
	ActiveSimulationConfig = nullptr;
	FWorldDelegates::OnWorldInitializedActors.RemoveAll(this);
	LaneToEntitiesMap.Empty();
	AdjMergeLanes.Empty();
	AdjSplitLanes.Empty();
	AdjProximityLanes.Empty();
	ZoneGraphStorage = nullptr;
	mutableZoneGraphSotrage = nullptr;
	ZoneGraphData = nullptr;
	ZoneGraphSubsystem = nullptr;
	World = nullptr;

	Super::Deinitialize();
}

void UTrafficSimSubsystem::GetZonesSeg(TArray<FVector> Points, FZoneGraphTag AnyTag,float Height, FDTRoadLanes& RoadLanes)
{
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTemp, Warning, TEXT("Get Invalid ZoneGraphStorage!"));
		return;
	}
	FZoneGraphTagFilter TagFilter;
	TagFilter.AnyTags.Add(AnyTag);

	TArray<int32> LaneIndiceSingle;
	TArray<TTuple<float, float>> StartEnd;
	UE::ZoneGraph::Query::FindNearestLanesBySeg(*ZoneGraphStorage, Points, Height, TagFilter, LaneIndiceSingle, StartEnd);

	//Debug Draw
	//for(int32 i=0;i< LaneIndiceSingle.Num();i++)
	//{
	//	FZoneGraphLaneLocation Start, End;
	//	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndiceSingle[i],StartEnd[i].Get<0>(), Start);
	//	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndiceSingle[i], StartEnd[i].Get<1>(), End);
	//	UE_LOG(LogTemp, Log, TEXT("LaneIndex:%d,Start:%f,End:%f"), LaneIndiceSingle[i], StartEnd[i].Get<0>(), StartEnd[i].Get<1>());
	//	DrawDebugDirectionalArrow(GetWorld(), Start.Position+FVector(0,0,300), End.Position + FVector(0, 0, 300), 3000, FColor::Blue, false, 30.f, 0, 35);
	//}
	for (int32 i=0;i<LaneIndiceSingle.Num() ;i++)
	{
		const FZoneLaneData& LaneData=ZoneGraphStorage->Lanes[LaneIndiceSingle[i]];
		const FZoneData& Zone = ZoneGraphStorage->Zones[LaneData.ZoneIndex];
	 
		FZoneSegLane SegLanes;
		SegLanes.StartDist=StartEnd[i].Get<0>();
		SegLanes.EndDist=StartEnd[i].Get<1>();

		TArray<int32>& VisitedLanes=SegLanes.Lanes;
		
		if(!Zone.Tags.Contains(ConnectorTag))
		{
			TQueue<int32> NeibourLanes;
			NeibourLanes.Enqueue(LaneIndiceSingle[i]);
			while(!NeibourLanes.IsEmpty())
			{
				int32 CurLaneIndex;
				NeibourLanes.Dequeue(CurLaneIndex);

				VisitedLanes.Add(CurLaneIndex);

				//if(1){
				//	FZoneGraphLaneLocation Start, End;
				//	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, CurLaneIndex, SegLanes.StartDist, Start);
				//	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, CurLaneIndex, SegLanes.EndDist, End);
				//	UE_LOG(LogTemp, Log, TEXT("		--**LaneIndex:%d,Start:%f,End:%f"), CurLaneIndex, StartEnd[i].Get<0>(), StartEnd[i].Get<1>());
				//	DrawDebugDirectionalArrow(GetWorld(), Start.Position + FVector(0, 0, 300), End.Position + FVector(0, 0, 300), 3000, FColor::Red, false, 15.f, 0, 35);
				//}
				
				const FZoneLaneData& CurLane = ZoneGraphStorage->Lanes[CurLaneIndex];

				for (int32 j = CurLane.LinksBegin; j < CurLane.LinksEnd; j++)
				{
					const FZoneLaneLinkData& LinkData = ZoneGraphStorage->LaneLinks[j];
					
					if (LinkData.Type == EZoneLaneLinkType::Adjacent && !LinkData.HasFlags(EZoneLaneLinkFlags::OppositeDirection))
					{
						if(!VisitedLanes.Contains(LinkData.DestLaneIndex))
						{
							NeibourLanes.Enqueue(LinkData.DestLaneIndex);
						}
					}
				}
			}
		}
		else {
			VisitedLanes.Add(LaneIndiceSingle[i]);
		}

		RoadLanes.ZoneSegLanes.Add(SegLanes);
		
	}
	
}

void UTrafficSimSubsystem::FillVehsOnLane(TArray<int32> LaneIndice, TArray<float> StartDist, TArray<float> EndDist, float CruiseSpeed, UPARAM(ref) FTagLaneFillGap& TagLaneFillGap,
	UPARAM(ref)TArray<FName>& VehIDs, UPARAM(ref)TArray<int32>& VehTypeIndice, TArray<FName>& UsedVehIDs, TArray<int32>& UsedVehTypes){
	const uint64 SpawnGeneration = GetTrafficSpawnGeneration();
	if (!IsTrafficSpawnRequestCurrent(SpawnGeneration))
	{
		return;
	}
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("ZoneGraphData is not initialized! Cannot fill vehicles on lane."));
		return;
	}
	if (VehicleConfigTypes.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("VehicleConfigTypes is empty! Cannot fill vehicles on lane."));
		return;
	}
	if (VehTypeIndice.Num() == 0 || VehIDs.Num()==0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("VehTypeIndice is empty! Cannot fill vehicles on lane."));
		return;
	}
	if (LaneIndice.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("LaneIndice is empty! Cannot fill vehicles on lane."));
		return;
	}
	if (VehTypeIndice.Num() != VehIDs.Num())
	{
		UE_LOG(LogTrafficSim, Error, TEXT("Type Num is not equal with IDs Num at LaneIndex:%d"));
		return;
	}


	TArray<float> VehLengths, PrefixSum;
	GetVehicleConfigs(VehLengths, PrefixSum);

	struct FVehInfo
	{
		FName VehID;
		FZoneGraphLaneLocation LaneLocation;
		int32 LaneIndex;
		FZoneGraphTagMask LaneTagMask;
		float DistAlongLane = 0.f;
	};
	TMultiMap<int32, FVehInfo> TypeToVehInfoMap;

	// TODO: 从配置中获取最小间距
	//float MinGap = 200.f, MaxGap = 350; 
	int32 LaneSearchIndex = LaneIndice.Num()-1;
	float DerivedDist = EndDist[LaneSearchIndex];
	
	FZoneGraphTagMask LaneTagMask = ZoneGraphStorage->Lanes[LaneIndice[LaneSearchIndex]].Tags;

	auto GetLaneGapByTag = [this, &TagLaneFillGap](FZoneGraphTagMask LaneTagMask, float& OutMinGap, float& OutMaxGap)
	{
		OutMinGap = 200.f;
		OutMaxGap = 350.f;
		for (const auto& Pair : TagLaneFillGap.TagedGaps)
		{
			if (LaneTagMask.Contains(Pair.Key))
			{
				OutMinGap = Pair.Value.MinValue;
				OutMaxGap = Pair.Value.MaxValue;
				return;
			}
		}
	};
	float MinGap, MaxGap;
	GetLaneGapByTag(LaneTagMask, MinGap, MaxGap);
	for (int32 i=0; VehTypeIndice.Num()>0 && LaneSearchIndex>=0;i++)
	{
		int32 TypeIndex = VehTypeIndice[0];
		if (!VehLengths.IsValidIndex(TypeIndex))
		{
			UE_LOG(LogTrafficSim, Warning, TEXT("Invalid vehicle type index %d.using as default index:0"), TypeIndex);
			TypeIndex = 0;
		}

		const float CurLength = VehLengths[TypeIndex];

		float RandomGap = 0;
		if (i == 0)
		{
			DerivedDist -= CurLength * 0.5f;
			RandomGap = FMath::FRandRange(0.0, 50.0);
		}
		else
		{
			const float PrevLength = VehLengths[UsedVehTypes.Last()];
			DerivedDist -= (PrevLength * 0.5f + CurLength * 0.5f);
			RandomGap = FMath::FRandRange(MinGap, MaxGap);
		}
		
		DerivedDist -= RandomGap;

		if (DerivedDist <= StartDist[LaneSearchIndex])
		{
			float offset = StartDist[LaneSearchIndex]- DerivedDist;
			if (LaneSearchIndex - 1 >= 0)
			{
				LaneSearchIndex--;
				DerivedDist = EndDist[LaneSearchIndex]- offset;

				LaneTagMask = ZoneGraphStorage->Lanes[LaneIndice[LaneSearchIndex]].Tags;
				GetLaneGapByTag(LaneTagMask, MinGap, MaxGap);

			}
			else
				break;

		}

		FZoneGraphLaneLocation LaneLocation;
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndice[LaneSearchIndex], DerivedDist, LaneLocation);
		

		FVehInfo Info;
		Info.VehID = VehIDs[0] ;
		Info.LaneLocation = LaneLocation;
		Info.LaneIndex = LaneLocation.LaneHandle.Index;
		Info.DistAlongLane = DerivedDist;
		Info.LaneTagMask = ZoneGraphStorage->Lanes[LaneIndice[LaneSearchIndex]].Tags;
		

		UsedVehIDs.Add(Info.VehID);
		UsedVehTypes.Add(VehTypeIndice[0]);
		VehIDs.RemoveAt(0);
		VehTypeIndice.RemoveAt(0);

		TypeToVehInfoMap.Add(TypeIndex, Info);
	}

	

	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if (!EntitySubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("FillVehsOnLane: Failed to get EntitySubsystem."));
		return;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	TSet<int32> UniqueTypeIndices;
	for (auto& Pair : TypeToVehInfoMap)
	{
		UniqueTypeIndices.Add(Pair.Key);
	}



	// 在一个自定义 Processor 或合适初始化阶段调用
	TWeakObjectPtr<UTrafficSimSubsystem> WeakTrafficSim(this);
	EntityManager.Defer().PushCommand<FMassDeferredCreateCommand>(
		[this, WeakTrafficSim, SpawnGeneration, UniqueTypeIndices, CruiseSpeed, TypeToVehInfoMap](FMassEntityManager& System) mutable
		{
			if (!WeakTrafficSim.IsValid() || !WeakTrafficSim->IsTrafficSpawnRequestCurrent(SpawnGeneration))
			{
				return;
			}
			for (int32 TypeIndex : UniqueTypeIndices)
			{
				if (!EntityTemplates.IsValidIndex(TypeIndex))
				{
					UE_LOG(LogTrafficSim, Warning, TEXT("Invalid type index %d."), TypeIndex);
					continue;
				}
				TArray<FVehInfo> VehInfos;
				TypeToVehInfoMap.MultiFind(TypeIndex, VehInfos);
				if (VehInfos.Num() == 0)
				{
					UE_LOG(LogTrafficSim, Warning, TEXT("No vehicle info found for type index %d. Skip to Spawn.."), TypeIndex);	
					continue;
				}
				const FMassEntityTemplate& Template = *EntityTemplates[TypeIndex];
				const FMassArchetypeSharedFragmentValues& SharedValues = Template.GetSharedFragmentValues();
				
				TArray<FMassEntityHandle> SpawnedEntities;
				TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = System.BatchCreateEntities(Template.GetArchetype(), SharedValues, VehInfos.Num(), SpawnedEntities);
				System.BatchSetEntityFragmentsValues(CreationContext->GetEntityCollection(), Template.GetInitialFragmentValues());

				for (int32 i = 0; i < SpawnedEntities.Num(); ++i)
				{
					const FMassEntityHandle Entity = SpawnedEntities[i];
					FTransformFragment& TransformFrag = System.GetFragmentDataChecked<FTransformFragment>(Entity);
					FMassVehicleMovementFragment& MovementFrag = System.GetFragmentDataChecked<FMassVehicleMovementFragment>(Entity);

					const FQuat InitRot = UVehicleMovementProcessor::MakeLaneOrientation(
						UVehicleMovementProcessor::GetSafeLaneForward(VehInfos[i].LaneLocation),
						UVehicleMovementProcessor::GetSafeLaneUp(VehInfos[i].LaneLocation));
					FTransform T(InitRot, VehInfos[i].LaneLocation.Position);
					TransformFrag.SetTransform(T);

					RegisterVehPlateID(VehInfos[i].VehID, Entity);
					MovementFrag.LaneLocation = VehInfos[i].LaneLocation;
					MovementFrag.DistanceAlongLane = VehInfos[i].DistAlongLane;
					float InitLaneLength = 0.0f;
					if (ZoneGraphStorage)
					{
						UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, VehInfos[i].LaneIndex, InitLaneLength);
					}
					MovementFrag.LeftDistance = FMath::Max(0.0f, InitLaneLength - VehInfos[i].DistAlongLane);
					MovementFrag.VehID = VehInfos[i].VehID;
					MovementFrag.Speed = 0.f;
					if (CruiseSpeed <= KINDA_SMALL_NUMBER)
					{
						float MinSpeed, MaxSpeed;
						FZoneGraphTag LaneTagType;
						GetLaneSpeedByTag(VehInfos[i].LaneTagMask,MaxSpeed,MinSpeed,LaneTagType);
						CruiseSpeed = FMath::RandRange(MinSpeed, MaxSpeed);
						UE_LOG(LogTrafficSim, Verbose, TEXT("CruiseSpeed%.2f is invalid, using Tagged RandomSpeed"), CruiseSpeed);
					}
					MovementFrag.CruiseSpeed = CruiseSpeed+FMath::RandRange(-10.f, 10.f);
					MovementFrag.TargetSpeed = 0.0f;
					MovementFrag.VehicleHandle = SpawnedEntities[i];
					MovementFrag.FreezeTime = 0.0f;
					MovementFrag.SignalWaitTime = 0.0f;
					MovementFrag.bWaitingForSignal = false;
					MovementFrag.ConflictYieldWaitTime = 0.0f;
					MovementFrag.bPendingDestroy = false;
					MovementFrag.PrevLane = INDEX_NONE;
					MovementFrag.PrevLaneLength = 0.0f;
					MovementFrag.bHasVisualTransform = false;

					TArray<int32> NextLanes;
					MovementFrag.NextLane = ChooseNextLane(VehInfos[i].LaneIndex, NextLanes);

					//FVector Start = MovementFrag.LaneLocation.Position-MovementFrag.LaneLocation.Direction * (MovementFrag.VehicleLength / 2.0);
					//FVector End = MovementFrag.LaneLocation.Position + MovementFrag.LaneLocation.Direction * (MovementFrag.VehicleLength / 2.0);
					//DrawDebugDirectionalArrow(World, Start, End,100.f,
					//	FColor::Green,false,50.f,0,50.f);

					UE_LOG(LogTrafficSim, Verbose, TEXT("VehSN:%d,VehID:%s,CurIndex:%d,Next Lane Index:%d TypeIndex:%d TemplateName:%s Speed:%.2f TargetSpeed:%.2f"), MovementFrag.VehicleHandle.SerialNumber,
						*(VehInfos[i].VehID.ToString()), VehInfos[i].LaneIndex, MovementFrag.NextLane,TypeIndex, *Template.GetTemplateName(), MovementFrag.Speed, MovementFrag.TargetSpeed);
				}
			}
		}
	);
}

void UTrafficSimSubsystem::DeleteMassEntities(int32 TargeLaneIndex)
{
	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if (!EntitySubsystem) return;

	UVehicleDeletorProcessor* DeleteProcessor = NewObject<UVehicleDeletorProcessor>();
	DeleteProcessor->LaneToDelete = TargeLaneIndex;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	FMassProcessingContext ProcessingContext(EntityManager, 0.f); // DeltaSeconds = 0
	UE::Mass::Executor::Run(*DeleteProcessor, ProcessingContext);

}

void UTrafficSimSubsystem::PrintLaneVehicles(int32 TargetLaneIndex)
{
	if(LaneToEntitiesMap.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("LaneToEntitiesMap is not initialized! Cannot print lane vehicles."));
		return;
	}
	TArray<FLaneVehicle>* LaneVehicles=LaneToEntitiesMap.Find(TargetLaneIndex);
	if(!LaneVehicles)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("No vehicles found in lane %d."), TargetLaneIndex);
		return;
	}
	UE_LOG(LogTrafficSim, Log, TEXT("Vehicles in lane %d:"), TargetLaneIndex);
	for(const FLaneVehicle& LaneVehicle : *LaneVehicles)
	{
		if(LaneVehicle.VehicleMovementFragment.VehicleLength>0)
		{
			FVector Position = LaneVehicle.VehicleMovementFragment.LaneLocation.Position;

			const FMassVehicleMovementFragment* FrontVehicle = nullptr;
			bool found=FindFrontVehicle(LaneVehicle.VehicleMovementFragment.LaneLocation.LaneHandle.Index,
				LaneVehicle.VehicleMovementFragment.NextLane,LaneVehicle.EntityHandle, FrontVehicle);

			int32 ForntVehicleSN = -1;
			if (found && FrontVehicle)
			{
				ForntVehicleSN = FrontVehicle->VehicleHandle.SerialNumber;
			}

			UE_LOG(LogTrafficSim, Log, TEXT("Entity: %d, DistanceAlongLane: %.2f Position:%s FrontVehicle:%d"),
				LaneVehicle.EntityHandle.SerialNumber, 
				LaneVehicle.VehicleMovementFragment.LaneLocation.DistanceAlongLane,
				*Position.ToString(),
				ForntVehicleSN);
		}
		else
		{
			UE_LOG(LogTrafficSim, Warning, TEXT("Entity: %d has no valid VehicleMovementFragment."),
				LaneVehicle.EntityHandle.SerialNumber);
		}
	}
}

void UTrafficSimSubsystem::PrintLaneLinks(int32 TargetLaneIndex)
{
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("ZoneGraphStorage is not initialized! Cannot print lane links."));
		return;
	}
	if (TargetLaneIndex < 0 || TargetLaneIndex >= ZoneGraphStorage->Lanes.Num())
	{
		UE_LOG(LogTrafficSim, Error, TEXT("Invalid TargetLaneIndex %d! Cannot print lane links."), TargetLaneIndex);
		return;
	}
	const FZoneLaneData& CurLaneData = ZoneGraphStorage->Lanes[TargetLaneIndex];
	int32 FirstLink = CurLaneData.LinksBegin;
	int32 EndLink = CurLaneData.LinksEnd;
	UE_LOG(LogTrafficSim, Log, TEXT("Links for lane %d:"), TargetLaneIndex);
	for (int32 LinkIndex = FirstLink; LinkIndex < EndLink; ++LinkIndex)
	{
		const FZoneLaneLinkData& LaneLink = ZoneGraphStorage->LaneLinks[LinkIndex];
		FString LinkTypeStr;
		switch (LaneLink.Type)
		{
		case EZoneLaneLinkType::Outgoing:
			LinkTypeStr = "Outgoing";
			break;
		case EZoneLaneLinkType::Incoming:
			LinkTypeStr = "Incoming";
			break;
		case EZoneLaneLinkType::Adjacent:
			LinkTypeStr = "Adjacent";
			break;
		case EZoneLaneLinkType::All:
			LinkTypeStr = "All";
			break;
		case EZoneLaneLinkType::None:
			LinkTypeStr = "None";
			break;
		default:
			LinkTypeStr = "Unknown";
			break;
		}

		FString LinkFlagStr;
		
		if (LaneLink.HasFlags(EZoneLaneLinkFlags::None))
		{
			LinkFlagStr += "None ";
		}
		if(LaneLink.HasFlags(EZoneLaneLinkFlags::Left))
		{
			LinkFlagStr += "Left ";
		}
		if(LaneLink.HasFlags(EZoneLaneLinkFlags::Merging))
		{
			LinkFlagStr += " Merging ";
		}
		if(LaneLink.HasFlags(EZoneLaneLinkFlags::Right))
		{
			LinkFlagStr += " Right ";
		}
		if(LaneLink.HasFlags(EZoneLaneLinkFlags::OppositeDirection))
		{
			LinkFlagStr += " OppositeDirection ";
		}
		if (LaneLink.HasFlags(EZoneLaneLinkFlags::Splitting))
		{
			LinkFlagStr += " Splitting ";
		}



		UE_LOG(LogTrafficSim, Log, TEXT("  Link to lane %d of type %s with Flags:%s"), LaneLink.DestLaneIndex, *LinkTypeStr,*LinkFlagStr);
		TArray<int32> NextLanes;
		int32 index=ChooseNextLane(TargetLaneIndex, NextLanes);
		UE_LOG(LogTrafficSim, Log, TEXT(" Random Choose Next Lanes:%d"), index);

		
	}

	TArray<int32>* AdjMergeLaneArr = AdjMergeLanes.Find(TargetLaneIndex);
	if (!AdjMergeLaneArr)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("No Adjacent Mergine Lanes Found!"));
		return;
	}
	for (int32 i = 0; i < AdjMergeLaneArr->Num(); i++)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("===== Found a AdjMergeLane:%d"),(*AdjMergeLaneArr)[i]);
	}
}

void UTrafficSimSubsystem::InitializeManual()
{
	World = GetWorld();
	ZoneGraphSubsystem = UWorld::GetSubsystem<UZoneGraphSubsystem>(World);

	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		AZoneGraphData* ZoneGraphDataTemp = *It;
		if (ZoneGraphDataTemp && ZoneGraphDataTemp->IsValidLowLevel())
		{
			ZoneGraphStorage = &ZoneGraphDataTemp->GetStorage();
			mutableZoneGraphSotrage = &ZoneGraphDataTemp->GetStorageMutable();
			ZoneGraphData = ZoneGraphDataTemp;
			InitializeLaneToEntitiesMap();
			return;
		}
	}

	UE_LOG(LogTemp, Error, TEXT("No valid ZoneGraphData found in the world!"));
}

void UTrafficSimSubsystem::RoadToLaneIndice(UPARAM(ref)UDataTable* RoadToLaneIndiceMap, FName RoadID, TArray<FVector> RoadPoints, FZoneGraphTagMask NotTag, float Height)
{
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTemp, Warning, TEXT("Failed to get ZoneGraphStorage! Init the TrafficSubsystem Firstly!"));
		return;
	}
	TArray<TTuple<float, float>> StartEnd;
	TArray<int32> LaneIndice;
	
	FZoneGraphTagFilter Filter;
	Filter.NotTags.Add(NotTag);

	UE::ZoneGraph::Query::FindNearestLanesBySeg(*ZoneGraphStorage, RoadPoints, Height, Filter, LaneIndice, StartEnd);

	FRoadToLaneIndexRow RowData;
	RowData.LaneIndices = LaneIndice;

	for (auto tuple : StartEnd)
	{
		RowData.StartDist.Add(tuple.Get<0>());
		RowData.EndDist.Add(tuple.Get<1>());
	}
	if (!RoadToLaneIndiceMap || (RoadToLaneIndiceMap->GetRowStruct() != FRoadToLaneIndexRow::StaticStruct()))
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("RoadToLaneIndiceMap is invalid or has wrong RowStruct!"));
		return;
	}

	////Debug Draw
	for(int32 i=0;i< LaneIndice.Num();i++)
	{
		FZoneGraphLaneLocation Start, End;
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndice[i],StartEnd[i].Get<0>(), Start);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndice[i], StartEnd[i].Get<1>(), End);
		UE_LOG(LogTemp, Log, TEXT("LaneIndex:%d,Start:%f,End:%f"), LaneIndice[i], StartEnd[i].Get<0>(), StartEnd[i].Get<1>());
		DrawDebugDirectionalArrow(GetWorld(), Start.Position+FVector(0,0,300), End.Position + FVector(0, 0, 300), 3000, FColor::Blue, false, 30.f, 0, 35);
	}

	//Merge LaneSegs
	TArray<int32> MergedLaneIndices;
	FRoadToLaneIndexRow MergedRowData;

	for (int i = 0; i < RowData.LaneIndices.Num(); i++)
	{
		if(MergedLaneIndices.Contains(i))
		{
			continue;
		}
		float StartDist = RowData.StartDist[i];
		float EndDist = RowData.EndDist[i];
		for(int j=i+1;j< RowData.LaneIndices.Num();j++)
		{
			if (MergedLaneIndices.Contains(j))
			{
				continue;
			}
			float ConnectedStartDist = RowData.StartDist[j];
			if(RowData.LaneIndices[i]== RowData.LaneIndices[j] && ConnectedStartDist == EndDist)
			{
				EndDist = RowData.EndDist[j];
				MergedLaneIndices.Add(j);
			}
		}
		MergedRowData.LaneIndices.Add(RowData.LaneIndices[i]);
		MergedRowData.StartDist.Add(StartDist);
		MergedRowData.EndDist.Add(EndDist);
	}
	//Debug
	for(int32 i=0;i< MergedRowData.LaneIndices.Num();i++)
	{
		FZoneGraphLaneLocation Start, End;
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, MergedRowData.LaneIndices[i],MergedRowData.StartDist[i], Start);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, MergedRowData.LaneIndices[i], MergedRowData.EndDist[i], End);
		UE_LOG(LogTemp, Log, TEXT("Merged LaneIndex:%d,Start:%f,End:%f"), MergedRowData.LaneIndices[i], MergedRowData.StartDist[i], MergedRowData.EndDist[i]);
		DrawDebugDirectionalArrow(GetWorld(), Start.Position+FVector(0,0,600), End.Position + FVector(0, 0, 600), 3000, FColor::Red, false, 60.f, 0, 35);
	}

	RoadToLaneIndiceMap->AddRow(RoadID, MergedRowData);
}

void UTrafficSimSubsystem::DebugEntity(int32 TargetLane, int32 EntitySN)
{
	TArray<FLaneVehicle>* VehicleArray=LaneToEntitiesMap.Find(TargetLane);
	if(!VehicleArray)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("No vehicles found in lane %d."), TargetLane);
		return;
	}

	const FLaneVehicle& TargetVehicle = VehicleArray->Last();
	
	FMassVehicleMovementFragment Frag = TargetVehicle.VehicleMovementFragment;
	UTrafficLightSubsystem* TrafficLightSubsystem = UWorld::GetSubsystem<UTrafficLightSubsystem>(World);

	bool OpenLane = false,IntersectionLane = false;
	const FMassVehicleMovementFragment* FrontVehicleMovement = nullptr;

	bool First = FindFrontVehicle(Frag.LaneLocation.LaneHandle.Index,
		Frag.NextLane, Frag.VehicleHandle, FrontVehicleMovement);

	TrafficLightSubsystem->QueryLaneOpenState(Frag.NextLane, OpenLane, IntersectionLane);
	bool hasFrontVehicle = (FrontVehicleMovement != nullptr);
	UE_LOG(LogTemp, Log, TEXT("VehicleSN:%d,CurLane:%d, NextLane:%d,TargetSpeed:%f, Speed:%f,NextLaneInInsec:%d,IsOpen:%d,LeftDistance:%f,VehicleLength:%f,FirstAtCurLane:%d HasFrontVehilce:%d"),
		Frag.VehicleHandle.SerialNumber,
		Frag.LaneLocation.LaneHandle.Index, Frag.NextLane,
		Frag.TargetSpeed, Frag.Speed,
		IntersectionLane,OpenLane,
		Frag.LeftDistance, Frag.VehicleLength, First, hasFrontVehicle
		);
	if (hasFrontVehicle)
	{
		UE_LOG(LogTemp, Log, TEXT("FrontVehicleSN:%d Speed:%f TargetSpeed:%f at lane:%d HalfLenght:%f,Dist:%f"),
			FrontVehicleMovement->VehicleHandle.SerialNumber,
			FrontVehicleMovement->Speed,
			FrontVehicleMovement->TargetSpeed,
			FrontVehicleMovement->LaneLocation.LaneHandle.Index,
			(FrontVehicleMovement->VehicleLength+Frag.VehicleLength)/2,
			FVector::Distance(FrontVehicleMovement->LaneLocation.Position,Frag.LaneLocation.Position)
			);
		DrawDebugPoint(GetWorld(), FrontVehicleMovement->LaneLocation.Position+FVector(0,0,500.f), 50.0, FColor::Red, false, 10.0);
	}

	
}

void UTrafficSimSubsystem::RoadToLanes(UDataTable* UpdatedRoadStatus, UDataTable* StaticRoadGeos,UPARAM(ref)UDataTable*& LanesMap, ACesiumGeoreference* GeoRef,FZoneGraphTag AnyTag,float QueryHeight)
{

	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTemp, Log, TEXT("Failed to get ZoneGraphStorage! Init the TrafficSubsystem Firstly!"));
	}
	if (!GeoRef)
	{
		UE_LOG(LogTemp, Log, TEXT("Failed to get GeoReference! Assign a Valid GeoReference Firstly!"));
	}
	
	if (LanesMap->GetRowStruct() == nullptr)
	{
		// 运行时构造/未设置时，显式指定
		LanesMap->RowStruct = FDTRoadLanes::StaticStruct();
	}
	LanesMap->EmptyTable();

	for (auto& RoadRow : UpdatedRoadStatus->GetRowMap())
	{
		FName RoadID = RoadRow.Key;
		FDTRoadGeoStatus* UpdatedRoadStatusRow = (FDTRoadGeoStatus*)RoadRow.Value;

		FDTRoadGeoStatus* StaticGeoRow=StaticRoadGeos->FindRow<FDTRoadGeoStatus>(RoadID,TEXT("Look Up StaticRoads"),false);
		
		if (!StaticGeoRow)
		{
			continue;
		}
		TArray<FVector> UELocs;
		for (auto LongLatiHeight : StaticGeoRow->coords)
		{
			FVector UELoc= GeoRef->TransformLongitudeLatitudeHeightPositionToUnreal(LongLatiHeight);
			UELocs.Add(UELoc);
			
		}
		FDTRoadLanes RoadLanes;
		GetZonesSeg(UELocs,AnyTag,QueryHeight,RoadLanes);

		RoadLanes.speed = UpdatedRoadStatusRow->speed;
		RoadLanes.state = UpdatedRoadStatusRow->state;
		RoadLanes.traveltime = UpdatedRoadStatusRow->traveltime;

		LanesMap->AddRow(RoadID, RoadLanes);

	}
}

void UTrafficSimSubsystem::BathSetCongestionByDT(UPARAM(ref)UDataTable*& LanesMap,float TagetValue, TMap<int32, float> CongestionIndex)
{
	for (auto& Row : LanesMap->GetRowMap())
	{
		FDTRoadLanes* RoadLanes = (FDTRoadLanes*)Row.Value;
		if (!RoadLanes || RoadLanes->ZoneSegLanes.Num() == 0)
			continue;

		float TargetAverGap=CongestionIndex.FindRef(RoadLanes->state);
		for (auto& ZoneSegLane : RoadLanes->ZoneSegLanes)
		{
			
			for (auto Lane : ZoneSegLane.Lanes)
			{
				//UE_LOG(LogTemp, Log, TEXT("Setting Congetion at Lane:%d"),Lane);
				AdjustLaneCongestion(Lane,ELaneCongestionMetric::AverageGap, TargetAverGap,nullptr,ZoneSegLane.StartDist,ZoneSegLane.EndDist);
			}
		}
	}
}

int32 UTrafficSimSubsystem::GetZoneLaneIndexByPoints(TArray<FVector> Points, FZoneGraphTag NotTag, float Height)
{
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTemp, Warning, TEXT("Get Invalid ZoneGraphStorage!"));
		return -1;
	}
	TArray<int32> LaneIndiceSingle;
	TArray<TTuple<float, float>> StartEnd;
	FZoneGraphTagFilter Filter;
	Filter.NotTags.Add(NotTag);
	UE::ZoneGraph::Query::FindNearestLanesBySeg(*ZoneGraphStorage, Points, Height, Filter, LaneIndiceSingle, StartEnd);

	if(LaneIndiceSingle.Num()==0)
	{
		UE_LOG(LogTemp, Warning, TEXT("No Lane Found by Given Points!"));
		for (auto P : Points)
		{
			DrawDebugPoint(GetWorld(), P, 30.f, FColor::Red, false, 20.f);
		}
		return -1;
	}
	return LaneIndiceSingle[0];
}

void UTrafficSimSubsystem::ClearAllEntities()
{
	ActiveLaneChangeYieldRequests.Reset();
	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if(!EntitySubsystem)
	{
		UE_LOG(LogTrafficSim,Warning,TEXT("Failed to Get EntitySubsystem!"));
		return;
	}

	UClearTagedEntitiesProcessor* ClearProcessor = NewObject<UClearTagedEntitiesProcessor>();
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	FMassProcessingContext ProcessingContext(EntityManager,0.f);
	UE::Mass::Executor::Run(*ClearProcessor,ProcessingContext);
}

void UTrafficSimSubsystem::AddSpawnPointAtLane(int32 LaneIndex, float DistanceAlongLane, float CruiseSpeed, UMassEntityConfigAsset* EntityConfigAsset, TArray<FName> VehIDs, TArray<int32> VehTypes,UPARAM(ref)FTagLaneFillGap TagLaneFillGap)
{
	const uint64 SpawnGeneration = GetTrafficSpawnGeneration();
	if (!IsTrafficSpawnRequestCurrent(SpawnGeneration))
	{
		return;
	}
	if (!World || !ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("AddSpawnPointAtLane: World or ZoneGraphStorage invalid."));
		return;
	}

	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if (!EntitySubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("AddSpawnPointAtLane: Failed to get EntitySubsystem."));
		return;
	}

	if (!EntityConfigAsset)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("AddSpawnPointAtLane: EntityConfigAsset is null."));
		return;
	}
	if (VehIDs.Num() != VehTypes.Num() || VehIDs.Num() == 0 || VehTypes.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("AddSpawnPointAtLane: VehIDs and VehTypes count mismatch.VehIDs:%d,VehTypes Num:%d"),VehIDs.Num(),VehTypes.Num());
		return;
	}

	// 计算车道上的位置
	FZoneGraphLaneLocation LaneLocation;
	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIndex, DistanceAlongLane, LaneLocation);

	const FMassEntityTemplate& Template = EntityConfigAsset->GetOrCreateEntityTemplate(*World);
	if (!Template.IsValid())
	{
		UE_LOG(LogTrafficSim, Error, TEXT("AddSpawnPointAtLane: Invalid entity template."));
		return;
	}

	if (CruiseSpeed <= KINDA_SMALL_NUMBER)
	{
		const FZoneGraphTagMask& CurLaneTagMask=ZoneGraphStorage->Lanes[LaneIndex].Tags;
		FZoneGraphTag TypedLaneTag;
		float MaxSpeed, MinSpeed;
		GetLaneSpeedByTag(CurLaneTagMask, MaxSpeed, MinSpeed, TypedLaneTag);
		CruiseSpeed = FMath::RandRange(MinSpeed, MaxSpeed);
	}

	const FZoneGraphTagMask& LaneTagMask = ZoneGraphStorage->Lanes[LaneIndex].Tags;


	float MinGap=0.f, MaxGap=0.f;
	for (const auto& Pair : TagLaneFillGap.TagedGaps)
	{
		if (LaneTagMask.Contains(Pair.Key))
		{
			MinGap = Pair.Value.MinValue;
			MaxGap = Pair.Value.MaxValue;
			break;
		}
	}
	

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeSharedFragmentValues& SharedValues = Template.GetSharedFragmentValues();
	const FMassEntityTemplate TemplateCopy = Template;
	TWeakObjectPtr<UTrafficSimSubsystem> WeakTrafficSim(this);

	// 使用 deferred 命令在安全时机创建并初始化实体（避免同步 API）
	EntityManager.Defer().PushCommand<FMassDeferredCreateCommand>(
		[WeakTrafficSim, SpawnGeneration, LaneLocation, CruiseSpeed, VehIDs, VehTypes, TemplateCopy, SharedValues,MinGap,MaxGap](FMassEntityManager& System)
		{
			if (!WeakTrafficSim.IsValid() || !WeakTrafficSim->IsTrafficSpawnRequestCurrent(SpawnGeneration))
			{
				return;
			}
			TArray<FMassEntityHandle> Spawned;
			TSharedRef<FMassEntityManager::FEntityCreationContext> Ctx =
				System.BatchCreateEntities(TemplateCopy.GetArchetype(), SharedValues, 1, Spawned);

			// 应用模板初始片段值
			System.BatchSetEntityFragmentsValues(Ctx->GetEntityCollection(), TemplateCopy.GetInitialFragmentValues());

			if (Spawned.Num() == 1)
			{
				const FMassEntityHandle SpawnPointEntity = Spawned[0];

				// 设置 Transform
				FTransformFragment& TransformFrag = System.GetFragmentDataChecked<FTransformFragment>(SpawnPointEntity);
				TransformFrag.SetTransform(FTransform(LaneLocation.Position));

				// 设置 SpawnPointFragment
				FMassSpawnPointFragment& SpawnPointFrag = System.GetFragmentDataChecked<FMassSpawnPointFragment>(SpawnPointEntity);
				SpawnPointFrag.LaneLocation = LaneLocation;
				SpawnPointFrag.Controlled = true;
				SpawnPointFrag.Duration = 1.f;
				SpawnPointFrag.RandOffset = 2.f;
				SpawnPointFrag.Clock = 1.0;
				SpawnPointFrag.SpawnVehicleIDIndex = 0;
				SpawnPointFrag.VehicleIDs = VehIDs;
				SpawnPointFrag.VehicleTypes = VehTypes;
				SpawnPointFrag.CruiseSpeed = CruiseSpeed;
				SpawnPointFrag.MinGap = MinGap;
				SpawnPointFrag.MaxGap = MaxGap;

				UE_LOG(LogTrafficSim, Log, TEXT("SpawnPoint entity (deferred) created at Lane %d Dist %.2f EntitySN:%d VehIDs:%d"),
					LaneLocation.LaneHandle.Index, LaneLocation.DistanceAlongLane, SpawnPointEntity.SerialNumber, VehIDs.Num());
			}
			else
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("AddSpawnPointAtLane: deferred BatchCreateEntities failed."));
			}
		}
	);

	// 如需本帧立即可见（慎用，可能影响性能），在此处 flush
	// EntityManager.FlushCommands();
}

FName UTrafficSimSubsystem::GetVehIDFromActor(AActor* ClickedActor)
{

		if (!ClickedActor)
		{
			UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: ClickedActor is null"));
			return NAME_None;
		}

		//UWorld* World = ClickedActor->GetWorld();
		if (!World)
		{
			UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: World is null"));
			return NAME_None;
		}

		// 获取MassActorSubsystem
		UMassActorSubsystem* MassActorSubsystem = World->GetSubsystem<UMassActorSubsystem>();
		if (!MassActorSubsystem)
		{
			UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: MassActorSubsystem not found"));
			return NAME_None;
		}

		// 获取MassEntitySubsystem
		UMassEntitySubsystem* MassEntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		if (!MassEntitySubsystem)
		{
			UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: MassEntitySubsystem not found"));
			return NAME_None;
		}

		// 从Actor获取实体句柄
		FMassEntityHandle EntityHandle = MassActorSubsystem->GetEntityHandleFromActor(ClickedActor);
		if (!EntityHandle.IsValid())
		{
			UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: No valid entity handle found for actor %s"),
				*ClickedActor->GetName());
			return NAME_None;
		}
		UE_LOG(LogTrafficSim, Log, TEXT("Get Valid Handle:%d"), EntityHandle.SerialNumber);
		// 获取实体的VehicleMovementFragment来获取VehID
		const FMassVehicleMovementFragment* VehicleMovementFragment =
			MassEntitySubsystem->GetEntityManager().GetFragmentDataPtr<FMassVehicleMovementFragment>(EntityHandle);

		//Debug Info
#if WITH_EDITOR

		//FMassVehicleMovementFragment Frag = TargetVehicle.VehicleMovementFragment;
		UTrafficLightSubsystem* TrafficLightSubsystem = UWorld::GetSubsystem<UTrafficLightSubsystem>(World);

		bool OpenLane = false, IntersectionLane = false;
		const FMassVehicleMovementFragment* FrontVehicleMovement = nullptr;

		bool First = FindFrontVehicle(VehicleMovementFragment->LaneLocation.LaneHandle.Index,
			VehicleMovementFragment->NextLane, VehicleMovementFragment->VehicleHandle, FrontVehicleMovement);

		TrafficLightSubsystem->QueryLaneOpenState(VehicleMovementFragment->NextLane, OpenLane, IntersectionLane);
		bool hasFrontVehicle = (FrontVehicleMovement != nullptr);
		UE_LOG(LogTemp, Log, TEXT("CurVehSN:%d,CruiseSpeed:%f"), EntityHandle.SerialNumber, VehicleMovementFragment->CruiseSpeed);
		UE_LOG(LogTemp, Log, TEXT("VehicleSN:%d,CurLane:%d, NextLane:%d,TargetSpeed:%f, Speed:%f,NextLaneInInsec:%d,IsOpen:%d,LeftDistance:%f,VehicleLength:%f,FirstAtCurLane:%d HasFrontVehilce:%d"),
			VehicleMovementFragment->VehicleHandle.SerialNumber,
			VehicleMovementFragment->LaneLocation.LaneHandle.Index, VehicleMovementFragment->NextLane,
			VehicleMovementFragment->TargetSpeed, VehicleMovementFragment->Speed,
			IntersectionLane, OpenLane,
			VehicleMovementFragment->LeftDistance, VehicleMovementFragment->VehicleLength, First, hasFrontVehicle
		);
		if (hasFrontVehicle)
		{
			UE_LOG(LogTemp, Log, TEXT("FrontVehicleSN:%d Speed:%f TargetSpeed:%f at lane:%d HalfLenght:%f,Dist:%f"),
				FrontVehicleMovement->VehicleHandle.SerialNumber,
				FrontVehicleMovement->Speed,
				FrontVehicleMovement->TargetSpeed,
				FrontVehicleMovement->LaneLocation.LaneHandle.Index,
				(FrontVehicleMovement->VehicleLength + VehicleMovementFragment->VehicleLength) / 2,
				FVector::Distance(FrontVehicleMovement->LaneLocation.Position, VehicleMovementFragment->LaneLocation.Position)
			);
			DrawDebugPoint(GetWorld(), FrontVehicleMovement->LaneLocation.Position + FVector(0, 0, 500.f), 50.0, FColor::Red, false, 10.0);
		}

#endif


		if (VehicleMovementFragment)
		{
			UE_LOG(LogTemp, Log, TEXT("GetVehIDFromActor: Found VehID %s for actor %s"),
				*VehicleMovementFragment->VehID.ToString(), *ClickedActor->GetName());
			UE_LOG(LogTrafficSim, Log, TEXT("VehicleMovementFragment SN:%d,TargetSpeed:%f,CurIndex:%d,NextLane:%d"), 
				VehicleMovementFragment->VehicleHandle.SerialNumber, VehicleMovementFragment->TargetSpeed, VehicleMovementFragment->LaneLocation.LaneHandle.Index,
				VehicleMovementFragment->NextLane);

			return VehicleMovementFragment->VehID;
		}

		UE_LOG(LogTemp, Warning, TEXT("GetVehIDFromActor: No VehicleMovementFragment found for entity"));
		return NAME_None;
	
}

void UTrafficSimSubsystem::SetManualSimMode(bool bInManualSim)
{
	bManualSim = bInManualSim;
}

void UTrafficSimSubsystem::LineTraceEntity(FVector Start, FVector End)
{

	UMassRepresentationSubsystem* RepSub = UWorld::GetSubsystem<UMassRepresentationSubsystem>(World);

	
}

bool UTrafficSimSubsystem::SwitchToNextLane(FZoneGraphLaneLocation& LaneLocation, float NewDist)
{
	TArray<int32> NextLanes;
	int NextIndex = ChooseNextLane(LaneLocation.LaneHandle.Index, NextLanes);

	if(NextIndex < 0)
	{
		UE_LOG(LogTrafficSim, Verbose, TEXT("No next lane found for current lane %d."), LaneLocation.LaneHandle.Index);
		return false;
	}
	
	UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, NextIndex, NewDist, LaneLocation);

	return true;
}
//返回该车是否是当前车道的第一辆车
bool UTrafficSimSubsystem::FindFrontVehicle(int32 LaneIndex, int32 NextLaneIndex, FMassEntityHandle CurVehicle, const FMassVehicleMovementFragment*& FrontVehicle)
{
	FrontVehicle = nullptr;

	const TArray<FLaneVehicle>* CurLaneVehicles = LaneToEntitiesMap.Find(LaneIndex);
	const FLaneVehicle* CurLaneVehiclePtr = nullptr;
	if (CurLaneVehicles)
	{
		for (const FLaneVehicle& V : *CurLaneVehicles)
		{
			if (V.EntityHandle == CurVehicle)
			{
				CurLaneVehiclePtr = &V;
				break;
			}
		}
	}
	if (!CurLaneVehiclePtr)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("FindFrontVehicle: Current vehicle not found in lane %d."), LaneIndex);
		return false;
	}

	const FMassVehicleMovementFragment& CurFrag = CurLaneVehiclePtr->VehicleMovementFragment;
	const FVector2D CurPos2D(CurFrag.LaneLocation.Position.X, CurFrag.LaneLocation.Position.Y);
	const FVector2D RawFwd2D(CurFrag.LaneLocation.Direction.X, CurFrag.LaneLocation.Direction.Y);
	const FVector2D CurFwd2D = RawFwd2D.IsNearlyZero() ? FVector2D(1.0, 0.0) : RawFwd2D.GetSafeNormal();
	const FVector2D CurRight2D(-CurFwd2D.Y, CurFwd2D.X);
	const float CurHalfLen = FMath::Max(50.0f, CurFrag.VehicleLength * 0.5f);
	const float CurHalfWidth = FMath::Max(40.0f, CurFrag.VehicleWidth * 0.5f);
	const bool bSplitAware = (CVarTrafficSplitCorridorAware.GetValueOnAnyThread() != 0);

	constexpr float LateralCorridorPaddingCm = 35.0f;
	constexpr float MaxScanDistanceCm = 3500.0f;

	auto Compute2DOBBProjection = [&CurPos2D, &CurFwd2D, &CurRight2D, CurHalfWidth](
		const FMassVehicleMovementFragment& OtherFrag,
		float& OutForwardProjCm,
		float& OutLateralDistCm,
		float& OutLateralThresholdCm,
		float& OutOtherHalfLen,
		float& OutOtherFwdExtent)
	{
		const FVector2D OtherPos2D(OtherFrag.LaneLocation.Position.X, OtherFrag.LaneLocation.Position.Y);
		const FVector2D Delta = OtherPos2D - CurPos2D;
		OutForwardProjCm = FVector2D::DotProduct(Delta, CurFwd2D);
		OutLateralDistCm = FMath::Abs(FVector2D::DotProduct(Delta, CurRight2D));

		const FVector2D RawOtherFwd(OtherFrag.LaneLocation.Direction.X, OtherFrag.LaneLocation.Direction.Y);
		const FVector2D OtherFwd2D = RawOtherFwd.IsNearlyZero() ? CurFwd2D : RawOtherFwd.GetSafeNormal();
		const FVector2D OtherRight2D(-OtherFwd2D.Y, OtherFwd2D.X);

		OutOtherHalfLen = FMath::Max(50.0f, OtherFrag.VehicleLength * 0.5f);
		const float OtherHalfWidth = FMath::Max(40.0f, OtherFrag.VehicleWidth * 0.5f);
		const float OtherLatExtent = FMath::Abs(FVector2D::DotProduct(OtherFwd2D, CurRight2D)) * OutOtherHalfLen
			+ FMath::Abs(FVector2D::DotProduct(OtherRight2D, CurRight2D)) * OtherHalfWidth;
		OutOtherFwdExtent = FMath::Abs(FVector2D::DotProduct(OtherFwd2D, CurFwd2D)) * OutOtherHalfLen
			+ FMath::Abs(FVector2D::DotProduct(OtherRight2D, CurFwd2D)) * OtherHalfWidth;
		OutLateralThresholdCm = CurHalfWidth + OtherLatExtent + LateralCorridorPaddingCm;
	};

	const FLaneVehicle* BestCurFront = nullptr;
	float BestCurGapCm = FLT_MAX;

	auto TryUpdateBestCur = [&BestCurFront, &BestCurGapCm](const FLaneVehicle* Candidate, const float GapCm)
	{
		if (!BestCurFront || GapCm < BestCurGapCm)
		{
			BestCurFront = Candidate;
			BestCurGapCm = GapCm;
		}
	};

	// 1. 同车道前车（优先按已行驶弧长 DistanceAlongLane 判前后，等值时回退 LeftDistance）
	if (CurLaneVehicles)
	{
		for (const FLaneVehicle& V : *CurLaneVehicles)
		{
			if (V.EntityHandle == CurVehicle)
			{
				continue;
			}
			const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
			const float DistDiff = OtherFrag.LaneLocation.DistanceAlongLane - CurFrag.LaneLocation.DistanceAlongLane;
			const float LeftDiff = CurFrag.LeftDistance - OtherFrag.LeftDistance;
			const bool bAhead = (DistDiff > KINDA_SMALL_NUMBER)
				|| (FMath::Abs(DistDiff) <= KINDA_SMALL_NUMBER && LeftDiff > KINDA_SMALL_NUMBER);
			if (!bAhead)
			{
				continue;
			}
			const float OtherHalfLen = FMath::Max(50.0f, OtherFrag.VehicleLength * 0.5f);
			const float ArcDist = (DistDiff > KINDA_SMALL_NUMBER) ? DistDiff : LeftDiff;
			const float ArcGap = ArcDist - (CurHalfLen + OtherHalfLen);
			TryUpdateBestCur(&V, ArcGap);
		}
	}

	// 2. 分流同源 / 极近平行车道（消除短/长分支 LeftDistance 反转，改用 2D OBB 投影走廊判前车）
	if (bSplitAware)
	{
		auto ScanCorridorSiblings = [&](const TArray<int32>* SiblingLanes)
		{
			if (!SiblingLanes)
			{
				return;
			}
			for (const int32 SiblingLane : *SiblingLanes)
			{
				if (SiblingLane == LaneIndex)
				{
					continue;
				}
				const TArray<FLaneVehicle>* SiblingVehs = LaneToEntitiesMap.Find(SiblingLane);
				if (!SiblingVehs || SiblingVehs->IsEmpty())
				{
					continue;
				}
				for (const FLaneVehicle& V : *SiblingVehs)
				{
					if (V.EntityHandle == CurVehicle)
					{
						continue;
					}
					const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
					float ForwardProjCm = 0.0f, LateralDistCm = 0.0f, LateralThreshCm = 0.0f, OtherHalfLen = 0.0f, OtherFwdExtent = 0.0f;
					Compute2DOBBProjection(OtherFrag, ForwardProjCm, LateralDistCm, LateralThreshCm, OtherHalfLen, OtherFwdExtent);

					if (LateralDistCm > LateralThreshCm || ForwardProjCm > MaxScanDistanceCm)
					{
						continue;
					}

					bool bAhead = false;
					if (ForwardProjCm > 10.0f)
					{
						bAhead = true;
					}
					else if (FMath::Abs(ForwardProjCm) <= 10.0f)
					{
						// 几乎并排在分流口：先按已行驶弧长破缺，仍相等时按 Entity Index 确定性破缺防止互让死锁
						const float DistDiff = OtherFrag.LaneLocation.DistanceAlongLane - CurFrag.LaneLocation.DistanceAlongLane;
						if (DistDiff > 1.0f)
						{
							bAhead = true;
						}
						else if (FMath::Abs(DistDiff) <= 1.0f && V.EntityHandle.Index < CurVehicle.Index)
						{
							bAhead = true;
						}
					}
					if (!bAhead)
					{
						continue;
					}

					const float GapCm = ForwardProjCm - CurHalfLen - OtherFwdExtent;
					TryUpdateBestCur(&V, GapCm);
				}
			}
		};

		ScanCorridorSiblings(AdjSplitLanes.Find(LaneIndex));
		ScanCorridorSiblings(AdjProximityLanes.Find(LaneIndex));
	}

	// 3. 合流相邻车道（终点汇聚：以 LeftDistance 剩余距离对齐交汇点，兼顾物理前向投影）
	if (const TArray<int32>* AdjLanes = AdjMergeLanes.Find(LaneIndex))
	{
		for (const int32 AdjLane : *AdjLanes)
		{
			if (AdjLane == LaneIndex)
			{
				continue;
			}
			const TArray<FLaneVehicle>* AdjLaneVehicles = LaneToEntitiesMap.Find(AdjLane);
			if (!AdjLaneVehicles || AdjLaneVehicles->IsEmpty())
			{
				continue;
			}
			for (const FLaneVehicle& V : *AdjLaneVehicles)
			{
				if (V.EntityHandle == CurVehicle)
				{
					continue;
				}
				const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
				float ForwardProjCm = 0.0f, LateralDistCm = 0.0f, LateralThreshCm = 0.0f, OtherHalfLen = 0.0f, OtherFwdExtent = 0.0f;
				Compute2DOBBProjection(OtherFrag, ForwardProjCm, LateralDistCm, LateralThreshCm, OtherHalfLen, OtherFwdExtent);

				if (LateralDistCm > LateralThreshCm || ForwardProjCm > MaxScanDistanceCm)
				{
					continue;
				}

				const float LeftDiff = CurFrag.LeftDistance - OtherFrag.LeftDistance;
				if (LeftDiff < -10.0f && ForwardProjCm <= 10.0f)
				{
					continue;
				}
				const bool bAhead = (LeftDiff > KINDA_SMALL_NUMBER) || (ForwardProjCm > 10.0f);
				if (!bAhead)
				{
					continue;
				}

				float MergeGap = LeftDiff - (CurHalfLen + OtherHalfLen);
				if (ForwardProjCm > 0.0f)
				{
					const float ProjGap = ForwardProjCm - CurHalfLen - OtherFwdExtent;
					MergeGap = FMath::Min(MergeGap, ProjGap);
				}
				TryUpdateBestCur(&V, MergeGap);
			}
		}
	}

	if (BestCurFront)
	{
		FrontVehicle = &BestCurFront->VehicleMovementFragment;
		return false; // 不是当前车道（含邻接走廊）第一辆
	}

	// 4. 当前是本段第一辆车，跨车道前瞻 NextLane 及其分流/极近/合流邻接车道
	if (NextLaneIndex < 0)
	{
		return false;
	}

	const FLaneVehicle* NextHead = nullptr;
	float BestNextGapCm = FLT_MAX;

	auto TryUpdateNextHead = [&NextHead, &BestNextGapCm](const FLaneVehicle* Candidate, const float GapCm)
	{
		if (!NextHead || GapCm < BestNextGapCm)
		{
			NextHead = Candidate;
			BestNextGapCm = GapCm;
		}
	};

	if (const TArray<FLaneVehicle>* NextVehicles = LaneToEntitiesMap.Find(NextLaneIndex))
	{
		for (const FLaneVehicle& V : *NextVehicles)
		{
			const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
			const float OtherHalfLen = FMath::Max(50.0f, OtherFrag.VehicleLength * 0.5f);
			const float EntryGap = CurFrag.LeftDistance + OtherFrag.LaneLocation.DistanceAlongLane - (CurHalfLen + OtherHalfLen);
			TryUpdateNextHead(&V, EntryGap);
		}
	}

	if (bSplitAware)
	{
		auto ScanNextSplitCorridor = [&](const TArray<int32>* NextSiblings)
		{
			if (!NextSiblings)
			{
				return;
			}
			for (const int32 SiblingLane : *NextSiblings)
			{
				if (SiblingLane == NextLaneIndex)
				{
					continue;
				}
				const TArray<FLaneVehicle>* SiblingVehs = LaneToEntitiesMap.Find(SiblingLane);
				if (!SiblingVehs || SiblingVehs->IsEmpty())
				{
					continue;
				}
				for (const FLaneVehicle& V : *SiblingVehs)
				{
					const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
					float ForwardProjCm = 0.0f, LateralDistCm = 0.0f, LateralThreshCm = 0.0f, OtherHalfLen = 0.0f, OtherFwdExtent = 0.0f;
					Compute2DOBBProjection(OtherFrag, ForwardProjCm, LateralDistCm, LateralThreshCm, OtherHalfLen, OtherFwdExtent);

					if (LateralDistCm > LateralThreshCm || ForwardProjCm <= -OtherHalfLen || ForwardProjCm > MaxScanDistanceCm)
					{
						continue;
					}

					const float ArcEntryGap = CurFrag.LeftDistance + OtherFrag.LaneLocation.DistanceAlongLane - (CurHalfLen + OtherHalfLen);
					const float GeomGap = ForwardProjCm - CurHalfLen - OtherFwdExtent;
					TryUpdateNextHead(&V, FMath::Min(ArcEntryGap, GeomGap));
				}
			}
		};

		ScanNextSplitCorridor(AdjSplitLanes.Find(NextLaneIndex));
		ScanNextSplitCorridor(AdjProximityLanes.Find(NextLaneIndex));
	}

	if (const TArray<int32>* NextAdjLanes = AdjMergeLanes.Find(NextLaneIndex))
	{
		for (const int32 AdjLane : *NextAdjLanes)
		{
			if (AdjLane == NextLaneIndex)
			{
				continue;
			}
			const TArray<FLaneVehicle>* AdjVehs = LaneToEntitiesMap.Find(AdjLane);
			if (!AdjVehs || AdjVehs->IsEmpty())
			{
				continue;
			}
			for (const FLaneVehicle& V : *AdjVehs)
			{
				const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
				float ForwardProjCm = 0.0f, LateralDistCm = 0.0f, LateralThreshCm = 0.0f, OtherHalfLen = 0.0f, OtherFwdExtent = 0.0f;
				Compute2DOBBProjection(OtherFrag, ForwardProjCm, LateralDistCm, LateralThreshCm, OtherHalfLen, OtherFwdExtent);

				if (LateralDistCm > LateralThreshCm || ForwardProjCm <= 0.0f || ForwardProjCm > 2500.0f)
				{
					continue;
				}

				const float GeomGap = ForwardProjCm - CurHalfLen - OtherFwdExtent;
				TryUpdateNextHead(&V, GeomGap);
			}
		}
	}

	if (!NextHead)
	{
		// 下一段及相邻走廊没有车辆，当前为第一辆
		return true;
	}

	FrontVehicle = &NextHead->VehicleMovementFragment;
	return true;
}

//返回true则需要执行避让等操作
bool UTrafficSimSubsystem::WaitForMergeVehilce(FMassVehicleMovementFragment* CurVehicle, const FMassVehicleMovementFragment*& AheadVehicle)
{
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("ZoneGraphStorage is not initialized! Cannot print lane links."));
		return false;
	}
	int32 LaneIndex = CurVehicle->LaneLocation.LaneHandle.Index;
	if (LaneIndex < 0 || LaneIndex >= ZoneGraphStorage->Lanes.Num())
	{
		UE_LOG(LogTrafficSim, Error, TEXT("Invalid TargetLaneIndex %d! Cannot print lane links."), LaneIndex);
		return false;
	}

	//当前Lane是否位于Connector区域
	int32 ZoneIndex = ZoneGraphStorage->Lanes[LaneIndex].ZoneIndex;
	if(!ZoneGraphStorage->Zones[ZoneIndex].Tags.Contains(ConnectorTag))
		return false;

	//是否是当前车道的第一辆车
	TArray<FLaneVehicle>* Vehicles=LaneToEntitiesMap.Find(LaneIndex);
	if (!Vehicles )
		return false;
	if (Vehicles->Num()>0 && (*Vehicles)[Vehicles->Num() - 1].EntityHandle != CurVehicle->VehicleHandle)
		return false;

	const FZoneLaneData& CurLaneData = ZoneGraphStorage->Lanes[LaneIndex];
	int32 FirstLink = CurLaneData.LinksBegin;
	int32 EndLink = CurLaneData.LinksEnd;

	TArray<FLaneVehicle> AdjVehicles;
	for (int32 LinkIndex = FirstLink; LinkIndex < EndLink; ++LinkIndex)
	{
		const FZoneLaneLinkData& LaneLink = ZoneGraphStorage->LaneLinks[LinkIndex];
		if (LaneLink.Type == EZoneLaneLinkType::Adjacent && LaneLink.HasFlags(EZoneLaneLinkFlags::Merging))
		{
			//找到相邻合并车道的第一辆车
			int32 AdjLaneIndex = LaneLink.DestLaneIndex;
			TArray<FLaneVehicle>* AdjLaneVehicles = LaneToEntitiesMap.Find(AdjLaneIndex);

			if (!AdjLaneVehicles || AdjLaneVehicles->Num() == 0)
				continue;

			AdjVehicles.Add((*AdjLaneVehicles)[AdjLaneVehicles->Num()-1]);
		}
	}

	if (AdjVehicles.Num() == 0)
		return false;

	//找到相邻车道的第一辆车们的最短剩余距离
	float MinLeftDist=FLT_MAX;
	for (auto Vehicle : AdjVehicles)
	{
		float LeftDist=Vehicle.VehicleMovementFragment.LeftDistance - Vehicle.VehicleMovementFragment.VehicleLength / 2;
		if (LeftDist < MinLeftDist)
		{
			MinLeftDist = LeftDist;
			AheadVehicle = &Vehicle.VehicleMovementFragment;
		}
	}

	if (CurVehicle->LeftDistance - CurVehicle->VehicleLength / 2 < MinLeftDist)
		return false;
	else
		return true;
}

bool UTrafficSimSubsystem::AreLanesSplittingSiblings(const int32 LaneA, const int32 LaneB) const
{
	if (LaneA == LaneB || LaneA < 0 || LaneB < 0)
	{
		return false;
	}
	if (const TArray<int32>* Splits = AdjSplitLanes.Find(LaneA); Splits && Splits->Contains(LaneB))
	{
		return true;
	}
	if (const TArray<int32>* Prox = AdjProximityLanes.Find(LaneA); Prox && Prox->Contains(LaneB))
	{
		return true;
	}
	return false;
}

void UTrafficSimSubsystem::CollectAdjMergeLanes()
{
	AdjMergeLanes.Empty();
	AdjSplitLanes.Empty();
	AdjProximityLanes.Empty();
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("Failed to Get ZoneGraphStorage when CollectAdjMergeLanes!"));
		return;
	}

	const int32 LaneCount = ZoneGraphStorage->Lanes.Num();
	for (int32 i = 0; i < LaneCount; i++)
	{
		const FZoneLaneData& Lane = ZoneGraphStorage->Lanes[i];
		for (int32 j = Lane.LinksBegin; j < Lane.LinksEnd; j++)
		{
			const FZoneLaneLinkData& Link = ZoneGraphStorage->LaneLinks[j];
			if (Link.HasFlags(EZoneLaneLinkFlags::Merging))
			{
				AdjMergeLanes.FindOrAdd(i).AddUnique(Link.DestLaneIndex);
			}
			if (Link.HasFlags(EZoneLaneLinkFlags::Splitting))
			{
				AdjSplitLanes.FindOrAdd(i).AddUnique(Link.DestLaneIndex);
			}
		}
	}

	// 同 Zone 几何邻近扫描：识别起点/终点/中段极近 (< 220cm) 且同向的车道对，补全无 ZoneGraph 显式链路标记或分支接近区
	constexpr double ProximityThreshSq = 220.0 * 220.0;
	for (const FZoneData& ZoneData : ZoneGraphStorage->Zones)
	{
		for (int32 LaneA = ZoneData.LanesBegin; LaneA < ZoneData.LanesEnd; ++LaneA)
		{
			if (!ZoneGraphStorage->Lanes.IsValidIndex(LaneA))
			{
				continue;
			}
			const FZoneLaneData& DataA = ZoneGraphStorage->Lanes[LaneA];
			const int32 CountA = DataA.PointsEnd - DataA.PointsBegin;
			if (CountA < 2
				|| !ZoneGraphStorage->LanePoints.IsValidIndex(DataA.PointsEnd - 1)
				|| !ZoneGraphStorage->LaneTangentVectors.IsValidIndex(DataA.PointsEnd - 1))
			{
				continue;
			}

			const FVector StartPosA = ZoneGraphStorage->LanePoints[DataA.PointsBegin];
			const FVector EndPosA = ZoneGraphStorage->LanePoints[DataA.PointsEnd - 1];
			const FVector2D StartDirA = FVector2D(ZoneGraphStorage->LaneTangentVectors[DataA.PointsBegin]).GetSafeNormal();
			const FVector2D EndDirA = FVector2D(ZoneGraphStorage->LaneTangentVectors[DataA.PointsEnd - 1]).GetSafeNormal();

			for (int32 LaneB = LaneA + 1; LaneB < ZoneData.LanesEnd; ++LaneB)
			{
				if (!ZoneGraphStorage->Lanes.IsValidIndex(LaneB))
				{
					continue;
				}
				const FZoneLaneData& DataB = ZoneGraphStorage->Lanes[LaneB];
				const int32 CountB = DataB.PointsEnd - DataB.PointsBegin;
				if (CountB < 2
					|| !ZoneGraphStorage->LanePoints.IsValidIndex(DataB.PointsEnd - 1)
					|| !ZoneGraphStorage->LaneTangentVectors.IsValidIndex(DataB.PointsEnd - 1))
				{
					continue;
				}

				const FVector StartPosB = ZoneGraphStorage->LanePoints[DataB.PointsBegin];
				const FVector EndPosB = ZoneGraphStorage->LanePoints[DataB.PointsEnd - 1];
				const FVector2D StartDirB = FVector2D(ZoneGraphStorage->LaneTangentVectors[DataB.PointsBegin]).GetSafeNormal();
				const FVector2D EndDirB = FVector2D(ZoneGraphStorage->LaneTangentVectors[DataB.PointsEnd - 1]).GetSafeNormal();

				bool bSplitOrMergeRecorded = false;
				if (FVector::DistSquared2D(StartPosA, StartPosB) < ProximityThreshSq
					&& FVector2D::DotProduct(StartDirA, StartDirB) > 0.3)
				{
					AdjSplitLanes.FindOrAdd(LaneA).AddUnique(LaneB);
					AdjSplitLanes.FindOrAdd(LaneB).AddUnique(LaneA);
					bSplitOrMergeRecorded = true;
				}

				if (FVector::DistSquared2D(EndPosA, EndPosB) < ProximityThreshSq
					&& FVector2D::DotProduct(EndDirA, EndDirB) > 0.3)
				{
					AdjMergeLanes.FindOrAdd(LaneA).AddUnique(LaneB);
					AdjMergeLanes.FindOrAdd(LaneB).AddUnique(LaneA);
					bSplitOrMergeRecorded = true;
				}

				if (bSplitOrMergeRecorded)
				{
					continue;
				}

				const TArray<int32>* ExistingSplits = AdjSplitLanes.Find(LaneA);
				const TArray<int32>* ExistingMerges = AdjMergeLanes.Find(LaneA);
				if ((ExistingSplits && ExistingSplits->Contains(LaneB))
					|| (ExistingMerges && ExistingMerges->Contains(LaneB)))
				{
					continue;
				}

				bool bCloseCorridor = false;
				for (int32 ia = DataA.PointsBegin; ia < DataA.PointsEnd && !bCloseCorridor; ++ia)
				{
					const FVector PA = ZoneGraphStorage->LanePoints[ia];
					const FVector2D DirA = FVector2D(ZoneGraphStorage->LaneTangentVectors[ia]).GetSafeNormal();
					for (int32 ib = DataB.PointsBegin; ib < DataB.PointsEnd; ++ib)
					{
						if (FVector::DistSquared2D(PA, ZoneGraphStorage->LanePoints[ib]) < ProximityThreshSq)
						{
							const FVector2D DirB = FVector2D(ZoneGraphStorage->LaneTangentVectors[ib]).GetSafeNormal();
							if (FVector2D::DotProduct(DirA, DirB) > 0.25)
							{
								bCloseCorridor = true;
								break;
							}
						}
					}
				}
				if (bCloseCorridor)
				{
					AdjProximityLanes.FindOrAdd(LaneA).AddUnique(LaneB);
					AdjProximityLanes.FindOrAdd(LaneB).AddUnique(LaneA);
				}
			}
		}
	}
}

bool UTrafficSimSubsystem::FindFrontVehicleOnSpecificLane(
	const int32 QueryLaneIndex,
	const float QueryDistAlongLaneCm,
	const float QueryHalfLengthCm,
	const FMassEntityHandle IgnoreEntity,
	const FMassVehicleMovementFragment*& OutFrontVehicle,
	float& OutGapCm) const
{
	OutFrontVehicle = nullptr;
	OutGapCm = FLT_MAX;

	const TArray<FLaneVehicle>* LaneVehicles = LaneToEntitiesMap.Find(QueryLaneIndex);
	if (!LaneVehicles || LaneVehicles->IsEmpty())
	{
		return false;
	}

	const float SafeSelfHalfLen = FMath::Max(50.0f, QueryHalfLengthCm);
	for (const FLaneVehicle& V : *LaneVehicles)
	{
		if (V.EntityHandle == IgnoreEntity)
		{
			continue;
		}
		const FMassVehicleMovementFragment& OtherFrag = V.VehicleMovementFragment;
		const float DistDiff = OtherFrag.LaneLocation.DistanceAlongLane - QueryDistAlongLaneCm;
		if (DistDiff <= KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const float OtherHalfLen = FMath::Max(50.0f, OtherFrag.VehicleLength * 0.5f);
		const float ArcGap = DistDiff - (SafeSelfHalfLen + OtherHalfLen);
		if (!OutFrontVehicle || ArcGap < OutGapCm)
		{
			OutFrontVehicle = &OtherFrag;
			OutGapCm = ArcGap;
		}
	}

	return OutFrontVehicle != nullptr;
}

void UTrafficSimSubsystem::CollectLaneVehicles(
	FMassEntityHandle EntityHandle,
	const FMassVehicleMovementFragment& VehicleFragment,
	const FVehicleKinematicsFragment* OptionalKinematics)
{
	if(LaneToEntitiesMap.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("LaneToEntitiesMap is not initialized! Cannot collect lane vehicles."));
		return;
	}

	const int32 MainLaneIndex = VehicleFragment.LaneLocation.LaneHandle.Index;
	TArray<FLaneVehicle>* MainLaneVehicles = LaneToEntitiesMap.Find(MainLaneIndex);
	if (!MainLaneVehicles)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("No vehicles found in lane %d."), MainLaneIndex);
		return;
	}

	auto InsertSorted = [](TArray<FLaneVehicle>& List, FLaneVehicle&& Entry)
	{
		List.Add(MoveTemp(Entry));
		List.Sort([](const FLaneVehicle& A, const FLaneVehicle& B)
		{
			return A.VehicleMovementFragment.LaneLocation.DistanceAlongLane < B.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
		});
	};

	const bool bHasActiveAckermannFootprint = (OptionalKinematics != nullptr)
		&& OptionalKinematics->bAckermannLaneChangeActive
		&& OptionalKinematics->bHasGroundTransform
		&& ZoneGraphStorage != nullptr
		&& ZoneGraphStorage->Lanes.IsValidIndex(MainLaneIndex);

	// 1. 若车辆正处于近景阿克曼物理转向轨迹追踪期（即使逻辑层已切完多道变为 None，物理车身仍可能斜跨中道/原道），
	//    用真实 2D 旋转车身 OBB 投影全覆盖本 Zone 内所有被侵占的同向平行车道，确保发车点与所有后车彻底零穿模！
	if (bHasActiveAckermannFootprint)
	{
		const FTransform& RealGround = OptionalKinematics->GroundTransform;
		const FVector BodyCenter = RealGround.GetLocation();
		const FVector BodyFwd2D = RealGround.GetUnitAxis(EAxis::X).GetSafeNormal2D(UE_SMALL_NUMBER, FVector::ForwardVector);
		const FVector BodyRight2D(-BodyFwd2D.Y, BodyFwd2D.X, 0.0);
		const float HalfLen = FMath::Max(100.0f, VehicleFragment.VehicleLength * 0.5f);
		const float HalfWidth = FMath::Max(60.0f, VehicleFragment.VehicleWidth * 0.5f);

		float MainLaneLen = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(MainLaneIndex), MainLaneLen);
		const float MainRatio = (MainLaneLen > KINDA_SMALL_NUMBER)
			? FMath::Clamp(VehicleFragment.LaneLocation.DistanceAlongLane / MainLaneLen, 0.0f, 1.0f)
			: 0.0f;
		const FVector MainLaneFwd2D = VehicleFragment.LaneLocation.Direction.GetSafeNormal2D(UE_SMALL_NUMBER, BodyFwd2D);

		// 1A. 主车道条目同步真实物理位置与偏后保护弧长，防主车道后车追尾尚未完全追平的阿克曼车尾
		FMassVehicleMovementFragment MainFrag = VehicleFragment;
		{
			const float LongDelta = static_cast<float>(FVector::DotProduct(BodyCenter - VehicleFragment.LaneLocation.Position, MainLaneFwd2D));
			const float MainProjDist = FMath::Clamp(VehicleFragment.LaneLocation.DistanceAlongLane + LongDelta, 0.0f, MainLaneLen);
			const float BodyLongHalf = FMath::Abs(static_cast<float>(FVector::DotProduct(BodyFwd2D, MainLaneFwd2D))) * HalfLen
				+ FMath::Abs(static_cast<float>(FVector::DotProduct(BodyRight2D, MainLaneFwd2D))) * HalfWidth;
			MainFrag.LaneLocation.Position = BodyCenter;
			MainFrag.LaneLocation.Direction = BodyFwd2D;
			MainFrag.LaneLocation.DistanceAlongLane = FMath::Min(VehicleFragment.LaneLocation.DistanceAlongLane, MainProjDist);
			MainFrag.DistanceAlongLane = MainFrag.LaneLocation.DistanceAlongLane;
			MainFrag.LeftDistance = FMath::Max(0.0f, MainLaneLen - MainFrag.DistanceAlongLane);
			MainFrag.VehicleLength = FMath::Max(VehicleFragment.VehicleLength, BodyLongHalf * 2.0f);
		}
		InsertSorted(*MainLaneVehicles, FLaneVehicle(EntityHandle, MoveTemp(MainFrag)));

		// 1B. 扫描同 Zone 全部同向平行车道（天然覆盖 2/3/4 车道连续跨道时斜压的中间车道与起终点车道）
		const int32 MainZoneIdx = ZoneGraphStorage->Lanes[MainLaneIndex].ZoneIndex;
		if (ZoneGraphStorage->Zones.IsValidIndex(MainZoneIdx))
		{
			const FZoneData& ZoneData = ZoneGraphStorage->Zones[MainZoneIdx];
			constexpr float LateralFootprintMarginCm = 25.0f;

			for (int32 CandLaneIdx = ZoneData.LanesBegin; CandLaneIdx < ZoneData.LanesEnd; ++CandLaneIdx)
			{
				if (CandLaneIdx == MainLaneIndex || !ZoneGraphStorage->Lanes.IsValidIndex(CandLaneIdx))
				{
					continue;
				}
				TArray<FLaneVehicle>* CandLaneVehicles = LaneToEntitiesMap.Find(CandLaneIdx);
				if (!CandLaneVehicles)
				{
					continue;
				}

				float CandLen = 0.0f;
				if (!UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(CandLaneIdx), CandLen) || CandLen <= KINDA_SMALL_NUMBER)
				{
					continue;
				}

				const float GuessDist = FMath::Clamp(MainRatio * CandLen, 0.0f, CandLen);
				FZoneGraphLaneLocation CandLoc;
				if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, static_cast<uint32>(CandLaneIdx), GuessDist, CandLoc))
				{
					continue;
				}

				const FVector CandFwd2D = CandLoc.Direction.GetSafeNormal2D(UE_SMALL_NUMBER, FVector::ForwardVector);
				if (FVector::DotProduct(CandFwd2D, MainLaneFwd2D) < 0.3f)
				{
					// 跳过对向逆向车道（不误堵对面车流）
					continue;
				}

				// 一次局部切线投影修正，精准定位真实车身中心在该平行车道上的弧长坐标
				const float RefineShift = static_cast<float>(FVector::DotProduct(BodyCenter - CandLoc.Position, CandFwd2D));
				const float ProjDist = FMath::Clamp(GuessDist + RefineShift, 0.0f, CandLen);
				if (FMath::Abs(RefineShift) > 1.0f)
				{
					UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, static_cast<uint32>(CandLaneIdx), ProjDist, CandLoc);
				}

				const FVector FinalCandFwd2D = CandLoc.Direction.GetSafeNormal2D(UE_SMALL_NUMBER, CandFwd2D);
				const FVector CandRight2D(-FinalCandFwd2D.Y, FinalCandFwd2D.X, 0.0);
				const float LatOffsetCm = FMath::Abs(static_cast<float>(FVector::DotProduct(BodyCenter - CandLoc.Position, CandRight2D)));
				const float BodyLatHalfExtent = FMath::Abs(static_cast<float>(FVector::DotProduct(BodyFwd2D, CandRight2D))) * HalfLen
					+ FMath::Abs(static_cast<float>(FVector::DotProduct(BodyRight2D, CandRight2D))) * HalfWidth;
				const float CandLaneHalfWidth = FMath::Max(150.0f, ZoneGraphStorage->Lanes[CandLaneIdx].Width * 0.5f);

				if (LatOffsetCm < (CandLaneHalfWidth + BodyLatHalfExtent + LateralFootprintMarginCm))
				{
					const float BodyLongHalfExtent = FMath::Abs(static_cast<float>(FVector::DotProduct(BodyFwd2D, FinalCandFwd2D))) * HalfLen
						+ FMath::Abs(static_cast<float>(FVector::DotProduct(BodyRight2D, FinalCandFwd2D))) * HalfWidth;

					FMassVehicleMovementFragment ShadowFrag = VehicleFragment;
					ShadowFrag.LaneLocation.LaneHandle.Index = CandLaneIdx;
					ShadowFrag.LaneLocation.DistanceAlongLane = ProjDist;
					ShadowFrag.LaneLocation.Position = BodyCenter;
					ShadowFrag.LaneLocation.Direction = BodyFwd2D;
					ShadowFrag.LaneLocation.Tangent = BodyFwd2D;
					ShadowFrag.DistanceAlongLane = ProjDist;
					ShadowFrag.LeftDistance = FMath::Max(0.0f, CandLen - ProjDist);
					ShadowFrag.VehicleLength = FMath::Max(VehicleFragment.VehicleLength, BodyLongHalfExtent * 2.0f);

					InsertSorted(*CandLaneVehicles, FLaneVehicle(EntityHandle, MoveTemp(ShadowFrag)));
				}
			}
		}
		return;
	}

	InsertSorted(*MainLaneVehicles, FLaneVehicle(EntityHandle, VehicleFragment));

	// 2. 中远景（或无运动学组件）：沿用轻量双车道防穿模占位（Changing 且 Progress < 0.85 时保留原车道影子条目）
	if (VehicleFragment.LaneChangeState == static_cast<uint8>(EVehicleLaneChangeState::Changing)
		&& VehicleFragment.LaneChangeProgress < 0.85f
		&& VehicleFragment.LaneChangeSourceLane != INDEX_NONE
		&& VehicleFragment.LaneChangeSourceLane != MainLaneIndex
		&& ZoneGraphStorage
		&& ZoneGraphStorage->Lanes.IsValidIndex(VehicleFragment.LaneChangeSourceLane))
	{
		if (TArray<FLaneVehicle>* SourceLaneVehicles = LaneToEntitiesMap.Find(VehicleFragment.LaneChangeSourceLane))
		{
			float TargetLaneLen = 0.0f;
			float SourceLaneLen = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(MainLaneIndex), TargetLaneLen);
			UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(VehicleFragment.LaneChangeSourceLane), SourceLaneLen);

			const float Ratio = (TargetLaneLen > KINDA_SMALL_NUMBER)
				? FMath::Clamp(VehicleFragment.LaneLocation.DistanceAlongLane / TargetLaneLen, 0.0f, 1.0f)
				: 0.0f;
			const float ProjectedSrcDist = FMath::Clamp(Ratio * SourceLaneLen, 0.0f, SourceLaneLen);

			FMassVehicleMovementFragment ShadowFrag = VehicleFragment;
			ShadowFrag.LaneLocation.LaneHandle.Index = VehicleFragment.LaneChangeSourceLane;
			ShadowFrag.LaneLocation.DistanceAlongLane = ProjectedSrcDist;
			ShadowFrag.DistanceAlongLane = ProjectedSrcDist;
			ShadowFrag.LeftDistance = FMath::Max(0.0f, SourceLaneLen - ProjectedSrcDist);

			FZoneGraphLaneLocation SrcLoc;
			if (UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, static_cast<uint32>(VehicleFragment.LaneChangeSourceLane), ProjectedSrcDist, SrcLoc))
			{
				const float Alpha = FMath::Clamp(VehicleFragment.LaneChangeProgress, 0.0f, 1.0f);
				ShadowFrag.LaneLocation.Position = FMath::Lerp(SrcLoc.Position, VehicleFragment.LaneLocation.Position, Alpha);
				ShadowFrag.LaneLocation.Direction = SrcLoc.Direction;
				ShadowFrag.LaneLocation.Tangent = SrcLoc.Tangent;
			}

			InsertSorted(*SourceLaneVehicles, FLaneVehicle(EntityHandle, MoveTemp(ShadowFrag)));
		}
	}
}

void UTrafficSimSubsystem::GetLaneVehicles(int32 LaneIndex, TConstArrayView<FLaneVehicle>& Vehilces)
{
	if (const TArray<FLaneVehicle>* LaneVehicles = LaneToEntitiesMap.Find(LaneIndex))
	{
		Vehilces = *LaneVehicles;
	}
	else
	{
		Vehilces = TConstArrayView<FLaneVehicle>();
		UE_LOG(LogTrafficSim, Error, TEXT("Failed to find the lane by index:%d in the LaneToEntityMap!"),LaneIndex);
	}
}

void UTrafficSimSubsystem::InitializeTrafficTypes(TConstArrayView<FMassSpawnedEntityType> InTrafficTypes,FZoneGraphTag ConnectorTagIn)
{
	VehicleConfigTypes = InTrafficTypes;
	ConnectorTag = ConnectorTagIn;
	EntityTemplates.Empty();
	for (const FMassSpawnedEntityType& Type : VehicleConfigTypes)
	{
		// 获取实体模板
		const UMassEntityConfigAsset* EntityConfig = Type.EntityConfig.LoadSynchronous();
		if (!IsValid(EntityConfig))
		{
			UE_LOG(LogTrafficSim, Error, TEXT("TrafficSimSubsystem::InitializeTrafficTypes: Failed to load EntityConfigAsset for vehicle type."));
			continue;
		}
		if (!World)
		{
			UE_LOG(LogTrafficSim, Error, TEXT("TrafficSimSubsystem::InitializeTrafficTypes: World is not initialized."));
		}
		EntityTemplates.Add( &EntityConfig->GetOrCreateEntityTemplate(*GetWorld()));
		UE_LOG(LogTrafficSim, Log, TEXT("Add a EntityConfig.."));
	}
}

void UTrafficSimSubsystem::GetVehicleConfigs(TArray<float>& VehicleLenth, TArray<float>& PrefixSum)
{
	if(VehicleConfigTypes.Num() == 0)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("VehicleConfigTypes is not initialized! Cannot get vehicle configs."));
		return;
	}
	VehicleLenth.Empty();
	PrefixSum.Empty();
	float TotalProportion = 0.0f;
	int32 ConfigIndex = 0;
	for(const FMassSpawnedEntityType& Type : VehicleConfigTypes)
	{
		TotalProportion += Type.Proportion;
		// 获取实体模板
		const FMassEntityTemplate& EntityTemplate =*EntityTemplates[ConfigIndex++];

		TConstArrayView<FInstancedStruct> InitialFragmentValues = EntityTemplate.GetInitialFragmentValues();

		for (const FInstancedStruct& Fragment : InitialFragmentValues)
		{
			if (Fragment.GetScriptStruct() == TBaseStructure<FMassVehicleMovementFragment>::Get())
			{
				const FMassVehicleMovementFragment* InitFrag = Fragment.GetPtr<FMassVehicleMovementFragment>();
				if (InitFrag)
				{
					// 访问 fragment 的属性
					float VehicleLength = InitFrag->VehicleLength;
					VehicleLenth.Add(VehicleLength);
				}
			}
		}

	}
	//构建累积概率表
	PrefixSum.Reserve(VehicleLenth.Num());
	float Accumulate = 0.0f;
	for (int32 i = 0; i < VehicleConfigTypes.Num(); i++)
	{
		Accumulate += VehicleConfigTypes[i].Proportion / TotalProportion;
		PrefixSum.Add(Accumulate);
	}
}

void UTrafficSimSubsystem::BroadcastEntitySpawnedEvent(const TArray<FName>& VehIDs, const TArray<int32>& VehTypes, const TArray<FVector>& VehPositions)
{
	if(bManualSim)
	{
		OnEntitySpawned.Broadcast(VehIDs, VehTypes, VehPositions);
	}
}

void UTrafficSimSubsystem::BroadcastEntityDestoryEvent(const TArray<FName>& VehIDs)
{
	if (bManualSim && VehIDs.Num()>0)
	{
		OnEntityDestroied.Broadcast(VehIDs);
	}
}


void UTrafficSimSubsystem::InitOnPostLoadMap(const UWorld::FActorsInitializedParams& Params)
{
	if (Params.World != GetWorld())
	{
		return;
	}
	UE_LOG(LogTrafficSim, Log, TEXT("Post Init.."));
	World = Params.World;
	ZoneGraphSubsystem = UWorld::GetSubsystem<UZoneGraphSubsystem>(World);

	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		AZoneGraphData* ZoneGraphDataTemp = *It;
		if (ZoneGraphDataTemp && ZoneGraphDataTemp->IsValidLowLevel())
		{
			ZoneGraphData = ZoneGraphDataTemp;
			ZoneGraphStorage = &ZoneGraphDataTemp->GetStorage();
			mutableZoneGraphSotrage = &ZoneGraphDataTemp->GetStorageMutable();
			InitializeLaneToEntitiesMap();
			RebuildIntersectionConflictTable();
			return;
		}
	}

	UE_LOG(LogTemp, Error, TEXT("No valid ZoneGraphData found in the world!"));
}

void UTrafficSimSubsystem::InitOnPostEditorWorld(UWorld* InWorld, UWorld::InitializationValues IVS)
{
	UE_LOG(LogTrafficSim, Log, TEXT("Editor Post Init.."));
	World = InWorld;
	ZoneGraphSubsystem = UWorld::GetSubsystem<UZoneGraphSubsystem>(World);

	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		AZoneGraphData* ZoneGraphDataTemp = *It;
		if (IsValid(ZoneGraphDataTemp))
		{
			ZoneGraphStorage = &ZoneGraphDataTemp->GetStorage();
			mutableZoneGraphSotrage = &ZoneGraphDataTemp->GetStorageMutable();
			ZoneGraphData = ZoneGraphDataTemp;

			InitializeLaneToEntitiesMap();
			return;
		}
	}

	UE_LOG(LogTrafficSim, Error, TEXT("TrafficSimSubsystem::InitOnPostEditorWorld: No valid ZoneGraphData found in the Editor world!"));
}

void UTrafficSimSubsystem::AdjustLaneCongestion(int32 LaneIndex, ELaneCongestionMetric MetricType, float TargetValue, UMassEntityConfigAsset* OptionalConfig, float StartDist, float EndDist, float MinSafetyGap)
{
	const uint64 SpawnGeneration = GetTrafficSpawnGeneration();
	if (!IsTrafficSpawnRequestCurrent(SpawnGeneration))
	{
		return;
	}
	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if (!EntitySubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("AdjustLaneCongestion: Missing EntitySubsystem"));
		return;
	}
	ULaneCongestionAdjustProcessor* Processor = NewObject<ULaneCongestionAdjustProcessor>(this);
	Processor->ManualInit(*this); // 调用包装的初始化
	Processor->TargetLaneIndex = LaneIndex;
	Processor->StartDist = StartDist;
	Processor->EndDist = EndDist;
	Processor->MetricType = MetricType;
	if (MetricType == ELaneCongestionMetric::DensityPerKm)
	{
		Processor->TargetDensityPer1000 = TargetValue; // interpret as vehicles per 1000uu
	}
	else
	{
		Processor->TargetAverageGap = TargetValue; // uu
	}
	Processor->SpawnEntityConfig = OptionalConfig;
	Processor->MinSafetyGap = MinSafetyGap;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	FMassProcessingContext ProcessingContext(EntityManager, 0.f);
	UE::Mass::Executor::Run(*Processor, ProcessingContext);
}

uint64 UTrafficSimSubsystem::GetTrafficSpawnGeneration() const
{
	return TrafficSpawnGeneration.Load();
}

bool UTrafficSimSubsystem::IsTrafficSpawnRequestCurrent(uint64 Generation) const
{
	return (Generation & 1u) == 0 && TrafficSpawnGeneration.Load() == Generation;
}

void UTrafficSimSubsystem::SuspendTrafficSpawning()
{
	check(IsInGameThread());
	TrafficSpawnGeneration.Store((TrafficSpawnGeneration.Load() + 2u) | 1u);
	ResetSimulationTimeControl();
	if (bManagedSimulationRunning)
	{
		bManagedSimulationRunning = false;
		OnManagedSimulationStateChanged.Broadcast(false);
	}
}

void UTrafficSimSubsystem::ResumeTrafficSpawning()
{
	check(IsInGameThread());
	const uint64 CurrentGen = TrafficSpawnGeneration.Load();
	if ((CurrentGen & 1u) != 0)
	{
		TrafficSpawnGeneration.Store((CurrentGen + 1u) & ~1ull);
	}
}

void UTrafficSimSubsystem::ClearRemovedTrafficState(const TArray<FName>& RemovedVehicleIds)
{
	for (TPair<int32, TArray<FLaneVehicle>>& Lane : LaneToEntitiesMap)
	{
		Lane.Value.Reset();
	}
	VehIDToEntityMap.Reset();
	ClearRecordedCollisions();
	BroadcastEntityDestoryEvent(RemovedVehicleIds);
}

void UTrafficSimSubsystem::TagLaneSpeedGapSetup(const TMap<FZoneGraphTag, FTagLaneSpeed>& InTagLaneSpeed, const TMap<FZoneGraphTag, FTagLaneGap>& InTagLaneGap)
{
	TagLaneSpeed = InTagLaneSpeed;
	TagLaneGap = InTagLaneGap;
}

float UTrafficSimSubsystem::GetLaneSpeedByTag(FZoneGraphTagMask LaneTagMask, float& OutMaxSpeed, float& OutMinSpeed,FZoneGraphTag& ZoneLaneTag)
{
	for (auto& TagSpeedPair : TagLaneSpeed)
	{
		if (LaneTagMask.Contains(TagSpeedPair.Key))
		{
			OutMaxSpeed = TagSpeedPair.Value.MaxSpeed;
			OutMinSpeed = TagSpeedPair.Value.MinSpeed;
			ZoneLaneTag = TagSpeedPair.Key;
			return FMath::RandRange(OutMinSpeed, OutMaxSpeed);
		}
	}
	OutMaxSpeed = 60.f;
	OutMinSpeed = 40.f;
	ZoneLaneTag = FZoneGraphTag::None;
	return  FMath::RandRange(40.f, 60.f);;
}

void UTrafficSimSubsystem::RegisterVehPlateID(FName VehID, FMassEntityHandle EntityHandle)
{
	VehIDToEntityMap.Add(VehID, EntityHandle);
}

void UTrafficSimSubsystem::UnRegisterVehiPlateID(FName VehID)
{
	if(VehID!=NAME_None)
		VehIDToEntityMap.Remove(VehID);
}

void UTrafficSimSubsystem::GetEntityHandleByVehID(FName VehID, FMassEntityHandle& OutEntityHandle) const
{
	OutEntityHandle = VehIDToEntityMap.FindRef(VehID);
	//if(!OutEntityHandle.IsValid())
	//{		
	//	UE_LOG(LogTrafficSim, Warning, TEXT("GetEntityHandleByVehID: No valid entity handle found for VehID %s."), *VehID.ToString());
	//}
}

FTransform UTrafficSimSubsystem::GetEntityTransformByVehID(FName VehID,bool& bSuccess)
{
	bSuccess = false;
	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	UMassActorSubsystem* ActorSubsystem = UWorld::GetSubsystem<UMassActorSubsystem>(World);
	if (!EntitySubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("FillVehsOnLane: Failed to get EntitySubsystem."));
		return FTransform();
	}
	const FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	FMassEntityHandle EntityHandle;
	GetEntityHandleByVehID(VehID, EntityHandle);
	
	if(EntityHandle.IsValid()&& EntityManager.IsEntityValid(EntityHandle))
	{
		
		const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(EntityHandle);

		EntityManager.GetFragmentDataPtr<FMassRepresentationFragment>(EntityHandle);
		if (TransformFrag)
		{
			bSuccess = true;
			return TransformFrag->GetTransform();
		}
		else
		{
			UE_LOG(LogTrafficSim, Warning, TEXT("GetEntityTransformByVehID: No TransformFragment found for VehID %s."), *VehID.ToString());
		}
	}
	else
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("GetEntityTransformByVehID: No valid entity handle found for VehID %s."), *VehID.ToString());
	}

	return FTransform();
}

void UTrafficSimSubsystem::CheckEntityActorReady(FName VehID, float TimeOut,FEntityActorReady OnEntityActorReady)
{


	if (CheckActorReadyTimerHandle.IsValid())
	{
		World->GetTimerManager().ClearTimer(CheckActorReadyTimerHandle);
	}
	OnEntityActorReadyDelegate = OnEntityActorReady;
	TimerStartTime = FPlatformTime::Seconds();

	FTimerDelegate TimerDel;
	TimerDel.BindLambda([this, VehID, TimeOut]()
		{
			if (!World)
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("CheckEntityActorReady: World is null"));
				if (OnEntityActorReadyDelegate.IsBound()) OnEntityActorReadyDelegate.ExecuteIfBound(nullptr);
				return;
			}

			UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
			UMassActorSubsystem* ActorSubsystem = World->GetSubsystem<UMassActorSubsystem>();

			if(!EntitySubsystem||!ActorSubsystem)
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("CheckEntityActorReady: MassEntitySubsystem or ActorSubsystem not found"));
				if (OnEntityActorReadyDelegate.IsBound()) OnEntityActorReadyDelegate.ExecuteIfBound(nullptr);
				return;
			}

			FMassEntityHandle EntityHandle = VehIDToEntityMap.FindRef(VehID);
			if (!EntityHandle.IsValid())
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("CheckEntityActorReady: No valid entity handle found for VehID %s."), *VehID.ToString());
				if (OnEntityActorReadyDelegate.IsBound()) OnEntityActorReadyDelegate.ExecuteIfBound(nullptr);
				World->GetTimerManager().ClearTimer(CheckActorReadyTimerHandle);
				return;
			}
			else
			{
				AActor* Actor = ActorSubsystem->GetActorFromHandle(EntityHandle);
				if(Actor)
				{
					if (OnEntityActorReadyDelegate.IsBound()) OnEntityActorReadyDelegate.ExecuteIfBound(Actor);
					World->GetTimerManager().ClearTimer(CheckActorReadyTimerHandle);
					return;
				}
			}

			if (TimeOut > 0.f && (FPlatformTime::Seconds()-TimerStartTime) > TimeOut)
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("CheckEntityActorReady: Timeout while waiting for actor of VehID %s to be ready."), *VehID.ToString());
				if (OnEntityActorReadyDelegate.IsBound()) OnEntityActorReadyDelegate.ExecuteIfBound(nullptr);
				World->GetTimerManager().ClearTimer(CheckActorReadyTimerHandle);
				return;
			}

		});

	World->GetTimerManager().SetTimer(CheckActorReadyTimerHandle, TimerDel, PendingPollInterval, true);

}

void UTrafficSimSubsystem::GetZonesByViewBounds(TArray<FVector> BoundPoints, FZoneGraphTag AnyTag, float Height, TArray<int32>& OutZoneIndices)
{
	FZoneGraphTagFilter TagFilter;
	TagFilter.AnyTags.Add(AnyTag);
	if (!ZoneGraphStorage)
	{
		UE_LOG(LogTemp, Warning, TEXT("Get Invalid ZoneGraphStorage!"));
		return;
	}
	if(BoundPoints.Num()==0)
	{
		UE_LOG(LogTemp, Warning, TEXT("GetZonesByViewBounds: BoundPoints is empty!"));
		return;
	}
	UE::ZoneGraph::Query::GetZonesByBoundPoints(*ZoneGraphStorage, BoundPoints, Height, TagFilter, OutZoneIndices);
}

bool UTrafficSimSubsystem::IsManagedSimulationConfigured() const
{
	return IsValid(ActiveSimulationConfig) && ZoneGraphStorage != nullptr && !EntityTemplates.IsEmpty();
}

int32 UTrafficSimSubsystem::ChooseNextLaneDeterministic(int32 CurLaneIndex, TArray<int32>& NextLanes, int32 DesiredTurnMask)
{
	NextLanes.Reset();
	if (!ZoneGraphStorage || !ZoneGraphStorage->Lanes.IsValidIndex(CurLaneIndex))
	{
		return INDEX_NONE;
	}
	const FZoneLaneData& CurLaneData = ZoneGraphStorage->Lanes[CurLaneIndex];
	for (int32 LinkIndex = CurLaneData.LinksBegin; LinkIndex < CurLaneData.LinksEnd; ++LinkIndex)
	{
		if (ZoneGraphStorage->LaneLinks.IsValidIndex(LinkIndex))
		{
			const FZoneLaneLinkData& LaneLink = ZoneGraphStorage->LaneLinks[LinkIndex];
			if (LaneLink.Type == EZoneLaneLinkType::Outgoing && ZoneGraphStorage->Lanes.IsValidIndex(LaneLink.DestLaneIndex))
			{
				NextLanes.Add(LaneLink.DestLaneIndex);
			}
		}
	}
	if (NextLanes.IsEmpty())
	{
		return INDEX_NONE;
	}

	TArray<int32> FilteredCandidates;
	const bool bUseFiltered = FilterNextLaneCandidatesWithTransitionLookahead(
		*ZoneGraphStorage,
		LaneToEntitiesMap,
		NextLanes,
		DesiredTurnMask,
		FilteredCandidates)
		&& !FilteredCandidates.IsEmpty();

	const TArray<int32>& SelectionPool = bUseFiltered ? FilteredCandidates : NextLanes;
	if (SelectionPool.Num() == 1)
	{
		return SelectionPool[0];
	}
	const int32 Picked = ManagedRandomStream.RandHelper(SelectionPool.Num());
	return SelectionPool[Picked];
}

float UTrafficSimSubsystem::GetLaneSpeedByTagDeterministic(
	FZoneGraphTagMask LaneTagMask,
	float& OutMaxSpeed,
	float& OutMinSpeed,
	FZoneGraphTag& ZoneLaneTag)
{
	for (const TPair<FZoneGraphTag, FTagLaneSpeed>& TagSpeedPair : TagLaneSpeed)
	{
		if (LaneTagMask.Contains(TagSpeedPair.Key))
		{
			OutMaxSpeed = TagSpeedPair.Value.MaxSpeed;
			OutMinSpeed = TagSpeedPair.Value.MinSpeed;
			ZoneLaneTag = TagSpeedPair.Key;
			return ManagedRandomStream.FRandRange(OutMinSpeed, OutMaxSpeed);
		}
	}
	OutMaxSpeed = 60.0f;
	OutMinSpeed = 40.0f;
	ZoneLaneTag = FZoneGraphTag::None;
	return ManagedRandomStream.FRandRange(OutMinSpeed, OutMaxSpeed);
}

int32 UTrafficSimSubsystem::PickVehicleTypeIndexDeterministic()
{
	return PickVehicleTypeIndexFromStream(ManagedRandomStream);
}

int32 UTrafficSimSubsystem::PickVehicleTypeIndexFromStream(FRandomStream& Stream) const
{
	if (OwnedVehicleConfigTypes.Num() <= 1 || EntityTemplates.Num() <= 1)
	{
		return 0;
	}
	float TotalWeight = 0.0f;
	const int32 Count = FMath::Min(OwnedVehicleConfigTypes.Num(), EntityTemplates.Num());
	for (int32 Idx = 0; Idx < Count; ++Idx)
	{
		TotalWeight += FMath::Max(0.0f, OwnedVehicleConfigTypes[Idx].Proportion);
	}
	if (TotalWeight <= KINDA_SMALL_NUMBER)
	{
		return Stream.RandHelper(Count);
	}
	float Roll = Stream.FRandRange(0.0f, TotalWeight);
	for (int32 Idx = 0; Idx < Count; ++Idx)
	{
		Roll -= FMath::Max(0.0f, OwnedVehicleConfigTypes[Idx].Proportion);
		if (Roll <= 0.0f)
		{
			return Idx;
		}
	}
	return Count - 1;
}

bool UTrafficSimSubsystem::InitializeSimulationRuntime(const UTrafficSimulationConfig* Config, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_InitializeSimulationRuntime);
	OutError.Reset();

	if (!IsInGameThread())
	{
		OutError = TEXT("初始化交通仿真运行时必须在游戏线程执行。");
		return false;
	}
	if (!IsValid(Config))
	{
		OutError = TEXT("统一仿真配置资产 (UTrafficSimulationConfig) 为空或无效。");
		return false;
	}

	UWorld* OwnerWorld = GetWorld();
	if (!OwnerWorld)
	{
		OutError = TEXT("World 无效，无法初始化交通仿真运行时。");
		return false;
	}
	World = OwnerWorld;
	if (!ZoneGraphSubsystem)
	{
		ZoneGraphSubsystem = UWorld::GetSubsystem<UZoneGraphSubsystem>(OwnerWorld);
	}

	// 确保同时绑定活动 AZoneGraphData 与 ZoneGraphStorage
	if (!ZoneGraphStorage || !IsValid(ZoneGraphData) || &ZoneGraphData->GetStorage() != ZoneGraphStorage)
	{
		for (TActorIterator<AZoneGraphData> It(OwnerWorld); It; ++It)
		{
			AZoneGraphData* CandidateData = *It;
			if (IsValid(CandidateData) && !CandidateData->IsActorBeingDestroyed())
			{
				if (!ZoneGraphStorage || &CandidateData->GetStorage() == ZoneGraphStorage)
				{
					ZoneGraphData = CandidateData;
					ZoneGraphStorage = &CandidateData->GetStorage();
					mutableZoneGraphSotrage = &CandidateData->GetStorageMutable();
					break;
				}
			}
		}
	}
	if (!ZoneGraphStorage)
	{
		OutError = TEXT("当前世界未找到有效的 ZoneGraphData，请先构建路网。");
		return false;
	}
	if (Config->VehicleTypes.IsEmpty())
	{
		OutError = TEXT("UTrafficSimulationConfig::VehicleTypes 为空，请至少配置一种车型。");
		return false;
	}

	OwnedVehicleConfigTypes.Reset();
	EntityTemplates.Reset();
	CachedVehicleLengths.Reset();
	CachedVehicleWidths.Reset();
	CachedVehiclePreviewMeshes.Reset();
	UMassRepresentationSubsystem* RepSubsystem = UWorld::GetSubsystem<UMassRepresentationSubsystem>(OwnerWorld);
	for (const FMassSpawnedEntityType& Type : Config->VehicleTypes)
	{
		const UMassEntityConfigAsset* EntityConfig = Type.EntityConfig.LoadSynchronous();
		if (!IsValid(EntityConfig))
		{
			UE_LOG(LogTrafficSim, Warning, TEXT("InitializeSimulationRuntime: 跳过无效的 EntityConfigAsset。"));
			continue;
		}
		const FMassEntityTemplate& Template = EntityConfig->GetOrCreateEntityTemplate(*OwnerWorld);
		if (!Template.IsValid())
		{
			UE_LOG(LogTrafficSim, Warning, TEXT("InitializeSimulationRuntime: 车型模板 %s 无效，已跳过。"), *EntityConfig->GetName());
			continue;
		}

		float ManualLength = 400.0f;
		float ManualWidth = 190.0f;
		int32 StaticMeshDescIdx = INDEX_NONE;
		for (const FInstancedStruct& Frag : Template.GetInitialFragmentValues())
		{
			if (Frag.GetScriptStruct() == TBaseStructure<FMassVehicleMovementFragment>::Get())
			{
				if (const FMassVehicleMovementFragment* InitMove = Frag.GetPtr<FMassVehicleMovementFragment>())
				{
					ManualLength = FMath::Max(200.0f, InitMove->VehicleLength);
					ManualWidth = FMath::Clamp(InitMove->VehicleWidth, 120.0f, 340.0f);
				}
			}
			else if (Frag.GetScriptStruct() == FMassRepresentationFragment::StaticStruct())
			{
				if (const FMassRepresentationFragment* RepFrag = Frag.GetPtr<FMassRepresentationFragment>())
				{
					StaticMeshDescIdx = RepFrag->StaticMeshDescIndex;
				}
			}
		}

		auto MeasureVisualDescDimensions = [](const FStaticMeshInstanceVisualizationDesc& Desc, float& OutLenX, float& OutWidthY)
		{
			OutLenX = 0.0f;
			OutWidthY = 0.0f;
			for (const FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc : Desc.Meshes)
			{
				if (IsValid(MeshDesc.Mesh))
				{
					FBox Box = MeshDesc.Mesh->GetBoundingBox();
					if (Box.IsValid)
					{
						if (Desc.bUseTransformOffset)
						{
							Box = Box.TransformBy(Desc.TransformOffset);
						}
						const float MeshSpanX = static_cast<float>(Box.Max.X - Box.Min.X);
						const float SymmetricSpanX = static_cast<float>(2.0 * FMath::Max(FMath::Max(0.0, Box.Max.X), FMath::Max(0.0, -Box.Min.X)));
						const float CandidateLen = FMath::Max(MeshSpanX, SymmetricSpanX);
						if (CandidateLen > 100.0f && CandidateLen < 3000.0f)
						{
							OutLenX = FMath::Max(OutLenX, CandidateLen);
						}
						const float MeshSpanY = static_cast<float>(Box.Max.Y - Box.Min.Y);
						if (MeshSpanY > 100.0f && MeshSpanY < 450.0f)
						{
							OutWidthY = FMath::Max(OutWidthY, MeshSpanY);
						}
					}
				}
			}
		};

		float ResolvedLength = ManualLength;
		float ResolvedWidth = ManualWidth;
		float ResolvedHeight = 155.0f;
		bool bCalibratedFromMesh = false;
		FTrafficVehiclePreviewMeshDesc PreviewDesc;

		// 无论是否开启长度自动校准，均提取路线 C 车身与独立四轮预览资产供 3D 发车台合批渲染
		for (const UMassEntityTraitBase* Trait : EntityConfig->GetConfig().GetTraits())
		{
			if (const UMassVisualizationTrait* VisTrait = Cast<UMassVisualizationTrait>(Trait))
			{
				const FStaticMeshInstanceVisualizationDesc& VisDesc = VisTrait->StaticMeshInstanceDesc;
				if (!PreviewDesc.BodyMesh.IsValid())
				{
					for (const FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc : VisDesc.Meshes)
					{
						if (IsValid(MeshDesc.Mesh))
						{
							PreviewDesc.BodyMesh = MeshDesc.Mesh;
							PreviewDesc.BodyTransformOffset = VisDesc.bUseTransformOffset ? VisDesc.TransformOffset : FTransform::Identity;
							PreviewDesc.BodyMaterialOverrides.Reset();
							for (UMaterialInterface* MatOverride : MeshDesc.MaterialOverrides)
							{
								PreviewDesc.BodyMaterialOverrides.Add(MatOverride);
							}
							const FBox BodyBox = MeshDesc.Mesh->GetBoundingBox().TransformBy(PreviewDesc.BodyTransformOffset);
							if (BodyBox.IsValid)
							{
								ResolvedHeight = FMath::Clamp(static_cast<float>(BodyBox.Max.Z - BodyBox.Min.Z), 110.0f, 450.0f);
							}
							break;
						}
					}
				}
			}
			else if (const UVehicleKinematicsTrait* KinTrait = Cast<UVehicleKinematicsTrait>(Trait))
			{
				if (IsValid(KinTrait->WheelMesh) && !KinTrait->WheelMounts.IsEmpty())
				{
					PreviewDesc.WheelMesh = KinTrait->WheelMesh;
					PreviewDesc.WheelMounts = KinTrait->WheelMounts;
					PreviewDesc.BaseWheelRadiusCm = FMath::Max(10.0f, KinTrait->BaseWheelRadiusCm);
					PreviewDesc.BaseWheelWidthCm = FMath::Max(5.0f, KinTrait->BaseWheelWidthCm);
				}
			}
		}

		const bool bAllowMeshCalibration = Config->bAutoCalibrateVehicleLengthFromMeshBounds
			&& (CVarTrafficAutoCalibrateVehicleLength.GetValueOnGameThread() != 0);
		if (bAllowMeshCalibration)
		{
			float MaxMeshLength = 0.0f;
			float MaxMeshWidth = 0.0f;
			for (const UMassEntityTraitBase* Trait : EntityConfig->GetConfig().GetTraits())
			{
				if (const UMassVisualizationTrait* VisTrait = Cast<UMassVisualizationTrait>(Trait))
				{
					float LenX = 0.0f, WidthY = 0.0f;
					MeasureVisualDescDimensions(VisTrait->StaticMeshInstanceDesc, LenX, WidthY);
					MaxMeshLength = FMath::Max(MaxMeshLength, LenX);
					MaxMeshWidth = FMath::Max(MaxMeshWidth, WidthY);
				}
			}
			if (MaxMeshLength <= 100.0f && RepSubsystem && StaticMeshDescIdx >= 0)
			{
				FMassInstancedStaticMeshInfoArrayView MeshInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
				const FStaticMeshInstanceVisualizationDesc& RepDesc = MeshInfos[StaticMeshDescIdx].GetDesc();
				float LenX = 0.0f, WidthY = 0.0f;
				MeasureVisualDescDimensions(RepDesc, LenX, WidthY);
				MaxMeshLength = FMath::Max(MaxMeshLength, LenX);
				MaxMeshWidth = FMath::Max(MaxMeshWidth, WidthY);
				if (!PreviewDesc.BodyMesh.IsValid())
				{
					for (const FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc : RepDesc.Meshes)
					{
						if (IsValid(MeshDesc.Mesh))
						{
							PreviewDesc.BodyMesh = MeshDesc.Mesh;
							PreviewDesc.BodyTransformOffset = RepDesc.bUseTransformOffset ? RepDesc.TransformOffset : FTransform::Identity;
							break;
						}
					}
				}
			}
			if (MaxMeshLength > 100.0f)
			{
				ResolvedLength = MaxMeshLength;
				bCalibratedFromMesh = true;
			}
			if (MaxMeshWidth > 100.0f)
			{
				ResolvedWidth = FMath::Clamp(MaxMeshWidth, 140.0f, 320.0f);
			}
		}

		PreviewDesc.VehicleLengthCm = FMath::Max(200.0f, ResolvedLength);
		PreviewDesc.VehicleWidthCm = ResolvedWidth;
		PreviewDesc.VehicleHeightCm = ResolvedHeight;

		OwnedVehicleConfigTypes.Add(Type);
		EntityTemplates.Add(&Template);
		CachedVehicleLengths.Add(FMath::Max(200.0f, ResolvedLength));
		CachedVehicleWidths.Add(ResolvedWidth);
		CachedVehiclePreviewMeshes.Add(MoveTemp(PreviewDesc));
		UE_LOG(LogTrafficSim, Log, TEXT("InitializeSimulationRuntime: 车型[%d] %s 车长=%s (手填=%.1f -> 生效=%.1f cm, 宽=%.1f cm)"),
			EntityTemplates.Num() - 1,
			*EntityConfig->GetName(),
			bCalibratedFromMesh ? TEXT("SM Bounds自动校准") : TEXT("手填配置"),
			ManualLength,
			CachedVehicleLengths.Last(),
			CachedVehicleWidths.Last());
	}

	if (EntityTemplates.IsEmpty())
	{
		VehicleConfigTypes = TConstArrayView<FMassSpawnedEntityType>();
		OutError = TEXT("所有车型 EntityConfigAsset 均加载失败或模板无效，请检查车型资产的 Mass Traits。");
		return false;
	}

	VehicleConfigTypes = OwnedVehicleConfigTypes;
	ActiveSimulationConfig = const_cast<UTrafficSimulationConfig*>(Config);
	ConnectorTag = Config->ConnectorTag;
	TagLaneSpeed = Config->TagLaneSpeed;
	TagLaneGap = Config->TagLaneGap;
	ManagedRandomStream.Initialize(Config->RandomSeed);
	NextManagedVehicleSerial = 1;

	InitializeLaneToEntitiesMap();
	RebuildManagedSpawnSources();
	RebuildIntersectionConflictTable();

	if (bHasActiveDemandSchedule)
	{
		FString ScheduleError;
		ApplyDemandSchedule(ActiveDemandSchedule, ScheduleError);
	}

	if (UTrafficLightSubsystem* Lights = OwnerWorld->GetSubsystem<UTrafficLightSubsystem>())
	{
		Lights->EnsureAllIntersectionsSignalPlansActive(Config->IntersectionTagFilter);
	}
	if (UTrafficCollisionCrashSubsystem* CrashSub = OwnerWorld->GetSubsystem<UTrafficCollisionCrashSubsystem>())
	{
		CrashSub->SetCrashSeverityConfig(Config->CrashSeverityConfig);
	}

	UE_LOG(LogTrafficSim, Log, TEXT("InitializeSimulationRuntime 完成: %d 车型模板, %d 外围入口生成源, Seed=%d"),
		EntityTemplates.Num(), ManagedSpawnSources.Num(), Config->RandomSeed);
	return true;
}

int32 UTrafficSimSubsystem::RebuildManagedSpawnSources()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_RebuildManagedSpawnSources);
	ManagedSpawnSources.Reset();
	if (!ZoneGraphStorage)
	{
		return 0;
	}

	const bool bHasIntersectionFilter = IsValid(ActiveSimulationConfig)
		&& (ActiveSimulationConfig->IntersectionTagFilter.AnyTags != FZoneGraphTagMask::None
			|| ActiveSimulationConfig->IntersectionTagFilter.AllTags != FZoneGraphTagMask::None
			|| ActiveSimulationConfig->IntersectionTagFilter.NotTags != FZoneGraphTagMask::None);

	TMap<int32, FZoneShapeType> ZoneToShapeType;
	if (IsValid(ZoneGraphData))
	{
		const TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshots();
		for (int32 SnapIdx = 0; SnapIdx < Snapshots.Num(); ++SnapIdx)
		{
			const int32 MappedZoneIdx = (Snapshots[SnapIdx].ZoneIndex != INDEX_NONE) ? Snapshots[SnapIdx].ZoneIndex : SnapIdx;
			ZoneToShapeType.Add(MappedZoneIdx, Snapshots[SnapIdx].ShapeType);
		}
	}

	TSet<int32> IntersectionZoneIndices;
	for (int32 ZoneIdx = 0; ZoneIdx < ZoneGraphStorage->Zones.Num(); ++ZoneIdx)
	{
		const FZoneData& ZoneData = ZoneGraphStorage->Zones[ZoneIdx];
		if ((ConnectorTag.IsValid() && ZoneData.Tags.Contains(ConnectorTag))
			|| (bHasIntersectionFilter && ActiveSimulationConfig->IntersectionTagFilter.Pass(ZoneData.Tags)))
		{
			IntersectionZoneIndices.Add(ZoneIdx);
			continue;
		}
		if (const FZoneShapeType* ShapeType = ZoneToShapeType.Find(ZoneIdx))
		{
			if (*ShapeType == FZoneShapeType::Polygon)
			{
				IntersectionZoneIndices.Add(ZoneIdx);
			}
			continue;
		}
		// 无快照且无 Tag 兜底：至少具备 >=3 个不同入口边的 Zone 才视为路口（避免误伤双向 Spline 道路）
		TSet<uint16> DistinctEntries;
		for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
		{
			if (ZoneGraphStorage->Lanes.IsValidIndex(LaneIdx))
			{
				DistinctEntries.Add(ZoneGraphStorage->Lanes[LaneIdx].StartEntryId);
				if (DistinctEntries.Num() >= 3)
				{
					IntersectionZoneIndices.Add(ZoneIdx);
					break;
				}
			}
		}
	}

	const float Interval = IsValid(ActiveSimulationConfig)
		? FMath::Max(0.2f, ActiveSimulationConfig->SpawnIntervalSeconds)
		: 2.5f;

	for (int32 LaneIdx = 0; LaneIdx < ZoneGraphStorage->Lanes.Num(); ++LaneIdx)
	{
		const FZoneLaneData& LaneData = ZoneGraphStorage->Lanes[LaneIdx];
		if (IntersectionZoneIndices.Contains(LaneData.ZoneIndex))
		{
			continue;
		}

		bool bHasIncomingLink = false;
		for (int32 LinkIdx = LaneData.LinksBegin; LinkIdx < LaneData.LinksEnd; ++LinkIdx)
		{
			if (ZoneGraphStorage->LaneLinks.IsValidIndex(LinkIdx)
				&& ZoneGraphStorage->LaneLinks[LinkIdx].Type == EZoneLaneLinkType::Incoming)
			{
				bHasIncomingLink = true;
				break;
			}
		}
		if (bHasIncomingLink)
		{
			continue;
		}

		float LaneLength = 0.0f;
		if (!UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, LaneIdx, LaneLength) || LaneLength < 300.0f)
		{
			continue;
		}

		const float SpawnDist = FMath::Min(250.0f, LaneLength * 0.2f);
		FZoneGraphLaneLocation SpawnLocation;
		if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, LaneIdx, SpawnDist, SpawnLocation))
		{
			continue;
		}

		FTrafficSpawnSource Source;
		Source.LaneIndex = LaneIdx;
		Source.SpawnDistance = SpawnDist;
		Source.LaneLength = LaneLength;
		Source.LaneLocation = SpawnLocation;
		Source.MinSpeed = 40.0f;
		Source.MaxSpeed = 60.0f;
		GetLaneSpeedByTagDeterministic(LaneData.Tags, Source.MaxSpeed, Source.MinSpeed, Source.LaneSpeedTag);
		Source.NextSpawnCooldown = ManagedRandomStream.FRandRange(0.2f, Interval);
		ManagedSpawnSources.Add(MoveTemp(Source));
	}

	return ManagedSpawnSources.Num();
}

void UTrafficSimSubsystem::RefreshManagedSpawnSourcesAfterGraphRebuild()
{
	if (!IsInGameThread())
	{
		return;
	}
	if (IsValid(ZoneGraphData))
	{
		ZoneGraphStorage = &ZoneGraphData->GetStorage();
		mutableZoneGraphSotrage = &ZoneGraphData->GetStorageMutable();
	}
	else if (World)
	{
		for (TActorIterator<AZoneGraphData> It(const_cast<UWorld*>(World)); It; ++It)
		{
			if (IsValid(*It) && !(*It)->IsActorBeingDestroyed())
			{
				ZoneGraphData = *It;
				ZoneGraphStorage = &(*It)->GetStorage();
				mutableZoneGraphSotrage = &(*It)->GetStorageMutable();
				break;
			}
		}
	}
	RebuildManagedSpawnSources();
	RebuildIntersectionConflictTable();

	if (bHasActiveDemandSchedule)
	{
		FString RebuildErr;
		RebuildODRoutingForActiveGraph(&RebuildErr);
		DispatchRuntime.RebindAfterGraphRebuild(
			ODRoutingTable,
			nullptr,
			ZoneGraphStorage,
			[this](const int32 TypeIdx) { return GetCachedVehicleLengthForType(TypeIdx); });
		OnDispatchScheduleChanged.Broadcast();
		SyncHeroTrackingFrame(nullptr);
	}
}

bool UTrafficSimSubsystem::SpawnVehiclesBatch(const TArray<FManagedVehicleSpawnSpec>& Specs, TArray<FMassEntityHandle>* OutSpawned)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_SpawnVehiclesBatch);
	if (OutSpawned)
	{
		OutSpawned->Reset();
	}
	if (!IsInGameThread() || Specs.IsEmpty() || !World || !ZoneGraphStorage || EntityTemplates.IsEmpty())
	{
		return false;
	}

	const uint64 SpawnGeneration = GetTrafficSpawnGeneration();
	if (!IsTrafficSpawnRequestCurrent(SpawnGeneration))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	if (!EntitySubsystem)
	{
		return false;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	struct FPreparedSpawnItem
	{
		int32 TypeIndex = 0;
		int32 LaneIndex = INDEX_NONE;
		float DistanceAlongLane = 0.0f;
		float LeftDistance = 0.0f;
		FZoneGraphLaneLocation LaneLocation;
		float MinSpeed = 40.0f;
		float MaxSpeed = 60.0f;
		FZoneGraphTag LaneSpeedTag;
		float CruiseSpeed = 50.0f;
		float InitialSpeed = 35.0f;
		float VehicleLength = 400.0f;
		float VehicleWidth = 190.0f;
		float ConflictYieldProb = 0.8f;
		int32 NextLane = INDEX_NONE;
		FName VehID = NAME_None;
		int32 VehicleRunId = INDEX_NONE;
		bool bIsPlayerHeroVehicle = false;
		int32 OriginGateIndex = INDEX_NONE;
		int32 TargetGateIndex = INDEX_NONE;
		int32 DesiredTurnMask = 0;
		bool bForcedDetour = false;
		float PaintRandomFraction = 0.5f;
		int32 BehaviorTagFlags = 0;
		float LaneChangeYieldProbOverride = -1.0f;
	};

	TMap<int32, TArray<FPreparedSpawnItem>> GroupedItems;
	for (const FManagedVehicleSpawnSpec& Spec : Specs)
	{
		if (!ZoneGraphStorage->Lanes.IsValidIndex(Spec.LaneIndex))
		{
			continue;
		}
		float LaneLength = 0.0f;
		if (!UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, Spec.LaneIndex, LaneLength) || LaneLength <= KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const float ClampedDist = FMath::Clamp(Spec.DistanceAlongLane, 0.0f, LaneLength);
		FZoneGraphLaneLocation LaneLoc;
		if (!UE::ZoneGraph::Query::CalculateLocationAlongLane(*ZoneGraphStorage, Spec.LaneIndex, ClampedDist, LaneLoc))
		{
			continue;
		}

		const int32 SafeTypeIndex = EntityTemplates.IsValidIndex(Spec.VehicleTypeIndex) ? Spec.VehicleTypeIndex : 0;
		const FZoneLaneData& LaneData = ZoneGraphStorage->Lanes[Spec.LaneIndex];

		FPreparedSpawnItem Item;
		Item.TypeIndex = SafeTypeIndex;
		Item.LaneIndex = Spec.LaneIndex;
		Item.DistanceAlongLane = ClampedDist;
		Item.LeftDistance = FMath::Max(0.0f, LaneLength - ClampedDist);
		Item.LaneLocation = LaneLoc;
		const float SampledCruise = GetLaneSpeedByTagDeterministic(LaneData.Tags, Item.MaxSpeed, Item.MinSpeed, Item.LaneSpeedTag);
		Item.CruiseSpeed = (Spec.OverrideCruiseSpeed > KINDA_SMALL_NUMBER) ? Spec.OverrideCruiseSpeed : SampledCruise;
		Item.InitialSpeed = FMath::Clamp(Item.CruiseSpeed * Spec.InitialSpeedRatio, 0.0f, Item.CruiseSpeed);
		if (Spec.MaxInitialSpeedKmh >= 0.0f)
		{
			Item.InitialSpeed = FMath::Min(Item.InitialSpeed, Spec.MaxInitialSpeedKmh);
		}
		Item.VehicleLength = GetCachedVehicleLengthForType(SafeTypeIndex);
		Item.VehicleWidth = CachedVehicleWidths.IsValidIndex(SafeTypeIndex) ? CachedVehicleWidths[SafeTypeIndex] : 190.0f;
		Item.ConflictYieldProb = FMath::Clamp(Spec.ConflictYieldProbability, 0.0f, 1.0f);
		Item.VehicleRunId = Spec.VehicleRunId;
		Item.bIsPlayerHeroVehicle = Spec.bIsPlayerHeroVehicle;
		Item.OriginGateIndex = Spec.OriginGateIndex;
		Item.TargetGateIndex = Spec.TargetGateIndex;
		Item.DesiredTurnMask = Spec.DesiredTurnMask;
		Item.BehaviorTagFlags = Spec.BehaviorTagFlags;
		Item.LaneChangeYieldProbOverride = Spec.LaneChangeYieldProbabilityOverride;
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle)) != 0)
		{
			Item.CruiseSpeed *= 0.72f;
		}
		else if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)) != 0)
		{
			Item.CruiseSpeed *= 0.84f;
			Item.ConflictYieldProb = FMath::Max(Item.ConflictYieldProb, 0.92f);
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)) != 0)
		{
			Item.CruiseSpeed *= 1.05f;
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver)) != 0)
		{
			Item.ConflictYieldProb = FMath::Max(Item.ConflictYieldProb, 0.95f);
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver)) != 0)
		{
			Item.ConflictYieldProb = FMath::Min(Item.ConflictYieldProb, 0.35f);
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0)
		{
			Item.CruiseSpeed *= 1.08f;
			Item.ConflictYieldProb = FMath::Min(Item.ConflictYieldProb, 0.28f);
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::YellowLightRunner)) != 0)
		{
			Item.ConflictYieldProb = FMath::Min(Item.ConflictYieldProb, 0.25f);
		}
		if ((Item.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0)
		{
			Item.CruiseSpeed *= 1.18f;
		}
		Item.InitialSpeed = FMath::Min(Item.InitialSpeed, Item.CruiseSpeed);
		Item.PaintRandomFraction = (Spec.PaintRandomFraction > 0.01f && Spec.PaintRandomFraction < 0.99f)
			? Spec.PaintRandomFraction
			: TrafficVehicleVisualUtil::ComputeDeterministicPaintFraction(
				GetActiveRandomSeed(),
				Spec.VehicleRunId != INDEX_NONE ? Spec.VehicleRunId : static_cast<int32>(NextManagedVehicleSerial),
				SafeTypeIndex);
		if (Spec.TargetGateIndex != INDEX_NONE && ODRoutingTable.IsBuilt())
		{
			bool bInitialDetour = false;
			Item.NextLane = ChooseNextLaneForOD(Spec.LaneIndex, Spec.TargetGateIndex, Item.DesiredTurnMask, Spec.VehicleRunId, &bInitialDetour);
			Item.bForcedDetour = bInitialDetour;
		}
		else
		{
			TArray<int32> NextLanes;
			Item.NextLane = ChooseNextLaneDeterministic(Spec.LaneIndex, NextLanes, Spec.DesiredTurnMask);
		}
		Item.VehID = (Spec.VehID != NAME_None)
			? Spec.VehID
			: (Spec.bIsPlayerHeroVehicle
				? FName(*FString::Printf(TEXT("Veh_HERO_%d"), FMath::Max(1, Spec.VehicleRunId)))
				: FName(*FString::Printf(TEXT("Veh_M_%llu"), NextManagedVehicleSerial++)));

		GroupedItems.FindOrAdd(SafeTypeIndex).Add(MoveTemp(Item));
	}

	if (GroupedItems.IsEmpty())
	{
		return false;
	}

	TWeakObjectPtr<UTrafficSimSubsystem> WeakTrafficSim(this);
	auto ExecuteSpawn = [WeakTrafficSim, SpawnGeneration, GroupedItems = MoveTemp(GroupedItems)](
		FMassEntityManager& System,
		TArray<FMassEntityHandle>* OptionalOutHandles)
	{
		UTrafficSimSubsystem* LiveSim = WeakTrafficSim.Get();
		if (!LiveSim || !LiveSim->IsTrafficSpawnRequestCurrent(SpawnGeneration) || !LiveSim->ZoneGraphStorage)
		{
			return;
		}

		TArray<FName> BroadcastIDs;
		TArray<int32> BroadcastTypes;
		TArray<FVector> BroadcastPositions;

		for (const TPair<int32, TArray<FPreparedSpawnItem>>& Group : GroupedItems)
		{
			const int32 TypeIdx = Group.Key;
			if (!LiveSim->EntityTemplates.IsValidIndex(TypeIdx) || !LiveSim->EntityTemplates[TypeIdx])
			{
				continue;
			}
			const FMassEntityTemplate& Template = *LiveSim->EntityTemplates[TypeIdx];
			if (!Template.IsValid())
			{
				continue;
			}

			const TArray<FPreparedSpawnItem>& Items = Group.Value;
			TArray<FMassEntityHandle> Created;
			{
				TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = System.BatchCreateEntities(
					Template.GetArchetype(),
					Template.GetSharedFragmentValues(),
					Items.Num(),
					Created);
				System.BatchSetEntityFragmentsValues(CreationContext->GetEntityCollection(), Template.GetInitialFragmentValues());

				for (int32 i = 0; i < Created.Num(); ++i)
				{
					const FMassEntityHandle Entity = Created[i];
					const FPreparedSpawnItem& Item = Items[i];

					if (FTransformFragment* TransformFrag = System.GetFragmentDataPtr<FTransformFragment>(Entity))
					{
						const FQuat InitRot = UVehicleMovementProcessor::MakeLaneOrientation(
							UVehicleMovementProcessor::GetSafeLaneForward(Item.LaneLocation),
							UVehicleMovementProcessor::GetSafeLaneUp(Item.LaneLocation));
						const FTransform SpawnTransform(InitRot, Item.LaneLocation.Position);
						TransformFrag->SetTransform(SpawnTransform);
					}
					if (FMassVehicleMovementFragment* MoveFrag = System.GetFragmentDataPtr<FMassVehicleMovementFragment>(Entity))
					{
						MoveFrag->LaneLocation = Item.LaneLocation;
						MoveFrag->DistanceAlongLane = Item.DistanceAlongLane;
						MoveFrag->LeftDistance = Item.LeftDistance;
						MoveFrag->MaxSpeed = Item.MaxSpeed;
						MoveFrag->MinSpeed = Item.MinSpeed;
						MoveFrag->LaneSpeedTag = Item.LaneSpeedTag;
						MoveFrag->CruiseSpeed = Item.CruiseSpeed;
						MoveFrag->TargetSpeed = Item.CruiseSpeed;
						MoveFrag->Speed = Item.InitialSpeed;
						MoveFrag->VehicleLength = Item.VehicleLength;
						MoveFrag->VehicleWidth = Item.VehicleWidth;
						MoveFrag->NextLane = Item.NextLane;
						MoveFrag->VehicleHandle = Entity;
						MoveFrag->VehID = Item.VehID;
						MoveFrag->ConflictYieldProbability = Item.ConflictYieldProb;
						MoveFrag->FreezeTime = 0.0f;
						MoveFrag->SignalWaitTime = 0.0f;
						MoveFrag->bWaitingForSignal = false;
						MoveFrag->bWaitingForLaneChange = false;
						MoveFrag->bMutualSwapAdvanceFirst = false;
						MoveFrag->bHasCollided = false;
						MoveFrag->bDetachedToCrashActor = false;
						MoveFrag->CollisionTimer = 0.0f;
						MoveFrag->bYieldingAtConflict = false;
						MoveFrag->ConflictYieldWaitTime = 0.0f;
						MoveFrag->bPendingDestroy = false;
						MoveFrag->PrevLane = INDEX_NONE;
						MoveFrag->PrevLaneLength = 0.0f;
						MoveFrag->bHasVisualTransform = false;
						MoveFrag->DesiredTurnMask = Item.DesiredTurnMask;
						MoveFrag->VehicleRunId = Item.VehicleRunId;
						MoveFrag->bIsPlayerHeroVehicle = Item.bIsPlayerHeroVehicle;
						MoveFrag->OriginGateIndex = static_cast<int16>(Item.OriginGateIndex);
						MoveFrag->TargetGateIndex = static_cast<int16>(Item.TargetGateIndex);
						MoveFrag->bRouteBrokenAtStopLine = false;
						MoveFrag->bForcedDetour = Item.bForcedDetour;
						MoveFrag->PaintRandomFraction = Item.PaintRandomFraction;
						MoveFrag->BehaviorTagFlags = Item.BehaviorTagFlags;
						MoveFrag->LaneChangeYieldProbabilityOverride = Item.LaneChangeYieldProbOverride;
						MoveFrag->bYieldingForLaneChange = false;
						MoveFrag->LaneChangeCoopYieldWaitTime = 0.0f;
						MoveFrag->LaneChangeCoopYieldCooldown = 0.0f;
						MoveFrag->LaneChangeCoopYieldTargetIndex = INDEX_NONE;
						MoveFrag->LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::None);
						MoveFrag->LaneChangeDirection = 0;
						MoveFrag->LaneChangeSourceLane = INDEX_NONE;
						MoveFrag->LaneChangeTargetLane = INDEX_NONE;
						MoveFrag->LaneChangeProgress = 0.0f;
						MoveFrag->LaneChangeDuration = 1.6f;
						MoveFrag->LaneChangeSeekTime = 0.0f;
						MoveFrag->LaneChangeCooldown = 0.0f;
						MoveFrag->LaneChangeSlowdownGapCm = -1.0f;
						MoveFrag->LaneChangeSpeedCapKmh = -1.0f;
					}

					LiveSim->RegisterVehPlateID(Item.VehID, Entity);
					if (Item.VehicleRunId != INDEX_NONE)
					{
						if (LiveSim->RunTelemetrySnapshot.PendingSpawnCount > 0)
						{
							--LiveSim->RunTelemetrySnapshot.PendingSpawnCount;
						}
						++LiveSim->RunTelemetrySnapshot.ActiveInWorldCount;

						LiveSim->DispatchRuntime.NotifyVehicleSpawned(
							Item.VehicleRunId, Item.VehID, Entity, Item.LaneIndex, LiveSim->ODRoutingTable);
						if (Item.bIsPlayerHeroVehicle)
						{
							LiveSim->OnHeroTrackingUpdated.Broadcast(LiveSim->DispatchRuntime.GetHeroTrackingSnapshot());
						}
					}
					BroadcastIDs.Add(Item.VehID);
					BroadcastTypes.Add(TypeIdx);
					BroadcastPositions.Add(Item.LaneLocation.Position);

					if (OptionalOutHandles)
					{
						OptionalOutHandles->Add(Entity);
					}
				}
			}
		}

		if (!BroadcastIDs.IsEmpty())
		{
			LiveSim->BroadcastEntitySpawnedEvent(BroadcastIDs, BroadcastTypes, BroadcastPositions);
		}
	};

	if (EntityManager.IsProcessing())
	{
		EntityManager.Defer().PushCommand<FMassDeferredCreateCommand>(
			[ExecuteSpawn = MoveTemp(ExecuteSpawn)](FMassEntityManager& System) mutable
			{
				ExecuteSpawn(System, nullptr);
			});
	}
	else
	{
		ExecuteSpawn(EntityManager, OutSpawned);
	}
	return true;
}

float UTrafficSimSubsystem::GetCachedVehicleLengthForType(const int32 TypeIndex) const
{
	if (CachedVehicleLengths.IsValidIndex(TypeIndex))
	{
		return CachedVehicleLengths[TypeIndex];
	}
	return 400.0f;
}

bool UTrafficSimSubsystem::TryBuildManagedSpawnSpecForSource(
	const FTrafficSpawnSource& Source,
	const float ClearanceCm,
	const float InitialSpeedRatio,
	const float YieldProb,
	FManagedVehicleSpawnSpec& OutSpec)
{
	const int32 TypeIndex = PickVehicleTypeIndexDeterministic();
	const float NewVehLen = GetCachedVehicleLengthForType(TypeIndex);
	const float NewHalfLen = NewVehLen * 0.5f;
	const float EffectiveSpawnDist = FMath::Clamp(
		FMath::Max(Source.SpawnDistance, NewHalfLen + 50.0f),
		0.0f,
		FMath::Max(0.0f, Source.LaneLength - 200.0f));
	const float NewFrontDist = EffectiveSpawnDist + NewHalfLen;

	bool bHasFrontInLane = false;
	float NearestBumperGapCm = FLT_MAX;
	float NearestFrontSpeedKmh = 0.0f;

	if (const TArray<FLaneVehicle>* LaneVehs = LaneToEntitiesMap.Find(Source.LaneIndex))
	{
		for (const FLaneVehicle& Existing : *LaneVehs)
		{
			const float ExistingDist = Existing.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
			const float ExistingHalfLen = FMath::Max(150.0f, Existing.VehicleMovementFragment.VehicleLength * 0.5f);
			const float BumperGapCm = (ExistingDist - ExistingHalfLen) - NewFrontDist;
			if (BumperGapCm < ClearanceCm)
			{
				return false;
			}
			if (ExistingDist > EffectiveSpawnDist && BumperGapCm < NearestBumperGapCm)
			{
				bHasFrontInLane = true;
				NearestBumperGapCm = BumperGapCm;
				NearestFrontSpeedKmh = Existing.VehicleMovementFragment.Speed;
			}
		}
	}

	constexpr float KmhToCmPerSec = 100000.0f / 3600.0f;
	constexpr float SafeComfortDecelCm = 280.0f;
	constexpr float SafeStandstillGapCm = 250.0f;

	OutSpec = FManagedVehicleSpawnSpec();
	OutSpec.VehicleTypeIndex = TypeIndex;
	OutSpec.LaneIndex = Source.LaneIndex;
	OutSpec.DistanceAlongLane = EffectiveSpawnDist;
	OutSpec.InitialSpeedRatio = InitialSpeedRatio;
	OutSpec.ConflictYieldProbability = YieldProb;

	if (bHasFrontInLane)
	{
		const float FrontVCm = FMath::Max(0.0f, NearestFrontSpeedKmh) * KmhToCmPerSec;
		const float SafeHeadwayCm = FMath::Max(0.0f, NearestBumperGapCm - SafeStandstillGapCm);
		const float SafeVCm = FMath::Sqrt(FrontVCm * FrontVCm + 2.0f * SafeComfortDecelCm * SafeHeadwayCm);
		OutSpec.MaxInitialSpeedKmh = SafeVCm / KmhToCmPerSec;
	}
	else
	{
		// 短路段前方即便暂无前车，也确保在到达车道末端停止线前可按舒适减速度刹停
		const float DistToLaneEndStopCm = FMath::Max(0.0f, Source.LaneLength - NewFrontDist - 120.0f);
		const float SafeEndStopVCm = FMath::Sqrt(2.0f * SafeComfortDecelCm * DistToLaneEndStopCm);
		OutSpec.MaxInitialSpeedKmh = SafeEndStopVCm / KmhToCmPerSec;
	}
	return true;
}

int32 UTrafficSimSubsystem::SpawnInitialWave()
{
	if (!IsManagedSimulationConfigured() || ManagedSpawnSources.IsEmpty())
	{
		return 0;
	}
	const int32 MaxActive = FMath::Max(1, ActiveSimulationConfig->MaxActiveVehicles);
	const float ClearanceCm = FMath::Max(200.0f, ActiveSimulationConfig->MinSpawnClearanceCm);
	const float InitialSpeedRatio = FMath::Clamp(ActiveSimulationConfig->InitialSpeedRatio, 0.0f, 1.0f);
	const float YieldProb = FMath::Clamp(ActiveSimulationConfig->DefaultConflictYieldProbability, 0.0f, 1.0f);

	int32 CurrentVehicleCount = 0;
	for (const TPair<int32, TArray<FLaneVehicle>>& Pair : LaneToEntitiesMap)
	{
		CurrentVehicleCount += Pair.Value.Num();
	}

	TArray<FManagedVehicleSpawnSpec> Specs;
	for (const FTrafficSpawnSource& Source : ManagedSpawnSources)
	{
		if (CurrentVehicleCount + Specs.Num() >= MaxActive)
		{
			break;
		}
		FManagedVehicleSpawnSpec Spec;
		if (TryBuildManagedSpawnSpecForSource(Source, ClearanceCm, InitialSpeedRatio, YieldProb, Spec))
		{
			Specs.Add(Spec);
		}
	}

	TArray<FMassEntityHandle> Spawned;
	if (!Specs.IsEmpty() && SpawnVehiclesBatch(Specs, &Spawned))
	{
		return Spawned.Num();
	}
	return 0;
}

bool UTrafficSimSubsystem::StartManagedSimulation(FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread())
	{
		OutError = TEXT("启动交通仿真必须在游戏线程执行。");
		return false;
	}
	if (!IsManagedSimulationConfigured())
	{
		OutError = TEXT("尚未配置 UTrafficSimulationConfig 或车型模板无效，无法启动仿真。");
		return false;
	}

	UWorld* OwnerWorld = GetWorld();
	if (OwnerWorld)
	{
		if (URoadTrafficEditSubsystem* EditControl = OwnerWorld->GetSubsystem<URoadTrafficEditSubsystem>())
		{
			if (EditControl->IsTrafficControlActive() && !EditControl->ExitDraftEditingForSimulation(OutError))
			{
				return false;
			}
		}
	}

	ResumeTrafficSpawning();
	ResetSimulationTimeControl();
	ClearRecordedCollisions();
	ManagedRandomStream.Initialize(ActiveSimulationConfig->RandomSeed);
	NextManagedVehicleSerial = 1;
	InitializeLaneToEntitiesMap();
	RebuildIntersectionConflictTable();
	if (RebuildManagedSpawnSources() <= 0)
	{
		OutError = TEXT("当前路网未检测到任何可用的外围入口车道（可能全部存在 Incoming 连接或长度不足 3m）。");
		return false;
	}

	if (OwnerWorld)
	{
		if (UTrafficLightSubsystem* Lights = OwnerWorld->GetSubsystem<UTrafficLightSubsystem>())
		{
			Lights->ResetSignalSimTime(0.0);
			Lights->EnsureAllIntersectionsSignalPlansActive(ActiveSimulationConfig->IntersectionTagFilter);
		}
		if (UTrafficCollisionCrashSubsystem* CrashSub = OwnerWorld->GetSubsystem<UTrafficCollisionCrashSubsystem>())
		{
			CrashSub->SetCrashSeverityConfig(ActiveSimulationConfig->CrashSeverityConfig);
		}
	}

	bManagedSimulationRunning = true;
	LastCountdownBroadcastRealTime = FPlatformTime::Seconds();

	const bool bUseScheduledOD = HasActiveDemandSchedule() && FTrafficODRoutingTable::IsScheduledDemandEnabled();
	if (bUseScheduledOD)
	{
		FString ODRoutingErr;
		RebuildODRoutingForActiveGraph(&ODRoutingErr);
		DispatchRuntime.ResetForNewRun(
			ODRoutingTable,
			ZoneGraphStorage,
			[this](const int32 TypeIdx) { return GetCachedVehicleLengthForType(TypeIdx); });

		RunTelemetrySnapshot.Reset(DispatchRuntime.GetTotalScheduledCount());
		DispatchRuntime.SyncDetourSummary(0, 0);

		// 初始化确定性后续补充车流伪随机流（相同种子每次重跑补充社会车 100% 一致）
		SupplementRandomStream.Initialize(ActiveDemandSchedule.RandomSeed ^ 0x5A5A1337);
		NextSupplementVehicleSerial = 1;
		const int32 NumGates = ODRoutingTable.GetGateCount();
		SupplementGateCooldowns.SetNum(NumGates);
		const float BaseSupInterval = FMath::Max(0.6f, ActiveDemandSchedule.SupplementSpawnIntervalSeconds);
		for (int32 g = 0; g < NumGates; ++g)
		{
			const FTrafficResolvedGateBinding* GateBinding = ODRoutingTable.GetResolvedGate(g);
			const float GateInterval = (GateBinding && GateBinding->SupplementFlow.SpawnIntervalOverrideSeconds > 0.05f)
				? FMath::Max(0.4f, GateBinding->SupplementFlow.SpawnIntervalOverrideSeconds)
				: BaseSupInterval;
			SupplementGateCooldowns[g] = SupplementRandomStream.FRandRange(GateInterval * 0.6f, GateInterval * 1.4f);
		}

		// t=0 瞬间将全路段预置停放的早高峰车阵（含队尾主角车）原地无缝交棒生成 Mass 实车起步
		TArray<FTrafficDispatchSpawnOrder> PreplacedOrders;
		DispatchRuntime.ConsumePreplacedVehiclesForRunStart(ODRoutingTable, PreplacedOrders);
		if (!PreplacedOrders.IsEmpty())
		{
			const float ClearanceCm = FMath::Max(200.0f, ActiveSimulationConfig->MinSpawnClearanceCm);
			const float InitialSpeedRatio = FMath::Clamp(ActiveSimulationConfig->InitialSpeedRatio, 0.0f, 1.0f);
			const float YieldProb = FMath::Clamp(ActiveSimulationConfig->DefaultConflictYieldProbability, 0.0f, 1.0f);

			TArray<FManagedVehicleSpawnSpec> PreplacedSpecs;
			PreplacedSpecs.Reserve(PreplacedOrders.Num());
			for (const FTrafficDispatchSpawnOrder& Order : PreplacedOrders)
			{
				FManagedVehicleSpawnSpec Spec;
				if (TryBuildScheduledSpawnSpecForLane(Order.SpawnLaneIndex, Order, ClearanceCm, InitialSpeedRatio, YieldProb, Spec))
				{
					PreplacedSpecs.Add(MoveTemp(Spec));
				}
			}
			if (!PreplacedSpecs.IsEmpty())
			{
				SpawnVehiclesBatch(PreplacedSpecs);
			}
		}

		OnDispatchScheduleChanged.Broadcast();
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}

	OnManagedSimulationStateChanged.Broadcast(true);

	if (!bUseScheduledOD && ActiveSimulationConfig->bSpawnInitialWaveOnStart)
	{
		SpawnInitialWave();
	}
	return true;
}

void UTrafficSimSubsystem::StopManagedSimulation(const bool bClearVehicles)
{
	if (!IsInGameThread())
	{
		return;
	}

	const bool bWasRunning = bManagedSimulationRunning;
	bManagedSimulationRunning = false;
	ActiveLaneChangeYieldRequests.Reset();
	ResetSimulationTimeControl();

	if (bClearVehicles && World)
	{
		if (UTrafficCollisionCrashSubsystem* CrashSubsystem = UWorld::GetSubsystem<UTrafficCollisionCrashSubsystem>(World))
		{
			CrashSubsystem->ClearAllCrashActors();
		}
		if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World))
		{
			FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
			if (!EntityManager.IsProcessing())
			{
				FMassEntityQuery VehicleQuery;
				VehicleQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);

				TArray<FMassEntityHandle> EntitiesToDestroy;
				TArray<FName> RemovedIds;
				FMassExecutionContext Context(EntityManager, 0.0f, false);
				VehicleQuery.ForEachEntityChunk(EntityManager, Context, [&EntitiesToDestroy, &RemovedIds](FMassExecutionContext& Chunk)
				{
					const TConstArrayView<FMassVehicleMovementFragment> Vehicles = Chunk.GetFragmentView<FMassVehicleMovementFragment>();
					for (int32 Index = 0; Index < Chunk.GetNumEntities(); ++Index)
					{
						EntitiesToDestroy.Add(Chunk.GetEntity(Index));
						if (!Vehicles[Index].VehID.IsNone())
						{
							RemovedIds.Add(Vehicles[Index].VehID);
						}
					}
				});

				if (!EntitiesToDestroy.IsEmpty())
				{
					if (UMassSpawnerSubsystem* Spawner = UWorld::GetSubsystem<UMassSpawnerSubsystem>(World))
					{
						Spawner->DestroyEntities(EntitiesToDestroy);
					}
					else
					{
						EntityManager.Defer().DestroyEntities(EntitiesToDestroy);
					}
				}
				ClearRemovedTrafficState(RemovedIds);
			}
			else
			{
				ClearAllEntities();
			}
		}
	}

	if (bHasActiveDemandSchedule && DispatchRuntime.HasSchedule())
	{
		DispatchRuntime.ResetForNewRun(
			ODRoutingTable,
			ZoneGraphStorage,
			[this](const int32 TypeIdx) { return GetCachedVehicleLengthForType(TypeIdx); });
		RunTelemetrySnapshot.Reset(DispatchRuntime.GetTotalScheduledCount());
		DispatchRuntime.SyncDetourSummary(0, 0);
		OnDispatchScheduleChanged.Broadcast();
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}

	if (bWasRunning)
	{
		OnManagedSimulationStateChanged.Broadcast(false);
	}
}

void UTrafficSimSubsystem::TickManagedSpawning(const float DeltaSeconds, FMassEntityManager& EntityManager)
{
	if (CVarTrafficManagedSpawningEnable.GetValueOnGameThread() == 0
		|| !bManagedSimulationRunning
		|| !IsValid(ActiveSimulationConfig)
		|| !ZoneGraphStorage
		|| EntityTemplates.IsEmpty()
		|| !IsTrafficSpawnRequestCurrent(GetTrafficSpawnGeneration()))
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_TickManagedSpawning);

	const float ClearanceCm = FMath::Max(200.0f, ActiveSimulationConfig->MinSpawnClearanceCm);
	const float InitialSpeedRatio = FMath::Clamp(ActiveSimulationConfig->InitialSpeedRatio, 0.0f, 1.0f);
	const float YieldProb = FMath::Clamp(ActiveSimulationConfig->DefaultConflictYieldProbability, 0.0f, 1.0f);

	// 优先走确定性有限 OD 排班发车管线（支持分口队列游标、主角车精准发车与入口净空不足顺延）
	if (HasActiveDemandSchedule() && FTrafficODRoutingTable::IsScheduledDemandEnabled() && ODRoutingTable.IsBuilt())
	{
		TArray<FTrafficDispatchSpawnOrder> Orders;
		TArray<int32> DirtyGates;
		DispatchRuntime.AdvanceFixedStep(
			DeltaSeconds,
			ODRoutingTable,
			[this, ClearanceCm](const int32 LaneIdx, const int32 VehicleTypeIdx) -> bool
			{
				return IsEntryLaneClearForScheduledSpawn(LaneIdx, VehicleTypeIdx, ClearanceCm);
			},
			[this](const int32 LaneIdx) -> int32
			{
				return GetLaneQueueCountForRouting(LaneIdx);
			},
			Orders,
			DirtyGates);

		if (!Orders.IsEmpty())
		{
			TArray<FManagedVehicleSpawnSpec> Specs;
			Specs.Reserve(Orders.Num());
			for (const FTrafficDispatchSpawnOrder& Order : Orders)
			{
				FManagedVehicleSpawnSpec Spec;
				if (TryBuildScheduledSpawnSpecForLane(Order.SpawnLaneIndex, Order, ClearanceCm, InitialSpeedRatio, YieldProb, Spec))
				{
					Specs.Add(MoveTemp(Spec));
				}
			}
			if (!Specs.IsEmpty())
			{
				SpawnVehiclesBatch(Specs);
			}
		}

		for (const int32 DirtyGateIdx : DirtyGates)
		{
			FTrafficGateDispatchQueueSnapshot GateSnap;
			if (GetGateDispatchQueueSnapshot(DirtyGateIdx, GateSnap))
			{
				OnGateDispatchQueueUpdated.Broadcast(GateSnap);
			}
		}

		RunTelemetrySnapshot.ElapsedSimTime = DispatchRuntime.GetElapsedSimTime();

		// 后续确定性种子补充社会车流（无需悬空发车台，同种子每次重跑 100% 一致）
		if (ActiveDemandSchedule.bEnableDeterministicSupplementFlow)
		{
			TickDeterministicSupplementFlow(DeltaSeconds, ClearanceCm, InitialSpeedRatio, YieldProb);
		}
		return;
	}

	int32 ActiveVehicleCount = 0;
	for (const TPair<int32, TArray<FLaneVehicle>>& Pair : LaneToEntitiesMap)
	{
		ActiveVehicleCount += Pair.Value.Num();
	}

	const int32 MaxActive = FMath::Max(1, ActiveSimulationConfig->MaxActiveVehicles);
	if (ActiveVehicleCount >= MaxActive)
	{
		return;
	}

	const float Interval = FMath::Max(0.2f, ActiveSimulationConfig->SpawnIntervalSeconds);

	TArray<FManagedVehicleSpawnSpec> Specs;
	for (FTrafficSpawnSource& Source : ManagedSpawnSources)
	{
		Source.NextSpawnCooldown -= DeltaSeconds;
		if (Source.NextSpawnCooldown > 0.0f)
		{
			continue;
		}
		Source.NextSpawnCooldown = FMath::Max(0.5f, Interval * ManagedRandomStream.FRandRange(0.75f, 1.25f));

		if (ActiveVehicleCount + Specs.Num() >= MaxActive)
		{
			continue;
		}

		FManagedVehicleSpawnSpec Spec;
		if (TryBuildManagedSpawnSpecForSource(Source, ClearanceCm, InitialSpeedRatio, YieldProb, Spec))
		{
			Specs.Add(Spec);
		}
	}

	if (!Specs.IsEmpty())
	{
		SpawnVehiclesBatch(Specs);
	}
}

int32 UTrafficSimSubsystem::RebuildIntersectionConflictTable()
{
	if (!ZoneGraphStorage)
	{
		IntersectionConflicts.Reset();
		LaneToConflictIndices.Reset();
		return 0;
	}
	const TArray<FZoneShapeSnapshot>* Snapshots = IsValid(ZoneGraphData) ? &ZoneGraphData->GetShapeSnapshots() : nullptr;
	return FIntersectionConflictSolver::BuildConflictTable(
		*ZoneGraphStorage,
		IntersectionConflicts,
		LaneToConflictIndices,
		Snapshots);
}

const TArray<int32>* UTrafficSimSubsystem::GetConflictIndicesForLane(const int32 LaneIndex) const
{
	return LaneToConflictIndices.Find(LaneIndex);
}

void UTrafficSimSubsystem::ReportTrafficCollision(const FTrafficCollisionEvent& Event, const uint64 EntityPairKey)
{
	if (ReportedCollisionEntityPairs.Contains(EntityPairKey))
	{
		return;
	}
	ReportedCollisionEntityPairs.Add(EntityPairKey);
	RecordedCollisions.Add(Event);
	UE_LOG(LogTrafficSim, Warning,
		TEXT("路口碰撞事故: Zone=%d, 路径(%d vs %d), 车辆(%s vs %s), 坐标=(%.0f, %.0f)"),
		Event.ZoneIndex,
		Event.LaneIndexA,
		Event.LaneIndexB,
		*Event.VehicleIdA.ToString(),
		*Event.VehicleIdB.ToString(),
		Event.ImpactLocation.X,
		Event.ImpactLocation.Y);
	if (HasActiveDemandSchedule())
	{
		DispatchRuntime.NotifyVehicleCollided(Event.VehicleIdA, Event.ImpactLocation);
		DispatchRuntime.NotifyVehicleCollided(Event.VehicleIdB, Event.ImpactLocation);
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}
	OnTrafficCollisionOccurred.Broadcast(Event);
}

void UTrafficSimSubsystem::ClearRecordedCollisions()
{
	RecordedCollisions.Reset();
	ReportedCollisionEntityPairs.Reset();
	if (World)
	{
		if (UTrafficCollisionCrashSubsystem* CrashSubsystem = UWorld::GetSubsystem<UTrafficCollisionCrashSubsystem>(World))
		{
			CrashSubsystem->ClearAllCrashActors();
		}
	}
}

int32 UTrafficSimSubsystem::GetActiveRandomSeed() const
{
	return IsValid(ActiveSimulationConfig) ? ActiveSimulationConfig->RandomSeed : 1337;
}

bool UTrafficSimSubsystem::IsIntersectionConflictYieldEnabled() const
{
	return !IsValid(ActiveSimulationConfig) || ActiveSimulationConfig->bEnableIntersectionConflictYield;
}

static TAutoConsoleVariable<int32> CVarTrafficLaneChangeCoopYieldEnableOverride(
	TEXT("TrafficSim.LaneChange.CoopYieldEnable"),
	-1,
	TEXT("变道主动拉链礼让总开关覆写 (-1=跟随 DA_TrafficConfig, 0=强制关闭, 1=强制开启)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficLaneChangeYieldProbOverride(
	TEXT("TrafficSim.LaneChange.YieldProbabilityOverride"),
	-1.0f,
	TEXT("全局强制覆写变道主动礼让概率 (<0=跟随 DA_TrafficConfig+车辆标签调制, [0.0..1.0]=全局统一礼让概率)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficLaneChangeCoopYieldLookaheadCmOverride(
	TEXT("TrafficSim.LaneChange.CoopYieldMaxLookaheadCm"),
	-1.0f,
	TEXT("覆写后车响应相邻车道打灯变道车的最大前瞻距离 (cm, <=0=跟随 DA_TrafficConfig)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficLaneChangeCoopYieldStopBufferCmOverride(
	TEXT("TrafficSim.LaneChange.CoopYieldStopBufferCm"),
	-1.0f,
	TEXT("覆写主动礼让在变道车投影车尾后方预留的切入净空 (cm, <=0=跟随 DA_TrafficConfig)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficLaneChangeCoopYieldMaxWaitSecOverride(
	TEXT("TrafficSim.LaneChange.CoopYieldMaxWaitSec"),
	-1.0f,
	TEXT("覆写主动礼让最长等待时长防死锁阈值 (秒, <=0=跟随 DA_TrafficConfig)"),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTrafficLaneChangeCoopYieldCooldownSecOverride(
	TEXT("TrafficSim.LaneChange.CoopYieldCooldownSec"),
	-1.0f,
	TEXT("覆写礼让超时放弃后的冷却时长 (秒, <=0=跟随 DA_TrafficConfig)"),
	ECVF_Default);

bool UTrafficSimSubsystem::IsLaneChangeCooperativeYieldEnabled() const
{
	const int32 OverrideVal = CVarTrafficLaneChangeCoopYieldEnableOverride.GetValueOnGameThread();
	if (OverrideVal == 0)
	{
		return false;
	}
	if (OverrideVal > 0)
	{
		return true;
	}
	return !IsValid(ActiveSimulationConfig) || ActiveSimulationConfig->LaneChangeYieldConfig.bEnableCooperativeYield;
}

FTrafficLaneChangeYieldConfig UTrafficSimSubsystem::GetEffectiveLaneChangeYieldConfig() const
{
	FTrafficLaneChangeYieldConfig Config = IsValid(ActiveSimulationConfig)
		? ActiveSimulationConfig->LaneChangeYieldConfig
		: FTrafficLaneChangeYieldConfig();

	Config.bEnableCooperativeYield = IsLaneChangeCooperativeYieldEnabled();

	const float LookaheadOverride = CVarTrafficLaneChangeCoopYieldLookaheadCmOverride.GetValueOnGameThread();
	if (LookaheadOverride > 0.0f)
	{
		Config.MaxLookaheadDistanceCm = FMath::Max(400.0f, LookaheadOverride);
	}
	const float StopBufferOverride = CVarTrafficLaneChangeCoopYieldStopBufferCmOverride.GetValueOnGameThread();
	if (StopBufferOverride > 0.0f)
	{
		Config.YieldStopBufferCm = FMath::Max(150.0f, StopBufferOverride);
	}
	const float MaxWaitOverride = CVarTrafficLaneChangeCoopYieldMaxWaitSecOverride.GetValueOnGameThread();
	if (MaxWaitOverride > 0.0f)
	{
		Config.MaxYieldWaitSeconds = FMath::Max(0.5f, MaxWaitOverride);
	}
	const float CooldownOverride = CVarTrafficLaneChangeCoopYieldCooldownSecOverride.GetValueOnGameThread();
	if (CooldownOverride > 0.0f)
	{
		Config.YieldCooldownSeconds = FMath::Max(0.5f, CooldownOverride);
	}
	return Config;
}

float UTrafficSimSubsystem::GetGlobalLaneChangeYieldProbabilityOverride() const
{
	return CVarTrafficLaneChangeYieldProbOverride.GetValueOnGameThread();
}

float UTrafficSimSubsystem::ResolveLaneChangeYieldProbability(
	const int32 YielderBehaviorTagFlags,
	const int32 SeekerBehaviorTagFlags,
	const float PerVehicleOverride) const
{
	const float GlobalOverride = GetGlobalLaneChangeYieldProbabilityOverride();
	if (GlobalOverride >= 0.0f)
	{
		return FMath::Clamp(GlobalOverride, 0.0f, 1.0f);
	}
	if (PerVehicleOverride >= 0.0f)
	{
		return FMath::Clamp(PerVehicleOverride, 0.0f, 1.0f);
	}
	return GetEffectiveLaneChangeYieldConfig().ComputeEffectiveYieldProbability(YielderBehaviorTagFlags, SeekerBehaviorTagFlags);
}

void UTrafficSimSubsystem::ResetActiveLaneChangeYieldRequests()
{
	ActiveLaneChangeYieldRequests.Reset();
}

void UTrafficSimSubsystem::RegisterLaneChangeYieldRequest(const FLaneChangeYieldRequest& Request)
{
	if (Request.TargetLaneIndex == INDEX_NONE)
	{
		return;
	}
	ActiveLaneChangeYieldRequests.FindOrAdd(Request.TargetLaneIndex).Add(Request);
}

const TArray<FLaneChangeYieldRequest>* UTrafficSimSubsystem::GetLaneChangeYieldRequestsForLane(const int32 TargetLaneIndex) const
{
	return ActiveLaneChangeYieldRequests.Find(TargetLaneIndex);
}

static TAutoConsoleVariable<int32> CVarTrafficCollisionDetectionModeOverride(
	TEXT("TrafficSim.Collision.DetectionMode"),
	-1,
	TEXT("路口碰撞检测按需开关覆盖 (-1=跟随 DA_TrafficConfig, 0=Off关闭, 1=AutoOnConflict按冲突按需开启, 2=AlwaysInIntersections全路口开启)"),
	ECVF_Default);

bool UTrafficSimSubsystem::IsIntersectionCollisionDetectionEnabled() const
{
	return GetEffectiveCollisionDetectionMode() != ETrafficCollisionDetectionMode::Off;
}

ETrafficCollisionDetectionMode UTrafficSimSubsystem::GetEffectiveCollisionDetectionMode() const
{
	const int32 OverrideVal = CVarTrafficCollisionDetectionModeOverride.GetValueOnGameThread();
	if (OverrideVal == 0)
	{
		return ETrafficCollisionDetectionMode::Off;
	}
	if (OverrideVal == 1)
	{
		return ETrafficCollisionDetectionMode::AutoOnConflict;
	}
	if (OverrideVal == 2)
	{
		return ETrafficCollisionDetectionMode::AlwaysInIntersections;
	}

	if (!IsValid(ActiveSimulationConfig))
	{
		return ETrafficCollisionDetectionMode::AutoOnConflict;
	}
	if (!ActiveSimulationConfig->bEnableIntersectionCollisionDetection)
	{
		return ETrafficCollisionDetectionMode::Off;
	}
	return ActiveSimulationConfig->CollisionDetectionMode;
}

float UTrafficSimSubsystem::GetAccidentClearDurationSeconds() const
{
	return IsValid(ActiveSimulationConfig) ? FMath::Max(0.0f, ActiveSimulationConfig->AccidentClearDurationSeconds) : 0.0f;
}

void UTrafficSimSubsystem::SetSimulationTimeScale(const float NewScale)
{
	const float ClampedScale = FMath::Clamp(NewScale, 0.25f, 16.0f);
	if (!FMath::IsNearlyEqual(SimulationTimeScale, ClampedScale, KINDA_SMALL_NUMBER))
	{
		SimulationTimeScale = ClampedScale;
		OnSimulationSpeedChanged.Broadcast(GetEffectiveSimulationTimeScale(), bSimulationPaused);
	}
}

void UTrafficSimSubsystem::SetSimulationPaused(const bool bPause)
{
	if (bSimulationPaused != bPause)
	{
		bSimulationPaused = bPause;
		OnSimulationSpeedChanged.Broadcast(GetEffectiveSimulationTimeScale(), bSimulationPaused);
	}
}

void UTrafficSimSubsystem::ToggleSimulationPaused()
{
	SetSimulationPaused(!bSimulationPaused);
}

float UTrafficSimSubsystem::CycleSimulationTimeScale()
{
	float NextScale = 1.0f;
	if (SimulationTimeScale < 1.5f)
	{
		NextScale = 2.0f;
	}
	else if (SimulationTimeScale < 3.0f)
	{
		NextScale = 4.0f;
	}
	else if (SimulationTimeScale < 6.0f)
	{
		NextScale = 8.0f;
	}
	else
	{
		NextScale = 1.0f;
	}

	bSimulationPaused = false;
	SimulationTimeScale = NextScale;
	OnSimulationSpeedChanged.Broadcast(GetEffectiveSimulationTimeScale(), bSimulationPaused);
	return SimulationTimeScale;
}

void UTrafficSimSubsystem::ResetSimulationTimeControl()
{
	const bool bHadCustomState = bSimulationPaused
		|| !FMath::IsNearlyEqual(SimulationTimeScale, 1.0f, KINDA_SMALL_NUMBER)
		|| FixedStepAccumulator > 0.0;
	bSimulationPaused = false;
	SimulationTimeScale = 1.0f;
	FixedStepAccumulator = 0.0;
	if (bHadCustomState)
	{
		OnSimulationSpeedChanged.Broadcast(1.0f, false);
	}
}

int32 UTrafficSimSubsystem::ConsumeFixedSimulationSteps(
	const float RealDeltaSeconds,
	const float FixedStepDt,
	const int32 MaxStepsPerFrame)
{
	if (bSimulationPaused
		|| RealDeltaSeconds <= 0.0f
		|| FixedStepDt <= KINDA_SMALL_NUMBER
		|| MaxStepsPerFrame <= 0)
	{
		return 0;
	}

	const double ClampedRealDt = static_cast<double>(FMath::Min(RealDeltaSeconds, 0.1f));
	const double StepDtD = static_cast<double>(FixedStepDt);
	FixedStepAccumulator += ClampedRealDt * static_cast<double>(SimulationTimeScale);

	int32 NumSteps = static_cast<int32>(FMath::FloorToDouble(FixedStepAccumulator / StepDtD));
	if (NumSteps > MaxStepsPerFrame)
	{
		NumSteps = MaxStepsPerFrame;
		FixedStepAccumulator -= static_cast<double>(NumSteps) * StepDtD;
		FixedStepAccumulator = FMath::Clamp(FixedStepAccumulator, 0.0, StepDtD * 0.999);
	}
	else if (NumSteps > 0)
	{
		FixedStepAccumulator -= static_cast<double>(NumSteps) * StepDtD;
	}
	return NumSteps;
}

void UTrafficSimSubsystem::HandleMassPrePhysicsStart(const float DeltaSeconds)
{
	if (!IsInGameThread())
	{
		return;
	}
	UWorld* OwnerWorld = GetWorld();
	if (!OwnerWorld || !OwnerWorld->IsGameWorld() || OwnerWorld->IsPaused())
	{
		return;
	}
	StepFixedSimulationFrame(DeltaSeconds);
}

void UTrafficSimSubsystem::StepFixedSimulationFrame(const float RealDeltaSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_StepFixedSimulationFrame);

	UWorld* OwnerWorld = GetWorld();
	if (!OwnerWorld)
	{
		return;
	}

	if (UTrafficLightSubsystem* Lights = OwnerWorld->GetSubsystem<UTrafficLightSubsystem>())
	{
		Lights->MarkProcessorTickedThisFrame();
	}

	const float EffectiveScale = GetEffectiveSimulationTimeScale();
	if (bSimulationPaused || EffectiveScale <= 0.0f || !ZoneGraphStorage)
	{
		return;
	}

	UMassEntitySubsystem* EntitySubsystem = OwnerWorld->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem)
	{
		return;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (EntityManager.IsProcessing())
	{
		return;
	}

	if (!IsValid(StepProcessor))
	{
		StepProcessor = NewObject<UTrafficSimulationStepProcessor>(OwnerWorld);
		if (StepProcessor)
		{
			StepProcessor->Initialize(*OwnerWorld);
		}
	}
	if (!IsValid(StepProcessor))
	{
		return;
	}

	if (CVarTrafficUseFixedStepSubstepping.GetValueOnGameThread() != 0)
	{
		const float FixedHz = FMath::Clamp(CVarTrafficFixedStepHz.GetValueOnGameThread(), 15.0f, 120.0f);
		const float FixedDt = 1.0f / FixedHz;
		const int32 MaxSubsteps = FMath::Max(1, CVarTrafficMaxSubstepsPerFrame.GetValueOnGameThread());
		const int32 NumSteps = ConsumeFixedSimulationSteps(RealDeltaSeconds, FixedDt, MaxSubsteps);
		for (int32 StepIdx = 0; StepIdx < NumSteps; ++StepIdx)
		{
			FMassProcessingContext StepCtx(EntityManager, FixedDt);
			UE::Mass::Executor::Run(*StepProcessor, StepCtx);
		}
	}
	else
	{
		const float ScaledDt = FMath::Min(RealDeltaSeconds * EffectiveScale, 0.05f);
		if (ScaledDt > 0.0f)
		{
			FMassProcessingContext StepCtx(EntityManager, ScaledDt);
			UE::Mass::Executor::Run(*StepProcessor, StepCtx);
		}
	}

	if (HasActiveDemandSchedule())
	{
		SyncHeroTrackingFrame(&EntityManager);

		// 5Hz 低频节流刷新待发倒计时，防止高帧率下每帧重排队列列表 UI
		const double NowReal = FPlatformTime::Seconds();
		if (NowReal - LastCountdownBroadcastRealTime >= 0.2)
		{
			LastCountdownBroadcastRealTime = NowReal;
			BroadcastAllGateSnapshots();
		}
	}
}

void UTrafficSimSubsystem::ResolveActiveZoneGraphPointers()
{
	UWorld* OwnerWorld = GetWorld();
	if (!OwnerWorld)
	{
		return;
	}
	World = OwnerWorld;
	if (IsValid(ZoneGraphData) && !ZoneGraphData->IsActorBeingDestroyed())
	{
		ZoneGraphStorage = &ZoneGraphData->GetStorage();
		mutableZoneGraphSotrage = &ZoneGraphData->GetStorageMutable();
		return;
	}

	for (TActorIterator<AZoneGraphData> It(OwnerWorld); It; ++It)
	{
		AZoneGraphData* CandidateData = *It;
		if (IsValid(CandidateData) && !CandidateData->IsActorBeingDestroyed())
		{
			ZoneGraphData = CandidateData;
			ZoneGraphStorage = &CandidateData->GetStorage();
			mutableZoneGraphSotrage = &CandidateData->GetStorageMutable();
			break;
		}
	}
}

void UTrafficSimSubsystem::RebuildODRoutingForActiveGraph(FString* OutError)
{
	ResolveActiveZoneGraphPointers();
	if (!ZoneGraphStorage)
	{
		if (OutError)
		{
			*OutError = TEXT("当前世界未找到有效的 ZoneGraphStorage，无法构建 OD 路由表。");
		}
		return;
	}

	TConstArrayView<FZoneShapeSnapshot> Snapshots;
	if (IsValid(ZoneGraphData))
	{
		Snapshots = ZoneGraphData->GetShapeSnapshots();
	}
	const FZoneGraphTagFilter* IntersectionFilter = IsValid(ActiveSimulationConfig)
		? &ActiveSimulationConfig->IntersectionTagFilter
		: nullptr;

	ODRoutingTable.Rebuild(
		*ZoneGraphStorage,
		ActiveDemandSchedule.Gates,
		Snapshots,
		ConnectorTag,
		IntersectionFilter,
		OutError);

	// 自动从当前世界的程序化道路材质实测读取白实线与停止线退让距离，保证逻辑实线与渲染白实线 100% 同步
	float SolidLenCm = -1.0f;
	float SetbackCm = -1.0f;
	if (ARoadProceduralGeneratorActor::FindEffectiveRoadMarkingBoundsInWorld(GetWorld(), SolidLenCm, SetbackCm))
	{
		ODRoutingTable.SetRoadMarkingBoundsOverrideCm(SolidLenCm, SetbackCm);
	}
	else
	{
		ODRoutingTable.SetRoadMarkingBoundsOverrideCm(-1.0f, -1.0f);
	}
}

bool UTrafficSimSubsystem::ApplyDemandSchedule(const FTrafficDemandSchedule& Schedule, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficSimSubsystem_ApplyDemandSchedule);
	OutError.Reset();

	ActiveDemandSchedule = Schedule;
	RebuildODRoutingForActiveGraph(&OutError);
	if (!ODRoutingTable.IsBuilt())
	{
		bHasActiveDemandSchedule = false;
		return false;
	}

	TArray<float> Weights;
	Weights.Reserve(OwnedVehicleConfigTypes.Num());
	for (const FMassSpawnedEntityType& Type : OwnedVehicleConfigTypes)
	{
		Weights.Add(FMath::Max(0.0f, Type.Proportion));
	}

	auto ResolveExplicitVehicleType = [this](const TSoftObjectPtr<UMassEntityConfigAsset>& AssetRef, const int32 FallbackIdx) -> int32
	{
		if (!AssetRef.IsNull())
		{
			const FSoftObjectPath TargetPath = AssetRef.ToSoftObjectPath();
			for (int32 i = 0; i < OwnedVehicleConfigTypes.Num(); ++i)
			{
				if (OwnedVehicleConfigTypes[i].EntityConfig.ToSoftObjectPath() == TargetPath)
				{
					return i;
				}
			}
		}
		return FallbackIdx;
	};

	if (!DispatchRuntime.BuildFromSchedule(
		ActiveDemandSchedule,
		ODRoutingTable,
		Weights,
		OutError,
		ZoneGraphStorage,
		[this](const int32 TypeIdx) { return GetCachedVehicleLengthForType(TypeIdx); },
		ResolveExplicitVehicleType))
	{
		bHasActiveDemandSchedule = false;
		return false;
	}

	bHasActiveDemandSchedule = true;
	RunTelemetrySnapshot.Reset(DispatchRuntime.GetTotalScheduledCount());
	DispatchRuntime.SyncDetourSummary(0, 0);
	for (const FTrafficResolvedGateBinding& Gate : ODRoutingTable.GetResolvedGates())
	{
		UE_LOG(LogTrafficSim, Log,
			TEXT("ApplyDemandSchedule Gate[%s] (%s): Zone=%d, Anchor=(%.0f, %.0f, %.0f), Inward=(%.2f, %.2f), EntryLanes=%d, ExitLanes=%d"),
			*Gate.GateId.ToString(),
			*Gate.DisplayName.ToString(),
			Gate.FixedTrunkZoneIndex,
			Gate.ResolvedAnchorLocation.X,
			Gate.ResolvedAnchorLocation.Y,
			Gate.ResolvedAnchorLocation.Z,
			Gate.InwardDirection.X,
			Gate.InwardDirection.Y,
			Gate.EntryLaneIndices.Num(),
			Gate.ExitLaneIndices.Num());
	}
	OnDispatchScheduleChanged.Broadcast();
	OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	return true;
}

void UTrafficSimSubsystem::ClearDemandSchedule()
{
	bHasActiveDemandSchedule = false;
	ActiveDemandSchedule = FTrafficDemandSchedule();
	DispatchRuntime.Reset();
	ODRoutingTable.Reset();
	OnDispatchScheduleChanged.Broadcast();
	OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
}

void UTrafficSimSubsystem::GetStagingDockSnapshots(TArray<FTrafficGateDispatchQueueSnapshot>& OutSnapshots, const int32 MaxUpcomingPerGate) const
{
	OutSnapshots.Reset();
	if (!HasActiveDemandSchedule() || !ODRoutingTable.IsBuilt())
	{
		return;
	}

	DispatchRuntime.BuildAllActiveGateSnapshots(
		ODRoutingTable,
		[this](const int32 TypeIdx) { return ResolveVehicleDisplayMeta(TypeIdx); },
		MaxUpcomingPerGate,
		OutSnapshots);
}

bool UTrafficSimSubsystem::GetGateDispatchQueueSnapshot(const int32 GateIndex, FTrafficGateDispatchQueueSnapshot& OutSnapshot, const int32 MaxUpcomingPerGate) const
{
	if (!HasActiveDemandSchedule() || !ODRoutingTable.IsBuilt())
	{
		return false;
	}
	return DispatchRuntime.BuildGateSnapshot(
		GateIndex,
		ODRoutingTable,
		[this](const int32 TypeIdx) { return ResolveVehicleDisplayMeta(TypeIdx); },
		MaxUpcomingPerGate,
		OutSnapshot);
}

void UTrafficSimSubsystem::NotifyHeroStagingSlotTransform(const FTransform& SlotTransform)
{
	DispatchRuntime.SetHeroStagingSlotTransform(SlotTransform);
	if (HasActiveDemandSchedule())
	{
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}
}

bool UTrafficSimSubsystem::GetVehiclePreviewMeshDesc(const int32 TypeIndex, FTrafficVehiclePreviewMeshDesc& OutDesc) const
{
	if (CachedVehiclePreviewMeshes.IsValidIndex(TypeIndex))
	{
		OutDesc = CachedVehiclePreviewMeshes[TypeIndex];
		return OutDesc.IsValid();
	}
	return false;
}

FTrafficVehicleDisplayMeta UTrafficSimSubsystem::ResolveVehicleDisplayMeta(const int32 TypeIndex) const
{
	FTrafficVehicleDisplayMeta Result;
	if (IsValid(ActiveSimulationConfig))
	{
		// 1. 优先按 SoftObjectPtr<UMassEntityConfigAsset> 精确匹配，避免调整数组顺序导致错位
		if (OwnedVehicleConfigTypes.IsValidIndex(TypeIndex))
		{
			const FSoftObjectPath TargetPath = OwnedVehicleConfigTypes[TypeIndex].EntityConfig.ToSoftObjectPath();
			for (const FTrafficVehicleDisplayMeta& Candidate : ActiveSimulationConfig->VehicleDisplayMetas)
			{
				if (!Candidate.EntityConfig.IsNull() && Candidate.EntityConfig.ToSoftObjectPath() == TargetPath)
				{
					Result = Candidate;
					break;
				}
			}
		}

		// 2. 若未按资产路径匹配到，则按索引回退
		if (Result.DisplayName.IsEmpty() && ActiveSimulationConfig->VehicleDisplayMetas.IsValidIndex(TypeIndex))
		{
			const FTrafficVehicleDisplayMeta& IndexedMeta = ActiveSimulationConfig->VehicleDisplayMetas[TypeIndex];
			if (IndexedMeta.EntityConfig.IsNull())
			{
				Result = IndexedMeta;
			}
		}
	}

	if (Result.DisplayName.IsEmpty())
	{
		if (OwnedVehicleConfigTypes.IsValidIndex(TypeIndex) && !OwnedVehicleConfigTypes[TypeIndex].EntityConfig.IsNull())
		{
			FString AssetName = OwnedVehicleConfigTypes[TypeIndex].EntityConfig.GetAssetName();
			AssetName.RemoveFromStart(TEXT("DA_MassTraffic_CNVeh_"));
			AssetName.RemoveFromStart(TEXT("DA_MassTraffic_CS_"));
			AssetName.RemoveFromStart(TEXT("DA_MassTraffic_"));
			Result.DisplayName = FText::FromString(AssetName);
		}
		else
		{
			Result.DisplayName = FText::Format(NSLOCTEXT("TrafficSim", "DefaultVehTypeFmt", "通勤车辆 #{0}"), FText::AsNumber(TypeIndex + 1));
		}
	}

	if (Result.BehaviorTooltip.IsEmpty())
	{
		switch (Result.VehicleRole)
		{
		case ETrafficVehicleRole::SlowHeavyTruck:
			Result.BehaviorTooltip = NSLOCTEXT("TrafficSim", "TipSlowTruck", "慢起步、低加速、占双倍车位——建议拆专用道快慢分流");
			break;
		case ETrafficVehicleRole::AggressiveCutter:
			Result.BehaviorTooltip = NSLOCTEXT("TrafficSim", "TipCutter", "邻道排队短时强行切线——建议均衡进口道转向负载");
			break;
		case ETrafficVehicleRole::YellowLightRunner:
			Result.BehaviorTooltip = NSLOCTEXT("TrafficSim", "TipYellowRunner", "清空期仍抢行闯线——建议留足清空保护期与绿波");
			break;
		case ETrafficVehicleRole::EmergencyAmbulance:
			Result.BehaviorTooltip = NSLOCTEXT("TrafficSim", "TipAmbulance", "紧急优先通行车辆——需提前排空下游并给足绿波窗口");
			break;
		default:
			Result.BehaviorTooltip = NSLOCTEXT("TrafficSim", "TipStandard", "常规早高峰通勤车辆，严格遵守标线与信号灯通行");
			break;
		}
	}

	return Result;
}

void UTrafficSimSubsystem::RefreshDraftReachabilityForStaging(
	const FZoneGraphStorage& CandidateStorage,
	const TConstArrayView<FZoneShapeSnapshot> CandidateSnapshots)
{
	if (!HasActiveDemandSchedule() || !ODRoutingTable.IsBuilt())
	{
		return;
	}

	FTrafficODRoutingTable DraftRouting;
	const FZoneGraphTagFilter* IntersectionFilter = IsValid(ActiveSimulationConfig)
		? &ActiveSimulationConfig->IntersectionTagFilter
		: nullptr;
	if (DraftRouting.Rebuild(CandidateStorage, ActiveDemandSchedule.Gates, CandidateSnapshots, ConnectorTag, IntersectionFilter, nullptr))
	{
		DispatchRuntime.RefreshDraftReachability(ODRoutingTable, &DraftRouting, &CandidateStorage);
		BroadcastAllGateSnapshots();
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}
}

int32 UTrafficSimSubsystem::ChooseNextLaneForOD(
	const int32 CurLaneIndex,
	const int32 TargetGateIndex,
	int32& InOutDesiredTurnMask,
	const int32 TieBreakSeed,
	bool* OutForcedDetour) const
{
	if (OutForcedDetour)
	{
		*OutForcedDetour = false;
	}
	if (!ZoneGraphStorage || !ODRoutingTable.IsBuilt() || TargetGateIndex == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	const int32 NextLane = ODRoutingTable.ChooseNextLaneForTargetGate(
		*ZoneGraphStorage,
		CurLaneIndex,
		TargetGateIndex,
		[this](const int32 LaneIdx) { return GetLaneQueueCountForRouting(LaneIdx); },
		TieBreakSeed);

	if (NextLane != INDEX_NONE)
	{
		InOutDesiredTurnMask = ODRoutingTable.GetNextIntersectionTurnMask(NextLane, TargetGateIndex);
		return NextLane;
	}

	// 锁位改道偏航语义：若当前车道已因玩家修改箭头无法去原目标，但该车道仍有合法的 Outgoing 转向路径，
	// 车辆必须按照当前已划定的车道箭头继续行驶（不再卡死在停止线），驶入非目标出口时触发偏离导航扣分！
	InOutDesiredTurnMask = 0;
	if (ZoneGraphStorage->Lanes.IsValidIndex(CurLaneIndex))
	{
		const FZoneLaneData& CurLane = ZoneGraphStorage->Lanes[CurLaneIndex];
		TArray<int32, TInlineAllocator<8>> LegalOutgoingLanes;
		for (int32 LinkIdx = CurLane.LinksBegin; LinkIdx < CurLane.LinksEnd; ++LinkIdx)
		{
			if (!ZoneGraphStorage->LaneLinks.IsValidIndex(LinkIdx))
			{
				continue;
			}
			const FZoneLaneLinkData& Link = ZoneGraphStorage->LaneLinks[LinkIdx];
			if (Link.Type == EZoneLaneLinkType::Outgoing && ZoneGraphStorage->Lanes.IsValidIndex(Link.DestLaneIndex))
			{
				LegalOutgoingLanes.Add(Link.DestLaneIndex);
			}
		}
		if (!LegalOutgoingLanes.IsEmpty())
		{
			LegalOutgoingLanes.Sort();
			const uint32 PickIdx = static_cast<uint32>(TieBreakSeed >= 0 ? TieBreakSeed : -TieBreakSeed)
				% static_cast<uint32>(LegalOutgoingLanes.Num());
			if (OutForcedDetour)
			{
				*OutForcedDetour = true;
			}
			return LegalOutgoingLanes[static_cast<int32>(PickIdx)];
		}
	}

	return INDEX_NONE;
}

void UTrafficSimSubsystem::ReportVehicleFinished(
	const int32 VehicleRunId,
	const bool bIsPlayerHero,
	const FName VehID,
	const int32 OriginGateIndex,
	const int32 TargetGateIndex,
	const ETrafficVehicleFinishReason Reason,
	const FVector& WorldLocation,
	const int32 CurrentLaneIndex,
	const int32 ActualExitGateIndex)
{
	if (VehicleRunId != INDEX_NONE)
	{
		DispatchRuntime.NotifyVehicleFinished(VehicleRunId, Reason, WorldLocation);
		if (bIsPlayerHero)
		{
			OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
		}
	}

	FTrafficVehicleFinishEvent Event;
	Event.VehicleRunId = VehicleRunId;
	Event.bIsPlayerHeroVehicle = bIsPlayerHero;
	Event.VehID = VehID;
	Event.Reason = Reason;
	Event.FinishLogicalTime = DispatchRuntime.GetElapsedSimTime();
	Event.WorldLocation = WorldLocation;
	if (const FTrafficResolvedGateBinding* Origin = ODRoutingTable.GetResolvedGate(OriginGateIndex))
	{
		Event.OriginGateId = Origin->GateId;
	}
	const FTrafficResolvedGateBinding* Target = ODRoutingTable.GetResolvedGate(TargetGateIndex);
	if (Target)
	{
		Event.TargetGateId = Target->GateId;
	}
	const FTrafficResolvedGateBinding* ActualExit = ODRoutingTable.GetResolvedGate(ActualExitGateIndex);
	if (ActualExit)
	{
		Event.ActualExitGateId = ActualExit->GateId;
	}
	if (ZoneGraphStorage && ZoneGraphStorage->Lanes.IsValidIndex(CurrentLaneIndex))
	{
		Event.IntersectionZoneIndex = ZoneGraphStorage->Lanes[CurrentLaneIndex].ZoneIndex;
		Event.EdgeEntryId = static_cast<int32>(ZoneGraphStorage->Lanes[CurrentLaneIndex].StartEntryId);
	}

	// 更新本轮运行遥测与偏航扣分统计（严格区分：计划排班车 VehicleRunId != INDEX_NONE 与自由补充车）
	if (VehicleRunId != INDEX_NONE && Reason != ETrafficVehicleFinishReason::ClearedByEditReset)
	{
		if (RunTelemetrySnapshot.ActiveInWorldCount > 0)
		{
			--RunTelemetrySnapshot.ActiveInWorldCount;
		}
		RunTelemetrySnapshot.ElapsedSimTime = Event.FinishLogicalTime;

		switch (Reason)
		{
		case ETrafficVehicleFinishReason::ArrivedAtTarget:
			++RunTelemetrySnapshot.ArrivedCount;
			if (RunTelemetrySnapshot.FirstArrivalTime < 0.0f)
			{
				RunTelemetrySnapshot.FirstArrivalTime = Event.FinishLogicalTime;
			}
			RunTelemetrySnapshot.LastArrivalTime = FMath::Max(RunTelemetrySnapshot.LastArrivalTime, Event.FinishLogicalTime);
			if (bIsPlayerHero)
			{
				RunTelemetrySnapshot.bHeroArrivedAtTarget = true;
				RunTelemetrySnapshot.HeroArrivalTime = Event.FinishLogicalTime;
			}
			break;

		case ETrafficVehicleFinishReason::DetouredWrongExit:
			++RunTelemetrySnapshot.DetouredCount;
			if (bIsPlayerHero)
			{
				RunTelemetrySnapshot.bHeroDetouredWrongExit = true;
				Event.DetailMessage = FText::Format(
					NSLOCTEXT("TrafficSim", "HeroDetourEventFmt", "主角车偏离导航：原目标 {0}，误入 {1}（打卡失败）"),
					Target ? Target->DisplayName : FText::FromName(Event.TargetGateId),
					ActualExit ? ActualExit->DisplayName : FText::FromName(Event.ActualExitGateId));
			}
			else
			{
				Event.ScorePenalty = FMath::Max(0, ActiveDemandSchedule.DetourPenaltyPerVehicle);
				RunTelemetrySnapshot.TotalDetourPenaltyPoints += Event.ScorePenalty;
				Event.DetailMessage = FText::Format(
					NSLOCTEXT("TrafficSim", "SocialDetourEventFmt", "社会车偏离导航：原目标 {0}，被迫驶入 {1}（-{2}分）"),
					Target ? Target->DisplayName : FText::FromName(Event.TargetGateId),
					ActualExit ? ActualExit->DisplayName : FText::FromName(Event.ActualExitGateId),
					FText::AsNumber(Event.ScorePenalty));
				DispatchRuntime.SyncDetourSummary(
					RunTelemetrySnapshot.DetouredCount - (RunTelemetrySnapshot.bHeroDetouredWrongExit ? 1 : 0),
					RunTelemetrySnapshot.TotalDetourPenaltyPoints);
				OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
			}
			RunTelemetrySnapshot.IncidentRecords.Add(Event);
			UE_LOG(LogTrafficSim, Log, TEXT("ReportVehicleFinished[DetouredWrongExit]: %s | %s"),
				*VehID.ToString(), *Event.DetailMessage.ToString());
			break;

		case ETrafficVehicleFinishReason::BlockedByBrokenRoute:
			++RunTelemetrySnapshot.BrokenRouteCount;
			RunTelemetrySnapshot.IncidentRecords.Add(Event);
			break;

		case ETrafficVehicleFinishReason::DeadlockedStall:
			++RunTelemetrySnapshot.DeadlockedCount;
			RunTelemetrySnapshot.IncidentRecords.Add(Event);
			break;

		case ETrafficVehicleFinishReason::CrashedInConflict:
			++RunTelemetrySnapshot.CrashedCount;
			RunTelemetrySnapshot.IncidentRecords.Add(Event);
			break;

		default:
			break;
		}
	}

	OnVehicleFinished.Broadcast(Event);
}

void UTrafficSimSubsystem::SyncHeroTrackingFrame(FMassEntityManager* OptionalEntityManager)
{
	if (!HasActiveDemandSchedule())
	{
		return;
	}

	FMassEntityManager* EntityManager = OptionalEntityManager;
	UWorld* OwnerWorld = GetWorld();
	if (!EntityManager && OwnerWorld)
	{
		if (UMassEntitySubsystem* EntitySub = OwnerWorld->GetSubsystem<UMassEntitySubsystem>())
		{
			EntityManager = &EntitySub->GetMutableEntityManager();
		}
	}

	const UTrafficCollisionCrashSubsystem* CrashSub = OwnerWorld
		? OwnerWorld->GetSubsystem<UTrafficCollisionCrashSubsystem>()
		: nullptr;

	if (DispatchRuntime.UpdateHeroTrackingSnapshot(ZoneGraphStorage, ODRoutingTable, EntityManager, CrashSub))
	{
		OnHeroTrackingUpdated.Broadcast(DispatchRuntime.GetHeroTrackingSnapshot());
	}
}

EStagingDockRuntimeMode UTrafficSimSubsystem::GetEffectiveStagingDockRuntimeMode() const
{
	const int32 OverrideVal = CVarTrafficStagingDockRuntimeModeOverride.GetValueOnGameThread();
	if (OverrideVal == 0)
	{
		return EStagingDockRuntimeMode::FadeOutOnRun;
	}
	if (OverrideVal == 1)
	{
		return EStagingDockRuntimeMode::LiveDispatchQueue;
	}
	if (OverrideVal == 2)
	{
		return EStagingDockRuntimeMode::HeroGateOnly;
	}
	return IsValid(ActiveSimulationConfig)
		? ActiveSimulationConfig->StagingDockRuntimeMode
		: EStagingDockRuntimeMode::LiveDispatchQueue;
}

int32 UTrafficSimSubsystem::GetEffectiveMaxVisibleStagingSlotsPerGate() const
{
	const int32 OverrideVal = CVarTrafficStagingDockMaxVisibleSlotsOverride.GetValueOnGameThread();
	if (OverrideVal > 0)
	{
		return FMath::Clamp(OverrideVal, 1, 12);
	}
	return IsValid(ActiveSimulationConfig)
		? FMath::Clamp(ActiveSimulationConfig->MaxVisibleStagingSlotsPerGate, 1, 12)
		: 5;
}

bool UTrafficSimSubsystem::IsEntryLaneClearForScheduledSpawn(
	const int32 LaneIndex,
	const int32 VehicleTypeIndex,
	const float ClearanceCm) const
{
	if (!ZoneGraphStorage || !ZoneGraphStorage->Lanes.IsValidIndex(LaneIndex))
	{
		return false;
	}
	float LaneLength = 0.0f;
	if (!UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(LaneIndex), LaneLength) || LaneLength < 300.0f)
	{
		return false;
	}

	const float NewVehLen = GetCachedVehicleLengthForType(VehicleTypeIndex);
	const float NewHalfLen = NewVehLen * 0.5f;
	const float SpawnDist = FMath::Min(250.0f, LaneLength * 0.2f);
	const float EffectiveSpawnDist = FMath::Clamp(
		FMath::Max(SpawnDist, NewHalfLen + 50.0f),
		0.0f,
		FMath::Max(0.0f, LaneLength - 200.0f));
	const float NewFrontDist = EffectiveSpawnDist + NewHalfLen;

	if (const TArray<FLaneVehicle>* LaneVehs = LaneToEntitiesMap.Find(LaneIndex))
	{
		for (const FLaneVehicle& Existing : *LaneVehs)
		{
			const float ExistingDist = Existing.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
			const float ExistingHalfLen = FMath::Max(150.0f, Existing.VehicleMovementFragment.VehicleLength * 0.5f);
			const float BumperGapCm = (ExistingDist - ExistingHalfLen) - NewFrontDist;
			if (BumperGapCm < ClearanceCm)
			{
				return false;
			}
		}
	}
	return true;
}

int32 UTrafficSimSubsystem::GetLaneQueueCountForRouting(const int32 LaneIndex) const
{
	if (const TArray<FLaneVehicle>* LaneVehs = LaneToEntitiesMap.Find(LaneIndex))
	{
		return LaneVehs->Num();
	}
	return 0;
}

bool UTrafficSimSubsystem::TryBuildScheduledSpawnSpecForLane(
	const int32 LaneIndex,
	const FTrafficDispatchSpawnOrder& Order,
	const float ClearanceCm,
	const float InitialSpeedRatio,
	const float YieldProb,
	FManagedVehicleSpawnSpec& OutSpec) const
{
	if (!ZoneGraphStorage || !ZoneGraphStorage->Lanes.IsValidIndex(LaneIndex))
	{
		return false;
	}
	float LaneLength = 0.0f;
	const float MinAllowedLaneLen = Order.bUseExplicitSpawnDistance ? 50.0f : 300.0f;
	if (!UE::ZoneGraph::Query::GetLaneLength(*ZoneGraphStorage, static_cast<uint32>(LaneIndex), LaneLength) || LaneLength < MinAllowedLaneLen)
	{
		return false;
	}

	const float NewVehLen = GetCachedVehicleLengthForType(Order.VehicleTypeIndex);
	const float NewHalfLen = NewVehLen * 0.5f;
	const float SpawnDist = FMath::Min(250.0f, LaneLength * 0.2f);
	const float EffectiveSpawnDist = Order.bUseExplicitSpawnDistance
		? FMath::Clamp(Order.ExplicitSpawnDistanceCm, 50.0f, FMath::Max(50.0f, LaneLength - 50.0f))
		: FMath::Clamp(FMath::Max(SpawnDist, NewHalfLen + 50.0f), 0.0f, FMath::Max(0.0f, LaneLength - 200.0f));
	const float NewFrontDist = EffectiveSpawnDist + NewHalfLen;

	bool bHasFrontInLane = false;
	float NearestBumperGapCm = FLT_MAX;
	float NearestFrontSpeedKmh = 0.0f;
	if (!Order.bUseExplicitSpawnDistance)
	{
		if (const TArray<FLaneVehicle>* LaneVehs = LaneToEntitiesMap.Find(LaneIndex))
		{
			for (const FLaneVehicle& Existing : *LaneVehs)
			{
				const float ExistingDist = Existing.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
				const float ExistingHalfLen = FMath::Max(150.0f, Existing.VehicleMovementFragment.VehicleLength * 0.5f);
				const float BumperGapCm = (ExistingDist - ExistingHalfLen) - NewFrontDist;
				if (BumperGapCm < ClearanceCm)
				{
					return false;
				}
				if (ExistingDist > EffectiveSpawnDist && BumperGapCm < NearestBumperGapCm)
				{
					bHasFrontInLane = true;
					NearestBumperGapCm = BumperGapCm;
					NearestFrontSpeedKmh = Existing.VehicleMovementFragment.Speed;
				}
			}
		}
	}

	constexpr float KmhToCmPerSec = 100000.0f / 3600.0f;
	constexpr float SafeComfortDecelCm = 280.0f;
	constexpr float SafeStandstillGapCm = 250.0f;

	OutSpec = FManagedVehicleSpawnSpec();
	OutSpec.VehicleTypeIndex = Order.VehicleTypeIndex;
	OutSpec.LaneIndex = LaneIndex;
	OutSpec.DistanceAlongLane = EffectiveSpawnDist;
	OutSpec.InitialSpeedRatio = Order.bZeroInitialSpeed ? 0.0f : InitialSpeedRatio;
	OutSpec.ConflictYieldProbability = YieldProb;
	OutSpec.VehicleRunId = Order.VehicleRunId;
	OutSpec.bIsPlayerHeroVehicle = Order.bIsPlayerHeroVehicle;
	OutSpec.OriginGateIndex = Order.OriginGateIndex;
	OutSpec.TargetGateIndex = Order.TargetGateIndex;
	OutSpec.DesiredTurnMask = Order.DesiredTurnMask;
	OutSpec.PaintRandomFraction = Order.PaintRandomFraction;
	OutSpec.BehaviorTagFlags = Order.BehaviorTagFlags;

	if (Order.bZeroInitialSpeed)
	{
		OutSpec.MaxInitialSpeedKmh = 0.0f;
	}
	else if (bHasFrontInLane)
	{
		const float FrontVCm = FMath::Max(0.0f, NearestFrontSpeedKmh) * KmhToCmPerSec;
		const float SafeHeadwayCm = FMath::Max(0.0f, NearestBumperGapCm - SafeStandstillGapCm);
		const float SafeVCm = FMath::Sqrt(FrontVCm * FrontVCm + 2.0f * SafeComfortDecelCm * SafeHeadwayCm);
		OutSpec.MaxInitialSpeedKmh = SafeVCm / KmhToCmPerSec;
	}
	else
	{
		const float DistToLaneEndStopCm = FMath::Max(0.0f, LaneLength - NewFrontDist - 120.0f);
		const float SafeEndStopVCm = FMath::Sqrt(2.0f * SafeComfortDecelCm * DistToLaneEndStopCm);
		OutSpec.MaxInitialSpeedKmh = SafeEndStopVCm / KmhToCmPerSec;
	}
	return true;
}

void UTrafficSimSubsystem::TickDeterministicSupplementFlow(
	const float DeltaSeconds,
	const float ClearanceCm,
	const float InitialSpeedRatio,
	const float YieldProb)
{
	if (!IsValid(ActiveSimulationConfig) || !ZoneGraphStorage || !ODRoutingTable.IsBuilt() || EntityTemplates.IsEmpty())
	{
		return;
	}

	int32 ActiveVehicleCount = 0;
	for (const TPair<int32, TArray<FLaneVehicle>>& Pair : LaneToEntitiesMap)
	{
		ActiveVehicleCount += Pair.Value.Num();
	}
	const int32 MaxActive = FMath::Max(1, ActiveSimulationConfig->MaxActiveVehicles);
	if (ActiveVehicleCount >= MaxActive)
	{
		return;
	}

	const int32 NumGates = ODRoutingTable.GetGateCount();
	if (SupplementGateCooldowns.Num() != NumGates)
	{
		SupplementGateCooldowns.Init(1.5f, NumGates);
	}

	const float BaseInterval = FMath::Max(0.6f, ActiveDemandSchedule.SupplementSpawnIntervalSeconds);
	TArray<FManagedVehicleSpawnSpec> SupplementSpecs;

	for (int32 GateIdx = 0; GateIdx < NumGates; ++GateIdx)
	{
		if (ActiveVehicleCount + SupplementSpecs.Num() >= MaxActive)
		{
			break;
		}

		const FTrafficResolvedGateBinding* Origin = ODRoutingTable.GetResolvedGate(GateIdx);
		if (!Origin || !Origin->HasEntryLanes() || !Origin->SupplementFlow.bEnableSupplementSpawn)
		{
			continue;
		}

		const float GateInterval = (Origin->SupplementFlow.SpawnIntervalOverrideSeconds > 0.05f)
			? FMath::Max(0.4f, Origin->SupplementFlow.SpawnIntervalOverrideSeconds)
			: BaseInterval;

		SupplementGateCooldowns[GateIdx] -= DeltaSeconds;
		if (SupplementGateCooldowns[GateIdx] > 0.0f)
		{
			continue;
		}
		SupplementGateCooldowns[GateIdx] = GateInterval * SupplementRandomStream.FRandRange(0.78f, 1.25f);

		// 收集本口当前路网下所有合法可达的异口目标（后续补充车正常按路网流动，不刷死路干扰）
		TArray<int32, TInlineAllocator<8>> ReachableTargets;
		for (int32 TargetIdx = 0; TargetIdx < NumGates; ++TargetIdx)
		{
			if (TargetIdx == GateIdx)
			{
				continue;
			}
			const FTrafficResolvedGateBinding* Target = ODRoutingTable.GetResolvedGate(TargetIdx);
			if (!Target || !Target->HasExitLanes())
			{
				continue;
			}
			for (const int32 EntryLane : Origin->EntryLaneIndices)
			{
				if (ODRoutingTable.IsLaneReachableToGate(EntryLane, TargetIdx))
				{
					ReachableTargets.Add(TargetIdx);
					break;
				}
			}
		}
		if (ReachableTargets.IsEmpty())
		{
			continue;
		}

		// 方案 A：若本发车点配置了目标去向权重，严格按配置权重确定性抽样；否则对全部可达目标等权均匀抽取
		int32 PickedTargetIdx = INDEX_NONE;
		if (Origin->SupplementFlow.HasPositiveTargetWeights())
		{
			TArray<int32, TInlineAllocator<8>> WeightedTargetIds;
			TArray<float, TInlineAllocator<8>> WeightedTargetValues;
			for (const int32 TargetIdx : ReachableTargets)
			{
				if (const FTrafficResolvedGateBinding* Target = ODRoutingTable.GetResolvedGate(TargetIdx))
				{
					if (const float* WeightPtr = Origin->SupplementFlow.TargetGateWeights.Find(Target->GateId))
					{
						if (*WeightPtr > KINDA_SMALL_NUMBER)
						{
							WeightedTargetIds.Add(TargetIdx);
							WeightedTargetValues.Add(*WeightPtr);
						}
					}
				}
			}
			PickedTargetIdx = TrafficSupplementFlowUtil::PickWeightedIndexDeterministic(
				WeightedTargetIds, WeightedTargetValues, SupplementRandomStream);
			if (PickedTargetIdx == INDEX_NONE)
			{
				continue;
			}
		}
		else
		{
			PickedTargetIdx = ReachableTargets[SupplementRandomStream.RandHelper(ReachableTargets.Num())];
		}

		// 方案 A：若本发车点配置了车型权重覆写，按覆写权重确定性抽取；否则沿用 SimulationConfig 全局权重
		int32 PickedTypeIdx = INDEX_NONE;
		if (Origin->SupplementFlow.HasPositiveVehicleTypeWeights())
		{
			TArray<int32, TInlineAllocator<12>> WeightedTypeIds;
			TArray<float, TInlineAllocator<12>> WeightedTypeValues;
			for (int32 TypeIdx = 0; TypeIdx < EntityTemplates.Num(); ++TypeIdx)
			{
				if (const float* WeightPtr = Origin->SupplementFlow.VehicleTypeWeights.Find(TypeIdx))
				{
					if (*WeightPtr > KINDA_SMALL_NUMBER)
					{
						WeightedTypeIds.Add(TypeIdx);
						WeightedTypeValues.Add(*WeightPtr);
					}
				}
			}
			PickedTypeIdx = TrafficSupplementFlowUtil::PickWeightedIndexDeterministic(
				WeightedTypeIds, WeightedTypeValues, SupplementRandomStream);
		}
		if (PickedTypeIdx == INDEX_NONE)
		{
			PickedTypeIdx = PickVehicleTypeIndexFromStream(SupplementRandomStream);
		}

		bool bReachable = false;
		const int32 PickedLaneIdx = ODRoutingTable.ChooseSpawnLaneForOriginGate(
			GateIdx,
			PickedTargetIdx,
			[this, PickedTypeIdx, ClearanceCm](const int32 LaneIndex) -> bool
			{
				return IsEntryLaneClearForScheduledSpawn(LaneIndex, PickedTypeIdx, ClearanceCm);
			},
			[this](const int32 LaneIndex) -> int32
			{
				return GetLaneQueueCountForRouting(LaneIndex);
			},
			bReachable);

		if (PickedLaneIdx == INDEX_NONE || !bReachable)
		{
			continue;
		}

		const int32 SupSerial = NextSupplementVehicleSerial++;
		FTrafficDispatchSpawnOrder SupOrder;
		SupOrder.ScheduleIndex = INDEX_NONE;
		SupOrder.VehicleRunId = INDEX_NONE; // 补充社会车不占排班名额，避免污染初始车阵守恒口径
		SupOrder.bIsPlayerHeroVehicle = false;
		SupOrder.VehicleTypeIndex = PickedTypeIdx;
		SupOrder.OriginGateIndex = GateIdx;
		SupOrder.TargetGateIndex = PickedTargetIdx;
		SupOrder.SpawnLaneIndex = PickedLaneIdx;
		SupOrder.DesiredTurnMask = ODRoutingTable.GetNextIntersectionTurnMask(PickedLaneIdx, PickedTargetIdx);
		SupOrder.bRouteReachable = true;
		SupOrder.PaintRandomFraction = TrafficVehicleVisualUtil::ComputeDeterministicPaintFraction(
			ActiveDemandSchedule.RandomSeed + 997,
			SupSerial,
			PickedTypeIdx);

		FManagedVehicleSpawnSpec Spec;
		if (TryBuildScheduledSpawnSpecForLane(PickedLaneIdx, SupOrder, ClearanceCm, InitialSpeedRatio, YieldProb, Spec))
		{
			SupplementSpecs.Add(MoveTemp(Spec));
		}
	}

	if (!SupplementSpecs.IsEmpty())
	{
		SpawnVehiclesBatch(SupplementSpecs);
	}
}

void UTrafficSimSubsystem::BroadcastAllGateSnapshots()
{
	TArray<FTrafficGateDispatchQueueSnapshot> Snapshots;
	GetStagingDockSnapshots(Snapshots);
	for (const FTrafficGateDispatchQueueSnapshot& Snap : Snapshots)
	{
		OnGateDispatchQueueUpdated.Broadcast(Snap);
	}
}


