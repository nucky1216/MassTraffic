#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "VehicleKinematicsFragment.h"
#include "VehicleKinematicsSetupCommandlet.generated.h"

#if WITH_EDITOR
struct FMeshDescription;

/**
 * 路线 C 车辆网格无损拆分诊断报告（纯几何分析，供 Commandlet 与自动化测试调用）
 */
struct TRAFFICSIM_API FVehicleMeshSplitReport
{
	FBox OverallBounds = FBox(ForceInit);
	TArray<FVehicleWheelMount> WheelMounts;
	float BaseWheelRadiusCm = 33.0f;
	float BaseWheelWidthCm = 22.0f;
	int32 RemovedWheelPolyCount = 0;
	int32 RemainingBodyPolyCount = 0;
	int32 RemainingWheelSlotPolyCount = 0;
};

/**
 * 编辑器态 CNVehicleKit 无损分体工具（将整车拆分为无轮车身 Mesh + 独立共享车轮 Mesh）
 */
struct TRAFFICSIM_API FVehicleMeshSplitter
{
	/** 基于 WheelRubber/WheelRim 材质槽及内侧刹车盘圆柱规则分析并拆出无轮车身 MeshDescription */
	static bool SplitBodyAndMeasureWheels(
		const FMeshDescription& SourceMesh,
		FMeshDescription& OutBodyMesh,
		FMeshDescription* OutFrontRightWheelMesh,
		FVehicleMeshSplitReport& OutReport,
		FString& OutError);

	/** 验证车轮 MeshDescription 是否轴心居中在 (0,0,0) 且外轮毂朝向 +Y */
	static bool ValidateCenteredWheelMesh(
		const FMeshDescription& WheelMesh,
		float& OutRadiusCm,
		float& OutWidthCm,
		float& OutRimAvgY,
		FString& OutError);
};
#endif // WITH_EDITOR

/**
 * 一键清理旧 2A WPO 材质残留，并生成路线 C（车身 ISM + 独立车轮 ISM）全套资产：
 * 1. 清除 CNVehicleKit 母材质中的 MF_VehicleKinematicsWPO 节点与整车多余 LOD1 覆盖，清理废弃 WPO 资产目录
 * 2. 提取标准中心车轮 /Game/Blender2UE/CNVehicleKit/Separated/SM_CNVeh_Wheel（轴心 (0,0,0)，外毂朝 +Y）
 * 3. 无损拆分 14 辆 CNVehicleKit 车身 /Game/Blender2UE/CNVehicleKit/Separated/SM_CNVeh_*_Body
 * 4. 创建/更新 14 个 /Game/TrafficSim/Vehicles/DA_MassTraffic_CNVeh_*，并将 DA_TrafficConfig 切换至 CNVehicleKit 主力车队
 *
 * 用法示例：
 *   UnrealEditor-Cmd.exe <Project.uproject> -run=VehicleKinematicsSetup -unattended -nop4 -nosplash -log
 *   UnrealEditor-Cmd.exe <Project.uproject> -run=VehicleKinematicsSetup -SetupCitySampleVehicles -unattended -nop4 -nosplash -log
 */
UCLASS()
class TRAFFICSIM_API UVehicleKinematicsSetupCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UVehicleKinematicsSetupCommandlet();
	virtual int32 Main(const FString& Params) override;

private:
#if WITH_EDITOR
	int32 SetupCitySampleVehicles();
#endif
};
