#include "RoadProceduralGen/TrafficSignalEdgeHUDWidget.h"

#include "Fonts/SlateFontInfo.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "ZoneGraphTypes.h"

namespace
{
	const FLinearColor GSignalGreenColor(0.18f, 0.96f, 0.48f, 1.0f);
	const FLinearColor GSignalYellowColor(1.0f, 0.80f, 0.12f, 1.0f);
	const FLinearColor GSignalRedColor(1.0f, 0.24f, 0.22f, 1.0f);
	const FLinearColor GSignalIdleColor(0.62f, 0.68f, 0.76f, 0.88f);

	/**
	 * 矢量绘制单个绿色组合转向箭头或红/黄禁行实心圆。
	 */
	class SSignalDirectionGlyphWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSignalDirectionGlyphWidget) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			CircleBrush.DrawAs = ESlateBrushDrawType::RoundedBox;
			CircleBrush.TintColor = FSlateColor(FLinearColor::White);
			CircleBrush.OutlineSettings.RoundingType = ESlateBrushRoundingType::HalfHeightRadius;
			CircleBrush.OutlineSettings.Width = 0.0f;
		}

		void SetSignalDisplayState(const bool bInHasSnapshot, const ELaneSignalState InPrimaryState, const int32 InOpenTurnMask)
		{
			bHasSnapshot = bInHasSnapshot;
			PrimaryState = InPrimaryState;
			OpenTurnMask = InOpenTurnMask;
		}

		virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override
		{
			return FVector2D(42.0f, 42.0f);
		}

		virtual int32 OnPaint(
			const FPaintArgs& Args,
			const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements,
			int32 LayerId,
			const FWidgetStyle& InWidgetStyle,
			bool bParentEnabled) const override
		{
			const FVector2D Size = AllottedGeometry.GetLocalSize();
			const float S = FMath::Min(Size.X, Size.Y);
			if (S <= 2.0f)
			{
				return LayerId;
			}
			const FVector2D Origin = (Size - FVector2D(S, S)) * 0.5f;
			const auto Pt = [&](const float Nx, const float Ny) -> FVector2D
			{
				return Origin + FVector2D(Nx * S, Ny * S);
			};

			const bool bDrawGreenCombinedArrow = bHasSnapshot
				&& PrimaryState == ELaneSignalState::Green
				&& OpenTurnMask != 0;

			if (!bDrawGreenCombinedArrow)
			{
				const FLinearColor CircleColor = !bHasSnapshot
					? GSignalIdleColor
					: (PrimaryState == ELaneSignalState::Yellow ? GSignalYellowColor : GSignalRedColor);
				const float Diameter = S * 0.62f;
				const FVector2D CircleTopLeft = Origin + FVector2D((S - Diameter) * 0.5f, (S - Diameter) * 0.5f);

				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId,
					AllottedGeometry.ToPaintGeometry(FVector2D(Diameter, Diameter), FSlateLayoutTransform(CircleTopLeft)),
					&CircleBrush,
					ESlateDrawEffect::None,
					CircleColor * InWidgetStyle.GetColorAndOpacityTint());
				return LayerId + 1;
			}

			const bool bStraight = (OpenTurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0;
			const bool bLeft = (OpenTurnMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0;
			const bool bRight = (OpenTurnMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0;
			const bool bUTurn = (OpenTurnMask & static_cast<int32>(EZoneLaneTurnFlags::TurnAround)) != 0;

			float StemX = 0.50f;
			if (bLeft && !bStraight && !bRight && !bUTurn)
			{
				StemX = 0.64f;
			}
			else if (bRight && !bStraight && !bLeft && !bUTurn)
			{
				StemX = 0.36f;
			}
			else if (bStraight && bRight && !bLeft && !bUTurn)
			{
				StemX = 0.40f;
			}
			else if (bStraight && bLeft && !bRight && !bUTurn)
			{
				StemX = 0.60f;
			}
			else if (bUTurn && !bStraight && !bLeft && !bRight)
			{
				StemX = 0.64f;
			}

			const float Thickness = FMath::Max(3.6f, S * 0.095f);
			const FLinearColor ArrowColor = GSignalGreenColor * InWidgetStyle.GetColorAndOpacityTint();
			const auto Stroke = [&](const TArray<FVector2D>& Points)
			{
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					LayerId,
					AllottedGeometry.ToPaintGeometry(),
					Points,
					ESlateDrawEffect::None,
					ArrowColor,
					true,
					Thickness);
			};

			// 共享竖直主干
			if (bStraight)
			{
				Stroke({ Pt(StemX, 0.88f), Pt(StemX, 0.13f) });
				Stroke({ Pt(StemX - 0.14f, 0.28f), Pt(StemX, 0.13f), Pt(StemX + 0.14f, 0.28f) });
			}
			else
			{
				Stroke({ Pt(StemX, 0.88f), Pt(StemX, 0.44f) });
			}

			if (bLeft)
			{
				if (bStraight)
				{
					Stroke({ Pt(StemX, 0.55f), Pt(StemX - 0.13f, 0.43f), Pt(0.14f, 0.43f) });
					Stroke({ Pt(0.28f, 0.30f), Pt(0.14f, 0.43f), Pt(0.28f, 0.56f) });
				}
				else
				{
					Stroke({ Pt(StemX, 0.46f), Pt(StemX - 0.10f, 0.35f), Pt(0.15f, 0.35f) });
					Stroke({ Pt(0.30f, 0.21f), Pt(0.15f, 0.35f), Pt(0.30f, 0.49f) });
				}
			}

			if (bRight)
			{
				if (bStraight)
				{
					Stroke({ Pt(StemX, 0.55f), Pt(StemX + 0.13f, 0.43f), Pt(0.86f, 0.43f) });
					Stroke({ Pt(0.72f, 0.30f), Pt(0.86f, 0.43f), Pt(0.72f, 0.56f) });
				}
				else
				{
					Stroke({ Pt(StemX, 0.46f), Pt(StemX + 0.10f, 0.35f), Pt(0.85f, 0.35f) });
					Stroke({ Pt(0.70f, 0.21f), Pt(0.85f, 0.35f), Pt(0.70f, 0.49f) });
				}
			}

			if (bUTurn)
			{
				const float LoopLeft = FMath::Max(0.14f, StemX - 0.32f);
				Stroke({ Pt(StemX, 0.52f), Pt(StemX, 0.26f), Pt(StemX - 0.08f, 0.17f), Pt(LoopLeft + 0.08f, 0.17f), Pt(LoopLeft, 0.26f), Pt(LoopLeft, 0.72f) });
				Stroke({ Pt(LoopLeft - 0.10f, 0.58f), Pt(LoopLeft, 0.72f), Pt(LoopLeft + 0.10f, 0.58f) });
			}

			return LayerId + 1;
		}

	private:
		FSlateBrush CircleBrush;
		bool bHasSnapshot = false;
		ELaneSignalState PrimaryState = ELaneSignalState::Uncontrolled;
		int32 OpenTurnMask = 0;
	};
}

TSharedRef<SWidget> UTrafficSignalEdgeHUDWidget::RebuildWidget()
{
	Initialize();

	CapsuleBrush = FSlateBrush();
	CapsuleBrush.DrawAs = ESlateBrushDrawType::RoundedBox;
	CapsuleBrush.TintColor = FSlateColor(FLinearColor(0.05f, 0.08f, 0.13f, 0.90f));
	CapsuleBrush.OutlineSettings.CornerRadii = FVector4(12.0f, 12.0f, 12.0f, 12.0f);
	CapsuleBrush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
	CapsuleBrush.OutlineSettings.Width = 1.5f;
	CapsuleBrush.OutlineSettings.Color = FSlateColor(FLinearColor(0.32f, 0.42f, 0.56f, 0.85f));

	TSharedRef<SSignalDirectionGlyphWidget> Glyph = SNew(SSignalDirectionGlyphWidget);
	TSharedRef<STextBlock> CountdownTB = SNew(STextBlock)
		.Font(FCoreStyle::GetDefaultFontStyle("Bold", 22))
		.ColorAndOpacity(FSlateColor(GSignalIdleColor))
		.ShadowOffset(FVector2D(1.5f, 1.5f))
		.ShadowColorAndOpacity(FLinearColor(0.0f, 0.0f, 0.0f, 0.75f))
		.MinDesiredWidth(46.0f)
		.Text(FText::FromString(TEXT("--")));

	TSharedRef<SBorder> RootBorder = SNew(SBorder)
		.BorderImage(&CapsuleBrush)
		.Padding(FMargin(12.0f, 6.0f, 14.0f, 6.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(FMargin(0.0f, 0.0f, 8.0f, 0.0f))
			[
				Glyph
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				CountdownTB
			]
		];

	RootSlateBorder = RootBorder;
	DirectionGlyphSlate = Glyph;
	CountdownSlateText = CountdownTB;

	SetVisibility(ESlateVisibility::HitTestInvisible);
	RefreshWidgetsFromCache();
	return RootBorder;
}

void UTrafficSignalEdgeHUDWidget::ReleaseSlateResources(bool bReleaseChildren)
{
	Super::ReleaseSlateResources(bReleaseChildren);
	DirectionGlyphSlate.Reset();
	CountdownSlateText.Reset();
	RootSlateBorder.Reset();
}

void UTrafficSignalEdgeHUDWidget::ConfigureAllowedTurns(const int32 InAllowedTurnsMask)
{
	if (AllowedTurnsMask == InAllowedTurnsMask)
	{
		return;
	}
	AllowedTurnsMask = InAllowedTurnsMask;
	RefreshWidgetsFromCache();
}

void UTrafficSignalEdgeHUDWidget::UpdateSignalSnapshot(const FEdgeSignalCountdownSnapshot& Snapshot)
{
	if (bHasSnapshot == Snapshot.bValid
		&& CachedOpenTurnMask == Snapshot.OpenTurnMask
		&& CachedRemainingSeconds == Snapshot.PrimaryRemainingSeconds
		&& CachedPrimaryState == Snapshot.PrimaryState)
	{
		return;
	}

	bHasSnapshot = Snapshot.bValid;
	CachedOpenTurnMask = Snapshot.OpenTurnMask;
	CachedRemainingSeconds = Snapshot.PrimaryRemainingSeconds;
	CachedPrimaryState = Snapshot.PrimaryState;
	RefreshWidgetsFromCache();
}

bool UTrafficSignalEdgeHUDWidget::IsShowingBlockedCircle() const
{
	return !bHasSnapshot || CachedPrimaryState != ELaneSignalState::Green || CachedOpenTurnMask == 0;
}

void UTrafficSignalEdgeHUDWidget::RefreshWidgetsFromCache()
{
	if (DirectionGlyphSlate.IsValid())
	{
		StaticCastSharedPtr<SSignalDirectionGlyphWidget>(DirectionGlyphSlate)->SetSignalDisplayState(
			bHasSnapshot,
			CachedPrimaryState,
			CachedOpenTurnMask);
	}

	if (CountdownSlateText.IsValid())
	{
		const FLinearColor MainColor = !bHasSnapshot
			? GSignalIdleColor
			: (CachedPrimaryState == ELaneSignalState::Green && CachedOpenTurnMask != 0
				? GSignalGreenColor
				: (CachedPrimaryState == ELaneSignalState::Yellow ? GSignalYellowColor : GSignalRedColor));

		TSharedPtr<STextBlock> TextBlock = StaticCastSharedPtr<STextBlock>(CountdownSlateText);
		TextBlock->SetColorAndOpacity(FSlateColor(MainColor));
		if (bHasSnapshot && CachedRemainingSeconds >= 0)
		{
			TextBlock->SetText(FText::FromString(FString::Printf(TEXT("%ds"), FMath::Clamp(CachedRemainingSeconds, 0, 99))));
		}
		else
		{
			TextBlock->SetText(FText::FromString(TEXT("--")));
		}
	}
}
