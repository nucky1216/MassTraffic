#include "Misc/AutomationTest.h"
#include "TrafficSimSubsystem.h"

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

#endif
