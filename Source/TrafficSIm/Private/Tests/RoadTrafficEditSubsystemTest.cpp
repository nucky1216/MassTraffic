#include "Misc/AutomationTest.h"
#include "Tests/RoadTrafficEditTestProbe.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "InstancedStruct.h"
#include "MassAssortedFragmentsTrait.h"
#include "MassCommonFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntitySubsystem.h"
#include "MassExecutionContext.h"
#include "MassSimulationSubsystem.h"
#include "MassSpawner.h"
#include "MassVehicleMovementFragment.h"
#include "Misc/ScopeExit.h"
#include "RoadNetworkRebuilder.h"
#include "TrafficCommonFragments.h"
#include "TrafficSimSubsystem.h"
#include "UObject/UnrealType.h"
#include "ZoneGraphData.h"
#include "ZoneGraphQuery.h"

namespace
{
	struct FRoadTrafficEditFixture
	{
		UWorld* World = nullptr;
		AZoneGraphData* Data = nullptr;
		UTrafficSimSubsystem* Traffic = nullptr;
		URoadTrafficEditSubsystem* Control = nullptr;
		UMassEntitySubsystem* Entities = nullptr;
		UMassSimulationSubsystem* Simulation = nullptr;
		TArray<FMassSpawnedEntityType> VehicleTypes;

		~FRoadTrafficEditFixture()
		{
			if (World != nullptr)
			{
				World->DestroyWorld(false);
			}
		}

		bool Initialize(FAutomationTestBase& Test)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (!Test.TestNotNull(TEXT("A transient game world is created"), World))
			{
				return false;
			}
			Data = World->SpawnActor<AZoneGraphData>();
			Traffic = World->GetSubsystem<UTrafficSimSubsystem>();
			Control = World->GetSubsystem<URoadTrafficEditSubsystem>();
			Entities = World->GetSubsystem<UMassEntitySubsystem>();
			Simulation = World->GetSubsystem<UMassSimulationSubsystem>();
			if (!Test.TestNotNull(TEXT("A graph data actor exists"), Data)
				|| !Test.TestNotNull(TEXT("TrafficSim is available"), Traffic)
				|| !Test.TestNotNull(TEXT("The road edit coordinator exists"), Control)
				|| !Test.TestNotNull(TEXT("Mass entities are available"), Entities)
				|| !Test.TestNotNull(TEXT("Mass simulation is available"), Simulation))
			{
				return false;
			}

			FZoneLaneProfile Profile;
			FZoneLaneDesc IncomingLane;
			IncomingLane.Width = 350.0f;
			IncomingLane.Direction = EZoneLaneDirection::Forward;
			Profile.Lanes.Add(IncomingLane);
			FZoneLaneDesc OutgoingLane;
			OutgoingLane.Width = 350.0f;
			OutgoingLane.Direction = EZoneLaneDirection::Backward;
			Profile.Lanes.Add(OutgoingLane);

			FZoneShapeSnapshot Snapshot;
			Snapshot.ShapeType = FZoneShapeType::Polygon;
			Snapshot.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
			Snapshot.ZoneIndex = 0;
			Snapshot.Tags = FZoneGraphTagMask(FZoneGraphTag(0));
			for (int32 PointIndex = 0; PointIndex < 4; ++PointIndex)
			{
				const float Angle = 2.0f * PI * static_cast<float>(PointIndex) / 4.0f;
				const FVector Position(FMath::Cos(Angle) * 10000.0f, FMath::Sin(Angle) * 10000.0f, 0.0f);
				FZoneShapePoint Point(Position);
				Point.Type = FZoneShapePointType::LaneProfile;
				Point.TangentLength = Profile.GetLanesTotalWidth() * 0.5f;
				Point.SetRotationFromForwardAndUp(-Position.GetSafeNormal(), FVector::UpVector);
				Snapshot.Points.Add(Point);
				Snapshot.LaneProfiles.Add(Profile);
				Snapshot.SlotTypes.AddDefaulted_GetRef().LaneSlots.AddDefaulted_GetRef().SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
			}
			Snapshot.AdjustedPoints = Snapshot.Points;
			Data->GetShapeSnapshotsMutable().Add(Snapshot);
			FZoneGraphStorage Storage;
			Storage.DataHandle = Data->GetStorage().DataHandle;
			FString Error;
			if (!Test.TestTrue(TEXT("The initial graph builds"), FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), Storage, Error)))
			{
				Test.AddError(Error);
				return false;
			}
			Data->GetStorageMutable() = MoveTemp(Storage);
			Traffic->InitOnPostLoadMap(UWorld::FActorsInitializedParams(World, false));
			return Test.TestTrue(TEXT("TrafficSim binds the graph in its own world"), Traffic->ZoneGraphStorage == &Data->GetStorage());
		}

		FMassEntityManager& Manager() const
		{
			return Entities->GetMutableEntityManager();
		}

		FMassEntityHandle AddEntity(bool bVehicle, bool bSpawnPoint, FName VehicleId = NAME_None) const
		{
			TArray<const UScriptStruct*> Fragments;
			if (bVehicle) Fragments.Add(FMassVehicleMovementFragment::StaticStruct());
			if (bSpawnPoint) Fragments.Add(FMassSpawnPointFragment::StaticStruct());
			if (Fragments.IsEmpty()) Fragments.Add(FTransformFragment::StaticStruct());
			FMassEntityManager& EntityManager = Manager();
			const FMassEntityHandle Entity = EntityManager.CreateEntity(EntityManager.CreateArchetype(Fragments));
			if (bVehicle)
			{
				EntityManager.GetFragmentDataChecked<FMassVehicleMovementFragment>(Entity).VehID = VehicleId;
			}
			return Entity;
		}

		void FinishFrame() const
		{
			Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd).Broadcast(0.016f);
		}

		template<typename FragmentType>
		int32 CountEntities() const
		{
			FMassEntityQuery Query;
			Query.AddRequirement<FragmentType>(EMassFragmentAccess::ReadOnly);
			FMassExecutionContext Context(Manager(), 0.0f, false);
			int32 Count = 0;
			Query.ForEachEntityChunk(Manager(), Context, [&Count](FMassExecutionContext& Chunk)
			{
				Count += Chunk.GetNumEntities();
			});
			return Count;
		}

		UMassEntityConfigAsset* MakeConfig(FAutomationTestBase& Test, bool bVehicle) const
		{
			UMassEntityConfigAsset* Config = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
			UMassAssortedFragmentsTrait* Trait = NewObject<UMassAssortedFragmentsTrait>(Config);
			const FArrayProperty* Property = FindFProperty<FArrayProperty>(UMassAssortedFragmentsTrait::StaticClass(), TEXT("Fragments"));
			if (!Test.TestNotNull(TEXT("The test trait exposes fragments"), Property))
			{
				return nullptr;
			}
			TArray<FInstancedStruct>* Fragments = Property->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(Trait);
			Fragments->Add(FInstancedStruct::Make<FTransformFragment>());
			if (bVehicle)
			{
				Fragments->Add(FInstancedStruct::Make<FMassVehicleMovementFragment>());
			}
			else
			{
				Fragments->Add(FInstancedStruct::Make<FMassSpawnPointFragment>());
			}
			Config->GetMutableConfig().AddTrait(*Trait);
			return Config;
		}

		bool InitializeVehicleConfig(FAutomationTestBase& Test)
		{
			UMassEntityConfigAsset* Config = MakeConfig(Test, true);
			if (Config == nullptr)
			{
				return false;
			}
			VehicleTypes.AddDefaulted_GetRef().EntityConfig = Config;
			Traffic->InitializeTrafficTypes(VehicleTypes, FZoneGraphTag(0));
			return Test.TestEqual(TEXT("One vehicle template is initialized"), Traffic->EntityTemplates.Num(), 1);
		}

		void QueueSpawnPoint(UMassEntityConfigAsset* Config, FName VehicleId) const
		{
			FTagLaneFillGap FillGap;
			Traffic->AddSpawnPointAtLane(0, 100.0f, 100.0f, Config, { VehicleId }, { 0 }, FillGap);
		}

		bool QueueVehicle(FAutomationTestBase& Test, FName VehicleId) const
		{
			float Length = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(Data->GetStorage(), 0, Length);
			if (!Test.TestTrue(TEXT("The test lane can fit a vehicle"), Length > 1000.0f))
			{
				return false;
			}
			FTagLaneFillGap FillGap;
			TArray<FName> VehicleIds{ VehicleId };
			TArray<int32> VehicleTypeIndices{ 0 };
			TArray<FName> UsedIds;
			TArray<int32> UsedTypes;
			Traffic->FillVehsOnLane({ 0 }, { 0.0f }, { Length }, 100.0f, FillGap, VehicleIds, VehicleTypeIndices, UsedIds, UsedTypes);
			return Test.TestEqual(TEXT("A vehicle was scheduled"), UsedIds.Num(), 1);
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditClearTest,
	"TrafficSim.RoadEdit.ClearManagedTraffic",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditClearTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	FMassEntityManager& EntityManager = Fixture.Manager();
	const FMassEntityHandle Vehicle = Fixture.AddEntity(true, false, TEXT("VehicleA"));
	const FMassEntityHandle SpawnPoint = Fixture.AddEntity(false, true);
	const FMassEntityHandle Both = Fixture.AddEntity(true, true, TEXT("VehicleB"));
	const FMassEntityHandle Unrelated = Fixture.AddEntity(false, false);
	Fixture.Traffic->RegisterVehPlateID(TEXT("VehicleA"), Vehicle);
	Fixture.Traffic->LaneToEntitiesMap.FindOrAdd(0).AddDefaulted_GetRef().EntityHandle = Vehicle;
	Fixture.Traffic->SetManualSimMode(true);
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	int32 RemovalEvents = 0;
	TArray<FName> RemovedIds;
	Probe->OnVehiclesRemoved = [&Fixture, &RemovalEvents, &RemovedIds](const TArray<FName>& Ids)
	{
		++RemovalEvents;
		RemovedIds = Ids;
		Fixture.FinishFrame();
	};
	int32 DraftEvents = 0;
	Probe->OnPhaseChanged = [&DraftEvents](ERoadTrafficEditPhase Phase, const FString&)
	{
		if (Phase == ERoadTrafficEditPhase::DraftEditing) ++DraftEvents;
	};
	Fixture.Traffic->OnEntityDestroied.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandleVehiclesRemoved);
	Fixture.Control->OnPhaseChanged.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandlePhaseChanged);
	const uint64 PreviousGeneration = Fixture.Traffic->GetTrafficSpawnGeneration();
	TestTrue(TEXT("Entering the coordinated edit stage is accepted"), Fixture.Control->RequestEnterDraftEditing());
	TestTrue(TEXT("The coordinator waits for the Mass frame end"), Fixture.Control->Phase == ERoadTrafficEditPhase::Preparing);
	TestFalse(TEXT("Previously queued traffic requests are invalidated"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(PreviousGeneration));
	Fixture.FinishFrame();
	TestTrue(TEXT("The coordinator enters draft editing"), Fixture.Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	TestFalse(TEXT("The vehicle is destroyed"), EntityManager.IsEntityValid(Vehicle));
	TestFalse(TEXT("The spawn point is destroyed"), EntityManager.IsEntityValid(SpawnPoint));
	TestFalse(TEXT("An entity with both fragments is destroyed only once"), EntityManager.IsEntityValid(Both));
	TestTrue(TEXT("An unrelated entity survives"), EntityManager.IsEntityValid(Unrelated));
	TestEqual(TEXT("The removal is reported once"), RemovalEvents, 1);
	TestEqual(TEXT("Reentrant frame-end notification does not publish readiness twice"), DraftEvents, 1);
	TestEqual(TEXT("Both vehicle IDs are reported"), RemovedIds.Num(), 2);
	TestTrue(TEXT("The first ID is reported"), RemovedIds.Contains(TEXT("VehicleA")));
	TestTrue(TEXT("The second ID is reported"), RemovedIds.Contains(TEXT("VehicleB")));
	TestTrue(TEXT("The lane cache is cleared"), Fixture.Traffic->LaneToEntitiesMap.FindChecked(0).IsEmpty());
	FMassEntityHandle Found;
	Fixture.Traffic->GetEntityHandleByVehID(TEXT("VehicleA"), Found);
	TestFalse(TEXT("The vehicle ID cache is cleared"), Found.IsValid());
	TestFalse(TEXT("The current spawn generation remains suspended"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(Fixture.Traffic->GetTrafficSpawnGeneration()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditDeferredSpawnTest,
	"TrafficSim.RoadEdit.DeferredSpawnsRespectGeneration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditDeferredSpawnTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this) || !Fixture.InitializeVehicleConfig(*this)) return false;
	UMassEntityConfigAsset* SpawnConfig = Fixture.MakeConfig(*this, false);
	if (!TestNotNull(TEXT("The spawn point config exists"), SpawnConfig)) return false;
	Fixture.QueueSpawnPoint(SpawnConfig, TEXT("SpawnPositive"));
	if (!Fixture.QueueVehicle(*this, TEXT("FillPositive"))) return false;
	Fixture.Manager().FlushCommands();
	TestEqual(TEXT("The real spawn point entry creates an entity before suspension"), Fixture.CountEntities<FMassSpawnPointFragment>(), 1);
	TestEqual(TEXT("The real fill entry creates a vehicle before suspension"), Fixture.CountEntities<FMassVehicleMovementFragment>(), 1);
	Fixture.QueueSpawnPoint(SpawnConfig, TEXT("SpawnStale"));
	if (!Fixture.QueueVehicle(*this, TEXT("FillStale"))) return false;
	TestTrue(TEXT("Suspension accepts the request"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.Manager().FlushCommands();
	TestEqual(TEXT("An already queued spawn point is canceled"), Fixture.CountEntities<FMassSpawnPointFragment>(), 1);
	TestEqual(TEXT("An already queued vehicle is canceled"), Fixture.CountEntities<FMassVehicleMovementFragment>(), 1);
	Fixture.FinishFrame();
	TestEqual(TEXT("The existing spawn point is cleared"), Fixture.CountEntities<FMassSpawnPointFragment>(), 0);
	TestEqual(TEXT("The existing vehicle is cleared"), Fixture.CountEntities<FMassVehicleMovementFragment>(), 0);
	Fixture.QueueSpawnPoint(SpawnConfig, TEXT("SpawnDuringEdit"));
	Fixture.Manager().FlushCommands();
	TestEqual(TEXT("New spawn requests are refused during editing"), Fixture.CountEntities<FMassSpawnPointFragment>(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRejectUnsafeWorldTest,
	"TrafficSim.RoadEdit.RejectUnsafeWorldAndRetry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRejectUnsafeWorldTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	AMassSpawner* Spawner = Fixture.World->SpawnActor<AMassSpawner>();
	if (!TestNotNull(TEXT("The uncoordinated spawner exists"), Spawner)) return false;
	const uint64 OriginalGeneration = Fixture.Traffic->GetTrafficSpawnGeneration();
	TestFalse(TEXT("An existing MassSpawner rejects takeover"), Fixture.Control->RequestEnterDraftEditing());
	TestTrue(TEXT("Failed preflight does not take control"), Fixture.Control->Phase == ERoadTrafficEditPhase::Unmanaged);
	TestTrue(TEXT("Failed preflight does not suspend traffic"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(OriginalGeneration));
	TestTrue(TEXT("The refusal explains the spawner"), Fixture.Control->LastError.Contains(TEXT("MassSpawner")));
	Spawner->Destroy();
	AZoneGraphData* OtherData = Fixture.World->SpawnActor<AZoneGraphData>();
	if (!TestNotNull(TEXT("A second graph data actor exists"), OtherData)) return false;
	TestFalse(TEXT("Multiple data sets reject takeover"), Fixture.Control->RequestEnterDraftEditing());
	TestTrue(TEXT("The refusal explains the data set limit"), Fixture.Control->LastError.Contains(TEXT("一个")));
	OtherData->Destroy();
	TestTrue(TEXT("Takeover succeeds after preflight is repaired"), Fixture.Control->RequestEnterDraftEditing());
	OtherData = Fixture.World->SpawnActor<AZoneGraphData>();
	Fixture.FinishFrame();
	TestTrue(TEXT("A new data set blocks an active takeover"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	TestFalse(TEXT("The blocked state keeps spawning suspended"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(Fixture.Traffic->GetTrafficSpawnGeneration()));
	OtherData->Destroy();
	TestTrue(TEXT("A repaired blocked state can be retried"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestTrue(TEXT("Retry reaches draft editing"), Fixture.Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	const FMassEntityHandle UnexpectedVehicle = Fixture.AddEntity(true, false, TEXT("External"));
	Fixture.FinishFrame();
	TestFalse(TEXT("Unexpected traffic is removed"), Fixture.Manager().IsEntityValid(UnexpectedVehicle));
	TestTrue(TEXT("Unexpected traffic blocks editing instead of claiming safety"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRemovalReentryTest,
	"TrafficSim.RoadEdit.RemovalCallbackCannotOverrideBlockedState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRemovalReentryTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	Fixture.AddEntity(true, false, TEXT("CallbackVehicle"));
	Fixture.Traffic->SetManualSimMode(true);
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	AMassSpawner* Spawner = nullptr;
	bool bInnerAccepted = true;
	Probe->OnVehiclesRemoved = [&Fixture, &Spawner, &bInnerAccepted](const TArray<FName>&)
	{
		Spawner = Fixture.World->SpawnActor<AMassSpawner>();
		bInnerAccepted = Fixture.Control->RequestEnterDraftEditing();
	};
	Fixture.Traffic->OnEntityDestroied.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandleVehiclesRemoved);
	TestTrue(TEXT("The first request is accepted"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestNotNull(TEXT("The destruction callback creates a spawner"), Spawner);
	TestFalse(TEXT("The reentrant request detects the spawner"), bInnerAccepted);
	TestTrue(TEXT("The outer cleanup preserves the blocked state"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	TestTrue(TEXT("The original failure remains visible"), Fixture.Control->LastError.Contains(TEXT("MassSpawner")));
	TestFalse(TEXT("The blocked state leaves spawning suspended"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(Fixture.Traffic->GetTrafficSpawnGeneration()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRemovalNewTrafficTest,
	"TrafficSim.RoadEdit.RemovalCallbackCannotAddTrafficSilently",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRemovalNewTrafficTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	Fixture.AddEntity(true, false, TEXT("OldVehicle"));
	Fixture.Traffic->SetManualSimMode(true);
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	Probe->OnVehiclesRemoved = [&Fixture](const TArray<FName>&)
	{
		Fixture.AddEntity(true, false, TEXT("NewVehicle"));
	};
	Fixture.Traffic->OnEntityDestroied.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandleVehiclesRemoved);
	TestTrue(TEXT("The first request is accepted"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestTrue(TEXT("Traffic created by a callback blocks readiness immediately"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	TestFalse(TEXT("Unexpected callback traffic keeps the spawn gate suspended"), Fixture.Traffic->IsTrafficSpawnRequestCurrent(Fixture.Traffic->GetTrafficSpawnGeneration()));
	Probe->OnVehiclesRemoved = nullptr;
	TestTrue(TEXT("The user can retry after removing the callback"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestTrue(TEXT("The retry clears unexpected traffic and enters editing"), Fixture.Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	TestEqual(TEXT("No callback-created vehicle remains after retry"), Fixture.CountEntities<FMassVehicleMovementFragment>(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRemovalDataChangeTest,
	"TrafficSim.RoadEdit.RemovalCallbackRevalidatesDataSet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRemovalDataChangeTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	Fixture.AddEntity(true, false, TEXT("OldVehicle"));
	Fixture.Traffic->SetManualSimMode(true);
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	AZoneGraphData* OtherData = nullptr;
	Probe->OnVehiclesRemoved = [&Fixture, &OtherData](const TArray<FName>&)
	{
		OtherData = Fixture.World->SpawnActor<AZoneGraphData>();
	};
	Fixture.Traffic->OnEntityDestroied.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandleVehiclesRemoved);
	TestTrue(TEXT("The first request is accepted"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestNotNull(TEXT("The callback introduces a second data set"), OtherData);
	TestTrue(TEXT("The data change blocks readiness immediately"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	TestTrue(TEXT("The data set failure remains visible"), Fixture.Control->LastError.Contains(TEXT("一个")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRemovalRetryReentryTest,
	"TrafficSim.RoadEdit.RemovalCallbackRetryWaitsForNextFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRemovalRetryReentryTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	Fixture.AddEntity(true, false, TEXT("OldVehicle"));
	Fixture.Traffic->SetManualSimMode(true);
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	bool bInnerFailure = false;
	bool bInnerRetry = false;
	Probe->OnVehiclesRemoved = [&Fixture, &bInnerFailure, &bInnerRetry](const TArray<FName>&)
	{
		AMassSpawner* Spawner = Fixture.World->SpawnActor<AMassSpawner>();
		bInnerFailure = !Fixture.Control->RequestEnterDraftEditing();
		if (Spawner != nullptr) Spawner->Destroy();
		bInnerRetry = Fixture.Control->RequestEnterDraftEditing();
	};
	Fixture.Traffic->OnEntityDestroied.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandleVehiclesRemoved);
	TestTrue(TEXT("The first request is accepted"), Fixture.Control->RequestEnterDraftEditing());
	Fixture.FinishFrame();
	TestTrue(TEXT("The callback detects its unsafe intermediate state"), bInnerFailure);
	TestTrue(TEXT("The callback starts a new preparation"), bInnerRetry);
	TestTrue(TEXT("The old cleanup cannot complete the new preparation"), Fixture.Control->Phase == ERoadTrafficEditPhase::Preparing);
	Fixture.FinishFrame();
	TestTrue(TEXT("A subsequent frame completes the new preparation"), Fixture.Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditPhaseReentryTest,
	"TrafficSim.RoadEdit.PreparingCallbackReturnsActualState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditPhaseReentryTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this)) return false;
	URoadTrafficEditTestProbe* Probe = NewObject<URoadTrafficEditTestProbe>();
	AMassSpawner* Spawner = nullptr;
	Probe->OnPhaseChanged = [&Fixture, &Spawner](ERoadTrafficEditPhase Phase, const FString&)
	{
		if (Phase == ERoadTrafficEditPhase::Preparing)
		{
			Spawner = Fixture.World->SpawnActor<AMassSpawner>();
			Fixture.Control->RequestEnterDraftEditing();
		}
	};
	Fixture.Control->OnPhaseChanged.AddDynamic(Probe, &URoadTrafficEditTestProbe::HandlePhaseChanged);
	TestFalse(TEXT("The outer request reports a reentrant failure"), Fixture.Control->RequestEnterDraftEditing());
	TestNotNull(TEXT("The phase callback creates a spawner"), Spawner);
	TestTrue(TEXT("The blocked phase is retained"), Fixture.Control->Phase == ERoadTrafficEditPhase::Blocked);
	TestTrue(TEXT("The callback failure remains visible"), Fixture.Control->LastError.Contains(TEXT("MassSpawner")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditWorldIsolationTest,
	"TrafficSim.RoadEdit.WorldInitializationIsIsolated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditWorldIsolationTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture First;
	FRoadTrafficEditFixture Second;
	if (!First.Initialize(*this) || !Second.Initialize(*this)) return false;
	First.Traffic->InitOnPostLoadMap(UWorld::FActorsInitializedParams(Second.World, false));
	TestTrue(TEXT("An unrelated world cannot replace the first world's binding"), First.Traffic->World == First.World);
	TestTrue(TEXT("An unrelated world cannot replace the first graph"), First.Traffic->ZoneGraphStorage == &First.Data->GetStorage());
	TestTrue(TEXT("The second world keeps its own graph"), Second.Traffic->ZoneGraphStorage == &Second.Data->GetStorage());
	TestTrue(TEXT("The first world can suspend independently"), First.Control->RequestEnterDraftEditing());
	TestTrue(TEXT("The second world's generation remains active"), Second.Traffic->IsTrafficSpawnRequestCurrent(Second.Traffic->GetTrafficSpawnGeneration()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadTrafficEditRealFrameTest,
	"TrafficSim.RoadEdit.WorldTickRunsMassCleanup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadTrafficEditRealFrameTest::RunTest(const FString& Parameters)
{
	FRoadTrafficEditFixture Fixture;
	if (!Fixture.Initialize(*this) || !Fixture.InitializeVehicleConfig(*this)) return false;
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(Fixture.World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(Fixture.World);
	};
	Fixture.World->InitializeActorsForPlay(FURL());
	Fixture.World->BeginPlay();
	if (!TestTrue(TEXT("The real Mass simulation starts"), Fixture.Simulation->IsSimulationStarted())) return false;
	const FMassEntityHandle Vehicle = Fixture.AddEntity(true, false, TEXT("WorldTickVehicle"));
	FMassVehicleMovementFragment& Movement = Fixture.Manager().GetFragmentDataChecked<FMassVehicleMovementFragment>(Vehicle);
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Fixture.Data->GetStorage(), 0, 100.0f, Movement.LaneLocation);
	const FMassEntityHandle SpawnPoint = Fixture.AddEntity(false, true);
	TestTrue(TEXT("The edit request is accepted before ticking"), Fixture.Control->RequestEnterDraftEditing());
	for (int32 FrameIndex = 0; FrameIndex < 3 && Fixture.Control->Phase == ERoadTrafficEditPhase::Preparing; ++FrameIndex)
	{
		Fixture.World->Tick(LEVELTICK_All, 0.016f);
	}
	TestTrue(TEXT("The actual world tick reaches the Mass frame-end cleanup"), Fixture.Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	TestFalse(TEXT("The world tick destroys the vehicle"), Fixture.Manager().IsEntityValid(Vehicle));
	TestFalse(TEXT("The world tick destroys the spawn point"), Fixture.Manager().IsEntityValid(SpawnPoint));
	return true;
}

#endif
