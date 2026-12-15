// Fill out your copyright notice in the Description page of Project Settings.


#include "TrafficLightCountingProcessor.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficLightFragment.h"
#include "MassExecutionContext.h"
#include "TrafficSimSubsystem.h"
#include "MassCommonFragments.h"
#include "TrafficTypes.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"

static TAutoConsoleVariable<int32> CVarTrafficSignalUseDeterministicPlan(
	TEXT("TrafficSim.Signal.UseDeterministicPlan"),
	1,
	TEXT("是否启用基于预设合法相位库的确定性周期控制 (1=启用, 0=回退旧轮询)"),
	ECVF_Default);

UTrafficLightCountingProcessor::UTrafficLightCountingProcessor():EntityQuery(*this)
{
	ExecutionOrder.ExecuteInGroup = FName(TEXT("TrafficSim"));
	ExecutionOrder.ExecuteBefore.Add(FName(TEXT("SpeedControlProcessor")));

	bAutoRegisterWithProcessingPhases = false;
	bRequiresGameThreadExecution = true;
}

void UTrafficLightCountingProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FTrafficLightFragment>(EMassFragmentAccess::ReadWrite);
//	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
//	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
//	EntityQuery.AddRequirement<FMassRepresentationFragment>(EMassFragmentAccess::ReadWrite);
//	EntityQuery.AddRequirement<FMassRepresentationLODFragment >(EMassFragmentAccess::ReadOnly);
}

void UTrafficLightCountingProcessor::Initialize(UObject& Owner)
{
	TrafficSimSubsystem = Owner.GetWorld()->GetSubsystem<UTrafficSimSubsystem>();
	if(!TrafficSimSubsystem)
	{
		UE_LOG(LogTemp, Error, TEXT("UTrafficLightCountingProcessor::Initialize: TrafficSimSubsystem is null"));
		return;
	}
	TrafficLightSubsystem = Owner.GetWorld()->GetSubsystem<UTrafficLightSubsystem>();
	if(!TrafficLightSubsystem)
	{
		UE_LOG(LogTemp, Error, TEXT("UTrafficLightCountingProcessor::Initialize: TrafficLightSubsystem is null"));
		return;
	}
}

void UTrafficLightCountingProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UTrafficLightCountingProcessor_Execute);

	if (!TrafficLightSubsystem || !TrafficSimSubsystem)
	{
		return;
	}

	const float DeltaTime = Context.GetDeltaTimeSeconds();
	const bool bUseDeterministic = (CVarTrafficSignalUseDeterministicPlan.GetValueOnGameThread() != 0);
	if (bUseDeterministic)
	{
		TrafficLightSubsystem->AdvanceSignalSimTime(DeltaTime);
		TrafficLightSubsystem->MarkProcessorTickedThisFrame();
		TrafficLightSubsystem->FlushPendingSignalPlanUpdates(&EntityManager);
		TrafficLightSubsystem->EvaluateSubsystemDrivenZonesAtCurrentTime();
	}

	const double SimTime = TrafficLightSubsystem->GetSignalSimTimeSeconds();
	TArray<int32> ChangedZones;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [this, DeltaTime, bUseDeterministic, SimTime, &ChangedZones](FMassExecutionContext& Context)
	{
		const TArrayView<FTrafficLightFragment>& TrafficLightFragments = Context.GetMutableFragmentView<FTrafficLightFragment>();
		for (int32 i = 0; i < Context.GetNumEntities(); i++)
		{
			FTrafficLightFragment& TrafficLightFragment = TrafficLightFragments[i];
			if (bUseDeterministic && TrafficLightFragment.bUseSignalPlan && !TrafficLightFragment.PhaseControll)
			{
				const uint64 TargetRev = TrafficLightSubsystem->ActiveSignalPlanRevisions.FindRef(TrafficLightFragment.ZoneIndex);
				if (TargetRev != 0 && TargetRev != TrafficLightFragment.AppliedPlanRevision)
				{
					if (const FIntersectionSignalPlan* LatestPlan = TrafficLightSubsystem->ActiveSignalPlans.Find(TrafficLightFragment.ZoneIndex))
					{
						TrafficLightFragment.ActiveSignalPlan = *LatestPlan;
						TrafficLightFragment.AppliedPlanRevision = TargetRev;
						if (TrafficSimSubsystem->ZoneGraphStorage)
						{
							TrafficLightSubsystem->ResolvePhaseOpenLanes(
								*TrafficSimSubsystem->ZoneGraphStorage,
								TrafficLightFragment.ActiveSignalPlan,
								TrafficLightFragment.ResolvedPhases);
						}
					}
				}
				else if (TrafficLightFragment.ResolvedPhases.IsEmpty() && TrafficSimSubsystem->ZoneGraphStorage)
				{
					TrafficLightSubsystem->ResolvePhaseOpenLanes(
						*TrafficSimSubsystem->ZoneGraphStorage,
						TrafficLightFragment.ActiveSignalPlan,
						TrafficLightFragment.ResolvedPhases);
				}

				FIntersectionSignalRuntimeState RuntimeState;
				TArray<int32> OpenLanes;
				if (UTrafficLightSubsystem::EvaluateSignalPlanAtTime(
					TrafficLightFragment.ActiveSignalPlan,
					TrafficLightFragment.ResolvedPhases,
					SimTime,
					RuntimeState,
					OpenLanes))
				{
					const bool bChanged = (TrafficLightFragment.ActivePlanPhaseIndex != RuntimeState.ActivePhaseIndex)
						|| (TrafficLightFragment.bActivePlanInClearance != RuntimeState.bInClearance);
					TrafficLightFragment.ActivePlanPhaseIndex = RuntimeState.ActivePhaseIndex;
					TrafficLightFragment.bActivePlanInClearance = RuntimeState.bInClearance;
					TrafficLightFragment.TimeInDuration = RuntimeState.RemainingSeconds;
					TrafficLightFragment.CurrentPhase = RuntimeState.ActivePhaseId;
					if (bChanged)
					{
						TrafficLightSubsystem->SetPhaseLanesOpenedWithState(TrafficLightFragment.ZoneIndex, OpenLanes, RuntimeState.bInClearance);
						ChangedZones.AddUnique(TrafficLightFragment.ZoneIndex);
					}
				}
				continue;
			}

			double& TimeInDuration = TrafficLightFragment.TimeInDuration;
			TimeInDuration -= DeltaTime;

			//Default to Auto Set Pass Lanes 
			if(!TrafficLightFragment.PhaseControll)
			{
				int32& SideIndex = TrafficLightFragment.CurrentSide;
				if (TimeInDuration <= 0.f)
				{
					ETrafficSignalType& CurrentSignal = TrafficLightFragment.CurrentLightState;
					TArray<ETrafficSignalType> SignalSequence;
					TrafficLightFragment.LightDurations.GetKeys(SignalSequence);
					const FIntersectionData* IntersectionData = TrafficLightSubsystem->IntersectionDatas.Find(TrafficLightFragment.ZoneIndex);
					if (!IntersectionData)
					{
						UE_LOG(LogTemp, Error, TEXT("UTrafficLightCountingProcessor::Execute: IntersectionData is null of ZoneIndex:%d"), TrafficLightFragment.ZoneIndex);
						continue;
					}

					int32 SequenceIndex = SignalSequence.IndexOfByKey(CurrentSignal);
					if (SequenceIndex == INDEX_NONE)
					{
						UE_LOG(LogTemp, Error, TEXT("UTrafficLightCountingProcessor::Execute: SignalSequence.IndexOfByKey(CurrentSignal) returned INDEX_NONE"));
						return;
					}
					else if (SequenceIndex + 1 < SignalSequence.Num())
					{
						SequenceIndex= (SequenceIndex+1)% SignalSequence.Num();
						CurrentSignal = SignalSequence[SequenceIndex];
					}
					else
					{
						SideIndex = (SideIndex + 1) % (*IntersectionData).Sides.Num();
						CurrentSignal = SignalSequence[0];
					}
					TimeInDuration = TrafficLightFragment.LightDurations[CurrentSignal];

					TrafficLightSubsystem->SetCrossBySignalState(TrafficLightFragment.ZoneIndex, CurrentSignal, SideIndex);
					ChangedZones.AddUnique(TrafficLightFragment.ZoneIndex);
				}
			}
			//Set Pass Lanes By PhaseList
			else
			{
				if (TimeInDuration <= 5.f && TrafficLightFragment.bRemainToYellow)
				{
					TrafficLightFragment.bRemainToYellow = false;
					TArray<int32> EmptyOpenLanes;
					TrafficLightSubsystem->SetPhaseLanesOpenedWithState(TrafficLightFragment.ZoneIndex, EmptyOpenLanes, true);
					ChangedZones.AddUnique(TrafficLightFragment.ZoneIndex);
				}
				if(TimeInDuration <= 0.f)
				{
					if (TrafficLightFragment.PhaseList.Num()==0)
					{
						TrafficLightFragment.PhaseControll = false;
						continue;
					}
					TTuple<FName, double, double> CurPhase= TrafficLightFragment.PhaseList[0];
					TrafficLightFragment.CurrentPhase = CurPhase.Get<0>();
					TrafficLightFragment.PhaseList.RemoveAt(0);

					TimeInDuration = CurPhase.Get<2>()-CurPhase.Get<1>();
					FName PhaseName = CurPhase.Get<0>();
					if(!TrafficLightFragment.CrossPhaseLanes.Contains(PhaseName))
					{
						UE_LOG(LogTemp, Error, TEXT("UTrafficLightCountingProcessor::Execute: CrossPhaseLanes not contains PhaseName:%s"), *PhaseName.ToString());
						continue;
					}

					TrafficLightSubsystem->SetPhaseLanesOpenedWithState(TrafficLightFragment.ZoneIndex, TrafficLightFragment.CrossPhaseLanes[PhaseName], false);
					ChangedZones.AddUnique(TrafficLightFragment.ZoneIndex);
					TrafficLightFragment.bRemainToYellow = true;
				}
			}
		}
	});

	for (const int32 ZoneIndex : ChangedZones)
	{
		TrafficLightSubsystem->NotifyIntersectionSignalStateChanged(ZoneIndex);
	}
}
