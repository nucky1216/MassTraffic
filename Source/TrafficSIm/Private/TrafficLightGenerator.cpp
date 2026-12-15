// Fill out your copyright notice in the Description page of Project Settings.

#include "TrafficLightGenerator.h"
#include "EngineUtils.h"
#include "MassSpawnLocationProcessor.h"
#include "MassGameplaySettings.h"
#include "TrafficSimSubsystem.h"
#include "TrafficTypes.h"
#include "TrafficLightInitProcessor.h"
#include "MassAssortedFragmentsTrait.h"
#include "TrafficLightSubsystem.h"

void UTrafficLightGenerator::Generate(UObject& QueryOwner, TConstArrayView<FMassSpawnedEntityType> EntityTypes, int32 Count, FFinishedGeneratingSpawnDataSignature& FinishedGeneratingSpawnPointsDelegate) const
{
	TArray<FMassEntitySpawnDataGeneratorResult> Results;

	UWorld* World = GetWorld();
	if (!World)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("TrafficLightGenerator::Generate - World is null"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	AZoneGraphData* ActiveZoneGraphData = ZoneGraphData;
	if (!ActiveZoneGraphData)
	{
		for (TActorIterator<AZoneGraphData> It(World); It; ++It)
		{
			if (IsValid(*It) && !It->IsActorBeingDestroyed() && It->GetStorage().Zones.Num() > 0)
			{
				ActiveZoneGraphData = *It;
				break;
			}
		}
	}
	if (!ActiveZoneGraphData)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("ZoneGraphData is not set in TrafficLightGenerator"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	UTrafficLightSubsystem* TrafficLightSubsystem = World->GetSubsystem<UTrafficLightSubsystem>();
	if (!TrafficLightSubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("TrafficLightSubsystem is not found"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	TrafficLightSubsystem->BuildIntersectionsData(IntersectionTagFilter);

	const FZoneGraphStorage& ZoneGraphStorage = ActiveZoneGraphData->GetStorage();

	TArray<FVector> IntersectionPoints;
	TArray<int32> IntersectionZoneIndices;

	const int32 ZoneNum = ZoneGraphStorage.Zones.Num();
	for (int32 i = 0; i < ZoneNum; ++i)
	{
		const FZoneData& ZoneData = ZoneGraphStorage.Zones[i];
		if (IntersectionTagFilter.Pass(ZoneData.Tags))
		{
			UE_LOG(LogTrafficSim, Log, TEXT("Zone %d is an intersection"), i);
			IntersectionPoints.Add(ZoneData.Bounds.GetCenter());
			IntersectionZoneIndices.Add(i);
		}
	}

	if (IntersectionPoints.IsEmpty())
	{
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	BuildResultsFromEntityTypes(IntersectionPoints.Num(), EntityTypes, Results);

	if (DT_PhaseLanes)
	{
		TrafficLightSubsystem->InitializeCrossPhaseLaneInfor(DT_PhaseLanes);
	}

	int32 GlobalLocationOffset = 0;
	for (auto& Result : Results)
	{
		Result.SpawnDataProcessor = UTrafficLightInitProcessor::StaticClass();

		Result.SpawnData.InitializeAs<FTrafficLightInitData>();
		FTrafficLightInitData& InitSpawnData = Result.SpawnData.GetMutable<FTrafficLightInitData>();

		InitSpawnData.TrafficLightTransforms.Reserve(Result.NumEntities);
		InitSpawnData.ZoneIndex.Reserve(Result.NumEntities);
		InitSpawnData.StartSideIndex.Reserve(Result.NumEntities);
		InitSpawnData.Arr_PhaseLanes.Reserve(Result.NumEntities);
		InitSpawnData.Arr_CrossID.Reserve(Result.NumEntities);
		InitSpawnData.Arr_PhaseControlledLanes.Reserve(Result.NumEntities);

		UE_LOG(LogTrafficLight, Log, TEXT("IntersectionPointsNum: %d SpawnNumEntities:%d"), IntersectionPoints.Num(), Result.NumEntities);
		for (int32 LocationIndex = 0; LocationIndex < Result.NumEntities; LocationIndex++)
		{
			const int32 SourceIdx = GlobalLocationOffset + LocationIndex;
			if (!IntersectionPoints.IsValidIndex(SourceIdx))
			{
				break;
			}

			InitSpawnData.TrafficLightTransforms.Add(FTransform(IntersectionPoints[SourceIdx]));
			InitSpawnData.ZoneIndex.Add(IntersectionZoneIndices[SourceIdx]);
			InitSpawnData.StartSideIndex.Add(0); // 默认从路口第 0 边开始

			TMap<FName, TArray<int32>> PhaseLanes;
			TMap<FName, FPhaseLanes> PhaseControlledLanes;
			FName CrossID;
			if (DT_PhaseLanes)
			{
				TrafficLightSubsystem->GetPhaseLanesByZoneIndex(IntersectionZoneIndices[SourceIdx], PhaseLanes, PhaseControlledLanes, CrossID);
			}
			InitSpawnData.Arr_PhaseLanes.Add(PhaseLanes);
			InitSpawnData.Arr_CrossID.Add(CrossID);
			InitSpawnData.Arr_PhaseControlledLanes.Add(PhaseControlledLanes);
		}
		GlobalLocationOffset += Result.NumEntities;
	}

	FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
}
