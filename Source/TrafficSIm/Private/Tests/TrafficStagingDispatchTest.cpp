// Copyright Epic Games, Inc. All Rights Reserved.

#include "Misc/AutomationTest.h"
#include "RoadNetworkRebuilder.h"
#include "TrafficLevelVehicleLayoutAsset.h"
#include "TrafficODRoutingTable.h"
#include "TrafficScheduledDispatchRuntime.h"
#include "TrafficStagingDockActor.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace TrafficStagingTestHelpers
{
	FZoneLaneProfile MakeBiProfile(const int32 ForwardCount, const int32 BackwardCount, const float LaneWidthCm = 350.0f)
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

	FZoneShapeSnapshot MakeCrossPoly(
		const FVector& Center,
		const float Radius,
		const FZoneLaneProfile& Profile,
		const int32 ZoneIndex,
		const int32 Edge0TurnMask = FSlotInfor::AllTurnMask)
	{
		FZoneShapeSnapshot Poly;
		Poly.ShapeType = FZoneShapeType::Polygon;
		Poly.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
		Poly.ZoneIndex = ZoneIndex;

		const FVector OutwardDirs[4] = {
			FVector(1.0, 0.0, 0.0),
			FVector(0.0, 1.0, 0.0),
			FVector(-1.0, 0.0, 0.0),
			FVector(0.0, -1.0, 0.0)
		};

		int32 ForwardSlots = 0;
		for (const FZoneLaneDesc& Lane : Profile.Lanes)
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
			Pt.TangentLength = Profile.GetLanesTotalWidth() * 0.5f;
			Pt.SetRotationFromForwardAndUp(-OutwardDirs[EdgeIdx], FVector::UpVector);
			Poly.Points.Add(Pt);
			Poly.LaneProfiles.Add(Profile);

			FZoneLaneSlotTypesArray Slots;
			const int32 Mask = (EdgeIdx == 0) ? Edge0TurnMask : FSlotInfor::AllTurnMask;
			for (int32 SlotIdx = 0; SlotIdx < ForwardSlots; ++SlotIdx)
			{
				FSlotInfor Info;
				Info.SetAllowedTurns(Mask);
				Info.TangentScale = 1.0f;
				Info.TurnThresholdAngle = 25.0f;
				Slots.LaneSlots.Add(Info);
			}
			Poly.SlotTypes.Add(MoveTemp(Slots));
		}

		Poly.AdjustedPoints = Poly.Points;
		return Poly;
	}

	FZoneShapeSnapshot MakeRoadSpline(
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

	void BuildSingleCross(
		TArray<FZoneShapeSnapshot>& OutSnapshots,
		TArray<FTrafficGateDefinition>& OutGates,
		const int32 EastTurnMask = FSlotInfor::AllTurnMask)
	{
		OutSnapshots.Reset();
		OutGates.Reset();
		const FZoneLaneProfile Profile = MakeBiProfile(2, 2);
		constexpr float Radius = 1200.0f;
		constexpr float RoadLen = 5000.0f;

		OutSnapshots.Add(MakeCrossPoly(FVector::ZeroVector, Radius, Profile, 0, EastTurnMask));

		struct FBranch { const TCHAR* Id; const TCHAR* Name; FVector Dir; };
		const FBranch Branches[4] = {
			{ TEXT("East"),  TEXT("东侧入口"), FVector(1.0, 0.0, 0.0) },
			{ TEXT("South"), TEXT("南侧入口"), FVector(0.0, 1.0, 0.0) },
			{ TEXT("West"),  TEXT("西侧入口"), FVector(-1.0, 0.0, 0.0) },
			{ TEXT("North"), TEXT("北侧入口"), FVector(0.0, -1.0, 0.0) }
		};

		for (int32 i = 0; i < 4; ++i)
		{
			const FVector EdgePos = Branches[i].Dir * Radius;
			const FVector FarPos = Branches[i].Dir * (Radius + RoadLen);
			OutSnapshots.Add(MakeRoadSpline(FarPos, EdgePos, Profile, i + 1));

			FTrafficGateDefinition Gate;
			Gate.GateId = FName(Branches[i].Id);
			Gate.DisplayName = FText::FromString(Branches[i].Name);
			Gate.WorldAnchorLocation = FarPos;
			Gate.AnchorMatchRadiusCm = 2000.0f;
			OutGates.Add(MoveTemp(Gate));
		}
	}

	FTrafficVehicleDisplayMeta DefaultDisplayMeta(const int32 TypeIdx)
	{
		FTrafficVehicleDisplayMeta Meta;
		Meta.DisplayName = FText::FromString(FString::Printf(TEXT("车型%d"), TypeIdx));
		return Meta;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingHeroQueueAdvanceTest,
	"TrafficSim.Staging.HeroQueueOrderAndDispatchAdvance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingHeroQueueAdvanceTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCross(Snapshots, Gates);

	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("构建十字路网成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}

	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("构建 OD 路由表成功"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 2026;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = true;
	Schedule.HeroVehicle.OriginGateId = TEXT("East");
	Schedule.HeroVehicle.TargetGateId = TEXT("West");
	Schedule.HeroVehicle.VehicleTypeIndex = 1;
	Schedule.HeroVehicle.ScheduledSpawnTime = 3.5f;
	Schedule.HeroVehicle.DisplayName = FText::FromString(TEXT("我的通勤车"));

	FTrafficODWaveEntry EastWaveA;
	EastWaveA.OriginGateId = TEXT("East");
	EastWaveA.TargetGateId = TEXT("West");
	EastWaveA.VehicleCount = 4; // t = 0, 2, 4, 6
	EastWaveA.StartTimeSeconds = 0.0f;
	EastWaveA.IntervalSeconds = 2.0f;
	EastWaveA.VehicleTypeIndex = 0;
	Schedule.Waves.Add(EastWaveA);

	FTrafficODWaveEntry EastWaveB;
	EastWaveB.OriginGateId = TEXT("East");
	EastWaveB.TargetGateId = TEXT("North");
	EastWaveB.VehicleCount = 2; // t = 1, 3
	EastWaveB.StartTimeSeconds = 1.0f;
	EastWaveB.IntervalSeconds = 2.0f;
	EastWaveB.VehicleTypeIndex = 2;
	Schedule.Waves.Add(EastWaveB);

	FTrafficODWaveEntry SouthWave;
	SouthWave.OriginGateId = TEXT("South");
	SouthWave.TargetGateId = TEXT("North");
	SouthWave.VehicleCount = 2; // t = 0.5, 2.5
	SouthWave.StartTimeSeconds = 0.5f;
	SouthWave.IntervalSeconds = 2.0f;
	SouthWave.VehicleTypeIndex = 0;
	Schedule.Waves.Add(SouthWave);

	const TArray<float> Weights = { 1.0f, 1.0f, 1.0f };
	FTrafficScheduledDispatchRuntime Runtime;
	if (!TestTrue(TEXT("构建分口排班运行时成功"), Runtime.BuildFromSchedule(Schedule, Routing, Weights, Error)))
	{
		return false;
	}

	// 东口车序应为 t=0(社), 1(社), 2(社), 3(社), 3.5(主角), 4(社), 6(社) -> 主角排第 5 位
	const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
	FTrafficGateDispatchQueueSnapshot EastSnap;
	TestTrue(TEXT("获取东口发车台快照成功"), Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 12, EastSnap));
	TestEqual(TEXT("东口计划总数应为 7 辆"), EastSnap.TotalScheduledCount, 7);
	TestTrue(TEXT("东口拥有主角车"), EastSnap.bOwnsHeroVehicle);
	TestEqual(TEXT("主角初始应排在东口第 5 位"), EastSnap.HeroQueuePositionInGate, 5);
	TestEqual(TEXT("主角初始状态为发车台待发"), Runtime.GetHeroTrackingSnapshot().LocationState, EHeroVehicleLocationState::WaitingOnStagingDock);

	// 仅东口和南口有发车任务，西口和北口不应生成发车台
	TArray<FTrafficGateDispatchQueueSnapshot> AllActiveDocks;
	Runtime.BuildAllActiveGateSnapshots(Routing, DefaultDisplayMeta, 12, AllActiveDocks);
	TestEqual(TEXT("应仅生成 2 座有发车任务的发车台"), AllActiveDocks.Num(), 2);

	// 模拟 60Hz 固定步长推进至 t = 3.2s（前 4 辆东口车发出，主角升至队首第 1 位）
	TArray<FTrafficDispatchSpawnOrder> Orders;
	TArray<int32> DirtyGates;
	auto AlwaysClear = [](int32, int32) { return true; };
	auto ZeroQueue = [](int32) { return 0; };
	bool bHeroSpawned = false;
	int32 HeroSpawnLane = INDEX_NONE;

	for (int32 Step = 0; Step < 192; ++Step) // 3.2s
	{
		Runtime.AdvanceFixedStep(1.0f / 60.0f, Routing, AlwaysClear, ZeroQueue, Orders, DirtyGates);
		for (const FTrafficDispatchSpawnOrder& Order : Orders)
		{
			TestFalse(TEXT("3.2s 前主角不应提前发车"), Order.bIsPlayerHeroVehicle);
		}
	}

	Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 12, EastSnap);
	TestEqual(TEXT("3.2s 时东口已发 4 辆"), EastSnap.DispatchedCount, 4);
	TestEqual(TEXT("主角应已前进至东口队首第 1 位"), EastSnap.HeroQueuePositionInGate, 1);
	TestTrue(TEXT("UpcomingVehicles[0] 必须为主角车"), !EastSnap.UpcomingVehicles.IsEmpty() && EastSnap.UpcomingVehicles[0].bIsPlayerHeroVehicle);

	// 继续推进至 t = 3.6s，主角发车
	for (int32 Step = 0; Step < 24; ++Step)
	{
		Runtime.AdvanceFixedStep(1.0f / 60.0f, Routing, AlwaysClear, ZeroQueue, Orders, DirtyGates);
		for (const FTrafficDispatchSpawnOrder& Order : Orders)
		{
			if (Order.bIsPlayerHeroVehicle)
			{
				bHeroSpawned = true;
				HeroSpawnLane = Order.SpawnLaneIndex;
				Runtime.NotifyVehicleSpawned(Order.VehicleRunId, TEXT("Veh_HERO_Test"), FMassEntityHandle(10, 1), Order.SpawnLaneIndex, Routing);
			}
		}
	}

	TestTrue(TEXT("3.6s 前主角车应准确发出"), bHeroSpawned);
	TestTrue(TEXT("主角分配到有效入口车道"), HeroSpawnLane != INDEX_NONE);
	TestEqual(TEXT("主角发车后状态应切为 ActiveOnRoadNetwork"), Runtime.GetHeroTrackingSnapshot().LocationState, EHeroVehicleLocationState::ActiveOnRoadNetwork);

	Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 12, EastSnap);
	TestEqual(TEXT("主角发出后东口排位归为 INDEX_NONE"), EastSnap.HeroQueuePositionInGate, INDEX_NONE);

	// 模拟主角抵达目标出口
	Runtime.NotifyVehicleFinished(Runtime.GetHeroVehicleRunId(), ETrafficVehicleFinishReason::ArrivedAtTarget, FVector(-6200.0, 0.0, 0.0));
	TestEqual(TEXT("主角压线后状态应为 ArrivedAtTarget"), Runtime.GetHeroTrackingSnapshot().LocationState, EHeroVehicleLocationState::ArrivedAtTarget);
	TestTrue(TEXT("到达后归一化进度为 1.0"), FMath::IsNearlyEqual(Runtime.GetHeroTrackingSnapshot().NormalizedRouteProgress, 1.0f, 1e-3f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingCongestionDelayTest,
	"TrafficSim.Staging.CongestionDelayAndZeroDrop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingCongestionDelayTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCross(Snapshots, Gates);

	FZoneGraphStorage Storage;
	FString Error;
	if (!FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error))
	{
		return false;
	}
	FTrafficODRoutingTable Routing;
	if (!Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error))
	{
		return false;
	}

	FTrafficDemandSchedule Schedule;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = true;
	Schedule.HeroVehicle.OriginGateId = TEXT("East");
	Schedule.HeroVehicle.TargetGateId = TEXT("West");
	Schedule.HeroVehicle.ScheduledSpawnTime = 1.0f;

	FTrafficScheduledDispatchRuntime Runtime;
	if (!TestTrue(TEXT("仅主角排班构建成功"), Runtime.BuildFromSchedule(Schedule, Routing, TArray<float>{ 1.0f }, Error)))
	{
		return false;
	}

	TArray<FTrafficDispatchSpawnOrder> Orders;
	TArray<int32> DirtyGates;
	auto NeverClear = [](int32, int32) { return false; };
	auto AlwaysClear = [](int32, int32) { return true; };
	auto ZeroQueue = [](int32) { return 0; };

	// 推进 3 秒，全程入口无净空：验证不丢车、不推进游标、主角切为 DelayedAtBlockedGate
	for (int32 Step = 0; Step < 180; ++Step)
	{
		Runtime.AdvanceFixedStep(1.0f / 60.0f, Routing, NeverClear, ZeroQueue, Orders, DirtyGates);
		TestEqual(TEXT("入口堵死期间不应发车"), Orders.Num(), 0);
	}

	const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
	FTrafficGateDispatchQueueSnapshot EastSnap;
	Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 5, EastSnap);
	TestTrue(TEXT("东口应标记入口拥堵卡口"), EastSnap.bHeadDelayedByCongestion);
	TestEqual(TEXT("未丢车：剩余待发仍为 1"), EastSnap.RemainingCount, 1);
	TestEqual(TEXT("主角状态应为 DelayedAtBlockedGate"), Runtime.GetHeroTrackingSnapshot().LocationState, EHeroVehicleLocationState::DelayedAtBlockedGate);

	// 放开入口净空：下一子步立刻发车并清除拥堵标记
	Runtime.AdvanceFixedStep(1.0f / 60.0f, Routing, AlwaysClear, ZeroQueue, Orders, DirtyGates);
	TestEqual(TEXT("入口恢复净空后立即补发主角车"), Orders.Num(), 1);
	TestTrue(TEXT("补发车辆为主角车"), Orders.Num() == 1 && Orders[0].bIsPlayerHeroVehicle);

	Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 5, EastSnap);
	TestFalse(TEXT("发车后拥堵卡口标志应清除"), EastSnap.bHeadDelayedByCongestion);
	TestEqual(TEXT("发车后剩余待发归零"), EastSnap.RemainingCount, 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingGeometryAndDraftPrecheckTest,
	"TrafficSim.Staging.OuterGeometryAndDraftBrokenRoutePrecheck",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingGeometryAndDraftPrecheckTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	TArray<FZoneShapeSnapshot> OpenSnapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCross(OpenSnapshots, Gates, FSlotInfor::AllTurnMask);

	FZoneGraphStorage OpenStorage;
	FString Error;
	if (!FRoadNetworkRebuilder::TryRebuild(OpenSnapshots, OpenStorage, Error))
	{
		return false;
	}
	FTrafficODRoutingTable OpenRouting;
	if (!OpenRouting.Rebuild(OpenStorage, Gates, OpenSnapshots, FZoneGraphTag::None, nullptr, &Error))
	{
		return false;
	}

	// 1. 验证东口驶入方向朝 -X（指向路口中心），且发车台所有槽位严格位于红框切面外侧（X > FarPos.X）
	const int32 EastIdx = OpenRouting.FindGateIndexById(TEXT("East"));
	const FTrafficResolvedGateBinding* EastGate = OpenRouting.GetResolvedGate(EastIdx);
	if (!TestNotNull(TEXT("东口绑定有效"), EastGate))
	{
		return false;
	}
	TestTrue(TEXT("东口驶入方向应指向 -X"), EastGate->InwardDirection.X < -0.95);
	TestTrue(TEXT("红框估算断面总宽合理 (>=1000cm)"), EastGate->EstimatedSectionWidthCm >= 1000.0f);

	FTrafficDemandSchedule Schedule;
	Schedule.Gates = Gates;
	FTrafficODWaveEntry WaveWest;
	WaveWest.OriginGateId = TEXT("East");
	WaveWest.TargetGateId = TEXT("West");
	WaveWest.VehicleCount = 5;
	Schedule.Waves.Add(WaveWest);

	FTrafficODWaveEntry WaveNorth;
	WaveNorth.OriginGateId = TEXT("East");
	WaveNorth.TargetGateId = TEXT("North");
	WaveNorth.VehicleCount = 3;
	Schedule.Waves.Add(WaveNorth);

	FTrafficScheduledDispatchRuntime Runtime;
	TestTrue(TEXT("排班构建成功"), Runtime.BuildFromSchedule(Schedule, OpenRouting, TArray<float>{ 1.0f }, Error));

	FTrafficGateDispatchQueueSnapshot EastSnap;
	Runtime.BuildGateSnapshot(EastIdx, OpenRouting, DefaultDisplayMeta, 12, EastSnap);
	const FTransform DockBase = ATrafficStagingDockActor::ComputeDockBaseTransform(EastSnap, 150.0f);
	TArray<FTransform> LocalSlots;
	ATrafficStagingDockActor::ComputeSlotLocalTransforms(5, 2, 620.0f, 320.0f, 2.0f, 0.88f, LocalSlots);
	TestEqual(TEXT("应生成 5 个槽位变换"), LocalSlots.Num(), 5);
	for (int32 i = 0; i < LocalSlots.Num(); ++i)
	{
		const FTransform WorldSlot = LocalSlots[i] * DockBase;
		const double ProjectionAlongInward = FVector::DotProduct(WorldSlot.GetLocation() - EastSnap.AnchorLocation, EastSnap.InwardDirection);
		TestTrue(FString::Printf(TEXT("槽位 #%d 必须严格位于红框切面外侧(投影 < -150cm)"), i), ProjectionAlongInward < -150.0);
		const double HeadingDot = FVector::DotProduct(WorldSlot.GetUnitAxis(EAxis::X), EastSnap.InwardDirection);
		TestTrue(FString::Printf(TEXT("槽位 #%d 车头必须朝向驶入方向"), i), HeadingDot > 0.99);
	}

	// 2. 验证编辑草稿封死东口直行转向后，断路预检立即将西口标红为不可达，而右转北口保持可达
	TestFalse(TEXT("全连通草稿下无断路去向"), EastSnap.HasAnyBrokenTargetRoute());

	TArray<FZoneShapeSnapshot> RightOnlySnapshots;
	TArray<FTrafficGateDefinition> UnusedGates;
	BuildSingleCross(RightOnlySnapshots, UnusedGates, static_cast<int32>(EZoneLaneTurnFlags::RightTurn));

	FZoneGraphStorage DraftStorage;
	if (!TestTrue(TEXT("重建仅右转草稿路网成功"), FRoadNetworkRebuilder::TryRebuild(RightOnlySnapshots, DraftStorage, Error)))
	{
		return false;
	}
	FTrafficODRoutingTable DraftRouting;
	if (!TestTrue(TEXT("构建仅右转草稿路由表成功"), DraftRouting.Rebuild(DraftStorage, Gates, RightOnlySnapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	Runtime.RefreshDraftReachability(OpenRouting, &DraftRouting);
	Runtime.BuildGateSnapshot(EastIdx, OpenRouting, DefaultDisplayMeta, 12, EastSnap);
	TestTrue(TEXT("封死直行后东口应检测到断路去向"), EastSnap.HasAnyBrokenTargetRoute());

	bool bWestBroken = false;
	bool bNorthReachable = false;
	for (const FTrafficGateTargetDemandSummary& Summary : EastSnap.TargetSummaries)
	{
		if (Summary.TargetGateId == TEXT("West"))
		{
			bWestBroken = !Summary.bReachableInCurrentDraft;
		}
		else if (Summary.TargetGateId == TEXT("North"))
		{
			bNorthReachable = Summary.bReachableInCurrentDraft;
		}
	}
	TestTrue(TEXT("西口（直行）在草稿预检中应标为断路"), bWestBroken);
	TestTrue(TEXT("北口（右转）在草稿预检中仍应保持连通"), bNorthReachable);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingFixedTrunkPreplaceAndLaneAlignTest,
	"TrafficSim.Staging.FixedTrunkPreplaceAndHalfWidthLaneAlignment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingFixedTrunkPreplaceAndLaneAlignTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCross(Snapshots, Gates, FSlotInfor::AllTurnMask);

	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("构建十字路网成功"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}
	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("构建 OD 路由表成功"), Routing.Rebuild(Storage, Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	// 1. 验证半幅进口道锚点、全路段进路口链与停止线安全缓冲（默认 220cm）
	const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
	const FTrafficResolvedGateBinding* EastGate = Routing.GetResolvedGate(EastIdx);
	if (!TestNotNull(TEXT("东口绑定有效"), EastGate))
	{
		return false;
	}
	TestEqual(TEXT("东口应有 2 条有序进口道锚点"), EastGate->EntryLaneAnchors.Num(), 2);
	TestTrue(TEXT("进口道半幅宽度应远小于整路总宽(不侵入对向出口道)"),
		EastGate->EntryHalfWidthCm < EastGate->EstimatedSectionWidthCm - 200.0f);
	for (const FTrafficGateEntryLaneAnchor& Anchor : EastGate->EntryLaneAnchors)
	{
		TestTrue(TEXT("进路口连续链至少包含入口车道自身"), !Anchor.ApproachChainLaneIndices.IsEmpty());
		TestTrue(TEXT("安全预置终点应距停止线保留标准安全距 (>=120cm)"),
			Anchor.SafePreplaceEndDistCm <= Anchor.LaneLengthCm - 120.0f);
		TestTrue(TEXT("50m 进口路段可供填满预置的有效总长应 >= 4500cm"),
			Anchor.ApproachTotalLengthCm >= 4500.0f);
	}

	// 2. 构建东口 8 辆车排班（含 11.3m 大巴与第 7 位主角）并启用全路段填满预置
	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 2026;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = true;
	Schedule.HeroVehicle.OriginGateId = TEXT("East");
	Schedule.HeroVehicle.TargetGateId = TEXT("West");
	Schedule.HeroVehicle.ScheduledSpawnTime = 12.0f;
	Schedule.HeroVehicle.HeroPaintFraction = 0.22f;

	FTrafficODWaveEntry EastWave;
	EastWave.OriginGateId = TEXT("East");
	EastWave.TargetGateId = TEXT("West");
	EastWave.VehicleCount = 7;
	EastWave.StartTimeSeconds = 0.0f;
	EastWave.IntervalSeconds = 2.0f;
	Schedule.Waves.Add(EastWave);

	// 车型 0=小车 480cm，车型 1=大巴 1134cm
	auto TestLengthLookup = [](const int32 TypeIdx) -> float { return (TypeIdx == 1) ? 1134.0f : 480.0f; };
	FTrafficScheduledDispatchRuntime Runtime;
	if (!TestTrue(TEXT("构建全路段预置排班运行时成功"),
		Runtime.BuildFromSchedule(Schedule, Routing, TArray<float>{ 0.7f, 0.3f }, Error, &Storage, TestLengthLookup)))
	{
		return false;
	}

	FTrafficGateDispatchQueueSnapshot EastSnap;
	TestTrue(TEXT("获取东口快照成功"), Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 16, EastSnap));
	TestEqual(TEXT("50m 双进口道应足以将 8 辆车全部填满预置在真实路面上"), EastSnap.PreplacedOnRoadCount, 8);

	// 3. 验证主角车 100% 停在真实进口道路面队尾，且同车道任意相邻两车间距严格不穿模
	bool bFoundHeroOnRoad = false;
	int32 HeroColIdx = INDEX_NONE;
	float HeroDistAlongLane = FLT_MAX;
	TMap<int32, TArray<TPair<float, float>>> ColIntervals; // ColIdx -> (CenterDist, HalfLen)

	for (const FTrafficUpcomingVehicleEntry& Up : EastSnap.UpcomingVehicles)
	{
		TestTrue(TEXT("每辆待发车均绑定了有效入口车道索引"), Up.AssignedEntryLaneIndex != INDEX_NONE);
		TestTrue(TEXT("每辆车车漆色阶严格位于有效非零区间 [0.04, 0.96]"),
			Up.PaintRandomFraction >= 0.04f && Up.PaintRandomFraction <= 0.96f);
		if (Up.bPreplacedOnFixedTrunk)
		{
			const float HalfLen = TestLengthLookup(Up.VehicleTypeIndex) * 0.5f;
			ColIntervals.FindOrAdd(Up.AssignedEntryColumnIndex).Emplace(Up.PreplacedDistanceAlongLane, HalfLen);
			if (Up.bIsPlayerHeroVehicle)
			{
				bFoundHeroOnRoad = true;
				HeroColIdx = Up.AssignedEntryColumnIndex;
				HeroDistAlongLane = Up.PreplacedDistanceAlongLane;
			}
		}
	}

	TestTrue(TEXT("主角车必须 100% 预置停放在真实路面上"), bFoundHeroOnRoad);
	for (TPair<int32, TArray<TPair<float, float>>>& Pair : ColIntervals)
	{
		Pair.Value.Sort([](const TPair<float, float>& A, const TPair<float, float>& B) { return A.Key < B.Key; });
		for (int32 i = 1; i < Pair.Value.Num(); ++i)
		{
			const float RearFrontEdge = Pair.Value[i - 1].Key + Pair.Value[i - 1].Value;
			const float FrontRearEdge = Pair.Value[i].Key - Pair.Value[i].Value;
			TestTrue(TEXT("同车道混排大巴与小车绝不允许前后保险杠重叠穿模"), FrontRearEdge - RearFrontEdge >= 100.0f);
		}
		if (Pair.Key == HeroColIdx && !Pair.Value.IsEmpty())
		{
			TestTrue(TEXT("主角车必须处于所属进口道排队长龙的最后一位(沿线距离最小)"),
				FMath::IsNearlyEqual(Pair.Value[0].Key, HeroDistAlongLane, 1.0f));
		}
	}

	// 4. 验证开始运行 t=0 原地无缝消费全部路面预置车（含主角车与固定车漆）
	TArray<FTrafficDispatchSpawnOrder> PreplacedOrders;
	Runtime.ConsumePreplacedVehiclesForRunStart(Routing, PreplacedOrders);
	TestEqual(TEXT("t=0 消费车数应严格等于 PreplacedOnRoadCount"), PreplacedOrders.Num(), EastSnap.PreplacedOnRoadCount);
	bool bHeroInPreplacedOrders = false;
	for (const FTrafficDispatchSpawnOrder& Order : PreplacedOrders)
	{
		TestTrue(TEXT("原地起步车必须使用显式沿线距离"), Order.bUseExplicitSpawnDistance);
		TestTrue(TEXT("原地起步车必须零初速无缝启动"), Order.bZeroInitialSpeed);
		TestTrue(TEXT("原地起步车透传有效非零车漆色阶"), Order.PaintRandomFraction >= 0.04f && Order.PaintRandomFraction <= 0.96f);
		if (Order.bIsPlayerHeroVehicle)
		{
			bHeroInPreplacedOrders = true;
			TestTrue(TEXT("主角车透传固定车漆色阶 0.22"), FMath::IsNearlyEqual(Order.PaintRandomFraction, 0.22f, 1e-3f));
		}
	}
	TestTrue(TEXT("主角车必须在 t=0 随路面车阵原地起步"), bHeroInPreplacedOrders);

	FTrafficGateDispatchQueueSnapshot AfterStartSnap;
	Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 16, AfterStartSnap);
	TestEqual(TEXT("t=0 消费后 DispatchedCount 应精确等于路面预置车数"), AfterStartSnap.DispatchedCount, PreplacedOrders.Num());
	TestEqual(TEXT("t=0 消费后剩余路面未移交预置车归零"), AfterStartSnap.PreplacedOnRoadCount, 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingLockedLaneDetourAndPaintTest,
	"TrafficSim.Staging.LockedLaneDetourAndPaintPacking",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingLockedLaneDetourAndPaintTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	// 1. 验证固定车漆 PackedParam1 打包/解包与刹车灯标志位互不干扰
	const float TestFraction = 0.73f;
	const uint16 BrakeFlags = static_cast<uint16>((1u << 4) | (1u << 5));
	const float PackedOff = TrafficVehicleVisualUtil::PackMassTrafficCustomDataParam1(TestFraction, 0u);
	const float PackedBrake = TrafficVehicleVisualUtil::PackMassTrafficCustomDataParam1(TestFraction, BrakeFlags);
	TestTrue(TEXT("无灯打包解包误差 < 0.005"),
		FMath::Abs(TrafficVehicleVisualUtil::UnpackPaintFractionFromCustomDataParam1(PackedOff) - TestFraction) < 0.005f);
	TestTrue(TEXT("亮刹车灯时低16位车漆色阶保持完全不变"),
		FMath::Abs(TrafficVehicleVisualUtil::UnpackPaintFractionFromCustomDataParam1(PackedBrake) - TestFraction) < 0.005f);

	// 2. 验证锁死原位 + 改道偏航预警：初始东口全转向排满去西口车辆，改道为仅右转后车辆锁在原列且标为 ForcedDetour
	TArray<FZoneShapeSnapshot> OpenSnapshots;
	TArray<FTrafficGateDefinition> Gates;
	BuildSingleCross(OpenSnapshots, Gates, FSlotInfor::AllTurnMask);

	FZoneGraphStorage OpenStorage;
	FString Error;
	if (!TestTrue(TEXT("构建初始全转向十字路网"), FRoadNetworkRebuilder::TryRebuild(OpenSnapshots, OpenStorage, Error)))
	{
		return false;
	}
	FTrafficODRoutingTable OpenRouting;
	if (!TestTrue(TEXT("构建初始路由表"), OpenRouting.Rebuild(OpenStorage, Gates, OpenSnapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	FTrafficDemandSchedule Schedule;
	Schedule.RandomSeed = 777;
	Schedule.DetourPenaltyPerVehicle = 50;
	Schedule.Gates = Gates;
	Schedule.HeroVehicle.bEnabled = true;
	Schedule.HeroVehicle.OriginGateId = TEXT("East");
	Schedule.HeroVehicle.TargetGateId = TEXT("West");
	Schedule.HeroVehicle.ScheduledSpawnTime = 8.0f;

	FTrafficODWaveEntry EastToWest;
	EastToWest.OriginGateId = TEXT("East");
	EastToWest.TargetGateId = TEXT("West");
	EastToWest.VehicleCount = 4;
	Schedule.Waves.Add(EastToWest);

	FTrafficScheduledDispatchRuntime Runtime;
	if (!TestTrue(TEXT("构建排班运行时"),
		Runtime.BuildFromSchedule(Schedule, OpenRouting, TArray<float>{ 1.0f }, Error, &OpenStorage, [](int32) { return 480.0f; })))
	{
		return false;
	}

	const int32 EastIdx = OpenRouting.FindGateIndexById(TEXT("East"));
	FTrafficGateDispatchQueueSnapshot BeforeSnap;
	Runtime.BuildGateSnapshot(EastIdx, OpenRouting, DefaultDisplayMeta, 12, BeforeSnap);
	TestEqual(TEXT("初始全连通下偏航车数应为 0"), BeforeSnap.ForcedDetourPreviewCount, 0);

	TMap<int32, int32> InitialColByRunId;
	for (const FTrafficUpcomingVehicleEntry& Up : BeforeSnap.UpcomingVehicles)
	{
		InitialColByRunId.Add(Up.VehicleRunId, Up.AssignedEntryColumnIndex);
	}

	// 将东口所有车道改为「仅右转」（直行去西口被阻断，但仍有合法右转出向 -> ForcedDetour）
	TArray<FZoneShapeSnapshot> RightOnlySnapshots;
	TArray<FTrafficGateDefinition> UnusedGates;
	BuildSingleCross(RightOnlySnapshots, UnusedGates, static_cast<int32>(EZoneLaneTurnFlags::RightTurn));
	FZoneGraphStorage RightStorage;
	FTrafficODRoutingTable RightRouting;
	if (!TestTrue(TEXT("构建仅右转路网"), FRoadNetworkRebuilder::TryRebuild(RightOnlySnapshots, RightStorage, Error))
		|| !TestTrue(TEXT("构建仅右转路由表"), RightRouting.Rebuild(RightStorage, Gates, RightOnlySnapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	Runtime.RebindAfterGraphRebuild(RightRouting, nullptr, &RightStorage, [](int32) { return 480.0f; });
	FTrafficGateDispatchQueueSnapshot AfterSnap;
	Runtime.BuildGateSnapshot(EastIdx, RightRouting, DefaultDisplayMeta, 12, AfterSnap);
	TestEqual(TEXT("改仅右转后全部 5 辆去西口的路面车均应被标为被迫偏航"), AfterSnap.ForcedDetourPreviewCount, 5);
	TestTrue(TEXT("主角快照应立即标记 bWillDetourInCurrentDraft"), Runtime.GetHeroTrackingSnapshot().bWillDetourInCurrentDraft);

	for (const FTrafficUpcomingVehicleEntry& Up : AfterSnap.UpcomingVehicles)
	{
		const int32* OldCol = InitialColByRunId.Find(Up.VehicleRunId);
		TestTrue(TEXT("改箭头后路面车辆必须原地锁死在原车道列"), OldCol && *OldCol == Up.AssignedEntryColumnIndex);
		TestEqual(TEXT("每辆去西口的车均应为 ForcedDetour 状态"), Up.PreplacedRouteStatus, EPreplacedVehicleRouteStatus::ForcedDetour);
	}

	// 3. 验证主角偏航驶入错误出口终态与遥测守恒
	Runtime.NotifyVehicleFinished(Runtime.GetHeroVehicleRunId(), ETrafficVehicleFinishReason::DetouredWrongExit, FVector(0.0, -6200.0, 0.0));
	TestEqual(TEXT("主角误入错误出口后状态应切为 DetouredWrongExit"),
		Runtime.GetHeroTrackingSnapshot().LocationState, EHeroVehicleLocationState::DetouredWrongExit);

	FTrafficRunTelemetrySnapshot Telemetry;
	Telemetry.Reset(5);
	Telemetry.PendingSpawnCount = 0;
	Telemetry.ArrivedCount = 3;
	Telemetry.DetouredCount = 2;
	Telemetry.TotalDetourPenaltyPoints = 100;
	TestTrue(TEXT("含偏航车辆的遥测计数守恒必须成立"), Telemetry.IsAccountingConsistent());
	TestFalse(TEXT("纯社会车偏航不触发硬事故阻断"), Telemetry.HasAnyIncident());
	Telemetry.bHeroDetouredWrongExit = true;
	TestTrue(TEXT("主角偏航误入非公司出口必须触发失败事故标记"), Telemetry.HasAnyIncident());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficStagingExplicitPlacedVehiclesAndSeamRemapTest,
	"TrafficSim.Staging.ExplicitPlacedVehiclesAndShortCodeAndSeamRemap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficStagingExplicitPlacedVehiclesAndSeamRemapTest::RunTest(const FString& Parameters)
{
	using namespace TrafficStagingTestHelpers;

	// 1. 验证默认终点短代号唯一分配 [A/B/C/D] 与显式摆车精确落位（不依赖旧 LaneIndex）
	TArray<FZoneShapeSnapshot> Snapshots;
	TArray<FTrafficGateDefinition> AutoGates;
	BuildSingleCross(Snapshots, AutoGates, FSlotInfor::AllTurnMask);
	// 清空手填 Gates 让 Rebuild 走 AutoDiscoverDefaultGates 自动分配 ShortCode
	FZoneGraphStorage Storage;
	FString Error;
	if (!TestTrue(TEXT("构建十字路网"), FRoadNetworkRebuilder::TryRebuild(Snapshots, Storage, Error)))
	{
		return false;
	}

	TArray<FTrafficGateDefinition> DiscoveredGates;
	FTrafficODRoutingTable::AutoDiscoverDefaultGates(Storage, Snapshots, DiscoveredGates);
	TestEqual(TEXT("应自动发现 4 个外围终点"), DiscoveredGates.Num(), 4);
	TSet<FString> UniqueShortCodes;
	for (const FTrafficGateDefinition& G : DiscoveredGates)
	{
		TestFalse(TEXT("每个自动发现的终点必须拥有非空短代号"), G.ShortCode.IsEmpty());
		UniqueShortCodes.Add(G.ShortCode);
	}
	TestEqual(TEXT("4 个终点的短代号必须互不重复"), UniqueShortCodes.Num(), 4);

	FTrafficODRoutingTable Routing;
	if (!TestTrue(TEXT("构建路由表"), Routing.Rebuild(Storage, DiscoveredGates, Snapshots, FZoneGraphTag::None, nullptr, &Error)))
	{
		return false;
	}

	// 构造 3 辆编辑器显式摆车：2 辆在东口第1进口道，外加 1 辆直接摆放在西口出口车道上的带标签社会车
	UTrafficLevelVehicleLayoutAsset* LayoutA = NewObject<UTrafficLevelVehicleLayoutAsset>();
	LayoutA->BlockOriginTransform = FTransform::Identity;
	LayoutA->Gates = DiscoveredGates;

	const int32 ExitLaneTestFlags =
		static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)
		| static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver);

	FTrafficPlacedVehicleSpec BusSpec;
	BusSpec.PlacementGuid = FGuid::NewGuid();
	BusSpec.VehicleTypeIndex = 1;
	BusSpec.OriginGateId = TEXT("East");
	BusSpec.TargetGateId = TEXT("West");
	BusSpec.LockedLaneColumnIndex = 0;
	BusSpec.DistBackFromStopLineCm = 700.0f;
	BusSpec.PaintRandomFraction = 0.81f;
	BusSpec.BehaviorTagFlags = static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle);
	LayoutA->ExplicitPlacedVehicles.Add(BusSpec);

	FTrafficPlacedVehicleSpec HeroSpec;
	HeroSpec.PlacementGuid = FGuid::NewGuid();
	HeroSpec.bIsPlayerHeroVehicle = true;
	HeroSpec.VehicleTypeIndex = 0;
	HeroSpec.OriginGateId = TEXT("East");
	HeroSpec.TargetGateId = TEXT("West");
	HeroSpec.LockedLaneColumnIndex = 0;
	HeroSpec.DistBackFromStopLineCm = 2200.0f;
	HeroSpec.PaintRandomFraction = 0.19f;
	LayoutA->ExplicitPlacedVehicles.Add(HeroSpec);

	// 取出西口真实出口车道中心位置，摆放 1 辆出口道车辆（验证不跨护栏吸附、编辑态可见、运行态带标签起步）
	const int32 WestGateIdx = Routing.FindGateIndexById(TEXT("West"));
	const FTrafficResolvedGateBinding* WestBinding = Routing.GetResolvedGate(WestGateIdx);
	TestTrue(TEXT("西口应存在出口车道"), WestBinding != nullptr && !WestBinding->ExitLaneIndices.IsEmpty());
	FZoneGraphLaneLocation WestExitMidLoc;
	const int32 WestExitLaneIdx = WestBinding ? WestBinding->ExitLaneIndices[0] : INDEX_NONE;
	float WestExitLaneLen = 0.0f;
	UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(WestExitLaneIdx), WestExitLaneLen);
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(WestExitLaneIdx), WestExitLaneLen * 0.5f, WestExitMidLoc);

	FTrafficPlacedVehicleSpec ExitLaneCarSpec;
	ExitLaneCarSpec.PlacementGuid = FGuid::NewGuid();
	ExitLaneCarSpec.VehicleTypeIndex = 0;
	ExitLaneCarSpec.OriginGateId = NAME_None;
	ExitLaneCarSpec.TargetGateId = TEXT("West");
	ExitLaneCarSpec.LockedLaneColumnIndex = INDEX_NONE;
	ExitLaneCarSpec.AuthoredWorldLocation = WestExitMidLoc.Position;
	ExitLaneCarSpec.AuthoredWorldRotation = WestExitMidLoc.Tangent.Rotation();
	ExitLaneCarSpec.PaintRandomFraction = 0.63f;
	ExitLaneCarSpec.BehaviorTagFlags = ExitLaneTestFlags;
	LayoutA->ExplicitPlacedVehicles.Add(ExitLaneCarSpec);

	FTrafficDemandSchedule Schedule;
	LayoutA->BuildDemandSchedule(Schedule);
	TestEqual(TEXT("BuildDemandSchedule 应导出 3 辆显式摆车"), Schedule.ExplicitPlacedVehicles.Num(), 3);

	FTrafficScheduledDispatchRuntime Runtime;
	if (!TestTrue(TEXT("显式摆车运行时构建成功"),
		Runtime.BuildFromSchedule(Schedule, Routing, TArray<float>{ 0.5f, 0.5f }, Error, &Storage,
			[](int32 TypeIdx) { return TypeIdx == 1 ? 1134.0f : 480.0f; })))
	{
		return false;
	}

	const int32 EastIdx = Routing.FindGateIndexById(TEXT("East"));
	FTrafficGateDispatchQueueSnapshot EastSnap;
	TestTrue(TEXT("获取东口快照"), Runtime.BuildGateSnapshot(EastIdx, Routing, DefaultDisplayMeta, 12, EastSnap));
	TestEqual(TEXT("东口路面显式预置车数应严格为 2"), EastSnap.PreplacedOnRoadCount, 2);
	TestFalse(TEXT("东口快照应携带非空短代号 ShortCode"), EastSnap.ShortCode.IsEmpty());

	// 验证 BuildAllActiveGateSnapshots 包含出口道车辆的独立预览组（GateIndex == INDEX_NONE）
	TArray<FTrafficGateDispatchQueueSnapshot> AllSnaps;
	Runtime.BuildAllActiveGateSnapshots(Routing, DefaultDisplayMeta, 12, AllSnaps);
	bool bFoundExitPreviewGroup = false;
	for (const FTrafficGateDispatchQueueSnapshot& Snap : AllSnaps)
	{
		if (Snap.GateIndex == INDEX_NONE && Snap.PreplacedOnRoadCount == 1 && Snap.UpcomingVehicles.Num() == 1)
		{
			TestEqual(TEXT("出口道预览车辆应完整透传个性标签位掩码"), Snap.UpcomingVehicles[0].BehaviorTagFlags, ExitLaneTestFlags);
			bFoundExitPreviewGroup = true;
		}
	}
	TestTrue(TEXT("BuildAllActiveGateSnapshots 应包含出口道预置车预览组以保证游戏编辑态可见"), bFoundExitPreviewGroup);

	TArray<FTrafficDispatchSpawnOrder> PreplacedOrders;
	Runtime.ConsumePreplacedVehiclesForRunStart(Routing, PreplacedOrders);
	TestEqual(TEXT("t=0 消费车数应严格为 3（含出口道车辆）"), PreplacedOrders.Num(), 3);
	bool bMatchedBusPaint = false;
	bool bMatchedHeroPaint = false;
	bool bMatchedExitCar = false;
	for (const FTrafficDispatchSpawnOrder& Order : PreplacedOrders)
	{
		if (Order.VehicleTypeIndex == 1 && FMath::IsNearlyEqual(Order.PaintRandomFraction, 0.81f, 1e-3f))
		{
			bMatchedBusPaint = true;
			TestEqual(TEXT("大巴应透传龟速慢车标签"), Order.BehaviorTagFlags, static_cast<int32>(ETrafficVehicleBehaviorTags::SlowVehicle));
		}
		if (Order.bIsPlayerHeroVehicle && FMath::IsNearlyEqual(Order.PaintRandomFraction, 0.19f, 1e-3f))
		{
			bMatchedHeroPaint = true;
		}
		if (Order.OriginGateIndex == INDEX_NONE && FMath::IsNearlyEqual(Order.PaintRandomFraction, 0.63f, 1e-3f))
		{
			TestEqual(TEXT("出口道摆车必须留在西口出口车道（绝不跨护栏误吸进入口道）"),
				Routing.GetExitGateIndexForLane(Order.SpawnLaneIndex), WestGateIdx);
			TestEqual(TEXT("出口道摆车必须透传爱加塞+实习车标签"), Order.BehaviorTagFlags, ExitLaneTestFlags);
			bMatchedExitCar = true;
		}
	}
	TestTrue(TEXT("显式摆放大巴必须精确保留编辑器锁定车漆 0.81"), bMatchedBusPaint);
	TestTrue(TEXT("显式摆放主角必须精确保留编辑器锁定车漆 0.19"), bMatchedHeroPaint);
	TestTrue(TEXT("显式摆放出口道社会车必须在 t=0 留在原出口道并透传标签"), bMatchedExitCar);

	// 2. 验证组合关 A+B 拼接：盒体平移 + 前缀 + 接缝目的地重映射（A_West 拼通吸收后自动映射到 B_West）
	FTrafficDemandSchedule CombinedSchedule;
	TMap<FName, FName> SeamRemap;
	SeamRemap.Add(TEXT("A_West"), TEXT("B_West")); // 模拟 A_West 变为内部接缝并顺延到 B_West
	LayoutA->BuildDemandScheduleTransformed(
		CombinedSchedule,
		FTransform(FRotator::ZeroRotator, FVector(12000.0, 0.0, 0.0)),
		TEXT("A_"),
		&SeamRemap);

	TestEqual(TEXT("被接缝吸收的 A_West 不应再作为外围终点保留（4-1=3）"), CombinedSchedule.Gates.Num(), 3);
	TestEqual(TEXT("平移后显式车辆应全部保留并重映射目的地至 B_West"), CombinedSchedule.ExplicitPlacedVehicles.Num(), 3);
	for (const FTrafficPlacedVehicleSpec& CombinedSpec : CombinedSchedule.ExplicitPlacedVehicles)
	{
		TestEqual(TEXT("原目标 A_West 应被自动重映射为 B_West"), CombinedSpec.TargetGateId, FName(TEXT("B_West")));
	}

	// 3. 验证方案 A（分口流控确定性权重抽样 + 拼关接缝目标权重重映射）与方案 B（显式摆车后叠加带个性标签的定时增援波次）
	{
		FRandomStream TestStream(2035);
		const TArray<int32> CandIds = { 10, 20, 30 };
		const TArray<float> CandWeights = { 0.0f, 1.0f, 9.0f };
		int32 Hit10 = 0, Hit20 = 0, Hit30 = 0;
		for (int32 Sample = 0; Sample < 200; ++Sample)
		{
			const int32 Picked = TrafficSupplementFlowUtil::PickWeightedIndexDeterministic(CandIds, CandWeights, TestStream);
			if (Picked == 10) { ++Hit10; }
			else if (Picked == 20) { ++Hit20; }
			else if (Picked == 30) { ++Hit30; }
		}
		TestEqual(TEXT("权重为 0 的候选目标绝对不应被抽中"), Hit10, 0);
		TestTrue(TEXT("权重 9 的候选命中次数应显著大于权重 1"), Hit30 > Hit20 * 3);

		// 为 LayoutA 东口设置分口流控（1.6s 间隔 + 指向 West 权重 70）+ 1 条带紧急标签的定时增援波次
		for (FTrafficGateDefinition& G : LayoutA->Gates)
		{
			if (G.GateId == TEXT("East"))
			{
				G.SupplementFlow.bEnableSupplementSpawn = true;
				G.SupplementFlow.SpawnIntervalOverrideSeconds = 1.6f;
				G.SupplementFlow.TargetGateWeights.Add(TEXT("West"), 70.0f);
				G.SupplementFlow.TargetGateWeights.Add(TEXT("North"), 30.0f);
			}
		}
		FTrafficODWaveEntry EmerWave;
		EmerWave.OriginGateId = TEXT("East");
		EmerWave.TargetGateId = TEXT("West");
		EmerWave.VehicleTypeIndex = 1;
		EmerWave.VehicleCount = 2;
		EmerWave.StartTimeSeconds = 8.0f;
		EmerWave.IntervalSeconds = 2.0f;
		EmerWave.BehaviorTagFlags = static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority);
		LayoutA->AdditionalWaves.Add(EmerWave);

		// 额外在「未手摆任何车的西口」加 1 条定时波次，验证显式摆车模式下西口 t=0 路面严格保持 0 辆（严禁偷铺路面！）
		FTrafficODWaveEntry WestOnlyWave;
		WestOnlyWave.OriginGateId = TEXT("West");
		WestOnlyWave.TargetGateId = TEXT("East");
		WestOnlyWave.VehicleTypeIndex = 0;
		WestOnlyWave.VehicleCount = 4;
		WestOnlyWave.StartTimeSeconds = 5.0f;
		WestOnlyWave.IntervalSeconds = 2.0f;
		LayoutA->AdditionalWaves.Add(WestOnlyWave);

		FTrafficDemandSchedule WaveSchedule;
		LayoutA->BuildDemandSchedule(WaveSchedule);
		TestTrue(TEXT("存在 AdditionalWaves 时应自动启用 bIncludeWavesAfterExplicitVehicles"), WaveSchedule.bIncludeWavesAfterExplicitVehicles);

		FTrafficODRoutingTable FlowRouting;
		TestTrue(TEXT("含分口流控的路由表重建成功"), FlowRouting.Rebuild(Storage, WaveSchedule.Gates, Snapshots, FZoneGraphTag::None, nullptr, &Error));
		const FTrafficResolvedGateBinding* EastFlowBinding = FlowRouting.GetResolvedGate(FlowRouting.FindGateIndexById(TEXT("East")));
		TestTrue(TEXT("东口应透传分口间隔 1.6s"), EastFlowBinding && FMath::IsNearlyEqual(EastFlowBinding->SupplementFlow.SpawnIntervalOverrideSeconds, 1.6f, 1e-3f));

		TArray<FTrafficScheduledVehicle> ExpandedWithWaves;
		TestTrue(TEXT("显式摆车 + 定时波次合并展开成功"),
			FTrafficODRoutingTable::ExpandDemandSchedule(WaveSchedule, FlowRouting, TArray<float>{ 0.5f, 0.5f }, ExpandedWithWaves, Error));
		TestEqual(TEXT("3 辆路面显式车 + 2 辆东口波次 + 4 辆西口波次应共展开 9 辆"), ExpandedWithWaves.Num(), 9);
		int32 EmerWaveCarCount = 0;
		for (const FTrafficScheduledVehicle& S : ExpandedWithWaves)
		{
			if (S.WaveIndex == 0 && S.BehaviorTagFlags == EmerWave.BehaviorTagFlags && S.ScheduledSpawnTime >= 8.0f - KINDA_SMALL_NUMBER)
			{
				++EmerWaveCarCount;
			}
		}
		TestEqual(TEXT("2 辆增援波次车均应完整透传紧急优先标签与起始时刻"), EmerWaveCarCount, 2);

		// 验证关键回归：西口没有手动摆车，即使西口挂了 4 辆定时波次，t=0 路面预置车数必须严格为 0
		FTrafficScheduledDispatchRuntime WaveRuntime;
		TestTrue(TEXT("含未摆车入口定时波次的运行时构建成功"),
			WaveRuntime.BuildFromSchedule(WaveSchedule, FlowRouting, TArray<float>{ 0.5f, 0.5f }, Error, &Storage,
				[](int32 TypeIdx) { return TypeIdx == 1 ? 1134.0f : 480.0f; }));
		FTrafficGateDispatchQueueSnapshot WestWaveSnap;
		TestTrue(TEXT("获取西口快照"), WaveRuntime.BuildGateSnapshot(FlowRouting.FindGateIndexById(TEXT("West")), FlowRouting, DefaultDisplayMeta, 12, WestWaveSnap));
		TestEqual(TEXT("未手动摆车的西口 t=0 路面预置车数必须严格为 0（严禁将定时波次提前铺满西口路面）"), WestWaveSnap.PreplacedOnRoadCount, 0);
		TestEqual(TEXT("西口剩余待发定时波次车数应保持为 4"), WestWaveSnap.RemainingCount, 4);

		// 验证组合关接缝重映射同步更新分口 TargetGateWeights（A_West -> B_West）
		FTrafficDemandSchedule CombinedFlowSched;
		LayoutA->BuildDemandScheduleTransformed(
			CombinedFlowSched, FTransform::Identity, TEXT("A_"), &SeamRemap);
		bool bFoundRemappedWeight = false;
		for (const FTrafficGateDefinition& CG : CombinedFlowSched.Gates)
		{
			if (CG.GateId == TEXT("A_East"))
			{
				const float* BWestW = CG.SupplementFlow.TargetGateWeights.Find(TEXT("B_West"));
				bFoundRemappedWeight = (BWestW && FMath::IsNearlyEqual(*BWestW, 70.0f, 1e-2f));
			}
		}
		TestTrue(TEXT("组合关拼接时分口目标权重中的 A_West 必须自动重映射为 B_West"), bFoundRemappedWeight);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
