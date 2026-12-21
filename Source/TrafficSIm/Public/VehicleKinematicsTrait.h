#pragma once

#include "CoreMinimal.h"
#include "MassEntityTraitBase.h"
#include "TrafficCrashVehicleTypes.h"
#include "VehicleKinematicsFragment.h"
#include "VehicleKinematicsTrait.generated.h"

class UStaticMesh;

/**
 * 为车辆实体注入 FVehicleKinematicsFragment 与共享轮系配置，
 * 驱动路线 C（无轮车身 ISM + 独立车轮 ISM）的车轮滚动、前轮转向与车身悬架表现。
 */
UCLASS(EditInlineNew, meta = (DisplayName = "车辆运动学视觉Trait"))
class TRAFFICSIM_API UVehicleKinematicsTrait : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	/** 独立车轮静态网格体（轴心在 (0,0,0)，轮轴沿 Y，外侧轮毂朝向 +Y） */
	UPROPERTY(EditAnywhere, Category = "Kinematics|WheelISM", meta = (DisplayName = "车轮静态网格体"))
	TObjectPtr<UStaticMesh> WheelMesh = nullptr;

	/** 该车型的车轮挂载位置列表（前轮勾选允许前轮转向，右侧勾选右侧车轮） */
	UPROPERTY(EditAnywhere, Category = "Kinematics|WheelISM", meta = (DisplayName = "车轮挂载点列表"))
	TArray<FVehicleWheelMount> WheelMounts;

	/** 共享车轮网格体的原始半径 (cm) */
	UPROPERTY(EditAnywhere, Category = "Kinematics|WheelISM", meta = (DisplayName = "基准车轮半径(cm)", ClampMin = "10.0", ClampMax = "120.0"))
	float BaseWheelRadiusCm = 33.0f;

	/** 共享车轮网格体的原始宽度 (cm) */
	UPROPERTY(EditAnywhere, Category = "Kinematics|WheelISM", meta = (DisplayName = "基准轮胎宽度(cm)", ClampMin = "5.0", ClampMax = "80.0"))
	float BaseWheelWidthCm = 22.0f;

	/** 车身悬架俯仰与侧倾的局部旋转枢轴 Z 高度 (cm) */
	UPROPERTY(EditAnywhere, Category = "Kinematics|Suspension", meta = (DisplayName = "悬架枢轴高度(cm)", ClampMin = "0.0", ClampMax = "200.0"))
	float SuspensionPivotZCm = 40.0f;

	/** 启用独立车轮 ISM 的 LODSignificance 上限（默认 1.0 表示仅 High 近景；若无远景整车网格可调至 4.0） */
	UPROPERTY(EditAnywhere, Category = "Kinematics|LOD", meta = (DisplayName = "独立车轮LOD上限", ClampMin = "0.5", ClampMax = "10.0"))
	float WheelMaxLODSignificance = 1.0f;

	/** 车轮 ISM 是否投射动态阴影 */
	UPROPERTY(EditAnywhere, Category = "Kinematics|WheelISM", meta = (DisplayName = "车轮投射阴影"))
	bool bCastWheelShadows = true;

	/** 是否对车身 ISM 应用视觉俯仰/侧倾 */
	UPROPERTY(EditAnywhere, Category = "Kinematics|Suspension", meta = (DisplayName = "启用车身悬架倾角"))
	bool bEnableBodySuspension = true;

	/** 车轮有效滚动半径 (cm) */
	UPROPERTY(EditAnywhere, Category = "Kinematics", meta = (DisplayName = "车轮滚动半径(cm)", ClampMin = "10.0", ClampMax = "120.0"))
	float WheelRadiusCm = 33.0f;

	/** 前轮最大允许偏转角 (度) */
	UPROPERTY(EditAnywhere, Category = "Kinematics", meta = (DisplayName = "最大前轮转向角(度)", ClampMin = "5.0", ClampMax = "60.0"))
	float MaxSteerAngleDeg = 35.0f;

	/** 碰撞事故瞬间物理接管与骨骼塑性凹陷/零件脱落配置 */
	UPROPERTY(EditAnywhere, Category = "Kinematics|Crash", meta = (DisplayName = "碰撞物理破坏配置"))
	FVehicleCrashProfile CrashProfile;

	/** 离线烘焙的腰线高度带 8~10 顶点 2D 凸包轮廓（本地坐标系 cm，剔除后视镜，用于精确 SAT+TOI 碰撞检测） */
	UPROPERTY(EditAnywhere, Category = "Kinematics|Collision", meta = (DisplayName = "腰线2D碰撞凸包轮廓(cm)"))
	TArray<FVector2D> CollisionHull2D;

	/** 2D 碰撞凸包外接圆半径 (cm)（0 表示构建模板时自动由 CollisionHull2D 计算） */
	UPROPERTY(EditAnywhere, Category = "Kinematics|Collision", meta = (DisplayName = "2D碰撞外接圆半径(cm)", ClampMin = "0.0", ClampMax = "2000.0"))
	float CollisionBoundingRadiusCm = 0.0f;

	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override;
};
