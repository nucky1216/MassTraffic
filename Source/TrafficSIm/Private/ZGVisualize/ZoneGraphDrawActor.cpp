// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "Algo/Count.h"
#include "Camera/CameraActor.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/LineBatchComponent.h"
#include "Components/SceneComponent.h"
#include "Components/WidgetComponent.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"
#include "RoadTrafficEditSubsystem.h"
#include "TrafficLightSubsystem.h"
#include "TrafficSimSubsystem.h"
#include "ZGVisualize/RoadEditorSessionSubsystem.h"
#include "ZGVisualize/ZGVizClickableWidget.h"
#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZGVisualize/ZGVizOverlayWidget.h"
#include "HAL/IConsoleManager.h"
#include "RoadChannelizationSplitter.h"
#include "RoadNetworkRebuilder.h"

static TAutoConsoleVariable<int32> CVarRoadEditApproachChannelization(
	TEXT("TrafficSim.RoadEdit.ApproachChannelization"),
	-1,
	TEXT("是否启用红框固定+自动平滑过渡+蓝框局部渠化模式 (-1=跟随 Actor 配置, 0=强制关闭, 1=强制启用)"),
	ECVF_Default);
#include "Misc/PackageName.h"
#include "TimerManager.h"
#include "UObject/Class.h"
#include "UObject/ConstructorHelpers.h"
#include "ZoneGraphData.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphRenderingComponent.h"
#include "ZoneGraphSettings.h"
#include "ZoneGraphSubsystem.h"
#include "ZoneShapeUtilities.h"

namespace
{
	/** 在快照数组里按 zone 下标找形状。
	 *  烘焙时每个形状产出一个 zone，被跳过的形状（空 SlotTypes）记 ZoneIndex = INDEX_NONE。
	 *
	 *  兼容旧快照：ZoneIndex 是后加的字段，早于它烘焙的关卡里所有快照都是 INDEX_NONE。
	 *  检测到「全未填」时退回「快照下标 == zone 下标」的同序映射 —— 这在没有形状被跳过时成立，
	 *  一旦关卡里存在空 SlotTypes 的形状就会错位，所以打警告提示重新烘焙。 */
	int32 FindSnapshotIndexByZone(const TArray<FZoneShapeSnapshot>& Snapshots, const int32 ZoneIndex)
	{
		if (ZoneIndex == INDEX_NONE)
		{
			return INDEX_NONE;
		}

		bool bAnyZoneIndexSet = false;
		for (int32 i = 0; i < Snapshots.Num(); ++i)
		{
			if (Snapshots[i].ZoneIndex != INDEX_NONE)
			{
				bAnyZoneIndexSet = true;
			}
			if (Snapshots[i].ZoneIndex == ZoneIndex)
			{
				return i;
			}
		}

		if (!bAnyZoneIndexSet && Snapshots.IsValidIndex(ZoneIndex))
		{
			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: 形状快照缺少 ZoneIndex（旧版本烘焙），按同序映射退回 zone %d → 快照 %d。"
					 "建议在编辑器里重新 Build ZoneGraph 建立准确映射。"),
				ZoneIndex, ZoneIndex);
			return ZoneIndex;
		}

		return INDEX_NONE;
	}

	bool AreSnapshotsIdentical(const TArray<FZoneShapeSnapshot>& Left, const TArray<FZoneShapeSnapshot>& Right)
	{
		if (Left.Num() != Right.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Left.Num(); ++Index)
		{
			if (!FZoneShapeSnapshot::StaticStruct()->CompareScriptStruct(&Left[Index], &Right[Index], 0))
			{
				return false;
			}
		}
		return true;
	}

	const TArray<FZoneShapePoint>& GetSnapshotPoints(const FZoneShapeSnapshot& Snapshot)
	{
		return !Snapshot.Points.IsEmpty() && Snapshot.AdjustedPoints.Num() == Snapshot.Points.Num()
			? Snapshot.AdjustedPoints : Snapshot.Points;
	}

	int32 GetIncomingSlotCount(const FZoneShapeSnapshot& Snapshot, const int32 EntryId)
	{
		return Algo::CountIf(Snapshot.GetEffectiveLaneProfile(EntryId).Lanes,
			[](const FZoneLaneDesc& Lane) { return Lane.Direction == EZoneLaneDirection::Forward; });
	}

	int32 GetConnectedTurn(const FZoneGraphStorage& Storage, const FZoneLaneData& Lane, const FZoneShapeSnapshot* Snapshot)
	{
		if (Snapshot == nullptr || Snapshot->ShapeType != FZoneShapeType::Polygon || Lane.GetNumPoints() < 2
			|| !Storage.LanePoints.IsValidIndex(Lane.PointsBegin) || !Storage.LanePoints.IsValidIndex(Lane.GetLastPoint()))
		{
			return 0;
		}
		const TArray<FZoneShapePoint>& Points = GetSnapshotPoints(*Snapshot);
		if (!Points.IsValidIndex(Lane.StartEntryId) || !Points.IsValidIndex(Lane.EndEntryId))
		{
			return 0;
		}
		const FZoneShapePoint& Source = Points[Lane.StartEntryId];
		const TArray<FSlotInfor>* Slots = Snapshot->SlotTypes.IsValidIndex(Lane.StartEntryId)
			? &Snapshot->SlotTypes[Lane.StartEntryId].LaneSlots : nullptr;
		const float Threshold = Slots != nullptr && Slots->IsValidIndex(Lane.SourceSlotIndex)
			? (*Slots)[Lane.SourceSlotIndex].TurnThresholdAngle : FSlotInfor().TurnThresholdAngle;
		const FMatrix LocalToWorld = Snapshot->Transform.ToMatrixWithScale();
		return static_cast<int32>(UE::ZoneShape::Utilities::ClassifyLaneConnectionTurn(
			Storage.LanePoints[Lane.PointsBegin], Storage.LanePoints[Lane.GetLastPoint()],
			LocalToWorld.TransformVector(Source.Rotation.RotateVector(FVector::ForwardVector)),
			LocalToWorld.TransformVector(Source.Rotation.RotateVector(FVector::UpVector)),
			Threshold, Lane.StartEntryId == Lane.EndEntryId));
	}

	template <typename TWidget>
	UClass* ResolveDefaultWidgetBlueprintClass(TSubclassOf<TWidget>& ConfiguredClass, const TCHAR* PackagePath, const TCHAR* ClassPath)
	{
		if (ConfiguredClass == nullptr && FPackageName::DoesPackageExist(PackagePath))
		{
			if (UClass* LoadedClass = StaticLoadClass(TWidget::StaticClass(), nullptr, ClassPath))
			{
				ConfiguredClass = LoadedClass;
			}
		}
		return ConfiguredClass.Get();
	}

}

AZoneGraphDrawActor::AZoneGraphDrawActor()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

	static ConstructorHelpers::FClassFinder<UZGVizOverlayWidget> RoadEditorOverlayFinder(TEXT("/Game/UI/RoadEditor/WBP_RoadEditorOverlay"));
	if (RoadEditorOverlayFinder.Succeeded())
	{
		RoadEditorWidgetClass = RoadEditorOverlayFinder.Class;
	}

	static ConstructorHelpers::FClassFinder<UZGVizClickableWidget> IntersectionMarkerFinder(TEXT("/Game/UI/RoadEditor/WBP_IntersectionMarker"));
	if (IntersectionMarkerFinder.Succeeded())
	{
		MarkerWidgetClass = IntersectionMarkerFinder.Class;
	}

	static ConstructorHelpers::FClassFinder<UZGVizClickableWidget> EdgeMarkerFinder(TEXT("/Game/UI/RoadEditor/WBP_EdgeMarker"));
	if (EdgeMarkerFinder.Succeeded())
	{
		EdgeMarkerWidgetClass = EdgeMarkerFinder.Class;
	}

	static ConstructorHelpers::FClassFinder<UZGVizEdgeListWidget> EdgePanelFinder(TEXT("/Game/UI/RoadEditor/WBP_EdgePanel"));
	if (EdgePanelFinder.Succeeded())
	{
		EdgeListWidgetClass = EdgePanelFinder.Class;
	}

	static ConstructorHelpers::FClassFinder<UZGVizLaneRowWidget> LaneRowFinder(TEXT("/Game/UI/RoadEditor/WBP_LaneRow"));
	if (LaneRowFinder.Succeeded())
	{
		LaneRowWidgetClass = LaneRowFinder.Class;
	}
}

void AZoneGraphDrawActor::BeginEditDraftLocked()
{
	if (!bHasEditDraft)
	{
		EditBaseSnapshots = ZoneGraphData->GetShapeSnapshots();
		EditDraftSnapshots = EditBaseSnapshots;
		EditBaseStorage = ZoneGraphData->GetStorage();
		EditBaseBuildSettings = GetDefault<UZoneGraphSettings>()->GetBuildSettings();
		EditBaseShapeHash = ZoneGraphData->GetCombinedShapeHash();
		EditSourceData = ZoneGraphData;
		bHasEditDraft = true;
	}
	if (IsRoadEditorOpen())
	{
		bDraftRequiresCoordinator = true;
	}
}

void AZoneGraphDrawActor::RecordEditedSlot(const int32 SnapshotIndex, const int32 EntryId, const int32 SlotIndex)
{
	int32& Highest = HighestEditedSlotByEntry.FindOrAdd(TPair<int32, int32>(SnapshotIndex, EntryId));
	Highest = FMath::Max(Highest, SlotIndex);
}

void AZoneGraphDrawActor::ResetEditDraft()
{
	bPanelPreviewPending = false;
	ClearCandidatePreview();
	EditDraftSnapshots.Empty();
	EditBaseSnapshots.Empty();
	ChannelizationBaseSnapshots.Empty();
	ChannelizationOverridesByEdge.Reset();
	EditBaseStorage = FZoneGraphStorage();
	EditBaseBuildSettings = FZoneGraphBuildSettings();
	EditSourceData.Reset();
	EditBaseShapeHash = 0;
	bHasEditDraft = false;
	bHasProfileEditDraft = false;
	bDraftRequiresCoordinator = false;
	LastProfileConflict.Reset();
	HighestEditedSlotByEntry.Reset();
	LastDraftValidation = FZGVizDraftValidationResult();
	UpdatePanelPreviewStatus();
}

bool AZoneGraphDrawActor::IsEditBaseCurrentLocked() const
{
	if (!ZoneGraphData.IsValid() || EditSourceData.Get() != ZoneGraphData.Get())
	{
		return false;
	}
	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();
	return Settings != nullptr
		&& EditBaseShapeHash == ZoneGraphData->GetCombinedShapeHash()
		&& EditBaseStorage.DataHandle == Storage.DataHandle
		&& FZoneGraphBuildSettings::StaticStruct()->CompareScriptStruct(&EditBaseBuildSettings, &Settings->GetBuildSettings(), 0)
		&& AreSnapshotsIdentical(EditBaseSnapshots, ZoneGraphData->GetShapeSnapshots())
		&& FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&EditBaseStorage, &Storage, 0);
}

bool AZoneGraphDrawActor::IsRoadEditorDataSetCurrent() const
{
	AZoneGraphData* Data = ZoneGraphData.Get();
	if (Data == nullptr || Data->IsActorBeingDestroyed() || GetWorld() == nullptr || Data->GetWorld() != GetWorld()
		|| (IsRoadEditorOpen() && RoadEditorSourceData.Get() != Data)
		|| (bHasEditDraft && bDraftRequiresCoordinator && EditSourceData.Get() != Data))
	{
		return false;
	}
	int32 DataSetCount = 0;
	for (TActorIterator<AZoneGraphData> It(GetWorld()); It; ++It)
	{
		if (IsValid(*It) && !It->IsActorBeingDestroyed())
		{
			if (*It != Data || ++DataSetCount > 1)
			{
				return false;
			}
		}
	}
	return DataSetCount == 1;
}

void AZoneGraphDrawActor::NotifyDraftChanged()
{
	LastProfileConflict.Reset();
	ClearCandidatePreview();
	ClearSignalPreview();
	HideSignalPanel();
	LastDraftValidation = FZGVizDraftValidationResult();
	RefreshEdgeMarkerLabels();
	UpdatePanelPreviewStatus();
	OnEditDraftChanged.Broadcast();
}

void AZoneGraphDrawActor::BeginPlay()
{
	Super::BeginPlay();

	if (bDrawOnBeginPlay)
	{
		SetVisualizationEnabled(true);
	}
}

void AZoneGraphDrawActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	GetWorldTimerManager().ClearTimer(PendingPanelUpdateTimer);
	GetWorldTimerManager().ClearTimer(SignalEdgeBlinkTimer);
	BindZoneGraphData(nullptr);
	ClearPersistentChannelizationState();
	RoadEditorSourceData.Reset();
	if (RoadEditorWidget != nullptr)
	{
		RoadEditorWidget->SetDrawActor(nullptr);
		RoadEditorWidget->RemoveFromParent();
		RoadEditorWidget = nullptr;
	}
	ResetEditDraft();
	ReleaseRoadEditorSessionIfUnused();
	// 这里刻意不走 HideIntersectionMarkers()：它现在会连选中一起清，
	// 而清选中要回头去改 ZoneGraph 的持久线批次，世界正在拆的时候那个存储未必还可靠。
	// Actor 马上就要没了，光标也不必还原（PlayerController 同样在销毁）。
	HideEdgePanel();
	HideSignalPanel();
	ReleaseEdgeMarkers();
	ReleaseMarkers(false);
	ReleaseRenderer();
	bVisualizationEnabled = false;

	Super::EndPlay(EndPlayReason);
}

bool AZoneGraphDrawActor::SetVisualizationEnabled(const bool bEnabled)
{
	if (!bEnabled)
	{
		if (RoadEditorWidget != nullptr && !CloseRoadEditor())
		{
			return false;
		}
		// 可视化关掉之后整套标记 UI 都没有意义了（线都没了，点图标也看不见高亮），
		// 面板、边图标、路口图标、选中、光标一并收干净，和 HideIntersectionMarkers() 一样彻底。
		ClearSelection();     // 内含关面板
		ReleaseEdgeMarkers();
		ReleaseMarkers(true); // 这条路径要还原光标

		ClearCandidatePreview();
		ReleaseRenderer();
		bVisualizationEnabled = false;
		return true;
	}

	if (!ResolveZoneGraphData())
	{
		return false;
	}

	ResolveIntersectionFilter();

	if (!EnsureRendererReady())
	{
		return false;
	}

	RebuildNetwork();
	bVisualizationEnabled = true;

	UE_LOG(LogTemp, Log, TEXT("AZoneGraphDrawActor: visualization enabled, %d zones cached."), ZoneEntries.Num());

	return true;
}

bool AZoneGraphDrawActor::OpenRoadEditor()
{
	if (!IsInGameThread())
	{
		return false;
	}
	if (RoadEditorWidget != nullptr)
	{
		if (IsRoadEditorDataSetCurrent())
		{
			return true;
		}
		LastRoadEditorError = bHasEditDraft
			? TEXT("数据集已变化或失效；请放弃草稿并重新打开编辑器。")
			: TEXT("数据集已变化或失效；请关闭并重新打开编辑器。");
		RoadEditorWidget->SetFeedback(FText::FromString(LastRoadEditorError));
		return false;
	}
	const auto Fail = [this](const FString& Error)
	{
		LastRoadEditorError = Error;
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: %s"), *Error);
		return false;
	};
	UWorld* World = GetWorld();
	if (World == nullptr || !World->IsGameWorld())
	{
		return Fail(TEXT("路网编辑器需要游戏世界。"));
	}
	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (PlayerController == nullptr || !PlayerController->IsLocalController() || PlayerController->GetLocalPlayer() == nullptr)
	{
		return Fail(TEXT("路网编辑器需要本地玩家控制器。"));
	}
	AZoneGraphData* SingleData = nullptr;
	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (!IsValid(*It) || It->IsActorBeingDestroyed())
		{
			continue;
		}
		if (SingleData != nullptr)
		{
			return Fail(TEXT("草稿编辑暂只支持一个 ZoneGraph 数据集。"));
		}
		SingleData = *It;
	}
	if (SingleData == nullptr)
	{
		return Fail(TEXT("当前世界没有 ZoneGraph 数据集。"));
	}
	if (bHasEditDraft && EditSourceData.Get() != SingleData)
	{
		return Fail(TEXT("草稿所属的数据集已改变，请先放弃草稿。"));
	}
	URoadEditorSessionSubsystem* Sessions = World->GetSubsystem<URoadEditorSessionSubsystem>();
	if (Sessions == nullptr)
	{
		return Fail(TEXT("路网编辑会话不可用。"));
	}
	if (!Sessions->TryAcquire(this))
	{
		return Fail(TEXT("当前世界已有其他路网编辑会话或未放弃的草稿。"));
	}
	BindZoneGraphData(SingleData);
	const bool bWasVisualizationEnabled = bVisualizationEnabled;
	if (!bVisualizationEnabled && !SetVisualizationEnabled(true))
	{
		ReleaseRoadEditorSessionIfUnused();
		return Fail(TEXT("无法初始化路网可视化。"));
	}
	if (bWasVisualizationEnabled)
	{
		ResolveIntersectionFilter();
		RebuildNetwork();
	}
	UClass* WidgetClass = ResolveDefaultWidgetBlueprintClass(
		RoadEditorWidgetClass,
		TEXT("/Game/UI/RoadEditor/WBP_RoadEditorOverlay"),
		TEXT("/Game/UI/RoadEditor/WBP_RoadEditorOverlay.WBP_RoadEditorOverlay_C"));
	if (WidgetClass == nullptr)
	{
		WidgetClass = UZGVizOverlayWidget::StaticClass();
	}
	UZGVizOverlayWidget* Widget = CreateWidget<UZGVizOverlayWidget>(PlayerController, WidgetClass);
	if (Widget == nullptr)
	{
		if (!bWasVisualizationEnabled)
		{
			SetVisualizationEnabled(false);
		}
		ReleaseRoadEditorSessionIfUnused();
		return Fail(TEXT("无法创建路网编辑界面。"));
	}
	RoadEditorWidget = Widget;
	RoadEditorSourceData = SingleData;
	bDraftRequiresCoordinator |= bHasEditDraft;
	LastRoadEditorError.Reset();
	LastDraftValidation = FZGVizDraftValidationResult();
	Widget->SetDrawActor(this);
	Widget->AddToViewport(RoadEditorZOrder);
	if (RoadEditorWidget != Widget)
	{
		ReleaseRoadEditorSessionIfUnused();
		return false;
	}
	if (!bMarkerCursorSaved)
	{
		bSavedShowMouseCursor = PlayerController->bShowMouseCursor;
		bMarkerCursorSaved = true;
	}
	PlayerController->bShowMouseCursor = true;
	PlayerController->SetInputMode(FInputModeGameAndUI().SetHideCursorDuringCapture(false));
	if (!Widget->SupportsCollapsedToolbar())
	{
		bIdleHideNetworkLines = false;
		ScanIntersectionsInView();
		if (!bShowMarkersOnScan)
		{
			ShowIntersectionMarkers();
		}
		if (VisibleIntersectionZones.IsEmpty())
		{
			Widget->SetFeedback(FText::FromString(TEXT("没有扫描到路口，请检查相机视野和路口标签。")));
		}
	}
	else
	{
		// 收起待机态（待机·路口 / 运行态）隐藏全部路网红色 debug 线条，点击「开始编辑」后再进入编辑视图
		SetIdleHideNetworkLines(true);
	}
	return true;
}

bool AZoneGraphDrawActor::CloseRoadEditor()
{
	if (!IsInGameThread())
	{
		return false;
	}
	if (RoadEditorWidget == nullptr)
	{
		ReleaseRoadEditorSessionIfUnused();
		return true;
	}
	GetWorldTimerManager().ClearTimer(PendingPanelUpdateTimer);
	PendingPanelUpdateTimer.Invalidate();
	UZGVizOverlayWidget* Widget = RoadEditorWidget;
	RoadEditorWidget = nullptr;
	RoadEditorSourceData.Reset();
	Widget->SetDrawActor(nullptr);
	Widget->RemoveFromParent();
	ClearCandidatePreview();
	ClearSignalPreview();
	HideSignalPanel();
	HideIntersectionMarkers();
	ClearScannedHighlights();
	VisibleIntersectionZones.Reset();
	LastRoadEditorError.Reset();
	ReleaseRoadEditorSessionIfUnused();
	return true;
}

bool AZoneGraphDrawActor::HasZoneGraphShapeSnapshots() const
{
	if (!ZoneGraphData.IsValid())
	{
		return false;
	}
	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	return !ZoneGraphData->GetShapeSnapshots().IsEmpty();
}

bool AZoneGraphDrawActor::ValidateZoneGraphEditDraft()
{
	if (!IsInGameThread())
	{
		return false;
	}
	bPanelPreviewPending = false;
	FZGVizDraftValidationResult Result;
	Result.bHasResult = true;
	ClearCandidatePreview();
	FZoneGraphStorage Candidate;
	if (!ZoneGraphData.IsValid())
	{
		Result.Error = TEXT("No valid ZoneGraphData is resolved.");
	}
	else if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		Result.Error = TEXT("The editor's single ZoneGraph data set has changed.");
	}
	else
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		if (bHasEditDraft && !IsEditBaseCurrentLocked())
		{
			Result.Error = TEXT("The active ZoneGraph or build settings changed after this edit draft was created.");
		}
		else
		{
			Candidate.DataHandle = ZoneGraphData->GetStorage().DataHandle;
			const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
			Result.bSucceeded = FRoadNetworkRebuilder::TryRebuild(Snapshots, Candidate, Result.Error);
			if (Result.bSucceeded)
			{
				Result.ZoneCount = Candidate.Zones.Num();
				Result.LaneCount = Candidate.Lanes.Num();
				Result.LinkCount = Candidate.LaneLinks.Num();
			}
		}
	}
	if (Result.bSucceeded && (IsRoadEditorOpen() || IsEdgePanelVisible()) && bShowCandidatePreviewOnValidation)
	{
		Result.bPreviewDrawn = DrawCandidatePreview(Candidate);
	}
	if (Result.bSucceeded && bHasEditDraft)
	{
		for (const FZoneLaneData& Lane : Candidate.Lanes)
		{
			FSlotConnections& Connections = CandidateSlotConnections.FindOrAdd(FIntVector(Lane.ZoneIndex, Lane.StartEntryId, Lane.SourceSlotIndex));
			++Connections.Count;
			Connections.Turns |= GetConnectedTurn(Candidate, Lane, &EditDraftSnapshots[Lane.ZoneIndex]);
		}
		bHasCandidateSlotConnections = true;
	}
	LastDraftValidation = MoveTemp(Result);
	RefreshSelectedEdgePanel();
	UpdatePanelPreviewStatus();
	OnEditDraftChanged.Broadcast();
	return LastDraftValidation.bSucceeded;
}

bool AZoneGraphDrawActor::DiscardZoneGraphEditDraft()
{
	if (!IsInGameThread())
	{
		return false;
	}
	const bool bProfilePanelNeedsRefresh = bHasProfileEditDraft && IsEdgePanelVisible();
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(PendingPanelUpdateTimer);
	}
	PendingPanelUpdateTimer.Invalidate();
	ResetEditDraft();
	bPanelProfileRefreshPending |= bProfilePanelNeedsRefresh;
	ReleaseRoadEditorSessionIfUnused();
	RefreshEdgeMarkerLabels();
	SchedulePanelRefresh();
	OnEditDraftChanged.Broadcast();
	return true;
}

bool AZoneGraphDrawActor::DrawCandidatePreview(const FZoneGraphStorage& Candidate)
{
	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	if (GetWorld() == nullptr || Settings == nullptr || RootComponent == nullptr)
	{
		return false;
	}
	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
	TArray<FZGVisualizeZoneEntry> CandidateZones;
	CandidateZones.Reserve(Candidate.Zones.Num());
	for (int32 ZoneIndex = 0; ZoneIndex < Candidate.Zones.Num(); ++ZoneIndex)
	{
		const FZoneData& Zone = Candidate.Zones[ZoneIndex];
		FZGVisualizeZoneEntry& Entry = CandidateZones.AddDefaulted_GetRef();
		Entry.ZoneIndex = ZoneIndex;
		const bool bIsTransition = TransitionTag.IsValid() && Zone.Tags.Contains(TransitionTag);
		Entry.bIsIntersection = !bIsTransition && bIntersectionFilterValid && IntersectionFilter.Pass(Zone.Tags);
		if (!Entry.bIsIntersection)
		{
			continue;
		}
		TMap<int32, int32> EdgeSlots;
		for (int32 LaneIndex = Zone.LanesBegin; LaneIndex < Zone.LanesEnd; ++LaneIndex)
		{
			if (!Candidate.Lanes.IsValidIndex(LaneIndex))
			{
				return false;
			}
			const int32 EdgeIndex = Candidate.Lanes[LaneIndex].StartEntryId;
			int32& EdgeSlot = EdgeSlots.FindOrAdd(EdgeIndex, INDEX_NONE);
			if (EdgeSlot == INDEX_NONE)
			{
				EdgeSlot = Entry.Edges.AddDefaulted();
				Entry.Edges[EdgeSlot].EdgeIndex = EdgeIndex;
			}
			Entry.Edges[EdgeSlot].Lanes.Add(LaneIndex);
		}
	}
	CandidatePreviewLineBatch = NewObject<ULineBatchComponent>(this);
	if (CandidatePreviewLineBatch == nullptr)
	{
		return false;
	}
	CandidatePreviewLineBatch->SetupAttachment(RootComponent);
	FZGVisualizeSettings PreviewSettings = DrawSettings;
	PreviewSettings.ColorMode = EZGVisualizeColorMode::Uniform;
	PreviewSettings.UniformColor = CandidatePreviewColor;
	PreviewSettings.HighlightColor = CandidatePreviewColor;
	PreviewSettings.SetLayer(EZGVisualizeLayer::ZoneBoundary, true);
	PreviewSettings.SetLayer(EZGVisualizeLayer::LaneCenterlines, true);
	if (bOverlayActiveNetworkInPreview)
	{
		PreviewSettings.WorldZOffset += CandidatePreviewHeight;
	}
	PreviewSettings.SetLayer(EZGVisualizeLayer::EdgeAnchors, false);
	if (!bIntersectionFilterValid)
	{
		PreviewSettings.SetLayer(EZGVisualizeLayer::IntersectionOnly, false);
	}
	FZGVisualizeLineRenderer PreviewRenderer;
	PreviewRenderer.Initialize(CandidatePreviewLineBatch);
	PreviewRenderer.RebuildNetwork(Candidate, PreviewSettings, CandidateZones, Settings->GetTagInfos());
	if (TransitionTag.IsValid())
	{
		// 在保留 IntersectionOnly 收敛模式、且不将过渡段当成可点击路口的前提下，补画局部渠化过渡段的 S 曲线分合流引导线
		for (int32 ZoneIndex = 0; ZoneIndex < Candidate.Zones.Num(); ++ZoneIndex)
		{
			const FZoneData& Zone = Candidate.Zones[ZoneIndex];
			if (!Zone.Tags.Contains(TransitionTag))
			{
				continue;
			}
			for (int32 LaneIndex = Zone.LanesBegin; LaneIndex < Zone.LanesEnd; ++LaneIndex)
			{
				PreviewRenderer.DrawLanePolyline(
					Candidate,
					LaneIndex,
					CandidatePreviewColor,
					PreviewSettings.LaneThickness,
					FZGVisualizeBatchID::Network,
					PreviewSettings);
			}
		}
	}
	if (CandidateZones.IsValidIndex(PanelZoneIndex))
	{
		const FZGVisualizeZoneEntry& Zone = CandidateZones[PanelZoneIndex];
		if (const FZGVisualizeEdgeEntry* Edge = FindEdgeEntry(Zone, PanelEdgeIndex))
		{
			PreviewRenderer.SetEdgeHighlighted(Candidate, Zone, *Edge, true, PreviewSettings, Settings->GetTagInfos());
		}
	}
	if (CandidatePreviewLineBatch->BatchedLines.IsEmpty())
	{
		ClearCandidatePreview();
		return false;
	}
	CandidatePreviewLineBatch->RegisterComponent();
	if (!CandidatePreviewLineBatch->IsRegistered())
	{
		ClearCandidatePreview();
		return false;
	}
	if (!bOverlayActiveNetworkInPreview && IsValid(NetworkLineBatch) && NetworkLineBatch->IsVisible())
	{
		NetworkLineBatch->SetVisibility(false);
		bNetworkLineVisibilitySuppressed = true;
	}
	return true;
}

void AZoneGraphDrawActor::ClearCandidatePreview()
{
	if (IsValid(CandidatePreviewLineBatch))
	{
		CandidatePreviewLineBatch->DestroyComponent();
	}
	CandidatePreviewLineBatch = nullptr;
	CandidateSlotConnections.Reset();
	bHasCandidateSlotConnections = false;
	bNetworkLineVisibilitySuppressed = false;
	UpdateNetworkLineVisibility();
	LastDraftValidation.bPreviewDrawn = false;
	UpdatePanelPreviewStatus();
}

void AZoneGraphDrawActor::RebuildNetwork()
{
	if (!ResolveZoneGraphData())
	{
		return;
	}
	const bool bHadValidation = LastDraftValidation.bHasResult;
	ClearCandidatePreview();
	ClearSignalPreview();
	HideSignalPanel();
	LastDraftValidation = FZGVizDraftValidationResult();

	// 清选中要排在 RebuildModel() 之前 —— 它内部要拿旧的 ZoneEntries 才能找到
	// 上一条选中的边、把线条颜色还原回去。
	ClearSelection();

	RebuildModel();
	RedrawLines();

	// 退出边视图排在重建**之后**：HideEdgeMarkers() 会顺手重挂一遍路口图标，
	// 而那一步要按新的 ZoneEntries 取锚点，放在前面挂出来的还是旧位置。
	HideEdgeMarkers();
	if (bHadValidation)
	{
		OnEditDraftChanged.Broadcast();
	}
}

void AZoneGraphDrawActor::ScanIntersectionsInView()
{
	// 必须先撤掉上一次的高亮，再清空结果数组。
	ClearScannedHighlights();
	VisibleIntersectionZones.Reset();

	if ((IsRoadEditorOpen() || (bHasEditDraft && bDraftRequiresCoordinator)) && !IsRoadEditorDataSetCurrent())
	{
		ClearCandidatePreview();
		LastDraftValidation = FZGVizDraftValidationResult();
		HideIntersectionMarkers();
		LastRoadEditorError = bHasEditDraft
			? TEXT("数据集已变化或失效；请放弃草稿并重新打开编辑器。")
			: TEXT("数据集已变化或失效；请关闭并重新打开编辑器。");
		OnEditDraftChanged.Broadcast();
		if (RoadEditorWidget != nullptr)
		{
			RoadEditorWidget->SetFeedback(FText::FromString(LastRoadEditorError));
		}
		return;
	}

	if (!ResolveZoneGraphData())
	{
		return;
	}

	ResolveIntersectionFilter();
	if (!bIntersectionFilterValid)
	{
		// 原因已经由 ResolveIntersectionFilter() 打过日志了。
		return;
	}

	FVector ViewLocation = FVector::ZeroVector;
	FRotator ViewRotation = FRotator::ZeroRotator;
	float ViewFOVDegrees = 90.0f;
	float ViewAspectRatio = 16.0f / 9.0f;
	if (!GetViewCameraPOV(ViewLocation, ViewRotation, ViewFOVDegrees, ViewAspectRatio))
	{
		return;
	}

	const FBox ZoneGraphBounds = ZoneGraphData->GetBounds();
	const float ReferenceZ = (float)ZoneGraphBounds.GetCenter().Z;
	const float Height = FMath::Max(ScanHeight, (float)ZoneGraphBounds.GetExtent().Z + 1000.0f);

	TArray<FVector> BoundPoints;
	ComputeViewBoundsPoints(ViewLocation, ViewRotation, ViewFOVDegrees, ViewAspectRatio, ReferenceZ, BoundPoints);

	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		UE::ZoneGraph::Query::GetZonesByBoundPoints(ZoneGraphData->GetStorage(), BoundPoints, Height, IntersectionFilter, VisibleIntersectionZones);
	}

	VisibleIntersectionZones.Sort();

	// 把结果直接高亮出来，方便核对"视角内到底找到了哪些路口"。
	if (EnsureRendererReady())
	{
		const UZoneGraphSettings* ZoneGraphSettings = GetDefault<UZoneGraphSettings>();
		const TConstArrayView<FZoneGraphTagInfo> TagInfos = ZoneGraphSettings != nullptr ? ZoneGraphSettings->GetTagInfos() : TConstArrayView<FZoneGraphTagInfo>();

		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();

		for (const int32 ZoneIndex : VisibleIntersectionZones)
		{
			Renderer.SetZoneBoundaryHighlighted(Storage, ZoneIndex, true, /*bIsIntersection*/ true, DrawSettings, TagInfos);
		}
	}

	// 边的数量来自缓存的模型，没有就顺手建一个。
	if (ZoneEntries.Num() == 0)
	{
		RebuildModel();
	}

	UE_LOG(LogTemp, Log, TEXT("AZoneGraphDrawActor: %d intersection zone(s) in view, camera at %s, scan height %.0f."), VisibleIntersectionZones.Num(), *ViewLocation.ToCompactString(), Height);

	for (const int32 ZoneIndex : VisibleIntersectionZones)
	{
		const FZGVisualizeZoneEntry* Entry = ZoneEntries.FindByPredicate([ZoneIndex](const FZGVisualizeZoneEntry& Candidate) { return Candidate.ZoneIndex == ZoneIndex; });
		const int32 EdgeCount = Entry != nullptr ? Entry->Edges.Num() : 0;
		const FVector Center = Entry != nullptr ? Entry->Center : FVector::ZeroVector;

		UE_LOG(LogTemp, Log, TEXT("  Zone %d: %d edge(s), center %s"), ZoneIndex, EdgeCount, *Center.ToCompactString());
	}

	// 扫描完顺手把可点击标记刷出来。
	if (bShowMarkersOnScan)
	{
		ShowIntersectionMarkers();
	}
}

void AZoneGraphDrawActor::ClearScannedHighlights()
{
	if (VisibleIntersectionZones.Num() == 0 || !ZoneGraphData.IsValid() || !Renderer.IsReady())
	{
		return;
	}

	const UZoneGraphSettings* ZoneGraphSettings = GetDefault<UZoneGraphSettings>();
	const TConstArrayView<FZoneGraphTagInfo> TagInfos = ZoneGraphSettings != nullptr ? ZoneGraphSettings->GetTagInfos() : TConstArrayView<FZoneGraphTagInfo>();

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();

	for (const int32 ZoneIndex : VisibleIntersectionZones)
	{
		// 当前选中的路口保持高亮，别被扫描的清理动作撤掉。
		if (ZoneIndex == SelectedZoneIndex)
		{
			continue;
		}

		Renderer.SetZoneBoundaryHighlighted(Storage, ZoneIndex, false, /*bIsIntersection*/ true, DrawSettings, TagInfos);
	}
}

bool AZoneGraphDrawActor::ShowIntersectionMarkers()
{
	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (PlayerController == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no local player controller, cannot create the markers."));
		return false;
	}

	// 已经在边视图里就先退出来，否则路口图标会和边图标同屏叠成一片。
	// 这里必须用 ReleaseEdgeMarkers() 而不是 HideEdgeMarkers() —— 后者末尾会回头
	// 调本函数，直接递归了。
	if (IsEdgeViewActive())
	{
		ReleaseEdgeMarkers();
	}

	// 模型还没建过就先建一份，不然查不到路口中心。
	if (ZoneEntries.Num() == 0)
	{
		RebuildModel();
	}

	TArray<int32> VisibleZones;
	CollectVisibleZones(VisibleZones);

	// 这一轮不该再出现的标记先收掉，其余留着原地更新（重建会白白重造一遍芯片）。
	const TSet<int32> KeepZones(VisibleZones);
	for (auto It = MarkerComponents.CreateIterator(); It; ++It)
	{
		if (!KeepZones.Contains(It.Key()))
		{
			if (UWidgetComponent* Component = It.Value())
			{
				Component->DestroyComponent();
			}
			It.RemoveCurrent();
		}
	}

	for (const int32 ZoneIndex : VisibleZones)
	{
		if (const FZGVisualizeZoneEntry* Entry = FindZoneEntry(ZoneIndex))
		{
			SyncMarkerForZone(ZoneIndex, *Entry, PlayerController);
		}
	}

	SyncMarkerSelection();

	// 一个标记都没挂上（没相机、或者全被距离筛掉了）就别动光标和输入模式 ——
	// 改了状态却没有可点的东西，反而会让之后的收尾把用户原本的光标还原错。
	if (MarkerComponents.Num() == 0)
	{
		return false;
	}

	// 鼠标要能点到芯片。原状态只在真正第一次打开时记一次，之后重复调用不再覆盖 ——
	// 判断依据是专门的标志，不能用 MarkerComponents.Num() == 0（见 bMarkerCursorSaved 的注释）。
	if (!bMarkerCursorSaved)
	{
		bSavedShowMouseCursor = PlayerController->bShowMouseCursor;
		bMarkerCursorSaved = true;
	}

	PlayerController->bShowMouseCursor = true;
	PlayerController->SetInputMode(FInputModeGameAndUI().SetHideCursorDuringCapture(false));

	return true;
}

void AZoneGraphDrawActor::HideIntersectionMarkers()
{
	// 收掉整个标记 UI：面板、选中、边图标、路口图标，一并清干净。
	// 先关面板再清选中 —— 后者也会顺带关一次面板，重复调用是安全的。
	HideEdgePanel();
	ClearSelection();
	ReleaseEdgeMarkers();
	ReleaseMarkers(true);
}

void AZoneGraphDrawActor::ReleaseMarkers(const bool bRestoreMouseCursor)
{
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : MarkerComponents)
	{
		if (UWidgetComponent* Component = Pair.Value)
		{
			Component->DestroyComponent();
		}
	}

	MarkerComponents.Reset();

	// 只有真的记录过原状态才还原。否则 bSavedShowMouseCursor 还是初始的 false，
	// 会凭空把用户当前的光标状态改成 false —— 而"从没开过标记 UI 就调
	// HideIntersectionMarkers() 收个尾"是很常见的写法。
	if (bRestoreMouseCursor && bMarkerCursorSaved && RoadEditorWidget == nullptr)
	{
		if (APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0))
		{
			PlayerController->bShowMouseCursor = bSavedShowMouseCursor;
		}

		// 光标还原了，下次再打开时要重新记一次原状态。
		bMarkerCursorSaved = false;
	}
}

void AZoneGraphDrawActor::SyncMarkerForZone(const int32 ZoneIndex, const FZGVisualizeZoneEntry& Entry, APlayerController* PlayerController)
{
	TObjectPtr<UWidgetComponent>& ComponentPtr = MarkerComponents.FindOrAdd(ZoneIndex);

	// 没指定芯片类时退回 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
	UClass* WidgetClass = ResolveDefaultWidgetBlueprintClass(
		MarkerWidgetClass,
		TEXT("/Game/UI/RoadEditor/WBP_IntersectionMarker"),
		TEXT("/Game/UI/RoadEditor/WBP_IntersectionMarker.WBP_IntersectionMarker_C"));
	if (WidgetClass == nullptr)
	{
		WidgetClass = UZGVizClickableWidget::StaticClass();
	}

	if (ComponentPtr == nullptr)
	{
		UWidgetComponent* Component = NewObject<UWidgetComponent>(this);
		ComponentPtr = Component;

		// Space 必须在注册之前定好：OnRegister() 会按它决定要不要准备 3D 渲染资源。
		Component->SetWidgetSpace(EWidgetSpace::Screen);
		Component->SetOwnerPlayer(PlayerController->GetLocalPlayer());
		Component->SetInitialSharedLayerName(TEXT("ZGVizMarkers"));
		Component->SetInitialLayerZOrder(MarkerLayerZOrder);
		Component->SetupAttachment(RootComponent);
		Component->RegisterComponent();

		// 自定义 WBP 一级标记按期望尺寸自适应；兜底 C++ 按钮仍由 MarkerDrawSize 约束。
		if (WidgetClass != UZGVizClickableWidget::StaticClass())
		{
			Component->SetDrawAtDesiredSize(true);
		}
		else if (!MarkerDrawSize.IsZero())
		{
			Component->SetDrawSize(MarkerDrawSize);
		}

		UZGVizClickableWidget* Marker = CreateWidget<UZGVizClickableWidget>(PlayerController, WidgetClass);
		if (Marker == nullptr)
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: failed to create the marker widget for zone %d."), ZoneIndex);

			// 组件这时已经注册好、也已经记进 Map 了。不清掉的话，下次同步会因为
			// Map 里查到值而跳过创建分支，GetUserWidgetObject() 永远是 null，
			// 这个路口的图标就永久缺失了。
			Component->DestroyComponent();
			MarkerComponents.Remove(ZoneIndex);
			return;
		}

		// 芯片只回传"点了哪个路口"，选中逻辑仍然由本 Actor 决定。
		Marker->OnPicked.AddUObject(this, &AZoneGraphDrawActor::HandleMarkerPicked);
		Component->SetWidget(Marker);
	}

	// 锚在多边形控制点的中心，并跟线一样抬 WorldZOffset：
	// 线是抬离路面画的，标记不抬就会比线低一截，投影出来看着像没落在路口中心。
	// 相机转动时落到屏幕哪个位置是 Slate 的事，这里只给世界坐标。
	ComponentPtr->SetWorldLocation(Entry.Center + FVector(0.0, 0.0, DrawSettings.WorldZOffset));

	if (UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(ComponentPtr->GetUserWidgetObject()))
	{
		FZGVisualizePick MarkerPick;
		MarkerPick.Kind = EZGVisualizePickKind::Intersection;
		MarkerPick.ZoneIndex = ZoneIndex;

		Marker->Configure(MarkerPick, FText::FromString(FString::Printf(TEXT("Zone %d, %d edge(s)"), ZoneIndex, Entry.Edges.Num())));
		if (WidgetClass != UZGVizClickableWidget::StaticClass())
		{
			Marker->SetLabel(FText::FromString(FString::Printf(TEXT("路口 %d"), ZoneIndex)));
		}
	}
}

void AZoneGraphDrawActor::SyncMarkerSelection()
{
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : MarkerComponents)
	{
		const UWidgetComponent* Component = Pair.Value;
		if (Component == nullptr)
		{
			continue;
		}

		if (UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject()))
		{
			Marker->SetSelected(Pair.Key == SelectedZoneIndex);
		}
	}
}

bool AZoneGraphDrawActor::ShowEdgeMarkers(const int32 ZoneIndex)
{
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (!GetEditingZoneEdges(ZoneIndex, Edges) || Edges.Num() == 0)
	{
		// 没有边就没什么可展开的，停在原地别把路口图标收掉。
		return false;
	}

	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (PlayerController == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no local player controller, cannot create the edge markers."));
		return false;
	}

	// 进入边视图 = 只看这个路口：收掉所有路口图标。
	// bRestoreMouseCursor 传 false —— 光标马上还要用来点边图标。
	ReleaseMarkers(false);
	HideEdgePanel();

	// 选中这个路口：边界高亮，作为"当前聚焦在哪个路口"的反馈。
	SelectIntersection(ZoneIndex);

	// 边集合可能和上一次不同，整批重建。
	ReleaseEdgeMarkers();
	EdgeMarkerZoneIndex = ZoneIndex;

	// 没指定边图标类时，与路口图标共用一个 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
	UClass* WidgetClass = ResolveDefaultWidgetBlueprintClass(
		EdgeMarkerWidgetClass,
		TEXT("/Game/UI/RoadEditor/WBP_EdgeMarker"),
		TEXT("/Game/UI/RoadEditor/WBP_EdgeMarker.WBP_EdgeMarker_C"));
	if (WidgetClass == nullptr)
	{
		WidgetClass = UZGVizClickableWidget::StaticClass();
	}

	for (const FZGVisualizeEdgeEntry& Edge : Edges)
	{
		UWidgetComponent* Component = NewObject<UWidgetComponent>(this);

		// Space 必须在注册之前定好：OnRegister() 会按它决定要不要准备 3D 渲染资源。
		// 用独立的图层名，免得和路口图标的图层互相覆盖。
		Component->SetWidgetSpace(EWidgetSpace::Screen);
		Component->SetOwnerPlayer(PlayerController->GetLocalPlayer());
		Component->SetInitialSharedLayerName(TEXT("ZGVizEdgeMarkers"));
		Component->SetInitialLayerZOrder(MarkerLayerZOrder);
		Component->SetupAttachment(RootComponent);
		Component->RegisterComponent();

		if (WidgetClass != UZGVizClickableWidget::StaticClass())
		{
			Component->SetDrawAtDesiredSize(true);
		}
		else if (!EdgeMarkerDrawSize.IsZero())
		{
			Component->SetDrawSize(EdgeMarkerDrawSize);
		}

		UZGVizClickableWidget* Marker = CreateWidget<UZGVizClickableWidget>(PlayerController, WidgetClass);
		if (Marker == nullptr)
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: failed to create the edge marker widget for edge %d."), Edge.EdgeIndex);
			Component->DestroyComponent();
			continue;
		}

		FZGVisualizePick Pick;
		Pick.Kind = EZGVisualizePickKind::Edge;
		Pick.ZoneIndex = ZoneIndex;
		Pick.EdgeIndex = Edge.EdgeIndex;

		const bool bUsingCustomEdgeMarkerWidget = WidgetClass != UZGVizClickableWidget::StaticClass();
		const FString Label = bUsingCustomEdgeMarkerWidget
			? FString::Printf(TEXT("%d 进"), Edge.Slots.Num())
			: FString::Printf(TEXT("Edge %d - %d path(s)"), Edge.EdgeIndex, Edge.Lanes.Num());
		const FString ToolTip = bUsingCustomEdgeMarkerWidget
			? FString::Printf(TEXT("路口边 %d · %d 条进口道 / %d 条转向路径"), Edge.EdgeIndex, Edge.Slots.Num(), Edge.Lanes.Num())
			: Label;
		Marker->Configure(Pick, FText::FromString(ToolTip));

		// 不钉兜底按钮的尺寸，让它按文字自撑：路口图标那个 40x40 是给方形芯片的，
		// 拿来装 "Edge 3 - 2 path(s)" 这种横条会被挤坏。整体外框仍由 EdgeMarkerDrawSize 约束。
		Marker->SetFallbackSize(FVector2D::ZeroVector);

		// 边图标和路口图标走同一条点击链路：都抛回本 Actor 决定语义。
		Marker->OnPicked.AddUObject(this, &AZoneGraphDrawActor::HandleMarkerPicked);

		Component->SetWidget(Marker);

		// 兜底树的文字是 SetWidget() 时才建出来的，要等到这之后才设得上。
		Marker->SetLabel(FText::FromString(Label));

		// 锚在这条边的中心（该边所有车道首点的平均），并和线一样抬 WorldZOffset 保持同一高度面。
		Component->SetWorldLocation(Edge.Anchor + FVector(0.0, 0.0, DrawSettings.WorldZOffset));

		EdgeMarkerComponents.Add(Edge.EdgeIndex, Component);
	}

	SyncEdgeMarkerSelection();

	UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: edge view opened for zone %d with %d edge marker(s)."), ZoneIndex, EdgeMarkerComponents.Num());

	return EdgeMarkerComponents.Num() > 0;
}

void AZoneGraphDrawActor::RefreshEdgeMarkerLabels()
{
	if (EdgeMarkerZoneIndex == INDEX_NONE || EdgeMarkerComponents.IsEmpty())
	{
		return;
	}

	TArray<FZGVisualizeEdgeEntry> Edges;
	if (!GetEditingZoneEdges(EdgeMarkerZoneIndex, Edges))
	{
		return;
	}

	for (const FZGVisualizeEdgeEntry& Edge : Edges)
	{
		const TObjectPtr<UWidgetComponent>* CompPtr = EdgeMarkerComponents.Find(Edge.EdgeIndex);
		UWidgetComponent* Component = CompPtr ? CompPtr->Get() : nullptr;
		UZGVizClickableWidget* Marker = Component ? Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject()) : nullptr;
		if (!Marker)
		{
			continue;
		}

		const bool bUsingCustomEdgeMarkerWidget = Marker->GetClass() != UZGVizClickableWidget::StaticClass();
		const FString Label = bUsingCustomEdgeMarkerWidget
			? FString::Printf(TEXT("%d 进"), Edge.Slots.Num())
			: FString::Printf(TEXT("Edge %d - %d path(s)"), Edge.EdgeIndex, Edge.Lanes.Num());
		const FString ToolTip = bUsingCustomEdgeMarkerWidget
			? FString::Printf(TEXT("路口边 %d · %d 条进口道 / %d 条转向路径"), Edge.EdgeIndex, Edge.Slots.Num(), Edge.Lanes.Num())
			: Label;

		FZGVisualizePick Pick;
		Pick.Kind = EZGVisualizePickKind::Edge;
		Pick.ZoneIndex = EdgeMarkerZoneIndex;
		Pick.EdgeIndex = Edge.EdgeIndex;
		Marker->Configure(Pick, FText::FromString(ToolTip));
		Marker->SetLabel(FText::FromString(Label));
	}
}

void AZoneGraphDrawActor::HideEdgeMarkers()
{
	if (EdgeMarkerComponents.Num() == 0)
	{
		// 本来就不在边视图里。这个 guard 不只是省事：下面的 ShowIntersectionMarkers()
		// 会打开鼠标光标，RebuildNetwork() 之类的路径不该因为调了它而冒出个光标。
		return;
	}

	ReleaseEdgeMarkers();

	// 回到路口视图：把路口图标放回来（按上一次扫描的结果重建）。
	ShowIntersectionMarkers();
}

void AZoneGraphDrawActor::ReleaseEdgeMarkers()
{
	RoadCameraHandler.ExecuteIfBound(FRoadCameraRequest());
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : EdgeMarkerComponents)
	{
		if (UWidgetComponent* Component = Pair.Value)
		{
			Component->DestroyComponent();
		}
	}

	EdgeMarkerComponents.Reset();
	EdgeMarkerZoneIndex = INDEX_NONE;
}

void AZoneGraphDrawActor::SyncEdgeMarkerSelection()
{
	const bool bSignalMode = (ActiveEditMode == ERoadEditorToolMode::SignalPhase);
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : EdgeMarkerComponents)
	{
		const UWidgetComponent* Component = Pair.Value;
		if (Component == nullptr)
		{
			continue;
		}

		if (UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject()))
		{
			Marker->SetSelected(!bSignalMode && (Pair.Key == SelectedEdgeIndex));
			Marker->SetFlowingGlow(
				bSignalMode
				&& EdgeMarkerZoneIndex != INDEX_NONE
				&& SignalFocusedZoneIndex == EdgeMarkerZoneIndex
				&& SignalFocusedEdgeIndex == Pair.Key);
		}
	}
}

void AZoneGraphDrawActor::ShowEdgePanel(const int32 ZoneIndex, const int32 EdgeIndex)
{
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (!GetEditingZoneEdges(ZoneIndex, Edges))
	{
		HideEdgePanel();
		return;
	}

	const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate(
		[EdgeIndex](const FZGVisualizeEdgeEntry& Candidate) { return Candidate.EdgeIndex == EdgeIndex; });

	if (Edge == nullptr)
	{
		// 这条边不在模型里（数据变了等），收起面板，别留一块空壳在屏幕上。
		HideEdgePanel();
		return;
	}

	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (PlayerController == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no local player controller, cannot create the lane panel."));
		return;
	}

	if (!EdgeListWidget && IsRoadEditorOpen() && PresentGameplayPanel.IsBound())
	{
		if (!PresentGameplayPanel.Execute(PlayerController, ZoneIndex, *Edge))
		{
			HideEdgePanel();
			return;
		}
		bGameplayPanel = true;
	}
	else if (EdgeListWidget == nullptr)
	{
		// 没指定面板类时退回 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
		UClass* WidgetClass = ResolveDefaultWidgetBlueprintClass(
			EdgeListWidgetClass,
			TEXT("/Game/UI/RoadEditor/WBP_EdgePanel"),
			TEXT("/Game/UI/RoadEditor/WBP_EdgePanel.WBP_EdgePanel_C"));
		if (WidgetClass == nullptr)
		{
			WidgetClass = UZGVizEdgeListWidget::StaticClass();
		}

		UZGVizEdgeListWidget* Panel = CreateWidget<UZGVizEdgeListWidget>(PlayerController, WidgetClass);
		if (Panel == nullptr)
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: failed to create the lane panel for zone %d edge %d."), ZoneIndex, EdgeIndex);
			return;
		}

		ResolveDefaultWidgetBlueprintClass(
			LaneRowWidgetClass,
			TEXT("/Game/UI/RoadEditor/WBP_LaneRow"),
			TEXT("/Game/UI/RoadEditor/WBP_LaneRow.WBP_LaneRow_C"));
		if (LaneRowWidgetClass != nullptr)
		{
			Panel->LaneRowWidgetClass = LaneRowWidgetClass;
		}

		// 车道转向也走同一个模式：面板只回传"哪条车道改成了什么"，写不写、写到哪由这里决定。
		Panel->OnCloseRequested.AddUObject(this, &AZoneGraphDrawActor::HandleEdgePanelCloseRequested);
		Panel->OnSlotTurnTypeChanged.AddUObject(this, &AZoneGraphDrawActor::HandleSlotTurnTypeChanged);
		Panel->OnSlotTurnMaskChanged.AddUObject(this, &AZoneGraphDrawActor::HandleSlotTurnMaskChanged);
		Panel->OnProfileChanged.AddUObject(this, &AZoneGraphDrawActor::HandleEdgeProfileChanged);
		Panel->AddToViewport(EdgePanelZOrder);

		EdgeListWidget = Panel;

		UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: lane panel created."));
	}

	if (PanelZoneIndex != ZoneIndex || PanelEdgeIndex != EdgeIndex)
	{
		LastProfileConflict.Reset();
	}
	PanelZoneIndex = ZoneIndex;
	PanelEdgeIndex = EdgeIndex;
	if (EdgeListWidget) EdgeListWidget->SetEdge(ZoneIndex, *Edge);
	UpdatePanelPreviewStatus();
	RefreshLaneNumberMarkers(ZoneIndex, *Edge);
	bPanelProfileRefreshPending = false;

	// 面板按物理入口车道建行，所以同时打印两个数：入口车道数（= 面板行数）与连接路径数
	// （这些车道分叉出来的 FZoneLaneData 总数）。两者常常不等 —— 一条车道若同时允许
	// 直行与左转，就会产生两条路径。
	UE_LOG(LogTemp, Log,
		TEXT("AZoneGraphDrawActor: 面板填充 zone %d 边 %d —— %d 个入口车道 / %d 条连接路径。"),
		ZoneIndex, EdgeIndex, Edge->Slots.Num(), Edge->Lanes.Num());
}

void AZoneGraphDrawActor::HideEdgePanel()
{
	LastProfileConflict.Reset();
	bPanelPreviewPending = false;
	ReleaseEdgeFocusCamera();
	ReleaseLaneNumberMarkers();
	if (bGameplayPanel)
	{
		bGameplayPanel = false;
		CloseGameplayPanel.ExecuteIfBound();
	}
	PanelZoneIndex = INDEX_NONE;
	PanelEdgeIndex = INDEX_NONE;
	bPanelProfileRefreshPending = false;
	if (EdgeListWidget != nullptr)
	{
		EdgeListWidget->OnCloseRequested.RemoveAll(this);
		EdgeListWidget->OnSlotTurnTypeChanged.RemoveAll(this);
		EdgeListWidget->OnSlotTurnMaskChanged.RemoveAll(this);
		EdgeListWidget->OnProfileChanged.RemoveAll(this);
		EdgeListWidget->RemoveFromParent();
		EdgeListWidget = nullptr;

		UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: edge panel removed."));
	}
}

void AZoneGraphDrawActor::HandleEdgePanelCloseRequested()
{
	// 关面板 = 退出边视图：清掉选中（否则会留下几条没法取消的黄线），
	// 再把边图标收掉、路口图标放回来。
	ClearSelection();

	// 显式再关一次面板。不能只靠 ClearSelection() 顺带关：它在"本来就没有选中"时
	// 会直接早退，而面板是可以被手动 ShowEdgePanel() 打开的（那种情况下没有任何选中），
	// 于是 X 就永远关不掉面板了。HideEdgePanel() 本身是幂等的。
	HideEdgePanel();

	HideEdgeMarkers();
}

void AZoneGraphDrawActor::CollectVisibleZones(TArray<int32>& OutZoneIndices) const
{
	OutZoneIndices.Reset();

	// "在相机背后""在视口外"这两种剔除由 Slate 的世界部件层每帧自己做，
	// 这里只按世界距离筛一遍，距离排序决定谁先被 MaxMarkers 截断。
	const APlayerCameraManager* CameraManager = UGameplayStatics::GetPlayerCameraManager(this, 0);
	if (CameraManager == nullptr)
	{
		return;
	}

	const FVector CameraLocation = CameraManager->GetCameraCacheView().Location;

	struct FZoneCandidate
	{
		int32 ZoneIndex = INDEX_NONE;
		float Distance = 0.0f;
	};

	TArray<FZoneCandidate> Candidates;
	Candidates.Reserve(VisibleIntersectionZones.Num());

	for (const int32 ZoneIndex : VisibleIntersectionZones)
	{
		const FZGVisualizeZoneEntry* Zone = FindZoneEntry(ZoneIndex);
		if (Zone == nullptr)
		{
			continue;
		}

		const float Distance = (float)FVector::Dist(CameraLocation, Zone->Center);
		if (MaxMarkerDistance > 0.0f && Distance > MaxMarkerDistance)
		{
			continue;
		}

		FZoneCandidate& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.ZoneIndex = ZoneIndex;
		Candidate.Distance = Distance;
	}

	// 近的优先。
	Candidates.Sort([](const FZoneCandidate& Lhs, const FZoneCandidate& Rhs) { return Lhs.Distance < Rhs.Distance; });

	for (const FZoneCandidate& Candidate : Candidates)
	{
		if (OutZoneIndices.Num() >= MaxMarkers)
		{
			break;
		}

		OutZoneIndices.Add(Candidate.ZoneIndex);
	}
}

void AZoneGraphDrawActor::HandleMarkerPicked(const FZGVisualizePick& InPick)
{
	if (InPick.Kind == EZGVisualizePickKind::Edge)
	{
		// 相位编辑态禁止从 3D 入口边标签跳回“车道编辑”（避免丢失/打断相位草稿），改为切换选中边聚焦网格
		if (ActiveEditMode == ERoadEditorToolMode::SignalPhase)
		{
			OnSignalEdgeMarkerClicked.Broadcast(InPick.ZoneIndex, InPick.EdgeIndex);
			return;
		}
		if (SelectEdge(InPick.ZoneIndex, InPick.EdgeIndex) && bFocusCameraOnEdgeClick)
		{
			FocusCameraOnEdge(InPick.ZoneIndex, InPick.EdgeIndex);
		}
	}
	else if (ActiveEditMode == ERoadEditorToolMode::SignalPhase)
	{
		// 统一路口编辑态：进入信号配时时保持该路口的边号标记 (0/1/2/3) 可见，方便对照流向矩阵
		ShowEdgeMarkers(InPick.ZoneIndex);
		SelectIntersection(InPick.ZoneIndex);
		ShowSignalPanel(InPick.ZoneIndex);
		if (RoadCameraHandler.IsBound())
		{
			if (const FZGVisualizeZoneEntry* Zone = FindZoneEntry(InPick.ZoneIndex))
			{
				FRoadCameraRequest Request;
				Request.Action = ERoadCameraAction::FocusIntersection;
				Request.ZoneIndex = InPick.ZoneIndex;
				Request.Center = Zone->Center;
				RoadCameraHandler.Execute(Request);
			}
		}
	}
	else
	{
		// 点路口图标不是"选中"，而是进入这个路口的边视图：收掉路口图标、挂上边图标。
		if (ShowEdgeMarkers(InPick.ZoneIndex) && RoadCameraHandler.IsBound())
		{
			if (const FZGVisualizeZoneEntry* Zone = FindZoneEntry(InPick.ZoneIndex))
			{
				FRoadCameraRequest Request;
				Request.Action = ERoadCameraAction::FocusIntersection;
				Request.ZoneIndex = InPick.ZoneIndex;
				Request.Center = Zone->Center;
				RoadCameraHandler.Execute(Request);
			}
		}
	}
}

void AZoneGraphDrawActor::SetEditMode(const ERoadEditorToolMode NewMode)
{
	if (ActiveEditMode == NewMode)
	{
		return;
	}

	const int32 RememberedZoneIndex = (SelectedZoneIndex != INDEX_NONE)
		? SelectedZoneIndex
		: ((PanelZoneIndex != INDEX_NONE) ? PanelZoneIndex : SignalPanelZoneIndex);

	ActiveEditMode = NewMode;
	if (NewMode == ERoadEditorToolMode::SignalPhase)
	{
		HideEdgePanel();
		int32 TargetZone = RememberedZoneIndex;
		if (TargetZone == INDEX_NONE && VisibleIntersectionZones.Num() == 1)
		{
			TargetZone = VisibleIntersectionZones[0];
		}
		if (TargetZone != INDEX_NONE && FindZoneEntry(TargetZone) != nullptr)
		{
			if (IsRoadEditorOpen() && bVisualizationEnabled)
			{
				ShowEdgeMarkers(TargetZone);
			}
			SelectIntersection(TargetZone);
			ShowSignalPanel(TargetZone);
		}
		else if (IsRoadEditorOpen() && bVisualizationEnabled)
		{
			ReleaseEdgeMarkers();
			ShowIntersectionMarkers();
		}
	}
	else
	{
		HideSignalPanel();
		ClearSignalPreview();
		ClearSignalFocusedEdge();
		if (IsRoadEditorOpen() && bVisualizationEnabled)
		{
			if (RememberedZoneIndex != INDEX_NONE && FindZoneEntry(RememberedZoneIndex) != nullptr)
			{
				if (!IsEdgeViewActive())
				{
					ShowEdgeMarkers(RememberedZoneIndex);
				}
			}
			else
			{
				ShowIntersectionMarkers();
			}
		}
	}

	UpdateNetworkLineVisibility();
	OnEditModeChanged.Broadcast(ActiveEditMode);
}

bool AZoneGraphDrawActor::ShowSignalPanel(const int32 ZoneIndex)
{
	if (FindZoneEntry(ZoneIndex) == nullptr)
	{
		return false;
	}
	HideEdgePanel();

	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (PlayerController == nullptr || !PresentSignalPanel.IsBound())
	{
		return false;
	}
	if (!PresentSignalPanel.Execute(PlayerController, ZoneIndex))
	{
		return false;
	}
	SignalPanelZoneIndex = ZoneIndex;
	UpdateNetworkLineVisibility();
	return true;
}

void AZoneGraphDrawActor::HideSignalPanel()
{
	ClearSignalPreview();
	ClearSignalFocusedEdge();
	if (SignalPanelZoneIndex != INDEX_NONE)
	{
		SignalPanelZoneIndex = INDEX_NONE;
		CloseSignalPanel.ExecuteIfBound();
	}
	if (ActiveEditMode == ERoadEditorToolMode::SignalPhase)
	{
		ActiveEditMode = ERoadEditorToolMode::RoadLane;
		OnEditModeChanged.Broadcast(ActiveEditMode);
	}
	UpdateNetworkLineVisibility();
}

bool AZoneGraphDrawActor::SetSignalPreviewLanes(const int32 ZoneIndex, const TArray<int32>& GreenLanes, const TArray<int32>& RedLanes)
{
	TArray<int32> RedStopEdgeIndices;
	FZoneGraphStorage CandidateStorage;
	const FZoneGraphStorage* ActiveStorage = nullptr;
	if (!RedLanes.IsEmpty() && ResolveStorageForSignalPreview(CandidateStorage, ActiveStorage))
	{
		const FZoneGraphStorage* Storage = ActiveStorage ? ActiveStorage : &CandidateStorage;
		for (const int32 LaneIdx : RedLanes)
		{
			if (Storage->Lanes.IsValidIndex(LaneIdx))
			{
				RedStopEdgeIndices.AddUnique(static_cast<int32>(Storage->Lanes[LaneIdx].StartEntryId));
			}
		}
	}
	return SetSignalPreviewState(ZoneIndex, GreenLanes, TArray<int32>(), RedStopEdgeIndices, TArray<FVector>(), false);
}

namespace
{
	bool ComputeEntranceEdgeExtent(
		const FZoneGraphStorage& Storage,
		const int32 ZoneIndex,
		const int32 EdgeIndex,
		FVector& OutBarStart,
		FVector& OutBarEnd,
		FVector& OutInwardFwd,
		int32& OutLaneCount)
	{
		if (!Storage.Zones.IsValidIndex(ZoneIndex))
		{
			return false;
		}
		const FZoneData& Zone = Storage.Zones[ZoneIndex];
		TArray<FVector> EntryPoints;
		FVector AvgTangent = FVector::ZeroVector;
		for (int32 LaneIdx = Zone.LanesBegin; LaneIdx < Zone.LanesEnd; ++LaneIdx)
		{
			if (!Storage.Lanes.IsValidIndex(LaneIdx))
			{
				continue;
			}
			const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
			if (static_cast<int32>(Lane.StartEntryId) != EdgeIndex || !Storage.LanePoints.IsValidIndex(Lane.PointsBegin))
			{
				continue;
			}
			const FVector StartPt = Storage.LanePoints[Lane.PointsBegin];
			bool bUnique = true;
			for (const FVector& Existing : EntryPoints)
			{
				if (FVector::DistSquared2D(Existing, StartPt) < FMath::Square(5.0))
				{
					bUnique = false;
					break;
				}
			}
			if (bUnique)
			{
				EntryPoints.Add(StartPt);
			}
			if (Storage.LaneTangentVectors.IsValidIndex(Lane.PointsBegin))
			{
				AvgTangent += Storage.LaneTangentVectors[Lane.PointsBegin].GetSafeNormal();
			}
			else if (Lane.PointsEnd - Lane.PointsBegin >= 2 && Storage.LanePoints.IsValidIndex(Lane.PointsBegin + 1))
			{
				AvgTangent += (Storage.LanePoints[Lane.PointsBegin + 1] - StartPt).GetSafeNormal();
			}
		}

		if (EntryPoints.IsEmpty())
		{
			return false;
		}

		FVector Fwd = AvgTangent.GetSafeNormal();
		Fwd.Z = 0.0;
		Fwd = Fwd.GetSafeNormal();
		if (Fwd.IsNearlyZero())
		{
			Fwd = FVector::ForwardVector;
		}
		const FVector RightAxis = FVector::CrossProduct(FVector::UpVector, Fwd).GetSafeNormal();
		FVector Center = FVector::ZeroVector;
		for (const FVector& Pt : EntryPoints)
		{
			Center += Pt;
		}
		Center /= static_cast<double>(EntryPoints.Num());

		double MinProj = TNumericLimits<double>::Max();
		double MaxProj = TNumericLimits<double>::Lowest();
		for (const FVector& Pt : EntryPoints)
		{
			const double Proj = FVector::DotProduct(Pt - Center, RightAxis);
			MinProj = FMath::Min(MinProj, Proj);
			MaxProj = FMath::Max(MaxProj, Proj);
		}
		const double HalfPad = 165.0;
		OutBarStart = Center + RightAxis * (MinProj - HalfPad);
		OutBarEnd = Center + RightAxis * (MaxProj + HalfPad);
		OutInwardFwd = Fwd;
		OutLaneCount = EntryPoints.Num();
		return true;
	}
}

bool AZoneGraphDrawActor::SetSignalPreviewState(
	const int32 ZoneIndex,
	const TArray<int32>& GreenLanes,
	const TArray<int32>& ConflictGreenLanes,
	const TArray<int32>& RedStopEdgeIndices,
	const TArray<FVector>& ConflictPoints,
	const bool bInClearance)
{
	ClearSignalPreview();

	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	if (GetWorld() == nullptr || Settings == nullptr || RootComponent == nullptr)
	{
		return false;
	}
	if (GreenLanes.IsEmpty() && RedStopEdgeIndices.IsEmpty() && ConflictPoints.IsEmpty())
	{
		return false;
	}

	FZoneGraphStorage CandidateStorage;
	const FZoneGraphStorage* ActiveStorage = nullptr;
	if (!ResolveStorageForSignalPreview(CandidateStorage, ActiveStorage))
	{
		return false;
	}

	const FZoneGraphStorage* DrawStorage = ActiveStorage ? ActiveStorage : &CandidateStorage;
	if (!DrawStorage->Zones.IsValidIndex(ZoneIndex))
	{
		return false;
	}

	SignalPreviewLineBatch = NewObject<ULineBatchComponent>(this);
	if (SignalPreviewLineBatch == nullptr)
	{
		return false;
	}
	SignalPreviewLineBatch->SetupAttachment(RootComponent);

	FZGVisualizeLineRenderer PreviewRenderer;
	PreviewRenderer.Initialize(SignalPreviewLineBatch);
	const uint32 BatchID = FZGVisualizeBatchID::ForZone(ZoneIndex);

	// 1. 放行通行轨迹（仅绘制绿色通行轨迹，冲突仅在几何交点显示 3D 警示标，不再叠加红线）
	(void)ConflictGreenLanes;
	if (!bInClearance)
	{
		FZGVisualizeSettings GreenSettings = DrawSettings;
		GreenSettings.bDrawLaneArrows = true;
		GreenSettings.WorldZOffset += 14.0f;

		const FLinearColor SafeGreenColor(0.06f, 0.89f, 0.50f, 1.0f);

		for (const int32 LaneIndex : GreenLanes)
		{
			if (!DrawStorage->Lanes.IsValidIndex(LaneIndex))
			{
				continue;
			}
			PreviewRenderer.DrawLanePolylineWithArrows(*DrawStorage, LaneIndex, SafeGreenColor, 8.5f, BatchID, GreenSettings, true);
		}

		// 2. 冲突路径几何交点 3D 警示环 (X 交叉标)
		if (!ConflictPoints.IsEmpty())
		{
			FZGVisualizeSettings MarkerSettings = DrawSettings;
			MarkerSettings.WorldZOffset += 22.0f;
			const FLinearColor MarkerColor(1.0f, 0.24f, 0.15f, 1.0f);
			for (const FVector& HitPos : ConflictPoints)
			{
				PreviewRenderer.DrawConflictMarker(HitPos, 75.0f, MarkerColor, 7.0f, BatchID, MarkerSettings);
			}
		}
	}

	// 3. 禁行边停止线红杠（清空期全部进口边显示琥珀橙停止杠，普通期未全放行边显示红杠）
	if (!RedStopEdgeIndices.IsEmpty())
	{
		FZGVisualizeSettings StopSettings = DrawSettings;
		StopSettings.WorldZOffset += 12.0f;
		const FLinearColor StopBarColor = bInClearance
			? FLinearColor(0.96f, 0.65f, 0.14f, 0.98f)
			: FLinearColor(0.85f, 0.26f, 0.30f, 0.98f);

		for (const int32 EdgeIndex : RedStopEdgeIndices)
		{
			FVector BarStart = FVector::ZeroVector;
			FVector BarEnd = FVector::ZeroVector;
			FVector InwardFwd = FVector::ForwardVector;
			int32 LaneCount = 0;
			if (ComputeEntranceEdgeExtent(*DrawStorage, ZoneIndex, EdgeIndex, BarStart, BarEnd, InwardFwd, LaneCount))
			{
				PreviewRenderer.DrawStopBar(BarStart, BarEnd, StopBarColor, 10.0f, BatchID, StopSettings);
			}
		}
	}

	if (SignalPreviewLineBatch->BatchedLines.IsEmpty())
	{
		ClearSignalPreview();
		return false;
	}

	SignalPreviewLineBatch->RegisterComponent();
	if (!SignalPreviewLineBatch->IsRegistered())
	{
		ClearSignalPreview();
		return false;
	}
	UpdateNetworkLineVisibility();
	return true;
}

int32 AZoneGraphDrawActor::GetSignalPreviewLineCount() const
{
	return IsValid(SignalPreviewLineBatch) ? SignalPreviewLineBatch->BatchedLines.Num() : 0;
}

void AZoneGraphDrawActor::ClearSignalPreview()
{
	if (IsValid(SignalPreviewLineBatch))
	{
		SignalPreviewLineBatch->DestroyComponent();
	}
	SignalPreviewLineBatch = nullptr;
}

void AZoneGraphDrawActor::SetIdleHideNetworkLines(const bool bHide)
{
	bIdleHideNetworkLines = bHide;
	UpdateNetworkLineVisibility();
}

void AZoneGraphDrawActor::UpdateNetworkLineVisibility()
{
	if (IsValid(NetworkLineBatch))
	{
		const bool bShouldShow = !bNetworkLineVisibilitySuppressed
			&& !bIdleHideNetworkLines
			&& ActiveEditMode != ERoadEditorToolMode::SignalPhase
			&& !IsSignalPanelVisible();
		NetworkLineBatch->SetVisibility(bShouldShow);
	}
}

bool AZoneGraphDrawActor::SetSignalFocusedEdge(const int32 ZoneIndex, const int32 EdgeIndex)
{
	if (SignalFocusedZoneIndex == ZoneIndex
		&& SignalFocusedEdgeIndex == EdgeIndex
		&& (OnSignalFocusedEdgeChanged.IsBound()
			|| (IsValid(SignalFocusedEdgeGridMesh) && SignalFocusedEdgeGridMesh->GetNumSections() > 0)
			|| (IsValid(SignalFocusedEdgeLineBatch) && !SignalFocusedEdgeLineBatch->BatchedLines.IsEmpty())))
	{
		return true;
	}

	ClearSignalFocusedEdge();

	if (GetWorld() == nullptr || RootComponent == nullptr || ZoneIndex < 0 || EdgeIndex < 0)
	{
		return false;
	}

	if (OnSignalFocusedEdgeChanged.IsBound())
	{
		SignalFocusedZoneIndex = ZoneIndex;
		SignalFocusedEdgeIndex = EdgeIndex;
		SyncEdgeMarkerSelection();
		OnSignalFocusedEdgeChanged.Broadcast(ZoneIndex, EdgeIndex);
		return true;
	}

	FZoneGraphStorage CandidateStorage;
	const FZoneGraphStorage* ActiveStorage = nullptr;
	if (!ResolveStorageForSignalPreview(CandidateStorage, ActiveStorage))
	{
		return false;
	}
	const FZoneGraphStorage* DrawStorage = ActiveStorage ? ActiveStorage : &CandidateStorage;

	FVector BarStart = FVector::ZeroVector;
	FVector BarEnd = FVector::ZeroVector;
	FVector InwardFwd = FVector::ForwardVector;
	int32 LaneCount = 1;
	if (!ComputeEntranceEdgeExtent(*DrawStorage, ZoneIndex, EdgeIndex, BarStart, BarEnd, InwardFwd, LaneCount))
	{
		return false;
	}

	// 无程序化道路生成器时的降级路面网格（转换到 Actor 局部坐标避免世界偏移叠加）
	const FVector ZLift(0.0, 0.0, 5.5);
	const FVector FrontOffset = -InwardFwd * 360.0 + ZLift;
	const FVector BackOffset = -InwardFwd * 1460.0 + ZLift;
	const FVector FrontLeft = BarStart + FrontOffset;
	const FVector FrontRight = BarEnd + FrontOffset;
	const FVector BackLeft = BarStart + BackOffset;
	const FVector BackRight = BarEnd + BackOffset;
	const FTransform& ActorXform = GetActorTransform();

	bool bBuiltGridMesh = false;
	if (UMaterialInterface* GridBaseMat = LoadObject<UMaterialInterface>(
		nullptr, TEXT("/Game/Blender2UE/RoadProcedural/Materials/M_Road_SignalEdgeGrid.M_Road_SignalEdgeGrid")))
	{
		SignalFocusedEdgeGridMesh = NewObject<UProceduralMeshComponent>(this);
		if (SignalFocusedEdgeGridMesh != nullptr)
		{
			SignalFocusedEdgeGridMesh->SetupAttachment(RootComponent);
			SignalFocusedEdgeGridMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			SignalFocusedEdgeGridMesh->SetCastShadow(false);
			SignalFocusedEdgeGridMesh->bUseComplexAsSimpleCollision = false;

			constexpr int32 Cols = 4;
			constexpr int32 Rows = 10;
			TArray<FVector> Vertices;
			TArray<int32> Triangles;
			TArray<FVector> Normals;
			TArray<FVector2D> UV0;
			TArray<FColor> Colors;
			TArray<FProcMeshTangent> Tangents;

			Vertices.Reserve((Cols + 1) * (Rows + 1));
			Normals.Reserve((Cols + 1) * (Rows + 1));
			UV0.Reserve((Cols + 1) * (Rows + 1));
			Colors.Reserve((Cols + 1) * (Rows + 1));
			Tangents.Reserve((Cols + 1) * (Rows + 1));

			const FVector UAxisLocal = ActorXform.InverseTransformVectorNoScale((FrontRight - FrontLeft).GetSafeNormal());
			const FVector UpLocal = ActorXform.InverseTransformVectorNoScale(FVector::UpVector).GetSafeNormal();
			const FProcMeshTangent ProcTangent(UAxisLocal, false);
			for (int32 r = 0; r <= Rows; ++r)
			{
				const double VFrac = static_cast<double>(r) / static_cast<double>(Rows);
				const FVector RowLeft = FMath::Lerp(BackLeft, FrontLeft, VFrac);
				const FVector RowRight = FMath::Lerp(BackRight, FrontRight, VFrac);
				for (int32 c = 0; c <= Cols; ++c)
				{
					const double UFrac = static_cast<double>(c) / static_cast<double>(Cols);
					Vertices.Add(ActorXform.InverseTransformPosition(FMath::Lerp(RowLeft, RowRight, UFrac)));
					Normals.Add(UpLocal);
					UV0.Add(FVector2D(static_cast<float>(UFrac), static_cast<float>(VFrac)));
					Colors.Add(FColor::White);
					Tangents.Add(ProcTangent);
				}
			}

			Triangles.Reserve(Cols * Rows * 6);
			for (int32 r = 0; r < Rows; ++r)
			{
				for (int32 c = 0; c < Cols; ++c)
				{
					const int32 V00 = r * (Cols + 1) + c;
					const int32 V10 = V00 + 1;
					const int32 V01 = (r + 1) * (Cols + 1) + c;
					const int32 V11 = V01 + 1;
					Triangles.Add(V00);
					Triangles.Add(V01);
					Triangles.Add(V11);
					Triangles.Add(V00);
					Triangles.Add(V11);
					Triangles.Add(V10);
				}
			}

			SignalFocusedEdgeGridMesh->CreateMeshSection(0, Vertices, Triangles, Normals, UV0, Colors, Tangents, false);
			if (UMaterialInstanceDynamic* GridMID = UMaterialInstanceDynamic::Create(GridBaseMat, SignalFocusedEdgeGridMesh))
			{
				GridMID->SetScalarParameterValue(TEXT("GridCellsU"), FMath::Max(1.0f, static_cast<float>(LaneCount)));
				GridMID->SetScalarParameterValue(TEXT("GridCellsV"), 5.0f);
				SignalFocusedEdgeGridMesh->SetMaterial(0, GridMID);
			}
			else
			{
				SignalFocusedEdgeGridMesh->SetMaterial(0, GridBaseMat);
			}
			SignalFocusedEdgeGridMesh->RegisterComponent();
			bBuiltGridMesh = SignalFocusedEdgeGridMesh->IsRegistered();
			if (!bBuiltGridMesh)
			{
				SignalFocusedEdgeGridMesh->DestroyComponent();
				SignalFocusedEdgeGridMesh = nullptr;
			}
		}
	}

	if (!bBuiltGridMesh)
	{
		// Fallback：绿色路面线格投影（未加载材质资产时降级兜底）
		SignalFocusedEdgeLineBatch = NewObject<ULineBatchComponent>(this);
		if (SignalFocusedEdgeLineBatch == nullptr)
		{
			return false;
		}
		SignalFocusedEdgeLineBatch->SetupAttachment(RootComponent);

		FZGVisualizeSettings FocusSettings = DrawSettings;
		FocusSettings.WorldZOffset += 8.0f;

		FZGVisualizeLineRenderer FocusRenderer;
		FocusRenderer.Initialize(SignalFocusedEdgeLineBatch);
		const uint32 BatchID = FZGVisualizeBatchID::ForEdge(ZoneIndex, EdgeIndex);

		const FLinearColor GridEdgeColor(0.06f, 0.92f, 0.50f, 0.98f);
		const FLinearColor GridCellColor(0.18f, 0.98f, 0.68f, 0.72f);
		FocusRenderer.DrawStopBar(FrontLeft, FrontRight, GridEdgeColor, 9.0f, BatchID, FocusSettings);
		FocusRenderer.DrawStopBar(FrontRight, BackRight, GridEdgeColor, 6.0f, BatchID, FocusSettings);
		FocusRenderer.DrawStopBar(BackRight, BackLeft, GridEdgeColor, 5.0f, BatchID, FocusSettings);
		FocusRenderer.DrawStopBar(BackLeft, FrontLeft, GridEdgeColor, 6.0f, BatchID, FocusSettings);

		const int32 GridCols = FMath::Max(2, LaneCount * 2);
		for (int32 c = 1; c < GridCols; ++c)
		{
			const double Alpha = static_cast<double>(c) / static_cast<double>(GridCols);
			FocusRenderer.DrawStopBar(FMath::Lerp(BackLeft, BackRight, Alpha), FMath::Lerp(FrontLeft, FrontRight, Alpha), GridCellColor, 3.0f, BatchID, FocusSettings);
		}
		for (int32 r = 1; r < 6; ++r)
		{
			const double Alpha = static_cast<double>(r) / 6.0;
			FocusRenderer.DrawStopBar(FMath::Lerp(BackLeft, FrontLeft, Alpha), FMath::Lerp(BackRight, FrontRight, Alpha), GridCellColor, 3.0f, BatchID, FocusSettings);
		}

		if (SignalFocusedEdgeLineBatch->BatchedLines.IsEmpty())
		{
			ClearSignalFocusedEdge();
			return false;
		}

		SignalFocusedEdgeLineBatch->RegisterComponent();
		if (!SignalFocusedEdgeLineBatch->IsRegistered())
		{
			ClearSignalFocusedEdge();
			return false;
		}

		bSignalFocusedEdgeBlinkOn = true;
		SignalFocusedEdgeLineBatch->SetVisibility(true);
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().SetTimer(
				SignalEdgeBlinkTimer,
				this,
				&AZoneGraphDrawActor::HandleSignalEdgeBlinkTimer,
				0.35f,
				true);
		}
	}

	SignalFocusedZoneIndex = ZoneIndex;
	SignalFocusedEdgeIndex = EdgeIndex;
	SyncEdgeMarkerSelection();
	OnSignalFocusedEdgeChanged.Broadcast(ZoneIndex, EdgeIndex);
	return true;
}

void AZoneGraphDrawActor::ClearSignalFocusedEdge()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(SignalEdgeBlinkTimer);
	}
	if (IsValid(SignalFocusedEdgeGridMesh))
	{
		SignalFocusedEdgeGridMesh->DestroyComponent();
	}
	SignalFocusedEdgeGridMesh = nullptr;
	if (IsValid(SignalFocusedEdgeLineBatch))
	{
		SignalFocusedEdgeLineBatch->DestroyComponent();
	}
	SignalFocusedEdgeLineBatch = nullptr;
	const bool bHadFocus = (SignalFocusedZoneIndex != INDEX_NONE || SignalFocusedEdgeIndex != INDEX_NONE);
	SignalFocusedZoneIndex = INDEX_NONE;
	SignalFocusedEdgeIndex = INDEX_NONE;
	bSignalFocusedEdgeBlinkOn = true;
	if (bHadFocus)
	{
		SyncEdgeMarkerSelection();
		OnSignalFocusedEdgeChanged.Broadcast(INDEX_NONE, INDEX_NONE);
	}
}

int32 AZoneGraphDrawActor::GetSignalFocusedEdgeLineCount() const
{
	if (IsValid(SignalFocusedEdgeGridMesh) && SignalFocusedEdgeGridMesh->GetNumSections() > 0)
	{
		if (const FProcMeshSection* Sec = SignalFocusedEdgeGridMesh->GetProcMeshSection(0))
		{
			return Sec->ProcVertexBuffer.Num();
		}
	}
	if (IsValid(SignalFocusedEdgeLineBatch) && !SignalFocusedEdgeLineBatch->BatchedLines.IsEmpty())
	{
		return SignalFocusedEdgeLineBatch->BatchedLines.Num();
	}
	if (SignalFocusedZoneIndex != INDEX_NONE && SignalFocusedEdgeIndex != INDEX_NONE && OnSignalFocusedEdgeChanged.IsBound())
	{
		return 1;
	}
	return 0;
}

void AZoneGraphDrawActor::HandleSignalEdgeBlinkTimer()
{
	if (!IsValid(SignalFocusedEdgeLineBatch))
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(SignalEdgeBlinkTimer);
		}
		return;
	}
	bSignalFocusedEdgeBlinkOn = !bSignalFocusedEdgeBlinkOn;
	SignalFocusedEdgeLineBatch->SetVisibility(bSignalFocusedEdgeBlinkOn);
}

bool AZoneGraphDrawActor::ResolveStorageForSignalPreview(FZoneGraphStorage& OutCandidateStorage, const FZoneGraphStorage*& OutActiveStorage) const
{
	OutActiveStorage = nullptr;
	if (bHasEditDraft && !EditDraftSnapshots.IsEmpty())
	{
		FString IgnoreError;
		if (FRoadNetworkRebuilder::TryRebuild(EditDraftSnapshots, OutCandidateStorage, IgnoreError))
		{
			return true;
		}
	}
	if (ZoneGraphData.IsValid())
	{
		OutActiveStorage = &ZoneGraphData->GetStorage();
		return true;
	}
	return false;
}

void AZoneGraphDrawActor::FocusCameraOnEdge(const int32 ZoneIndex, const int32 EdgeIndex)
{
	UWorld* World = GetWorld();
	if (World == nullptr || !World->IsGameWorld() || World->bIsTearingDown || !IsEdgePanelVisible()
		|| PanelZoneIndex != ZoneIndex || PanelEdgeIndex != EdgeIndex)
	{
		return;
	}
	APlayerController* PlayerController = EdgeListWidget ? EdgeListWidget->GetOwningPlayer() : UGameplayStatics::GetPlayerController(this, 0);
	const FZGVisualizeZoneEntry* Zone = FindZoneEntry(ZoneIndex);
	const FZGVisualizeEdgeEntry* Edge = Zone != nullptr ? FindEdgeEntry(*Zone, EdgeIndex) : nullptr;
	if (Edge == nullptr || PlayerController == nullptr || !PlayerController->IsLocalPlayerController()
		|| PlayerController->PlayerCameraManager == nullptr)
	{
		return;
	}

	FVector Entrance = Edge->Anchor;
	FVector EntranceDirection = Edge->Direction;
	if (ZoneGraphData.IsValid())
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		const TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		if (Snapshots.IsValidIndex(SnapshotIndex))
		{
			const FZoneShapeSnapshot& Snapshot = Snapshots[SnapshotIndex];
			const TArray<FZoneShapePoint>& Points = GetSnapshotPoints(Snapshot);
			if (Points.IsValidIndex(EdgeIndex))
			{
				Entrance = Snapshot.Transform.TransformPosition(Points[EdgeIndex].Position);
				EntranceDirection = Snapshot.Transform.TransformVector(Points[EdgeIndex].Rotation.Vector());
			}
		}
	}
	const FVector TowardCenter = (Zone->Center - Entrance).GetSafeNormal2D();
	FVector Inward = EntranceDirection.GetSafeNormal2D();
	if (!TowardCenter.IsNearlyZero() && FVector::DotProduct(Inward, TowardCenter) <= 0.0)
	{
		Inward = TowardCenter;
	}
	if (Inward.IsNearlyZero())
	{
		return;
	}
	if (RoadCameraHandler.IsBound())
	{
		FRoadCameraRequest Request;
		Request.Action = ERoadCameraAction::FocusEntrance;
		Request.ZoneIndex = ZoneIndex;
		Request.EdgeIndex = EdgeIndex;
		Request.Center = Zone->Center;
		Request.Entrance = Entrance;
		Request.Inward = Inward;
		RoadCameraHandler.Execute(Request);
		return;
	}
	const FVector Location = Entrance - Inward * FMath::Max(EdgeFocusDistance, 1.0f)
		+ FVector::UpVector * FMath::Max(EdgeFocusHeight, 0.0f);
	const FRotator Rotation = (Zone->Center - Location).Rotation();
	if (Location.ContainsNaN() || Rotation.ContainsNaN())
	{
		return;
	}

	if (IsValid(EdgeFocusCamera) && EdgeFocusController.Get() != PlayerController)
	{
		ReleaseEdgeFocusCamera();
	}
	if (!IsValid(EdgeFocusCamera))
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Owner = this;
		SpawnParameters.ObjectFlags |= RF_Transient;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		EdgeFocusCamera = World->SpawnActor<ACameraActor>(Location, Rotation, SpawnParameters);
		if (EdgeFocusCamera == nullptr)
		{
			return;
		}
	}
	else
	{
		EdgeFocusCamera->SetActorLocationAndRotation(Location, Rotation);
	}
	if (PlayerController->GetViewTarget() != EdgeFocusCamera)
	{
		EdgeFocusController = PlayerController;
		PreviousEdgeViewTarget = PlayerController->GetViewTarget();
		PlayerController->SetViewTarget(EdgeFocusCamera);
	}
}

void AZoneGraphDrawActor::ReleaseEdgeFocusCamera()
{
	if (IsValid(EdgeFocusCamera) && GetWorld() != nullptr && !GetWorld()->bIsTearingDown)
	{
		APlayerController* PlayerController = EdgeFocusController.Get();
		if (PlayerController != nullptr && PlayerController->GetViewTarget() == EdgeFocusCamera)
		{
			AActor* PreviousTarget = PreviousEdgeViewTarget.Get();
			PlayerController->SetViewTarget(PreviousTarget != nullptr ? PreviousTarget : PlayerController->GetPawnOrSpectator());
		}
		EdgeFocusCamera->Destroy();
	}
	EdgeFocusCamera = nullptr;
	EdgeFocusController.Reset();
	PreviousEdgeViewTarget.Reset();
}

bool AZoneGraphDrawActor::GetViewCameraPOV(FVector& OutLocation, FRotator& OutRotation, float& OutFOVDegrees, float& OutAspectRatio) const
{
	const UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return false;
	}

	// 只有在游戏世界里才有玩家相机可用。
	if (!World->IsGameWorld())
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: the scan needs a player camera, so it only works in PIE or in a running game."));
		return false;
	}

	const APlayerCameraManager* CameraManager = UGameplayStatics::GetPlayerCameraManager(this, 0);
	if (CameraManager == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no player camera manager for the local player."));
		return false;
	}

	const FMinimalViewInfo& POV = CameraManager->GetCameraCacheView();
	OutLocation = POV.Location;
	OutRotation = POV.Rotation;
	OutFOVDegrees = POV.FOV;
	OutAspectRatio = POV.AspectRatio > 0.0f ? POV.AspectRatio : (16.0f / 9.0f);

	return true;
}

void AZoneGraphDrawActor::ComputeViewBoundsPoints(const FVector& ViewLocation, const FRotator& ViewRotation, const float FOVDegrees, const float AspectRatio, const float ReferenceZ, TArray<FVector>& OutPoints) const
{
	OutPoints.Reset(4);

	const float HalfFOVHorizontal = FMath::DegreesToRadians(FMath::Clamp(FOVDegrees, 1.0f, 170.0f) * 0.5f);
	const float HalfFOVVertical = FMath::Atan(FMath::Tan(HalfFOVHorizontal) / FMath::Max(AspectRatio, KINDA_SMALL_NUMBER));
	const float HalfYawDegrees = FMath::RadiansToDegrees(HalfFOVHorizontal);
	const float HalfPitchDegrees = FMath::RadiansToDegrees(HalfFOVVertical);

	const float YawSigns[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
	const float PitchSigns[4] = { 1.0f, 1.0f, -1.0f, -1.0f };

	for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
	{
		const FRotator CornerRotation(ViewRotation.Pitch + PitchSigns[CornerIndex] * HalfPitchDegrees,
			ViewRotation.Yaw + YawSigns[CornerIndex] * HalfYawDegrees, ViewRotation.Roll);
		const FVector Direction = CornerRotation.Vector();

		const double DistanceToPlane = (ReferenceZ - ViewLocation.Z) / Direction.Z;
		const float Distance = (FMath::Abs(Direction.Z) > KINDA_SMALL_NUMBER && DistanceToPlane > 0.0)
			? FMath::Min((float)DistanceToPlane, MaxScanDistance)
			: MaxScanDistance;

		// 故意压平到同一高度：查询随后会按 Height 在垂直方向扩这个包围盒，
		// 而接近或高于地平线的视线交点会跑到无穷远。
		FVector Point = ViewLocation + Direction * Distance;
		Point.Z = ReferenceZ;
		OutPoints.Add(Point);
	}
}

void AZoneGraphDrawActor::SetDrawStyle(const EZGVisualizeDrawStyle NewStyle)
{
	DrawSettings.ApplyStylePreset(NewStyle);
	if (CandidatePreviewLineBatch != nullptr)
	{
		ClearCandidatePreview();
		OnEditDraftChanged.Broadcast();
	}

	if (bVisualizationEnabled)
	{
		// 只改了图层，缓存模型依然有效。
		RedrawLines();
	}
}

void AZoneGraphDrawActor::SetLayerEnabled(const EZGVisualizeLayer Layer, const bool bEnabled)
{
	DrawSettings.SetLayer(Layer, bEnabled);
	if (CandidatePreviewLineBatch != nullptr)
	{
		ClearCandidatePreview();
		OnEditDraftChanged.Broadcast();
	}

	if (bVisualizationEnabled)
	{
		RedrawLines();
	}
}

void AZoneGraphDrawActor::SetColorMode(const EZGVisualizeColorMode NewColorMode)
{
	DrawSettings.ColorMode = NewColorMode;
	if (CandidatePreviewLineBatch != nullptr)
	{
		ClearCandidatePreview();
		OnEditDraftChanged.Broadcast();
	}

	if (bVisualizationEnabled)
	{
		RedrawLines();
	}
}

void AZoneGraphDrawActor::GetCachedZoneCounts(int32& OutZoneCount, int32& OutIntersectionCount) const
{
	OutZoneCount = ZoneEntries.Num();
	OutIntersectionCount = 0;

	for (const FZGVisualizeZoneEntry& Entry : ZoneEntries)
	{
		if (Entry.bIsIntersection)
		{
			++OutIntersectionCount;
		}
	}
}

bool AZoneGraphDrawActor::SelectIntersection(const int32 ZoneIndex)
{
	if (FindZoneEntry(ZoneIndex) == nullptr)
	{
		return false;
	}

	const int32 PreviousZoneIndex = SelectedZoneIndex;
	const int32 PreviousEdgeIndex = SelectedEdgeIndex;

	if (PreviousZoneIndex == ZoneIndex && PreviousEdgeIndex == INDEX_NONE)
	{
		return true;
	}

	SelectedZoneIndex = ZoneIndex;
	SelectedEdgeIndex = INDEX_NONE;

	ApplySelectionToLines(PreviousZoneIndex, PreviousEdgeIndex);
	OnSelectionChanged.Broadcast(SelectedZoneIndex, SelectedEdgeIndex);
	SyncMarkerSelection();

	return true;
}

bool AZoneGraphDrawActor::SelectEdge(const int32 ZoneIndex, const int32 EdgeIndex)
{
	const FZGVisualizeZoneEntry* Zone = FindZoneEntry(ZoneIndex);
	if (Zone == nullptr || FindEdgeEntry(*Zone, EdgeIndex) == nullptr)
	{
		return false;
	}

	// 面板可能刚被关掉，所以这里无条件显示一次（幂等）。
	// 不能挪到下面"同一条边"的早退之后 —— 那样关掉面板后再点同一个边图标就弹不出来了。
	ShowEdgePanel(ZoneIndex, EdgeIndex);

	const int32 PreviousZoneIndex = SelectedZoneIndex;
	const int32 PreviousEdgeIndex = SelectedEdgeIndex;

	if (PreviousZoneIndex == ZoneIndex && PreviousEdgeIndex == EdgeIndex)
	{
		return true;
	}

	SelectedZoneIndex = ZoneIndex;
	SelectedEdgeIndex = EdgeIndex;

	ApplySelectionToLines(PreviousZoneIndex, PreviousEdgeIndex);
	OnSelectionChanged.Broadcast(SelectedZoneIndex, SelectedEdgeIndex);
	SyncMarkerSelection();
	SyncEdgeMarkerSelection();

	return true;
}

void AZoneGraphDrawActor::ClearSelection()
{
	if (SelectedZoneIndex == INDEX_NONE && SelectedEdgeIndex == INDEX_NONE)
	{
		return;
	}

	const int32 PreviousZoneIndex = SelectedZoneIndex;
	const int32 PreviousEdgeIndex = SelectedEdgeIndex;

	SelectedZoneIndex = INDEX_NONE;
	SelectedEdgeIndex = INDEX_NONE;

	ApplySelectionToLines(PreviousZoneIndex, PreviousEdgeIndex);
	OnSelectionChanged.Broadcast(SelectedZoneIndex, SelectedEdgeIndex);
	SyncMarkerSelection();
	SyncEdgeMarkerSelection();

	// 没有选中的边了，车道面板也就没有内容可显示。
	HideEdgePanel();
}

bool AZoneGraphDrawActor::GetZoneEdges(const int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges) const
{
	return GetZoneEdgesInternal(ZoneIndex, OutEdges, false);
}

bool AZoneGraphDrawActor::GetEditingZoneEdges(const int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges) const
{
	return GetZoneEdgesInternal(ZoneIndex, OutEdges, true);
}

bool AZoneGraphDrawActor::GetZoneEdgesInternal(const int32 ZoneIndex, TArray<FZGVisualizeEdgeEntry>& OutEdges, const bool bUseDraft) const
{
	OutEdges.Reset();
	if (!ZoneGraphData.IsValid())
	{
		return false;
	}

	const FZGVisualizeZoneEntry* Zone = FindZoneEntry(ZoneIndex);
	if (Zone == nullptr)
	{
		return false;
	}

	OutEdges = Zone->Edges;

	// 转向是可以在面板上直接改的，RebuildModel() 缓存的那份随时会过期，
	// 所以统一在这里按当前存储现刷一遍，保证出去的数据总是最新的。
	if (ZoneGraphData.IsValid())
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();

		// 物理入口车道（Slot）列表来自作者层快照，不是 storage ——
		// storage 里只有连接路径，同一物理车道会分叉成多条（直行/左转/右转各一条）。
		const bool bShowingDraft = bUseDraft && bHasEditDraft && EditSourceData.Get() == ZoneGraphData.Get();
		const TArray<FZoneShapeSnapshot>& Snapshots = bShowingDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		const FZoneShapeSnapshot* Snapshot = Snapshots.IsValidIndex(SnapshotIndex) ? &Snapshots[SnapshotIndex] : nullptr;
		const bool bShowingCandidate = bShowingDraft && bHasCandidateSlotConnections;
		const bool bUseActiveConnections = !bShowingCandidate && (!bShowingDraft || !bHasProfileEditDraft);

		const bool bCollectAllowedProfiles = IsApproachChannelizationActive();
		TArray<FZoneShapeSnapshot> ChannelizationBaseForQuery;
		TArray<FZoneLaneProfile> SettingsProfiles;
		if (bCollectAllowedProfiles)
		{
			TMap<TPair<int32, int32>, FGuid> DummyOverrides;
			ResolveChannelizationWorkingBaseLocked(ChannelizationBaseForQuery, DummyOverrides, false);
			if (const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>())
			{
				SettingsProfiles = Settings->GetLaneProfiles();
			}
		}

		for (FZGVisualizeEdgeEntry& Edge : OutEdges)
		{
			Edge.LaneTurnTypes.Reset(Edge.Lanes.Num());
			TMap<int32, FSlotConnections> ConnectionsBySlot;

			for (const int32 LaneIndex : Edge.Lanes)
			{
				if (!Storage.Lanes.IsValidIndex(LaneIndex))
				{
					Edge.LaneTurnTypes.Add(FZoneLaneSlotType::Straight);
					continue;
				}
				const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
				Edge.LaneTurnTypes.Add(Lane.TurnType);
				if (bUseActiveConnections)
				{
					FSlotConnections& Connections = ConnectionsBySlot.FindOrAdd(Lane.SourceSlotIndex);
					++Connections.Count;
					Connections.Turns |= GetConnectedTurn(Storage, Lane, Snapshot);
				}
			}

			Edge.CurrentProfileID.Invalidate();
			Edge.CurrentProfileName.Reset();
			if (Snapshot != nullptr && Snapshot->LaneProfiles.IsValidIndex(Edge.EdgeIndex))
			{
				// 显示用的是原始 profile（未应用反向）—— 用户在下拉框里选的就是这一份。
				const FZoneLaneProfile& RawProfile = Snapshot->LaneProfiles[Edge.EdgeIndex];
				Edge.CurrentProfileID = RawProfile.ID;
				Edge.CurrentProfileName = RawProfile.Name.ToString();
			}

			Edge.AllowedProfileIDs.Reset();
			if (bCollectAllowedProfiles && Snapshot != nullptr && !SettingsProfiles.IsEmpty())
			{
				TArray<FZoneLaneProfile> CompatibleProfiles;
				if (FRoadChannelizationSplitter::QueryAvailableChannelizationProfiles(
						ChannelizationBaseForQuery, ZoneIndex, Edge.EdgeIndex, SettingsProfiles, CompatibleProfiles, BuildChannelizationConfig())
					&& !CompatibleProfiles.IsEmpty())
				{
					for (const FZoneLaneProfile& Cand : CompatibleProfiles)
					{
						Edge.AllowedProfileIDs.Add(Cand.ID);
					}
				}
			}

			Edge.Slots.Reset();
			if (Snapshot != nullptr && Snapshot->Points.IsValidIndex(Edge.EdgeIndex))
			{
				// 入口车道数由**该点 lane profile 里 Forward 方向的车道数**决定 ——
				// 这正是烘焙时 BuildLanesBetweenPoints 往 SourceSlots 里塞的口径。
				// 不能用 SlotTypes[...].LaneSlots.Num()：那是作者配的约束条数，
				// 可以少于实际车辆数（越界分支）或多于（多余条目用不上）。
				const int32 ForwardLaneCount = GetIncomingSlotCount(*Snapshot, Edge.EdgeIndex);

				const TArray<FSlotInfor>* LaneSlots = Snapshot->SlotTypes.IsValidIndex(Edge.EdgeIndex)
					? &Snapshot->SlotTypes[Edge.EdgeIndex].LaneSlots
					: nullptr;

				// 面向路口从左向右递增编号（最左侧为 1 号）；底层 SlotIndex 仍保持从右向左 0-based 以匹配 ZoneGraph 烘焙槽位。
				for (int32 DisplayIndex = 1; DisplayIndex <= ForwardLaneCount; ++DisplayIndex)
				{
					const int32 SlotIndex = ForwardLaneCount - DisplayIndex;
					FZGVisualizeSlotEntry& SlotEntry = Edge.Slots.AddDefaulted_GetRef();
					SlotEntry.SlotIndex = SlotIndex;
					SlotEntry.DisplayIndex = DisplayIndex;
					SlotEntry.bConfigured = LaneSlots != nullptr && LaneSlots->IsValidIndex(SlotIndex)
						&& (*LaneSlots)[SlotIndex].bIsConfigured;
					if (SlotEntry.bConfigured)
					{
						const FSlotInfor& SlotInfo = (*LaneSlots)[SlotIndex];
						SlotEntry.SlotType = SlotInfo.GetPresetType();
						SlotEntry.AllowedTurns = SlotInfo.AllowedTurns;
						SlotEntry.bUseCustomDestination = SlotInfo.bUseCustomDestination;
					}
					const FSlotConnections Connections = bShowingCandidate
						? CandidateSlotConnections.FindRef(FIntVector(ZoneIndex, Edge.EdgeIndex, SlotIndex))
						: ConnectionsBySlot.FindRef(SlotIndex);
					SlotEntry.ConnectedTurns = Connections.Turns;
					SlotEntry.bCandidateLaneCount = bShowingCandidate;
					SlotEntry.LaneCount = bShowingDraft && !bShowingCandidate ? INDEX_NONE : Connections.Count;
				}
			}
			else
			{
				// 拿不到 Snapshot 时面板会显示 0 条车道。明确报出来，别让它静默成空面板。
				UE_LOG(LogTemp, Warning,
					TEXT("AZoneGraphDrawActor: zone %d edge %d 的快照里没有对应的点或 profile，面板将不显示车道。"),
					ZoneIndex, Edge.EdgeIndex);
			}
		}
	}
	else
	{
		// 拿不到存储时给个等长的兜底数组。否则面板会因为两条平行数组长度对不上
		// 而一条车道行都不显示，还是静默的，很难查。
		const bool bCollectAllowedProfiles = IsApproachChannelizationActive();
		TArray<FZoneShapeSnapshot> ChannelizationBaseForQuery;
		TArray<FZoneLaneProfile> SettingsProfiles;
		if (bCollectAllowedProfiles)
		{
			TMap<TPair<int32, int32>, FGuid> DummyOverrides;
			ResolveChannelizationWorkingBaseLocked(ChannelizationBaseForQuery, DummyOverrides, false);
			if (const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>())
			{
				SettingsProfiles = Settings->GetLaneProfiles();
			}
		}

		for (FZGVisualizeEdgeEntry& Edge : OutEdges)
		{
			Edge.LaneTurnTypes.Init(FZoneLaneSlotType::Straight, Edge.Lanes.Num());
		}
	}

	return true;
}

bool AZoneGraphDrawActor::SetLaneTurnType(const int32 LaneIndex, const FZoneLaneSlotType NewType)
{
	if (!IsInGameThread() || !ZoneGraphData.IsValid() || (bHasEditDraft && EditSourceData.Get() != ZoneGraphData.Get()))
	{
		return false;
	}
	if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		return false;
	}
	if (bHasProfileEditDraft)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: commit the pending profile edit before editing a lane."));
		return false;
	}

	FSlotInfor Preset;
	if (!Preset.SetPresetType(NewType))
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: %d is not a usable FZoneLaneSlotType, ignoring."), (int32)NewType);
		return false;
	}

	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		if (bHasEditDraft && !IsEditBaseCurrentLocked())
		{
			return false;
		}

		const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();
		if (!Storage.Lanes.IsValidIndex(LaneIndex))
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: lane %d is out of range, cannot set its turn type."), LaneIndex);
			return false;
		}

		const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];

		const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, Lane.ZoneIndex);
		if (SnapshotIndex == INDEX_NONE)
		{
			int32 FilledZoneIndexCount = 0;
			for (const FZoneShapeSnapshot& Snapshot : Snapshots)
			{
				FilledZoneIndexCount += (Snapshot.ZoneIndex != INDEX_NONE) ? 1 : 0;
			}

			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: 找不到 zone %d 对应的形状快照（lane %d）。快照数 %d，其中已填 ZoneIndex 的 %d 个。"),
				Lane.ZoneIndex, LaneIndex, Snapshots.Num(), FilledZoneIndexCount);
			UE_LOG(LogTemp, Warning,
				TEXT("  快照数为 0 → 该 AZoneGraphData 没有快照，需在编辑器里 Build > Build ZoneGraph。")
				TEXT("  快照数非 0 但 ZoneIndex 全为 -1 → 快照早于该字段，重新烘焙即可。")
				TEXT("  其它情况 → 该 zone 可能由被跳过的形状产生（空 SlotTypes）。"));
			return false;
		}

		FZoneShapeSnapshot Snapshot = Snapshots[SnapshotIndex];
		if (!Snapshot.SlotTypes.IsValidIndex(Lane.StartEntryId)
			|| !Snapshot.SlotTypes[Lane.StartEntryId].LaneSlots.IsValidIndex(Lane.SourceSlotIndex))
		{
			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: zone %d entry %d slot %d out of range (lane %d), cannot write."),
				Lane.ZoneIndex, Lane.StartEntryId, Lane.SourceSlotIndex, LaneIndex);
			return false;
		}

		Snapshot.SlotTypes[Lane.StartEntryId].LaneSlots[Lane.SourceSlotIndex].SetPresetType(NewType);
		BeginEditDraftLocked();
		EditDraftSnapshots[SnapshotIndex] = MoveTemp(Snapshot);
		RecordEditedSlot(SnapshotIndex, Lane.StartEntryId, Lane.SourceSlotIndex);
	}

	NotifyDraftChanged();
	UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: lane %d turn type set to %s."), LaneIndex, *SlotTypeToString(NewType));

	return true;
}

bool AZoneGraphDrawActor::SetSlotTurnType(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	if (!IsInGameThread() || !ZoneGraphData.IsValid() || (bHasEditDraft && EditSourceData.Get() != ZoneGraphData.Get()))
	{
		return false;
	}
	if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		return false;
	}
	FSlotInfor Preset;
	if (!Preset.SetPresetType(NewType))
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: %d is not a usable FZoneLaneSlotType, ignoring."), (int32)NewType);
		return false;
	}

	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		if (bHasEditDraft && !IsEditBaseCurrentLocked())
		{
			return false;
		}
		const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		if (SnapshotIndex == INDEX_NONE)
		{
			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: 找不到 zone %d 对应的形状快照，无法写入入口 %d 槽 %d。"), ZoneIndex, EntryId, SlotIndex);
			return false;
		}

		FZoneShapeSnapshot Snapshot = Snapshots[SnapshotIndex];
		if (!Snapshot.SetSlotTypeForEntry(EntryId, SlotIndex, NewType))
		{
			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: zone %d entry %d slot %d is invalid for its lane profile, cannot write."),
				ZoneIndex, EntryId, SlotIndex);
			return false;
		}
		BeginEditDraftLocked();
		EditDraftSnapshots[SnapshotIndex] = MoveTemp(Snapshot);
		RecordEditedSlot(SnapshotIndex, EntryId, SlotIndex);
	}
	NotifyDraftChanged();
	return true;
}

bool AZoneGraphDrawActor::SetSlotTurnMask(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const int32 TurnMask)
{
	if (!IsInGameThread() || !ZoneGraphData.IsValid() || (bHasEditDraft && EditSourceData.Get() != ZoneGraphData.Get())
		|| !FSlotInfor::IsValidTurnMask(TurnMask))
	{
		return false;
	}
	if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		return false;
	}
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		if (bHasEditDraft && !IsEditBaseCurrentLocked())
		{
			return false;
		}
		const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		if (!Snapshots.IsValidIndex(SnapshotIndex))
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: cannot set turn mask for zone %d entry %d slot %d."), ZoneIndex, EntryId, SlotIndex);
			return false;
		}
		FZoneShapeSnapshot Snapshot = Snapshots[SnapshotIndex];
		if (!Snapshot.SetSlotTurnMaskForEntry(EntryId, SlotIndex, TurnMask))
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: cannot set turn mask for zone %d entry %d slot %d."), ZoneIndex, EntryId, SlotIndex);
			return false;
		}
		BeginEditDraftLocked();
		EditDraftSnapshots[SnapshotIndex] = MoveTemp(Snapshot);
		RecordEditedSlot(SnapshotIndex, EntryId, SlotIndex);
	}
	NotifyDraftChanged();
	return true;
}

void AZoneGraphDrawActor::GetAvailableLaneProfiles(TArray<FGuid>& OutIDs, TArray<FString>& OutNames) const
{
	OutIDs.Reset();
	OutNames.Reset();

	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	if (Settings == nullptr)
	{
		return;
	}

	for (const FZoneLaneProfile& Profile : Settings->GetLaneProfiles())
	{
		OutIDs.Add(Profile.ID);
		OutNames.Add(Profile.Name.ToString());
	}
}

bool AZoneGraphDrawActor::IsApproachChannelizationActive() const
{
	const int32 CVarMode = CVarRoadEditApproachChannelization.GetValueOnGameThread();
	if (CVarMode == 0)
	{
		return false;
	}
	if (CVarMode == 1)
	{
		return true;
	}
	return bEnableApproachChannelization;
}

FRoadChannelizationConfig AZoneGraphDrawActor::BuildChannelizationConfig() const
{
	FRoadChannelizationConfig Config;
	Config.ApproachLengthCm = FMath::Max(300.0f, ChannelizationApproachLengthCm);
	Config.TransitionLengthCm = FMath::Max(300.0f, ChannelizationTransitionLengthCm);
	Config.MinFixedTrunkLengthCm = FMath::Max(200.0f, ChannelizationMinFixedTrunkLengthCm);
	return Config;
}

void AZoneGraphDrawActor::ClearPersistentChannelizationState()
{
	PersistentChannelizationBaseSnapshots.Reset();
	PersistentChannelizationOverrides.Reset();
	PersistentChannelizationSourceData.Reset();
	PersistentChannelizationPublishedSnapshotCount = INDEX_NONE;
}

void AZoneGraphDrawActor::ResolveChannelizationWorkingBaseLocked(
	TArray<FZoneShapeSnapshot>& OutBaseSnapshots,
	TMap<TPair<int32, int32>, FGuid>& OutOverrides,
	const bool bSyncSlotsFromActiveOrDraft) const
{
	const bool bDraftActiveForData = bHasEditDraft && EditSourceData.Get() == ZoneGraphData.Get();
	if (bDraftActiveForData && !ChannelizationBaseSnapshots.IsEmpty())
	{
		OutBaseSnapshots = ChannelizationBaseSnapshots;
		OutOverrides = ChannelizationOverridesByEdge;
	}
	else if (!PersistentChannelizationBaseSnapshots.IsEmpty()
		&& PersistentChannelizationSourceData.Get() == ZoneGraphData.Get()
		&& ZoneGraphData.IsValid()
		&& ZoneGraphData->GetShapeSnapshots().Num() == PersistentChannelizationPublishedSnapshotCount)
	{
		OutBaseSnapshots = PersistentChannelizationBaseSnapshots;
		OutOverrides = PersistentChannelizationOverrides;
	}
	else
	{
		OutBaseSnapshots = bDraftActiveForData ? EditBaseSnapshots : ZoneGraphData->GetShapeSnapshots();
		OutOverrides.Reset();
	}

	if (bSyncSlotsFromActiveOrDraft && ZoneGraphData.IsValid())
	{
		const TArray<FZoneShapeSnapshot>& LatestSnapshots = bDraftActiveForData
			? EditDraftSnapshots
			: ZoneGraphData->GetShapeSnapshots();
		const int32 SyncCount = FMath::Min(OutBaseSnapshots.Num(), LatestSnapshots.Num());
		for (int32 Idx = 0; Idx < SyncCount; ++Idx)
		{
			if (OutBaseSnapshots[Idx].ShapeType == FZoneShapeType::Polygon
				&& !OutBaseSnapshots[Idx].IsTransitionPolygon()
				&& LatestSnapshots[Idx].ShapeType == FZoneShapeType::Polygon)
			{
				OutBaseSnapshots[Idx].SlotTypes = LatestSnapshots[Idx].SlotTypes;
			}
		}
	}
}

bool AZoneGraphDrawActor::GetAvailableChannelizationProfilesForEdge(
	const int32 ZoneIndex,
	const int32 EdgeIndex,
	TArray<FGuid>& OutIDs,
	TArray<FString>& OutNames) const
{
	OutIDs.Reset();
	OutNames.Reset();

	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	if (Settings == nullptr || !ZoneGraphData.IsValid())
	{
		return false;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	TArray<FZoneShapeSnapshot> WorkingBase;
	TMap<TPair<int32, int32>, FGuid> DummyOverrides;
	ResolveChannelizationWorkingBaseLocked(WorkingBase, DummyOverrides, false);

	const TArray<FZoneLaneProfile>& AllProfiles = Settings->GetLaneProfiles();
	TArray<FZoneLaneProfile> CompatibleProfiles;
	if (!FRoadChannelizationSplitter::QueryAvailableChannelizationProfiles(
			WorkingBase, ZoneIndex, EdgeIndex, AllProfiles, CompatibleProfiles, BuildChannelizationConfig()))
	{
		return false;
	}

	for (const FZoneLaneProfile& Profile : CompatibleProfiles)
	{
		OutIDs.Add(Profile.ID);
		OutNames.Add(Profile.Name.ToString());
	}
	return true;
}

bool AZoneGraphDrawActor::SetEdgeChannelizationProfile(const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
{
	if (!IsInGameThread())
	{
		return false;
	}
	LastProfileConflict.Reset();
	if (!ZoneGraphData.IsValid() || (bHasEditDraft && EditSourceData.Get() != ZoneGraphData.Get()))
	{
		return false;
	}
	if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		return false;
	}
	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	const FZoneLaneProfile* NewProfile = Settings != nullptr ? Settings->GetLaneProfileByID(ProfileID) : nullptr;
	if (NewProfile == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: 找不到 ID 为 %s 的 lane profile。"), *ProfileID.ToString());
		return false;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	if (bHasEditDraft && !IsEditBaseCurrentLocked())
	{
		return false;
	}

	TArray<FZoneShapeSnapshot> WorkingBase;
	TMap<TPair<int32, int32>, FGuid> NextOverrides;
	ResolveChannelizationWorkingBaseLocked(WorkingBase, NextOverrides, true);

	const int32 TargetSnapIdx = FindSnapshotIndexByZone(WorkingBase, ZoneIndex);
	if (TargetSnapIdx == INDEX_NONE)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: zone %d 没有形状快照，无法设置局部渠化 profile。"), ZoneIndex);
		return false;
	}

	NextOverrides.Add(TPair<int32, int32>(ZoneIndex, EdgeIndex), ProfileID);

	TArray<FRoadEdgeChannelizationOverride> OverrideArray;
	OverrideArray.Reserve(NextOverrides.Num());
	for (const TPair<TPair<int32, int32>, FGuid>& Pair : NextOverrides)
	{
		const FZoneLaneProfile* TargetProf = Settings->GetLaneProfileByID(Pair.Value);
		if (TargetProf == nullptr)
		{
			LastProfileConflict = FString::Printf(TEXT("找不到 ID 为 %s 的车道预设。"), *Pair.Value.ToString());
			return false;
		}
		FRoadEdgeChannelizationOverride& Item = OverrideArray.AddDefaulted_GetRef();
		Item.IntersectionZoneIndex = Pair.Key.Key;
		Item.EntryId = Pair.Key.Value;
		Item.TargetEffectiveProfile = *TargetProf;
	}

	TArray<FZoneShapeSnapshot> CompiledSnapshots;
	FString CompileError;
	if (!FRoadChannelizationSplitter::CompileSnapshotsWithChannelization(
			WorkingBase, OverrideArray, CompiledSnapshots, CompileError, BuildChannelizationConfig()))
	{
		LastProfileConflict = CompileError;
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: zone %d 边 %d 蓝框局部渠化失败：%s"),
			ZoneIndex, EdgeIndex, *CompileError);
		return false;
	}

	const TArray<FZoneShapeSnapshot>& CurrentSnapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
	for (const TPair<TPair<int32, int32>, int32>& EditedEntry : HighestEditedSlotByEntry)
	{
		const int32 SnapIdx = EditedEntry.Key.Key;
		const int32 EntryId = EditedEntry.Key.Value;
		const int32 HighestSlot = EditedEntry.Value;
		if (!CompiledSnapshots.IsValidIndex(SnapIdx))
		{
			continue;
		}
		const int32 IncomingCount = GetIncomingSlotCount(CompiledSnapshots[SnapIdx], EntryId);
		if (HighestSlot >= IncomingCount)
		{
			const int32 AffectedZone = CompiledSnapshots[SnapIdx].ZoneIndex != INDEX_NONE ? CompiledSnapshots[SnapIdx].ZoneIndex : SnapIdx;
			const int32 CurrentIncomingCount = CurrentSnapshots.IsValidIndex(SnapIdx) ? GetIncomingSlotCount(CurrentSnapshots[SnapIdx], EntryId) : 0;
			const int32 DisplayLaneNumber = CurrentIncomingCount > HighestSlot ? (CurrentIncomingCount - HighestSlot) : (HighestSlot + 1);
			LastProfileConflict = FString::Printf(TEXT("不能更换预设：路口 %d 边 %d 的 %d 号车道已编辑，新预设只有 %d 条入口车道。请选择保留该车道的预设，或放弃草稿。"),
				AffectedZone, EntryId, DisplayLaneNumber, IncomingCount);
			return false;
		}
	}

	BeginEditDraftLocked();
	ChannelizationBaseSnapshots = MoveTemp(WorkingBase);
	ChannelizationOverridesByEdge = MoveTemp(NextOverrides);
	EditDraftSnapshots = MoveTemp(CompiledSnapshots);
	bHasProfileEditDraft = true;

	UE_LOG(LogTemp, Log,
		TEXT("AZoneGraphDrawActor: 已把 zone %d 边 %d 蓝框局部渠化为「%s」（总快照 %d 个，覆盖 %d 条边）。"),
		ZoneIndex, EdgeIndex, *NewProfile->Name.ToString(), EditDraftSnapshots.Num(), ChannelizationOverridesByEdge.Num());
	Lock.Unlock();

	if (IsEdgePanelVisible())
	{
		bPanelProfileRefreshPending = true;
		SchedulePanelRefresh();
	}
	NotifyDraftChanged();
	return true;
}

bool AZoneGraphDrawActor::SetEdgeLaneProfile(const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
{
	if (!IsInGameThread())
	{
		return false;
	}
	LastProfileConflict.Reset();
	if (!ZoneGraphData.IsValid() || (bHasEditDraft && EditSourceData.Get() != ZoneGraphData.Get()))
	{
		return false;
	}
	if ((IsRoadEditorOpen() || bDraftRequiresCoordinator) && !IsRoadEditorDataSetCurrent())
	{
		return false;
	}
	const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>();
	const FZoneLaneProfile* NewProfile = Settings != nullptr ? Settings->GetLaneProfileByID(ProfileID) : nullptr;
	if (NewProfile == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: 找不到 ID 为 %s 的 lane profile。"), *ProfileID.ToString());
		return false;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	if (bHasEditDraft && !IsEditBaseCurrentLocked())
	{
		return false;
	}

	const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();

	const int32 StartSnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
	if (StartSnapshotIndex == INDEX_NONE)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: zone %d 没有形状快照，无法更换 profile。"), ZoneIndex);
		return false;
	}

	// 要改的目标集合：{快照下标, 入口下标}，用 TSet 去重，并记录整组联动所需的有效反向标志。
	TSet<TPair<int32, int32>> Targets;
	TMap<TPair<int32, int32>, bool> TargetEffectiveReverse;
	Targets.Add(TPair<int32, int32>(StartSnapshotIndex, EdgeIndex));
	TargetEffectiveReverse.Add(TPair<int32, int32>(StartSnapshotIndex, EdgeIndex), false);

	// 相邻形状靠**几何端点重合**来找，不走 Storage.LaneLinks。
	//
	// 走 LaneLinks 的病根：它依赖上一次重建真的连上了。ConnectLanes 是 2cm 精确匹配，
	// 断链不报错，所以只要断过一次，下一次就再也追不到邻居 —— 联动改 profile 直接失效。
	// 而 AdjustedPoints 在烘焙时已经做过形状间端点吸附，相连形状的端点是精确重合的，
	// 拿它做匹配与 link 通不通无关，断没断都追得到。
	//
	// 两跳：路口 → 与之相接的路段 → 路段另一端连接的路口。
	constexpr double MatchTolerance = 5.0;   // cm

	// 重建吃 AdjustedPoints（为空时退回 Points），匹配必须用同一份，否则坐标对不上。
	auto GetMatchPoints = [](const FZoneShapeSnapshot& Snapshot) -> const TArray<FZoneShapePoint>&
	{
		return Snapshot.AdjustedPoints.Num() > 0 ? Snapshot.AdjustedPoints : Snapshot.Points;
	};
	auto IsConnectorPoint = [&GetMatchPoints](const FZoneShapeSnapshot& Snapshot, const int32 PointIndex)
	{
		const TArray<FZoneShapePoint>& Points = GetMatchPoints(Snapshot);
		if (!Points.IsValidIndex(PointIndex))
		{
			return false;
		}
		if (Snapshot.ShapeType == FZoneShapeType::Spline)
		{
			return Points.Num() >= 2 && (PointIndex == 0 || PointIndex == Points.Num() - 1);
		}
		return Snapshot.ShapeType == FZoneShapeType::Polygon && Points[PointIndex].Type == FZoneShapePointType::LaneProfile;
	};

	auto ToWorld = [](const FZoneShapeSnapshot& Snapshot, const int32 PointIndex)
	{
		const TArray<FZoneShapePoint>& Points =
			Snapshot.AdjustedPoints.Num() > 0 ? Snapshot.AdjustedPoints : Snapshot.Points;
		return Snapshot.Transform.TransformPosition(Points[PointIndex].Position);
	};

	if (!IsConnectorPoint(Snapshots[StartSnapshotIndex], EdgeIndex))
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: zone %d 的快照里没有入口点 %d，无法追踪相邻形状。"),
			ZoneIndex, EdgeIndex);
		return false;
	}

	// 第一跳：与起始入口点重合的其它形状（正常就是一条相接的路段）。
	struct FReachedShape
	{
		int32 SnapshotIndex = INDEX_NONE;
		int32 MatchedPointIndex = INDEX_NONE;
	};

	const FVector StartWorld = ToWorld(Snapshots[StartSnapshotIndex], EdgeIndex);

	TArray<FReachedShape> Reached;
	for (int32 OtherIndex = 0; OtherIndex < Snapshots.Num(); ++OtherIndex)
	{
		if (OtherIndex == StartSnapshotIndex)
		{
			continue;
		}

		const FZoneShapeSnapshot& Other = Snapshots[OtherIndex];
		const TArray<FZoneShapePoint>& OtherPoints = GetMatchPoints(Other);

		for (int32 PointIndex = 0; PointIndex < OtherPoints.Num(); ++PointIndex)
		{
			if (!IsConnectorPoint(Other, PointIndex)
				|| FVector::DistSquared(ToWorld(Other, PointIndex), StartWorld) > FMath::Square(MatchTolerance))
			{
				continue;
			}

			// 路段只有一份 profile；路口按匹配到的那个入口改。
			const int32 EntryId = (Other.ShapeType == FZoneShapeType::Spline) ? 0 : PointIndex;
			const TPair<int32, int32> TargetKey(OtherIndex, EntryId);
			Targets.Add(TargetKey);
			// Spline 起点(0)背离起始路口时 Forward 与起始边相反需反转，终点接起始路口时同向不反转；相邻路口边则需互补反转。
			const bool bOtherReverse = (Other.ShapeType == FZoneShapeType::Spline) ? (PointIndex == 0) : true;
			TargetEffectiveReverse.Add(TargetKey, bOtherReverse);
			Reached.Add({OtherIndex, PointIndex});
			break;
		}
	}

	// 第二跳：从每条路段的**另一端**出发，找另一端连接的路口。
	for (const FReachedShape& Hop : Reached)
	{
		const FZoneShapeSnapshot& Road = Snapshots[Hop.SnapshotIndex];
		if (Road.ShapeType != FZoneShapeType::Spline)
		{
			continue;
		}

		const TArray<FZoneShapePoint>& RoadPoints = GetMatchPoints(Road);
		if (RoadPoints.Num() < 2)
		{
			continue;
		}

		// 刚匹配上的这一端不动，用对端继续追。
		const int32 FarEndIndex = (Hop.MatchedPointIndex == 0) ? RoadPoints.Num() - 1 : 0;
		const FVector FarWorld = ToWorld(Road, FarEndIndex);

		for (int32 OtherIndex = 0; OtherIndex < Snapshots.Num(); ++OtherIndex)
		{
			if (OtherIndex == Hop.SnapshotIndex || OtherIndex == StartSnapshotIndex)
			{
				continue;
			}

			const FZoneShapeSnapshot& Other = Snapshots[OtherIndex];
			const TArray<FZoneShapePoint>& OtherPoints = GetMatchPoints(Other);

			for (int32 PointIndex = 0; PointIndex < OtherPoints.Num(); ++PointIndex)
			{
				if (!IsConnectorPoint(Other, PointIndex)
					|| FVector::DistSquared(ToWorld(Other, PointIndex), FarWorld) > FMath::Square(MatchTolerance))
				{
					continue;
				}

				const int32 EntryId = (Other.ShapeType == FZoneShapeType::Spline) ? 0 : PointIndex;
				const TPair<int32, int32> FarKey(OtherIndex, EntryId);
				Targets.Add(FarKey);
				TargetEffectiveReverse.Add(FarKey, true);
				break;
			}
		}
	}

	// 应用：换 profile，保留已有槽位约束，未配置的新入口槽位沿用无约束路由。
	TMap<int32, FZoneShapeSnapshot> UpdatedSnapshots;

	for (const TPair<int32, int32>& Target : Targets)
	{
		if (!Snapshots.IsValidIndex(Target.Key))
		{
			return false;
		}
		FZoneShapeSnapshot* Updated = UpdatedSnapshots.Find(Target.Key);
		if (Updated == nullptr)
		{
			Updated = &UpdatedSnapshots.Add(Target.Key, Snapshots[Target.Key]);
		}
		if (!Updated->SetLaneProfileForEntry(Target.Value, *NewProfile))
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: cannot update snapshot %d entry %d; no profiles were changed."),
				Target.Key, Target.Value);
			return false;
		}
		if (const bool* DesiredReverse = TargetEffectiveReverse.Find(Target))
		{
			if (Updated->ShapeType == FZoneShapeType::Spline)
			{
				Updated->bReverseLaneProfile = *DesiredReverse;
			}
			else if (Updated->ShapeType == FZoneShapeType::Polygon
				&& Updated->Points.IsValidIndex(Target.Value)
				&& Updated->AdjustedPoints.IsValidIndex(Target.Value))
			{
				const bool bInheritFlip = (Updated->Points[Target.Value].LaneProfile == FZoneShapePoint::InheritLaneProfile)
					&& Updated->bReverseLaneProfile;
				const bool bPointReverse = (*DesiredReverse) ^ bInheritFlip;
				Updated->Points[Target.Value].bReverseLaneProfile = bPointReverse;
				Updated->AdjustedPoints[Target.Value].bReverseLaneProfile = bPointReverse;
			}
		}
		if (const int32* HighestSlot = HighestEditedSlotByEntry.Find(Target))
		{
			const int32 IncomingCount = GetIncomingSlotCount(*Updated, Target.Value);
			if (*HighestSlot >= IncomingCount)
			{
				const int32 AffectedZone = Updated->ZoneIndex != INDEX_NONE ? Updated->ZoneIndex : Target.Key;
				const int32 CurrentIncomingCount = GetIncomingSlotCount(Snapshots[Target.Key], Target.Value);
				const int32 DisplayLaneNumber = CurrentIncomingCount > *HighestSlot ? (CurrentIncomingCount - *HighestSlot) : (*HighestSlot + 1);
				LastProfileConflict = FString::Printf(TEXT("不能更换预设：路口 %d 边 %d 的 %d 号车道已编辑，新预设只有 %d 条入口车道。请选择保留该车道的预设，或放弃草稿。"),
					AffectedZone, Target.Value, DisplayLaneNumber, IncomingCount);
				return false;
			}
		}
	}

	BeginEditDraftLocked();
	for (TPair<int32, FZoneShapeSnapshot>& Updated : UpdatedSnapshots)
	{
		EditDraftSnapshots[Updated.Key] = MoveTemp(Updated.Value);
	}
	bHasProfileEditDraft = true;
	const int32 AppliedCount = Targets.Num();

	UE_LOG(LogTemp, Log,
		TEXT("AZoneGraphDrawActor: 已把 zone %d 边 %d 所在整段路的 profile 换成「%s」，共改动 %d 个形状入口（几何追踪到 %d 个形状）。"),
		ZoneIndex, EdgeIndex, *NewProfile->Name.ToString(), AppliedCount, Targets.Num());
	Lock.Unlock();

	if (IsEdgePanelVisible())
	{
		bPanelProfileRefreshPending = true;
		SchedulePanelRefresh();
	}
	NotifyDraftChanged();
	return true;
}

bool AZoneGraphDrawActor::RebuildAndApplyZoneGraph()
{
	return CommitZoneGraph(false);
}

bool AZoneGraphDrawActor::ApplyRoadEditorDraft()
{
	if (!IsInGameThread()) return false;
	URoadTrafficEditSubsystem* Control = GetWorld() ? GetWorld()->GetSubsystem<URoadTrafficEditSubsystem>() : nullptr;
	if (!IsRoadEditorOpen() || !bHasEditDraft || !IsRoadEditorDataSetCurrent() || !Control)
	{
		LastRebuildError = TEXT("请打开当前路网的编辑面板并修改车道。");
		return false;
	}
	if (!Control->CanPublishDraft(ZoneGraphData.Get(), LastRebuildError)) return false;
	UZoneGraphSubsystem* Registry = GetWorld()->GetSubsystem<UZoneGraphSubsystem>();
	if (!Registry || !ZoneGraphData->IsRegistered() || Registry->GetZoneGraphData(ZoneGraphData->GetStorage().DataHandle) != ZoneGraphData.Get())
	{
		LastRebuildError = TEXT("路网尚未完成注册，无法更新车道。");
		return false;
	}
	return CommitZoneGraph(true);
}

bool AZoneGraphDrawActor::CommitZoneGraph(const bool bFromEditor)
{
	if (!IsInGameThread())
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: rebuilding must run on the game thread."));
		return false;
	}
	if (!bFromEditor && (IsRoadEditorOpen() || (bHasEditDraft && bDraftRequiresCoordinator)))
	{
		LastRebuildError = TEXT("Road editor publication is disabled until traffic consumers are coordinated.");
		if (RoadEditorWidget != nullptr)
		{
			RoadEditorWidget->SetFeedback(FText::FromString(LastRebuildError));
		}
		OnRebuildFinished.Broadcast(false, LastRebuildError);
		return false;
	}
	if (UWorld* World = GetWorld())
	{
		const URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>();
		if (!bFromEditor && TrafficControl != nullptr && TrafficControl->IsTrafficControlActive())
		{
			LastRebuildError = TEXT("Traffic control is active; coordinated graph publication is not implemented.");
			OnRebuildFinished.Broadcast(false, LastRebuildError);
			return false;
		}
		const URoadEditorSessionSubsystem* Sessions = World->GetSubsystem<URoadEditorSessionSubsystem>();
		if (!bFromEditor && Sessions != nullptr && Sessions->IsSessionActive())
		{
			LastRebuildError = TEXT("Another road editor session or protected draft is active in this world.");
			OnRebuildFinished.Broadcast(false, LastRebuildError);
			return false;
		}
	}

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(PendingPanelUpdateTimer);
	}
	PendingPanelUpdateTimer.Invalidate();

	FString RebuildError;
	bool bSuccess = false;
	int32 ZoneCount = 0;
	int32 LaneCount = 0;
	int32 LinkCount = 0;
	if (!ZoneGraphData.IsValid())
	{
		RebuildError = TEXT("No valid ZoneGraphData is resolved.");
	}
	else
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		FZoneGraphStorage& Storage = ZoneGraphData->GetStorageMutable();
		if (bHasEditDraft && !IsEditBaseCurrentLocked())
		{
			RebuildError = TEXT("The active ZoneGraph or build settings changed after this edit draft was created.");
		}
		else
		{
			FZoneGraphStorage Rebuilt;
			Rebuilt.DataHandle = Storage.DataHandle;
			const TArray<FZoneShapeSnapshot>& Snapshots = bHasEditDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
			if (FRoadNetworkRebuilder::TryRebuild(Snapshots, Rebuilt, RebuildError))
			{
				ZoneCount = Rebuilt.Zones.Num();
				LaneCount = Rebuilt.Lanes.Num();
				LinkCount = Rebuilt.LaneLinks.Num();
				UZoneGraphSubsystem* Registry = bFromEditor ? GetWorld()->GetSubsystem<UZoneGraphSubsystem>() : nullptr;
				if (Registry) Registry->UnregisterZoneGraphData(*ZoneGraphData.Get());
				if (bHasEditDraft)
				{
					if (!ChannelizationBaseSnapshots.IsEmpty())
					{
						PersistentChannelizationBaseSnapshots = MoveTemp(ChannelizationBaseSnapshots);
						const int32 SyncCount = FMath::Min(PersistentChannelizationBaseSnapshots.Num(), EditDraftSnapshots.Num());
						for (int32 Idx = 0; Idx < SyncCount; ++Idx)
						{
							if (PersistentChannelizationBaseSnapshots[Idx].ShapeType == FZoneShapeType::Polygon
								&& !PersistentChannelizationBaseSnapshots[Idx].IsTransitionPolygon()
								&& EditDraftSnapshots[Idx].ShapeType == FZoneShapeType::Polygon)
							{
								PersistentChannelizationBaseSnapshots[Idx].SlotTypes = EditDraftSnapshots[Idx].SlotTypes;
							}
						}
						PersistentChannelizationOverrides = MoveTemp(ChannelizationOverridesByEdge);
						PersistentChannelizationSourceData = ZoneGraphData;
						PersistentChannelizationPublishedSnapshotCount = EditDraftSnapshots.Num();
					}
					else
					{
						ClearPersistentChannelizationState();
					}
					ZoneGraphData->GetShapeSnapshotsMutable() = MoveTemp(EditDraftSnapshots);
				}
				Storage = MoveTemp(Rebuilt);
				if (Registry) Registry->RegisterZoneGraphData(*ZoneGraphData.Get());
				bSuccess = true;
			}
		}
	}

	if (bFromEditor && bSuccess)
	{
		if (UTrafficSimSubsystem* SimSub = GetWorld()->GetSubsystem<UTrafficSimSubsystem>())
		{
			SimSub->InitializeLaneToEntitiesMap();
			SimSub->RefreshManagedSpawnSourcesAfterGraphRebuild();
		}
		if (UTrafficLightSubsystem* LightSub = GetWorld()->GetSubsystem<UTrafficLightSubsystem>())
		{
			LightSub->RebindActiveSignalPlansAfterGraphRebuild();
		}
	}
	if (bSuccess || !bFromEditor) ResetEditDraft();
	LastRebuildError = RebuildError;
	if (bSuccess)
	{
		UE_LOG(LogTemp, Log, TEXT("AZoneGraphDrawActor: rebuilt and applied ZoneGraph from snapshots (%d zone / %d lane / %d link)."),
			ZoneCount, LaneCount, LinkCount);
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: rebuild rejected; existing snapshots and storage were not changed: %s"), *RebuildError);
	}

	if (ZoneGraphData.IsValid())
	{
		RebuildModel();
		RedrawLines();
	}
	RefreshEdgeMarkerLabels();
	RefreshSelectedEdgePanel();
	OnEditDraftChanged.Broadcast();
	OnRebuildFinished.Broadcast(bSuccess, LastRebuildError);
	return bSuccess;
}

void AZoneGraphDrawActor::RefreshSelectedEdgePanel()
{
	bPanelProfileRefreshPending = false;
	if (!IsEdgePanelVisible())
	{
		return;
	}
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (GetEditingZoneEdges(PanelZoneIndex, Edges))
	{
		for (const FZGVisualizeEdgeEntry& Edge : Edges)
		{
			if (Edge.EdgeIndex == PanelEdgeIndex)
			{
				if (bGameplayPanel)
				{
					if (!PresentGameplayPanel.IsBound() || !PresentGameplayPanel.Execute(UGameplayStatics::GetPlayerController(this, 0), PanelZoneIndex, Edge))
					{
						HideEdgePanel();
						return;
					}
				}
				else if (EdgeListWidget) EdgeListWidget->SetEdge(PanelZoneIndex, Edge);
				RefreshLaneNumberMarkers(PanelZoneIndex, Edge);
				return;
			}
		}
	}
	HideEdgePanel();
}

void AZoneGraphDrawActor::SetPanelStatus(const FText& Status)
{
	if (bGameplayPanel) SetGameplayPanelStatus.ExecuteIfBound(Status);
	else if (EdgeListWidget) EdgeListWidget->SetPreviewStatus(Status);
}

void AZoneGraphDrawActor::UpdatePanelPreviewStatus()
{
	if (!IsEdgePanelVisible())
	{
		return;
	}
	FString Status;
	if (bPanelPreviewPending)
	{
		Status = TEXT("正在重算草稿预览…");
	}
	else if (LastDraftValidation.bHasResult)
	{
		if (!LastDraftValidation.bSucceeded)
		{
			Status = FString::Printf(TEXT("预览失败：%s"), *LastDraftValidation.Error);
		}
		else if (LastDraftValidation.bPreviewDrawn)
		{
			Status = bHasEditDraft ? TEXT("草稿预览（未发布）") : TEXT("现网预览");
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
			if (!bOverlayActiveNetworkInPreview && UZoneGraphRenderingComponent::IsNavigationShowFlagSet(GetWorld()))
			{
				Status += TEXT("；若有旧线，请关闭引擎导航显示（P）");
			}
#endif
		}
		else
		{
			Status = bHasEditDraft ? TEXT("草稿已校验，但未显示预览。") : TEXT("现网已校验，但未显示预览。");
		}
	}
	else if (bHasEditDraft)
	{
		Status = TEXT("草稿已暂存；尚未预览。");
	}
	if (!LastProfileConflict.IsEmpty())
	{
		Status = Status.IsEmpty() ? LastProfileConflict : LastProfileConflict + TEXT("\n") + Status;
	}
	SetPanelStatus(FText::FromString(Status));
}

void AZoneGraphDrawActor::ReleaseLaneNumberMarkers()
{
	for (UWidgetComponent* Component : LaneNumberMarkers)
	{
		if (Component != nullptr)
		{
			Component->DestroyComponent();
		}
	}
	LaneNumberMarkers.Reset();
}

void AZoneGraphDrawActor::RefreshLaneNumberMarkers(const int32 ZoneIndex, const FZGVisualizeEdgeEntry& Edge)
{
	ReleaseLaneNumberMarkers();
	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
	if (!ZoneGraphData.IsValid() || PlayerController == nullptr || PlayerController->GetLocalPlayer() == nullptr)
	{
		return;
	}

	TArray<FVector> Positions;
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		const bool bUseDraft = bHasEditDraft && EditSourceData.Get() == ZoneGraphData.Get();
		const TArray<FZoneShapeSnapshot>& Snapshots = bUseDraft ? EditDraftSnapshots : ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		if (!Snapshots.IsValidIndex(SnapshotIndex))
		{
			return;
		}
		const FZoneShapeSnapshot& Snapshot = Snapshots[SnapshotIndex];
		const TArray<FZoneShapePoint>& Points = GetSnapshotPoints(Snapshot);
		if (!Points.IsValidIndex(Edge.EdgeIndex) || !Snapshot.LaneProfiles.IsValidIndex(Edge.EdgeIndex))
		{
			return;
		}
		const FZoneLaneProfile Profile = Snapshot.GetEffectiveLaneProfile(Edge.EdgeIndex);
		const float TotalWidth = Profile.GetLanesTotalWidth();
		if (TotalWidth <= KINDA_SMALL_NUMBER)
		{
			return;
		}
		const FZoneShapePoint& Point = Points[Edge.EdgeIndex];
		float Width = 0.0f;
		for (const FZoneLaneDesc& Lane : Profile.Lanes)
		{
			if (Lane.Direction == EZoneLaneDirection::Forward)
			{
				const float Fraction = (Width + Lane.Width * 0.5f) / TotalWidth;
				Positions.Add(Snapshot.Transform.TransformPosition(FMath::Lerp(Point.GetLaneProfileRight(), Point.GetLaneProfileLeft(), Fraction)));
			}
			Width += Lane.Width;
		}
	}

	for (const FZGVisualizeSlotEntry& Slot : Edge.Slots)
	{
		if (!Positions.IsValidIndex(Slot.SlotIndex))
		{
			continue;
		}
		UZGVizClickableWidget* Label = CreateWidget<UZGVizClickableWidget>(PlayerController, UZGVizClickableWidget::StaticClass());
		if (Label == nullptr)
		{
			continue;
		}
		const FVector2D MarkerSize(38.0f, 50.0f);
		Label->SetFallbackSize(MarkerSize);
		Label->SetLaneTurnMask(Slot.bConfigured && !Slot.bUseCustomDestination ? Slot.AllowedTurns : Slot.ConnectedTurns);
		Label->SetLabel(FText::AsNumber(Slot.DisplayIndex));
		Label->SetVisibility(ESlateVisibility::HitTestInvisible);
		UWidgetComponent* Component = NewObject<UWidgetComponent>(this);
		Component->ComponentTags.Add(TEXT("ZGVizLaneNumber"));
		Component->SetWidgetSpace(EWidgetSpace::Screen);
		Component->SetOwnerPlayer(PlayerController->GetLocalPlayer());
		Component->SetInitialSharedLayerName(TEXT("ZGVizLaneNumbers"));
		Component->SetInitialLayerZOrder(MarkerLayerZOrder);
		Component->SetupAttachment(RootComponent);
		Component->SetDrawSize(MarkerSize);
		Component->RegisterComponent();
		Component->SetWidget(Label);
		Component->SetWorldLocation(Positions[Slot.SlotIndex] + FVector(0.0, 0.0, DrawSettings.WorldZOffset));
		LaneNumberMarkers.Add(Component);
	}
}

void AZoneGraphDrawActor::SchedulePanelRefresh()
{
	if (GetWorld() == nullptr)
	{
		return;
	}
	if (PendingPanelUpdateTimer.IsValid())
	{
		return;
	}
	PendingPanelUpdateTimer = GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		PendingPanelUpdateTimer.Invalidate();
		RefreshSelectedEdgePanel();
		if (bPanelPreviewPending && IsEdgePanelVisible() && bHasEditDraft)
		{
			const bool bValid = ValidateZoneGraphEditDraft();
			if (!bValid)
			{
				UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: draft preview failed: %s"), *LastDraftValidation.Error);
			}
			UE_LOG(LogTemp, Log, TEXT("RoadEdit panel preview: zone=%d edge=%d valid=%d drawn=%d lanes=%d"),
				PanelZoneIndex, PanelEdgeIndex, bValid, LastDraftValidation.bPreviewDrawn, LastDraftValidation.LaneCount);
		}
		else
		{
			bPanelPreviewPending = false;
		}
	}));
}

void AZoneGraphDrawActor::HandleSlotTurnTypeChanged(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	if (ZoneIndex != PanelZoneIndex || EntryId != PanelEdgeIndex)
	{
		return;
	}
	if (bPanelProfileRefreshPending)
	{
		SetPanelStatus(FText::FromString(TEXT("车道面板正在刷新，请稍后修改。")));
		if (RoadEditorWidget != nullptr)
		{
			RoadEditorWidget->SetFeedback(FText::FromString(TEXT("车道面板正在刷新，请稍后修改。")));
		}
		SchedulePanelRefresh();
		return;
	}
	if (!SetSlotTurnType(ZoneIndex, EntryId, SlotIndex, NewType))
	{
		ReportPanelEditFailure(false);
	}
	else
	{
		bPanelPreviewPending = bAutoPreviewPanelEdits;
		SetPanelStatus(FText::FromString(bPanelPreviewPending ? TEXT("正在重算草稿预览…") : TEXT("草稿已暂存；自动预览已关闭。")));
	}
	SchedulePanelRefresh();
}

void AZoneGraphDrawActor::HandleSlotTurnMaskChanged(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const int32 TurnMask)
{
	if (ZoneIndex != PanelZoneIndex || EntryId != PanelEdgeIndex)
	{
		return;
	}
	if (bPanelProfileRefreshPending)
	{
		SetPanelStatus(FText::FromString(TEXT("车道面板正在刷新，请稍后修改。")));
		if (RoadEditorWidget != nullptr)
		{
			RoadEditorWidget->SetFeedback(FText::FromString(TEXT("车道面板正在刷新，请稍后修改。")));
		}
		SchedulePanelRefresh();
		return;
	}
	if (!SetSlotTurnMask(ZoneIndex, EntryId, SlotIndex, TurnMask))
	{
		ReportPanelEditFailure(false);
	}
	else
	{
		bPanelPreviewPending = bAutoPreviewPanelEdits;
		SetPanelStatus(FText::FromString(bPanelPreviewPending ? TEXT("正在重算草稿预览…") : TEXT("草稿已暂存；自动预览已关闭。")));
		UE_LOG(LogTemp, Log, TEXT("RoadEdit panel mask: zone=%d edge=%d slot=%d mask=%d"), ZoneIndex, EntryId, SlotIndex, TurnMask);
	}
	SchedulePanelRefresh();
}

void AZoneGraphDrawActor::HandleEdgeProfileChanged(const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
{
	if (ZoneIndex != PanelZoneIndex || EdgeIndex != PanelEdgeIndex)
	{
		return;
	}
	const bool bProfileApplied = IsApproachChannelizationActive()
		? SetEdgeChannelizationProfile(ZoneIndex, EdgeIndex, ProfileID)
		: SetEdgeLaneProfile(ZoneIndex, EdgeIndex, ProfileID);
	if (!bProfileApplied)
	{
		ReportPanelEditFailure(true);
	}
	else
	{
		bPanelPreviewPending = bAutoPreviewPanelEdits;
		if (RoadEditorWidget != nullptr)
		{
			RoadEditorWidget->SetFeedback(FText::FromString(TEXT("车道预设已暂存；活动路网未更改。")));
		}
		SetPanelStatus(FText::FromString(bPanelPreviewPending ? TEXT("正在重算草稿预览…") : TEXT("草稿已暂存；自动预览已关闭。")));
	}
	SchedulePanelRefresh();
}

void AZoneGraphDrawActor::ReportPanelEditFailure(const bool bProfileRequest)
{
	FString Reason = TEXT("修改未暂存，请检查形状快照、入口车道和预设配置。");
	if (!IsRoadEditorDataSetCurrent())
	{
		Reason = TEXT("数据集已变化或不止一个；请放弃草稿并重新打开编辑器。");
	}
	else if (!HasZoneGraphShapeSnapshots())
	{
		Reason = TEXT("当前路网缺少形状快照，无法暂存修改。");
	}
	else if (bProfileRequest && !LastProfileConflict.IsEmpty())
	{
		Reason = LastProfileConflict;
	}
	else if (bHasEditDraft && ZoneGraphData.IsValid())
	{
		bool bBaseCurrent = false;
		{
			FScopeLock Lock(&ZoneGraphData->GetStorageLock());
			bBaseCurrent = IsEditBaseCurrentLocked();
		}
		if (!bBaseCurrent)
		{
			Reason = TEXT("活动路网或构建设置已变化；请放弃草稿并重新开始编辑。");
		}
	}
	if (RoadEditorWidget != nullptr)
	{
		RoadEditorWidget->SetFeedback(FText::FromString(Reason));
	}
	SetPanelStatus(FText::FromString(Reason));
	UE_LOG(LogTemp, Warning, TEXT("RoadEdit panel: %s"), *Reason);
}

void AZoneGraphDrawActor::ApplySelectionToLines(const int32 PreviousZoneIndex, const int32 PreviousEdgeIndex)
{
	const UZoneGraphSettings* ZoneGraphSettings = GetDefault<UZoneGraphSettings>();
	if (!ZoneGraphData.IsValid() || ZoneGraphSettings == nullptr)
	{
		return;
	}

	// "选中高亮"图层关掉时只更新状态和事件，不动线条。
	if (!DrawSettings.HasLayer(EZGVisualizeLayer::SelectionHighlight))
	{
		return;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();
	const TConstArrayView<FZoneGraphTagInfo> TagInfos = ZoneGraphSettings->GetTagInfos();

	// 先把上一次的选中恢复成普通外观。
	if (PreviousZoneIndex != INDEX_NONE)
	{
		const FZGVisualizeZoneEntry* PreviousZone = FindZoneEntry(PreviousZoneIndex);

		Renderer.SetZoneBoundaryHighlighted(Storage, PreviousZoneIndex, false,
			PreviousZone != nullptr && PreviousZone->bIsIntersection, DrawSettings, TagInfos);

		if (PreviousZone != nullptr)
		{
			if (const FZGVisualizeEdgeEntry* PreviousEdge = FindEdgeEntry(*PreviousZone, PreviousEdgeIndex))
			{
				Renderer.SetEdgeHighlighted(Storage, *PreviousZone, *PreviousEdge, false, DrawSettings, TagInfos);
			}
		}
	}

	// 再给当前选中上色。索引为 INDEX_NONE 时 Find 会返回 null，等于什么都不做。
	if (const FZGVisualizeZoneEntry* Zone = FindZoneEntry(SelectedZoneIndex))
	{
		Renderer.SetZoneBoundaryHighlighted(Storage, SelectedZoneIndex, true, Zone->bIsIntersection, DrawSettings, TagInfos);

		if (const FZGVisualizeEdgeEntry* Edge = FindEdgeEntry(*Zone, SelectedEdgeIndex))
		{
			Renderer.SetEdgeHighlighted(Storage, *Zone, *Edge, true, DrawSettings, TagInfos);
		}
	}
}

const FZGVisualizeZoneEntry* AZoneGraphDrawActor::FindZoneEntry(const int32 ZoneIndex) const
{
	if (ZoneIndex == INDEX_NONE)
	{
		return nullptr;
	}

	return ZoneEntries.FindByPredicate([ZoneIndex](const FZGVisualizeZoneEntry& Candidate) { return Candidate.ZoneIndex == ZoneIndex; });
}

const FZGVisualizeEdgeEntry* AZoneGraphDrawActor::FindEdgeEntry(const FZGVisualizeZoneEntry& Zone, const int32 EdgeIndex)
{
	if (EdgeIndex == INDEX_NONE)
	{
		return nullptr;
	}

	return Zone.Edges.FindByPredicate([EdgeIndex](const FZGVisualizeEdgeEntry& Candidate) { return Candidate.EdgeIndex == EdgeIndex; });
}

bool AZoneGraphDrawActor::ResolveZoneGraphData()
{
	if (ZoneGraphData.IsValid())
	{
		return true;
	}
	if (IsRoadEditorOpen() || (bHasEditDraft && bDraftRequiresCoordinator))
	{
		return false;
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return false;
	}

	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (IsValid(*It) && !It->IsActorBeingDestroyed())
		{
			BindZoneGraphData(*It);
			return true;
		}
	}

	UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no AZoneGraphData found in the world."));

	return false;
}

void AZoneGraphDrawActor::BindZoneGraphData(AZoneGraphData* Data)
{
	AZoneGraphData* Previous = ZoneGraphData.Get();
	if (Previous == Data && (Data != nullptr || !DataDestroyedHandle.IsValid()))
	{
		return;
	}
	ClearPersistentChannelizationState();
	if (Previous != nullptr)
	{
		Previous->OnEndPlay.RemoveDynamic(this, &AZoneGraphDrawActor::HandleZoneGraphDataEndPlay);
	}
	if (UWorld* World = DataObserverWorld.Get())
	{
		World->RemoveOnActorDestroyededHandler(DataDestroyedHandle);
	}
	DataDestroyedHandle.Reset();
	DataObserverWorld.Reset();
	ZoneGraphData = Data;
	if (Data != nullptr)
	{
		Data->OnEndPlay.AddUniqueDynamic(this, &AZoneGraphDrawActor::HandleZoneGraphDataEndPlay);
		if (UWorld* World = Data->GetWorld())
		{
			DataObserverWorld = World;
			DataDestroyedHandle = World->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateUObject(this, &AZoneGraphDrawActor::HandleZoneGraphDataDestroyed));
		}
	}
}

void AZoneGraphDrawActor::ReleaseRoadEditorSessionIfUnused()
{
	if (IsRoadEditorOpen() || (bHasEditDraft && bDraftRequiresCoordinator))
	{
		return;
	}
	if (UWorld* World = GetWorld())
	{
		if (URoadEditorSessionSubsystem* Sessions = World->GetSubsystem<URoadEditorSessionSubsystem>())
		{
			Sessions->Release(this);
		}
	}
}

void AZoneGraphDrawActor::InvalidateZoneGraphData(AActor* Data)
{
	if (ZoneGraphData.Get() != Data)
	{
		return;
	}
	BindZoneGraphData(nullptr);
	UWorld* World = GetWorld();
	if (World == nullptr || World->bIsTearingDown)
	{
		return;
	}
	World->GetTimerManager().ClearTimer(PendingPanelUpdateTimer);
	PendingPanelUpdateTimer.Invalidate();
	ClearCandidatePreview();
	ClearSignalPreview();
	HideSignalPanel();
	LastDraftValidation = FZGVizDraftValidationResult();
	ClearSelection();
	HideEdgePanel();
	HideSignalPanel();
	ReleaseEdgeMarkers();
	ReleaseMarkers(true);
	VisibleIntersectionZones.Reset();
	ZoneEntries.Reset();
	CachedShapeHash = 0;
	ReleaseRenderer();
	bVisualizationEnabled = false;
	LastRoadEditorError = bHasEditDraft
		? TEXT("数据集已失效；草稿已保留，请放弃草稿并重新打开编辑器。")
		: TEXT("数据集已失效；请关闭并重新打开编辑器。");
	OnEditDraftChanged.Broadcast();
	if (RoadEditorWidget != nullptr)
	{
		RoadEditorWidget->SetFeedback(FText::FromString(LastRoadEditorError));
	}
}

void AZoneGraphDrawActor::HandleZoneGraphDataDestroyed(AActor* Data)
{
	InvalidateZoneGraphData(Data);
}

void AZoneGraphDrawActor::HandleZoneGraphDataEndPlay(AActor* Data, const EEndPlayReason::Type EndPlayReason)
{
	InvalidateZoneGraphData(Data);
}

void AZoneGraphDrawActor::ResolveIntersectionFilter()
{
	IntersectionFilter = FZoneGraphTagFilter();
	bIntersectionFilterValid = false;

	UWorld* World = GetWorld();
	const UZoneGraphSubsystem* ZoneGraphSubsystem = World != nullptr ? World->GetSubsystem<UZoneGraphSubsystem>() : nullptr;

	if (ZoneGraphSubsystem == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no ZoneGraph subsystem, intersections cannot be identified."));
		return;
	}

	//const FZoneGraphTag IntersectionTag = ZoneGraphSubsystem->GetTagByName(IntersectionTagName);

	if (!IntersectionTag.IsValid())
	{
		// 无效标签会被静默忽略，过滤器会退化成"全部通过"，所以这里直接停下。
		UE_LOG(LogTemp, Error, TEXT("AZoneGraphDrawActor: ZoneGraph tag  is not defined in the ZoneGraph settings, intersections will not be identified."));
		return;
	}

	IntersectionFilter.AnyTags.Add(IntersectionTag);
	bIntersectionFilterValid = true;
}

bool AZoneGraphDrawActor::EnsureRendererReady()
{
	if (Renderer.IsReady())
	{
		return true;
	}

	if (GetWorld() == nullptr || RootComponent == nullptr)
	{
		return false;
	}
	NetworkLineBatch = NewObject<ULineBatchComponent>(this);
	if (NetworkLineBatch == nullptr)
	{
		return false;
	}
	NetworkLineBatch->SetupAttachment(RootComponent);
	NetworkLineBatch->RegisterComponent();
	if (!NetworkLineBatch->IsRegistered())
	{
		NetworkLineBatch->DestroyComponent();
		NetworkLineBatch = nullptr;
		return false;
	}
	Renderer.Initialize(NetworkLineBatch);
	return true;
}

void AZoneGraphDrawActor::ReleaseRenderer()
{
	Renderer.Shutdown();
	if (IsValid(NetworkLineBatch))
	{
		NetworkLineBatch->DestroyComponent();
	}
	NetworkLineBatch = nullptr;
}

void AZoneGraphDrawActor::RebuildModel()
{
	if (!ZoneGraphData.IsValid())
	{
		return;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();
	const TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshots();
	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));

	ZoneEntries.Reset(Storage.Zones.Num());

	// 多边形点索引 -> 当前 Zone 的 Edges 数组下标。
	TMap<int32, int32> EdgeSlots;

	for (int32 ZoneIndex = 0; ZoneIndex < Storage.Zones.Num(); ++ZoneIndex)
	{
		const FZoneData& Zone = Storage.Zones[ZoneIndex];
		const int32 SnapIdx = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		const bool bIsTransition = (TransitionTag.IsValid() && Zone.Tags.Contains(TransitionTag))
			|| (Snapshots.IsValidIndex(SnapIdx) && Snapshots[SnapIdx].IsTransitionPolygon());

		FZGVisualizeZoneEntry& Entry = ZoneEntries.AddDefaulted_GetRef();
		Entry.ZoneIndex = ZoneIndex;
		Entry.bIsIntersection = !bIsTransition && bIntersectionFilterValid && IntersectionFilter.Pass(Zone.Tags);
		Entry.Bounds = Zone.Bounds;
		Entry.Center = Zone.Bounds.GetCenter();

		// 只有选择 UI 要用的路口才需要边。
		if (!Entry.bIsIntersection)
		{
			continue;
		}

		// 标记要锚在多边形控制点的中心：L 形路口如果取包围盒中心，标记会落到路口外面。
		if (Zone.BoundaryPointsEnd > Zone.BoundaryPointsBegin && Storage.BoundaryPoints.IsValidIndex(Zone.BoundaryPointsBegin))
		{
			const int32 LastPoint = FMath::Min(Zone.BoundaryPointsEnd, Storage.BoundaryPoints.Num());
			const int32 PointCount = LastPoint - Zone.BoundaryPointsBegin;

			if (PointCount > 0)
			{
				FVector BoundarySum = FVector::ZeroVector;
				for (int32 PointIndex = Zone.BoundaryPointsBegin; PointIndex < LastPoint; ++PointIndex)
				{
					BoundarySum += Storage.BoundaryPoints[PointIndex];
				}

				Entry.Center = BoundarySum / (double)PointCount;
			}
		}

		EdgeSlots.Reset();

		for (int32 LaneIndex = Zone.LanesBegin; LaneIndex < Zone.LanesEnd; ++LaneIndex)
		{
			if (!Storage.Lanes.IsValidIndex(LaneIndex))
			{
				break;
			}

			const int32 EdgeIndex = (int32)Storage.Lanes[LaneIndex].StartEntryId;

			int32& EdgeSlot = EdgeSlots.FindOrAdd(EdgeIndex, INDEX_NONE);
			if (EdgeSlot == INDEX_NONE)
			{
				EdgeSlot = Entry.Edges.AddDefaulted();
				Entry.Edges[EdgeSlot].EdgeIndex = EdgeIndex;
			}

			Entry.Edges[EdgeSlot].Lanes.Add(LaneIndex);
		}

		// 标记位置优先取作者画的入口点（ZoneShape 的 Point），而不是连接车道起点的平均值 ——
		// 车道起点可能被吸附移动或落在路缘，平均值会偏离入口。
		// Point.Position 是形状局部坐标，必须用快照的 Transform 转成世界坐标。
		const FZoneShapeSnapshot* ZoneSnapshot = Snapshots.IsValidIndex(SnapIdx) ? &Snapshots[SnapIdx] : nullptr;

		if (ZoneSnapshot != nullptr && ZoneSnapshot->ShapeType == FZoneShapeType::Polygon)
		{
			for (int32 PointIndex = 0; PointIndex < ZoneSnapshot->Points.Num(); ++PointIndex)
			{
				if (ZoneSnapshot->Points[PointIndex].Type != FZoneShapePointType::LaneProfile
					|| !ZoneSnapshot->LaneProfiles.IsValidIndex(PointIndex) || EdgeSlots.Contains(PointIndex))
				{
					continue;
				}
				const int32 EdgeSlot = Entry.Edges.AddDefaulted();
				Entry.Edges[EdgeSlot].EdgeIndex = PointIndex;
				EdgeSlots.Add(PointIndex, EdgeSlot);
			}
		}

		for (FZGVisualizeEdgeEntry& Edge : Entry.Edges)
		{
			FVector PositionSum = FVector::ZeroVector;
			FVector TangentSum = FVector::ZeroVector;
			int32 ValidLaneCount = 0;

			for (const int32 LaneIndex : Edge.Lanes)
			{
				const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];
				if (!Storage.LanePoints.IsValidIndex(Lane.PointsBegin))
				{
					continue;
				}

				PositionSum += Storage.LanePoints[Lane.PointsBegin];

				const int32 NextPoint = Lane.PointsBegin + 1;
				if (NextPoint < Lane.PointsEnd && Storage.LanePoints.IsValidIndex(NextPoint))
				{
					TangentSum += (Storage.LanePoints[NextPoint] - Storage.LanePoints[Lane.PointsBegin]).GetSafeNormal();
				}

				++ValidLaneCount;
			}

			if (ZoneSnapshot != nullptr && ZoneSnapshot->Points.IsValidIndex(Edge.EdgeIndex))
			{
				// 用作者画的那个入口点（ZoneShape 的 Point），与编辑器里看到的位置一致。
				const FZoneShapePoint& EntryPoint = ZoneSnapshot->Points[Edge.EdgeIndex];
				Edge.Anchor = ZoneSnapshot->Transform.TransformPosition(EntryPoint.Position);
				Edge.Direction = ZoneSnapshot->Transform.TransformVectorNoScale(EntryPoint.Rotation.Vector()).GetSafeNormal();
			}
			else if (ValidLaneCount > 0)
			{
				// 快照缺失时退回车道起点平均值（旧行为）。
				Edge.Anchor = PositionSum / (double)ValidLaneCount;
				Edge.Direction = TangentSum.GetSafeNormal();
			}
		}

		Entry.Edges.Sort([](const FZGVisualizeEdgeEntry& Lhs, const FZGVisualizeEdgeEntry& Rhs) { return Lhs.EdgeIndex < Rhs.EdgeIndex; });
	}

	CachedShapeHash = ZoneGraphData->GetCombinedShapeHash();
}

void AZoneGraphDrawActor::RedrawLines()
{
	if (!ZoneGraphData.IsValid())
	{
		return;
	}

	const UZoneGraphSettings* ZoneGraphSettings = GetDefault<UZoneGraphSettings>();
	if (ZoneGraphSettings == nullptr)
	{
		return;
	}

	FZGVisualizeSettings EffectiveSettings = DrawSettings;

	// 标签没解析出来时，所有 Zone 看起来都是普通道路，只看路口会一条线都画不出来，所以退化成全画。
	if (!bIntersectionFilterValid && EffectiveSettings.HasLayer(EZGVisualizeLayer::IntersectionOnly))
	{
		EffectiveSettings.SetLayer(EZGVisualizeLayer::IntersectionOnly, false);
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	Renderer.RebuildNetwork(ZoneGraphData->GetStorage(), EffectiveSettings, ZoneEntries, ZoneGraphSettings->GetTagInfos());
	UpdateNetworkLineVisibility();
}

TConstArrayView<FZoneShapeSnapshot> AZoneGraphDrawActor::GetActiveOrDraftSnapshots(const bool bPreferDraft) const
{
	if (bPreferDraft && bHasEditDraft && EditDraftSnapshots.Num() > 0)
	{
		return EditDraftSnapshots;
	}

	if (const AZoneGraphData* ActiveData = ZoneGraphData.Get())
	{
		return ActiveData->GetShapeSnapshots();
	}

	if (const AZoneGraphData* SourceData = RoadEditorSourceData.Get())
	{
		return SourceData->GetShapeSnapshots();
	}

	return TConstArrayView<FZoneShapeSnapshot>();
}

bool AZoneGraphDrawActor::QuerySlotCandidateConnectedTurns(
	const int32 SnapshotIndex,
	const int32 EntryId,
	const int32 SlotIndex,
	int32& OutConnectedTurnsMask) const
{
	if (!bHasCandidateSlotConnections)
	{
		return false;
	}

	int32 KeyZoneIndex = SnapshotIndex;
	if (bHasEditDraft && EditDraftSnapshots.IsValidIndex(SnapshotIndex))
	{
		const int32 MappedZoneIndex = EditDraftSnapshots[SnapshotIndex].ZoneIndex;
		if (MappedZoneIndex != INDEX_NONE)
		{
			KeyZoneIndex = MappedZoneIndex;
		}
	}

	if (const FSlotConnections* Found = CandidateSlotConnections.Find(FIntVector(KeyZoneIndex, EntryId, SlotIndex)))
	{
		OutConnectedTurnsMask = Found->Turns;
		return true;
	}

	if (KeyZoneIndex != SnapshotIndex)
	{
		if (const FSlotConnections* FallbackFound = CandidateSlotConnections.Find(FIntVector(SnapshotIndex, EntryId, SlotIndex)))
		{
			OutConnectedTurnsMask = FallbackFound->Turns;
			return true;
		}
	}

	return false;
}

bool AZoneGraphDrawActor::CanToggleManagedSimulation() const
{
	if (OnStartRunRequested.IsBound())
	{
		return true;
	}
	if (const UWorld* World = GetWorld())
	{
		if (const UTrafficSimSubsystem* SimSub = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			return SimSub->IsManagedSimulationConfigured();
		}
	}
	return false;
}

bool AZoneGraphDrawActor::IsManagedSimulationRunning() const
{
	if (const UWorld* World = GetWorld())
	{
		if (const UTrafficSimSubsystem* SimSub = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			return SimSub->IsManagedSimulationRunning();
		}
	}
	return false;
}

bool AZoneGraphDrawActor::RequestToggleManagedSimulation(FString& OutFeedback)
{
	OutFeedback.Reset();
	UWorld* World = GetWorld();
	UTrafficSimSubsystem* SimSub = World ? World->GetSubsystem<UTrafficSimSubsystem>() : nullptr;
	if (!SimSub)
	{
		OutFeedback = TEXT("TrafficSimSubsystem 不可用。");
		return false;
	}

	if (SimSub->IsManagedSimulationRunning())
	{
		if (OnStopRunRequested.IsBound())
		{
			OnStopRunRequested.Execute();
		}
		else
		{
			SimSub->StopManagedSimulation(true);
		}
		OutFeedback = TEXT("已停止车流仿真并清理在途车辆。");
		return true;
	}

	if (HasPendingZoneGraphEdits())
	{
		OutFeedback = TEXT("存在未应用的路网草稿，请先应用或放弃草稿后再开始运行。");
		return false;
	}

	ClearSelection();
	HideSignalPanel();
	HideEdgeMarkers();
	HideIntersectionMarkers();
	SetIdleHideNetworkLines(true);

	FString StartError;
	const bool bStarted = OnStartRunRequested.IsBound()
		? OnStartRunRequested.Execute(StartError)
		: SimSub->StartManagedSimulation(StartError);
	if (!bStarted)
	{
		OutFeedback = StartError.IsEmpty() ? TEXT("启动车流仿真失败。") : StartError;
		return false;
	}

	OutFeedback = TEXT("车流仿真已启动。");
	return true;
}
