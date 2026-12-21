// Copyright Epic Games, Inc. All Rights Reserved.

#include "Misc/AutomationTest.h"
#include "RoadChannelizationSplitter.h"
#include "RoadNetworkRebuilder.h"
#include "TrafficODRoutingTable.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace TrafficODRoutingTestHelpers
{
	FZoneLaneProfile MakeBidirectionalProfile(const int32 ForwardCount, const int32 BackwardCount, const float LaneWidthCm = 350.0f)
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

	FZoneShapeSnapshot MakeOrthoIntersection(
		const FVector& Center,
		const float Radius,
		const FZoneLaneProfile& EdgeProfile,
		const int32 ZoneIndex,
		const int32 DefaultAllowedTurnMask = FSlotInfor::AllTurnMask)
	{
		FZoneShapeSnapshot Poly;
		Poly.ShapeType = FZoneShapeType::Polygon;
		Poly.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
		Poly.ZoneIndex = ZoneIndex;

		const FVector OutwardDirs[4] = {
			FVector(1.0, 0.0, 0.0),   // 0: East
			FVector(0.0, 1.0, 0.0),   // 1: South
			FVector(-1.0, 0.0, 0.0),  // 2: West
			FVector(0.0, -1.0, 0.0)   // 3: North
		};

		int32 ForwardSlots = 0;
		for (const FZoneLaneDesc& Lane : EdgeProfile.Lanes)
		{
			if (Lane.Direction == EZoneLaneDirection::Forward)
			{
				++ForwardSlots;
			}
		}

		for (int32 EdgeIdx = 0; EdgeIdx < 4; ++EdgeIdx)
		{
			FZoneShapePoint Pt(Center + OutwardDirs[EdgeIdx] * Radius);
			Pt.Type = FZoneShapePointType::LaneProfile;
			Pt.TangentLength = EdgeProfile.GetLanesTotalWidth() * 0.5f;
			Pt.SetRotationFromForwardAndUp(-OutwardDirs[EdgeIdx], FVector::UpVector);
			Poly.Points.Add(Pt);
			Poly.LaneProfiles.Add(EdgeProfile);

			FZoneLaneSlotTypesArray Slots;
			for (int32 SlotIdx = 0; SlotIdx < ForwardSlots; ++SlotIdx)
			{
				FSlotInfor Info;
				Info.SetAllowedTurns(DefaultAllowedTurnMask);
				Info.TangentScale = 1.0f;
				Info.TurnThresholdAngle = 25.0f;
				Slots.LaneSlots.Add(Info);
			}
			Poly.SlotTypes.Add(MoveTemp(Slots));
		}

		Poly.AdjustedPoints = Poly.Points;
		return Poly;
	}

	FZoneShapeSnapshot MakeStraightSpline(
		const FVector& StartPos,
		const FVector& EndPos,
		const FZoneLaneProfile& Profile,
		const int32 ZoneIndex)
	{
		FZoneShapeSnapshot Road;
		Road.ShapeType = FZoneShapeType::Spline;
		Road.ZoneIndex = ZoneIndex;
		Road.LaneProfiles.Add(Profile);

		const FVector Dir = (EndPos - StartPos).GetSafeNormal();
		FZoneShapePoint P0(StartPos);
		P0.Type = FZoneShapePointType::Sharp;
		P0.SetRotationFromForwardAndUp(Dir, FVector::UpVector);

		FZoneShapePoint P1(EndPos);
		P1.Type = FZoneShapePointType::Sharp;
		P1.SetRotationFromForwardAndUp(Dir, FVector::UpVector);

		Road.Points = { P0, P1 };
		Road.AdjustedPoints = Road.Points;
		return Road;
	}

	/** 构造单十字路口 + 4 条 50m 红框外围路段（Zone 0=路口, 1=东, 2=南, 3=西, 4=北） */
	void BuildSingleCrossroadSnapshots(
		const FZoneLaneProfile& BaseProfile,
		TArray<FZoneShapeSnapshot>& OutSnapshots,
		TArray<FTrafficGateDefinition>& OutGates,
		const int32 DefaultAllowedTurnMask = FSlotInfor::AllTurnMask)
	{
		OutSnapshots.Reset();
		OutGates.Reset();

		constexpr float Radius = 1200.0f;
		constexpr float RoadLen = 5000.0f;
		const FVector Center = FVector::ZeroVector;

		OutSnapshots.Add(MakeOrthoIntersection(Center, Radius, BaseProfile, 0, DefaultAllowedTurnMask));

		struct FBranchSpec
		{
			const TCHAR* GateId;
			const TCHAR* DisplayName;
			FVector OutwardDir;
		};
		const FBranchSpec Branches[4] = {
			{ TEXT("East"),  TEXT("东侧出入口"), FVector(1.0, 0.0, 0.0) },
			{ TEXT("South"), TEXT("南侧出入口"), FVector(0.0, 1.0, 0.0) },
			{ TEXT("West"),  TEXT("西侧出入口"), FVector(-1.0, 0.0, 0.0) },
			{ TEXT("North"), TEXT("北侧出入口"), FVector(0.0, -1.0, 0.0) }
		};

		for (int32 i = 0; i < 4; ++i)
		{
			const FVector EdgePos = Center + Branches[i].OutwardDir * Radius;
			const FVector FarPos = Center + Branches[i].OutwardDir * (Radius + RoadLen);
			// Spline 指向路口中心：Forward=驶入路口，Backward=驶出路口
			OutSnapshots.Add(MakeStraightSpline(FarPos, EdgePos, BaseProfile, i + 1));

			FTrafficGateDefinition Gate;
			Gate.GateId = FName(Branches[i].GateId);
			Gate.DisplayName = FText::FromString(Branches[i].DisplayName);
			Gate.WorldAnchorLocation = FarPos;
			Gate.AnchorMatchRadiusCm = 2000.0f;
			OutGates.Add(MoveTemp(Gate));
		}
	}

	/** 模拟单车沿 OD 路由表逐跳行进，验证能否精确抵达 TargetGate 出口 */
	bool WalkVehicleToGate(
		const FZoneGraphStorage& Storage,
		const FTrafficODRoutingTable& Routing,
		const int32 StartLaneIndex,
		const int32 TargetGateIndex,
		TArray<int32>& OutVisitedLanes,
		int32& OutFinalExitGateIndex,
		const int32 MaxHops = 32)
	{
		OutVisitedLanes.Reset();
		OutFinalExitGateIndex = INDEX_NONE;

		int32 CurrLane = StartLaneIndex;
		auto ZeroQueue = [](int32) { return 0; };

		for (int32 Step = 0; Step < MaxHops && Storage.Lanes.IsValidIndex(CurrLane); ++Step)
		{
			OutVisitedLanes.Add(CurrLane);
			const int32 ExitGateIdx = Routing.GetExitGateIndexForLane(CurrLane);
			if (ExitGateIdx != INDEX_NONE)
			{
				OutFinalExitGateIndex = ExitGateIdx;
				return ExitGateIdx == TargetGateIndex;
			}

			const int32 NextLane = Routing.ChooseNextLaneForTargetGate(Storage, CurrLane, TargetGateIndex, ZeroQueue, 0);
			if (NextLane == INDEX_NONE)
			{
				return false;
			}
			CurrLane = NextLane;
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficODGateChannelizationStabilityTest,
	"TrafficSim.OD.GateBindingAndChannelizationStability",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficODGateChannelizationStabilityTest::RunTest(const FString& Parameters)
{
	using namespace TrafficODRoutingTestHelpers;

	const FZoneLaneProfile Profile2In2Out = MakeBidirectionalProfile(2, 2, 350.0f);
	const FZoneLaneProfile Profile3In1Out = MakeBidirectionalProfile(3, 1, 350.0f);
	const FZoneLaneProfile Profile1In3Out = MakeBidirectionalProfile(1, 3, 350.0f);

	TArray<FZoneShapeSnapshot> BaseSnapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCrossroadSnapshots(Profile2In2Out, BaseSnapshots, Gates);

	const TArray<FZoneLaneProfile> ApproachVariants = { Profile2In2Out, Profile3In1Out, Profile1In3Out };

	for (int32 VariantIdx = 0; VariantIdx < ApproachVariants.Num(); ++VariantIdx)
	{
		FRoadEdgeChannelizationOverride Override;
		Override.IntersectionZoneIndex = 0;
		Override.EntryId = 0; // East 路口边
		Override.TargetEffectiveProfile = ApproachVariants[VariantIdx];

		TArray<FZoneShapeSnapshot> Compiled;
		FString Error;
		const bool bCompiled = FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
			BaseSnapshots, TArray<FRoadEdgeChannelizationOverride>{ Override }, Compiled, Error);
		TestTrue(FString::Printf(TEXT("蓝框配比方案 #%d 编译成功: %s"), VariantIdx, *Error), bCompiled);

		FZoneGraphStorage Storage;
		const bool bRebuilt = FRoadNetworkRebuilder::TryRebuild(Compiled, Storage, Error);
		TestTrue(FString::Printf(TEXT("蓝框配比方案 #%d TryRebuild 成功: %s"), VariantIdx, *Error), bRebuilt);

		FTrafficODRoutingTable Routing;
		const bool bRoutingOk = Routing.Rebuild(Storage, Gates, Compiled, FZoneGraphTag::None, nullptr, &Error);
		TestTrue(FString::Printf(TEXT("方案 #%d OD 反向可达表构建成功: %s"), VariantIdx, *Error), bRoutingOk);

		// 校验 4 个红框外缘 Gate 跨蓝框改配比后 100% 稳定无漂移
		TestEqual(TEXT("应稳定解析 4 个外部出入口"), Routing.GetGateCount(), 4);
		for (int32 GateIdx = 0; GateIdx < 4; ++GateIdx)
		{
			const FTrafficResolvedGateBinding* Binding = Routing.GetResolvedGate(GateIdx);
			if (!TestNotNull(TEXT("Gate 绑定有效"), Binding))
			{
				return false;
			}
			TestEqual(FString::Printf(TEXT("方案 #%d Gate %s 红框 ZoneIndex 恒定为 %d"), VariantIdx, *Binding->GateId.ToString(), GateIdx + 1),
				Binding->FixedTrunkZoneIndex, GateIdx + 1);
			TestEqual(FString::Printf(TEXT("方案 #%d Gate %s 红框外围入口车道恒为 2 条"), VariantIdx, *Binding->GateId.ToString()),
				Binding->EntryLaneIndices.Num(), 2);
			TestEqual(FString::Printf(TEXT("方案 #%d Gate %s 红框外围出口车道恒为 2 条"), VariantIdx, *Binding->GateId.ToString()),
				Binding->ExitLaneIndices.Num(), 2);
		}

		// 验证东口发出的车经过红框 -> 过渡段 -> 蓝框 -> 路口能精确到达西口、北口、南口
		const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
		const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
		const int32 NorthIdx = Routing.FindGateIndexById(TEXT("North"));
		const int32 SouthIdx = Routing.FindGateIndexById(TEXT("South"));

		for (const int32 TargetIdx : { WestIdx, NorthIdx, SouthIdx })
		{
			bool bReachable = false;
			const int32 SpawnLane = Routing.ChooseSpawnLaneForOriginGate(
				EastIdx, TargetIdx,
				[](int32) { return true; },
				[](int32) { return 0; },
				bReachable);
			TestTrue(FString::Printf(TEXT("方案 #%d 东口->目标Gate %d 应可达"), VariantIdx, TargetIdx), bReachable);
			TestTrue(TEXT("发车入口车道索引有效"), Storage.Lanes.IsValidIndex(SpawnLane));

			TArray<int32> Path;
			int32 FinalExitGate = INDEX_NONE;
			TestTrue(FString::Printf(TEXT("方案 #%d 东口发车沿 OD 路由表精确抵达目标出口 %d"), VariantIdx, TargetIdx),
				WalkVehicleToGate(Storage, Routing, SpawnLane, TargetIdx, Path, FinalExitGate));
			TestEqual(TEXT("最终驶出出口严格等于目标 Gate"), FinalExitGate, TargetIdx);
		}

		// 验证东口红框直行去西口时，NextIntersectionTurnMask 含 Straight
		const FTrafficResolvedGateBinding* EastGate = Routing.GetResolvedGate(EastIdx);
		if (EastGate && !EastGate->EntryLaneIndices.IsEmpty())
		{
			const int32 TurnMask = Routing.GetNextIntersectionTurnMask(EastGate->EntryLaneIndices[0], WestIdx);
			TestTrue(TEXT("东口前往西口的前方路口转向掩码应包含直行"),
				(TurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficODBlockedTurnAndSpawnSelectionTest,
	"TrafficSim.OD.BlockedTurnDetectionAndSpawnSelection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficODBlockedTurnAndSpawnSelectionTest::RunTest(const FString& Parameters)
{
	using namespace TrafficODRoutingTestHelpers;

	const FZoneLaneProfile Profile2In2Out = MakeBidirectionalProfile(2, 2, 350.0f);
	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCrossroadSnapshots(Profile2In2Out, Snapshots, Gates);

	// 场景 1：东边（Entry 0）0号槽仅允许右转，1号槽仅允许直行
	Snapshots[0].SlotTypes[0].LaneSlots[0].SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::RightTurn));
	Snapshots[0].SlotTypes[0].LaneSlots[1].SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::Straight));

	FZoneGraphStorage Storage;
	FString Error;
	TestTrue(TEXT("场景 1 TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error));

	FTrafficODRoutingTable Routing;
	TestTrue(TEXT("场景 1 构建 OD 路由表成功"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error));

	const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
	const int32 WestIdx = Routing.FindGateIndexById(TEXT("West"));
	const FTrafficResolvedGateBinding* EastGate = Routing.GetResolvedGate(EastIdx);
	if (!TestNotNull(TEXT("EastGate 有效"), EastGate))
	{
		return false;
	}
	TestEqual(TEXT("东口有 2 条入口车道"), EastGate->EntryLaneIndices.Num(), 2);

	int32 ReachableWestCount = 0;
	for (const int32 LaneIdx : EastGate->EntryLaneIndices)
	{
		if (Routing.IsLaneReachableToGate(LaneIdx, WestIdx))
		{
			++ReachableWestCount;
		}
	}
	TestEqual(TEXT("仅直行那 1 条入口道可到达西口"), ReachableWestCount, 1);

	bool bReachable = false;
	const int32 SelectedLane = Routing.ChooseSpawnLaneForOriginGate(
		EastIdx, WestIdx,
		[](int32) { return true; },
		[](int32) { return 0; },
		bReachable);
	TestTrue(TEXT("东->西仍整体可达"), bReachable);
	TestTrue(TEXT("发车选道必须精准命中那条可达西口的直行车道"), Routing.IsLaneReachableToGate(SelectedLane, WestIdx));

	// 场景 2：把东边全部进口道都改成仅右转（封死直行去西口）
	Snapshots[0].SlotTypes[0].LaneSlots[0].SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::RightTurn));
	Snapshots[0].SlotTypes[0].LaneSlots[1].SetAllowedTurns(static_cast<int32>(EZoneLaneTurnFlags::RightTurn));

	FZoneGraphStorage BlockedStorage;
	TestTrue(TEXT("场景 2 TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, BlockedStorage, Error));

	FTrafficODRoutingTable BlockedRouting;
	TestTrue(TEXT("场景 2 构建 OD 路由表成功"), BlockedRouting.Rebuild(BlockedStorage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error));

	bool bBlockedReachable = true;
	const int32 BlockedSpawnLane = BlockedRouting.ChooseSpawnLaneForOriginGate(
		EastIdx, WestIdx,
		[](int32) { return true; },
		[](int32) { return 0; },
		bBlockedReachable);
	TestFalse(TEXT("封死直行后东->西应标记为不可达"), bBlockedReachable);
	TestTrue(TEXT("虽已断路，红框仍应发出车辆以便在停止线暴露断路受阻"), BlockedStorage.Lanes.IsValidIndex(BlockedSpawnLane));

	const int32 NextFromBlocked = BlockedRouting.ChooseNextLaneForTargetGate(
		BlockedStorage, BlockedSpawnLane, WestIdx, [](int32) { return 0; }, 0);
	TestEqual(TEXT("在路口停止线查询去西口的下一跳必须返回 INDEX_NONE 触发断路驻停"), NextFromBlocked, INDEX_NONE);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficODMultiIntersectionCorridorTest,
	"TrafficSim.OD.MultiIntersectionCorridorABRouting",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficODMultiIntersectionCorridorTest::RunTest(const FString& Parameters)
{
	using namespace TrafficODRoutingTestHelpers;

	const FZoneLaneProfile Profile2In2Out = MakeBidirectionalProfile(2, 2, 350.0f);
	const FZoneLaneProfile Profile3In1Out = MakeBidirectionalProfile(3, 1, 350.0f);

	constexpr float Radius = 1200.0f;
	constexpr float OuterRoadLen = 4000.0f;
	const FVector CenterA(0.0, 0.0, 0.0);
	const FVector CenterB(8400.0, 0.0, 0.0); // 中间连接段 60m = (8400 - 1200) - 1200

	TArray<FZoneShapeSnapshot> BaseSnapshots;
	// Zone 0: 路口 A；Zone 1: 路口 B
	BaseSnapshots.Add(MakeOrthoIntersection(CenterA, Radius, Profile2In2Out, 0));
	BaseSnapshots.Add(MakeOrthoIntersection(CenterB, Radius, Profile2In2Out, 1));
	// Zone 2: A 东边 (1200,0) <-> B 西边 (7200,0) 连接路段
	BaseSnapshots.Add(MakeStraightSpline(FVector(1200.0, 0.0, 0.0), FVector(7200.0, 0.0, 0.0), Profile2In2Out, 2));

	// 6 个外围红框支路（A 的西/南/北 + B 的东/南/北）
	TArray<FTrafficGateDefinition> Gates;
	auto AddOuterArm = [&](const FVector& PolyCenter, const FVector& Dir, const TCHAR* GateName)
	{
		const int32 NewZoneIdx = BaseSnapshots.Num();
		const FVector EdgePos = PolyCenter + Dir * Radius;
		const FVector FarPos = PolyCenter + Dir * (Radius + OuterRoadLen);
		BaseSnapshots.Add(MakeStraightSpline(FarPos, EdgePos, Profile2In2Out, NewZoneIdx));

		FTrafficGateDefinition Gate;
		Gate.GateId = FName(GateName);
		Gate.WorldAnchorLocation = FarPos;
		Gate.AnchorMatchRadiusCm = 2000.0f;
		Gates.Add(MoveTemp(Gate));
	};

	AddOuterArm(CenterA, FVector(-1.0, 0.0, 0.0), TEXT("A_West"));
	AddOuterArm(CenterA, FVector(0.0, 1.0, 0.0),  TEXT("A_South"));
	AddOuterArm(CenterA, FVector(0.0, -1.0, 0.0), TEXT("A_North"));
	AddOuterArm(CenterB, FVector(1.0, 0.0, 0.0),  TEXT("B_East"));
	AddOuterArm(CenterB, FVector(0.0, 1.0, 0.0),  TEXT("B_South"));
	AddOuterArm(CenterB, FVector(0.0, -1.0, 0.0), TEXT("B_North"));

	// 同时对连接段两端（A 东边与 B 西边）做蓝框 3进1出 渠化
	FRoadEdgeChannelizationOverride OverrideA;
	OverrideA.IntersectionZoneIndex = 0;
	OverrideA.EntryId = 0;
	OverrideA.TargetEffectiveProfile = Profile3In1Out;

	FRoadEdgeChannelizationOverride OverrideB;
	OverrideB.IntersectionZoneIndex = 1;
	OverrideB.EntryId = 2;
	OverrideB.TargetEffectiveProfile = Profile3In1Out;

	TArray<FZoneShapeSnapshot> Compiled;
	FString Error;
	TestTrue(TEXT("A+B 双端渠化编译成功"),
		FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
			BaseSnapshots, TArray<FRoadEdgeChannelizationOverride>{ OverrideA, OverrideB }, Compiled, Error));

	FZoneGraphStorage Storage;
	TestTrue(FString::Printf(TEXT("A+B TryRebuild 成功: %s"), *Error),
		FRoadNetworkRebuilder::TryRebuild(Compiled, Storage, Error));

	FTrafficODRoutingTable Routing;
	TestTrue(FString::Printf(TEXT("A+B 构建 OD 路由表成功: %s"), *Error),
		Routing.Rebuild(Storage, Gates, Compiled, FZoneGraphTag::None, nullptr, &Error));
	TestEqual(TEXT("A+B 应解析 6 个外围红框出入口"), Routing.GetGateCount(), 6);

	const int32 BEastIdx = Routing.FindGateIndexById(TEXT("B_East"));
	const int32 AWestIdx = Routing.FindGateIndexById(TEXT("A_West"));
	const int32 ANorthIdx = Routing.FindGateIndexById(TEXT("A_North"));

	for (const int32 TargetIdx : { AWestIdx, ANorthIdx })
	{
		bool bReachable = false;
		const int32 SpawnLane = Routing.ChooseSpawnLaneForOriginGate(
			BEastIdx, TargetIdx, [](int32) { return true; }, [](int32) { return 0; }, bReachable);
		TestTrue(FString::Printf(TEXT("B_East 跨双路口前往目标 %d 可达"), TargetIdx), bReachable);

		TArray<int32> Path;
		int32 FinalExitGate = INDEX_NONE;
		TestTrue(FString::Printf(TEXT("B_East 沿双端渠化走廊多跳精准抵达目标 %d"), TargetIdx),
			WalkVehicleToGate(Storage, Routing, SpawnLane, TargetIdx, Path, FinalExitGate));
		TestEqual(TEXT("驶出出口严格匹配目标 Gate"), FinalExitGate, TargetIdx);
		// 路径应至少经过：B东入口 -> 路口B -> 蓝框B -> 过渡B -> 红框中段 -> 过渡A -> 蓝框A -> 路口A -> A出口（>= 8 跳）
		TestTrue(FString::Printf(TEXT("双端渠化走廊路径长度应 >= 8 车道（实际 %d）"), Path.Num()), Path.Num() >= 8);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficODScheduleExpansionAndTelemetryTest,
	"TrafficSim.OD.DeterministicScheduleExpansionAndTelemetryAccounting",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficODScheduleExpansionAndTelemetryTest::RunTest(const FString& Parameters)
{
	using namespace TrafficODRoutingTestHelpers;

	const FZoneLaneProfile Profile2In2Out = MakeBidirectionalProfile(2, 2, 350.0f);
	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCrossroadSnapshots(Profile2In2Out, Snapshots, Gates);

	FZoneGraphStorage Storage;
	FString Error;
	TestTrue(TEXT("TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error));

	FTrafficODRoutingTable Routing;
	TestTrue(TEXT("构建 OD 路由表成功"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error));

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 20261219;
	Schedule.Gates = Gates;

	FTrafficODWaveEntry Wave1;
	Wave1.OriginGateId = TEXT("East");
	Wave1.TargetGateId = TEXT("West");
	Wave1.VehicleTypeIndex = -1; // 按权重确定性抽样
	Wave1.VehicleCount = 12;
	Wave1.StartTimeSeconds = 0.0f;
	Wave1.IntervalSeconds = 1.5f;
	Schedule.Waves.Add(Wave1);

	FTrafficODWaveEntry Wave2;
	Wave2.OriginGateId = TEXT("South");
	Wave2.TargetGateId = TEXT("North");
	Wave2.VehicleTypeIndex = 2; // 指定车型
	Wave2.VehicleCount = 6;
	Wave2.StartTimeSeconds = 3.0f;
	Wave2.IntervalSeconds = 2.0f;
	Schedule.Waves.Add(Wave2);

	const TArray<float> Weights = { 0.5f, 0.3f, 0.2f };
	TArray<FTrafficScheduledVehicle> RunA;
	TArray<FTrafficScheduledVehicle> RunB;
	TestTrue(TEXT("首次展开 OD 波次排班成功"),
		FTrafficODRoutingTable::ExpandDemandSchedule(Schedule, Routing, Weights, RunA, Error));
	TestTrue(TEXT("二次展开 OD 波次排班成功"),
		FTrafficODRoutingTable::ExpandDemandSchedule(Schedule, Routing, Weights, RunB, Error));

	TestEqual(TEXT("计划总车数应为 18"), RunA.Num(), 18);
	TestEqual(TEXT("两次展开总数完全一致"), RunA.Num(), RunB.Num());

	for (int32 i = 0; i < RunA.Num(); ++i)
	{
		TestEqual(TEXT("VehicleRunId 严格 1..N 连续"), RunA[i].VehicleRunId, i + 1);
		TestEqual(TEXT("两次展开 VehicleRunId 一致"), RunA[i].VehicleRunId, RunB[i].VehicleRunId);
		TestEqual(TEXT("两次展开车型一致"), RunA[i].VehicleTypeIndex, RunB[i].VehicleTypeIndex);
		TestEqual(TEXT("两次展开起点一致"), RunA[i].OriginGateId, RunB[i].OriginGateId);
		TestEqual(TEXT("两次展开终点一致"), RunA[i].TargetGateId, RunB[i].TargetGateId);
		TestTrue(TEXT("两次展开发车时刻一致"), FMath::IsNearlyEqual(RunA[i].ScheduledSpawnTime, RunB[i].ScheduledSpawnTime, 1e-4f));
		if (i > 0)
		{
			TestTrue(TEXT("发车时刻严格非递减"), RunA[i].ScheduledSpawnTime + 1e-4f >= RunA[i - 1].ScheduledSpawnTime);
		}
	}

	// 非法波次（同起点终点）必须拒绝
	FTrafficDemandSchedule BadSchedule = Schedule;
	BadSchedule.Waves[0].TargetGateId = BadSchedule.Waves[0].OriginGateId;
	TArray<FTrafficScheduledVehicle> BadOut;
	TestFalse(TEXT("起点与终点相同的波次必须被拒绝"),
		FTrafficODRoutingTable::ExpandDemandSchedule(BadSchedule, Routing, Weights, BadOut, Error));
	TestFalse(TEXT("拒绝时返回明确错误信息"), Error.IsEmpty());

	// 遥测守恒辅助检查
	FTrafficRunTelemetrySnapshot Telemetry;
	Telemetry.Reset(18);
	TestTrue(TEXT("初始遥测守恒"), Telemetry.IsAccountingConsistent());
	TestFalse(TEXT("初始尚未完成"), Telemetry.AreAllVehiclesResolved());

	Telemetry.PendingSpawnCount = 0;
	Telemetry.ActiveInWorldCount = 0;
	Telemetry.ArrivedCount = 15;
	Telemetry.BrokenRouteCount = 1;
	Telemetry.DeadlockedCount = 1;
	Telemetry.CrashedCount = 1;
	TestTrue(TEXT("全员落入 4 类终态后严格守恒"), Telemetry.IsAccountingConsistent());
	TestTrue(TEXT("无待发和在途车时全部解决"), Telemetry.AreAllVehiclesResolved());
	TestTrue(TEXT("存在异常终态时 HasAnyIncident 为真"), Telemetry.HasAnyIncident());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficODAutoDiscoverGatesTest,
	"TrafficSim.OD.AutoDiscoverDefaultGates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficODAutoDiscoverGatesTest::RunTest(const FString& Parameters)
{
	using namespace TrafficODRoutingTestHelpers;

	const FZoneLaneProfile Profile2In2Out = MakeBidirectionalProfile(2, 2, 350.0f);
	const FZoneLaneProfile Profile3In1Out = MakeBidirectionalProfile(3, 1, 350.0f);
	TArray<FZoneShapeSnapshot> BaseSnapshots;
	TArray<FTrafficGateDefinition> IgnoredGates;
	BuildSingleCrossroadSnapshots(Profile2In2Out, BaseSnapshots, IgnoredGates);

	// 即使带有蓝框渠化与 2 点过渡 Polygon，自动发现也不应误把过渡段或路口当成外部 Gate
	FRoadEdgeChannelizationOverride Override;
	Override.IntersectionZoneIndex = 0;
	Override.EntryId = 0;
	Override.TargetEffectiveProfile = Profile3In1Out;

	TArray<FZoneShapeSnapshot> Compiled;
	FString Error;
	TestTrue(TEXT("编译带渠化快照成功"),
		FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
			BaseSnapshots, TArray<FRoadEdgeChannelizationOverride>{ Override }, Compiled, Error));

	FZoneGraphStorage Storage;
	TestTrue(TEXT("TryRebuild 成功"), FRoadNetworkRebuilder::TryRebuild(Compiled, Storage, Error));

	FTrafficODRoutingTable Routing;
	TestTrue(FString::Printf(TEXT("传空 Gates 自动发现并构建成功: %s"), *Error),
		Routing.Rebuild(Storage, TConstArrayView<FTrafficGateDefinition>(), Compiled, FZoneGraphTag::None, nullptr, &Error));
	TestEqual(TEXT("自动发现应准确聚出 4 个外部红框出入口"), Routing.GetGateCount(), 4);
	TestTrue(TEXT("包含 East"), Routing.FindGateIndexById(TEXT("East")) != INDEX_NONE);
	TestTrue(TEXT("包含 South"), Routing.FindGateIndexById(TEXT("South")) != INDEX_NONE);
	TestTrue(TEXT("包含 West"), Routing.FindGateIndexById(TEXT("West")) != INDEX_NONE);
	TestTrue(TEXT("包含 North"), Routing.FindGateIndexById(TEXT("North")) != INDEX_NONE);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
