#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "SpawnPointGenerator.h"
#include "SpeedControlProcessor.h"
#include "TrafficLightGenerator.h"
#include "TrafficLightSubsystem.h"
#include "VehiclePointsGenerator.h"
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
	constexpr float KmhToCmPerSec = 100000.0f / 3600.0f;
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
		Input.LeftDistanceCm -= Out.NewSpeedKmh * KmhToCmPerSec * DeltaTime;
		Input.RealFrontGapCm += (Input.RealFrontSpeedKmh - Out.NewSpeedKmh) * KmhToCmPerSec * DeltaTime;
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
	constexpr float KmhToCmPerSec = 100000.0f / 3600.0f;

	auto RunApproach = [KmhToCmPerSec](const float DeltaTime, const int32 Steps, float& OutLeftDist, float& OutSpeed)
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
			Input.LeftDistanceCm -= Out.NewSpeedKmh * KmhToCmPerSec * DeltaTime;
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

#endif
