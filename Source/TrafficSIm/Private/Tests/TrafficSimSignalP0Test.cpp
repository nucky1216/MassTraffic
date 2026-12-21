#include "Misc/AutomationTest.h"
#include "CollectLaneVehiclesProcessor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "InstancedStruct.h"
#include "IntersectionConflictSolver.h"
#include "MassAssortedFragmentsTrait.h"
#include "MassCommonFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntitySubsystem.h"
#include "MassExecutionContext.h"
#include "MassExecutor.h"
#include "MassSimulationSubsystem.h"
#include "MassVehicleMovementFragment.h"
#include "RoadNetworkRebuilder.h"
#include "RoadProceduralGen/CNRoadFacilityAssembler.h"
#include "RoadTrafficEditSubsystem.h"
#include "SpawnPointGenerator.h"
#include "SpeedControlProcessor.h"
#include "TrafficLightGenerator.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "TrafficSimulationConfig.h"
#include "UObject/UnrealType.h"
#include "VehiclePointsGenerator.h"
#include "ZoneGraphData.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	void AddSimpleTestLane(
		FZoneGraphStorage& Storage,
		const int32 ZoneIndex,
		const FVector& StartPos,
		const FVector& EndPos,
		const uint8 StartEntryId,
		const uint8 EndEntryId)
	{
		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.ZoneIndex = ZoneIndex;
		Lane.StartEntryId = StartEntryId;
		Lane.EndEntryId = EndEntryId;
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
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSignalP0SnapshotAndFilterTest,
	"TrafficSim.SignalPerceptionP0.SnapshotAndEmptyFilterSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSignalP0SnapshotAndFilterTest::RunTest(const FString& Parameters)
{
	UTrafficLightSubsystem* LightSub = NewObject<UTrafficLightSubsystem>();
	TestNotNull(TEXT("TrafficLightSubsystem created"), LightSub);
	if (!LightSub)
	{
		return false;
	}

	FZoneGraphStorage Storage;
	FZoneData& RoadZone = Storage.Zones.AddDefaulted_GetRef();
	RoadZone.LanesBegin = 0;
	RoadZone.LanesEnd = 1;

	FZoneData& IntersectionZone = Storage.Zones.AddDefaulted_GetRef();
	IntersectionZone.LanesBegin = 1;
	IntersectionZone.LanesEnd = 3;

	AddSimpleTestLane(Storage, 0, FVector(-2000.0, 0.0, 0.0), FVector(0.0, 0.0, 0.0), 0, 1);
	AddSimpleTestLane(Storage, 1, FVector(0.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), 0, 2);
	AddSimpleTestLane(Storage, 1, FVector(500.0, -500.0, 0.0), FVector(500.0, 500.0, 0.0), 1, 3);

	FIntersectionData& Zone1Data = LightSub->IntersectionDatas.Add(1);
	FSide Side0;
	Side0.Lanes.Add(1);
	FSide Side1;
	Side1.Lanes.Add(2);
	Zone1Data.Sides.Add(Side0);
	Zone1Data.Sides.Add(Side1);
	Zone1Data.OpenLanes.Add(1, false);
	Zone1Data.OpenLanes.Add(2, false);

	LightSub->SetZoneGraphStorageForTesting(&Storage);
	LightSub->RebuildSignalSnapshotTable(&Storage);
	LightSub->SetPhaseLanesOpenedWithState(1, { 1 }, false);

	TestEqual(TEXT("Non-intersection lane snapshot is Uncontrolled"),
		LightSub->QueryLaneSignalStateFast(0), ELaneSignalState::Uncontrolled);
	TestEqual(TEXT("Opened intersection lane snapshot is Green"),
		LightSub->QueryLaneSignalStateFast(1), ELaneSignalState::Green);
	TestEqual(TEXT("Closed intersection lane snapshot is Red"),
		LightSub->QueryLaneSignalStateFast(2), ELaneSignalState::Red);

	bool bOpen = false;
	bool bIntersection = true;
	LightSub->QueryLaneOpenState(0, bOpen, bIntersection);
	TestFalse(TEXT("Non-intersection lane reports IntersectionLane=false"), bIntersection);
	TestTrue(TEXT("Non-intersection lane reports OpenState=true"), bOpen);

	LightSub->SetPhaseLanesOpenedWithState(1, {}, true);
	TestEqual(TEXT("Clearance intersection lane 1 snapshot is Yellow"),
		LightSub->QueryLaneSignalStateFast(1), ELaneSignalState::Yellow);
	TestEqual(TEXT("Clearance intersection lane 2 snapshot is Yellow"),
		LightSub->QueryLaneSignalStateFast(2), ELaneSignalState::Yellow);

	// 检验回退路径（关闭快照 CVar，且 IntersectionTagFilter 为空时）也不会把普通路段误判为路口并刷警告
	if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.Signal.EnableSnapshotLookup")))
	{
		const int32 PrevVal = CVar->GetInt();
		CVar->Set(0, ECVF_SetByCode);

		LightSub->QueryLaneOpenState(0, bOpen, bIntersection);
		TestFalse(TEXT("Fallback empty filter ignores non-intersection lane"), bIntersection);
		TestTrue(TEXT("Fallback empty filter leaves non-intersection lane open"), bOpen);

		LightSub->QueryLaneOpenState(2, bOpen, bIntersection);
		TestTrue(TEXT("Fallback detects registered intersection zone lane"), bIntersection);
		TestFalse(TEXT("Fallback reads closed clearance lane state"), bOpen);

		CVar->Set(PrevVal, ECVF_SetByCode);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSignalP0RedStopLineTest,
	"TrafficSim.SignalPerceptionP0.RedStopLineBeatsIntersectionLeadCar",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSignalP0RedStopLineTest::RunTest(const FString& Parameters)
{
	constexpr float LocalKmhToCmPerSec = 100000.0f / 3600.0f;
	const float DeltaTime = 1.0f / 60.0f;

	FSpeedControlEvalInput Input;
	Input.DeltaTime = DeltaTime;
	Input.CurrentSpeedKmh = 45.0f;
	Input.CruiseSpeedKmh = 45.0f;
	Input.MaxSpeedKmh = 60.0f;
	Input.VehicleLengthCm = 400.0f;
	Input.LeftDistanceCm = 2000.0f;
	Input.NextLaneSignal = ELaneSignalState::Red;
	Input.bHasRealFront = true;
	Input.RealFrontGapCm = 3500.0f; // 绿灯尾车已经进入路口并在前方行驶
	Input.RealFrontSpeedKmh = 45.0f;

	for (int32 Step = 0; Step < 360; ++Step)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(Input);
		Input.CurrentSpeedKmh = Out.NewSpeedKmh;
		Input.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		Input.CurrentFreezeTime = Out.NewFreezeTime;
		Input.LeftDistanceCm -= Out.NewSpeedKmh * LocalKmhToCmPerSec * DeltaTime;
		Input.RealFrontGapCm += (Input.RealFrontSpeedKmh - Out.NewSpeedKmh) * LocalKmhToCmPerSec * DeltaTime;
	}

	TestTrue(TEXT("Vehicle stops behind stop line despite front car inside intersection"), Input.CurrentSpeedKmh < 0.5f);
	TestTrue(TEXT("Front bumper stays strictly behind stop line (LeftDistance > HalfLength)"), Input.LeftDistanceCm > 200.0f);
	TestTrue(TEXT("SignalWaitTime accumulates while stopped at red line"), Input.CurrentSignalWaitTime > 0.5f);
	TestEqual(TEXT("FreezeTime remains zero while waiting legally at red line"), Input.CurrentFreezeTime, 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSignalP0YellowDilemmaTest,
	"TrafficSim.SignalPerceptionP0.YellowDilemmaZoneDecision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSignalP0YellowDilemmaTest::RunTest(const FString& Parameters)
{
	// 1. 高速近停线（两难区，来不及刹停）允许快速清空通过，避免暴力急刹
	FSpeedControlEvalInput DilemmaInput;
	DilemmaInput.DeltaTime = 1.0f / 60.0f;
	DilemmaInput.CurrentSpeedKmh = 60.0f;
	DilemmaInput.CruiseSpeedKmh = 60.0f;
	DilemmaInput.MaxSpeedKmh = 70.0f;
	DilemmaInput.VehicleLengthCm = 400.0f;
	DilemmaInput.LeftDistanceCm = 900.0f; // 车头距停止线 7m，60km/h 下无法舒适刹停
	DilemmaInput.NextLaneSignal = ELaneSignalState::Yellow;

	const FSpeedControlEvalOutput DilemmaOut = USpeedControlProcessor::EvaluateVehicleSpeedControl(DilemmaInput);
	TestFalse(TEXT("Fast car in yellow dilemma zone is not forced to slam stop line"), DilemmaOut.bStopLineConstrained);
	TestTrue(TEXT("Fast car in dilemma zone maintains clearing speed"), DilemmaOut.NewSpeedKmh >= 58.0f);

	// 2. 中远距离遇黄灯：能够安全刹停，提前柔和减速
	FSpeedControlEvalInput SafeStopInput;
	SafeStopInput.DeltaTime = 1.0f / 60.0f;
	SafeStopInput.CurrentSpeedKmh = 40.0f;
	SafeStopInput.CruiseSpeedKmh = 40.0f;
	SafeStopInput.MaxSpeedKmh = 60.0f;
	SafeStopInput.VehicleLengthCm = 400.0f;
	SafeStopInput.LeftDistanceCm = 3000.0f; // 车头距停止线 28m
	SafeStopInput.NextLaneSignal = ELaneSignalState::Yellow;

	const FSpeedControlEvalOutput SafeOut = USpeedControlProcessor::EvaluateVehicleSpeedControl(SafeStopInput);
	TestTrue(TEXT("Far car seeing yellow light constrains to stop line"), SafeOut.bStopLineConstrained);
	TestTrue(TEXT("Far car begins decelerating smoothly on yellow"), SafeOut.NewSpeedKmh < 40.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSignalP0WaitFreezeSplitTest,
	"TrafficSim.SignalPerceptionP0.SignalWaitDoesNotTriggerDeadlockFreeze",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSignalP0WaitFreezeSplitTest::RunTest(const FString& Parameters)
{
	// 场景 A：红灯队首车等待 200 秒 (> MaxFreezeTime=160s)，FreezeTime 必须始终为 0
	FSpeedControlEvalInput LeadWait;
	LeadWait.DeltaTime = 1.0f;
	LeadWait.CurrentSpeedKmh = 0.0f;
	LeadWait.VehicleLengthCm = 400.0f;
	LeadWait.LeftDistanceCm = 320.0f;
	LeadWait.NextLaneSignal = ELaneSignalState::Red;
	for (int32 Sec = 0; Sec < 200; ++Sec)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(LeadWait);
		LeadWait.CurrentSpeedKmh = Out.NewSpeedKmh;
		LeadWait.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		LeadWait.CurrentFreezeTime = Out.NewFreezeTime;
	}
	TestTrue(TEXT("Signal lead car accumulates SignalWaitTime >= 199s"), LeadWait.CurrentSignalWaitTime >= 199.0f);
	TestEqual(TEXT("Signal lead car never accumulates FreezeTime"), LeadWait.CurrentFreezeTime, 0.0f);

	// 场景 B：跟在等灯车后面的排队车辆同样记为合法等待而不计入死锁
	FSpeedControlEvalInput QueuedWait;
	QueuedWait.DeltaTime = 1.0f;
	QueuedWait.CurrentSpeedKmh = 0.0f;
	QueuedWait.VehicleLengthCm = 400.0f;
	QueuedWait.LeftDistanceCm = 1200.0f;
	QueuedWait.NextLaneSignal = ELaneSignalState::Red;
	QueuedWait.bHasRealFront = true;
	QueuedWait.RealFrontGapCm = 240.0f;
	QueuedWait.RealFrontSpeedKmh = 0.0f;
	QueuedWait.bRealFrontWaitingForSignal = true;
	for (int32 Sec = 0; Sec < 200; ++Sec)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(QueuedWait);
		QueuedWait.CurrentSpeedKmh = Out.NewSpeedKmh;
		QueuedWait.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		QueuedWait.CurrentFreezeTime = Out.NewFreezeTime;
	}
	TestTrue(TEXT("Queued car behind signal leader accumulates SignalWaitTime >= 199s"), QueuedWait.CurrentSignalWaitTime >= 199.0f);
	TestEqual(TEXT("Queued car behind signal leader does not trigger FreezeTime"), QueuedWait.CurrentFreezeTime, 0.0f);

	// 场景 C：无信号等待理由却异常静止（如前方非等灯死锁车），正常累加 FreezeTime
	FSpeedControlEvalInput DeadlockStall;
	DeadlockStall.DeltaTime = 1.0f;
	DeadlockStall.CurrentSpeedKmh = 0.0f;
	DeadlockStall.VehicleLengthCm = 400.0f;
	DeadlockStall.LeftDistanceCm = 1200.0f;
	DeadlockStall.NextLaneSignal = ELaneSignalState::Green;
	DeadlockStall.bHasRealFront = true;
	DeadlockStall.RealFrontGapCm = 240.0f;
	DeadlockStall.RealFrontSpeedKmh = 0.0f;
	DeadlockStall.bRealFrontWaitingForSignal = false;
	for (int32 Sec = 0; Sec < 200; ++Sec)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(DeadlockStall);
		DeadlockStall.CurrentSpeedKmh = Out.NewSpeedKmh;
		DeadlockStall.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		DeadlockStall.CurrentFreezeTime = Out.NewFreezeTime;
	}
	TestTrue(TEXT("Non-signal stall accumulates FreezeTime >= 199s"), DeadlockStall.CurrentFreezeTime >= 199.0f);
	TestEqual(TEXT("Non-signal stall does not accumulate SignalWaitTime"), DeadlockStall.CurrentSignalWaitTime, 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSignalP0MultiRateStepTest,
	"TrafficSim.SignalPerceptionP0.UnitConsistencyAcrossMultiRateSteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSignalP0MultiRateStepTest::RunTest(const FString& Parameters)
{
	constexpr float LocalKmhToCmPerSec = 100000.0f / 3600.0f;

	auto RunApproach = [LocalKmhToCmPerSec](const float DeltaTime, const int32 Steps, float& OutLeftDist, float& OutSpeed)
	{
		FSpeedControlEvalInput Input;
		Input.DeltaTime = DeltaTime;
		Input.CurrentSpeedKmh = 50.0f;
		Input.CruiseSpeedKmh = 50.0f;
		Input.MaxSpeedKmh = 60.0f;
		Input.VehicleLengthCm = 400.0f;
		Input.LeftDistanceCm = 3000.0f;
		Input.NextLaneSignal = ELaneSignalState::Red;
		for (int32 Step = 0; Step < Steps; ++Step)
		{
			const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(Input);
			Input.CurrentSpeedKmh = Out.NewSpeedKmh;
			Input.CurrentSignalWaitTime = Out.NewSignalWaitTime;
			Input.CurrentFreezeTime = Out.NewFreezeTime;
			Input.LeftDistanceCm -= Out.NewSpeedKmh * LocalKmhToCmPerSec * DeltaTime;
		}
		OutLeftDist = Input.LeftDistanceCm;
		OutSpeed = Input.CurrentSpeedKmh;
	};

	float LeftDist60Hz = 0.0f, Speed60Hz = 0.0f;
	RunApproach(1.0f / 60.0f, 600, LeftDist60Hz, Speed60Hz);

	float LeftDist15Hz = 0.0f, Speed15Hz = 0.0f;
	RunApproach(1.0f / 15.0f, 150, LeftDist15Hz, Speed15Hz);

	TestTrue(FString::Printf(TEXT("60Hz run stops behind stop line (Speed=%.2f LeftDist=%.1f)"), Speed60Hz, LeftDist60Hz), Speed60Hz < 0.5f && LeftDist60Hz > 200.0f);
	TestTrue(FString::Printf(TEXT("15Hz (4x step) run stops behind stop line (Speed=%.2f LeftDist=%.1f)"), Speed15Hz, LeftDist15Hz), Speed15Hz < 0.5f && LeftDist15Hz > 200.0f);
	TestTrue(FString::Printf(TEXT("60Hz and 15Hz stopping distances stay within 150cm (Diff=%.1f)"), FMath::Abs(LeftDist60Hz - LeftDist15Hz)), FMath::Abs(LeftDist60Hz - LeftDist15Hz) < 150.0f);
	return true;
}

namespace
{
	void VerifyGeneratorSafeCallback(
		FAutomationTestBase& Test,
		UMassEntitySpawnDataGeneratorBase* Gen,
		const TArray<FMassSpawnedEntityType>& EmptyTypes,
		const TCHAR* Name)
	{
		bool bCallbackInvoked = false;
		int32 CallbackResultCount = -1;
		FFinishedGeneratingSpawnDataSignature Delegate = FFinishedGeneratingSpawnDataSignature::CreateLambda(
			[&bCallbackInvoked, &CallbackResultCount](TConstArrayView<FMassEntitySpawnDataGeneratorResult> Results)
			{
				bCallbackInvoked = true;
				CallbackResultCount = Results.Num();
			});
		Gen->Generate(*Gen, EmptyTypes, -1, Delegate);
		Test.TestTrue(FString::Printf(TEXT("%s invokes finish callback safely on missing World/ZoneGraph"), Name), bCallbackInvoked);
		Test.TestEqual(FString::Printf(TEXT("%s returns 0 spawn batches when unconfigured"), Name), CallbackResultCount, 0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimGeneratorsSafeCallbackTest,
	"TrafficSim.SignalPerceptionP0.GeneratorsSafeCallbackWithoutWorldOrConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimGeneratorsSafeCallbackTest::RunTest(const FString& Parameters)
{
	TArray<FMassSpawnedEntityType> EmptyTypes;
	AddExpectedError(TEXT("World is null"), EAutomationExpectedErrorFlags::Contains, 3);
	VerifyGeneratorSafeCallback(*this, NewObject<UTrafficLightGenerator>(), EmptyTypes, TEXT("UTrafficLightGenerator"));
	VerifyGeneratorSafeCallback(*this, NewObject<USpawnPointGenerator>(), EmptyTypes, TEXT("USpawnPointGenerator"));
	VerifyGeneratorSafeCallback(*this, NewObject<UVehiclePointsGenerator>(), EmptyTypes, TEXT("UVehiclePointsGenerator"));
	return true;
}

namespace
{
	struct FManagedBootstrapTestFixture
	{
		UWorld* World = nullptr;
		AZoneGraphData* Data = nullptr;
		UTrafficSimSubsystem* Traffic = nullptr;
		UTrafficLightSubsystem* Lights = nullptr;
		URoadTrafficEditSubsystem* EditControl = nullptr;
		UMassEntitySubsystem* Entities = nullptr;
		UMassSimulationSubsystem* Simulation = nullptr;

		~FManagedBootstrapTestFixture()
		{
			if (World)
			{
				World->DestroyWorld(false);
			}
		}

		bool Initialize(FAutomationTestBase& Test, const float RoadLengthCm = 2000.0f)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (!Test.TestNotNull(TEXT("Transient game world created"), World))
			{
				return false;
			}
			Data = World->SpawnActor<AZoneGraphData>();
			Traffic = World->GetSubsystem<UTrafficSimSubsystem>();
			Lights = World->GetSubsystem<UTrafficLightSubsystem>();
			EditControl = World->GetSubsystem<URoadTrafficEditSubsystem>();
			Entities = World->GetSubsystem<UMassEntitySubsystem>();
			Simulation = World->GetSubsystem<UMassSimulationSubsystem>();
			if (!Data || !Traffic || !Lights || !EditControl || !Entities || !Simulation)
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

			// Zone 0: 十字路口 Polygon
			FZoneShapeSnapshot IntersectionSnapshot;
			IntersectionSnapshot.ShapeType = FZoneShapeType::Polygon;
			IntersectionSnapshot.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
			IntersectionSnapshot.ZoneIndex = 0;
			const FZoneGraphTag RoadTag(0);
			const FZoneGraphTag IntersectionTag(1);
			IntersectionSnapshot.Tags = FZoneGraphTagMask(IntersectionTag);

			const FVector EdgeDirections[4] = {
				FVector(1.0f, 0.0f, 0.0f),
				FVector(0.0f, 1.0f, 0.0f),
				FVector(-1.0f, 0.0f, 0.0f),
				FVector(0.0f, -1.0f, 0.0f)
			};
			for (int32 Side = 0; Side < 4; ++Side)
			{
				const FVector EdgePos = EdgeDirections[Side] * 1000.0f;
				FZoneShapePoint PolyPt(EdgePos);
				PolyPt.Type = FZoneShapePointType::LaneProfile;
				PolyPt.TangentLength = Profile.GetLanesTotalWidth() * 0.5f;
				PolyPt.SetRotationFromForwardAndUp(-EdgeDirections[Side], FVector::UpVector);
				IntersectionSnapshot.Points.Add(PolyPt);
				IntersectionSnapshot.LaneProfiles.Add(Profile);
				IntersectionSnapshot.SlotTypes.AddDefaulted_GetRef().LaneSlots.AddDefaulted_GetRef().SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
			}
			IntersectionSnapshot.AdjustedPoints = IntersectionSnapshot.Points;
			Data->GetShapeSnapshotsMutable().Add(IntersectionSnapshot);

			// Zones 1..4: 四条连接到路口的外围 Spline 路段
			for (int32 Side = 0; Side < 4; ++Side)
			{
				FZoneShapeSnapshot RoadSnap;
				RoadSnap.ShapeType = FZoneShapeType::Spline;
				RoadSnap.ZoneIndex = Side + 1;
				RoadSnap.Tags = FZoneGraphTagMask(RoadTag);

				const FVector OuterPos = EdgeDirections[Side] * (1000.0f + RoadLengthCm);
				const FVector InnerPos = EdgeDirections[Side] * 1000.0f;
				const FVector InwardDir = -EdgeDirections[Side];

				FZoneShapePoint StartPt(OuterPos);
				StartPt.Type = FZoneShapePointType::Sharp;
				StartPt.SetRotationFromForwardAndUp(InwardDir, FVector::UpVector);
				RoadSnap.Points.Add(StartPt);

				FZoneShapePoint EndPt(InnerPos);
				EndPt.Type = FZoneShapePointType::Sharp;
				EndPt.SetRotationFromForwardAndUp(InwardDir, FVector::UpVector);
				RoadSnap.Points.Add(EndPt);

				RoadSnap.AdjustedPoints = RoadSnap.Points;
				RoadSnap.LaneProfiles.Add(Profile);
				RoadSnap.SlotTypes.AddDefaulted_GetRef().LaneSlots.AddDefaulted_GetRef().SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
				Data->GetShapeSnapshotsMutable().Add(MoveTemp(RoadSnap));
			}

			FZoneGraphStorage Storage;
			Storage.DataHandle = Data->GetStorage().DataHandle;
			FString Error;
			if (!Test.TestTrue(TEXT("Test road network rebuild succeeds"), FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), Storage, Error)))
			{
				Test.AddError(Error);
				return false;
			}
			Data->GetStorageMutable() = MoveTemp(Storage);
			Traffic->InitOnPostLoadMap(UWorld::FActorsInitializedParams(World, false));
			return Traffic->ZoneGraphStorage == &Data->GetStorage();
		}

		UMassEntityConfigAsset* MakeVehicleAsset(FAutomationTestBase& Test, const float VehicleLengthCm = 400.0f) const
		{
			UMassEntityConfigAsset* Asset = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
			UMassAssortedFragmentsTrait* Trait = NewObject<UMassAssortedFragmentsTrait>(Asset);
			const FArrayProperty* Prop = FindFProperty<FArrayProperty>(UMassAssortedFragmentsTrait::StaticClass(), TEXT("Fragments"));
			if (!Test.TestNotNull(TEXT("Trait exposes Fragments"), Prop))
			{
				return nullptr;
			}
			TArray<FInstancedStruct>* Fragments = Prop->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(Trait);
			Fragments->Add(FInstancedStruct::Make<FTransformFragment>());
			FInstancedStruct MoveStruct = FInstancedStruct::Make<FMassVehicleMovementFragment>();
			MoveStruct.GetMutable<FMassVehicleMovementFragment>().VehicleLength = VehicleLengthCm;
			Fragments->Add(MoveTemp(MoveStruct));
			Asset->GetMutableConfig().AddTrait(*Trait);
			return Asset;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimManagedBootstrapDeterministicTest,
	"TrafficSim.SignalPerceptionP0.ManagedBootstrapZeroSpawnerDeterministic",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimManagedBootstrapDeterministicTest::RunTest(const FString& Parameters)
{
	FManagedBootstrapTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	UMassEntityConfigAsset* VehicleAsset = Fixture.MakeVehicleAsset(*this);
	if (!TestNotNull(TEXT("Vehicle EntityConfigAsset created"), VehicleAsset))
	{
		return false;
	}

	UTrafficSimulationConfig* SimConfig = NewObject<UTrafficSimulationConfig>(GetTransientPackage());
	FMassSpawnedEntityType TypeEntry;
	TypeEntry.EntityConfig = VehicleAsset;
	TypeEntry.Proportion = 1.0f;
	SimConfig->VehicleTypes.Add(TypeEntry);
	SimConfig->ConnectorTag = FZoneGraphTag(1);
	SimConfig->IntersectionTagFilter.AnyTags = FZoneGraphTagMask(FZoneGraphTag(1));
	SimConfig->RandomSeed = 42;
	SimConfig->MaxActiveVehicles = 16;
	SimConfig->bSpawnInitialWaveOnStart = true;

	FString Error;
	TestTrue(TEXT("InitializeSimulationRuntime succeeds with zero AMassSpawner"),
		Fixture.Traffic->InitializeSimulationRuntime(SimConfig, Error));
	TestTrue(TEXT("TrafficSim reports configured"), Fixture.Traffic->IsManagedSimulationConfigured());
	TestEqual(TEXT("ManagedSpawnSources finds all 4 perimeter incoming lanes"),
		Fixture.Traffic->GetManagedSpawnSourceCount(), 4);
	TestTrue(TEXT("Intersection signal plan activated automatically"),
		Fixture.Lights->ActiveSignalPlans.Contains(0));

	auto CollectVehicles = [&Fixture]() -> TArray<TPair<int32, float>>
	{
		TArray<TPair<int32, float>> Snapshot;
		FMassEntityManager& EM = Fixture.Entities->GetMutableEntityManager();
		FMassEntityQuery Query;
		Query.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
		FMassExecutionContext Context(EM, 0.0f, false);
		Query.ForEachEntityChunk(EM, Context, [&Snapshot](FMassExecutionContext& Chunk)
		{
			const TConstArrayView<FMassVehicleMovementFragment> Frags = Chunk.GetFragmentView<FMassVehicleMovementFragment>();
			for (int32 i = 0; i < Chunk.GetNumEntities(); ++i)
			{
				Snapshot.Add(TPair<int32, float>(Frags[i].LaneLocation.LaneHandle.Index, Frags[i].CruiseSpeed));
			}
		});
		Snapshot.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B)
		{
			return A.Key < B.Key;
		});
		return Snapshot;
	};

	TestTrue(TEXT("First StartManagedSimulation succeeds"), Fixture.Traffic->StartManagedSimulation(Error));
	TestTrue(TEXT("Simulation state is running"), Fixture.Traffic->IsManagedSimulationRunning());
	const TArray<TPair<int32, float>> FirstRun = CollectVehicles();
	TestEqual(TEXT("Initial wave spawns 4 vehicles across 4 perimeter lanes"), FirstRun.Num(), 4);

	Fixture.Traffic->StopManagedSimulation(true);
	TestFalse(TEXT("Simulation state stopped"), Fixture.Traffic->IsManagedSimulationRunning());
	TestEqual(TEXT("StopManagedSimulation clears all vehicles"), CollectVehicles().Num(), 0);

	TestTrue(TEXT("Second StartManagedSimulation succeeds"), Fixture.Traffic->StartManagedSimulation(Error));
	const TArray<TPair<int32, float>> SecondRun = CollectVehicles();
	TestEqual(TEXT("Second run spawns exact same count"), SecondRun.Num(), FirstRun.Num());
	if (SecondRun.Num() == FirstRun.Num())
	{
		for (int32 Idx = 0; Idx < FirstRun.Num(); ++Idx)
		{
			TestEqual(TEXT("Deterministic vehicle lane matches across restarts"), SecondRun[Idx].Key, FirstRun[Idx].Key);
			TestEqual(TEXT("Deterministic vehicle cruise speed matches across restarts"), SecondRun[Idx].Value, FirstRun[Idx].Value);
		}
	}
	Fixture.Traffic->StopManagedSimulation(true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimManagedSignalAllowsDraftPublishTest,
	"TrafficSim.SignalPerceptionP0.ManagedSignalPlanAllowsRoadDraftPublish",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimManagedSignalAllowsDraftPublishTest::RunTest(const FString& Parameters)
{
	FManagedBootstrapTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	FZoneGraphTagFilter EmptyFilter;
	const int32 Activated = Fixture.Lights->EnsureAllIntersectionsSignalPlansActive(EmptyFilter);
	TestTrue(TEXT("EnsureAllIntersectionsSignalPlansActive activates intersection zone"), Activated >= 1);
	TestFalse(TEXT("Managed ActiveSignalPlans are rebindable and not treated as legacy blockers"),
		Fixture.Lights->HasLegacyUnrebindableSignalBindings());

	TestTrue(TEXT("Enter draft editing succeeds without AMassSpawner"),
		Fixture.EditControl->RequestEnterDraftEditing());
	Fixture.Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd).Broadcast(0.016f);
	TestEqual(TEXT("Edit control enters DraftEditing"), Fixture.EditControl->Phase, ERoadTrafficEditPhase::DraftEditing);

	FString PublishError;
	TestTrue(TEXT("CanPublishDraft allows publishing when only managed SignalPlan is active"),
		Fixture.EditControl->CanPublishDraft(Fixture.Data, PublishError));

	Fixture.Lights->CrossPhaseLaneInfor.Add(TEXT("LegacyPhase"), FPhaseLanes());
	TestFalse(TEXT("CanPublishDraft still blocks legacy CrossPhaseLaneInfor bindings"),
		Fixture.EditControl->CanPublishDraft(Fixture.Data, PublishError));
	Fixture.Lights->CrossPhaseLaneInfor.Remove(TEXT("LegacyPhase"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimFollowingNoPenetrationTest,
	"TrafficSim.SignalPerceptionP0.FollowingVehicleNeverPenetratesStoppedLeader",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimFollowingNoPenetrationTest::RunTest(const FString& Parameters)
{
	constexpr float LocalKmhToCmPerSec = 100000.0f / 3600.0f;
	const float DeltaTime = 1.0f / 60.0f;

	auto RunShortApproach = [this, LocalKmhToCmPerSec, DeltaTime](const float InitSpeedKmh, const float VehLenCm, const float InitGapCm, const TCHAR* Label)
	{
		FSpeedControlEvalInput Input;
		Input.DeltaTime = DeltaTime;
		Input.CurrentSpeedKmh = InitSpeedKmh;
		Input.CruiseSpeedKmh = InitSpeedKmh;
		Input.MaxSpeedKmh = 60.0f;
		Input.VehicleLengthCm = VehLenCm;
		Input.LeftDistanceCm = 4000.0f;
		Input.NextLaneSignal = ELaneSignalState::Green;
		Input.bHasRealFront = true;
		Input.RealFrontGapCm = InitGapCm;
		Input.RealFrontSpeedKmh = 0.0f;
		Input.bRealFrontWaitingForSignal = true;

		float MinObservedGapCm = Input.RealFrontGapCm;
		for (int32 Step = 0; Step < 300; ++Step)
		{
			const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(Input);
			Input.RealFrontGapCm -= Out.NewSpeedKmh * LocalKmhToCmPerSec * DeltaTime;
			MinObservedGapCm = FMath::Min(MinObservedGapCm, Input.RealFrontGapCm);
			Input.CurrentSpeedKmh = Out.NewSpeedKmh;
			Input.CurrentSignalWaitTime = Out.NewSignalWaitTime;
			Input.CurrentFreezeTime = Out.NewFreezeTime;
		}

		TestTrue(FString::Printf(TEXT("%s never penetrates stopped leader (MinGap=%.1f >= 115)"), Label, MinObservedGapCm), MinObservedGapCm >= 115.0f);
		TestTrue(FString::Printf(TEXT("%s stops behind leader (Speed=%.2f)"), Label, Input.CurrentSpeedKmh), Input.CurrentSpeedKmh < 0.5f);
		TestTrue(FString::Printf(TEXT("%s counts wait as SignalWaitTime instead of FreezeTime"), Label), Input.CurrentSignalWaitTime > 0.5f && Input.CurrentFreezeTime == 0.0f);
	};

	RunShortApproach(50.0f, 420.0f, 600.0f, TEXT("Sedan50KmhAt6m"));
	RunShortApproach(45.0f, 1150.0f, 600.0f, TEXT("Bus45KmhAt6m"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimManagedSpawnClearanceTest,
	"TrafficSim.SignalPerceptionP0.ManagedSpawnRespectsVehicleLengthClearance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimManagedSpawnClearanceTest::RunTest(const FString& Parameters)
{
	FManagedBootstrapTestFixture Fixture;
	if (!Fixture.Initialize(*this, 5000.0f))
	{
		return false;
	}

	// 配置 1150cm 长车型（如大巴），MinSpawnClearanceCm = 750cm
	UMassEntityConfigAsset* BusAsset = Fixture.MakeVehicleAsset(*this, 1150.0f);
	if (!TestNotNull(TEXT("Bus EntityConfigAsset created"), BusAsset))
	{
		return false;
	}

	UTrafficSimulationConfig* SimConfig = NewObject<UTrafficSimulationConfig>(GetTransientPackage());
	FMassSpawnedEntityType TypeEntry;
	TypeEntry.EntityConfig = BusAsset;
	TypeEntry.Proportion = 1.0f;
	SimConfig->VehicleTypes.Add(TypeEntry);
	SimConfig->ConnectorTag = FZoneGraphTag(1);
	SimConfig->IntersectionTagFilter.AnyTags = FZoneGraphTagMask(FZoneGraphTag(1));
	SimConfig->MinSpawnClearanceCm = 750.0f;
	SimConfig->SpawnIntervalSeconds = 1.0f;
	SimConfig->MaxActiveVehicles = 10;
	SimConfig->bSpawnInitialWaveOnStart = false;

	FString Error;
	if (!TestTrue(TEXT("InitializeSimulationRuntime succeeds"), Fixture.Traffic->InitializeSimulationRuntime(SimConfig, Error))
		|| !TestTrue(TEXT("StartManagedSimulation succeeds without initial wave"), Fixture.Traffic->StartManagedSimulation(Error)))
	{
		return false;
	}

	// 找到第一条外围入口车道（假设 4 条之一），手工放置一辆阻塞在发车净空区内的停驻大巴
	int32 TestLaneIdx = INDEX_NONE;
	for (int32 Idx = 0; Idx < Fixture.Data->GetStorage().Lanes.Num(); ++Idx)
	{
		const FZoneLaneData& Lane = Fixture.Data->GetStorage().Lanes[Idx];
		if (Lane.ZoneIndex == 1)
		{
			bool bHasIncoming = false;
			for (int32 L = Lane.LinksBegin; L < Lane.LinksEnd; ++L)
			{
				if (Fixture.Data->GetStorage().LaneLinks[L].Type == EZoneLaneLinkType::Incoming)
				{
					bHasIncoming = true;
					break;
				}
			}
			if (!bHasIncoming)
			{
				TestLaneIdx = Idx;
				break;
			}
		}
	}
	if (!TestTrue(TEXT("Found perimeter incoming lane for clearance test"), TestLaneIdx != INDEX_NONE))
	{
		return false;
	}

	FManagedVehicleSpawnSpec LeaderSpec;
	LeaderSpec.LaneIndex = TestLaneIdx;
	LeaderSpec.DistanceAlongLane = 1800.0f; // 车尾在 1800-575=1225，新车(625+575=1200)净空仅 25cm < 750cm
	LeaderSpec.InitialSpeedRatio = 0.0f;
	LeaderSpec.VehID = TEXT("LeaderBus");
	TArray<FMassEntityHandle> LeaderHandles;
	TestTrue(TEXT("Spawn stopped leader bus near entrance"), Fixture.Traffic->SpawnVehiclesBatch({ LeaderSpec }, &LeaderHandles));
	TestEqual(TEXT("Leader handle returned"), LeaderHandles.Num(), 1);

	FMassEntityManager& EM = Fixture.Entities->GetMutableEntityManager();
	auto SyncLaneMapAndCount = [&Fixture, &EM, TestLaneIdx](int32& OutCount, float& OutNewestSpeedKmh)
	{
		OutCount = 0;
		OutNewestSpeedKmh = -1.0f;
		Fixture.Traffic->InitializeLaneToEntitiesMap();
		FMassEntityQuery Query;
		Query.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
		FMassExecutionContext Context(EM, 0.0f, false);
		Query.ForEachEntityChunk(EM, Context, [&Fixture, TestLaneIdx, &OutCount, &OutNewestSpeedKmh](FMassExecutionContext& Chunk)
		{
			const TConstArrayView<FMassVehicleMovementFragment> Frags = Chunk.GetFragmentView<FMassVehicleMovementFragment>();
			for (int32 i = 0; i < Chunk.GetNumEntities(); ++i)
			{
				Fixture.Traffic->CollectLaneVehicles(Chunk.GetEntity(i), Frags[i]);
				if (Frags[i].LaneLocation.LaneHandle.Index == TestLaneIdx)
				{
					++OutCount;
					if (Frags[i].VehID != TEXT("LeaderBus"))
					{
						OutNewestSpeedKmh = Frags[i].Speed;
					}
				}
			}
		});
	};

	int32 LaneVehCount = 0;
	float NewestSpeed = -1.0f;
	SyncLaneMapAndCount(LaneVehCount, NewestSpeed);
	TestEqual(TEXT("Only leader bus is in test lane initially"), LaneVehCount, 1);

	// 在净空不足时触发 TickManagedSpawning：其他无阻塞的 3 条入口可以正常发车，但 TestLaneIdx 严禁叠车
	Fixture.Traffic->TickManagedSpawning(5.0f, EM);
	SyncLaneMapAndCount(LaneVehCount, NewestSpeed);
	TestEqual(TEXT("Blocked entrance lane refuses spawning overlapping vehicle"), LaneVehCount, 1);

	// 把前车挪到 2700cm（车尾 2700-575=2125cm，与新车车头 1200cm 净距 925cm >= 750cm）并停驻
	FMassVehicleMovementFragment& LeaderFrag = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(LeaderHandles[0]);
	LeaderFrag.LaneLocation.DistanceAlongLane = 2700.0f;
	LeaderFrag.DistanceAlongLane = 2700.0f;
	LeaderFrag.Speed = 0.0f;
	SyncLaneMapAndCount(LaneVehCount, NewestSpeed);

	Fixture.Traffic->TickManagedSpawning(5.0f, EM);
	SyncLaneMapAndCount(LaneVehCount, NewestSpeed);
	TestEqual(TEXT("Cleared entrance lane allows spawning second bus"), LaneVehCount, 2);
	TestTrue(FString::Printf(TEXT("Second bus clamps initial speed to safe stopping speed (Speed=%.2f)"), NewestSpeed),
		NewestSpeed >= 0.0f && NewestSpeed <= 25.0f);

	Fixture.Traffic->StopManagedSimulation(true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictTableAndOBBTest,
	"TrafficSim.SignalPerceptionP0.IntersectionConflictTableAndOBB",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictTableAndOBBTest::RunTest(const FString& Parameters)
{
	FZoneGraphStorage Storage;
	FZoneData& IntersectionZone = Storage.Zones.AddDefaulted_GetRef();
	IntersectionZone.LanesBegin = 0;
	IntersectionZone.LanesEnd = 2;

	// Lane 0: X 轴 -1000 -> +1000（直行），Lane 1: Y 轴 -1000 -> +1000（交叉）
	AddSimpleTestLane(Storage, 0, FVector(-1000.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), 0, 2);
	AddSimpleTestLane(Storage, 0, FVector(0.0, -1000.0, 0.0), FVector(0.0, 1000.0, 0.0), 1, 3);
	Storage.Lanes[0].TurnType = FZoneLaneSlotType::Straight;
	Storage.Lanes[1].TurnType = FZoneLaneSlotType::LeftTurn;

	TArray<FZoneShapeSnapshot> FakePolygonSnap;
	FZoneShapeSnapshot& Poly = FakePolygonSnap.AddDefaulted_GetRef();
	Poly.ShapeType = FZoneShapeType::Polygon;
	Poly.ZoneIndex = 0;

	TArray<FIntersectionConflictPair> Conflicts;
	TMap<int32, TArray<int32>> LaneMap;
	const int32 Count = FIntersectionConflictSolver::BuildConflictTable(Storage, Conflicts, LaneMap, &FakePolygonSnap);

	TestEqual(TEXT("Cross lanes produce 1 intersection conflict pair"), Count, 1);
	if (Count == 1)
	{
		TestTrue(TEXT("Intersection DistOnA is near 1000cm midpoint"), FMath::IsNearlyEqual(Conflicts[0].DistOnA, 1000.0f, 5.0f));
		TestTrue(TEXT("Intersection DistOnB is near 1000cm midpoint"), FMath::IsNearlyEqual(Conflicts[0].DistOnB, 1000.0f, 5.0f));
		TestEqual(TEXT("Straight priority = 3"), Conflicts[0].PriorityA, 3);
		TestEqual(TEXT("LeftTurn priority = 1"), Conflicts[0].PriorityB, 1);
	}

	// 2D OBB 碰撞检测验证
	TestTrue(TEXT("Perpendicular intersecting cars overlap in 2D OBB"),
		FIntersectionConflictSolver::Check2DOBBOverlap(
			FVector(0.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0), 210.0f, 95.0f,
			FVector(120.0, 60.0, 0.0), FVector(0.0, 1.0, 0.0), 210.0f, 95.0f, -10.0f));
	TestFalse(TEXT("Separated perpendicular cars do not overlap in 2D OBB"),
		FIntersectionConflictSolver::Check2DOBBOverlap(
			FVector(0.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0), 210.0f, 95.0f,
			FVector(0.0, 450.0, 0.0), FVector(0.0, 1.0, 0.0), 210.0f, 95.0f, -10.0f));

	// 礼让概率确定性验证
	TestTrue(TEXT("YieldProbability 1.0 always yields"),
		FIntersectionConflictSolver::ShouldVehicleYieldDeterministic(1337, 1, 2, 0, 1.0f));
	TestFalse(TEXT("YieldProbability 0.0 never yields"),
		FIntersectionConflictSolver::ShouldVehicleYieldDeterministic(1337, 1, 2, 0, 0.0f));
	const bool R1 = FIntersectionConflictSolver::ShouldVehicleYieldDeterministic(1337, 10, 20, 3, 0.5f);
	const bool R2 = FIntersectionConflictSolver::ShouldVehicleYieldDeterministic(1337, 10, 20, 3, 0.5f);
	TestEqual(TEXT("Deterministic hash gives identical decision across calls"), R1, R2);

	// 同入口边不同槽位交叉应进入冲突表；同入口边同源槽位分流应跳过冲突表（交由分流跟驰走廊处理）
	{
		FZoneGraphStorage SameEntryStorage;
		FZoneData& Zone = SameEntryStorage.Zones.AddDefaulted_GetRef();
		Zone.LanesBegin = 0;
		Zone.LanesEnd = 3;

		// Lane 0 (Entry=0, Slot=0) 与 Lane 1 (Entry=0, Slot=1) 交于原点
		AddSimpleTestLane(SameEntryStorage, 0, FVector(-1000.0, 200.0, 0.0), FVector(1000.0, -200.0, 0.0), 0, 2);
		SameEntryStorage.Lanes[0].SourceSlotIndex = 0;
		SameEntryStorage.Lanes[0].TurnType = FZoneLaneSlotType::Straight;

		AddSimpleTestLane(SameEntryStorage, 0, FVector(-1000.0, -200.0, 0.0), FVector(1000.0, 200.0, 0.0), 0, 1);
		SameEntryStorage.Lanes[1].SourceSlotIndex = 1;
		SameEntryStorage.Lanes[1].TurnType = FZoneLaneSlotType::LeftTurn;

		// Lane 2 与 Lane 0 同 Entry=0 且同 Slot=0（分流）
		AddSimpleTestLane(SameEntryStorage, 0, FVector(-1000.0, 200.0, 0.0), FVector(1000.0, 600.0, 0.0), 0, 3);
		SameEntryStorage.Lanes[2].SourceSlotIndex = 0;
		SameEntryStorage.Lanes[2].TurnType = FZoneLaneSlotType::RightTurn;

		TArray<FIntersectionConflictPair> SameEntryConflicts;
		TMap<int32, TArray<int32>> SameEntryLaneMap;
		const int32 SameEntryCount = FIntersectionConflictSolver::BuildConflictTable(SameEntryStorage, SameEntryConflicts, SameEntryLaneMap, &FakePolygonSnap);
		TestEqual(TEXT("Same-entry cross-slot intersection produces 1 conflict and skips same-slot split"), SameEntryCount, 1);
		if (SameEntryCount == 1)
		{
			TestTrue(TEXT("Conflict pair links Slot 0 (Lane 0) and Slot 1 (Lane 1)"),
				(SameEntryConflicts[0].LaneA == 0 && SameEntryConflicts[0].LaneB == 1)
				|| (SameEntryConflicts[0].LaneA == 1 && SameEntryConflicts[0].LaneB == 0));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictYieldTest,
	"TrafficSim.SignalPerceptionP0.ConflictYieldPreventsCollisionWhenYieldIsOne",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictYieldTest::RunTest(const FString& Parameters)
{
	// 直行高优先级车 (Priority=3) 与 左转低优先级车 (Priority=1) 同时距交点 1100cm，左转车开启 100% 礼让
	FIntersectionConflictEvalInput StraightInput;
	StraightInput.ConflictId = 0;
	StraightInput.SelfLaneIndex = 0;
	StraightInput.OtherLaneIndex = 1;
	StraightInput.SelfSerial = 1;
	StraightInput.OtherSerial = 2;
	StraightInput.SelfPriority = 3;
	StraightInput.OtherPriority = 1;
	StraightInput.SelfDistToConflictCm = 1100.0f;
	StraightInput.OtherDistToConflictCm = 1100.0f;
	StraightInput.SelfSpeedCmPerSec = 1100.0f;
	StraightInput.OtherSpeedCmPerSec = 1100.0f;
	StraightInput.SelfYieldProbability = 1.0f;

	const FIntersectionConflictEvalResult StraightOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(StraightInput);
	TestFalse(TEXT("Higher priority straight vehicle does not yield to left-turn"), StraightOut.bShouldYield);

	FIntersectionConflictEvalInput LeftTurnInput = StraightInput;
	LeftTurnInput.SelfLaneIndex = 1;
	LeftTurnInput.OtherLaneIndex = 0;
	LeftTurnInput.SelfSerial = 2;
	LeftTurnInput.OtherSerial = 1;
	LeftTurnInput.SelfPriority = 1;
	LeftTurnInput.OtherPriority = 3;

	const FIntersectionConflictEvalResult LeftTurnOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(LeftTurnInput);
	TestTrue(TEXT("Lower priority left-turn yields when YieldProbability is 1.0"), LeftTurnOut.bShouldYield);
	TestTrue(TEXT("Yield virtual stop gap stays safely ahead of conflict point"), LeftTurnOut.VirtualStopGapCm > 100.0f && LeftTurnOut.VirtualStopGapCm < 1100.0f);

	// 推进左转车 180 步，确认在交点前停稳且不触发死锁 FreezeTime
	FSpeedControlEvalInput SpeedIn;
	SpeedIn.DeltaTime = 1.0f / 60.0f;
	SpeedIn.CurrentSpeedKmh = 40.0f;
	SpeedIn.CruiseSpeedKmh = 40.0f;
	SpeedIn.MaxSpeedKmh = 60.0f;
	SpeedIn.VehicleLengthCm = 400.0f;
	SpeedIn.LeftDistanceCm = 2000.0f;
	SpeedIn.NextLaneSignal = ELaneSignalState::Green;
	SpeedIn.bHasConflictYield = true;
	SpeedIn.ConflictYieldGapCm = LeftTurnOut.VirtualStopGapCm;

	constexpr float LocalKmhToCmPerSec = 100000.0f / 3600.0f;
	for (int32 Step = 0; Step < 180; ++Step)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(SpeedIn);
		SpeedIn.ConflictYieldGapCm -= Out.NewSpeedKmh * LocalKmhToCmPerSec * SpeedIn.DeltaTime;
		SpeedIn.CurrentSpeedKmh = Out.NewSpeedKmh;
		SpeedIn.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		SpeedIn.CurrentFreezeTime = Out.NewFreezeTime;
	}
	TestTrue(TEXT("Yielding vehicle stops cleanly before conflict point"), SpeedIn.CurrentSpeedKmh < 0.5f && SpeedIn.ConflictYieldGapCm >= 0.0f);
	TestEqual(TEXT("Yielding wait does not accumulate FreezeTime"), SpeedIn.CurrentFreezeTime, 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictCollisionTriggerTest,
	"TrafficSim.SignalPerceptionP0.ConflictAggressiveVehiclesTriggerOBBCollision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictCollisionTriggerTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient game world created"), World))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};

	AZoneGraphData* Data = World->SpawnActor<AZoneGraphData>();
	UTrafficSimSubsystem* Traffic = World->GetSubsystem<UTrafficSimSubsystem>();
	UTrafficLightSubsystem* Lights = World->GetSubsystem<UTrafficLightSubsystem>();
	UMassEntitySubsystem* Entities = World->GetSubsystem<UMassEntitySubsystem>();
	if (!TestNotNull(TEXT("Data created"), Data)
		|| !TestNotNull(TEXT("TrafficSim created"), Traffic)
		|| !TestNotNull(TEXT("Lights created"), Lights)
		|| !TestNotNull(TEXT("Entities created"), Entities))
	{
		return false;
	}

	// 手工写入两条在原点垂直相交的路口内转向路径（Zone 0 为 Polygon 快照）
	FZoneGraphStorage& Storage = Data->GetStorageMutable();
	FZoneData& IntersectionZone = Storage.Zones.AddDefaulted_GetRef();
	IntersectionZone.LanesBegin = 0;
	IntersectionZone.LanesEnd = 2;
	AddSimpleTestLane(Storage, 0, FVector(-1000.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), 0, 2);
	AddSimpleTestLane(Storage, 0, FVector(0.0, -1000.0, 0.0), FVector(0.0, 1000.0, 0.0), 1, 3);
	Storage.Lanes[0].TurnType = FZoneLaneSlotType::Straight;
	Storage.Lanes[1].TurnType = FZoneLaneSlotType::Straight;

	FZoneShapeSnapshot& PolySnap = Data->GetShapeSnapshotsMutable().AddDefaulted_GetRef();
	PolySnap.ShapeType = FZoneShapeType::Polygon;
	PolySnap.ZoneIndex = 0;

	Traffic->ZoneGraphData = Data;
	Traffic->ZoneGraphStorage = &Data->GetStorage();
	Traffic->World = World;
	Traffic->InitializeLaneToEntitiesMap();
	const int32 ConflictCount = Traffic->RebuildIntersectionConflictTable();
	TestEqual(TEXT("Conflict table built 1 pair"), ConflictCount, 1);

	UMassEntityConfigAsset* VehAsset = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
	UMassAssortedFragmentsTrait* Trait = NewObject<UMassAssortedFragmentsTrait>(VehAsset);
	const FArrayProperty* Prop = FindFProperty<FArrayProperty>(UMassAssortedFragmentsTrait::StaticClass(), TEXT("Fragments"));
	TArray<FInstancedStruct>* Fragments = Prop->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(Trait);
	Fragments->Add(FInstancedStruct::Make<FTransformFragment>());
	Fragments->Add(FInstancedStruct::Make<FMassVehicleMovementFragment>());
	VehAsset->GetMutableConfig().AddTrait(*Trait);

	UTrafficSimulationConfig* SimConfig = NewObject<UTrafficSimulationConfig>(GetTransientPackage());
	FMassSpawnedEntityType TypeEntry;
	TypeEntry.EntityConfig = VehAsset;
	TypeEntry.Proportion = 1.0f;
	SimConfig->VehicleTypes.Add(TypeEntry);
	SimConfig->bAutoCalibrateVehicleLengthFromMeshBounds = false;
	SimConfig->bEnableIntersectionCollisionDetection = true;
	SimConfig->CollisionDetectionMode = ETrafficCollisionDetectionMode::AlwaysInIntersections;

	FString InitErr;
	TestTrue(TEXT("InitializeSimulationRuntime succeeds"), Traffic->InitializeSimulationRuntime(SimConfig, InitErr));

	// 在交点 (0,0) 重叠位置直接生成两辆交叉行驶的激进车（YieldProb=0）
	FManagedVehicleSpawnSpec SpecA;
	SpecA.LaneIndex = 0;
	SpecA.DistanceAlongLane = 980.0f;
	SpecA.OverrideCruiseSpeed = 40.0f;
	SpecA.InitialSpeedRatio = 1.0f;
	SpecA.ConflictYieldProbability = 0.0f;
	SpecA.VehID = TEXT("CarA");

	FManagedVehicleSpawnSpec SpecB;
	SpecB.LaneIndex = 1;
	SpecB.DistanceAlongLane = 990.0f;
	SpecB.OverrideCruiseSpeed = 40.0f;
	SpecB.InitialSpeedRatio = 1.0f;
	SpecB.ConflictYieldProbability = 0.0f;
	SpecB.VehID = TEXT("CarB");

	TArray<FMassEntityHandle> SpawnedHandles;
	TestTrue(TEXT("Spawn two intersecting cars"), Traffic->SpawnVehiclesBatch({ SpecA, SpecB }, &SpawnedHandles));
	TestEqual(TEXT("Two handles returned"), SpawnedHandles.Num(), 2);

	int32 EventReceivedCount = 0;
	FMassEntityManager& EM = Entities->GetMutableEntityManager();

	UCollectLaneVehiclesProcessor* CollectProc = NewObject<UCollectLaneVehiclesProcessor>(World);
	CollectProc->Initialize(*World);
	USpeedControlProcessor* SpeedProc = NewObject<USpeedControlProcessor>(World);
	SpeedProc->Initialize(*World);

	FMassProcessingContext ProcContext(EM, 1.0f / 60.0f);
	UE::Mass::Executor::Run(*CollectProc, ProcContext);
	UE::Mass::Executor::Run(*SpeedProc, ProcContext);

	const FMassVehicleMovementFragment& FragA = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(SpawnedHandles[0]);
	const FMassVehicleMovementFragment& FragB = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(SpawnedHandles[1]);
	TestTrue(TEXT("CarA marked collided"), FragA.bHasCollided);
	TestTrue(TEXT("CarB marked collided"), FragB.bHasCollided);
	TestEqual(TEXT("CarA stops immediately"), FragA.Speed, 0.0f);
	TestEqual(TEXT("CarB stops immediately"), FragB.Speed, 0.0f);
	TestEqual(TEXT("TrafficSim recorded exactly 1 collision event"), Traffic->GetRecordedCollisionCount(), 1);
	if (Traffic->RecordedCollisions.Num() == 1)
	{
		EventReceivedCount = 1;
		TestEqual(TEXT("Collision zone index matches"), Traffic->RecordedCollisions[0].ZoneIndex, 0);
	}
	TestEqual(TEXT("Collision event payload populated"), EventReceivedCount, 1);

	Traffic->StopManagedSimulation(true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimProceduralYellowLampTest,
	"TrafficSim.SignalPerceptionP0.ProceduralSignalHeadReflectsYellowClearance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimProceduralYellowLampTest::RunTest(const FString& Parameters)
{
	UTrafficLightSubsystem* LightSub = NewObject<UTrafficLightSubsystem>();
	if (!TestNotNull(TEXT("TrafficLightSubsystem created"), LightSub))
	{
		return false;
	}

	FZoneGraphStorage Storage;
	FZoneData& RoadZone = Storage.Zones.AddDefaulted_GetRef();
	RoadZone.LanesBegin = 0;
	RoadZone.LanesEnd = 1;
	FZoneData& IntZone = Storage.Zones.AddDefaulted_GetRef();
	IntZone.LanesBegin = 1;
	IntZone.LanesEnd = 3;

	AddSimpleTestLane(Storage, 0, FVector(-2000.0, 0.0, 0.0), FVector(0.0, 0.0, 0.0), 0, 1);
	AddSimpleTestLane(Storage, 1, FVector(0.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), 0, 2);
	AddSimpleTestLane(Storage, 1, FVector(500.0, -500.0, 0.0), FVector(500.0, 500.0, 0.0), 1, 3);

	FIntersectionData& IntData = LightSub->IntersectionDatas.Add(1);
	FSide Side0;
	Side0.EntryIndex.Add(0);
	Side0.Lanes.Add(1);
	Side0.TurnTypeToLanes.Add(ETurnType::Straight, 1);
	FSide Side1;
	Side1.EntryIndex.Add(1);
	Side1.Lanes.Add(2);
	Side1.TurnTypeToLanes.Add(ETurnType::Straight, 2);
	IntData.Sides.Add(Side0);
	IntData.Sides.Add(Side1);
	IntData.OpenLanes.Add(1, false);
	IntData.OpenLanes.Add(2, false);

	LightSub->SetZoneGraphStorageForTesting(&Storage);
	LightSub->RebuildSignalSnapshotTable(&Storage);

	FCNRoadFacilityISMSet EmptySet;
	TArray<FProceduralSignalHeadBinding> Bindings;
	FProceduralSignalHeadBinding& B0 = Bindings.AddDefaulted_GetRef();
	B0.IntersectionZoneIndex = 1;
	B0.EntryId = 0;
	B0.SignalTurnType = ETurnType::Straight;
	FProceduralSignalHeadBinding& B1 = Bindings.AddDefaulted_GetRef();
	B1.IntersectionZoneIndex = 1;
	B1.EntryId = 1;
	B1.SignalTurnType = ETurnType::Straight;

	LightSub->SetPhaseLanesOpenedWithState(1, { 1 }, false);
	FCNRoadFacilityAssembler::SyncTrafficLightVisualStates(LightSub, EmptySet, Bindings);
	TestEqual(TEXT("Green state syncs side 0 straight lamp to GreenStraightArrow"),
		Bindings[0].CurrentVisualState, EProceduralSignalVisualState::GreenStraightArrow);
	TestEqual(TEXT("Red state syncs side 1 straight lamp to RedStraightArrow"),
		Bindings[1].CurrentVisualState, EProceduralSignalVisualState::RedStraightArrow);

	LightSub->SetPhaseLanesOpenedWithState(1, {}, true);
	FCNRoadFacilityAssembler::SyncTrafficLightVisualStates(LightSub, EmptySet, Bindings);
	TestEqual(TEXT("Yellow clearance syncs side 0 lamp to YellowFull"),
		Bindings[0].CurrentVisualState, EProceduralSignalVisualState::YellowFull);
	TestEqual(TEXT("Yellow clearance syncs side 1 lamp to YellowFull"),
		Bindings[1].CurrentVisualState, EProceduralSignalVisualState::YellowFull);

	float R = 0.f, Y = 0.f, G = 0.f;
	FCNRoadFacilityAssembler::EncodeSignalHeadLensMask(EProceduralSignalVisualState::RedStraightArrow, R, Y, G);
	TestTrue(TEXT("Red encodes (1,0,0)"), R == 1.f && Y == 0.f && G == 0.f);
	FCNRoadFacilityAssembler::EncodeSignalHeadLensMask(EProceduralSignalVisualState::YellowFull, R, Y, G);
	TestTrue(TEXT("Yellow encodes (0,1,0)"), R == 0.f && Y == 1.f && G == 0.f);
	FCNRoadFacilityAssembler::EncodeSignalHeadLensMask(EProceduralSignalVisualState::GreenLeftArrow, R, Y, G);
	TestTrue(TEXT("Green encodes (0,0,1)"), R == 0.f && Y == 0.f && G == 1.f);
	FCNRoadFacilityAssembler::EncodeSignalHeadLensMask(EProceduralSignalVisualState::Off, R, Y, G);
	TestTrue(TEXT("Off encodes (0,0,0)"), R == 0.f && Y == 0.f && G == 0.f);
	return true;
}

#endif
