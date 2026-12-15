#pragma once

#include "CoreMinimal.h"
#include "IntersectionConflictTypes.generated.h"

/**
 * 路口内路径几何冲突严重度分级
 */
UENUM(BlueprintType)
enum class EIntersectionConflictSeverity : uint8
{
	/** 许行让行（同出口合流、同边编织、对向直左/掉头、右转交汇）：安全单向礼让通过 */
	PermissiveYield UMETA(DisplayName = "许行让行"),
	/** 严重信号冲突（正交/斜交直行、跨向左转等冲突相位）：默认不礼让以暴露真实碰撞，仅对清场尾车保护 */
	SevereSignalConflict UMETA(DisplayName = "严重信号冲突")
};

/**
 * 路口内两股转向路径的静态几何冲突/合流点描述（在 Stage 0 路网构建/重建时离线预计算）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionConflictPair
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "冲突对ID"))
	int32 ConflictId = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "所属路口Zone索引"))
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径A索引"))
	int32 LaneA = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径B索引"))
	int32 LaneB = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径A交点弧长(cm)"))
	float DistOnA = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径B交点弧长(cm)"))
	float DistOnB = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "交点世界坐标"))
	FVector ConflictPoint = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "是否同出口合流冲突"))
	bool bIsMergeConflict = false;

	/** 路径A静态优先级（直行=3 > 右转=2 > 左转=1 > 掉头=0） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径A优先级"))
	int32 PriorityA = 0;

	/** 路径B静态优先级（直行=3 > 右转=2 > 左转=1 > 掉头=0） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "路径B优先级"))
	int32 PriorityB = 0;

	/** 冲突严重度分级（离线预计算） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "冲突严重度分级"))
	EIntersectionConflictSeverity Severity = EIntersectionConflictSeverity::PermissiveYield;

	/** 是否来自对向进口边 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Conflict", meta = (DisplayName = "是否对向进口边"))
	bool bOppositeEntries = false;
};

/**
 * 路口内部实际发生的 2D OBB 碰撞事故记录（供 UI / 玩法结算 / Debug 展示）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficCollisionEvent
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "事故路口Zone索引"))
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "事故路径A"))
	int32 LaneIndexA = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "事故路径B"))
	int32 LaneIndexB = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "涉事车辆A"))
	FName VehicleIdA = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "涉事车辆B"))
	FName VehicleIdB = NAME_None;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "碰撞点坐标"))
	FVector ImpactLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "TrafficSim|Collision", meta = (DisplayName = "仿真发生时刻(秒)"))
	double SimTimeSeconds = 0.0;
};

/**
 * 单个冲突对的礼让决策纯函数入参
 */
struct TRAFFICSIM_API FIntersectionConflictEvalInput
{
	int32 ConflictId = INDEX_NONE;
	int32 SelfLaneIndex = INDEX_NONE;
	int32 OtherLaneIndex = INDEX_NONE;
	uint64 SelfSerial = 0;
	uint64 OtherSerial = 0;
	int32 SelfPriority = 0;
	int32 OtherPriority = 0;
	float SelfDistToConflictCm = FLT_MAX;
	float OtherDistToConflictCm = FLT_MAX;
	float SelfSpeedCmPerSec = 0.0f;
	float OtherSpeedCmPerSec = 0.0f;
	float SelfHalfLengthCm = 200.0f;
	float OtherHalfLengthCm = 200.0f;
	float OtherHalfWidthCm = 95.0f;
	float SelfYieldProbability = 0.8f;
	bool bOtherCollided = false;
	int32 RandomSeed = 1337;
	EIntersectionConflictSeverity Severity = EIntersectionConflictSeverity::PermissiveYield;
	bool bSelfInsideIntersection = true;
	bool bOtherInsideIntersection = true;
	float SelfYieldWaitTimeSec = 0.0f;
	float OtherYieldWaitTimeSec = 0.0f;
	float SevereConflictYieldProbability = 0.0f;
	float DeadlockBreakWaitSec = 2.5f;
};

/**
 * 单个冲突对的礼让决策纯函数输出
 */
struct TRAFFICSIM_API FIntersectionConflictEvalResult
{
	bool bShouldYield = false;
	bool bBlockedByAccident = false;
	float VirtualStopGapCm = FLT_MAX;
	int32 YieldConflictId = INDEX_NONE;
};
