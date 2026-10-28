// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/LineBatchComponent.h"
#include "Components/SceneComponent.h"
#include "Components/WidgetComponent.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "ZGVisualize/ZGVizClickableWidget.h"
#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "RoadNetworkRebuilder.h"
#include "TimerManager.h"
#include "ZoneGraphData.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphSettings.h"
#include "ZoneGraphSubsystem.h"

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

}

AZoneGraphDrawActor::AZoneGraphDrawActor()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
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
	// 这里刻意不走 HideIntersectionMarkers()：它现在会连选中一起清，
	// 而清选中要回头去改 ZoneGraph 的持久线批次，世界正在拆的时候那个存储未必还可靠。
	// Actor 马上就要没了，光标也不必还原（PlayerController 同样在销毁）。
	HideEdgePanel();
	ReleaseEdgeMarkers();
	ReleaseMarkers(false);
	Renderer.Shutdown();
	bVisualizationEnabled = false;

	Super::EndPlay(EndPlayReason);
}

bool AZoneGraphDrawActor::SetVisualizationEnabled(const bool bEnabled)
{
	if (!bEnabled)
	{
		// 可视化关掉之后整套标记 UI 都没有意义了（线都没了，点图标也看不见高亮），
		// 面板、边图标、路口图标、选中、光标一并收干净，和 HideIntersectionMarkers() 一样彻底。
		ClearSelection();     // 内含关面板
		ReleaseEdgeMarkers();
		ReleaseMarkers(true); // 这条路径要还原光标

		Renderer.Shutdown();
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

void AZoneGraphDrawActor::RebuildNetwork()
{
	if (!ResolveZoneGraphData())
	{
		return;
	}

	// 清选中要排在 RebuildModel() 之前 —— 它内部要拿旧的 ZoneEntries 才能找到
	// 上一条选中的边、把线条颜色还原回去。
	ClearSelection();

	RebuildModel();
	RedrawLines();

	// 退出边视图排在重建**之后**：HideEdgeMarkers() 会顺手重挂一遍路口图标，
	// 而那一步要按新的 ZoneEntries 取锚点，放在前面挂出来的还是旧位置。
	HideEdgeMarkers();
}

void AZoneGraphDrawActor::ScanIntersectionsInView()
{
	// 必须先撤掉上一次的高亮，再清空结果数组。
	ClearScannedHighlights();
	VisibleIntersectionZones.Reset();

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
	if (VisibleIntersectionZones.Num() == 0 || ZoneGraphData == nullptr || !Renderer.IsReady())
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
	if (bRestoreMouseCursor && bMarkerCursorSaved)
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
	UClass* WidgetClass = MarkerWidgetClass.Get();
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
		Component->SetInitialSharedLayerName(TEXT("ZGVizMarkers"));
		Component->SetInitialLayerZOrder(MarkerLayerZOrder);
		Component->SetupAttachment(RootComponent);
		Component->RegisterComponent();

		// 钉住整体尺寸：按钮做根时外面没有槽位约束，尺寸完全由内容（图片）撑出来。
		if (!MarkerDrawSize.IsZero())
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
	if (!GetZoneEdges(ZoneIndex, Edges) || Edges.Num() == 0)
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

	// 没指定边图标类时，与路口图标共用一个 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
	UClass* WidgetClass = EdgeMarkerWidgetClass.Get();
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
		Component->SetInitialSharedLayerName(TEXT("ZGVizEdgeMarkers"));
		Component->SetInitialLayerZOrder(MarkerLayerZOrder);
		Component->SetupAttachment(RootComponent);
		Component->RegisterComponent();

		if (!EdgeMarkerDrawSize.IsZero())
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

		const FString Label = FString::Printf(TEXT("Edge %d - %d lane(s)"), Edge.EdgeIndex, Edge.Lanes.Num());
		Marker->Configure(Pick, FText::FromString(Label));

		// 不钉兜底按钮的尺寸，让它按文字自撑：路口图标那个 40x40 是给方形芯片的，
		// 拿来装 "Edge 3 - 2 lane(s)" 这种横条会被挤坏。整体外框仍由 EdgeMarkerDrawSize 约束。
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
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : EdgeMarkerComponents)
	{
		if (UWidgetComponent* Component = Pair.Value)
		{
			Component->DestroyComponent();
		}
	}

	EdgeMarkerComponents.Reset();
}

void AZoneGraphDrawActor::SyncEdgeMarkerSelection()
{
	for (const TPair<int32, TObjectPtr<UWidgetComponent>>& Pair : EdgeMarkerComponents)
	{
		const UWidgetComponent* Component = Pair.Value;
		if (Component == nullptr)
		{
			continue;
		}

		if (UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject()))
		{
			Marker->SetSelected(Pair.Key == SelectedEdgeIndex);
		}
	}
}

void AZoneGraphDrawActor::ShowEdgePanel(const int32 ZoneIndex, const int32 EdgeIndex)
{
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (!GetZoneEdges(ZoneIndex, Edges))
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

	if (EdgeListWidget == nullptr)
	{
		// 没指定面板类时退回 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
		UClass* WidgetClass = EdgeListWidgetClass.Get();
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

		Panel->LaneRowWidgetClass = LaneRowWidgetClass;

		// 车道转向也走同一个模式：面板只回传"哪条车道改成了什么"，写不写、写到哪由这里决定。
		Panel->OnCloseRequested.AddUObject(this, &AZoneGraphDrawActor::HandleEdgePanelCloseRequested);
		Panel->OnSlotTurnTypeChanged.AddUObject(this, &AZoneGraphDrawActor::HandleSlotTurnTypeChanged);
		Panel->OnProfileChanged.AddUObject(this, &AZoneGraphDrawActor::HandleEdgeProfileChanged);
		Panel->AddToViewport(EdgePanelZOrder);

		EdgeListWidget = Panel;

		UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: lane panel created."));
	}

	EdgeListWidget->SetEdge(ZoneIndex, *Edge);

	// 面板按物理入口车道建行，所以同时打印两个数：入口车道数（= 面板行数）与连接路径数
	// （这些车道分叉出来的 FZoneLaneData 总数）。两者常常不等 —— 一条车道若同时允许
	// 直行与左转，就会产生两条路径。
	UE_LOG(LogTemp, Log,
		TEXT("AZoneGraphDrawActor: 面板填充 zone %d 边 %d —— %d 个入口车道 / %d 条连接路径。"),
		ZoneIndex, EdgeIndex, Edge->Slots.Num(), Edge->Lanes.Num());
}

void AZoneGraphDrawActor::HideEdgePanel()
{
	if (EdgeListWidget != nullptr)
	{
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
		SelectEdge(InPick.ZoneIndex, InPick.EdgeIndex);
	}
	else
	{
		// 点路口图标不是"选中"，而是进入这个路口的边视图：收掉路口图标、挂上边图标。
		ShowEdgeMarkers(InPick.ZoneIndex);
	}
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

	if (bVisualizationEnabled)
	{
		// 只改了图层，缓存模型依然有效。
		RedrawLines();
	}
}

void AZoneGraphDrawActor::SetLayerEnabled(const EZGVisualizeLayer Layer, const bool bEnabled)
{
	DrawSettings.SetLayer(Layer, bEnabled);

	if (bVisualizationEnabled)
	{
		RedrawLines();
	}
}

void AZoneGraphDrawActor::SetColorMode(const EZGVisualizeColorMode NewColorMode)
{
	DrawSettings.ColorMode = NewColorMode;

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
	OutEdges.Reset();

	const FZGVisualizeZoneEntry* Zone = FindZoneEntry(ZoneIndex);
	if (Zone == nullptr)
	{
		return false;
	}

	OutEdges = Zone->Edges;

	// 转向是可以在面板上直接改的，RebuildModel() 缓存的那份随时会过期，
	// 所以统一在这里按当前存储现刷一遍，保证出去的数据总是最新的。
	if (ZoneGraphData != nullptr)
	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());
		const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();

		// 物理入口车道（Slot）列表来自作者层快照，不是 storage ——
		// storage 里只有连接路径，同一物理车道会分叉成多条（直行/左转/右转各一条）。
		const TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshots();
		const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
		const FZoneShapeSnapshot* Snapshot = Snapshots.IsValidIndex(SnapshotIndex) ? &Snapshots[SnapshotIndex] : nullptr;

		for (FZGVisualizeEdgeEntry& Edge : OutEdges)
		{
			Edge.LaneTurnTypes.Reset(Edge.Lanes.Num());

			for (const int32 LaneIndex : Edge.Lanes)
			{
				Edge.LaneTurnTypes.Add(Storage.Lanes.IsValidIndex(LaneIndex)
					? Storage.Lanes[LaneIndex].TurnType
					: FZoneLaneSlotType::Straight);
			}

			// 先统计每条物理车道产生了多少条连接路径，仅供面板显示
			TMap<int32, int32> LaneCountBySlot;
			for (const int32 LaneIndex : Edge.Lanes)
			{
				if (Storage.Lanes.IsValidIndex(LaneIndex))
				{
					LaneCountBySlot.FindOrAdd(Storage.Lanes[LaneIndex].SourceSlotIndex)++;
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

			Edge.Slots.Reset();
			if (Snapshot != nullptr && Snapshot->Points.IsValidIndex(Edge.EdgeIndex))
			{
				// 入口车道数由**该点 lane profile 里 Forward 方向的车道数**决定 ——
				// 这正是烘焙时 BuildLanesBetweenPoints 往 SourceSlots 里塞的口径。
				// 不能用 SlotTypes[...].LaneSlots.Num()：那是作者配的约束条数，
				// 可以少于实际车辆数（越界分支）或多于（多余条目用不上）。
				const FZoneLaneProfile EffectiveProfile = Snapshot->GetEffectiveLaneProfile(Edge.EdgeIndex);
				int32 ForwardLaneCount = 0;
				for (const FZoneLaneDesc& LaneDesc : EffectiveProfile.Lanes)
				{
					if (LaneDesc.Direction == EZoneLaneDirection::Forward)
					{
						++ForwardLaneCount;
					}
				}

				const TArray<FSlotInfor>* LaneSlots = Snapshot->SlotTypes.IsValidIndex(Edge.EdgeIndex)
					? &Snapshot->SlotTypes[Edge.EdgeIndex].LaneSlots
					: nullptr;

				for (int32 SlotIndex = 0; SlotIndex < ForwardLaneCount; ++SlotIndex)
				{
					FZGVisualizeSlotEntry& SlotEntry = Edge.Slots.AddDefaulted_GetRef();
					SlotEntry.SlotIndex = SlotIndex;
					// 显示序号从左往右数：SlotIndex 0 在车道组最右侧（profile 按 Lerp(Right, Left) 铺）。
					SlotEntry.DisplayIndex = ForwardLaneCount - SlotIndex;
					SlotEntry.bConfigured = LaneSlots != nullptr && LaneSlots->IsValidIndex(SlotIndex);
					// 未配置的槽没有约束可读，先按 Straight 占位，面板会标出「未配置」。
					SlotEntry.SlotType = SlotEntry.bConfigured ? (*LaneSlots)[SlotIndex].Type : FZoneLaneSlotType::Straight;
					SlotEntry.LaneCount = LaneCountBySlot.FindRef(SlotIndex);
				}

				// 上面按 SlotIndex 升序建表，但 DisplayIndex 是倒序的（车道组最右侧的下标最小、编号最大），
				// 面板照数组顺序建行就会从右往左排。这里按显示序号升序重排一次；
				// 只影响行顺序，回写用的仍是每行自带的 SlotIndex。
				Edge.Slots.Sort([](const FZGVisualizeSlotEntry& Lhs, const FZGVisualizeSlotEntry& Rhs)
				{
					return Lhs.DisplayIndex < Rhs.DisplayIndex;
				});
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
		for (FZGVisualizeEdgeEntry& Edge : OutEdges)
		{
			Edge.LaneTurnTypes.Init(FZoneLaneSlotType::Straight, Edge.Lanes.Num());
		}
	}

	return true;
}

bool AZoneGraphDrawActor::SetLaneTurnType(const int32 LaneIndex, const FZoneLaneSlotType NewType)
{
	if (ZoneGraphData == nullptr)
	{
		return false;
	}

	// 值域校验。这个函数是 BlueprintCallable，蓝图可以传任意字节进来，
	// 不该让面板成为唯一的把关点。
	// 两道都要判：查不到索引的是非法值；查得到但落在末尾那一项的，是引擎
	// 运行期追加的 `_MAX`（值 10）—— 它在 Names 里真实存在，光判 INDEX_NONE 拦不住。
	const UEnum* EnumPtr = StaticEnum<FZoneLaneSlotType>();
	const int32 EnumIndex = EnumPtr != nullptr ? EnumPtr->GetIndexByValue((int64)NewType) : INDEX_NONE;
	if (EnumPtr == nullptr || EnumIndex == INDEX_NONE || EnumIndex >= EnumPtr->NumEnums() - 1)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: %d is not a usable FZoneLaneSlotType, ignoring."), (int32)NewType);
		return false;
	}

	{
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());

		const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();
		if (!Storage.Lanes.IsValidIndex(LaneIndex))
		{
			UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: lane %d is out of range, cannot set its turn type."), LaneIndex);
			return false;
		}

		// 写入**作者层**而非结果层。FZoneLaneData::TurnType 是烘焙时由 SlotTypes 经 ConnectionFilter
		// 算出来的结果，重建会把它整份重算 —— 直接改它在下次重建后必然丢失。
		// 改约束本身，重建据此重新算出新的 TurnType 与连接拓扑。
		const FZoneLaneData& Lane = Storage.Lanes[LaneIndex];

		TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshotsMutable();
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

		FZoneShapeSnapshot& Snapshot = Snapshots[SnapshotIndex];
		if (!Snapshot.SlotTypes.IsValidIndex(Lane.StartEntryId)
			|| !Snapshot.SlotTypes[Lane.StartEntryId].LaneSlots.IsValidIndex(Lane.SourceSlotIndex))
		{
			UE_LOG(LogTemp, Warning,
				TEXT("AZoneGraphDrawActor: zone %d entry %d slot %d out of range (lane %d), cannot write."),
				Lane.ZoneIndex, Lane.StartEntryId, Lane.SourceSlotIndex, LaneIndex);
			return false;
		}

		Snapshot.SlotTypes[Lane.StartEntryId].LaneSlots[Lane.SourceSlotIndex].Type = NewType;
	}

	UE_LOG(LogTemp, Verbose, TEXT("AZoneGraphDrawActor: lane %d turn type set to %s."), LaneIndex, *SlotTypeToString(NewType));

	return true;
}

bool AZoneGraphDrawActor::SetSlotTurnType(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	if (ZoneGraphData == nullptr)
	{
		return false;
	}

	// 与 SetLaneTurnType 同一套值域校验：防蓝图传入 _MAX 或非法字节。
	const UEnum* EnumPtr = StaticEnum<FZoneLaneSlotType>();
	const int32 EnumIndex = EnumPtr != nullptr ? EnumPtr->GetIndexByValue((int64)NewType) : INDEX_NONE;
	if (EnumPtr == nullptr || EnumIndex == INDEX_NONE || EnumIndex >= EnumPtr->NumEnums() - 1)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: %d is not a usable FZoneLaneSlotType, ignoring."), (int32)NewType);
		return false;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());

	TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshotsMutable();
	const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
	if (SnapshotIndex == INDEX_NONE)
	{
		UE_LOG(LogTemp, Warning,
			TEXT("AZoneGraphDrawActor: 找不到 zone %d 对应的形状快照，无法写入入口 %d 槽 %d。"), ZoneIndex, EntryId, SlotIndex);
		return false;
	}

	FZoneShapeSnapshot& Snapshot = Snapshots[SnapshotIndex];
	if (!Snapshot.SlotTypes.IsValidIndex(EntryId))
	{
		UE_LOG(LogTemp, Warning,
			TEXT("AZoneGraphDrawActor: zone %d 没有入口 %d（该形状只有 %d 个入口），无法写入。"),
			ZoneIndex, EntryId, Snapshot.SlotTypes.Num());
		return false;
	}

	// 物理进车道数可能多于作者配的约束条目（SlotTypes 没配够，烘焙时会走越界分支）。
	// 用户第一次改这种槽时把约束补齐到该下标 —— 否则改动无处可写。
	TArray<FSlotInfor>& LaneSlots = Snapshot.SlotTypes[EntryId].LaneSlots;
	if (LaneSlots.Num() <= SlotIndex)
	{
		const int32 PreviousCount = LaneSlots.Num();
		LaneSlots.SetNum(SlotIndex + 1);
		UE_LOG(LogTemp, Log,
			TEXT("AZoneGraphDrawActor: 入口 %d 的约束从 %d 条补齐到 %d 条（槽 %d 原先未配置）。"),
			EntryId, PreviousCount, LaneSlots.Num(), SlotIndex);
	}

	LaneSlots[SlotIndex].Type = NewType;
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

bool AZoneGraphDrawActor::SetEdgeLaneProfile(const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
{
	if (ZoneGraphData == nullptr)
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

	TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshotsMutable();

	const int32 StartSnapshotIndex = FindSnapshotIndexByZone(Snapshots, ZoneIndex);
	if (StartSnapshotIndex == INDEX_NONE)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: zone %d 没有形状快照，无法更换 profile。"), ZoneIndex);
		return false;
	}

	// 要改的目标集合：{快照下标, 入口下标}，用 TSet 去重。
	TSet<TPair<int32, int32>> Targets;
	Targets.Add(TPair<int32, int32>(StartSnapshotIndex, EdgeIndex));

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

	auto ToWorld = [](const FZoneShapeSnapshot& Snapshot, const int32 PointIndex)
	{
		const TArray<FZoneShapePoint>& Points =
			Snapshot.AdjustedPoints.Num() > 0 ? Snapshot.AdjustedPoints : Snapshot.Points;
		return Snapshot.Transform.TransformPosition(Points[PointIndex].Position);
	};

	if (!GetMatchPoints(Snapshots[StartSnapshotIndex]).IsValidIndex(EdgeIndex))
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
			if (FVector::DistSquared(ToWorld(Other, PointIndex), StartWorld) > FMath::Square(MatchTolerance))
			{
				continue;
			}

			// 路段只有一份 profile；路口按匹配到的那个入口改。
			const int32 EntryId = (Other.ShapeType == FZoneShapeType::Spline) ? 0 : PointIndex;
			Targets.Add(TPair<int32, int32>(OtherIndex, EntryId));
			Reached.Add({OtherIndex, PointIndex});
			break;   // 一个形状只认最近的那个点，免得同形状的多个端点重复加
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
				if (FVector::DistSquared(ToWorld(Other, PointIndex), FarWorld) > FMath::Square(MatchTolerance))
				{
					continue;
				}

				const int32 EntryId = (Other.ShapeType == FZoneShapeType::Spline) ? 0 : PointIndex;
				Targets.Add(TPair<int32, int32>(OtherIndex, EntryId));
				break;
			}
		}
	}

	// 应用：换 profile，并把路口点的 SlotTypes 调整到新的朝内车道数。
	int32 AppliedCount = 0;

	for (const TPair<int32, int32>& Target : Targets)
	{
		FZoneShapeSnapshot& Snapshot = Snapshots[Target.Key];
		const int32 EntryId = Target.Value;

		if (Snapshot.ShapeType == FZoneShapeType::Spline)
		{
			if (Snapshot.LaneProfiles.Num() == 0)
			{
				Snapshot.LaneProfiles.AddDefaulted();
			}
			Snapshot.LaneProfiles[0] = *NewProfile;
			++AppliedCount;
			continue;
		}

		if (!Snapshot.LaneProfiles.IsValidIndex(EntryId))
		{
			continue;
		}

		Snapshot.LaneProfiles[EntryId] = *NewProfile;

		// 朝内车道数变了，SlotTypes 必须同步到同样条数，
		// 否则该点会重新掉进 ZoneShapeUtilities.cpp:1257 的越界分支（不赋值也不过滤）。
		if (Snapshot.SlotTypes.IsValidIndex(EntryId))
		{
			int32 ForwardLaneCount = 0;
			for (const FZoneLaneDesc& LaneDesc : Snapshot.GetEffectiveLaneProfile(EntryId).Lanes)
			{
				if (LaneDesc.Direction == EZoneLaneDirection::Forward)
				{
					++ForwardLaneCount;
				}
			}
			Snapshot.SlotTypes[EntryId].LaneSlots.SetNum(ForwardLaneCount);
		}

		++AppliedCount;
	}

	UE_LOG(LogTemp, Log,
		TEXT("AZoneGraphDrawActor: 已把 zone %d 边 %d 所在整段路的 profile 换成「%s」，共改动 %d 个形状入口（几何追踪到 %d 个形状）。"),
		ZoneIndex, EdgeIndex, *NewProfile->Name.ToString(), AppliedCount, Targets.Num());

	return true;
}

bool AZoneGraphDrawActor::RebuildAndApplyZoneGraph()
{
	if (ZoneGraphData == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: RebuildAndApplyZoneGraph called without a resolved ZoneGraphData."));
		return false;
	}

	FZoneGraphStorage Rebuilt;

	{
		// 重建是纯计算（423 个形状约 10ms 量级），与替换一次持锁完成 ——
		// 避免渲染线程在中间读到「新 Zones 配旧 LanePoints」这种半替换状态。
		FScopeLock Lock(&ZoneGraphData->GetStorageLock());

		FRoadNetworkRebuilder::Rebuild(ZoneGraphData->GetShapeSnapshots(), Rebuilt);

		// 逐字段替换。**不能整体赋值**：DataHandle 是注册期赋的运行时句柄，
		// 用 Rebuilt 的无效句柄覆盖它之后，旧句柄在 FZoneGraphLaneHandle::IsValid()
		// 看来仍然有效（它只看 Index 与句柄本身，不看 Generation），会变成静默指错。
		FZoneGraphStorage& Storage = ZoneGraphData->GetStorageMutable();
		Storage.Zones                 = Rebuilt.Zones;
		Storage.Lanes                 = Rebuilt.Lanes;
		Storage.BoundaryPoints        = Rebuilt.BoundaryPoints;
		Storage.LanePoints            = Rebuilt.LanePoints;
		Storage.LaneUpVectors         = Rebuilt.LaneUpVectors;
		Storage.LaneTangentVectors    = Rebuilt.LaneTangentVectors;
		Storage.LanePointProgressions = Rebuilt.LanePointProgressions;
		Storage.LaneLinks             = Rebuilt.LaneLinks;
		Storage.Bounds                = Rebuilt.Bounds;
		Storage.ZoneBVTree            = Rebuilt.ZoneBVTree;
		// DataHandle 不动
	}

	UE_LOG(LogTemp, Log, TEXT("AZoneGraphDrawActor: rebuilt and applied ZoneGraph from snapshots (%d zone / %d lane / %d link)."),
		Rebuilt.Zones.Num(), Rebuilt.Lanes.Num(), Rebuilt.LaneLinks.Num());

	// 面板缓存的 Edge.Lanes 是重建前建的，而重建会改变车道数与下标，必须重跑；
	// 连线也要按新几何重画。
	RebuildModel();
	RedrawLines();

	// 如果边面板正开着，它显示的车道列表与 profile 下拉框也来自重建前的数据，
	// 按新 storage 重填一次 —— 否则换完 profile 面板上还是旧车道。
	if (EdgeListWidget != nullptr && SelectedZoneIndex != INDEX_NONE && SelectedEdgeIndex != INDEX_NONE)
	{
		TArray<FZGVisualizeEdgeEntry> Edges;
		if (GetZoneEdges(SelectedZoneIndex, Edges))
		{
			for (const FZGVisualizeEdgeEntry& Edge : Edges)
			{
				if (Edge.EdgeIndex == SelectedEdgeIndex)
				{
					EdgeListWidget->SetEdge(SelectedZoneIndex, Edge);
					break;
				}
			}
		}
	}

	return true;
}

void AZoneGraphDrawActor::HandleSlotTurnTypeChanged(const int32 ZoneIndex, const int32 EntryId, const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	// 这里**刻意不刷新面板**，两个原因：
	//
	// 1. 这个函数是在 SComboBox 的事件回调栈里被调到的。此刻去重建面板的行，
	//    就会把正在派发事件的 SComboBox 析构掉 —— 而引擎的
	//    SComboBox::OnSelectionChanged_Internal 在 ExecuteIfBound() 之后还要执行
	//    this->SetIsOpen(false)（SComboBox.h:598），回头访问已释放的对象 = use-after-free。
	//    想刷新的话必须推迟一帧（SetTimerForNextTick 之类）。
	// 2. 也确实没什么可刷的：用户刚选的新值已经在那个下拉框里显示了，
	//    标题里也不含转向信息。
	//
	// 写失败时也不回刷（同样是上面的原因），日志里有 Warning 可查。
	if (!SetSlotTurnType(ZoneIndex, EntryId, SlotIndex, NewType))
	{
		return;
	}

	// 写入约束后必须重建，新的 TurnType 与连接拓扑才会生效；
	// 重建会改车道数与连接路径数，面板缓存的 Slots / Edge.Lanes 随之过期，所以连在一起刷新。
	// 推迟一帧的理由同上 —— 不能在这个回调栈里拆控件。
	GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		RebuildAndApplyZoneGraph();
	}));
}

void AZoneGraphDrawActor::HandleEdgeProfileChanged(const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
{
	if (!SetEdgeLaneProfile(ZoneIndex, EdgeIndex, ProfileID))
	{
		return;
	}

	// 与改转向同理：本函数跑在 SComboBox 的事件回调栈里，不能当场重建面板控件。
	// 换 profile 还会改变车道数，所以 storage 与面板都必须重建。
	GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		RebuildAndApplyZoneGraph();
	}));
}

void AZoneGraphDrawActor::ApplySelectionToLines(const int32 PreviousZoneIndex, const int32 PreviousEdgeIndex)
{
	const UZoneGraphSettings* ZoneGraphSettings = GetDefault<UZoneGraphSettings>();
	if (ZoneGraphData == nullptr || ZoneGraphSettings == nullptr)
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
	if (IsValid(ZoneGraphData))
	{
		return true;
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return false;
	}

	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		ZoneGraphData = *It;
		return true;
	}

	UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: no AZoneGraphData found in the world."));

	return false;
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

	if (UWorld* World = GetWorld())
	{
		Renderer.Initialize(World->PersistentLineBatcher);
	}

	if (!Renderer.IsReady())
	{
		UE_LOG(LogTemp, Warning, TEXT("AZoneGraphDrawActor: the world has no persistent line batcher, nothing can be drawn."));
		return false;
	}

	return true;
}

void AZoneGraphDrawActor::RebuildModel()
{
	if (ZoneGraphData == nullptr)
	{
		return;
	}

	FScopeLock Lock(&ZoneGraphData->GetStorageLock());
	const FZoneGraphStorage& Storage = ZoneGraphData->GetStorage();

	ZoneEntries.Reset(Storage.Zones.Num());

	// 多边形点索引 -> 当前 Zone 的 Edges 数组下标。
	TMap<int32, int32> EdgeSlots;

	for (int32 ZoneIndex = 0; ZoneIndex < Storage.Zones.Num(); ++ZoneIndex)
	{
		const FZoneData& Zone = Storage.Zones[ZoneIndex];

		FZGVisualizeZoneEntry& Entry = ZoneEntries.AddDefaulted_GetRef();
		Entry.ZoneIndex = ZoneIndex;
		Entry.bIsIntersection = bIntersectionFilterValid && IntersectionFilter.Pass(Zone.Tags);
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
		const FZoneShapeSnapshot* ZoneSnapshot = nullptr;
		if (ZoneGraphData != nullptr)
		{
			const TArray<FZoneShapeSnapshot>& Snapshots = ZoneGraphData->GetShapeSnapshots();
			const int32 SnapshotIndex = FindSnapshotIndexByZone(Snapshots, Entry.ZoneIndex);
			if (Snapshots.IsValidIndex(SnapshotIndex))
			{
				ZoneSnapshot = &Snapshots[SnapshotIndex];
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
	if (ZoneGraphData == nullptr)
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
}
