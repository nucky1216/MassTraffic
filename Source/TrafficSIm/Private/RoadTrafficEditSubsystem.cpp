#include "RoadTrafficEditSubsystem.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "MassEntitySubsystem.h"
#include "MassZoneGraphNavigationFragments.h"
#include "MassExecutionContext.h"
#include "MassSimulationSubsystem.h"
#include "MassSpawner.h"
#include "MassSpawnerSubsystem.h"
#include "MassVehicleMovementFragment.h"
#include "TrafficCommonFragments.h"
#include "TrafficSimSubsystem.h"
#include "TrafficLightSubsystem.h"
#include "TrafficLightFragment.h"
#include "ZoneGraphData.h"

URoadTrafficEditSubsystem::URoadTrafficEditSubsystem()
{
	VehicleQuery.AddRequirement<FMassVehicleMovementFragment>(EMassFragmentAccess::ReadOnly);
	SpawnPointQuery.AddRequirement<FMassSpawnPointFragment>(EMassFragmentAccess::ReadOnly);
	SignalQuery.AddRequirement<FTrafficLightFragment>(EMassFragmentAccess::ReadOnly);
	NavigationQuery.AddRequirement<FMassZoneGraphLaneLocationFragment>(EMassFragmentAccess::ReadOnly);
}

void URoadTrafficEditSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (GetWorld() == nullptr || !GetWorld()->IsGameWorld())
	{
		return;
	}

	TrafficSim = Collection.InitializeDependency<UTrafficSimSubsystem>();
	MassEntities = Collection.InitializeDependency<UMassEntitySubsystem>();
	MassSimulation = Collection.InitializeDependency<UMassSimulationSubsystem>();
	MassSpawner = Collection.InitializeDependency<UMassSpawnerSubsystem>();
	if (UMassSimulationSubsystem* Simulation = MassSimulation.Get())
	{
		PhaseEndHandle = Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd)
			.AddUObject(this, &URoadTrafficEditSubsystem::HandleMassFrameEnd);
	}
}

void URoadTrafficEditSubsystem::Deinitialize()
{
	if (UMassSimulationSubsystem* Simulation = MassSimulation.Get())
	{
		Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd).Remove(PhaseEndHandle);
	}
	TargetData.Reset();
	TrafficSim.Reset();
	MassSimulation.Reset();
	MassEntities.Reset();
	MassSpawner.Reset();
	Super::Deinitialize();
}

bool URoadTrafficEditSubsystem::ValidateWorld(AZoneGraphData*& OutData, FString& OutError) const
{
	OutData = nullptr;
	OutError.Reset();
	UWorld* World = GetWorld();
	if (World == nullptr || !World->IsGameWorld() || World->GetNetMode() != NM_Standalone)
	{
		OutError = TEXT("受控草稿编辑仅支持单机游戏世界。");
		return false;
	}
	for (TActorIterator<AMassSpawner> It(World); It; ++It)
	{
		if (IsValid(*It) && !It->IsActorBeingDestroyed())
		{
			OutError = TEXT("当前世界存在 MassSpawner；其异步请求尚未纳入协调，请先移除并确认已停止生成。");
			return false;
		}
	}
	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (!IsValid(*It) || It->IsActorBeingDestroyed())
		{
			continue;
		}
		if (OutData != nullptr)
		{
			OutError = TEXT("受控草稿编辑暂只支持一个 ZoneGraph 数据集。");
			return false;
		}
		OutData = *It;
	}
	if (OutData == nullptr || OutData->GetShapeSnapshots().IsEmpty())
	{
		OutError = TEXT("当前世界缺少具有形状快照的 ZoneGraph 数据集。");
		return false;
	}
	const UTrafficSimSubsystem* Subsystem = TrafficSim.Get();
	if (Subsystem == nullptr || MassEntities.Get() == nullptr || MassSimulation.Get() == nullptr || MassSpawner.Get() == nullptr)
	{
		OutError = TEXT("TrafficSim 或 Mass 子系统不可用。");
		return false;
	}
	if (Subsystem->World != World || Subsystem->ZoneGraphStorage != &OutData->GetStorage())
	{
		OutError = TEXT("TrafficSim 尚未绑定当前世界的唯一数据集，请等待关卡初始化完成。");
		return false;
	}
	return true;
}

bool URoadTrafficEditSubsystem::CanPublishDraft(const AZoneGraphData* Data, FString& Error)
{
	AZoneGraphData* CurrentData = nullptr;
	if (Phase != ERoadTrafficEditPhase::DraftEditing || !IsInGameThread())
	{
		Error = TEXT("请先停止并清除车流。");
		return false;
	}
	if (!ValidateWorld(CurrentData, Error)) return false;
	if (CurrentData != Data || TargetData.Get() != Data)
	{
		Error = TEXT("活动路网已变化，请重新进入编辑。");
		return false;
	}
	FMassEntityManager& Entities = MassEntities->GetMutableEntityManager();
	if (Entities.IsProcessing() || VehicleQuery.HasMatchingEntities(Entities) || SpawnPointQuery.HasMatchingEntities(Entities))
	{
		Error = TEXT("Mass 正在运行或仍有车辆、生成点，请等待清理。");
		return false;
	}
	const UTrafficLightSubsystem* Lights = GetWorld()->GetSubsystem<UTrafficLightSubsystem>();
	if (NavigationQuery.HasMatchingEntities(Entities))
	{
		Error = TEXT("导航实体仍在使用活动车道，无法替换路网。");
		return false;
	}
	if (SignalQuery.HasMatchingEntities(Entities) || (Lights && Lights->HasLegacyUnrebindableSignalBindings()))
	{
		Error = TEXT("信号控制仍绑定旧车道，当前无法应用，请保留草稿。");
		return false;
	}
	return true;
}

bool URoadTrafficEditSubsystem::RequestEnterDraftEditing()
{
	if (!IsInGameThread())
	{
		return false;
	}
	AZoneGraphData* Data = nullptr;
	FString Error;
	if (!ValidateWorld(Data, Error))
	{
		SetPhase(IsTrafficControlActive() ? ERoadTrafficEditPhase::Blocked : ERoadTrafficEditPhase::Unmanaged, Error);
		return false;
	}
	if (IsTrafficControlActive() && TargetData.Get() != Data)
	{
		SetPhase(ERoadTrafficEditPhase::Blocked, TEXT("编辑阶段绑定的数据集已变化，请重新加载关卡。"));
		return false;
	}
	if (Phase == ERoadTrafficEditPhase::Preparing || Phase == ERoadTrafficEditPhase::DraftEditing)
	{
		return true;
	}

	TargetData = Data;
	TrafficSim->SuspendTrafficSpawning();
	SetPhase(ERoadTrafficEditPhase::Preparing, FString());
	return Phase == ERoadTrafficEditPhase::Preparing || Phase == ERoadTrafficEditPhase::DraftEditing;
}

bool URoadTrafficEditSubsystem::ExitDraftEditingForSimulation(FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread())
	{
		OutError = TEXT("退出编辑态必须在游戏线程执行。");
		return false;
	}

	UTrafficSimSubsystem* Subsystem = TrafficSim.Get();
	if (Phase == ERoadTrafficEditPhase::Unmanaged)
	{
		if (Subsystem)
		{
			Subsystem->ResumeTrafficSpawning();
		}
		return true;
	}
	if (Phase == ERoadTrafficEditPhase::DraftEditing)
	{
		TargetData.Reset();
		if (Subsystem)
		{
			Subsystem->ResumeTrafficSpawning();
		}
		SetPhase(ERoadTrafficEditPhase::Unmanaged, FString());
		return true;
	}

	OutError = LastError.IsEmpty() ? TEXT("当前处于受阻或清理过渡期，无法切换到运行态。") : LastError;
	return false;
}

bool URoadTrafficEditSubsystem::RemoveManagedTraffic(FString& OutError)
{
	UMassEntitySubsystem* Entities = MassEntities.Get();
	UMassSpawnerSubsystem* Spawner = MassSpawner.Get();
	UTrafficSimSubsystem* Subsystem = TrafficSim.Get();
	if (Entities == nullptr || Spawner == nullptr || Subsystem == nullptr)
	{
		OutError = TEXT("清理车辆时 Mass 或 TrafficSim 子系统已失效。");
		return false;
	}
	FMassEntityManager& EntityManager = Entities->GetMutableEntityManager();
	if (EntityManager.IsProcessing())
	{
		OutError = TEXT("Mass 仍在处理实体，无法在当前时机清理。");
		return false;
	}

	TSet<FMassEntityHandle> UniqueEntities;
	TSet<FName> VehicleIds;
	FMassExecutionContext Context(EntityManager, 0.0f, false);
	VehicleQuery.ForEachEntityChunk(EntityManager, Context, [&UniqueEntities, &VehicleIds](FMassExecutionContext& Chunk)
	{
		const TConstArrayView<FMassVehicleMovementFragment> Vehicles = Chunk.GetFragmentView<FMassVehicleMovementFragment>();
		for (int32 Index = 0; Index < Chunk.GetNumEntities(); ++Index)
		{
			UniqueEntities.Add(Chunk.GetEntity(Index));
			if (!Vehicles[Index].VehID.IsNone())
			{
				VehicleIds.Add(Vehicles[Index].VehID);
			}
		}
	});
	SpawnPointQuery.ForEachEntityChunk(EntityManager, Context, [&UniqueEntities](FMassExecutionContext& Chunk)
	{
		for (int32 Index = 0; Index < Chunk.GetNumEntities(); ++Index)
		{
			UniqueEntities.Add(Chunk.GetEntity(Index));
		}
	});

	if (!UniqueEntities.IsEmpty())
	{
		Spawner->DestroyEntities(UniqueEntities.Array());
	}
	if (MassEntities.Get() != Entities || MassSpawner.Get() != Spawner || TrafficSim.Get() != Subsystem)
	{
		OutError = TEXT("清理车辆期间 Mass 或 TrafficSim 子系统已失效。");
		return false;
	}
	if (VehicleQuery.HasMatchingEntities(EntityManager) || SpawnPointQuery.HasMatchingEntities(EntityManager))
	{
		OutError = TEXT("清理后仍有 TrafficSim 车辆或生成点实体。");
		return false;
	}
	Subsystem->ClearRemovedTrafficState(VehicleIds.Array());
	return true;
}

void URoadTrafficEditSubsystem::HandleMassFrameEnd(float DeltaSeconds)
{
	if (!IsInGameThread() || bHandlingFrameEnd || (Phase != ERoadTrafficEditPhase::Preparing && Phase != ERoadTrafficEditPhase::DraftEditing))
	{
		return;
	}
	TGuardValue<bool> FrameEndGuard(bHandlingFrameEnd, true);
	AZoneGraphData* Data = nullptr;
	FString Error;
	if (!ValidateWorld(Data, Error) || TargetData.Get() != Data)
	{
		SetPhase(ERoadTrafficEditPhase::Blocked, Error.IsEmpty() ? TEXT("编辑阶段绑定的数据集已变化。") : Error);
		return;
	}
	UMassEntitySubsystem* Entities = MassEntities.Get();
	FMassEntityManager& EntityManager = Entities->GetMutableEntityManager();
	if (EntityManager.IsProcessing())
	{
		return;
	}
	const bool bUnexpectedTraffic = Phase == ERoadTrafficEditPhase::DraftEditing
		&& (VehicleQuery.HasMatchingEntities(EntityManager) || SpawnPointQuery.HasMatchingEntities(EntityManager));
	if (Phase == ERoadTrafficEditPhase::Preparing || bUnexpectedTraffic)
	{
		const uint64 RemovalRevision = PhaseRevision;
		const bool bRemoved = RemoveManagedTraffic(Error);
		if (PhaseRevision != RemovalRevision)
		{
			return;
		}
		if (!bRemoved)
		{
			SetPhase(ERoadTrafficEditPhase::Blocked, Error);
			return;
		}
		Data = nullptr;
		Error.Reset();
		if (!ValidateWorld(Data, Error) || TargetData.Get() != Data)
		{
			SetPhase(ERoadTrafficEditPhase::Blocked, Error.IsEmpty() ? TEXT("清理回调期间编辑数据集已变化。") : Error);
		}
		else if (VehicleQuery.HasMatchingEntities(EntityManager) || SpawnPointQuery.HasMatchingEntities(EntityManager))
		{
			SetPhase(ERoadTrafficEditPhase::Blocked, TEXT("清理回调期间出现未受协调的车辆或生成点，请排查后重试。"));
		}
		else if (bUnexpectedTraffic)
		{
			SetPhase(ERoadTrafficEditPhase::Blocked, TEXT("检测到未受协调的车辆或生成点，已清理；请排查外部生成入口。"));
		}
		else
		{
			SetPhase(ERoadTrafficEditPhase::DraftEditing, FString());
		}
	}
}

void URoadTrafficEditSubsystem::SetPhase(ERoadTrafficEditPhase NewPhase, const FString& Error)
{
	Phase = NewPhase;
	LastError = Error;
	++PhaseRevision;
	const FString BroadcastError = LastError;
	OnPhaseChanged.Broadcast(NewPhase, BroadcastError);
}
