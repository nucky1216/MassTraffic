#include "Misc/AutomationTest.h"
#include "TrafficSimSubsystem.h"
#include "RoadChannelizationSplitter.h"
#include "HAL/IConsoleManager.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimLaneVehiclesViewTest,
	"TrafficSim.Subsystem.LaneVehiclesViewUsesStoredArray",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimLaneVehiclesViewTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	TArray<FLaneVehicle>& StoredVehicles = Subsystem->LaneToEntitiesMap.Add(7);
	StoredVehicles.AddDefaulted();
	StoredVehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane = 125.0f;

	TConstArrayView<FLaneVehicle> Vehicles;
	Subsystem->GetLaneVehicles(7, Vehicles);
	TestEqual(TEXT("Existing lane returns its vehicle"), Vehicles.Num(), 1);
	TestTrue(TEXT("The view references the stored array"), Vehicles.GetData() == StoredVehicles.GetData());

	StoredVehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane = 250.0f;
	if (Vehicles.Num() == 1)
	{
		TestEqual(TEXT("The view observes the stored vehicle"), Vehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane, 250.0f);
	}

	AddExpectedError(TEXT("Failed to find the lane by index"), EAutomationExpectedErrorFlags::Contains, 1);
	Subsystem->GetLaneVehicles(-1, Vehicles);
	TestEqual(TEXT("A missing lane clears the previous view"), Vehicles.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimMissingCurrentVehicleTest,
	"TrafficSim.Subsystem.MissingCurrentVehicleDoesNotDereference",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimMissingCurrentVehicleTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	const FMassEntityHandle CurrentVehicle(1, 1);
	Subsystem->AdjMergeLanes.FindOrAdd(7).Add(8);
	Subsystem->LaneToEntitiesMap.FindOrAdd(8).AddDefaulted_GetRef().EntityHandle = FMassEntityHandle(2, 1);

	AddExpectedError(TEXT("FindFrontVehicle: Current vehicle not found in lane"), EAutomationExpectedErrorFlags::Contains, 2);
	const FMassVehicleMovementFragment* FrontVehicle = &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment;
	TestFalse(TEXT("A missing current lane is not considered first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A missing current lane clears the front vehicle"), FrontVehicle == nullptr);

	Subsystem->LaneToEntitiesMap.FindOrAdd(7).AddDefaulted_GetRef().EntityHandle = FMassEntityHandle(3, 1);
	FrontVehicle = &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment;
	TestFalse(TEXT("A missing current vehicle is not considered first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A missing current vehicle clears the front vehicle"), FrontVehicle == nullptr);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimFindFrontVehicleTest,
	"TrafficSim.Subsystem.FindFrontVehicleIncludesNearbyMerge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimFindFrontVehicleTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	const FMassEntityHandle CurrentVehicle(1, 1);
	const FMassEntityHandle SameLaneFrontVehicle(2, 1);
	Subsystem->AdjMergeLanes.FindOrAdd(7).Add(8);

	TArray<FLaneVehicle>& CurrentLane = Subsystem->LaneToEntitiesMap.FindOrAdd(7);
	FLaneVehicle& Current = CurrentLane.AddDefaulted_GetRef();
	Current.EntityHandle = CurrentVehicle;
	Current.VehicleMovementFragment.LeftDistance = 400.0f;
	Current.VehicleMovementFragment.LaneLocation.Position = FVector::ZeroVector;
	Current.VehicleMovementFragment.LaneLocation.Direction = FVector::ForwardVector;
	Current.VehicleMovementFragment.LaneLocation.Up = FVector::UpVector;

	FLaneVehicle& SameLaneFront = CurrentLane.AddDefaulted_GetRef();
	SameLaneFront.EntityHandle = SameLaneFrontVehicle;
	SameLaneFront.VehicleMovementFragment.LeftDistance = 200.0f;
	SameLaneFront.VehicleMovementFragment.LaneLocation.Position = FVector(200.0, 0.0, 0.0);
	SameLaneFront.VehicleMovementFragment.LaneLocation.Direction = FVector::ForwardVector;
	SameLaneFront.VehicleMovementFragment.LaneLocation.Up = FVector::UpVector;

	FLaneVehicle& Adjacent = Subsystem->LaneToEntitiesMap.FindOrAdd(8).AddDefaulted_GetRef();
	Adjacent.EntityHandle = FMassEntityHandle(3, 1);
	Adjacent.VehicleMovementFragment.LeftDistance = 300.0f;
	Adjacent.VehicleMovementFragment.LaneLocation.Position = FVector(100.0, 100.0, 0.0);

	FLaneVehicle& NextLaneFront = Subsystem->LaneToEntitiesMap.FindOrAdd(9).AddDefaulted_GetRef();
	NextLaneFront.EntityHandle = FMassEntityHandle(4, 1);
	NextLaneFront.VehicleMovementFragment.LeftDistance = 500.0f;

	const FMassVehicleMovementFragment* FrontVehicle = nullptr;
	TestFalse(TEXT("A current vehicle with a nearby merging front vehicle is not first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("The closest merging vehicle is selected"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment);

	Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment.LaneLocation.Position.Y = 260.0;
	TestFalse(TEXT("A vehicle with a same-lane front vehicle is not first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A merging vehicle outside the lateral threshold is ignored"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(7)[1].VehicleMovementFragment);

	TestTrue(TEXT("The leading current-lane vehicle is first"), Subsystem->FindFrontVehicle(7, 9, SameLaneFrontVehicle, FrontVehicle));
	TestTrue(TEXT("The next-lane vehicle is returned for the leader"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(9)[0].VehicleMovementFragment);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimSplitCorridorTest,
	"TrafficSim.Subsystem.FindFrontVehicleSplittingUnequalLengths",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimSplitCorridorTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();

	// 场景：Lane 5 (入口直道) 分流进入 Lane 10 (直行长分支 2800cm) 与 Lane 11 (右转短分支 1400cm)
	Subsystem->AdjSplitLanes.FindOrAdd(10).AddUnique(11);
	Subsystem->AdjSplitLanes.FindOrAdd(11).AddUnique(10);
	Subsystem->LaneToEntitiesMap.Add(5);
	Subsystem->LaneToEntitiesMap.Add(10);
	Subsystem->LaneToEntitiesMap.Add(11);

	const FMassEntityHandle EntryCarHandle(10, 1);
	const FMassEntityHandle RightRearHandle(11, 1);
	const FMassEntityHandle StraightAheadHandle(12, 1);

	auto MakeCar = [](const FMassEntityHandle Handle, const int32 LaneIdx, const float DistAlong, const float LeftDist, const FVector& Pos, const FVector& Dir)
	{
		FLaneVehicle LV;
		LV.EntityHandle = Handle;
		LV.VehicleMovementFragment.VehicleHandle = Handle;
		LV.VehicleMovementFragment.VehicleLength = 400.0f;
		LV.VehicleMovementFragment.VehicleWidth = 190.0f;
		LV.VehicleMovementFragment.LaneLocation.LaneHandle.Index = LaneIdx;
		LV.VehicleMovementFragment.LaneLocation.DistanceAlongLane = DistAlong;
		LV.VehicleMovementFragment.DistanceAlongLane = DistAlong;
		LV.VehicleMovementFragment.LeftDistance = LeftDist;
		LV.VehicleMovementFragment.LaneLocation.Position = Pos;
		LV.VehicleMovementFragment.LaneLocation.Direction = Dir;
		LV.VehicleMovementFragment.LaneLocation.Up = FVector::UpVector;
		return LV;
	};

	// A. 分流后长短车道：右转后车 (Dist=100, Left=1300) vs 直行前车 (Dist=600, Left=2200)
	Subsystem->LaneToEntitiesMap[11].Add(MakeCar(RightRearHandle, 11, 100.0f, 1300.0f, FVector(100.0, 20.0, 0.0), FVector(1.0, 0.2, 0.0).GetSafeNormal()));
	Subsystem->LaneToEntitiesMap[10].Add(MakeCar(StraightAheadHandle, 10, 600.0f, 2200.0f, FVector(600.0, 0.0, 0.0), FVector::ForwardVector));

	const FMassVehicleMovementFragment* FrontVeh = nullptr;
	TestFalse(TEXT("分流短分支后车(Left更小)不能被误判为队头，必须看到长分支更靠前的车辆"),
		Subsystem->FindFrontVehicle(11, 20, RightRearHandle, FrontVeh));
	TestTrue(TEXT("分流短分支后车准确识别直行长分支前车"),
		FrontVeh && FrontVeh->VehicleHandle == StraightAheadHandle);

	FrontVeh = nullptr;
	TestTrue(TEXT("分流长分支前车(更靠前)不会把短分支后车误判成自己的前车"),
		Subsystem->FindFrontVehicle(10, 21, StraightAheadHandle, FrontVeh));
	TestNull(TEXT("分流长分支前车前方无车"), FrontVeh);

	// B. 转弯甩尾 2D OBB 横向投影：车中心横移 210cm 且偏转 35 度时仍侵入走廊
	const FVector Yaw35Dir(FMath::Cos(FMath::DegreesToRadians(35.0f)), FMath::Sin(FMath::DegreesToRadians(35.0f)), 0.0f);
	Subsystem->LaneToEntitiesMap[10][0] = MakeCar(StraightAheadHandle, 10, 400.0f, 2400.0f, FVector(450.0, 210.0, 0.0), Yaw35Dir);
	// 重新设 RightRear 为正前方朝向便于测试横向 Y 投影
	Subsystem->LaneToEntitiesMap[11][0] = MakeCar(RightRearHandle, 11, 100.0f, 1300.0f, FVector(100.0, 0.0, 0.0), FVector::ForwardVector);
	FrontVeh = nullptr;
	TestFalse(TEXT("转向偏转35度且中心横距210cm时，2D OBB横向投影仍将其视为走廊前车"),
		Subsystem->FindFrontVehicle(11, 20, RightRearHandle, FrontVeh));
	TestTrue(TEXT("甩尾倾斜车辆被识别为前车"), FrontVeh && FrontVeh->VehicleHandle == StraightAheadHandle);

	// 当偏转车辆彻底驶离至横距 420cm，不再阻挡本车道
	Subsystem->LaneToEntitiesMap[10][0].VehicleMovementFragment.LaneLocation.Position.Y = 420.0;
	FrontVeh = nullptr;
	TestTrue(TEXT("分流车辆横距达到420cm清出走廊后不再阻挡"),
		Subsystem->FindFrontVehicle(11, 20, RightRearHandle, FrontVeh));
	TestNull(TEXT("清出走廊后前车为空"), FrontVeh);

	// C. 入口接近分流点跨车道前瞻：右转 Dist=100(Left=1300) 比直行 Dist=1200(Left=1600) 更近，必须优先选右转前车
	Subsystem->LaneToEntitiesMap[5].Add(MakeCar(EntryCarHandle, 5, 1900.0f, 100.0f, FVector(-100.0, 0.0, 0.0), FVector::ForwardVector));
	Subsystem->LaneToEntitiesMap[10][0] = MakeCar(StraightAheadHandle, 10, 1200.0f, 1600.0f, FVector(1200.0, 0.0, 0.0), FVector::ForwardVector);
	Subsystem->LaneToEntitiesMap[11][0] = MakeCar(RightRearHandle, 11, 100.0f, 1300.0f, FVector(100.0, 60.0, 0.0), FVector(0.95, 0.31, 0.0).GetSafeNormal());
	FrontVeh = nullptr;
	TestTrue(TEXT("入口直行队头应跨车道前瞻到 NextLane 及其分流兄弟车道"),
		Subsystem->FindFrontVehicle(5, 10, EntryCarHandle, FrontVeh));
	TestTrue(TEXT("入口直行车优先锁定分流口刚进入右转道的近距离车辆，而非Left更大的远处直行车"),
		FrontVeh && FrontVeh->VehicleHandle == RightRearHandle);

	// D. 右转前车清出入口走廊（横距 380cm）后，入口直行车改为锁定直行远端前车
	Subsystem->LaneToEntitiesMap[11][0].VehicleMovementFragment.LaneLocation.Position.Y = 380.0;
	FrontVeh = nullptr;
	TestTrue(TEXT("右转前车清出走廊后继续前瞻"), Subsystem->FindFrontVehicle(5, 10, EntryCarHandle, FrontVeh));
	TestTrue(TEXT("右转车让出走廊后切回锁定直行远端前车"),
		FrontVeh && FrontVeh->VehicleHandle == StraightAheadHandle);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimTransitionLookaheadAndMergeSafetyTest,
	"TrafficSim.Routing.TransitionLookaheadAndMergeSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimTransitionLookaheadAndMergeSafetyTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();

	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
	TestTrue(TEXT("RoadTransition tag must be registered in ZoneGraph settings"), TransitionTag.IsValid());

	// 构造 4 个 Zone 的自包含路网拓扑（共 12 条连续编号车道 0..11）：
	// Zone 0 (外段固定道路): 0 (来向 0->1000)
	// Zone 1 (过渡段 RoadTransition): 1,2,3 (入口分流 1->3 共享起点(1000,0,0)), 7,8 (出口合流 2->1 共享终点(1000,-350,0))
	// Zone 2 (进口渠化段 蓝框): 4 (接1 -> 10 LeftTurn), 5 (接2 -> 11 Straight), 6 (接3 -> 死路)
	// Zone 3 (路口多边形): 9 (Zone1之前/占位或外段去向), 10 (LeftTurn), 11 (Straight)
	// 为保持 Zone.LanesBegin..LanesEnd 严格连续划分:
	//   Zone 0: [0, 1) -> Lane 0
	//   Zone 1 (RoadTransition): [1, 6) -> Lanes 1, 2, 3 (分流入口), Lanes 4, 5 (合流出口)
	//   Zone 2 (Approach): [6, 9) -> Lanes 6, 7, 8 (6接1->LeftTurn, 7接2->Straight, 8接3->DeadEnd)
	//   Zone 3 (Intersection): [9, 11) -> Lanes 9 (LeftTurn), 10 (Straight)
	FZoneGraphStorage Storage;
	Storage.Zones.SetNum(4);
	Storage.Lanes.SetNum(11);

	auto AddLanePoints = [&Storage](const int32 LaneIdx, const int32 ZoneIdx, const FVector& StartPos, const FVector& EndPos, const FZoneLaneSlotType TurnType)
	{
		FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		Lane.ZoneIndex = ZoneIdx;
		Lane.TurnType = TurnType;
		Lane.PointsBegin = Storage.LanePoints.Num();
		Storage.LanePoints.Add(StartPos);
		Storage.LanePoints.Add(EndPos);
		Lane.PointsEnd = Storage.LanePoints.Num();

		const FVector Tangent = (EndPos - StartPos).GetSafeNormal();
		Storage.LaneTangentVectors.Add(Tangent);
		Storage.LaneTangentVectors.Add(Tangent);
		Storage.LaneUpVectors.Add(FVector::UpVector);
		Storage.LaneUpVectors.Add(FVector::UpVector);
		Storage.LanePointProgressions.Add(0.0f);
		Storage.LanePointProgressions.Add(static_cast<float>((EndPos - StartPos).Size()));
	};

	// Zone 0: Lane 0 (outer incoming)
	Storage.Zones[0].LanesBegin = 0;
	Storage.Zones[0].LanesEnd = 1;
	AddLanePoints(0, 0, FVector(0.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), FZoneLaneSlotType::Straight);

	// Zone 1: RoadTransition (Lanes 1..3 split from (1000,0,0), Lanes 4..5 merge to (1000,-350,0))
	Storage.Zones[1].LanesBegin = 1;
	Storage.Zones[1].LanesEnd = 6;
	Storage.Zones[1].Tags.Add(TransitionTag);
	AddLanePoints(1, 1, FVector(1000.0, 0.0, 0.0), FVector(2200.0, 350.0, 0.0), FZoneLaneSlotType::Straight);
	AddLanePoints(2, 1, FVector(1000.0, 0.0, 0.0), FVector(2200.0, 0.0, 0.0), FZoneLaneSlotType::Straight);
	AddLanePoints(3, 1, FVector(1000.0, 0.0, 0.0), FVector(2200.0, -350.0, 0.0), FZoneLaneSlotType::Straight);
	AddLanePoints(4, 1, FVector(2200.0, -350.0, 0.0), FVector(1000.0, -350.0, 0.0), FZoneLaneSlotType::Straight);
	AddLanePoints(5, 1, FVector(2200.0, -700.0, 0.0), FVector(1000.0, -350.0, 0.0), FZoneLaneSlotType::Straight);

	// Zone 2: Approach (Lanes 6..8)
	Storage.Zones[2].LanesBegin = 6;
	Storage.Zones[2].LanesEnd = 9;
	AddLanePoints(6, 2, FVector(2200.0, 350.0, 0.0), FVector(3700.0, 350.0, 0.0), FZoneLaneSlotType::LeftTurn);
	AddLanePoints(7, 2, FVector(2200.0, 0.0, 0.0), FVector(3700.0, 0.0, 0.0), FZoneLaneSlotType::Straight);
	AddLanePoints(8, 2, FVector(2200.0, -350.0, 0.0), FVector(3700.0, -350.0, 0.0), FZoneLaneSlotType::RightTurn);

	// Zone 3: Intersection Polygon (Lane 9 LeftTurn, Lane 10 Straight)
	Storage.Zones[3].LanesBegin = 9;
	Storage.Zones[3].LanesEnd = 11;
	AddLanePoints(9, 3, FVector(3700.0, 350.0, 0.0), FVector(4500.0, 1000.0, 0.0), FZoneLaneSlotType::LeftTurn);
	AddLanePoints(10, 3, FVector(3700.0, 0.0, 0.0), FVector(4500.0, 0.0, 0.0), FZoneLaneSlotType::Straight);

	auto SetOutgoingLinks = [&Storage](const int32 LaneIdx, std::initializer_list<int32> DestLanes)
	{
		FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		Lane.LinksBegin = Storage.LaneLinks.Num();
		for (const int32 DestIdx : DestLanes)
		{
			Storage.LaneLinks.Emplace(DestIdx, EZoneLaneLinkType::Outgoing, EZoneLaneLinkFlags::None);
		}
		Lane.LinksEnd = Storage.LaneLinks.Num();
	};

	SetOutgoingLinks(0, { 1, 2, 3 });
	SetOutgoingLinks(1, { 6 });
	SetOutgoingLinks(2, { 7 });
	SetOutgoingLinks(3, { 8 }); // Lane 8 has NO outgoing links (dead end)
	SetOutgoingLinks(6, { 9 });
	SetOutgoingLinks(7, { 10 });
	SetOutgoingLinks(8, {});

	Subsystem->ZoneGraphStorage = &Storage;
	Subsystem->InitializeLaneToEntitiesMap();

	// 1. 验证同源分流与合流防刮蹭邻接注册 (AdjSplitLanes / AdjMergeLanes)
	const TArray<int32>* SplitFrom1 = Subsystem->AdjSplitLanes.Find(1);
	const TArray<int32>* SplitFrom2 = Subsystem->AdjSplitLanes.Find(2);
	TestTrue(TEXT("分流过渡车道1与2应相互注册到 AdjSplitLanes"),
		SplitFrom1 && SplitFrom1->Contains(2) && SplitFrom2 && SplitFrom2->Contains(1));
	TestTrue(TEXT("分流过渡车道1与3应相互注册到 AdjSplitLanes"),
		SplitFrom1 && SplitFrom1->Contains(3));

	const TArray<int32>* MergeFrom4 = Subsystem->AdjMergeLanes.Find(4);
	const TArray<int32>* MergeFrom5 = Subsystem->AdjMergeLanes.Find(5);
	TestTrue(TEXT("合流过渡车道4与5应相互注册到 AdjMergeLanes"),
		MergeFrom4 && MergeFrom4->Contains(5) && MergeFrom5 && MergeFrom5->Contains(4));

	// 2. 验证 DesiredTurnMask 前瞻匹配（LeftTurn -> 必选分支 1, Straight -> 必选分支 2）
	TArray<int32> OutNextLanes;
	int32 LeftMatchCount = 0;
	int32 StraightMatchCount = 0;
	const int32 LeftMask = static_cast<int32>(EZoneLaneTurnFlags::LeftTurn);
	const int32 StraightMask = static_cast<int32>(EZoneLaneTurnFlags::Straight);
	for (int32 Trial = 0; Trial < 20; ++Trial)
	{
		if (Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, LeftMask) == 1)
		{
			++LeftMatchCount;
		}
		if (Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, StraightMask) == 2)
		{
			++StraightMatchCount;
		}
	}
	TestEqual(TEXT("NextLanes 输出参数仍保留物理全集(3条出向链路)"), OutNextLanes.Num(), 3);
	TestEqual(TEXT("期望左转应100%前瞻选入通向LeftTurn的过渡车道1"), LeftMatchCount, 20);
	TestEqual(TEXT("期望直行应100%前瞻选入通向Straight的过渡车道2"), StraightMatchCount, 20);

	// 3. 验证无转向偏好(DesiredTurnMask=0)时严格避开死路分支 3
	int32 DeadEndPickCount = 0;
	for (int32 Trial = 0; Trial < 20; ++Trial)
	{
		const int32 Picked = Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, 0);
		if (Picked == 3)
		{
			++DeadEndPickCount;
		}
	}
	TestEqual(TEXT("无特定转向偏好时应100%避开下游死路分支3"), DeadEndPickCount, 0);

	// 4. 验证按排队长度均衡（进口道6已有2辆车 -> 必选更空的分支2）
	Subsystem->LaneToEntitiesMap.FindOrAdd(6).AddDefaulted(2);
	int32 BalancedPick2Count = 0;
	for (int32 Trial = 0; Trial < 10; ++Trial)
	{
		if (Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, 0) == 2)
		{
			++BalancedPick2Count;
		}
	}
	TestEqual(TEXT("下游进口道6排队更长时应100%均衡到分支2"), BalancedPick2Count, 10);

	// 当过渡段分支2自身压入3辆车（总负载3 > 分支1下游进口道6的2辆）-> 反向切回分支1
	Subsystem->LaneToEntitiesMap.FindOrAdd(2).AddDefaulted(3);
	int32 BalancedPick1Count = 0;
	for (int32 Trial = 0; Trial < 10; ++Trial)
	{
		if (Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, 0) == 1)
		{
			++BalancedPick1Count;
		}
	}
	TestEqual(TEXT("过渡段分支2排队更长时应反向均衡到分支1"), BalancedPick1Count, 10);

	// 5. 验证 CVar TrafficSim.Routing.TransitionLookahead=0 回退到原始全集随机行为后可干净恢复
	IConsoleVariable* LookaheadCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.Routing.TransitionLookahead"));
	TestNotNull(TEXT("应存在控制台回退开关 TrafficSim.Routing.TransitionLookahead"), LookaheadCVar);
	if (LookaheadCVar)
	{
		const int32 PrevVal = LookaheadCVar->GetInt();
		LookaheadCVar->Set(0, ECVF_SetByCode);
		int32 FallbackDeadEndHits = 0;
		for (int32 Trial = 0; Trial < 30; ++Trial)
		{
			if (Subsystem->ChooseNextLaneDeterministic(0, OutNextLanes, 0) == 3)
			{
				++FallbackDeadEndHits;
			}
		}
		LookaheadCVar->Set(PrevVal, ECVF_SetByCode);
		TestTrue(TEXT("关闭前瞻 CVar 后应回退为全集等概随机（死路分支3有机会被选中）"), FallbackDeadEndHits > 0);
	}

	return true;
}

#endif
