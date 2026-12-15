// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "TrafficSimSubsystem.h"
#include "TrafficLightSubsystem.h"
#include "SpeedControlProcessor.generated.h"

struct TRAFFICSIM_API FSpeedControlEvalInput
{
	float DeltaTime = 0.0f;
	float CurrentSpeedKmh = 0.0f;
	float CruiseSpeedKmh = 40.0f;
	float MaxSpeedKmh = 60.0f;
	float VehicleLengthCm = 400.0f;
	float LeftDistanceCm = 0.0f;
	ELaneSignalState NextLaneSignal = ELaneSignalState::Uncontrolled;
	bool bHasRealFront = false;
	float RealFrontGapCm = FLT_MAX;
	float RealFrontSpeedKmh = 0.0f;
	bool bRealFrontWaitingForSignal = false;
	bool bHasConflictYield = false;
	float ConflictYieldGapCm = FLT_MAX;
	bool bConflictBlockedByAccident = false;
	float CurrentSignalWaitTime = 0.0f;
	float CurrentFreezeTime = 0.0f;
	float CurrentConflictYieldWaitTime = 0.0f;
	float MaxYieldWaitBeforeFreezeSec = 8.0f;
};

struct TRAFFICSIM_API FSpeedControlEvalOutput
{
	float NewSpeedKmh = 0.0f;
	float NewTargetSpeedKmh = 0.0f;
	float NewSignalWaitTime = 0.0f;
	float NewFreezeTime = 0.0f;
	float NewConflictYieldWaitTime = 0.0f;
	bool bWaitingForSignal = false;
	bool bStopLineConstrained = false;
	bool bYieldingAtConflict = false;
};

/**
 * 
 */
UCLASS()
class TRAFFICSIM_API USpeedControlProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	USpeedControlProcessor();
	virtual void ConfigureQueries() override;
	virtual void Initialize(UObject& Owner) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** 纯函数核心：统一 cm/s 量纲 IDM 跟驰 + 动态制动视距 + 黄灯两难区 + 等待/死锁分离 */
	static FSpeedControlEvalOutput EvaluateVehicleSpeedControl(const FSpeedControlEvalInput& Input);

private:
	FMassEntityQuery EntityQuery;
	UTrafficSimSubsystem* TrafficSimSubsystem = nullptr;
	UTrafficLightSubsystem* TrafficLightSubsystem = nullptr;
};
