#include "Misc/AutomationTest.h"

#include "Blueprint/UserWidget.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"
#include "RoadChannelizationSplitter.h"
#include "RoadNetworkRebuilder.h"
#include "RoadProceduralGen/CNRoadFacilityAssembler.h"
#include "RoadProceduralGen/RoadBaseMeshBuilder.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"
#include "RoadProceduralGen/RoadMarkingCPDDriver.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralGeneratorActor.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"
#include "RoadProceduralGen/RoadSurfaceMarkingISMBuilder.h"
#include "RoadProceduralGen/RoadsideDistrictAssembler.h"
#include "RoadProceduralGen/TrafficSignalEdgeHUDWidget.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	FZoneLaneProfile MakeLaneProfile(const TCHAR* Name, std::initializer_list<EZoneLaneDirection> Dirs, float WidthCm = 350.0f)
	{
		FZoneLaneProfile Profile;
		Profile.Name = FName(Name);
		for (EZoneLaneDirection Dir : Dirs)
		{
			FZoneLaneDesc& Desc = Profile.Lanes.AddDefaulted_GetRef();
			Desc.Direction = Dir;
			Desc.Width = WidthCm;
		}
		return Profile;
	}

	FZoneShapeSnapshot MakeCrossIntersectionPolygon(const float HalfArmExtentCm, const FZoneLaneProfile& EdgeProfile)
	{
		FZoneShapeSnapshot Poly;
		Poly.ShapeType = FZoneShapeType::Polygon;
		Poly.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
		Poly.ZoneIndex = 0;
		Poly.Tags = FZoneGraphTagMask(1);

		const FVector Anchors[4] = {
			FVector(HalfArmExtentCm, 0.0f, 0.0f),
			FVector(0.0f, HalfArmExtentCm, 0.0f),
			FVector(-HalfArmExtentCm, 0.0f, 0.0f),
			FVector(0.0f, -HalfArmExtentCm, 0.0f),
		};

		for (int32 i = 0; i < 4; ++i)
		{
			FZoneShapePoint Pt(Anchors[i]);
			Pt.Type = FZoneShapePointType::LaneProfile;
			Pt.TangentLength = EdgeProfile.GetLanesTotalWidth() * 0.5f;
			Pt.SetRotationFromForwardAndUp(-Anchors[i].GetSafeNormal(), FVector::UpVector);
			Poly.Points.Add(Pt);
			Poly.AdjustedPoints.Add(Pt);
			Poly.LaneProfiles.Add(EdgeProfile);
			FSlotInfor& Slot = Poly.SlotTypes.AddDefaulted_GetRef().LaneSlots.AddDefaulted_GetRef();
			Slot.SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
		}
		return Poly;
	}

	FZoneShapeSnapshot MakeSplineRoad(
		const int32 ZoneIdx,
		const FVector& StartPos,
		const FVector& EndPos,
		const FZoneLaneProfile& Profile,
		const bool bReverseProfile,
		const bool bCurvedBezier)
	{
		FZoneShapeSnapshot Spline;
		Spline.ShapeType = FZoneShapeType::Spline;
		Spline.ZoneIndex = ZoneIdx;
		Spline.bReverseLaneProfile = bReverseProfile;
		Spline.LaneProfiles.Add(Profile);
		Spline.Tags = FZoneGraphTagMask(1);

		const FVector Dir = (EndPos - StartPos).GetSafeNormal();
		FZoneShapePoint P0(StartPos);
		P0.Rotation = Dir.Rotation();
		P0.Type = bCurvedBezier ? FZoneShapePointType::Bezier : FZoneShapePointType::Sharp;
		P0.TangentLength = bCurvedBezier ? FVector::Dist(StartPos, EndPos) * 0.3f : 0.0f;

		FZoneShapePoint P1(EndPos);
		P1.Rotation = Dir.Rotation();
		P1.Type = bCurvedBezier ? FZoneShapePointType::Bezier : FZoneShapePointType::Sharp;
		P1.TangentLength = bCurvedBezier ? FVector::Dist(StartPos, EndPos) * 0.3f : 0.0f;

		Spline.Points.Add(P0);
		Spline.Points.Add(P1);
		Spline.AdjustedPoints = Spline.Points;
		return Spline;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralTopologyAndCPDMathTest,
	"TrafficSim.RoadProcedural.TopologyAndCPDMath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralTopologyAndCPDMathTest::RunTest(const FString& Parameters)
{
	// 1. 验证 Right -> Left 槽位投影 + 1-based DisplayIndex + DividerV 单行/双向规则
	{
		const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
			TEXT("2In2Out"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });

		TArray<FRoadLaneSlotProjection> Projs;
		float TotalW = 0.0f, DivMin = 0.0f, DivMax = 0.0f;
		FRoadGraphTopologyExtractor::ComputeLaneProjections(Prof2In2Out, Projs, TotalW, DivMin, DivMax);

		TestEqual(TEXT("2进2出总宽应为 1400cm"), TotalW, 1400.0f);
		TestEqual(TEXT("应输出 4 个槽位投影"), Projs.Num(), 4);
		TestTrue(TEXT("最右进口道 SlotIndex=0 -> DisplayIndex=2"), Projs[0].SlotIndex == 0 && Projs[0].DisplayIndex == 2);
		TestTrue(TEXT("内侧进口道 SlotIndex=1 -> DisplayIndex=1"), Projs[1].SlotIndex == 1 && Projs[1].DisplayIndex == 1);
		TestTrue(TEXT("2进2出双黄线应位于 0.5"), FMath::IsNearlyEqual(DivMin, 0.5f, 1e-4f) && FMath::IsNearlyEqual(DivMax, 0.5f, 1e-4f));

		const FZoneLaneProfile Prof3In1Out = MakeLaneProfile(
			TEXT("3In1Out"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });
		FRoadGraphTopologyExtractor::ComputeLaneProjections(Prof3In1Out, Projs, TotalW, DivMin, DivMax);
		TestTrue(TEXT("3进1出双黄线应右偏/左移至 0.75"), FMath::IsNearlyEqual(DivMin, 0.75f, 1e-4f));
		TestEqual(TEXT("3进1出最右槽位 DisplayIndex=3"), Projs[0].DisplayIndex, 3);
		TestEqual(TEXT("3进1出最左进口道 DisplayIndex=1"), Projs[2].DisplayIndex, 1);

		const FZoneLaneProfile ProfOneWay = MakeLaneProfile(
			TEXT("4In0Out"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward });
		FRoadGraphTopologyExtractor::ComputeLaneProjections(ProfOneWay, Projs, TotalW, DivMin, DivMax);
		TestTrue(TEXT("纯单行道必须隐藏双黄线 (DividerVMin < 0)"), DivMin < 0.0f && DivMax < 0.0f);

		const FZoneLaneProfile ProfMedianNone = MakeLaneProfile(
			TEXT("WithMedian"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::None, EZoneLaneDirection::Backward },
			300.0f);
		FRoadGraphTopologyExtractor::ComputeLaneProjections(ProfMedianNone, Projs, TotalW, DivMin, DivMax);
		TestTrue(TEXT("显式 None 分隔带区间应为 [1/3, 2/3]"),
			FMath::IsNearlyEqual(DivMin, 1.0f / 3.0f, 1e-4f) && FMath::IsNearlyEqual(DivMax, 2.0f / 3.0f, 1e-4f));
	}

	// 2. 验证禁止整数强转的安全枚举映射
	TestEqual(TEXT("Straight -> Straight"), ConvertSlotTypeToSignalTurnType(FZoneLaneSlotType::Straight), ETurnType::Straight);
	TestEqual(TEXT("LeftTurn -> LeftTurn"), ConvertSlotTypeToSignalTurnType(FZoneLaneSlotType::LeftTurn), ETurnType::LeftTurn);
	TestEqual(TEXT("RightTurn -> RightTurn"), ConvertSlotTypeToSignalTurnType(FZoneLaneSlotType::RightTurn), ETurnType::RightTurn);
	TestEqual(TEXT("TurnAround -> LeftTurn"), ConvertSlotTypeToSignalTurnType(FZoneLaneSlotType::TurnAround), ETurnType::LeftTurn);

	// 3. 验证 2D Ear-Clipping 三角剖分（凸/凹多边形 & 法向朝 +Z）
	{
		const TArray<FVector2D> ConcaveLPoly = {
			FVector2D(0.0f, 0.0f),
			FVector2D(1000.0f, 0.0f),
			FVector2D(1000.0f, 400.0f),
			FVector2D(400.0f, 400.0f),
			FVector2D(400.0f, 1000.0f),
			FVector2D(0.0f, 1000.0f)
		};
		TArray<int32> Tris;
		const bool bTriOk = FRoadGraphTopologyExtractor::TriangulatePolygon2D_EarClipping(ConcaveLPoly, Tris);
		TestTrue(TEXT("凹 L 形多边形 Ear-Clipping 应成功"), bTriOk);
		TestEqual(TEXT("6 顶点简单多边形应产出 4 个三角形 (12 索引)"), Tris.Num(), 12);

		for (int32 i = 0; i + 2 < Tris.Num(); i += 3)
		{
			const FVector A(ConcaveLPoly[Tris[i]], 0.0f);
			const FVector B(ConcaveLPoly[Tris[i + 1]], 0.0f);
			const FVector C(ConcaveLPoly[Tris[i + 2]], 0.0f);
			// UE ProceduralMesh 左手系：从上方(+Z)看顺时针 (A, B, C) 的叉积 Cross(B-A, C-A).Z < 0 即正面朝 +Z
			const FVector Cross = FVector::CrossProduct(B - A, C - A);
			TestTrue(TEXT("每个剖分三角形必须非退化且 UE 正面朝 +Z"), Cross.Z < -1.0f);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralBuildBaseFromSnapshotsTest,
	"TrafficSim.RoadProcedural.BuildBaseFromSnapshots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralBuildBaseFromSnapshotsTest::RunTest(const FString& Parameters)
{
	// 1. 验证 Phase 0 生成资产全部可干净加载
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("DA_RoadProceduralStyle_CN 应存在并可加载"), StyleDA))
	{
		return false;
	}

	TestNotNull(TEXT("M_Road_Asphalt_Param 应绑定"), StyleDA->BaseMesh.AsphaltMarkingMaterial.Get());
	TestNotNull(TEXT("M_Road_Intersection_Asphalt 应绑定"), StyleDA->BaseMesh.IntersectionAsphaltMaterial.Get());
	TestNotNull(TEXT("MI_Road_TurnArrow_Atlas 应绑定"), StyleDA->SurfaceMarkings.TurnArrowMaterial.Get());
	TestNotNull(TEXT("MI_CN_OverheadLaneSigns_Atlas 应绑定"), StyleDA->CNFacilities.OverheadLaneSignMaterial.Get());
	TestNotNull(TEXT("MI_CN_VariableLaneLED_Atlas 应绑定"), StyleDA->CNFacilities.VariableLaneLEDMaterial.Get());
	TestNotNull(TEXT("MI_TL_Lens_Emissive 应绑定"), StyleDA->CNFacilities.SignalLensMaterial.Get());

	// 2. 在临时世界构建 1 Polygon + 4 Splines（含弯道 + bReverseLaneProfile + 高架路段）
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建临时测试世界"), TestWorld))
	{
		return false;
	}

	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	if (!TestNotNull(TEXT("生成 ARoadProceduralGeneratorActor"), GenActor))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	TestFalse(TEXT("ARoadProceduralGeneratorActor 严禁开启 Tick"), GenActor->PrimaryActorTick.bCanEverTick);
	GenActor->StyleDataAsset = StyleDA;

	const FZoneLaneProfile EdgeProfile = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile OneWayProfile = MakeLaneProfile(
		TEXT("4In0Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward });

	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1400.0f, EdgeProfile));
	// 东侧入路口直道
	Snapshots.Add(MakeSplineRoad(1, FVector(5000.0f, 0.0f, 0.0f), FVector(1400.0f, 0.0f, 0.0f), EdgeProfile, false, false));
	// 北侧弯道 + bReverseLaneProfile=true
	Snapshots.Add(MakeSplineRoad(2, FVector(0.0f, 5000.0f, 0.0f), FVector(0.0f, 1400.0f, 0.0f), EdgeProfile, true, true));
	// 西侧高架路段（Z=600cm >= ElevatedThreshold）
	Snapshots.Add(MakeSplineRoad(3, FVector(-6000.0f, 0.0f, 600.0f), FVector(-1400.0f, 0.0f, 600.0f), EdgeProfile, false, false));
	// 南侧单行入路（独立无接缝也可生成基建）
	Snapshots.Add(MakeSplineRoad(4, FVector(0.0f, -4500.0f, 0.0f), FVector(0.0f, -1400.0f, 0.0f), OneWayProfile, false, false));

	const bool bRebuilt = GenActor->RebuildFromSnapshots(Snapshots);
	TestTrue(TEXT("RebuildFromSnapshots 应返回 true"), bRebuilt);
	TestEqual(TEXT("应提取 4 条路段"), GenActor->GetBuiltSegmentCount(), 4);
	TestEqual(TEXT("应提取 1 个路口多边形"), GenActor->GetBuiltIntersectionCount(), 1);
	TestTrue(TEXT("应生成多段 SplineMeshComponent"), GenActor->GetBuiltSplineMeshCount() >= 20);
	TestEqual(TEXT("应生成 1 个路口 ProceduralMeshComponent"), GenActor->GetBuiltProcMeshCount(), 1);

	// 验证 O(1) 关联路段组反向查找
	const FRoadLinkGroupRegistry& Registry = GenActor->GetLinkGroupRegistry();
	TestEqual(TEXT("路口东边 Entry 0 应绑定路段 Snapshot 1"), Registry.FindSplineForPolygonEdge(0, 0), 1);
	TestEqual(TEXT("路口北边 Entry 1 应绑定路段 Snapshot 2"), Registry.FindSplineForPolygonEdge(0, 1), 2);
	TestEqual(TEXT("路口南边 Entry 3 应绑定单行路段 Snapshot 4"), Registry.FindSplineForPolygonEdge(0, 3), 4);

	// 验证生成的 UProceduralMeshComponent 顶点与 CustomPrimitiveData
	TArray<UProceduralMeshComponent*> ProcComps;
	GenActor->GetComponents<UProceduralMeshComponent>(ProcComps);
	TestEqual(TEXT("应有 1 个 UProceduralMeshComponent"), ProcComps.Num(), 1);
	if (ProcComps.Num() > 0 && ProcComps[0]->GetProcMeshSection(0))
	{
		const FProcMeshSection* Sec = ProcComps[0]->GetProcMeshSection(0);
		TestTrue(TEXT("路口底板顶点与索引应有效"), Sec->ProcVertexBuffer.Num() >= 8 && Sec->ProcIndexBuffer.Num() >= 18);
	}

	// 验证 SplineMesh CPD 写入（含单行道隐藏双黄线及热力图刷新）
	TestTrue(TEXT("刷新单行道 CPD 高亮应成功"), GenActor->RefreshSegmentCPD(4, 0.85f, 0.5f));
	const TArray<FRoadSegmentTopology>& ExtractedSegs = GenActor->GetExtractedSegments();
	bool bFoundOneWayHiddenDivider = false;
	for (const FRoadSegmentTopology& Seg : ExtractedSegs)
	{
		if (Seg.SnapshotIndex == 4 && Seg.DividerVMin < 0.0f)
		{
			bFoundOneWayHiddenDivider = true;
		}
	}
	TestTrue(TEXT("南侧 4进0出单行路段应正确置 DividerVMin < 0"), bFoundOneWayHiddenDivider);

	// 清空验证
	GenActor->ClearProceduralRoads();
	TestEqual(TEXT("清空后 SplineMesh 数量应为 0"), GenActor->GetBuiltSplineMeshCount(), 0);
	TestEqual(TEXT("清空后 ProcMesh 数量应为 0"), GenActor->GetBuiltProcMeshCount(), 0);

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralDrawActorAccessorsTest,
	"TrafficSim.RoadProcedural.DrawActorSnapshotAccessors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralDrawActorAccessorsTest::RunTest(const FString& Parameters)
{
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建临时测试世界"), TestWorld))
	{
		return false;
	}

	AZoneGraphDrawActor* DrawActor = TestWorld->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("生成 AZoneGraphDrawActor"), DrawActor))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	TestEqual(TEXT("未关联数据时快照视图为空"), DrawActor->GetActiveOrDraftSnapshots(true).Num(), 0);
	int32 OutMask = -1;
	TestFalse(TEXT("无候选连接数据时查询应安全返回 false"), DrawActor->QuerySlotCandidateConnectedTurns(0, 0, 0, OutMask));

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralDraftEditingMarkingSyncTest,
	"TrafficSim.RoadProcedural.DraftEditingMarkingSync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralDraftEditingMarkingSyncTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}
	TestNotNull(TEXT("MI_TrafficSigns_CN_Atlas 应绑定"), StyleDA->CNFacilities.TrafficSignsCNMaterial.Get());

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建测试世界"), TestWorld))
	{
		return false;
	}

	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->SetVisualMode(ERoadProceduralVisualMode::DraftEditing);

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof3In1Out = MakeLaneProfile(
		TEXT("3In1Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof4In0Out = MakeLaneProfile(
		TEXT("4In0Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward });

	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1400.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(5000.0f, 0.0f, 0.0f), FVector(1400.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	Snapshots.Add(MakeSplineRoad(2, FVector(0.0f, 5000.0f, 0.0f), FVector(0.0f, 1400.0f, 0.0f), Prof2In2Out, false, false));

	// 给东入口边 0 的 2 条进口道配置不同的允许转向: Slot 0(右)=直+右(5), Slot 1(左)=左+掉头(10)
	Snapshots[0].SlotTypes[0].LaneSlots.SetNum(2);
	Snapshots[0].SlotTypes[0].LaneSlots[0].SetAllowedTurns(5);
	Snapshots[0].SlotTypes[0].LaneSlots[1].SetAllowedTurns(10);

	TestTrue(TEXT("初始全量重建成功"), GenActor->RebuildFromSnapshots(Snapshots));
	const int32 InitialSplineMeshCount = GenActor->GetBuiltSplineMeshCount();
	const FRoadSurfaceMarkingStats& InitStats = GenActor->GetLastMarkingStats();
	TestTrue(TEXT("应生成转向箭头、1-based 编号与斑马线"),
		InitStats.TurnArrowCount >= 4 && InitStats.LaneNumberCount >= 4 && InitStats.CrosswalkBarCount > 10);

	const FRoadSurfaceMarkingISMSet& MarkingSet = GenActor->GetSurfaceMarkingISMSet();
	TestTrue(TEXT("草稿态应显示 1-based 编号"),
		IsValid(MarkingSet.LaneNumberISM.Get()) && MarkingSet.LaneNumberISM->IsVisible());

	// 校验 CustomData[0] 是否带入 5 和 10
	bool bFound5 = false, bFound10 = false;
	if (UInstancedStaticMeshComponent* ArrowISM = MarkingSet.TurnArrowISM.Get())
	{
		for (int32 i = 0; i < ArrowISM->GetInstanceCount(); ++i)
		{
			const int32 BaseOffset = i * ArrowISM->NumCustomDataFloats;
			if (ArrowISM->PerInstanceSMCustomData.IsValidIndex(BaseOffset))
			{
				const int32 Mask = FMath::RoundToInt(ArrowISM->PerInstanceSMCustomData[BaseOffset]);
				if (Mask == 5) bFound5 = true;
				if (Mask == 10) bFound10 = true;
			}
		}
	}
	TestTrue(TEXT("转向箭头 ISM CustomData[0] 应携带允许转向掩码 5 与 10"), bFound5 && bFound10);

	// 切换东侧路段组为 3进1出（仅调用局部草稿刷新，不重建 L1 SplineMesh）
	Snapshots[0].LaneProfiles[0] = Prof3In1Out;
	Snapshots[1].LaneProfiles[0] = Prof3In1Out;
	TestTrue(TEXT("3进1出局部草稿刷新成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	TestEqual(TEXT("草稿态刷新严禁重建 L1 SplineMesh"), GenActor->GetBuiltSplineMeshCount(), InitialSplineMeshCount);
	TestTrue(TEXT("3进1出后东路段 DividerVMin 应更新为 0.75"),
		FMath::IsNearlyEqual(GenActor->GetExtractedSegments()[0].DividerVMin, 0.75f, 1e-4f));

	// 切换为 4进0出单行道 -> 隐藏双黄线；切回 RuntimeReadOnly -> 隐藏 1-based 编号
	Snapshots[0].LaneProfiles[0] = Prof4In0Out;
	Snapshots[1].LaneProfiles[0] = Prof4In0Out;
	TestTrue(TEXT("4进0出单行局部刷新成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	TestTrue(TEXT("单行道 DividerVMin < 0"), GenActor->GetExtractedSegments()[0].DividerVMin < 0.0f);

	GenActor->SetVisualMode(ERoadProceduralVisualMode::RuntimeReadOnly);
	TestFalse(TEXT("退出编辑进入运行观察态后应隐藏地面 1-based 编号"), MarkingSet.LaneNumberISM->IsVisible());

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralCNGantryFenceAndSignalsTest,
	"TrafficSim.RoadProcedural.CNGantryFenceAndSignals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralCNGantryFenceAndSignalsTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* BaseStyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), BaseStyleDA))
	{
		return false;
	}

	// 在内存中克隆一个副本开启全局门架与中央护栏开关，避免污染磁盘默认配置
	URoadProceduralStyleDataAsset* TestStyle = DuplicateObject<URoadProceduralStyleDataAsset>(BaseStyleDA, GetTransientPackage());
	TestStyle->LayoutParams.bGlobalEnableCNGantry = true;
	TestStyle->LayoutParams.bGlobalEnableMedianFence = true;

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = TestStyle;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof4In0Out = MakeLaneProfile(
		TEXT("4In0Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward });
	const FZoneLaneProfile Prof0In4Out = MakeLaneProfile(
		TEXT("0In4Out"),
		{ EZoneLaneDirection::Backward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });

	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1400.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(7000.0f, 0.0f, 0.0f), FVector(1400.0f, 0.0f, 0.0f), Prof2In2Out, false, false));

	TestTrue(TEXT("构建带 CN 门架与护栏的双向四车道路段成功"), GenActor->RebuildFromSnapshots(Snapshots));
	const FCNRoadFacilityStats& FacStats = GenActor->GetLastFacilityStats();
	TestTrue(TEXT("双向地面道路应生成中央护栏与端头"), FacStats.MedianFenceCount > 5 && FacStats.MedianFenceEndCapCount == 2);
	TestEqual(TEXT("应生成 1 组悬臂门架与 4 跨 3.5m 横梁 (=1400cm)"), FacStats.GantryCrossbeamCount, 4);
	TestEqual(TEXT("门架应有 2 根立柱"), FacStats.GantryPostCount, 2);
	TestTrue(TEXT("门架下缘净空应 >= 535cm (国标 >= 500cm)"), FacStats.MinGantryClearanceCm >= 535.0f);
	TestEqual(TEXT("2 条进口道应挂出 2 块静态蓝底车道牌"), FacStats.StaticLaneSignCount, 2);
	TestTrue(TEXT("应挂出电警枪机/补光/球机与国标信号灯"),
		FacStats.EnforcementCameraCount >= 2 && FacStats.DomePTZCount >= 1 && FacStats.SignalHeadCount > 0);

	// 核查电警强制 NoCollision & 无阴影 + 静态牌 Slot 1 材质
	const FCNRoadFacilityISMSet& FacSet = GenActor->GetCNFacilityISMSet();
	TestFalse(TEXT("电警禁止投射阴影"), FacSet.CameraEnforcementISM->CastShadow);
	TestEqual(TEXT("电警强制 NoCollision"), static_cast<int32>(FacSet.CameraEnforcementISM->GetCollisionEnabled()), static_cast<int32>(ECollisionEnabled::NoCollision));
	TestEqual(TEXT("LaneSignStatic Slot 1 应绑定 MI_CN_OverheadLaneSigns_Atlas"),
		FacSet.LaneSignStaticISM->GetMaterial(1),
		static_cast<UMaterialInterface*>(TestStyle->CNFacilities.OverheadLaneSignMaterial.Get()));

	// 获取原第一块静态牌坐标，开启第 0 条槽位为可变导向车道并验证原位 Pivot=(0,0,0) 互换 + 45° 锯齿标线
	FTransform OrigSignXform = FTransform::Identity;
	FacSet.LaneSignStaticISM->GetInstanceTransform(0, OrigSignXform, true);
	TestTrue(TEXT("切换第 0 条车道为可变导向车道成功"), GenActor->SetSegmentSpecialLaneMasks(1, 0, 1));
	const FCNRoadFacilityStats& VarStats = GenActor->GetLastFacilityStats();
	TestEqual(TEXT("可变车道切换后应为 1 块静态牌 + 1 块 LED 屏"), VarStats.StaticLaneSignCount, 1);
	TestEqual(TEXT("应生成 1 块 LED 屏"), VarStats.VariableLEDSignCount, 1);
	TestTrue(TEXT("应生成 45° 锯齿标线"), GenActor->GetLastMarkingStats().VariableSawtoothCount > 10);

	FTransform LedSignXform = FTransform::Identity;
	FacSet.LaneSignVariableLEDISM->GetInstanceTransform(0, LedSignXform, true);
	TestTrue(TEXT("可变 LED 屏与原静态蓝牌坐标必须同抱箍零误差 (< 1mm)"),
		FVector::Dist(OrigSignXform.GetLocation(), LedSignXform.GetLocation()) < 0.1f);

	// 切换为 0进4出 单行道：中央护栏撤除为 0，路侧自动挂出 Atlas=2 禁止驶入圆形标志
	Snapshots[0].LaneProfiles[0] = Prof0In4Out;
	Snapshots[1].LaneProfiles[0] = Prof0In4Out;
	TestTrue(TEXT("切换 0进4出 成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	TestEqual(TEXT("单行道必须撤除全部中央护栏"), GenActor->GetLastFacilityStats().MedianFenceCount, 0);
	TestTrue(TEXT("0进4出 应自动挂出禁用驶入路侧圆形标志 (AtlasIndex=2)"),
		IsValid(FacSet.RoadsideSignCircleISM.Get()) && FacSet.RoadsideSignCircleISM->GetInstanceCount() >= 1);
	if (FacSet.RoadsideSignCircleISM->GetInstanceCount() > 0 && FacSet.RoadsideSignCircleISM->PerInstanceSMCustomData.Num() > 0)
	{
		TestEqual(TEXT("0进4出 路侧牌 AtlasIndex 应为 2 (禁止驶入)"),
			FMath::RoundToInt(FacSet.RoadsideSignCircleISM->PerInstanceSMCustomData[0]), 2);
	}

	// 切换为 4进0出 单行道：应自动挂出 Atlas=8 直行单行道矩形标志
	Snapshots[0].LaneProfiles[0] = Prof4In0Out;
	Snapshots[1].LaneProfiles[0] = Prof4In0Out;
	TestTrue(TEXT("切换 4进0出 成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	TestEqual(TEXT("4进0出 单行道也必须保持 0 中央护栏"), GenActor->GetLastFacilityStats().MedianFenceCount, 0);
	if (FacSet.RoadsideSignRectISM->GetInstanceCount() > 0 && FacSet.RoadsideSignRectISM->PerInstanceSMCustomData.Num() > 0)
	{
		TestEqual(TEXT("4进0出 路侧牌 AtlasIndex 应为 8 (单行道)"),
			FMath::RoundToInt(FacSet.RoadsideSignRectISM->PerInstanceSMCustomData[0]), 8);
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralWaitBoxAndBusLaneMarkingsTest,
	"TrafficSim.RoadProcedural.WaitBoxAndBusLaneMarkings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralWaitBoxAndBusLaneMarkingsTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->TargetZoneGraphData = ZGData;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });

	// 构造 2400cm 大跨度十字路口，保证左转连接线长度 > 900cm 可容纳左转待行区
	FZoneShapeSnapshot Poly = MakeCrossIntersectionPolygon(1800.0f, Prof2In2Out);
	for (int32 e = 0; e < 4; ++e)
	{
		Poly.SlotTypes[e].LaneSlots.SetNum(2);
		Poly.SlotTypes[e].LaneSlots[0].SetAllowedTurns(5); // 右道: 直+右
		Poly.SlotTypes[e].LaneSlots[1].SetAllowedTurns(2); // 左道: 纯左转
	}

	ZGData->GetShapeSnapshotsMutable().Add(Poly);
	ZGData->GetShapeSnapshotsMutable().Add(MakeSplineRoad(1, FVector(5000.0f, 0.0f, 0.0f), FVector(1800.0f, 0.0f, 0.0f), Prof2In2Out, false, false));

	FZoneGraphStorage BuiltStorage;
	BuiltStorage.DataHandle = ZGData->GetStorage().DataHandle;
	FString RebuildErr;
	TestTrue(TEXT("通过 FRoadNetworkRebuilder 生成真实左转 FZoneLaneData"),
		FRoadNetworkRebuilder::TryRebuild(ZGData->GetShapeSnapshots(), BuiltStorage, RebuildErr));
	ZGData->GetStorageMutable() = MoveTemp(BuiltStorage);

	// 给路段 1 启用最右车道为公交专用道 (bit 0 = 1)
	TestTrue(TEXT("启用公交专用道并重建全图成功"), GenActor->RebuildProceduralRoads());
	TestTrue(TEXT("开启 BusLaneBits=1 成功"), GenActor->SetSegmentSpecialLaneMasks(1, 1, 0));

	const FRoadSurfaceMarkingStats& Stats = GenActor->GetLastMarkingStats();
	TestTrue(TEXT("应生成公交专用道贴片"), Stats.BusLaneMarkCount >= 1);
	TestTrue(TEXT("应基于路口内左转路径生成左转待行区虚线与停止线"),
		Stats.WaitBoxDashCount >= 4 && Stats.WaitBoxStopLineCount >= 1);

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralCombinedLevelSharedSeamTest,
	"TrafficSim.RoadProcedural.CombinedLevelSharedSeam",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralCombinedLevelSharedSeamTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof3In1Out = MakeLaneProfile(
		TEXT("3In1Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof1In3Out = MakeLaneProfile(
		TEXT("1In3Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });

	// 路口 A 位于 (0,0,0), 路口 B 位于 (6000,0,0), 共享中间路段 SplineMid 从 A 东边 (700,0,0) 连到 B 西边 (5300,0,0)
	FZoneShapeSnapshot PolyA = MakeCrossIntersectionPolygon(700.0f, Prof2In2Out);
	PolyA.ZoneIndex = 0;

	FZoneShapeSnapshot PolyB = MakeCrossIntersectionPolygon(700.0f, Prof2In2Out);
	PolyB.ZoneIndex = 1;
	for (FZoneShapePoint& Pt : PolyB.Points)
	{
		Pt.Position += FVector(6000.0f, 0.0f, 0.0f);
	}
	PolyB.AdjustedPoints = PolyB.Points;

	FZoneShapeSnapshot SplineMid = MakeSplineRoad(2, FVector(700.0f, 0.0f, 0.0f), FVector(5300.0f, 0.0f, 0.0f), Prof2In2Out, false, false);

	TArray<FZoneShapeSnapshot> Snapshots = { PolyA, PolyB, SplineMid };
	TestTrue(TEXT("组合关双路口首次构建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	TestEqual(TEXT("应提取 2 个路口"), GenActor->GetBuiltIntersectionCount(), 2);
	TestEqual(TEXT("应提取 1 条共享路段"), GenActor->GetBuiltSegmentCount(), 1);
	TestEqual(TEXT("路口 A Edge 0 关联路段组应指向 Snapshot 2"),
		GenActor->GetLinkGroupRegistry().FindSplineForPolygonEdge(0, 0), 2);
	TestEqual(TEXT("路口 B Edge 2 关联路段组应指向 Snapshot 2"),
		GenActor->GetLinkGroupRegistry().FindSplineForPolygonEdge(1, 2), 2);
	TestTrue(TEXT("双端地面路口连接路段应生成 CurbCut 无障碍缘石缓坡 (>=4)"),
		GenActor->GetLastBaseMeshStats().SidewalkRampCount >= 4);

	// 模拟组合关共享接缝编辑：将 A 东(3进1出) 与 B 西(1进3出) 及中段切换为互补配比，并同步刷新
	Snapshots[0].LaneProfiles[0] = Prof3In1Out;
	Snapshots[1].LaneProfiles[2] = Prof1In3Out;
	Snapshots[2].LaneProfiles[0] = Prof1In3Out;
	TestTrue(TEXT("接缝互补配比切换即时同步成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	TestTrue(TEXT("双路口斑马线应保持有效生成"), GenActor->GetLastMarkingStats().CrosswalkBarCount >= 8);

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralElevatedBridgeGoreAndExclusionsTest,
	"TrafficSim.RoadProcedural.ElevatedBridgeGoreAndExclusions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralElevatedBridgeGoreAndExclusionsTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;

	const FZoneLaneProfile Prof3In0Out = MakeLaneProfile(
		TEXT("3In0Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward });

	FZoneShapeSnapshot ElevPoly = MakeCrossIntersectionPolygon(700.0f, Prof3In0Out);
	ElevPoly.ZoneIndex = 0;
	for (FZoneShapePoint& Pt : ElevPoly.Points)
	{
		Pt.Position.Z = 600.0f;
	}
	ElevPoly.AdjustedPoints = ElevPoly.Points;

	FZoneShapeSnapshot ElevRamp = MakeSplineRoad(
		1,
		FVector(3100.0f, 0.0f, 600.0f),
		FVector(700.0f, 0.0f, 600.0f),
		Prof3In0Out,
		false,
		false);

	TArray<FZoneShapeSnapshot> Snapshots = { ElevPoly, ElevRamp };
	TestTrue(TEXT("高架单向匝道基础构建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	TestTrue(TEXT("高架单向匝道开启钢桁架桥覆盖成功"), GenActor->SetSegmentBridgeTrussOverride(1, true));

	const FRoadBaseMeshStats& BaseStats = GenActor->GetLastBaseMeshStats();
	TestTrue(TEXT("单向高架匝道应装配 SM_Road_ElevatedRampWall_1m"), BaseStats.ElevatedRampWallCount >= 2);
	TestTrue(TEXT("高架汇入路口应生成分流鼻导流岛 SM_Road_GoreIsland"), BaseStats.GoreIslandCount >= 1);
	TestTrue(TEXT("开启钢桁架桥形态应生成 SM_Road_SteelBridgeTruss_10m"), BaseStats.BridgeTrussCount >= 1);

	TArray<FRoadExclusionBox> ExclusionBoxes;
	TArray<FRoadSightlineKeepOutZone> SightlineZones;
	GenActor->ExportSpatialExclusionZones(ExclusionBoxes, SightlineZones);
	TestTrue(TEXT("应导出至少 2 个道路/路口禁建盒"), ExclusionBoxes.Num() >= 2);
	TestTrue(TEXT("应导出至少 1 个停止线/信号视线净空保卫区"), SightlineZones.Num() >= 1);
	TestFalse(TEXT("路面正上方走廊坐标 (1900, 0, 0) 不允许建筑生成"),
		GenActor->IsWorldPointClearForBuilding(FVector(1900.0f, 0.0f, 0.0f), 250.0f));
	TestTrue(TEXT("远离路网走廊的空地坐标 (1900, 3200, 0) 应允许建筑生成"),
		GenActor->IsWorldPointClearForBuilding(FVector(1900.0f, 3200.0f, 0.0f), 250.0f));

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralSignalStateAndHeatmapSyncTest,
	"TrafficSim.RoadProcedural.SignalStateAndHeatmapSync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralSignalStateAndHeatmapSyncTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->TargetZoneGraphData = ZGData;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });

	FZoneShapeSnapshot Poly = MakeCrossIntersectionPolygon(700.0f, Prof2In2Out);
	for (int32 e = 0; e < 4; ++e)
	{
		Poly.SlotTypes[e].LaneSlots.SetNum(2);
		Poly.SlotTypes[e].LaneSlots[0].SetAllowedTurns(5); // 右道: 直+右
		Poly.SlotTypes[e].LaneSlots[1].SetAllowedTurns(2); // 左道: 左转
	}

	ZGData->GetShapeSnapshotsMutable().Add(Poly);
	ZGData->GetShapeSnapshotsMutable().Add(MakeSplineRoad(1, FVector(3100.0f, 0.0f, 0.0f), FVector(700.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	ZGData->GetShapeSnapshotsMutable().Add(MakeSplineRoad(2, FVector(0.0f, 3100.0f, 0.0f), FVector(0.0f, 700.0f, 0.0f), Prof2In2Out, false, false));
	ZGData->GetShapeSnapshotsMutable().Add(MakeSplineRoad(3, FVector(-3100.0f, 0.0f, 0.0f), FVector(-700.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	ZGData->GetShapeSnapshotsMutable().Add(MakeSplineRoad(4, FVector(0.0f, -3100.0f, 0.0f), FVector(0.0f, -700.0f, 0.0f), Prof2In2Out, false, false));

	FZoneGraphStorage BuiltStorage;
	BuiltStorage.DataHandle = ZGData->GetStorage().DataHandle;
	FString RebuildErr;
	TestTrue(TEXT("通过 FRoadNetworkRebuilder 构建完整四向十字路网"),
		FRoadNetworkRebuilder::TryRebuild(ZGData->GetShapeSnapshots(), BuiltStorage, RebuildErr));
	ZGData->GetStorageMutable() = MoveTemp(BuiltStorage);

	TestTrue(TEXT("程序化道路重建成功"), GenActor->RebuildProceduralRoads());
	UInstancedStaticMeshComponent* HeadISM = GenActor->GetCNFacilityISMSet().SignalVehHeadISM.Get();
	UInstancedStaticMeshComponent* VertHeadISM = GenActor->GetCNFacilityISMSet().SignalVehHeadVertISM.Get();
	UInstancedStaticMeshComponent* CountdownISM = GenActor->GetCNFacilityISMSet().SignalCountdownISM.Get();
	UInstancedStaticMeshComponent* LensISM = GenActor->GetCNFacilityISMSet().SignalLensIndicatorISM.Get();
	TestTrue(TEXT("应产出带 SignalVehHeadISM / SignalCountdownISM / LensIndicator 的信号灯语义绑定记录"),
		GenActor->GetSignalHeadBindings().Num() >= 2
		&& IsValid(HeadISM)
		&& IsValid(VertHeadISM)
		&& IsValid(CountdownISM)
		&& IsValid(LensISM));
	if (HeadISM)
	{
		TestEqual(TEXT("上方 SignalVehHeadISM 应分配 4 个 CustomData 通道"), HeadISM->NumCustomDataFloats, 4);
		if (HeadISM->GetStaticMesh())
		{
			const TArray<FStaticMaterial>& StaticMats = HeadISM->GetStaticMesh()->GetStaticMaterials();
			for (int32 SlotIdx = 0; SlotIdx < StaticMats.Num(); ++SlotIdx)
			{
				const FString SlotStr = StaticMats[SlotIdx].MaterialSlotName.ToString();
				if (SlotStr.Contains(TEXT("M_TL_Lens_Green")) && HeadISM->GetMaterial(SlotIdx))
				{
					TestTrue(TEXT("GB 14886 横排灯序左槽(原Green)应替换为 M_TL_Lens_Red"),
						HeadISM->GetMaterial(SlotIdx)->GetName().Contains(TEXT("M_TL_Lens_Red")));
				}
				else if (SlotStr.Contains(TEXT("M_TL_Lens_Red")) && HeadISM->GetMaterial(SlotIdx))
				{
					TestTrue(TEXT("GB 14886 横排灯序右槽(原Red)应替换为 M_TL_Lens_Green"),
						HeadISM->GetMaterial(SlotIdx)->GetName().Contains(TEXT("M_TL_Lens_Green")));
				}
			}
		}
	}
	if (CountdownISM)
	{
		TestEqual(TEXT("3D 倒计时屏应按每进口边 1 块生成 (十字路口共 4 块)"), CountdownISM->GetInstanceCount(), 4);
		TestEqual(TEXT("3D 倒计时屏应分配 4 个 CustomData 通道"), CountdownISM->NumCustomDataFloats, 4);
	}
	TestEqual(TEXT("应产出 4 条进口边倒计时与 HUD 锚点绑定记录"), GenActor->GetSignalCountdownBindings().Num(), 4);
	if (TestWorld->GetGameInstance())
	{
		TestEqual(TEXT("完整 GameInstance 环境下应生成 4 个俯视角入口边相位倒计时 UWidgetComponent"), GenActor->GetEdgeSignalHUDComponents().Num(), 4);
		for (UWidgetComponent* HUDComp : GenActor->GetEdgeSignalHUDComponents())
		{
			if (TestNotNull(TEXT("EdgeSignalHUDComponent 有效"), HUDComp))
			{
				TestEqual(TEXT("HUD 应采用 EWidgetSpace::Screen"), HUDComp->GetWidgetSpace(), EWidgetSpace::Screen);
			}
		}
		TestFalse(TEXT("未启动托管车流仿真时屏幕相位HUD应保持隐藏"), GenActor->ShouldShowEdgeSignalHUD());
		GenActor->SetScreenSignalHUDVisible(false);
		for (const UWidgetComponent* HUDComp : GenActor->GetEdgeSignalHUDComponents())
		{
			TestFalse(TEXT("关闭屏幕相位HUD开关后应隐藏"), HUDComp && HUDComp->IsVisible());
		}
		GenActor->SetScreenSignalHUDVisible(true);
		for (const UWidgetComponent* HUDComp : GenActor->GetEdgeSignalHUDComponents())
		{
			TestFalse(TEXT("仅开启开关但未启动运行仿真时仍应保持隐藏"), HUDComp && HUDComp->IsVisible());
		}
	}

	// 验证纯 C++ 俯视角屏幕控件 UTrafficSignalEdgeHUDWidget 可独立构造并在各相位数更新下不崩溃
	if (UTrafficSignalEdgeHUDWidget* HUDWidget = CreateWidget<UTrafficSignalEdgeHUDWidget>(TestWorld))
	{
		HUDWidget->TakeWidget();
		HUDWidget->ConfigureAllowedTurns(7);
		FEdgeSignalCountdownSnapshot TestSnap;
		TestSnap.bValid = true;
		TestSnap.PrimaryState = ELaneSignalState::Green;
		TestSnap.OpenTurnMask = 5;
		TestSnap.PrimaryRemainingSeconds = 12;
		HUDWidget->UpdateSignalSnapshot(TestSnap);
		TestSnap.PrimaryState = ELaneSignalState::Yellow;
		TestSnap.OpenTurnMask = 0;
		TestSnap.PrimaryRemainingSeconds = 3;
		HUDWidget->UpdateSignalSnapshot(TestSnap);
	}

	// 验证同路口横/竖排随机与强制覆盖策略
	{
		URoadProceduralStyleDataAsset* OrientationProbeStyle = DuplicateObject<URoadProceduralStyleDataAsset>(StyleDA, GetTransientPackage());
		OrientationProbeStyle->LayoutParams.SignalHeadOrientationMode = EProceduralSignalOrientationMode::ForceHorizontal;
		TestFalse(TEXT("ForceHorizontal 必须返回横排"), FCNRoadFacilityAssembler::ResolveIntersectionUsesVerticalHeads(OrientationProbeStyle, 100, 0));
		OrientationProbeStyle->LayoutParams.SignalHeadOrientationMode = EProceduralSignalOrientationMode::ForceVertical;
		TestTrue(TEXT("ForceVertical 必须返回竖排"), FCNRoadFacilityAssembler::ResolveIntersectionUsesVerticalHeads(OrientationProbeStyle, 100, 0));
		OrientationProbeStyle->LayoutParams.SignalHeadOrientationMode = EProceduralSignalOrientationMode::AutoRandom;
		const bool bRandA = FCNRoadFacilityAssembler::ResolveIntersectionUsesVerticalHeads(OrientationProbeStyle, 202601, 0);
		const bool bRandB = FCNRoadFacilityAssembler::ResolveIntersectionUsesVerticalHeads(OrientationProbeStyle, 202601, 0);
		TestEqual(TEXT("AutoRandom 相同 Seed 与 ZoneIndex 结果必须确定性一致"), bRandA, bRandB);
	}

	// 验证 GB 14886-2016 四种典型允许转向组合逻辑
	{
		TArray<TPair<ETurnType, EProceduralSignalHeadSymbol>> Specs;
		FCNRoadFacilityAssembler::BuildSignalHeadSpecsForAllowedTurns(1, Specs); // 仅直行
		TestTrue(TEXT("仅直行 -> 1组满屏圆饼"),
			Specs.Num() == 1 && Specs[0].Key == ETurnType::Straight && Specs[0].Value == EProceduralSignalHeadSymbol::FullCircle);

		FCNRoadFacilityAssembler::BuildSignalHeadSpecsForAllowedTurns(3, Specs); // 左+直
		TestTrue(TEXT("左+直 -> 左箭头 + 满屏圆饼"),
			Specs.Num() == 2
			&& Specs[0].Key == ETurnType::LeftTurn && Specs[0].Value == EProceduralSignalHeadSymbol::LeftArrow
			&& Specs[1].Key == ETurnType::Straight && Specs[1].Value == EProceduralSignalHeadSymbol::FullCircle);

		FCNRoadFacilityAssembler::BuildSignalHeadSpecsForAllowedTurns(5, Specs); // 直+右
		TestTrue(TEXT("直+右 -> 满屏圆饼 + 右箭头"),
			Specs.Num() == 2
			&& Specs[0].Key == ETurnType::Straight && Specs[0].Value == EProceduralSignalHeadSymbol::FullCircle
			&& Specs[1].Key == ETurnType::RightTurn && Specs[1].Value == EProceduralSignalHeadSymbol::RightArrow);

		FCNRoadFacilityAssembler::BuildSignalHeadSpecsForAllowedTurns(7, Specs); // 左+直+右
		TestTrue(TEXT("左+直+右 -> 左箭头 + 直行上箭头 + 右箭头"),
			Specs.Num() == 3
			&& Specs[0].Key == ETurnType::LeftTurn && Specs[0].Value == EProceduralSignalHeadSymbol::LeftArrow
			&& Specs[1].Key == ETurnType::Straight && Specs[1].Value == EProceduralSignalHeadSymbol::StraightArrow
			&& Specs[2].Key == ETurnType::RightTurn && Specs[2].Value == EProceduralSignalHeadSymbol::RightArrow);
	}

	// 验证 Entry 0 对向出口远端安装位置与左/直/右 3 组灯箱横向排列顺序及 SymbolMode
	if (GenActor->GetExtractedIntersections().Num() > 0)
	{
		const FIntersectionPolygonTopology& IntPoly = GenActor->GetExtractedIntersections()[0];
		const FIntersectionEdgeAnchor* Entry0Edge = IntPoly.Edges.FindByPredicate([](const FIntersectionEdgeAnchor& E) { return E.EntryId == 0; });
		if (TestNotNull(TEXT("应存在 Entry 0 路口边拓扑"), Entry0Edge))
		{
			FVector LeftHeadPos = FVector::ZeroVector;
			FVector StraightHeadPos = FVector::ZeroVector;
			FVector RightHeadPos = FVector::ZeroVector;
			int32 Entry0HeadCount = 0;

			for (const FProceduralSignalHeadBinding& Bind : GenActor->GetSignalHeadBindings())
			{
				if (Bind.IntersectionZoneIndex == IntPoly.ZoneIndex && Bind.EntryId == 0)
				{
					++Entry0HeadCount;
					const float FarProj = FVector::DotProduct(Bind.WorldTransform.GetLocation() - IntPoly.CenterPos, Entry0Edge->IntoPolyForward);
					TestTrue(TEXT("GB 14886 信号灯应安装在入口边对向出口远端 (>0)"), FarProj > 0.0f);

					UInstancedStaticMeshComponent* BoundHeadISM = Bind.bUseVerticalHead ? VertHeadISM : HeadISM;
					const int32 HeadSymOffset = Bind.HeadInstanceIndex * 4 + 3;
					if (BoundHeadISM && BoundHeadISM->PerInstanceSMCustomData.IsValidIndex(HeadSymOffset))
					{
						TestEqual(TEXT("Head CustomData[3] 应等于 HeadSymbol"),
							FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadSymOffset]),
							static_cast<int32>(Bind.HeadSymbol));
					}

					if (Bind.SignalTurnType == ETurnType::LeftTurn)
					{
						TestEqual(TEXT("Entry 0 左转灯符号应为 LeftArrow"), Bind.HeadSymbol, EProceduralSignalHeadSymbol::LeftArrow);
						LeftHeadPos = Bind.WorldTransform.GetLocation();
					}
					else if (Bind.SignalTurnType == ETurnType::Straight)
					{
						TestEqual(TEXT("Entry 0 直行灯符号应为 StraightArrow"), Bind.HeadSymbol, EProceduralSignalHeadSymbol::StraightArrow);
						StraightHeadPos = Bind.WorldTransform.GetLocation();
					}
					else if (Bind.SignalTurnType == ETurnType::RightTurn)
					{
						TestEqual(TEXT("Entry 0 右转灯符号应为 RightArrow"), Bind.HeadSymbol, EProceduralSignalHeadSymbol::RightArrow);
						RightHeadPos = Bind.WorldTransform.GetLocation();
					}
				}
			}
			TestEqual(TEXT("Entry 0 配置左+直+右时应生成 3 组独立信号灯"), Entry0HeadCount, 3);
			const float LeftX = FVector::DotProduct(LeftHeadPos, Entry0Edge->RightDir);
			const float StraightX = FVector::DotProduct(StraightHeadPos, Entry0Edge->RightDir);
			const float RightX = FVector::DotProduct(RightHeadPos, Entry0Edge->RightDir);
			TestTrue(TEXT("司机视角由左至右必须严格为 左转 < 直行 < 右转"), LeftX < StraightX && StraightX < RightX);
		}
	}
	if (LensISM)
	{
		TestFalse(TEXT("下方调试箭头牌默认应隐藏 (Visibility=false)"), LensISM->IsVisible());
		TestTrue(TEXT("下方调试箭头牌默认应在运行中隐藏 (bHiddenInGame=true)"), LensISM->bHiddenInGame);
		GenActor->SetDebugSignalIndicatorVisible(true);
		TestTrue(TEXT("开启调试开关后下方箭头牌应可见"), LensISM->IsVisible() && !LensISM->bHiddenInGame);
		GenActor->SetDebugSignalIndicatorVisible(false);
		TestTrue(TEXT("关闭调试开关后下方箭头牌应恢复隐藏"), !LensISM->IsVisible() && LensISM->bHiddenInGame);
	}

	// 1. 信号灯子系统与上方 3D 灯组/调试面片同步验证
	UTrafficSimSubsystem* SimSub = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
	UTrafficLightSubsystem* LightSub = TestWorld->GetSubsystem<UTrafficLightSubsystem>();
	if (TestNotNull(TEXT("TrafficSimSubsystem 有效"), SimSub) && TestNotNull(TEXT("TrafficLightSubsystem 有效"), LightSub))
	{
		SimSub->ZoneGraphStorage = &ZGData->GetStorage();
		FZoneGraphTagFilter IntersectionFilter;
		IntersectionFilter.AnyTags = FZoneGraphTagMask(1);
		LightSub->BuildIntersectionsData(IntersectionFilter);

		// 开放东进口 (Entry 0) 直行绿灯，关闭左转（红灯）
		LightSub->SetOpenLanes(0, 0, ETurnType::Straight, true);
		TestTrue(TEXT("SyncTrafficLightVisualStates 应更新全部绑定信号灯"), GenActor->SyncTrafficLightVisualStates() > 0);

		bool bFoundGreenStraight = false;
		bool bFoundRedLeft = false;
		for (const FProceduralSignalHeadBinding& Bind : GenActor->GetSignalHeadBindings())
		{
			if (Bind.IntersectionZoneIndex == 0 && Bind.EntryId == 0 && Bind.SignalTurnType == ETurnType::Straight)
			{
				bFoundGreenStraight = (Bind.CurrentVisualState == EProceduralSignalVisualState::GreenStraightArrow);
				UInstancedStaticMeshComponent* BoundHeadISM = Bind.bUseVerticalHead ? VertHeadISM : HeadISM;
				const int32 HeadOffset = Bind.HeadInstanceIndex * 4;
				if (BoundHeadISM && BoundHeadISM->PerInstanceSMCustomData.IsValidIndex(HeadOffset + 2))
				{
					TestEqual(TEXT("直行绿灯上方 3D 灯组 Red=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 0]), 0);
					TestEqual(TEXT("直行绿灯上方 3D 灯组 Yellow=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 1]), 0);
					TestEqual(TEXT("直行绿灯上方 3D 灯组 Green=1"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 2]), 1);
				}
				const int32 DataOffset = Bind.LensIndicatorInstanceIndex * 4;
				if (LensISM && LensISM->PerInstanceSMCustomData.IsValidIndex(DataOffset))
				{
					TestEqual(TEXT("直行绿灯 CustomData[0] 应为 GreenStraightArrow(4)"),
						FMath::RoundToInt(LensISM->PerInstanceSMCustomData[DataOffset]), 4);
				}
			}
			if (Bind.IntersectionZoneIndex == 0 && Bind.EntryId == 0 && Bind.SignalTurnType == ETurnType::LeftTurn)
			{
				bFoundRedLeft = (Bind.CurrentVisualState == EProceduralSignalVisualState::RedLeftArrow);
				UInstancedStaticMeshComponent* BoundHeadISM = Bind.bUseVerticalHead ? VertHeadISM : HeadISM;
				const int32 HeadOffset = Bind.HeadInstanceIndex * 4;
				if (BoundHeadISM && BoundHeadISM->PerInstanceSMCustomData.IsValidIndex(HeadOffset + 2))
				{
					TestEqual(TEXT("左转红灯上方 3D 灯组 Red=1"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 0]), 1);
					TestEqual(TEXT("左转红灯上方 3D 灯组 Yellow=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 1]), 0);
					TestEqual(TEXT("左转红灯上方 3D 灯组 Green=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 2]), 0);
				}
				const int32 DataOffset = Bind.LensIndicatorInstanceIndex * 4;
				if (LensISM && LensISM->PerInstanceSMCustomData.IsValidIndex(DataOffset))
				{
					TestEqual(TEXT("左转红灯 CustomData[0] 应为 RedLeftArrow(9)"),
						FMath::RoundToInt(LensISM->PerInstanceSMCustomData[DataOffset]), 9);
				}
			}
		}
		TestTrue(TEXT("Entry 0 直行信号灯应同步为 GreenStraightArrow"), bFoundGreenStraight);
		TestTrue(TEXT("Entry 0 左转信号灯应同步为 RedLeftArrow"), bFoundRedLeft);

		// 切换为左转放行
		LightSub->SetOpenLanes(0, 0, ETurnType::LeftTurn, true);
		GenActor->SyncTrafficLightVisualStates();
		bool bSwitchedToGreenLeft = false;
		for (const FProceduralSignalHeadBinding& Bind : GenActor->GetSignalHeadBindings())
		{
			if (Bind.IntersectionZoneIndex == 0 && Bind.EntryId == 0 && Bind.SignalTurnType == ETurnType::LeftTurn)
			{
				bSwitchedToGreenLeft = (Bind.CurrentVisualState == EProceduralSignalVisualState::GreenLeftArrow);
				UInstancedStaticMeshComponent* BoundHeadISM = Bind.bUseVerticalHead ? VertHeadISM : HeadISM;
				const int32 HeadOffset = Bind.HeadInstanceIndex * 4;
				if (BoundHeadISM && BoundHeadISM->PerInstanceSMCustomData.IsValidIndex(HeadOffset + 2))
				{
					TestEqual(TEXT("切换后左转绿灯上方 3D 灯组 Red=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 0]), 0);
					TestEqual(TEXT("切换后左转绿灯上方 3D 灯组 Yellow=0"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 1]), 0);
					TestEqual(TEXT("切换后左转绿灯上方 3D 灯组 Green=1"), FMath::RoundToInt(BoundHeadISM->PerInstanceSMCustomData[HeadOffset + 2]), 1);
				}
			}
		}
		TestTrue(TEXT("切换相位后 Entry 0 左转信号灯应同步为 GreenLeftArrow"), bSwitchedToGreenLeft);

		// 验证激活 FIntersectionSignalPlan 后：QueryEdgeSignalCountdownState 与 3D 倒计时屏 (十位/个位/灯色/亮屏) 同步
		FIntersectionSignalPlan Plan;
		Plan.ZoneIndex = 0;
		Plan.CycleOffset = 0.0f;
		FSignalPhaseConfig& PhaseA = Plan.Phases.AddDefaulted_GetRef();
		PhaseA.PhaseId = FName(TEXT("PhaseA"));
		PhaseA.bEnabled = true;
		PhaseA.GreenDuration = 18.0f;
		PhaseA.ClearanceDuration = 3.0f;
		PhaseA.SetSideAllowedTurnMask(0, 7);
		FSignalPhaseConfig& PhaseB = Plan.Phases.AddDefaulted_GetRef();
		PhaseB.PhaseId = FName(TEXT("PhaseB"));
		PhaseB.bEnabled = true;
		PhaseB.GreenDuration = 12.0f;
		PhaseB.ClearanceDuration = 3.0f;
		PhaseB.SetSideAllowedTurnMask(1, 7);

		FString PlanErr;
		LightSub->ResetSignalSimTime(4.0);
		TestTrue(TEXT("应用双相位信号方案成功"), LightSub->RequestApplyIntersectionSignalPlan(0, Plan, PlanErr));

		FEdgeSignalCountdownSnapshot Snap0;
		TestTrue(TEXT("QueryEdgeSignalCountdownState Entry 0 成功"), LightSub->QueryEdgeSignalCountdownState(0, 0, 7, Snap0));
		TestEqual(TEXT("t=4s 时 Entry 0 应处于绿灯"), Snap0.PrimaryState, ELaneSignalState::Green);
		TestEqual(TEXT("t=4s 时 Entry 0 绿灯剩余 14s"), Snap0.PrimaryRemainingSeconds, 14);
		TestEqual(TEXT("t=4s 时 Entry 0 放行转向掩码为 7"), Snap0.OpenTurnMask, 7);

		FEdgeSignalCountdownSnapshot Snap1;
		TestTrue(TEXT("QueryEdgeSignalCountdownState Entry 1 成功"), LightSub->QueryEdgeSignalCountdownState(0, 1, 7, Snap1));
		TestEqual(TEXT("t=4s 时 Entry 1 应处于红灯"), Snap1.PrimaryState, ELaneSignalState::Red);
		TestEqual(TEXT("t=4s 时 Entry 1 红灯等待 = (18+3)-4 = 17s"), Snap1.PrimaryRemainingSeconds, 17);

		GenActor->SyncTrafficLightVisualStates();
		for (const FProceduralSignalCountdownBinding& CDBind : GenActor->GetSignalCountdownBindings())
		{
			if (CDBind.IntersectionZoneIndex == 0 && CDBind.EntryId == 0 && CountdownISM)
			{
				const int32 Base = CDBind.CountdownInstanceIndex * 4;
				if (CountdownISM->PerInstanceSMCustomData.IsValidIndex(Base + 3))
				{
					TestEqual(TEXT("Entry 0 倒计时十位应为 1"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 0]), 1);
					TestEqual(TEXT("Entry 0 倒计时个位应为 4"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 1]), 4);
					TestEqual(TEXT("Entry 0 倒计时灯色应为 Green(2)"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 2]), 2);
					TestEqual(TEXT("Entry 0 倒计时亮屏标志应为 1"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 3]), 1);
				}
			}
			else if (CDBind.IntersectionZoneIndex == 0 && CDBind.EntryId == 1 && CountdownISM)
			{
				const int32 Base = CDBind.CountdownInstanceIndex * 4;
				if (CountdownISM->PerInstanceSMCustomData.IsValidIndex(Base + 3))
				{
					TestEqual(TEXT("Entry 1 倒计时十位应为 1"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 0]), 1);
					TestEqual(TEXT("Entry 1 倒计时个位应为 7"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 1]), 7);
					TestEqual(TEXT("Entry 1 倒计时灯色应为 Red(0)"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 2]), 0);
					TestEqual(TEXT("Entry 1 倒计时亮屏标志应为 1"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 3]), 1);
				}
			}
		}

		// 验证 t=19s 进入黄灯清空期（剩余 2s）
		LightSub->ResetSignalSimTime(19.0);
		FEdgeSignalCountdownSnapshot SnapYellow;
		TestTrue(TEXT("QueryEdgeSignalCountdownState 清空期查询成功"), LightSub->QueryEdgeSignalCountdownState(0, 0, 7, SnapYellow));
		TestEqual(TEXT("t=19s 应处于黄灯清空期"), SnapYellow.PrimaryState, ELaneSignalState::Yellow);
		TestEqual(TEXT("t=19s 清空期剩余 2s"), SnapYellow.PrimaryRemainingSeconds, 2);
		GenActor->SyncTrafficLightVisualStates();
		for (const FProceduralSignalCountdownBinding& CDBind : GenActor->GetSignalCountdownBindings())
		{
			if (CDBind.IntersectionZoneIndex == 0 && CDBind.EntryId == 0 && CountdownISM)
			{
				const int32 Base = CDBind.CountdownInstanceIndex * 4;
				if (CountdownISM->PerInstanceSMCustomData.IsValidIndex(Base + 3))
				{
					TestEqual(TEXT("黄灯 2s 时十位熄灭 (-1)"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 0]), -1);
					TestEqual(TEXT("黄灯 2s 时个位为 2"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 1]), 2);
					TestEqual(TEXT("黄灯倒计时灯色为 Yellow(1)"), FMath::RoundToInt(CountdownISM->PerInstanceSMCustomData[Base + 2]), 1);
				}
			}
		}

		// 验证俯视角进口边 HUD 锚点对齐入口边中心+微抬高度，且简化控件切换组合绿箭头 / 红黄圆点准确
		if (GenActor->GetExtractedIntersections().Num() > 0)
		{
			const FIntersectionPolygonTopology& IntPoly = GenActor->GetExtractedIntersections()[0];
			if (const FIntersectionEdgeAnchor* Entry0Edge = IntPoly.Edges.FindByPredicate([](const FIntersectionEdgeAnchor& E) { return E.EntryId == 0; }))
			{
				const FProceduralSignalCountdownBinding* Entry0CDBind = GenActor->GetSignalCountdownBindings().FindByPredicate(
					[](const FProceduralSignalCountdownBinding& B) { return B.IntersectionZoneIndex == 0 && B.EntryId == 0; });
				if (TestNotNull(TEXT("Entry 0 应生成倒计时与 HUD 绑定"), Entry0CDBind))
				{
					const float Dist2D = FVector::Dist2D(Entry0CDBind->HUDAnchorWorldPos, Entry0Edge->CenterPos);
					const float DeltaZ = Entry0CDBind->HUDAnchorWorldPos.Z - Entry0Edge->CenterPos.Z;
					TestTrue(TEXT("HUD 锚点水平位置应对齐入口边中心 (<1cm)"), Dist2D < 1.0f);
					TestTrue(TEXT("HUD 锚点高度应在入口边中心上方微抬 (80~200cm)"), DeltaZ >= 80.0f && DeltaZ <= 200.0f);
				}
			}
		}

		if (UTrafficSignalEdgeHUDWidget* TestHUD = NewObject<UTrafficSignalEdgeHUDWidget>(TestWorld))
		{
			if (FSlateApplication::IsInitialized())
			{
				TestHUD->TakeWidget();
			}
			TestHUD->ConfigureAllowedTurns(5); // 直行 + 右转

			FEdgeSignalCountdownSnapshot GreenSnap;
			GreenSnap.bValid = true;
			GreenSnap.PrimaryState = ELaneSignalState::Green;
			GreenSnap.OpenTurnMask = 5;
			GreenSnap.PrimaryRemainingSeconds = 7;
			TestHUD->UpdateSignalSnapshot(GreenSnap);
			TestFalse(TEXT("绿灯直+右放行时应显示绿色组合箭头而非圆点"), TestHUD->IsShowingBlockedCircle());
			TestEqual(TEXT("绿灯放行掩码应为 直+右(5)"), TestHUD->GetCachedOpenTurnMask(), 5);
			TestEqual(TEXT("绿灯剩余倒计时应为 7s"), TestHUD->GetCachedRemainingSeconds(), 7);

			FEdgeSignalCountdownSnapshot RedSnap;
			RedSnap.bValid = true;
			RedSnap.PrimaryState = ELaneSignalState::Red;
			RedSnap.OpenTurnMask = 0;
			RedSnap.PrimaryRemainingSeconds = 27;
			TestHUD->UpdateSignalSnapshot(RedSnap);
			TestTrue(TEXT("全禁行红灯时应显示红色实心圆"), TestHUD->IsShowingBlockedCircle());
			TestEqual(TEXT("红灯放行掩码应为 0"), TestHUD->GetCachedOpenTurnMask(), 0);
			TestEqual(TEXT("红灯剩余倒计时应为 27s"), TestHUD->GetCachedRemainingSeconds(), 27);

			FEdgeSignalCountdownSnapshot YellowSnap;
			YellowSnap.bValid = true;
			YellowSnap.PrimaryState = ELaneSignalState::Yellow;
			YellowSnap.OpenTurnMask = 0;
			YellowSnap.PrimaryRemainingSeconds = 2;
			TestHUD->UpdateSignalSnapshot(YellowSnap);
			TestTrue(TEXT("黄灯清空期应显示黄色实心圆"), TestHUD->IsShowingBlockedCircle());
			TestEqual(TEXT("黄灯主状态应为 Yellow"), TestHUD->GetCachedPrimaryState(), ELaneSignalState::Yellow);
		}

		TestFalse(TEXT("非仿真运行态 ShouldShowEdgeSignalHUD 必须返回 false"), GenActor->ShouldShowEdgeSignalHUD());
		GenActor->SetVisualMode(ERoadProceduralVisualMode::DraftEditing);
		TestFalse(TEXT("草稿编辑态 ShouldShowEdgeSignalHUD 必须返回 false"), GenActor->ShouldShowEdgeSignalHUD());
		GenActor->SetVisualMode(ERoadProceduralVisualMode::RuntimeReadOnly);
	}

	// 2. 等待热力图 CPD[12] 实时开关与强度刷新验证
	GenActor->SetGlobalWaitHeatmapEnabled(true);
	GenActor->UpdateSegmentWaitHeatmaps({ { 1, 0.85f } });

	float ReadHeatOn = -1.0f;
	TArray<USplineMeshComponent*> SplineMeshes;
	GenActor->GetComponents<USplineMeshComponent>(SplineMeshes);
	for (USplineMeshComponent* SM : SplineMeshes)
	{
		const TArray<float>& CPDData = SM->GetCustomPrimitiveData().Data;
		if (CPDData.IsValidIndex(FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity)
			&& CPDData[FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity] > 0.5f)
		{
			ReadHeatOn = CPDData[FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity];
			break;
		}
	}
	TestTrue(TEXT("开启等待热力图并更新 Snapshot 1 后 CPD[12] 应达到 0.85"), FMath::IsNearlyEqual(ReadHeatOn, 0.85f, 0.01f));

	GenActor->SetGlobalWaitHeatmapEnabled(false);
	float MaxHeatOff = 0.0f;
	for (USplineMeshComponent* SM : SplineMeshes)
	{
		const TArray<float>& CPDData = SM->GetCustomPrimitiveData().Data;
		if (CPDData.IsValidIndex(FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity))
		{
			MaxHeatOff = FMath::Max(MaxHeatOff, CPDData[FRoadMarkingCPDValues::CPD_WaitHeatmapIntensity]);
		}
	}
	TestTrue(TEXT("关闭等待热力图后全部路段 CPD[12] 应清零"), FMath::IsNearlyZero(MaxHeatOff, 0.001f));

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralEditorPreviewAndAssetIntegrityTest,
	"TrafficSim.RoadProcedural.EditorPreviewAndAssetIntegrity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralEditorPreviewAndAssetIntegrityTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	// 1. 核查厘米尺度 100x 修复已生效 (AsphaltStrip_1m >= 90cm, CrosswalkBar >= 250cm, MedianFence_2m >= 180cm)
	if (UStaticMesh* AsphaltSM = StyleDA->BaseMesh.AsphaltStrip_1m.Get())
	{
		TestTrue(TEXT("SM_Road_AsphaltStrip_1m 尺寸应处于厘米尺度 (>=90cm)"),
			AsphaltSM->GetBoundingBox().GetSize().X >= 90.0f && AsphaltSM->GetBoundingBox().GetSize().Y >= 90.0f);
	}
	if (UStaticMesh* CrosswalkSM = StyleDA->SurfaceMarkings.CrosswalkBar.Get())
	{
		TestTrue(TEXT("SM_Road_CrosswalkBar 长度应处于厘米尺度 (>=250cm)"),
			CrosswalkSM->GetBoundingBox().GetSize().X >= 250.0f);
	}
	if (UStaticMesh* FenceSM = StyleDA->CNFacilities.MedianFence_2m.Get())
	{
		TestTrue(TEXT("SM_CN_MedianFence_2m 长度应处于厘米尺度 (>=180cm)"),
			FenceSM->GetBoundingBox().GetSize().X >= 180.0f);
	}

	// 2. 核查写实水泥路面实例、路缘/人行道混凝土与信号灯材质标志位
	UMaterialInstanceConstant* ConcreteRoadMIC = LoadObject<UMaterialInstanceConstant>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/Materials/MI_Road_Concrete_Param.MI_Road_Concrete_Param"));
	UMaterialInstanceConstant* ConcreteInterMIC = LoadObject<UMaterialInstanceConstant>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/Materials/MI_Road_Intersection_Concrete.MI_Road_Intersection_Concrete"));
	TestNotNull(TEXT("应存在写实水泥路段材质 MI_Road_Concrete_Param"), ConcreteRoadMIC);
	TestNotNull(TEXT("应存在写实水泥路口材质 MI_Road_Intersection_Concrete"), ConcreteInterMIC);

	UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
	const TCHAR* RequiredIsmMats[] = {
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Curb_Concrete.M_Road_Curb_Concrete"),
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Red.M_TL_Lens_Red"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Yellow.M_TL_Lens_Yellow"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Green.M_TL_Lens_Green"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Countdown_Screen.M_TL_Countdown_Screen")
	};
	for (const TCHAR* MatPath : RequiredIsmMats)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, MatPath);
		if (TestNotNull(FString::Printf(TEXT("加载材质 %s"), MatPath), Mat))
		{
			TestTrue(FString::Printf(TEXT("%s 必须启用 bUsedWithInstancedStaticMeshes"), MatPath), Mat->bUsedWithInstancedStaticMeshes);
			TestTrue(FString::Printf(TEXT("%s 必须启用 bUsedWithSplineMeshes"), MatPath), Mat->bUsedWithSplineMeshes);
			if (FString(MatPath).Contains(TEXT("M_TL_")) && PerInstScalarClass)
			{
				bool bHasPerInstCustomData = false;
				for (const TObjectPtr<UMaterialExpression>& Expr : Mat->GetExpressionCollection().Expressions)
				{
					if (Expr && Expr->IsA(PerInstScalarClass))
					{
						bHasPerInstCustomData = true;
						break;
					}
				}
				TestTrue(FString::Printf(TEXT("%s 必须包含 MaterialExpressionPerInstanceCustomData 节点以支持三联灯动态点亮"), MatPath), bHasPerInstCustomData);
			}
		}
	}

	// 3. 核查预配蓝图资产与连续两次重建无残余重复组件 + RF_Transient 标志
	UObject* GenBP = LoadObject<UObject>(nullptr, TEXT("/Game/Blender2UE/RoadProcedural/BP_RoadProceduralGenerator.BP_RoadProceduralGenerator"));
	TestNotNull(TEXT("应存在预配蓝图资产 BP_RoadProceduralGenerator"), GenBP);

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1000.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(4000.0f, 0.0f, 0.0f), FVector(1000.0f, 0.0f, 0.0f), Prof2In2Out, false, false));

	TestTrue(TEXT("首次重建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const int32 FirstChildCount = GenActor->GetRootComponent() ? GenActor->GetRootComponent()->GetNumChildrenComponents() : 0;
	TestTrue(TEXT("首次重建应挂出子组件"), FirstChildCount > 0);

	TArray<USceneComponent*> Children;
	GenActor->GetRootComponent()->GetChildrenComponents(true, Children);
	for (const USceneComponent* Child : Children)
	{
		TestTrue(TEXT("程序化生成组件必须具备 RF_Transient 防止污染关卡"), Child->HasAnyFlags(RF_Transient));
	}

	TestTrue(TEXT("第二次重建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const int32 SecondChildCount = GenActor->GetRootComponent() ? GenActor->GetRootComponent()->GetNumChildrenComponents() : 0;
	TestEqual(TEXT("连续重建不应累积重复子组件"), SecondChildCount, FirstChildCount);

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralRoadsideDistrictSeedAndExclusionsTest,
	"TrafficSim.RoadProcedural.RoadsideDistrictSeedAndExclusions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralRoadsideDistrictSeedAndExclusionsTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	TestNotNull(TEXT("DA_RoadProceduralStyle_CN 必须绑定住宅门廊 WallDoorPorch"), StyleDA->RoadsideDistrict.Res_WallDoorPorch_4m.Get());
	TestNotNull(TEXT("DA_RoadProceduralStyle_CN 必须绑定商业橱窗 Shopfront"), StyleDA->RoadsideDistrict.Com_Shopfront_4m.Get());
	TestNotNull(TEXT("DA_RoadProceduralStyle_CN 必须绑定工业锯齿顶 SawtoothRoof"), StyleDA->RoadsideDistrict.Ind_SawtoothRoof_4m.Get());
	TestNotNull(TEXT("DA_RoadProceduralStyle_CN 必须绑定单臂路灯 StreetLamp"), StyleDA->RoadsideDistrict.Prop_StreetLamp_Single.Get());

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->bEnableRoadsideDistrict = true;
	GenActor->DistrictSeed = 20261213;
	GenActor->DistrictTheme = EProceduralDistrictTheme::Mixed;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof3In1Out = MakeLaneProfile(
		TEXT("3In1Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });

	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1000.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(6500.0f, 0.0f, 0.0f), FVector(1000.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	Snapshots.Add(MakeSplineRoad(2, FVector(0.0f, 6500.0f, 0.0f), FVector(0.0f, 1000.0f, 0.0f), Prof2In2Out, false, false));

	auto CaptureDistrictSnapshot = [](const ARoadProceduralGeneratorActor* Actor)
	{
		TArray<TPair<UStaticMesh*, FVector>> Result;
		for (const TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : Actor->GetRoadsideDistrictISMSet().MeshToISM)
		{
			const UInstancedStaticMeshComponent* ISM = Pair.Value.Get();
			if (!IsValid(ISM)) continue;
			const int32 Count = ISM->GetInstanceCount();
			for (int32 i = 0; i < Count; ++i)
			{
				FTransform XF;
				ISM->GetInstanceTransform(i, XF, true);
				Result.Emplace(Pair.Key.Get(), XF.GetLocation());
			}
		}
		Result.Sort([](const TPair<UStaticMesh*, FVector>& A, const TPair<UStaticMesh*, FVector>& B)
		{
			if (A.Key != B.Key) return A.Key < B.Key;
			if (!FMath::IsNearlyEqual(A.Value.X, B.Value.X, 0.5f)) return A.Value.X < B.Value.X;
			if (!FMath::IsNearlyEqual(A.Value.Y, B.Value.Y, 0.5f)) return A.Value.Y < B.Value.Y;
			return A.Value.Z < B.Value.Z;
		});
		return Result;
	};

	// 1. 同一 DistrictSeed 两次重建必须 100% 确定性复现
	TestTrue(TEXT("首次 L4 沿路构建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const FRoadsideDistrictStats FirstStats = GenActor->GetLastDistrictStats();
	TestTrue(TEXT("应生成沿路地块与建筑 (>=4)"), FirstStats.LotCount >= 4 && FirstStats.BuildingCount >= 2);
	TestTrue(TEXT("应生成路灯与行道树"), FirstStats.StreetLampCount >= 2 && FirstStats.StreetTreeCount >= 2);
	const TArray<TPair<UStaticMesh*, FVector>> SnapA = CaptureDistrictSnapshot(GenActor);

	TestTrue(TEXT("同 Seed 二次构建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const TArray<TPair<UStaticMesh*, FVector>> SnapB = CaptureDistrictSnapshot(GenActor);
	TestEqual(TEXT("同 Seed 两次构建实例总数必须严格一致"), SnapA.Num(), SnapB.Num());
	bool bExactSameInstances = (SnapA.Num() == SnapB.Num());
	for (int32 i = 0; i < SnapA.Num() && bExactSameInstances; ++i)
	{
		if (SnapA[i].Key != SnapB[i].Key || FVector::Dist(SnapA[i].Value, SnapB[i].Value) > 0.1f)
		{
			bExactSameInstances = false;
		}
	}
	TestTrue(TEXT("同 Seed 重建所有建筑/设施网格类型与世界坐标必须 100% 可回溯复现"), bExactSameInstances);

	// 2. 编辑态切换车道配比 (SyncMarkingsAndFacilitiesFromSnapshots) 建筑绝不换脸/不移动
	Snapshots[0].LaneProfiles[0] = Prof3In1Out;
	Snapshots[1].LaneProfiles[0] = Prof3In1Out;
	TestTrue(TEXT("编辑态切换 3进1出 实时同步成功"), GenActor->SyncMarkingsAndFacilitiesFromSnapshots(Snapshots));
	const TArray<TPair<UStaticMesh*, FVector>> SnapAfterLaneEdit = CaptureDistrictSnapshot(GenActor);
	TestEqual(TEXT("切换车道配比后 L4 建筑与街景数量必须零变化"), SnapAfterLaneEdit.Num(), SnapA.Num());

	// 3. 验证行道树与建筑严格避开 FRoadSightlineKeepOutZone 与路面禁建区
	TArray<FRoadExclusionBox> ExclusionBoxes;
	TArray<FRoadSightlineKeepOutZone> SightlineZones;
	GenActor->ExportSpatialExclusionZones(ExclusionBoxes, SightlineZones);

	const UStaticMesh* RoundTreeMesh = StyleDA->RoadsideDistrict.Foliage_StreetTree_Round.Get();
	const UStaticMesh* PalmTreeMesh = StyleDA->RoadsideDistrict.Foliage_PalmTree_WestCoast.Get();
	for (const TPair<UStaticMesh*, FVector>& Item : SnapA)
	{
		if (Item.Key == RoundTreeMesh || Item.Key == PalmTreeMesh)
		{
			for (const FRoadSightlineKeepOutZone& Sight : SightlineZones)
			{
				TestTrue(TEXT("行道树严禁落入停止线/信号灯视线净空区"),
					FVector::Dist2D(Item.Value, Sight.StopLineCenter) >= Sight.KeepOutRadiusCm);
			}
		}
	}

	// 4. 更改 DistrictSeed 应改变建筑/植被分布
	GenActor->DistrictSeed = 888999;
	TestTrue(TEXT("更换 Seed 仅重建 L4 成功"), GenActor->RebuildRoadsideDistrict());
	const TArray<TPair<UStaticMesh*, FVector>> SnapNewSeed = CaptureDistrictSnapshot(GenActor);
	bool bDifferent = (SnapNewSeed.Num() != SnapA.Num());
	for (int32 i = 0; i < FMath::Min(SnapNewSeed.Num(), SnapA.Num()) && !bDifferent; ++i)
	{
		if (SnapNewSeed[i].Key != SnapA[i].Key || FVector::Dist(SnapNewSeed[i].Value, SnapA[i].Value) > 1.0f)
		{
			bDifferent = true;
		}
	}
	TestTrue(TEXT("切换 DistrictSeed 后街区建筑或布局应产生差异"), bDifferent);

	// 5. 指定地块手动覆写 (CivicHospital + PocketPark) 必须精确命中生效
	TArray<FIntPoint> RecordedLotKeys;
	FRoadsideDistrictBuildConfig ProbeCfg;
	ProbeCfg.DistrictSeed = GenActor->DistrictSeed;
	ProbeCfg.DistrictTheme = EProceduralDistrictTheme::Mixed;
	FRoadsideDistrictISMSet ProbeISMSet = GenActor->GetRoadsideDistrictISMSet();
	FRoadsideDistrictStats ProbeStats;
	TArray<TObjectPtr<UActorComponent>> DummyComps;
	FRoadsideDistrictAssembler::RebuildDistrict(
		GenActor, GenActor->GetRootComponent(),
		GenActor->GetExtractedSegments(), GenActor->GetExtractedIntersections(),
		StyleDA, TMap<int32, FRoadSegmentSpecialMasks>(),
		ExclusionBoxes, SightlineZones, ProbeCfg,
		ProbeISMSet, DummyComps, ProbeStats, &RecordedLotKeys);

	if (TestTrue(TEXT("探针提取到至少 2 个量化地块键"), RecordedLotKeys.Num() >= 2))
	{
		GenActor->LotOverrides.Empty();
		GenActor->LotOverrides.Add(RecordedLotKeys[0], EProceduralLotOverrideKind::CivicHospital);
		GenActor->LotOverrides.Add(RecordedLotKeys[1], EProceduralLotOverrideKind::PocketPark);
		TestTrue(TEXT("应用 LotOverrides 重建成功"), GenActor->RebuildRoadsideDistrict());
		TestTrue(TEXT("应用地标覆写后 CivicOrParkCount 应 >= 2"), GenActor->GetLastDistrictStats().CivicOrParkCount >= 2);
		TestTrue(TEXT("应生成医院雨篷 SM_MBK_Civic_HospitalCanopy"),
			GenActor->GetRoadsideDistrictISMSet().MeshToISM.Contains(StyleDA->RoadsideDistrict.Civic_HospitalCanopy.Get()));
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralTransitionIsolationAndDeckTest,
	"TrafficSim.RoadProcedural.TransitionPolygonIsolationAndDeck",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralTransitionIsolationAndDeckTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("加载 DA_RoadProceduralStyle_CN"), StyleDA))
	{
		return false;
	}

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	const FZoneLaneProfile Prof3In1Out = MakeLaneProfile(
		TEXT("3In1Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });

	// 构造对照基线：1 个十字路口 + 东侧 45m 直路段 + 南侧 40m 直路段
	TArray<FZoneShapeSnapshot> BaseSnapshots;
	BaseSnapshots.Add(MakeCrossIntersectionPolygon(1400.0f, Prof2In2Out));
	BaseSnapshots.Add(MakeSplineRoad(1, FVector(5900.0f, 0.0f, 0.0f), FVector(1400.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	BaseSnapshots.Add(MakeSplineRoad(2, FVector(0.0f, 5400.0f, 0.0f), FVector(0.0f, 1400.0f, 0.0f), Prof2In2Out, false, false));

	TArray<FRoadSegmentTopology> BaseSegments;
	TArray<FIntersectionPolygonTopology> BaseIntersections;
	TArray<FRoadTransitionTopology> BaseTransitions;
	FRoadLinkGroupRegistry BaseRegistry;
	FRoadGraphTopologyExtractor::ExtractTopology(
		BaseSnapshots, StyleDA->LayoutParams, BaseSegments, BaseIntersections, BaseRegistry, &BaseTransitions);

	// 东边蓝框局部渠化为 3进1出
	FRoadEdgeChannelizationOverride Override;
	Override.IntersectionZoneIndex = 0;
	Override.EntryId = 0;
	Override.TargetEffectiveProfile = Prof3In1Out;

	TArray<FZoneShapeSnapshot> Compiled;
	FString CompileError;
	if (!TestTrue(TEXT("编译蓝框 3进1出 渠化快照"),
		FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
			BaseSnapshots, TArray<FRoadEdgeChannelizationOverride>{ Override }, Compiled, CompileError)))
	{
		AddError(CompileError);
		return false;
	}

	TArray<FRoadSegmentTopology> Segments;
	TArray<FIntersectionPolygonTopology> Intersections;
	TArray<FRoadTransitionTopology> Transitions;
	FRoadLinkGroupRegistry LinkRegistry;
	FRoadGraphTopologyExtractor::ExtractTopology(
		Compiled, StyleDA->LayoutParams, Segments, Intersections, LinkRegistry, &Transitions);

	TestEqual(TEXT("RoadTransition 绝不进入 OutIntersections，真路口仍为 1"), Intersections.Num(), 1);
	TestEqual(TEXT("Transitions 应精确提取出 1 个过渡段"), Transitions.Num(), 1);
	TestEqual(TEXT("Segments 应包含 3 段（东红框 + 南段 + 东蓝框）"), Segments.Num(), 3);

	if (Transitions.Num() == 1)
	{
		const FRoadTransitionTopology& Trans = Transitions[0];
		TestTrue(TEXT("过渡段应采出有效采样点与正宽度"), Trans.Samples.Num() >= 2 && Trans.TotalWidthCm > 100.0f);
		TestTrue(TEXT("过渡段前后双黄线归一化位置应发生偏移（0.50 vs 0.75）"),
			!FMath::IsNearlyEqual(Trans.StartDividerVMin, Trans.EndDividerVMin, 0.05f));
	}

	int32 IntersectionConnectedEnds = 0;
	for (const FRoadSegmentTopology& Seg : Segments)
	{
		if (Seg.StartPolygonSnapIdx != INDEX_NONE) ++IntersectionConnectedEnds;
		if (Seg.EndPolygonSnapIdx != INDEX_NONE) ++IntersectionConnectedEnds;
	}
	TestEqual(TEXT("红框与过渡段接缝不匹配路口，仅东蓝框和南段共 2 端连接真路口"), IntersectionConnectedEnds, 2);

	// 生成 Actor 对比基线与渠化后的斑马线/信号灯数量（过渡段不得多出斑马线或信号灯）
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("创建测试世界"), TestWorld))
	{
		return false;
	}
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	TestTrue(TEXT("基线全量构建成功"), GenActor->RebuildFromSnapshots(BaseSnapshots));
	const int32 BaseCrosswalkBars = GenActor->GetLastMarkingStats().CrosswalkBarCount;
	const int32 BaseSignalPoles = GenActor->GetLastFacilityStats().SignalPoleCount;

	TestTrue(TEXT("渠化后全量构建成功"), GenActor->RebuildFromSnapshots(Compiled));
	TestEqual(TEXT("Actor 应记录 1 个真路口"), GenActor->GetBuiltIntersectionCount(), 1);
	TestEqual(TEXT("Actor 应记录 1 个过渡段"), GenActor->GetBuiltTransitionCount(), 1);
	TestEqual(TEXT("Actor 应记录 3 条普通路段"), GenActor->GetBuiltSegmentCount(), 3);
	TestEqual(TEXT("过渡段两端严禁多生成任何斑马线"), GenActor->GetLastMarkingStats().CrosswalkBarCount, BaseCrosswalkBars);
	TestEqual(TEXT("过渡段严禁多生成任何信号灯柱"), GenActor->GetLastFacilityStats().SignalPoleCount, BaseSignalPoles);
	// 1 路口底板 + 1 过渡段沥青底板 + 1 过渡段双黄线 + 1 过渡段白色分合流引导虚线
	TestTrue(TEXT("BuildTransitionDeck 应创建至少 4 个 ProceduralMeshComponent（底板+双黄线+白引导虚线）"), GenActor->GetBuiltProcMeshCount() >= 4);

	// 校验所有 UProceduralMeshComponent 的三角形绕序必须满足左手系正面朝 +Z（Cross2D < 0），彻底防背面剔除
	{
		TArray<UProceduralMeshComponent*> ProcComps;
		GenActor->GetComponents<UProceduralMeshComponent>(ProcComps);
		TestTrue(TEXT("实际生成的 UProceduralMeshComponent 数量应 >= 4"), ProcComps.Num() >= 4);
		for (UProceduralMeshComponent* ProcComp : ProcComps)
		{
			if (!TestNotNull(TEXT("ProceduralMeshComponent 有效"), ProcComp))
			{
				continue;
			}
			const FProcMeshSection* Sec = ProcComp->GetProcMeshSection(0);
			TestNotNull(TEXT("ProcMeshSection(0) 非空"), Sec);
			if (Sec)
			{
				TestTrue(TEXT("ProcMesh 顶点与索引应非空且索引为 3 的倍数"),
					Sec->ProcVertexBuffer.Num() > 0 && Sec->ProcIndexBuffer.Num() > 0 && (Sec->ProcIndexBuffer.Num() % 3 == 0));

				bool bAllFrontFacingUpZ = true;
				for (int32 t = 0; t + 2 < Sec->ProcIndexBuffer.Num(); t += 3)
				{
					const FVector& A = Sec->ProcVertexBuffer[Sec->ProcIndexBuffer[t + 0]].Position;
					const FVector& B = Sec->ProcVertexBuffer[Sec->ProcIndexBuffer[t + 1]].Position;
					const FVector& C = Sec->ProcVertexBuffer[Sec->ProcIndexBuffer[t + 2]].Position;
					const double CrossZ = static_cast<double>(B.X - A.X) * static_cast<double>(C.Y - A.Y)
						- static_cast<double>(B.Y - A.Y) * static_cast<double>(C.X - A.X);
					if (CrossZ >= -1e-4)
					{
						bAllFrontFacingUpZ = false;
						break;
					}
				}
				TestTrue(TEXT("ProcMesh 所有三角面绕序必须正面朝 +Z（Cross2D < 0）"), bAllFrontFacingUpZ);
			}
		}
	}

	// 验证 3进2出 -> 4进1出（多车道同时含分流与合流）时 BuildTransitionDeck 仍能正确生成非空底板、双黄线与白引导虚线
	{
		const FZoneLaneProfile Prof3In2Out = MakeLaneProfile(
			TEXT("3In2Out"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
		const FZoneLaneProfile Prof4In1Out = MakeLaneProfile(
			TEXT("4In1Out"),
			{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward });

		TArray<FZoneShapeSnapshot> AsymSnapshots;
		AsymSnapshots.Add(MakeCrossIntersectionPolygon(1750.0f, Prof3In2Out));
		AsymSnapshots.Add(MakeSplineRoad(1, FVector(5900.0f, 0.0f, 0.0f), FVector(1750.0f, 0.0f, 0.0f), Prof3In2Out, false, false));

		FRoadEdgeChannelizationOverride AsymOverride;
		AsymOverride.IntersectionZoneIndex = 0;
		AsymOverride.EntryId = 0;
		AsymOverride.TargetEffectiveProfile = Prof4In1Out;

		TArray<FZoneShapeSnapshot> AsymCompiled;
		FString AsymErr;
		if (TestTrue(TEXT("3进2出 -> 4进1出 非对称渠化编译成功"),
			FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
				AsymSnapshots, TArray<FRoadEdgeChannelizationOverride>{ AsymOverride }, AsymCompiled, AsymErr)))
		{
			TestTrue(TEXT("3进2出 -> 4进1出 全量构建成功"), GenActor->RebuildFromSnapshots(AsymCompiled));
			TestTrue(TEXT("3进2出 -> 4进1出 应至少生成 4 个 ProcMesh（含双黄线与分合流引导虚线）"), GenActor->GetBuiltProcMeshCount() >= 4);
		}
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralCitySampleTierAIntegrationTest,
	"TrafficSim.RoadProcedural.CitySampleTierAAssetIntegration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralCitySampleTierAIntegrationTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("DA_RoadProceduralStyle_CN 加载成功"), StyleDA))
	{
		return false;
	}

	const FRoadsideDistrictStyle& DS = StyleDA->RoadsideDistrict;
	TestTrue(TEXT("Prop_StreetLamp_Single 已绑定 CitySample 写实路灯"),
		DS.Prop_StreetLamp_Single && DS.Prop_StreetLamp_Single->GetPathName().Contains(TEXT("/Game/Prop/Kit_StreetLamp_")));
	TestTrue(TEXT("Prop_Bench 已绑定 CitySample 长椅"),
		DS.Prop_Bench && DS.Prop_Bench->GetPathName().Contains(TEXT("/Game/Prop/Kit_bench_RR/")));
	TestTrue(TEXT("Prop_TrashBin 已绑定 CitySample 垃圾桶"),
		DS.Prop_TrashBin && DS.Prop_TrashBin->GetPathName().Contains(TEXT("/Game/Prop/Kit_Trashcan_A/")));
	TestTrue(TEXT("Prop_TreeBase 已绑定 CitySample 树池底座"),
		DS.Prop_TreeBase && DS.Prop_TreeBase->GetPathName().Contains(TEXT("/Game/Prop/Kit_TreeBase_A/")));
	TestTrue(TEXT("Foliage_StreetTree_Round 已绑定 CitySample 枫树"),
		DS.Foliage_StreetTree_Round && DS.Foliage_StreetTree_Round->GetPathName().Contains(TEXT("/Game/Prop/Kit_Tree_Maple_Sugar/")));
	TestTrue(TEXT("Foliage_StreetTree_Secondary 已绑定 CitySample 桤木树"),
		DS.Foliage_StreetTree_Secondary && DS.Foliage_StreetTree_Secondary->GetPathName().Contains(TEXT("/Game/Prop/Kit_Tree_Alder/")));

	// 核验沥青母材质已接入 CitySample Megascans PBR 贴图（Albedo + Normal + AOMRD）且默认启用 UsePBRAsphalt=1
	for (UMaterialInterface* AsphaltMatIface : { StyleDA->BaseMesh.AsphaltMarkingMaterial.Get(), StyleDA->BaseMesh.IntersectionAsphaltMaterial.Get() })
	{
		if (TestNotNull(TEXT("沥青母材质非空"), AsphaltMatIface))
		{
			UTexture* AlbedoTex = nullptr;
			UTexture* NormalTex = nullptr;
			UTexture* AOMRDTex = nullptr;
			float UsePBRVal = 0.0f;
			AsphaltMatIface->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("AsphaltAlbedo")), AlbedoTex);
			AsphaltMatIface->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("AsphaltNormal")), NormalTex);
			AsphaltMatIface->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("AsphaltAOMRD")), AOMRDTex);
			AsphaltMatIface->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("UsePBRAsphalt")), UsePBRVal);

			const bool bHasAlbedo = AlbedoTex && AlbedoTex->GetName().Contains(TEXT("Asphalt_Dried01_C"));
			const bool bHasNormal = NormalTex && NormalTex->GetName().Contains(TEXT("Asphalt_Dried01_N"));
			const bool bHasAOMRD = AOMRDTex && AOMRDTex->GetName().Contains(TEXT("Asphalt_Dried01_AOMRD"));
			TestTrue(FString::Printf(TEXT("[%s] 接入 Megascans Asphalt_Dried01_C/N/AOMRD 且 UsePBRAsphalt=1 (C=%d N=%d A=%d PBR=%.1f)"),
				*AsphaltMatIface->GetName(), bHasAlbedo ? 1 : 0, bHasNormal ? 1 : 0, bHasAOMRD ? 1 : 0, UsePBRVal),
				bHasAlbedo && bHasNormal && bHasAOMRD && UsePBRVal > 0.5f);
		}
	}

	UStaticMesh* CurbStraight = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Road/Kit_Small_Curb_A/Mesh/SM_Small_Curb_A_Straight_01.SM_Small_Curb_A_Straight_01"));
	TestNotNull(TEXT("Kit_Small_Curb_A 直线路缘石可正常加载"), CurbStraight);

	// 核验全部接入静态网格的底层材质均已启用 bUsedWithInstancedStaticMeshes
	const UStaticMesh* TierAMeshes[] = {
		DS.Prop_StreetLamp_Single.Get(),
		DS.Prop_Bench.Get(),
		DS.Prop_TrashBin.Get(),
		DS.Prop_TreeBase.Get(),
		DS.Foliage_StreetTree_Round.Get(),
		DS.Foliage_StreetTree_Secondary.Get(),
		CurbStraight
	};
	for (const UStaticMesh* SM : TierAMeshes)
	{
		if (!SM) continue;
		for (const FStaticMaterial& Slot : SM->GetStaticMaterials())
		{
			if (const UMaterial* BaseMat = Slot.MaterialInterface ? Slot.MaterialInterface->GetMaterial() : nullptr)
			{
				TestTrue(FString::Printf(TEXT("[%s] 材质 %s 已启用 ISM 渲染标志"), *SM->GetName(), *BaseMat->GetName()),
					BaseMat->bUsedWithInstancedStaticMeshes);
			}
		}
	}

	// 在真实测试世界重建程序化街区，验证行道树归一化高度、树池、长椅、垃圾桶均生成且严守视线净空红线
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->bEnableRoadsideDistrict = true;
	GenActor->DistrictSeed = 20261219;
	GenActor->DistrictTheme = EProceduralDistrictTheme::Mixed;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1000.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(7000.0f, 0.0f, 0.0f), FVector(1000.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	Snapshots.Add(MakeSplineRoad(2, FVector(0.0f, 7000.0f, 0.0f), FVector(0.0f, 1000.0f, 0.0f), Prof2In2Out, false, false));

	TestTrue(TEXT("Tier A 街景重建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const FRoadsideDistrictStats Stats = GenActor->GetLastDistrictStats();
	TestTrue(FString::Printf(TEXT("应生成行道树 (actual=%d)"), Stats.StreetTreeCount), Stats.StreetTreeCount >= 2);
	TestTrue(FString::Printf(TEXT("应生成树池底座 (actual=%d)"), Stats.TreeBaseCount), Stats.TreeBaseCount >= 2);
	TestTrue(FString::Printf(TEXT("应生成休息长椅 (actual=%d)"), Stats.BenchCount), Stats.BenchCount >= 2);
	TestTrue(FString::Printf(TEXT("应生成分类垃圾箱 (actual=%d)"), Stats.TrashBinCount), Stats.TrashBinCount >= 2);

	TArray<FRoadExclusionBox> ExclusionBoxes;
	TArray<FRoadSightlineKeepOutZone> SightlineZones;
	GenActor->ExportSpatialExclusionZones(ExclusionBoxes, SightlineZones);

	const UStaticMesh* PrimaryTree = DS.Foliage_StreetTree_Round.Get();
	const UStaticMesh* SecondaryTree = DS.Foliage_StreetTree_Secondary.Get();
	for (const TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : GenActor->GetRoadsideDistrictISMSet().MeshToISM)
	{
		const UStaticMesh* Mesh = Pair.Key.Get();
		const UInstancedStaticMeshComponent* ISM = Pair.Value.Get();
		if (!Mesh || !IsValid(ISM)) continue;

		const bool bIsCitySampleTree = (Mesh == PrimaryTree || Mesh == SecondaryTree);
		const bool bIsCheckedProp = bIsCitySampleTree
			|| Mesh == DS.Prop_TreeBase.Get()
			|| Mesh == DS.Prop_Bench.Get()
			|| Mesh == DS.Prop_TrashBin.Get();
		if (!bIsCheckedProp) continue;

		const double MeshRawHeightZ = Mesh->GetBoundingBox().GetSize().Z;
		for (int32 i = 0; i < ISM->GetInstanceCount(); ++i)
		{
			FTransform XF;
			ISM->GetInstanceTransform(i, XF, true);
			if (bIsCitySampleTree)
			{
				const double ScaledHeightCm = MeshRawHeightZ * XF.GetScale3D().Z;
				TestTrue(FString::Printf(TEXT("行道树 %s 归一化高度应在 [300, 680] cm 内 (actual=%.1f cm)"), *Mesh->GetName(), ScaledHeightCm),
					ScaledHeightCm >= 300.0 && ScaledHeightCm <= 680.0);
			}
			for (const FRoadSightlineKeepOutZone& Sight : SightlineZones)
			{
				TestTrue(FString::Printf(TEXT("A 级街景 %s 严禁落入停止线/信号灯视线净空区"), *Mesh->GetName()),
					FVector::Dist2D(XF.GetLocation(), Sight.StopLineCenter) >= Sight.KeepOutRadiusCm);
			}
		}
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRoadProceduralCitySampleRealisticBuildingsTest,
	"TrafficSim.RoadProcedural.CitySampleRealisticBuildingsIntegration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadProceduralCitySampleRealisticBuildingsTest::RunTest(const FString& Parameters)
{
	URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(
		nullptr,
		TEXT("/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"));
	if (!TestNotNull(TEXT("DA_RoadProceduralStyle_CN 加载成功"), StyleDA))
	{
		return false;
	}

	const FRoadsideDistrictStyle& DS = StyleDA->RoadsideDistrict;
	TestTrue(TEXT("bPreferRealisticCitySampleBuildings 已默认开启"), DS.bPreferRealisticCitySampleBuildings);
	TestTrue(TEXT("写实住宅套件表应包含 >= 2 套 (SF_C + SF_D)"), DS.RealisticResidentialKits.Num() >= 2);
	TestTrue(TEXT("写实商业套件表应包含 >= 2 套 (NY_A + SF_C)"), DS.RealisticCommercialKits.Num() >= 2);
	TestTrue(TEXT("写实工业套件表应包含 >= 1 套"), DS.RealisticIndustrialKits.Num() >= 1);
	TestTrue(TEXT("Prop_BusShelter 已切换为 CitySample SM_CTY_BusStop_A01_N1"),
		DS.Prop_BusShelter && DS.Prop_BusShelter->GetName().Contains(TEXT("SM_CTY_BusStop")));
	TestTrue(TEXT("Roof_FlatCapSlab 已生成并绑定 SM_Road_RoofSlab_10x10"),
		DS.Roof_FlatCapSlab && DS.Roof_FlatCapSlab->GetName().Contains(TEXT("SM_Road_RoofSlab_10x10")));
	TestNotNull(TEXT("Roof_ACUnit 已绑定"), DS.Roof_ACUnit.Get());
	TestNotNull(TEXT("Roof_DoorStair 已绑定"), DS.Roof_DoorStair.Get());
	TestNotNull(TEXT("Roof_Exhaust 已绑定"), DS.Roof_Exhaust.Get());

	// 核验全部建筑/屋顶/公交站网格均无 WorldGridMaterial 且底层材质均已启用 ISM 标志
	TArray<const UStaticMesh*> MeshesToAudit;
	auto CollectKitMeshes = [&](const TArray<FModularRealisticBuildingKit>& Kits)
	{
		for (const FModularRealisticBuildingKit& Kit : Kits)
		{
			TestTrue(FString::Printf(TEXT("套件 %s 有效"), *Kit.KitName.ToString()), Kit.IsValidKit());
			for (const TObjectPtr<UStaticMesh>& M : Kit.L1_Walls) if (M) MeshesToAudit.AddUnique(M.Get());
			for (const TObjectPtr<UStaticMesh>& M : Kit.L1_Entrances) if (M) MeshesToAudit.AddUnique(M.Get());
			for (const TObjectPtr<UStaticMesh>& M : Kit.L2_Walls) if (M) MeshesToAudit.AddUnique(M.Get());
			for (const TObjectPtr<UStaticMesh>& M : Kit.L3_Walls) if (M) MeshesToAudit.AddUnique(M.Get());
			if (Kit.L1_CornerEx) MeshesToAudit.AddUnique(Kit.L1_CornerEx.Get());
			if (Kit.L2_CornerEx) MeshesToAudit.AddUnique(Kit.L2_CornerEx.Get());
			if (Kit.L3_CornerEx) MeshesToAudit.AddUnique(Kit.L3_CornerEx.Get());
		}
	};
	CollectKitMeshes(DS.RealisticResidentialKits);
	CollectKitMeshes(DS.RealisticCommercialKits);
	CollectKitMeshes(DS.RealisticIndustrialKits);
	if (DS.Prop_BusShelter) MeshesToAudit.AddUnique(DS.Prop_BusShelter.Get());
	if (DS.Roof_FlatCapSlab) MeshesToAudit.AddUnique(DS.Roof_FlatCapSlab.Get());
	if (DS.Roof_ACUnit) MeshesToAudit.AddUnique(DS.Roof_ACUnit.Get());
	if (DS.Roof_DoorStair) MeshesToAudit.AddUnique(DS.Roof_DoorStair.Get());
	if (DS.Roof_Exhaust) MeshesToAudit.AddUnique(DS.Roof_Exhaust.Get());

	for (const UStaticMesh* SM : MeshesToAudit)
	{
		for (const FStaticMaterial& Slot : SM->GetStaticMaterials())
		{
			const FString MatName = Slot.MaterialInterface ? Slot.MaterialInterface->GetName() : TEXT("NULL");
			TestFalse(FString::Printf(TEXT("[%s] 严禁残留 WorldGridMaterial (slot=%s)"), *SM->GetName(), *MatName),
				MatName.Contains(TEXT("WorldGridMaterial")));
			if (const UMaterial* BaseMat = Slot.MaterialInterface ? Slot.MaterialInterface->GetMaterial() : nullptr)
			{
				TestTrue(FString::Printf(TEXT("[%s] 底层材质 %s 已启用 bUsedWithInstancedStaticMeshes"), *SM->GetName(), *BaseMat->GetName()),
					BaseMat->bUsedWithInstancedStaticMeshes);
			}
		}
	}

	// 核验人行道、退界广场与屋顶混凝土材质已接入 Megascans PBR 贴图
	for (const TCHAR* SidewalkMatPath : {
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/M_Diorama_PlazaStone.M_Diorama_PlazaStone")
	})
	{
		UMaterialInterface* MatIface = LoadObject<UMaterialInterface>(nullptr, SidewalkMatPath);
		if (TestNotNull(FString::Printf(TEXT("加载材质 %s"), SidewalkMatPath), MatIface))
		{
			UTexture* AlbedoTex = nullptr;
			MatIface->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("SurfaceAlbedo")), AlbedoTex);
			TestTrue(FString::Printf(TEXT("[%s] 已接入 Dirty_Sidewalk_2x2_M_00 (actual=%s)"),
				*MatIface->GetName(), AlbedoTex ? *AlbedoTex->GetName() : TEXT("NULL")),
				AlbedoTex && AlbedoTex->GetName().Contains(TEXT("ugxjcdpn_4K_Albedo")));
		}
	}
	if (TestNotNull(TEXT("RoofConcreteMaterial 非空"), DS.RoofConcreteMaterial.Get()))
	{
		UTexture* RoofTex = nullptr;
		DS.RoofConcreteMaterial->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("SurfaceAlbedo")), RoofTex);
		TestTrue(TEXT("M_Road_Roof_Concrete 已接入 Rough_Concrete_Floor_2x2_C"),
			RoofTex && RoofTex->GetName().Contains(TEXT("Rough_Concrete_Floor_2x2_C")));
	}

	// 在测试世界重建混合写实街区，验证 CitySample 建筑/屋顶/公交站均真实生成且彻底淘汰旧卡通住宅/商铺/棕榈树
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	ARoadProceduralGeneratorActor* GenActor = TestWorld->SpawnActor<ARoadProceduralGeneratorActor>();
	GenActor->StyleDataAsset = StyleDA;
	GenActor->bEnableRoadsideDistrict = true;
	GenActor->DistrictSeed = 20261219;
	GenActor->DistrictTheme = EProceduralDistrictTheme::Mixed;
	GenActor->MaxBuildingFloors = 3;

	const FZoneLaneProfile Prof2In2Out = MakeLaneProfile(
		TEXT("2In2Out"),
		{ EZoneLaneDirection::Forward, EZoneLaneDirection::Forward, EZoneLaneDirection::Backward, EZoneLaneDirection::Backward });
	TArray<FZoneShapeSnapshot> Snapshots;
	Snapshots.Add(MakeCrossIntersectionPolygon(1000.0f, Prof2In2Out));
	Snapshots.Add(MakeSplineRoad(1, FVector(7000.0f, 0.0f, 0.0f), FVector(1000.0f, 0.0f, 0.0f), Prof2In2Out, false, false));
	Snapshots.Add(MakeSplineRoad(2, FVector(0.0f, 7000.0f, 0.0f), FVector(0.0f, 1000.0f, 0.0f), Prof2In2Out, false, false));

	TestTrue(TEXT("写实建筑街区重建成功"), GenActor->RebuildFromSnapshotArray(Snapshots));
	const FRoadsideDistrictStats Stats = GenActor->GetLastDistrictStats();
	TestTrue(FString::Printf(TEXT("应生成多栋写实建筑 (actual=%d)"), Stats.BuildingCount), Stats.BuildingCount >= 4);
	TestTrue(FString::Printf(TEXT("长直路段应生成 CitySample 公交站亭 (actual=%d)"), Stats.BusShelterCount), Stats.BusShelterCount >= 1);

	int32 RealisticWallInstances = 0;
	int32 RoofSlabInstances = 0;
	int32 RoofPropInstances = 0;
	int32 BusStopInstances = 0;
	int32 LegacyCartoonInstances = 0;
	double MaxBuildingTopZ = 0.0;

	for (const TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : GenActor->GetRoadsideDistrictISMSet().MeshToISM)
	{
		const UStaticMesh* Mesh = Pair.Key.Get();
		const UInstancedStaticMeshComponent* ISM = Pair.Value.Get();
		if (!Mesh || !IsValid(ISM) || ISM->GetInstanceCount() == 0) continue;

		const FString Path = Mesh->GetPathName();
		const FString Name = Mesh->GetName();
		const int32 Count = ISM->GetInstanceCount();

		if (Path.Contains(TEXT("/Game/Building/")))
		{
			RealisticWallInstances += Count;
			const double RawMaxZ = Mesh->GetBoundingBox().Max.Z;
			for (int32 i = 0; i < Count; ++i)
			{
				FTransform XF;
				ISM->GetInstanceTransform(i, XF, true);
				MaxBuildingTopZ = FMath::Max(MaxBuildingTopZ, XF.GetLocation().Z + RawMaxZ * XF.GetScale3D().Z);
			}
		}
		else if (Mesh == DS.Roof_FlatCapSlab.Get())
		{
			RoofSlabInstances += Count;
		}
		else if (Mesh == DS.Roof_ACUnit.Get() || Mesh == DS.Roof_DoorStair.Get() || Mesh == DS.Roof_Exhaust.Get())
		{
			RoofPropInstances += Count;
		}
		else if (Mesh == DS.Prop_BusShelter.Get())
		{
			BusStopInstances += Count;
		}
		else if (Name.StartsWith(TEXT("SM_MBK_Res_")) || Name.StartsWith(TEXT("SM_MBK_Com_")) || Name.StartsWith(TEXT("SM_MBK_Ind_")) || Name.Contains(TEXT("PalmTree")))
		{
			LegacyCartoonInstances += Count;
		}
	}

	TestTrue(FString::Printf(TEXT("应生成 CitySample 写实模块化墙体与转角实例 (actual=%d)"), RealisticWallInstances), RealisticWallInstances >= 40);
	TestTrue(FString::Printf(TEXT("应生成与建筑配套的写实混凝土屋顶封板 (actual=%d)"), RoofSlabInstances), RoofSlabInstances >= 4);
	TestTrue(FString::Printf(TEXT("应生成屋顶空调/排风/楼梯间设备 (actual=%d)"), RoofPropInstances), RoofPropInstances >= 4);
	TestTrue(FString::Printf(TEXT("应生成 SM_CTY_BusStop 公交站亭实例 (actual=%d)"), BusStopInstances), BusStopInstances >= 1);
	TestEqual(TEXT("启用写实套件后严禁再生成旧卡通住宅/商铺/工业墙体或低模棕榈树"), LegacyCartoonInstances, 0);
	TestTrue(FString::Printf(TEXT("1-3 层写实低矮建筑最高顶面应 <= 1250 cm 守住 3/4 俯视净空红线 (actual=%.1f cm)"), MaxBuildingTopZ),
		MaxBuildingTopZ > 300.0 && MaxBuildingTopZ <= 1250.0);

	TestWorld->DestroyWorld(false);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
