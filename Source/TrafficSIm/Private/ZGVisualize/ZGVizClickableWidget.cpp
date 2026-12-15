// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZGVizClickableWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "HAL/PlatformTime.h"
#include "Rendering/DrawElements.h"
#include "Widgets/SWidget.h"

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
	CachedLabel = InLabel;
	bHasCachedLabel = true;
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

void UZGVizClickableWidget::SetFlowingGlow(const bool bInActive)
{
	if (bFlowingGlowActive == bInActive)
	{
		return;
	}
	bFlowingGlowActive = bInActive;
	if (TSharedPtr<SWidget> Cached = GetCachedWidget())
	{
		Cached->Invalidate(EInvalidateWidgetReason::Paint);
	}
}

void UZGVizClickableWidget::NativeTick(const FGeometry& MyGeometry, const float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);
	if (bFlowingGlowActive)
	{
		if (TSharedPtr<SWidget> Cached = GetCachedWidget())
		{
			Cached->Invalidate(EInvalidateWidgetReason::Paint);
		}
	}
}

void UZGVizClickableWidget::DrawFlowingGlowBorder(
	const FGeometry& Geometry,
	FSlateWindowElementList& Elements,
	const int32 Layer,
	const float CornerRadius,
	const float Inset)
{
	const FVector2D LocalSize = Geometry.GetLocalSize();
	if (LocalSize.X <= 8.0f || LocalSize.Y <= 8.0f)
	{
		return;
	}

	const float Left = Inset;
	const float Top = Inset;
	const float Right = LocalSize.X - Inset;
	const float Bottom = LocalSize.Y - Inset;
	const float W = FMath::Max(4.0f, Right - Left);
	const float H = FMath::Max(4.0f, Bottom - Top);
	const float R = FMath::Clamp(CornerRadius, 1.0f, 0.5f * FMath::Min(W, H));

	const float StraightH = FMath::Max(0.0f, W - 2.0f * R);
	const float StraightV = FMath::Max(0.0f, H - 2.0f * R);
	const float ArcLen = 0.5f * PI * R;
	const float TotalPerim = 2.0f * StraightH + 2.0f * StraightV + 4.0f * ArcLen;
	if (TotalPerim <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	auto SamplePerimeter = [&](float NormT) -> FVector2D
	{
		NormT = FMath::Fmod(FMath::Fmod(NormT, 1.0f) + 1.0f, 1.0f);
		float D = NormT * TotalPerim;

		if (D <= StraightH)
		{
			return FVector2D(Left + R + D, Top);
		}
		D -= StraightH;

		if (D <= ArcLen)
		{
			const float A = -0.5f * PI + (ArcLen > 0.0f ? (D / ArcLen) * 0.5f * PI : 0.0f);
			return FVector2D(Right - R + FMath::Cos(A) * R, Top + R + FMath::Sin(A) * R);
		}
		D -= ArcLen;

		if (D <= StraightV)
		{
			return FVector2D(Right, Top + R + D);
		}
		D -= StraightV;

		if (D <= ArcLen)
		{
			const float A = (ArcLen > 0.0f ? (D / ArcLen) * 0.5f * PI : 0.0f);
			return FVector2D(Right - R + FMath::Cos(A) * R, Bottom - R + FMath::Sin(A) * R);
		}
		D -= ArcLen;

		if (D <= StraightH)
		{
			return FVector2D(Right - R - D, Bottom);
		}
		D -= StraightH;

		if (D <= ArcLen)
		{
			const float A = 0.5f * PI + (ArcLen > 0.0f ? (D / ArcLen) * 0.5f * PI : 0.0f);
			return FVector2D(Left + R + FMath::Cos(A) * R, Bottom - R + FMath::Sin(A) * R);
		}
		D -= ArcLen;

		if (D <= StraightV)
		{
			return FVector2D(Left, Bottom - R - D);
		}
		D -= StraightV;

		const float A = PI + (ArcLen > 0.0f ? FMath::Clamp(D / ArcLen, 0.0f, 1.0f) * 0.5f * PI : 0.0f);
		return FVector2D(Left + R + FMath::Cos(A) * R, Top + R + FMath::Sin(A) * R);
	};

	const FPaintGeometry PaintGeom = Geometry.ToPaintGeometry();

	// 1. 基础翠绿外轮廓呼吸圈
	constexpr int32 BaseSamples = 48;
	TArray<FVector2D> BaseLoop;
	BaseLoop.Reserve(BaseSamples + 1);
	for (int32 i = 0; i <= BaseSamples; ++i)
	{
		BaseLoop.Add(SamplePerimeter(static_cast<float>(i) / static_cast<float>(BaseSamples)));
	}
	const double TimeSec = FPlatformTime::Seconds();
	const float Breath = 0.65f + 0.35f * static_cast<float>(FMath::Sin(TimeSec * 4.2));
	FSlateDrawElement::MakeLines(
		Elements,
		Layer,
		PaintGeom,
		BaseLoop,
		ESlateDrawEffect::None,
		FLinearColor(0.06f, 0.89f, 0.50f, 0.42f * Breath),
		true,
		2.2f);

	// 2. 双相追逐流光彗星弧
	const float HeadT = static_cast<float>(FMath::Frac(TimeSec * 0.85));
	constexpr float CometSpan = 0.28f;
	constexpr int32 CometSteps = 12;
	for (int32 CometIdx = 0; CometIdx < 2; ++CometIdx)
	{
		const float PhaseOffset = CometIdx * 0.5f;
		for (int32 Step = 0; Step < CometSteps; ++Step)
		{
			const float T0 = static_cast<float>(Step) / static_cast<float>(CometSteps);
			const float T1 = static_cast<float>(Step + 1) / static_cast<float>(CometSteps);
			const float HeadBias = T1; // 1.0 在头部，0.0 在尾迹末端

			const FVector2D P0 = SamplePerimeter(HeadT + PhaseOffset - (1.0f - T0) * CometSpan);
			const FVector2D P1 = SamplePerimeter(HeadT + PhaseOffset - (1.0f - T1) * CometSpan);
			const FLinearColor OuterCol = FLinearColor(0.14f, 0.96f, 0.66f, 0.48f * FMath::Pow(HeadBias, 1.4f));
			const FLinearColor CoreCol = FLinearColor::LerpUsingHSV(
				FLinearColor(0.06f, 0.89f, 0.50f, 0.95f * HeadBias),
				FLinearColor(0.76f, 1.0f, 0.92f, 1.0f),
				FMath::Pow(HeadBias, 2.2f));

			TArray<FVector2D> Seg = { P0, P1 };
			FSlateDrawElement::MakeLines(Elements, Layer, PaintGeom, Seg, ESlateDrawEffect::None, OuterCol, true, 4.0f);
			FSlateDrawElement::MakeLines(Elements, Layer, PaintGeom, Seg, ESlateDrawEffect::None, CoreCol, true, 2.0f);
		}
	}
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
				if (LaneTurnMask != INDEX_NONE)
				{
					ClickButton->SetBackgroundColor(FLinearColor(0.03f, 0.12f, 0.14f));
					FSlateFontInfo Font = LabelText->GetFont();
					Font.Size = 10;
					LabelText->SetFont(Font);
				}
				UButtonSlot* ButtonSlot = Cast<UButtonSlot>(ClickButton->AddChild(LabelText));
				if (ButtonSlot && LaneTurnMask != INDEX_NONE) ButtonSlot->SetVerticalAlignment(VAlign_Bottom);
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
	if (bHasCachedLabel && LabelText != nullptr)
	{
		LabelText->SetText(CachedLabel);
	}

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

int32 UZGVizClickableWidget::NativePaint(const FPaintArgs& Args, const FGeometry& Geometry,
	const FSlateRect& CullingRect, FSlateWindowElementList& Elements, int32 Layer,
	const FWidgetStyle& Style, bool bParentEnabled) const
{
	const int32 ChildLayer = Super::NativePaint(Args, Geometry, CullingRect, Elements, Layer, Style, bParentEnabled);
	int32 OutLayer = ChildLayer;
	if (LaneTurnMask != INDEX_NONE)
	{
		const int32 IconLayer = ChildLayer + 1;
		const auto Stroke = [&](TArray<FVector2D> Points)
		{
			FSlateDrawElement::MakeLines(Elements, IconLayer, Geometry.ToPaintGeometry(), Points,
				ESlateDrawEffect::None, FLinearColor(0.48f, 1.f, 0.86f), true, 2.f);
		};
		if (LaneTurnMask == 0) Stroke({{13,15},{25,15}});
		else Stroke({{19,25},{19,17}});
		if (LaneTurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight))
		{
			Stroke({{19,17},{19,5}});
			Stroke({{15,9},{19,5},{23,9}});
		}
		if (LaneTurnMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn))
		{
			Stroke({{19,19},{15,14},{6,14}});
			Stroke({{10,10},{6,14},{10,18}});
		}
		if (LaneTurnMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn))
		{
			Stroke({{19,19},{23,14},{32,14}});
			Stroke({{28,10},{32,14},{28,18}});
		}
		if (LaneTurnMask & static_cast<int32>(EZoneLaneTurnFlags::TurnAround))
		{
			Stroke({{19,17},{19,10},{16,7},{13,7},{10,10},{10,23}});
			Stroke({{7,20},{10,23},{13,20}});
		}
		OutLayer = IconLayer;
	}

	if (bFlowingGlowActive)
	{
		const int32 GlowLayer = OutLayer + 1;
		const float Radius = 0.5f * FMath::Min(Geometry.GetLocalSize().X, Geometry.GetLocalSize().Y);
		DrawFlowingGlowBorder(Geometry, Elements, GlowLayer, Radius, 1.5f);
		OutLayer = GlowLayer;
	}
	return OutLayer;
}

void UZGVizClickableWidget::HandleButtonClicked()
{
	OnPicked.Broadcast(Pick);
}
