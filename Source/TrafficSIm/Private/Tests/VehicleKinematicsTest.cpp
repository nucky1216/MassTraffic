#include "Misc/AutomationTest.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "MassCrowdFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityTemplate.h"
#include "MassLODFragments.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationTypes.h"
#include "MassVisualizationComponent.h"
#include "MassVisualizationTrait.h"
#include "MassVisualizer.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "MaterialShared.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshResources.h"
#include "TrafficSimulationConfig.h"
#include "VehicleKinematicsFragment.h"
#include "VehicleKinematicsISMProcessor.h"
#include "VehicleKinematicsSetupCommandlet.h"
#include "VehicleKinematicsTrait.h"
#include "VehicleMovementProcessor.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	void AddTestZoneLane(
		FZoneGraphStorage& Storage,
		const int32 ZoneIndex,
		const TArray<FVector>& Points,
		const TArray<FVector>& Tangents)
	{
		check(Points.Num() >= 2 && Points.Num() == Tangents.Num());
		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.ZoneIndex = ZoneIndex;
		Lane.PointsBegin = Storage.LanePoints.Num();

		float RunningDist = 0.0f;
		for (int32 i = 0; i < Points.Num(); ++i)
		{
			if (i > 0)
			{
				RunningDist += static_cast<float>(FVector::Dist(Points[i - 1], Points[i]));
			}
			Storage.LanePoints.Add(Points[i]);
			Storage.LaneUpVectors.Add(FVector::UpVector);
			Storage.LaneTangentVectors.Add(Tangents[i].GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector));
			Storage.LanePointProgressions.Add(RunningDist);
		}
		Lane.PointsEnd = Storage.LanePoints.Num();
	}

	bool ContainsWpoFunctionCall(UMaterial* BaseMat)
	{
		if (!BaseMat)
		{
			return false;
		}
		UMaterialEditorOnlyData* EditorData = BaseMat->GetEditorOnlyData();
		if (!EditorData)
		{
			return false;
		}
		for (UMaterialExpression* Expr : EditorData->ExpressionCollection.Expressions)
		{
			if (const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expr))
			{
				if (Call->Desc == TEXT("TrafficSim_VehicleKinematicsWPO")
					|| (Call->MaterialFunction && Call->MaterialFunction->GetPathName().Contains(TEXT("MF_VehicleKinematicsWPO"))))
				{
					return true;
				}
			}
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimKinematicsMathTest,
	"TrafficSim.Kinematics.WheelRollAndSteeringMath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimKinematicsMathTest::RunTest(const FString& Parameters)
{
	FVehicleKinematicsFragment Frag;
	Frag.WheelRadiusCm = 35.0f;
	Frag.MaxSteerAngleDeg = 35.0f;

	// 第 1 步：直行匀速建立基线
	FVehicleKinematicsEvalInput In1;
	In1.DeltaTime = 0.5f;
	In1.SpeedCmPerSec = 1000.0f;
	In1.BodyForward = FVector::ForwardVector;
	In1.BodyRight = FVector::RightVector;
	In1.FrontAxleTangent = FVector::ForwardVector;
	In1.CurrentHeadingYawRad = 0.0f;
	In1.bActiveKinematicsLOD = true;
	FVehicleKinematicsSolver::StepKinematics(Frag, In1);

	const float ExpectedRoll1 = FMath::Fmod(1000.0f * 0.5f / 35.0f, UE_TWO_PI);
	TestTrue(TEXT("WheelRollAngle matches exact arc/radius integration"), FMath::IsNearlyEqual(Frag.WheelRollAngle, ExpectedRoll1, 1e-4f));
	TestTrue(TEXT("First-frame PrevWheelRollAngle matches WheelRollAngle (no velocity spike)"),
		FMath::IsNearlyEqual(Frag.PrevWheelRollAngle, Frag.WheelRollAngle, 1e-4f));
	TestTrue(TEXT("Straight driving front steer angle is 0"), FMath::IsNearlyZero(Frag.FrontSteerAngle, 1e-4f));

	// 第 2 步：右转 + 急刹（速度从 1000 降至 400 cm/s，航向右转 0.25 rad）
	FVehicleKinematicsEvalInput In2;
	In2.DeltaTime = 0.25f;
	In2.SpeedCmPerSec = 400.0f;
	In2.BodyForward = FVector::ForwardVector;
	In2.BodyRight = FVector::RightVector;
	In2.FrontAxleTangent = FVector(FMath::Cos(0.4f), FMath::Sin(0.4f), 0.0f);
	In2.CurrentHeadingYawRad = 0.25f;
	In2.bActiveKinematicsLOD = true;
	FVehicleKinematicsSolver::StepKinematics(Frag, In2);

	const float DeltaRoll2 = (400.0f * 0.25f) / 35.0f;
	TestTrue(TEXT("WheelRollAngle - PrevWheelRollAngle preserves exact step delta even across 2*PI wrap"),
		FMath::IsNearlyEqual(Frag.WheelRollAngle - Frag.PrevWheelRollAngle, DeltaRoll2, 1e-4f));
	TestTrue(TEXT("Right turn tangent yields positive FrontSteerAngle"), Frag.FrontSteerAngle > 0.1f);
	TestTrue(TEXT("FrontSteerAngle clamped within MaxSteerAngleDeg"), Frag.FrontSteerAngle <= FMath::DegreesToRadians(35.0f) + 1e-4f);
	TestTrue(TEXT("Hard braking produces positive pitch (nose dive)"), Frag.PitchAngle > 0.005f);
	TestTrue(TEXT("Right turn produces positive roll (outward lean)"), Frag.RollAngle > 0.005f);
	TestTrue(TEXT("Hard braking activates Brake light flag"), (Frag.LightFlags & static_cast<uint8>(EVehicleLightFlags::Brake)) != 0);
	TestTrue(TEXT("Right turn activates RightTurn light flag"), (Frag.LightFlags & static_cast<uint8>(EVehicleLightFlags::RightTurn)) != 0);

	// 显式枚举映射验证（确保不发生 ETurnType / FZoneLaneSlotType 整数序数错位）
	TestEqual(TEXT("ZoneGraph LeftTurn maps to LeftTurn light"),
		FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(FZoneLaneSlotType::LeftTurn),
		static_cast<uint8>(EVehicleLightFlags::LeftTurn));
	TestEqual(TEXT("ZoneGraph RightTurn maps to RightTurn light"),
		FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(FZoneLaneSlotType::RightTurn),
		static_cast<uint8>(EVehicleLightFlags::RightTurn));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimKinematicsWheelOrientTest,
	"TrafficSim.Kinematics.WheelTransformOrientationAndSign",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimKinematicsWheelOrientTest::RunTest(const FString& Parameters)
{
	const FTransform BodyAtOrigin = FTransform::Identity;
	constexpr float BaseR = 33.0f;
	constexpr float BaseW = 22.0f;

	FVehicleWheelMount FrontRight;
	FrontRight.LocalOffset = FVector(142.0, 82.0, 48.0);
	FrontRight.RadiusCm = 48.0f; // 大尺寸车轮，验证非均匀缩放准确
	FrontRight.WidthCm = 30.0f;
	FrontRight.bSteerable = true;
	FrontRight.bRightSide = true;

	FVehicleWheelMount FrontLeft = FrontRight;
	FrontLeft.LocalOffset.Y = -82.0;
	FrontLeft.bRightSide = false;

	FVehicleWheelMount RearLeft = FrontLeft;
	RearLeft.LocalOffset.X = -140.0;
	RearLeft.bSteerable = false;

	// 1. 验证左右轮外轮毂 (0, +10, 0) 均正确朝向车身外侧
	const FTransform FRZero = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontRight, BaseR, BaseW, 0.0f, 0.0f);
	const FTransform FLZero = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontLeft, BaseR, BaseW, 0.0f, 0.0f);
	const FVector FRRimPt = FRZero.TransformPosition(FVector(0.0, 10.0, 0.0));
	const FVector FLRimPt = FLZero.TransformPosition(FVector(0.0, 10.0, 0.0));
	TestTrue(TEXT("Right wheel outer rim (+Y local) faces outward (+Y vehicle)"), FRRimPt.Y > FrontRight.LocalOffset.Y + 5.0);
	TestTrue(TEXT("Left wheel outer rim (+Y local) faces outward (-Y vehicle)"), FLRimPt.Y < FrontLeft.LocalOffset.Y - 5.0);

	// 2. 验证轮径/轮宽缩放准确无误
	const FVector FRTopZero = FRZero.TransformPosition(FVector(0.0, 0.0, BaseR));
	TestTrue(TEXT("Wheel Z top scales accurately from BaseR=33 to MountR=48"),
		FMath::IsNearlyEqual(FRTopZero.Z - FrontRight.LocalOffset.Z, 48.0, 0.05));

	// 3. 验证前进滚动 (WheelRollAngle = +0.5 rad)：左右轮顶部点 (0,0,+BaseR) 均必须向 +X 前进移动
	const FTransform FRRoll = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontRight, BaseR, BaseW, 0.5f, 0.0f);
	const FTransform FLRoll = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontLeft, BaseR, BaseW, 0.5f, 0.0f);
	const FVector FRTopMoved = FRRoll.TransformPosition(FVector(0.0, 0.0, BaseR));
	const FVector FLTopMoved = FLRoll.TransformPosition(FVector(0.0, 0.0, BaseR));
	const FVector FRBottomMoved = FRRoll.TransformPosition(FVector(0.0, 0.0, -BaseR));
	TestTrue(TEXT("Right wheel forward spin moves wheel top toward +X"), FRTopMoved.X > FrontRight.LocalOffset.X + 10.0);
	TestTrue(TEXT("Left wheel forward spin ALSO moves wheel top toward +X"), FLTopMoved.X > FrontLeft.LocalOffset.X + 10.0);
	TestTrue(TEXT("Wheel bottom contact moves toward -X during forward spin"), FRBottomMoved.X < FrontRight.LocalOffset.X - 10.0);

	// 4. 验证前轮右转 (FrontSteerAngle = +0.4 rad)：左轮因 SideFlip 绕 Z 旋转 180°，其车身前缘为本地 (-BaseR,0,0)
	const FTransform FRSteer = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontRight, BaseR, BaseW, 0.0f, 0.4f);
	const FTransform FLSteer = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, FrontLeft, BaseR, BaseW, 0.0f, 0.4f);
	const FTransform RLSteer = FVehicleKinematicsSolver::ComputeWheelWorldTransform(BodyAtOrigin, RearLeft, BaseR, BaseW, 0.0f, 0.4f);
	const FVector FRFrontEdge = FRSteer.TransformPosition(FVector(BaseR, 0.0, 0.0));
	const FVector FLFrontEdge = FLSteer.TransformPosition(FVector(-BaseR, 0.0, 0.0));
	const FVector RLFrontEdge = RLSteer.TransformPosition(FVector(-BaseR, 0.0, 0.0));
	TestTrue(TEXT("Right steer (+0.4 rad) points front of right wheel toward +Y"), FRFrontEdge.Y > FrontRight.LocalOffset.Y + 5.0);
	TestTrue(TEXT("Right steer (+0.4 rad) points front of left wheel toward +Y"), FLFrontEdge.Y > FrontLeft.LocalOffset.Y + 5.0);
	TestTrue(TEXT("Rear non-steerable wheel ignores FrontSteerAngle"), FMath::IsNearlyEqual(RLFrontEdge.Y, RearLeft.LocalOffset.Y, 0.05));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimKinematicsBodySuspTest,
	"TrafficSim.Kinematics.BodySuspensionTransformMath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimKinematicsBodySuspTest::RunTest(const FString& Parameters)
{
	const FTransform Ground(FRotator(0.0, 90.0, 0.0).Quaternion(), FVector(1000.0, 2000.0, 0.0), FVector::OneVector);
	constexpr float PivotZ = 40.0f;

	// 刹车点头：PitchAngle = +0.05 rad
	const FTransform Dived = FVehicleKinematicsSolver::ApplyBodySuspensionTransform(Ground, 0.05f, 0.0f, PivotZ);
	const FVector PivotWorldBefore = Ground.TransformPosition(FVector(0.0, 0.0, PivotZ));
	const FVector PivotWorldAfter = Dived.TransformPosition(FVector(0.0, 0.0, PivotZ));
	TestTrue(TEXT("Suspension pivot point remains stationary in world space"),
		PivotWorldBefore.Equals(PivotWorldAfter, 0.05));

	const FVector NoseBefore = Ground.TransformPosition(FVector(200.0, 0.0, PivotZ));
	const FVector NoseAfter = Dived.TransformPosition(FVector(200.0, 0.0, PivotZ));
	const FVector TailBefore = Ground.TransformPosition(FVector(-200.0, 0.0, PivotZ));
	const FVector TailAfter = Dived.TransformPosition(FVector(-200.0, 0.0, PivotZ));
	TestTrue(TEXT("Positive Pitch dives vehicle nose (-Z)"), NoseAfter.Z < NoseBefore.Z - 5.0);
	TestTrue(TEXT("Positive Pitch lifts vehicle tail (+Z)"), TailAfter.Z > TailBefore.Z + 5.0);

	// 结合 DualAxle 弯道前轴切线验证
	FZoneGraphStorage Storage;
	FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
	Zone.LanesBegin = 0;
	Zone.LanesEnd = 1;
	TArray<FVector> Pts;
	TArray<FVector> Tans;
	for (int32 i = 0; i <= 16; ++i)
	{
		const float Theta = (static_cast<float>(i) / 16.0f) * HALF_PI;
		Pts.Add(FVector(1000.0f * FMath::Sin(Theta), 1000.0f * (1.0f - FMath::Cos(Theta)), 0.0f));
		Tans.Add(FVector(FMath::Cos(Theta), FMath::Sin(Theta), 0.0f));
	}
	AddTestZoneLane(Storage, 0, Pts, Tans);

	FZoneGraphLaneLocation CenterLoc;
	float LaneLen = 0.0f;
	UE::ZoneGraph::Query::GetLaneLength(Storage, 0u, LaneLen);
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, 0u, LaneLen * 0.5f, CenterLoc);

	FVehiclePoseSampleInput PoseIn;
	PoseIn.CurrentLaneIndex = 0;
	PoseIn.DistanceAlongCurrentLane = LaneLen * 0.5f;
	PoseIn.CurrentLaneLength = LaneLen;
	PoseIn.VehicleLength = 450.0f;
	PoseIn.FallbackCenterLocation = CenterLoc;

	FVector FrontTangent = FVector::ZeroVector;
	const FTransform CurvePose = UVehicleMovementProcessor::ComputeVehiclePoseWithFrontTangent(Storage, PoseIn, 2, 0.62f, FrontTangent);
	TestTrue(TEXT("Right-curving turn yields positive FrontAxleTangent projection onto BodyRight"),
		FVector::DotProduct(FrontTangent, CurvePose.GetUnitAxis(EAxis::Y)) > 0.05);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimKinematicsWheelBatchTest,
	"TrafficSim.Kinematics.WheelInstanceIdAndLODGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimKinematicsWheelBatchTest::RunTest(const FString& Parameters)
{
	// 1. 验证 InstanceId 映射零冲突
	TSet<int32> SeenIds;
	for (int32 EntityIdx = 1; EntityIdx <= 250; ++EntityIdx)
	{
		FMassEntityHandle Handle;
		Handle.Index = EntityIdx;
		Handle.SerialNumber = 1;
		for (int32 w = 0; w < 4; ++w)
		{
			const int32 Id = FVehicleKinematicsSolver::MakeWheelInstanceId(Handle, w);
			TestFalse(TEXT("Wheel InstanceId must be globally unique"), SeenIds.Contains(Id));
			SeenIds.Add(Id);
		}
	}

	UStaticMesh* TestMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("Engine BasicShapes Cube loads"), TestMesh))
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
	if (!TestNotNull(TEXT("Transient test world created"), TestWorld))
	{
		return false;
	}

	AMassVisualizer* Visualizer = TestWorld->SpawnActor<AMassVisualizer>();
	if (!TestNotNull(TEXT("AMassVisualizer spawned"), Visualizer))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	UMassVisualizationComponent& VisComp = Visualizer->GetVisualizationComponent();

	FStaticMeshInstanceVisualizationDesc WheelDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& WheelMeshDesc = WheelDesc.Meshes.AddDefaulted_GetRef();
	WheelMeshDesc.Mesh = TestMesh;
	WheelMeshDesc.MinLODSignificance = float(EMassLOD::High);
	WheelMeshDesc.MaxLODSignificance = float(EMassLOD::Max);

	const int16 WheelDescIdx = VisComp.FindOrAddVisualDesc(WheelDesc);
	VisComp.BeginVisualChanges();

	FMassInstancedStaticMeshInfoArrayView Infos = VisComp.GetMutableVisualInfos();
	FMassInstancedStaticMeshInfo& WheelInfo = Infos[WheelDescIdx];

	FVehicleWheelRigSharedFragment Rig;
	Rig.WheelMesh = TestMesh;
	Rig.BaseWheelRadiusCm = 33.0f;
	Rig.BaseWheelWidthCm = 22.0f;
	Rig.WheelMaxLODSignificance = 1.0f;
	for (int32 q = 0; q < 4; ++q)
	{
		FVehicleWheelMount M;
		M.LocalOffset = FVector(q < 2 ? 140.0 : -140.0, (q % 2 == 1) ? 80.0 : -80.0, 33.0);
		M.RadiusCm = 33.0f;
		M.WidthCm = 22.0f;
		M.bSteerable = (q < 2);
		M.bRightSide = (q % 2 == 1);
		Rig.WheelMounts.Add(M);
	}

	FMassRepresentationFragment Rep;
	Rep.CurrentRepresentation = EMassRepresentationType::StaticMeshInstance;
	Rep.StaticMeshDescIndex = 0;

	FVehicleKinematicsFragment Kin;
	Kin.WheelStaticMeshDescIndex = WheelDescIdx;
	Kin.WheelRollAngle = 1.0f;
	Kin.PrevWheelRollAngle = 0.8f;
	Kin.FrontSteerAngle = 0.35f;
	Kin.PrevFrontSteerAngle = 0.30f;
	Kin.GroundTransform = FTransform(FVector(500.0f, 0.0f, 0.0f));
	Kin.PrevGroundTransform = FTransform(FVector(480.0f, 0.0f, 0.0f));
	Kin.bHasGroundTransform = true;

	FMassRepresentationLODFragment LODNear;
	LODNear.LOD = EMassLOD::High;
	LODNear.LODSignificance = 0.25f;

	FMassRepresentationLODFragment LODFar;
	LODFar.LOD = EMassLOD::Medium;
	LODFar.LODSignificance = 1.5f;

	FMassEntityHandle E0; E0.Index = 10; E0.SerialNumber = 1;
	FMassEntityHandle E1; E1.Index = 11; E1.SerialNumber = 1;
	FMassEntityHandle E2; E2.Index = 12; E2.SerialNumber = 1;

	// 近景启用运动学 -> 提交 4 轮且带动画角
	const int32 NearCount = UVehicleKinematicsISMProcessor::SubmitWheelsForEntity(
		E0, WheelInfo, nullptr, FTransform::Identity, Rep, LODNear, Kin, Rig, /*bKinematicsEnabled=*/true, /*MaxLOD=*/0);
	TestEqual(TEXT("Near LOD vehicle submits 4 wheel instances"), NearCount, 4);

	// 近景但关闭运动学 -> 仍须提交 4 个静态轮防止车身悬浮！
	const int32 NearStaticCount = UVehicleKinematicsISMProcessor::SubmitWheelsForEntity(
		E1, WheelInfo, nullptr, FTransform::Identity, Rep, LODNear, Kin, Rig, /*bKinematicsEnabled=*/false, /*MaxLOD=*/0);
	TestEqual(TEXT("Near LOD with kinematics disabled still submits 4 static wheels (anti-floating)"), NearStaticCount, 4);

	// 中远景 (LODSignificance >= 1.0) -> 停止提交独立车轮，车身由一体整车渲染
	const int32 FarCount = UVehicleKinematicsISMProcessor::SubmitWheelsForEntity(
		E2, WheelInfo, nullptr, FTransform::Identity, Rep, LODFar, Kin, Rig, /*bKinematicsEnabled=*/true, /*MaxLOD=*/0);
	TestEqual(TEXT("Far LOD vehicle submits 0 independent wheel instances"), FarCount, 0);

	VisComp.EndVisualChanges();

	UInstancedStaticMeshComponent* WheelISMC = Visualizer->FindComponentByClass<UInstancedStaticMeshComponent>();
	const bool bHasISMC = TestNotNull(TEXT("Wheel ISMC created on visualizer"), WheelISMC);
	if (bHasISMC)
	{
		TestEqual(TEXT("Exactly 8 wheel instances submitted across E0 + E1 (E2 culled at far LOD)"),
			WheelISMC->GetInstanceCount(), 8);
		TestEqual(TEXT("Wheel ISMC uses 0 custom data floats (no WPO overhead)"),
			WheelISMC->NumCustomDataFloats, 0);
	}

	TestWorld->DestroyWorld(false);
	return bHasISMC;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimKinematicsLiveAssetsTest,
	"TrafficSim.Kinematics.LiveSeparatedAssetIntegrityCheck",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimKinematicsLiveAssetsTest::RunTest(const FString& Parameters)
{
	// 1. 验证废弃 WPO 函数不应再被任何 CNVehicleKit 母材质引用
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	TArray<FAssetData> KitAssets;
	AssetRegistryModule.Get().GetAssetsByPath(FName(TEXT("/Game/Blender2UE/CNVehicleKit/Meshes")), KitAssets, false);
	for (const FAssetData& Data : KitAssets)
	{
		if (Data.AssetClassPath == UMaterial::StaticClass()->GetClassPathName())
		{
			if (UMaterial* Mat = Cast<UMaterial>(Data.GetAsset()))
			{
				TestFalse(FString::Printf(TEXT("CNVehicleKit Material [%s] has 0 WPO injections"), *Mat->GetName()),
					ContainsWpoFunctionCall(Mat));
			}
		}
	}

	// 2. 验证共享中心车轮 SM_CNVeh_Wheel
	UStaticMesh* SharedWheel = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Blender2UE/CNVehicleKit/Separated/SM_CNVeh_Wheel.SM_CNVeh_Wheel"));
	if (!TestNotNull(TEXT("SM_CNVeh_Wheel loads"), SharedWheel))
	{
		return false;
	}
	if (const FMeshDescription* WheelDesc = SharedWheel->GetMeshDescription(0))
	{
		float Radius = 0.0f, Width = 0.0f, RimAvgY = 0.0f;
		FString Err;
		const bool bValidWheel = FVehicleMeshSplitter::ValidateCenteredWheelMesh(*WheelDesc, Radius, Width, RimAvgY, Err);
		TestTrue(FString::Printf(TEXT("SM_CNVeh_Wheel centered & +Y rim valid (%s)"), *Err), bValidWheel);
	}
	else
	{
		AddError(TEXT("SM_CNVeh_Wheel missing LOD0 MeshDescription"));
	}

	// 3. 验证 DA_TrafficConfig 与全部主力分体车型配置（兼容 CNVehicleKit 与 CitySample）
	UTrafficSimulationConfig* TrafficConfig = LoadObject<UTrafficSimulationConfig>(nullptr, TEXT("/Game/Map/TrafficJam/Zoo/DA_TrafficConfig.DA_TrafficConfig"));
	if (!TestNotNull(TEXT("DA_TrafficConfig asset exists"), TrafficConfig))
	{
		return false;
	}
	TestTrue(TEXT("DA_TrafficConfig has >= 6 active fleet entries"), TrafficConfig->VehicleTypes.Num() >= 6);

	for (const FMassSpawnedEntityType& Type : TrafficConfig->VehicleTypes)
	{
		UMassEntityConfigAsset* EntityConfig = Cast<UMassEntityConfigAsset>(Type.EntityConfig.LoadSynchronous());
		if (!TestNotNull(FString::Printf(TEXT("EntityConfig %s loads"), *Type.EntityConfig.ToString()), EntityConfig))
		{
			continue;
		}

		const UVehicleKinematicsTrait* KinTrait = Cast<UVehicleKinematicsTrait>(
			EntityConfig->GetConfig().FindTrait(UVehicleKinematicsTrait::StaticClass()));
		if (TestNotNull(FString::Printf(TEXT("[%s] has UVehicleKinematicsTrait"), *EntityConfig->GetName()), KinTrait))
		{
			TestNotNull(FString::Printf(TEXT("[%s] has valid centered WheelMesh"), *EntityConfig->GetName()),
				KinTrait->WheelMesh.Get());
			if (KinTrait->WheelMesh)
			{
				const FBox WBox = KinTrait->WheelMesh->GetBoundingBox();
				TestTrue(FString::Printf(TEXT("[%s] WheelMesh centered within 1 cm"), *KinTrait->WheelMesh->GetName()),
					WBox.IsValid && WBox.GetCenter().Size() <= 1.0);
			}
			TestEqual(FString::Printf(TEXT("[%s] has 4 wheel mounts"), *EntityConfig->GetName()),
				KinTrait->WheelMounts.Num(), 4);
		}

		const UMassVisualizationTrait* VisTrait = Cast<UMassVisualizationTrait>(
			EntityConfig->GetConfig().FindTrait(UMassVisualizationTrait::StaticClass()));
		if (TestNotNull(FString::Printf(TEXT("[%s] has UMassVisualizationTrait"), *EntityConfig->GetName()), VisTrait))
		{
			TestEqual(FString::Printf(TEXT("[%s] High LOD uses StaticMeshInstance"), *EntityConfig->GetName()),
				VisTrait->Params.LODRepresentation[EMassLOD::High], EMassRepresentationType::StaticMeshInstance);
			TestEqual(FString::Printf(TEXT("[%s] Medium LOD uses StaticMeshInstance"), *EntityConfig->GetName()),
				VisTrait->Params.LODRepresentation[EMassLOD::Medium], EMassRepresentationType::StaticMeshInstance);
			TestTrue(FString::Printf(TEXT("[%s] LODParams.FilterTag is FMassCrowdTag"), *EntityConfig->GetName()),
				VisTrait->LODParams.FilterTag == FMassCrowdTag::StaticStruct());
			TestTrue(FString::Printf(TEXT("[%s] has >= 2 LOD mesh tiers (Body [0,1) + Combined [1,4) + optional Trans [0,4))"), *EntityConfig->GetName()),
				VisTrait->StaticMeshInstanceDesc.Meshes.Num() >= 2);

			if (UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false))
			{
				const FMassEntityTemplate& Template = EntityConfig->GetOrCreateEntityTemplate(*TestWorld);
				TestTrue(FString::Printf(TEXT("[%s] EntityTemplate valid and contains FMassCrowdTag"), *EntityConfig->GetName()),
					Template.IsValid() && Template.GetCompositionDescriptor().Tags.Contains<FMassCrowdTag>());
				TestWorld->DestroyWorld(false);
			}

			if (VisTrait->StaticMeshInstanceDesc.Meshes.Num() >= 1)
			{
				UStaticMesh* BodyMesh = VisTrait->StaticMeshInstanceDesc.Meshes[0].Mesh;
				if (TestNotNull(FString::Printf(TEXT("[%s] BodyMesh valid"), *EntityConfig->GetName()), BodyMesh))
				{
					const FString BodyName = BodyMesh->GetName();
					TestTrue(FString::Printf(TEXT("[%s] BodyMesh is separated wheel-less mesh (_Body or _No_Wheel)"), *BodyName),
						BodyName.EndsWith(TEXT("_Body")) || BodyName.EndsWith(TEXT("_No_Wheel")));
					if (const FMeshDescription* BodyDesc = BodyMesh->GetMeshDescription(0))
					{
						FStaticMeshAttributes Attrs(const_cast<FMeshDescription&>(*BodyDesc));
						TVertexAttributesConstRef<FVector3f> Positions = Attrs.GetVertexPositions();
						TPolygonGroupAttributesConstRef<FName> SlotNames = Attrs.GetPolygonGroupMaterialSlotNames();
						const float TrackHalfY = (KinTrait && KinTrait->WheelMounts.Num() >= 2)
							? static_cast<float>(FMath::Abs(KinTrait->WheelMounts[1].LocalOffset.Y))
							: 80.0f;
						const float MaxWheelTopZ = (KinTrait ? KinTrait->WheelRadiusCm * 2.25f : 95.0f);

						int32 WheelPolyLeft = 0;
						for (const FPolygonID PolyID : BodyDesc->Polygons().GetElementIDs())
						{
							const FString SlotLower = SlotNames[BodyDesc->GetPolygonPolygonGroup(PolyID)].ToString().ToLower();
							if (SlotLower.Contains(TEXT("wheel")) || SlotLower.Contains(TEXT("tire")))
							{
								TArray<FVertexInstanceID> Insts;
								BodyDesc->GetPolygonVertexInstances(PolyID, Insts);
								FVector PolyCenter = FVector::ZeroVector;
								for (const FVertexInstanceID InstID : Insts)
								{
									PolyCenter += FVector(Positions[BodyDesc->GetVertexInstanceVertex(InstID)]);
								}
								if (!Insts.IsEmpty())
								{
									PolyCenter /= static_cast<double>(Insts.Num());
									// 仅统计位于外侧行车轮区的多边形，不误计车内方向盘/底盘备胎
									if (FMath::Abs(PolyCenter.Y) >= TrackHalfY * 0.65 && PolyCenter.Z <= MaxWheelTopZ)
									{
										++WheelPolyLeft;
									}
								}
							}
						}
						TestEqual(FString::Printf(TEXT("[%s] BodyMesh contains 0 outer wheel-well polygons"), *BodyMesh->GetName()),
							WheelPolyLeft, 0);
					}
				}
			}
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
