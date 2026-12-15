// Fill out your copyright notice in the Description page of Project Settings.


#include "SpeedControlProcessor.h"
#include "HAL/IConsoleManager.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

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
}

USpeedControlProcessor::USpeedControlProcessor() : EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("TrafficLightCountingProcessor")));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("CollectLaneVehiclesProcessor")));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("VehicleMovementProcessor")));
	bAutoRegisterWithProcessingPhases = true;
	// P0: 与 CollectLaneVehiclesProcessor 共享只读安全，消除对 LaneToEntitiesMap (TMap) 的工作线程竞态；P1 升级扁平只读占用桶后回归并行 Worker
	bRequiresGameThreadExecution = true;
}

void USpeedControlProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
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

	// 2. 在真实前车与虚拟停止线之间选择更近的有效约束（不限制 bIsFirst）
	bool bUseFrontConstraint = false;
	float EffectiveGapCm = FLT_MAX;
	float EffectiveFrontVCm = 0.0f;

	if (bShouldStopAtLine && (!Input.bHasRealFront || DistToStopLineCm <= Input.RealFrontGapCm))
	{
		bUseFrontConstraint = true;
		Out.bStopLineConstrained = true;
		EffectiveGapCm = FMath::Max(1.0f, DistToStopLineCm - StopLineMarginCm);
		EffectiveFrontVCm = 0.0f;
	}
	else if (Input.bHasRealFront)
	{
		bUseFrontConstraint = true;
		EffectiveGapCm = FMath::Max(1.0f, Input.RealFrontGapCm);
		EffectiveFrontVCm = FMath::Max(0.0f, Input.RealFrontSpeedKmh) * KmhToCmPerSec;
	}

	// 3. 统一 cm/s 量纲 IDM 控速 + 防越线紧急制动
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
	AccelCm = FMath::Clamp(AccelCm, -bMaxBrakeCm, aMaxCm);

	float TargetVCm = FMath::Clamp(vCm + AccelCm * Input.DeltaTime, 0.0f, MaxVCm);

	if (Out.bStopLineConstrained)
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
	else if (Input.bHasRealFront)
	{
		constexpr float MinSafeBumperGapCm = 120.0f;
		if (Input.RealFrontGapCm <= MinSafeBumperGapCm)
		{
			TargetVCm = (EffectiveFrontVCm <= 5.0f) ? 0.0f : FMath::Min(TargetVCm, EffectiveFrontVCm);
		}
		else
		{
			const float ExcessVCm = FMath::Max(0.0f, vCm - EffectiveFrontVCm);
			const float EmergencyDistCm = (ExcessVCm > 0.0f)
				? ((vCm * vCm - EffectiveFrontVCm * EffectiveFrontVCm) / (2.0f * bMaxBrakeCm) + MinSafeBumperGapCm)
				: MinSafeBumperGapCm;
			if (Input.RealFrontGapCm <= EmergencyDistCm)
			{
				const float EmergencyBrakeVCm = FMath::Max(EffectiveFrontVCm, vCm - bMaxBrakeCm * Input.DeltaTime);
				TargetVCm = FMath::Min(TargetVCm, EmergencyBrakeVCm);
			}
			const float AllowedAdvanceCm = FMath::Max(0.0f, Input.RealFrontGapCm - MinSafeBumperGapCm) + EffectiveFrontVCm * Input.DeltaTime;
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

	// 4. 合法等灯计时与死锁滞留计时完全分离
	const bool bStopped = (NewVCm <= 10.0f);
	const bool bSignalWait = bStopped && (
		Out.bStopLineConstrained
		|| (Input.bHasRealFront && !Out.bStopLineConstrained && Input.bRealFrontWaitingForSignal && Input.RealFrontGapCm <= s0Cm + 300.0f));

	if (bSignalWait)
	{
		Out.bWaitingForSignal = true;
		Out.NewSignalWaitTime = Input.CurrentSignalWaitTime + Input.DeltaTime;
		Out.NewFreezeTime = 0.0f;
	}
	else if (bStopped)
	{
		Out.bWaitingForSignal = false;
		Out.NewFreezeTime = Input.CurrentFreezeTime + Input.DeltaTime;
	}
	else
	{
		Out.bWaitingForSignal = false;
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

	EntityQuery.ForEachEntityChunk(EntityManager, Context,
		[this, DeltaTime, bUseSnapshot](FMassExecutionContext& ExecContext)
		{
			const int32 NumEntities = ExecContext.GetNumEntities();
			TArrayView<FMassVehicleMovementFragment> VehicleMovementList =
				ExecContext.GetMutableFragmentView<FMassVehicleMovementFragment>();

			for (int32 i = 0; i < NumEntities; ++i)
			{
				FMassVehicleMovementFragment& VM = VehicleMovementList[i];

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
					const FVector FrontRearPos = RealFront->LaneLocation.Position
						- RealFront->LaneLocation.Direction * (RealFront->VehicleLength * 0.5f);
					const FVector SelfFrontPos = VM.LaneLocation.Position
						+ VM.LaneLocation.Direction * (VM.VehicleLength * 0.5f);
					float ForwardGapCm = FVector::DotProduct(VM.LaneLocation.Direction, FrontRearPos - SelfFrontPos);
					if (RealFront->LaneLocation.LaneHandle.Index == VM.LaneLocation.LaneHandle.Index)
					{
						const float ArcGapCm = (RealFront->LaneLocation.DistanceAlongLane - VM.LaneLocation.DistanceAlongLane)
							- 0.5f * (VM.VehicleLength + RealFront->VehicleLength);
						ForwardGapCm = FMath::Min(ForwardGapCm, ArcGapCm);
					}
					else if (RealFront->LaneLocation.LaneHandle.Index == VM.NextLane && VM.NextLane != INDEX_NONE)
					{
						const float CrossLaneGapCm = VM.LeftDistance + RealFront->LaneLocation.DistanceAlongLane
							- 0.5f * (VM.VehicleLength + RealFront->VehicleLength);
						ForwardGapCm = FMath::Min(ForwardGapCm, CrossLaneGapCm);
					}
					RealFrontGapCm = ForwardGapCm;
				}

				FSpeedControlEvalInput EvalInput;
				EvalInput.DeltaTime = DeltaTime;
				EvalInput.CurrentSpeedKmh = VM.Speed;
				EvalInput.CruiseSpeedKmh = VM.CruiseSpeed;
				EvalInput.MaxSpeedKmh = VM.MaxSpeed;
				EvalInput.VehicleLengthCm = VM.VehicleLength;
				EvalInput.LeftDistanceCm = VM.LeftDistance;
				EvalInput.NextLaneSignal = NextSignal;
				EvalInput.bHasRealFront = (RealFront != nullptr);
				EvalInput.RealFrontGapCm = RealFrontGapCm;
				EvalInput.RealFrontSpeedKmh = RealFront ? RealFront->Speed : 0.0f;
				EvalInput.bRealFrontWaitingForSignal = RealFront ? RealFront->bWaitingForSignal : false;
				EvalInput.CurrentSignalWaitTime = VM.SignalWaitTime;
				EvalInput.CurrentFreezeTime = VM.FreezeTime;

				const FSpeedControlEvalOutput EvalOut = EvaluateVehicleSpeedControl(EvalInput);
				VM.TargetSpeed = EvalOut.NewTargetSpeedKmh;
				VM.Speed = EvalOut.NewSpeedKmh;
				VM.SignalWaitTime = EvalOut.NewSignalWaitTime;
				VM.FreezeTime = EvalOut.NewFreezeTime;
				VM.bWaitingForSignal = EvalOut.bWaitingForSignal;
			}
		});
}
