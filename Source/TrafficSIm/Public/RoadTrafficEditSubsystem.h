#pragma once

#include "CoreMinimal.h"
#include "MassEntityQuery.h"
#include "Subsystems/WorldSubsystem.h"
#include "RoadTrafficEditSubsystem.generated.h"

class AZoneGraphData;
class UMassEntitySubsystem;
class UMassSimulationSubsystem;
class UMassSpawnerSubsystem;
class UTrafficSimSubsystem;

UENUM(BlueprintType)
enum class ERoadTrafficEditPhase : uint8
{
	Unmanaged,
	Preparing,
	DraftEditing,
	Blocked
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnRoadTrafficEditPhaseChanged, ERoadTrafficEditPhase, Phase, const FString&, Error);

UCLASS()
class TRAFFICSIM_API URoadTrafficEditSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	URoadTrafficEditSubsystem();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit")
	bool RequestEnterDraftEditing();

	UFUNCTION(BlueprintCallable, Category = "TrafficSim|RoadEdit", meta = (DisplayName = "退出草稿编辑并恢复运行"))
	bool ExitDraftEditingForSimulation(FString& OutError);

	bool CanPublishDraft(const AZoneGraphData* Data, FString& Error);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|RoadEdit")
	bool IsTrafficControlActive() const { return Phase != ERoadTrafficEditPhase::Unmanaged; }

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|RoadEdit")
	ERoadTrafficEditPhase Phase = ERoadTrafficEditPhase::Unmanaged;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|RoadEdit")
	FString LastError;

	UPROPERTY(BlueprintAssignable, Category = "TrafficSim|RoadEdit")
	FOnRoadTrafficEditPhaseChanged OnPhaseChanged;

private:
	bool ValidateWorld(AZoneGraphData*& OutData, FString& OutError) const;
	bool RemoveManagedTraffic(FString& OutError);
	void HandleMassFrameEnd(float DeltaSeconds);
	void SetPhase(ERoadTrafficEditPhase NewPhase, const FString& Error);

	TWeakObjectPtr<AZoneGraphData> TargetData;
	TWeakObjectPtr<UTrafficSimSubsystem> TrafficSim;
	TWeakObjectPtr<UMassSimulationSubsystem> MassSimulation;
	TWeakObjectPtr<UMassEntitySubsystem> MassEntities;
	TWeakObjectPtr<UMassSpawnerSubsystem> MassSpawner;
	FDelegateHandle PhaseEndHandle;
	FMassEntityQuery VehicleQuery;
	FMassEntityQuery SpawnPointQuery;
	FMassEntityQuery SignalQuery;
	FMassEntityQuery NavigationQuery;
	uint64 PhaseRevision = 0;
	bool bHandlingFrameEnd = false;
};
