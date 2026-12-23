// Fill out your copyright notice in the Description page of Project Settings.


#include "SpeedControlProcessor.h"
#include "DrawDebugHelpers.h"
#include "HAL/IConsoleManager.h"
#include "IntersectionConflictSolver.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficCollisionCrashSubsystem.h"
#include "TrafficCrashVehicleTypes.h"
#include "TrafficTypes.h"
#include "VehicleKinematicsFragment.h"
#include "VehicleLaneChangeProcessor.h"
#include "ZoneGraphQuery.h"

namespace
{
	constexpr float KmhToCmPerSec = 100000.0f / 3600.0f;

	static TAutoConsoleVariable<int32> CVarTrafficSpeedUseSnapshotSignal(
		TEXT("TrafficSim.SpeedControl.UseSnapshotSignal"),
		1,
		TEXT("是否使用扁平信号快照与三态黄灯两难区控速 (1=启用, 0=回退到 QueryLaneOpenState)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSpeedComfortDecelCm(
		TEXT("TrafficSim.SpeedControl.ComfortDecelCm"),
		280.0f,
		TEXT("车辆舒适减速度 (cm/s^2)，同时用于动态制动视距计算"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSpeedMaxBrakeCm(
		TEXT("TrafficSim.SpeedControl.MaxBrakeDecelCm"),
		650.0f,
		TEXT("车辆极限紧急制动减速度 (cm/s^2)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficConflictEnableYield(
		TEXT("TrafficSim.Conflict.EnableYield"),
		1,
		TEXT("是否启用路口交叉冲突确定性礼让避让 (1=启用, 0=关闭)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficConflictSevereYieldProb(
		TEXT("TrafficSim.Conflict.SevereYieldProbability"),
		0.0f,
		TEXT("严重信号冲突（非对向直行/左转交叉）的默认礼让概率 [0.0, 1.0]，默认0.0以自然暴露碰撞事故"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficConflictDeadlockBreakWaitSec(
		TEXT("TrafficSim.Conflict.DeadlockBreakWaitSec"),
		2.5f,
		TEXT("面对核心区外静止车辆的最大冲突礼让等待秒数，超时后低优先级方自动破环放行"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficConflictMaxYieldWaitBeforeFreezeSec(
		TEXT("TrafficSim.Conflict.MaxYieldWaitBeforeFreezeSec"),
		8.0f,
		TEXT("单次冲突礼让停滞最大宽限秒数，超过或遇事故阻断后不再归入正常等灯而转入累加 FreezeTime"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficCollisionEnableOBB(
		TEXT("TrafficSim.Collision.EnableIntersectionOBB"),
		1,
		TEXT("是否启用路口内 2D OBB 碰撞事故检测 (1=启用, 0=关闭)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficCollisionDrawDebugMarker(
		TEXT("TrafficSim.Collision.DrawDebugMarker"),
		1,
		TEXT("是否在碰撞事故车辆上方绘制红色圆形警示标记 (1=启用, 0=关闭)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficCollisionDrawDebugHull(
		TEXT("TrafficSim.Collision.DrawDebugHull"),
		0,
		TEXT("是否绘制路口内车辆的腰线8顶点2D碰撞凸包轮廓 (1=启用, 0=关闭)"),
		ECVF_Default);
}

USpeedControlProcessor::USpeedControlProcessor() : EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("TrafficLightCountingProcessor")));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("CollectLaneVehiclesProcessor")));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("VehicleMovementProcessor")));
	bAutoRegisterWithProcessingPhases = false;
	// P0: 与 CollectLaneVehiclesProcessor 共享只读安全，消除对 LaneToEntitiesMap (TMap) 的工作线程竞态；P1 升级扁平只读占用桶后回归并行 Worker
	bRequiresGameThreadExecution = true;
}

void USpeedControlProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FVehicleKinematicsFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddConstSharedRequirement<FVehicleWheelRigSharedFragment>(EMassFragmentPresence::Optional);
}

void USpeedControlProcessor::Initialize(UObject& Owner)
{
	TrafficSimSubsystem = UWorld::GetSubsystem<UTrafficSimSubsystem>(GetWorld());
	if (!TrafficSimSubsystem)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("TrafficSimSubsystem is not initialized! Cannot execute SpeedControlProcessor."));
		return;
	}
	TrafficLightSubsystem = UWorld::GetSubsystem<UTrafficLightSubsystem>(GetWorld());
	if (!TrafficLightSubsystem)
	{
		UE_LOG(LogTrafficSim, Error, TEXT("TrafficLightSubsystem is not initialized! Cannot execute SpeedControlProcessor."));
		return;
	}
}

FSpeedControlEvalOutput USpeedControlProcessor::EvaluateVehicleSpeedControl(const FSpeedControlEvalInput& Input)
{
	FSpeedControlEvalOutput Out;
	Out.NewSpeedKmh = FMath::Max(0.0f, Input.CurrentSpeedKmh);
	Out.NewTargetSpeedKmh = Out.NewSpeedKmh;
	Out.NewSignalWaitTime = Input.CurrentSignalWaitTime;
	Out.NewFreezeTime = Input.CurrentFreezeTime;

	if (Input.DeltaTime <= KINDA_SMALL_NUMBER)
	{
		return Out;
	}

	const float aMaxCm = 220.0f;
	const float bComfortCm = FMath::Max(50.0f, CVarTrafficSpeedComfortDecelCm.GetValueOnAnyThread());
	const float bMaxBrakeCm = FMath::Max(bComfortCm, CVarTrafficSpeedMaxBrakeCm.GetValueOnAnyThread());
	const float s0Cm = 250.0f;
	const float TimeHeadway = 1.5f;
	const float Delta = 4.0f;
	const float ReactionTime = 0.4f;
	const float StopLineMarginCm = 120.0f;
	const float SenseExtraCm = 600.0f;

	const float vCm = FMath::Max(0.0f, Input.CurrentSpeedKmh) * KmhToCmPerSec;
	const float DesiredKmh = (Input.CruiseSpeedKmh > KINDA_SMALL_NUMBER)
		? Input.CruiseSpeedKmh
		: ((Input.MaxSpeedKmh > KINDA_SMALL_NUMBER) ? Input.MaxSpeedKmh : 40.0f);
	const float MaxKmh = (Input.MaxSpeedKmh > KINDA_SMALL_NUMBER) ? Input.MaxSpeedKmh : DesiredKmh;
	const float v0Cm = FMath::Max(50.0f, DesiredKmh * KmhToCmPerSec);
	const float MaxVCm = FMath::Max(v0Cm, MaxKmh * KmhToCmPerSec);

	// 1. 停止线净距与动态物理制动视距
	const float HalfVehLenCm = FMath::Max(0.0f, Input.VehicleLengthCm * 0.5f);
	const float DistToStopLineCm = Input.LeftDistanceCm - HalfVehLenCm;
	const float SenseDistCm = StopLineMarginCm + vCm * ReactionTime + (vCm * vCm) / (2.0f * bComfortCm) + SenseExtraCm;

	bool bShouldStopAtLine = false;
	if ((Input.NextLaneSignal == ELaneSignalState::Red || Input.NextLaneSignal == ELaneSignalState::Yellow)
		&& DistToStopLineCm > 0.0f
		&& DistToStopLineCm <= SenseDistCm)
	{
		if (Input.NextLaneSignal == ELaneSignalState::Yellow)
		{
			// 黄灯两难区：高速近停线来不及安全刹停则允许清空通过，否则平稳刹停
			const float MinBrakeDistCm = (vCm * vCm) / (2.0f * bMaxBrakeCm) + vCm * 0.25f;
			bShouldStopAtLine = !(vCm > 150.0f && DistToStopLineCm < MinBrakeDistCm);
		}
		else
		{
			bShouldStopAtLine = true;
		}
	}

	// 2. 在真实前车、虚拟停止线、交叉冲突礼让线、变道寻隙边界与主动拉链礼让之间选择最近的有效约束
	enum class EConstraintKind : uint8
	{
		None,
		StopLine,
		RealFront,
		ConflictYield,
		LaneChangeYield,
		CoopLaneChangeYield
	};

	EConstraintKind ActiveKind = EConstraintKind::None;
	float EffectiveGapCm = FLT_MAX;
	float EffectiveFrontVCm = 0.0f;

	auto TryPickConstraint = [&ActiveKind, &EffectiveGapCm, &EffectiveFrontVCm](
		const EConstraintKind Kind,
		const float RawGapCm,
		const float FrontVCm)
	{
		const float ClampedGap = FMath::Max(1.0f, RawGapCm);
		if (ActiveKind == EConstraintKind::None || ClampedGap < EffectiveGapCm)
		{
			ActiveKind = Kind;
			EffectiveGapCm = ClampedGap;
			EffectiveFrontVCm = FMath::Max(0.0f, FrontVCm);
		}
	};

	if (bShouldStopAtLine)
	{
		TryPickConstraint(EConstraintKind::StopLine, DistToStopLineCm - StopLineMarginCm, 0.0f);
	}
	if (Input.bHasRealFront)
	{
		TryPickConstraint(EConstraintKind::RealFront, Input.RealFrontGapCm, Input.RealFrontSpeedKmh * KmhToCmPerSec);
	}
	if (Input.bHasConflictYield)
	{
		TryPickConstraint(EConstraintKind::ConflictYield, Input.ConflictYieldGapCm, 0.0f);
	}
	if (Input.LaneChangeSlowdownGapCm >= 0.0f)
	{
		TryPickConstraint(EConstraintKind::LaneChangeYield, Input.LaneChangeSlowdownGapCm, 0.0f);
	}
	if (Input.bHasCoopLaneChangeYield)
	{
		TryPickConstraint(
			EConstraintKind::CoopLaneChangeYield,
			Input.CoopLaneChangeYieldGapCm,
			Input.CoopLaneChangeYieldFrontSpeedKmh * KmhToCmPerSec);
	}

	const bool bUseFrontConstraint = (ActiveKind != EConstraintKind::None);
	Out.bStopLineConstrained = (ActiveKind == EConstraintKind::StopLine);
	Out.bYieldingAtConflict = (ActiveKind == EConstraintKind::ConflictYield);
	Out.bYieldingForLaneChange = (ActiveKind == EConstraintKind::CoopLaneChangeYield);

	// 3. 统一 cm/s 量纲 IDM 控速 + 防穿透/防越线紧急制动护栏
	float AccelCm = aMaxCm * (1.0f - FMath::Pow(vCm / v0Cm, Delta));
	if (bUseFrontConstraint)
	{
		const float dvCm = vCm - EffectiveFrontVCm;
		float sStarCm = s0Cm + vCm * TimeHeadway + (vCm * dvCm) / (2.0f * FMath::Sqrt(aMaxCm * bComfortCm));
		sStarCm = FMath::Max(sStarCm, s0Cm);

		const float FreeTerm = 1.0f - FMath::Pow(vCm / v0Cm, Delta);
		const float InteractionTerm = FMath::Pow(sStarCm / EffectiveGapCm, 2.0f);
		AccelCm = aMaxCm * (FreeTerm - InteractionTerm);
	}
	// 主动拉链礼让前方为虚拟让行线（非实体墙），将减速度温和钳位在舒适制动附近，避免突兀抱死点头
	const float EffectiveMaxDecelCm = (ActiveKind == EConstraintKind::CoopLaneChangeYield)
		? FMath::Min(bMaxBrakeCm, bComfortCm * 1.15f)
		: bMaxBrakeCm;
	AccelCm = FMath::Clamp(AccelCm, -EffectiveMaxDecelCm, aMaxCm);

	float TargetVCm = FMath::Clamp(vCm + AccelCm * Input.DeltaTime, 0.0f, MaxVCm);

	if (ActiveKind == EConstraintKind::StopLine)
	{
		const float MinEmergencyStopDistCm = (vCm * vCm) / (2.0f * bMaxBrakeCm) + StopLineMarginCm;
		if (DistToStopLineCm <= MinEmergencyStopDistCm)
		{
			TargetVCm = FMath::Max(0.0f, vCm - bMaxBrakeCm * Input.DeltaTime);
		}
		const float SafeMaxStepVCm = FMath::Max(0.0f, DistToStopLineCm - StopLineMarginCm) / Input.DeltaTime;
		if (DistToStopLineCm <= MinEmergencyStopDistCm || TargetVCm * Input.DeltaTime > FMath::Max(0.0f, DistToStopLineCm - StopLineMarginCm))
		{
			TargetVCm = FMath::Min(TargetVCm, SafeMaxStepVCm);
		}
	}
	else if (ActiveKind == EConstraintKind::RealFront || ActiveKind == EConstraintKind::ConflictYield || ActiveKind == EConstraintKind::LaneChangeYield)
	{
		const float MinSafeGapCm = (ActiveKind == EConstraintKind::RealFront) ? 120.0f : 20.0f;
		const float RawGapCm = (ActiveKind == EConstraintKind::RealFront)
			? Input.RealFrontGapCm
			: ((ActiveKind == EConstraintKind::ConflictYield) ? Input.ConflictYieldGapCm : Input.LaneChangeSlowdownGapCm);
		if (RawGapCm <= MinSafeGapCm)
		{
			TargetVCm = (EffectiveFrontVCm <= 5.0f) ? 0.0f : FMath::Min(TargetVCm, EffectiveFrontVCm);
		}
		else
		{
			const float ExcessVCm = FMath::Max(0.0f, vCm - EffectiveFrontVCm);
			const float EmergencyDistCm = (ExcessVCm > 0.0f)
				? ((vCm * vCm - EffectiveFrontVCm * EffectiveFrontVCm) / (2.0f * bMaxBrakeCm) + MinSafeGapCm)
				: MinSafeGapCm;
			if (RawGapCm <= EmergencyDistCm)
			{
				const float EmergencyBrakeVCm = FMath::Max(EffectiveFrontVCm, vCm - bMaxBrakeCm * Input.DeltaTime);
				TargetVCm = FMath::Min(TargetVCm, EmergencyBrakeVCm);
			}
			const float AllowedAdvanceCm = FMath::Max(0.0f, RawGapCm - MinSafeGapCm) + EffectiveFrontVCm * Input.DeltaTime;
			const float SafeFollowStepVCm = AllowedAdvanceCm / Input.DeltaTime;
			if (TargetVCm * Input.DeltaTime > AllowedAdvanceCm)
			{
				TargetVCm = FMath::Min(TargetVCm, SafeFollowStepVCm);
			}
		}
	}

	float NewVCm = FMath::Clamp(TargetVCm, 0.0f, MaxVCm);
	if (bUseFrontConstraint && EffectiveFrontVCm <= 5.0f && NewVCm <= 15.0f && EffectiveGapCm <= s0Cm + 40.0f)
	{
		// 停靠死区抑制：在跟驰静止目标的最小安全间距附近消除 < 0.5km/h 的微弱蠕动
		NewVCm = 0.0f;
	}
	Out.NewTargetSpeedKmh = NewVCm / KmhToCmPerSec;
	Out.NewSpeedKmh = NewVCm / KmhToCmPerSec;

	// 4. 合法等灯/礼让计时与死锁滞留计时完全分离（冲突礼让超时或遇事故阻断后转入 FreezeTime）
	const bool bStopped = (NewVCm <= 10.0f);
	if (bStopped && Out.bYieldingAtConflict)
	{
		Out.NewConflictYieldWaitTime = Input.CurrentConflictYieldWaitTime + Input.DeltaTime;
	}
	else
	{
		Out.NewConflictYieldWaitTime = 0.0f;
	}

	const bool bYieldWithinPermissiveWindow = Out.bYieldingAtConflict
		&& !Input.bConflictBlockedByAccident
		&& (Input.MaxYieldWaitBeforeFreezeSec <= 0.0f || Out.NewConflictYieldWaitTime <= Input.MaxYieldWaitBeforeFreezeSec);

	// 严格区分：真实等红灯/跟停红灯车（记入 SignalWaitTime 与 HUD「等红灯」） vs 变道寻隙/拉链礼让短暂让停（绝不误标等红灯，避免屏蔽 SeekTime 超时破锁）
	const bool bTrueSignalWait = bStopped && (
		Out.bStopLineConstrained
		|| bYieldWithinPermissiveWindow
		|| (Input.bHasRealFront && !Out.bStopLineConstrained && Input.bRealFrontWaitingForSignal && Input.RealFrontGapCm <= s0Cm + 300.0f));

	const bool bLaneChangeWait = bStopped && (
		ActiveKind == EConstraintKind::LaneChangeYield
		|| Out.bYieldingForLaneChange);

	if (bTrueSignalWait)
	{
		Out.bWaitingForSignal = true;
		Out.bWaitingForLaneChange = false;
		Out.NewSignalWaitTime = Input.CurrentSignalWaitTime + Input.DeltaTime;
		Out.NewFreezeTime = 0.0f;
	}
	else if (bLaneChangeWait)
	{
		Out.bWaitingForSignal = false;
		Out.bWaitingForLaneChange = true;
		Out.NewFreezeTime = 0.0f;
	}
	else if (bStopped)
	{
		Out.bWaitingForSignal = false;
		Out.bWaitingForLaneChange = false;
		Out.NewFreezeTime = Input.CurrentFreezeTime + Input.DeltaTime;
	}
	else
	{
		Out.bWaitingForSignal = false;
		Out.bWaitingForLaneChange = false;
		Out.NewFreezeTime = 0.0f;
	}

	return Out;
}

void USpeedControlProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(USpeedControlProcessor_Execute);

	if (!TrafficSimSubsystem || !TrafficLightSubsystem)
	{
		return;
	}

	const float DeltaTime = Context.GetDeltaTimeSeconds();
	const bool bUseSnapshot = (CVarTrafficSpeedUseSnapshotSignal.GetValueOnGameThread() != 0);
	const bool bEnableYield = TrafficSimSubsystem->IsIntersectionConflictYieldEnabled()
		&& (CVarTrafficConflictEnableYield.GetValueOnGameThread() != 0);
	const float SevereYieldProb = FMath::Clamp(CVarTrafficConflictSevereYieldProb.GetValueOnGameThread(), 0.0f, 1.0f);
	const float DeadlockBreakWaitSec = FMath::Max(0.0f, CVarTrafficConflictDeadlockBreakWaitSec.GetValueOnGameThread());
	const float MaxYieldWaitBeforeFreezeSec = FMath::Max(0.0f, CVarTrafficConflictMaxYieldWaitBeforeFreezeSec.GetValueOnGameThread());
	const ETrafficCollisionDetectionMode CollisionMode = (CVarTrafficCollisionEnableOBB.GetValueOnGameThread() != 0)
		? TrafficSimSubsystem->GetEffectiveCollisionDetectionMode()
		: ETrafficCollisionDetectionMode::Off;
	const float AccidentClearDuration = TrafficSimSubsystem->GetAccidentClearDurationSeconds();
	const int32 ActiveRandomSeed = TrafficSimSubsystem->GetActiveRandomSeed();
	const FTrafficLaneChangeYieldConfig EffectiveCoopYieldConfig = TrafficSimSubsystem->GetEffectiveLaneChangeYieldConfig();
	const bool bEnableCoopLaneChangeYield = EffectiveCoopYieldConfig.bEnableCooperativeYield
		&& !TrafficSimSubsystem->ActiveLaneChangeYieldRequests.IsEmpty();
	const float GlobalCoopYieldProbOverride = TrafficSimSubsystem->GetGlobalLaneChangeYieldProbabilityOverride();
	const bool bDrawCollisionMarker = (CVarTrafficCollisionDrawDebugMarker.GetValueOnGameThread() != 0);
	const bool bDrawDebugHull = (CVarTrafficCollisionDrawDebugHull.GetValueOnGameThread() != 0);
	UWorld* OwnerWorld = GetWorld();
	UTrafficCollisionCrashSubsystem* CrashSubsystem = OwnerWorld ? UWorld::GetSubsystem<UTrafficCollisionCrashSubsystem>(OwnerWorld) : nullptr;

	// 1. 第一层按需门控：Off 直接 0 开销早退；AutoOnConflict 仅筛出存在相位冲突/低清空期/无信号控制且双车道均有车的冲突对
	TArray<const FIntersectionConflictPair*, TInlineAllocator<32>> ActiveCandidateConflicts;
	if (CollisionMode != ETrafficCollisionDetectionMode::Off && !TrafficSimSubsystem->IntersectionConflicts.IsEmpty())
	{
		for (const FIntersectionConflictPair& Conflict : TrafficSimSubsystem->IntersectionConflicts)
		{
			if (CollisionMode == ETrafficCollisionDetectionMode::AutoOnConflict
				&& TrafficLightSubsystem
				&& !TrafficLightSubsystem->DoesZoneNeedConflictCollisionCheck(Conflict.ZoneIndex))
			{
				continue;
			}
			const TArray<FLaneVehicle>* LaneAVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(Conflict.LaneA);
			const TArray<FLaneVehicle>* LaneBVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(Conflict.LaneB);
			if (!LaneAVehs || LaneAVehs->IsEmpty() || !LaneBVehs || LaneBVehs->IsEmpty())
			{
				continue;
			}
			ActiveCandidateConflicts.Add(&Conflict);
		}
	}

	// 2. 仅在存在活跃候选冲突对（或开启 DebugHull 线框可视化）时收集本帧实体可写 Fragment 与渲染位姿
	struct FCachedVehicleCrashLookup
	{
		FMassVehicleMovementFragment* Move = nullptr;
		FTransformFragment* Transform = nullptr;
		FVehicleKinematicsFragment* Kinematics = nullptr;
		const FVehicleWheelRigSharedFragment* WheelRig = nullptr;
	};
	TMap<FMassEntityHandle, FCachedVehicleCrashLookup> LiveVehiclesByHandle;
	if (!ActiveCandidateConflicts.IsEmpty() || bDrawDebugHull)
	{
		EntityQuery.ForEachEntityChunk(EntityManager, Context,
			[&LiveVehiclesByHandle](FMassExecutionContext& ExecContext)
			{
				TArrayView<FMassVehicleMovementFragment> MoveList = ExecContext.GetMutableFragmentView<FMassVehicleMovementFragment>();
				TArrayView<FTransformFragment> TransformList = ExecContext.GetMutableFragmentView<FTransformFragment>();
				TArrayView<FVehicleKinematicsFragment> KinList = ExecContext.GetMutableFragmentView<FVehicleKinematicsFragment>();
				const FVehicleWheelRigSharedFragment* Rig = ExecContext.GetConstSharedFragmentPtr<FVehicleWheelRigSharedFragment>();
				const bool bHasKin = !KinList.IsEmpty();

				const int32 Num = ExecContext.GetNumEntities();
				for (int32 i = 0; i < Num; ++i)
				{
					if (!MoveList[i].bPendingDestroy)
					{
						FCachedVehicleCrashLookup& Entry = LiveVehiclesByHandle.Add(ExecContext.GetEntity(i));
						Entry.Move = &MoveList[i];
						Entry.Transform = &TransformList[i];
						Entry.Kinematics = bHasKin ? &KinList[i] : nullptr;
						Entry.WheelRig = Rig;
					}
				}
			});

		auto ResolveHullAndRadius = [](
			const FCachedVehicleCrashLookup* Lookup,
			TArray<FVector2D, TInlineAllocator<12>>& TempFallbackHull,
			TConstArrayView<FVector2D>& OutHullView,
			float& OutRadiusCm)
		{
			if (Lookup && Lookup->WheelRig && Lookup->WheelRig->CollisionHull2D.Num() >= 3)
			{
				OutHullView = Lookup->WheelRig->CollisionHull2D;
				OutRadiusCm = (Lookup->WheelRig->CollisionBoundingRadiusCm > 10.0f)
					? Lookup->WheelRig->CollisionBoundingRadiusCm
					: FIntersectionConflictSolver::ComputeHullBoundingRadius2D(OutHullView);
				return;
			}
			TArray<FVector2D> Built;
			const float Len = (Lookup && Lookup->Move) ? Lookup->Move->VehicleLength : 420.0f;
			const float Wid = (Lookup && Lookup->Move) ? Lookup->Move->VehicleWidth : 190.0f;
			FIntersectionConflictSolver::BuildFallbackChamferedHull2D(Len, Wid, 0.0f, Built, OutRadiusCm);
			TempFallbackHull.Reset(Built.Num());
			TempFallbackHull.Append(Built);
			OutHullView = TempFallbackHull;
		};

		auto ResolveVisualPosePair = [](
			const FCachedVehicleCrashLookup* Lookup,
			FTransform& OutPrevXf,
			FTransform& OutCurXf)
		{
			if (Lookup && Lookup->Kinematics && Lookup->Kinematics->bHasGroundTransform)
			{
				OutCurXf = Lookup->Kinematics->GroundTransform;
				OutPrevXf = Lookup->Kinematics->PrevGroundTransform;
				return;
			}
			if (Lookup && Lookup->Transform && (!Lookup->Move || !Lookup->Move->bDetachedToCrashActor))
			{
				const FTransform CurT = Lookup->Transform->GetTransform();
				if (CurT.GetScale3D().X > 0.01)
				{
					OutCurXf = CurT;
					OutPrevXf = CurT;
					return;
				}
			}
			const FVector Pos = (Lookup && Lookup->Move) ? Lookup->Move->LaneLocation.Position : FVector::ZeroVector;
			const FVector Dir = (Lookup && Lookup->Move) ? Lookup->Move->LaneLocation.Direction.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector) : FVector::ForwardVector;
			OutCurXf = FTransform(Dir.ToOrientationQuat(), Pos, FVector::OneVector);
			OutPrevXf = OutCurXf;
		};

		// 调试可视化：绘制所有存活车辆的 2D 腰线碰撞凸包轮廓（绿色=正常，红色=已撞车）
		if (bDrawDebugHull && OwnerWorld && OwnerWorld->IsGameWorld())
		{
			for (const TPair<FMassEntityHandle, FCachedVehicleCrashLookup>& Pair : LiveVehiclesByHandle)
			{
				const FCachedVehicleCrashLookup& L = Pair.Value;
				if (!L.Move || L.Move->bDetachedToCrashActor)
				{
					continue;
				}
				FTransform PrevXf, CurXf;
				ResolveVisualPosePair(&L, PrevXf, CurXf);
				TArray<FVector2D, TInlineAllocator<12>> TmpHull;
				TConstArrayView<FVector2D> HullView;
				float RadiusCm = 0.0f;
				ResolveHullAndRadius(&L, TmpHull, HullView, RadiusCm);
				const FVector BasePos = CurXf.GetLocation();
				const FVector Fwd = CurXf.GetUnitAxis(EAxis::X);
				const FVector Right = CurXf.GetUnitAxis(EAxis::Y);
				const FColor LineCol = L.Move->bHasCollided ? FColor::Red : FColor::Green;
				const int32 N = HullView.Num();
				for (int32 k = 0; k < N; ++k)
				{
					const FVector2D& P0 = HullView[k];
					const FVector2D& P1 = HullView[(k + 1) % N];
					const FVector W0 = BasePos + Fwd * P0.X + Right * P0.Y + FVector(0.0, 0.0, 72.0);
					const FVector W1 = BasePos + Fwd * P1.X + Right * P1.Y + FVector(0.0, 0.0, 72.0);
					DrawDebugLine(OwnerWorld, W0, W1, LineCol, false, 0.0f, 0, 4.0f);
				}
			}
		}

		for (const FIntersectionConflictPair* ConflictPtr : ActiveCandidateConflicts)
		{
			const FIntersectionConflictPair& Conflict = *ConflictPtr;
			const TArray<FLaneVehicle>* LaneAVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(Conflict.LaneA);
			const TArray<FLaneVehicle>* LaneBVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(Conflict.LaneB);
			if (!LaneAVehs || !LaneBVehs)
			{
				continue;
			}

			for (const FLaneVehicle& VehA : *LaneAVehs)
			{
				FCachedVehicleCrashLookup* LookupA = LiveVehiclesByHandle.Find(VehA.EntityHandle);
				FMassVehicleMovementFragment* FragA = LookupA ? LookupA->Move : nullptr;
				if (!FragA || FragA->bDetachedToCrashActor)
				{
					continue;
				}
				const float WindowA = FragA->VehicleLength * 0.5f + 260.0f;
				if (FMath::Abs(FragA->LaneLocation.DistanceAlongLane - Conflict.DistOnA) > WindowA)
				{
					continue;
				}

				FTransform PrevXfA, CurXfA;
				ResolveVisualPosePair(LookupA, PrevXfA, CurXfA);
				TArray<FVector2D, TInlineAllocator<12>> FallbackHullA;
				TConstArrayView<FVector2D> HullViewA;
				float RadiusA = 0.0f;
				ResolveHullAndRadius(LookupA, FallbackHullA, HullViewA, RadiusA);

				for (const FLaneVehicle& VehB : *LaneBVehs)
				{
					if (VehA.EntityHandle == VehB.EntityHandle)
					{
						continue;
					}
					FCachedVehicleCrashLookup* LookupB = LiveVehiclesByHandle.Find(VehB.EntityHandle);
					FMassVehicleMovementFragment* FragB = LookupB ? LookupB->Move : nullptr;
					if (!FragB || FragB->bDetachedToCrashActor)
					{
						continue;
					}
					if (FragA->bHasCollided && FragB->bHasCollided)
					{
						continue;
					}
					const float WindowB = FragB->VehicleLength * 0.5f + 260.0f;
					if (FMath::Abs(FragB->LaneLocation.DistanceAlongLane - Conflict.DistOnB) > WindowB)
					{
						continue;
					}

					FTransform PrevXfB, CurXfB;
					ResolveVisualPosePair(LookupB, PrevXfB, CurXfB);
					TArray<FVector2D, TInlineAllocator<12>> FallbackHullB;
					TConstArrayView<FVector2D> HullViewB;
					float RadiusB = 0.0f;
					ResolveHullAndRadius(LookupB, FallbackHullB, HullViewB, RadiusB);

					// 三级漏斗连续扫掠 2D 凸包精判（基于实际渲染 GroundTransform，杜绝后视镜虚宽与转弯切线错位）
					FVehicleCollisionHit2D Hit;
					if (FIntersectionConflictSolver::Check2DConvexHullSweptTOI(
						PrevXfA.GetLocation(), PrevXfA.GetUnitAxis(EAxis::X),
						CurXfA.GetLocation(), CurXfA.GetUnitAxis(EAxis::X),
						HullViewA, RadiusA,
						PrevXfB.GetLocation(), PrevXfB.GetUnitAxis(EAxis::X),
						CurXfB.GetLocation(), CurXfB.GetUnitAxis(EAxis::X),
						HullViewB, RadiusB,
						Hit))
					{
						const float TOI = FMath::Clamp(Hit.TimeOfImpact, 0.0f, 1.0f);
						const FTransform TOIXfA(
							FQuat::Slerp(PrevXfA.GetRotation(), CurXfA.GetRotation(), TOI).GetNormalized(),
							FMath::Lerp(PrevXfA.GetLocation(), CurXfA.GetLocation(), TOI),
							FVector::OneVector);
						const FTransform TOIXfB(
							FQuat::Slerp(PrevXfB.GetRotation(), CurXfB.GetRotation(), TOI).GetNormalized(),
							FMath::Lerp(PrevXfB.GetLocation(), CurXfB.GetLocation(), TOI),
							FVector::OneVector);

						const FVector PreVelA = TOIXfA.GetUnitAxis(EAxis::X) * (FragA->Speed * KmhToCmPerSec);
						const FVector PreVelB = TOIXfB.GetUnitAxis(EAxis::X) * (FragB->Speed * KmhToCmPerSec);
						const double ContactZ = FMath::Max(TOIXfA.GetLocation().Z, TOIXfB.GetLocation().Z) + 62.0;
						const FVector ContactPointWorld(Hit.ContactPointWorld.X, Hit.ContactPointWorld.Y, ContactZ);
						const FVector ImpactLoc(Hit.ContactPointWorld.X, Hit.ContactPointWorld.Y, (TOIXfA.GetLocation().Z + TOIXfB.GetLocation().Z) * 0.5);
						const float RelSpeedCmPerSec = FMath::Max(30.0f, static_cast<float>((PreVelA - PreVelB).Size()));

						// 两车先精确回溯锁定至表面刚接触的 TOI 位姿，确保无论是否开启近景 Chaos，肉眼均严丝合缝贴实
						auto SnapToTOIPose = [](FCachedVehicleCrashLookup* Lookup, const FTransform& TOIXf)
						{
							if (!Lookup || !Lookup->Move)
							{
								return;
							}
							Lookup->Move->bHasCollided = true;
							Lookup->Move->Speed = 0.0f;
							Lookup->Move->TargetSpeed = 0.0f;
							Lookup->Move->LaneLocation.Position = TOIXf.GetLocation();
							Lookup->Move->LaneLocation.Direction = TOIXf.GetUnitAxis(EAxis::X);
							if (Lookup->Kinematics)
							{
								Lookup->Kinematics->GroundTransform = TOIXf;
								Lookup->Kinematics->PrevGroundTransform = TOIXf;
								Lookup->Kinematics->bHasGroundTransform = true;
							}
							if (Lookup->Transform && !Lookup->Move->bDetachedToCrashActor)
							{
								Lookup->Transform->SetTransform(TOIXf);
							}
						};
						SnapToTOIPose(LookupA, TOIXfA);
						SnapToTOIPose(LookupB, TOIXfB);

						// 第二层近景距离门控：仅主相机近距离内派生 Chaos 物理破坏 Actor；远景 0 Chaos 开销，逻辑结果 100% 一致
						const bool bAllowNearCameraCrashPhysics = CrashSubsystem
							&& CrashSubsystem->ShouldSpawnCrashPhysicsAtLocation(ImpactLoc);
						if (bAllowNearCameraCrashPhysics)
						{
							auto TryDetachToCrashActor = [CrashSubsystem, &ContactPointWorld, RelSpeedCmPerSec](
								FMassEntityHandle Handle,
								FCachedVehicleCrashLookup* Lookup,
								const FTransform& TOIXf,
								const FVector& MyPreVel,
								const FVector& SeparationDirFromOther)
							{
								if (!Lookup || !Lookup->Move || Lookup->Move->bDetachedToCrashActor || !Lookup->WheelRig)
								{
									return;
								}
								const bool bHasCrashAsset = IsValid(Lookup->WheelRig->CrashProfile.DestructibleMesh)
									|| IsValid(Lookup->WheelRig->CrashProfile.FallbackStaticMesh);
								if (!bHasCrashAsset)
								{
									return;
								}

								const FVector ImpulseDir = SeparationDirFromOther.GetSafeNormal(
									UE_SMALL_NUMBER,
									-TOIXf.GetUnitAxis(EAxis::X));

								FTrafficCrashSpawnRequest Req;
								Req.EntityHandle = Handle;
								Req.VehicleId = Lookup->Move->VehID;
								Req.WorldTransform = TOIXf;
								Req.PreImpactVelocityCmPerSec = MyPreVel;
								Req.ImpactPointWorld = ContactPointWorld;
								Req.ImpactImpulseDirWorld = ImpulseDir;
								Req.RelativeImpactSpeedCmPerSec = RelSpeedCmPerSec;
								Req.CrashProfile = Lookup->WheelRig->CrashProfile;
								Req.FallbackWheelMesh = Lookup->WheelRig->WheelMesh;
								Req.WheelMounts = Lookup->WheelRig->WheelMounts;
								Req.BaseWheelRadiusCm = Lookup->WheelRig->BaseWheelRadiusCm;
								Req.BaseWheelWidthCm = Lookup->WheelRig->BaseWheelWidthCm;

								if (CrashSubsystem->SpawnCrashVehicle(Req))
								{
									Lookup->Move->bDetachedToCrashActor = true;
									if (Lookup->Transform)
									{
										Lookup->Transform->SetTransform(FTransform(FQuat::Identity, FVector(0.0, 0.0, -500000.0), FVector::ZeroVector));
									}
								}
							};

							const FVector NormalAtoB3D(Hit.NormalAtoB.X, Hit.NormalAtoB.Y, 0.0);
							TryDetachToCrashActor(VehA.EntityHandle, LookupA, TOIXfA, PreVelA, -NormalAtoB3D);
							TryDetachToCrashActor(VehB.EntityHandle, LookupB, TOIXfB, PreVelB, NormalAtoB3D);
						}

						const uint32 IdxA = static_cast<uint32>(VehA.EntityHandle.Index);
						const uint32 IdxB = static_cast<uint32>(VehB.EntityHandle.Index);
						const uint32 LoIdx = FMath::Min(IdxA, IdxB);
						const uint32 HiIdx = FMath::Max(IdxA, IdxB);
						const uint64 PairKey = (static_cast<uint64>(LoIdx) << 32) | static_cast<uint64>(HiIdx);

						FTrafficCollisionEvent Event;
						Event.ZoneIndex = Conflict.ZoneIndex;
						Event.LaneIndexA = Conflict.LaneA;
						Event.LaneIndexB = Conflict.LaneB;
						Event.VehicleIdA = FragA->VehID;
						Event.VehicleIdB = FragB->VehID;
						Event.ImpactLocation = ImpactLoc;
						Event.SimTimeSeconds = TrafficLightSubsystem->GetSignalSimTimeSeconds();
						TrafficSimSubsystem->ReportTrafficCollision(Event, PairKey);
					}
				}
			}
		}
	}

	// 3. 逐车速度控制与冲突礼让求解
	EntityQuery.ForEachEntityChunk(EntityManager, Context,
		[this, DeltaTime, bUseSnapshot, bEnableYield, SevereYieldProb, DeadlockBreakWaitSec, MaxYieldWaitBeforeFreezeSec, AccidentClearDuration, ActiveRandomSeed, EffectiveCoopYieldConfig, bEnableCoopLaneChangeYield, GlobalCoopYieldProbOverride, bDrawCollisionMarker, OwnerWorld, CrashSubsystem, &LiveVehiclesByHandle, &EntityManager](FMassExecutionContext& ExecContext)
		{
			const int32 NumEntities = ExecContext.GetNumEntities();
			TArrayView<FMassVehicleMovementFragment> VehicleMovementList =
				ExecContext.GetMutableFragmentView<FMassVehicleMovementFragment>();

			for (int32 i = 0; i < NumEntities; ++i)
			{
				FMassVehicleMovementFragment& VM = VehicleMovementList[i];
				if (VM.bPendingDestroy)
				{
					continue;
				}
				if (VM.bHasCollided)
				{
					VM.Speed = 0.0f;
					VM.TargetSpeed = 0.0f;
					VM.FreezeTime = 0.0f;
					VM.ConflictYieldWaitTime = 0.0f;
					VM.CollisionTimer += DeltaTime;
					if (bDrawCollisionMarker && OwnerWorld && OwnerWorld->IsGameWorld())
					{
						FVector MarkerBasePos = VM.LaneLocation.Position;
						if (CrashSubsystem)
						{
							FVector LiveCrashPos = FVector::ZeroVector;
							if (CrashSubsystem->GetCrashActorWorldLocation(ExecContext.GetEntity(i), LiveCrashPos))
							{
								MarkerBasePos = LiveCrashPos;
							}
						}
						DrawDebugCircle(
							OwnerWorld,
							MarkerBasePos + FVector(0.0, 0.0, 165.0),
							105.0f,
							16,
							FColor::Red,
							false,
							0.0f,
							0,
							6.0f,
							FVector(1.0f, 0.0f, 0.0f),
							FVector(0.0f, 1.0f, 0.0f),
							false);
					}
					if (AccidentClearDuration > 0.0f && VM.CollisionTimer >= AccidentClearDuration)
					{
						VM.bPendingDestroy = true;
						EntityManager.Defer().AddTag<FVehicleDeleteTag>(ExecContext.GetEntity(i));
					}
					continue;
				}

				const FMassVehicleMovementFragment* RealFront = nullptr;
				TrafficSimSubsystem->FindFrontVehicle(
					VM.LaneLocation.LaneHandle.Index,
					VM.NextLane,
					ExecContext.GetEntity(i),
					RealFront);

				ELaneSignalState NextSignal = ELaneSignalState::Uncontrolled;
				if (bUseSnapshot)
				{
					NextSignal = TrafficLightSubsystem->QueryLaneSignalStateFast(VM.NextLane);
				}
				else
				{
					bool bIntersection = false;
					bool bOpen = true;
					TrafficLightSubsystem->QueryLaneOpenState(VM.NextLane, bOpen, bIntersection);
					if (bIntersection)
					{
						NextSignal = bOpen ? ELaneSignalState::Green : ELaneSignalState::Red;
					}
				}

				float RealFrontGapCm = FLT_MAX;
				if (RealFront)
				{
					const FVector2D SelfPos2D(VM.LaneLocation.Position.X, VM.LaneLocation.Position.Y);
					const FVector2D RawSelfFwd2D(VM.LaneLocation.Direction.X, VM.LaneLocation.Direction.Y);
					const FVector2D SelfFwd2D = RawSelfFwd2D.IsNearlyZero() ? FVector2D(1.0, 0.0) : RawSelfFwd2D.GetSafeNormal();

					const FVector2D OtherPos2D(RealFront->LaneLocation.Position.X, RealFront->LaneLocation.Position.Y);
					const FVector2D RawOtherFwd2D(RealFront->LaneLocation.Direction.X, RealFront->LaneLocation.Direction.Y);
					const FVector2D OtherFwd2D = RawOtherFwd2D.IsNearlyZero() ? SelfFwd2D : RawOtherFwd2D.GetSafeNormal();
					const FVector2D OtherRight2D(-OtherFwd2D.Y, OtherFwd2D.X);

					const float SelfHalfLen = FMath::Max(50.0f, VM.VehicleLength * 0.5f);
					const float OtherHalfLen = FMath::Max(50.0f, RealFront->VehicleLength * 0.5f);
					const float OtherHalfWidth = FMath::Max(40.0f, RealFront->VehicleWidth * 0.5f);
					const float OtherFwdExtent = FMath::Abs(FVector2D::DotProduct(OtherFwd2D, SelfFwd2D)) * OtherHalfLen
						+ FMath::Abs(FVector2D::DotProduct(OtherRight2D, SelfFwd2D)) * OtherHalfWidth;

					float ForwardGapCm = FVector2D::DotProduct(SelfFwd2D, OtherPos2D - SelfPos2D) - SelfHalfLen - OtherFwdExtent;
					const int32 RealFrontLaneIdx = RealFront->LaneLocation.LaneHandle.Index;
					if (RealFrontLaneIdx == VM.LaneLocation.LaneHandle.Index)
					{
						const float ArcGapCm = (RealFront->LaneLocation.DistanceAlongLane - VM.LaneLocation.DistanceAlongLane)
							- (SelfHalfLen + OtherHalfLen);
						ForwardGapCm = FMath::Min(ForwardGapCm, ArcGapCm);
					}
					else if (VM.NextLane != INDEX_NONE
						&& (RealFrontLaneIdx == VM.NextLane
							|| TrafficSimSubsystem->AreLanesSplittingSiblings(VM.NextLane, RealFrontLaneIdx)))
					{
						const float CrossLaneGapCm = VM.LeftDistance + RealFront->LaneLocation.DistanceAlongLane
							- (SelfHalfLen + OtherHalfLen);
						ForwardGapCm = FMath::Min(ForwardGapCm, CrossLaneGapCm);
					}
					RealFrontGapCm = ForwardGapCm;
				}

				// 变道切出前半段防刮蹭：车身尚未完全驶离原车道时，同步受原车道前车约束
				if (VM.LaneChangeState == static_cast<uint8>(EVehicleLaneChangeState::Changing)
					&& VM.LaneChangeProgress < 0.55f
					&& VM.LaneChangeSourceLane != INDEX_NONE
					&& VM.LaneChangeSourceLane != VM.LaneLocation.LaneHandle.Index
					&& TrafficSimSubsystem->ZoneGraphStorage)
				{
					const FZoneGraphStorage& ZGStorage = *TrafficSimSubsystem->ZoneGraphStorage;
					const int32 TgtLaneIdx = VM.LaneLocation.LaneHandle.Index;
					if (ZGStorage.Lanes.IsValidIndex(TgtLaneIdx) && ZGStorage.Lanes.IsValidIndex(VM.LaneChangeSourceLane))
					{
						float TgtLen = 0.0f, SrcLen = 0.0f;
						UE::ZoneGraph::Query::GetLaneLength(ZGStorage, static_cast<uint32>(TgtLaneIdx), TgtLen);
						UE::ZoneGraph::Query::GetLaneLength(ZGStorage, static_cast<uint32>(VM.LaneChangeSourceLane), SrcLen);
						const float Ratio = (TgtLen > KINDA_SMALL_NUMBER)
							? FMath::Clamp(VM.LaneLocation.DistanceAlongLane / TgtLen, 0.0f, 1.0f)
							: 0.0f;
						const float ProjectedSrcDist = FMath::Clamp(Ratio * SrcLen, 0.0f, SrcLen);
						const FMassVehicleMovementFragment* SrcFront = nullptr;
						float SrcGapCm = FLT_MAX;
						if (TrafficSimSubsystem->FindFrontVehicleOnSpecificLane(
							VM.LaneChangeSourceLane,
							ProjectedSrcDist,
							VM.VehicleLength * 0.5f,
							ExecContext.GetEntity(i),
							SrcFront,
							SrcGapCm)
							&& SrcFront
							&& SrcGapCm < RealFrontGapCm)
						{
							RealFront = SrcFront;
							RealFrontGapCm = SrcGapCm;
						}
					}
				}

				bool bHasConflictYield = false;
				float MinConflictYieldGapCm = FLT_MAX;
				bool bBlockedByAccident = false;
				if (bEnableYield && !TrafficSimSubsystem->IntersectionConflicts.IsEmpty())
				{
					const FMassEntityHandle SelfHandle = ExecContext.GetEntity(i);
					const uint64 SelfSerial = static_cast<uint64>(static_cast<uint32>(SelfHandle.Index));
					const int32 CurLaneIdx = VM.LaneLocation.LaneHandle.Index;

					auto EvalConflictsOnPath = [&](const int32 PathLaneIdx, const bool bIsCurrentLane)
					{
						const TArray<int32>* ConflictIndices = TrafficSimSubsystem->GetConflictIndicesForLane(PathLaneIdx);
						if (!ConflictIndices)
						{
							return;
						}
						for (const int32 ConflictIdx : *ConflictIndices)
						{
							if (!TrafficSimSubsystem->IntersectionConflicts.IsValidIndex(ConflictIdx))
							{
								continue;
							}
							const FIntersectionConflictPair& Pair = TrafficSimSubsystem->IntersectionConflicts[ConflictIdx];
							const bool bSelfIsA = (Pair.LaneA == PathLaneIdx);
							const int32 OtherLaneIdx = bSelfIsA ? Pair.LaneB : Pair.LaneA;
							const float SelfConflictArc = bSelfIsA ? Pair.DistOnA : Pair.DistOnB;
							const float OtherConflictArc = bSelfIsA ? Pair.DistOnB : Pair.DistOnA;
							const int32 SelfPrio = bSelfIsA ? Pair.PriorityA : Pair.PriorityB;
							const int32 OtherPrio = bSelfIsA ? Pair.PriorityB : Pair.PriorityA;
							const float SelfDistToConflict = bIsCurrentLane
								? (SelfConflictArc - VM.LaneLocation.DistanceAlongLane)
								: (VM.LeftDistance + SelfConflictArc);

							const TArray<FLaneVehicle>* OtherVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(OtherLaneIdx);
							if (!OtherVehs || OtherVehs->IsEmpty())
							{
								continue;
							}

							for (const FLaneVehicle& OtherVeh : *OtherVehs)
							{
								if (OtherVeh.EntityHandle == SelfHandle)
								{
									continue;
								}
								const FCachedVehicleCrashLookup* LookupOther = LiveVehiclesByHandle.Find(OtherVeh.EntityHandle);
								const FMassVehicleMovementFragment* LiveOther = LookupOther ? LookupOther->Move : nullptr;
								const FMassVehicleMovementFragment& OtherFrag = LiveOther ? *LiveOther : OtherVeh.VehicleMovementFragment;

								FIntersectionConflictEvalInput CInput;
								CInput.ConflictId = ConflictIdx;
								CInput.SelfLaneIndex = PathLaneIdx;
								CInput.OtherLaneIndex = OtherLaneIdx;
								CInput.SelfSerial = SelfSerial;
								CInput.OtherSerial = static_cast<uint64>(static_cast<uint32>(OtherVeh.EntityHandle.Index));
								CInput.SelfPriority = SelfPrio;
								CInput.OtherPriority = OtherPrio;
								CInput.SelfDistToConflictCm = SelfDistToConflict;
								CInput.OtherDistToConflictCm = OtherConflictArc - OtherFrag.LaneLocation.DistanceAlongLane;
								CInput.SelfSpeedCmPerSec = FMath::Max(0.0f, VM.Speed) * KmhToCmPerSec;
								CInput.OtherSpeedCmPerSec = FMath::Max(0.0f, OtherFrag.Speed) * KmhToCmPerSec;
								CInput.SelfHalfLengthCm = VM.VehicleLength * 0.5f;
								CInput.OtherHalfLengthCm = OtherFrag.VehicleLength * 0.5f;
								CInput.OtherHalfWidthCm = OtherFrag.VehicleWidth * 0.5f;
								CInput.SelfYieldProbability = VM.ConflictYieldProbability;
								CInput.bOtherCollided = OtherFrag.bHasCollided;
								CInput.RandomSeed = ActiveRandomSeed;
								CInput.Severity = Pair.Severity;
								CInput.bSelfInsideIntersection = bIsCurrentLane;
								CInput.bOtherInsideIntersection = true;
								CInput.SelfYieldWaitTimeSec = VM.ConflictYieldWaitTime;
								CInput.OtherYieldWaitTimeSec = OtherFrag.ConflictYieldWaitTime;
								CInput.SevereConflictYieldProbability = SevereYieldProb;
								CInput.DeadlockBreakWaitSec = DeadlockBreakWaitSec;

								const FIntersectionConflictEvalResult COut = FIntersectionConflictSolver::EvaluateSingleConflictYield(CInput);
								if (COut.bShouldYield && COut.VirtualStopGapCm < MinConflictYieldGapCm)
								{
									bHasConflictYield = true;
									MinConflictYieldGapCm = COut.VirtualStopGapCm;
									bBlockedByAccident = bBlockedByAccident || COut.bBlockedByAccident;
								}
							}
						}
					};

					EvalConflictsOnPath(CurLaneIdx, true);
					if (VM.NextLane != INDEX_NONE
						&& VM.LeftDistance < 2600.0f
						&& (NextSignal == ELaneSignalState::Green || NextSignal == ELaneSignalState::Uncontrolled))
					{
						EvalConflictsOnPath(VM.NextLane, false);
					}
				}

				// 3.5 相邻车道变道主动拉链式礼让（零帧延迟消费本步 VehicleLaneChangeProcessor 发布的打灯请求）
				if (VM.LaneChangeCoopYieldCooldown > 0.0f)
				{
					VM.LaneChangeCoopYieldCooldown = FMath::Max(0.0f, VM.LaneChangeCoopYieldCooldown - DeltaTime);
				}

				bool bHasCoopLaneChangeYield = false;
				float CoopYieldGapCm = FLT_MAX;
				float CoopYieldFrontSpeedKmh = 0.0f;
				const bool bCanConsiderCoopYield = bEnableCoopLaneChangeYield
					&& VM.LaneChangeCoopYieldCooldown <= KINDA_SMALL_NUMBER
					&& !VM.bMutualSwapAdvanceFirst
					&& VM.LaneChangeState != static_cast<uint8>(EVehicleLaneChangeState::Changing)
					&& !VM.bRouteBrokenAtStopLine;

				if (bCanConsiderCoopYield)
				{
					const int32 CurLaneIdx = VM.LaneLocation.LaneHandle.Index;
					const TArray<FLaneChangeYieldRequest>* LaneYieldReqs = TrafficSimSubsystem->GetLaneChangeYieldRequestsForLane(CurLaneIdx);
					if (LaneYieldReqs && !LaneYieldReqs->IsEmpty())
					{
						const FMassEntityHandle SelfHandle = ExecContext.GetEntity(i);
						const uint64 SelfSerial = (VM.VehicleRunId != INDEX_NONE)
							? static_cast<uint64>(VM.VehicleRunId)
							: (static_cast<uint64>(static_cast<uint32>(SelfHandle.Index)) + 0x100000000ull);

						FCoopLaneChangeYieldEvalInput YInput;
						YInput.SelfHandle = SelfHandle;
						YInput.SelfSerial = SelfSerial;
						YInput.CurrentLaneIndex = CurLaneIdx;
						YInput.SelfDistAlongLaneCm = VM.LaneLocation.DistanceAlongLane;
						YInput.SelfHalfLengthCm = FMath::Max(50.0f, VM.VehicleLength * 0.5f);
						YInput.SelfBehaviorTagFlags = VM.BehaviorTagFlags;
						YInput.SelfYieldProbOverride = VM.LaneChangeYieldProbabilityOverride;
						YInput.GlobalYieldProbOverride = GlobalCoopYieldProbOverride;
						YInput.RandomSeed = ActiveRandomSeed;
						YInput.YieldConfig = EffectiveCoopYieldConfig;

						const FCoopLaneChangeYieldEvalResult YOut =
							UVehicleLaneChangeProcessor::EvaluateCooperativeYieldForTrailingVehicle(YInput, *LaneYieldReqs);
						if (YOut.bShouldYield)
						{
							if (VM.LaneChangeCoopYieldTargetIndex != YOut.TargetSeekerEntityIndex)
							{
								VM.LaneChangeCoopYieldTargetIndex = YOut.TargetSeekerEntityIndex;
								VM.LaneChangeCoopYieldWaitTime = 0.0f;
							}
							VM.LaneChangeCoopYieldWaitTime += DeltaTime;

							if (VM.LaneChangeCoopYieldWaitTime <= EffectiveCoopYieldConfig.MaxYieldWaitSeconds)
							{
								bHasCoopLaneChangeYield = true;
								CoopYieldGapCm = YOut.VirtualYieldGapCm;
								CoopYieldFrontSpeedKmh = YOut.VirtualYieldFrontSpeedKmh;
							}
							else
							{
								// 防死锁破环：超出最长礼让时长仍未完成切入，主动放弃让行并进入冷却期
								VM.LaneChangeCoopYieldWaitTime = 0.0f;
								VM.LaneChangeCoopYieldTargetIndex = INDEX_NONE;
								VM.LaneChangeCoopYieldCooldown = FMath::Max(0.5f, EffectiveCoopYieldConfig.YieldCooldownSeconds);
							}
						}
						else
						{
							VM.LaneChangeCoopYieldWaitTime = 0.0f;
							VM.LaneChangeCoopYieldTargetIndex = INDEX_NONE;
						}
					}
					else
					{
						VM.LaneChangeCoopYieldWaitTime = 0.0f;
						VM.LaneChangeCoopYieldTargetIndex = INDEX_NONE;
					}
				}
				else
				{
					VM.LaneChangeCoopYieldWaitTime = 0.0f;
					VM.LaneChangeCoopYieldTargetIndex = INDEX_NONE;
				}

				FSpeedControlEvalInput EvalInput;
				EvalInput.DeltaTime = DeltaTime;
				EvalInput.CurrentSpeedKmh = VM.Speed;
				EvalInput.CruiseSpeedKmh = (VM.LaneChangeSpeedCapKmh > KINDA_SMALL_NUMBER)
					? FMath::Min(VM.CruiseSpeed, VM.LaneChangeSpeedCapKmh)
					: VM.CruiseSpeed;
				EvalInput.MaxSpeedKmh = VM.MaxSpeed;
				EvalInput.VehicleLengthCm = VM.VehicleLength;
				EvalInput.LeftDistanceCm = VM.LeftDistance;
				EvalInput.NextLaneSignal = NextSignal;
				EvalInput.bHasRealFront = (RealFront != nullptr);
				EvalInput.RealFrontGapCm = RealFrontGapCm;
				EvalInput.RealFrontSpeedKmh = RealFront ? RealFront->Speed : 0.0f;
				EvalInput.bRealFrontWaitingForSignal = RealFront ? (RealFront->bWaitingForSignal || RealFront->bHasCollided) : false;
				EvalInput.bHasConflictYield = bHasConflictYield;
				EvalInput.ConflictYieldGapCm = MinConflictYieldGapCm;
				EvalInput.bConflictBlockedByAccident = bBlockedByAccident;
				EvalInput.CurrentSignalWaitTime = VM.SignalWaitTime;
				EvalInput.CurrentFreezeTime = VM.FreezeTime;
				EvalInput.CurrentConflictYieldWaitTime = VM.ConflictYieldWaitTime;
				EvalInput.MaxYieldWaitBeforeFreezeSec = MaxYieldWaitBeforeFreezeSec;
				EvalInput.LaneChangeSlowdownGapCm = VM.LaneChangeSlowdownGapCm;
				EvalInput.bHasCoopLaneChangeYield = bHasCoopLaneChangeYield;
				EvalInput.CoopLaneChangeYieldGapCm = CoopYieldGapCm;
				EvalInput.CoopLaneChangeYieldFrontSpeedKmh = CoopYieldFrontSpeedKmh;

				const FSpeedControlEvalOutput EvalOut = EvaluateVehicleSpeedControl(EvalInput);
				VM.TargetSpeed = EvalOut.NewTargetSpeedKmh;
				VM.Speed = EvalOut.NewSpeedKmh;
				VM.SignalWaitTime = EvalOut.NewSignalWaitTime;
				VM.FreezeTime = EvalOut.NewFreezeTime;
				VM.ConflictYieldWaitTime = EvalOut.NewConflictYieldWaitTime;
				VM.bWaitingForSignal = EvalOut.bWaitingForSignal;
				VM.bWaitingForLaneChange = EvalOut.bWaitingForLaneChange;
				VM.bYieldingAtConflict = EvalOut.bYieldingAtConflict;
				VM.bYieldingForLaneChange = EvalOut.bYieldingForLaneChange;
			}
		});
}
