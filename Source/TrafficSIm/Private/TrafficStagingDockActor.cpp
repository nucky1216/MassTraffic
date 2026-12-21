// Copyright Epic Games, Inc. All Rights Reserved.

#include "TrafficStagingDockActor.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/BoxComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/LineBatchComponent.h"
#include "Components/SceneComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficSimSubsystem.h"
#include "TrafficStagingDockStyleDataAsset.h"
#include "VehicleKinematicsFragment.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarTrafficStagingDockEnable(
		TEXT("TrafficSim.StagingDock.Enable"),
		1,
		TEXT("是否启用编辑态路面实景早高峰车阵与路口来车标牌渲染 (1=启用, 0=关闭)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficStagingShowExteriorPlatform(
		TEXT("TrafficSim.StagingDock.ShowExteriorPlatform"),
		0,
		TEXT("是否额外渲染街区外侧悬空 3D 发车台底座与溢出车位 (0=纯实景路面车阵[默认], 1=显示外挂发车台)"),
		ECVF_Default);
}

TSharedRef<SWidget> UTrafficStagingGateBadgeWidget::RebuildWidget()
{
	if (WidgetTree && WidgetTree->RootWidget == nullptr)
	{
		UBorder* RootBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("DockBadgeRoot"));
		RootBorder->SetBrushColor(FLinearColor(0.094f, 0.125f, 0.165f, 0.90f)); // 方案 A 深炭灰 #18202A
		RootBorder->SetPadding(FMargin(10.0f, 5.0f));

		UVerticalBox* VBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("DockBadgeVBox"));
		RootBorder->SetContent(VBox);

		UTextBlock* Title = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("DockBadgeTitle"));
		Title->SetColorAndOpacity(FSlateColor(FLinearColor(0.96f, 0.97f, 0.99f, 1.0f)));
		{
			FSlateFontInfo FontInfo = Title->GetFont();
			FontInfo.Size = 12;
			Title->SetFont(FontInfo);
		}
		VBox->AddChildToVerticalBox(Title);
		TitleTextBlock = Title;

		UTextBlock* Count = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("DockBadgeCount"));
		Count->SetColorAndOpacity(FSlateColor(FLinearColor(0.75f, 0.85f, 0.96f, 1.0f)));
		{
			FSlateFontInfo FontInfo = Count->GetFont();
			FontInfo.Size = 10;
			Count->SetFont(FontInfo);
		}
		VBox->AddChildToVerticalBox(Count);
		CountTextBlock = Count;

		UTextBlock* HeroHint = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("DockBadgeHeroHint"));
		HeroHint->SetColorAndOpacity(FSlateColor(FLinearColor(0.96f, 0.65f, 0.14f, 1.0f))); // 琥珀黄 #F5A623
		{
			FSlateFontInfo FontInfo = HeroHint->GetFont();
			FontInfo.Size = 11;
			HeroHint->SetFont(FontInfo);
		}
		HeroHint->SetVisibility(ESlateVisibility::Collapsed);
		VBox->AddChildToVerticalBox(HeroHint);
		HeroHintTextBlock = HeroHint;

		WidgetTree->RootWidget = RootBorder;
	}
	return Super::RebuildWidget();
}

void UTrafficStagingGateBadgeWidget::UpdateGateSummary(const FTrafficGateDispatchQueueSnapshot& Snapshot, const bool bShowHeroOutOfWindowHint)
{
	if (TitleTextBlock.IsValid())
	{
		TitleTextBlock->SetText(Snapshot.DisplayName);
	}
	if (CountTextBlock.IsValid())
	{
		if (Snapshot.ForcedDetourPreviewCount > 0)
		{
			CountTextBlock->SetText(FText::Format(
				NSLOCTEXT("TrafficSim", "DockBadgeDetourFmt", "路面 {0} 辆 · ⚠ {1} 辆将被迫偏航"),
				FText::AsNumber(Snapshot.PreplacedOnRoadCount),
				FText::AsNumber(Snapshot.ForcedDetourPreviewCount)));
			CountTextBlock->SetColorAndOpacity(FSlateColor(FLinearColor(0.96f, 0.42f, 0.24f, 1.0f)));
		}
		else if (Snapshot.bHeadDelayedByCongestion)
		{
			CountTextBlock->SetText(FText::Format(
				NSLOCTEXT("TrafficSim", "DockBadgeBlockedFmt", "待发 {0}/{1} · ⚠ 入口拥堵顺延"),
				FText::AsNumber(Snapshot.RemainingCount),
				FText::AsNumber(Snapshot.TotalScheduledCount)));
			CountTextBlock->SetColorAndOpacity(FSlateColor(FLinearColor(0.92f, 0.30f, 0.34f, 1.0f)));
		}
		else if (CVarTrafficStagingShowExteriorPlatform.GetValueOnAnyThread() == 0)
		{
			CountTextBlock->SetText(FText::Format(
				NSLOCTEXT("TrafficSim", "DockBadgeRoadOnlyFmt", "路面就位 {0} 辆 · 开跑后持续来车"),
				FText::AsNumber(Snapshot.PreplacedOnRoadCount)));
			CountTextBlock->SetColorAndOpacity(FSlateColor(FLinearColor(0.75f, 0.85f, 0.96f, 1.0f)));
		}
		else
		{
			CountTextBlock->SetText(FText::Format(
				NSLOCTEXT("TrafficSim", "DockBadgeCountFmt", "待发 {0} / 共 {1} 辆"),
				FText::AsNumber(Snapshot.RemainingCount),
				FText::AsNumber(Snapshot.TotalScheduledCount)));
			CountTextBlock->SetColorAndOpacity(FSlateColor(FLinearColor(0.75f, 0.85f, 0.96f, 1.0f)));
		}
	}
	if (HeroHintTextBlock.IsValid())
	{
		if (Snapshot.bOwnsHeroVehicle && Snapshot.HeroQueuePositionInGate != INDEX_NONE)
		{
			HeroHintTextBlock->SetText(bShowHeroOutOfWindowHint
				? NSLOCTEXT("TrafficSim", "DockBadgeHeroFarSimple", "★ 我的通勤车在此口排队")
				: NSLOCTEXT("TrafficSim", "DockBadgeHeroTailSimple", "★ 我的通勤车 · 路面队尾待发"));
			HeroHintTextBlock->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		}
		else
		{
			HeroHintTextBlock->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}

ATrafficStagingDockActor::ATrafficStagingDockActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;

	DockRoot = CreateDefaultSubobject<USceneComponent>(TEXT("DockRoot"));
	SetRootComponent(DockRoot);

	DockDeckISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("DockDeckISM"));
	DockDeckISM->SetupAttachment(DockRoot);
	DockDeckISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	DockDeckISM->SetGenerateOverlapEvents(false);
	DockDeckISM->SetCastShadow(false);
	DockDeckISM->NumCustomDataFloats = 4;

	DockRimLEDISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("DockRimLEDISM"));
	DockRimLEDISM->SetupAttachment(DockRoot);
	DockRimLEDISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	DockRimLEDISM->SetGenerateOverlapEvents(false);
	DockRimLEDISM->SetCastShadow(false);
	DockRimLEDISM->NumCustomDataFloats = 4;

	HeroHaloISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("HeroHaloISM"));
	HeroHaloISM->SetupAttachment(DockRoot);
	HeroHaloISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	HeroHaloISM->SetGenerateOverlapEvents(false);
	HeroHaloISM->SetCastShadow(false);
	HeroHaloISM->NumCustomDataFloats = 4;

	TargetDotISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("TargetDotISM"));
	TargetDotISM->SetupAttachment(DockRoot);
	TargetDotISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TargetDotISM->SetGenerateOverlapEvents(false);
	TargetDotISM->SetCastShadow(false);
	TargetDotISM->NumCustomDataFloats = 4;

	ODFlowLineBatcher = CreateDefaultSubobject<ULineBatchComponent>(TEXT("ODFlowLineBatcher"));
	ODFlowLineBatcher->SetupAttachment(DockRoot);
	ODFlowLineBatcher->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ODFlowLineBatcher->SetGenerateOverlapEvents(false);
}

FTransform ATrafficStagingDockActor::ComputeDockBaseTransform(
	const FTrafficGateDispatchQueueSnapshot& GateSnapshot,
	const float DockGapFromRoadEdgeCm)
{
	const FVector Inward = GateSnapshot.InwardDirection.IsNearlyZero()
		? FVector::ForwardVector
		: GateSnapshot.InwardDirection.GetSafeNormal2D();
	const FVector Outward = -Inward;
	const FVector Right = FVector::CrossProduct(FVector::UpVector, Inward).GetSafeNormal2D();
	const FMatrix RotMat(Inward, Right.IsNearlyZero() ? FVector::RightVector : Right, FVector::UpVector, FVector::ZeroVector);

	// 优先锚定在「进口道半幅中心」EntryHalfAnchorLocation，使外缘发车台严格对齐进口道半幅，绝不跨到对向出口道
	const FVector Anchor = (!GateSnapshot.EntryLaneAnchors.IsEmpty() || !GateSnapshot.EntryHalfAnchorLocation.IsNearlyZero())
		? GateSnapshot.EntryHalfAnchorLocation
		: GateSnapshot.AnchorLocation;
	const FVector FrontOrigin = Anchor + Outward * FMath::Max(50.0f, DockGapFromRoadEdgeCm);
	return FTransform(RotMat.ToQuat().GetNormalized(), FrontOrigin, FVector::OneVector);
}

FTransform ATrafficStagingDockActor::ComputeLaneAlignedSlotLocalTransform(
	const int32 RowInColumn,
	const float LaneLocalYCm,
	const float SlotLongitudinalSpacingCm,
	const float DeckSurfaceZCm,
	const float PreviewVehicleScale)
{
	const float LongStep = FMath::Max(350.0f, SlotLongitudinalSpacingCm);
	const float SafeScale = FMath::Clamp(PreviewVehicleScale, 0.4f, 1.2f);
	const float LocalX = -(LongStep * 0.52f + static_cast<float>(FMath::Max(0, RowInColumn)) * LongStep);
	return FTransform(FQuat::Identity, FVector(LocalX, LaneLocalYCm, DeckSurfaceZCm), FVector(SafeScale));
}

void ATrafficStagingDockActor::ComputeSlotLocalTransforms(
	const int32 SlotCount,
	const int32 Columns,
	const float SlotLongitudinalSpacingCm,
	const float SlotLateralSpacingCm,
	const float DeckSurfaceZCm,
	const float PreviewVehicleScale,
	TArray<FTransform>& OutLocalTransforms)
{
	OutLocalTransforms.Reset();
	if (SlotCount <= 0)
	{
		return;
	}

	const int32 SafeCols = FMath::Max(1, Columns);
	const float LongStep = FMath::Max(350.0f, SlotLongitudinalSpacingCm);
	const float LatStep = FMath::Max(200.0f, SlotLateralSpacingCm);
	const float SafeScale = FMath::Clamp(PreviewVehicleScale, 0.4f, 1.2f);

	OutLocalTransforms.Reserve(SlotCount);
	for (int32 SlotIdx = 0; SlotIdx < SlotCount; ++SlotIdx)
	{
		const int32 Row = SlotIdx / SafeCols;
		const int32 Col = SlotIdx % SafeCols;
		const int32 RowStart = Row * SafeCols;
		const int32 ItemsInThisRow = FMath::Min(SafeCols, SlotCount - RowStart);

		// 所有槽位严格位于 X < 0（红框切面外侧），且车头朝向 +X（驶入方向）
		const float LocalX = -(LongStep * 0.55f + static_cast<float>(Row) * LongStep);
		const float CenterOffsetCol = static_cast<float>(Col) - 0.5f * static_cast<float>(ItemsInThisRow - 1);
		const float LocalY = CenterOffsetCol * LatStep;
		const FVector LocalPos(LocalX, LocalY, DeckSurfaceZCm);
		OutLocalTransforms.Add(FTransform(FQuat::Identity, LocalPos, FVector(SafeScale)));
	}
}

void ATrafficStagingDockActor::BeginPlay()
{
	Super::BeginPlay();

	// 单 World 唯一性护栏：若场景中已存在其他活跃发车台，自动停用自身防止双份重合 ISM 闪烁
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<ATrafficStagingDockActor> It(World); It; ++It)
		{
			ATrafficStagingDockActor* Other = *It;
			if (Other != this && IsValid(Other) && !Other->IsActorBeingDestroyed() && Other->bDelegatesBound)
			{
				UE_LOG(LogTrafficSim, Warning,
					TEXT("ATrafficStagingDockActor: 检测到重复实例 %s（已有活跃实例 %s），已自动隐藏停用以防车辆重叠闪烁。"),
					*GetName(), *Other->GetName());
				SetActorHiddenInGame(true);
				return;
			}
		}
	}

	EnsureStaticFallbackAssets();
	BindSubsystemDelegates();
	RebuildAllDocksFromSubsystem();
}

void ATrafficStagingDockActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	SetActorTickEnabled(false);
	UnbindSubsystemDelegates();
	ClearBuiltVisuals();
	Super::EndPlay(EndPlayReason);
}

void ATrafficStagingDockActor::Tick(const float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	bool bAnyAnimActive = false;

	if (bIsFadingOut)
	{
		FadeAnimElapsed += DeltaSeconds;
		const float RawAlpha = FMath::Clamp(FadeAnimElapsed / FMath::Max(0.05f, FadeAnimDuration), 0.0f, 1.0f);
		const float SmoothAlpha = FMath::InterpEaseInOut(1.0f, 0.0f, RawAlpha, 2.0f);
		ApplyDockVisibilityAlpha(SmoothAlpha, RawAlpha * 380.0f);
		if (RawAlpha >= 1.0f)
		{
			bIsFadingOut = false;
			SetActorHiddenInGame(true);
		}
		else
		{
			bAnyAnimActive = true;
		}
	}

	if (bIsAdvancingSlots)
	{
		AdvanceAnimElapsed += DeltaSeconds;
		const float RawT = FMath::Clamp(AdvanceAnimElapsed / FMath::Max(0.05f, AdvanceAnimDuration), 0.0f, 1.0f);
		const float EaseT = FMath::InterpEaseOut(0.0f, 1.0f, RawT, 2.5f);

		for (const FBuiltGateDockRecord& Dock : BuiltDocks)
		{
			for (const FBuiltVehicleVisualSlot& Slot : Dock.VehicleSlots)
			{
				FTransform InterpTM;
				InterpTM.Blend(Slot.PrevWorldTransform, Slot.TargetWorldTransform, EaseT);
				UpdateVehicleSlotWorldTransform(Slot, InterpTM);
			}
		}

		if (RawT >= 1.0f)
		{
			bIsAdvancingSlots = false;
		}
		else
		{
			bAnyAnimActive = true;
		}
	}

	if (!bAnyAnimActive)
	{
		SetActorTickEnabled(false);
	}
}

void ATrafficStagingDockActor::BindSubsystemDelegates()
{
	if (bDelegatesBound)
	{
		return;
	}
	if (UWorld* World = GetWorld())
	{
		if (UTrafficSimSubsystem* SimSub = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			BoundSimSubsystem = SimSub;
			bSimulationRunning = SimSub->IsManagedSimulationRunning();
			SimSub->OnDispatchScheduleChanged.AddDynamic(this, &ATrafficStagingDockActor::HandleDispatchScheduleChanged);
			SimSub->OnGateDispatchQueueUpdated.AddDynamic(this, &ATrafficStagingDockActor::HandleGateDispatchQueueUpdated);
			SimSub->OnManagedSimulationStateChanged.AddDynamic(this, &ATrafficStagingDockActor::HandleManagedSimulationStateChanged);
			bDelegatesBound = true;
		}
	}
}

void ATrafficStagingDockActor::UnbindSubsystemDelegates()
{
	if (!bDelegatesBound)
	{
		return;
	}
	if (UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get())
	{
		SimSub->OnDispatchScheduleChanged.RemoveDynamic(this, &ATrafficStagingDockActor::HandleDispatchScheduleChanged);
		SimSub->OnGateDispatchQueueUpdated.RemoveDynamic(this, &ATrafficStagingDockActor::HandleGateDispatchQueueUpdated);
		SimSub->OnManagedSimulationStateChanged.RemoveDynamic(this, &ATrafficStagingDockActor::HandleManagedSimulationStateChanged);
	}
	BoundSimSubsystem.Reset();
	bDelegatesBound = false;
}

void ATrafficStagingDockActor::EnsureStaticFallbackAssets()
{
	if (!IsValid(CachedFallbackCube))
	{
		CachedFallbackCube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	}
	if (!IsValid(CachedFallbackCylinder))
	{
		CachedFallbackCylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	}
	if (!IsValid(CachedFallbackDeckMaterial))
	{
		CachedFallbackDeckMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	}

	auto ResolveMesh = [](const TSoftObjectPtr<UStaticMesh>& SoftMesh, UStaticMesh* Fallback) -> UStaticMesh*
	{
		if (!SoftMesh.IsNull())
		{
			if (UStaticMesh* Loaded = SoftMesh.LoadSynchronous())
			{
				return Loaded;
			}
		}
		return Fallback;
	};
	auto ResolveMat = [](const TSoftObjectPtr<UMaterialInterface>& SoftMat, UMaterialInterface* Fallback) -> UMaterialInterface*
	{
		if (!SoftMat.IsNull())
		{
			if (UMaterialInterface* Loaded = SoftMat.LoadSynchronous())
			{
				return Loaded;
			}
		}
		return Fallback;
	};

	const UTrafficStagingDockStyleDataAsset* Style = StyleDataAsset;
	if (IsValid(DockDeckISM))
	{
		DockDeckISM->SetStaticMesh(ResolveMesh(Style ? Style->DockDeckMesh : TSoftObjectPtr<UStaticMesh>(), CachedFallbackCube));
		if (UMaterialInterface* Mat = ResolveMat(Style ? Style->DockDeckMaterial : TSoftObjectPtr<UMaterialInterface>(), CachedFallbackDeckMaterial))
		{
			DockDeckISM->SetMaterial(0, Mat);
		}
	}
	if (IsValid(DockRimLEDISM))
	{
		DockRimLEDISM->SetStaticMesh(ResolveMesh(Style ? Style->DockRimMesh : TSoftObjectPtr<UStaticMesh>(), CachedFallbackCube));
		if (UMaterialInterface* Mat = ResolveMat(Style ? Style->DockRimMaterial : TSoftObjectPtr<UMaterialInterface>(), CachedFallbackDeckMaterial))
		{
			DockRimLEDISM->SetMaterial(0, Mat);
		}
	}
	if (IsValid(HeroHaloISM))
	{
		HeroHaloISM->SetStaticMesh(ResolveMesh(Style ? Style->HeroHaloMesh : TSoftObjectPtr<UStaticMesh>(), CachedFallbackCylinder));
		if (UMaterialInterface* Mat = ResolveMat(Style ? Style->HeroHaloMaterial : TSoftObjectPtr<UMaterialInterface>(), CachedFallbackDeckMaterial))
		{
			HeroHaloISM->SetMaterial(0, Mat);
		}
	}
	if (IsValid(TargetDotISM))
	{
		TargetDotISM->SetStaticMesh(ResolveMesh(Style ? Style->TargetDotMesh : TSoftObjectPtr<UStaticMesh>(), CachedFallbackCylinder));
		if (UMaterialInterface* Mat = ResolveMat(Style ? Style->TargetDotMaterial : TSoftObjectPtr<UMaterialInterface>(), CachedFallbackDeckMaterial))
		{
			TargetDotISM->SetMaterial(0, Mat);
		}
	}
}

void ATrafficStagingDockActor::ClearBuiltVisuals()
{
	if (IsValid(DockDeckISM)) { DockDeckISM->ClearInstances(); }
	if (IsValid(DockRimLEDISM)) { DockRimLEDISM->ClearInstances(); }
	if (IsValid(HeroHaloISM)) { HeroHaloISM->ClearInstances(); }
	if (IsValid(TargetDotISM)) { TargetDotISM->ClearInstances(); }
	if (IsValid(ODFlowLineBatcher)) { ODFlowLineBatcher->Flush(); }

	for (TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : BodyISMPool)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->ClearInstances();
		}
	}
	for (TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : WheelISMPool)
	{
		if (IsValid(Pair.Value))
		{
			Pair.Value->ClearInstances();
		}
	}

	for (TObjectPtr<UBoxComponent>& Box : ActiveHitBoxes)
	{
		if (IsValid(Box))
		{
			Box->OnBeginCursorOver.RemoveDynamic(this, &ATrafficStagingDockActor::HandleHitBoxBeginCursorOver);
			Box->OnEndCursorOver.RemoveDynamic(this, &ATrafficStagingDockActor::HandleHitBoxEndCursorOver);
			Box->OnClicked.RemoveDynamic(this, &ATrafficStagingDockActor::HandleHitBoxClicked);
			Box->DestroyComponent();
		}
	}
	ActiveHitBoxes.Reset();
	HitComponentToIdentity.Reset();

	for (TObjectPtr<UWidgetComponent>& BadgeComp : ActiveBadgeWidgets)
	{
		if (IsValid(BadgeComp))
		{
			BadgeComp->DestroyComponent();
		}
	}
	ActiveBadgeWidgets.Reset();

	BuiltDocks.Reset();
	GateIndexToBuiltDockIndex.Reset();
	CurrentHoveredSlot = FStagingSlotHitIdentity();
	bHasHeroSlotTransform = false;
}

UInstancedStaticMeshComponent* ATrafficStagingDockActor::GetOrCreateBodyISM(
	UStaticMesh* Mesh,
	const TArray<TWeakObjectPtr<UMaterialInterface>>& MaterialOverrides)
{
	if (!IsValid(Mesh))
	{
		return nullptr;
	}
	if (TObjectPtr<UInstancedStaticMeshComponent>* Existing = BodyISMPool.Find(Mesh))
	{
		if (IsValid(*Existing))
		{
			return *Existing;
		}
	}

	UInstancedStaticMeshComponent* NewISM = NewObject<UInstancedStaticMeshComponent>(this);
	NewISM->SetupAttachment(DockRoot);
	NewISM->SetStaticMesh(Mesh);
	NewISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NewISM->SetGenerateOverlapEvents(false);
	NewISM->SetCastShadow(true);
	// 严格对齐 MF_UnpackTrafficVehicleInstanceCustomData::PerInstanceCustomData[0] (1 个 PackedParam1 float)
	// 防止原先误写 4 个 RGBA float 导致材质错误解包车漆色阶与刹车灯/大灯标志位
	NewISM->NumCustomDataFloats = 1;
	for (int32 MatIdx = 0; MatIdx < MaterialOverrides.Num(); ++MatIdx)
	{
		if (UMaterialInterface* Mat = MaterialOverrides[MatIdx].Get())
		{
			NewISM->SetMaterial(MatIdx, Mat);
		}
	}
	NewISM->RegisterComponent();
	BodyISMPool.Add(Mesh, NewISM);
	return NewISM;
}

UInstancedStaticMeshComponent* ATrafficStagingDockActor::GetOrCreateWheelISM(UStaticMesh* Mesh)
{
	if (!IsValid(Mesh))
	{
		return nullptr;
	}
	if (TObjectPtr<UInstancedStaticMeshComponent>* Existing = WheelISMPool.Find(Mesh))
	{
		if (IsValid(*Existing))
		{
			return *Existing;
		}
	}

	UInstancedStaticMeshComponent* NewISM = NewObject<UInstancedStaticMeshComponent>(this);
	NewISM->SetupAttachment(DockRoot);
	NewISM->SetStaticMesh(Mesh);
	NewISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NewISM->SetGenerateOverlapEvents(false);
	NewISM->SetCastShadow(false);
	NewISM->RegisterComponent();
	WheelISMPool.Add(Mesh, NewISM);
	return NewISM;
}

void ATrafficStagingDockActor::AddVehicleSlotInstances(
	const FTrafficVehiclePreviewMeshDesc& MeshDesc,
	const FTransform& VehicleWorldTransform,
	const float PaintRandomFraction,
	FBuiltVehicleVisualSlot& InOutSlot)
{
	UStaticMesh* BodyMesh = MeshDesc.BodyMesh.Get();
	if (!IsValid(BodyMesh))
	{
		if (IsValid(StyleDataAsset) && !StyleDataAsset->FallbackVehicleMesh.IsNull())
		{
			BodyMesh = StyleDataAsset->FallbackVehicleMesh.LoadSynchronous();
		}
		if (!IsValid(BodyMesh))
		{
			BodyMesh = CachedFallbackCube;
		}
	}

	if (UInstancedStaticMeshComponent* BodyISM = GetOrCreateBodyISM(BodyMesh, MeshDesc.BodyMaterialOverrides))
	{
		FTransform BodyWorldTM;
		if (MeshDesc.BodyMesh.IsValid())
		{
			BodyWorldTM = MeshDesc.BodyTransformOffset * VehicleWorldTransform;
		}
		else
		{
			// 占位 Cube（100cm）缩放到车体近似长宽高并抬高半高
			const FVector FallbackScale(MeshDesc.VehicleLengthCm / 100.0f, MeshDesc.VehicleWidthCm / 100.0f, MeshDesc.VehicleHeightCm / 100.0f);
			const FTransform FallbackLocal(FQuat::Identity, FVector(0.0, 0.0, MeshDesc.VehicleHeightCm * 0.5f), FallbackScale);
			BodyWorldTM = FallbackLocal * VehicleWorldTransform;
		}

		const int32 BodyInstIdx = BodyISM->AddInstance(BodyWorldTM, true);
		// 写入与运行态 UVehiclePaintCustomDataProcessor 逐比特完全一致的 PackedParam1（固定车漆、关车灯），确保交棒进场零变色
		const float PackedParam1 = TrafficVehicleVisualUtil::PackMassTrafficCustomDataParam1(PaintRandomFraction, 0u);
		BodyISM->SetCustomDataValue(BodyInstIdx, 0, PackedParam1, true);

		InOutSlot.BodyISM = BodyISM;
		InOutSlot.BodyInstanceIndex = BodyInstIdx;
	}

	// 路线 C 兼容关键点：若车型配置了独立车轮，则按精确挂载偏移同步提交 4 轮 ISM 实例，杜绝悬空无轮车身
	InOutSlot.WheelInstanceIndices.Reset();
	if (MeshDesc.HasSeparateWheels())
	{
		if (UInstancedStaticMeshComponent* WheelISM = GetOrCreateWheelISM(MeshDesc.WheelMesh.Get()))
		{
			InOutSlot.WheelISM = WheelISM;
			InOutSlot.WheelInstanceIndices.Reserve(MeshDesc.WheelMounts.Num());
			for (const FVehicleWheelMount& Mount : MeshDesc.WheelMounts)
			{
				const FTransform WheelWorldTM = FVehicleKinematicsSolver::ComputeWheelWorldTransform(
					VehicleWorldTransform,
					Mount,
					MeshDesc.BaseWheelRadiusCm,
					MeshDesc.BaseWheelWidthCm,
					0.0f,
					0.0f);
				const int32 WheelInstIdx = WheelISM->AddInstance(WheelWorldTM, true);
				InOutSlot.WheelInstanceIndices.Add(WheelInstIdx);
			}
		}
	}
}

void ATrafficStagingDockActor::UpdateVehicleSlotWorldTransform(
	const FBuiltVehicleVisualSlot& Slot,
	const FTransform& NewWorldTransform)
{
	UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get();
	FTrafficVehiclePreviewMeshDesc MeshDesc;
	const bool bHasMeshDesc = SimSub && SimSub->GetVehiclePreviewMeshDesc(Slot.VehicleTypeIndex, MeshDesc);

	if (UInstancedStaticMeshComponent* BodyISM = Slot.BodyISM.Get())
	{
		if (Slot.BodyInstanceIndex != INDEX_NONE)
		{
			FTransform BodyWorldTM;
			if (bHasMeshDesc && MeshDesc.BodyMesh.IsValid())
			{
				BodyWorldTM = MeshDesc.BodyTransformOffset * NewWorldTransform;
			}
			else
			{
				const FVector FallbackScale(MeshDesc.VehicleLengthCm / 100.0f, MeshDesc.VehicleWidthCm / 100.0f, MeshDesc.VehicleHeightCm / 100.0f);
				const FTransform FallbackLocal(FQuat::Identity, FVector(0.0, 0.0, MeshDesc.VehicleHeightCm * 0.5f), FallbackScale);
				BodyWorldTM = FallbackLocal * NewWorldTransform;
			}
			BodyISM->UpdateInstanceTransform(Slot.BodyInstanceIndex, BodyWorldTM, true, true, true);
		}
	}

	if (bHasMeshDesc && MeshDesc.HasSeparateWheels())
	{
		if (UInstancedStaticMeshComponent* WheelISM = Slot.WheelISM.Get())
		{
			const int32 NumWheels = FMath::Min(Slot.WheelInstanceIndices.Num(), MeshDesc.WheelMounts.Num());
			for (int32 WheelIdx = 0; WheelIdx < NumWheels; ++WheelIdx)
			{
				const FTransform WheelWorldTM = FVehicleKinematicsSolver::ComputeWheelWorldTransform(
					NewWorldTransform,
					MeshDesc.WheelMounts[WheelIdx],
					MeshDesc.BaseWheelRadiusCm,
					MeshDesc.BaseWheelWidthCm,
					0.0f,
					0.0f);
				WheelISM->UpdateInstanceTransform(
					Slot.WheelInstanceIndices[WheelIdx],
					WheelWorldTM,
					true,
					WheelIdx == NumWheels - 1,
					true);
			}
		}
	}
}

void ATrafficStagingDockActor::RebuildAllDocksFromSubsystem()
{
	if (!BoundSimSubsystem.IsValid())
	{
		BindSubsystemDelegates();
	}
	UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get();
	if (!SimSub || !SimSub->HasActiveDemandSchedule() || CVarTrafficStagingDockEnable.GetValueOnGameThread() == 0)
	{
		ClearBuiltVisuals();
		SetActorHiddenInGame(true);
		return;
	}

	TArray<FTrafficGateDispatchQueueSnapshot> Snapshots;
	SimSub->GetStagingDockSnapshots(Snapshots, FMath::Max(12, SimSub->GetEffectiveMaxVisibleStagingSlotsPerGate()));
	RebuildFromSnapshots(Snapshots, false);
}

void ATrafficStagingDockActor::RebuildFromSnapshots(
	const TArray<FTrafficGateDispatchQueueSnapshot>& Snapshots,
	const bool bAnimateAdvance)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(TrafficStagingDock_RebuildISM);
	EnsureStaticFallbackAssets();

	UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get();
	const EStagingDockRuntimeMode RuntimeMode = SimSub
		? SimSub->GetEffectiveStagingDockRuntimeMode()
		: EStagingDockRuntimeMode::LiveDispatchQueue;

	const bool bShowExteriorPlatform = (CVarTrafficStagingShowExteriorPlatform.GetValueOnGameThread() != 0);

	if (CVarTrafficStagingDockEnable.GetValueOnGameThread() == 0 || Snapshots.IsEmpty())
	{
		ClearBuiltVisuals();
		SetActorHiddenInGame(true);
		return;
	}

	// 纯实景模式（默认无悬空外挂发车台）：运行态所有路面预置车已在 t=0 原地无缝交棒给 Mass 实车，隐藏静态预览实例
	if (bSimulationRunning && (!bShowExteriorPlatform || RuntimeMode == EStagingDockRuntimeMode::FadeOutOnRun))
	{
		ClearBuiltVisuals();
		SetActorHiddenInGame(true);
		return;
	}

	// 保存旧槽位变换用于 0.25s 队列平滑递补插值（按 VehicleRunId 精确对齐每辆车的前后位姿）
	TMap<int32, FTransform> PrevTransformByRunId;
	if (bAnimateAdvance)
	{
		for (const FBuiltGateDockRecord& OldDock : BuiltDocks)
		{
			for (const FBuiltVehicleVisualSlot& OldSlot : OldDock.VehicleSlots)
			{
				if (OldSlot.HitIdentity.VehicleRunId != INDEX_NONE)
				{
					PrevTransformByRunId.Add(OldSlot.HitIdentity.VehicleRunId, OldSlot.TargetWorldTransform);
				}
			}
		}
	}

	ClearBuiltVisuals();
	SetActorHiddenInGame(false);

	const float DockGapCm = StyleDataAsset ? StyleDataAsset->DockGapFromRoadEdgeCm : 150.0f;
	const float DeckThickCm = StyleDataAsset ? StyleDataAsset->DockThicknessCm : 18.0f;
	const float VehicleScale = StyleDataAsset ? StyleDataAsset->PreviewVehicleScale : 0.96f;
	const float LongStepCm = StyleDataAsset ? StyleDataAsset->SlotLongitudinalSpacingCm : 620.0f;
	const float LatStepCm = StyleDataAsset ? StyleDataAsset->SlotLateralSpacingCm : 350.0f;
	const int32 MaxVisibleSlots = SimSub ? SimSub->GetEffectiveMaxVisibleStagingSlotsPerGate() : 6;
	const EStagingDockDisplayMode EffectiveDisplayMode = bSimulationRunning
		? EStagingDockDisplayMode::LiveDispatchQueue
		: EditingDisplayMode;

	TSubclassOf<UUserWidget> BadgeClass = UTrafficStagingGateBadgeWidget::StaticClass();
	if (IsValid(StyleDataAsset) && !StyleDataAsset->GateBadgeWidgetClass.IsNull())
	{
		if (UClass* Loaded = StyleDataAsset->GateBadgeWidgetClass.LoadSynchronous())
		{
			BadgeClass = Loaded;
		}
	}

	bool bAnyAdvanceAnimNeeded = false;

	for (const FTrafficGateDispatchQueueSnapshot& Snap : Snapshots)
	{
		if (Snap.TotalScheduledCount <= 0)
		{
			continue;
		}
		if (bSimulationRunning)
		{
			if (Snap.RemainingCount <= 0)
			{
				continue;
			}
			if (RuntimeMode == EStagingDockRuntimeMode::HeroGateOnly
				&& (!Snap.bOwnsHeroVehicle || Snap.HeroQueuePositionInGate == INDEX_NONE))
			{
				continue;
			}
		}

		// 方案 C 双区车位拆分：
		//  1) RoadPreplacedItems：编辑态直接 1:1 摆放在红框固定段真实路面车道上（运行态交棒给 Mass 实车，此处自动为空）
		//  2) DockQueueItems：紧贴红框外缘的进口道半幅发车台，每辆车严格对齐自己所属真实入口车道中心线顺延排队
		struct FSlotBuildItem
		{
			int32 VehicleTypeIndex = 0;
			int32 VehicleRunId = INDEX_NONE;
			bool bIsHero = false;
			bool bOnFixedTrunkRoad = false;
			int32 AssignedColumnIndex = 0;
			float PaintRandomFraction = 0.5f;
			EPreplacedVehicleRouteStatus RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;
			FTransform ExplicitWorldTransform = FTransform::Identity;
			FText TitleText;
			FText TooltipText;
			TArray<FLinearColor> TargetDotColors;
		};
		TArray<FSlotBuildItem> RoadPreplacedItems;
		TArray<FSlotBuildItem> DockQueueItems;

		auto MakeQueueItemFromUpcoming = [](const FTrafficUpcomingVehicleEntry& Up, const bool bPlaceOnRoad) -> FSlotBuildItem
		{
			FSlotBuildItem Item;
			Item.VehicleTypeIndex = Up.VehicleTypeIndex;
			Item.VehicleRunId = Up.VehicleRunId;
			Item.bIsHero = Up.bIsPlayerHeroVehicle;
			Item.bOnFixedTrunkRoad = bPlaceOnRoad;
			Item.AssignedColumnIndex = Up.AssignedEntryColumnIndex;
			Item.PaintRandomFraction = Up.PaintRandomFraction;
			Item.RouteStatus = Up.PreplacedRouteStatus;
			if (bPlaceOnRoad)
			{
				Item.ExplicitWorldTransform = FTransform(Up.PreplacedWorldRotation, Up.PreplacedWorldLocation, FVector::OneVector);
			}
			Item.TitleText = Up.bIsPlayerHeroVehicle
				? FText::Format(NSLOCTEXT("TrafficSim", "QueueHeroTitleFmt", "★ {0} (第{1}道队尾)"),
					Up.VehicleDisplayName, FText::AsNumber(Up.AssignedEntryColumnIndex + 1))
				: FText::Format(NSLOCTEXT("TrafficSim", "QueueVehTitleFmt", "{0} (第{1}道)"),
					Up.VehicleDisplayName, FText::AsNumber(Up.AssignedEntryColumnIndex + 1));

			if (bPlaceOnRoad && Up.PreplacedRouteStatus != EPreplacedVehicleRouteStatus::OnRoute && !Up.PreplacedRouteHintText.IsEmpty())
			{
				Item.TooltipText = Up.PreplacedRouteHintText;
			}
			else if (bPlaceOnRoad)
			{
				Item.TooltipText = FText::Format(
					NSLOCTEXT("TrafficSim", "RoadPreplacedTipFmt", "停放在第{0}进口道 · 目标：{1} · 按当前划定车道行驶"),
					FText::AsNumber(Up.AssignedEntryColumnIndex + 1),
					Up.TargetGateDisplayName);
			}
			else
			{
				Item.TooltipText = FText::Format(
					NSLOCTEXT("TrafficSim", "QueueTipFmt", "将在第{0}进口道发车 · 前往：{1} · {2}s 后出发{3}"),
					FText::AsNumber(Up.AssignedEntryColumnIndex + 1),
					Up.TargetGateDisplayName,
					FText::AsNumber(FMath::CeilToInt(Up.SecondsUntilSpawn)),
					Up.bDelayedByCongestion ? NSLOCTEXT("TrafficSim", "QueueBlockedSuffix", "（入口拥堵顺延）") : FText::GetEmpty());
			}

			if (Up.PreplacedRouteStatus == EPreplacedVehicleRouteStatus::ForcedDetour)
			{
				Item.TargetDotColors.Add(FLinearColor(0.98f, 0.36f, 0.14f, 1.0f)); // 偏航警示亮橙红
			}
			else if (Up.PreplacedRouteStatus == EPreplacedVehicleRouteStatus::BrokenDeadEnd)
			{
				Item.TargetDotColors.Add(FLinearColor(0.92f, 0.12f, 0.22f, 1.0f)); // 断路红牌红
			}
			else
			{
				Item.TargetDotColors.Add(Up.TargetAccentColor);
			}
			return Item;
		};

		bool bHeroInDisplayedItems = false;

		if (EffectiveDisplayMode == EStagingDockDisplayMode::SummaryRoster && !bSimulationRunning)
		{
			for (const FTrafficUpcomingVehicleEntry& Up : Snap.UpcomingVehicles)
			{
				if (Up.bPreplacedOnFixedTrunk)
				{
					FSlotBuildItem RoadItem = MakeQueueItemFromUpcoming(Up, true);
					if (RoadItem.bIsHero) { bHeroInDisplayedItems = true; }
					RoadPreplacedItems.Add(MoveTemp(RoadItem));
				}
			}

			if (bShowExteriorPlatform)
			{
				const int32 NumGroups = FMath::Min(MaxVisibleSlots, Snap.RosterGroups.Num());
				DockQueueItems.Reserve(NumGroups);
				const int32 NumCols = FMath::Max(1, Snap.EntryLaneAnchors.Num());
				for (int32 g = 0; g < NumGroups; ++g)
				{
					const FTrafficStagingRosterGroup& Group = Snap.RosterGroups[g];
					if (Group.bIsHeroGroup && bHeroInDisplayedItems)
					{
						continue;
					}
					FSlotBuildItem Item;
					Item.VehicleTypeIndex = Group.VehicleTypeIndex;
					Item.bIsHero = Group.bIsHeroGroup;
					Item.AssignedColumnIndex = g % NumCols;
					Item.PaintRandomFraction = TrafficVehicleVisualUtil::ComputeDeterministicPaintFraction(1337, g + 1, Group.VehicleTypeIndex);
					Item.TitleText = Group.bIsHeroGroup
						? FText::Format(NSLOCTEXT("TrafficSim", "RosterHeroTitleFmt", "★ {0}"), Group.VehicleDisplayName)
						: FText::Format(NSLOCTEXT("TrafficSim", "RosterCountTitleFmt", "{0} ×{1}"), Group.VehicleDisplayName, FText::AsNumber(Group.TotalCount));
					Item.TooltipText = Group.BehaviorTooltip;
					Item.TargetDotColors = Group.TopTargetAccentColors;
					if (Item.bIsHero) { bHeroInDisplayedItems = true; }
					DockQueueItems.Add(MoveTemp(Item));
				}
			}
		}
		else
		{
			for (const FTrafficUpcomingVehicleEntry& Up : Snap.UpcomingVehicles)
			{
				if (!bSimulationRunning && Up.bPreplacedOnFixedTrunk)
				{
					FSlotBuildItem RoadItem = MakeQueueItemFromUpcoming(Up, true);
					if (RoadItem.bIsHero) { bHeroInDisplayedItems = true; }
					RoadPreplacedItems.Add(MoveTemp(RoadItem));
				}
				else if (bShowExteriorPlatform && DockQueueItems.Num() < MaxVisibleSlots)
				{
					FSlotBuildItem DockItem = MakeQueueItemFromUpcoming(Up, false);
					if (DockItem.bIsHero) { bHeroInDisplayedItems = true; }
					DockQueueItems.Add(MoveTemp(DockItem));
				}
			}

			// 仅当开启外缘台且主角未在路面显示时，才在台尾补位
			if (bShowExteriorPlatform && !bHeroInDisplayedItems && Snap.bOwnsHeroVehicle && Snap.HeroQueuePositionInGate != INDEX_NONE)
			{
				const FTrafficUpcomingVehicleEntry* HeroEntryPtr = nullptr;
				if (Snap.bHasHeroTailPreviewEntry)
				{
					HeroEntryPtr = &Snap.HeroTailPreviewEntry;
				}
				else
				{
					for (const FTrafficUpcomingVehicleEntry& Up : Snap.UpcomingVehicles)
					{
						if (Up.bIsPlayerHeroVehicle)
						{
							HeroEntryPtr = &Up;
							break;
						}
					}
				}
				if (HeroEntryPtr)
				{
					FSlotBuildItem HeroTailItem = MakeQueueItemFromUpcoming(*HeroEntryPtr, false);
					bHeroInDisplayedItems = true;
					DockQueueItems.Add(MoveTemp(HeroTailItem));
				}
			}
		}

		if (RoadPreplacedItems.IsEmpty() && DockQueueItems.IsEmpty())
		{
			continue;
		}

		const FTransform BaseTransform = ComputeDockBaseTransform(Snap, DockGapCm);
		const int32 NumEntryCols = FMath::Max(1, Snap.EntryLaneAnchors.Num());

		// 计算每条入口车道在半幅发车台局部坐标下的精确横向偏移 LaneLocalY
		TArray<float> LaneLocalYByCol;
		LaneLocalYByCol.SetNum(NumEntryCols);
		const FVector EntryHalfAnchor = (!Snap.EntryLaneAnchors.IsEmpty() || !Snap.EntryHalfAnchorLocation.IsNearlyZero())
			? Snap.EntryHalfAnchorLocation
			: Snap.AnchorLocation;
		const FVector SafeRight = Snap.CrossSectionRight.IsNearlyZero() ? FVector::RightVector : Snap.CrossSectionRight.GetSafeNormal2D();

		if (!Snap.EntryLaneAnchors.IsEmpty())
		{
			for (int32 c = 0; c < NumEntryCols; ++c)
			{
				LaneLocalYByCol[c] = static_cast<float>(FVector::DotProduct(Snap.EntryLaneAnchors[c].StartPosition - EntryHalfAnchor, SafeRight));
			}
		}
		else
		{
			for (int32 c = 0; c < NumEntryCols; ++c)
			{
				LaneLocalYByCol[c] = (static_cast<float>(c) - 0.5f * static_cast<float>(NumEntryCols - 1)) * LatStepCm;
			}
		}

		// 若启用外缘台，按每辆车真实长度累加排布（彻底杜绝大巴与小车混排穿模！）
		TArray<float> NextRearXByCol;
		NextRearXByCol.Init(-80.0f, NumEntryCols);
		TArray<FTransform> DockItemLocalTransforms;
		DockItemLocalTransforms.Reserve(DockQueueItems.Num());
		float MaxDepthAcrossColsCm = 0.0f;
		constexpr float DockInterVehicleGapCm = 200.0f;

		for (const FSlotBuildItem& DockItem : DockQueueItems)
		{
			const int32 ColIdx = FMath::Clamp(DockItem.AssignedColumnIndex, 0, NumEntryCols - 1);
			FTrafficVehiclePreviewMeshDesc ItemMeshDesc;
			float ScaledLenCm = 480.0f * VehicleScale;
			if (SimSub && SimSub->GetVehiclePreviewMeshDesc(DockItem.VehicleTypeIndex, ItemMeshDesc))
			{
				ScaledLenCm = FMath::Max(280.0f, ItemMeshDesc.VehicleLengthCm) * VehicleScale;
			}
			const float HalfScaledLenCm = ScaledLenCm * 0.5f;
			const float CenterLocalX = NextRearXByCol[ColIdx] - HalfScaledLenCm;
			NextRearXByCol[ColIdx] = CenterLocalX - HalfScaledLenCm - DockInterVehicleGapCm;
			MaxDepthAcrossColsCm = FMath::Max(MaxDepthAcrossColsCm, FMath::Abs(CenterLocalX - HalfScaledLenCm) + 120.0f);

			DockItemLocalTransforms.Add(FTransform(
				FQuat::Identity,
				FVector(CenterLocalX, LaneLocalYByCol[ColIdx], 2.0f),
				FVector(VehicleScale)));
		}

		const float HalfWidthBase = (Snap.EntryHalfWidthCm > 100.0f)
			? Snap.EntryHalfWidthCm
			: (static_cast<float>(NumEntryCols) * LatStepCm);
		const float DockWidthCm = HalfWidthBase + 60.0f;
		const float DockDepthCm = (!DockQueueItems.IsEmpty())
			? FMath::Max(LongStepCm + 180.0f, MaxDepthAcrossColsCm)
			: 0.0f;

		FBuiltGateDockRecord Record;
		Record.GateIndex = Snap.GateIndex;
		Record.BaseTransform = BaseTransform;
		Record.DockWidthCm = DockWidthCm;
		Record.DockDepthCm = DockDepthCm;
		Record.LastDispatchedCount = Snap.DispatchedCount;
		Record.LastSnapshot = Snap;

		// 1. 仅当存在外缘排队车辆时生成「进口道半幅」托台底座与导引边条（出口道外侧完全干净！）
		if (!DockQueueItems.IsEmpty())
		{
			if (IsValid(DockDeckISM))
			{
				const FTransform DeckLocal(
					FQuat::Identity,
					FVector(-DockDepthCm * 0.5f, 0.0, -DeckThickCm * 0.5f),
					FVector(DockDepthCm / 100.0f, DockWidthCm / 100.0f, DeckThickCm / 100.0f));
				Record.DeckInstanceIndex = DockDeckISM->AddInstance(DeckLocal * BaseTransform, true);
				DockDeckISM->SetCustomDataValue(Record.DeckInstanceIndex, 0, 0.094f, false);
				DockDeckISM->SetCustomDataValue(Record.DeckInstanceIndex, 1, 0.125f, false);
				DockDeckISM->SetCustomDataValue(Record.DeckInstanceIndex, 2, 0.165f, false);
				DockDeckISM->SetCustomDataValue(Record.DeckInstanceIndex, 3, 0.72f, true);
			}

			if (IsValid(DockRimLEDISM))
			{
				const FTransform RimLocal(
					FQuat::Identity,
					FVector(-12.0, 0.0, 2.0),
					FVector(0.24, DockWidthCm / 100.0f, 0.08));
				Record.RimInstanceIndex = DockRimLEDISM->AddInstance(RimLocal * BaseTransform, true);
				const FLinearColor RimColor = Snap.bHeadDelayedByCongestion
					? FLinearColor(0.92f, 0.26f, 0.30f, 1.0f)
					: (Snap.bOwnsHeroVehicle && Snap.HeroQueuePositionInGate != INDEX_NONE
						? FLinearColor(0.96f, 0.65f, 0.14f, 1.0f)
						: Snap.AccentColor);
				DockRimLEDISM->SetCustomDataValue(Record.RimInstanceIndex, 0, RimColor.R, false);
				DockRimLEDISM->SetCustomDataValue(Record.RimInstanceIndex, 1, RimColor.G, false);
				DockRimLEDISM->SetCustomDataValue(Record.RimInstanceIndex, 2, RimColor.B, false);
				DockRimLEDISM->SetCustomDataValue(Record.RimInstanceIndex, 3, 1.0f, true);
			}
		}

		// 2. 合并放置「红框真实路面先头部队 (1:1)」与「外缘半幅发车台车道对齐队列」
		bool bHeroPlacedInVisibleSlot = false;
		const int32 TotalSlots = RoadPreplacedItems.Num() + DockQueueItems.Num();
		Record.VehicleSlots.Reserve(TotalSlots);

		auto EmitVisualSlot = [&](const FSlotBuildItem& Item, const FTransform& TargetWorldTM, const int32 UnifiedSlotIdx, const float HitScale)
		{
			FBuiltVehicleVisualSlot VisualSlot;
			VisualSlot.VehicleTypeIndex = Item.VehicleTypeIndex;
			VisualSlot.TargetWorldTransform = TargetWorldTM;
			VisualSlot.PrevWorldTransform = TargetWorldTM;

			if (!Item.bOnFixedTrunkRoad && bAnimateAdvance && Item.VehicleRunId != INDEX_NONE)
			{
				if (const FTransform* PrevTM = PrevTransformByRunId.Find(Item.VehicleRunId))
				{
					if (!PrevTM->GetLocation().Equals(TargetWorldTM.GetLocation(), 2.0))
					{
						VisualSlot.PrevWorldTransform = *PrevTM;
						bAnyAdvanceAnimNeeded = true;
					}
				}
				else
				{
					FTransform SpawnFromTail = TargetWorldTM;
					SpawnFromTail.AddToTranslation(-Snap.InwardDirection.GetSafeNormal2D() * 240.0);
					VisualSlot.PrevWorldTransform = SpawnFromTail;
					bAnyAdvanceAnimNeeded = true;
				}
			}

			VisualSlot.HitIdentity.GateIndex = Snap.GateIndex;
			VisualSlot.HitIdentity.SlotIndex = UnifiedSlotIdx;
			VisualSlot.HitIdentity.VehicleTypeIndex = Item.VehicleTypeIndex;
			VisualSlot.HitIdentity.VehicleRunId = Item.VehicleRunId;
			VisualSlot.HitIdentity.bIsHeroSlot = Item.bIsHero;
			VisualSlot.HitIdentity.RouteStatus = Item.RouteStatus;
			VisualSlot.HitIdentity.TitleText = Item.TitleText;
			VisualSlot.HitIdentity.TooltipText = Item.TooltipText;
			VisualSlot.HitIdentity.SlotWorldLocation = TargetWorldTM.GetLocation();

			FTrafficVehiclePreviewMeshDesc MeshDesc;
			if (SimSub)
			{
				SimSub->GetVehiclePreviewMeshDesc(Item.VehicleTypeIndex, MeshDesc);
			}
			AddVehicleSlotInstances(MeshDesc, VisualSlot.PrevWorldTransform, Item.PaintRandomFraction, VisualSlot);

			if (Item.bIsHero)
			{
				bHeroPlacedInVisibleSlot = true;
				bHasHeroSlotTransform = true;
				HeroSlotWorldTransform = TargetWorldTM;
				if (IsValid(HeroHaloISM))
				{
					const FTransform HaloLocal(FQuat::Identity, FVector(0.0, 0.0, 4.0), FVector(5.4, 2.8, 0.04));
					const int32 HaloIdx = HeroHaloISM->AddInstance(HaloLocal * TargetWorldTM, true);
					const bool bHeroWarn = (Item.RouteStatus != EPreplacedVehicleRouteStatus::OnRoute);
					HeroHaloISM->SetCustomDataValue(HaloIdx, 0, bHeroWarn ? 0.94f : 0.96f, false);
					HeroHaloISM->SetCustomDataValue(HaloIdx, 1, bHeroWarn ? 0.22f : 0.65f, false);
					HeroHaloISM->SetCustomDataValue(HaloIdx, 2, bHeroWarn ? 0.26f : 0.14f, false);
					HeroHaloISM->SetCustomDataValue(HaloIdx, 3, 0.95f, true);
				}
			}

			if (IsValid(TargetDotISM) && !Item.TargetDotColors.IsEmpty())
			{
				const int32 NumDots = FMath::Min(3, Item.TargetDotColors.Num());
				const bool bIsWarnDot = (Item.RouteStatus != EPreplacedVehicleRouteStatus::OnRoute);
				const float ForwardOffsetCm = Item.bIsHero
					? FMath::Max(MeshDesc.VehicleLengthCm * 0.5f + 85.0f, 315.0f)
					: (MeshDesc.VehicleLengthCm * 0.5f + 45.0f);
				const FVector DotScale = bIsWarnDot ? FVector(0.85, 0.85, 0.12) : FVector(0.55, 0.55, 0.06);
				for (int32 DotIdx = 0; DotIdx < NumDots; ++DotIdx)
				{
					const float DotY = (static_cast<float>(DotIdx) - 0.5f * static_cast<float>(NumDots - 1)) * 75.0f;
					const FTransform DotLocal(FQuat::Identity, FVector(ForwardOffsetCm, DotY, 7.5f), DotScale);
					const int32 DotInstIdx = TargetDotISM->AddInstance(DotLocal * TargetWorldTM, true);
					const FLinearColor& DotColor = Item.TargetDotColors[DotIdx];
					TargetDotISM->SetCustomDataValue(DotInstIdx, 0, DotColor.R, false);
					TargetDotISM->SetCustomDataValue(DotInstIdx, 1, DotColor.G, false);
					TargetDotISM->SetCustomDataValue(DotInstIdx, 2, DotColor.B, false);
					TargetDotISM->SetCustomDataValue(DotInstIdx, 3, 1.0f, true);
				}
			}

			UBoxComponent* HitBox = NewObject<UBoxComponent>(this);
			HitBox->SetupAttachment(DockRoot);
			HitBox->SetBoxExtent(FVector(MeshDesc.VehicleLengthCm * 0.52f * HitScale, MeshDesc.VehicleWidthCm * 0.62f * HitScale, 90.0f));
			HitBox->SetWorldLocationAndRotation(TargetWorldTM.GetLocation() + FVector(0.0, 0.0, 80.0), TargetWorldTM.GetRotation());
			HitBox->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			HitBox->SetCollisionResponseToAllChannels(ECR_Ignore);
			HitBox->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
			HitBox->SetGenerateOverlapEvents(false);
			HitBox->OnBeginCursorOver.AddDynamic(this, &ATrafficStagingDockActor::HandleHitBoxBeginCursorOver);
			HitBox->OnEndCursorOver.AddDynamic(this, &ATrafficStagingDockActor::HandleHitBoxEndCursorOver);
			HitBox->OnClicked.AddDynamic(this, &ATrafficStagingDockActor::HandleHitBoxClicked);
			HitBox->RegisterComponent();
			ActiveHitBoxes.Add(HitBox);
			HitComponentToIdentity.Add(HitBox, VisualSlot.HitIdentity);

			Record.VehicleSlots.Add(MoveTemp(VisualSlot));
		};

		int32 UnifiedIdx = 0;
		for (const FSlotBuildItem& RoadItem : RoadPreplacedItems)
		{
			EmitVisualSlot(RoadItem, RoadItem.ExplicitWorldTransform, UnifiedIdx++, 1.0f);
		}
		for (int32 d = 0; d < DockQueueItems.Num(); ++d)
		{
			EmitVisualSlot(DockQueueItems[d], DockItemLocalTransforms[d] * BaseTransform, UnifiedIdx++, VehicleScale);
		}

		// 若本口拥有主角车但仍未出现在可见槽位，回传台尾位置防丢失焦点
		const bool bHeroOutOfWindow = Snap.bOwnsHeroVehicle
			&& Snap.HeroQueuePositionInGate != INDEX_NONE
			&& !bHeroPlacedInVisibleSlot;
		if (bHeroOutOfWindow)
		{
			bHasHeroSlotTransform = true;
			const FTransform TailAnchorLocal(FQuat::Identity, FVector(-FMath::Max(400.0f, DockDepthCm * 0.85f), 0.0, 20.0));
			HeroSlotWorldTransform = TailAnchorLocal * BaseTransform;
		}

		// 3. 屏幕空间入口路牌角标（无悬空台时紧贴街区边缘外侧高处，与车顶主角标牌错开不压字）
		UWidgetComponent* BadgeComp = NewObject<UWidgetComponent>(this);
		BadgeComp->SetupAttachment(DockRoot);
		BadgeComp->SetWidgetSpace(EWidgetSpace::Screen);
		BadgeComp->SetDrawAtDesiredSize(true);
		BadgeComp->SetPivot(FVector2D(0.5f, 1.0f));
		BadgeComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		BadgeComp->SetGenerateOverlapEvents(false);
		BadgeComp->SetWidgetClass(BadgeClass);
		const float BadgeOutwardCm = bShowExteriorPlatform
			? FMath::Max(320.0f, DockGapCm + DockDepthCm + 80.0f)
			: 240.0f;
		const FTransform BadgeLocal(FQuat::Identity, FVector(-BadgeOutwardCm, 0.0, 380.0));
		BadgeComp->SetWorldLocation((BadgeLocal * BaseTransform).GetLocation());
		BadgeComp->RegisterComponent();
		BadgeComp->InitWidget();
		if (UTrafficStagingGateBadgeWidget* BadgeWidget = Cast<UTrafficStagingGateBadgeWidget>(BadgeComp->GetUserWidgetObject()))
		{
			BadgeWidget->UpdateGateSummary(Snap, bHeroOutOfWindow);
		}
		ActiveBadgeWidgets.Add(BadgeComp);
		Record.BadgeWidgetComp = BadgeComp;

		const int32 NewDockIdx = BuiltDocks.Add(MoveTemp(Record));
		GateIndexToBuiltDockIndex.Add(Snap.GateIndex, NewDockIdx);
	}

	if (bHasHeroSlotTransform && SimSub)
	{
		SimSub->NotifyHeroStagingSlotTransform(HeroSlotWorldTransform);
	}

	if (bAnyAdvanceAnimNeeded)
	{
		bIsAdvancingSlots = true;
		AdvanceAnimElapsed = 0.0f;
		AdvanceAnimDuration = StyleDataAsset ? StyleDataAsset->QueueAdvanceAnimDurationSec : 0.25f;
		SetActorTickEnabled(true);
	}

	if (bShowODFlowRibbons)
	{
		RedrawODFlowRibbons();
	}
}

void ATrafficStagingDockActor::SetEditingDisplayMode(const EStagingDockDisplayMode NewMode)
{
	if (EditingDisplayMode != NewMode)
	{
		EditingDisplayMode = NewMode;
		if (!bSimulationRunning)
		{
			RebuildAllDocksFromSubsystem();
		}
	}
}

void ATrafficStagingDockActor::SetODFlowRibbonsVisible(const bool bVisible, const int32 FocusGateIndex)
{
	bShowODFlowRibbons = bVisible;
	ODFlowFocusGateIndex = FocusGateIndex;
	RedrawODFlowRibbons();
}

bool ATrafficStagingDockActor::GetHeroStagingWorldTransform(FTransform& OutTransform) const
{
	if (bHasHeroSlotTransform)
	{
		OutTransform = HeroSlotWorldTransform;
		return true;
	}
	return false;
}

void ATrafficStagingDockActor::RedrawODFlowRibbons()
{
	if (!IsValid(ODFlowLineBatcher))
	{
		return;
	}
	ODFlowLineBatcher->Flush();
	if (!bShowODFlowRibbons)
	{
		return;
	}

	constexpr int32 ArcSegments = 16;
	constexpr float BaseHeightCm = 320.0f;
	constexpr float PeakExtraHeightCm = 420.0f;

	for (const FBuiltGateDockRecord& Dock : BuiltDocks)
	{
		if (ODFlowFocusGateIndex != INDEX_NONE && Dock.GateIndex != ODFlowFocusGateIndex)
		{
			continue;
		}

		const FVector StartPos = Dock.LastSnapshot.AnchorLocation + FVector(0.0, 0.0, BaseHeightCm);
		for (const FTrafficGateTargetDemandSummary& Target : Dock.LastSnapshot.TargetSummaries)
		{
			if (Target.RemainingCount <= 0 && bSimulationRunning)
			{
				continue;
			}
			const FVector EndPos = Target.TargetAnchorLocation + FVector(0.0, 0.0, BaseHeightCm);
			if (StartPos.Equals(EndPos, 50.0))
			{
				continue;
			}

			const FVector MidControl = (StartPos + EndPos) * 0.5f + FVector(0.0, 0.0, PeakExtraHeightCm);
			const float LineThickness = FMath::Clamp(4.0f + static_cast<float>(Target.TotalCount) * 0.45f, 4.0f, 16.0f);
			const FLinearColor LineColor = Target.bReachableInCurrentDraft
				? Target.AccentColor
				: FLinearColor(0.92f, 0.26f, 0.30f, 1.0f);

			FVector PrevPt = StartPos;
			for (int32 s = 1; s <= ArcSegments; ++s)
			{
				const float T = static_cast<float>(s) / static_cast<float>(ArcSegments);
				const float InvT = 1.0f - T;
				const FVector CurrPt = (InvT * InvT) * StartPos + (2.0f * InvT * T) * MidControl + (T * T) * EndPos;
				ODFlowLineBatcher->DrawLine(PrevPt, CurrPt, LineColor, SDPG_World, LineThickness, -1.0f);
				if (Target.bContainsHeroTarget)
				{
					// 主角路线额外叠加一条抬高 45cm 的暖琥珀金标线
					ODFlowLineBatcher->DrawLine(
						PrevPt + FVector(0.0, 0.0, 45.0),
						CurrPt + FVector(0.0, 0.0, 45.0),
						FLinearColor(0.96f, 0.65f, 0.14f, 1.0f),
						SDPG_World,
						6.0f,
						-1.0f);
				}
				PrevPt = CurrPt;
			}
		}
	}
}

void ATrafficStagingDockActor::ApplyDockVisibilityAlpha(const float Alpha, const float OutwardSlideOffsetCm)
{
	for (const FBuiltGateDockRecord& Dock : BuiltDocks)
	{
		const FVector Outward = -Dock.LastSnapshot.InwardDirection.GetSafeNormal2D();
		const FVector SlideDelta = Outward * OutwardSlideOffsetCm;

		if (IsValid(DockDeckISM) && Dock.DeckInstanceIndex != INDEX_NONE)
		{
			const float DeckThickCm = StyleDataAsset ? StyleDataAsset->DockThicknessCm : 18.0f;
			const FTransform DeckLocal(
				FQuat::Identity,
				FVector(-Dock.DockDepthCm * 0.5f, 0.0, -DeckThickCm * 0.5f),
				FVector(Dock.DockDepthCm / 100.0f, Dock.DockWidthCm / 100.0f, DeckThickCm / 100.0f));
			FTransform DeckWorld = DeckLocal * Dock.BaseTransform;
			DeckWorld.AddToTranslation(SlideDelta);
			DockDeckISM->UpdateInstanceTransform(Dock.DeckInstanceIndex, DeckWorld, true, true, true);
			DockDeckISM->SetCustomDataValue(Dock.DeckInstanceIndex, 3, 0.72f * Alpha, true);
		}

		for (const FBuiltVehicleVisualSlot& Slot : Dock.VehicleSlots)
		{
			FTransform SlidTM = Slot.TargetWorldTransform;
			SlidTM.AddToTranslation(SlideDelta);
			SlidTM.SetScale3D(SlidTM.GetScale3D() * FMath::Max(0.01f, Alpha));
			UpdateVehicleSlotWorldTransform(Slot, SlidTM);
		}
	}
}

void ATrafficStagingDockActor::HandleDispatchScheduleChanged()
{
	bIsFadingOut = false;
	bIsAdvancingSlots = false;
	SetActorTickEnabled(false);
	RebuildAllDocksFromSubsystem();
}

void ATrafficStagingDockActor::HandleGateDispatchQueueUpdated(const FTrafficGateDispatchQueueSnapshot& GateSnapshot)
{
	UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get();
	if (!SimSub || CVarTrafficStagingDockEnable.GetValueOnGameThread() == 0)
	{
		return;
	}

	const bool bShowExteriorPlatform = (CVarTrafficStagingShowExteriorPlatform.GetValueOnGameThread() != 0);
	const EStagingDockRuntimeMode RuntimeMode = SimSub->GetEffectiveStagingDockRuntimeMode();
	if (bSimulationRunning && (!bShowExteriorPlatform || RuntimeMode == EStagingDockRuntimeMode::FadeOutOnRun))
	{
		return;
	}

	// 判断是发车游标推进（需要 3D 槽位平滑递补）还是纯倒计时刷新（只更新屏幕角标零 ISM 重建开销）
	bool bNeedsStructuralRebuild = false;
	if (const int32* BuiltIdx = GateIndexToBuiltDockIndex.Find(GateSnapshot.GateIndex))
	{
		FBuiltGateDockRecord& Record = BuiltDocks[*BuiltIdx];
		if (Record.LastDispatchedCount != GateSnapshot.DispatchedCount
			|| Record.LastSnapshot.bHeadDelayedByCongestion != GateSnapshot.bHeadDelayedByCongestion)
		{
			bNeedsStructuralRebuild = true;
		}
		else
		{
			Record.LastSnapshot = GateSnapshot;
			if (UWidgetComponent* BadgeComp = Record.BadgeWidgetComp.Get())
			{
				if (UTrafficStagingGateBadgeWidget* Badge = Cast<UTrafficStagingGateBadgeWidget>(BadgeComp->GetUserWidgetObject()))
				{
					// 当主角已通过红框或发车台尾显逻辑在台面上可见时，角标固定显示“我的车在此”
					const bool bHeroVisuallyShown = Record.VehicleSlots.ContainsByPredicate(
						[](const FBuiltVehicleVisualSlot& Slot) { return Slot.HitIdentity.bIsHeroSlot; });
					const bool bHeroFar = GateSnapshot.bOwnsHeroVehicle
						&& GateSnapshot.HeroQueuePositionInGate != INDEX_NONE
						&& !bHeroVisuallyShown;
					Badge->UpdateGateSummary(GateSnapshot, bHeroFar);
				}
			}
			return;
		}
	}
	else if (GateSnapshot.RemainingCount > 0)
	{
		bNeedsStructuralRebuild = true;
	}

	if (bNeedsStructuralRebuild)
	{
		TArray<FTrafficGateDispatchQueueSnapshot> AllSnapshots;
		SimSub->GetStagingDockSnapshots(AllSnapshots, FMath::Max(12, SimSub->GetEffectiveMaxVisibleStagingSlotsPerGate()));
		RebuildFromSnapshots(AllSnapshots, bSimulationRunning);
	}
}

void ATrafficStagingDockActor::HandleManagedSimulationStateChanged(const bool bIsRunning)
{
	bSimulationRunning = bIsRunning;
	UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get();
	const bool bShowExteriorPlatform = (CVarTrafficStagingShowExteriorPlatform.GetValueOnGameThread() != 0);
	const EStagingDockRuntimeMode RuntimeMode = SimSub
		? SimSub->GetEffectiveStagingDockRuntimeMode()
		: EStagingDockRuntimeMode::LiveDispatchQueue;

	// 默认无外挂发车台纯实景模式：t=0 路面预置车原地交棒给 Mass 实车，立刻无闪烁清掉静态预览车
	if (bIsRunning && !bShowExteriorPlatform)
	{
		SetODFlowRibbonsVisible(false, INDEX_NONE);
		bIsFadingOut = false;
		bIsAdvancingSlots = false;
		SetActorTickEnabled(false);
		ClearBuiltVisuals();
		SetActorHiddenInGame(true);
		return;
	}

	if (bIsRunning && RuntimeMode == EStagingDockRuntimeMode::FadeOutOnRun)
	{
		SetODFlowRibbonsVisible(false, INDEX_NONE);
		bIsFadingOut = true;
		FadeAnimElapsed = 0.0f;
		FadeAnimDuration = StyleDataAsset ? StyleDataAsset->FadeOutAnimDurationSec : 0.40f;
		SetActorTickEnabled(true);
		return;
	}

	bIsFadingOut = false;
	RebuildAllDocksFromSubsystem();
}

void ATrafficStagingDockActor::HandleHitBoxBeginCursorOver(UPrimitiveComponent* TouchedComponent)
{
	const FStagingSlotHitIdentity* Identity = HitComponentToIdentity.Find(TouchedComponent);
	if (!Identity || !Identity->IsValid())
	{
		return;
	}

	CurrentHoveredSlot = *Identity;
	const float LiftCm = StyleDataAsset ? StyleDataAsset->HoverLiftHeightCm : 18.0f;
	if (const int32* DockIdx = GateIndexToBuiltDockIndex.Find(Identity->GateIndex))
	{
		const FBuiltGateDockRecord& Dock = BuiltDocks[*DockIdx];
		if (Dock.VehicleSlots.IsValidIndex(Identity->SlotIndex))
		{
			FTransform LiftedTM = Dock.VehicleSlots[Identity->SlotIndex].TargetWorldTransform;
			LiftedTM.AddToTranslation(FVector(0.0, 0.0, LiftCm));
			UpdateVehicleSlotWorldTransform(Dock.VehicleSlots[Identity->SlotIndex], LiftedTM);
		}
	}

	SetODFlowRibbonsVisible(true, Identity->GateIndex);
	OnStagingSlotHoverChanged.Broadcast(true, *Identity);
}

void ATrafficStagingDockActor::HandleHitBoxEndCursorOver(UPrimitiveComponent* TouchedComponent)
{
	const FStagingSlotHitIdentity* Identity = HitComponentToIdentity.Find(TouchedComponent);
	if (!Identity || !Identity->IsValid())
	{
		return;
	}

	if (const int32* DockIdx = GateIndexToBuiltDockIndex.Find(Identity->GateIndex))
	{
		const FBuiltGateDockRecord& Dock = BuiltDocks[*DockIdx];
		if (Dock.VehicleSlots.IsValidIndex(Identity->SlotIndex))
		{
			UpdateVehicleSlotWorldTransform(Dock.VehicleSlots[Identity->SlotIndex], Dock.VehicleSlots[Identity->SlotIndex].TargetWorldTransform);
		}
	}

	SetODFlowRibbonsVisible(false, INDEX_NONE);
	OnStagingSlotHoverChanged.Broadcast(false, *Identity);
	CurrentHoveredSlot = FStagingSlotHitIdentity();
}

void ATrafficStagingDockActor::HandleHitBoxClicked(UPrimitiveComponent* TouchedComponent, const FKey ButtonPressed)
{
	const FStagingSlotHitIdentity* Identity = HitComponentToIdentity.Find(TouchedComponent);
	if (Identity && Identity->IsValid())
	{
		OnStagingDockClicked.Broadcast(Identity->GateIndex);
	}
}
