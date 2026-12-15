#include "SpawnPointInitProcessor.h"
#include "TrafficTypes.h"
#include "MassCommonFragments.h"
#include "MassVehicleMovementFragment.h"
#include "ZoneGraphQuery.h"
#include "TrafficCommonFragments.h"
#include "MassRepresentationFragments.h"

USpawnPointInitProcessor::USpawnPointInitProcessor():EntityQuery(*this)
{
	bAutoRegisterWithProcessingPhases = false;
}

void USpawnPointInitProcessor::Initialize(UObject& Owner)
{
}

void USpawnPointInitProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassSpawnPointFragment>(EMassFragmentAccess::ReadWrite);
}

void USpawnPointInitProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	UE_LOG(LogTrafficSim, VeryVerbose, TEXT("VehicleInitProcessor.."));
	if (!ensure(Context.ValidateAuxDataType<FVehicleInitData>()))
	{
		UE_LOG(LogTrafficLight, Error, TEXT("TrafficLightInitProcessor requires FSpawnPointInitData to be set in the context."));
	}

	FVehicleInitData& InitData = Context.GetMutableAuxData().GetMutable<FVehicleInitData>();
	int32 GlobalEntityIndex = 0;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& ChunkContext)
	{
		const int32 EntityCount = ChunkContext.GetNumEntities();
		const TArrayView<FTransformFragment> TransformList = ChunkContext.GetMutableFragmentView<FTransformFragment>();
		const TArrayView<FMassSpawnPointFragment> SpawnPointList = ChunkContext.GetMutableFragmentView<FMassSpawnPointFragment>();
		for (int32 EntityIndex = 0; EntityIndex < EntityCount; ++EntityIndex)
		{
			const int32 DataIdx = GlobalEntityIndex++;
			if (!InitData.LaneLocations.IsValidIndex(DataIdx))
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("SpawnPointInitProcessor: DataIdx %d out of LaneLocations bounds (%d)"), DataIdx, InitData.LaneLocations.Num());
				continue;
			}
			FTransformFragment& Transform = TransformList[EntityIndex];
			FMassSpawnPointFragment& SpawnPoint = SpawnPointList[EntityIndex];
			const FZoneGraphLaneLocation& LaneLocation = InitData.LaneLocations[DataIdx];

			Transform.SetTransform(FTransform(LaneLocation.Direction.ToOrientationQuat(), LaneLocation.Position));
			SpawnPoint.LaneLocation = LaneLocation;
			SpawnPoint.Clock = SpawnPoint.Duration + FMath::RandRange(0.f, SpawnPoint.RandOffset);
			
			//Debug
			//DrawDebugPoint(GetWorld(), LaneLocation.Position, 20.0f, FColor::Red, true, 20.0f);
		}
	});
}
