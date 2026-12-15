// Fill out your copyright notice in the Description page of Project Settings.


#include "TrafficLightInitProcessor.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassExecutionContext.h"
#include "TrafficLightFragment.h"
#include "TrafficSimSubsystem.h"
#include "ZoneGraphQuery.h"

UTrafficLightInitProcessor::UTrafficLightInitProcessor():EntityQuery(*this)
{
	bAutoRegisterWithProcessingPhases = false;
}

void UTrafficLightInitProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTrafficLightFragment>(EMassFragmentAccess::ReadWrite);

}

void UTrafficLightInitProcessor::Initialize(UObject& Owner)
{
	TrafficLightSubsystem =GetWorld()->GetSubsystem<UTrafficLightSubsystem>();
	if (!TrafficLightSubsystem)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TrafficLightInitProcessor could not find UTrafficLightSubsystem."));
		return;
	}
	TrafficSimSubsystem = GetWorld()->GetSubsystem<UTrafficSimSubsystem>();
	if (!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TrafficLightInitProcessor could not findUTrafficSimSubsystem."));
		return;
	}
}

void UTrafficLightInitProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	if (!ensure(Context.ValidateAuxDataType<FTrafficLightInitData>()))
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TrafficLightInitProcessor requires FTrafiicLightInitData to be set in the context."));
	}
	FTrafficLightInitData& InitData = Context.GetMutableAuxData().GetMutable<FTrafficLightInitData>();
	int32 GlobalEntityIndex = 0;

	
	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& ChunkContext)
	{
		const int32 NumEntities = ChunkContext.GetNumEntities();
		TArrayView<FTransformFragment> LocationList = ChunkContext.GetMutableFragmentView<FTransformFragment>();
		TArrayView<FTrafficLightFragment> TrafficLightFragments = ChunkContext.GetMutableFragmentView<FTrafficLightFragment>();

		
		for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
		{	
			const int32 DataIdx = GlobalEntityIndex++;
			if (!InitData.TrafficLightTransforms.IsValidIndex(DataIdx)
				|| !InitData.ZoneIndex.IsValidIndex(DataIdx)
				|| !InitData.StartSideIndex.IsValidIndex(DataIdx)
				|| !InitData.Arr_CrossID.IsValidIndex(DataIdx)
				|| !InitData.Arr_PhaseControlledLanes.IsValidIndex(DataIdx)
				|| !InitData.Arr_PhaseLanes.IsValidIndex(DataIdx))
			{
				UE_LOG(LogTrafficLight, Warning, TEXT("TrafficLightInitProcessor: DataIdx %d out of InitData bounds"), DataIdx);
				continue;
			}

			FTrafficLightFragment& TrafficLightFragment = TrafficLightFragments[EntityIndex];
			LocationList[EntityIndex].GetMutableTransform() = InitData.TrafficLightTransforms[DataIdx];

			//DrawDebugPoint(GetWorld(), LocationList[EntityIndex].GetTransform().GetLocation(), 20.0f, FColor::Green, true, 60.0f);

			int32& SideIndex = TrafficLightFragment.CurrentSide;
			int32& ZoneIndex = TrafficLightFragment.ZoneIndex;
			double& TimeInDuration = TrafficLightFragment.TimeInDuration;

			TrafficLightFragment.CrossID = InitData.Arr_CrossID[DataIdx];

			TrafficLightFragment.PhaseControlledLanes = InitData.Arr_PhaseControlledLanes[DataIdx];

			if (!TrafficSimSubsystem || !TrafficSimSubsystem->ZoneGraphStorage || TrafficSimSubsystem->ZoneGraphStorage->Lanes.Num() <= 0)
			{
				UE_LOG(LogTrafficLight, Warning, TEXT("ZoneGraphStorage has no Lanes data"));
				continue;
			}
			for(auto & Pair: TrafficLightFragment.PhaseControlledLanes)
			{
				for(auto & LaneID : Pair.Value.ControlledLaneIndice)
				{
					if(LaneID<0)
					{
						continue;
					}
					const FZoneLaneData& LaneData = TrafficSimSubsystem->ZoneGraphStorage->Lanes[LaneID];
					FZoneGraphLaneLocation LaneLocation;
					float LaneLenth;
					UE::ZoneGraph::Query::GetLaneLength(*TrafficSimSubsystem->ZoneGraphStorage, LaneID, LaneLenth);
					UE::ZoneGraph::Query::CalculateLocationAlongLane(*TrafficSimSubsystem->ZoneGraphStorage, LaneID, LaneLenth , LaneLocation);

					TrafficLightFragment.CtlLaneTransforms.Add(LaneID, FTransform(LaneLocation.Direction.Rotation(),LaneLocation.Position));
				}
				Pair.Value.LaneGroups.Empty();
				Pair.Value.RoadIDs.Empty();
				for (const auto& LaneSectID : Pair.Value.LaneSectIDs)
				{
					TArray<FString> Parts;
					LaneSectID.ToString().ParseIntoArray(Parts, TEXT("_"), true);
					if(Parts.Num()>0)
					{
						TrafficLightFragment.CtlRoadIDs.AddUnique(FName(Parts[0]));
						Pair.Value.RoadIDs.Add(FName(Parts[0]));

						int32 GroupIndex=TrafficLightFragment.CtlRoadIDs.IndexOfByKey(FName(Parts[0]));
						Pair.Value.LaneGroups.Add(GroupIndex);
					}
					else
					{
						UE_LOG(LogTrafficLight, Warning, TEXT("Failed to Parse LaneSectID:%s to RoadID"),*LaneSectID.ToString());
					}
					
				}


			}


			TrafficLightSubsystem->RegisterCrossEntity(TrafficLightFragment.CrossID, ChunkContext.GetEntity(EntityIndex));

			ZoneIndex = InitData.ZoneIndex[DataIdx];
			SideIndex = InitData.StartSideIndex[DataIdx];
			TrafficLightSubsystem->RegisterZoneEntity(ZoneIndex, ChunkContext.GetEntity(EntityIndex));

			ETrafficSignalType TrafficSignalType = TrafficLightFragment.CurrentLightState;
			TimeInDuration = TrafficLightFragment.LightDurations[TrafficSignalType];

			//Init the PhaseLanes
			TrafficLightFragment.CrossPhaseLanes = InitData.Arr_PhaseLanes[DataIdx];

			if (TrafficLightFragment.CrossPhaseLanes.IsEmpty()
				&& TrafficLightSubsystem->GetOrBuildIntersectionSignalPlan(ZoneIndex, TrafficLightFragment.ActiveSignalPlan))
			{
				TrafficLightFragment.bUseSignalPlan = true;
				TrafficLightSubsystem->ResolvePhaseOpenLanes(
					*TrafficSimSubsystem->ZoneGraphStorage,
					TrafficLightFragment.ActiveSignalPlan,
					TrafficLightFragment.ResolvedPhases);
				TrafficLightFragment.AppliedPlanRevision = TrafficLightSubsystem->ActiveSignalPlanRevisions.FindRef(ZoneIndex);

				FIntersectionSignalRuntimeState RuntimeState;
				TArray<int32> OpenLanes;
				if (UTrafficLightSubsystem::EvaluateSignalPlanAtTime(
					TrafficLightFragment.ActiveSignalPlan,
					TrafficLightFragment.ResolvedPhases,
					TrafficLightSubsystem->GetSignalSimTimeSeconds(),
					RuntimeState,
					OpenLanes))
				{
					TrafficLightFragment.ActivePlanPhaseIndex = RuntimeState.ActivePhaseIndex;
					TrafficLightFragment.bActivePlanInClearance = RuntimeState.bInClearance;
					TrafficLightFragment.TimeInDuration = RuntimeState.RemainingSeconds;
					TrafficLightFragment.CurrentPhase = RuntimeState.ActivePhaseId;
					TrafficLightSubsystem->SetPhaseLanesOpenedWithState(ZoneIndex, OpenLanes, RuntimeState.bInClearance);
					TrafficLightSubsystem->NotifyIntersectionSignalStateChanged(ZoneIndex);
				}
			}
			else
			{
				//Init Light State
				ETrafficSignalType& CurrentSignal = TrafficLightFragment.CurrentLightState;
				TrafficLightSubsystem->SetCrossBySignalState(TrafficLightFragment.ZoneIndex, CurrentSignal, SideIndex);
			}


			//TrafficLightSubsystem->DebugDrawState(TrafficLightFragment.ZoneIndex, TimeInDuration);
		}
		});
}
