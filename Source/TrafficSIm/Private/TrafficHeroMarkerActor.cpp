// Copyright Epic Games, Inc. All Rights Reserved.

#include "TrafficHeroMarkerActor.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TrafficSimSubsystem.h"
#include "TrafficStagingDockStyleDataAsset.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarTrafficHeroTrackerEnable3DMarker(
		TEXT("TrafficSim.HeroTracker.Enable3DMarker"),
		1,
		TEXT("是否启用主角通勤车 3D 场景追踪光环与悬浮标牌 (1=启用, 0=关闭)"),
		ECVF_Default);

	const FLinearColor HeroColor_Waiting(0.96f, 0.65f, 0.14f, 0.90f);      // 暖琥珀黄
	const FLinearColor HeroColor_Active(1.00f, 0.78f, 0.18f, 0.95f);       // 亮金琥珀
	const FLinearColor HeroColor_SignalWait(0.95f, 0.48f, 0.12f, 0.92f);   // 等灯警示橙
	const FLinearColor HeroColor_FinalSprint(0.18f, 0.88f, 0.48f, 0.95f);  // 冲刺通行绿
	const FLinearColor HeroColor_Alert(0.88f, 0.24f, 0.30f, 1.00f);        // 碰撞/断路/死锁告警红
}

TSharedRef<SWidget> UTrafficHeroWorldBadgeWidget::RebuildWidget()
{
	if (WidgetTree && WidgetTree->RootWidget == nullptr)
	{
		UBorder* RootBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("HeroBadgeRoot"));
		RootBorder->SetBrushColor(FLinearColor(0.094f, 0.125f, 0.165f, 0.92f)); // 方案 A 深炭灰 #18202A
		RootBorder->SetPadding(FMargin(8.0f, 4.0f));

		UVerticalBox* VBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("HeroBadgeVBox"));
		RootBorder->SetContent(VBox);

		UTextBlock* TagText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("HeroBadgeTag"));
		TagText->SetText(NSLOCTEXT("TrafficSim", "HeroTagDefault", "HERO · 我"));
		TagText->SetColorAndOpacity(FSlateColor(FLinearColor(0.96f, 0.65f, 0.14f, 1.0f)));
		{
			FSlateFontInfo FontInfo = TagText->GetFont();
			FontInfo.Size = 12;
			TagText->SetFont(FontInfo);
		}
		VBox->AddChildToVerticalBox(TagText);
		BadgeTagText = TagText;

		UTextBlock* SubText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("HeroBadgeSub"));
		SubText->SetText(FText::GetEmpty());
		SubText->SetColorAndOpacity(FSlateColor(FLinearColor(0.96f, 0.97f, 0.99f, 1.0f)));
		{
			FSlateFontInfo FontInfo = SubText->GetFont();
			FontInfo.Size = 10;
			SubText->SetFont(FontInfo);
		}
		VBox->AddChildToVerticalBox(SubText);
		StatusSubText = SubText;

		WidgetTree->RootWidget = RootBorder;
	}
	return Super::RebuildWidget();
}

void UTrafficHeroWorldBadgeWidget::UpdateFromHeroSnapshot(const FHeroVehicleTrackingSnapshot& Snapshot)
{
	if (!BadgeTagText.IsValid() || !StatusSubText.IsValid())
	{
		return;
	}

	FLinearColor TagColor = HeroColor_Waiting;
	FText TagStr = NSLOCTEXT("TrafficSim", "HeroTagMe", "★ 我");

	switch (Snapshot.LocationState)
	{
	case EHeroVehicleLocationState::WaitingOnStagingDock:
		if (Snapshot.bWillDetourInCurrentDraft)
		{
			TagStr = NSLOCTEXT("TrafficSim", "HeroTagWillDetour", "⚠ 我 · 当前车道将偏航!");
			TagColor = HeroColor_Alert;
		}
		else
		{
			TagStr = NSLOCTEXT("TrafficSim", "HeroTagRoadTail", "★ 我 · 队尾待发");
			TagColor = HeroColor_Waiting;
		}
		break;
	case EHeroVehicleLocationState::DelayedAtBlockedGate:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagBlocked", "⚠ 我 · 堵在发车口");
		TagColor = HeroColor_Alert;
		break;
	case EHeroVehicleLocationState::ActiveOnRoadNetwork:
		if (Snapshot.bOnFinalApproachToTarget)
		{
			TagStr = NSLOCTEXT("TrafficSim", "HeroTagSprint", "★ 我 · 冲刺中!");
			TagColor = HeroColor_FinalSprint;
		}
		else if (Snapshot.bWaitingForSignal)
		{
			TagStr = NSLOCTEXT("TrafficSim", "HeroTagWaitLight", "★ 我 · 等红灯");
			TagColor = HeroColor_SignalWait;
		}
		else
		{
			TagStr = NSLOCTEXT("TrafficSim", "HeroTagDriving", "★ 我");
			TagColor = HeroColor_Active;
		}
		break;
	case EHeroVehicleLocationState::ArrivedAtTarget:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagArrived", "✓ 已打卡!");
		TagColor = HeroColor_FinalSprint;
		break;
	case EHeroVehicleLocationState::DetouredWrongExit:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagDetoured", "✕ 偏离公司出口");
		TagColor = HeroColor_Alert;
		break;
	case EHeroVehicleLocationState::BrokenRoute:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagBroken", "✕ 断路受阻");
		TagColor = HeroColor_Alert;
		break;
	case EHeroVehicleLocationState::Deadlocked:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagDeadlock", "✕ 死锁滞留");
		TagColor = HeroColor_Alert;
		break;
	case EHeroVehicleLocationState::Crashed:
		TagStr = NSLOCTEXT("TrafficSim", "HeroTagCrash", "✕ 发生碰撞");
		TagColor = HeroColor_Alert;
		break;
	default:
		break;
	}

	BadgeTagText->SetText(TagStr);
	BadgeTagText->SetColorAndOpacity(FSlateColor(TagColor));
	StatusSubText->SetText(Snapshot.LocationBriefText);
	StatusSubText->SetVisibility(Snapshot.LocationBriefText.IsEmpty() ? ESlateVisibility::Collapsed : ESlateVisibility::SelfHitTestInvisible);
}

ATrafficHeroMarkerActor::ATrafficHeroMarkerActor()
{
	PrimaryActorTick.bCanEverTick = false;

	MarkerRoot = CreateDefaultSubobject<USceneComponent>(TEXT("MarkerRoot"));
	SetRootComponent(MarkerRoot);

	GroundHaloMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("GroundHaloMesh"));
	GroundHaloMesh->SetupAttachment(MarkerRoot);
	GroundHaloMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	GroundHaloMesh->SetGenerateOverlapEvents(false);
	GroundHaloMesh->SetCastShadow(false);
	GroundHaloMesh->SetRelativeLocation(FVector(0.0, 0.0, 4.0));
	GroundHaloMesh->SetRelativeScale3D(FVector(5.2, 2.8, 0.04));

	HeroBadgeWidgetComp = CreateDefaultSubobject<UWidgetComponent>(TEXT("HeroBadgeWidgetComp"));
	HeroBadgeWidgetComp->SetupAttachment(MarkerRoot);
	HeroBadgeWidgetComp->SetWidgetSpace(EWidgetSpace::Screen);
	HeroBadgeWidgetComp->SetDrawAtDesiredSize(true);
	HeroBadgeWidgetComp->SetPivot(FVector2D(0.5f, 1.0f));
	HeroBadgeWidgetComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	HeroBadgeWidgetComp->SetGenerateOverlapEvents(false);
	HeroBadgeWidgetComp->SetRelativeLocation(FVector(0.0, 0.0, 175.0));
}

void ATrafficHeroMarkerActor::BeginPlay()
{
	Super::BeginPlay();

	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<ATrafficHeroMarkerActor> It(World); It; ++It)
		{
			ATrafficHeroMarkerActor* Other = *It;
			if (Other != this && IsValid(Other) && !Other->IsActorBeingDestroyed() && Other->bBound)
			{
				UE_LOG(LogTrafficSim, Warning,
					TEXT("ATrafficHeroMarkerActor: 检测到重复实例 %s（已有活跃实例 %s），已自动停用以防光环重叠。"),
					*GetName(), *Other->GetName());
				SetActorHiddenInGame(true);
				return;
			}
		}
	}

	EnsureVisualSetup();
	BindSubsystem();

	if (UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get())
	{
		ApplyHeroTrackingSnapshot(SimSub->GetHeroTrackingSnapshot());
	}
	else
	{
		SetActorHiddenInGame(true);
	}
}

void ATrafficHeroMarkerActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	UnbindSubsystem();
	Super::EndPlay(EndPlayReason);
}

void ATrafficHeroMarkerActor::EnsureVisualSetup()
{
	UStaticMesh* HaloMesh = nullptr;
	UMaterialInterface* HaloMat = nullptr;
	TSubclassOf<UUserWidget> BadgeClass = UTrafficHeroWorldBadgeWidget::StaticClass();

	if (IsValid(StyleDataAsset))
	{
		if (!StyleDataAsset->HeroHaloMesh.IsNull())
		{
			HaloMesh = StyleDataAsset->HeroHaloMesh.LoadSynchronous();
		}
		if (!StyleDataAsset->HeroHaloMaterial.IsNull())
		{
			HaloMat = StyleDataAsset->HeroHaloMaterial.LoadSynchronous();
		}
		if (!StyleDataAsset->HeroWorldBadgeWidgetClass.IsNull())
		{
			if (UClass* LoadedClass = StyleDataAsset->HeroWorldBadgeWidgetClass.LoadSynchronous())
			{
				BadgeClass = LoadedClass;
			}
		}
	}

	if (!IsValid(HaloMesh))
	{
		HaloMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	}
	if (IsValid(GroundHaloMesh) && IsValid(HaloMesh))
	{
		GroundHaloMesh->SetStaticMesh(HaloMesh);
		if (IsValid(HaloMat))
		{
			GroundHaloMesh->SetMaterial(0, HaloMat);
		}
	}

	if (IsValid(HeroBadgeWidgetComp) && HeroBadgeWidgetComp->GetWidgetClass() != BadgeClass)
	{
		HeroBadgeWidgetComp->SetWidgetClass(BadgeClass);
		HeroBadgeWidgetComp->InitWidget();
	}
}

void ATrafficHeroMarkerActor::BindSubsystem()
{
	if (bBound)
	{
		return;
	}
	if (UWorld* World = GetWorld())
	{
		if (UTrafficSimSubsystem* SimSub = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			BoundSimSubsystem = SimSub;
			SimSub->OnHeroTrackingUpdated.AddDynamic(this, &ATrafficHeroMarkerActor::HandleHeroTrackingUpdated);
			bBound = true;
		}
	}
}

void ATrafficHeroMarkerActor::UnbindSubsystem()
{
	if (!bBound)
	{
		return;
	}
	if (UTrafficSimSubsystem* SimSub = BoundSimSubsystem.Get())
	{
		SimSub->OnHeroTrackingUpdated.RemoveDynamic(this, &ATrafficHeroMarkerActor::HandleHeroTrackingUpdated);
	}
	BoundSimSubsystem.Reset();
	bBound = false;
}

void ATrafficHeroMarkerActor::HandleHeroTrackingUpdated(const FHeroVehicleTrackingSnapshot& Snapshot)
{
	ApplyHeroTrackingSnapshot(Snapshot);
}

FLinearColor ATrafficHeroMarkerActor::ResolveStateHaloColor(const FHeroVehicleTrackingSnapshot& Snapshot)
{
	switch (Snapshot.LocationState)
	{
	case EHeroVehicleLocationState::WaitingOnStagingDock:
		return Snapshot.HeroAccentColor;
	case EHeroVehicleLocationState::DelayedAtBlockedGate:
	case EHeroVehicleLocationState::BrokenRoute:
	case EHeroVehicleLocationState::Deadlocked:
	case EHeroVehicleLocationState::Crashed:
		return HeroColor_Alert;
	case EHeroVehicleLocationState::ArrivedAtTarget:
		return HeroColor_FinalSprint;
	case EHeroVehicleLocationState::ActiveOnRoadNetwork:
		if (Snapshot.bOnFinalApproachToTarget)
		{
			return HeroColor_FinalSprint;
		}
		return Snapshot.bWaitingForSignal ? HeroColor_SignalWait : HeroColor_Active;
	default:
		return HeroColor_Waiting;
	}
}

void ATrafficHeroMarkerActor::ApplyHeroTrackingSnapshot(const FHeroVehicleTrackingSnapshot& Snapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ATrafficHeroMarkerActor_ApplySnapshot);
	LastSnapshot = Snapshot;

	const bool bMarkerEnabled = CVarTrafficHeroTrackerEnable3DMarker.GetValueOnGameThread() != 0;
	const bool bShouldShow = bMarkerEnabled && Snapshot.HasValidWorldLocation();
	SetActorHiddenInGame(!bShouldShow);
	if (!bShouldShow)
	{
		return;
	}

	SetActorLocationAndRotation(Snapshot.WorldLocation, Snapshot.WorldRotation, false, nullptr, ETeleportType::TeleportPhysics);

	if (IsValid(GroundHaloMesh))
	{
		const FLinearColor HaloColor = ResolveStateHaloColor(Snapshot);
		GroundHaloMesh->SetCustomPrimitiveDataVector4(0, FVector4(HaloColor.R, HaloColor.G, HaloColor.B, HaloColor.A));
	}

	if (IsValid(HeroBadgeWidgetComp))
	{
		if (UTrafficHeroWorldBadgeWidget* Badge = Cast<UTrafficHeroWorldBadgeWidget>(HeroBadgeWidgetComp->GetUserWidgetObject()))
		{
			Badge->UpdateFromHeroSnapshot(Snapshot);
		}
	}
}

void ATrafficHeroMarkerActor::TriggerLocatePulse()
{
	if (IsValid(GroundHaloMesh))
	{
		// CPD[4] 写入当前世界时间，供可选脉冲材质播放 1.5s 寻车扩圈波纹
		if (UWorld* World = GetWorld())
		{
			GroundHaloMesh->SetCustomPrimitiveDataFloat(4, static_cast<float>(World->GetTimeSeconds()));
		}
	}
}
