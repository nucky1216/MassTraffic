#pragma once
#include "MassEntityTypes.h"
#include "ZoneGraphTypes.h"
#include "MassVehicleMovementFragment.generated.h"

/** 车辆自主变道状态枚举（紧凑 uint8 存储于 FMassVehicleMovementFragment） */
enum class EVehicleLaneChangeState : uint8
{
	/** 正常沿道行驶 */
	None = 0,
	/** 已打转向灯并寻找相邻目标车道安全空隙（接近实线边界时减速等隙） */
	Seeking = 1,
	/** 逻辑车道已切换至目标车道，车身处于横向平滑平移与双车道防穿模占位阶段 */
	Changing = 2
};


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
	/** 因变道寻隙或主动拉链礼让短暂停车（与真实等红灯 bWaitingForSignal 严格分离，绝不污染红灯时长或阻塞寻隙超时） */
	bool bWaitingForLaneChange = false;
	/** 本步作为并排双向互换车道的错位先行方（免受反向拉链礼让减速干扰，利落驶离腾出空位） */
	bool bMutualSwapAdvanceFirst = false;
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
    /** 车辆个性行为标签位掩码（ETrafficVehicleBehaviorTags：爱加塞/实习车/慢车/抢黄灯/紧急/老司机/自私车/礼让车） */
    int32 BehaviorTagFlags = 0;
    /** 单车变道主动礼让概率显式覆写（<0 表示自动按 SimulationConfig + BehaviorTagFlags 实时调制；[0..1] 表示单车强制覆盖） */
    float LaneChangeYieldProbabilityOverride = -1.0f;
    /** 当前步是否正主动为相邻车道打灯车减速拉链式礼让 */
    bool bYieldingForLaneChange = false;
    /** 当前连续为某打灯变道车主动礼让的累计等待时长（秒，超过 MaxYieldWaitSeconds 后放弃防死锁） */
    float LaneChangeCoopYieldWaitTime = 0.0f;
    /** 变道礼让超时放弃后的冷却倒计时（秒） */
    float LaneChangeCoopYieldCooldown = 0.0f;
    /** 当前绑定的礼让目标 Entity Index（INDEX_NONE 表示未绑定） */
    int32 LaneChangeCoopYieldTargetIndex = INDEX_NONE;

    /** 自主变道状态（EVehicleLaneChangeState：0=None, 1=Seeking, 2=Changing） */
    uint8 LaneChangeState = 0;
    /** 当前变道方向（-1=向左变道，0=无，+1=向右变道；驱动左右转向灯与可视化） */
    int8 LaneChangeDirection = 0;
    /** 变道起点原车道索引（Changing 阶段用于双车道防穿模占位与横向几何平滑插值） */
    int32 LaneChangeSourceLane = INDEX_NONE;
    /** 拟切入或正在切入的相邻目标车道索引 */
    int32 LaneChangeTargetLane = INDEX_NONE;
    /** 横向平移进度 [0..1]（0=完全在原车道，1=完全落位目标车道） */
    float LaneChangeProgress = 0.0f;
    /** 本次横向平移总时长（秒） */
    float LaneChangeDuration = 1.6f;
    /** 当前寻隙等待累计时长（秒，用于防永久滞留与超时放弃偏航） */
    float LaneChangeSeekTime = 0.0f;
    /** 变道冷却倒计时（秒，防止连续变道抖动或放弃后立即重入） */
    float LaneChangeCooldown = 0.0f;
    /** 寻隙阶段距实线起点前的柔性减速缓冲距离（cm，<0 表示无变道限速约束） */
    float LaneChangeSlowdownGapCm = -1.0f;
    /** 紧距多跨道或变道过渡期的柔和巡航速度上限（km/h，<0 表示无上限覆写） */
    float LaneChangeSpeedCapKmh = -1.0f;
};