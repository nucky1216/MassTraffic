#include "VehicleKinematicsTrait.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/PlatformCrt.h"
#include "IntersectionConflictSolver.h"
#include "MassEntityManager.h"
#include "MassEntityTemplateRegistry.h"
#include "MassEntityUtils.h"
#include "MassLODTypes.h"
#include "MassRepresentationSubsystem.h"
#include "MassRepresentationTypes.h"
#include "VehicleKinematicsFragment.h"

namespace
{
	constexpr float SteerInterpSpeed = 12.0f;
	constexpr float SuspensionInterpSpeed = 9.0f;
	constexpr float MaxPitchDeg = 2.8f;
	constexpr float MaxRollDeg = 3.5f;

	uint32 ComputeWheelRigHash(const FVehicleWheelRigSharedFragment& Rig)
	{
		uint32 Hash = PointerHash(Rig.WheelMesh.Get());
		Hash = HashCombine(Hash, GetTypeHash(Rig.BaseWheelRadiusCm));
		Hash = HashCombine(Hash, GetTypeHash(Rig.BaseWheelWidthCm));
		Hash = HashCombine(Hash, GetTypeHash(Rig.SuspensionPivotZCm));
		Hash = HashCombine(Hash, GetTypeHash(Rig.WheelMaxLODSignificance));
		Hash = HashCombine(Hash, GetTypeHash(Rig.bCastWheelShadows));
		Hash = HashCombine(Hash, GetTypeHash(Rig.bEnableBodySuspension));
		Hash = HashCombine(Hash, GetTypeHash(Rig.WheelMounts.Num()));
		for (const FVehicleWheelMount& Mount : Rig.WheelMounts)
		{
			Hash = HashCombine(Hash, GetTypeHash(Mount.LocalOffset));
			Hash = HashCombine(Hash, GetTypeHash(Mount.RadiusCm));
			Hash = HashCombine(Hash, GetTypeHash(Mount.WidthCm));
			Hash = HashCombine(Hash, GetTypeHash(Mount.bSteerable));
			Hash = HashCombine(Hash, GetTypeHash(Mount.bRightSide));
		}
		Hash = HashCombine(Hash, PointerHash(Rig.CrashProfile.DestructibleMesh.Get()));
		Hash = HashCombine(Hash, PointerHash(Rig.CrashProfile.ExteriorDestructibleMesh.Get()));
		Hash = HashCombine(Hash, PointerHash(Rig.CrashProfile.FallbackStaticMesh.Get()));
		Hash = HashCombine(Hash, PointerHash(Rig.CrashProfile.TransparentGlassMesh.Get()));
		Hash = HashCombine(Hash, GetTypeHash(Rig.CrashProfile.ChassisBoxExtent));
		Hash = HashCombine(Hash, GetTypeHash(Rig.CrashProfile.MassKg));
		Hash = HashCombine(Hash, GetTypeHash(Rig.CrashProfile.bAttachFallbackWheels));
		Hash = HashCombine(Hash, GetTypeHash(Rig.CrashProfile.DetachableParts.Num()));
		for (const FVehicleDetachablePartSpec& Part : Rig.CrashProfile.DetachableParts)
		{
			Hash = HashCombine(Hash, GetTypeHash(Part.PartName));
			Hash = HashCombine(Hash, PointerHash(Part.PartMesh.Get()));
		}
		Hash = HashCombine(Hash, GetTypeHash(Rig.CollisionBoundingRadiusCm));
		Hash = HashCombine(Hash, GetTypeHash(Rig.CollisionHull2D.Num()));
		for (const FVector2D& Pt : Rig.CollisionHull2D)
		{
			Hash = HashCombine(Hash, GetTypeHash(Pt));
		}
		return Hash;
	}
}

void FVehicleKinematicsSolver::StepKinematics(FVehicleKinematicsFragment& Fragment, const FVehicleKinematicsEvalInput& Input)
{
	const float Dt = FMath::Max(0.0f, Input.DeltaTime);

	if (Fragment.bInitialized)
	{
		Fragment.PrevWheelRollAngle = Fragment.WheelRollAngle;
		Fragment.PrevFrontSteerAngle = Fragment.FrontSteerAngle;
	}

	if (!Input.bActiveKinematicsLOD)
	{
		// 非近景 LOD：清空动态倾角/转向，保持车轮角度稳定避免回归近景时产生瞬变速度矢量
		Fragment.FrontSteerAngle = 0.0f;
		Fragment.PrevFrontSteerAngle = 0.0f;
		Fragment.PrevWheelRollAngle = Fragment.WheelRollAngle;
		Fragment.PitchAngle = 0.0f;
		Fragment.RollAngle = 0.0f;
		Fragment.LightFlags = 0;
		Fragment.PrevSpeedCmPerSec = Input.SpeedCmPerSec;
		Fragment.PrevHeadingYawRad = Input.CurrentHeadingYawRad;
		Fragment.bInitialized = true;
		return;
	}

	const float SafeRadius = FMath::Max(10.0f, Fragment.WheelRadiusCm);
	const float MaxSteerRad = FMath::DegreesToRadians(FMath::Clamp(Fragment.MaxSteerAngleDeg, 5.0f, 60.0f));

	// 1. 车轮前滚积分（通过增量保存 PrevWheelRollAngle 再累加并折叠，避免跨 2PI 跳变导致速度矢量抖动）
	if (Dt > KINDA_SMALL_NUMBER && Input.SpeedCmPerSec > KINDA_SMALL_NUMBER)
	{
		const float DeltaAngle = (Input.SpeedCmPerSec * Dt) / SafeRadius;
		// 注意：为了保证 TSR PrevTransform 速度连续，PrevWheelRollAngle 直接等于本帧减去 DeltaAngle 的连续角
		float NextRoll = FMath::Fmod(Fragment.WheelRollAngle + DeltaAngle, UE_TWO_PI);
		if (NextRoll < 0.0f)
		{
			NextRoll += UE_TWO_PI;
		}
		Fragment.WheelRollAngle = NextRoll;
		Fragment.PrevWheelRollAngle = Fragment.bInitialized ? (NextRoll - DeltaAngle) : NextRoll;
	}

	// 2. 前轮转向偏角：仅当提供有效前轴切线时更新目标；静止等灯时保留当前已打轮角度
	if (!Input.FrontAxleTangent.IsNearlyZero() && !Input.BodyForward.IsNearlyZero() && !Input.BodyRight.IsNearlyZero())
	{
		const FVector SafeTangent = Input.FrontAxleTangent.GetSafeNormal();
		const FVector SafeFwd = Input.BodyForward.GetSafeNormal();
		const FVector SafeRight = Input.BodyRight.GetSafeNormal();
		const float DotFwd = FVector::DotProduct(SafeTangent, SafeFwd);
		const float DotRight = FVector::DotProduct(SafeTangent, SafeRight);
		const float RawSteerRad = FMath::Clamp(FMath::Atan2(DotRight, DotFwd), -MaxSteerRad, MaxSteerRad);

		if (!Fragment.bInitialized || Dt <= KINDA_SMALL_NUMBER)
		{
			Fragment.FrontSteerAngle = RawSteerRad;
			Fragment.PrevFrontSteerAngle = RawSteerRad;
		}
		else
		{
			const float Alpha = FMath::Clamp(1.0f - FMath::Exp(-SteerInterpSpeed * Dt), 0.0f, 1.0f);
			Fragment.FrontSteerAngle = FMath::Lerp(Fragment.FrontSteerAngle, RawSteerRad, Alpha);
		}
	}

	// 3. 纵向加速度 -> 车身俯仰 (Pitch) & 横向向心加速度 -> 车身侧倾 (Roll)
	float AccelLong = 0.0f;
	float TargetPitch = 0.0f;
	float TargetRoll = 0.0f;
	if (Fragment.bInitialized && Dt > KINDA_SMALL_NUMBER)
	{
		AccelLong = (Input.SpeedCmPerSec - Fragment.PrevSpeedCmPerSec) / Dt;
		const float MaxPitchRad = FMath::DegreesToRadians(MaxPitchDeg);
		TargetPitch = FMath::Clamp(-AccelLong * Input.PitchGain, -MaxPitchRad, MaxPitchRad);

		const float DeltaYaw = FMath::FindDeltaAngleRadians(Fragment.PrevHeadingYawRad, Input.CurrentHeadingYawRad);
		const float YawRate = DeltaYaw / Dt;
		const float AccelLat = Input.SpeedCmPerSec * YawRate;
		const float MaxRollRad = FMath::DegreesToRadians(MaxRollDeg);
		TargetRoll = FMath::Clamp(AccelLat * Input.RollGain, -MaxRollRad, MaxRollRad);
	}

	if (!Fragment.bInitialized || Dt <= KINDA_SMALL_NUMBER)
	{
		Fragment.PitchAngle = TargetPitch;
		Fragment.RollAngle = TargetRoll;
	}
	else
	{
		const float SuspAlpha = FMath::Clamp(1.0f - FMath::Exp(-SuspensionInterpSpeed * Dt), 0.0f, 1.0f);
		Fragment.PitchAngle = FMath::Lerp(Fragment.PitchAngle, TargetPitch, SuspAlpha);
		Fragment.RollAngle = FMath::Lerp(Fragment.RollAngle, TargetRoll, SuspAlpha);
	}

	// 4. 车灯状态标志
	uint8 NextLights = static_cast<uint8>(EVehicleLightFlags::None);
	if (Input.bWaitingForSignal || Input.bHasCollided || AccelLong < -40.0f || Input.SpeedCmPerSec < 15.0f)
	{
		NextLights |= static_cast<uint8>(EVehicleLightFlags::Brake);
	}
	if ((Input.TurnHintFlags & static_cast<uint8>(EVehicleLightFlags::LeftTurn)) != 0 || Fragment.FrontSteerAngle < -0.10f)
	{
		NextLights |= static_cast<uint8>(EVehicleLightFlags::LeftTurn);
	}
	if ((Input.TurnHintFlags & static_cast<uint8>(EVehicleLightFlags::RightTurn)) != 0 || Fragment.FrontSteerAngle > 0.10f)
	{
		NextLights |= static_cast<uint8>(EVehicleLightFlags::RightTurn);
	}
	Fragment.LightFlags = NextLights;

	Fragment.PrevSpeedCmPerSec = Input.SpeedCmPerSec;
	Fragment.PrevHeadingYawRad = Input.CurrentHeadingYawRad;
	if (!Fragment.bInitialized)
	{
		Fragment.PrevWheelRollAngle = Fragment.WheelRollAngle;
		Fragment.PrevFrontSteerAngle = Fragment.FrontSteerAngle;
		Fragment.bInitialized = true;
	}
}

FTransform FVehicleKinematicsSolver::ComputeWheelWorldTransform(
	const FTransform& GroundBodyTransform,
	const FVehicleWheelMount& Mount,
	const float BaseWheelRadiusCm,
	const float BaseWheelWidthCm,
	const float WheelRollAngleRad,
	const float FrontSteerAngleRad)
{
	const float SafeBaseR = FMath::Max(1.0f, BaseWheelRadiusCm);
	const float SafeBaseW = FMath::Max(1.0f, BaseWheelWidthCm);
	const float RadiusScale = FMath::Max(0.1f, Mount.RadiusCm / SafeBaseR);
	const float WidthScale = FMath::Max(0.1f, Mount.WidthCm / SafeBaseW);

	// 共享车轮网格默认外轮毂朝向 +Y；左侧轮先绕 Z 轴转 180° 使外轮毂朝向 -Y
	const FQuat SideFlip = Mount.bRightSide ? FQuat::Identity : FQuat(FVector::UpVector, UE_PI);
	// UE 左手系绕 +Y 正向旋转使顶部 (0,0,+R) 向 +X 向前滚动
	const FQuat SpinQuat(FVector::RightVector, WheelRollAngleRad);
	// UE 左手系绕 +Z 正向旋转使前端 (+R,0,0) 向 +Y 向右转向
	const FQuat SteerQuat = Mount.bSteerable ? FQuat(FVector::UpVector, FrontSteerAngleRad) : FQuat::Identity;

	const FQuat LocalRot = (SteerQuat * SpinQuat * SideFlip).GetNormalized();
	const FVector LocalScale(RadiusScale, WidthScale, RadiusScale);
	const FTransform WheelLocal(LocalRot, Mount.LocalOffset, LocalScale);
	return WheelLocal * GroundBodyTransform;
}

FTransform FVehicleKinematicsSolver::ApplyBodySuspensionTransform(
	const FTransform& GroundBodyTransform,
	const float PitchAngleRad,
	const float RollAngleRad,
	const float SuspensionPivotZCm)
{
	if (FMath::IsNearlyZero(PitchAngleRad, 1e-5f) && FMath::IsNearlyZero(RollAngleRad, 1e-5f))
	{
		return GroundBodyTransform;
	}

	const FVector Pivot(0.0, 0.0, static_cast<double>(SuspensionPivotZCm));
	const FQuat PitchQuat(FVector::RightVector, PitchAngleRad);
	const FQuat RollQuat(FVector::ForwardVector, RollAngleRad);
	const FQuat SuspQuat = (RollQuat * PitchQuat).GetNormalized();

	const FVector LocalTranslation = Pivot - SuspQuat.RotateVector(Pivot);
	const FTransform LocalSusp(SuspQuat, LocalTranslation, FVector::OneVector);
	return LocalSusp * GroundBodyTransform;
}

int32 FVehicleKinematicsSolver::MakeWheelInstanceId(const FMassEntityHandle EntityHandle, const int32 WheelIndex)
{
	const uint32 MaskedEntity = static_cast<uint32>(EntityHandle.Index) & 0x0FFFFFFFu;
	const uint32 MaskedWheel = static_cast<uint32>(WheelIndex) & 0x7u;
	return static_cast<int32>((MaskedEntity << 3) | MaskedWheel);
}

uint8 FVehicleKinematicsSolver::TurnFlagsFromZoneLaneSlotType(const FZoneLaneSlotType TurnType)
{
	switch (TurnType)
	{
	case FZoneLaneSlotType::LeftTurn:
	case FZoneLaneSlotType::TurnAround:
	case FZoneLaneSlotType::LeftTurnAround:
	case FZoneLaneSlotType::StraightLeft:
		return static_cast<uint8>(EVehicleLightFlags::LeftTurn);

	case FZoneLaneSlotType::RightTurn:
	case FZoneLaneSlotType::StraightRight:
		return static_cast<uint8>(EVehicleLightFlags::RightTurn);

	case FZoneLaneSlotType::LeftRight:
	case FZoneLaneSlotType::StrLeftRight:
	case FZoneLaneSlotType::StrLeftRightRound:
		return static_cast<uint8>(EVehicleLightFlags::LeftTurn | EVehicleLightFlags::RightTurn);

	default:
		return static_cast<uint8>(EVehicleLightFlags::None);
	}
}

void UVehicleKinematicsTrait::BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const
{
	FVehicleKinematicsFragment& Frag = BuildContext.AddFragment_GetRef<FVehicleKinematicsFragment>();
	Frag.WheelRadiusCm = FMath::Clamp(WheelRadiusCm, 10.0f, 120.0f);
	Frag.MaxSteerAngleDeg = FMath::Clamp(MaxSteerAngleDeg, 5.0f, 60.0f);

	int16 RegisteredWheelDescIndex = INDEX_NONE;
	if (!World.IsNetMode(NM_DedicatedServer) && IsValid(WheelMesh))
	{
		if (UMassRepresentationSubsystem* RepSubsystem = UWorld::GetSubsystem<UMassRepresentationSubsystem>(&World))
		{
			FStaticMeshInstanceVisualizationDesc WheelDesc;
			FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = WheelDesc.Meshes.AddDefaulted_GetRef();
			MeshDesc.Mesh = WheelMesh;
			MeshDesc.MinLODSignificance = float(EMassLOD::High);
			MeshDesc.MaxLODSignificance = float(EMassLOD::Max);
			MeshDesc.bCastShadows = bCastWheelShadows;
			MeshDesc.Mobility = EComponentMobility::Movable;
			MeshDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();
			RegisteredWheelDescIndex = RepSubsystem->FindOrAddStaticMeshDesc(WheelDesc);
		}
	}
	Frag.WheelStaticMeshDescIndex = RegisteredWheelDescIndex;

	if (!WheelMounts.IsEmpty() || !CollisionHull2D.IsEmpty() || IsValid(CrashProfile.DestructibleMesh) || IsValid(CrashProfile.FallbackStaticMesh))
	{
		FMassEntityManager& EntityManager = UE::Mass::Utils::GetEntityManagerChecked(World);
		FVehicleWheelRigSharedFragment Rig;
		Rig.WheelMesh = WheelMesh;
		Rig.WheelMounts = WheelMounts;
		Rig.BaseWheelRadiusCm = FMath::Clamp(BaseWheelRadiusCm, 10.0f, 120.0f);
		Rig.BaseWheelWidthCm = FMath::Clamp(BaseWheelWidthCm, 5.0f, 80.0f);
		Rig.SuspensionPivotZCm = FMath::Max(0.0f, SuspensionPivotZCm);
		Rig.WheelMaxLODSignificance = FMath::Clamp(WheelMaxLODSignificance, 0.5f, 10.0f);
		Rig.bCastWheelShadows = bCastWheelShadows;
		Rig.bEnableBodySuspension = bEnableBodySuspension;
		Rig.CrashProfile = CrashProfile;
		Rig.CollisionHull2D = CollisionHull2D;
		Rig.CollisionBoundingRadiusCm = (CollisionBoundingRadiusCm > 10.0f)
			? CollisionBoundingRadiusCm
			: FIntersectionConflictSolver::ComputeHullBoundingRadius2D(CollisionHull2D);

		const uint32 RigHash = ComputeWheelRigHash(Rig);
		const FConstSharedStruct SharedRig = EntityManager.GetOrCreateConstSharedFragmentByHash(RigHash, Rig);
		BuildContext.AddConstSharedFragment(SharedRig);
	}
}
