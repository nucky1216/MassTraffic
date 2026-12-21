#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "TrafficCrashVehicleTypes.generated.h"

class USkeletalMesh;
class UStaticMesh;

/**
 * 车辆碰撞破坏严重程度预设档位
 */
UENUM(BlueprintType)
enum class ETrafficCrashSeverityPreset : uint8
{
	FenderBender UMETA(DisplayName = "轻微剐蹭"),
	Standard UMETA(DisplayName = "标准事故（默认）"),
	Heavy UMETA(DisplayName = "剧烈撞毁"),
	Custom UMETA(DisplayName = "自定义参数")
};

/**
 * 交通仿真车辆碰撞破坏严重程度配置（直接暴露于 DA_TrafficConfig，与实际相对碰撞车速挂钩）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficCrashSeverityConfig
{
	GENERATED_BODY()

	/** 预设档位；选择 Standard/FenderBender/Heavy 时将自动覆盖具体参数，仅保留总强度倍率 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Preset", meta = (DisplayName = "破坏预设档位"))
	ETrafficCrashSeverityPreset SeverityPreset = ETrafficCrashSeverityPreset::Standard;

	/** 碰撞破坏总强度缩放倍率（对形变与冲量叠加生效） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Preset", meta = (DisplayName = "总破坏强度倍率", ClampMin = "0.0", ClampMax = "2.5"))
	float OverallSeverityScale = 1.0f;

	/** 低于此相对速度 (km/h) 仅原地停靠，不产生车体凹陷 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "最小形变相对速度(km/h)", ClampMin = "0.0", ClampMax = "80.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MinDeformSpeedKmh = 10.0f;

	/** 达到满额形变的相对碰撞速度 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "满额形变相对速度(km/h)", ClampMin = "20.0", ClampMax = "160.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float FullDeformSpeedKmh = 65.0f;

	/** 单次撞击最大平滑内凹深度 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "单次最大凹陷深度(cm)", ClampMin = "0.0", ClampMax = "35.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MaxSingleDentCm = 10.0f;

	/** 多次累积凹陷上限 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "累积最大凹陷深度(cm)", ClampMin = "0.0", ClampMax = "50.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MaxTotalDentCm = 15.0f;

	/** 凹陷影响半径倍率（越小越集中于撞击局部） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "凹陷影响半径倍率", ClampMin = "0.2", ClampMax = "1.5", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float ImpactRadiusScale = 0.65f;

	/** 引擎盖/车头受正面挤压时向上拱起卷曲的比例（相对于凹陷量） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "引擎盖向上卷曲比例", ClampMin = "0.0", ClampMax = "1.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float HoodBuckleUpRatio = 0.45f;

	/** 侧面车门/翼子板与车尾后备箱受撞时的内凹折皱与卷曲强度倍率 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "侧面与车尾卷曲强度", ClampMin = "0.0", ClampMax = "2.5", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float SideBuckleScale = 1.0f;

	/** 单根骨骼随机旋转抖动幅度（度；0=完全平滑卷曲不撕裂） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Deform", meta = (DisplayName = "骨骼随机扭转幅度(度)", ClampMin = "0.0", ClampMax = "15.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float BoneRandomTwistDeg = 0.0f;

	/** 碰撞物理初速度/甩尾冲量倍率 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Physics", meta = (DisplayName = "物理弹开与甩尾冲量倍率", ClampMin = "0.0", ClampMax = "2.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float PhysicsImpulseScale = 0.35f;

	/** 是否允许碰撞瞬间给车身施加向上离地抬飞速度 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Physics", meta = (DisplayName = "允许碰撞向上离地抬飞", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bAllowVerticalLift = false;

	/** 是否允许零件物理脱落 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Parts", meta = (DisplayName = "允许零件脱落", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bEnablePartDetachment = true;

	/** 灯罩等小件脱落所需最低相对速度 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Parts", meta = (DisplayName = "小件脱落速度阈值(km/h)", ClampMin = "5.0", ClampMax = "140.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MinPartDetachSpeedKmh = 38.0f;

	/** 车门脱落所需最低相对速度 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Parts", meta = (DisplayName = "车门脱落速度阈值(km/h)", ClampMin = "10.0", ClampMax = "160.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MinDoorDetachSpeedKmh = 60.0f;

	/** 是否允许车轮脱落（默认关闭） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Parts", meta = (DisplayName = "允许车轮脱落", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bAllowWheelDetachment = false;

	/** 单车最大允许脱落零件总数 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Parts", meta = (DisplayName = "单车最大脱落件数", ClampMin = "0", ClampMax = "10", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	int32 MaxDetachedPartsPerVehicle = 1;

	/** 是否启用碎玻璃飞溅特效 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|FX", meta = (DisplayName = "启用碎玻璃特效", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bEnableGlassShards = true;

	/** 触发碎玻璃飞溅的最低相对速度 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|FX", meta = (DisplayName = "碎玻璃触发速度阈值(km/h)", ClampMin = "5.0", ClampMax = "120.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MinGlassShardSpeedKmh = 25.0f;

	/** 是否启用引擎盖冒烟 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|FX", meta = (DisplayName = "启用引擎盖冒烟", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bEnableHoodSmoke = true;

	/** 触发引擎盖冒烟的最低相对速度 (km/h) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|FX", meta = (DisplayName = "引擎盖冒烟速度阈值(km/h)", ClampMin = "10.0", ClampMax = "140.0", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	float MinHoodSmokeSpeedKmh = 48.0f;

	/** 是否启用 3D 撞击音效 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|FX", meta = (DisplayName = "启用撞击音效", EditCondition = "SeverityPreset == ETrafficCrashSeverityPreset::Custom"))
	bool bEnableImpactAudio = true;

	/** 是否按主相机距离门控物理破坏表现（远景/镜头外 0 Chaos 开销，逻辑碰撞判定仍保持全图 100% 确定性） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Performance", meta = (DisplayName = "启用近景物理破坏距离门控"))
	bool bGateCrashPhysicsByCameraDistance = true;

	/** 触发完整 Chaos 物理破坏/变形/碎玻璃表现的最大相机距离 (cm)；超出该距离时仅精确贴面停驻与告警 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision|Performance", meta = (DisplayName = "近景物理破坏最大相机距离(cm)", ClampMin = "1000.0", ClampMax = "50000.0", Units = "cm", EditCondition = "bGateCrashPhysicsByCameraDistance"))
	float CrashPhysicsMaxCameraDistanceCm = 6500.0f;

	/** 将预设档位与总倍率解析为可直接使用的有效参数 */
	static FTrafficCrashSeverityConfig ResolvePreset(const FTrafficCrashSeverityConfig& RawConfig);
};

/**
 * 车辆碰撞后可物理脱落飞散的独立静态部件描述
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FVehicleDetachablePartSpec
{
	GENERATED_BODY()

	/** 部件名称标识（如 DoorFL / HeadlightR / WheelFR） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "部件名称"))
	FName PartName = NAME_None;

	/** 脱落飞散使用的静态网格体 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "部件网格体"))
	TObjectPtr<UStaticMesh> PartMesh = nullptr;

	/** 相对车身底部原点的本地挂载位置 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "局部挂载偏移(cm)"))
	FVector LocalOffset = FVector::ZeroVector;

	/** 脱落时需要同步在可形变骨骼网格上隐藏的骨骼名（为 None 时不隐藏主网格骨骼） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "主网格隐藏骨骼名"))
	FName HideBoneName = NAME_None;

	/** 触发脱落的局部撞击球半径 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "脱落触发半径(cm)", ClampMin = "20.0", ClampMax = "600.0"))
	float TriggerRadiusCm = 155.0f;

	/** 触发脱落所需最小相对碰撞速度 (cm/s) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "最低脱落速度(cm/s)", ClampMin = "0.0", ClampMax = "3000.0"))
	float MinImpulseSpeedCmPerSec = 260.0f;
};

/**
 * 单车型的物理破坏与凹陷形变档案（随原型共享一份，零单车额外内存开销）
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FVehicleCrashProfile
{
	GENERATED_BODY()

	/** CitySample 可塑性形变骨骼网格体（如 SKM_Destructible_vehCar_vehicle02） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "可形变骨骼网格体"))
	TObjectPtr<USkeletalMesh> DestructibleMesh = nullptr;

	/** CitySample 可塑性形变带车漆外壳骨骼网格体（如 SKM_Exterior_vehCar_vehicle02，与 DestructibleMesh 叠加组成完整车身） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "可形变外壳骨骼网格体"))
	TObjectPtr<USkeletalMesh> ExteriorDestructibleMesh = nullptr;

	/** 无可用骨骼网格时回退静态车身 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "回退静态网格体"))
	TObjectPtr<UStaticMesh> FallbackStaticMesh = nullptr;

	/** 非 Nanite 透明车窗与灯罩玻璃静态网格体（与车身叠加渲染，解决 Nanite 跳过半透明导致缺玻璃） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "透明玻璃网格体"))
	TObjectPtr<UStaticMesh> TransparentGlassMesh = nullptr;

	/** 底部底盘刚体碰撞盒半尺寸 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "底盘碰撞半尺寸(cm)"))
	FVector ChassisBoxExtent = FVector(220.0, 95.0, 44.0);

	/** 底盘碰撞盒中心相对车辆地面原点的局部偏移 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "底盘中心偏移(cm)"))
	FVector ChassisBoxCenterOffset = FVector(0.0, 0.0, 45.0);

	/** 车顶座舱刚体碰撞盒半尺寸 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "座舱碰撞半尺寸(cm)"))
	FVector CabinBoxExtent = FVector(110.0, 82.0, 32.0);

	/** 座舱碰撞盒中心相对车辆地面原点的局部偏移 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "座舱中心偏移(cm)"))
	FVector CabinBoxCenterOffset = FVector(-15.0, 0.0, 122.0);

	/** 车辆模拟质量 (kg) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "车辆质量(kg)", ClampMin = "200.0", ClampMax = "40000.0"))
	float MassKg = 1600.0f;

	/** 引擎盖持续冒烟局部挂载偏移 (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "引擎盖冒烟位置(cm)"))
	FVector HoodSmokeLocalOffset = FVector(155.0, 0.0, 88.0);

	/** 若 DestructibleMesh 自身不含车轮蒙皮，由 Trait 中的 WheelMounts 挂载静态车轮防止事故车缺轮 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "附加静态车轮"))
	bool bAttachFallbackWheels = false;

	/** 可物理脱落飞散的独立车体部件列表（车门/前灯/尾灯/轮胎等） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Kinematics|Crash", meta = (DisplayName = "可脱落部件列表"))
	TArray<FVehicleDetachablePartSpec> DetachableParts;
};

/**
 * 单根可形变骨骼在事故车生命周期内的累积塑性偏移状态
 */
struct TRAFFICSIM_API FVehicleDeformBoneState
{
	int32 BoneIndex = INDEX_NONE;
	FName BoneName = NAME_None;
	FTransform RefTransformCS = FTransform::Identity;
	FVector AccumulatedOffsetCS = FVector::ZeroVector;
	FRotator AccumulatedRotDelta = FRotator::ZeroRotator;
	bool bHidden = false;
};

/**
 * 引擎盖三排 Two-Bone IK 折曲骨骼区域划分（对应 CitySample CR_Frame_Destructible）
 */
enum class EHoodCrumpleRow : uint8
{
	None = 0,
	Rear,   // hood_crumple_rear_01..05（前挡风铰链区）
	Mid,    // hood_crumple_01..05（中段倒 V 折脊）
	Front   // hood_crumple_front_01..05（前唇挤压区）
};

/**
 * 侧面车身骨骼结构区域划分（用于侧撞 V 型凹陷与边缘金属折皱）
 */
enum class ESideBodyRegion : uint8
{
	None = 0,
	Door,    // 前后车门蒙皮骨 (Door_Front/Rear_L/R_*)
	Fender,  // 前后翼子板与后侧围 (Panel_Front/Rear_*, panel_front_crumple_*, quarter_panel_rear_ik_*)
	Pillar   // A/B/C 柱骨架 (a_pillar_*, b_pillar_*, c_pillar_*, door_front_a_pillar_*)
};

/**
 * 纯无状态金属塑性形变解算器（支持 CrashVehicleActor 与自动化单元测试调用）
 */
struct TRAFFICSIM_API FTrafficCrashDeformationSolver
{
	/** 判断骨骼是否属于可塑性撞毁凹陷的车壳骨骼（严格排除 root/wheel/suspension 等） */
	static bool IsDeformableBoneName(FName BoneName);

	/** 判断骨骼是否属于引擎盖区域（用于正面挤压时产生向上卷曲拱起） */
	static bool IsHoodBoneName(FName BoneName);

	/** 识别 CitySample 引擎盖三排卷曲骨归属（Rear / Mid / Front） */
	static EHoodCrumpleRow ClassifyHoodCrumpleRow(FName BoneName);

	/** 判断骨骼是否属于车尾后备箱盖/尾门区域（用于追尾挤压拱起卷曲） */
	static bool IsTrunkBoneName(FName BoneName);

	/** 识别侧面车身骨骼区域归属（Door / Fender / Pillar） */
	static ESideBodyRegion ClassifySideBodyRegion(FName BoneName);

	/** 计算引擎盖三排骨骼在正面/偏置挤压下形成倒 V 字折脊的位移与 Pitch 旋转增量 */
	static bool ComputeHoodTwoBoneFoldDelta(
		EHoodCrumpleRow Row,
		const FVector& BoneRefPosLocal,
		const FVector& ImpactPosLocal,
		const FVector& ImpactDirLocal,
		float ImpactRadiusCm,
		float MaxCrushCm,
		float HoodBuckleUpRatio,
		const FVector& ExistingOffset,
		const FRotator& ExistingRotDelta,
		float MaxTotalDentCmClamp,
		FVector& OutDeltaOffset,
		FRotator& OutDeltaRot);

	/** 计算侧面车身骨骼在侧撞挤压下形成 V 型内凹折皱与外缘鼓包的位移与 Yaw/Roll 旋转增量 */
	static bool ComputeSideBodyFoldDelta(
		ESideBodyRegion Region,
		const FVector& BoneRefPosLocal,
		const FVector& ImpactPosLocal,
		const FVector& ImpactDirLocal,
		float ImpactRadiusCm,
		float MaxCrushCm,
		float SideBuckleScale,
		const FVector& ExistingOffset,
		const FRotator& ExistingRotDelta,
		float MaxTotalDentCmClamp,
		FVector& OutDeltaOffset,
		FRotator& OutDeltaRot);

	/** 计算车尾后备箱盖骨骼在追尾挤压下拱起卷曲的位移与 Pitch 旋转增量 */
	static bool ComputeTrunkFoldDelta(
		const FVector& BoneRefPosLocal,
		const FVector& ImpactPosLocal,
		const FVector& ImpactDirLocal,
		float ImpactRadiusCm,
		float MaxCrushCm,
		float SideBuckleScale,
		const FVector& ExistingOffset,
		const FRotator& ExistingRotDelta,
		float MaxTotalDentCmClamp,
		FVector& OutDeltaOffset,
		FRotator& OutDeltaRot);

	/** 计算单次撞击为该骨骼新增的塑性凹陷位移向量（含引擎盖平滑上拱卷曲），并按 MaxTotalDentCm 限幅防穿模 */
	static FVector ComputeBonePlasticDentOffset(
		const FVector& BoneRefPosLocal,
		const FVector& ImpactPosLocal,
		const FVector& ImpactDirLocal,
		float ImpactRadiusCm,
		float MaxDentCm,
		const FVector& ExistingOffset,
		float MaxTotalDentCm,
		float HoodBuckleUpRatio = 0.0f,
		bool bIsHoodBone = false);
};
