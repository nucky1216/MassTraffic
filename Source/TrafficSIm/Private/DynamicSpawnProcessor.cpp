// Fill out your copyright notice in the Description page of Project Settings.


#include "DynamicSpawnProcessor.h"
#include "TrafficSimSubsystem.h"
#include "TrafficCommonFragments.h"
#include "MassCommonFragments.h"
#include "TrafficTypes.h"
#include "MassExecutionContext.h"
#include "ZoneGraphQuery.h"
#include "VehicleParamsInitProcessor.h"
#include "MassCommands.h" // added for deferred create command
#include "MassRepresentationFragments.h" // for representation fragment if needed
#include "MassRepresentationSubsystem.h"
#include "VehicleMovementProcessor.h"

UDynamicSpawnProcessor::UDynamicSpawnProcessor() :EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	//ExecutionOrder.ExecuteAfter.Add(FName(TEXT("VehicleMovementProcessor")));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("CollectLaneVehiclesProcessor")));
	//ExecutionOrder.ExecuteBefore.Add(FName(TEXT("VehicleParamsInitProcessor")));
	ProcessingPhase = EMassProcessingPhase::EndPhysics; // �޸�Ϊ PostPhysics �׶�
	bAutoRegisterWithProcessingPhases = true;
}

void UDynamicSpawnProcessor::Initialize(UObject& Owner)
{
	TrafficSimSubsystem = GetWorld()->GetSubsystem<UTrafficSimSubsystem>();
	if (!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("Failed to Get TrafficSubsystem"));
		return;
	}

	MassSpawnerSubsystem = GetWorld()->GetSubsystem<UMassSpawnerSubsystem>();
	if (!MassSpawnerSubsystem)
	{
		UE_LOG(LogTrafficSim, Warning, TEXT("Failed to Get MassSpawnerSubsystem!"));
		return;
	}

	TrafficSimSubsystem->GetVehicleConfigs(VehicleLenth,PrefixSum);

}

void UDynamicSpawnProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassSpawnPointFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
}

void UDynamicSpawnProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	UE_LOG(LogTrafficSim, VeryVerbose, TEXT("DynamicSpawnProcessor.."));
	if (TrafficSimSubsystem == nullptr)
	{
		return;
	}
	const uint64 SpawnGeneration = TrafficSimSubsystem->GetTrafficSpawnGeneration();
	if (!TrafficSimSubsystem->IsTrafficSpawnRequestCurrent(SpawnGeneration))
	{
		return;
	}

	if (VehicleLenth.Num() == 0)
	{
		TrafficSimSubsystem->GetVehicleConfigs(VehicleLenth, PrefixSum);
		UE_LOG(LogTrafficSim, Warning, TEXT("No Vehicle Config"));
		return;
	}

	TMultiMap<int32, FSpawnPointData> ReadySpawnLocs;
	auto SelectRandomItem = [&]()
		{
			float R = FMath::FRand(); // ���� 0~1 �������
			for (int32 i = 0; i < PrefixSum.Num(); i++)
			{
				if (R <= PrefixSum[i])
				{
					return i; // ����ѡ�е�Ԫ��
				}
			}
			return PrefixSum.Num() - 1; // �����ϲ����ߵ�����
		};

	TArray<FMassEntityHandle> ToDeleteEntities;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& Context)
		{
			auto LaneLocations = Context.GetMutableFragmentView<FMassSpawnPointFragment>();
			auto Configs = Context.GetMutableFragmentView<FMassSpawnPointFragment>();
			float DeltaTime = Context.GetDeltaTimeSeconds();
			int32 EntityCount = Context.GetNumEntities();
			for (int32 i = 0; i < EntityCount; i++)
			{
				auto& Frag = LaneLocations[i];
				float& Clock = Configs[i].Clock;
				auto& Config = Configs[i];

				Clock -= DeltaTime;
				if (Clock <= 0)
				{
					FZoneGraphLaneLocation& LaneLocation = Frag.LaneLocation;
					TConstArrayView<FLaneVehicle> LaneVehicles;
					TrafficSimSubsystem->GetLaneVehicles(LaneLocation.LaneHandle.Index, LaneVehicles);

					float LeftSpace = 0;
					if (LaneVehicles.Num() == 0)
					{
						//UE_LOG(LogTrafficSim, Log, TEXT("DynamicSpawnProcessor::Get Empty LaneVehicles from LaneIndex:%d"), LaneLocation.LaneHandle.Index);
						//continue;
						UE::ZoneGraph::Query::GetLaneLength(*TrafficSimSubsystem->ZoneGraphStorage, LaneLocation.LaneHandle.Index, LeftSpace);
					}
					else
					{
						//ȡ�����һ����
						FLaneVehicle LastVehicle = LaneVehicles[0];
						LeftSpace = LastVehicle.VehicleMovementFragment.LaneLocation.DistanceAlongLane - LastVehicle.VehicleMovementFragment.VehicleLength;
					}

					FName VehID = TEXT("None");

					float RandomGap = 0.f;
					if (Configs[i].Controlled)
					{
						if (Config.SpawnVehicleIDIndex >= Config.VehicleIDs.Num())
						{
							ToDeleteEntities.Add(Context.GetEntity(i));
							Configs[i].Controlled = false;
							break;
						}
						VehID = Config.VehicleIDs[Config.SpawnVehicleIDIndex];

						Frag.NextVehicleType = Config.VehicleTypes[Config.SpawnVehicleIDIndex];

						RandomGap = FMath::RandRange(Frag.MinGap, Frag.MaxGap);

					}
					else {
						if (Frag.NextVehicleType < 0)
						{
							Frag.NextVehicleType = SelectRandomItem();
						}
					}

					LeftSpace -= LaneLocation.DistanceAlongLane;
					if (LeftSpace > VehicleLenth[Frag.NextVehicleType]+RandomGap)
					{
						FSpawnPointData SpawnData;
						SpawnData.LaneLocation = LaneLocation;
						SpawnData.VehID = VehID;
						SpawnData.CruiseSpeed = Frag.CruiseSpeed;
						SpawnData.Controlled = Configs[i].Controlled;

						ReadySpawnLocs.Add(Frag.NextVehicleType, SpawnData);
						Frag.NextVehicleType = -1;

						if (Configs[i].Controlled)
						{
							Config.SpawnVehicleIDIndex++;
						}
					}

					Clock = Config.Duration+FMath::RandRange(0.f,Config.RandOffset);
				}

			}
		}

	);

	if(ToDeleteEntities.Num()>0)
	{

		EntityManager.Defer().DestroyEntities(ToDeleteEntities);
		
	}

	if (ReadySpawnLocs.Num() > 0)
	{
		TArray<int32> Keys;
		ReadySpawnLocs.GetKeys(Keys);
		for (auto Key : Keys)
		{
			TArray<FSpawnPointData> LaneLocations;
			ReadySpawnLocs.MultiFind(Key, LaneLocations);

			if (LaneLocations.Num() <= 0)
			{
				continue;
			}

			// Copy needed data for lambda capture
			const FMassEntityTemplate* EntityTemplatePtr = TrafficSimSubsystem->EntityTemplates.IsValidIndex(Key) ? TrafficSimSubsystem->EntityTemplates[Key] : nullptr;
			if (!EntityTemplatePtr || !EntityTemplatePtr->IsValid())
			{
				UE_LOG(LogTrafficSim, Warning, TEXT("Invalid EntityTemplate for Key %d"), Key);
				continue;
			}

			UMassRepresentationSubsystem* RepSubsystem = UWorld::GetSubsystem<UMassRepresentationSubsystem>(GetWorld());
			if (!RepSubsystem)
			{
				UE_LOG(LogTemp, Warning, TEXT("No RepresentationSubsystem found"));
				return;
			}			
			
			// Capture by value to ensure safety until deferred execution
			int32 ConfigIndexCopy = Key;
			TArray<FSpawnPointData> LaneLocationsCopy = LaneLocations;
			TWeakObjectPtr<UTrafficSimSubsystem> WeakTrafficSim = TrafficSimSubsystem;
			TWeakObjectPtr<UMassRepresentationSubsystem> WeakRepSubsystem = RepSubsystem;

			FMassEntityTemplate EntityTemplateCopy = *EntityTemplatePtr; // full copy (immutable data)
			EntityManager.Defer().PushCommand<FMassDeferredCreateCommand>([EntityTemplateCopy, LaneLocationsCopy = MoveTemp(LaneLocationsCopy), ConfigIndexCopy, WeakTrafficSim, WeakRepSubsystem, SpawnGeneration](FMassEntityManager& System) mutable
			{
				UTrafficSimSubsystem* LiveTrafficSim = WeakTrafficSim.Get();
				if (LiveTrafficSim == nullptr || !LiveTrafficSim->IsTrafficSpawnRequestCurrent(SpawnGeneration)
					|| LiveTrafficSim->ZoneGraphStorage == nullptr)
				{
					return;
				}
				for (const FSpawnPointData& SpawnData : LaneLocationsCopy)
				{
					if (!LiveTrafficSim->ZoneGraphStorage->Lanes.IsValidIndex(SpawnData.LaneLocation.LaneHandle.Index))
					{
						return;
					}
				}
				// 1. Create with shared fragments
				TArray<FMassEntityHandle> NewEntities;
				TSharedPtr<FMassEntityManager::FEntityCreationContext> CreationContext = System.BatchCreateEntities(
					EntityTemplateCopy.GetArchetype(),
					EntityTemplateCopy.GetSharedFragmentValues(),
					LaneLocationsCopy.Num(),
					NewEntities);

				// 2. Apply template initial fragment values
				System.BatchSetEntityFragmentsValues(CreationContext->GetEntityCollection(), EntityTemplateCopy.GetInitialFragmentValues());

				// 3. Runtime custom init (similar to VehicleParamsInitProcessor essentials)
				TArray<FName> NewSpawnVehIDs;
				TArray<int32> NewSpawnVehTypeIndex;
				TArray<FVector> NewSpawnLocations;

				for (int32 i = 0; i < NewEntities.Num(); ++i)
				{
					const FZoneGraphLaneLocation& LaneLoc = LaneLocationsCopy[i].LaneLocation;
					float CruiseSpeed = LaneLocationsCopy[i].CruiseSpeed;
					FMassVehicleMovementFragment& MoveFrag = System.GetFragmentDataChecked<FMassVehicleMovementFragment>(NewEntities[i]);
					FTransformFragment& TransformFrag = System.GetFragmentDataChecked<FTransformFragment>(NewEntities[i]);
					const FMassRepresentationFragment& Representation = System.GetFragmentDataChecked<FMassRepresentationFragment>(NewEntities[i]);
					const FMassRepresentationLODFragment& RepresentationLOD = System.GetFragmentDataChecked<FMassRepresentationLODFragment>(NewEntities[i]);

					MoveFrag.LaneLocation = LaneLoc;
					float InitLaneLength = 0.0f;
					if (WeakTrafficSim->ZoneGraphStorage)
					{
						UE::ZoneGraph::Query::GetLaneLength(*WeakTrafficSim->ZoneGraphStorage, LaneLoc.LaneHandle.Index, InitLaneLength);
					}
					MoveFrag.LeftDistance = FMath::Max(0.0f, InitLaneLength - LaneLoc.DistanceAlongLane);
					MoveFrag.FreezeTime = 0.0f;
					MoveFrag.SignalWaitTime = 0.0f;
					MoveFrag.bWaitingForSignal = false;
					MoveFrag.ConflictYieldWaitTime = 0.0f;
					MoveFrag.bPendingDestroy = false;
					MoveFrag.PrevLane = INDEX_NONE;
					MoveFrag.PrevLaneLength = 0.0f;
					MoveFrag.bHasVisualTransform = false;
					const FQuat InitRot = UVehicleMovementProcessor::MakeLaneOrientation(
						UVehicleMovementProcessor::GetSafeLaneForward(LaneLoc),
						UVehicleMovementProcessor::GetSafeLaneUp(LaneLoc));
					TransformFrag.SetTransform(FTransform(InitRot, LaneLoc.Position));
					MoveFrag.VehicleHandle = NewEntities[i];

					const FZoneLaneData& LaneData = WeakTrafficSim->ZoneGraphStorage->Lanes[LaneLoc.LaneHandle.Index];
					WeakTrafficSim->GetLaneSpeedByTag(
						LaneData.Tags,
						MoveFrag.MaxSpeed,
						MoveFrag.MinSpeed,
						MoveFrag.LaneSpeedTag);

					if(CruiseSpeed==0.f)
					{
						MoveFrag.CruiseSpeed =  FMath::RandRange(MoveFrag.MinSpeed, MoveFrag.MaxSpeed);
					}
					else
					{
						MoveFrag.CruiseSpeed = CruiseSpeed+ FMath::RandRange(-10.f, 10.f);;
					}

					MoveFrag.TargetSpeed = FMath::RandRange(MoveFrag.MinSpeed, MoveFrag.MaxSpeed);
					MoveFrag.Speed = FMath::RandRange(MoveFrag.MinSpeed, MoveFrag.TargetSpeed);
					MoveFrag.VehID = LaneLocationsCopy[i].VehID;
					WeakTrafficSim->RegisterVehPlateID(MoveFrag.VehID, NewEntities[i]);
					if (LaneLocationsCopy[i].Controlled)
					{
						NewSpawnVehIDs.Add(MoveFrag.VehID);
						NewSpawnVehTypeIndex.Add(ConfigIndexCopy);
						NewSpawnLocations.Add(LaneLoc.Position);
					}
					
					if(MoveFrag.Speed==0.0 || MoveFrag.TargetSpeed==0.0)
					{
						UE_LOG(LogTrafficSim, Warning, TEXT("Spawned Vehicle with Zero Speed on Lane %d"), LaneLoc.LaneHandle.Index);
					}

					TArray<int32> NextLanes;
					MoveFrag.NextLane= WeakTrafficSim->ChooseNextLane(LaneLoc.LaneHandle.Index, NextLanes);

					if (0)
					{
						auto SMInfos = WeakRepSubsystem->GetMutableInstancedStaticMeshInfos();

						// ��ȡ InstancedStaticMesh ������
						const int32 StaticMeshInstanceIndex = Representation.StaticMeshDescIndex;
						if (StaticMeshInstanceIndex == INDEX_NONE)
						{
							continue; // ��Ч����������
						}

						// ��ȡ InstancedStaticMesh ��Ϣ
						FMassInstancedStaticMeshInfo& MeshInfo = SMInfos[StaticMeshInstanceIndex];

						const float LODSignificance = RepresentationLOD.LODSignificance;
						struct FVehicleISMCustomData
						{
							float SerialNumber;
							float EntityId;
							float Speed;
						};
						static_assert((sizeof(FVehicleISMCustomData) % sizeof(float)) == 0, "custom data must be float-packed");
						float testFloat = 100.f;
						const FVehicleISMCustomData Custom{
							static_cast<float>(NewEntities[i].SerialNumber),
							MoveFrag.TargetSpeed,
							MoveFrag.Speed
						};

						//UE_LOG(LogTemp, Log, TEXT("MeshIndex:%d"), StaticMeshInstanceIndex);
						MeshInfo.AddBatchedCustomData(Custom, LODSignificance);
					}

				}
				CreationContext.Reset();
				if (!NewSpawnVehIDs.IsEmpty())
				{
					LiveTrafficSim->BroadcastEntitySpawnedEvent(NewSpawnVehIDs, NewSpawnVehTypeIndex, NewSpawnLocations);
				}
				//UE_LOG(LogTrafficSim, Log, TEXT("Deferred Spawned Entity Num:%d ConfigIndex:%d"), NewEntities.Num(), ConfigIndexCopy);
			});
		}

	}
	// Removed MassSpawnerSubsystem spawning & initializer processor usage; deferred commands will flush later.
	// Removed invalid call to EntityManager.Defer().BatchCreateEntities();
}
