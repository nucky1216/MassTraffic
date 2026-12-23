#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "TrafficCrashVehicleTypes.h"
#include "ZoneGraphTypes.h"
#include "VehicleKinematicsFragment.generated.h"

class UStaticMesh;

/** 车辆灯光位掩码标志（供状态采样与可选表现层扩展使用） */
enum class EVehicleLightFlags : uint8
{
	None = 0,
	Brake = 1 << 0,
	LeftTurn = 1 << 1,
	RightTurn = 1 << 2,
};
ENUM_CLASS_FLAGS(EVehicleLightFlags);

/**
 * 单个车轮在车辆本地坐标系（+X前 / +Y右 / +Z上）下的挂载描述
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FVehicleWheelMount
{
	GENERATED_BODY()

	/** 轮心相对于车辆本地原点的偏移 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Wheel", meta = (DisplayName = "轮心本地偏移(cm)"))
	FVector LocalOffset = FVector::ZeroVector;

	/** 该车轮实际物理半径 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Wheel", meta = (DisplayName = "车轮半径(cm)", ClampMin = "10.0", ClampMax = "120.0"))
	float RadiusCm = 33.0f;

	/** 该车轮实际轮胎宽度 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Wheel", meta = (DisplayName = "轮胎宽度(cm)", ClampMin = "5.0", ClampMax = "80.0"))
	float WidthCm = 22.0f;

	/** 是否为前转向轮 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Wheel", meta = (DisplayName = "允许前轮转向"))
	bool bSteerable = false;

	/** 是否位于车身右侧 (+Y)；左侧 (-Y) 将自动绕 Z 轴翻转 180° 使外轮毂朝外 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Wheel", meta = (DisplayName = "右侧车轮"))
	bool bRightSide = true;
};

/**
 * 车型共享轮系只读配置 Fragment（每车型原型仅存一份，零单车冗余）
 */
USTRUCT()
struct TRAFFICSIM_API FVehicleWheelRigSharedFragment : public FMassSharedFragment
{
	GENERATED_BODY()

	/** 标准共享车轮网格体（轴心在轮心 (0,0,0)，轮轴沿 Y，外侧轮毂朝向 +Y） */
	UPROPERTY()
	TObjectPtr<UStaticMesh> WheelMesh = nullptr;

	/** 车轮挂载点列表（典型为 FL/FR/RL/RR 四轮） */
	UPROPERTY()
	TArray<FVehicleWheelMount> WheelMounts;

	/** 共享车轮网格体的原始半径 (cm)，用于按各车型实际半径缩放 */
	UPROPERTY()
	float BaseWheelRadiusCm = 33.0f;

	/** 共享车轮网格体的原始宽度 (cm)，用于按各车型实际宽度缩放 */
	UPROPERTY()
	float BaseWheelWidthCm = 22.0f;

	/** 车身视觉悬架俯仰/侧倾旋转枢轴 Z 高度 (cm) */
	UPROPERTY()
	float SuspensionPivotZCm = 40.0f;

	/** 启用独立车轮 ISM 的最大 LODSignificance（<1.0 表示仅 High 近景；>=4.0 表示全距离启用） */
	UPROPERTY()
	float WheelMaxLODSignificance = 1.0f;

	/** 车轮 ISM 是否投射阴影 */
	UPROPERTY()
	bool bCastWheelShadows = true;

	/** 是否允许车身施加视觉俯仰/侧倾 */
	UPROPERTY()
	bool bEnableBodySuspension = true;

	/** 该车型碰撞后的物理刚体/骨骼形变/脱落部件档案 */
	UPROPERTY()
	FVehicleCrashProfile CrashProfile;

	/** 离线从腰线高度带烘焙的 8~10 顶点 2D CCW 贴身碰撞凸包（本地坐标系 cm，已剔除后视镜外扩） */
	UPROPERTY()
	TArray<FVector2D> CollisionHull2D;

	/** 2D 碰撞凸包相对于本地原点 (0,0) 的最小外接圆半径 (cm)，用于 L1 O(1) 宽相快速剔除 */
	UPROPERTY()
	float CollisionBoundingRadiusCm = 0.0f;
};

/**
 * 车辆只读视觉运动学派生状态 Fragment（不反写逻辑路网状态，保持确定性仿真）
 */
USTRUCT()
struct TRAFFICSIM_API FVehicleKinematicsFragment : public FMassFragment
{
	GENERATED_BODY()

	/** 当前帧累计车轮前滚角 (rad, [0, TWO_PI)) */
	float WheelRollAngle = 0.0f;

	/** 上一帧累计车轮前滚角 (rad)，用于计算 ISM PrevTransform 消除 TSR 鬼影 */
	float PrevWheelRollAngle = 0.0f;

	/** 当前帧前轮转向偏角 (rad，左转为负、右转为正) */
	float FrontSteerAngle = 0.0f;

	/** 上一帧前轮转向偏角 (rad) */
	float PrevFrontSteerAngle = 0.0f;

	/** 车身纵倾角 (rad，刹车点头 > 0，加速抬头 < 0) */
	float PitchAngle = 0.0f;

	/** 车身侧倾角 (rad，右转外倾 > 0) */
	float RollAngle = 0.0f;

	/** 上帧速度 (cm/s)，用于求纵向加速度 */
	float PrevSpeedCmPerSec = 0.0f;

	/** 上帧航向角 (rad)，用于求航向角速度与横向加速度 */
	float PrevHeadingYawRad = 0.0f;

	/** 车轮有效滚动半径 (cm) */
	UPROPERTY(EditAnywhere, Category = "Kinematics", meta = (DisplayName = "车轮半径(cm)", ClampMin = "10.0", ClampMax = "120.0"))
	float WheelRadiusCm = 33.0f;

	/** 前轮最大允许偏转角 (度) */
	UPROPERTY(EditAnywhere, Category = "Kinematics", meta = (DisplayName = "最大前轮转向角(度)", ClampMin = "5.0", ClampMax = "60.0"))
	float MaxSteerAngleDeg = 35.0f;

	/** 车灯状态位掩码 (EVehicleLightFlags) */
	uint8 LightFlags = 0;

	/** 是否已采集过首帧基线，避免首帧出现角速度/加速度/速度矢量尖峰 */
	bool bInitialized = false;

	/** 当前帧纯地面水平车身位姿（不含悬架 Pitch/Roll，防止悬架倾角反向污染下帧 Slerp 与车轮位置） */
	FTransform GroundTransform = FTransform::Identity;

	/** 上一帧纯地面水平车身位姿 */
	FTransform PrevGroundTransform = FTransform::Identity;

	/** 是否已记录有效 GroundTransform */
	bool bHasGroundTransform = false;

	/** 在 UMassRepresentationSubsystem 中注册的车轮 ISM StaticMeshDesc 索引 */
	int16 WheelStaticMeshDescIndex = INDEX_NONE;

	/** 近景阿克曼物理变道轨迹追踪激活标记（纯视觉状态，不反写逻辑路网，保障跨倍速确定性） */
	bool bAckermannLaneChangeActive = false;

	/** 阿克曼追踪器物理后轴世界坐标（满足非完整零侧滑约束） */
	FVector AckermannRearAxlePos = FVector::ZeroVector;

	/** 阿克曼追踪器当前车身真实航向角 (rad) */
	float AckermannHeadingYawRad = 0.0f;

	/** 阿克曼追踪器当前前轮真实转向角 (rad，左负右正，受真实方向盘打轮角速率约束) */
	float AckermannSteerAngleRad = 0.0f;

	/** 阿克曼追踪器有效行进累计计时 (秒，仅在车辆实际滚行时累加，静止等红灯绝不计时防误踢出) */
	float AckermannActiveElapsedSec = 0.0f;
};

/**
 * 单步阿克曼自行车模型 + Pure Pursuit 纯追踪物理变道输入（无状态纯函数，支持单元测试直调）
 */
struct TRAFFICSIM_API FAckermannLaneChangeStepInput
{
	float DeltaTime = 0.0f;
	float SpeedCmPerSec = 0.0f;
	float WheelbaseCm = 280.0f;
	float MaxSteerAngleRad = 0.610865f; // ~35 deg
	float MaxSteerRateRadPerSec = 2.88f; // ~165 deg/s 真实方向盘回正角速率限制
	FVector AimWorldPos = FVector::ZeroVector;
	FVector LaneCenterWorldPos = FVector::ZeroVector;
	FVector LaneForwardDir = FVector::ForwardVector;
	FVector LaneUpDir = FVector::UpVector;
	float MaxLongitudinalLagCm = 140.0f;
};

/**
 * 单步阿克曼物理变道解算输出
 */
struct TRAFFICSIM_API FAckermannLaneChangeStepOutput
{
	FTransform BodyGroundTransform = FTransform::Identity;
	float AppliedSteerAngleRad = 0.0f;
	float LateralErrorCm = 0.0f;
	float LongitudinalErrorCm = 0.0f;
	float HeadingErrorRad = 0.0f;
	bool bConvergedToLane = false;
};

/**
 * 单步运动学解算输入参数
 */
struct TRAFFICSIM_API FVehicleKinematicsEvalInput
{
	float DeltaTime = 0.0f;
	float SpeedCmPerSec = 0.0f;
	FVector BodyForward = FVector::ForwardVector;
	FVector BodyRight = FVector::RightVector;
	FVector FrontAxleTangent = FVector::ZeroVector;
	float CurrentHeadingYawRad = 0.0f;
	bool bWaitingForSignal = false;
	bool bHasCollided = false;
	bool bActiveKinematicsLOD = true;
	uint8 TurnHintFlags = 0;
	float PitchGain = 0.00009f;
	float RollGain = 0.00010f;
	/** 若为 true，则前轮转向角直接使用物理阿克曼解算出的 ExplicitSteerAngleRad（左负右正） */
	bool bHasExplicitSteerAngle = false;
	float ExplicitSteerAngleRad = 0.0f;
};

/**
 * 无状态纯函数运动学解算器（支持 Processor 与自动化单元测试直接调用）
 */
struct TRAFFICSIM_API FVehicleKinematicsSolver
{
	/** 推进单帧车辆视觉运动学状态，同时维护 PrevWheelRollAngle / PrevFrontSteerAngle 连续性 */
	static void StepKinematics(FVehicleKinematicsFragment& Fragment, const FVehicleKinematicsEvalInput& Input);

	/**
	 * 从当前真实地面车身 Transform 初始化阿克曼物理后轴追踪状态（零跳变衔接）。
	 */
	static void BeginAckermannTrackingFromTransform(
		FVehicleKinematicsFragment& Fragment,
		const FTransform& CurrentGroundTransform,
		float WheelbaseCm);

	/**
	 * 推进单步近景阿克曼自行车动力学 + Pure Pursuit 轨迹追踪（精确圆弧积分，严格满足后轴零侧滑约束）。
	 */
	static FAckermannLaneChangeStepOutput StepAckermannPurePursuit(
		FVehicleKinematicsFragment& Fragment,
		const FAckermannLaneChangeStepInput& Input);

	/** 计算单个独立车轮在世界坐标系下的精准变换（含左右镜像、滚动、前轮转向与轮径缩放） */
	static FTransform ComputeWheelWorldTransform(
		const FTransform& GroundBodyTransform,
		const FVehicleWheelMount& Mount,
		float BaseWheelRadiusCm,
		float BaseWheelWidthCm,
		float WheelRollAngleRad,
		float FrontSteerAngleRad);

	/** 围绕车身本地悬架枢轴点施加视觉俯仰/侧倾，返回车身显示 Transform */
	static FTransform ApplyBodySuspensionTransform(
		const FTransform& GroundBodyTransform,
		float PitchAngleRad,
		float RollAngleRad,
		float SuspensionPivotZCm);

	/** 生成无碰撞的车轮 ISM InstanceId（高 29 位 EntityIndex + 低 3 位 WheelIndex） */
	static int32 MakeWheelInstanceId(FMassEntityHandle EntityHandle, int32 WheelIndex);

	/** 将本地 Fork ZoneGraph 的 FZoneLaneSlotType 显式映射为 EVehicleLightFlags 转向灯提示（严禁整数强转） */
	static uint8 TurnFlagsFromZoneLaneSlotType(FZoneLaneSlotType TurnType);
};
