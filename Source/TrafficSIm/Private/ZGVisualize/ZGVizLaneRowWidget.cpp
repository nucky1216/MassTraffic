#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WrapBox.h"

namespace
{
	FString TurnMaskToDisplayName(const int32 TurnMask)
	{
		const FZoneLaneSlotType Preset = FSlotInfor::GetPresetTypeForMask(TurnMask);
		if (Preset != FZoneLaneSlotType::UseTurnMask)
		{
			const UEnum* EnumPtr = StaticEnum<FZoneLaneSlotType>();
			return EnumPtr != nullptr ? EnumPtr->GetDisplayNameTextByValue(static_cast<int64>(Preset)).ToString() : SlotTypeToString(Preset);
		}

		TArray<FString> Names;
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0) Names.Add(TEXT("Straight"));
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0) Names.Add(TEXT("Left"));
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0) Names.Add(TEXT("Right"));
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::TurnAround)) != 0) Names.Add(TEXT("Round"));
		return Names.IsEmpty() ? TEXT("None") : FString::Join(Names, TEXT(" + "));
	}
}

void UZGVizLaneRowWidget::Configure(const FZGVisualizeSlotEntry& InSlot)
{
	SlotIndex = InSlot.SlotIndex;
	DisplayIndex = InSlot.DisplayIndex;
	LaneCount = InSlot.LaneCount;
	bCandidateLaneCount = InSlot.bCandidateLaneCount;
	bConfigured = InSlot.bConfigured;
	AllowedTurns = InSlot.AllowedTurns;
	ConnectedTurns = InSlot.ConnectedTurns;
	bUseCustomDestination = InSlot.bUseCustomDestination;
	RefreshSelection();
}

TSharedRef<SWidget> UZGVizLaneRowWidget::RebuildWidget()
{
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		UVerticalBox* RootBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("RootBox"));
		UWrapBox* TurnsBox = WidgetTree->ConstructWidget<UWrapBox>(UWrapBox::StaticClass(), TEXT("TurnsBox"));
		UHorizontalBox* ModeBox = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("ModeBox"));
		LaneLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LaneLabel"));
		StraightCheckBox = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("StraightCheckBox"));
		LeftTurnCheckBox = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("LeftTurnCheckBox"));
		RightTurnCheckBox = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("RightTurnCheckBox"));
		TurnAroundCheckBox = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("TurnAroundCheckBox"));
		CustomCheckBox = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("CustomCheckBox"));
		ClearTurnsButton = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("ClearTurnsButton"));

		if (RootBox != nullptr && TurnsBox != nullptr && ModeBox != nullptr && LaneLabel != nullptr
			&& StraightCheckBox != nullptr && LeftTurnCheckBox != nullptr && RightTurnCheckBox != nullptr
			&& TurnAroundCheckBox != nullptr && CustomCheckBox != nullptr && ClearTurnsButton != nullptr)
		{
			const auto AddLabel = [this](UContentWidget* Parent, const FName Name, const TCHAR* Text)
			{
				UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), Name);
				if (Label != nullptr)
				{
					FSlateFontInfo Font = Label->GetFont();
					Font.Size = 14;
					Label->SetFont(Font);
					Label->SetText(FText::FromString(Text));
					Parent->SetContent(Label);
				}
			};
			AddLabel(StraightCheckBox, TEXT("StraightLabel"), TEXT("直行"));
			AddLabel(LeftTurnCheckBox, TEXT("LeftTurnLabel"), TEXT("左转"));
			AddLabel(RightTurnCheckBox, TEXT("RightTurnLabel"), TEXT("右转"));
			AddLabel(TurnAroundCheckBox, TEXT("TurnAroundLabel"), TEXT("掉头"));
			AddLabel(CustomCheckBox, TEXT("CustomLabel"), TEXT("自定义"));
			AddLabel(ClearTurnsButton, TEXT("ClearTurnsLabel"), TEXT("禁止全部"));
			CustomCheckBox->SetToolTipText(FText::FromString(TEXT("使用原有目的入口和槽位；当前面板不能编辑目的地。")));
			ClearTurnsButton->SetToolTipText(FText::FromString(TEXT("将该车道设置为禁止所有转向；这不同于未配置约束。")));

			FSlateFontInfo LabelFont = LaneLabel->GetFont();
			LabelFont.Size = 14;
			LaneLabel->SetFont(LabelFont);
			LaneLabel->SetAutoWrapText(true);
			TurnsBox->SetInnerSlotPadding(FVector2D(4.0f, 2.0f));
			TurnsBox->AddChildToWrapBox(StraightCheckBox);
			TurnsBox->AddChildToWrapBox(LeftTurnCheckBox);
			TurnsBox->AddChildToWrapBox(RightTurnCheckBox);
			TurnsBox->AddChildToWrapBox(TurnAroundCheckBox);

			if (UHorizontalBoxSlot* CustomSlot = ModeBox->AddChildToHorizontalBox(CustomCheckBox))
			{
				CustomSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
				CustomSlot->SetVerticalAlignment(VAlign_Center);
			}
			if (UHorizontalBoxSlot* ClearSlot = ModeBox->AddChildToHorizontalBox(ClearTurnsButton))
			{
				ClearSlot->SetVerticalAlignment(VAlign_Center);
			}
			RootBox->AddChildToVerticalBox(LaneLabel);
			RootBox->AddChildToVerticalBox(TurnsBox);
			if (UVerticalBoxSlot* ModeSlot = RootBox->AddChildToVerticalBox(ModeBox))
			{
				ModeSlot->SetPadding(FMargin(0.0f, 2.0f, 0.0f, 4.0f));
			}
			WidgetTree->RootWidget = RootBox;
		}
	}

	return Super::RebuildWidget();
}

void UZGVizLaneRowWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (StraightCheckBox != nullptr) StraightCheckBox->OnCheckStateChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleStraightChanged);
	if (LeftTurnCheckBox != nullptr) LeftTurnCheckBox->OnCheckStateChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleLeftTurnChanged);
	if (RightTurnCheckBox != nullptr) RightTurnCheckBox->OnCheckStateChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleRightTurnChanged);
	if (TurnAroundCheckBox != nullptr) TurnAroundCheckBox->OnCheckStateChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleTurnAroundChanged);
	if (CustomCheckBox != nullptr) CustomCheckBox->OnCheckStateChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleCustomChanged);
	if (ClearTurnsButton != nullptr) ClearTurnsButton->OnClicked.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleClearTurnsClicked);

	const bool bHasMaskControls = StraightCheckBox != nullptr && LeftTurnCheckBox != nullptr
		&& RightTurnCheckBox != nullptr && TurnAroundCheckBox != nullptr
		&& CustomCheckBox != nullptr && ClearTurnsButton != nullptr;
	if (TurnTypeCombo != nullptr)
	{
		TurnTypeCombo->OnSelectionChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleComboSelectionChanged);
		if (bHasMaskControls)
		{
			TurnTypeCombo->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
	else if (!bHasMaskControls)
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizLaneRowWidget: incomplete turn mask controls; bind all direction checkboxes, CustomCheckBox and ClearTurnsButton."));
	}
	RefreshSelection();
}

void UZGVizLaneRowWidget::RefreshSelection()
{
	TGuardValue<bool> SuppressCallback(bSuppressSelectionChanged, true);
	if (LaneLabel != nullptr)
	{
		const FString State = !bConfigured ? TEXT("自动连接（未配置约束）；")
			: bUseCustomDestination ? TEXT("自定义目标；")
			: AllowedTurns == 0 ? TEXT("禁止全部转向；") : TEXT("");
		const FString Paths = LaneCount == INDEX_NONE ? TEXT("路径待重算")
			: FString::Printf(bCandidateLaneCount ? TEXT("候选 %d 条路径") : TEXT("现网 %d 条路径"), LaneCount);
		const FString FullInfo = FString::Printf(TEXT("车道 %d / 槽位 %d（%s%s）"), DisplayIndex, SlotIndex, *State, *Paths);
		const FText ConnectedToolTip = LaneCount == INDEX_NONE ? FText::GetEmpty()
			: FText::Format(FText::FromString(TEXT("实际连接方向：{0}")),
				FText::FromString(ConnectedTurns == 0 ? TEXT("无") : TurnMaskToDisplayName(ConnectedTurns)));

		UWidget* BadgeWidget = WidgetTree != nullptr ? WidgetTree->FindWidget(TEXT("LaneIndexBadge")) : nullptr;
		if (BadgeWidget != nullptr)
		{
			LaneLabel->SetText(FText::AsNumber(DisplayIndex));
			const FText CombinedToolTip = ConnectedToolTip.IsEmpty()
				? FText::FromString(FullInfo)
				: FText::Format(FText::FromString(TEXT("{0}\n{1}")), FText::FromString(FullInfo), ConnectedToolTip);
			LaneLabel->SetToolTipText(CombinedToolTip);
			BadgeWidget->SetToolTipText(CombinedToolTip);
		}
		else
		{
			LaneLabel->SetText(FText::FromString(FullInfo));
			LaneLabel->SetToolTipText(ConnectedToolTip);
		}
	}

	const int32 DisplayMask = GetTurnMaskForControls();
	if (StraightCheckBox != nullptr) StraightCheckBox->SetIsChecked((DisplayMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0);
	if (LeftTurnCheckBox != nullptr) LeftTurnCheckBox->SetIsChecked((DisplayMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0);
	if (RightTurnCheckBox != nullptr) RightTurnCheckBox->SetIsChecked((DisplayMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0);
	if (TurnAroundCheckBox != nullptr) TurnAroundCheckBox->SetIsChecked((DisplayMask & static_cast<int32>(EZoneLaneTurnFlags::TurnAround)) != 0);
	if (CustomCheckBox != nullptr) CustomCheckBox->SetIsChecked(bConfigured && bUseCustomDestination);

	if (TurnTypeCombo != nullptr)
	{
		FillComboOptions();
		if (bConfigured || DisplayMask != 0)
		{
			TurnTypeCombo->SetSelectedIndex(OptionValues.IndexOfByKey(bConfigured && bUseCustomDestination ? INDEX_NONE : DisplayMask));
		}
		else
		{
			TurnTypeCombo->ClearSelection();
		}
	}
}

int32 UZGVizLaneRowWidget::GetTurnMaskForControls() const
{
	return (bConfigured ? (bUseCustomDestination ? 0 : AllowedTurns) : ConnectedTurns) & FSlotInfor::AllTurnMask;
}

void UZGVizLaneRowWidget::HandleStraightChanged(const bool bChecked)
{
	HandleTurnFlagChanged(EZoneLaneTurnFlags::Straight, bChecked);
}

void UZGVizLaneRowWidget::HandleLeftTurnChanged(const bool bChecked)
{
	HandleTurnFlagChanged(EZoneLaneTurnFlags::LeftTurn, bChecked);
}

void UZGVizLaneRowWidget::HandleRightTurnChanged(const bool bChecked)
{
	HandleTurnFlagChanged(EZoneLaneTurnFlags::RightTurn, bChecked);
}

void UZGVizLaneRowWidget::HandleTurnAroundChanged(const bool bChecked)
{
	HandleTurnFlagChanged(EZoneLaneTurnFlags::TurnAround, bChecked);
}

void UZGVizLaneRowWidget::HandleTurnFlagChanged(const EZoneLaneTurnFlags Flag, const bool bChecked)
{
	if (bSuppressSelectionChanged)
	{
		return;
	}
	const int32 FlagMask = static_cast<int32>(Flag);
	const int32 CurrentMask = GetTurnMaskForControls();
	SetTurnMaskFromUser(bChecked ? CurrentMask | FlagMask : CurrentMask & ~FlagMask);
}

void UZGVizLaneRowWidget::HandleCustomChanged(const bool bChecked)
{
	if (bSuppressSelectionChanged)
	{
		return;
	}
	if (!bChecked)
	{
		if (bConfigured && bUseCustomDestination)
		{
			SetTurnMaskFromUser(0);
		}
		return;
	}
	if (bConfigured && bUseCustomDestination)
	{
		return;
	}
	bConfigured = true;
	bUseCustomDestination = true;
	RefreshSelection();
	OnTurnTypeChanged.Broadcast(SlotIndex, FZoneLaneSlotType::Custom);
}

void UZGVizLaneRowWidget::HandleClearTurnsClicked()
{
	if (!bSuppressSelectionChanged)
	{
		SetTurnMaskFromUser(0);
	}
}

void UZGVizLaneRowWidget::SetTurnMaskFromUser(const int32 TurnMask)
{
	if (!FSlotInfor::IsValidTurnMask(TurnMask)
		|| (bConfigured && !bUseCustomDestination && AllowedTurns == TurnMask))
	{
		RefreshSelection();
		return;
	}
	bConfigured = true;
	bUseCustomDestination = false;
	AllowedTurns = TurnMask;
	RefreshSelection();
	OnTurnMaskChanged.Broadcast(SlotIndex, TurnMask);
}

void UZGVizLaneRowWidget::FillComboOptions()
{
	if (bOptionsFilled || TurnTypeCombo == nullptr)
	{
		return;
	}

	TurnTypeCombo->ClearOptions();
	OptionValues.Reset();

	for (int32 TurnMask = 0; TurnMask <= FSlotInfor::AllTurnMask; ++TurnMask)
	{
		OptionValues.Add(TurnMask);
		TurnTypeCombo->AddOption(TurnMaskToDisplayName(TurnMask));
	}
	OptionValues.Add(INDEX_NONE);
	TurnTypeCombo->AddOption(TEXT("Custom"));

	bOptionsFilled = true;
}

void UZGVizLaneRowWidget::HandleComboSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType)
{
	if (bSuppressSelectionChanged)
	{
		return;
	}

	const int32 SelectedIndex = TurnTypeCombo != nullptr ? TurnTypeCombo->GetSelectedIndex() : INDEX_NONE;
	if (!OptionValues.IsValidIndex(SelectedIndex))
	{
		return;
	}

	const int32 NewMask = OptionValues[SelectedIndex];
	if (NewMask == INDEX_NONE)
	{
		HandleCustomChanged(true);
		return;
	}
	SetTurnMaskFromUser(NewMask);
}
