// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "GameFramework/Actor.h"
#include "TrafficStagingTypes.h"
#include "TrafficHeroMarkerActor.generated.h"

class UMaterialInterface;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;
class UTextBlock;
class UTrafficSimSubsystem;
class UTrafficStagingDockStyleDataAsset;
class UWidgetComponent;

/**
 * 主角车 3D 屏幕空间精简追踪标牌（零蓝图资产依赖开箱即显，亦支持蓝图子类覆写皮肤）。
 */
UCLASS(Blueprintable)
class TRAFFICSIM_API UTrafficHeroWorldBadgeWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Hero")
	void UpdateFromHeroSnapshot(const FHeroVehicleTrackingSnapshot& Snapshot);

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

private:
	TWeakObjectPtr<UTextBlock> BadgeTagText;
	TWeakObjectPtr<UTextBlock> StatusSubText;
};

/**
 * 主角通勤车 3D 实时追踪信标 Actor：
 * - 默认 bCanEverTick = false，完全事件驱动跟随 UTrafficSimSubsystem::OnHeroTrackingUpdated；
 * - 无论主角处于发车台待发、发车口堵车顺延、路网行驶/等灯、冲刺还是碰撞残骸，均实时同步车底状态环与头顶标牌。
 */
UCLASS(Blueprintable, ClassGroup = (TrafficSim), meta = (DisplayName = "主角车辆3D追踪信标"))
class TRAFFICSIM_API ATrafficHeroMarkerActor : public AActor
{
	GENERATED_BODY()

public:
	ATrafficHeroMarkerActor();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "HeroMarker", meta = (DisplayName = "视觉样式资产"))
	TObjectPtr<UTrafficStagingDockStyleDataAsset> StyleDataAsset = nullptr;

	/** 立即按给定主角追踪快照刷新 3D 位置、状态环配色与头顶标牌 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Hero", meta = (DisplayName = "按主角快照更新3D信标"))
	void ApplyHeroTrackingSnapshot(const FHeroVehicleTrackingSnapshot& Snapshot);

	/** 触发一次短促寻车高亮脉冲（用户按 F 键或点击定位胶囊时调用） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Hero", meta = (DisplayName = "触发寻车高亮脉冲"))
	void TriggerLocatePulse();

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Hero")
	const FHeroVehicleTrackingSnapshot& GetLastAppliedSnapshot() const { return LastSnapshot; }

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	void EnsureVisualSetup();
	void BindSubsystem();
	void UnbindSubsystem();

	UFUNCTION()
	void HandleHeroTrackingUpdated(const FHeroVehicleTrackingSnapshot& Snapshot);

	static FLinearColor ResolveStateHaloColor(const FHeroVehicleTrackingSnapshot& Snapshot);

	UPROPERTY(VisibleAnywhere, Category = "HeroMarker")
	TObjectPtr<USceneComponent> MarkerRoot = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "HeroMarker")
	TObjectPtr<UStaticMeshComponent> GroundHaloMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "HeroMarker")
	TObjectPtr<UWidgetComponent> HeroBadgeWidgetComp = nullptr;

	TWeakObjectPtr<UTrafficSimSubsystem> BoundSimSubsystem;
	bool bBound = false;
	FHeroVehicleTrackingSnapshot LastSnapshot;
};
