// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZGVizOverlayWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/BorderSlot.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/PanelWidget.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "TrafficSimSubsystem.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"

namespace
{
	UTextBlock* FindDescendantTextBlock(UWidget* Widget)
	{
		if (!Widget)
		{
			return nullptr;
		}
		if (UTextBlock* TextBlock = Cast<UTextBlock>(Widget))
		{
			return TextBlock;
		}
		if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 Idx = 0; Idx < Panel->GetChildrenCount(); ++Idx)
			{
				if (UTextBlock* Found = FindDescendantTextBlock(Panel->GetChildAt(Idx)))
				{
					return Found;
				}
			}
		}
		return nullptr;
	}
}

void UZGVizOverlayWidget::SetDrawActor(AZoneGraphDrawActor* InDrawActor)
{
	if (AZoneGraphDrawActor* PreviousActor = DrawActor.Get())
	{
		PreviousActor->OnEditDraftChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleDraftChanged);
		PreviousActor->OnSelectionChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleSelectionChanged);
		PreviousActor->OnEditModeChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleEditModeChanged);
	}
	DrawActor = InDrawActor;
	if (InDrawActor != nullptr)
	{
		InDrawActor->OnEditDraftChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleDraftChanged);
		InDrawActor->OnSelectionChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleSelectionChanged);
		InDrawActor->OnEditModeChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleEditModeChanged);
	}
}

void UZGVizOverlayWidget::SetFeedback(const FText& InFeedback)
{
	FeedbackMessage = InFeedback;
	RefreshStatus();
}

TSharedRef<SWidget> UZGVizOverlayWidget::RebuildWidget()
{
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		BuildFallbackTree();
	}

	if (ContentCanvas != nullptr)
	{
		ContentCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}

	return Super::RebuildWidget();
}

void UZGVizOverlayWidget::NativeConstruct()
{
	Super::NativeConstruct();
	bSupportsCollapsedToolbar = (StatusChipsRow != nullptr || FeedbackBanner != nullptr);
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		Actor->OnEditDraftChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleDraftChanged);
		Actor->OnSelectionChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleSelectionChanged);
		Actor->OnEditModeChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleEditModeChanged);
	}
	if (UWorld* World = GetWorld())
	{
		if (URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>())
		{
			TrafficControl->OnPhaseChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleTrafficPhaseChanged);
		}
		if (UTrafficSimSubsystem* TrafficSim = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			TrafficSim->OnManagedSimulationStateChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleManagedSimulationStateChanged);
			TrafficSim->OnSimulationSpeedChanged.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleSimulationSpeedChanged);
		}
	}
	EnsureRuntimeSpeedButtons();
	if (ScanButton != nullptr) ScanButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleScanClicked);
	if (PublishButton != nullptr) PublishButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandlePublishClicked);
	if (ValidateButton != nullptr) ValidateButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleValidateClicked);
	if (PrepareTrafficButton != nullptr) PrepareTrafficButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandlePrepareTrafficClicked);
	if (DiscardButton != nullptr) DiscardButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleDiscardClicked);
	if (CloseButton != nullptr) CloseButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleCloseClicked);
	if (StartButton != nullptr) StartButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleStartClicked);
	if (PauseButton != nullptr) PauseButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandlePauseClicked);
	if (SpeedScaleButton != nullptr) SpeedScaleButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleSpeedScaleClicked);
	if (RoadModeButton != nullptr) RoadModeButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleRoadModeClicked);
	if (SignalModeButton != nullptr) SignalModeButton->OnClicked.AddUniqueDynamic(this, &UZGVizOverlayWidget::HandleSignalModeClicked);
	RefreshStatus();
}

void UZGVizOverlayWidget::NativeDestruct()
{
	if (UWorld* World = GetWorld())
	{
		if (URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>())
		{
			TrafficControl->OnPhaseChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleTrafficPhaseChanged);
		}
		if (UTrafficSimSubsystem* TrafficSim = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			TrafficSim->OnManagedSimulationStateChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleManagedSimulationStateChanged);
			TrafficSim->OnSimulationSpeedChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleSimulationSpeedChanged);
		}
	}
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		Actor->OnEditDraftChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleDraftChanged);
		Actor->OnSelectionChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleSelectionChanged);
		Actor->OnEditModeChanged.RemoveDynamic(this, &UZGVizOverlayWidget::HandleEditModeChanged);
	}
	Super::NativeDestruct();
}

void UZGVizOverlayWidget::HandleDraftChanged()
{
	FeedbackMessage = FText::GetEmpty();
	RefreshStatus();
}

void UZGVizOverlayWidget::HandleSelectionChanged(int32 ZoneIndex, int32 EdgeIndex)
{
	RefreshStatus();
}

void UZGVizOverlayWidget::HandleEditModeChanged(ERoadEditorToolMode /*NewMode*/)
{
	RefreshStatus();
}

void UZGVizOverlayWidget::HandleRoadModeClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		if (UWorld* World = GetWorld())
		{
			if (URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>())
			{
				if (TrafficControl->Phase == ERoadTrafficEditPhase::Unmanaged && Actor->IsRoadEditorDataSetCurrent())
				{
					TrafficControl->RequestEnterDraftEditing();
				}
			}
		}
		Actor->SetEditMode(ERoadEditorToolMode::RoadLane);
	}
}

void UZGVizOverlayWidget::HandleSignalModeClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		if (Actor->VisibleIntersectionZones.IsEmpty())
		{
			Actor->ScanIntersectionsInView();
			if (!Actor->bShowMarkersOnScan)
			{
				Actor->ShowIntersectionMarkers();
			}
		}
		bEditToolsExpanded = true;
		Actor->SetEditMode(ERoadEditorToolMode::SignalPhase);
	}
}

void UZGVizOverlayWidget::HandleScanClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		if (Actor->IsManagedSimulationRunning())
		{
			FString StopFeedback;
			Actor->RequestToggleManagedSimulation(StopFeedback);
		}
		Actor->SetIdleHideNetworkLines(false);
		Actor->ScanIntersectionsInView();
		if (!Actor->IsRoadEditorDataSetCurrent())
		{
			SetFeedback(FText::FromString(Actor->LastRoadEditorError));
			return;
		}
		if (!Actor->bShowMarkersOnScan)
		{
			Actor->ShowIntersectionMarkers();
		}
		bEditToolsExpanded = true;
		if (UWorld* World = GetWorld())
		{
			if (URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>())
			{
				if (TrafficControl->Phase == ERoadTrafficEditPhase::Unmanaged)
				{
					TrafficControl->RequestEnterDraftEditing();
				}
			}
		}
		SetFeedback(Actor->VisibleIntersectionZones.IsEmpty()
			? FText::FromString(TEXT("没有扫描到路口，请检查相机视野和路口标签。"))
			: FText::GetEmpty());
	}
}

void UZGVizOverlayWidget::HandlePublishClicked()
{
	AZoneGraphDrawActor* Actor = DrawActor.Get();
	if (!Actor)
	{
		return;
	}

	UWorld* World = GetWorld();
	URoadTrafficEditSubsystem* TrafficControl = World ? World->GetSubsystem<URoadTrafficEditSubsystem>() : nullptr;
	if (bSupportsCollapsedToolbar && TrafficControl && TrafficControl->Phase == ERoadTrafficEditPhase::Unmanaged)
	{
		if (!TrafficControl->RequestEnterDraftEditing())
		{
			bPendingAutoPublish = false;
			SetFeedback(FText::FromString(TrafficControl->LastError.IsEmpty() ? TEXT("无法进入草稿编辑清理车流。") : TrafficControl->LastError));
			return;
		}
		if (TrafficControl->Phase == ERoadTrafficEditPhase::Preparing)
		{
			bPendingAutoPublish = true;
			SetFeedback(FText::FromString(TEXT("正在清理车流并应用修改…")));
			RefreshStatus();
			return;
		}
	}

	bPendingAutoPublish = false;
	SetFeedback(FText::FromString(Actor->ApplyRoadEditorDraft()
		? FString(TEXT("车道连接已应用，车流保持暂停。")) : Actor->LastRebuildError));
}

void UZGVizOverlayWidget::HandleValidateClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		Actor->ValidateZoneGraphEditDraft();
	}
}

void UZGVizOverlayWidget::HandlePrepareTrafficClicked()
{
	AZoneGraphDrawActor* Actor = DrawActor.Get();
	UWorld* World = GetWorld();
	URoadTrafficEditSubsystem* TrafficControl = World != nullptr ? World->GetSubsystem<URoadTrafficEditSubsystem>() : nullptr;
	if (Actor == nullptr || TrafficControl == nullptr)
	{
		SetFeedback(FText::FromString(TEXT("车流编辑协调器不可用。")));
		return;
	}
	if (!Actor->IsRoadEditorDataSetCurrent())
	{
		SetFeedback(FText::FromString(TEXT("路网数据集已变化，请关闭并重新打开编辑器。")));
		return;
	}
	if (!TrafficControl->RequestEnterDraftEditing())
	{
		SetFeedback(FText::FromString(TrafficControl->LastError));
		return;
	}
	SetFeedback(FText::FromString(TrafficControl->Phase == ERoadTrafficEditPhase::DraftEditing
		? TEXT("TrafficSim 车辆和生成点已清理。")
		: TEXT("已请求停止受控车流；等待 Mass 帧末清理。")));
}

void UZGVizOverlayWidget::HandleTrafficPhaseChanged(ERoadTrafficEditPhase Phase, const FString& Error)
{
	const UWorld* World = GetWorld();
	const URoadTrafficEditSubsystem* TrafficControl = World != nullptr ? World->GetSubsystem<URoadTrafficEditSubsystem>() : nullptr;
	if (TrafficControl != nullptr && TrafficControl->Phase == Phase)
	{
		if (!Error.IsEmpty())
		{
			bPendingAutoPublish = false;
			FeedbackMessage = FText::FromString(Error);
		}
		else if (Phase == ERoadTrafficEditPhase::DraftEditing)
		{
			if (bPendingAutoPublish)
			{
				bPendingAutoPublish = false;
				if (AZoneGraphDrawActor* Actor = DrawActor.Get(); Actor && Actor->HasPendingZoneGraphEdits())
				{
					const bool bApplied = Actor->ApplyRoadEditorDraft();
					FeedbackMessage = FText::FromString(bApplied
						? FString(TEXT("车道连接已应用，车流保持暂停。"))
						: Actor->LastRebuildError);
				}
			}
			else
			{
				FeedbackMessage = FText::FromString(TEXT("TrafficSim 车辆和生成点已清理。"));
			}
		}
		else if (Phase == ERoadTrafficEditPhase::Blocked)
		{
			bPendingAutoPublish = false;
		}
	}
	RefreshStatus();
}

void UZGVizOverlayWidget::HandleDiscardClicked()
{
	bPendingAutoPublish = false;
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		Actor->DiscardZoneGraphEditDraft();
	}
}

void UZGVizOverlayWidget::HandleCloseClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		if (bSupportsCollapsedToolbar)
		{
			bPendingAutoPublish = false;
			Actor->ClearSelection();
			Actor->HideSignalPanel();
			Actor->HideEdgeMarkers();
			Actor->HideIntersectionMarkers();
			Actor->SetIdleHideNetworkLines(true);
			if (UWorld* World = GetWorld())
			{
				if (URoadTrafficEditSubsystem* TrafficControl = World->GetSubsystem<URoadTrafficEditSubsystem>())
				{
					if (!Actor->HasPendingZoneGraphEdits() && TrafficControl->Phase == ERoadTrafficEditPhase::DraftEditing)
					{
						FString DummyExitError;
						TrafficControl->ExitDraftEditingForSimulation(DummyExitError);
					}
				}
			}
			bEditToolsExpanded = false;
			FeedbackMessage = FText::GetEmpty();
			RefreshStatus();
			return;
		}
		if (!Actor->CloseRoadEditor())
		{
			SetFeedback(FText::FromString(Actor->LastRoadEditorError));
		}
	}
}

void UZGVizOverlayWidget::HandleStartClicked()
{
	if (AZoneGraphDrawActor* Actor = DrawActor.Get())
	{
		FString Feedback;
		const bool bToggled = Actor->RequestToggleManagedSimulation(Feedback);
		if (bToggled && Actor->IsManagedSimulationRunning())
		{
			bEditToolsExpanded = false;
		}
		SetFeedback(FText::FromString(Feedback));
	}
}

void UZGVizOverlayWidget::HandleManagedSimulationStateChanged(bool /*bIsRunning*/)
{
	RefreshStatus();
}

void UZGVizOverlayWidget::HandlePauseClicked()
{
	if (UWorld* World = GetWorld())
	{
		if (UTrafficSimSubsystem* TrafficSim = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			TrafficSim->ToggleSimulationPaused();
		}
	}
}

void UZGVizOverlayWidget::HandleSpeedScaleClicked()
{
	if (UWorld* World = GetWorld())
	{
		if (UTrafficSimSubsystem* TrafficSim = World->GetSubsystem<UTrafficSimSubsystem>())
		{
			TrafficSim->CycleSimulationTimeScale();
		}
	}
}

void UZGVizOverlayWidget::HandleSimulationSpeedChanged(float /*EffectiveTimeScale*/, bool /*bIsPaused*/)
{
	RefreshStatus();
}

void UZGVizOverlayWidget::RefreshStatus()
{
	AZoneGraphDrawActor* Actor = DrawActor.Get();
	const UWorld* World = GetWorld();
	const URoadTrafficEditSubsystem* TrafficControl = World != nullptr ? World->GetSubsystem<URoadTrafficEditSubsystem>() : nullptr;
	const bool bExpanded = bEditToolsExpanded
		|| (Actor != nullptr && (Actor->IsEdgeViewActive() || Actor->IsEdgePanelVisible() || Actor->IsSignalPanelVisible()
			|| Actor->ActiveEditMode == ERoadEditorToolMode::SignalPhase
			|| Actor->HasPendingZoneGraphEdits() || Actor->LastDraftValidation.bHasResult))
		|| (TrafficControl != nullptr && TrafficControl->Phase != ERoadTrafficEditPhase::Unmanaged);

	FText Status = FText::FromString(TEXT("路网编辑器不可用。"));
	if (Actor != nullptr)
	{
		const FZGVizDraftValidationResult& Result = Actor->LastDraftValidation;
		if (bSupportsCollapsedToolbar)
		{
			if (Result.bHasResult && Result.bSucceeded)
			{
				Status = FText::FromString(FString::Printf(TEXT("候选通过 · %d区/%d路径"), Result.ZoneCount, Result.LaneCount));
			}
			else if (Result.bHasResult)
			{
				Status = FText::FromString(TEXT("校验失败"));
			}
			else if (!Actor->HasZoneGraphShapeSnapshots())
			{
				Status = FText::FromString(TEXT("缺少快照"));
			}
			else if (Actor->HasPendingZoneGraphEdits())
			{
				Status = FText::FromString(TEXT("草稿待应用"));
			}
			else if (!bExpanded)
			{
				Status = FText::FromString(Actor->IsManagedSimulationRunning() ? TEXT("运行中 · 车流仿真") : TEXT("待机 · 路口"));
			}
			else if (Actor->ActiveEditMode == ERoadEditorToolMode::SignalPhase)
			{
				Status = FText::FromString(Actor->SelectedZoneIndex != INDEX_NONE
					? FString::Printf(TEXT("信号配时 · 路口 %d"), Actor->SelectedZoneIndex)
					: FString::Printf(TEXT("信号配时 · %d路口"), Actor->VisibleIntersectionZones.Num()));
			}
			else
			{
				Status = FText::FromString(FString::Printf(TEXT("编辑中 · %d路口"), Actor->VisibleIntersectionZones.Num()));
			}
		}
		else if (Result.bHasResult && Result.bSucceeded)
		{
			Status = FText::FromString(FString::Printf(
				TEXT("上次候选图结构校验通过：%d 个区域、%d 条路径、%d 个连接。%s尚未发布，也未校验信号或车辆生成。"),
				Result.ZoneCount, Result.LaneCount, Result.LinkCount,
				Result.bPreviewDrawn
					? (Actor->bOverlayActiveNetworkInPreview ? TEXT("已叠加候选和活动路网。") : TEXT("仅显示候选预览，活动线已暂时隐藏。"))
					: TEXT("未绘制候选预览线。")));
		}
		else if (Result.bHasResult)
		{
			Status = FText::FromString(FString::Printf(TEXT("结构校验失败：%s。活动路网未改变，可修改或放弃草稿。"), *Result.Error));
		}
		else if (!Actor->HasZoneGraphShapeSnapshots())
		{
			Status = FText::FromString(TEXT("当前路网缺少形状快照，无法编辑。请先在地图副本中构建 ZoneGraph。"));
		}
		else if (Actor->HasPendingZoneGraphEdits())
		{
			Status = FText::FromString(TEXT("草稿尚未校验。线条和路径数量仍来自活动路网。"));
		}
		else
		{
			Status = FText::FromString(TEXT("选择路口、边和车道；修改只会暂存在草稿中。"));
		}
	}

	FText TrafficStatus = FText::FromString(bSupportsCollapsedToolbar ? TEXT("未清车") : TEXT("车流尚未接管；草稿不会修改活动路网。"));
	if (TrafficControl != nullptr)
	{
		switch (TrafficControl->Phase)
		{
		case ERoadTrafficEditPhase::Preparing:
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar
				? TEXT("等待清理")
				: TEXT("已阻止受控生成，等待 Mass 帧末清理车辆和生成点。"));
			break;
		case ERoadTrafficEditPhase::DraftEditing:
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar
				? TEXT("车流已清理")
				: TEXT("车辆和生成点已清理，可以应用车道修改。"));
			break;
		case ERoadTrafficEditPhase::Blocked:
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar
				? TEXT("受阻异常")
				: TEXT("受控编辑遇到异常；受控生成仍暂停，请排查后重试。"));
			break;
		default:
			break;
		}
	}
	const bool bIsSimRunning = (Actor != nullptr && Actor->IsManagedSimulationRunning());
	const UTrafficSimSubsystem* TrafficSim = World != nullptr ? World->GetSubsystem<UTrafficSimSubsystem>() : nullptr;
	const bool bSimPaused = (TrafficSim != nullptr && TrafficSim->IsSimulationPaused());
	const float ConfiguredScale = (TrafficSim != nullptr) ? TrafficSim->GetSimulationTimeScale() : 1.0f;

	if (bIsSimRunning && TrafficControl != nullptr && TrafficControl->Phase == ERoadTrafficEditPhase::Unmanaged)
	{
		if (bSimPaused)
		{
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar ? TEXT("仿真已暂停") : TEXT("车流仿真已暂停，可拖动镜头观察路口。"));
		}
		else if (ConfiguredScale > 1.05f)
		{
			const int32 RoundedScale = FMath::RoundToInt(ConfiguredScale);
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar
				? FString::Printf(TEXT("仿真运行中 %dx"), RoundedScale)
				: FString::Printf(TEXT("托管确定性车流仿真正在运行（%dx 加速）。"), RoundedScale));
		}
		else
		{
			TrafficStatus = FText::FromString(bSupportsCollapsedToolbar ? TEXT("仿真运行中") : TEXT("托管确定性车流仿真正在运行。"));
		}
	}
	if (StatusText != nullptr) StatusText->SetText(Status);
	if (TrafficStatusText != nullptr) TrafficStatusText->SetText(TrafficStatus);
	if (FeedbackText != nullptr) FeedbackText->SetText(FeedbackMessage);
	if (ScanButton != nullptr) ScanButton->SetIsEnabled(Actor != nullptr);
	if (ValidateButton != nullptr) ValidateButton->SetIsEnabled(Actor != nullptr);
	if (PrepareTrafficButton != nullptr) PrepareTrafficButton->SetIsEnabled(Actor != nullptr && TrafficControl != nullptr
		&& TrafficControl->Phase != ERoadTrafficEditPhase::Preparing && TrafficControl->Phase != ERoadTrafficEditPhase::DraftEditing);
	if (DiscardButton != nullptr) DiscardButton->SetIsEnabled(Actor != nullptr && Actor->HasPendingZoneGraphEdits());
	if (CloseButton != nullptr) CloseButton->SetIsEnabled(Actor != nullptr);
	if (PublishButton != nullptr)
	{
		const bool bPhaseAllowsPublish = TrafficControl != nullptr
			&& (TrafficControl->Phase == ERoadTrafficEditPhase::DraftEditing
				|| (bSupportsCollapsedToolbar && TrafficControl->Phase == ERoadTrafficEditPhase::Unmanaged));
		PublishButton->SetIsEnabled(Actor && Actor->HasPendingZoneGraphEdits() && bPhaseAllowsPublish);
	}
	if (StartButton != nullptr)
	{
		const bool bCanToggleRun = (Actor != nullptr && Actor->CanToggleManagedSimulation())
			&& (TrafficControl == nullptr || (TrafficControl->Phase != ERoadTrafficEditPhase::Preparing && TrafficControl->Phase != ERoadTrafficEditPhase::Blocked))
			&& (bIsSimRunning || (Actor != nullptr && !Actor->HasPendingZoneGraphEdits()));
		StartButton->SetIsEnabled(bCanToggleRun);
		if (UTextBlock* StartLabel = FindDescendantTextBlock(StartButton))
		{
			StartLabel->SetText(FText::FromString(bIsSimRunning ? TEXT("停止运行") : (bCanToggleRun ? TEXT("开始运行") : TEXT("开始运行（待接入）"))));
		}
		if (bIsSimRunning)
		{
			StartButton->SetBackgroundColor(FLinearColor(0.82f, 0.26f, 0.20f, 1.0f));
		}
		else if (bCanToggleRun)
		{
			StartButton->SetBackgroundColor(FLinearColor(0.10f, 0.62f, 0.36f, 1.0f));
		}
	}

	const ESlateVisibility RuntimeSpeedVis = (bIsSimRunning && !bExpanded) ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
	if (PauseButton != nullptr)
	{
		PauseButton->SetVisibility(RuntimeSpeedVis);
		PauseButton->SetIsEnabled(bIsSimRunning);
		if (UTextBlock* PauseLabel = FindDescendantTextBlock(PauseButton))
		{
			PauseLabel->SetText(FText::FromString(bSimPaused ? TEXT("继续") : TEXT("暂停")));
		}
		PauseButton->SetBackgroundColor(bSimPaused
			? FLinearColor(0.90f, 0.56f, 0.12f, 1.0f)
			: FLinearColor(0.20f, 0.27f, 0.35f, 1.0f));
	}
	if (SpeedScaleButton != nullptr)
	{
		SpeedScaleButton->SetVisibility(RuntimeSpeedVis);
		SpeedScaleButton->SetIsEnabled(bIsSimRunning);
		if (UTextBlock* SpeedLabel = FindDescendantTextBlock(SpeedScaleButton))
		{
			const int32 RoundedScale = FMath::RoundToInt(ConfiguredScale);
			const FString ScaleStr = FMath::IsNearlyEqual(ConfiguredScale, static_cast<float>(RoundedScale), 0.05f)
				? FString::Printf(TEXT("%dx"), RoundedScale)
				: FString::Printf(TEXT("%.1fx"), ConfiguredScale);
			SpeedLabel->SetText(FText::FromString(ScaleStr));
		}
		SpeedScaleButton->SetBackgroundColor((!bSimPaused && ConfiguredScale > 1.05f)
			? FLinearColor(0.08f, 0.58f, 0.68f, 1.0f)
			: FLinearColor(0.20f, 0.27f, 0.35f, 1.0f));
	}

	const bool bSignalMode = (Actor != nullptr && Actor->ActiveEditMode == ERoadEditorToolMode::SignalPhase);
	if (RoadModeButton != nullptr)
	{
		RoadModeButton->SetIsEnabled(Actor != nullptr);
		RoadModeButton->SetBackgroundColor(bSignalMode ? FLinearColor(0.16f, 0.21f, 0.27f, 0.92f) : FLinearColor(0.12f, 0.48f, 0.88f, 1.0f));
	}
	if (SignalModeButton != nullptr)
	{
		SignalModeButton->SetIsEnabled(Actor != nullptr);
		SignalModeButton->SetBackgroundColor(bSignalMode ? FLinearColor(0.96f, 0.65f, 0.14f, 1.0f) : FLinearColor(0.16f, 0.21f, 0.27f, 0.92f));
	}

	if (bSupportsCollapsedToolbar)
	{
		const ESlateVisibility IdleVis = bExpanded ? ESlateVisibility::Collapsed : ESlateVisibility::Visible;
		const ESlateVisibility EditVis = bExpanded ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;

		if (ScanButton != nullptr) ScanButton->SetVisibility(IdleVis);
		if (StartButton != nullptr) StartButton->SetVisibility(IdleVis);
		if (RoadModeButton != nullptr) RoadModeButton->SetVisibility(EditVis);
		if (SignalModeButton != nullptr) SignalModeButton->SetVisibility(EditVis);
		if (PublishButton != nullptr) PublishButton->SetVisibility(EditVis);
		if (CloseButton != nullptr) CloseButton->SetVisibility(EditVis);
		if (PrepareTrafficButton != nullptr) PrepareTrafficButton->SetVisibility(EditVis);
		if (ValidateButton != nullptr) ValidateButton->SetVisibility(EditVis);
		if (DiscardButton != nullptr) DiscardButton->SetVisibility(EditVis);
		if (StatusChipsRow != nullptr) StatusChipsRow->SetVisibility(ESlateVisibility::Visible);
		if (FeedbackBanner != nullptr)
		{
			FeedbackBanner->SetVisibility(!FeedbackMessage.IsEmpty() ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
		}
	}

	OnRoadEditorStatusChanged(Status, FeedbackMessage);
}

void UZGVizOverlayWidget::EnsureRuntimeSpeedButtons()
{
	if ((PauseButton != nullptr && SpeedScaleButton != nullptr) || StartButton == nullptr || WidgetTree == nullptr)
	{
		return;
	}

	// 沿着 StartButton 向上寻找最近的 UHorizontalBox 容器，避免插入进仅允许单子节点的包装控件
	UHorizontalBox* TargetRow = nullptr;
	UWidget* RowChild = StartButton;
	while (RowChild != nullptr)
	{
		UPanelWidget* ParentPanel = RowChild->GetParent();
		if (UHorizontalBox* HBox = Cast<UHorizontalBox>(ParentPanel))
		{
			TargetRow = HBox;
			break;
		}
		RowChild = ParentPanel;
	}

	if (TargetRow == nullptr || RowChild == nullptr)
	{
		return;
	}

	const int32 StartIdx = TargetRow->GetChildIndex(RowChild);
	const UTextBlock* RefText = FindDescendantTextBlock(StartButton);

	auto MakeSpeedControlButton = [this, RefText](const FName ButtonName, const FString& InitialLabel) -> UButton*
	{
		UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), ButtonName);
		UTextBlock* Text = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		if (Button != nullptr && Text != nullptr)
		{
			Button->SetStyle(StartButton->GetStyle());
			Text->SetText(FText::FromString(InitialLabel));
			if (RefText != nullptr)
			{
				Text->SetFont(RefText->GetFont());
				Text->SetColorAndOpacity(RefText->GetColorAndOpacity());
			}
			else
			{
				FSlateFontInfo Font = Text->GetFont();
				Font.Size = 14;
				Text->SetFont(Font);
				Text->SetColorAndOpacity(FSlateColor(FLinearColor::White));
			}
			Text->SetJustification(ETextJustify::Center);
			Button->AddChild(Text);
		}
		return Button;
	};

	int32 InsertIndex = (StartIdx != INDEX_NONE) ? (StartIdx + 1) : TargetRow->GetChildrenCount();
	auto InsertSpeedButton = [TargetRow, &InsertIndex](UButton* Button)
	{
		if (Button == nullptr)
		{
			return;
		}
		if (UHorizontalBoxSlot* NewSlot = Cast<UHorizontalBoxSlot>(TargetRow->InsertChildAt(InsertIndex, Button)))
		{
			NewSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			NewSlot->SetPadding(FMargin(4.0f, 0.0f, 0.0f, 0.0f));
			NewSlot->SetVerticalAlignment(VAlign_Fill);
		}
		++InsertIndex;
	};

	if (PauseButton == nullptr)
	{
		PauseButton = MakeSpeedControlButton(TEXT("PauseButton"), TEXT("暂停"));
		InsertSpeedButton(PauseButton);
	}
	if (SpeedScaleButton == nullptr)
	{
		SpeedScaleButton = MakeSpeedControlButton(TEXT("SpeedScaleButton"), TEXT("1x"));
		InsertSpeedButton(SpeedScaleButton);
	}
}

void UZGVizOverlayWidget::BuildFallbackTree()
{
	ContentCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("ContentCanvas"));
	USizeBox* PanelSize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("RoadEditorSize"));
	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("RoadEditorBackdrop"));
	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("RoadEditorColumn"));
	UTextBlock* Title = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("RoadEditorTitle"));
	StatusText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("StatusText"));
	FeedbackText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("FeedbackText"));
	TrafficStatusText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TrafficStatusText"));
	UTextBlock* Hint = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("RoadEditorHint"));
	UHorizontalBox* Actions = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("RoadEditorActions"));
	UHorizontalBox* ModeActions = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("RoadEditorModeActions"));
	UHorizontalBox* ExitActions = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("RoadEditorExitActions"));
	UHorizontalBox* FutureActions = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("RoadEditorFutureActions"));

	if (ContentCanvas == nullptr || PanelSize == nullptr || Backdrop == nullptr || Column == nullptr
		|| Title == nullptr || StatusText == nullptr || FeedbackText == nullptr || TrafficStatusText == nullptr || Hint == nullptr
		|| Actions == nullptr || ModeActions == nullptr || ExitActions == nullptr || FutureActions == nullptr)
	{
		return;
	}

	const auto MakeButton = [this](const FName Name, const FString& Label)
	{
		UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), Name);
		UTextBlock* Text = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		if (Button != nullptr && Text != nullptr)
		{
			Text->SetText(FText::FromString(Label));
			FSlateFontInfo Font = Text->GetFont();
			Font.Size = 14;
			Text->SetFont(Font);
			Button->AddChild(Text);
		}
		return Button;
	};
	const auto AddButton = [](UHorizontalBox* Row, UButton* Button)
	{
		if (Button != nullptr)
		{
			if (UHorizontalBoxSlot* ButtonSlot = Row->AddChildToHorizontalBox(Button))
			{
				ButtonSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
				ButtonSlot->SetPadding(FMargin(2.0f));
			}
		}
	};

	ScanButton = MakeButton(TEXT("ScanButton"), TEXT("扫描路口"));
	ValidateButton = MakeButton(TEXT("ValidateButton"), TEXT("校验 / 预览"));
	RoadModeButton = MakeButton(TEXT("RoadModeButton"), TEXT("路网车道"));
	SignalModeButton = MakeButton(TEXT("SignalModeButton"), TEXT("信号配时"));
	PrepareTrafficButton = MakeButton(TEXT("PrepareTrafficButton"), TEXT("停止并清除车流"));
	DiscardButton = MakeButton(TEXT("DiscardButton"), TEXT("放弃草稿"));
	CloseButton = MakeButton(TEXT("CloseButton"), TEXT("关闭"));
	PublishButton = MakeButton(TEXT("PublishButton"), TEXT("应用车道连接"));
	if (PublishButton) PublishButton->SetBackgroundColor(FLinearColor(0.06f, 0.45f, 0.40f));
	StartButton = MakeButton(TEXT("StartButton"), TEXT("开始运行（待接入）"));
	PauseButton = MakeButton(TEXT("PauseButton"), TEXT("暂停"));
	SpeedScaleButton = MakeButton(TEXT("SpeedScaleButton"), TEXT("1x"));
	AddButton(Actions, ScanButton);
	AddButton(Actions, ValidateButton);
	AddButton(ModeActions, RoadModeButton);
	AddButton(ModeActions, SignalModeButton);
	AddButton(ExitActions, PrepareTrafficButton);
	AddButton(ExitActions, DiscardButton);
	AddButton(ExitActions, CloseButton);
	AddButton(FutureActions, PublishButton);
	AddButton(FutureActions, StartButton);
	AddButton(FutureActions, PauseButton);
	AddButton(FutureActions, SpeedScaleButton);

	Title->SetText(FText::FromString(TEXT("路网编辑 · 草稿模式")));
	Hint->SetText(FText::FromString(TEXT("先预览转向，再停止车流并应用。关闭面板可保留草稿。")));
	StatusText->SetAutoWrapText(true);
	FeedbackText->SetAutoWrapText(true);
	TrafficStatusText->SetAutoWrapText(true);
	Hint->SetAutoWrapText(true);
	Column->AddChildToVerticalBox(Title);
	Column->AddChildToVerticalBox(StatusText);
	Column->AddChildToVerticalBox(TrafficStatusText);
	Column->AddChildToVerticalBox(FeedbackText);
	Column->AddChildToVerticalBox(Actions);
	Column->AddChildToVerticalBox(ModeActions);
	Column->AddChildToVerticalBox(ExitActions);
	Column->AddChildToVerticalBox(FutureActions);
	Column->AddChildToVerticalBox(Hint);
	if (UBorderSlot* BorderSlot = Cast<UBorderSlot>(Backdrop->AddChild(Column))) BorderSlot->SetPadding(FMargin(10.0f));
	Backdrop->SetBrushColor(FLinearColor(0.015f, 0.035f, 0.045f, 0.96f));
	Title->SetColorAndOpacity(FSlateColor(FLinearColor(0.38f, 0.91f, 0.8f)));
	PanelSize->SetWidthOverride(400.0f);
	PanelSize->AddChild(Backdrop);
	if (UCanvasPanelSlot* CanvasSlot = ContentCanvas->AddChildToCanvas(PanelSize))
	{
		CanvasSlot->SetAnchors(FAnchors(0.0f, 0.0f));
		CanvasSlot->SetPosition(FVector2D(16.0f, 16.0f));
		CanvasSlot->SetAutoSize(true);
	}
	WidgetTree->RootWidget = ContentCanvas;
}
