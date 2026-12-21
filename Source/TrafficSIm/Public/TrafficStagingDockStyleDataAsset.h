// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "TrafficStagingDockStyleDataAsset.generated.h"

class UMaterialInterface;
class UStaticMesh;
class UUserWidget;

/**
 * 3D 外缘发车台（引道集结台）与主角 3D 信标视觉样式配置资产。
 * 全部重型资源使用软引用，未配置时运行时安全回退至引擎基础几何体与材质，严禁硬编码资产路径。
 */
UCLASS(BlueprintType, meta = (DisplayName = "发车台与主角信标视觉样式配置"))
class TRAFFICSIM_API UTrafficStagingDockStyleDataAsset : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	/** 半透磨砂托台底座网格（单位尺寸 100x100x100cm；缺省回退 /Engine/BasicShapes/Cube） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Mesh", meta = (DisplayName = "托台底座网格"))
	TSoftObjectPtr<UStaticMesh> DockDeckMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Material", meta = (DisplayName = "托台半透材质"))
	TSoftObjectPtr<UMaterialInterface> DockDeckMaterial;

	/** 托台方向导引 LED 边框网格与材质 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Mesh", meta = (DisplayName = "导引边条网格"))
	TSoftObjectPtr<UStaticMesh> DockRimMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Material", meta = (DisplayName = "导引边条材质"))
	TSoftObjectPtr<UMaterialInterface> DockRimMaterial;

	/** 主角车底光环网格与材质（缺省回退 /Engine/BasicShapes/Cylinder） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "HeroMarker|Mesh", meta = (DisplayName = "主角车底光环网格"))
	TSoftObjectPtr<UStaticMesh> HeroHaloMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "HeroMarker|Material", meta = (DisplayName = "主角车底光环材质"))
	TSoftObjectPtr<UMaterialInterface> HeroHaloMaterial;

	/** 目标出口色标圆点网格与材质（缺省回退 /Engine/BasicShapes/Cylinder） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Mesh", meta = (DisplayName = "去向色标圆点网格"))
	TSoftObjectPtr<UStaticMesh> TargetDotMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Material", meta = (DisplayName = "去向色标材质"))
	TSoftObjectPtr<UMaterialInterface> TargetDotMaterial;

	/** 车型未解析到实体网格时的占位车身模型（缺省回退 /Engine/BasicShapes/Cube） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Mesh", meta = (DisplayName = "占位代表车网格"))
	TSoftObjectPtr<UStaticMesh> FallbackVehicleMesh;

	/** 可选覆写发车台 3D 屏幕角标蓝图类（缺省使用 C++ 内置 UTrafficStagingGateBadgeWidget） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|UI", meta = (DisplayName = "发车台3D角标控件类"))
	TSoftClassPtr<UUserWidget> GateBadgeWidgetClass;

	/** 可选覆写主角 3D 悬浮标牌蓝图类（缺省使用 C++ 内置 UTrafficHeroWorldBadgeWidget） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "HeroMarker|UI", meta = (DisplayName = "主角3D标牌控件类"))
	TSoftClassPtr<UUserWidget> HeroWorldBadgeWidgetClass;

	/** 发车台前沿与红框路面切面的外推间隙（cm，绝不侵占道路与停止线） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Layout", meta = (DisplayName = "外缘离缝间隙(cm)", ClampMin = "50.0", Units = "cm"))
	float DockGapFromRoadEdgeCm = 150.0f;

	/** 托台板厚度（cm） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Layout", meta = (DisplayName = "托台板厚度(cm)", ClampMin = "4.0", Units = "cm"))
	float DockThicknessCm = 18.0f;

	/** 托台代表车相对实车的微缩比例（编辑态默认 0.88，保证紧凑防拥挤） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Layout", meta = (DisplayName = "发车台车辆缩放比例", ClampMin = "0.5", ClampMax = "1.1"))
	float PreviewVehicleScale = 0.88f;

	/** 槽位纵向间距（cm，含车长余量） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Layout", meta = (DisplayName = "纵向车位步距(cm)", ClampMin = "400.0", Units = "cm"))
	float SlotLongitudinalSpacingCm = 620.0f;

	/** 槽位横向间距（cm） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Layout", meta = (DisplayName = "横向车位步距(cm)", ClampMin = "220.0", Units = "cm"))
	float SlotLateralSpacingCm = 320.0f;

	/** 鼠标悬停代表车时的垂直抬升高度（cm） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Interaction", meta = (DisplayName = "悬停抬升高度(cm)", ClampMin = "0.0", Units = "cm"))
	float HoverLiftHeightCm = 18.0f;

	/** 运行态发车后队列前移递补动画时长（秒，按真实墙钟驱动不受 4x 倍速抽搐） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Anim", meta = (DisplayName = "队列递补动画时长(秒)", ClampMin = "0.05", Units = "s"))
	float QueueAdvanceAnimDurationSec = 0.25f;

	/** FadeOutOnRun 模式下淡出滑收时长（秒） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "StagingDock|Anim", meta = (DisplayName = "运行态滑收淡出时长(秒)", ClampMin = "0.1", Units = "s"))
	float FadeOutAnimDurationSec = 0.40f;
};
