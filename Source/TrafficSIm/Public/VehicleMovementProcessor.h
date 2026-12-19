// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "TrafficSimSubsystem.h"
#include "ZoneGraphTypes.h"
#include "VehicleMovementProcessor.generated.h"

struct TRAFFICSIM_API FVehiclePoseSampleInput
{
	int32 CurrentLaneIndex = INDEX_NONE;
	float DistanceAlongCurrentLane = 0.0f;
	float CurrentLaneLength = 0.0f;
	int32 PrevLaneIndex = INDEX_NONE;
	float PrevLaneLength = 0.0f;
	int32 NextLaneIndex = INDEX_NONE;
	float VehicleLength = 400.0f;
	FZoneGraphLaneLocation FallbackCenterLocation;
};

/**
 * 
 */
UCLASS()
class TRAFFICSIM_API UVehicleMovementProcessor : public UMassProcessor
{
	GENERATED_BODY()
public:
	UVehicleMovementProcessor();
	virtual void Initialize(UObject& Owner) override;
	virtual void ConfigureQueries() override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	static FVector GetSafeLaneForward(const FZoneGraphLaneLocation& Loc);
	static FVector GetSafeLaneUp(const FZoneGraphLaneLocation& Loc);
	static FQuat MakeLaneOrientation(const FVector& Forward, const FVector& Up);
	static bool SamplePointAlongLaneChain(const FZoneGraphStorage& Storage, const FVehiclePoseSampleInput& Input, float SampleDistOnCurrentLane, FVector& OutPosition, FVector& OutUp, FVector* OutForward = nullptr);
	static FTransform ComputeVehiclePose(const FZoneGraphStorage& Storage, const FVehiclePoseSampleInput& Input, int32 SteeringMode, float WheelbaseRatio);
	static FTransform ComputeVehiclePoseWithFrontTangent(const FZoneGraphStorage& Storage, const FVehiclePoseSampleInput& Input, int32 SteeringMode, float WheelbaseRatio, FVector& OutFrontAxleTangent);
	static FQuat SmoothVehicleRotation(const FQuat& CurrentRot, const FQuat& TargetRot, float DeltaTime, float InterpSpeed, bool bSnapImmediate);

private:
	FMassEntityQuery EntityQuery;
	UTrafficSimSubsystem* TrafficSimSubsystem = nullptr;
};
