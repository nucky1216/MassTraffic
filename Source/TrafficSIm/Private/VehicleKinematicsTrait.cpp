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
		Fragment.bAckermannLaneChangeActive = false;
		Fragment.AckermannSteerAngleRad = 0.0f;
		Fragment.AckermannActiveElapsedSec = 0.0f;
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

	// 2. 前轮转向偏角：优先使用近景阿克曼物理显式转角；否则按前轴切线与车身夹角求解；静止等灯保持当前打轮角
	if (Input.bHasExplicitSteerAngle)
	{
		const float ClampedExplicit = FMath::Clamp(Input.ExplicitSteerAngleRad, -MaxSteerRad, MaxSteerRad);
		if (!Fragment.bInitialized || Dt <= KINDA_SMALL_NUMBER)
		{
			Fragment.FrontSteerAngle = ClampedExplicit;
			Fragment.PrevFrontSteerAngle = ClampedExplicit;
		}
		else
		{
			const float Alpha = FMath::Clamp(1.0f - FMath::Exp(-(SteerInterpSpeed * 1.5f) * Dt), 0.0f, 1.0f);
			Fragment.FrontSteerAngle = FMath::Lerp(Fragment.FrontSteerAngle, ClampedExplicit, Alpha);
		}
	}
	else if (!Input.FrontAxleTangent.IsNearlyZero() && !Input.BodyForward.IsNearlyZero() && !Input.BodyRight.IsNearlyZero())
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

void FVehicleKinematicsSolver::BeginAckermannTrackingFromTransform(
	FVehicleKinematicsFragment& Fragment,
	const FTransform& CurrentGroundTransform,
	const float WheelbaseCm)
{
	const float SafeWB = FMath::Clamp(WheelbaseCm, 120.0f, 800.0f);
	const FVector BodyFwd2D = CurrentGroundTransform.GetUnitAxis(EAxis::X).GetSafeNormal2D(UE_SMALL_NUMBER, FVector::ForwardVector);
	Fragment.AckermannHeadingYawRad = FMath::Atan2(BodyFwd2D.Y, BodyFwd2D.X);
	Fragment.AckermannRearAxlePos = CurrentGroundTransform.GetLocation() - BodyFwd2D * (SafeWB * 0.5f);
	Fragment.AckermannSteerAngleRad = Fragment.FrontSteerAngle;
	Fragment.AckermannActiveElapsedSec = 0.0f;
	Fragment.bAckermannLaneChangeActive = true;
}

FAckermannLaneChangeStepOutput FVehicleKinematicsSolver::StepAckermannPurePursuit(
	FVehicleKinematicsFragment& Fragment,
	const FAckermannLaneChangeStepInput& Input)
{
	FAckermannLaneChangeStepOutput Out;

	const float Dt = FMath::Max(0.0f, Input.DeltaTime);
	const float SafeWB = FMath::Clamp(Input.WheelbaseCm, 120.0f, 800.0f);
	const float HalfWB = SafeWB * 0.5f;
	const float MaxSteer = FMath::Clamp(Input.MaxSteerAngleRad, FMath::DegreesToRadians(10.0f), FMath::DegreesToRadians(55.0f));
	const float MaxSteerRate = FMath::Max(0.25f, Input.MaxSteerRateRadPerSec);
	const FVector SafeLaneFwd = Input.LaneForwardDir.GetSafeNormal2D(UE_SMALL_NUMBER, FVector::ForwardVector);
	const FVector SafeLaneUp = Input.LaneUpDir.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	const FVector SafeLaneRight(-SafeLaneFwd.Y, SafeLaneFwd.X, 0.0);

	// 1. 计算目标前瞻点在后轴局部坐标系下的横向偏移，应用 Pure Pursuit 精确曲率公式
	const float CurYaw = Fragment.AckermannHeadingYawRad;
	const float CosYaw = FMath::Cos(CurYaw);
	const float SinYaw = FMath::Sin(CurYaw);
	const FVector CurFwd2D(CosYaw, SinYaw, 0.0);
	const FVector CurRight2D(-SinYaw, CosYaw, 0.0); // UE 左手坐标系：Yaw 增大顺时针向右，+Y 为车身右侧

	const FVector ToAim2D(
		Input.AimWorldPos.X - Fragment.AckermannRearAxlePos.X,
		Input.AimWorldPos.Y - Fragment.AckermannRearAxlePos.Y,
		0.0);
	const float AimDistSq = FMath::Max(10000.0f, static_cast<float>(ToAim2D.SizeSquared()));
	const float LocalRightOffset = static_cast<float>(FVector::DotProduct(ToAim2D, CurRight2D));

	// Pure Pursuit: curvature kappa = 2 * y_local / Ld^2 -> delta = atan(L * kappa)
	const float Curvature = (2.0f * LocalRightOffset) / AimDistSq;
	const float DesiredSteerRad = FMath::Clamp(FMath::Atan(SafeWB * Curvature), -MaxSteer, MaxSteer);

	// 2. 真实方向盘转向角速率限幅（仅当车轮滚动时推进打轮，静止时保持当前已打方向）
	const float RawStepDist = FMath::Max(0.0f, Input.SpeedCmPerSec) * Dt;
	if (Dt > KINDA_SMALL_NUMBER && Input.SpeedCmPerSec >= 10.0f)
	{
		const float MaxDeltaSteer = MaxSteerRate * Dt;
		const float SteerDiff = FMath::Clamp(DesiredSteerRad - Fragment.AckermannSteerAngleRad, -MaxDeltaSteer, MaxDeltaSteer);
		Fragment.AckermannSteerAngleRad = FMath::Clamp(Fragment.AckermannSteerAngleRad + SteerDiff, -MaxSteer, MaxSteer);
	}

	// 3. 弧长补偿：由于 S 弯弧长略长于直线投影，若后轴中心投影相对逻辑车位存在纵向滞后/超前，
	//    通过温和缩放沿后轴滚行弧长（0.85x ~ 1.20x，且单步绝不超调）在纯零侧滑积分内平滑抹平，避免拖尾与交接跳变
	float EffectiveStepDist = RawStepDist;
	if (RawStepDist > KINDA_SMALL_NUMBER && Input.MaxLongitudinalLagCm > 10.0f)
	{
		const FVector CurCenterPos = Fragment.AckermannRearAxlePos + CurFwd2D * HalfWB;
		const float LongLagCm = static_cast<float>(FVector::DotProduct(Input.LaneCenterWorldPos - CurCenterPos, SafeLaneFwd));
		const float RampRefCm = FMath::Max(40.0f, Input.MaxLongitudinalLagCm * 0.5f);
		if (LongLagCm > 5.0f)
		{
			const float Ramp = FMath::Clamp(LongLagCm / RampRefCm, 0.0f, 1.0f);
			const float CatchupScale = FMath::Lerp(1.04f, 1.20f, Ramp);
			const float MaxExtraDist = FMath::Min(RawStepDist * (CatchupScale - 1.0f), LongLagCm);
			EffectiveStepDist = RawStepDist + MaxExtraDist;
		}
		else if (LongLagCm < -5.0f)
		{
			const float Ramp = FMath::Clamp((-LongLagCm) / RampRefCm, 0.0f, 1.0f);
			const float SlowScale = FMath::Lerp(0.96f, 0.85f, Ramp);
			const float MaxTrimDist = FMath::Min(RawStepDist * (1.0f - SlowScale), -LongLagCm);
			EffectiveStepDist = FMath::Max(0.0f, RawStepDist - MaxTrimDist);
		}
	}

	// 4. 精确圆弧阿克曼自行车积分（零侧滑非完整约束：后轴严格沿车身朝向滚动）
	if (EffectiveStepDist > KINDA_SMALL_NUMBER)
	{
		const float TanDelta = FMath::Tan(Fragment.AckermannSteerAngleRad);
		const float DeltaYaw = (EffectiveStepDist / SafeWB) * TanDelta;
		const float MidYaw = CurYaw + DeltaYaw * 0.5f;
		const FVector StepDir(FMath::Cos(MidYaw), FMath::Sin(MidYaw), 0.0);

		Fragment.AckermannRearAxlePos.X += StepDir.X * EffectiveStepDist;
		Fragment.AckermannRearAxlePos.Y += StepDir.Y * EffectiveStepDist;
		Fragment.AckermannHeadingYawRad = FMath::UnwindRadians(CurYaw + DeltaYaw);
	}

	// 垂向 Z 紧贴目标路面高度（斜坡/高架平滑贴地）
	Fragment.AckermannRearAxlePos.Z = Input.LaneCenterWorldPos.Z;
	// 仅在车辆真正向前滚动时推进有效追踪时长；红灯驻停或排队静止期间绝不消耗计时，严防中途踢出阿克曼造成绕中心点原地转正
	if (EffectiveStepDist > 1.0f)
	{
		Fragment.AckermannActiveElapsedSec += Dt;
	}

	// 5. 由真实后轴坐标 + 航向还原车身中心世界变换
	const FVector NewFwd(FMath::Cos(Fragment.AckermannHeadingYawRad), FMath::Sin(Fragment.AckermannHeadingYawRad), 0.0);
	const FVector NewCenterPos(
		Fragment.AckermannRearAxlePos.X + NewFwd.X * HalfWB,
		Fragment.AckermannRearAxlePos.Y + NewFwd.Y * HalfWB,
		Input.LaneCenterWorldPos.Z);

	FQuat BodyRot;
	if (FMath::Abs(FVector::DotProduct(NewFwd, SafeLaneUp)) > 0.99f)
	{
		BodyRot = FRotationMatrix::MakeFromX(NewFwd).ToQuat().GetNormalized();
	}
	else
	{
		BodyRot = FRotationMatrix::MakeFromXZ(NewFwd, SafeLaneUp).ToQuat().GetNormalized();
	}

	Out.BodyGroundTransform = FTransform(BodyRot, NewCenterPos, FVector::OneVector);
	Out.AppliedSteerAngleRad = Fragment.AckermannSteerAngleRad;

	// 6. 评估距目标车道中心线的横向、纵向与航向误差，严格收紧收敛判据以确保无感零旋转跳变交接
	const FVector CenterDelta = NewCenterPos - Input.LaneCenterWorldPos;
	Out.LateralErrorCm = static_cast<float>(FMath::Abs(FVector::DotProduct(CenterDelta, SafeLaneRight)));
	Out.LongitudinalErrorCm = static_cast<float>(FMath::Abs(FVector::DotProduct(CenterDelta, SafeLaneFwd)));
	const float LaneYaw = FMath::Atan2(SafeLaneFwd.Y, SafeLaneFwd.X);
	Out.HeadingErrorRad = FMath::Abs(FMath::FindDeltaAngleRadians(Fragment.AckermannHeadingYawRad, LaneYaw));
	Out.bConvergedToLane = (Out.LateralErrorCm <= 3.0f)
		&& (Out.LongitudinalErrorCm <= 15.0f)
		&& (Out.HeadingErrorRad <= FMath::DegreesToRadians(0.8f))
		&& (FMath::Abs(Fragment.AckermannSteerAngleRad) <= FMath::DegreesToRadians(1.5f));

	return Out;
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
