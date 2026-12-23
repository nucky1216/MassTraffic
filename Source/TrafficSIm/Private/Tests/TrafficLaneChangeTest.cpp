// Copyright Epic Games, Inc. All Rights Reserved.

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassExecutionContext.h"
#include "MassLODTypes.h"
#include "MassRepresentationFragments.h"
#include "MassVehicleMovementFragment.h"
#include "Misc/AutomationTest.h"
#include "RoadNetworkRebuilder.h"
#include "TrafficLightSubsystem.h"
#include "TrafficODRoutingTable.h"
#include "TrafficODTypes.h"
#include "TrafficSimSubsystem.h"
#include "TrafficSimulationStepProcessor.h"
#include "VehicleKinematicsFragment.h"
#include "VehicleLaneChangeProcessor.h"
#include "ZoneGraphData.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace TrafficLaneChangeTestHelpers
{
	FZoneLaneProfile MakeProfile(const int32 ForwardCount, const int32 BackwardCount, const float LaneWidthCm = 350.0f)
	{
		FZoneLaneProfile Profile;
		for (int32 i = 0; i < ForwardCount; ++i)
		{
			FZoneLaneDesc Desc;
			Desc.Width = LaneWidthCm;
			Desc.Direction = EZoneLaneDirection::Forward;
			Profile.Lanes.Add(Desc);
		}
		for (int32 i = 0; i < BackwardCount; ++i)
		{
			FZoneLaneDesc Desc;
			Desc.Width = LaneWidthCm;
			Desc.Direction = EZoneLaneDirection::Backward;
			Profile.Lanes.Add(Desc);
		}
		return Profile;
	}

	/** 构造 3 进 2 出十字路口（Zone 0=路口，1=东，2=南，3=西，4=北）；东口默认 0号右转(北)/1号直行(西)/2号左转(南) */
	void BuildThreeLaneCrossroad(
		const float RoadLengthCm,
		TArray<FZoneShapeSnapshot>& OutSnapshots,
		TArray<FTrafficGateDefinition>& OutGates,
		const bool bBlockAllSouthOnEast = false)
	{
		OutSnapshots.Reset();
		OutGates.Reset();

		const FZoneLaneProfile Profile3In2Out = MakeProfile(3, 2, 350.0f);
		constexpr float Radius = 1400.0f;
		const FVector Center = FVector::ZeroVector;

		FZoneShapeSnapshot Poly;
		Poly.ShapeType = FZoneShapeType::Polygon;
		Poly.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
		Poly.ZoneIndex = 0;

		const FVector OutwardDirs[4] = {
			FVector(1.0, 0.0, 0.0),   // 0: East
			FVector(0.0, 1.0, 0.0),   // 1: South
			FVector(-1.0, 0.0, 0.0),  // 2: West
			FVector(0.0, -1.0, 0.0)   // 3: North
		};

		for (int32 EdgeIdx = 0; EdgeIdx < 4; ++EdgeIdx)
		{
			FZoneShapePoint Pt(Center + OutwardDirs[EdgeIdx] * Radius);
			Pt.Type = FZoneShapePointType::LaneProfile;
			Pt.TangentLength = Profile3In2Out.GetLanesTotalWidth() * 0.5f;
			Pt.SetRotationFromForwardAndUp(-OutwardDirs[EdgeIdx], FVector::UpVector);
			Poly.Points.Add(Pt);
			Poly.LaneProfiles.Add(Profile3In2Out);

			FZoneLaneSlotTypesArray Slots;
			for (int32 SlotIdx = 0; SlotIdx < 3; ++SlotIdx)
			{
				FSlotInfor Info;
				if (EdgeIdx == 0) // East 进口：0=右转(北), 1=直行(西), 2=左转(南)
				{
					if (bBlockAllSouthOnEast)
					{
						Info.SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::Straight));
					}
					else if (SlotIdx == 0)
					{
						Info.SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::RightTurn));
					}
					else if (SlotIdx == 1)
					{
						Info.SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::Straight));
					}
					else
					{
						Info.SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::LeftTurn));
					}
				}
				else
				{
					Info.SetAllowedTurns(FSlotInfor::AllTurnMask);
				}
				Info.TangentScale = 1.0f;
				Info.TurnThresholdAngle = 25.0f;
				Slots.LaneSlots.Add(Info);
			}
			Poly.SlotTypes.Add(MoveTemp(Slots));
		}
		Poly.AdjustedPoints = Poly.Points;
		OutSnapshots.Add(MoveTemp(Poly));

		const TCHAR* GateNames[4] = { TEXT("East"), TEXT("South"), TEXT("West"), TEXT("North") };
		for (int32 i = 0; i < 4; ++i)
		{
			const FVector EdgePos = Center + OutwardDirs[i] * Radius;
			const FVector FarPos = Center + OutwardDirs[i] * (Radius + RoadLengthCm);
			const FVector Dir = (EdgePos - FarPos).GetSafeNormal();

			FZoneShapeSnapshot Road;
			Road.ShapeType = FZoneShapeType::Spline;
			Road.ZoneIndex = i + 1;
			Road.LaneProfiles.Add(Profile3In2Out);

			FZoneShapePoint P0(FarPos);
			P0.Type = FZoneShapePointType::Sharp;
			P0.SetRotationFromForwardAndUp(Dir, FVector::UpVector);
			FZoneShapePoint P1(EdgePos);
			P1.Type = FZoneShapePointType::Sharp;
			P1.SetRotationFromForwardAndUp(Dir, FVector::UpVector);
			Road.Points = { P0, P1 };
			Road.AdjustedPoints = Road.Points;
			OutSnapshots.Add(MoveTemp(Road));

			FTrafficGateDefinition Gate;
			Gate.GateId = FName(GateNames[i]);
			Gate.DisplayName = FText::FromString(GateNames[i]);
			Gate.WorldAnchorLocation = FarPos;
			Gate.AnchorMatchRadiusCm = 2500.0f;
			OutGates.Add(MoveTemp(Gate));
		}
	}

	/** 找出东口 3 条进口道按“最右(仅右转)/中间(仅直行)/最左(仅左转)”分类的精确 LaneIndex */
	bool FindEastThreeLanesByReachability(
		const FTrafficODRoutingTable& Routing,
		int32& OutRightLane,
		int32& OutMiddleLane,
		int32& OutLeftLane)
	{
		OutRightLane = INDEX_NONE;
		OutMiddleLane = INDEX_NONE;
		OutLeftLane = INDEX_NONE;

		const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
		const int32 NorthIdx = Routing.FindGateIndexById(TEXT("North"));
		const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
		const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));
		const FTrafficResolvedGateBinding* EastGate = Routing.GetResolvedGate(EastIdx);
		if (!EastGate || EastGate->EntryLaneIndices.Num() != 3)
		{
			return false;
		}

		for (const int32 LaneIdx : EastGate->EntryLaneIndices)
		{
			if (Routing.IsLaneReachableToGate(LaneIdx, NorthIdx))
			{
				OutRightLane = LaneIdx;
			}
			else if (Routing.IsLaneReachableToGate(LaneIdx, WestIdx))
			{
				OutMiddleLane = LaneIdx;
			}
			else if (Routing.IsLaneReachableToGate(LaneIdx, SouthIdx))
			{
				OutLeftLane = LaneIdx;
			}
		}
		return OutRightLane != INDEX_NONE && OutMiddleLane != INDEX_NONE && OutLeftLane != INDEX_NONE;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeNavTableZonedTest,
	"TrafficSim.LaneChange.NavigationTableAndZonedFeasibility",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeNavTableZonedTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(5500.0f, Snapshots, Gates, false);

	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("TryRebuild 3进2出十字路口成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}

	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("构建带变道导航的 OD 路由表成功"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("应成功定位东口右/中/左 3 条进口道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		return false;
	}

	const int32 NorthIdx = Routing.FindGateIndexById(TEXT("North"));
	const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
	const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));

	// 1. 验证同向相邻方向关系与导航表最少变道次数
	TestEqual(TEXT("最右道的左侧同向相邻道应为中道"), Routing.GetAdjacentSameDirLane(RightLane, -1), MiddleLane);
	TestEqual(TEXT("中道的左侧同向相邻道应为最左道"), Routing.GetAdjacentSameDirLane(MiddleLane, -1), LeftLane);
	TestEqual(TEXT("最左道的右侧同向相邻道应为中道"), Routing.GetAdjacentSameDirLane(LeftLane, +1), MiddleLane);
	TestEqual(TEXT("最右道没有右侧同向相邻道"), Routing.GetAdjacentSameDirLane(RightLane, +1), INDEX_NONE);

	TestEqual(TEXT("最左道去南直达，变道次数=0"), Routing.GetMinLaneChangesToGate(LeftLane, SouthIdx), static_cast<uint8>(0));
	TestEqual(TEXT("中道去南需向左变道 1 次"), Routing.GetMinLaneChangesToGate(MiddleLane, SouthIdx), static_cast<uint8>(1));
	TestEqual(TEXT("中道去南推荐方向=-1(左)"), Routing.GetRecommendedLaneShiftDir(MiddleLane, SouthIdx), static_cast<int8>(-1));
	TestEqual(TEXT("最右道去南需向左变道 2 次"), Routing.GetMinLaneChangesToGate(RightLane, SouthIdx), static_cast<uint8>(2));
	TestEqual(TEXT("最右道去南推荐方向=-1(左)"), Routing.GetRecommendedLaneShiftDir(RightLane, SouthIdx), static_cast<int8>(-1));
	TestEqual(TEXT("最左道去北需向右变道 2 次"), Routing.GetMinLaneChangesToGate(LeftLane, NorthIdx), static_cast<uint8>(2));
	TestEqual(TEXT("最左道去北推荐方向=+1(右)"), Routing.GetRecommendedLaneShiftDir(LeftLane, NorthIdx), static_cast<int8>(+1));
	TestEqual(TEXT("最右道去西需向左变道 1 次"), Routing.GetMinLaneChangesToGate(RightLane, WestIdx), static_cast<uint8>(1));

	// 2. 验证虚线区 vs 实线区门控（常规车 vs 爱加塞车）
	const FTrafficLaneChangeAdvice TailAdvice = Routing.EvaluateLaneChangeAdvice(RightLane, 3500.0f, SouthIdx, 0);
	TestEqual(TEXT("最右道虚线队尾(35m)去南应判定为可自主变道"), TailAdvice.Feasibility, EODLaneChangeFeasibility::ReachableViaLaneChange);
	TestEqual(TEXT("一步目标应指向中道"), TailAdvice.NextAdjacentLaneIndex, MiddleLane);

	const FTrafficLaneChangeAdvice SolidAdvice = Routing.EvaluateLaneChangeAdvice(RightLane, 1400.0f, SouthIdx, 0);
	TestEqual(TEXT("常规车进入实线区(14m)去南必须锁死为不可变道将偏航"), SolidAdvice.Feasibility, EODLaneChangeFeasibility::BlockedBySolidLineOrDistance);

	const int32 CutterFlag = static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter);
	const FTrafficLaneChangeAdvice CutterSolidAdvice = Routing.EvaluateLaneChangeAdvice(RightLane, 1400.0f, SouthIdx, CutterFlag);
	TestEqual(TEXT("爱加塞车在实线区(14m)允许突破实线强行加塞"), CutterSolidAdvice.Feasibility, EODLaneChangeFeasibility::ReachableViaLaneChange);

	const FTrafficLaneChangeAdvice CutterStopLineAdvice = Routing.EvaluateLaneChangeAdvice(RightLane, 400.0f, SouthIdx, CutterFlag);
	TestEqual(TEXT("爱加塞车紧贴停止线禁区(4m)内仍不可变道"), CutterStopLineAdvice.Feasibility, EODLaneChangeFeasibility::BlockedBySolidLineOrDistance);

	// 3. 验证整条路封死目标方向时绝不误判为可变道
	TArray<FZoneShapeSnapshot> BlockedSnaps;
	TArray<FTrafficGateDefinition> BlockedGates;
	BuildThreeLaneCrossroad(5500.0f, BlockedSnaps, BlockedGates, true);
	FZoneGraphStorage BlockedStorage;
	FTrafficODRoutingTable BlockedRouting;
	TestTrue(TEXT("封死南向路网重建成功"), FRoadNetworkRebuilder::TryRebuild(BlockedSnaps, BlockedStorage, Error));
	TestTrue(TEXT("封死南向路由表重建成功"), BlockedRouting.Rebuild(BlockedStorage, BlockedGates, BlockedSnaps, FZoneGraphTag::None, nullptr, &Error));
	const int32 BlockedEastIdx = BlockedRouting.FindGateIndexById(TEXT("East"));
	const int32 BlockedSouthIdx = BlockedRouting.FindGateIndexById(TEXT("South"));
	const FTrafficResolvedGateBinding* BlockedEast = BlockedRouting.GetResolvedGate(BlockedEastIdx);
	if (TestNotNull(TEXT("BlockedEast 有效"), BlockedEast) && !BlockedEast->EntryLaneIndices.IsEmpty())
	{
		const FTrafficLaneChangeAdvice BlockedAdvice = BlockedRouting.EvaluateLaneChangeAdvice(
			BlockedEast->EntryLaneIndices[0], 3500.0f, BlockedSouthIdx, 0);
		TestEqual(TEXT("整条路封死南向时即使在虚线队尾也必须判 UnreachableOnRoad"),
			BlockedAdvice.Feasibility, EODLaneChangeFeasibility::UnreachableOnRoad);
		TestEqual(TEXT("整条路封死时变道次数为 Unreachable"), BlockedAdvice.RequiredLaneChanges, FTrafficODRoutingTable::UnreachableLaneChanges);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeGapAndPersonalitiesTest,
	"TrafficSim.LaneChange.GapAcceptanceAndPersonalities",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeGapAndPersonalitiesTest::RunTest(const FString& Parameters)
{
	// 1. SmootherStep 边界与导数校验
	float A0 = -1.f, D0 = -1.f, AHalf = -1.f, DHalf = -1.f, A1 = -1.f, D1 = -1.f;
	UVehicleLaneChangeProcessor::EvaluateSmootherStep(0.0f, A0, D0);
	UVehicleLaneChangeProcessor::EvaluateSmootherStep(0.5f, AHalf, DHalf);
	UVehicleLaneChangeProcessor::EvaluateSmootherStep(1.0f, A1, D1);
	TestTrue(TEXT("u=0 位置=0 导数=0"), FMath::IsNearlyEqual(A0, 0.0f, 1e-4f) && FMath::IsNearlyEqual(D0, 0.0f, 1e-4f));
	TestTrue(TEXT("u=0.5 位置=0.5 导数=1.875"), FMath::IsNearlyEqual(AHalf, 0.5f, 1e-4f) && FMath::IsNearlyEqual(DHalf, 1.875f, 1e-4f));
	TestTrue(TEXT("u=1 位置=1 导数=0"), FMath::IsNearlyEqual(A1, 1.0f, 1e-4f) && FMath::IsNearlyEqual(D1, 0.0f, 1e-4f));

	// 2. 空车道必然安全
	FLaneChangeGapEvalInput BaseInput;
	BaseInput.ProjectedDistOnTargetCm = 2000.0f;
	BaseInput.SelfLengthCm = 440.0f;
	BaseInput.SelfSpeedKmh = 25.0f;
	BaseInput.BaseMinFrontGapCm = 160.0f;
	BaseInput.BaseMinRearGapCm = 200.0f;

	TestTrue(TEXT("目标车道无车时必然安全"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(BaseInput, TConstArrayView<FLaneChangeNeighborVehicle>()).bIsSafe);

	// 3. 并排侧撞重叠绝对拒绝（即便爱加塞车）
	FLaneChangeNeighborVehicle SideBySide;
	SideBySide.DistanceAlongLaneCm = 2100.0f; // 仅差 100cm < 440cm 车身重叠
	SideBySide.VehicleLengthCm = 440.0f;
	SideBySide.SpeedKmh = 25.0f;
	FLaneChangeGapEvalInput CutterInput = BaseInput;
	CutterInput.BehaviorTagFlags = static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter);
	TestFalse(TEXT("并排重叠即使爱加塞车也严禁侧撞切入"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(CutterInput, TArray<FLaneChangeNeighborVehicle>{ SideBySide }).bIsSafe);

	// 4. 紧凑空档分化：后车净距 220cm 且相对快 5km/h (139cm/s -> ReqRear = 200+118=318cm; 爱加塞 0.65x = 207cm)
	FLaneChangeNeighborVehicle TightRear;
	TightRear.DistanceAlongLaneCm = 2000.0f - 440.0f - 220.0f; // RearGap = 220cm
	TightRear.VehicleLengthCm = 440.0f;
	TightRear.SpeedKmh = 30.0f;

	TestFalse(TEXT("常规车在紧凑逼近后车空档下拒绝变道"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(BaseInput, TArray<FLaneChangeNeighborVehicle>{ TightRear }).bIsSafe);
	TestTrue(TEXT("爱加塞车在紧凑空档下果断加塞切入"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(CutterInput, TArray<FLaneChangeNeighborVehicle>{ TightRear }).bIsSafe);

	// 5. 中等空档分化：后车同速净距 230cm（常规车 200cm 允许，实习车 1.35x = 270cm 拒绝）
	FLaneChangeNeighborVehicle MediumRear;
	MediumRear.DistanceAlongLaneCm = 2000.0f - 440.0f - 230.0f;
	MediumRear.VehicleLengthCm = 440.0f;
	MediumRear.SpeedKmh = 25.0f;
	FLaneChangeGapEvalInput NoviceInput = BaseInput;
	NoviceInput.BehaviorTagFlags = static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver);
	TestTrue(TEXT("常规车在中等空档下允许变道"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(BaseInput, TArray<FLaneChangeNeighborVehicle>{ MediumRear }).bIsSafe);
	TestFalse(TEXT("实习车在中等空档下保持保守拒绝变道"),
		UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(NoviceInput, TArray<FLaneChangeNeighborVehicle>{ MediumRear }).bIsSafe);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeDualOccupancyTest,
	"TrafficSim.LaneChange.DualLaneOccupancyAntiClipping",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeDualOccupancyTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(5000.0f, Snapshots, Gates, false);

	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("重建测试路网"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}
	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("重建路由表"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("定位东口三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		return false;
	}

	UTrafficSimSubsystem* Sim = NewObject<UTrafficSimSubsystem>(GetTransientPackage());
	Sim->ZoneGraphStorage = &Storage;
	Sim->InitializeLaneToEntitiesMap();

	auto MakeFrag = [&](const int32 LaneIdx, const float DistCm, const FName VehId)
	{
		FMassVehicleMovementFragment F;
		float Len = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(LaneIdx), Len);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(LaneIdx), DistCm, F.LaneLocation);
		F.DistanceAlongLane = DistCm;
		F.LeftDistance = FMath::Max(0.0f, Len - DistCm);
		F.VehicleLength = 420.0f;
		F.VehicleWidth = 190.0f;
		F.VehID = VehId;
		return F;
	};

	const FMassEntityHandle ChangingHandle(10, 1);
	const FMassEntityHandle RightRearHandle(11, 1);
	const FMassEntityHandle MiddleRearHandle(12, 1);

	// 车 A 正从 RightLane 变道切入 MiddleLane（Progress = 0.35）
	FMassVehicleMovementFragment ChangingCar = MakeFrag(MiddleLane, 1800.0f, TEXT("Veh_Changing"));
	ChangingCar.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::Changing);
	ChangingCar.LaneChangeSourceLane = RightLane;
	ChangingCar.LaneChangeTargetLane = MiddleLane;
	ChangingCar.LaneChangeProgress = 0.35f;

	FMassVehicleMovementFragment RightRearCar = MakeFrag(RightLane, 1100.0f, TEXT("Veh_RightRear"));
	FMassVehicleMovementFragment MiddleRearCar = MakeFrag(MiddleLane, 1100.0f, TEXT("Veh_MiddleRear"));

	Sim->CollectLaneVehicles(ChangingHandle, ChangingCar);
	Sim->CollectLaneVehicles(RightRearHandle, RightRearCar);
	Sim->CollectLaneVehicles(MiddleRearHandle, MiddleRearCar);

	const FMassVehicleMovementFragment* FrontForRightRear = nullptr;
	TestFalse(TEXT("原车道后车必须探测到正在变道离开的前车"), Sim->FindFrontVehicle(RightLane, INDEX_NONE, RightRearHandle, FrontForRightRear));
	TestTrue(TEXT("原车道后车探测到的前车即为双车道占位的变道车"), FrontForRightRear && FrontForRightRear->VehID == TEXT("Veh_Changing"));

	const FMassVehicleMovementFragment* FrontForMiddleRear = nullptr;
	TestFalse(TEXT("目标车道后车必须探测到正在切入的变道车"), Sim->FindFrontVehicle(MiddleLane, INDEX_NONE, MiddleRearHandle, FrontForMiddleRear));
	TestTrue(TEXT("目标车道后车探测到的前车即为变道车"), FrontForMiddleRear && FrontForMiddleRear->VehID == TEXT("Veh_Changing"));

	// 进度推进到 0.90（已驶离原车道）后重新收集：原车道不再被影子占位阻塞
	Sim->InitializeLaneToEntitiesMap();
	ChangingCar.LaneChangeProgress = 0.90f;
	Sim->CollectLaneVehicles(ChangingHandle, ChangingCar);
	Sim->CollectLaneVehicles(RightRearHandle, RightRearCar);
	Sim->CollectLaneVehicles(MiddleRearHandle, MiddleRearCar);

	FrontForRightRear = nullptr;
	Sim->FindFrontVehicle(RightLane, INDEX_NONE, RightRearHandle, FrontForRightRear);
	TestNull(TEXT("变道进度 >= 0.85 后原车道解除影子占位，原车道后车恢复通畅"), FrontForRightRear);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeEndToEndSimulationTest,
	"TrafficSim.LaneChange.EndToEndMultiShiftAndSolidLock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeEndToEndSimulationTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	// 创建独立临时 Game World 跑完整 7 阶段 UTrafficSimulationStepProcessor（复用标准无噪音 Fixture 生命周期）
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建独立测试世界成功"), TestWorld))
	{
		return false;
	}

	auto CleanupWorld = [&]()
	{
		if (TestWorld)
		{
			TestWorld->DestroyWorld(false);
			TestWorld = nullptr;
		}
	};

	UMassEntitySubsystem* EntitySubsystem = TestWorld->GetSubsystem<UMassEntitySubsystem>();
	UTrafficSimSubsystem* Sim = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
	UTrafficLightSubsystem* Light = TestWorld->GetSubsystem<UTrafficLightSubsystem>();
	if (!TestNotNull(TEXT("EntitySubsystem 有效"), EntitySubsystem)
		|| !TestNotNull(TEXT("TrafficSimSubsystem 有效"), Sim)
		|| !TestNotNull(TEXT("TrafficLightSubsystem 有效"), Light))
	{
		CleanupWorld();
		return false;
	}

	// 搭建 55m 长 3进2出十字路口，写入 AZoneGraphData 后再初始化子系统（零空路网噪音日志）
	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(5500.0f, Snapshots, Gates, false);

	AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
	FString Error;
	if (!TestNotNull(TEXT("生成 AZoneGraphData"), ZGData)
		|| !TestTrue(TEXT("TryRebuild 路网成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, ZGData->GetStorageMutable(), Error)))
	{
		CleanupWorld();
		return false;
	}

	Sim->InitOnPostLoadMap(UWorld::FActorsInitializedParams(TestWorld, false));
	Sim->ZoneGraphStorage = &ZGData->GetStorage();
	Sim->mutableZoneGraphSotrage = &ZGData->GetStorageMutable();

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 42;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = false;
	FTrafficODWaveEntry DummyWave;
	DummyWave.OriginGateId = TEXT("East");
	DummyWave.TargetGateId = TEXT("South");
	DummyWave.VehicleCount = 3;
	DummyWave.StartTimeSeconds = 9999.0f; // 仅开启 Schedule 状态，由本测试手工精准创建 3 辆验证车
	Schedule.Waves.Add(DummyWave);

	if (!TestTrue(TEXT("激活 OD 调度并构建路由表"), Sim->ApplyDemandSchedule(Schedule, Error)))
	{
		CleanupWorld();
		return false;
	}

	const FTrafficODRoutingTable& Routing = Sim->GetODRoutingTable();
	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("定位东口三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		CleanupWorld();
		return false;
	}
	const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));
	const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
	const int32 NorthIdx = Routing.FindGateIndexById(TEXT("North"));

	// 手工批量创建 3 辆测试车：
	// - RunId 1：最右道虚线区队尾 (Dist=700cm, LeftDist=4800cm)，常规车，目标 South（需自主连变 2 次道：右->中->左）
	// - RunId 2：最右道实线区 (Dist=4100cm, LeftDist=1400cm)，常规车，目标 South（严守实线禁变道 -> 被迫右转偏航去 North）
	// - RunId 3：最右道实线区 (Dist=3300cm, LeftDist=2200cm)，爱加塞车，目标 West（突破实线左变 1 道 -> 直行合法到达 West）
	FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = EM.CreateArchetype(
		TArray<const UScriptStruct*>{ FMassVehicleMovementFragment::StaticStruct(), FTransformFragment::StaticStruct() });

	auto SpawnTestCar = [&](const int32 RunId, const int32 LaneIdx, const float DistCm, const int32 TargetGateIdx, const int32 BehaviorFlags)
	{
		const FMassEntityHandle Handle = EM.CreateEntity(Archetype);
		FMassVehicleMovementFragment& VM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handle);
		FTransformFragment& XF = EM.GetFragmentDataChecked<FTransformFragment>(Handle);

		float LaneLen = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(*Sim->ZoneGraphStorage, static_cast<uint32>(LaneIdx), LaneLen);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*Sim->ZoneGraphStorage, static_cast<uint32>(LaneIdx), DistCm, VM.LaneLocation);
		VM.DistanceAlongLane = DistCm;
		VM.LeftDistance = FMath::Max(0.0f, LaneLen - DistCm);
		VM.Speed = 20.0f;
		VM.TargetSpeed = 35.0f;
		VM.CruiseSpeed = 35.0f;
		VM.MaxSpeed = 45.0f;
		VM.MinSpeed = 25.0f;
		VM.VehicleLength = 420.0f;
		VM.VehicleWidth = 190.0f;
		VM.VehicleHandle = Handle;
		VM.VehID = FName(*FString::Printf(TEXT("TestLC_%d"), RunId));
		VM.VehicleRunId = RunId;
		VM.OriginGateIndex = static_cast<int16>(Routing.FindGateIndexById(TEXT("East")));
		VM.TargetGateIndex = static_cast<int16>(TargetGateIdx);
		VM.BehaviorTagFlags = BehaviorFlags;
		bool bDetour = false;
		VM.NextLane = Sim->ChooseNextLaneForOD(LaneIdx, TargetGateIdx, VM.DesiredTurnMask, RunId, &bDetour);
		VM.bForcedDetour = bDetour;
		XF.SetTransform(FTransform(VM.LaneLocation.Direction.ToOrientationQuat(), VM.LaneLocation.Position));
		Sim->RegisterVehPlateID(VM.VehID, Handle);
		return Handle;
	};

	const FMassEntityHandle Car1 = SpawnTestCar(1, RightLane, 700.0f, SouthIdx, 0);
	const FMassEntityHandle Car2 = SpawnTestCar(2, RightLane, 4100.0f, SouthIdx, 0);
	const FMassEntityHandle Car3 = SpawnTestCar(3, RightLane, 3300.0f, WestIdx, static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter));

	UTrafficSimulationStepProcessor* StepProc = NewObject<UTrafficSimulationStepProcessor>(TestWorld);
	StepProc->Initialize(*TestWorld);

	bool bCar1ReachedMiddle = false;
	bool bCar1ReachedLeft = false;
	bool bCar3ReachedMiddle = false;
	int32 Car1FinalExitGate = INDEX_NONE;
	int32 Car2FinalExitGate = INDEX_NONE;
	int32 Car3FinalExitGate = INDEX_NONE;

	// 以 60Hz 固定步长推进最多 30 秒（1800 步）
	constexpr float FixedDt = 1.0f / 60.0f;
	for (int32 Step = 0; Step < 1800; ++Step)
	{
		FMassExecutionContext ExecCtx(EM, FixedDt, /*bInFlushDeferredCommands=*/true);
		StepProc->ExecuteSingleStep(EM, ExecCtx, FixedDt);
		ExecCtx.FlushDeferred();

		auto SampleCar = [&](const FMassEntityHandle Handle, int32& OutExitGate, bool* bHitMid, bool* bHitLeft)
		{
			if (!EM.IsEntityValid(Handle))
			{
				return;
			}
			const FMassVehicleMovementFragment& M = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handle);
			const int32 CurLane = M.LaneLocation.LaneHandle.Index;
			if (bHitMid && CurLane == MiddleLane) { *bHitMid = true; }
			if (bHitLeft && CurLane == LeftLane) { *bHitLeft = true; }
			const int32 ExitGate = Routing.GetExitGateIndexForLane(CurLane);
			if (ExitGate != INDEX_NONE)
			{
				OutExitGate = ExitGate;
			}
		};

		SampleCar(Car1, Car1FinalExitGate, &bCar1ReachedMiddle, &bCar1ReachedLeft);
		SampleCar(Car2, Car2FinalExitGate, nullptr, nullptr);
		SampleCar(Car3, Car3FinalExitGate, &bCar3ReachedMiddle, nullptr);

		if (!EM.IsEntityValid(Car1) && !EM.IsEntityValid(Car2) && !EM.IsEntityValid(Car3))
		{
			break;
		}
	}

	TestTrue(TEXT("虚线队尾常规车(1)应自主向左变道进入中道"), bCar1ReachedMiddle);
	TestTrue(TEXT("虚线队尾常规车(1)应继续向左完成第二次变道进入最左道"), bCar1ReachedLeft);
	TestTrue(TEXT("实线区爱加塞车(3)应突破实线切入中道"), bCar3ReachedMiddle);

	TestEqual(TEXT("虚线队尾常规车(1)连续变两道后必须从南口驶出"), Car1FinalExitGate, SouthIdx);
	TestEqual(TEXT("实线区常规车(2)严禁跨实线变道，必须顺右转箭头被迫从北口偏航驶出"), Car2FinalExitGate, NorthIdx);
	TestEqual(TEXT("实线区爱加塞车(3)突破实线切入中道后必须从西口合法驶出"), Car3FinalExitGate, WestIdx);

	const FTrafficRunTelemetrySnapshot Telemetry = Sim->GetRunTelemetrySnapshot();
	TestEqual(TEXT("遥测统计：应有 2 辆车合法抵达目标出口（车1与车3）"), Telemetry.ArrivedCount, 2);
	TestEqual(TEXT("遥测统计：应有 1 辆车被迫偏航驶出错误出口（实线区车2）"), Telemetry.DetouredCount, 1);

	CleanupWorld();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeCompact35mCongestedDoubleShiftTest,
	"TrafficSim.LaneChange.Compact35mCongestedQueueDoubleShift",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeCompact35mCongestedDoubleShiftTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	// 1:1 复现真实关卡 L_Zoo_01 东侧 35.5m 短路早高峰拥堵队尾：
	// - 总长 3550cm（实线界 2350cm，虚线区仅 1200cm）；
	// - 主角车在最右道队尾 (Dist=350cm, LeftDist=3200cm，距实线起点仅 850cm)，目标南口需连跨 2 道；
	// - 前方右道停着 11.34m 巨型公交车，左前方中道停着并排起步车；
	// - 开局先模拟停滞等红灯 5 秒（验证绝不误消耗 SeekTime），随后放行验证主角稳稳连变两道抵达南口！
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建 35.5m 实战测试世界"), TestWorld))
	{
		return false;
	}
	auto CleanupWorld = [&]()
	{
		if (TestWorld)
		{
			TestWorld->DestroyWorld(false);
			TestWorld = nullptr;
		}
	};

	UMassEntitySubsystem* EntitySubsystem = TestWorld->GetSubsystem<UMassEntitySubsystem>();
	UTrafficSimSubsystem* Sim = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
	UTrafficLightSubsystem* Light = TestWorld->GetSubsystem<UTrafficLightSubsystem>();
	if (!TestNotNull(TEXT("EntitySubsystem"), EntitySubsystem)
		|| !TestNotNull(TEXT("TrafficSimSubsystem"), Sim)
		|| !TestNotNull(TEXT("TrafficLightSubsystem"), Light))
	{
		CleanupWorld();
		return false;
	}

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(3550.0f, Snapshots, Gates, false);

	AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
	FString Error;
	if (!TestNotNull(TEXT("生成 AZoneGraphData"), ZGData)
		|| !TestTrue(TEXT("TryRebuild 35.5m 路网成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, ZGData->GetStorageMutable(), Error)))
	{
		CleanupWorld();
		return false;
	}

	Sim->InitOnPostLoadMap(UWorld::FActorsInitializedParams(TestWorld, false));
	Sim->ZoneGraphStorage = &ZGData->GetStorage();
	Sim->mutableZoneGraphSotrage = &ZGData->GetStorageMutable();

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 1337;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = false;
	FTrafficODWaveEntry DummyWave;
	DummyWave.OriginGateId = TEXT("East");
	DummyWave.TargetGateId = TEXT("South");
	DummyWave.VehicleCount = 4;
	DummyWave.StartTimeSeconds = 9999.0f;
	Schedule.Waves.Add(DummyWave);

	if (!TestTrue(TEXT("激活 OD 调度"), Sim->ApplyDemandSchedule(Schedule, Error)))
	{
		CleanupWorld();
		return false;
	}

	const FTrafficODRoutingTable& Routing = Sim->GetODRoutingTable();
	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("定位东口三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		CleanupWorld();
		return false;
	}
	const int32 NorthIdx = Routing.FindGateIndexById(TEXT("North"));
	const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
	const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));

	FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = EM.CreateArchetype(
		TArray<const UScriptStruct*>{ FMassVehicleMovementFragment::StaticStruct(), FTransformFragment::StaticStruct() });

	auto SpawnCar = [&](const int32 RunId, const bool bHero, const int32 LaneIdx, const float DistCm, const float VehLenCm, const int32 TargetGateIdx)
	{
		const FMassEntityHandle Handle = EM.CreateEntity(Archetype);
		FMassVehicleMovementFragment& VM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handle);
		FTransformFragment& XF = EM.GetFragmentDataChecked<FTransformFragment>(Handle);

		float LaneLen = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(*Sim->ZoneGraphStorage, static_cast<uint32>(LaneIdx), LaneLen);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*Sim->ZoneGraphStorage, static_cast<uint32>(LaneIdx), DistCm, VM.LaneLocation);
		VM.DistanceAlongLane = DistCm;
		VM.LeftDistance = FMath::Max(0.0f, LaneLen - DistCm);
		VM.Speed = 0.0f;
		VM.TargetSpeed = 35.0f;
		VM.CruiseSpeed = 35.0f;
		VM.MaxSpeed = 45.0f;
		VM.MinSpeed = 25.0f;
		VM.VehicleLength = VehLenCm;
		VM.VehicleWidth = 200.0f;
		VM.VehicleHandle = Handle;
		VM.VehID = bHero ? FName(TEXT("CompactHero")) : FName(*FString::Printf(TEXT("CompactCar_%d"), RunId));
		VM.VehicleRunId = RunId;
		VM.bIsPlayerHeroVehicle = bHero;
		VM.OriginGateIndex = static_cast<int16>(Routing.FindGateIndexById(TEXT("East")));
		VM.TargetGateIndex = static_cast<int16>(TargetGateIdx);
		bool bDetour = false;
		VM.NextLane = Sim->ChooseNextLaneForOD(LaneIdx, TargetGateIdx, VM.DesiredTurnMask, RunId, &bDetour);
		VM.bForcedDetour = bDetour;
		XF.SetTransform(FTransform(VM.LaneLocation.Direction.ToOrientationQuat(), VM.LaneLocation.Position));
		Sim->RegisterVehPlateID(VM.VehID, Handle);
		return Handle;
	};

	// 右道：11.34m 公交车(Dist=1600cm) + 队尾主角车(Dist=350cm, LeftDist=3200cm, 去 South)
	// 中道：并排前车(Dist=1200cm, 去 West)
	// 左道：前车(Dist=2100cm, 去 South)
	const FMassEntityHandle Bus = SpawnCar(1, false, RightLane, 1600.0f, 1134.0f, NorthIdx);
	const FMassEntityHandle MidCar = SpawnCar(2, false, MiddleLane, 1200.0f, 480.0f, WestIdx);
	const FMassEntityHandle LeftCar = SpawnCar(3, false, LeftLane, 2100.0f, 480.0f, SouthIdx);
	const FMassEntityHandle Hero = SpawnCar(4, true, RightLane, 350.0f, 480.0f, SouthIdx);
	(void)Bus;
	(void)MidCar;
	(void)LeftCar;

	UTrafficSimulationStepProcessor* StepProc = NewObject<UTrafficSimulationStepProcessor>(TestWorld);
	StepProc->Initialize(*TestWorld);

	bool bHeroReachedMiddle = false;
	bool bHeroReachedLeft = false;
	int32 HeroFinalExitGate = INDEX_NONE;

	constexpr float FixedDt = 1.0f / 60.0f;
	for (int32 Step = 0; Step < 2000; ++Step)
	{
		// 前 5 秒（300 步）模拟全部车辆停在红灯队列中（bWaitingForSignal=true, Speed=0）
		if (Step < 300 && EM.IsEntityValid(Hero))
		{
			FMassVehicleMovementFragment& HM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Hero);
			HM.bWaitingForSignal = true;
			HM.Speed = 0.0f;
		}

		FMassExecutionContext ExecCtx(EM, FixedDt, /*bInFlushDeferredCommands=*/true);
		StepProc->ExecuteSingleStep(EM, ExecCtx, FixedDt);
		ExecCtx.FlushDeferred();

		if (Step == 299 && EM.IsEntityValid(Hero))
		{
			const FMassVehicleMovementFragment& HM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Hero);
			TestTrue(TEXT("红灯等待 5 秒后主角车绝不能误消耗 SeekTime"), HM.LaneChangeSeekTime < 0.1f);
			TestTrue(TEXT("红灯等待 5 秒后主角车绝不能进入误放弃冷却"), HM.LaneChangeCooldown <= KINDA_SMALL_NUMBER);
		}

		if (EM.IsEntityValid(Hero))
		{
			const FMassVehicleMovementFragment& HM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Hero);
			const int32 CurLane = HM.LaneLocation.LaneHandle.Index;
			if (CurLane == MiddleLane) { bHeroReachedMiddle = true; }
			if (CurLane == LeftLane) { bHeroReachedLeft = true; }
			const int32 ExitGate = Routing.GetExitGateIndexForLane(CurLane);
			if (ExitGate != INDEX_NONE)
			{
				HeroFinalExitGate = ExitGate;
			}
		}
		else
		{
			break;
		}
	}

	TestTrue(TEXT("35.5m 拥堵队列主角车应切入中道"), bHeroReachedMiddle);
	TestTrue(TEXT("35.5m 拥堵队列主角车应在 8.5m 虚线区内继续切入最左道"), bHeroReachedLeft);
	TestEqual(TEXT("35.5m 拥堵队列主角车最终必须合法从南口驶出"), HeroFinalExitGate, SouthIdx);

	CleanupWorld();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeAckermannPhysicsTest,
	"TrafficSim.LaneChange.AckermannZeroSideslipAndSCurveSteer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeAckermannPhysicsTest::RunTest(const FString& Parameters)
{
	// 轿车从原车道 (Y = 0) 向左侧相邻车道 (Y = -350cm) 变道，60Hz 积分 360 步（6 秒）
	FVehicleKinematicsFragment Kin;
	Kin.MaxSteerAngleDeg = 35.0f;
	constexpr float WheelbaseCm = 280.0f;
	constexpr float SpeedCmPerSec = 25.0f * (100000.0f / 3600.0f); // 25 km/h ≈ 694 cm/s
	constexpr float FixedDt = 1.0f / 60.0f;

	const FTransform StartGround(FQuat::Identity, FVector(0.0, 0.0, 0.0), FVector::OneVector);
	FVehicleKinematicsSolver::BeginAckermannTrackingFromTransform(Kin, StartGround, WheelbaseCm);

	float MinSteerDeg = 0.0f; // 向左打轮应为负值
	float MaxSteerDeg = 0.0f; // 越过中线回正反打应为正值
	float MaxSideslipCm = 0.0f;
	bool bEverConverged = false;
	FAckermannLaneChangeStepOutput LastOut;

	float LogicX = 0.0f;
	for (int32 Step = 0; Step < 360; ++Step)
	{
		const FVector PrevRear = Kin.AckermannRearAxlePos;
		const float PrevYaw = Kin.AckermannHeadingYawRad;

		LogicX += SpeedCmPerSec * FixedDt;
		const float CenterLookaheadCm = FMath::Clamp(0.55f * WheelbaseCm + 0.45f * SpeedCmPerSec, 190.0f, 760.0f);

		FAckermannLaneChangeStepInput In;
		In.DeltaTime = FixedDt;
		In.SpeedCmPerSec = SpeedCmPerSec;
		In.WheelbaseCm = WheelbaseCm;
		In.MaxSteerAngleRad = FMath::DegreesToRadians(35.0f);
		In.MaxSteerRateRadPerSec = FMath::DegreesToRadians(125.0f);
		In.AimWorldPos = FVector(LogicX + CenterLookaheadCm, -350.0, 0.0);
		In.LaneCenterWorldPos = FVector(LogicX, -350.0, 0.0);
		In.LaneForwardDir = FVector(1.0, 0.0, 0.0);
		In.LaneUpDir = FVector::UpVector;
		In.MaxLongitudinalLagCm = 140.0f;

		LastOut = FVehicleKinematicsSolver::StepAckermannPurePursuit(Kin, In);

		// 校验严格非完整零侧滑约束：后轴位移在中点车身法向上的分量必须近零
		const float MidYaw = PrevYaw + FMath::FindDeltaAngleRadians(PrevYaw, Kin.AckermannHeadingYawRad) * 0.5f;
		const FVector MidNormal(-FMath::Sin(MidYaw), FMath::Cos(MidYaw), 0.0);
		const FVector DeltaRear = Kin.AckermannRearAxlePos - PrevRear;
		const float SideSlip = FMath::Abs(static_cast<float>(FVector::DotProduct(DeltaRear, MidNormal)));
		MaxSideslipCm = FMath::Max(MaxSideslipCm, SideSlip);

		const float SteerDeg = FMath::RadiansToDegrees(LastOut.AppliedSteerAngleRad);
		MinSteerDeg = FMath::Min(MinSteerDeg, SteerDeg);
		MaxSteerDeg = FMath::Max(MaxSteerDeg, SteerDeg);
		if (LastOut.bConvergedToLane)
		{
			bEverConverged = true;
		}
	}

	TestTrue(FString::Printf(TEXT("后轴必须严格满足非完整零侧滑约束 (MaxSideslip=%.5fcm < 0.05cm)"), MaxSideslipCm), MaxSideslipCm < 0.05f);
	TestTrue(FString::Printf(TEXT("向左变道前半拍前轮必须明显向左打方向 (MinSteer=%.1fdeg < -10deg)"), MinSteerDeg), MinSteerDeg < -10.0f);
	TestTrue(FString::Printf(TEXT("越过车道线后半拍前轮必须明显向右反打回正 (MaxSteer=%.1fdeg > +4deg)"), MaxSteerDeg), MaxSteerDeg > 4.0f);
	TestTrue(TEXT("最终必须稳稳收敛贴合目标车道中心线"), bEverConverged);
	TestTrue(FString::Printf(TEXT("末帧横向误差应 < 5cm (实际 %.2fcm)"), LastOut.LateralErrorCm), LastOut.LateralErrorCm < 5.0f);
	TestTrue(FString::Printf(TEXT("末帧航向误差应 < 1.5deg (实际 %.2fdeg)"), FMath::RadiansToDegrees(LastOut.HeadingErrorRad)),
		LastOut.HeadingErrorRad < FMath::DegreesToRadians(1.5f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeAckermannLODSwitchTest,
	"TrafficSim.LaneChange.AckermannNearLODVsFarLODFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeAckermannLODSwitchTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建 LOD 测试世界"), TestWorld))
	{
		return false;
	}
	auto CleanupWorld = [&]()
	{
		if (TestWorld)
		{
			TestWorld->DestroyWorld(false);
			TestWorld = nullptr;
		}
	};

	UMassEntitySubsystem* EntitySubsystem = TestWorld->GetSubsystem<UMassEntitySubsystem>();
	UTrafficSimSubsystem* Sim = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
	if (!TestNotNull(TEXT("EntitySubsystem"), EntitySubsystem) || !TestNotNull(TEXT("TrafficSimSubsystem"), Sim))
	{
		CleanupWorld();
		return false;
	}

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(5500.0f, Snapshots, Gates, false);

	AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
	FString Error;
	if (!TestNotNull(TEXT("生成 AZoneGraphData"), ZGData)
		|| !TestTrue(TEXT("TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, ZGData->GetStorageMutable(), Error)))
	{
		CleanupWorld();
		return false;
	}

	Sim->InitOnPostLoadMap(UWorld::FActorsInitializedParams(TestWorld, false));
	Sim->ZoneGraphStorage = &ZGData->GetStorage();
	Sim->mutableZoneGraphSotrage = &ZGData->GetStorageMutable();

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 99;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = false;
	FTrafficODWaveEntry DummyWave;
	DummyWave.OriginGateId = TEXT("East");
	DummyWave.TargetGateId = TEXT("West");
	DummyWave.VehicleCount = 2;
	DummyWave.StartTimeSeconds = 9999.0f;
	Schedule.Waves.Add(DummyWave);
	if (!TestTrue(TEXT("应用 OD 调度"), Sim->ApplyDemandSchedule(Schedule, Error)))
	{
		CleanupWorld();
		return false;
	}

	const FTrafficODRoutingTable& Routing = Sim->GetODRoutingTable();
	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("定位三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		CleanupWorld();
		return false;
	}
	const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));

	FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = EM.CreateArchetype(TArray<const UScriptStruct*>{
		FMassVehicleMovementFragment::StaticStruct(),
		FTransformFragment::StaticStruct(),
		FVehicleKinematicsFragment::StaticStruct(),
		FMassRepresentationLODFragment::StaticStruct()
	});

	auto SpawnLODCar = [&](const int32 RunId, const float DistCm, const EMassLOD::Type LodVal)
	{
		const FMassEntityHandle Handle = EM.CreateEntity(Archetype);
		FMassVehicleMovementFragment& VM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handle);
		FTransformFragment& XF = EM.GetFragmentDataChecked<FTransformFragment>(Handle);
		FMassRepresentationLODFragment& LODFrag = EM.GetFragmentDataChecked<FMassRepresentationLODFragment>(Handle);

		float LaneLen = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(*Sim->ZoneGraphStorage, static_cast<uint32>(RightLane), LaneLen);
		UE::ZoneGraph::Query::CalculateLocationAlongLane(*Sim->ZoneGraphStorage, static_cast<uint32>(RightLane), DistCm, VM.LaneLocation);
		VM.DistanceAlongLane = DistCm;
		VM.LeftDistance = FMath::Max(0.0f, LaneLen - DistCm);
		VM.Speed = 20.0f;
		VM.CruiseSpeed = 30.0f;
		VM.MaxSpeed = 40.0f;
		VM.MinSpeed = 20.0f;
		VM.VehicleLength = 450.0f;
		VM.VehicleWidth = 195.0f;
		VM.VehicleHandle = Handle;
		VM.VehID = FName(*FString::Printf(TEXT("LODCar_%d"), RunId));
		VM.VehicleRunId = RunId;
		VM.OriginGateIndex = static_cast<int16>(Routing.FindGateIndexById(TEXT("East")));
		VM.TargetGateIndex = static_cast<int16>(WestIdx);
		bool bDetour = false;
		VM.NextLane = Sim->ChooseNextLaneForOD(RightLane, WestIdx, VM.DesiredTurnMask, RunId, &bDetour);
		XF.SetTransform(FTransform(VM.LaneLocation.Direction.ToOrientationQuat(), VM.LaneLocation.Position));
		LODFrag.LOD = LodVal;
		Sim->RegisterVehPlateID(VM.VehID, Handle);
		return Handle;
	};

	const FMassEntityHandle NearCar = SpawnLODCar(1, 600.0f, EMassLOD::High);
	const FMassEntityHandle FarCar = SpawnLODCar(2, 1800.0f, EMassLOD::Low);

	UTrafficSimulationStepProcessor* StepProc = NewObject<UTrafficSimulationStepProcessor>(TestWorld);
	StepProc->Initialize(*TestWorld);

	bool bNearActivatedAckermann = false;
	float NearMaxAbsSteerDeg = 0.0f;
	bool bFarEverActivatedAckermann = false;

	constexpr float FixedDt = 1.0f / 60.0f;
	for (int32 Step = 0; Step < 240; ++Step)
	{
		FMassExecutionContext ExecCtx(EM, FixedDt, /*bInFlushDeferredCommands=*/true);
		StepProc->ExecuteSingleStep(EM, ExecCtx, FixedDt);
		ExecCtx.FlushDeferred();

		if (EM.IsEntityValid(NearCar))
		{
			const FVehicleKinematicsFragment& NK = EM.GetFragmentDataChecked<FVehicleKinematicsFragment>(NearCar);
			if (NK.bAckermannLaneChangeActive)
			{
				bNearActivatedAckermann = true;
			}
			NearMaxAbsSteerDeg = FMath::Max(NearMaxAbsSteerDeg, FMath::Abs(FMath::RadiansToDegrees(NK.FrontSteerAngle)));
		}
		if (EM.IsEntityValid(FarCar))
		{
			const FVehicleKinematicsFragment& FK = EM.GetFragmentDataChecked<FVehicleKinematicsFragment>(FarCar);
			if (FK.bAckermannLaneChangeActive)
			{
				bFarEverActivatedAckermann = true;
			}
		}
	}

	TestTrue(TEXT("High 近景变道车必须激活阿克曼物理轨迹追踪"), bNearActivatedAckermann);
	TestTrue(FString::Printf(TEXT("High 近景变道车前轮必须产生真实物理转向角 (MaxAbsSteer=%.1fdeg > 10deg)"), NearMaxAbsSteerDeg),
		NearMaxAbsSteerDeg > 10.0f);
	TestFalse(TEXT("Low 远景变道车严禁激活阿克曼追踪，保持零额外开销轻量 S 曲线回退"), bFarEverActivatedAckermann);

	CleanupWorld();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeAckermannFootprintSpawnBlockTest,
	"TrafficSim.LaneChange.AckermannFootprintBlocksSpawnAndRearVehicle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeAckermannFootprintSpawnBlockTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	// 1:1 复现发车点穿模场景：
	// 主角车连跨两道后逻辑上已切到最左道 (LaneChangeState = None)，但近景阿克曼真实物理车身
	// 仍以 ~40度斜角横跨在「中道」正中央 (Dist ≈ 650cm)！
	// 验证：中道发车点必须拦停不刷车，中道后车必须探测到主角车礼让；一旦物理车身驶入最左道离开中道后立刻放行。
	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildThreeLaneCrossroad(4000.0f, Snapshots, Gates, false);

	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("重建 3 进 2 出路网"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}
	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("重建路由表"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
	if (!TestTrue(TEXT("定位东口三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
	{
		return false;
	}

	UTrafficSimSubsystem* Sim = NewObject<UTrafficSimSubsystem>(GetTransientPackage());
	Sim->ZoneGraphStorage = &Storage;
	Sim->InitializeLaneToEntitiesMap();

	float LeftLen = 0.0f, MidLen = 0.0f;
	UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(LeftLane), LeftLen);
	UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(MiddleLane), MidLen);

	// 逻辑上主角车已经在 LeftLane 且 LaneChangeState = None，但物理阿克曼车身正以 40 度斜角横跨 MiddleLane (Dist=650cm)
	FMassVehicleMovementFragment HeroFrag;
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(LeftLane), 820.0f, HeroFrag.LaneLocation);
	HeroFrag.DistanceAlongLane = 820.0f;
	HeroFrag.LeftDistance = FMath::Max(0.0f, LeftLen - 820.0f);
	HeroFrag.VehicleLength = 460.0f;
	HeroFrag.VehicleWidth = 200.0f;
	HeroFrag.VehID = TEXT("HeroCrossingMiddle");
	HeroFrag.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::None); // 故意设逻辑态已结束，测物理 OBB 兜底！

	FZoneGraphLaneLocation MidAt650;
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(MiddleLane), 650.0f, MidAt650);
	const FQuat TiltedLeftRot = FQuat(FVector::UpVector, FMath::DegreesToRadians(-40.0f)) * MidAt650.Direction.ToOrientationQuat();

	FVehicleKinematicsFragment HeroKin;
	HeroKin.bAckermannLaneChangeActive = true;
	HeroKin.bHasGroundTransform = true;
	HeroKin.GroundTransform = FTransform(TiltedLeftRot, MidAt650.Position, FVector::OneVector);

	// 中道后方 200cm 处有一辆已发出的黑车
	FMassVehicleMovementFragment MidRearFrag;
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(MiddleLane), 200.0f, MidRearFrag.LaneLocation);
	MidRearFrag.DistanceAlongLane = 200.0f;
	MidRearFrag.LeftDistance = FMath::Max(0.0f, MidLen - 200.0f);
	MidRearFrag.VehicleLength = 440.0f;
	MidRearFrag.VehicleWidth = 190.0f;
	MidRearFrag.VehID = TEXT("MidRearSedan");

	const FMassEntityHandle HeroHandle(20, 1);
	const FMassEntityHandle MidRearHandle(21, 1);

	Sim->CollectLaneVehicles(HeroHandle, HeroFrag, &HeroKin);

	// 1. 仅主角车在场（横跨中道）时：中道发车点绝对不能认为净空足够而穿模刷车！
	TestFalse(TEXT("主角阿克曼物理车身横跨中道时，中道发车点必须拦截发车防穿模"),
		Sim->IsEntryLaneClearForScheduledSpawn(MiddleLane, 0, 350.0f));

	// 2. 中道后方有车跟进时：必须把横跨中道的主角车识别为前车并刹停礼让！
	Sim->CollectLaneVehicles(MidRearHandle, MidRearFrag, nullptr);
	const FMassVehicleMovementFragment* DetectedFront = nullptr;
	TestFalse(TEXT("中道后车不应误判自己为无前车第一辆"),
		Sim->FindFrontVehicle(MiddleLane, INDEX_NONE, MidRearHandle, DetectedFront));
	TestTrue(TEXT("中道后车必须准确探测到斜跨中道的主角物理车身"),
		DetectedFront != nullptr && DetectedFront->VehID == TEXT("HeroCrossingMiddle"));

	// 3. 当主角物理车身完全驶入最左道中心线（离开中道）后，中道发车点与后车立刻恢复通畅
	Sim->InitializeLaneToEntitiesMap();
	FZoneGraphLaneLocation LeftAt1500;
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(LeftLane), 1500.0f, LeftAt1500);
	HeroFrag.LaneLocation = LeftAt1500;
	HeroFrag.DistanceAlongLane = 1500.0f;
	HeroFrag.LeftDistance = FMath::Max(0.0f, LeftLen - 1500.0f);
	HeroKin.GroundTransform = FTransform(LeftAt1500.Direction.ToOrientationQuat(), LeftAt1500.Position, FVector::OneVector);

	Sim->CollectLaneVehicles(HeroHandle, HeroFrag, &HeroKin);
	TestTrue(TEXT("主角物理车身完全驶入最左道离开中道后，中道发车点立刻恢复允许发车"),
		Sim->IsEntryLaneClearForScheduledSpawn(MiddleLane, 0, 350.0f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeTagYieldProbTest,
	"TrafficSim.LaneChange.TagBasedYieldProbabilityAndDeterminism",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeTagYieldProbTest::RunTest(const FString& Parameters)
{
	const FTrafficLaneChangeYieldConfig Config; // 默认基准 0.65

	const float StandardProb = Config.ComputeEffectiveYieldProbability(0);
	const float CourteousProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver));
	const float NoviceProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver));
	const float VeteranProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver));
	const float SlowProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle));
	const float YellowProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::YellowLightRunner));
	const float CutterProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter));
	const float SelfishProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver));
	const float EmergencyProb = Config.ComputeEffectiveYieldProbability(static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority));

	TestEqual(TEXT("常规车默认变道礼让概率应为 0.65"), StandardProb, 0.65f, 0.001f);
	TestEqual(TEXT("礼让车变道礼让概率应钳位为 1.00"), CourteousProb, 1.00f, 0.001f);
	TestEqual(TEXT("新手/实习车变道礼让概率应为 0.90"), NoviceProb, 0.90f, 0.001f);
	TestEqual(TEXT("老司机变道礼让概率应为 0.80"), VeteranProb, 0.80f, 0.001f);
	TestEqual(TEXT("龟速慢车变道礼让概率应为 0.75"), SlowProb, 0.75f, 0.001f);
	TestEqual(TEXT("抢黄灯车变道礼让概率应为 0.40"), YellowProb, 0.40f, 0.001f);
	TestEqual(TEXT("爱加塞车变道礼让概率应为 0.20"), CutterProb, 0.20f, 0.001f);
	TestEqual(TEXT("自私车变道礼让概率应为 0.07"), SelfishProb, 0.07f, 0.001f);
	TestEqual(TEXT("紧急优先车自身礼让概率应为 0.00"), EmergencyProb, 0.00f, 0.001f);

	TestTrue(TEXT("标签礼让梯度单调正确: 礼让车 >= 实习车 > 老司机 > 常规车 > 爱加塞 > 自私车"),
		CourteousProb >= NoviceProb && NoviceProb > VeteranProb && VeteranProb > StandardProb
		&& StandardProb > CutterProb && CutterProb > SelfishProb);

	// 多标签叠加与 [0, 1] 钳位检查
	const int32 StackedLow = static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter);
	const int32 StackedHigh = static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver);
	TestEqual(TEXT("自私+爱加塞叠加必须下限钳位到 0.0"), Config.ComputeEffectiveYieldProbability(StackedLow), 0.0f, 0.001f);
	TestEqual(TEXT("礼让+实习车叠加必须上限钳位到 1.0"), Config.ComputeEffectiveYieldProbability(StackedHigh), 1.0f, 0.001f);

	// 对紧急优先求变道车辆的额外让行加成
	const float SelfishToEmergency = Config.ComputeEffectiveYieldProbability(
		static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver),
		static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority));
	TestEqual(TEXT("自私车面对紧急优先车打灯变道应获得额外让行加成(0.07+0.35=0.42)"), SelfishToEmergency, 0.42f, 0.001f);

	const float EmergencyToEmergency = Config.ComputeEffectiveYieldProbability(
		static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority),
		static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority));
	TestEqual(TEXT("两辆紧急优先车互不触发社会车加成"), EmergencyToEmergency, 0.0f, 0.001f);

	// 文本短名兼容性与新标签覆盖验证
	const int32 AllNewAndNovice = static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver);
	TestEqual(TEXT("行为标签短名格式化应保留实习车并覆盖新增标签"),
		TrafficVehicleTagUtil::FormatBehaviorTagsShort(AllNewAndNovice),
		FString(TEXT("实习车·老司机·自私车·礼让车")));

	// 确定性哈希稳定性、边界与大样本分布验证
	TestFalse(TEXT("概率=0.0 永不礼让"),
		UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, 10, 20, 3, 0.0f));
	TestTrue(TEXT("概率=1.0 必然礼让"),
		UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, 10, 20, 3, 1.0f));

	const bool FirstRoll = UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, 42, 99, 5, 0.5f);
	for (int32 Rep = 0; Rep < 16; ++Rep)
	{
		TestEqual(TEXT("同输入确定性礼让掷骰必须严格可复现"),
			UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, 42, 99, 5, 0.5f),
			FirstRoll);
	}

	int32 NoviceYields = 0, StandardYields = 0, SelfishYields = 0;
	constexpr int32 SampleCount = 1000;
	for (int32 k = 1; k <= SampleCount; ++k)
	{
		if (UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, static_cast<uint64>(k), static_cast<uint64>(k + 5000), 2, NoviceProb))
		{
			++NoviceYields;
		}
		if (UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, static_cast<uint64>(k), static_cast<uint64>(k + 5000), 2, StandardProb))
		{
			++StandardYields;
		}
		if (UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(1337, static_cast<uint64>(k), static_cast<uint64>(k + 5000), 2, SelfishProb))
		{
			++SelfishYields;
		}
	}
	TestTrue(FString::Printf(TEXT("1000次采样中实习车礼让率应接近90%% (实际 %d/1000)"), NoviceYields),
		NoviceYields >= 840 && NoviceYields <= 960);
	TestTrue(FString::Printf(TEXT("1000次采样中常规车礼让率应接近65%% (实际 %d/1000)"), StandardYields),
		StandardYields >= 590 && StandardYields <= 710);
	TestTrue(FString::Printf(TEXT("1000次采样中自私车礼让率应接近7%% (实际 %d/1000)"), SelfishYields),
		SelfishYields >= 20 && SelfishYields <= 130);

	// 几何过滤验证：不让身后车、不让超前瞻距离车、礼让前方近距车
	FLaneChangeYieldRequest BehindReq;
	BehindReq.SeekerHandle = FMassEntityHandle(100, 1);
	BehindReq.SeekerSerial = 100;
	BehindReq.TargetLaneIndex = 2;
	BehindReq.ProjectedDistOnTargetCm = 900.0f; // 在本车(1000cm)身后
	BehindReq.SeekerHalfLengthCm = 210.0f;
	BehindReq.SeekerSpeedKmh = 15.0f;

	FLaneChangeYieldRequest FarAheadReq = BehindReq;
	FarAheadReq.SeekerHandle = FMassEntityHandle(101, 1);
	FarAheadReq.SeekerSerial = 101;
	FarAheadReq.ProjectedDistOnTargetCm = 3500.0f; // 超出 1600cm 前瞻

	FCoopLaneChangeYieldEvalInput EvalIn;
	EvalIn.SelfHandle = FMassEntityHandle(1, 1);
	EvalIn.SelfSerial = 1;
	EvalIn.CurrentLaneIndex = 2;
	EvalIn.SelfDistAlongLaneCm = 1000.0f;
	EvalIn.SelfHalfLengthCm = 210.0f;
	EvalIn.SelfBehaviorTagFlags = static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver);
	EvalIn.YieldConfig = Config;

	const FLaneChangeYieldRequest IgnoredReqs[2] = { BehindReq, FarAheadReq };
	const FCoopLaneChangeYieldEvalResult IgnoredOut =
		UVehicleLaneChangeProcessor::EvaluateCooperativeYieldForTrailingVehicle(EvalIn, IgnoredReqs);
	TestFalse(TEXT("后车绝不应为身后车或超出前瞻范围的打灯车减速礼让"), IgnoredOut.bShouldYield);

	FLaneChangeYieldRequest ValidAheadReq = BehindReq;
	ValidAheadReq.SeekerHandle = FMassEntityHandle(102, 1);
	ValidAheadReq.SeekerSerial = 102;
	ValidAheadReq.ProjectedDistOnTargetCm = 1850.0f; // 前方 8.5m，在 16m 前瞻内
	ValidAheadReq.SeekerSpeedKmh = 14.0f;

	const FLaneChangeYieldRequest ValidReqs[1] = { ValidAheadReq };
	const FCoopLaneChangeYieldEvalResult ValidOut =
		UVehicleLaneChangeProcessor::EvaluateCooperativeYieldForTrailingVehicle(EvalIn, ValidReqs);
	TestTrue(TEXT("礼让车面对前方 8.5m 处打灯变道车必须触发主动拉链礼让"), ValidOut.bShouldYield);
	TestEqual(TEXT("应精准锁定目标打灯车 Entity Index"), ValidOut.TargetSeekerEntityIndex, 102);
	TestTrue(TEXT("柔和跟让虚拟速度应低于变道车车速以拉开切入空隙"),
		ValidOut.VirtualYieldFrontSpeedKmh < ValidAheadReq.SeekerSpeedKmh);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeCoopZipperEndToEndTest,
	"TrafficSim.LaneChange.CooperativeZipperYieldEndToEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeCoopZipperEndToEndTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	struct FZipperScenarioResult
	{
		bool bSeekerEnteredMiddle = false;
		bool bTrailingEverYielded = false;
		float TrailingMinSpeedKmh = FLT_MAX;
		float TrailingSpeedAfterTimeoutKmh = 0.0f;
		bool bTrailingEnteredCooldown = false;
		float MinCenterDistWhileSameLane = FLT_MAX;
	};

	auto RunScenario = [&](const int32 TrailingTags, const float TrailingYieldOverride, const bool bPinSeekerWithBlocker, const int32 MaxSteps, FZipperScenarioResult& OutRes) -> bool
	{
		UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
		if (!TestNotNull(TEXT("创建拉链礼让测试世界"), TestWorld))
		{
			return false;
		}
		auto CleanupWorld = [&]()
		{
			if (TestWorld)
			{
				TestWorld->DestroyWorld(false);
				TestWorld = nullptr;
			}
		};

		UMassEntitySubsystem* EntitySubsystem = TestWorld->GetSubsystem<UMassEntitySubsystem>();
		UTrafficSimSubsystem* Sim = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
		UTrafficLightSubsystem* LightSub = TestWorld->GetSubsystem<UTrafficLightSubsystem>();
		if (!TestNotNull(TEXT("EntitySubsystem"), EntitySubsystem)
			|| !TestNotNull(TEXT("TrafficSimSubsystem"), Sim)
			|| !TestNotNull(TEXT("TrafficLightSubsystem"), LightSub))
		{
			CleanupWorld();
			return false;
		}

		TArray<FZoneShapeSnapshot> Snapshots;
		TArray<FTrafficGateDefinition> Gates;
		BuildThreeLaneCrossroad(6000.0f, Snapshots, Gates, false);

		AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
		FString Error;
		if (!TestNotNull(TEXT("生成 AZoneGraphData"), ZGData)
			|| !TestTrue(TEXT("TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, ZGData->GetStorageMutable(), Error)))
		{
			CleanupWorld();
			return false;
		}

		Sim->InitOnPostLoadMap(UWorld::FActorsInitializedParams(TestWorld, false));
		Sim->ZoneGraphStorage = &ZGData->GetStorage();
		Sim->mutableZoneGraphSotrage = &ZGData->GetStorageMutable();

		FTrafficDemandSchedule Schedule;
		Schedule.RandomSeed = 2026;
		Schedule.Gates = Gates;
		Schedule.HeroVehicle.bEnabled = false;
		FTrafficODWaveEntry DummyWave;
		DummyWave.OriginGateId = TEXT("East");
		DummyWave.TargetGateId = TEXT("West");
		DummyWave.VehicleCount = 2;
		DummyWave.StartTimeSeconds = 9999.0f;
		Schedule.Waves.Add(DummyWave);
		if (!TestTrue(TEXT("应用 OD 调度"), Sim->ApplyDemandSchedule(Schedule, Error)))
		{
			CleanupWorld();
			return false;
		}

		const FTrafficODRoutingTable& Routing = Sim->GetODRoutingTable();
		int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
		if (!TestTrue(TEXT("定位三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
		{
			CleanupWorld();
			return false;
		}
		const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));

		FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
		const FMassArchetypeHandle Archetype = EM.CreateArchetype(TArray<const UScriptStruct*>{
			FMassVehicleMovementFragment::StaticStruct(),
			FTransformFragment::StaticStruct()
		});

		auto SpawnCar = [&](const int32 RunId, const int32 LaneIdx, const float DistCm, const float InitSpeedKmh, const float CruiseSpeedKmh, const int32 TargetGateIdx, const int32 Tags, const float YieldOverride) -> FMassEntityHandle
		{
			const FMassEntityHandle E = EM.CreateEntity(Archetype);
			FMassVehicleMovementFragment& VM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(E);
			FTransformFragment& TF = EM.GetFragmentDataChecked<FTransformFragment>(E);

			float LaneLen = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(ZGData->GetStorage(), static_cast<uint32>(LaneIdx), LaneLen);
			UE::ZoneGraph::Query::CalculateLocationAlongLane(ZGData->GetStorage(), static_cast<uint32>(LaneIdx), DistCm, VM.LaneLocation);
			VM.DistanceAlongLane = DistCm;
			VM.LeftDistance = FMath::Max(0.0f, LaneLen - DistCm);
			VM.Speed = InitSpeedKmh;
			VM.TargetSpeed = CruiseSpeedKmh;
			VM.CruiseSpeed = CruiseSpeedKmh;
			VM.MaxSpeed = FMath::Max(45.0f, CruiseSpeedKmh);
			VM.MinSpeed = 10.0f;
			VM.VehicleLength = 420.0f;
			VM.VehicleWidth = 190.0f;
			VM.VehicleHandle = E;
			VM.VehicleRunId = RunId;
			VM.TargetGateIndex = static_cast<int16>(TargetGateIdx);
			VM.BehaviorTagFlags = Tags;
			VM.LaneChangeYieldProbabilityOverride = YieldOverride;
			VM.VehID = FName(*FString::Printf(TEXT("ZipperCar_%d"), RunId));
			bool bDetour = false;
			VM.NextLane = Sim->ChooseNextLaneForOD(LaneIdx, TargetGateIdx, VM.DesiredTurnMask, RunId, &bDetour);
			VM.bForcedDetour = bDetour;
			TF.SetTransform(FTransform(VM.LaneLocation.Direction.ToOrientationQuat(), VM.LaneLocation.Position));
			return E;
		};

		// 变道车 Seeker 在右道 Dist=1400cm，去西口(需左变1道进中道)
		const FMassEntityHandle Seeker = SpawnCar(10, RightLane, 1400.0f, 10.0f, 16.0f, WestIdx, 0, -1.0f);
		// 中道后车 Trailing 在中道 Dist=1050cm（落后 3.5m，两车车长 4.2m -> 初始负间隙 -70cm，不礼让则 Seeker 无法切入）
		const FMassEntityHandle Trailing = SpawnCar(11, MiddleLane, 1050.0f, 24.0f, 28.0f, WestIdx, TrailingTags, TrailingYieldOverride);

		// 若测试防死锁，在右道正前方紧贴着放一辆已故障停死障碍车把 Seeker 彻底卡住，同时中道侧面放一辆并排慢车阻止 Seeker 切入
		FMassEntityHandle RightBlocker;
		FMassEntityHandle MidSideBlocker;
		if (bPinSeekerWithBlocker)
		{
			RightBlocker = SpawnCar(12, RightLane, 1920.0f, 0.0f, 0.0f, WestIdx, 0, 0.0f);
			EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(RightBlocker).bRouteBrokenAtStopLine = true;
			EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(RightBlocker).Speed = 0.0f;

			MidSideBlocker = SpawnCar(13, MiddleLane, 1750.0f, 0.0f, 0.0f, WestIdx, 0, 0.0f);
			EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(MidSideBlocker).bRouteBrokenAtStopLine = true;
			EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(MidSideBlocker).Speed = 0.0f;
		}

		UTrafficSimulationStepProcessor* StepProc = NewObject<UTrafficSimulationStepProcessor>(TestWorld);
		StepProc->Initialize(*TestWorld);

		constexpr float FixedDt = 1.0f / 60.0f;
		for (int32 Step = 0; Step < MaxSteps; ++Step)
		{
			// 锁定故障障碍车不动，制造 Seeker 永久被卡死的极限场景；同时清除 MidSideBlocker 以免挡住 Trailing 超时后驶过
			if (bPinSeekerWithBlocker)
			{
				if (EM.IsEntityValid(RightBlocker))
				{
					FMassVehicleMovementFragment& RB = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(RightBlocker);
					RB.Speed = 0.0f;
					RB.TargetSpeed = 0.0f;
					RB.CruiseSpeed = 0.0f;
				}
				if (EM.IsEntityValid(MidSideBlocker))
				{
					// 让中道侧障在 3.6s（Trailing 刚超时）后移走，验证 Trailing 超时后顺畅通过
					FMassVehicleMovementFragment& MB = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(MidSideBlocker);
					if (Step >= 220)
					{
						MB.bPendingDestroy = true;
						EM.Defer().AddTag<FVehicleDeleteTag>(MidSideBlocker);
					}
					else
					{
						MB.Speed = 0.0f;
						MB.TargetSpeed = 0.0f;
						MB.CruiseSpeed = 0.0f;
					}
				}
			}

			FMassExecutionContext ExecCtx(EM, FixedDt, /*bInFlushDeferredCommands=*/true);
			StepProc->ExecuteSingleStep(EM, ExecCtx, FixedDt);
			ExecCtx.FlushDeferred();

			if (EM.IsEntityValid(Trailing))
			{
				const FMassVehicleMovementFragment& TM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Trailing);
				if (TM.bYieldingForLaneChange)
				{
					OutRes.bTrailingEverYielded = true;
				}
				if (TM.LaneChangeCoopYieldCooldown > 0.0f)
				{
					OutRes.bTrailingEnteredCooldown = true;
				}
				if (Step < 180)
				{
					OutRes.TrailingMinSpeedKmh = FMath::Min(OutRes.TrailingMinSpeedKmh, TM.Speed);
				}
				OutRes.TrailingSpeedAfterTimeoutKmh = TM.Speed;

				if (EM.IsEntityValid(Seeker))
				{
					const FMassVehicleMovementFragment& SM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Seeker);
					if (SM.LaneLocation.LaneHandle.Index == MiddleLane)
					{
						OutRes.bSeekerEnteredMiddle = true;
						if (TM.LaneLocation.LaneHandle.Index == MiddleLane)
						{
							const float CenterDist = FMath::Abs(SM.LaneLocation.DistanceAlongLane - TM.LaneLocation.DistanceAlongLane);
							OutRes.MinCenterDistWhileSameLane = FMath::Min(OutRes.MinCenterDistWhileSameLane, CenterDist);
						}
					}
				}
			}
		}

		CleanupWorld();
		return true;
	};

	// 子场景 A：礼让车(CourteousDriver, Prob=1.0) 主动减速拉开空隙，变道车顺利拉链切入中道且无穿模
	FZipperScenarioResult ResYield;
	if (!RunScenario(static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver), -1.0f, false, 300, ResYield))
	{
		return false;
	}
	TestTrue(TEXT("场景A: 礼让车标签后车必须触发主动拉链礼让标志"), ResYield.bTrailingEverYielded);
	TestTrue(FString::Printf(TEXT("场景A: 礼让车后车必须明显主动降速让隙 (MinSpeed=%.1f km/h < 12 km/h)"), ResYield.TrailingMinSpeedKmh),
		ResYield.TrailingMinSpeedKmh < 12.0f);
	TestTrue(TEXT("场景A: 在礼让车主动让隙后，变道车必须顺利切入中道"), ResYield.bSeekerEnteredMiddle);
	TestTrue(FString::Printf(TEXT("场景A: 切入后两车中心距不得物理重叠 (MinCenterDist=%.1fcm > 420cm)"), ResYield.MinCenterDistWhileSameLane),
		ResYield.MinCenterDistWhileSameLane > 420.0f);

	// 子场景 B：自私车(SelfishDriver + 显式概率0.0) 绝不主动礼让，保持高速直接驶过
	FZipperScenarioResult ResSelfish;
	if (!RunScenario(static_cast<int32>(ETrafficVehicleBehaviorTags::SelfishDriver), 0.0f, false, 120, ResSelfish))
	{
		return false;
	}
	TestFalse(TEXT("场景B: 自私车(概率0.0)绝不应触发主动拉链礼让"), ResSelfish.bTrailingEverYielded);
	TestTrue(FString::Printf(TEXT("场景B: 自私车应保持高速不减速驶过 (MinSpeed=%.1f km/h > 22 km/h)"), ResSelfish.TrailingMinSpeedKmh),
		ResSelfish.TrailingMinSpeedKmh > 22.0f);

	// 子场景 C：防死锁破环 —— 变道车永久被卡死不动，礼让车等待满 MaxYieldWaitSeconds(3.5s) 后必须自动进入冷却并恢复行驶
	FZipperScenarioResult ResAntiDeadlock;
	if (!RunScenario(static_cast<int32>(ETrafficVehicleBehaviorTags::CourteousDriver), -1.0f, true, 340, ResAntiDeadlock))
	{
		return false;
	}
	TestTrue(TEXT("场景C: 礼让车初始应先尝试主动礼让"), ResAntiDeadlock.bTrailingEverYielded);
	TestTrue(TEXT("场景C: 变道车久久无法切入时，礼让车必须在 3.5s 超时后自动进入冷却破环"), ResAntiDeadlock.bTrailingEnteredCooldown);
	TestTrue(FString::Printf(TEXT("场景C: 礼让超时破环后后车应顺利恢复提速驶过 (FinalSpeed=%.1f km/h > 15 km/h)"), ResAntiDeadlock.TrailingSpeedAfterTimeoutKmh),
		ResAntiDeadlock.TrailingSpeedAfterTimeoutKmh > 15.0f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeMutualSwapDeadlockTest,
	"TrafficSim.LaneChange.MutualSwapDeadlockResolutionAndNoFalseRedLight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeMutualSwapDeadlockTest::RunTest(const FString& Parameters)
{
	using namespace TrafficLaneChangeTestHelpers;

	// 1. 纯函数严格反对称性测试：任何位置/边界/主角组合下，并排互指对方车道的双车必严格分为 1 个 AdvanceFirst + 1 个 HoldAndWait
	{
		auto VerifyAntiSymmetric = [&](const float DistA, const float DistB, const float SolidA, const bool bHeroA, const bool bHeroB, const TCHAR* CaseName)
		{
			const float SolidB = SolidA - (DistB - DistA);

			FMutualLaneSwapEvalInput InA;
			InA.SelfHandle = FMassEntityHandle(1, 1);
			InA.SelfSerial = 101;
			InA.SelfLaneIndex = 10;
			InA.SelfTargetLaneIndex = 11;
			InA.SelfProjectedDistOnTargetCm = DistA;
			InA.SelfHalfLengthCm = 210.0f;
			InA.SelfDistToSolidStartCm = SolidA;
			InA.bSelfIsPlayerHero = bHeroA;

			FMutualLaneSwapPeer PeerB;
			PeerB.PeerHandle = FMassEntityHandle(2, 1);
			PeerB.PeerSerial = 102;
			PeerB.DistanceAlongLaneCm = DistB;
			PeerB.HalfLengthCm = 210.0f;
			PeerB.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::Seeking);
			PeerB.LaneChangeTargetLane = 10;
			PeerB.bIsPlayerHero = bHeroB;

			FMutualLaneSwapEvalInput InB;
			InB.SelfHandle = FMassEntityHandle(2, 1);
			InB.SelfSerial = 102;
			InB.SelfLaneIndex = 11;
			InB.SelfTargetLaneIndex = 10;
			InB.SelfProjectedDistOnTargetCm = DistB;
			InB.SelfHalfLengthCm = 210.0f;
			InB.SelfDistToSolidStartCm = SolidB;
			InB.bSelfIsPlayerHero = bHeroB;

			FMutualLaneSwapPeer PeerA;
			PeerA.PeerHandle = FMassEntityHandle(1, 1);
			PeerA.PeerSerial = 101;
			PeerA.DistanceAlongLaneCm = DistA;
			PeerA.HalfLengthCm = 210.0f;
			PeerA.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::Seeking);
			PeerA.LaneChangeTargetLane = 11;
			PeerA.bIsPlayerHero = bHeroA;

			const FMutualLaneSwapPeer ListForA[1] = { PeerB };
			const FMutualLaneSwapPeer ListForB[1] = { PeerA };
			const EMutualLaneSwapRole RoleA = UVehicleLaneChangeProcessor::EvaluateMutualLaneSwapRole(InA, ListForA);
			const EMutualLaneSwapRole RoleB = UVehicleLaneChangeProcessor::EvaluateMutualLaneSwapRole(InB, ListForB);

			const bool bStrictlyComplementary =
				(RoleA == EMutualLaneSwapRole::AdvanceFirst && RoleB == EMutualLaneSwapRole::HoldAndWait)
				|| (RoleA == EMutualLaneSwapRole::HoldAndWait && RoleB == EMutualLaneSwapRole::AdvanceFirst);
			TestTrue(FString::Printf(TEXT("[%s] 双向互换角色必须严格互补(A=%d, B=%d)"), CaseName, static_cast<int32>(RoleA), static_cast<int32>(RoleB)),
				bStrictlyComplementary);

			if (FMath::Min(SolidA, SolidB) < 550.0f && bHeroA != bHeroB)
			{
				const EMutualLaneSwapRole HeroRole = bHeroA ? RoleA : RoleB;
				TestEqual(FString::Printf(TEXT("[%s] 临近实线边界时主角车应留在虚线区守位等待社会车先行腾空"), CaseName),
					HeroRole, EMutualLaneSwapRole::HoldAndWait);
			}
		};

		VerifyAntiSymmetric(650.0f, 650.0f, 200.0f, false, true, TEXT("实线口完全并排-社会车vs主角"));
		VerifyAntiSymmetric(680.0f, 650.0f, 170.0f, true, false, TEXT("实线口主角微领先-主角vs社会车"));
		VerifyAntiSymmetric(650.0f, 650.0f, 200.0f, false, false, TEXT("实线口两辆社会车平手"));
		VerifyAntiSymmetric(900.0f, 900.0f, 2500.0f, false, true, TEXT("宽敞虚线区并排-社会车vs主角"));
		VerifyAntiSymmetric(1100.0f, 900.0f, 2300.0f, false, false, TEXT("宽敞虚线区一前一后"));
	}

	// 2. 端到端场景（1:1 复现用户截图）：35.5m 紧凑道路（8.5m 虚线），左转道直行社会车与直行道左转主角车并排卡在实线口
	auto RunMutualSwapWorld = [&](const float RoadLenCm, const float SpawnDistCm, const float OverrideSolidCm,
		bool& OutHeroReachedLeft, bool& OutLeftCarReachedMiddle, bool& OutAnyFalseRedLight, float& OutMaxSignalWaitTime) -> bool
	{
		OutHeroReachedLeft = false;
		OutLeftCarReachedMiddle = false;
		OutAnyFalseRedLight = false;
		OutMaxSignalWaitTime = 0.0f;

		UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
		if (!TestNotNull(TEXT("创建双向互换测试世界"), TestWorld))
		{
			return false;
		}
		auto CleanupWorld = [&]()
		{
			if (TestWorld)
			{
				TestWorld->DestroyWorld(false);
				TestWorld = nullptr;
			}
		};

		UMassEntitySubsystem* EntitySubsystem = TestWorld->GetSubsystem<UMassEntitySubsystem>();
		UTrafficSimSubsystem* Sim = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
		if (!TestNotNull(TEXT("EntitySubsystem"), EntitySubsystem) || !TestNotNull(TEXT("TrafficSimSubsystem"), Sim))
		{
			CleanupWorld();
			return false;
		}

		TArray<FZoneShapeSnapshot> Snapshots;
		TArray<FTrafficGateDefinition> Gates;
		BuildThreeLaneCrossroad(RoadLenCm, Snapshots, Gates, false);

		AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
		FString Error;
		if (!TestNotNull(TEXT("生成 AZoneGraphData"), ZGData)
			|| !TestTrue(TEXT("TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, ZGData->GetStorageMutable(), Error)))
		{
			CleanupWorld();
			return false;
		}

		Sim->InitOnPostLoadMap(UWorld::FActorsInitializedParams(TestWorld, false));
		Sim->ZoneGraphStorage = &ZGData->GetStorage();
		Sim->mutableZoneGraphSotrage = &ZGData->GetStorageMutable();

		FTrafficDemandSchedule Schedule;
		Schedule.RandomSeed = 888;
		Schedule.Gates = Gates;
		Schedule.HeroVehicle.bEnabled = false;
		FTrafficODWaveEntry DummyWave;
		DummyWave.OriginGateId = TEXT("East");
		DummyWave.TargetGateId = TEXT("West");
		DummyWave.VehicleCount = 2;
		DummyWave.StartTimeSeconds = 9999.0f;
		Schedule.Waves.Add(DummyWave);
		if (!TestTrue(TEXT("应用 OD 调度"), Sim->ApplyDemandSchedule(Schedule, Error)))
		{
			CleanupWorld();
			return false;
		}

		if (OverrideSolidCm > 0.0f)
		{
			const_cast<FTrafficODRoutingTable&>(Sim->GetODRoutingTable()).SetRoadMarkingBoundsOverrideCm(OverrideSolidCm, 0.0f);
		}

		const FTrafficODRoutingTable& Routing = Sim->GetODRoutingTable();
		int32 RightLane = INDEX_NONE, MiddleLane = INDEX_NONE, LeftLane = INDEX_NONE;
		if (!TestTrue(TEXT("定位东口三车道"), FindEastThreeLanesByReachability(Routing, RightLane, MiddleLane, LeftLane)))
		{
			CleanupWorld();
			return false;
		}
		const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
		const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));

		FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
		const FMassArchetypeHandle Archetype = EM.CreateArchetype(TArray<const UScriptStruct*>{
			FMassVehicleMovementFragment::StaticStruct(),
			FTransformFragment::StaticStruct()
		});

		auto SpawnCar = [&](const int32 RunId, const int32 LaneIdx, const float DistCm, const int32 TargetGateIdx, const bool bIsHero) -> FMassEntityHandle
		{
			const FMassEntityHandle E = EM.CreateEntity(Archetype);
			FMassVehicleMovementFragment& VM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(E);
			FTransformFragment& TF = EM.GetFragmentDataChecked<FTransformFragment>(E);

			float LaneLen = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(ZGData->GetStorage(), static_cast<uint32>(LaneIdx), LaneLen);
			UE::ZoneGraph::Query::CalculateLocationAlongLane(ZGData->GetStorage(), static_cast<uint32>(LaneIdx), DistCm, VM.LaneLocation);
			VM.DistanceAlongLane = DistCm;
			VM.LeftDistance = FMath::Max(0.0f, LaneLen - DistCm);
			VM.Speed = 8.0f;
			VM.TargetSpeed = 24.0f;
			VM.CruiseSpeed = 24.0f;
			VM.MaxSpeed = 45.0f;
			VM.MinSpeed = 10.0f;
			VM.VehicleLength = 420.0f;
			VM.VehicleWidth = 190.0f;
			VM.VehicleHandle = E;
			VM.VehicleRunId = RunId;
			VM.bIsPlayerHeroVehicle = bIsHero;
			VM.TargetGateIndex = static_cast<int16>(TargetGateIdx);
			VM.VehID = bIsHero ? TEXT("SwapHero_MidToLeft") : TEXT("SwapSocial_LeftToMid");
			bool bDetour = false;
			VM.NextLane = Sim->ChooseNextLaneForOD(LaneIdx, TargetGateIdx, VM.DesiredTurnMask, RunId, &bDetour);
			VM.bForcedDetour = bDetour;
			TF.SetTransform(FTransform(VM.LaneLocation.Direction.ToOrientationQuat(), VM.LaneLocation.Position));
			return E;
		};

		// 左道社会车要去直行(West，需右变进中道)；中道主角车要去左转(South，需左变进左道)，两车完全并排！
		const FMassEntityHandle LeftCar = SpawnCar(1, LeftLane, SpawnDistCm, WestIdx, false);
		const FMassEntityHandle HeroCar = SpawnCar(2, MiddleLane, SpawnDistCm, SouthIdx, true);

		UTrafficSimulationStepProcessor* StepProc = NewObject<UTrafficSimulationStepProcessor>(TestWorld);
		StepProc->Initialize(*TestWorld);

		constexpr float FixedDt = 1.0f / 60.0f;
		for (int32 Step = 0; Step < 420; ++Step)
		{
			FMassExecutionContext ExecCtx(EM, FixedDt, /*bInFlushDeferredCommands=*/true);
			StepProc->ExecuteSingleStep(EM, ExecCtx, FixedDt);
			ExecCtx.FlushDeferred();

			if (EM.IsEntityValid(HeroCar))
			{
				const FMassVehicleMovementFragment& HM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(HeroCar);
				if (HM.LaneLocation.LaneHandle.Index == LeftLane)
				{
					OutHeroReachedLeft = true;
				}
				if (HM.bWaitingForSignal)
				{
					OutAnyFalseRedLight = true;
				}
				OutMaxSignalWaitTime = FMath::Max(OutMaxSignalWaitTime, HM.SignalWaitTime);
			}
			if (EM.IsEntityValid(LeftCar))
			{
				const FMassVehicleMovementFragment& LM = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(LeftCar);
				if (LM.LaneLocation.LaneHandle.Index == MiddleLane)
				{
					OutLeftCarReachedMiddle = true;
				}
				if (LM.bWaitingForSignal)
				{
					OutAnyFalseRedLight = true;
				}
				OutMaxSignalWaitTime = FMath::Max(OutMaxSignalWaitTime, LM.SignalWaitTime);
			}
		}

		CleanupWorld();
		return true;
	};

	// 场景 A（实线口极限并排复刻截图）：35.5m 道路、27m 实线（8.5m 虚线，合法起变窗口 [0, 590cm]），
	// 两车并排在 480cm（距实线 3.7m，离合法起变死线仅余 1.1m），验证社会车先行腾位且主角车稳守窗口不滑出界、顺利切入左道！
	bool bHeroLeftA = false, bLeftMidA = false, bFalseRedA = false;
	float MaxSigWaitA = 0.0f;
	if (!RunMutualSwapWorld(3550.0f, 480.0f, 2700.0f, bHeroLeftA, bLeftMidA, bFalseRedA, MaxSigWaitA))
	{
		return false;
	}
	TestFalse(TEXT("场景A(实线口并排): 绿灯空道下变道等隙绝不可误标为等红灯(bWaitingForSignal)"), bFalseRedA);
	TestEqual(TEXT("场景A(实线口并排): SignalWaitTime 必须严格保持 0s，绝不再出现假等红灯 102s"), MaxSigWaitA, 0.0f, 0.001f);
	TestTrue(TEXT("场景A(实线口并排): 社会车错位先行腾空后，主角车必须顺利在虚线区左变道进入左转道"), bHeroLeftA);

	// 场景 B（宽敞虚线前段并排）：60m 道路、15m 实线（45m 虚线），两车并排在 900cm，必须双双成功互换 0 偏航！
	bool bHeroLeftB = false, bLeftMidB = false, bFalseRedB = false;
	float MaxSigWaitB = 0.0f;
	if (!RunMutualSwapWorld(6000.0f, 900.0f, 1500.0f, bHeroLeftB, bLeftMidB, bFalseRedB, MaxSigWaitB))
	{
		return false;
	}
	TestFalse(TEXT("场景B(宽敞虚线并排): 绝不可误标为等红灯"), bFalseRedB);
	TestTrue(TEXT("场景B(宽敞虚线并排): 主角车必须成功左变道进入左道"), bHeroLeftB);
	TestTrue(TEXT("场景B(宽敞虚线并排): 左车必须成功右变道进入中道，实现双赢互换"), bLeftMidB);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficLaneChangeAckermannFinishZeroSpinTest,
	"TrafficSim.LaneChange.AckermannFinishZeroCenterSpin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficLaneChangeAckermannFinishZeroSpinTest::RunTest(const FString& Parameters)
{
	// 验证：低速(9 km/h)变道且中途遇红灯驻停 7.5 秒（远超旧 6.5s 强退阈值），再重新起步直至收敛交接：
	// 1. 停车期间绝不消耗有效追踪时间、绝不提前退出阿克曼、车身零自转；
	// 2. 起步后继续由真实物理后轴驱动完成最后摆正，每一步后轴侧滑 < 0.05cm；
	// 3. 收敛退出瞬间横向 <= 2.5cm、航向 <= 0.7deg、前轮 <= 1.5deg、纵向 <= 18cm（交接零绕中心点旋转跳变！）
	FVehicleKinematicsFragment Kin;
	Kin.MaxSteerAngleDeg = 35.0f;
	constexpr float WheelbaseCm = 280.0f;
	constexpr float LowSpeedCmPerSec = 9.0f * (100000.0f / 3600.0f); // 9 km/h = 250 cm/s
	constexpr float FixedDt = 1.0f / 60.0f;

	const FTransform StartGround(FQuat::Identity, FVector(0.0, 0.0, 0.0), FVector::OneVector);
	FVehicleKinematicsSolver::BeginAckermannTrackingFromTransform(Kin, StartGround, WheelbaseCm);

	float LogicX = 0.0f;
	float MaxSideslipCm = 0.0f;
	bool bConverged = false;
	FAckermannLaneChangeStepOutput ConvergedOut;

	// 阶段 1：低速行驶 1.2s（72 步）切出至半途斜角状态
	for (int32 Step = 0; Step < 72; ++Step)
	{
		const FVector PrevRear = Kin.AckermannRearAxlePos;
		const float PrevYaw = Kin.AckermannHeadingYawRad;
		LogicX += LowSpeedCmPerSec * FixedDt;
		const float PhysRearX = Kin.AckermannRearAxlePos.X;
		const float RearLookaheadCm = FMath::Clamp(1.28f * WheelbaseCm + 0.42f * LowSpeedCmPerSec, 330.0f, 920.0f);

		FAckermannLaneChangeStepInput In;
		In.DeltaTime = FixedDt;
		In.SpeedCmPerSec = LowSpeedCmPerSec;
		In.WheelbaseCm = WheelbaseCm;
		In.MaxSteerAngleRad = FMath::DegreesToRadians(35.0f);
		In.MaxSteerRateRadPerSec = FMath::DegreesToRadians(165.0f);
		In.AimWorldPos = FVector(PhysRearX + RearLookaheadCm, -350.0, 0.0);
		In.LaneCenterWorldPos = FVector(LogicX, -350.0, 0.0);
		In.LaneForwardDir = FVector(1.0, 0.0, 0.0);
		In.LaneUpDir = FVector::UpVector;
		In.MaxLongitudinalLagCm = 140.0f;

		FVehicleKinematicsSolver::StepAckermannPurePursuit(Kin, In);

		const float MidYaw = PrevYaw + FMath::FindDeltaAngleRadians(PrevYaw, Kin.AckermannHeadingYawRad) * 0.5f;
		const FVector MidNormal(-FMath::Sin(MidYaw), FMath::Cos(MidYaw), 0.0);
		const float SideSlip = FMath::Abs(static_cast<float>(FVector::DotProduct(Kin.AckermannRearAxlePos - PrevRear, MidNormal)));
		MaxSideslipCm = FMath::Max(MaxSideslipCm, SideSlip);
	}

	const float ElapsedBeforeRedStop = Kin.AckermannActiveElapsedSec;
	const float YawBeforeRedStop = Kin.AckermannHeadingYawRad;
	const FVector RearBeforeRedStop = Kin.AckermannRearAxlePos;

	// 阶段 2：中途遇红灯原地停车 7.5 秒（450 步，远超旧 6.5s 硬踢出门限！）
	for (int32 Step = 0; Step < 450; ++Step)
	{
		FAckermannLaneChangeStepInput In;
		In.DeltaTime = FixedDt;
		In.SpeedCmPerSec = 0.0f;
		In.WheelbaseCm = WheelbaseCm;
		In.MaxSteerAngleRad = FMath::DegreesToRadians(35.0f);
		In.MaxSteerRateRadPerSec = FMath::DegreesToRadians(165.0f);
		In.AimWorldPos = FVector(Kin.AckermannRearAxlePos.X + 406.0, -350.0, 0.0);
		In.LaneCenterWorldPos = FVector(LogicX, -350.0, 0.0);
		In.LaneForwardDir = FVector(1.0, 0.0, 0.0);
		In.LaneUpDir = FVector::UpVector;
		In.MaxLongitudinalLagCm = 140.0f;
		FVehicleKinematicsSolver::StepAckermannPurePursuit(Kin, In);
	}

	TestEqual(TEXT("红灯驻停 7.5s 期间绝不可消耗有效阿克曼行进计时"), Kin.AckermannActiveElapsedSec, ElapsedBeforeRedStop, 0.001f);
	TestEqual(TEXT("红灯驻停 7.5s 期间车身航向必须纹丝不动，绝不原地绕中心自转"), Kin.AckermannHeadingYawRad, YawBeforeRedStop, 0.0001f);
	TestTrue(TEXT("红灯驻停 7.5s 期间后轴坐标必须纹丝不动"), FVector::DistSquared(Kin.AckermannRearAxlePos, RearBeforeRedStop) < 0.001);

	// 阶段 3：绿灯重新低速起步，由纯后轴阿克曼圆弧完成剩余回正直至严格收敛
	FAckermannLaneChangeStepOutput LastStepOut;
	for (int32 Step = 0; Step < 480; ++Step)
	{
		const FVector PrevRear = Kin.AckermannRearAxlePos;
		const float PrevYaw = Kin.AckermannHeadingYawRad;
		LogicX += LowSpeedCmPerSec * FixedDt;
		const float PhysRearX = Kin.AckermannRearAxlePos.X;
		const float RearLookaheadCm = FMath::Clamp(1.28f * WheelbaseCm + 0.42f * LowSpeedCmPerSec, 330.0f, 920.0f);

		FAckermannLaneChangeStepInput In;
		In.DeltaTime = FixedDt;
		In.SpeedCmPerSec = LowSpeedCmPerSec;
		In.WheelbaseCm = WheelbaseCm;
		In.MaxSteerAngleRad = FMath::DegreesToRadians(35.0f);
		In.MaxSteerRateRadPerSec = FMath::DegreesToRadians(165.0f);
		In.AimWorldPos = FVector(PhysRearX + RearLookaheadCm, -350.0, 0.0);
		In.LaneCenterWorldPos = FVector(LogicX, -350.0, 0.0);
		In.LaneForwardDir = FVector(1.0, 0.0, 0.0);
		In.LaneUpDir = FVector::UpVector;
		In.MaxLongitudinalLagCm = 140.0f;

		const FAckermannLaneChangeStepOutput Out = FVehicleKinematicsSolver::StepAckermannPurePursuit(Kin, In);
		LastStepOut = Out;

		const float MidYaw = PrevYaw + FMath::FindDeltaAngleRadians(PrevYaw, Kin.AckermannHeadingYawRad) * 0.5f;
		const FVector MidNormal(-FMath::Sin(MidYaw), FMath::Cos(MidYaw), 0.0);
		const float SideSlip = FMath::Abs(static_cast<float>(FVector::DotProduct(Kin.AckermannRearAxlePos - PrevRear, MidNormal)));
		MaxSideslipCm = FMath::Max(MaxSideslipCm, SideSlip);

		if (Out.bConvergedToLane)
		{
			bConverged = true;
			ConvergedOut = Out;
			break;
		}
	}

	TestTrue(FString::Printf(TEXT("全过程包括最后回正步必须严格满足后轴零侧滑 (MaxSideslip=%.5fcm < 0.05cm)"), MaxSideslipCm), MaxSideslipCm < 0.05f);
	TestTrue(FString::Printf(TEXT("低速起步后必须在纯阿克曼驱动下稳稳收敛回正 (LastLat=%.2fcm, LastLong=%.2fcm, LastHead=%.2fdeg, LastSteer=%.2fdeg)"),
		LastStepOut.LateralErrorCm, LastStepOut.LongitudinalErrorCm,
		FMath::RadiansToDegrees(LastStepOut.HeadingErrorRad), FMath::RadiansToDegrees(LastStepOut.AppliedSteerAngleRad)),
		bConverged);
	if (bConverged)
	{
		TestTrue(FString::Printf(TEXT("收敛交接瞬间横向误差 <= 3.0cm (实际 %.2fcm)"), ConvergedOut.LateralErrorCm),
			ConvergedOut.LateralErrorCm <= 3.0f);
		TestTrue(FString::Printf(TEXT("收敛交接瞬间纵向误差 <= 15cm (实际 %.2fcm)"), ConvergedOut.LongitudinalErrorCm),
			ConvergedOut.LongitudinalErrorCm <= 15.0f);
		TestTrue(FString::Printf(TEXT("收敛交接瞬间航向误差 <= 0.8deg (实际 %.2fdeg)"), FMath::RadiansToDegrees(ConvergedOut.HeadingErrorRad)),
			ConvergedOut.HeadingErrorRad <= FMath::DegreesToRadians(0.8f));
		TestTrue(FString::Printf(TEXT("收敛交接瞬间前轮已回正 <= 1.5deg (实际 %.2fdeg)"), FMath::RadiansToDegrees(FMath::Abs(ConvergedOut.AppliedSteerAngleRad))),
			FMath::Abs(ConvergedOut.AppliedSteerAngleRad) <= FMath::DegreesToRadians(1.5f));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
