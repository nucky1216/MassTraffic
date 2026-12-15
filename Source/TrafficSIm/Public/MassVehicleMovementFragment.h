#pragma once
#include "MassEntityTypes.h"
#include "ZoneGraphTypes.h"
#include "MassVehicleMovementFragment.generated.h"


USTRUCT()
struct TRAFFICSIM_API FMassVehicleMovementFragment : public FMassFragment
{
    GENERATED_BODY()

    /** 当前所在的 lane */
    UPROPERTY()
    FZoneGraphLaneLocation LaneLocation;

    /** 下一条 lane（用于路径规划） */
    UPROPERTY()
    int32 NextLane = INDEX_NONE;

    /** 在当前 lane 上的位置 [0,1] */
    UPROPERTY()
    float DistanceAlongLane = 0.0f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    FVector QueryExtent;

	UPROPERTY(EditAnywhere, Category = "Initialize")
	FZoneGraphTagFilter LaneFilter;

	UPROPERTY(EditAnywhere, Category = "Initialize")
    float MaxGap = 400.f;

	UPROPERTY(EditAnywhere, Category = "Initialize")
    float MinGap = 100.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
	float MaxSpeed = 400.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    float MinSpeed = 50.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    float Speed = 50.f;


    float TargetSpeed = 100.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    float Accelaration = 100.f;
    UPROPERTY(EditAnywhere, Category = "Initialize")
    float Decelaration = 100.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    float VehicleLength = 400.f;

    UPROPERTY(EditAnywhere, Category = "Initialize", meta = (DisplayName = "车宽(cm)"))
    float VehicleWidth = 190.f;


    UPROPERTY(EditAnywhere, Category = "Initialize")
	float CrossStopDistance = 800.f;

    UPROPERTY(EditAnywhere, Category = "Initialize")
    float MaxFreezeTime = 160.0;

    /** 交叉路口发生冲突时该车辆主动礼让的概率 [0.0=永不礼让, 1.0=完全礼让]（供 P2 确定性冲突仲裁使用） */
    UPROPERTY(EditAnywhere, Category = "Initialize", meta = (DisplayName = "交叉冲突礼让概率", ClampMin = "0.0", ClampMax = "1.0"))
    float ConflictYieldProbability = 0.8f;

    float FreezeTime = 0.0f;
	float SignalWaitTime = 0.0f;
	bool bWaitingForSignal = false;
	bool bHasCollided = false;
	float CollisionTimer = 0.0f;
	bool bYieldingAtConflict = false;
	FMassEntityHandle VehicleHandle;
	float LeftDistance = 0.f;
    FZoneGraphTag LaneSpeedTag;
	float CruiseSpeed = 0.f;
    FName VehID;
};