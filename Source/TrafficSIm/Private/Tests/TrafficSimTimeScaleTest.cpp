#include "Misc/AutomationTest.h"
#include "Engine/World.h"
#include "InstancedStruct.h"
#include "MassAssortedFragmentsTrait.h"
#include "MassCommonFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityQuery.h"
#include "MassEntitySubsystem.h"
#include "MassExecutionContext.h"
#include "MassExecutor.h"
#include "MassVehicleMovementFragment.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "TrafficSimulationConfig.h"
#include "UObject/UnrealType.h"
#include "ZoneGraphData.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	struct FTimeScaleVehicleSnapshot
	{
		FName VehID;
		int32 LaneIndex = INDEX_NONE;
		float DistanceAlongLane = 0.0f;
		float Speed = 0.0f;
	};

	struct FTrafficTimeScaleWorldFixture
	{
		UWorld* World = nullptr;
		AZoneGraphData* Data = nullptr;
		UTrafficSimSubsystem* Traffic = nullptr;
		UTrafficLightSubsystem* Lights = nullptr;
		UMassEntitySubsystem* Entities = nullptr;

		~FTrafficTimeScaleWorldFixture()
		{
			if (Traffic)
			{
				Traffic->StopManagedSimulation(true);
			}
			if (World)
			{
				World->DestroyWorld(false);
				World = nullptr;
			}
		}

		bool Setup(FAutomationTestBase& Test)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (!Test.TestNotNull(TEXT("Transient game world created"), World))
			{
				return false;
			}

			Data = World->SpawnActor<AZoneGraphData>();
			Traffic = World->GetSubsystem<UTrafficSimSubsystem>();
			Lights = World->GetSubsystem<UTrafficLightSubsystem>();
			Entities = World->GetSubsystem<UMassEntitySubsystem>();
			if (!Test.TestNotNull(TEXT("ZoneGraphData created"), Data)
				|| !Test.TestNotNull(TEXT("TrafficSimSubsystem exists"), Traffic)
				|| !Test.TestNotNull(TEXT("TrafficLightSubsystem exists"), Lights)
				|| !Test.TestNotNull(TEXT("MassEntitySubsystem exists"), Entities))
			{
				return false;
			}

			FZoneGraphStorage Storage;
			const FZoneGraphTag IntersectionTag(1);

			auto AddLane = [&Storage](
				const int32 ZoneIndex,
				const FVector& StartPos,
				const FVector& EndPos,
				const uint8 StartEntryId,
				const uint8 EndEntryId,
				const FZoneGraphTagMask Tags) -> int32
			{
				const int32 NewIdx = Storage.Lanes.Num();
				FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
				Lane.ZoneIndex = ZoneIndex;
				Lane.StartEntryId = StartEntryId;
				Lane.EndEntryId = EndEntryId;
				Lane.Tags = Tags;
				Lane.TurnType = FZoneLaneSlotType::Straight;
				Lane.PointsBegin = Storage.LanePoints.Num();
				Storage.LanePoints.Add(StartPos);
				Storage.LanePoints.Add(EndPos);
				Lane.PointsEnd = Storage.LanePoints.Num();

				const FVector Dir = (EndPos - StartPos).GetSafeNormal();
				Storage.LaneUpVectors.Add(FVector::UpVector);
				Storage.LaneUpVectors.Add(FVector::UpVector);
				Storage.LaneTangentVectors.Add(Dir);
				Storage.LaneTangentVectors.Add(Dir);
				Storage.LanePointProgressions.Add(0.0f);
				Storage.LanePointProgressions.Add(static_cast<float>(FVector::Dist(StartPos, EndPos)));
				return NewIdx;
			};

			// Zone 0: 路口 Polygon（4 个正交路口内连接）
			FZoneData& IntersectionZone = Storage.Zones.AddDefaulted_GetRef();
			IntersectionZone.LanesBegin = 0;
			IntersectionZone.LanesEnd = 4;
			const FZoneGraphTagMask InterMask(IntersectionTag);
			const int32 IL0 = AddLane(0, FVector(-600.0, 150.0, 0.0), FVector(600.0, 150.0, 0.0), 0, 2, InterMask);
			const int32 IL1 = AddLane(0, FVector(600.0, -150.0, 0.0), FVector(-600.0, -150.0, 0.0), 2, 0, InterMask);
			const int32 IL2 = AddLane(0, FVector(-150.0, -600.0, 0.0), FVector(-150.0, 600.0, 0.0), 1, 3, InterMask);
			const int32 IL3 = AddLane(0, FVector(150.0, 600.0, 0.0), FVector(150.0, -600.0, 0.0), 3, 1, InterMask);

			// Zone 1..4: 4 条外围进口直道
			auto AddRoadZone = [&Storage, &AddLane](const FVector& A, const FVector& B, const uint8 E0, const uint8 E1) -> int32
			{
				const int32 ZoneIdx = Storage.Zones.Num();
				FZoneData& Z = Storage.Zones.AddDefaulted_GetRef();
				Z.LanesBegin = Storage.Lanes.Num();
				const int32 LaneIdx = AddLane(ZoneIdx, A, B, E0, E1, FZoneGraphTagMask());
				Z.LanesEnd = Storage.Lanes.Num();
				return LaneIdx;
			};

			const int32 In0 = AddRoadZone(FVector(-3600.0, 150.0, 0.0), FVector(-600.0, 150.0, 0.0), 0, 1);
			const int32 In1 = AddRoadZone(FVector(3600.0, -150.0, 0.0), FVector(600.0, -150.0, 0.0), 0, 1);
			const int32 In2 = AddRoadZone(FVector(-150.0, -3600.0, 0.0), FVector(-150.0, -600.0, 0.0), 0, 1);
			const int32 In3 = AddRoadZone(FVector(150.0, 3600.0, 0.0), FVector(150.0, 600.0, 0.0), 0, 1);

			// Zone 5..8: 4 条外围出口直道（确保车辆出路口后继续行驶而不提前销毁）
			const int32 Out0 = AddRoadZone(FVector(600.0, 150.0, 0.0), FVector(4600.0, 150.0, 0.0), 0, 1);
			const int32 Out1 = AddRoadZone(FVector(-600.0, -150.0, 0.0), FVector(-4600.0, -150.0, 0.0), 0, 1);
			const int32 Out2 = AddRoadZone(FVector(-150.0, 600.0, 0.0), FVector(-150.0, 4600.0, 0.0), 0, 1);
			const int32 Out3 = AddRoadZone(FVector(150.0, -600.0, 0.0), FVector(150.0, -4600.0, 0.0), 0, 1);

			// 注意顺序：先建立 Incoming/Outgoing 完整链接，逐车道按 LinksBegin..LinksEnd 设置
			auto SetLinksForLane = [&Storage](const int32 LaneIdx, const int32 IncomingLane, const int32 OutgoingLane)
			{
				FZoneLaneData& L = Storage.Lanes[LaneIdx];
				L.LinksBegin = Storage.LaneLinks.Num();
				if (IncomingLane != INDEX_NONE)
				{
					Storage.LaneLinks.Add(FZoneLaneLinkData(IncomingLane, EZoneLaneLinkType::Incoming, EZoneLaneLinkFlags::None));
				}
				if (OutgoingLane != INDEX_NONE)
				{
					Storage.LaneLinks.Add(FZoneLaneLinkData(OutgoingLane, EZoneLaneLinkType::Outgoing, EZoneLaneLinkFlags::None));
				}
				L.LinksEnd = Storage.LaneLinks.Num();
			};

			SetLinksForLane(In0, INDEX_NONE, IL0);
			SetLinksForLane(IL0, In0, Out0);
			SetLinksForLane(Out0, IL0, INDEX_NONE);

			SetLinksForLane(In1, INDEX_NONE, IL1);
			SetLinksForLane(IL1, In1, Out1);
			SetLinksForLane(Out1, IL1, INDEX_NONE);

			SetLinksForLane(In2, INDEX_NONE, IL2);
			SetLinksForLane(IL2, In2, Out2);
			SetLinksForLane(Out2, IL2, INDEX_NONE);

			SetLinksForLane(In3, INDEX_NONE, IL3);
			SetLinksForLane(IL3, In3, Out3);
			SetLinksForLane(Out3, IL3, INDEX_NONE);

			Data->GetStorageMutable() = MoveTemp(Storage);
			Traffic->InitOnPostLoadMap(UWorld::FActorsInitializedParams(World, false));
			Lights->SetZoneGraphStorageForTesting(&Data->GetStorage());

			UMassEntityConfigAsset* VehicleAsset = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
			UMassAssortedFragmentsTrait* Trait = NewObject<UMassAssortedFragmentsTrait>(VehicleAsset);
			const FArrayProperty* Prop = FindFProperty<FArrayProperty>(UMassAssortedFragmentsTrait::StaticClass(), TEXT("Fragments"));
			if (!Test.TestNotNull(TEXT("Trait exposes Fragments"), Prop))
			{
				return false;
			}
			TArray<FInstancedStruct>* Fragments = Prop->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(Trait);
			Fragments->Add(FInstancedStruct::Make<FTransformFragment>());
			FInstancedStruct MoveStruct = FInstancedStruct::Make<FMassVehicleMovementFragment>();
			MoveStruct.GetMutable<FMassVehicleMovementFragment>().VehicleLength = 420.0f;
			Fragments->Add(MoveTemp(MoveStruct));
			VehicleAsset->GetMutableConfig().AddTrait(*Trait);

			UTrafficSimulationConfig* SimConfig = NewObject<UTrafficSimulationConfig>(GetTransientPackage());
			FMassSpawnedEntityType TypeEntry;
			TypeEntry.EntityConfig = VehicleAsset;
			TypeEntry.Proportion = 1.0f;
			SimConfig->VehicleTypes.Add(TypeEntry);
			SimConfig->ConnectorTag = IntersectionTag;
			SimConfig->IntersectionTagFilter.AnyTags = FZoneGraphTagMask(IntersectionTag);
			SimConfig->RandomSeed = 777;
			SimConfig->MaxActiveVehicles = 24;
			SimConfig->SpawnIntervalSeconds = 1.2f;
			SimConfig->bAutoCalibrateVehicleLengthFromMeshBounds = false;
			SimConfig->bSpawnInitialWaveOnStart = true;

			FString Err;
			return Test.TestTrue(TEXT("InitializeSimulationRuntime succeeds"), Traffic->InitializeSimulationRuntime(SimConfig, Err))
				&& Test.TestTrue(TEXT("StartManagedSimulation succeeds"), Traffic->StartManagedSimulation(Err));
		}

		TArray<FTimeScaleVehicleSnapshot> CollectSortedVehicles() const
		{
			TArray<FTimeScaleVehicleSnapshot> Out;
			if (!Entities)
			{
				return Out;
			}
			FMassEntityManager& EM = Entities->GetMutableEntityManager();
			FMassEntityQuery Query;
			Query.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
			FMassExecutionContext Ctx(EM, 0.0f, false);
			Query.ForEachEntityChunk(EM, Ctx, [&Out](FMassExecutionContext& Chunk)
			{
				const TConstArrayView<FMassVehicleMovementFragment> List = Chunk.GetFragmentView<FMassVehicleMovementFragment>();
				for (int32 i = 0; i < Chunk.GetNumEntities(); ++i)
				{
					FTimeScaleVehicleSnapshot Snap;
					Snap.VehID = List[i].VehID;
					Snap.LaneIndex = List[i].LaneLocation.LaneHandle.Index;
					Snap.DistanceAlongLane = List[i].DistanceAlongLane;
					Snap.Speed = List[i].Speed;
					Out.Add(MoveTemp(Snap));
				}
			});
			Out.Sort([](const FTimeScaleVehicleSnapshot& A, const FTimeScaleVehicleSnapshot& B)
			{
				return A.VehID.FastLess(B.VehID);
			});
			return Out;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimTimeScaleAccumulatorTest,
	"TrafficSim.TimeScale.FixedStepAccumulatorAndCycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimTimeScaleAccumulatorTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Sim = NewObject<UTrafficSimSubsystem>();
	TestNotNull(TEXT("TrafficSimSubsystem created"), Sim);
	if (!Sim)
	{
		return false;
	}

	TestEqual(TEXT("Initial scale is 1.0x"), Sim->GetSimulationTimeScale(), 1.0f);
	TestFalse(TEXT("Initially not paused"), Sim->IsSimulationPaused());
	TestEqual(TEXT("Effective scale is 1.0x"), Sim->GetEffectiveSimulationTimeScale(), 1.0f);

	// 1x -> 2x -> 4x -> 8x -> 1x 循环及暂停唤醒
	TestEqual(TEXT("Cycle 1 -> 2"), Sim->CycleSimulationTimeScale(), 2.0f);
	TestEqual(TEXT("Cycle 2 -> 4"), Sim->CycleSimulationTimeScale(), 4.0f);
	Sim->SetSimulationPaused(true);
	TestTrue(TEXT("Paused flag set"), Sim->IsSimulationPaused());
	TestEqual(TEXT("Effective scale is 0.0 when paused"), Sim->GetEffectiveSimulationTimeScale(), 0.0f);
	TestEqual(TEXT("Paused consumes 0 steps"), Sim->ConsumeFixedSimulationSteps(1.0f / 60.0f, 1.0f / 60.0f, 16), 0);

	TestEqual(TEXT("Cycle 4 -> 8 also resumes pause"), Sim->CycleSimulationTimeScale(), 8.0f);
	TestFalse(TEXT("Pause cleared on cycle"), Sim->IsSimulationPaused());
	TestEqual(TEXT("Cycle 8 -> 1"), Sim->CycleSimulationTimeScale(), 1.0f);

	const float FixedDt = 1.0f / 60.0f;

	// 1x 跑 240 帧 vs 4x 跑 60 帧 vs 8x 跑 30 帧：总固定子步完全一致（240 步）
	Sim->ResetSimulationTimeControl();
	int32 Steps1x = 0;
	for (int32 f = 0; f < 240; ++f)
	{
		Steps1x += Sim->ConsumeFixedSimulationSteps(FixedDt, FixedDt, 16);
	}
	TestEqual(TEXT("1x over 240 frames = 240 steps"), Steps1x, 240);

	Sim->ResetSimulationTimeControl();
	Sim->SetSimulationTimeScale(4.0f);
	int32 Steps4x = 0;
	for (int32 f = 0; f < 60; ++f)
	{
		Steps4x += Sim->ConsumeFixedSimulationSteps(FixedDt, FixedDt, 16);
	}
	TestEqual(TEXT("4x over 60 frames = 240 steps"), Steps4x, 240);

	Sim->ResetSimulationTimeControl();
	Sim->SetSimulationTimeScale(8.0f);
	int32 Steps8x = 0;
	for (int32 f = 0; f < 30; ++f)
	{
		Steps8x += Sim->ConsumeFixedSimulationSteps(FixedDt, FixedDt, 16);
	}
	TestEqual(TEXT("8x over 30 frames = 240 steps"), Steps8x, 240);

	// 单帧巨幅卡顿防螺旋积压上限校验
	Sim->ResetSimulationTimeControl();
	Sim->SetSimulationTimeScale(8.0f);
	const int32 ClampedSteps = Sim->ConsumeFixedSimulationSteps(1.0f, FixedDt, 16);
	TestTrue(TEXT("Large frame spike clamped to <= MaxSubstepsPerFrame (16)"), ClampedSteps > 0 && ClampedSteps <= 16);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimOneXVsFourXEquivalenceTest,
	"TrafficSim.TimeScale.OneXVsFourXDeterministicEquivalence",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimOneXVsFourXEquivalenceTest::RunTest(const FString& Parameters)
{
	FTrafficTimeScaleWorldFixture Fixture1x;
	FTrafficTimeScaleWorldFixture Fixture4x;
	if (!Fixture1x.Setup(*this) || !Fixture4x.Setup(*this))
	{
		return false;
	}

	constexpr float FrameDt = 1.0f / 60.0f;

	Fixture1x.Traffic->SetSimulationTimeScale(1.0f);
	for (int32 Frame = 0; Frame < 240; ++Frame)
	{
		Fixture1x.Traffic->StepFixedSimulationFrame(FrameDt);
	}

	Fixture4x.Traffic->SetSimulationTimeScale(4.0f);
	for (int32 Frame = 0; Frame < 60; ++Frame)
	{
		Fixture4x.Traffic->StepFixedSimulationFrame(FrameDt);
	}

	const double SigTime1x = Fixture1x.Lights->GetSignalSimTimeSeconds();
	const double SigTime4x = Fixture4x.Lights->GetSignalSimTimeSeconds();
	TestTrue(FString::Printf(TEXT("1x and 4x SignalSimTimeSeconds match (1x=%.4f, 4x=%.4f)"), SigTime1x, SigTime4x),
		FMath::IsNearlyEqual(SigTime1x, SigTime4x, 1e-4) && SigTime1x > 3.9);

	const TArray<FTimeScaleVehicleSnapshot> Vehs1x = Fixture1x.CollectSortedVehicles();
	const TArray<FTimeScaleVehicleSnapshot> Vehs4x = Fixture4x.CollectSortedVehicles();
	TestTrue(TEXT("Both runs spawned multiple vehicles"), Vehs1x.Num() >= 4 && Vehs4x.Num() >= 4);
	TestEqual(TEXT("1x and 4x produce identical live vehicle count"), Vehs1x.Num(), Vehs4x.Num());

	const int32 CompareCount = FMath::Min(Vehs1x.Num(), Vehs4x.Num());
	bool bMoved = false;
	for (int32 idx = 0; idx < CompareCount; ++idx)
	{
		const FTimeScaleVehicleSnapshot& A = Vehs1x[idx];
		const FTimeScaleVehicleSnapshot& B = Vehs4x[idx];
		TestEqual(TEXT("Matching VehID"), A.VehID, B.VehID);
		TestEqual(TEXT("Matching LaneIndex"), A.LaneIndex, B.LaneIndex);
		TestTrue(FString::Printf(TEXT("%s DistanceAlongLane matches (1x=%.2f, 4x=%.2f)"), *A.VehID.ToString(), A.DistanceAlongLane, B.DistanceAlongLane),
			FMath::IsNearlyEqual(A.DistanceAlongLane, B.DistanceAlongLane, 0.05f));
		TestTrue(FString::Printf(TEXT("%s Speed matches (1x=%.2f, 4x=%.2f)"), *A.VehID.ToString(), A.Speed, B.Speed),
			FMath::IsNearlyEqual(A.Speed, B.Speed, 0.05f));
		if (A.DistanceAlongLane > 10.0f)
		{
			bMoved = true;
		}
	}
	TestTrue(TEXT("Vehicles actually advanced along lanes"), bMoved);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimPausedBlocksSignalFallbackTest,
	"TrafficSim.TimeScale.PausedFreezeBlocksSignalFallbackTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimPausedBlocksSignalFallbackTest::RunTest(const FString& Parameters)
{
	FTrafficTimeScaleWorldFixture Fixture;
	if (!Fixture.Setup(*this))
	{
		return false;
	}

	Fixture.Traffic->SetSimulationPaused(true);
	TestEqual(TEXT("Initial SignalSimTimeSeconds is 0"), Fixture.Lights->GetSignalSimTimeSeconds(), 0.0);

	Fixture.Traffic->StepFixedSimulationFrame(1.0f / 60.0f);
	Fixture.Lights->Tick(0.5f);

	TestEqual(TEXT("Paused step + subsystem fallback tick keep signal clock at 0"),
		Fixture.Lights->GetSignalSimTimeSeconds(), 0.0);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
