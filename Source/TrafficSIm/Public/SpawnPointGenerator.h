// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "MassEntitySpawnDataGeneratorBase.h"
#include "MassSpawner.h"
#include "ZoneGraphTypes.h"
#include "SpawnPointGenerator.generated.h"

class AZoneGraphData;

/**
 * 
 */
UCLASS()
class TRAFFICSIM_API USpawnPointGenerator : public UMassEntitySpawnDataGeneratorBase
{
	GENERATED_BODY()
	
	virtual void Generate(UObject& QueryOwner, TConstArrayView<FMassSpawnedEntityType> EntityTypes, int32 Count, FFinishedGeneratingSpawnDataSignature& FinishedGeneratingSpawnPointsDelegate) const override;
	
	UPROPERTY(EditAnywhere)
	AZoneGraphData* ZoneGraphData;

	UPROPERTY(EditAnywhere)
	AMassSpawner* VehicleSpawner;

	/** 显式指定的路口连接器 Tag（消除 SpawnPoint 早于 VehiclePoints 执行导致路口内误生成发车点的时序竞态） */
	UPROPERTY(EditAnywhere, Category = "SpawnPoint", meta = (DisplayName = "路口连接器标签"))
	FZoneGraphTag ConnectorTag;

};
