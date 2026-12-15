#include "SpawnPointGenerator.h"
#include "EngineUtils.h"
#include "ZoneGraphData.h"
#include "ZoneGraphSubsystem.h"
#include "MassSpawnLocationProcessor.h"
#include "SpawnPointInitProcessor.h"
#include "TrafficTypes.h"
#include "ZoneGraphQuery.h"
#include "TrafficSimSubsystem.h"

void USpawnPointGenerator::Generate(UObject& QueryOwner, TConstArrayView<FMassSpawnedEntityType> EntityTypes, int32 Count, FFinishedGeneratingSpawnDataSignature& FinishedGeneratingSpawnPointsDelegate) const
{
	UWorld* World = GetWorld();

	TArray<FMassEntitySpawnDataGeneratorResult> Results; // 确保任何情况下都能回调

	if (!World)
	{
		UE_LOG(LogTemp, Warning, TEXT("USpawnPointGenerator::Generate - World is null"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	UZoneGraphSubsystem* ZoneGraphSubsystem = UWorld::GetSubsystem<UZoneGraphSubsystem>(World);
	if (!ZoneGraphSubsystem)
	{
		UE_LOG(LogTemp, Warning, TEXT("No ZoneGraphSubsystem found"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	AZoneGraphData* ActiveZoneGraphData = ZoneGraphData;
	if (!ActiveZoneGraphData)
	{
		for (TActorIterator<AZoneGraphData> It(World); It; ++It)
		{
			if (IsValid(*It) && !It->IsActorBeingDestroyed() && It->GetStorage().Lanes.Num() > 0)
			{
				ActiveZoneGraphData = *It;
				break;
			}
		}
	}

	if (!ActiveZoneGraphData)
	{
		UE_LOG(LogTemp, Warning, TEXT("No ZoneGraphData found"));
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	const FZoneGraphStorage& ZoneGraphStorage = ActiveZoneGraphData->GetStorage();

	UTrafficSimSubsystem* TrafficSimSubsystem = World->GetSubsystem<UTrafficSimSubsystem>();
	if (!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("Failed to Get TrafficSimSubsystem"));
	}

	// 找到所有没有 Incoming 链接且不包含 ConnectorTag 的车道（兼顾本地与 Subsystem 标签以消除 BeginPlay 时序竞态）
	TArray<int32> StartLanes;
	StartLanes.Reserve(ZoneGraphStorage.Lanes.Num());

	for (int32 i = 0; i < ZoneGraphStorage.Lanes.Num(); i++)
	{
		const FZoneLaneData& Lane = ZoneGraphStorage.Lanes[i];

		bool bIsStartLane = true;

		if ((ConnectorTag.IsValid() && Lane.Tags.Contains(ConnectorTag))
			|| (TrafficSimSubsystem && TrafficSimSubsystem->ConnectorTag.IsValid() && Lane.Tags.Contains(TrafficSimSubsystem->ConnectorTag)))
		{
			bIsStartLane = false;
		}

		// 若仍可能是起始车道，则检查是否有 Incoming
		for (int32 j = Lane.LinksBegin; bIsStartLane && j < Lane.LinksEnd; j++)
		{
			const FZoneLaneLinkData& Link = ZoneGraphStorage.LaneLinks[j];
			if (Link.Type == EZoneLaneLinkType::Incoming)
			{
				bIsStartLane = false;
				break;
			}
		}

		if (bIsStartLane)
		{
			StartLanes.Add(i);
		}
	}

	// 若请求数量有限制，遵循 Count
	const int32 NumToSpawn = (Count >= 0) ? FMath::Min(Count, StartLanes.Num()) : StartLanes.Num();

	if (NumToSpawn <= 0)
	{
		FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
		return;
	}

	// 构建生成数据
	FMassEntitySpawnDataGeneratorResult& Res = Results.AddDefaulted_GetRef();
	Res.EntityConfigIndex = 0;
	Res.NumEntities = NumToSpawn;

	Res.SpawnDataProcessor = USpawnPointInitProcessor::StaticClass();
	Res.SpawnData.InitializeAs<FVehicleInitData>();
	FVehicleInitData& InitData = Res.SpawnData.GetMutable<FVehicleInitData>();
	InitData.LaneLocations.Reserve(NumToSpawn);

	for (int32 k = 0; k < NumToSpawn; ++k)
	{
		const int32 LaneIndex = StartLanes[k];
		FZoneGraphLaneLocation LaneLocation;
		UE::ZoneGraph::Query::CalculateLocationAlongLane(ZoneGraphStorage, LaneIndex, 0.0f, LaneLocation);

		FZoneGraphLaneLocation& InitLaneLocation = InitData.LaneLocations.AddDefaulted_GetRef();
		InitLaneLocation = LaneLocation;
	}

	FinishedGeneratingSpawnPointsDelegate.ExecuteIfBound(Results);
}
