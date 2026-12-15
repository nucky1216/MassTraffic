#include "Misc/AutomationTest.h"
#include "IntersectionConflictSolver.h"
#include "IntersectionConflictTypes.h"
#include "SpeedControlProcessor.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	void AddConflictTestLane(
		FZoneGraphStorage& Storage,
		const int32 ZoneIndex,
		const TArray<FVector>& Points,
		const uint8 StartEntryId,
		const uint8 EndEntryId,
		const FZoneLaneSlotType TurnType)
	{
		check(Points.Num() >= 2);
		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.ZoneIndex = ZoneIndex;
		Lane.StartEntryId = StartEntryId;
		Lane.EndEntryId = EndEntryId;
		Lane.TurnType = TurnType;
		Lane.PointsBegin = Storage.LanePoints.Num();

		float RunningDist = 0.0f;
		for (int32 i = 0; i < Points.Num(); ++i)
		{
			if (i > 0)
			{
				RunningDist += static_cast<float>(FVector::Dist(Points[i - 1], Points[i]));
			}
			const FVector Tangent = (i + 1 < Points.Num())
				? (Points[i + 1] - Points[i]).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector)
				: (Points[i] - Points[i - 1]).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
			Storage.LanePoints.Add(Points[i]);
			Storage.LaneUpVectors.Add(FVector::UpVector);
			Storage.LaneTangentVectors.Add(Tangent);
			Storage.LanePointProgressions.Add(RunningDist);
		}
		Lane.PointsEnd = Storage.LanePoints.Num();
	}

	const FIntersectionConflictPair* FindConflictPairBetween(
		const TArray<FIntersectionConflictPair>& Conflicts,
		const int32 LaneX,
		const int32 LaneY)
	{
		for (const FIntersectionConflictPair& Pair : Conflicts)
		{
			if ((Pair.LaneA == LaneX && Pair.LaneB == LaneY)
				|| (Pair.LaneA == LaneY && Pair.LaneB == LaneX))
			{
				return &Pair;
			}
		}
		return nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictNoMutualYieldTest,
	"TrafficSim.Conflict.NoMutualYieldInOverlapZone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictNoMutualYieldTest::RunTest(const FString& Parameters)
{
	const float Distances[] = { 240.0f, 270.0f, 300.0f, 340.0f, 380.0f, 440.0f };

	for (const float DistA : Distances)
	{
		for (const float DistB : Distances)
		{
			FIntersectionConflictEvalInput InAB;
			InAB.ConflictId = 1;
			InAB.SelfLaneIndex = 10;
			InAB.OtherLaneIndex = 20;
			InAB.SelfSerial = 101;
			InAB.OtherSerial = 202;
			InAB.SelfPriority = 3;
			InAB.OtherPriority = 3;
			InAB.SelfDistToConflictCm = DistA;
			InAB.OtherDistToConflictCm = DistB;
			InAB.SelfSpeedCmPerSec = 1100.0f;
			InAB.OtherSpeedCmPerSec = 1100.0f;
			InAB.SelfHalfLengthCm = 200.0f;
			InAB.OtherHalfLengthCm = 200.0f;
			InAB.SelfYieldProbability = 1.0f;
			InAB.Severity = EIntersectionConflictSeverity::PermissiveYield;

			FIntersectionConflictEvalInput InBA = InAB;
			InBA.SelfLaneIndex = InAB.OtherLaneIndex;
			InBA.OtherLaneIndex = InAB.SelfLaneIndex;
			InBA.SelfSerial = InAB.OtherSerial;
			InBA.OtherSerial = InAB.SelfSerial;
			InBA.SelfPriority = InAB.OtherPriority;
			InBA.OtherPriority = InAB.SelfPriority;
			InBA.SelfDistToConflictCm = DistB;
			InBA.OtherDistToConflictCm = DistA;

			const FIntersectionConflictEvalResult OutAB = FIntersectionConflictSolver::EvaluateSingleConflictYield(InAB);
			const FIntersectionConflictEvalResult OutBA = FIntersectionConflictSolver::EvaluateSingleConflictYield(InBA);

			TestFalse(
				FString::Printf(TEXT("No mutual yield at DistA=%.0f, DistB=%.0f"), DistA, DistB),
				OutAB.bShouldYield && OutBA.bShouldYield);
			TestTrue(
				FString::Printf(TEXT("Exactly one side yields at DistA=%.0f, DistB=%.0f"), DistA, DistB),
				OutAB.bShouldYield != OutBA.bShouldYield);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictSeverityAndYieldTest,
	"TrafficSim.Conflict.SevereVsPermissiveClassificationAndYield",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictSeverityAndYieldTest::RunTest(const FString& Parameters)
{
	FZoneGraphStorage Storage;
	FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
	Zone.LanesBegin = 0;
	Zone.LanesEnd = 6;

	// Lane 0: Entry 0 -> Entry 2 直行 (+X)
	AddConflictTestLane(Storage, 0, { FVector(-1000.0, 150.0, 0.0), FVector(1000.0, 150.0, 0.0) }, 0, 2, FZoneLaneSlotType::Straight);
	// Lane 1: Entry 2 -> Entry 3 左转（与 Entry 0 对向）
	AddConflictTestLane(Storage, 0, { FVector(1000.0, -150.0, 0.0), FVector(0.0, -150.0, 0.0), FVector(-150.0, 1000.0, 0.0) }, 2, 3, FZoneLaneSlotType::LeftTurn);
	// Lane 2: Entry 1 -> Entry 3 直行（与 Entry 0 正交）
	AddConflictTestLane(Storage, 0, { FVector(150.0, -1000.0, 0.0), FVector(150.0, 1000.0, 0.0) }, 1, 3, FZoneLaneSlotType::Straight);
	// Lane 3: Entry 1 -> Entry 0 左转（与 Entry 0 非对向）
	AddConflictTestLane(Storage, 0, { FVector(-50.0, -1000.0, 0.0), FVector(-50.0, 0.0, 0.0), FVector(-1000.0, 500.0, 0.0) }, 1, 0, FZoneLaneSlotType::LeftTurn);
	// Lane 4: Entry 3 -> Entry 0 右转（与 Entry 0 非对向）
	AddConflictTestLane(Storage, 0, { FVector(-200.0, 1000.0, 0.0), FVector(-200.0, 0.0, 0.0), FVector(-1000.0, 0.0, 0.0) }, 3, 0, FZoneLaneSlotType::RightTurn);
	// Lane 5: Entry 3 -> Entry 2 与 Lane 0 同出口合流
	AddConflictTestLane(Storage, 0, { FVector(-500.0, 1000.0, 0.0), FVector(1000.0, 150.0, 0.0) }, 3, 2, FZoneLaneSlotType::LeftTurn);

	TArray<FZoneShapeSnapshot> Snaps;
	FZoneShapeSnapshot& Poly = Snaps.AddDefaulted_GetRef();
	Poly.ShapeType = FZoneShapeType::Polygon;
	Poly.ZoneIndex = 0;

	TArray<FIntersectionConflictPair> Conflicts;
	TMap<int32, TArray<int32>> LaneToConflicts;
	FIntersectionConflictSolver::BuildConflictTable(Storage, Conflicts, LaneToConflicts, &Snaps);

	const FIntersectionConflictPair* OppStraightVsLeft = FindConflictPairBetween(Conflicts, 0, 1);
	TestNotNull(TEXT("Opposite Straight vs LeftTurn conflict exists"), OppStraightVsLeft);
	if (OppStraightVsLeft)
	{
		TestTrue(TEXT("Opposite entries flag is true"), OppStraightVsLeft->bOppositeEntries);
		TestEqual(TEXT("Opposite Straight vs LeftTurn is PermissiveYield"),
			OppStraightVsLeft->Severity, EIntersectionConflictSeverity::PermissiveYield);
	}

	const FIntersectionConflictPair* OrthoStraightVsStraight = FindConflictPairBetween(Conflicts, 0, 2);
	TestNotNull(TEXT("Orthogonal Straight vs Straight conflict exists"), OrthoStraightVsStraight);
	if (OrthoStraightVsStraight)
	{
		TestFalse(TEXT("Orthogonal entries flag is false"), OrthoStraightVsStraight->bOppositeEntries);
		TestEqual(TEXT("Orthogonal Straight vs Straight is SevereSignalConflict"),
			OrthoStraightVsStraight->Severity, EIntersectionConflictSeverity::SevereSignalConflict);
	}

	const FIntersectionConflictPair* OrthoStraightVsLeft = FindConflictPairBetween(Conflicts, 0, 3);
	TestNotNull(TEXT("Orthogonal Straight vs LeftTurn conflict exists"), OrthoStraightVsLeft);
	if (OrthoStraightVsLeft)
	{
		TestEqual(TEXT("Orthogonal Straight vs LeftTurn is SevereSignalConflict"),
			OrthoStraightVsLeft->Severity, EIntersectionConflictSeverity::SevereSignalConflict);
	}

	const FIntersectionConflictPair* RightVsStraight = FindConflictPairBetween(Conflicts, 0, 4);
	TestNotNull(TEXT("RightTurn vs Straight conflict exists"), RightVsStraight);
	if (RightVsStraight)
	{
		TestEqual(TEXT("RightTurn vs Straight is PermissiveYield"),
			RightVsStraight->Severity, EIntersectionConflictSeverity::PermissiveYield);
	}

	const FIntersectionConflictPair* MergeSameExit = FindConflictPairBetween(Conflicts, 0, 5);
	TestNotNull(TEXT("Same-exit merge conflict exists"), MergeSameExit);
	if (MergeSameExit)
	{
		TestTrue(TEXT("bIsMergeConflict is true"), MergeSameExit->bIsMergeConflict);
		TestEqual(TEXT("Same-exit merge is PermissiveYield"),
			MergeSameExit->Severity, EIntersectionConflictSeverity::PermissiveYield);
	}

	// 验证严重冲突相位：同绿并发双方均不礼让（暴露真实碰撞）
	FIntersectionConflictEvalInput SevereIn;
	SevereIn.ConflictId = 5;
	SevereIn.SelfLaneIndex = 2;
	SevereIn.OtherLaneIndex = 0;
	SevereIn.SelfSerial = 20;
	SevereIn.OtherSerial = 10;
	SevereIn.SelfPriority = 3;
	SevereIn.OtherPriority = 3;
	SevereIn.SelfDistToConflictCm = 600.0f;
	SevereIn.OtherDistToConflictCm = 500.0f;
	SevereIn.SelfSpeedCmPerSec = 1000.0f;
	SevereIn.OtherSpeedCmPerSec = 1000.0f;
	SevereIn.SelfYieldProbability = 1.0f;
	SevereIn.Severity = EIntersectionConflictSeverity::SevereSignalConflict;
	SevereIn.SevereConflictYieldProbability = 0.0f;
	SevereIn.bSelfInsideIntersection = true;

	const FIntersectionConflictEvalResult SevereSameGreenOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(SevereIn);
	TestFalse(TEXT("SevereSignalConflict does not yield in concurrent phase when SevereYieldProb=0"), SevereSameGreenOut.bShouldYield);

	// 换相位清场保护：对方正在核心区移动且我方还在路口外准备进入，应安全让行等待清场
	FIntersectionConflictEvalInput ClearingIn = SevereIn;
	ClearingIn.bSelfInsideIntersection = false;
	ClearingIn.SelfDistToConflictCm = 800.0f;
	ClearingIn.OtherDistToConflictCm = 120.0f;
	ClearingIn.OtherSpeedCmPerSec = 800.0f;
	const FIntersectionConflictEvalResult ClearingOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(ClearingIn);
	TestTrue(TEXT("Vehicle outside intersection yields to moving clearing vehicle inside core"), ClearingOut.bShouldYield);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictMultiVehicleDeadlockBreakTest,
	"TrafficSim.Conflict.MultiVehicleStationaryDeadlockBreak",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictMultiVehicleDeadlockBreakTest::RunTest(const FString& Parameters)
{
	// 对方停在核心区外（OtherDist=350 > HalfLen+40=240 且 Speed=0）
	FIntersectionConflictEvalInput WinnerInput;
	WinnerInput.ConflictId = 2;
	WinnerInput.SelfLaneIndex = 0;
	WinnerInput.OtherLaneIndex = 1;
	WinnerInput.SelfSerial = 1;
	WinnerInput.OtherSerial = 2;
	WinnerInput.SelfPriority = 3;
	WinnerInput.OtherPriority = 1;
	WinnerInput.SelfDistToConflictCm = 450.0f;
	WinnerInput.OtherDistToConflictCm = 350.0f;
	WinnerInput.SelfSpeedCmPerSec = 800.0f;
	WinnerInput.OtherSpeedCmPerSec = 0.0f;
	WinnerInput.SelfYieldProbability = 1.0f;
	WinnerInput.SelfYieldWaitTimeSec = 0.0f;
	WinnerInput.DeadlockBreakWaitSec = 2.5f;

	const FIntersectionConflictEvalResult WinnerOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(WinnerInput);
	TestFalse(TEXT("Higher-precedence side never waits for stationary opponent outside core"), WinnerOut.bShouldYield);

	// 低优先级侧（模拟三车环锁场景）：初段先短暂让行，等待 >= DeadlockBreakWaitSec 后自动破环释放
	FIntersectionConflictEvalInput LoserInput = WinnerInput;
	LoserInput.SelfLaneIndex = 1;
	LoserInput.OtherLaneIndex = 0;
	LoserInput.SelfSerial = 2;
	LoserInput.OtherSerial = 1;
	LoserInput.SelfPriority = 1;
	LoserInput.OtherPriority = 3;
	LoserInput.SelfYieldWaitTimeSec = 0.5f;

	const FIntersectionConflictEvalResult InitialYieldOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(LoserInput);
	TestTrue(TEXT("Lower-precedence vehicle briefly yields before DeadlockBreakWaitSec"), InitialYieldOut.bShouldYield);

	LoserInput.SelfYieldWaitTimeSec = 2.6f;
	const FIntersectionConflictEvalResult BrokenCycleOut = FIntersectionConflictSolver::EvaluateSingleConflictYield(LoserInput);
	TestFalse(TEXT("Cycle breaks automatically once SelfYieldWaitTimeSec >= DeadlockBreakWaitSec"), BrokenCycleOut.bShouldYield);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimConflictYieldTimeoutFreezeTest,
	"TrafficSim.Conflict.YieldTimeoutTransitionsToFreezeTime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimConflictYieldTimeoutFreezeTest::RunTest(const FString& Parameters)
{
	FSpeedControlEvalInput In;
	In.DeltaTime = 0.1f;
	In.CurrentSpeedKmh = 0.0f;
	In.CruiseSpeedKmh = 40.0f;
	In.MaxSpeedKmh = 60.0f;
	In.VehicleLengthCm = 400.0f;
	In.LeftDistanceCm = 1500.0f;
	In.NextLaneSignal = ELaneSignalState::Green;
	In.bHasConflictYield = true;
	In.ConflictYieldGapCm = 18.0f;
	In.bConflictBlockedByAccident = false;
	In.MaxYieldWaitBeforeFreezeSec = 8.0f;

	// 推进 7.5 秒（75步）：处于正常礼让宽限期内，不累计 FreezeTime
	for (int32 Step = 0; Step < 75; ++Step)
	{
		const FSpeedControlEvalOutput Out = USpeedControlProcessor::EvaluateVehicleSpeedControl(In);
		In.CurrentSpeedKmh = Out.NewSpeedKmh;
		In.CurrentSignalWaitTime = Out.NewSignalWaitTime;
		In.CurrentFreezeTime = Out.NewFreezeTime;
		In.CurrentConflictYieldWaitTime = Out.NewConflictYieldWaitTime;
		In.ConflictYieldGapCm = FMath::Max(1.0f, In.ConflictYieldGapCm - Out.NewSpeedKmh * (100000.0f / 3600.0f) * In.DeltaTime);
	}
	TestEqual(TEXT("Within 8s permissive yield window FreezeTime stays 0"), In.CurrentFreezeTime, 0.0f);
	TestTrue(TEXT("ConflictYieldWaitTime accumulated past 7s"), In.CurrentConflictYieldWaitTime > 7.0f);

	// 再推进 2.0 秒（累计 9.5s > 8.0s）：超时后转入 FreezeTime 累加
	FSpeedControlEvalOutput LastOut;
	for (int32 Step = 0; Step < 20; ++Step)
	{
		LastOut = USpeedControlProcessor::EvaluateVehicleSpeedControl(In);
		In.CurrentSpeedKmh = LastOut.NewSpeedKmh;
		In.CurrentSignalWaitTime = LastOut.NewSignalWaitTime;
		In.CurrentFreezeTime = LastOut.NewFreezeTime;
		In.CurrentConflictYieldWaitTime = LastOut.NewConflictYieldWaitTime;
	}
	TestFalse(TEXT("After 8s yield timeout bWaitingForSignal turns false"), LastOut.bWaitingForSignal);
	TestTrue(TEXT("After 8s yield timeout FreezeTime accumulates (> 0.5s)"), In.CurrentFreezeTime > 0.5f);

	// 事故阻断立即计入 FreezeTime（不享 8s 礼让宽限）
	FSpeedControlEvalInput AccidentIn = In;
	AccidentIn.CurrentSignalWaitTime = 0.0f;
	AccidentIn.CurrentFreezeTime = 0.0f;
	AccidentIn.CurrentConflictYieldWaitTime = 0.0f;
	AccidentIn.bConflictBlockedByAccident = true;
	const FSpeedControlEvalOutput AccidentOut = USpeedControlProcessor::EvaluateVehicleSpeedControl(AccidentIn);
	TestFalse(TEXT("Accident-blocked stop does not count as normal signal wait"), AccidentOut.bWaitingForSignal);
	TestTrue(TEXT("Accident-blocked stop immediately accumulates FreezeTime"), AccidentOut.NewFreezeTime > 0.0f);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
