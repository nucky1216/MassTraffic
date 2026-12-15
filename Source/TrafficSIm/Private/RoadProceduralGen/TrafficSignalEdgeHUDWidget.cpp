#include "RoadProceduralGen/TrafficSignalEdgeHUDWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/BorderSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/TextBlock.h"
#include "Fonts/SlateFontInfo.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "ZoneGraphTypes.h"

namespace
{
	UTextBlock* CreateCompactHUDText(UWidgetTree* Tree, const TCHAR* Name, const int32 FontSize, const TCHAR* InitialText)
	{
		UTextBlock* TB = Tree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), FName(Name));
		FSlateFontInfo FontInfo = FCoreStyle::GetDefaultFontStyle("Bold", FontSize);
		TB->SetFont(FontInfo);
		TB->SetText(FText::FromString(InitialText));
		TB->SetShadowOffset(FVector2D(1.0f, 1.0f));
		TB->SetShadowColorAndOpacity(FLinearColor(0.0f, 0.0f, 0.0f, 0.65f));
		return TB;
	}
}

TSharedRef<SWidget> UTrafficSignalEdgeHUDWidget::RebuildWidget()
{
	if (!WidgetTree->RootWidget)
	{
		RootCapsuleBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("EdgeSignalCapsule"));
		FSlateBrush CapsuleBrush;
		CapsuleBrush.DrawAs = ESlateBrushDrawType::RoundedBox;
		CapsuleBrush.TintColor = FSlateColor(FLinearColor(0.06f, 0.09f, 0.14f, 0.88f));
		CapsuleBrush.OutlineSettings.CornerRadii = FVector4(8.0f, 8.0f, 8.0f, 8.0f);
		CapsuleBrush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
		CapsuleBrush.OutlineSettings.Width = 1.2f;
		CapsuleBrush.OutlineSettings.Color = FSlateColor(FLinearColor(0.32f, 0.42f, 0.56f, 0.80f));
		RootCapsuleBorder->SetBrush(CapsuleBrush);
		RootCapsuleBorder->SetPadding(FMargin(8.0f, 3.0f));
		WidgetTree->RootWidget = RootCapsuleBorder;

		ContentRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("EdgeSignalRow"));
		RootCapsuleBorder->SetContent(ContentRow);

		LeftTurnText = CreateCompactHUDText(WidgetTree, TEXT("LeftTurnSymbol"), 12, TEXT("←"));
		StraightTurnText = CreateCompactHUDText(WidgetTree, TEXT("StraightTurnSymbol"), 12, TEXT("●"));
		RightTurnText = CreateCompactHUDText(WidgetTree, TEXT("RightTurnSymbol"), 12, TEXT("→"));
		DividerText = CreateCompactHUDText(WidgetTree, TEXT("SignalDivider"), 11, TEXT("|"));
		DividerText->SetColorAndOpacity(FSlateColor(FLinearColor(0.45f, 0.52f, 0.62f, 0.65f)));
		CountdownText = CreateCompactHUDText(WidgetTree, TEXT("CountdownSecondsText"), 12, TEXT("--"));

		auto AddRowSlot = [&](UTextBlock* Child, const FMargin& Pad)
		{
			if (UHorizontalBoxSlot* HSlot = ContentRow->AddChildToHorizontalBox(Child))
			{
				HSlot->SetPadding(Pad);
				HSlot->SetVerticalAlignment(VAlign_Center);
			}
		};
		AddRowSlot(LeftTurnText, FMargin(0.0f, 0.0f, 3.0f, 0.0f));
		AddRowSlot(StraightTurnText, FMargin(0.0f, 0.0f, 3.0f, 0.0f));
		AddRowSlot(RightTurnText, FMargin(0.0f, 0.0f, 4.0f, 0.0f));
		AddRowSlot(DividerText, FMargin(1.0f, 0.0f, 5.0f, 0.0f));
		AddRowSlot(CountdownText, FMargin(0.0f, 0.0f, 0.0f, 0.0f));
	}

	SetVisibility(ESlateVisibility::HitTestInvisible);
	RefreshWidgetsFromCache();
	return Super::RebuildWidget();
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

void UTrafficSignalEdgeHUDWidget::RefreshWidgetsFromCache()
{
	if (!RootCapsuleBorder)
	{
		return;
	}

	const bool bHasLeft = (AllowedTurnsMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0;
	const bool bHasStraight = (AllowedTurnsMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0;
	const bool bHasRight = (AllowedTurnsMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0;

	const FLinearColor GreenColor(0.18f, 0.94f, 0.48f, 1.0f);
	const FLinearColor YellowColor(1.0f, 0.78f, 0.12f, 1.0f);
	const FLinearColor RedColor(1.0f, 0.28f, 0.24f, 1.0f);
	const FLinearColor IdleColor(0.65f, 0.70f, 0.78f, 0.85f);

	auto ResolveTurnColor = [&](const EZoneLaneTurnFlags TurnFlag) -> FSlateColor
	{
		if (!bHasSnapshot)
		{
			return FSlateColor(IdleColor);
		}
		if (CachedPrimaryState == ELaneSignalState::Yellow)
		{
			return FSlateColor(YellowColor);
		}
		const bool bIsOpen = (CachedOpenTurnMask & static_cast<int32>(TurnFlag)) != 0;
		return FSlateColor(bIsOpen ? GreenColor : RedColor);
	};

	if (LeftTurnText)
	{
		LeftTurnText->SetVisibility(bHasLeft ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
		LeftTurnText->SetColorAndOpacity(ResolveTurnColor(EZoneLaneTurnFlags::LeftTurn));
	}

	if (StraightTurnText)
	{
		const bool bShowStraight = bHasStraight || (!bHasLeft && !bHasRight);
		StraightTurnText->SetVisibility(bShowStraight ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
		StraightTurnText->SetText(FText::FromString((bHasLeft && bHasRight) ? TEXT("↑") : TEXT("●")));
		StraightTurnText->SetColorAndOpacity(ResolveTurnColor(EZoneLaneTurnFlags::Straight));
	}

	if (RightTurnText)
	{
		RightTurnText->SetVisibility(bHasRight ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
		RightTurnText->SetColorAndOpacity(ResolveTurnColor(EZoneLaneTurnFlags::RightTurn));
	}

	if (CountdownText)
	{
		const FLinearColor MainColor = !bHasSnapshot
			? IdleColor
			: (CachedPrimaryState == ELaneSignalState::Green
				? GreenColor
				: (CachedPrimaryState == ELaneSignalState::Yellow ? YellowColor : RedColor));
		CountdownText->SetColorAndOpacity(FSlateColor(MainColor));

		if (bHasSnapshot && CachedRemainingSeconds >= 0)
		{
			CountdownText->SetText(FText::FromString(FString::Printf(TEXT("%ds"), FMath::Clamp(CachedRemainingSeconds, 0, 99))));
		}
		else
		{
			CountdownText->SetText(FText::FromString(TEXT("--")));
		}
	}
}
