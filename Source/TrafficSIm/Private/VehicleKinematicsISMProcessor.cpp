#include "VehicleKinematicsISMProcessor.h"
#include "HAL/IConsoleManager.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "MassLODFragments.h"
#include "MassLODTypes.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
#include "MassRepresentationTypes.h"
#include "MassUpdateISMProcessor.h"
#include "MassVehicleMovementFragment.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "VehicleKinematicsFragment.h"

UVehicleKinematicsISMProcessor::UVehicleKinematicsISMProcessor()
	: EntityQuery(*this)
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Standalone);
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::Representation);
	ExecutionOrder.ExecuteBefore.Add(UMassUpdateISMProcessor::StaticClass()->GetFName());
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

void UVehicleKinematicsISMProcessor::ConfigureQueries()
{
	EntityQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassRepresentationFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FVehicleKinematicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddConstSharedRequirement<FVehicleWheelRigSharedFragment>(EMassFragmentPresence::All);
	EntityQuery.AddChunkRequirement<FMassVisualizationChunkFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.SetChunkFilter(&FMassVisualizationChunkFragment::AreAnyEntitiesVisibleInChunk);
	EntityQuery.AddSharedRequirement<FMassRepresentationSubsystemSharedFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FMassStaticRepresentationTag>(EMassFragmentPresence::None);
}

int32 UVehicleKinematicsISMProcessor::SubmitWheelsForEntity(
	const FMassEntityHandle EntityHandle,
	FMassInstancedStaticMeshInfo& WheelISMInfo,
	const FMassInstancedStaticMeshInfo* BodyISMInfo,
	const FTransform& FallbackBodyTransform,
	const FMassRepresentationFragment& Representation,
	const FMassRepresentationLODFragment& RepresentationLOD,
	const FVehicleKinematicsFragment& Kinematics,
	const FVehicleWheelRigSharedFragment& WheelRig,
	const bool bKinematicsEnabled,
	const int32 MaxKinematicsLOD)
{
	if (Representation.CurrentRepresentation != EMassRepresentationType::StaticMeshInstance
		|| WheelRig.WheelMounts.IsEmpty())
	{
		return 0;
	}

	// 仅在近景分体 LOD 区间绘制独立车轮；中远景切回一体整车后停止提交，ISMC 自动回收实例
	if (RepresentationLOD.LODSignificance >= WheelRig.WheelMaxLODSignificance)
	{
		return 0;
	}

	const FTransform RawCurGround = Kinematics.bHasGroundTransform ? Kinematics.GroundTransform : FallbackBodyTransform;
	const FTransform RawPrevGround = Kinematics.bHasGroundTransform ? Kinematics.PrevGroundTransform : RawCurGround;

	FTransform CurBase = RawCurGround;
	FTransform PrevBase = RawPrevGround;
	if (BodyISMInfo && BodyISMInfo->ShouldUseTransformOffset())
	{
		const FTransform Offset = BodyISMInfo->GetTransformOffset();
		CurBase = Offset * RawCurGround;
		PrevBase = Offset * RawPrevGround;
	}

	const bool bAnimateWheels = bKinematicsEnabled
		&& (static_cast<int32>(RepresentationLOD.LOD) <= MaxKinematicsLOD);

	const float CurRoll = bAnimateWheels ? Kinematics.WheelRollAngle : 0.0f;
	const float CurSteer = bAnimateWheels ? Kinematics.FrontSteerAngle : 0.0f;
	const float PrevRoll = bAnimateWheels ? Kinematics.PrevWheelRollAngle : 0.0f;
	const float PrevSteer = bAnimateWheels ? Kinematics.PrevFrontSteerAngle : 0.0f;

	int32 Submitted = 0;
	const int32 NumMounts = WheelRig.WheelMounts.Num();
	for (int32 WheelIdx = 0; WheelIdx < NumMounts; ++WheelIdx)
	{
		const FVehicleWheelMount& Mount = WheelRig.WheelMounts[WheelIdx];
		const FTransform CurWheelWorld = FVehicleKinematicsSolver::ComputeWheelWorldTransform(
			CurBase, Mount, WheelRig.BaseWheelRadiusCm, WheelRig.BaseWheelWidthCm, CurRoll, CurSteer);
		const FTransform PrevWheelWorld = FVehicleKinematicsSolver::ComputeWheelWorldTransform(
			PrevBase, Mount, WheelRig.BaseWheelRadiusCm, WheelRig.BaseWheelWidthCm, PrevRoll, PrevSteer);

		const int32 WheelInstanceId = FVehicleKinematicsSolver::MakeWheelInstanceId(EntityHandle, WheelIdx);
		WheelISMInfo.AddBatchedTransform(
			WheelInstanceId,
			CurWheelWorld,
			PrevWheelWorld,
			/*LODSignificance=*/0.0f,
			/*PrevLODSignificance=*/-1.0f);
		++Submitted;
	}
	return Submitted;
}

void UVehicleKinematicsISMProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UVehicleKinematicsISMProcessor_Execute);

	bool bKinematicsEnabled = true;
	if (const IConsoleVariable* EnableVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.Kinematics.Enable")))
	{
		bKinematicsEnabled = (EnableVar->GetInt() != 0);
	}

	int32 MaxKinematicsLOD = 0;
	if (const IConsoleVariable* MaxLODVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.Kinematics.MaxLOD")))
	{
		MaxKinematicsLOD = FMath::Clamp(MaxLODVar->GetInt(), 0, static_cast<int32>(EMassLOD::Off));
	}

	bool bDebugLog = false;
	if (const IConsoleVariable* DebugVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TrafficSim.Kinematics.DebugLog")))
	{
		bDebugLog = (DebugVar->GetInt() != 0);
	}

	int32 VehiclesSubmitted = 0;
	int32 WheelsSubmitted = 0;
	int32 SkippedFarLOD = 0;

	EntityQuery.ForEachEntityChunk(EntityManager, Context, [bKinematicsEnabled, MaxKinematicsLOD, &VehiclesSubmitted, &WheelsSubmitted, &SkippedFarLOD](FMassExecutionContext& ExecContext)
	{
		UMassRepresentationSubsystem* RepresentationSubsystem = ExecContext.GetSharedFragment<FMassRepresentationSubsystemSharedFragment>().RepresentationSubsystem;
		if (!RepresentationSubsystem)
		{
			return;
		}
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepresentationSubsystem->GetMutableInstancedStaticMeshInfos();

		const FVehicleWheelRigSharedFragment& WheelRig = ExecContext.GetConstSharedFragment<FVehicleWheelRigSharedFragment>();
		if (WheelRig.WheelMounts.IsEmpty())
		{
			return;
		}

		const TConstArrayView<FMassVehicleMovementFragment> MoveList = ExecContext.GetFragmentView<FMassVehicleMovementFragment>();
		const TConstArrayView<FTransformFragment> TransformList = ExecContext.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FMassRepresentationFragment> RepList = ExecContext.GetFragmentView<FMassRepresentationFragment>();
		const TConstArrayView<FMassRepresentationLODFragment> LODList = ExecContext.GetFragmentView<FMassRepresentationLODFragment>();
		const TConstArrayView<FVehicleKinematicsFragment> KinematicsList = ExecContext.GetFragmentView<FVehicleKinematicsFragment>();

		const int32 NumEntities = ExecContext.GetNumEntities();
		for (int32 EntityIdx = 0; EntityIdx < NumEntities; ++EntityIdx)
		{
			if (MoveList[EntityIdx].bDetachedToCrashActor)
			{
				continue;
			}
			const FMassRepresentationFragment& Rep = RepList[EntityIdx];
			const FVehicleKinematicsFragment& Kin = KinematicsList[EntityIdx];
			if (Rep.CurrentRepresentation != EMassRepresentationType::StaticMeshInstance
				|| Kin.WheelStaticMeshDescIndex == INDEX_NONE)
			{
				continue;
			}

			if (LODList[EntityIdx].LODSignificance >= WheelRig.WheelMaxLODSignificance)
			{
				++SkippedFarLOD;
				continue;
			}

			const FMassInstancedStaticMeshInfo* BodyInfo = (Rep.StaticMeshDescIndex != INDEX_NONE)
				? &ISMInfos[Rep.StaticMeshDescIndex]
				: nullptr;

			const int32 Added = SubmitWheelsForEntity(
				ExecContext.GetEntity(EntityIdx),
				ISMInfos[Kin.WheelStaticMeshDescIndex],
				BodyInfo,
				TransformList[EntityIdx].GetTransform(),
				Rep,
				LODList[EntityIdx],
				Kin,
				WheelRig,
				bKinematicsEnabled,
				MaxKinematicsLOD);

			if (Added > 0)
			{
				++VehiclesSubmitted;
				WheelsSubmitted += Added;
			}
		}
	});

	if (bDebugLog)
	{
		static double LastWheelLogTime = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (Now - LastWheelLogTime >= 2.0)
		{
			LastWheelLogTime = Now;
			UE_LOG(LogTemp, Log,
				TEXT("[WheelISM] Vehicles=%d WheelsSubmitted=%d SkippedFarLOD=%d (Enabled=%d MaxLOD=%d)"),
				VehiclesSubmitted, WheelsSubmitted, SkippedFarLOD,
				bKinematicsEnabled ? 1 : 0, MaxKinematicsLOD);
		}
	}
}
