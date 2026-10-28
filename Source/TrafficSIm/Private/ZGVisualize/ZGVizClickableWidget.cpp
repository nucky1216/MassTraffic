// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZGVizClickableWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"

void UZGVizClickableWidget::Configure(const FZGVisualizePick& InPick, const FText& InToolTip)
{
	Pick = InPick;

	// 边的芯片在右上角显示序号（一级路口标记没有这个概念）。
	// 格式交给 FormatEdgeIndexLabel()，蓝图子类重载它即可改。
	if (Pick.Kind == EZGVisualizePickKind::Edge && EdgeIndexText != nullptr)
	{
		EdgeIndexText->SetText(FormatEdgeIndexLabel(Pick.EdgeIndex));
	}

	if (!InToolTip.IsEmpty())
	{
		SetToolTipText(InToolTip);
	}
}

FText UZGVizClickableWidget::FormatEdgeIndexLabel_Implementation(const int32 EdgeIndex) const
{
	return FText::AsNumber(EdgeIndex);
}

void UZGVizClickableWidget::SetLabel(const FText& InLabel)
{
	// 只有 WBP 里绑了 LabelText、或 RebuildWidget() 建过兜底的 TextBlock 时才存在。
	// 纯图标芯片（一级标记的默认外观）没有文字，这里就是空操作。
	if (LabelText != nullptr)
	{
		LabelText->SetText(InLabel);
	}
}

void UZGVizClickableWidget::SetFallbackSize(const FVector2D& InSize)
{
	DefaultButtonSize = InSize;
}

void UZGVizClickableWidget::SetSelected(const bool bInSelected)
{
	if (bSelected == bInSelected)
	{
		return;
	}

	bSelected = bInSelected;
	OnSelectedChanged(bSelected);
}

void UZGVizClickableWidget::OnSelectedChanged_Implementation(const bool bInSelected)
{
	// 兜底选中外观：只改文字颜色。图标芯片（一级标记）没绑 LabelText，这里就是空操作，
	// 它的选中外观本来就该由 WBP 的图片切换来做。
	if (LabelText != nullptr)
	{
		LabelText->SetColorAndOpacity(FSlateColor(bInSelected ? SelectedLabelColor : NormalLabelColor));
	}
}

TSharedRef<SWidget> UZGVizClickableWidget::RebuildWidget()
{
	// 没有 WBP 子类时自己搭一棵最小树：SizeBox 里放一个按钮，按钮里放文字。
	// 有 WBP 子类时 RootWidget 已经存在，这里会跳过，用 WBP 里那个叫 ClickButton 的按钮。
	//
	// 这里不留画布：CanvasPanel 的 desired size 恒为 0，而标记是靠
	// "控件中心对齐投影点"定位的，尺寸为 0 时对齐会退化，标记就偏了。
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		USizeBox* RootBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("RootBox"));
		ClickButton = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("ClickButton"));
		LabelText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LabelText"));

		if (RootBox != nullptr && ClickButton != nullptr)
		{
			// 任一维为 0 就不钉该方向，让内容自己撑开。
			// 图标芯片两个方向都钉死（40x40），面板的行只钉宽度或什么都不钉。
			if (DefaultButtonSize.X > 0.0f)
			{
				RootBox->SetWidthOverride(DefaultButtonSize.X);
			}

			if (DefaultButtonSize.Y > 0.0f)
			{
				RootBox->SetHeightOverride(DefaultButtonSize.Y);
			}

			if (LabelText != nullptr)
			{
				ClickButton->AddChild(LabelText);
			}

			RootBox->AddChild(ClickButton);

			WidgetTree->RootWidget = RootBox;
		}
	}

	return Super::RebuildWidget();
}

void UZGVizClickableWidget::NativeConstruct()
{
	Super::NativeConstruct();

	// 按钮可能来自 WBP，也可能是上面建的默认按钮，统一在这里接上点击。
	// RebuildWidget() 一定早于 NativeConstruct()，所以此时指针已经就绪。
	if (ClickButton != nullptr)
	{
		ClickButton->OnClicked.AddUniqueDynamic(this, &UZGVizClickableWidget::HandleButtonClicked);
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizClickableWidget: no button bound. Name the button exactly 'ClickButton' in the widget blueprint, otherwise clicks cannot be reported."));
	}
}

void UZGVizClickableWidget::HandleButtonClicked()
{
	OnPicked.Broadcast(Pick);
}
