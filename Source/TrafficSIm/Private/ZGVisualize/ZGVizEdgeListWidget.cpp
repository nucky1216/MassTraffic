#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/BorderSlot.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/ComboBoxString.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZoneGraphSettings.h"

void UZGVizEdgeListWidget::SetPreviewStatus(const FText& Status)
{
	PreviewStatus = Status;
	RefreshTitle();
}

void UZGVizEdgeListWidget::RefreshTitle()
{
	if (TitleText != nullptr)
	{
		const FText Title = FText::FromString(FString::Printf(TEXT("路口 %d　入口 %d　·　%d 条车道"),
			CurrentZoneIndex, CurrentEdgeIndex, CurrentSlotCount));
		TitleText->SetText(PreviewStatus.IsEmpty() ? Title : FText::Format(FText::FromString(TEXT("{0}\n{1}")), Title, PreviewStatus));
	}
}

void UZGVizEdgeListWidget::SetEdge(const int32 InZoneIndex, const FZGVisualizeEdgeEntry& InEdge)
{
	UClass* WidgetClass = LaneRowWidgetClass.Get();
	if (WidgetClass == nullptr)
	{
		WidgetClass = UZGVizLaneRowWidget::StaticClass();
	}
	bool bReuseRows = CurrentZoneIndex == InZoneIndex && CurrentEdgeIndex == InEdge.EdgeIndex
		&& CurrentProfileID == InEdge.CurrentProfileID && LaneRows.Num() == InEdge.Slots.Num();
	for (int32 Index = 0; bReuseRows && Index < LaneRows.Num(); ++Index)
	{
		const UZGVizLaneRowWidget* LaneRow = LaneRows[Index];
		bReuseRows = LaneRow != nullptr && LaneRow->GetClass() == WidgetClass
			&& LaneRow->GetParent() == ContentBox && LaneRow->GetSlotIndex() == InEdge.Slots[Index].SlotIndex;
	}

	CurrentZoneIndex = InZoneIndex;
	CurrentEdgeIndex = InEdge.EdgeIndex;
	CurrentProfileID = InEdge.CurrentProfileID;
	CurrentSlotCount = InEdge.Slots.Num();

	if (!bReuseRows)
	{
		for (UZGVizLaneRowWidget* LaneRow : LaneRows)
		{
			if (LaneRow != nullptr)
			{
				LaneRow->OnTurnTypeChanged.RemoveAll(this);
				LaneRow->OnTurnMaskChanged.RemoveAll(this);
				LaneRow->RemoveFromParent();
			}
		}
		LaneRows.Reset();
	}

	if (ContentBox == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizEdgeListWidget: no ContentBox bound, cannot list the lanes."));
		return;
	}

	RefreshTitle();

	// 填 profile 下拉框：选项来自 UZoneGraphSettings，并选中当前这一份。
	if (ProfileCombo != nullptr)
	{
		TGuardValue<bool> SuppressChanged(bSuppressProfileChanged, true);
		TArray<FGuid> OptionIDs;
		TArray<FString> Labels;

		if (const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>())
		{
			auto IsPedestrianProfile = [](const FZoneLaneProfile& Profile) -> bool
			{
				if (Profile.Name.ToString().StartsWith(TEXT("Ped"), ESearchCase::IgnoreCase))
				{
					return true;
				}
				if (Profile.Lanes.IsEmpty())
				{
					return false;
				}
				const FZoneGraphTagMask PedMask = FZoneGraphTagMask(FZoneGraphTag(10));
				for (const FZoneLaneDesc& Lane : Profile.Lanes)
				{
					if (!Lane.Tags.ContainsAll(PedMask))
					{
						return false;
					}
				}
				return true;
			};

			const FZoneLaneProfile* CurrentProfile = InEdge.CurrentProfileID.IsValid()
				? Settings->GetLaneProfileByID(InEdge.CurrentProfileID)
				: nullptr;
			const float CurrentTotalWidth = CurrentProfile ? CurrentProfile->GetLanesTotalWidth() : 0.0f;
			const bool bCurrentIsPed = CurrentProfile ? IsPedestrianProfile(*CurrentProfile) : false;
			const bool bApplyWidthFilter = bFilterProfilesByCurrentWidth
				&& CurrentProfile != nullptr
				&& CurrentTotalWidth > KINDA_SMALL_NUMBER;

			TArray<FGuid> WidthFilteredIDs;
			TArray<FString> WidthFilteredLabels;
			TArray<FGuid> UnfilteredVehicleIDs;
			TArray<FString> UnfilteredVehicleLabels;
			const bool bUseExplicitAllowedList = !InEdge.AllowedProfileIDs.IsEmpty();

			for (const FZoneLaneProfile& Profile : Settings->GetLaneProfiles())
			{
				const FString Label = FString::Printf(TEXT("%s (%.2f m)"), *Profile.Name.ToString(), Profile.GetLanesTotalWidth() / 100.0f);
				UnfilteredVehicleIDs.Add(Profile.ID);
				UnfilteredVehicleLabels.Add(Label);

				if (bUseExplicitAllowedList)
				{
					if (Profile.ID == InEdge.CurrentProfileID || InEdge.AllowedProfileIDs.Contains(Profile.ID))
					{
						OptionIDs.Add(Profile.ID);
						Labels.Add(Label);
					}
					continue;
				}

				if (bApplyWidthFilter)
				{
					const bool bIsPed = IsPedestrianProfile(Profile);
					if (CurrentProfile != nullptr && !bCurrentIsPed && bIsPed && Profile.ID != InEdge.CurrentProfileID)
					{
						continue;
					}
					const float DeltaWidth = FMath::Abs(Profile.GetLanesTotalWidth() - CurrentTotalWidth);
					if (Profile.ID == InEdge.CurrentProfileID || DeltaWidth <= WidthMatchToleranceCm)
					{
						WidthFilteredIDs.Add(Profile.ID);
						WidthFilteredLabels.Add(Label);
					}
				}
			}

			if (!bUseExplicitAllowedList)
			{
				// 仅当筛选后至少存在 1 条除当前之外的可切换同宽预设时才启用宽度过滤；否则兜底显示全部可用预设
				if (bApplyWidthFilter && WidthFilteredIDs.Num() >= 2)
				{
					OptionIDs = MoveTemp(WidthFilteredIDs);
					Labels = MoveTemp(WidthFilteredLabels);
				}
				else
				{
					OptionIDs = MoveTemp(UnfilteredVehicleIDs);
					Labels = MoveTemp(UnfilteredVehicleLabels);
				}
			}
		}
		bool bOptionsMatch = ProfileIDs == OptionIDs && ProfileCombo->GetOptionCount() == Labels.Num();
		for (int32 Index = 0; bOptionsMatch && Index < Labels.Num(); ++Index)
		{
			bOptionsMatch = ProfileCombo->GetOptionAtIndex(Index) == Labels[Index];
		}
		if (!bOptionsMatch)
		{
			ProfileCombo->ClearOptions();
			ProfileIDs = MoveTemp(OptionIDs);
			for (const FString& Label : Labels)
			{
				ProfileCombo->AddOption(Label);
			}
		}
		const int32 SelectedIndex = ProfileIDs.IndexOfByKey(InEdge.CurrentProfileID);
		if (ProfileCombo->GetSelectedIndex() != SelectedIndex)
		{
			if (SelectedIndex == INDEX_NONE)
			{
				ProfileCombo->ClearSelection();
			}
			else
			{
				ProfileCombo->SetSelectedIndex(SelectedIndex);
			}
		}
	}

	if (bReuseRows)
	{
		for (int32 Index = 0; Index < LaneRows.Num(); ++Index)
		{
			LaneRows[Index]->Configure(InEdge.Slots[Index]);
		}
		return;
	}

	// 按**物理入口车道**建行，而不是按连接路径：一条物理车道会分叉成多条 FZoneLaneData
	// （直行/左转/右转各一条），按路径列会让用户误以为是不同车道，而且改任一行实际改的是
	// 同一条物理车道的约束 —— 多行会一起变。
	LaneRows.Reserve(InEdge.Slots.Num());

	for (const FZGVisualizeSlotEntry& SlotEntry : InEdge.Slots)
	{
		UZGVizLaneRowWidget* LaneRow = CreateWidget<UZGVizLaneRowWidget>(GetOwningPlayer(), WidgetClass);
		if (LaneRow == nullptr)
		{
			continue;
		}

		LaneRow->OnTurnTypeChanged.AddUObject(this, &UZGVizEdgeListWidget::HandleSlotTurnTypeChanged);
		LaneRow->OnTurnMaskChanged.AddUObject(this, &UZGVizEdgeListWidget::HandleSlotTurnMaskChanged);

		if (UVerticalBoxSlot* LaneSlot = ContentBox->AddChildToVerticalBox(LaneRow))
		{
			LaneSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 6.0f));
			LaneSlot->SetHorizontalAlignment(HAlign_Fill);
		}

		LaneRow->Configure(SlotEntry);

		LaneRows.Add(LaneRow);
	}
}

void UZGVizEdgeListWidget::HandleSlotTurnTypeChanged(const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	// 行控件只知道自己对应哪个 Slot，Zone / Edge 是面板在 SetEdge() 时记下的。
	OnSlotTurnTypeChanged.Broadcast(CurrentZoneIndex, CurrentEdgeIndex, SlotIndex, NewType);
}

void UZGVizEdgeListWidget::HandleSlotTurnMaskChanged(const int32 SlotIndex, const int32 TurnMask)
{
	OnSlotTurnMaskChanged.Broadcast(CurrentZoneIndex, CurrentEdgeIndex, SlotIndex, TurnMask);
}

TSharedRef<SWidget> UZGVizEdgeListWidget::RebuildWidget()
{
	// 有 WBP 子类时 RootWidget 已经存在，这里跳过，改用 WBP 里那套
	// （名字对上的 ContentBox / TitleText / CloseButton）。
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		BuildFallbackTree();
	}

	return Super::RebuildWidget();
}

void UZGVizEdgeListWidget::NativeConstruct()
{
	Super::NativeConstruct();
	if (TitleText != nullptr)
	{
		TitleText->SetAutoWrapText(true);
	}
	RefreshTitle();

	// 按钮可能来自 WBP，也可能是兜底树里建的，统一在这里接上点击。
	if (CloseButton != nullptr)
	{
		CloseButton->OnClicked.AddUniqueDynamic(this, &UZGVizEdgeListWidget::HandleCloseClicked);
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizEdgeListWidget: no close button bound. Name the button exactly 'CloseButton' in the widget blueprint, otherwise the panel cannot be closed from the UI."));
	}

	if (ProfileCombo != nullptr)
	{
		ProfileCombo->OnSelectionChanged.AddUniqueDynamic(this, &UZGVizEdgeListWidget::HandleProfileSelectionChanged);
	}
}

void UZGVizEdgeListWidget::HandleProfileSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType)
{
	// 与行控件里的下拉框同理：程序设置选中项期间也会触发这个回调，靠标志挡掉。
	if (bSuppressProfileChanged)
	{
		return;
	}

	const int32 SelectedIndex = ProfileCombo != nullptr ? ProfileCombo->GetSelectedIndex() : INDEX_NONE;
	if (!ProfileIDs.IsValidIndex(SelectedIndex))
	{
		return;
	}

	OnProfileChanged.Broadcast(CurrentZoneIndex, CurrentEdgeIndex, ProfileIDs[SelectedIndex]);
}

void UZGVizEdgeListWidget::HandleCloseClicked()
{
	OnCloseRequested.Broadcast();
}

void UZGVizEdgeListWidget::BuildFallbackTree()
{
	UCanvasPanel* RootCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("RootCanvas"));
	USizeBox* PanelSize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("PanelSize"));
	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("Backdrop"));
	UVerticalBox* PanelColumn = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("PanelColumn"));
	UHorizontalBox* HeaderRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("HeaderRow"));
	TitleText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TitleText"));
	CloseButton = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("CloseButton"));
	UTextBlock* CloseLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("CloseLabel"));
	ContentBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("ContentBox"));
	USizeBox* LaneScrollSize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("LaneScrollSize"));
	UScrollBox* LaneScroll = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), TEXT("LaneScroll"));
	UHorizontalBox* ProfileRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("ProfileRow"));
	UTextBlock* ProfileLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("ProfileLabel"));
	ProfileCombo = WidgetTree->ConstructWidget<UComboBoxString>(UComboBoxString::StaticClass(), TEXT("ProfileCombo"));

	if (RootCanvas == nullptr || PanelSize == nullptr || Backdrop == nullptr
		|| PanelColumn == nullptr || HeaderRow == nullptr || ContentBox == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizEdgeListWidget: failed to build the fallback widget tree."));
		return;
	}

	// 根画布铺满屏幕，但自身不吃点击：面板以外的空白处要让给游戏。
	// 面板本体仍然正常接受点击（SelfHitTestInvisible 只影响控件自身，不影响子控件）。
	RootCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

	// 面板钉在屏幕右侧、垂直居中。宽度写死，免得文字长短让面板忽宽忽窄。
	PanelSize->SetWidthOverride(PanelWidth);
	if (UCanvasPanelSlot* PanelSlot = RootCanvas->AddChildToCanvas(PanelSize))
	{
		PanelSlot->SetAnchors(FAnchors(1.0f, 0.5f));
		PanelSlot->SetAlignment(FVector2D(1.0f, 0.5f));
		PanelSlot->SetAutoSize(true);
		PanelSlot->SetPosition(FVector2D(-24.0f, 0.0f));
	}

	// SizeBox 只装一个孩子：背景板。背景板里才是竖排的内容（标题行 + 各行）。
	PanelSize->AddChild(Backdrop);
	Backdrop->SetBrushColor(FLinearColor(0.015f, 0.035f, 0.045f, 0.96f));

	// 标题行：标题占满剩余宽度，关闭按钮按自身尺寸靠右。
	if (TitleText != nullptr)
	{
		TitleText->SetText(FText::FromString(TEXT("入口车道")));
		TitleText->SetColorAndOpacity(FSlateColor(FLinearColor(0.38f, 0.91f, 0.8f)));
		TitleText->SetAutoWrapText(true);

		if (UHorizontalBoxSlot* TitleSlot = HeaderRow->AddChildToHorizontalBox(TitleText))
		{
			TitleSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
			TitleSlot->SetVerticalAlignment(VAlign_Center);
		}
	}

	if (CloseButton != nullptr)
	{
		if (CloseLabel != nullptr)
		{
			CloseLabel->SetText(FText::FromString(TEXT("X")));
			CloseButton->AddChild(CloseLabel);
		}

		if (UHorizontalBoxSlot* CloseSlot = HeaderRow->AddChildToHorizontalBox(CloseButton))
		{
			CloseSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			CloseSlot->SetVerticalAlignment(VAlign_Center);
		}
	}

	if (UVerticalBoxSlot* HeaderSlot = PanelColumn->AddChildToVerticalBox(HeaderRow))
	{
		HeaderSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	}

	// profile 行：标签 + 下拉框。放在车道行上方 —— 换 profile 会重建整份车道列表。
	if (ProfileRow != nullptr && ProfileLabel != nullptr && ProfileCombo != nullptr)
	{
		ProfileLabel->SetText(FText::FromString(TEXT("车道预设")));
		if (UHorizontalBoxSlot* LabelSlot = ProfileRow->AddChildToHorizontalBox(ProfileLabel))
		{
			LabelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			LabelSlot->SetVerticalAlignment(VAlign_Center);
		}

		if (UHorizontalBoxSlot* ComboSlot = ProfileRow->AddChildToHorizontalBox(ProfileCombo))
		{
			ComboSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
			ComboSlot->SetVerticalAlignment(VAlign_Center);
		}

		if (UVerticalBoxSlot* ProfileSlot = PanelColumn->AddChildToVerticalBox(ProfileRow))
		{
			ProfileSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 6.0f));
		}
	}

	if (LaneScrollSize != nullptr && LaneScroll != nullptr)
	{
		LaneScrollSize->SetMaxDesiredHeight(420.0f);
		LaneScroll->AddChild(ContentBox);
		LaneScrollSize->AddChild(LaneScroll);
		PanelColumn->AddChildToVerticalBox(LaneScrollSize);
	}
	else
	{
		PanelColumn->AddChildToVerticalBox(ContentBox);
	}

	if (UBorderSlot* ColumnSlot = Cast<UBorderSlot>(Backdrop->AddChild(PanelColumn)))
	{
		ColumnSlot->SetPadding(FMargin(10.0f));
	}

	WidgetTree->RootWidget = RootCanvas;
}
