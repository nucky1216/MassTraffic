// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "GameFramework/Actor.h"
#include "TrafficStagingTypes.h"
#include "TrafficStagingDockActor.generated.h"

class UBoxComponent;
class UInstancedStaticMeshComponent;
class ULineBatchComponent;
class UMaterialInterface;
class USceneComponent;
class UStaticMesh;
class UTextBlock;
class UTrafficSimSubsystem;
class UTrafficStagingDockStyleDataAsset;
class UWidgetComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTrafficStagingDockClicked, int32, GateIndex);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnTrafficStagingSlotHoverChanged, bool, bIsHovered, const FStagingSlotHitIdentity&, SlotIdentity);

/**
 * 3D 发车台屏幕空间紧凑角标控件（零蓝图资产依赖开箱即显，亦支持蓝图子类覆写视觉皮肤）。
 */
UCLASS(Blueprintable)
class TRAFFICSIM_API UTrafficStagingGateBadgeWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging")
	void UpdateGateSummary(const FTrafficGateDispatchQueueSnapshot& Snapshot, bool bShowHeroOutOfWindowHint);

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

private:
	TWeakObjectPtr<UTextBlock> TitleTextBlock;
	TWeakObjectPtr<UTextBlock> CountTextBlock;
	TWeakObjectPtr<UTextBlock> HeroHintTextBlock;
};

/**
 * 3D 外缘发车台（引道集结台）表现宿主 Actor：
 * - 自动监听 UTrafficSimSubsystem 排班变更与分口发车游标，仅在有发车任务的最外围红框切面外侧生成半透发车台；
 * - 共享车身 ISM 池 + 车轮 ISM 池（完美兼容路线 C 无轮车身 + 独立四轮，零悬浮缺轮、极低 DrawCall）；
 * - 默认零 Tick，仅在发车递补 / 淡出滑收 0.25s~0.4s 过渡期按需启停 Tick；
 * - 支持编辑态归并阵容（SummaryRoster）与运行态实时队列（LiveDispatchQueue / HeroGateOnly / FadeOutOnRun）双态切换。
 */
UCLASS(Blueprintable, ClassGroup = (TrafficSim), meta = (DisplayName = "3D外缘发车台管理器"))
class TRAFFICSIM_API ATrafficStagingDockActor : public AActor
{
	GENERATED_BODY()

public:
	ATrafficStagingDockActor();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "StagingDock", meta = (DisplayName = "发车台视觉样式资产"))
	TObjectPtr<UTrafficStagingDockStyleDataAsset> StyleDataAsset = nullptr;

	/** 编辑态下默认采用的展示布局模式（默认 LiveDispatchQueue：按对应真实进口道精确列队展示） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "StagingDock", meta = (DisplayName = "编辑态展示模式"))
	EStagingDockDisplayMode EditingDisplayMode = EStagingDockDisplayMode::LiveDispatchQueue;

	/** 点击某座发车台或台面槽位时广播（供 Gameplay 层展开左侧队列抽屉） */
	UPROPERTY(BlueprintAssignable, Category = "StagingDock|Event", meta = (DisplayName = "点击发车台回调"))
	FOnTrafficStagingDockClicked OnStagingDockClicked;

	/** 鼠标悬停/离开某代表车槽位时广播（供 Gameplay 层弹出 1 句话车型习性气泡） */
	UPROPERTY(BlueprintAssignable, Category = "StagingDock|Event", meta = (DisplayName = "悬停车位变更回调"))
	FOnTrafficStagingSlotHoverChanged OnStagingSlotHoverChanged;

	/** 立即基于当前 UTrafficSimSubsystem 排班快照重建所有外围发车台 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "重建全部外缘发车台"))
	void RebuildAllDocksFromSubsystem();

	/** 切换编辑态展示模式（归并阵容 <-> 顺序队列）并刷新 */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "设置编辑态展示模式"))
	void SetEditingDisplayMode(EStagingDockDisplayMode NewMode);

	/** 控制 3D OD 流向弧线显隐（FocusGateIndex == INDEX_NONE 表示显示全图所有发车口） */
	UFUNCTION(BlueprintCallable, Category = "TrafficSim|Staging", meta = (DisplayName = "切换3D OD流向弧线"))
	void SetODFlowRibbonsVisible(bool bVisible, int32 FocusGateIndex = -1);

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Staging", meta = (DisplayName = "获取当前已生成发车台数量"))
	int32 GetBuiltDockCount() const { return BuiltDocks.Num(); }

	UFUNCTION(BlueprintPure, Category = "TrafficSim|Staging", meta = (DisplayName = "获取主角车在发车台的世界坐标"))
	bool GetHeroStagingWorldTransform(FTransform& OutTransform) const;

	/**
	 * 纯数学辅助接口（供本类与自动化单元测试共用）：
	 * 根据 Gate 快照（仅进口道半幅中心 EntryHalfAnchorLocation）与外缘离缝距离计算半幅发车台基准坐标系
	 * （+X=InwardDirection, +Y=CrossSectionRight, +Z=Up），彻底避开对向出口道。
	 */
	static FTransform ComputeDockBaseTransform(
		const FTrafficGateDispatchQueueSnapshot& GateSnapshot,
		float DockGapFromRoadEdgeCm);

	/**
	 * 纯数学辅助接口（供本类与自动化单元测试共用）：
	 * 计算单辆待发车在半幅发车台局部坐标系下的精确摆放变换（严格对齐所属真实进口道中心线 LaneLocalY，位于 X < 0 外侧）。
	 */
	static FTransform ComputeLaneAlignedSlotLocalTransform(
		int32 RowInColumn,
		float LaneLocalYCm,
		float SlotLongitudinalSpacingCm,
		float DeckSurfaceZCm,
		float PreviewVehicleScale);

	/**
	 * 纯数学辅助接口（供本类与自动化单元测试共用）：
	 * 计算台面内 SlotCount 辆车在发车台局部坐标系下的精确摆放变换（均位于 X < 0 即红框切面外侧，车头朝 +X）。
	 */
	static void ComputeSlotLocalTransforms(
		int32 SlotCount,
		int32 Columns,
		float SlotLongitudinalSpacingCm,
		float SlotLateralSpacingCm,
		float DeckSurfaceZCm,
		float PreviewVehicleScale,
		TArray<FTransform>& OutLocalTransforms);

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

private:
	struct FBuiltVehicleVisualSlot
	{
		FStagingSlotHitIdentity HitIdentity;
		int32 VehicleTypeIndex = 0;
		FName TargetGateId = NAME_None;
		FVector TargetAnchorLocation = FVector::ZeroVector;
		FLinearColor TargetAccentColor = FLinearColor::White;
		bool bHasTargetAnchor = false;
		FTransform TargetWorldTransform = FTransform::Identity;
		FTransform PrevWorldTransform = FTransform::Identity;
		TWeakObjectPtr<UInstancedStaticMeshComponent> BodyISM;
		int32 BodyInstanceIndex = INDEX_NONE;
		TWeakObjectPtr<UInstancedStaticMeshComponent> WheelISM;
		TArray<int32> WheelInstanceIndices;
	};

	struct FBuiltGateDockRecord
	{
		int32 GateIndex = INDEX_NONE;
		FTransform BaseTransform = FTransform::Identity;
		float DockWidthCm = 1400.0f;
		float DockDepthCm = 1400.0f;
		int32 DeckInstanceIndex = INDEX_NONE;
		int32 RimInstanceIndex = INDEX_NONE;
		int32 LastDispatchedCount = 0;
		TArray<FBuiltVehicleVisualSlot> VehicleSlots;
		TWeakObjectPtr<UWidgetComponent> BadgeWidgetComp;
		FTrafficGateDispatchQueueSnapshot LastSnapshot;
	};

	void BindSubsystemDelegates();
	void UnbindSubsystemDelegates();
	void EnsureStaticFallbackAssets();
	void ClearBuiltVisuals();
	void RebuildFromSnapshots(const TArray<FTrafficGateDispatchQueueSnapshot>& Snapshots, bool bAnimateAdvance);
	UInstancedStaticMeshComponent* GetOrCreateBodyISM(UStaticMesh* Mesh, const TArray<TWeakObjectPtr<UMaterialInterface>>& MaterialOverrides);
	UInstancedStaticMeshComponent* GetOrCreateWheelISM(UStaticMesh* Mesh);
	void AddVehicleSlotInstances(
		const FTrafficVehiclePreviewMeshDesc& MeshDesc,
		const FTransform& VehicleWorldTransform,
		float PaintRandomFraction,
		FBuiltVehicleVisualSlot& InOutSlot);
	void UpdateVehicleSlotWorldTransform(const FBuiltVehicleVisualSlot& Slot, const FTransform& NewWorldTransform);
	void RedrawODFlowRibbons();
	void ApplyDockVisibilityAlpha(float Alpha, float OutwardSlideOffsetCm);

	UFUNCTION()
	void HandleDispatchScheduleChanged();

	UFUNCTION()
	void HandleGateDispatchQueueUpdated(const FTrafficGateDispatchQueueSnapshot& GateSnapshot);

	UFUNCTION()
	void HandleManagedSimulationStateChanged(bool bIsRunning);

	UFUNCTION()
	void HandleHitBoxBeginCursorOver(UPrimitiveComponent* TouchedComponent);

	UFUNCTION()
	void HandleHitBoxEndCursorOver(UPrimitiveComponent* TouchedComponent);

	UFUNCTION()
	void HandleHitBoxClicked(UPrimitiveComponent* TouchedComponent, FKey ButtonPressed);

	UPROPERTY(VisibleAnywhere, Category = "StagingDock")
	TObjectPtr<USceneComponent> DockRoot = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> DockDeckISM = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> DockRimLEDISM = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> HeroHaloISM = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> TargetDotISM = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<ULineBatchComponent> ODFlowLineBatcher = nullptr;

	UPROPERTY(Transient)
	TMap<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>> BodyISMPool;

	UPROPERTY(Transient)
	TMap<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>> WheelISMPool;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UBoxComponent>> ActiveHitBoxes;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UWidgetComponent>> ActiveBadgeWidgets;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> CachedFallbackCube = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> CachedFallbackCylinder = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> CachedFallbackDeckMaterial = nullptr;

	TMap<TWeakObjectPtr<UPrimitiveComponent>, FStagingSlotHitIdentity> HitComponentToIdentity;
	TArray<FBuiltGateDockRecord> BuiltDocks;
	TMap<int32, int32> GateIndexToBuiltDockIndex;

	TWeakObjectPtr<UTrafficSimSubsystem> BoundSimSubsystem;
	bool bDelegatesBound = false;
	bool bSimulationRunning = false;
	bool bHasHeroSlotTransform = false;
	FTransform HeroSlotWorldTransform = FTransform::Identity;

	bool bShowODFlowRibbons = false;
	int32 ODFlowFocusGateIndex = INDEX_NONE;

	FStagingSlotHitIdentity CurrentHoveredSlot;
	FStagingSlotHitIdentity SelectedSlot;
	bool bHasSelectedSlot = false;

	/** 短时动画状态（结束后自动 SetActorTickEnabled(false) 归零开销） */
	bool bIsFadingOut = false;
	float FadeAnimElapsed = 0.0f;
	float FadeAnimDuration = 0.40f;
	bool bIsAdvancingSlots = false;
	float AdvanceAnimElapsed = 0.0f;
	float AdvanceAnimDuration = 0.25f;
};
