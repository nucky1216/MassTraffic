// Copyright Epic Games, Inc. All Rights Reserved.

#include "VehiclePaintCustomDataProcessor.h"
#include "HAL/IConsoleManager.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "MassLODFragments.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
#include "MassRepresentationTypes.h"
#include "MassUpdateISMProcessor.h"
#include "MassVehicleMovementFragment.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficStagingTypes.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarTrafficVisualEnableFixedPaintCustomData(
		TEXT("TrafficSim.Visual.EnableFixedPaintCustomData"),
		1,
		TEXT("是否每帧为 Mass 车辆 ISM 写入确定性车漆与刹车灯 PackedParam1 CustomData (1=启用, 0=回退材质随机)"),
		ECVF_Default);
}

UVehiclePaintCustomDataProcessor::UVehiclePaintCustomDataProcessor()
	: EntityQuery(*this)
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Standalone);
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::Representation);
	ExecutionOrder.ExecuteBefore.Add(UMassUpdateISMProcessor::StaticClass()->GetFName());
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

void UVehiclePaintCustomDataProcessor::ConfigureQueries()
{
	// 严格对齐 UMassUpdateISMProcessor 的查询与过滤条件，确保实例追加顺序 1:1 匹配
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassRepresentationFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddChunkRequirement<FMassVisualizationChunkFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.SetChunkFilter(&FMassVisualizationChunkFragment::AreAnyEntitiesVisibleInChunk);
	EntityQuery.AddSharedRequirement<FMassRepresentationSubsystemSharedFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FMassStaticRepresentationTag>(EMassFragmentPresence::None);
}

void UVehiclePaintCustomDataProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	if (CVarTrafficVisualEnableFixedPaintCustomData.GetValueOnGameThread() == 0)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(UVehiclePaintCustomDataProcessor_Execute);

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [](FMassExecutionContext& ExecContext)
	{
		UMassRepresentationSubsystem* RepresentationSubsystem = ExecContext.GetSharedFragment<FMassRepresentationSubsystemSharedFragment>().RepresentationSubsystem;
		if (!RepresentationSubsystem)
		{
			return;
		}
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepresentationSubsystem->GetMutableInstancedStaticMeshInfos();

		const TConstArrayView<FMassVehicleMovementFragment> MoveList = ExecContext.GetFragmentView<FMassVehicleMovementFragment>();
		const TConstArrayView<FMassRepresentationFragment> RepList = ExecContext.GetFragmentView<FMassRepresentationFragment>();
		const TConstArrayView<FMassRepresentationLODFragment> LODList = ExecContext.GetFragmentView<FMassRepresentationLODFragment>();

		const int32 NumEntities = ExecContext.GetNumEntities();
		for (int32 EntityIdx = 0; EntityIdx < NumEntities; ++EntityIdx)
		{
			const FMassRepresentationFragment& Rep = RepList[EntityIdx];
			if (Rep.CurrentRepresentation != EMassRepresentationType::StaticMeshInstance
				|| Rep.StaticMeshDescIndex == INDEX_NONE)
			{
				continue;
			}

			const FMassVehicleMovementFragment& Move = MoveList[EntityIdx];
			const float PaintFrac = (Move.PaintRandomFraction > 0.01f && Move.PaintRandomFraction < 0.99f)
				? Move.PaintRandomFraction
				: TrafficVehicleVisualUtil::ComputeDeterministicPaintFraction(
					1337,
					Move.VehicleRunId != INDEX_NONE ? Move.VehicleRunId : ExecContext.GetEntity(EntityIdx).SerialNumber,
					0);

			// 高 16 位：等红灯、明显减速或排队停车时亮起左右刹车灯（bit 4 & bit 5）
			uint16 LightFlags = 0u;
			const bool bBraking = Move.bWaitingForSignal
				|| Move.bRouteBrokenAtStopLine
				|| (Move.Speed < 3.0f)
				|| (Move.TargetSpeed + 6.0f < Move.Speed);
			if (bBraking)
			{
				LightFlags |= static_cast<uint16>((1u << 4) | (1u << 5));
			}

			const float PackedParam1 = TrafficVehicleVisualUtil::PackMassTrafficCustomDataParam1(PaintFrac, LightFlags);
			const FMassRepresentationLODFragment& RepLOD = LODList[EntityIdx];
			ISMInfos[Rep.StaticMeshDescIndex].AddBatchedCustomData(
				PackedParam1,
				RepLOD.LODSignificance,
				Rep.PrevLODSignificance);
		}
	});
}
