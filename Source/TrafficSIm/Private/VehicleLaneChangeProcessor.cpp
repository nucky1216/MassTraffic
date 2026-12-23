// Copyright Epic Games, Inc. All Rights Reserved.

#include "VehicleLaneChangeProcessor.h"
#include "HAL/IConsoleManager.h"
#include "MassExecutionContext.h"
#include "MassVehicleMovementFragment.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficODRoutingTable.h"
#include "TrafficODTypes.h"
#include "TrafficSimSubsystem.h"
#include "ZoneGraphQuery.h"

namespace
{
	constexpr float LaneChangeKmhToCmPerSec = 100000.0f / 3600.0f;

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeBaseDurationSec(
		TEXT("TrafficSim.LaneChange.BaseDurationSec"),
		1.15f,
		TEXT("常规车辆完成单次横向变道的基础持续时间(秒，默认1.15s，匹配微缩紧凑街区8m虚线连跨两道)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeMinFrontGapCm(
		TEXT("TrafficSim.LaneChange.MinFrontGapCm"),
		110.0f,
		TEXT("变道切入时要求与目标车道前车的最小静态安全净空(cm，正相对逼近速度将额外叠加动态余量)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeMinRearGapCm(
		TEXT("TrafficSim.LaneChange.MinRearGapCm"),
		135.0f,
		TEXT("变道切入时要求与目标车道后车的最小静态安全净空(cm，后车逼近速度将额外叠加动态余量)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeMaxSeekWaitSec(
		TEXT("TrafficSim.LaneChange.MaxSeekWaitSec"),
		5.5f,
		TEXT("寻隙阶段仅在实线起点前主动刹停等隙时的最长宽限时长(秒，等红灯期间绝不计时)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeCooldownSec(
		TEXT("TrafficSim.LaneChange.CooldownSec"),
		0.08f,
		TEXT("连续多次同向变道之间的最短冷却间隔(秒，默认0.08s确保连跨两道一气呵成)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeMinInitiateSpeedKmh(
		TEXT("TrafficSim.LaneChange.MinInitiateSpeedKmh"),
		1.0f,
		TEXT("发起横向切道所需的最低前向车速(km/h)，防止静止车原地螃蟹横移同时保证起步响应灵敏"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficLaneChangeMultiShiftSpeedCapKmh(
		TEXT("TrafficSim.LaneChange.MultiShiftSpeedCapKmh"),
		9.0f,
		TEXT("紧近实线边界或需连续跨道时的柔和巡航限速(km/h，默认9km/h=2.5m/s，与MinDistPerShiftCm=260cm物理闭环)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficLaneChangeDebugLog(
		TEXT("TrafficSim.LaneChange.DebugLog"),
		0,
		TEXT("是否输出车辆自主变道/寻隙超时调试日志 (1=开启, 0=关闭)"),
		ECVF_Default);

	void ClearSeekingOrAbortedState(FMassVehicleMovementFragment& VM, const float NewCooldownSec)
	{
		VM.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::None);
		VM.LaneChangeDirection = 0;
		VM.LaneChangeSourceLane = INDEX_NONE;
		VM.LaneChangeTargetLane = INDEX_NONE;
		VM.LaneChangeProgress = 0.0f;
		VM.LaneChangeSeekTime = 0.0f;
		VM.LaneChangeSlowdownGapCm = -1.0f;
		VM.LaneChangeSpeedCapKmh = -1.0f;
		if (NewCooldownSec > VM.LaneChangeCooldown)
		{
			VM.LaneChangeCooldown = NewCooldownSec;
		}
	}
}

UVehicleLaneChangeProcessor::UVehicleLaneChangeProcessor() : EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteAfter.Add(FName(TEXT("CollectLaneVehiclesProcessor")));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("SpeedControlProcessor")));
	// 由 UTrafficSimulationStepProcessor 按固定步长统一驱动，且需即时同步 LaneToEntitiesMap 防双车抢空档
	bAutoRegisterWithProcessingPhases = false;
	bRequiresGameThreadExecution = true;
}

void UVehicleLaneChangeProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadWrite);
}

void UVehicleLaneChangeProcessor::Initialize(UObject& Owner)
{
	Super::Initialize(Owner);
	if (UWorld* World = Owner.GetWorld())
	{
		TrafficSimSubsystem = World->GetSubsystem<UTrafficSimSubsystem>();
	}
}

float UVehicleLaneChangeProcessor::GetGapMultiplierForBehaviorTags(const int32 BehaviorTagFlags)
{
	float Mult = 1.0f;
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0)
	{
		Mult *= 0.65f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)) != 0)
	{
		Mult *= 1.35f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0)
	{
		Mult *= 0.72f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)) != 0)
	{
		Mult *= 0.88f;
	}
	return FMath::Clamp(Mult, 0.5f, 1.6f);
}

float UVehicleLaneChangeProcessor::GetDurationMultiplierForBehaviorTags(const int32 BehaviorTagFlags)
{
	float Mult = 1.0f;
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0)
	{
		Mult *= 0.80f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::NoviceDriver)) != 0)
	{
		Mult *= 1.25f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::EmergencyPriority)) != 0)
	{
		Mult *= 0.85f;
	}
	if ((BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::VeteranDriver)) != 0)
	{
		Mult *= 0.88f;
	}
	return FMath::Clamp(Mult, 0.65f, 1.5f);
}

bool UVehicleLaneChangeProcessor::ShouldYieldForLaneChangeDeterministic(
	const int32 Seed,
	const uint64 YielderSerial,
	const uint64 SeekerSerial,
	const int32 TargetLaneIndex,
	const float YieldProbability)
{
	if (YieldProbability >= 1.0f - KINDA_SMALL_NUMBER)
	{
		return true;
	}
	if (YieldProbability <= KINDA_SMALL_NUMBER)
	{
		return false;
	}
	uint32 H = static_cast<uint32>(Seed) ^ 0x9E3779B9u;
	H = HashCombine(H, GetTypeHash(YielderSerial));
	H = HashCombine(H, GetTypeHash(SeekerSerial));
	H = HashCombine(H, GetTypeHash(TargetLaneIndex));
	const float Roll01 = static_cast<float>(H % 10000u) / 10000.0f;
	return Roll01 < YieldProbability;
}

FCoopLaneChangeYieldEvalResult UVehicleLaneChangeProcessor::EvaluateCooperativeYieldForTrailingVehicle(
	const FCoopLaneChangeYieldEvalInput& Input,
	const TConstArrayView<FLaneChangeYieldRequest> Requests)
{
	FCoopLaneChangeYieldEvalResult Out;
	if (!Input.YieldConfig.bEnableCooperativeYield || Requests.IsEmpty())
	{
		return Out;
	}

	const float MaxLookaheadCm = FMath::Max(400.0f, Input.YieldConfig.MaxLookaheadDistanceCm);
	const float StopBufferCm = FMath::Max(150.0f, Input.YieldConfig.YieldStopBufferCm);
	const float SelfHalfLen = FMath::Max(50.0f, Input.SelfHalfLengthCm);

	float BestCenterDeltaCm = FLT_MAX;
	const FLaneChangeYieldRequest* BestYieldReq = nullptr;
	float BestEffectiveProb = 0.0f;

	for (const FLaneChangeYieldRequest& Req : Requests)
	{
		if (Req.SeekerHandle == Input.SelfHandle)
		{
			continue;
		}
		// 仅对位于本车前方一定前瞻范围内的打灯变道车考虑让行（落后于本车则应由本车尽快驶过腾出车尾空隙）
		const float CenterDeltaCm = Req.ProjectedDistOnTargetCm - Input.SelfDistAlongLaneCm;
		if (CenterDeltaCm <= 20.0f || CenterDeltaCm > MaxLookaheadCm || CenterDeltaCm >= BestCenterDeltaCm)
		{
			continue;
		}

		const float EffectiveProb = (Input.GlobalYieldProbOverride >= 0.0f)
			? FMath::Clamp(Input.GlobalYieldProbOverride, 0.0f, 1.0f)
			: ((Input.SelfYieldProbOverride >= 0.0f)
				? FMath::Clamp(Input.SelfYieldProbOverride, 0.0f, 1.0f)
				: Input.YieldConfig.ComputeEffectiveYieldProbability(Input.SelfBehaviorTagFlags, Req.SeekerBehaviorTagFlags));

		if (!ShouldYieldForLaneChangeDeterministic(
			Input.RandomSeed,
			Input.SelfSerial,
			Req.SeekerSerial,
			Input.CurrentLaneIndex,
			EffectiveProb))
		{
			continue;
		}

		BestCenterDeltaCm = CenterDeltaCm;
		BestYieldReq = &Req;
		BestEffectiveProb = EffectiveProb;
	}

	if (!BestYieldReq)
	{
		return Out;
	}

	const float YieldLineDistCm = BestYieldReq->ProjectedDistOnTargetCm - BestYieldReq->SeekerHalfLengthCm - StopBufferCm;
	const float SelfFrontCm = Input.SelfDistAlongLaneCm + SelfHalfLen;
	const float RawYieldGapCm = YieldLineDistCm - SelfFrontCm;

	Out.bShouldYield = true;
	Out.TargetSeekerEntityIndex = BestYieldReq->SeekerHandle.Index;
	Out.EffectiveYieldProbability = BestEffectiveProb;
	if (RawYieldGapCm > 120.0f)
	{
		// 仍在理想礼让线后方：柔和降速至略低于变道车车速，平滑拉开拉链切入空隙
		Out.VirtualYieldGapCm = RawYieldGapCm;
		Out.VirtualYieldFrontSpeedKmh = FMath::Max(0.0f, BestYieldReq->SeekerSpeedKmh * 0.70f);
	}
	else
	{
		// 已贴近或略超理想礼让线但中心落后于变道车：柔和减速让出车头位置，让前方变道车先切入
		Out.VirtualYieldGapCm = FMath::Max(15.0f, RawYieldGapCm);
		Out.VirtualYieldFrontSpeedKmh = 0.0f;
	}
	return Out;
}

EMutualLaneSwapRole UVehicleLaneChangeProcessor::EvaluateMutualLaneSwapRole(
	const FMutualLaneSwapEvalInput& Input,
	const TConstArrayView<FMutualLaneSwapPeer> TargetLanePeers)
{
	if (Input.SelfLaneIndex == INDEX_NONE || Input.SelfTargetLaneIndex == INDEX_NONE || TargetLanePeers.IsEmpty())
	{
		return EMutualLaneSwapRole::None;
	}

	const float SelfHalfLen = FMath::Max(50.0f, Input.SelfHalfLengthCm);
	const FMutualLaneSwapPeer* ClosestSwapPeer = nullptr;
	float BestAbsDelta = FLT_MAX;

	for (const FMutualLaneSwapPeer& Peer : TargetLanePeers)
	{
		if (Peer.PeerHandle == Input.SelfHandle)
		{
			continue;
		}
		if (Peer.LaneChangeState != static_cast<uint8>(EVehicleLaneChangeState::Seeking)
			|| Peer.LaneChangeTargetLane != Input.SelfLaneIndex)
		{
			continue;
		}

		const float PeerHalfLen = FMath::Max(50.0f, Peer.HalfLengthCm);
		const float ConflictSpanCm = SelfHalfLen + PeerHalfLen + 280.0f;
		const float AbsDelta = FMath::Abs(Peer.DistanceAlongLaneCm - Input.SelfProjectedDistOnTargetCm);
		if (AbsDelta < ConflictSpanCm && AbsDelta < BestAbsDelta)
		{
			BestAbsDelta = AbsDelta;
			ClosestSwapPeer = &Peer;
		}
	}

	if (!ClosestSwapPeer)
	{
		return EMutualLaneSwapRole::None;
	}

	// 计算严格对称的双方最小距实线余量：Adjacent 平行车道长度基本一致，PeerDistToSolid ≈ SelfDistToSolid - (PeerDist - SelfProjDist)
	const float SignedSelfAheadCm = Input.SelfProjectedDistOnTargetCm - ClosestSwapPeer->DistanceAlongLaneCm;
	const float EstPeerDistToSolidCm = (Input.SelfDistToSolidStartCm < FLT_MAX * 0.5f)
		? (Input.SelfDistToSolidStartCm + SignedSelfAheadCm)
		: FLT_MAX;
	const float PairMinDistToSolidCm = FMath::Min(Input.SelfDistToSolidStartCm, EstPeerDistToSolidCm);

	// 情况 1：临近实线口（剩余虚线 < 5.5m），留在原地的一方稳留虚线区可成功切入，另一方先驶离腾位
	if (PairMinDistToSolidCm < 550.0f)
	{
		if (Input.bSelfIsPlayerHero != ClosestSwapPeer->bIsPlayerHero)
		{
			return Input.bSelfIsPlayerHero ? EMutualLaneSwapRole::HoldAndWait : EMutualLaneSwapRole::AdvanceFirst;
		}
		if (FMath::Abs(SignedSelfAheadCm) > 35.0f)
		{
			return (SignedSelfAheadCm > 0.0f) ? EMutualLaneSwapRole::AdvanceFirst : EMutualLaneSwapRole::HoldAndWait;
		}
		return (Input.SelfSerial < ClosestSwapPeer->PeerSerial)
			? EMutualLaneSwapRole::AdvanceFirst
			: EMutualLaneSwapRole::HoldAndWait;
	}

	// 情况 2：虚线尚宽敞（>= 5.5m），更靠前的车（或主角车）先加速错开 5.5m，两车均可在虚线区内双赢互换
	if (FMath::Abs(SignedSelfAheadCm) > 35.0f)
	{
		return (SignedSelfAheadCm > 0.0f) ? EMutualLaneSwapRole::AdvanceFirst : EMutualLaneSwapRole::HoldAndWait;
	}
	if (Input.bSelfIsPlayerHero != ClosestSwapPeer->bIsPlayerHero)
	{
		return Input.bSelfIsPlayerHero ? EMutualLaneSwapRole::AdvanceFirst : EMutualLaneSwapRole::HoldAndWait;
	}
	return (Input.SelfSerial < ClosestSwapPeer->PeerSerial)
		? EMutualLaneSwapRole::AdvanceFirst
		: EMutualLaneSwapRole::HoldAndWait;
}

void UVehicleLaneChangeProcessor::EvaluateSmootherStep(const float Progress01, float& OutAlpha, float& OutDerivative)
{
	const float U = FMath::Clamp(Progress01, 0.0f, 1.0f);
	const float U2 = U * U;
	const float U3 = U2 * U;
	OutAlpha = U3 * (U * (U * 6.0f - 15.0f) + 10.0f);
	const float OneMinusU = 1.0f - U;
	OutDerivative = 30.0f * U2 * OneMinusU * OneMinusU;
}

float UVehicleLaneChangeProcessor::GetLaneChangeCooldownSeconds()
{
	return FMath::Max(0.05f, CVarTrafficLaneChangeCooldownSec.GetValueOnAnyThread());
}

FLaneChangeGapEvalResult UVehicleLaneChangeProcessor::EvaluateTargetLaneGapSafety(
	const FLaneChangeGapEvalInput& Input,
	const TConstArrayView<FLaneChangeNeighborVehicle> TargetLaneVehicles)
{
	FLaneChangeGapEvalResult Out;
	const float PersonalityMult = GetGapMultiplierForBehaviorTags(Input.BehaviorTagFlags);
	const float SelfHalfLen = FMath::Max(50.0f, Input.SelfLengthCm * 0.5f);
	const float SelfSpeedCm = FMath::Max(0.0f, Input.SelfSpeedKmh) * LaneChangeKmhToCmPerSec;
	const float BaseFrontGap = FMath::Max(40.0f, Input.BaseMinFrontGapCm);
	const float BaseRearGap = FMath::Max(40.0f, Input.BaseMinRearGapCm);

	for (const FLaneChangeNeighborVehicle& Other : TargetLaneVehicles)
	{
		const float OtherHalfLen = FMath::Max(50.0f, Other.VehicleLengthCm * 0.5f);
		const float CombinedHalfLen = SelfHalfLen + OtherHalfLen;
		const float DeltaDist = Other.DistanceAlongLaneCm - Input.ProjectedDistOnTargetCm;
		const float OtherSpeedCm = FMath::Max(0.0f, Other.SpeedKmh) * LaneChangeKmhToCmPerSec;

		// 1. 严禁直接侧撞物理重叠
		if (FMath::Abs(DeltaDist) < CombinedHalfLen + 45.0f)
		{
			Out.bIsSafe = false;
			if (DeltaDist >= 0.0f)
			{
				Out.MinFrontGapCm = FMath::Min(Out.MinFrontGapCm, DeltaDist - CombinedHalfLen);
			}
			else
			{
				Out.MinRearGapCm = FMath::Min(Out.MinRearGapCm, (-DeltaDist) - CombinedHalfLen);
			}
			return Out;
		}

		if (DeltaDist >= 0.0f)
		{
			// 目标车道前车安全距：静态净空 + 相对逼近时间余量
			const float FrontGap = DeltaDist - CombinedHalfLen;
			Out.MinFrontGapCm = FMath::Min(Out.MinFrontGapCm, FrontGap);
			const float ClosingCm = FMath::Max(0.0f, SelfSpeedCm - OtherSpeedCm);
			const float ReqFrontGap = (BaseFrontGap + ClosingCm * 0.55f) * PersonalityMult;
			if (FrontGap < ReqFrontGap)
			{
				Out.bIsSafe = false;
				return Out;
			}
		}
		else
		{
			// 目标车道后车安全距：静态净空 + 后车逼近制动时间余量
			const float RearGap = (-DeltaDist) - CombinedHalfLen;
			Out.MinRearGapCm = FMath::Min(Out.MinRearGapCm, RearGap);
			const float ClosingCm = FMath::Max(0.0f, OtherSpeedCm - SelfSpeedCm);
			const float ReqRearGap = (BaseRearGap + ClosingCm * 0.85f) * PersonalityMult;
			if (RearGap < ReqRearGap)
			{
				Out.bIsSafe = false;
				return Out;
			}
		}
	}

	return Out;
}

void UVehicleLaneChangeProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UVehicleLaneChangeProcessor_Execute);

	if (!TrafficSimSubsystem || !TrafficSimSubsystem->ZoneGraphStorage)
	{
		return;
	}

	// 每步开头清空上一子步的变道主动礼让请求，确保与本步 SpeedControlProcessor 零帧延迟同步
	TrafficSimSubsystem->ResetActiveLaneChangeYieldRequests();

	if (!FTrafficODRoutingTable::IsAutonomousLaneChangeEnabled())
	{
		return;
	}

	const FTrafficODRoutingTable& Routing = TrafficSimSubsystem->GetODRoutingTable();
	if (!Routing.IsBuilt())
	{
		return;
	}

	const FZoneGraphStorage& Storage = *TrafficSimSubsystem->ZoneGraphStorage;
	const float DeltaTime = Context.GetDeltaTimeSeconds();
	const float BaseDurationSec = FMath::Max(0.6f, CVarTrafficLaneChangeBaseDurationSec.GetValueOnGameThread());
	const float BaseMinFrontGapCm = FMath::Max(50.0f, CVarTrafficLaneChangeMinFrontGapCm.GetValueOnGameThread());
	const float BaseMinRearGapCm = FMath::Max(50.0f, CVarTrafficLaneChangeMinRearGapCm.GetValueOnGameThread());
	const float BaseMaxSeekWaitSec = FMath::Max(0.5f, CVarTrafficLaneChangeMaxSeekWaitSec.GetValueOnGameThread());
	const float MinInitiateSpeedKmh = FMath::Max(0.0f, CVarTrafficLaneChangeMinInitiateSpeedKmh.GetValueOnGameThread());
	const float MultiShiftSpeedCapKmh = FMath::Max(5.0f, CVarTrafficLaneChangeMultiShiftSpeedCapKmh.GetValueOnGameThread());
	const bool bEnableCoopYield = TrafficSimSubsystem->IsLaneChangeCooperativeYieldEnabled();
	const bool bDebugLog = (CVarTrafficLaneChangeDebugLog.GetValueOnGameThread() != 0);

	TArray<FLaneChangeNeighborVehicle, TInlineAllocator<32>> NeighborScratch;
	TArray<FMutualLaneSwapPeer, TInlineAllocator<32>> SwapPeerScratch;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [&](FMassExecutionContext& ExecContext)
	{
		const int32 NumEntities = ExecContext.GetNumEntities();
		TArrayView<FMassVehicleMovementFragment> MoveList = ExecContext.GetMutableFragmentView<FMassVehicleMovementFragment>();

		for (int32 i = 0; i < NumEntities; ++i)
		{
			FMassVehicleMovementFragment& VM = MoveList[i];
			if (VM.bPendingDestroy || VM.bHasCollided || VM.bRouteBrokenAtStopLine)
			{
				VM.bMutualSwapAdvanceFirst = false;
				continue;
			}

			// 默认先清空每帧动态变道控速与互换破锁提示，仅在需要时由本轮决策写入
			VM.LaneChangeSlowdownGapCm = -1.0f;
			VM.LaneChangeSpeedCapKmh = -1.0f;
			VM.bMutualSwapAdvanceFirst = false;

			if (VM.LaneChangeCooldown > 0.0f)
			{
				VM.LaneChangeCooldown = FMath::Max(0.0f, VM.LaneChangeCooldown - DeltaTime);
			}

			const EVehicleLaneChangeState CurState = static_cast<EVehicleLaneChangeState>(VM.LaneChangeState);

			// 正在横向平移过渡中的车辆：若后续还需要二次变道（或贴近实线边界），保持低速柔和限速确保落位后仍有虚线余量二次切道
			if (CurState == EVehicleLaneChangeState::Changing)
			{
				if (VM.TargetGateIndex != INDEX_NONE)
				{
					const int32 CurLaneIdx = VM.LaneLocation.LaneHandle.Index;
					const FTrafficLaneChangeAdvice PostAdvice = Routing.EvaluateLaneChangeAdvice(
						CurLaneIdx, VM.LeftDistance, static_cast<int32>(VM.TargetGateIndex), VM.BehaviorTagFlags);
					if (PostAdvice.RequiredLaneChanges > 0
						&& (PostAdvice.TotalDistToIntersectionCm >= FLT_MAX * 0.5f
							|| (PostAdvice.TotalDistToIntersectionCm - PostAdvice.EffectiveSolidBoundaryCm) < 2000.0f))
					{
						VM.LaneChangeSpeedCapKmh = MultiShiftSpeedCapKmh;
					}
				}
				continue;
			}

			// 无 OD 目标或仍在冷却期则不发起新变道
			if (VM.TargetGateIndex == INDEX_NONE)
			{
				if (CurState != EVehicleLaneChangeState::None)
				{
					ClearSeekingOrAbortedState(VM, 0.0f);
				}
				continue;
			}

			const int32 CurLaneIdx = VM.LaneLocation.LaneHandle.Index;
			if (!Storage.Lanes.IsValidIndex(CurLaneIdx))
			{
				continue;
			}

			const int32 TargetGateIdx = static_cast<int32>(VM.TargetGateIndex);
			const FTrafficLaneChangeAdvice Advice = Routing.EvaluateLaneChangeAdvice(
				CurLaneIdx,
				VM.LeftDistance,
				TargetGateIdx,
				VM.BehaviorTagFlags);

			// 情况 A：当前车道已直达，或无需在本段横向变道
			if (Advice.Feasibility == EODLaneChangeFeasibility::DirectReachable
				|| Advice.RecommendedShiftDir == 0
				|| Advice.NextAdjacentLaneIndex == INDEX_NONE)
			{
				if (CurState != EVehicleLaneChangeState::None)
				{
					ClearSeekingOrAbortedState(VM, 0.0f);
				}
				continue;
			}

			// 情况 B：已越过实线区 / 剩余距离不足 / 整路封死 -> 禁止发起变道（等待按原车道箭头偏航）
			if (Advice.Feasibility != EODLaneChangeFeasibility::ReachableViaLaneChange)
			{
				if (CurState != EVehicleLaneChangeState::None)
				{
					ClearSeekingOrAbortedState(VM, 0.0f);
				}
				continue;
			}

			if (VM.LaneChangeCooldown > 0.0f)
			{
				continue;
			}

			const int32 TargetAdjLane = Advice.NextAdjacentLaneIndex;
			if (!Storage.Lanes.IsValidIndex(TargetAdjLane))
			{
				continue;
			}

			// 进入或维持 Seeking（打转向灯寻隙状态）
			VM.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::Seeking);
			VM.LaneChangeDirection = Advice.RecommendedShiftDir;
			VM.LaneChangeTargetLane = TargetAdjLane;

			const bool bIsAggressive = (VM.BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0;
			const float MaxSeekWaitSec = bIsAggressive ? (BaseMaxSeekWaitSec * 1.4f) : BaseMaxSeekWaitSec;
			const float DistToSolidStartCm = (Advice.TotalDistToIntersectionCm < FLT_MAX * 0.5f)
				? (Advice.TotalDistToIntersectionCm - Advice.EffectiveSolidBoundaryCm)
				: VM.LeftDistance;

			// 紧近实线边界或需多次跨道时，先柔和限速避免高速冲进实线区错过空档
			if (DistToSolidStartCm < 1800.0f || Advice.RequiredLaneChanges >= 2)
			{
				VM.LaneChangeSpeedCapKmh = MultiShiftSpeedCapKmh;
			}

			// 仅在车辆有最低前向车速（防原地螃蟹横移）时检测并尝试切入安全空档
			float CurLaneLen = Routing.GetCachedLaneLength(CurLaneIdx);
			float TgtLaneLen = Routing.GetCachedLaneLength(TargetAdjLane);
			if (CurLaneLen <= KINDA_SMALL_NUMBER)
			{
				UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(CurLaneIdx), CurLaneLen);
			}
			if (TgtLaneLen <= KINDA_SMALL_NUMBER)
			{
				UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(TargetAdjLane), TgtLaneLen);
			}

			const float Ratio = (CurLaneLen > KINDA_SMALL_NUMBER)
				? FMath::Clamp(VM.LaneLocation.DistanceAlongLane / CurLaneLen, 0.0f, 1.0f)
				: 0.0f;
			const float ProjectedTgtDist = FMath::Clamp(Ratio * TgtLaneLen, 0.0f, TgtLaneLen);

			const FMassEntityHandle SelfHandle = ExecContext.GetEntity(i);
			const uint64 SelfSerial = (VM.VehicleRunId != INDEX_NONE)
				? static_cast<uint64>(VM.VehicleRunId)
				: (static_cast<uint64>(static_cast<uint32>(SelfHandle.Index)) + 0x100000000ull);
			NeighborScratch.Reset();
			SwapPeerScratch.Reset();
			if (const TArray<FLaneVehicle>* TargetVehs = TrafficSimSubsystem->LaneToEntitiesMap.Find(TargetAdjLane))
			{
				for (const FLaneVehicle& Other : *TargetVehs)
				{
					if (Other.EntityHandle == SelfHandle)
					{
						continue;
					}
					FLaneChangeNeighborVehicle N;
					N.DistanceAlongLaneCm = Other.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
					N.VehicleLengthCm = Other.VehicleMovementFragment.VehicleLength;
					N.SpeedKmh = Other.VehicleMovementFragment.Speed;
					NeighborScratch.Add(N);

					FMutualLaneSwapPeer Peer;
					Peer.PeerHandle = Other.EntityHandle;
					Peer.PeerSerial = (Other.VehicleMovementFragment.VehicleRunId != INDEX_NONE)
						? static_cast<uint64>(Other.VehicleMovementFragment.VehicleRunId)
						: (static_cast<uint64>(static_cast<uint32>(Other.EntityHandle.Index)) + 0x100000000ull);
					Peer.DistanceAlongLaneCm = Other.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
					Peer.HalfLengthCm = FMath::Max(50.0f, Other.VehicleMovementFragment.VehicleLength * 0.5f);
					Peer.LaneChangeState = Other.VehicleMovementFragment.LaneChangeState;
					Peer.LaneChangeTargetLane = Other.VehicleMovementFragment.LaneChangeTargetLane;
					Peer.bIsPlayerHero = Other.VehicleMovementFragment.bIsPlayerHeroVehicle;
					SwapPeerScratch.Add(Peer);
				}
			}

			FLaneChangeGapEvalInput GapInput;
			GapInput.ProjectedDistOnTargetCm = ProjectedTgtDist;
			GapInput.SelfLengthCm = VM.VehicleLength;
			GapInput.SelfSpeedKmh = VM.Speed;
			GapInput.BehaviorTagFlags = VM.BehaviorTagFlags;
			GapInput.BaseMinFrontGapCm = BaseMinFrontGapCm;
			GapInput.BaseMinRearGapCm = BaseMinRearGapCm;

			const FLaneChangeGapEvalResult GapResult = EvaluateTargetLaneGapSafety(GapInput, NeighborScratch);

			if (GapResult.bIsSafe && VM.Speed >= MinInitiateSpeedKmh)
			{
				FZoneGraphLaneLocation NewTargetLoc;
				if (UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(TargetAdjLane), ProjectedTgtDist, NewTargetLoc))
				{
					// 原子切换逻辑主车道至目标相邻车道，保留原车道作双车道占位与横向平滑插值
					VM.LaneChangeSourceLane = CurLaneIdx;
					VM.LaneChangeTargetLane = TargetAdjLane;
					VM.LaneChangeState = static_cast<uint8>(EVehicleLaneChangeState::Changing);
					VM.LaneChangeDirection = Advice.RecommendedShiftDir;
					VM.LaneChangeProgress = 0.0f;
					const float MultiShiftDurFactor = (Advice.RequiredLaneChanges >= 2) ? 0.88f : 1.0f;
					VM.LaneChangeDuration = FMath::Max(0.55f, BaseDurationSec * MultiShiftDurFactor * GetDurationMultiplierForBehaviorTags(VM.BehaviorTagFlags));
					VM.LaneChangeSeekTime = 0.0f;
					VM.LaneChangeSlowdownGapCm = -1.0f;

					VM.LaneLocation = NewTargetLoc;
					VM.DistanceAlongLane = ProjectedTgtDist;
					VM.LeftDistance = FMath::Max(0.0f, TgtLaneLen - ProjectedTgtDist);

					// 立刻按新目标车道重算 NextLane、DesiredTurnMask 与强制偏航标记
					bool bStepDetour = false;
					VM.NextLane = TrafficSimSubsystem->ChooseNextLaneForOD(
						TargetAdjLane,
						TargetGateIdx,
						VM.DesiredTurnMask,
						VM.VehicleRunId,
						&bStepDetour);
					VM.bForcedDetour = bStepDetour;

					if (bDebugLog)
					{
						UE_LOG(LogTrafficSim, Log,
							TEXT("[LaneChange] %s 发起变道: Lane %d -> %d (Dir=%d, LeftDist=%.0fcm, DistToSolid=%.0fcm, RemChanges=%d, Dur=%.2fs)"),
							*VM.VehID.ToString(), CurLaneIdx, TargetAdjLane, static_cast<int32>(Advice.RecommendedShiftDir),
							VM.LeftDistance, DistToSolidStartCm, static_cast<int32>(Advice.RequiredLaneChanges), VM.LaneChangeDuration);
					}

					// 如果新目标车道还需要继续跨道，保持柔和限速避免过早冲进实线区
					const FTrafficLaneChangeAdvice NextAdvice = Routing.EvaluateLaneChangeAdvice(
						TargetAdjLane, VM.LeftDistance, TargetGateIdx, VM.BehaviorTagFlags);
					if (NextAdvice.RequiredLaneChanges > 0)
					{
						VM.LaneChangeSpeedCapKmh = MultiShiftSpeedCapKmh;
					}

					// 立即向目标车道登记主占位（原车道内本帧已保留旧条目作影子占位），防止同子步另一侧车抢同一空档穿模
					if (TArray<FLaneVehicle>* TargetLaneList = TrafficSimSubsystem->LaneToEntitiesMap.Find(TargetAdjLane))
					{
						TargetLaneList->Add(FLaneVehicle(SelfHandle, VM));
						TargetLaneList->Sort([](const FLaneVehicle& A, const FLaneVehicle& B)
						{
							return A.VehicleMovementFragment.LaneLocation.DistanceAlongLane < B.VehicleMovementFragment.LaneLocation.DistanceAlongLane;
						});
					}
					continue;
				}
			}

			// 检测并排双向互换冲突：严格反对称划分「错位先行方」与「留位让行方」，防止两车同时刹停在实线前死锁
			EMutualLaneSwapRole SwapRole = EMutualLaneSwapRole::None;
			if (!GapResult.bIsSafe && !SwapPeerScratch.IsEmpty())
			{
				FMutualLaneSwapEvalInput SwapInput;
				SwapInput.SelfHandle = SelfHandle;
				SwapInput.SelfSerial = SelfSerial;
				SwapInput.SelfLaneIndex = CurLaneIdx;
				SwapInput.SelfTargetLaneIndex = TargetAdjLane;
				SwapInput.SelfProjectedDistOnTargetCm = ProjectedTgtDist;
				SwapInput.SelfHalfLengthCm = FMath::Max(50.0f, VM.VehicleLength * 0.5f);
				SwapInput.SelfDistToSolidStartCm = DistToSolidStartCm;
				SwapInput.bSelfIsPlayerHero = VM.bIsPlayerHeroVehicle;
				SwapRole = EvaluateMutualLaneSwapRole(SwapInput, SwapPeerScratch);
			}

			if (SwapRole == EMutualLaneSwapRole::AdvanceFirst)
			{
				// 错位先行方：解除实线前刹停与低速压制，利落向前开出 5~6m 拉开纵向空档
				VM.bMutualSwapAdvanceFirst = true;
				VM.LaneChangeSlowdownGapCm = -1.0f;
				VM.LaneChangeSpeedCapKmh = -1.0f;
				VM.LaneChangeSeekTime = FMath::Max(0.0f, VM.LaneChangeSeekTime - DeltaTime * 0.5f);
				continue;
			}

			// 目标车道暂未出现安全空档：在实线起点前柔性减速等隙；
			// 刹停守位线必须预留全部剩余变道所需的最小虚线长度（RequiredLaneChanges * MinDistPerLaneChangeCm + 25cm），
			// 确保车辆在等空隙期间绝不会自己滑过禁变边界白白丧失变道资格！
			const float ReserveForShiftsCm = static_cast<float>(Advice.RequiredLaneChanges) * FTrafficODRoutingTable::GetMinDistPerLaneChangeCm();
			if (!GapResult.bIsSafe && SwapRole == EMutualLaneSwapRole::HoldAndWait)
			{
				VM.LaneChangeSpeedCapKmh = 3.5f;
				if (DistToSolidStartCm < 1400.0f)
				{
					VM.LaneChangeSlowdownGapCm = FMath::Max(0.0f, DistToSolidStartCm - ReserveForShiftsCm - 25.0f);
				}
			}
			else if (!GapResult.bIsSafe && DistToSolidStartCm < 1400.0f)
			{
				VM.LaneChangeSlowdownGapCm = FMath::Max(0.0f, DistToSolidStartCm - ReserveForShiftsCm - 25.0f);
			}

			// 仅在车辆真正逼近实线起点边界且并非因真实红灯停车时才累加寻隙等待超时（bWaitingForSignal 已与变道寻隙严格分离）
			const bool bActivelyBlockedAtSolidBoundary = !GapResult.bIsSafe
				&& !VM.bWaitingForSignal
				&& (VM.LaneChangeSlowdownGapCm >= 0.0f)
				&& (DistToSolidStartCm < 550.0f);
			bool bAbortedThisStep = false;
			if (bActivelyBlockedAtSolidBoundary)
			{
				VM.LaneChangeSeekTime += DeltaTime;
				if (VM.LaneChangeSeekTime >= MaxSeekWaitSec)
				{
					if (bDebugLog)
					{
						UE_LOG(LogTrafficSim, Log,
							TEXT("[LaneChange] %s 实线前寻隙超时(%.1fs)放弃本轮等待: Lane=%d LeftDist=%.0fcm DistToSolid=%.0fcm"),
							*VM.VehID.ToString(), VM.LaneChangeSeekTime, CurLaneIdx, VM.LeftDistance, DistToSolidStartCm);
					}
					// 寻隙超时：放弃本轮强等，放行进入实线/原车道箭头，避免永久堵死触发误判死锁
					ClearSeekingOrAbortedState(VM, 1.0f);
					bAbortedThisStep = true;
				}
			}
			else
			{
				VM.LaneChangeSeekTime = FMath::Max(0.0f, VM.LaneChangeSeekTime - DeltaTime * 0.5f);
			}

			// 未切入且未放弃，且非真实红灯完全驻停状态时：向目标相邻车道发布零延迟拉链式礼让请求，供本步 SpeedControlProcessor 驱动后车主动让隙
			if (bEnableCoopYield && !bAbortedThisStep && (!VM.bWaitingForSignal || VM.Speed >= 0.5f))
			{
				FLaneChangeYieldRequest YieldReq;
				YieldReq.SeekerHandle = SelfHandle;
				YieldReq.SeekerSerial = SelfSerial;
				YieldReq.SourceLaneIndex = CurLaneIdx;
				YieldReq.TargetLaneIndex = TargetAdjLane;
				YieldReq.ProjectedDistOnTargetCm = ProjectedTgtDist;
				YieldReq.SeekerHalfLengthCm = FMath::Max(50.0f, VM.VehicleLength * 0.5f);
				YieldReq.SeekerSpeedKmh = FMath::Max(0.0f, VM.Speed);
				YieldReq.SeekerBehaviorTagFlags = VM.BehaviorTagFlags;
				YieldReq.bSeekerIsPlayerHero = VM.bIsPlayerHeroVehicle;
				TrafficSimSubsystem->RegisterLaneChangeYieldRequest(YieldReq);
			}
		}
	});
}
