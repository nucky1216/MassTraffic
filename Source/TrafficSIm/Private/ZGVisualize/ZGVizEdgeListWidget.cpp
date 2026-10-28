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
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZoneGraphSettings.h"

void UZGVizEdgeListWidget::SetEdge(const int32 InZoneIndex, const FZGVisualizeEdgeEntry& InEdge)
{
	// 记下来：行控件只知道自己对应哪个 Slot，转发事件时要补上 Zone / Edge。
	CurrentZoneIndex = InZoneIndex;
	CurrentEdgeIndex = InEdge.EdgeIndex;

	// 先把旧行撤掉。面板内容是按边整块换的，一条边也就几条车道，
	// 池化省不下什么，反倒要维护一堆 Collapsed 的隐藏行。
	for (UZGVizLaneRowWidget* LaneRow : LaneRows)
	{
		if (LaneRow != nullptr)
		{
			LaneRow->RemoveFromParent();
		}
	}
	LaneRows.Reset();

	if (ContentBox == nullptr)
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizEdgeListWidget: no ContentBox bound, cannot list the lanes."));
		return;
	}

	if (TitleText != nullptr)
	{
		TitleText->SetText(FText::FromString(FString::Printf(
			TEXT("Zone %d - Edge %d - %d 个入口车道"), InZoneIndex, InEdge.EdgeIndex, InEdge.Slots.Num())));
	}

	// 填 profile 下拉框：选项来自 UZoneGraphSettings，并选中当前这一份。
	if (ProfileCombo != nullptr)
	{
		ProfileIDs.Reset();
		ProfileCombo->ClearOptions();

		if (const UZoneGraphSettings* Settings = GetDefault<UZoneGraphSettings>())
		{
			int32 SelectedIndex = INDEX_NONE;
			for (const FZoneLaneProfile& Profile : Settings->GetLaneProfiles())
			{
				if (Profile.ID == InEdge.CurrentProfileID)
				{
					SelectedIndex = ProfileIDs.Num();
				}
				ProfileIDs.Add(Profile.ID);
				ProfileCombo->AddOption(Profile.Name.ToString());
			}

			if (ProfileIDs.IsValidIndex(SelectedIndex))
			{
				// 程序设置选中项也会触发 OnSelectionChanged，挡掉，否则一打开面板就被当成用户在换 profile。
				TGuardValue<bool> SuppressChanged(bSuppressProfileChanged, true);
				ProfileCombo->SetSelectedIndex(SelectedIndex);
			}
		}
	}

	// 没指定行控件类时退回 C++ 基类。分两步写是因为 TSubclassOf 与 UClass* 在条件表达式里类型有歧义。
	UClass* WidgetClass = LaneRowWidgetClass.Get();
	if (WidgetClass == nullptr)
	{
		WidgetClass = UZGVizLaneRowWidget::StaticClass();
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

		if (UVerticalBoxSlot* LaneSlot = ContentBox->AddChildToVerticalBox(LaneRow))
		{
			LaneSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 2.0f));
			LaneSlot->SetHorizontalAlignment(HAlign_Fill);
		}

		// 兜底的下拉框是加进树时才建出来的，选项要等到这之后才填得上。
		LaneRow->Configure(SlotEntry);

		LaneRows.Add(LaneRow);
	}
}

void UZGVizEdgeListWidget::HandleSlotTurnTypeChanged(const int32 SlotIndex, const FZoneLaneSlotType NewType)
{
	// 行控件只知道自己对应哪个 Slot，Zone / Edge 是面板在 SetEdge() 时记下的。
	OnSlotTurnTypeChanged.Broadcast(CurrentZoneIndex, CurrentEdgeIndex, SlotIndex, NewType);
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
	Backdrop->SetBrushColor(FLinearColor(0.0f, 0.0f, 0.0f, 0.6f));

	// 标题行：标题占满剩余宽度，关闭按钮按自身尺寸靠右。
	if (TitleText != nullptr)
	{
		TitleText->SetText(FText::FromString(TEXT("Lanes")));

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
		ProfileLabel->SetText(FText::FromString(TEXT("Profile")));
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

	PanelColumn->AddChildToVerticalBox(ContentBox);

	if (UBorderSlot* ColumnSlot = Cast<UBorderSlot>(Backdrop->AddChild(PanelColumn)))
	{
		ColumnSlot->SetPadding(FMargin(10.0f));
	}

	WidgetTree->RootWidget = RootCanvas;
}
