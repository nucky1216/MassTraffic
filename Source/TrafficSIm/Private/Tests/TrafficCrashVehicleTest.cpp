#include "Misc/AutomationTest.h"
#include "Components/BoxComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "MassCrowdFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityTemplate.h"
#include "MassVisualizationTrait.h"
#include "MeshDescription.h"
#include "NiagaraSystem.h"
#include "ReferenceSkeleton.h"
#include "Sound/SoundWave.h"
#include "StaticMeshAttributes.h"
#include "CollectLaneVehiclesProcessor.h"
#include "IntersectionConflictSolver.h"
#include "MassAssortedFragmentsTrait.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassExecutor.h"
#include "MassVehicleMovementFragment.h"
#include "SpeedControlProcessor.h"
#include "TrafficCollisionCrashSubsystem.h"
#include "TrafficCrashVehicleActor.h"
#include "TrafficCrashVehicleTypes.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "TrafficSimulationConfig.h"
#include "VehicleKinematicsTrait.h"
#include "ZoneGraphData.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimCrashBoneDeformTest,
	"TrafficSim.Crash.BoneDeformationAndLimits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimCrashBoneDeformTest::RunTest(const FString& Parameters)
{
	// 1. 骨骼可形变过滤白/黑名单校验 + 引擎盖骨骼识别
	TestTrue(TEXT("bumper_front_01_l is deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("bumper_front_01_l")));
	TestTrue(TEXT("door_front_crumple_01_l is deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("door_front_crumple_01_l")));
	TestTrue(TEXT("hood_02 is deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("hood_02")));
	TestTrue(TEXT("hood_02 identified as hood bone"), FTrafficCrashDeformationSolver::IsHoodBoneName(TEXT("hood_02")));
	TestFalse(TEXT("door_front_01 is NOT hood bone"), FTrafficCrashDeformationSolver::IsHoodBoneName(TEXT("door_front_01")));
	TestFalse(TEXT("root is NOT deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("root")));
	TestFalse(TEXT("wheel_fl is NOT deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("wheel_fl")));
	TestFalse(TEXT("steering_wheel is NOT deformable"), FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("steering_wheel")));

	// 2. 局域凹陷、引擎盖平滑向上卷曲(+Z)与限幅衰减校验
	const FVector FrontBone(190.0, 20.0, 60.0);
	const FVector RearBone(-190.0, 20.0, 60.0);
	const FVector ImpactFront(210.0, 0.0, 55.0);
	const FVector ImpulseInward(-1.0, 0.0, 0.0); // 从车头向车内挤压

	const FVector FrontDelta = FTrafficCrashDeformationSolver::ComputeBonePlasticDentOffset(
		FrontBone, ImpactFront, ImpulseInward, 180.0f, 16.0f, FVector::ZeroVector, 24.0f, 0.45f, /*bIsHoodBone=*/true);
	const FVector RearDelta = FTrafficCrashDeformationSolver::ComputeBonePlasticDentOffset(
		RearBone, ImpactFront, ImpulseInward, 180.0f, 16.0f, FVector::ZeroVector, 24.0f, 0.45f, /*bIsHoodBone=*/false);

	TestTrue(TEXT("Front hood bone caves inward (-X) on front impact"), FrontDelta.X < -6.0);
	TestTrue(TEXT("Front hood bone curls upward (+Z) on front compression"), FrontDelta.Z > 2.0);
	TestTrue(TEXT("Rear bone outside impact sphere stays undeformed"), RearDelta.IsNearlyZero(1e-4f));

	// 3. 连续多次撞击叠加上限保护（<= MaxTotalDentCm = 24 cm）
	const FVector SecondDelta = FTrafficCrashDeformationSolver::ComputeBonePlasticDentOffset(
		FrontBone, ImpactFront, ImpulseInward, 180.0f, 16.0f, FrontDelta, 24.0f, 0.45f, /*bIsHoodBone=*/true);
	const double FinalTotalMag = (FrontDelta + SecondDelta).Size();
	TestTrue(TEXT("Accumulated dent magnitude clamped within 24.0 cm"), FinalTotalMag <= 24.05);

	// 4. 引擎盖三排 Two-Bone IK 倒 V 字折脊几何验证
	TestEqual(TEXT("Classify hood_crumple_rear_03 as Rear"),
		FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(TEXT("hood_crumple_rear_03")), EHoodCrumpleRow::Rear);
	TestEqual(TEXT("Classify hood_crumple_03 as Mid"),
		FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(TEXT("hood_crumple_03")), EHoodCrumpleRow::Mid);
	TestEqual(TEXT("Classify hood_crumple_front_03 as Front"),
		FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(TEXT("hood_crumple_front_03")), EHoodCrumpleRow::Front);
	TestEqual(TEXT("Classify door_front_01 as None"),
		FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(TEXT("door_front_01")), EHoodCrumpleRow::None);

	const FVector RearBonePos(105.0, 0.0, 92.0);
	const FVector MidBonePos(155.0, 0.0, 88.0);
	const FVector FrontLipPos(205.0, 0.0, 80.0);
	FVector RearDeltaFold = FVector::ZeroVector, MidDeltaFold = FVector::ZeroVector, FrontDeltaFold = FVector::ZeroVector;
	FRotator RearRot = FRotator::ZeroRotator, MidRot = FRotator::ZeroRotator, FrontRot = FRotator::ZeroRotator;

	TestTrue(TEXT("Rear hood fold computed"), FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow::Rear, RearBonePos, ImpactFront, ImpulseInward, 140.0f, 10.0f, 0.45f,
		FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, RearDeltaFold, RearRot));
	TestTrue(TEXT("Mid hood fold computed"), FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow::Mid, MidBonePos, ImpactFront, ImpulseInward, 140.0f, 10.0f, 0.45f,
		FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, MidDeltaFold, MidRot));
	TestTrue(TEXT("Front hood fold computed"), FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow::Front, FrontLipPos, ImpactFront, ImpulseInward, 140.0f, 10.0f, 0.45f,
		FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, FrontDeltaFold, FrontRot));

	TestTrue(TEXT("Inverted-V arch: Mid row lifts higher than Rear and Front (> 4 cm)"),
		MidDeltaFold.Z > RearDeltaFold.Z && MidDeltaFold.Z > FrontDeltaFold.Z && MidDeltaFold.Z > 4.0);
	TestTrue(TEXT("Backward compression gradient: Front < Mid < Rear along X"),
		FrontDeltaFold.X < MidDeltaFold.X && MidDeltaFold.X < RearDeltaFold.X);
	TestTrue(TEXT("Rear hinge pitches nose up (+Z for +X)"),
		RearRot.RotateVector(FVector::ForwardVector).Z > 0.05);
	TestTrue(TEXT("Front lip pitches nose down (-Z for +X)"),
		FrontRot.RotateVector(FVector::ForwardVector).Z < -0.05);

	// 偏置碰撞验证：左前碰撞 (Y=-65) 时，左侧 hood_crumple_01 起拱高于右侧 hood_crumple_05
	const FVector LeftImpact(210.0, -65.0, 55.0);
	FVector LeftMidDelta = FVector::ZeroVector, RightMidDelta = FVector::ZeroVector;
	FRotator LeftMidRot = FRotator::ZeroRotator, RightMidRot = FRotator::ZeroRotator;
	FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow::Mid, FVector(155.0, -60.0, 88.0), LeftImpact, ImpulseInward, 140.0f, 10.0f, 0.45f,
		FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, LeftMidDelta, LeftMidRot);
	FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow::Mid, FVector(155.0, 60.0, 88.0), LeftImpact, ImpulseInward, 140.0f, 10.0f, 0.45f,
		FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, RightMidDelta, RightMidRot);
	TestTrue(TEXT("Offset left impact curls left hood side higher than right side"), LeftMidDelta.Z > RightMidDelta.Z);

	// 5. 侧身与车尾区域识别（含 quarter_panel_rear_ik 放行验证）
	TestTrue(TEXT("quarter_panel_rear_ik_01_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("quarter_panel_rear_ik_01_l")));
	TestTrue(TEXT("quarter_panel_rear_ik_crumple_01_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("quarter_panel_rear_ik_crumple_01_l")));
	TestEqual(TEXT("quarter_panel_rear_ik_01_l classified as Fender"),
		FTrafficCrashDeformationSolver::ClassifySideBodyRegion(TEXT("quarter_panel_rear_ik_01_l")), ESideBodyRegion::Fender);
	TestEqual(TEXT("Door_Front_L_05 classified as Door"),
		FTrafficCrashDeformationSolver::ClassifySideBodyRegion(TEXT("Door_Front_L_05")), ESideBodyRegion::Door);
	TestEqual(TEXT("b_pillar_crumple_01_l classified as Pillar"),
		FTrafficCrashDeformationSolver::ClassifySideBodyRegion(TEXT("b_pillar_crumple_01_l")), ESideBodyRegion::Pillar);
	TestTrue(TEXT("Trunk_Lid_06 identified as trunk bone"),
		FTrafficCrashDeformationSolver::IsTrunkBoneName(TEXT("Trunk_Lid_06")));

	// 6. 左侧 T-Bone 侧撞折皱几何验证 (Impact=(10,-85,70), Dir=(0,1,0))
	const FVector SideImpact(10.0, -85.0, 70.0);
	const FVector SideImpulse(0.0, 1.0, 0.0);
	FVector DoorCenterDelta = FVector::ZeroVector, PillarCenterDelta = FVector::ZeroVector;
	FVector DoorRearDelta = FVector::ZeroVector, DoorFrontDelta = FVector::ZeroVector;
	FVector DoorLowDelta = FVector::ZeroVector, DoorHighDelta = FVector::ZeroVector;
	FVector OppositeDoorDelta = FVector::ZeroVector;
	FRotator DoorCenterRot = FRotator::ZeroRotator, PillarCenterRot = FRotator::ZeroRotator;
	FRotator DoorRearRot = FRotator::ZeroRotator, DoorFrontRot = FRotator::ZeroRotator;
	FRotator DoorLowRot = FRotator::ZeroRotator, DoorHighRot = FRotator::ZeroRotator;
	FRotator OppositeDoorRot = FRotator::ZeroRotator;

	TestTrue(TEXT("Side impact center door fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(10.0, -85.0, 70.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, DoorCenterDelta, DoorCenterRot));
	TestTrue(TEXT("Side impact center door caves inward (+Y > 6 cm)"), DoorCenterDelta.Y > 6.0);

	TestTrue(TEXT("Side impact B-pillar fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Pillar, FVector(10.0, -85.0, 70.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, PillarCenterDelta, PillarCenterRot));
	TestTrue(TEXT("Door caves deeper than stiffer B-pillar"), DoorCenterDelta.Y > PillarCenterDelta.Y);

	TestTrue(TEXT("Side impact rear-of-hit door fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(-35.0, -85.0, 70.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, DoorRearDelta, DoorRearRot));
	TestTrue(TEXT("Side impact front-of-hit door fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(55.0, -85.0, 70.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, DoorFrontDelta, DoorFrontRot));
	TestTrue(TEXT("Rear half of left door yaws +X inward (+Y)"), DoorRearRot.RotateVector(FVector::ForwardVector).Y > 0.03);
	TestTrue(TEXT("Front half of left door yaws +X outward (-Y)"), DoorFrontRot.RotateVector(FVector::ForwardVector).Y < -0.03);

	TestTrue(TEXT("Side impact lower door fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(10.0, -85.0, 42.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, DoorLowDelta, DoorLowRot));
	TestTrue(TEXT("Side impact upper door fold computed"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(10.0, -85.0, 98.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, DoorHighDelta, DoorHighRot));
	TestTrue(TEXT("Lower door rolls +Z inward (+Y)"), DoorLowRot.RotateVector(FVector::UpVector).Y > 0.02);
	TestTrue(TEXT("Upper door rolls +Z outward (-Y)"), DoorHighRot.RotateVector(FVector::UpVector).Y < -0.02);

	TestFalse(TEXT("Opposite right-side door unaffected by left-side T-bone"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(10.0, 85.0, 70.0), SideImpact, SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, OppositeDoorDelta, OppositeDoorRot));

	// 车门防撞梁 IK 骨、侧围 quarter 骨放行及零高度 Z=0 撞击点兜底验证
	TestTrue(TEXT("door_front_intrusion_beam_ik_01_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("door_front_intrusion_beam_ik_01_l")));
	TestTrue(TEXT("door_rear_intrusion_beam_ik_03_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("door_rear_intrusion_beam_ik_03_l")));
	TestTrue(TEXT("door_front_frame_ik_01_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("door_front_frame_ik_01_l")));
	TestTrue(TEXT("quarter_rear_ik_01_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("quarter_rear_ik_01_l")));
	TestTrue(TEXT("quarter_03_l is deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("quarter_03_l")));
	TestFalse(TEXT("DriverDoorLHand is NOT deformable"),
		FTrafficCrashDeformationSolver::IsDeformableBoneName(TEXT("DriverDoorLHand")));
	TestEqual(TEXT("quarter_03_l classified as Fender"),
		FTrafficCrashDeformationSolver::ClassifySideBodyRegion(TEXT("quarter_03_l")), ESideBodyRegion::Fender);
	TestEqual(TEXT("quarter_rear_ik_01_l classified as Fender"),
		FTrafficCrashDeformationSolver::ClassifySideBodyRegion(TEXT("quarter_rear_ik_01_l")), ESideBodyRegion::Fender);

	FVector LowImpactZDelta = FVector::ZeroVector;
	FRotator LowImpactZRot = FRotator::ZeroRotator;
	TestTrue(TEXT("Zero-height Z=0 side impact falls back to waist height 62 cm and hits door"),
		FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
			ESideBodyRegion::Door, FVector(10.0, -85.0, 70.0), FVector(10.0, -85.0, 0.0), SideImpulse, 135.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, LowImpactZDelta, LowImpactZRot));
	TestTrue(TEXT("Fallback waist-height side dent > 8.0 cm"), LowImpactZDelta.Y > 8.0);

	// 7. 车尾追尾后备箱盖拱起折皱验证
	const FVector RearImpact(-205.0, 0.0, 75.0);
	const FVector RearImpulse(1.0, 0.0, 0.0);
	FVector TrunkLipDelta = FVector::ZeroVector, TrunkMidDelta = FVector::ZeroVector;
	FRotator TrunkLipRot = FRotator::ZeroRotator, TrunkMidRot = FRotator::ZeroRotator;
	TestTrue(TEXT("Rear trunk lip fold computed"),
		FTrafficCrashDeformationSolver::ComputeTrunkFoldDelta(
			FVector(-200.0, 0.0, 88.0), RearImpact, RearImpulse, 140.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, TrunkLipDelta, TrunkLipRot));
	TestTrue(TEXT("Rear trunk mid fold computed"),
		FTrafficCrashDeformationSolver::ComputeTrunkFoldDelta(
			FVector(-158.0, 0.0, 92.0), RearImpact, RearImpulse, 140.0f, 10.0f, 1.0f,
			FVector::ZeroVector, FRotator::ZeroRotator, 15.0f, TrunkMidDelta, TrunkMidRot));
	TestTrue(TEXT("Trunk mid arches upward (+Z > 2 cm) and forward (+X > 0)"),
		TrunkMidDelta.Z > 2.0 && TrunkMidDelta.X > 0.0);
	TestTrue(TEXT("Trunk lip pitches nose up (+Z for +X)"),
		TrunkLipRot.RotateVector(FVector::ForwardVector).Z > 0.03);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimCrashLiveAssetsTest,
	"TrafficSim.Crash.LiveCitySampleAssetIntegrityCheck",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimCrashLiveAssetsTest::RunTest(const FString& Parameters)
{
	UTrafficSimulationConfig* TrafficConfig = LoadObject<UTrafficSimulationConfig>(nullptr, TEXT("/Game/Map/TrafficJam/Zoo/DA_TrafficConfig.DA_TrafficConfig"));
	if (!TestNotNull(TEXT("DA_TrafficConfig loads"), TrafficConfig))
	{
		return false;
	}

	TestEqual(TEXT("DA_TrafficConfig contains 6 CitySample vehicle configs"), TrafficConfig->VehicleTypes.Num(), 6);

	int32 SkeletalWithDeformCount = 0;
	int32 SkeletalWithExteriorCount = 0;
	int32 TotalDetachableParts = 0;

	for (const FMassSpawnedEntityType& Type : TrafficConfig->VehicleTypes)
	{
		UMassEntityConfigAsset* EntityConfig = Cast<UMassEntityConfigAsset>(Type.EntityConfig.LoadSynchronous());
		if (!TestNotNull(FString::Printf(TEXT("EntityConfig %s loads"), *Type.EntityConfig.ToString()), EntityConfig))
		{
			continue;
		}

		const UVehicleKinematicsTrait* KinTrait = Cast<UVehicleKinematicsTrait>(
			EntityConfig->GetConfig().FindTrait(UVehicleKinematicsTrait::StaticClass()));
		if (!TestNotNull(FString::Printf(TEXT("[%s] has UVehicleKinematicsTrait"), *EntityConfig->GetName()), KinTrait))
		{
			continue;
		}

		TestNotNull(FString::Printf(TEXT("[%s] has valid WheelMesh"), *EntityConfig->GetName()), KinTrait->WheelMesh.Get());
		TestEqual(FString::Printf(TEXT("[%s] has 4 WheelMounts"), *EntityConfig->GetName()), KinTrait->WheelMounts.Num(), 4);

		if (KinTrait->WheelMesh)
		{
			const FBox WheelBox = KinTrait->WheelMesh->GetBoundingBox();
			TestTrue(FString::Printf(TEXT("[%s] WheelMesh centered within 1 cm"), *KinTrait->WheelMesh->GetName()),
				WheelBox.IsValid && WheelBox.GetCenter().Size() <= 1.0);
		}

		const FVehicleCrashProfile& Crash = KinTrait->CrashProfile;
		TestTrue(FString::Printf(TEXT("[%s] has DestructibleMesh or FallbackStaticMesh"), *EntityConfig->GetName()),
			IsValid(Crash.DestructibleMesh) || IsValid(Crash.FallbackStaticMesh));
		TestNotNull(FString::Printf(TEXT("[%s] has non-Nanite TransparentGlassMesh"), *EntityConfig->GetName()),
			Crash.TransparentGlassMesh.Get());
		TestTrue(FString::Printf(TEXT("[%s] ChassisBox bottom clearance <= 3.0 cm (no tire sink)"), *EntityConfig->GetName()),
			(Crash.ChassisBoxCenterOffset.Z - Crash.ChassisBoxExtent.Z) <= 3.0);

		if (IsValid(Crash.DestructibleMesh))
		{
			int32 DeformBones = 0;
			const FReferenceSkeleton& RefSkel = Crash.DestructibleMesh->GetRefSkeleton();
			for (int32 i = 0; i < RefSkel.GetNum(); ++i)
			{
				if (FTrafficCrashDeformationSolver::IsDeformableBoneName(RefSkel.GetBoneName(i)))
				{
					++DeformBones;
				}
			}
			if (DeformBones >= 10)
			{
				++SkeletalWithDeformCount;
			}
			if (EntityConfig->GetName().Contains(TEXT("vehBus_vehicle10")))
			{
				TestTrue(TEXT("[vehBus_vehicle10] uses valid SKM_Proxy skeletal mesh (bones > 0)"),
					Crash.DestructibleMesh->GetName().Contains(TEXT("Proxy")) && RefSkel.GetNum() > 0);
			}
		}
		if (IsValid(Crash.ExteriorDestructibleMesh))
		{
			++SkeletalWithExteriorCount;
		}

		TotalDetachableParts += Crash.DetachableParts.Num();
		for (const FVehicleDetachablePartSpec& Part : Crash.DetachableParts)
		{
			TestNotNull(FString::Printf(TEXT("[%s] Part [%s] mesh loads"), *EntityConfig->GetName(), *Part.PartName.ToString()), Part.PartMesh.Get());
		}

		const UMassVisualizationTrait* VisTrait = Cast<UMassVisualizationTrait>(
			EntityConfig->GetConfig().FindTrait(UMassVisualizationTrait::StaticClass()));
		if (TestNotNull(FString::Printf(TEXT("[%s] has UMassVisualizationTrait"), *EntityConfig->GetName()), VisTrait))
		{
			TestTrue(FString::Printf(TEXT("[%s] LODParams.FilterTag is FMassCrowdTag"), *EntityConfig->GetName()),
				VisTrait->LODParams.FilterTag == FMassCrowdTag::StaticStruct());
			TestEqual(FString::Printf(TEXT("[%s] has 3 LOD/Glass mesh layers (Body + Combined + TransGlass)"), *EntityConfig->GetName()),
				VisTrait->StaticMeshInstanceDesc.Meshes.Num(), 3);
			if (VisTrait->StaticMeshInstanceDesc.Meshes.Num() >= 3)
			{
				const FMassStaticMeshInstanceVisualizationMeshDesc& GlassLayer = VisTrait->StaticMeshInstanceDesc.Meshes[2];
				TestNotNull(FString::Printf(TEXT("[%s] Layer[2] TransparentGlass mesh valid"), *EntityConfig->GetName()), GlassLayer.Mesh.Get());
				TestTrue(FString::Printf(TEXT("[%s] Layer[2] is Trans mesh covering [0,4) without shadows"), *EntityConfig->GetName()),
					GlassLayer.Mesh
					&& GlassLayer.Mesh->GetName().Contains(TEXT("Trans"))
					&& GlassLayer.MinLODSignificance <= 0.0f
					&& GlassLayer.MaxLODSignificance >= 4.0f
					&& !GlassLayer.bCastShadows);
			}
			if (UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false))
			{
				const FMassEntityTemplate& Template = EntityConfig->GetOrCreateEntityTemplate(*TestWorld);
				TestTrue(FString::Printf(TEXT("[%s] EntityTemplate valid and contains FMassCrowdTag"), *EntityConfig->GetName()),
					Template.IsValid() && Template.GetCompositionDescriptor().Tags.Contains<FMassCrowdTag>());
				TestWorld->DestroyWorld(false);
			}
		}
	}

	TestTrue(TEXT("At least 5 CitySample vehicles provide >= 10 deformable crumple bones"), SkeletalWithDeformCount >= 5);
	TestTrue(TEXT("At least 5 CitySample vehicles provide painted ExteriorDestructibleMesh"), SkeletalWithExteriorCount >= 5);
	TestTrue(TEXT("Migrated CitySample fleet exposes detachable body/wheel parts"), TotalDetachableParts >= 24);

	// 核验共享撞击视觉与音效资产可读
	UNiagaraSystem* SmokeSys = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Game/Effect/Niagara/Pyro/NS_CarHood_Smoke.NS_CarHood_Smoke"));
	TestNotNull(TEXT("NS_CarHood_Smoke loads cleanly"), SmokeSys);

	USoundWave* ImpactSound = LoadObject<USoundWave>(nullptr, TEXT("/Game/Audio/SoundWaves/Vehicle/Impacts/VehToVeh/Metal_Body/sfx_Veh_Impact_Body_nl_01.sfx_Veh_Impact_Body_nl_01"));
	TestNotNull(TEXT("CitySample VehToVeh impact SoundWave loads cleanly"), ImpactSound);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimCrashRuntimeSpawnTest,
	"TrafficSim.Crash.ActorSpawnAndDeformRuntime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimCrashRuntimeSpawnTest::RunTest(const FString& Parameters)
{
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
	if (!TestNotNull(TEXT("Transient test world created"), TestWorld))
	{
		return false;
	}

	UTrafficCollisionCrashSubsystem* CrashSub = TestWorld->GetSubsystem<UTrafficCollisionCrashSubsystem>();
	if (!TestNotNull(TEXT("UTrafficCollisionCrashSubsystem exists"), CrashSub))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	// 加载真实 vehCar_vehicle02 可形变骨骼网格与独立车门验证运行时变形与脱件
	// 加载真实 vehCar_vehicle02 内车架 + 带车漆外壳 + 独立车门 + 透明玻璃验证运行时变形与脱件
	USkeletalMesh* DestrSkel = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle02/Mesh/SKM_Destructible_vehCar_vehicle02.SKM_Destructible_vehCar_vehicle02"));
	USkeletalMesh* ExtSkel = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle02/Mesh/SKM_Exterior_vehCar_vehicle02.SKM_Exterior_vehCar_vehicle02"));
	UStaticMesh* DoorFL = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle02/Mesh/SM_Door_Front_L_vehCar_vehicle02.SM_Door_Front_L_vehCar_vehicle02"));
	UStaticMesh* TransGlass = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle02/Mesh/Transparent/SM_All_Trans_vehCar_vehicle02.SM_All_Trans_vehCar_vehicle02"));
	TestNotNull(TEXT("SKM_Destructible_vehCar_vehicle02 loads"), DestrSkel);
	TestNotNull(TEXT("SKM_Exterior_vehCar_vehicle02 loads"), ExtSkel);
	TestNotNull(TEXT("SM_Door_Front_L_vehCar_vehicle02 loads"), DoorFL);
	TestNotNull(TEXT("SM_All_Trans_vehCar_vehicle02 loads"), TransGlass);

	// 场景 A：标准配置 + 15 km/h 低速剐蹭 -> 轻微形变、0 零件脱落、无垂直离地抬飞、显示外壳与玻璃层
	FTrafficCrashSeverityConfig StandardCfg;
	StandardCfg.SeverityPreset = ETrafficCrashSeverityPreset::Standard;
	CrashSub->SetCrashSeverityConfig(StandardCfg);

	FTrafficCrashSpawnRequest LowSpeedReq;
	LowSpeedReq.EntityHandle.Index = 41;
	LowSpeedReq.EntityHandle.SerialNumber = 1;
	LowSpeedReq.VehicleId = TEXT("CS_LowSpeed");
	LowSpeedReq.WorldTransform = FTransform(FRotator::ZeroRotator, FVector(0.0, 0.0, 0.0));
	LowSpeedReq.PreImpactVelocityCmPerSec = FVector(416.7, 0.0, 0.0); // 15 km/h
	LowSpeedReq.ImpactPointWorld = FVector(65.0, -75.0, 65.0);
	LowSpeedReq.ImpactImpulseDirWorld = FVector(-0.4, 0.9, 0.0).GetSafeNormal();
	LowSpeedReq.RelativeImpactSpeedCmPerSec = 416.7f; // 15 km/h
	LowSpeedReq.CrashProfile.DestructibleMesh = DestrSkel;
	LowSpeedReq.CrashProfile.ExteriorDestructibleMesh = ExtSkel;
	LowSpeedReq.CrashProfile.TransparentGlassMesh = TransGlass;
	LowSpeedReq.CrashProfile.ChassisBoxExtent = FVector(215.0, 92.0, 44.0);
	LowSpeedReq.CrashProfile.ChassisBoxCenterOffset = FVector(0.0, 0.0, 56.0);
	LowSpeedReq.CrashProfile.MassKg = 1550.0f;
	if (DoorFL)
	{
		FVehicleDetachablePartSpec Part;
		Part.PartName = TEXT("DoorFL");
		Part.PartMesh = DoorFL;
		Part.LocalOffset = FVector(65.0, -75.0, 65.0);
		Part.HideBoneName = TEXT("door_front_anim_l");
		Part.TriggerRadiusCm = 180.0f;
		Part.MinImpulseSpeedCmPerSec = 250.0f;
		LowSpeedReq.CrashProfile.DetachableParts.Add(Part);
	}

	ATrafficCrashVehicleActor* LowSpeedCrash = CrashSub->SpawnCrashVehicle(LowSpeedReq);
	if (TestNotNull(TEXT("Low-speed crash actor spawned"), LowSpeedCrash))
	{
		TestEqual(TEXT("Low speed (15 km/h) detaches 0 doors under Standard preset"), LowSpeedCrash->GetDetachedPartCount(), 0);
		TestTrue(TEXT("Low speed (15 km/h) causes gentle denting"), LowSpeedCrash->GetDeformedBoneCount() >= 1);
		TestTrue(TEXT("No vertical lift impulse on Standard preset"),
			FMath::IsNearlyZero(static_cast<float>(LowSpeedCrash->GetRootChassisBox()->GetPhysicsLinearVelocity().Z), 1.0f));
		if (LowSpeedCrash->GetExteriorDeformableMesh())
		{
			TestTrue(TEXT("vehCar_vehicle02 crash actor enables painted ExteriorDeformableMesh"),
				LowSpeedCrash->GetExteriorDeformableMesh()->IsVisible());
		}
		if (LowSpeedCrash->GetTransparentGlassComponent())
		{
			TestTrue(TEXT("vehCar_vehicle02 crash actor enables TransparentGlassComp overlay"),
				LowSpeedCrash->GetTransparentGlassComponent()->IsVisible());
		}
	}

	// 场景 B：重度预设 + 75 km/h 高速侧撞 -> 显著凹陷并触发车门脱落与碎玻璃
	FTrafficCrashSeverityConfig HeavyCfg;
	HeavyCfg.SeverityPreset = ETrafficCrashSeverityPreset::Heavy;
	CrashSub->SetCrashSeverityConfig(HeavyCfg);

	FTrafficCrashSpawnRequest Req;
	Req.EntityHandle.Index = 42;
	Req.EntityHandle.SerialNumber = 1;
	Req.VehicleId = TEXT("CS_TestCar");
	Req.WorldTransform = FTransform(FRotator::ZeroRotator, FVector(1200.0, 0.0, 0.0));
	Req.PreImpactVelocityCmPerSec = FVector(2083.0, 0.0, 0.0); // 75 km/h
	Req.ImpactPointWorld = FVector(1265.0, -75.0, 65.0);
	Req.ImpactImpulseDirWorld = FVector(-0.4, 0.9, 0.1).GetSafeNormal();
	Req.RelativeImpactSpeedCmPerSec = 2083.0f; // 75 km/h
	Req.CrashProfile.DestructibleMesh = DestrSkel;
	Req.CrashProfile.ExteriorDestructibleMesh = ExtSkel;
	Req.CrashProfile.TransparentGlassMesh = TransGlass;
	Req.CrashProfile.ChassisBoxExtent = FVector(215.0, 92.0, 44.0);
	Req.CrashProfile.ChassisBoxCenterOffset = FVector(0.0, 0.0, 56.0);
	Req.CrashProfile.MassKg = 1550.0f;

	if (DoorFL)
	{
		FVehicleDetachablePartSpec Part;
		Part.PartName = TEXT("DoorFL");
		Part.PartMesh = DoorFL;
		Part.LocalOffset = FVector(65.0, -75.0, 65.0);
		Part.HideBoneName = TEXT("door_front_anim_l");
		Part.TriggerRadiusCm = 180.0f;
		Part.MinImpulseSpeedCmPerSec = 250.0f;
		Req.CrashProfile.DetachableParts.Add(Part);
	}

	ATrafficCrashVehicleActor* CrashActor = CrashSub->SpawnCrashVehicle(Req);
	if (TestNotNull(TEXT("ATrafficCrashVehicleActor spawned"), CrashActor))
	{
		TestEqual(TEXT("Active crash actor count == 2"), CrashSub->GetActiveCrashActorCount(), 2);
		TestTrue(TEXT("RootChaosBox simulates physics"), CrashActor->GetRootChassisBox()->IsSimulatingPhysics());
		TestTrue(TEXT("Deformable bones detected (>= 10)"), CrashActor->GetTotalDeformableBoneCount() >= 10);
		TestTrue(TEXT("At least 1 bone plastically deformed after impact"), CrashActor->GetDeformedBoneCount() >= 1);
		if (DoorFL)
		{
			TestEqual(TEXT("Front left door detached on 75 km/h Heavy impact"), CrashActor->GetDetachedPartCount(), 1);
		}
		TestTrue(TEXT("Fallback glass shards and detached part registered"), CrashSub->GetActiveDebrisActorCount() >= 1);

		// 幂等验证：同 EntityHandle 不应重复 Spawn
		ATrafficCrashVehicleActor* Duplicate = CrashSub->SpawnCrashVehicle(Req);
		TestNull(TEXT("Duplicate SpawnCrashVehicle for same EntityHandle is ignored"), Duplicate);
		TestEqual(TEXT("Active crash actor count remains 2"), CrashSub->GetActiveCrashActorCount(), 2);
	}

	// 场景 C：vehCar_vehicle03 自身 SKM_Destructible 含 veh_window 槽时仍强制显示完整侧窗 TransparentGlassComp，且隐藏骨架重复玻璃段
	USkeletalMesh* DestrSkel03 = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle03/Mesh/SKM_Destructible_vehCar_vehicle03.SKM_Destructible_vehCar_vehicle03"));
	USkeletalMesh* ExtSkel03 = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle03/Mesh/SKM_Exterior_vehCar_vehicle03.SKM_Exterior_vehCar_vehicle03"));
	UStaticMesh* TransGlass03 = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Vehicle/vehCar_vehicle03/Mesh/Transparent/SM_All_Trans_vehCar_vehicle03.SM_All_Trans_vehCar_vehicle03"));
	if (TestNotNull(TEXT("SKM_Destructible_vehCar_vehicle03 loads"), DestrSkel03)
		&& TestNotNull(TEXT("SKM_Exterior_vehCar_vehicle03 loads"), ExtSkel03)
		&& TestNotNull(TEXT("SM_All_Trans_vehCar_vehicle03 loads"), TransGlass03))
	{
		FTrafficCrashSpawnRequest Req03;
		Req03.EntityHandle.Index = 43;
		Req03.EntityHandle.SerialNumber = 1;
		Req03.VehicleId = TEXT("CS_Veh03Glass");
		Req03.WorldTransform = FTransform(FRotator::ZeroRotator, FVector(2400.0, 0.0, 0.0));
		Req03.PreImpactVelocityCmPerSec = FVector(650.0, 0.0, 0.0);
		Req03.ImpactPointWorld = FVector(2410.0, -85.0, 70.0);
		Req03.ImpactImpulseDirWorld = FVector(0.0, 1.0, 0.0);
		Req03.RelativeImpactSpeedCmPerSec = 650.0f;
		Req03.CrashProfile.DestructibleMesh = DestrSkel03;
		Req03.CrashProfile.ExteriorDestructibleMesh = ExtSkel03;
		Req03.CrashProfile.TransparentGlassMesh = TransGlass03;
		Req03.CrashProfile.ChassisBoxExtent = FVector(215.0, 92.0, 44.0);
		Req03.CrashProfile.ChassisBoxCenterOffset = FVector(0.0, 0.0, 45.0);
		Req03.CrashProfile.MassKg = 1550.0f;

		ATrafficCrashVehicleActor* Crash03 = CrashSub->SpawnCrashVehicle(Req03);
		if (TestNotNull(TEXT("vehCar_vehicle03 crash actor spawned"), Crash03))
		{
			TestTrue(TEXT("vehCar_vehicle03 TransparentGlassComp remains visible for full side windows"),
				Crash03->GetTransparentGlassComponent() && Crash03->GetTransparentGlassComponent()->IsVisible());

			const TArray<FSkeletalMaterial>& ExtMats03 = ExtSkel03->GetMaterials();
			for (int32 MatIdx = 0; MatIdx < ExtMats03.Num(); ++MatIdx)
			{
				const FString SlotLower = ExtMats03[MatIdx].MaterialSlotName.ToString().ToLower();
				if (SlotLower.Contains(TEXT("window")) || SlotLower.Contains(TEXT("windshield")))
				{
					TestFalse(FString::Printf(TEXT("vehCar_vehicle03 Exterior glass slot [%s] hidden to avoid double dark draw"),
						*ExtMats03[MatIdx].MaterialSlotName.ToString()),
						Crash03->GetExteriorDeformableMesh()->IsMaterialSectionShown(MatIdx, 0));
				}
			}
			const TArray<FSkeletalMaterial>& DestrMats03 = DestrSkel03->GetMaterials();
			for (int32 MatIdx = 0; MatIdx < DestrMats03.Num(); ++MatIdx)
			{
				const FString SlotLower = DestrMats03[MatIdx].MaterialSlotName.ToString().ToLower();
				if (SlotLower.Contains(TEXT("window")) || SlotLower.Contains(TEXT("windshield")))
				{
					TestFalse(FString::Printf(TEXT("vehCar_vehicle03 Destructible glass slot [%s] hidden"),
						*DestrMats03[MatIdx].MaterialSlotName.ToString()),
						Crash03->GetDeformableMesh()->IsMaterialSectionShown(MatIdx, 0));
				}
			}
		}
	}

	// 场景 D：真实 vehVan_vehicle01 在 30 km/h (833 cm/s) Standard 左侧 T-Bone 撞击下，侧门与防撞梁须产生 >= 8 cm 真实内凹
	USkeletalMesh* DestrSkelVan = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehVan_vehicle01/Mesh/SKM_Destructible_vehVan_vehicle01.SKM_Destructible_vehVan_vehicle01"));
	USkeletalMesh* ExtSkelVan = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Vehicle/vehVan_vehicle01/Mesh/SKM_Exterior_vehVan_vehicle01.SKM_Exterior_vehVan_vehicle01"));
	UStaticMesh* TransGlassVan = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Vehicle/vehVan_vehicle01/Mesh/Transparent/SM_All_Trans_vehVan_vehicle01.SM_All_Trans_vehVan_vehicle01"));
	if (TestNotNull(TEXT("SKM_Destructible_vehVan_vehicle01 loads"), DestrSkelVan)
		&& TestNotNull(TEXT("SKM_Exterior_vehVan_vehicle01 loads"), ExtSkelVan)
		&& TestNotNull(TEXT("SM_All_Trans_vehVan_vehicle01 loads"), TransGlassVan))
	{
		CrashSub->SetCrashSeverityConfig(StandardCfg);

		FTrafficCrashSpawnRequest ReqVan;
		ReqVan.EntityHandle.Index = 44;
		ReqVan.EntityHandle.SerialNumber = 1;
		ReqVan.VehicleId = TEXT("CS_VanTBone");
		ReqVan.WorldTransform = FTransform(FRotator::ZeroRotator, FVector(3600.0, 0.0, 0.0));
		ReqVan.PreImpactVelocityCmPerSec = FVector(833.0, 0.0, 0.0); // 30 km/h
		ReqVan.ImpactPointWorld = FVector(3610.0, -108.0, 62.0);
		ReqVan.ImpactImpulseDirWorld = FVector(0.0, 1.0, 0.0);
		ReqVan.RelativeImpactSpeedCmPerSec = 833.0f;
		ReqVan.CrashProfile.DestructibleMesh = DestrSkelVan;
		ReqVan.CrashProfile.ExteriorDestructibleMesh = ExtSkelVan;
		ReqVan.CrashProfile.TransparentGlassMesh = TransGlassVan;
		ReqVan.CrashProfile.ChassisBoxExtent = FVector(230.0, 104.0, 46.0);
		ReqVan.CrashProfile.ChassisBoxCenterOffset = FVector(0.0, 0.0, 47.0);
		ReqVan.CrashProfile.MassKg = 2100.0f;

		ATrafficCrashVehicleActor* CrashVan = CrashSub->SpawnCrashVehicle(ReqVan);
		if (TestNotNull(TEXT("vehVan_vehicle01 T-bone crash actor spawned"), CrashVan))
		{
			UPoseableMeshComponent* ExtMeshComp = CrashVan->GetExteriorDeformableMesh();
			if (TestNotNull(TEXT("vehVan ExteriorDeformableMesh valid"), ExtMeshComp))
			{
				const FReferenceSkeleton& RefSkelVan = ExtSkelVan->GetRefSkeleton();
				const TArray<FTransform>& LocalRefPoses = RefSkelVan.GetRefBonePose();
				TArray<FTransform> CompRefPoses;
				CompRefPoses.SetNum(RefSkelVan.GetNum());

				int32 InwardDeformedDoorBones = 0;
				double MaxDoorInwardCm = 0.0;
				FName BestDoorBone = NAME_None;
				FVector BestBoneRefPos = FVector::ZeroVector;
				for (int32 i = 0; i < RefSkelVan.GetNum(); ++i)
				{
					const int32 ParentIdx = RefSkelVan.GetParentIndex(i);
					CompRefPoses[i] = (ParentIdx >= 0 && CompRefPoses.IsValidIndex(ParentIdx))
						? (LocalRefPoses[i] * CompRefPoses[ParentIdx])
						: LocalRefPoses[i];

					const FName BoneName = RefSkelVan.GetBoneName(i);
					const FString Lower = BoneName.ToString().ToLower();
					if (Lower.Contains(TEXT("door")) && FTrafficCrashDeformationSolver::IsDeformableBoneName(BoneName))
					{
						const FTransform CurCS = ExtMeshComp->GetBoneTransformByName(BoneName, EBoneSpaces::ComponentSpace);
						const double DeltaY = CurCS.GetLocation().Y - CompRefPoses[i].GetLocation().Y;
						if (DeltaY > 1.0)
						{
							++InwardDeformedDoorBones;
							if (DeltaY > MaxDoorInwardCm)
							{
								MaxDoorInwardCm = DeltaY;
								BestDoorBone = BoneName;
								BestBoneRefPos = CompRefPoses[i].GetLocation();
							}
						}
					}
				}

				AddInfo(FString::Printf(TEXT("Scenario D vehVan peak door dent: Bone=%s Ref=(%.1f, %.1f, %.1f) DeltaY=%.2f cm (Count=%d)"),
					*BestDoorBone.ToString(), BestBoneRefPos.X, BestBoneRefPos.Y, BestBoneRefPos.Z, MaxDoorInwardCm, InwardDeformedDoorBones));

				TestTrue(FString::Printf(TEXT("vehVan 30 km/h left T-bone caves >= 4 door bones inward (actual=%d)"), InwardDeformedDoorBones),
					InwardDeformedDoorBones >= 4);
				TestTrue(FString::Printf(TEXT("vehVan 30 km/h left T-bone max inward door dent >= 8.0 cm (actual=%.2f)"), MaxDoorInwardCm),
					MaxDoorInwardCm >= 8.0);
			}
		}
	}

	CrashSub->ClearAllCrashActors();
	TestEqual(TEXT("ClearAllCrashActors clears all crash actors"), CrashSub->GetActiveCrashActorCount(), 0);
	TestEqual(TEXT("ClearAllCrashActors clears all debris actors"), CrashSub->GetActiveDebrisActorCount(), 0);

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimWaistHullSATAndSwitchTest,
	"TrafficSim.Crash.WaistHullSATAndDualLayerSwitch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimWaistHullSATAndSwitchTest::RunTest(const FString& Parameters)
{
	// 1. 合成皮卡顶点：车身 X ∈ [-300, +255]（非对称前后悬）、翼子板宽 Y ∈ [-96, +96]、高位后视镜 Y = ±124 @ Z = 132 + 车头圆角收窄
	TArray<FVector> SyntheticTruckVerts;
	for (int32 ix = 0; ix <= 20; ++ix)
	{
		const double T = static_cast<double>(ix) / 20.0;
		const double X = FMath::Lerp(-300.0, 255.0, T);
		// 前后保险杠收窄圆角
		double LocalHalfW = 96.0;
		if (X > 220.0) LocalHalfW = FMath::Lerp(96.0, 74.0, (X - 220.0) / 35.0);
		else if (X < -270.0) LocalHalfW = FMath::Lerp(96.0, 80.0, (-270.0 - X) / 30.0);
		for (int32 iz = 0; iz <= 6; ++iz)
		{
			const double Z = FMath::Lerp(0.0, 190.0, static_cast<double>(iz) / 6.0);
			SyntheticTruckVerts.Add(FVector(X, -LocalHalfW, Z));
			SyntheticTruckVerts.Add(FVector(X, +LocalHalfW, Z));
		}
	}
	// 注入高位外伸后视镜耳片 (Z=132, Y=±124) 与 2 个低位踏板离群点 (Z=65, Y=±122)
	SyntheticTruckVerts.Add(FVector(60.0, -124.0, 132.0));
	SyntheticTruckVerts.Add(FVector(60.0, +124.0, 132.0));
	SyntheticTruckVerts.Add(FVector(20.0, -122.0, 65.0));
	SyntheticTruckVerts.Add(FVector(20.0, +122.0, 65.0));

	TArray<FVector2D> TruckHull;
	float TruckRadius = 0.0f;
	if (!TestTrue(TEXT("BuildWaistSliceConvexHull2D 成功提取皮卡腰线 2D 凸包"),
		FIntersectionConflictSolver::BuildWaistSliceConvexHull2D(SyntheticTruckVerts, TruckHull, TruckRadius, 8, 2.5f)))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("简化后凸包顶点数应在 [4, 8] 内 (actual=%d)"), TruckHull.Num()),
		TruckHull.Num() >= 4 && TruckHull.Num() <= 8);

	double HullMaxX = -DBL_MAX, HullMinX = DBL_MAX, HullMaxAbsY = 0.0;
	for (const FVector2D& P : TruckHull)
	{
		HullMaxX = FMath::Max(HullMaxX, P.X);
		HullMinX = FMath::Min(HullMinX, P.X);
		HullMaxAbsY = FMath::Max(HullMaxAbsY, FMath::Abs(P.Y));
	}
	TestTrue(FString::Printf(TEXT("非对称前悬不得被 SymmetricSpanX 虚胀出车头 (HullMaxX=%.1f <= 255)"), HullMaxX),
		HullMaxX <= 255.0 && HullMaxX >= 235.0);
	TestTrue(FString::Printf(TEXT("腰线切片与离群剔除必须去掉 Y=±124 后视镜虚宽 (HullMaxAbsY=%.1f <= 100)"), HullMaxAbsY),
		HullMaxAbsY <= 100.0 && HullMaxAbsY >= 85.0);

	// 2. 复现用户截图场景：两辆皮卡呈 55° 斜角靠近，真实保险杠尚余 ~25cm 空隙
	// 旧版对称大矩形 OBB (600x240, -10cm) 会在此位置误判碰撞，而腰线 8 顶点凸包必须判为未碰！
	const FVector PosA(0.0, 0.0, 0.0);
	const FVector DirA(1.0, 0.0, 0.0);
	const FVector DirB = FRotator(0.0, 125.0, 0.0).Vector(); // 斜向左上方迎面而来
	const FVector PosB(445.0, 195.0, 0.0);

	const bool bLegacyOBBFalseHit = FIntersectionConflictSolver::Check2DOBBOverlap(
		PosA, DirA, 300.0f, 120.0f,
		PosB, DirB, 300.0f, 120.0f, -10.0f);
	TestTrue(TEXT("对照组：旧版对称含后视镜 600x240 OBB 在该斜角空隙处确会误判碰撞"), bLegacyOBBFalseHit);

	FVehicleCollisionHit2D NearMissHit;
	const bool bHullNearMiss = FIntersectionConflictSolver::Check2DConvexHullSweptTOI(
		PosA, DirA, PosA, DirA, TruckHull, TruckRadius,
		PosB, DirB, PosB, DirB, TruckHull, TruckRadius, NearMissHit);
	TestFalse(TEXT("升级后：腰线 8 顶点凸包在存在真实保险杠空隙时绝不误判隔空碰撞"), bHullNearMiss);

	// 3. 当两车继续相向行驶 80cm 真实发生接触时，连续扫掠 TOI 必须精确捕捉首次接触瞬间与表面接触点
	const FVector CurPosA = PosA + DirA * 80.0;
	const FVector CurPosB = PosB + DirB * 80.0;
	FVehicleCollisionHit2D RealHit;
	const bool bHullRealHit = FIntersectionConflictSolver::Check2DConvexHullSweptTOI(
		PosA, DirA, CurPosA, DirA, TruckHull, TruckRadius,
		PosB, DirB, CurPosB, DirB, TruckHull, TruckRadius, RealHit);
	TestTrue(TEXT("真实接触发生时 Check2DConvexHullSweptTOI 必须精准命中"), bHullRealHit);
	TestTrue(FString::Printf(TEXT("TOI 应严格落在 (0.05, 0.95) 区间精确定位首触瞬间 (actual=%.3f)"), RealHit.TimeOfImpact),
		RealHit.TimeOfImpact > 0.05f && RealHit.TimeOfImpact < 0.95f);

	// 4. 高速 / 4x 倍速防穿透测试：A 单帧横穿静止车辆 B（单帧位移 600cm），仍必须捕捉到撞击且 TOI < 0.6
	FVehicleCollisionHit2D FastHit;
	const bool bAntiTunnel = FIntersectionConflictSolver::Check2DConvexHullSweptTOI(
		FVector(-450.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0),
		FVector(+450.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0), TruckHull, TruckRadius,
		FVector(0.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0),
		FVector(0.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0), TruckHull, TruckRadius, FastHit);
	TestTrue(TEXT("4x 高速单帧横穿防穿透扫掠必须成功拦截"), bAntiTunnel);
	TestTrue(FString::Printf(TEXT("高速横穿 TOI 应在首次入车前 (actual=%.3f < 0.5)"), FastHit.TimeOfImpact),
		FastHit.TimeOfImpact > 0.0f && FastHit.TimeOfImpact < 0.5f);

	// 5. 校验 6 款 CitySample 车型 DA 均已离线烘焙腰线 2D 凸包且宽度严格小于含后视镜整车包围盒宽
	const TCHAR* CitySampleDAs[] = {
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehCar_vehicle02.DA_MassTraffic_CS_vehCar_vehicle02"),
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehCar_vehicle03.DA_MassTraffic_CS_vehCar_vehicle03"),
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehCar_vehicle05.DA_MassTraffic_CS_vehCar_vehicle05"),
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehVan_vehicle01.DA_MassTraffic_CS_vehVan_vehicle01"),
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehTruck_vehicle04.DA_MassTraffic_CS_vehTruck_vehicle04"),
		TEXT("/Game/TrafficSim/Vehicles/DA_MassTraffic_CS_vehBus_vehicle10.DA_MassTraffic_CS_vehBus_vehicle10")
	};
	for (const TCHAR* DAPath : CitySampleDAs)
	{
		UMassEntityConfigAsset* VehDA = LoadObject<UMassEntityConfigAsset>(nullptr, DAPath);
		if (!TestNotNull(FString::Printf(TEXT("加载车型 DA: %s"), DAPath), VehDA))
		{
			continue;
		}
		const UVehicleKinematicsTrait* KinTrait = Cast<UVehicleKinematicsTrait>(
			VehDA->GetConfig().FindTrait(UVehicleKinematicsTrait::StaticClass()));
		if (TestNotNull(FString::Printf(TEXT("[%s] 含有 UVehicleKinematicsTrait"), *VehDA->GetName()), KinTrait))
		{
			TestTrue(FString::Printf(TEXT("[%s] 已烘焙 4~10 顶点腰线 2D 凸包 (actual=%d)"), *VehDA->GetName(), KinTrait->CollisionHull2D.Num()),
				KinTrait->CollisionHull2D.Num() >= 4 && KinTrait->CollisionHull2D.Num() <= 10);
			TestTrue(FString::Printf(TEXT("[%s] 外接圆半径有效 (actual=%.1f)"), *VehDA->GetName(), KinTrait->CollisionBoundingRadiusCm),
				KinTrait->CollisionBoundingRadiusCm > 150.0f);
			if (const UStaticMesh* CombinedSM = KinTrait->CrashProfile.FallbackStaticMesh.Get())
			{
				const double RawWidthY = CombinedSM->GetBoundingBox().GetSize().Y;
				double MinY = DBL_MAX, MaxY = -DBL_MAX;
				for (const FVector2D& P : KinTrait->CollisionHull2D)
				{
					MinY = FMath::Min(MinY, P.Y);
					MaxY = FMath::Max(MaxY, P.Y);
				}
				const double HullWidthY = MaxY - MinY;
				TestTrue(FString::Printf(TEXT("[%s] 腰线凸包宽 %.1f cm 必须严格小于含后视镜整车宽 %.1f cm"),
					*VehDA->GetName(), HullWidthY, RawWidthY),
					HullWidthY > 120.0 && HullWidthY < RawWidthY - 4.0);
			}
		}
	}

	// 6. 校验双层开关配置解析：近景相机距离门控在预设解析中完整保留
	FTrafficCrashSeverityConfig Cfg;
	Cfg.SeverityPreset = ETrafficCrashSeverityPreset::Standard;
	Cfg.bGateCrashPhysicsByCameraDistance = true;
	Cfg.CrashPhysicsMaxCameraDistanceCm = 5200.0f;
	const FTrafficCrashSeverityConfig Resolved = FTrafficCrashSeverityConfig::ResolvePreset(Cfg);
	TestTrue(TEXT("ResolvePreset 保留近景物理距离门控开关"), Resolved.bGateCrashPhysicsByCameraDistance);
	TestEqual(TEXT("ResolvePreset 保留近景物理最大相机距离"), Resolved.CrashPhysicsMaxCameraDistanceCm, 5200.0f);

	// 7. 校验逻辑碰撞检测模式 Off 早退行为（零碰撞触发）
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (TestNotNull(TEXT("创建双层开关验证世界"), TestWorld))
	{
		AZoneGraphData* ZGData = TestWorld->SpawnActor<AZoneGraphData>();
		UTrafficSimSubsystem* Traffic = TestWorld->GetSubsystem<UTrafficSimSubsystem>();
		UTrafficLightSubsystem* Lights = TestWorld->GetSubsystem<UTrafficLightSubsystem>();
		UMassEntitySubsystem* Entities = TestWorld->GetSubsystem<UMassEntitySubsystem>();
		if (ZGData && Traffic && Lights && Entities)
		{
			FZoneGraphStorage& Storage = ZGData->GetStorageMutable();
			FZoneData& Zone0 = Storage.Zones.AddDefaulted_GetRef();
			Zone0.LanesBegin = 0;
			Zone0.LanesEnd = 2;
			auto AddLane = [&Storage](const FVector& A, const FVector& B, int32 StartEntry, int32 EndEntry)
			{
				FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
				Lane.ZoneIndex = 0;
				Lane.Width = 350.0f;
				Lane.StartEntryId = static_cast<uint16>(StartEntry);
				Lane.EndEntryId = static_cast<uint16>(EndEntry);
				Lane.TurnType = FZoneLaneSlotType::Straight;
				Lane.PointsBegin = Storage.LanePoints.Num();
				Storage.LanePoints.Add(A);
				Storage.LanePoints.Add(B);
				Lane.PointsEnd = Storage.LanePoints.Num();
				const FVector Dir = (B - A).GetSafeNormal();
				Storage.LaneTangentVectors.Add(Dir);
				Storage.LaneTangentVectors.Add(Dir);
				Storage.LaneUpVectors.Add(FVector::UpVector);
				Storage.LaneUpVectors.Add(FVector::UpVector);
				Storage.LanePointProgressions.Add(0.0f);
				Storage.LanePointProgressions.Add(static_cast<float>(FVector::Dist(A, B)));
			};
			AddLane(FVector(-1000.0, 0.0, 0.0), FVector(1000.0, 0.0, 0.0), 0, 2);
			AddLane(FVector(0.0, -1000.0, 0.0), FVector(0.0, 1000.0, 0.0), 1, 3);
			FZoneShapeSnapshot& PolySnap = ZGData->GetShapeSnapshotsMutable().AddDefaulted_GetRef();
			PolySnap.ShapeType = FZoneShapeType::Polygon;
			PolySnap.ZoneIndex = 0;

			Traffic->ZoneGraphData = ZGData;
			Traffic->ZoneGraphStorage = &ZGData->GetStorage();
			Traffic->World = TestWorld;
			Traffic->InitializeLaneToEntitiesMap();
			Traffic->RebuildIntersectionConflictTable();

			UMassEntityConfigAsset* VehAsset = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
			UMassAssortedFragmentsTrait* Trait = NewObject<UMassAssortedFragmentsTrait>(VehAsset);
			const FArrayProperty* Prop = FindFProperty<FArrayProperty>(UMassAssortedFragmentsTrait::StaticClass(), TEXT("Fragments"));
			TArray<FInstancedStruct>* Fragments = Prop->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(Trait);
			Fragments->Add(FInstancedStruct::Make<FTransformFragment>());
			Fragments->Add(FInstancedStruct::Make<FMassVehicleMovementFragment>());
			VehAsset->GetMutableConfig().AddTrait(*Trait);

			UTrafficSimulationConfig* OffCfg = NewObject<UTrafficSimulationConfig>(GetTransientPackage());
			FMassSpawnedEntityType TypeEntry;
			TypeEntry.EntityConfig = VehAsset;
			TypeEntry.Proportion = 1.0f;
			OffCfg->VehicleTypes.Add(TypeEntry);
			OffCfg->bAutoCalibrateVehicleLengthFromMeshBounds = false;
			OffCfg->bEnableIntersectionCollisionDetection = true;
			OffCfg->CollisionDetectionMode = ETrafficCollisionDetectionMode::Off;

			FString InitErr;
			if (TestTrue(TEXT("Off 模式初始化仿真成功"), Traffic->InitializeSimulationRuntime(OffCfg, InitErr)))
			{
				TestEqual(TEXT("有效模式解析为 Off"), Traffic->GetEffectiveCollisionDetectionMode(), ETrafficCollisionDetectionMode::Off);
				FManagedVehicleSpawnSpec SpecA; SpecA.LaneIndex = 0; SpecA.DistanceAlongLane = 990.0f; SpecA.VehID = TEXT("OffA");
				FManagedVehicleSpawnSpec SpecB; SpecB.LaneIndex = 1; SpecB.DistanceAlongLane = 990.0f; SpecB.VehID = TEXT("OffB");
				TArray<FMassEntityHandle> Handles;
				TestTrue(TEXT("生成两辆重叠车"), Traffic->SpawnVehiclesBatch({ SpecA, SpecB }, &Handles));

				FMassEntityManager& EM = Entities->GetMutableEntityManager();
				UCollectLaneVehiclesProcessor* CollectProc = NewObject<UCollectLaneVehiclesProcessor>(TestWorld);
				CollectProc->Initialize(*TestWorld);
				USpeedControlProcessor* SpeedProc = NewObject<USpeedControlProcessor>(TestWorld);
				SpeedProc->Initialize(*TestWorld);

				FMassProcessingContext ProcCtx(EM, 1.0f / 60.0f);
				UE::Mass::Executor::Run(*CollectProc, ProcCtx);
				UE::Mass::Executor::Run(*SpeedProc, ProcCtx);

				const FMassVehicleMovementFragment& FragA = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handles[0]);
				const FMassVehicleMovementFragment& FragB = EM.GetFragmentDataChecked<FMassVehicleMovementFragment>(Handles[1]);
				TestFalse(TEXT("Off 模式下重叠车辆不得触发碰撞标记 A"), FragA.bHasCollided);
				TestFalse(TEXT("Off 模式下重叠车辆不得触发碰撞标记 B"), FragB.bHasCollided);
				TestEqual(TEXT("Off 模式下事故记录数必须为 0"), Traffic->GetRecordedCollisionCount(), 0);
				Traffic->StopManagedSimulation(true);
			}
		}
		TestWorld->DestroyWorld(false);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
