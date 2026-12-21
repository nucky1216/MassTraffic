#include "TrafficCrashVehicleActor.h"
#include "Components/BoxComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "NiagaraComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ReferenceSkeleton.h"
#include "TrafficCollisionCrashSubsystem.h"

namespace
{
	constexpr float BaseMinImpactRadiusCm = 110.0f;
	constexpr float BaseMaxImpactRadiusCm = 195.0f;
	constexpr float SecondaryHitCooldownSec = 0.18f;
	constexpr float CmPerSecToKmh = 0.036f;

	bool HasWindowGlassSlot(const USkeletalMesh* SkelMesh)
	{
		if (!SkelMesh)
		{
			return false;
		}
		for (const FSkeletalMaterial& Mat : SkelMesh->GetMaterials())
		{
			const FString SlotLower = Mat.MaterialSlotName.ToString().ToLower();
			if (SlotLower.Contains(TEXT("window")))
			{
				return true;
			}
		}
		return false;
	}

	void HideWindowAndWindshieldSections(UPoseableMeshComponent* MeshComp)
	{
		if (!MeshComp || !MeshComp->GetSkinnedAsset())
		{
			return;
		}
		const USkinnedAsset* SkinnedAsset = MeshComp->GetSkinnedAsset();
		const TArray<FSkeletalMaterial>& Mats = SkinnedAsset->GetMaterials();
		const int32 NumLODs = FMath::Max(1, SkinnedAsset->GetLODNum());
		for (int32 MatIdx = 0; MatIdx < Mats.Num(); ++MatIdx)
		{
			const FString SlotLower = Mats[MatIdx].MaterialSlotName.ToString().ToLower();
			if (SlotLower.Contains(TEXT("window")) || SlotLower.Contains(TEXT("windshield")))
			{
				for (int32 LODIdx = 0; LODIdx < NumLODs; ++LODIdx)
				{
					MeshComp->ShowMaterialSection(MatIdx, INDEX_NONE, false, LODIdx);
				}
			}
		}
	}
}

FTrafficCrashSeverityConfig FTrafficCrashSeverityConfig::ResolvePreset(const FTrafficCrashSeverityConfig& RawConfig)
{
	FTrafficCrashSeverityConfig Out = RawConfig;
	switch (RawConfig.SeverityPreset)
	{
	case ETrafficCrashSeverityPreset::FenderBender:
		Out.MinDeformSpeedKmh = 12.0f;
		Out.FullDeformSpeedKmh = 70.0f;
		Out.MaxSingleDentCm = 5.0f;
		Out.MaxTotalDentCm = 8.0f;
		Out.ImpactRadiusScale = 0.50f;
		Out.HoodBuckleUpRatio = 0.30f;
		Out.SideBuckleScale = 0.55f;
		Out.BoneRandomTwistDeg = 0.0f;
		Out.PhysicsImpulseScale = 0.18f;
		Out.bAllowVerticalLift = false;
		Out.bEnablePartDetachment = false;
		Out.bAllowWheelDetachment = false;
		Out.MaxDetachedPartsPerVehicle = 0;
		Out.bEnableGlassShards = false;
		Out.bEnableHoodSmoke = false;
		break;

	case ETrafficCrashSeverityPreset::Standard:
		Out.MinDeformSpeedKmh = 10.0f;
		Out.FullDeformSpeedKmh = 65.0f;
		Out.MaxSingleDentCm = 10.0f;
		Out.MaxTotalDentCm = 15.0f;
		Out.ImpactRadiusScale = 0.65f;
		Out.HoodBuckleUpRatio = 0.45f;
		Out.SideBuckleScale = 1.0f;
		Out.BoneRandomTwistDeg = 0.0f;
		Out.PhysicsImpulseScale = 0.35f;
		Out.bAllowVerticalLift = false;
		Out.bEnablePartDetachment = true;
		Out.MinPartDetachSpeedKmh = 38.0f;
		Out.MinDoorDetachSpeedKmh = 60.0f;
		Out.bAllowWheelDetachment = false;
		Out.MaxDetachedPartsPerVehicle = 1;
		Out.bEnableGlassShards = true;
		Out.MinGlassShardSpeedKmh = 25.0f;
		Out.bEnableHoodSmoke = true;
		Out.MinHoodSmokeSpeedKmh = 48.0f;
		break;

	case ETrafficCrashSeverityPreset::Heavy:
		Out.MinDeformSpeedKmh = 8.0f;
		Out.FullDeformSpeedKmh = 55.0f;
		Out.MaxSingleDentCm = 20.0f;
		Out.MaxTotalDentCm = 28.0f;
		Out.ImpactRadiusScale = 0.95f;
		Out.HoodBuckleUpRatio = 0.55f;
		Out.SideBuckleScale = 1.45f;
		Out.BoneRandomTwistDeg = 3.0f;
		Out.PhysicsImpulseScale = 0.75f;
		Out.bAllowVerticalLift = true;
		Out.bEnablePartDetachment = true;
		Out.MinPartDetachSpeedKmh = 22.0f;
		Out.MinDoorDetachSpeedKmh = 38.0f;
		Out.bAllowWheelDetachment = true;
		Out.MaxDetachedPartsPerVehicle = 4;
		Out.bEnableGlassShards = true;
		Out.MinGlassShardSpeedKmh = 15.0f;
		Out.bEnableHoodSmoke = true;
		Out.MinHoodSmokeSpeedKmh = 28.0f;
		break;

	case ETrafficCrashSeverityPreset::Custom:
	default:
		break;
	}

	Out.OverallSeverityScale = FMath::Clamp(RawConfig.OverallSeverityScale, 0.0f, 2.5f);
	return Out;
}

bool FTrafficCrashDeformationSolver::IsHoodBoneName(const FName BoneName)
{
	if (BoneName.IsNone())
	{
		return false;
	}
	const FString Lower = BoneName.ToString().ToLower();
	return Lower.Contains(TEXT("hood")) || Lower.Contains(TEXT("bonnet"));
}

EHoodCrumpleRow FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(const FName BoneName)
{
	if (BoneName.IsNone())
	{
		return EHoodCrumpleRow::None;
	}
	const FString Lower = BoneName.ToString().ToLower();
	if (Lower.Contains(TEXT("hood_crumple_rear")))
	{
		return EHoodCrumpleRow::Rear;
	}
	if (Lower.Contains(TEXT("hood_crumple_front")))
	{
		return EHoodCrumpleRow::Front;
	}
	if (Lower.Contains(TEXT("hood_crumple")))
	{
		return EHoodCrumpleRow::Mid;
	}
	return EHoodCrumpleRow::None;
}

bool FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
	const EHoodCrumpleRow Row,
	const FVector& BoneRefPosLocal,
	const FVector& ImpactPosLocal,
	const FVector& ImpactDirLocal,
	const float ImpactRadiusCm,
	const float MaxCrushCm,
	const float HoodBuckleUpRatio,
	const FVector& ExistingOffset,
	const FRotator& ExistingRotDelta,
	const float MaxTotalDentCmClamp,
	FVector& OutDeltaOffset,
	FRotator& OutDeltaRot)
{
	OutDeltaOffset = FVector::ZeroVector;
	OutDeltaRot = FRotator::ZeroRotator;

	if (Row == EHoodCrumpleRow::None || MaxCrushCm <= KINDA_SMALL_NUMBER || MaxTotalDentCmClamp <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	const FVector SafeDir = ImpactDirLocal.GetSafeNormal(UE_SMALL_NUMBER, FVector::BackwardVector);
	if (SafeDir.X >= -0.15 || ImpactPosLocal.X <= 10.0)
	{
		return false;
	}

	const double FrontalFactor = FMath::Clamp(-SafeDir.X, 0.0, 1.0);
	const double LateralRadius = FMath::Max(110.0, static_cast<double>(ImpactRadiusCm) * 1.15);
	const double LateralWeight = FMath::Clamp(1.0 - (FMath::Abs(BoneRefPosLocal.Y - ImpactPosLocal.Y) / LateralRadius) * 0.72, 0.22, 1.0);
	const double CrushCm = static_cast<double>(MaxCrushCm) * FrontalFactor * LateralWeight;
	if (CrushCm <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// 近似 CitySample Two-Bone IK（半盖长 52cm）：后压收缩量 CrushCm 决定中脊抬高 ArchZ 与铰链倾角 FoldPitchDeg
	constexpr double HalfHoodLenCm = 52.0;
	const double ProjX = FMath::Max(HalfHoodLenCm * 0.45, HalfHoodLenCm - 0.5 * CrushCm);
	const double RawArchZ = FMath::Sqrt(FMath::Max(0.0, HalfHoodLenCm * HalfHoodLenCm - ProjX * ProjX));
	const double MaxHoodArchCap = static_cast<double>(MaxTotalDentCmClamp) * 1.6;
	const double BuckleMul = FMath::Clamp(static_cast<double>(HoodBuckleUpRatio) * 1.4, 0.2, 1.8);
	const double ArchZ = FMath::Min(RawArchZ * BuckleMul, MaxHoodArchCap);
	const double FoldPitchDeg = FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(ArchZ, ProjX)), 0.0, 32.0);
	const double LateralSlideY = SafeDir.Y * 0.25 * CrushCm;

	FVector RawDelta = FVector::ZeroVector;
	double RawPitchDelta = 0.0;
	switch (Row)
	{
	case EHoodCrumpleRow::Rear:
		RawDelta = FVector(-0.10 * CrushCm, LateralSlideY * 0.20, 0.18 * ArchZ);
		RawPitchDelta = FoldPitchDeg * 0.85; // FRotator(+Pitch) 在 UE 中使 +X 朝 +Z 抬头
		break;
	case EHoodCrumpleRow::Mid:
		RawDelta = FVector(-0.50 * CrushCm, LateralSlideY * 0.60, ArchZ);
		RawPitchDelta = FoldPitchDeg * 0.10;
		break;
	case EHoodCrumpleRow::Front:
		RawDelta = FVector(-1.00 * CrushCm, LateralSlideY, 0.08 * ArchZ);
		RawPitchDelta = -FoldPitchDeg * 0.90; // 前唇向后压缩并向下扣折
		break;
	default:
		return false;
	}

	const double ClampOffsetLimit = static_cast<double>(MaxTotalDentCmClamp) * 1.6;
	const FVector ProposedOffset = ExistingOffset + RawDelta;
	const double ProposedMag = ProposedOffset.Size();
	if (ProposedMag > ClampOffsetLimit && ProposedMag > UE_SMALL_NUMBER)
	{
		OutDeltaOffset = (ProposedOffset.GetSafeNormal() * ClampOffsetLimit) - ExistingOffset;
	}
	else
	{
		OutDeltaOffset = RawDelta;
	}

	const double ClampedTargetPitch = FMath::Clamp(static_cast<double>(ExistingRotDelta.Pitch) + RawPitchDelta, -32.0, 32.0);
	OutDeltaRot = FRotator(static_cast<float>(ClampedTargetPitch - static_cast<double>(ExistingRotDelta.Pitch)), 0.0f, 0.0f);

	return !OutDeltaOffset.IsNearlyZero(0.02) || !OutDeltaRot.IsNearlyZero(0.05f);
}

bool FTrafficCrashDeformationSolver::IsTrunkBoneName(const FName BoneName)
{
	if (BoneName.IsNone())
	{
		return false;
	}
	const FString Lower = BoneName.ToString().ToLower();
	return Lower.Contains(TEXT("trunk")) || Lower.Contains(TEXT("boot")) || Lower.Contains(TEXT("tailgate"));
}

ESideBodyRegion FTrafficCrashDeformationSolver::ClassifySideBodyRegion(const FName BoneName)
{
	if (BoneName.IsNone())
	{
		return ESideBodyRegion::None;
	}
	const FString Lower = BoneName.ToString().ToLower();
	// 优先识别立柱（door_front_a_pillar_* 同时含 door 与 pillar，归属立柱刚度更合理）
	if (Lower.Contains(TEXT("pillar")))
	{
		return ESideBodyRegion::Pillar;
	}
	if (Lower.Contains(TEXT("door")))
	{
		return ESideBodyRegion::Door;
	}
	if (Lower.Contains(TEXT("fender"))
		|| Lower.Contains(TEXT("quarter"))
		|| Lower.Contains(TEXT("panel_front"))
		|| Lower.Contains(TEXT("panel_rear")))
	{
		return ESideBodyRegion::Fender;
	}
	return ESideBodyRegion::None;
}

bool FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
	const ESideBodyRegion Region,
	const FVector& BoneRefPosLocal,
	const FVector& ImpactPosLocal,
	const FVector& ImpactDirLocal,
	const float ImpactRadiusCm,
	const float MaxCrushCm,
	const float SideBuckleScale,
	const FVector& ExistingOffset,
	const FRotator& ExistingRotDelta,
	const float MaxTotalDentCmClamp,
	FVector& OutDeltaOffset,
	FRotator& OutDeltaRot)
{
	OutDeltaOffset = FVector::ZeroVector;
	OutDeltaRot = FRotator::ZeroRotator;

	if (Region == ESideBodyRegion::None
		|| MaxCrushCm <= KINDA_SMALL_NUMBER
		|| SideBuckleScale <= KINDA_SMALL_NUMBER
		|| MaxTotalDentCmClamp <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// 仅对明确位于车身左右两侧的骨骼做侧向折皱求解
	if (FMath::Abs(BoneRefPosLocal.Y) < 20.0)
	{
		return false;
	}

	const double SideSign = (BoneRefPosLocal.Y >= 0.0) ? 1.0 : -1.0;
	const double InwardY = -SideSign;

	// 避免把对侧车体撞击传导穿模到未受撞的另一侧车门
	if (ImpactPosLocal.Y * SideSign < -15.0)
	{
		return false;
	}

	const FVector SafeDir = ImpactDirLocal.GetSafeNormal(UE_SMALL_NUMBER, FVector(0.0, InwardY, 0.0));
	const double LateralFactor = SafeDir.Y * InwardY;
	if (LateralFactor < 0.22)
	{
		return false;
	}

	const double EffectiveImpactZ = (ImpactPosLocal.Z < 25.0) ? 62.0 : ImpactPosLocal.Z;
	const double dx = BoneRefPosLocal.X - ImpactPosLocal.X;
	const double dz = BoneRefPosLocal.Z - EffectiveImpactZ;
	const double SpanX = FMath::Max(165.0, static_cast<double>(ImpactRadiusCm) * 1.55);
	const double SpanZ = FMath::Max(80.0, static_cast<double>(ImpactRadiusCm) * 0.78);
	const double EllipR = FMath::Sqrt((dx / SpanX) * (dx / SpanX) + (dz / SpanZ) * (dz / SpanZ));
	if (EllipR >= 1.0)
	{
		return false;
	}

	double RegionMul = 1.0;
	switch (Region)
	{
	case ESideBodyRegion::Door:
		RegionMul = 1.30;
		break;
	case ESideBodyRegion::Fender:
		RegionMul = 1.12;
		break;
	case ESideBodyRegion::Pillar:
		RegionMul = 0.72;
		break;
	default:
		break;
	}

	// 非线性金属挤压深度曲线，保证路口常见 25~40 km/h 侧撞同样拥有接近引擎盖的清晰内凹与外缘棱线
	const double EffectiveCrush = FMath::Sqrt(FMath::Max(0.0, static_cast<double>(MaxCrushCm) * 36.0))
		* LateralFactor * RegionMul * static_cast<double>(SideBuckleScale);
	if (EffectiveCrush <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// C1 连续余弦平台衰减（EllipR = 0.80 处平滑归零并衔接外缘起翘棱，消除边界阶跃）
	FVector RawDelta = FVector::ZeroVector;
	if (EllipR < 0.80)
	{
		const double CoreT = EllipR / 0.80;
		const double CosWeight = 0.5 * (1.0 + FMath::Cos(UE_PI * CoreT));
		RawDelta.Y = InwardY * EffectiveCrush * 1.35 * CosWeight;
		RawDelta.X = SafeDir.X * EffectiveCrush * 0.30 * CosWeight;
		RawDelta.Z = EffectiveCrush * 0.14 * CosWeight;
	}
	else
	{
		const double RidgeT = (EllipR - 0.80) / 0.20;
		const double RidgeBell = FMath::Sin(RidgeT * UE_PI);
		RawDelta.Y = -InwardY * EffectiveCrush * 0.22 * RidgeBell;
		RawDelta.Z = EffectiveCrush * 0.12 * RidgeBell;
	}

	// 确定性 V 型折弯：+Yaw 使 +X 朝 +Y；+Roll 使 +Z 朝 +Y
	const double FoldWeight = FMath::Sin(FMath::Clamp(EllipR, 0.0, 1.0) * UE_PI);
	const double FoldAngleMaxDeg = FMath::Clamp(EffectiveCrush * 1.65, 0.0, 32.0);
	const double SlopeX = FMath::Clamp(-dx / (SpanX * 0.55), -1.0, 1.0);
	const double RawYawDeg = SlopeX * InwardY * FoldAngleMaxDeg * FoldWeight;
	const double SlopeZ = FMath::Clamp(-dz / (SpanZ * 0.55), -1.0, 1.0);
	const double RawRollDeg = SlopeZ * InwardY * (FoldAngleMaxDeg * 0.65) * FoldWeight;

	const double MaxSafeInwardByHalfWidth = FMath::Max(14.0, FMath::Abs(BoneRefPosLocal.Y) * 0.45);
	const double ClampOffsetLimit = FMath::Min(MaxSafeInwardByHalfWidth, FMath::Max(static_cast<double>(MaxTotalDentCmClamp) * 1.85, 24.0));
	const FVector ProposedOffset = ExistingOffset + RawDelta;
	const double ProposedMag = ProposedOffset.Size();
	if (ProposedMag > ClampOffsetLimit && ProposedMag > UE_SMALL_NUMBER)
	{
		OutDeltaOffset = (ProposedOffset.GetSafeNormal() * ClampOffsetLimit) - ExistingOffset;
	}
	else
	{
		OutDeltaOffset = RawDelta;
	}

	const double ClampedTargetYaw = FMath::Clamp(static_cast<double>(ExistingRotDelta.Yaw) + RawYawDeg, -32.0, 32.0);
	const double ClampedTargetRoll = FMath::Clamp(static_cast<double>(ExistingRotDelta.Roll) + RawRollDeg, -24.0, 24.0);
	OutDeltaRot = FRotator(
		0.0f,
		static_cast<float>(ClampedTargetYaw - static_cast<double>(ExistingRotDelta.Yaw)),
		static_cast<float>(ClampedTargetRoll - static_cast<double>(ExistingRotDelta.Roll)));

	return !OutDeltaOffset.IsNearlyZero(0.02) || !OutDeltaRot.IsNearlyZero(0.05f);
}

bool FTrafficCrashDeformationSolver::ComputeTrunkFoldDelta(
	const FVector& BoneRefPosLocal,
	const FVector& ImpactPosLocal,
	const FVector& ImpactDirLocal,
	const float ImpactRadiusCm,
	const float MaxCrushCm,
	const float SideBuckleScale,
	const FVector& ExistingOffset,
	const FRotator& ExistingRotDelta,
	const float MaxTotalDentCmClamp,
	FVector& OutDeltaOffset,
	FRotator& OutDeltaRot)
{
	OutDeltaOffset = FVector::ZeroVector;
	OutDeltaRot = FRotator::ZeroRotator;

	if (MaxCrushCm <= KINDA_SMALL_NUMBER || SideBuckleScale <= KINDA_SMALL_NUMBER || MaxTotalDentCmClamp <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	const FVector SafeDir = ImpactDirLocal.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
	if (SafeDir.X < 0.15 || ImpactPosLocal.X > -10.0)
	{
		return false;
	}

	const double DistFromTail = FMath::Max(0.0, BoneRefPosLocal.X - ImpactPosLocal.X);
	constexpr double TrunkLenCm = 95.0;
	if (DistFromTail > TrunkLenCm * 1.25)
	{
		return false;
	}

	const double LateralRadius = FMath::Max(110.0, static_cast<double>(ImpactRadiusCm) * 1.15);
	const double LateralWeight = FMath::Clamp(1.0 - (FMath::Abs(BoneRefPosLocal.Y - ImpactPosLocal.Y) / LateralRadius) * 0.72, 0.22, 1.0);
	const double CrushCm = static_cast<double>(MaxCrushCm) * FMath::Clamp(SafeDir.X, 0.0, 1.0) * LateralWeight * static_cast<double>(SideBuckleScale);
	if (CrushCm <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	const double T = FMath::Clamp(DistFromTail / TrunkLenCm, 0.0, 1.0);
	const double ArchZ = FMath::Min(CrushCm * 0.75 * FMath::Sin(T * UE_PI), static_cast<double>(MaxTotalDentCmClamp) * 1.3);
	const double DeltaX = CrushCm * (1.0 - 0.85 * T);
	const double DeltaY = SafeDir.Y * 0.22 * CrushCm * (1.0 - 0.60 * T);
	const FVector RawDelta(DeltaX, DeltaY, ArchZ);

	// 尾唇 (T=0) +Pitch 向中脊抬头，后窗铰链侧 (T=1) -Pitch 回落
	const double SlopeT = 1.0 - 2.0 * T;
	const double RawPitchDeg = SlopeT * FMath::Clamp(CrushCm * 1.4, 0.0, 24.0);

	const double ClampOffsetLimit = static_cast<double>(MaxTotalDentCmClamp) * 1.4;
	const FVector ProposedOffset = ExistingOffset + RawDelta;
	const double ProposedMag = ProposedOffset.Size();
	if (ProposedMag > ClampOffsetLimit && ProposedMag > UE_SMALL_NUMBER)
	{
		OutDeltaOffset = (ProposedOffset.GetSafeNormal() * ClampOffsetLimit) - ExistingOffset;
	}
	else
	{
		OutDeltaOffset = RawDelta;
	}

	const double ClampedTargetPitch = FMath::Clamp(static_cast<double>(ExistingRotDelta.Pitch) + RawPitchDeg, -26.0, 26.0);
	OutDeltaRot = FRotator(static_cast<float>(ClampedTargetPitch - static_cast<double>(ExistingRotDelta.Pitch)), 0.0f, 0.0f);

	return !OutDeltaOffset.IsNearlyZero(0.02) || !OutDeltaRot.IsNearlyZero(0.05f);
}

bool FTrafficCrashDeformationSolver::IsDeformableBoneName(const FName BoneName)
{
	if (BoneName.IsNone())
	{
		return false;
	}
	const FString Lower = BoneName.ToString().ToLower();

	// 严格排除车轮、悬架、根骨、人物抓取手点及转向机构，但放行车门防撞梁与侧围专用 IK 变形骨
	const bool bIsDeformIKBone = Lower.Contains(TEXT("door"))
		|| Lower.Contains(TEXT("quarter"))
		|| Lower.Contains(TEXT("panel"))
		|| Lower.Contains(TEXT("crumple"))
		|| Lower.Contains(TEXT("frame"));
	if (Lower.Contains(TEXT("root"))
		|| Lower.Contains(TEXT("wheel"))
		|| Lower.Contains(TEXT("tire"))
		|| Lower.Contains(TEXT("tyre"))
		|| Lower.Contains(TEXT("axle"))
		|| Lower.Contains(TEXT("suspension"))
		|| Lower.Contains(TEXT("caliper"))
		|| Lower.Contains(TEXT("brake"))
		|| Lower.Contains(TEXT("hub"))
		|| Lower.Contains(TEXT("steering"))
		|| Lower.Contains(TEXT("seat"))
		|| Lower.Contains(TEXT("hand"))
		|| (Lower.Contains(TEXT("ik_")) && !bIsDeformIKBone))
	{
		return false;
	}

	return Lower.Contains(TEXT("crumple"))
		|| Lower.Contains(TEXT("bumper"))
		|| Lower.Contains(TEXT("hood"))
		|| Lower.Contains(TEXT("bonnet"))
		|| Lower.Contains(TEXT("fender"))
		|| Lower.Contains(TEXT("door"))
		|| Lower.Contains(TEXT("intrusion"))
		|| Lower.Contains(TEXT("beam"))
		|| Lower.Contains(TEXT("trunk"))
		|| Lower.Contains(TEXT("boot"))
		|| Lower.Contains(TEXT("roof"))
		|| Lower.Contains(TEXT("pillar"))
		|| Lower.Contains(TEXT("panel"))
		|| Lower.Contains(TEXT("grill"))
		|| Lower.Contains(TEXT("frame"))
		|| Lower.Contains(TEXT("quarter"))
		|| Lower.Contains(TEXT("front"))
		|| Lower.Contains(TEXT("rear"))
		|| Lower.Contains(TEXT("side"));
}

FVector FTrafficCrashDeformationSolver::ComputeBonePlasticDentOffset(
	const FVector& BoneRefPosLocal,
	const FVector& ImpactPosLocal,
	const FVector& ImpactDirLocal,
	const float ImpactRadiusCm,
	const float MaxDentCm,
	const FVector& ExistingOffset,
	const float MaxTotalDentCmClamp,
	const float HoodBuckleUpRatio,
	const bool bIsHoodBone)
{
	if (ImpactRadiusCm <= KINDA_SMALL_NUMBER || MaxDentCm <= KINDA_SMALL_NUMBER)
	{
		return FVector::ZeroVector;
	}

	const double Dist = FVector::Dist(BoneRefPosLocal, ImpactPosLocal);
	if (Dist >= static_cast<double>(ImpactRadiusCm))
	{
		return FVector::ZeroVector;
	}

	const double Norm = 1.0 - (Dist / static_cast<double>(ImpactRadiusCm));
	const double Falloff = Norm * Norm;
	const FVector SafeDir = ImpactDirLocal.GetSafeNormal(UE_SMALL_NUMBER, FVector::BackwardVector);
	const double DentMag = static_cast<double>(MaxDentCm) * Falloff;
	FVector RawDelta = SafeDir * DentMag;

	// 引擎盖或车头前方受正面挤压时叠加连续平滑的向上微拱（轻微卷曲效果，无单骨撕裂）
	const bool bFrontHoodCompression = bIsHoodBone
		|| (SafeDir.X < -0.25 && BoneRefPosLocal.X > 60.0 && BoneRefPosLocal.Z > 55.0);
	if (bFrontHoodCompression && HoodBuckleUpRatio > KINDA_SMALL_NUMBER)
	{
		RawDelta.Z += DentMag * static_cast<double>(HoodBuckleUpRatio);
	}

	const FVector ProposedTotal = ExistingOffset + RawDelta;
	const double TotalMag = ProposedTotal.Size();
	if (TotalMag > static_cast<double>(MaxTotalDentCmClamp) && TotalMag > UE_SMALL_NUMBER)
	{
		const FVector ClampedTotal = ProposedTotal.GetSafeNormal() * static_cast<double>(MaxTotalDentCmClamp);
		return ClampedTotal - ExistingOffset;
	}
	return RawDelta;
}

ATrafficCrashVehicleActor::ATrafficCrashVehicleActor()
{
	PrimaryActorTick.bCanEverTick = false;

	RootChassisBox = CreateDefaultSubobject<UBoxComponent>(TEXT("RootChassisBox"));
	SetRootComponent(RootChassisBox);
	RootChassisBox->SetBoxExtent(FVector(220.0, 95.0, 44.0), false);
	RootChassisBox->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	RootChassisBox->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Block);
	RootChassisBox->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
	RootChassisBox->SetNotifyRigidBodyCollision(true);
	RootChassisBox->SetUseCCD(true);

	CabinCollisionBox = CreateDefaultSubobject<UBoxComponent>(TEXT("CabinCollisionBox"));
	CabinCollisionBox->SetupAttachment(RootChassisBox);
	CabinCollisionBox->SetRelativeLocation(FVector(-15.0, 0.0, 66.0));
	CabinCollisionBox->SetBoxExtent(FVector(110.0, 82.0, 32.0), false);
	CabinCollisionBox->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	CabinCollisionBox->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Block);
	CabinCollisionBox->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
	CabinCollisionBox->BodyInstance.bAutoWeld = true;

	DeformableMesh = CreateDefaultSubobject<UPoseableMeshComponent>(TEXT("DeformableMesh"));
	DeformableMesh->SetupAttachment(RootChassisBox);
	DeformableMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	DeformableMesh->SetCastShadow(true);

	ExteriorDeformableMesh = CreateDefaultSubobject<UPoseableMeshComponent>(TEXT("ExteriorDeformableMesh"));
	ExteriorDeformableMesh->SetupAttachment(RootChassisBox);
	ExteriorDeformableMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ExteriorDeformableMesh->SetCastShadow(true);
	ExteriorDeformableMesh->SetVisibility(false);

	FallbackStaticMeshComp = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("FallbackStaticMeshComp"));
	FallbackStaticMeshComp->SetupAttachment(RootChassisBox);
	FallbackStaticMeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	FallbackStaticMeshComp->SetCastShadow(true);
	FallbackStaticMeshComp->SetVisibility(false);

	TransparentGlassComp = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("TransparentGlassComp"));
	TransparentGlassComp->SetupAttachment(RootChassisBox);
	TransparentGlassComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TransparentGlassComp->SetCastShadow(false);
	TransparentGlassComp->SetVisibility(false);

	HoodSmokeComponent = CreateDefaultSubobject<UNiagaraComponent>(TEXT("HoodSmokeComponent"));
	HoodSmokeComponent->SetupAttachment(RootChassisBox);
	HoodSmokeComponent->bAutoActivate = false;
}

void ATrafficCrashVehicleActor::InitializeFromCrashRequest(
	const FTrafficCrashSpawnRequest& Request,
	UTrafficCollisionCrashSubsystem* InCrashSubsystem)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ATrafficCrashVehicleActor_InitializeFromCrashRequest);

	CrashSubsystem = InCrashSubsystem;
	SourceEntityHandle = Request.EntityHandle;
	ActiveProfile = Request.CrashProfile;
	DeterministicSeed = static_cast<uint32>(Request.EntityHandle.Index * 747796405u + 2891336453u);

	// 将根底盘碰撞盒居中放置于 ChassisBoxCenterOffset 高度，车身模型反向偏移对齐路面 Z=0
	const FVector ChassisOffset = ActiveProfile.ChassisBoxCenterOffset;
	FTransform RootWorldTransform = Request.WorldTransform;
	RootWorldTransform.SetLocation(Request.WorldTransform.TransformPosition(ChassisOffset));
	SetActorTransform(RootWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);

	RootChassisBox->SetBoxExtent(ActiveProfile.ChassisBoxExtent, true);
	RootChassisBox->SetMassOverrideInKg(NAME_None, FMath::Max(250.0f, ActiveProfile.MassKg), true);
	RootChassisBox->SetLinearDamping(0.28f);
	RootChassisBox->SetAngularDamping(0.60f);
	// 降低质心减少不真实翻滚爆炸
	RootChassisBox->SetCenterOfMass(FVector(0.0, 0.0, -FMath::Min(28.0, ActiveProfile.ChassisBoxExtent.Z * 0.55)));
	RootChassisBox->SetSimulatePhysics(true);
	RootChassisBox->SetEnableGravity(true);
	RootChassisBox->OnComponentHit.RemoveAll(this);
	RootChassisBox->OnComponentHit.AddDynamic(this, &ATrafficCrashVehicleActor::HandleChassisHit);

	CabinCollisionBox->SetBoxExtent(ActiveProfile.CabinBoxExtent, true);
	CabinCollisionBox->SetRelativeLocation(ActiveProfile.CabinBoxCenterOffset - ChassisOffset);

	// 挂载形变内车架、带车漆外壳骨骼网格（或回退静态网格），并在主网格不含车窗槽时叠加非 Nanite 透明玻璃层
	const FVector MeshRelLoc = -ChassisOffset;
	bool bUsingFallbackStaticMesh = false;
	bool bMainMeshHasWindowSlot = false;
	DamageMIDs.Reset();

	if (IsValid(ActiveProfile.DestructibleMesh))
	{
		DeformableMesh->SetRelativeLocation(MeshRelLoc);
		DeformableMesh->SetSkinnedAssetAndUpdate(ActiveProfile.DestructibleMesh, true);
		DeformableMesh->SetVisibility(true);
		FallbackStaticMeshComp->SetVisibility(false);
		CacheDeformableBonesFromRefSkeleton(DeformableMesh, DeformableBones);
		bMainMeshHasWindowSlot = HasWindowGlassSlot(ActiveProfile.DestructibleMesh);
		SetupDamageMIDsForMesh(DeformableMesh);
	}
	else if (IsValid(ActiveProfile.FallbackStaticMesh))
	{
		DeformableMesh->SetVisibility(false);
		FallbackStaticMeshComp->SetRelativeLocation(MeshRelLoc);
		FallbackStaticMeshComp->SetStaticMesh(ActiveProfile.FallbackStaticMesh);
		FallbackStaticMeshComp->SetVisibility(true);
		bUsingFallbackStaticMesh = true;
	}

	if (ExteriorDeformableMesh)
	{
		if (IsValid(ActiveProfile.ExteriorDestructibleMesh))
		{
			ExteriorDeformableMesh->SetRelativeLocation(MeshRelLoc);
			ExteriorDeformableMesh->SetSkinnedAssetAndUpdate(ActiveProfile.ExteriorDestructibleMesh, true);
			ExteriorDeformableMesh->SetVisibility(true);
			CacheDeformableBonesFromRefSkeleton(ExteriorDeformableMesh, ExteriorDeformableBones);
			bMainMeshHasWindowSlot = bMainMeshHasWindowSlot || HasWindowGlassSlot(ActiveProfile.ExteriorDestructibleMesh);
			SetupDamageMIDsForMesh(ExteriorDeformableMesh);
		}
		else
		{
			ExteriorDeformableBones.Reset();
			ExteriorDeformableMesh->SetVisibility(false);
		}
	}

	if (TransparentGlassComp)
	{
		// 只要配置了非 Nanite 完整透明玻璃层，始终由 TransparentGlassComp 统一渲染全部车窗并隐藏骨骼网格上残缺/全黑的 window/windshield 段
		if (IsValid(ActiveProfile.TransparentGlassMesh))
		{
			HideWindowAndWindshieldSections(DeformableMesh);
			HideWindowAndWindshieldSections(ExteriorDeformableMesh);
			TransparentGlassComp->SetRelativeLocation(MeshRelLoc);
			TransparentGlassComp->SetStaticMesh(ActiveProfile.TransparentGlassMesh);
			TransparentGlassComp->SetVisibility(true);
		}
		else
		{
			(void)bUsingFallbackStaticMesh;
			(void)bMainMeshHasWindowSlot;
			TransparentGlassComp->SetVisibility(false);
		}
	}

	// 若可形变骨骼网格本身不含车轮蒙皮，挂载独立车轮网格补全视觉
	if (ActiveProfile.bAttachFallbackWheels && IsValid(Request.FallbackWheelMesh) && !Request.WheelMounts.IsEmpty())
	{
		for (int32 w = 0; w < Request.WheelMounts.Num(); ++w)
		{
			const FVehicleWheelMount& M = Request.WheelMounts[w];
			UStaticMeshComponent* WheelComp = NewObject<UStaticMeshComponent>(this);
			WheelComp->SetStaticMesh(Request.FallbackWheelMesh);
			WheelComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			WheelComp->SetCastShadow(true);
			WheelComp->SetupAttachment(RootChassisBox);
			const float RadiusScale = M.RadiusCm / FMath::Max(1.0f, Request.BaseWheelRadiusCm);
			const float WidthScale = M.WidthCm / FMath::Max(1.0f, Request.BaseWheelWidthCm);
			const FRotator WheelRot = M.bRightSide ? FRotator::ZeroRotator : FRotator(0.0f, 180.0f, 0.0f);
			WheelComp->SetRelativeLocationAndRotation(M.LocalOffset - ChassisOffset, WheelRot);
			WheelComp->SetRelativeScale3D(FVector(RadiusScale, WidthScale, RadiusScale));
			WheelComp->RegisterComponent();
			FallbackWheelComponents.Add(WheelComp);
		}
	}

	HoodSmokeComponent->SetRelativeLocation(ActiveProfile.HoodSmokeLocalOffset - ChassisOffset);
	if (CrashSubsystem)
	{
		if (UNiagaraSystem* SmokeSys = CrashSubsystem->GetHoodSmokeSystem())
		{
			HoodSmokeComponent->SetAsset(SmokeSys);
		}
	}

	// 根据 DA_TrafficConfig 中的碰撞破坏配置与真实相对车速计算刚体初速度与偏航角速度
	const FTrafficCrashSeverityConfig EffectiveCfg = CrashSubsystem
		? CrashSubsystem->GetEffectiveCrashSeverityConfig()
		: FTrafficCrashSeverityConfig::ResolvePreset(FTrafficCrashSeverityConfig());
	const float ImpulseScale = EffectiveCfg.PhysicsImpulseScale * EffectiveCfg.OverallSeverityScale;

	const FVector SafeImpulseDir = Request.ImpactImpulseDirWorld.GetSafeNormal(UE_SMALL_NUMBER, -Request.WorldTransform.GetUnitAxis(EAxis::X));
	const float ImpactMag = FMath::Clamp(Request.RelativeImpactSpeedCmPerSec, 30.0f, 2200.0f);
	const float VerticalLift = EffectiveCfg.bAllowVerticalLift
		? FMath::Clamp(ImpactMag * 0.14f * ImpulseScale, 0.0f, 190.0f)
		: 0.0f;
	// 压低背离反向弹开系数 (0.45 -> 0.07)，让两车靠真实撞前动量与 Chaos 刚体贴面接触自然止停，不再撞完被隔空弹开 30~40cm
	const FVector InitialVel = Request.PreImpactVelocityCmPerSec * FMath::Clamp(0.16f + 0.18f * ImpulseScale, 0.10f, 0.45f)
		+ SafeImpulseDir * (ImpactMag * 0.07f * ImpulseScale)
		+ FVector(0.0, 0.0, VerticalLift);
	RootChassisBox->SetPhysicsLinearVelocity(InitialVel);

	// 在撞击点施加与冲量倍率成正比的偏向角动量（轻撞轻微斜停，重撞产生甩尾）
	const FVector LeverArm = (Request.ImpactPointWorld - RootChassisBox->GetComponentLocation());
	const FVector SpinTorque = FVector::CrossProduct(LeverArm, SafeImpulseDir) * (0.004f * ImpulseScale);
	const float MaxTiltRate = EffectiveCfg.bAllowVerticalLift ? (2.5f * FMath::Max(0.2f, ImpulseScale)) : 0.35f;
	const float MaxYawRate = 4.5f * FMath::Max(0.15f, ImpulseScale);
	const FVector AngVelRad(
		FMath::Clamp(SpinTorque.X, -MaxTiltRate, MaxTiltRate),
		FMath::Clamp(SpinTorque.Y, -MaxTiltRate, MaxTiltRate),
		FMath::Clamp(SpinTorque.Z, -MaxYawRate, MaxYawRate));
	RootChassisBox->SetPhysicsAngularVelocityInRadians(AngVelRad);

	// 立即执行首撞破坏（塑性骨骼凹陷 + 脱落零件 + 碎玻璃 + 音效 + 冒烟）
	ApplyImpactDamage(
		Request.ImpactPointWorld,
		SafeImpulseDir,
		Request.RelativeImpactSpeedCmPerSec,
		/*bAllowVisualAndAudioFX=*/true);
}

void ATrafficCrashVehicleActor::SetupDamageMIDsForMesh(UPoseableMeshComponent* MeshComp)
{
	if (!MeshComp)
	{
		return;
	}
	const int32 NumMats = MeshComp->GetNumMaterials();
	DamageMIDs.Reserve(DamageMIDs.Num() + NumMats);
	for (int32 i = 0; i < NumMats; ++i)
	{
		if (UMaterialInterface* Mat = MeshComp->GetMaterial(i))
		{
			if (UMaterialInstanceDynamic* MID = MeshComp->CreateAndSetMaterialInstanceDynamicFromMaterial(i, Mat))
			{
				DamageMIDs.Add(MID);
			}
		}
	}
}

void ATrafficCrashVehicleActor::CacheDeformableBonesFromRefSkeleton(
	UPoseableMeshComponent* MeshComp,
	TArray<FVehicleDeformBoneState>& OutBones)
{
	OutBones.Reset();
	if (!MeshComp || !MeshComp->GetSkinnedAsset())
	{
		return;
	}

	const FReferenceSkeleton& RefSkel = MeshComp->GetSkinnedAsset()->GetRefSkeleton();
	const TArray<FTransform>& LocalRefPoses = RefSkel.GetRefBonePose();
	const int32 NumBones = RefSkel.GetNum();

	TArray<FTransform> CompSpacePoses;
	CompSpacePoses.SetNum(NumBones);
	for (int32 i = 0; i < NumBones; ++i)
	{
		const int32 ParentIdx = RefSkel.GetParentIndex(i);
		CompSpacePoses[i] = (ParentIdx >= 0 && CompSpacePoses.IsValidIndex(ParentIdx))
			? (LocalRefPoses[i] * CompSpacePoses[ParentIdx])
			: LocalRefPoses[i];

		const FName BoneName = RefSkel.GetBoneName(i);
		if (FTrafficCrashDeformationSolver::IsDeformableBoneName(BoneName))
		{
			FVehicleDeformBoneState State;
			State.BoneIndex = i;
			State.BoneName = BoneName;
			State.RefTransformCS = CompSpacePoses[i];
			OutBones.Add(MoveTemp(State));
		}
	}
}

void ATrafficCrashVehicleActor::ApplyImpactDamage(
	const FVector& ImpactPointWorld,
	const FVector& ImpulseDirWorld,
	const float ImpactSpeedCmPerSec,
	const bool bAllowVisualAndAudioFX)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ATrafficCrashVehicleActor_ApplyImpactDamage);

	float DeformScale = 1.0f;
	if (const IConsoleVariable* ScaleVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.CrashPhysics.DeformScale")))
	{
		DeformScale = FMath::Clamp(ScaleVar->GetFloat(), 0.0f, 3.0f);
	}

	const FTrafficCrashSeverityConfig EffectiveCfg = CrashSubsystem
		? CrashSubsystem->GetEffectiveCrashSeverityConfig()
		: FTrafficCrashSeverityConfig::ResolvePreset(FTrafficCrashSeverityConfig());

	const UPoseableMeshComponent* RefMeshComp = (IsValid(ActiveProfile.ExteriorDestructibleMesh) && ExteriorDeformableMesh)
		? ExteriorDeformableMesh.Get()
		: DeformableMesh.Get();
	const FTransform MeshWorldTransform = RefMeshComp ? RefMeshComp->GetComponentTransform() : GetActorTransform();
	const FVector ImpactPosCS = MeshWorldTransform.InverseTransformPosition(ImpactPointWorld);
	const FVector SafeImpulseWorld = ImpulseDirWorld.GetSafeNormal(UE_SMALL_NUMBER, -GetActorForwardVector());
	const FVector ImpactDirCS = MeshWorldTransform.InverseTransformVectorNoScale(SafeImpulseWorld).GetSafeNormal();

	const float ImpactSpeedKmh = FMath::Max(0.0f, ImpactSpeedCmPerSec) * CmPerSecToKmh;
	const float SpeedDenom = FMath::Max(10.0f, EffectiveCfg.FullDeformSpeedKmh - EffectiveCfg.MinDeformSpeedKmh);
	const float Severity01 = (ImpactSpeedKmh >= EffectiveCfg.MinDeformSpeedKmh)
		? FMath::Clamp((ImpactSpeedKmh - EffectiveCfg.MinDeformSpeedKmh) / SpeedDenom, 0.08f, 1.0f)
		: 0.0f;
	const float ImpactRadiusCm = FMath::Lerp(BaseMinImpactRadiusCm, BaseMaxImpactRadiusCm, Severity01)
		* FMath::Max(0.2f, EffectiveCfg.ImpactRadiusScale);
	const float CombinedScale = DeformScale * EffectiveCfg.OverallSeverityScale;
	const float StepMaxDentCm = EffectiveCfg.MaxSingleDentCm * Severity01 * CombinedScale;
	const float MaxTotalClampCm = FMath::Max(EffectiveCfg.MaxTotalDentCm * CombinedScale, StepMaxDentCm);

	// 1. 速度驱动的连续平滑凹陷 + 引擎盖微拱卷曲（同时作用于内车架与带车漆外壳）
	auto ApplyDentToMeshBones = [&](UPoseableMeshComponent* MeshComp, TArray<FVehicleDeformBoneState>& Bones, const uint32 Salt)
	{
		if (!MeshComp || Bones.IsEmpty() || Severity01 <= 0.0f || StepMaxDentCm <= KINDA_SMALL_NUMBER)
		{
			return;
		}
		FRandomStream Rng(static_cast<int32>(DeterministicSeed + Salt + static_cast<uint32>(Bones.Num())));
		const float MaxTwist = FMath::Max(0.0f, EffectiveCfg.BoneRandomTwistDeg);
		bool bAnyBoneChanged = false;
		for (FVehicleDeformBoneState& Bone : Bones)
		{
			if (Bone.bHidden)
			{
				continue;
			}
			const EHoodCrumpleRow HoodRow = FTrafficCrashDeformationSolver::ClassifyHoodCrumpleRow(Bone.BoneName);
			if (HoodRow != EHoodCrumpleRow::None)
			{
				FVector FoldDeltaOffset = FVector::ZeroVector;
				FRotator FoldDeltaRot = FRotator::ZeroRotator;
				if (FTrafficCrashDeformationSolver::ComputeHoodTwoBoneFoldDelta(
					HoodRow,
					Bone.RefTransformCS.GetLocation(),
					ImpactPosCS,
					ImpactDirCS,
					ImpactRadiusCm,
					StepMaxDentCm,
					EffectiveCfg.HoodBuckleUpRatio,
					Bone.AccumulatedOffsetCS,
					Bone.AccumulatedRotDelta,
					MaxTotalClampCm,
					FoldDeltaOffset,
					FoldDeltaRot))
				{
					Bone.AccumulatedOffsetCS += FoldDeltaOffset;
					Bone.AccumulatedRotDelta += FoldDeltaRot;
					bAnyBoneChanged = true;
					continue;
				}
			}

			if (FTrafficCrashDeformationSolver::IsTrunkBoneName(Bone.BoneName))
			{
				FVector TrunkDeltaOffset = FVector::ZeroVector;
				FRotator TrunkDeltaRot = FRotator::ZeroRotator;
				if (FTrafficCrashDeformationSolver::ComputeTrunkFoldDelta(
					Bone.RefTransformCS.GetLocation(),
					ImpactPosCS,
					ImpactDirCS,
					ImpactRadiusCm,
					StepMaxDentCm,
					EffectiveCfg.SideBuckleScale,
					Bone.AccumulatedOffsetCS,
					Bone.AccumulatedRotDelta,
					MaxTotalClampCm,
					TrunkDeltaOffset,
					TrunkDeltaRot))
				{
					Bone.AccumulatedOffsetCS += TrunkDeltaOffset;
					Bone.AccumulatedRotDelta += TrunkDeltaRot;
					bAnyBoneChanged = true;
					continue;
				}
			}

			const ESideBodyRegion SideRegion = FTrafficCrashDeformationSolver::ClassifySideBodyRegion(Bone.BoneName);
			if (SideRegion != ESideBodyRegion::None)
			{
				FVector SideDeltaOffset = FVector::ZeroVector;
				FRotator SideDeltaRot = FRotator::ZeroRotator;
				if (FTrafficCrashDeformationSolver::ComputeSideBodyFoldDelta(
					SideRegion,
					Bone.RefTransformCS.GetLocation(),
					ImpactPosCS,
					ImpactDirCS,
					ImpactRadiusCm,
					StepMaxDentCm,
					EffectiveCfg.SideBuckleScale,
					Bone.AccumulatedOffsetCS,
					Bone.AccumulatedRotDelta,
					MaxTotalClampCm,
					SideDeltaOffset,
					SideDeltaRot))
				{
					Bone.AccumulatedOffsetCS += SideDeltaOffset;
					Bone.AccumulatedRotDelta += SideDeltaRot;
					bAnyBoneChanged = true;
					continue;
				}
			}

			const bool bIsHood = FTrafficCrashDeformationSolver::IsHoodBoneName(Bone.BoneName);
			const FVector DeltaCS = FTrafficCrashDeformationSolver::ComputeBonePlasticDentOffset(
				Bone.RefTransformCS.GetLocation(),
				ImpactPosCS,
				ImpactDirCS,
				ImpactRadiusCm,
				StepMaxDentCm,
				Bone.AccumulatedOffsetCS,
				MaxTotalClampCm,
				EffectiveCfg.HoodBuckleUpRatio,
				bIsHood);

			if (!DeltaCS.IsNearlyZero(0.05f))
			{
				Bone.AccumulatedOffsetCS += DeltaCS;
				if (MaxTwist > KINDA_SMALL_NUMBER)
				{
					const float Ratio = static_cast<float>(DeltaCS.Size() / FMath::Max(1.0f, StepMaxDentCm));
					Bone.AccumulatedRotDelta.Pitch += Rng.FRandRange(-MaxTwist, MaxTwist) * Ratio;
					Bone.AccumulatedRotDelta.Yaw += Rng.FRandRange(-MaxTwist, MaxTwist) * Ratio;
					Bone.AccumulatedRotDelta.Roll += Rng.FRandRange(-MaxTwist * 0.8f, MaxTwist * 0.8f) * Ratio;
				}
				bAnyBoneChanged = true;
			}
		}

		if (bAnyBoneChanged)
		{
			ApplyAccumulatedBoneTransforms(MeshComp, Bones);
		}
	};

	ApplyDentToMeshBones(DeformableMesh, DeformableBones, 0u);
	ApplyDentToMeshBones(ExteriorDeformableMesh, ExteriorDeformableBones, 997u);

	// 2. 材质金属褶皱损伤参数联动
	AccumulatedDamageAlpha = FMath::Clamp(AccumulatedDamageAlpha + Severity01 * 0.65f * EffectiveCfg.OverallSeverityScale, 0.0f, 1.0f);
	for (UMaterialInstanceDynamic* MID : DamageMIDs)
	{
		if (IsValid(MID))
		{
			MID->SetScalarParameterValue(TEXT("Damage"), AccumulatedDamageAlpha);
			MID->SetScalarParameterValue(TEXT("Crumple"), AccumulatedDamageAlpha);
			MID->SetScalarParameterValue(TEXT("Scratch"), AccumulatedDamageAlpha * 0.85f);
		}
	}

	// 3. 按相对速度阈值与单车上限物理脱落零件（优先脱落距离撞击点最近的部件）
	if (EffectiveCfg.bEnablePartDetachment && DetachedPartIndices.Num() < EffectiveCfg.MaxDetachedPartsPerVehicle)
	{
		TArray<TPair<float, int32>> Candidates;
		for (int32 PartIdx = 0; PartIdx < ActiveProfile.DetachableParts.Num(); ++PartIdx)
		{
			if (DetachedPartIndices.Contains(PartIdx))
			{
				continue;
			}
			const FVehicleDetachablePartSpec& Spec = ActiveProfile.DetachableParts[PartIdx];
			if (!IsValid(Spec.PartMesh))
			{
				continue;
			}

			const FString PartLower = Spec.PartName.ToString().ToLower();
			if (PartLower.Contains(TEXT("wheel")) && !EffectiveCfg.bAllowWheelDetachment)
			{
				continue;
			}

			const float RequiredSpeedKmh = PartLower.Contains(TEXT("door"))
				? EffectiveCfg.MinDoorDetachSpeedKmh
				: EffectiveCfg.MinPartDetachSpeedKmh;
			if (ImpactSpeedKmh < RequiredSpeedKmh)
			{
				continue;
			}

			const float DistToImpact = static_cast<float>(FVector::Dist(Spec.LocalOffset, ImpactPosCS));
			if (DistToImpact <= Spec.TriggerRadiusCm)
			{
				Candidates.Emplace(DistToImpact, PartIdx);
			}
		}

		Candidates.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B)
		{
			return A.Key < B.Key;
		});

		for (const TPair<float, int32>& Cand : Candidates)
		{
			if (DetachedPartIndices.Num() >= EffectiveCfg.MaxDetachedPartsPerVehicle)
			{
				break;
			}
			DetachedPartIndices.Add(Cand.Value);
			SpawnDetachedPartActor(Cand.Value, SafeImpulseWorld, ImpactSpeedCmPerSec);
		}
	}

	// 4. 碎玻璃飞溅特效、撞击音效与引擎盖冒烟
	if (bAllowVisualAndAudioFX && CrashSubsystem)
	{
		CrashSubsystem->TriggerImpactFXAndAudio(
			ImpactPointWorld,
			SafeImpulseWorld,
			ImpactSpeedCmPerSec,
			GetRootChassisBox()->GetPhysicsLinearVelocity());
	}

	if (!bHoodSmokeActivated
		&& EffectiveCfg.bEnableHoodSmoke
		&& ImpactSpeedKmh >= EffectiveCfg.MinHoodSmokeSpeedKmh)
	{
		ActivateHoodSmoke();
	}
}

void ATrafficCrashVehicleActor::ApplyAccumulatedBoneTransforms(
	UPoseableMeshComponent* MeshComp,
	const TArray<FVehicleDeformBoneState>& Bones)
{
	if (!MeshComp || Bones.IsEmpty())
	{
		return;
	}

	// CacheDeformableBonesFromRefSkeleton 已按 RefSkeleton 父子顺序排列，依次设置 ComponentSpace 不会产生父骨反冲覆盖
	for (const FVehicleDeformBoneState& Bone : Bones)
	{
		if (Bone.bHidden)
		{
			FTransform HiddenXf = Bone.RefTransformCS;
			HiddenXf.SetScale3D(FVector(0.001, 0.001, 0.001));
			MeshComp->SetBoneTransformByName(Bone.BoneName, HiddenXf, EBoneSpaces::ComponentSpace);
			continue;
		}

		if (Bone.AccumulatedOffsetCS.IsNearlyZero(0.01f) && Bone.AccumulatedRotDelta.IsNearlyZero(0.01f))
		{
			continue;
		}

		FTransform NewCS = Bone.RefTransformCS;
		NewCS.SetLocation(Bone.RefTransformCS.GetLocation() + Bone.AccumulatedOffsetCS);
		NewCS.SetRotation((Bone.AccumulatedRotDelta.Quaternion() * Bone.RefTransformCS.GetRotation()).GetNormalized());
		MeshComp->SetBoneTransformByName(Bone.BoneName, NewCS, EBoneSpaces::ComponentSpace);
	}
	MeshComp->RefreshBoneTransforms();
}

void ATrafficCrashVehicleActor::SpawnDetachedPartActor(
	const int32 PartIdx,
	const FVector& ImpulseDirWorld,
	const float ImpactSpeedCmPerSec)
{
	UWorld* World = GetWorld();
	if (!World || !ActiveProfile.DetachableParts.IsValidIndex(PartIdx))
	{
		return;
	}

	const FVehicleDetachablePartSpec& Spec = ActiveProfile.DetachableParts[PartIdx];
	if (!IsValid(Spec.PartMesh))
	{
		return;
	}

	// 隐藏内车架与外壳网格上对应部位的骨骼或静态后备轮
	if (!Spec.HideBoneName.IsNone())
	{
		const FString HidePrefix = Spec.HideBoneName.ToString();
		auto HideMatchingBones = [&](UPoseableMeshComponent* MeshComp, TArray<FVehicleDeformBoneState>& Bones)
		{
			bool bHidAny = false;
			for (FVehicleDeformBoneState& Bone : Bones)
			{
				if (Bone.BoneName == Spec.HideBoneName || Bone.BoneName.ToString().StartsWith(HidePrefix))
				{
					Bone.bHidden = true;
					bHidAny = true;
				}
			}
			if (bHidAny)
			{
				ApplyAccumulatedBoneTransforms(MeshComp, Bones);
			}
			else if (MeshComp && MeshComp->GetSkinnedAsset())
			{
				MeshComp->SetBoneScaleByName(Spec.HideBoneName, FVector(0.001, 0.001, 0.001), EBoneSpaces::ComponentSpace);
			}
		};
		HideMatchingBones(DeformableMesh, DeformableBones);
		HideMatchingBones(ExteriorDeformableMesh, ExteriorDeformableBones);
	}

	const FTransform MeshWorldTransform = DeformableMesh->GetComponentTransform();
	const FVector PartWorldPos = MeshWorldTransform.TransformPosition(Spec.LocalOffset);
	const FRotator PartWorldRot = MeshWorldTransform.GetRotation().Rotator();

	// 若挂了静态补轮且此次脱落的是车轮，同步隐藏对应位置最近补轮
	const FString PartLower = Spec.PartName.ToString().ToLower();
	if (PartLower.Contains(TEXT("wheel")) && !FallbackWheelComponents.IsEmpty())
	{
		for (UStaticMeshComponent* WheelComp : FallbackWheelComponents)
		{
			if (IsValid(WheelComp) && FVector::Dist(WheelComp->GetComponentLocation(), PartWorldPos) < 45.0f)
			{
				WheelComp->SetVisibility(false);
			}
		}
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AStaticMeshActor* DebrisActor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), PartWorldPos, PartWorldRot, Params);
	if (!DebrisActor)
	{
		return;
	}

	UStaticMeshComponent* SM = DebrisActor->GetStaticMeshComponent();
	DebrisActor->SetMobility(EComponentMobility::Movable);
	SM->SetStaticMesh(Spec.PartMesh);
	SM->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	SM->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	SM->SetSimulatePhysics(true);
	SM->SetMassOverrideInKg(NAME_None, 24.0f, true);

	FRandomStream Rng(static_cast<int32>(DeterministicSeed + static_cast<uint32>(PartIdx) * 31337u));
	const FVector OutwardDir = (PartWorldPos - RootChassisBox->GetComponentLocation()).GetSafeNormal(UE_SMALL_NUMBER, ImpulseDirWorld);
	const float EjectSpeed = FMath::Clamp(ImpactSpeedCmPerSec * 0.65f, 220.0f, 950.0f);
	const FVector LaunchVel = (OutwardDir * 0.65f + ImpulseDirWorld * 0.35f + FVector(0.0, 0.0, 0.55f)).GetSafeNormal() * EjectSpeed
		+ FVector(Rng.FRandRange(-90.0f, 90.0f), Rng.FRandRange(-90.0f, 90.0f), Rng.FRandRange(60.0f, 180.0f));
	SM->SetPhysicsLinearVelocity(LaunchVel);
	SM->SetPhysicsAngularVelocityInRadians(FVector(
		Rng.FRandRange(-9.0f, 9.0f),
		Rng.FRandRange(-9.0f, 9.0f),
		Rng.FRandRange(-9.0f, 9.0f)));

	if (CrashSubsystem)
	{
		CrashSubsystem->RegisterDebrisActor(DebrisActor);
	}
}

void ATrafficCrashVehicleActor::ActivateHoodSmoke()
{
	if (bHoodSmokeActivated || !HoodSmokeComponent)
	{
		return;
	}
	bHoodSmokeActivated = true;
	if (HoodSmokeComponent->GetAsset())
	{
		HoodSmokeComponent->Activate(true);
	}
}

void ATrafficCrashVehicleActor::HandleChassisHit(
	UPrimitiveComponent* HitComponent,
	AActor* OtherActor,
	UPrimitiveComponent* OtherComp,
	const FVector NormalImpulse,
	const FHitResult& Hit)
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	const double Now = World->GetTimeSeconds();
	if (Now - LastHitProcessTime < SecondaryHitCooldownSec)
	{
		return;
	}

	const float Mass = FMath::Max(250.0f, ActiveProfile.MassKg);
	const float ApproxSpeedCmPerSec = static_cast<float>(NormalImpulse.Size() / Mass);
	if (ApproxSpeedCmPerSec < 160.0f)
	{
		return;
	}

	LastHitProcessTime = Now;
	const FVector ImpulseDir = NormalImpulse.GetSafeNormal(UE_SMALL_NUMBER, -Hit.ImpactNormal);
	ApplyImpactDamage(Hit.ImpactPoint, ImpulseDir, ApproxSpeedCmPerSec, /*bAllowVisualAndAudioFX=*/true);
}

int32 ATrafficCrashVehicleActor::GetDeformedBoneCount() const
{
	int32 Count = 0;
	for (const FVehicleDeformBoneState& Bone : DeformableBones)
	{
		if (!Bone.AccumulatedOffsetCS.IsNearlyZero(0.1f))
		{
			++Count;
		}
	}
	for (const FVehicleDeformBoneState& Bone : ExteriorDeformableBones)
	{
		if (!Bone.AccumulatedOffsetCS.IsNearlyZero(0.1f))
		{
			++Count;
		}
	}
	return Count;
}
