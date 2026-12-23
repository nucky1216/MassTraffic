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
	bool bDetachedToCrashActor = false;
	float CollisionTimer = 0.0f;
	bool bYieldingAtConflict = false;
	float ConflictYieldWaitTime = 0.0f;
	bool bPendingDestroy = false;
	bool bDeleteCommandQueued = false;
	FMassEntityHandle VehicleHandle;
	float LeftDistance = 0.f;
    FZoneGraphTag LaneSpeedTag;
	float CruiseSpeed = 0.f;
    FName VehID;

    /** 上一条刚驶离的 lane（用于双轴距后轴跨接缝连续回溯采样） */
    int32 PrevLane = INDEX_NONE;
    /** 上一条 lane 的缓存长度（cm），避免每帧重复查表 */
    float PrevLaneLength = 0.0f;
    /** 是否已写入过一次有效视觉 Transform（首次更新直接对齐，不做错误插值） */
    bool bHasVisualTransform = false;

    /** 期望的下一路口转向掩码（EZoneLaneTurnFlags 位组合；0 表示不限任意连通转向，用于过渡段分叉口前瞻选道）。 */
    int32 DesiredTurnMask = 0;

    /** 确定性 OD 排班编号（INDEX_NONE 表示自由沙盒车辆） */
    int32 VehicleRunId = INDEX_NONE;
    /** 是否为本关专属主角通勤车 */
    bool bIsPlayerHeroVehicle = false;
    /** 起点外部出入口索引（INDEX_NONE 表示无固定 OD） */
    int16 OriginGateIndex = INDEX_NONE;
    /** 目标外部出口索引（INDEX_NONE 表示无固定 OD） */
    int16 TargetGateIndex = INDEX_NONE;
    /** 断路受阻驻停标志（车停在停止线且已上报终态） */
    bool bRouteBrokenAtStopLine = false;
    /** 因玩家修改车道箭头导致被迫按当前车道箭头驶离原导航目标 */
    bool bForcedDetour = false;
    /** 确定性固定车漆色阶 [0.05..0.95]（提交至 PerInstanceCustomData[0] 低16位，保证编辑态与运行态零变色） */
    float PaintRandomFraction = 0.5f;
    /** 车辆个性行为标签位掩码（ETrafficVehicleBehaviorTags：爱加塞/实习车/慢车/抢黄灯/紧急） */
    int32 BehaviorTagFlags = 0;
};