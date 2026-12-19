#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MassSpawnerTypes.h"
#include "TrafficCrashVehicleTypes.h"
#include "TrafficTypes.h"
#include "ZoneGraphTypes.h"
#include "TrafficSimulationConfig.generated.h"

/**
 * 轻量非实体入口生成源（替代运行时 AMassSpawner 与 FMassSpawnPointFragment 实体）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficSpawnSource
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "入口车道索引"))
	int32 LaneIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "生成起点距离(cm)"))
	float SpawnDistance = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "车道总长度(cm)"))
	float LaneLength = 0.0f;

	UPROPERTY(VisibleAnywhere, Category = "TrafficSim|Spawn", meta = (DisplayName = "生成位置"))
	FZoneGraphLaneLocation LaneLocation;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "限速标签"))
	FZoneGraphTag LaneSpeedTag;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "最低限速(km/h)"))
	float MinSpeed = 40.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Spawn", meta = (DisplayName = "最高限速(km/h)"))
	float MaxSpeed = 60.0f;

	UPROPERTY(Transient)
	float NextSpawnCooldown = 0.0f;
};

/**
 * 单一确定性车辆工厂的生成规格描述
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FManagedVehicleSpawnSpec
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "车型下标"))
	int32 VehicleTypeIndex = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "目标车道索引"))
	int32 LaneIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "车道沿线距离(cm)"))
	float DistanceAlongLane = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "覆盖巡航速度(km/h, <=0按车道限速)"))
	float OverrideCruiseSpeed = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "初始速度比例", ClampMin = "0.0", ClampMax = "1.0"))
	float InitialSpeedRatio = 0.7f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "初始速度上限(km/h, <0不限制)"))
	float MaxInitialSpeedKmh = -1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "交叉口礼让概率", ClampMin = "0.0", ClampMax = "1.0"))
	float ConflictYieldProbability = 0.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "指定车辆ID"))
	FName VehID = NAME_None;
};

/**
 * 统一交通仿真运行时配置（零 AMassSpawner 架构的数据驱动入口）
 */
UCLASS(BlueprintType, meta = (DisplayName = "统一交通仿真配置"))
class TRAFFICSIM_API UTrafficSimulationConfig : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	/** 车型与生成权重列表（引用 DA_MassTraffic_* 等 MassEntityConfigAsset） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Vehicles", meta = (DisplayName = "车型配置列表"))
	TArray<FMassSpawnedEntityType> VehicleTypes;

	/** 是否自动读取车型 Visualization 静态网格体（经 TransformOffset 变换后）的 X 方向包围盒覆盖车长（无模型时回退手填 VehicleLength） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Vehicles", meta = (DisplayName = "按模型包围盒自动校准车长"))
	bool bAutoCalibrateVehicleLengthFromMeshBounds = true;

	/** 路口连接器 Zone 标签（可选；为空时自动按多入口边特征跳过路口 Zone） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|ZoneGraph", meta = (DisplayName = "路口连接器标签"))
	FZoneGraphTag ConnectorTag;

	/** 路口信号扫描过滤标签（可选；为空时自动扫描全部具备多条进口边的路口 Zone） */
	UPROPERTY(EditAnywhere, Category = "TrafficSim|ZoneGraph", meta = (DisplayName = "路口信号筛选标签"))
	FZoneGraphTagFilter IntersectionTagFilter;

	/** 按 ZoneGraph 标签配置车道限速范围 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Rules", meta = (DisplayName = "标签车道限速表"))
	TMap<FZoneGraphTag, FTagLaneSpeed> TagLaneSpeed;

	/** 按 ZoneGraph 标签配置初始填充车距 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Rules", meta = (DisplayName = "标签车距表"))
	TMap<FZoneGraphTag, FTagLaneGap> TagLaneGap;

	/** 每个外围入口车道的平均发车间隔 (秒) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "单入口发车间隔(秒)", ClampMin = "0.2", Units = "s"))
	float SpawnIntervalSeconds = 2.5f;

	/** 关卡同时允许的最大在途车辆总数 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "最大同时在途车辆数", ClampMin = "1"))
	int32 MaxActiveVehicles = 60;

	/** 入口起点检测前方车辆的最小净空安全距离 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "入口生成安全净空(cm)", ClampMin = "200.0", Units = "cm"))
	float MinSpawnClearanceCm = 750.0f;

	/** 发车时的初始速度占巡航速度比例 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "初始速度比例", ClampMin = "0.0", ClampMax = "1.0"))
	float InitialSpeedRatio = 0.7f;

	/** 交叉口冲突默认礼让概率（0=激进抢行，1=完全礼让） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Behavior", meta = (DisplayName = "默认交叉口礼让概率", ClampMin = "0.0", ClampMax = "1.0"))
	float DefaultConflictYieldProbability = 0.8f;

	/** 是否启用路口交叉冲突礼让避让（开启后高礼让概率车辆将在冲突点前主动让行） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Behavior", meta = (DisplayName = "启用交叉口冲突礼让"))
	bool bEnableIntersectionConflictYield = true;

	/** 是否启用路口内 2D OBB 碰撞事故检测（冲突相位导致两车重叠时触发锁停与事故上报） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Behavior", meta = (DisplayName = "启用路口碰撞事故检测"))
	bool bEnableIntersectionCollisionDetection = true;

	/** 车辆碰撞破坏严重程度配置（控制凹陷深度、引擎盖卷曲、脱件速度阈值与物理弹开冲量） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Collision", meta = (DisplayName = "车辆碰撞破坏配置"))
	FTrafficCrashSeverityConfig CrashSeverityConfig;

	/** 事故车辆原地停留后自动清场时间（秒；0 表示永久原地阻断，适配解谜故障提示） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Behavior", meta = (DisplayName = "事故车辆自动清场时长(秒, 0=永久阻断)", ClampMin = "0.0", Units = "s"))
	float AccidentClearDurationSeconds = 0.0f;

	/** 确定性仿真随机种子（相同配置与种子保证可复现发车与选路序列） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Determinism", meta = (DisplayName = "确定性随机种子"))
	int32 RandomSeed = 1337;

	/** 点击开始运行时是否在空闲外围入口立即生成首波车辆 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Spawn", meta = (DisplayName = "启动时立即生成首波车流"))
	bool bSpawnInitialWaveOnStart = true;
};
