#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/ComboBoxString.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/TextBlock.h"

namespace
{
	/** 枚举值 -> 下拉框里显示的文字。走反射，枚举加值这里自动跟上。 */
	FString TurnTypeToDisplayName(const FZoneLaneSlotType Value)
	{
		const UEnum* EnumPtr = StaticEnum<FZoneLaneSlotType>();
		if (EnumPtr == nullptr)
		{
			return FString::Printf(TEXT("%d"), (int32)Value);
		}

		return EnumPtr->GetDisplayNameTextByValue((int64)Value).ToString();
	}
}

void UZGVizLaneRowWidget::Configure(const FZGVisualizeSlotEntry& InSlot)
{
	SlotIndex = InSlot.SlotIndex;
	DisplayIndex = InSlot.DisplayIndex;
	LaneCount = InSlot.LaneCount;
	bConfigured = InSlot.bConfigured;
	TurnType = InSlot.SlotType;

	if (LaneLabel != nullptr)
	{
		// 标签写「车道 N」而不是 storage 里的 lane 下标：用户看到的是物理入口车道。
		// 括号里是它分叉出的路径数；未配置约束时标出来，因为那时下拉框显示的是占位值。
		// 用 DisplayIndex 而不是 SlotIndex+1：后者是从右往左数的数据下标，
		// 而面板按驾驶习惯从左往右编号。
		LaneLabel->SetText(FText::FromString(bConfigured
			? FString::Printf(TEXT("车道 %d（%d 条路径）"), DisplayIndex, LaneCount)
			: FString::Printf(TEXT("车道 %d（未配置约束）"), DisplayIndex)));
	}

	if (TurnTypeCombo != nullptr)
	{
		// 程序动下拉框期间都别当成用户操作：FillComboOptions() 里的 ClearOptions()
		// 和下面的 SetSelectedOption() 都会触发 OnSelectionChanged。
		TGuardValue<bool> SuppressCallback(bSuppressSelectionChanged, true);

		FillComboOptions();
		TurnTypeCombo->SetSelectedOption(TurnTypeToDisplayName(TurnType));
	}
}

TSharedRef<SWidget> UZGVizLaneRowWidget::RebuildWidget()
{
	// 没有 WBP 子类时搭一棵最小树：左边标签，右边下拉框。
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		UHorizontalBox* RootBox = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("RootBox"));
		LaneLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LaneLabel"));
		TurnTypeCombo = WidgetTree->ConstructWidget<UComboBoxString>(UComboBoxString::StaticClass(), TEXT("TurnTypeCombo"));

		if (RootBox != nullptr && LaneLabel != nullptr && TurnTypeCombo != nullptr)
		{
			// 标签占满剩下的宽度，下拉框按自身尺寸靠右。
			if (UHorizontalBoxSlot* LabelSlot = RootBox->AddChildToHorizontalBox(LaneLabel))
			{
				LabelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
				LabelSlot->SetVerticalAlignment(VAlign_Center);
			}

			if (UHorizontalBoxSlot* ComboSlot = RootBox->AddChildToHorizontalBox(TurnTypeCombo))
			{
				ComboSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				ComboSlot->SetVerticalAlignment(VAlign_Center);
			}

			WidgetTree->RootWidget = RootBox;
		}
	}

	return Super::RebuildWidget();
}

void UZGVizLaneRowWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (TurnTypeCombo != nullptr)
	{
		TurnTypeCombo->OnSelectionChanged.AddUniqueDynamic(this, &UZGVizLaneRowWidget::HandleComboSelectionChanged);

		// 程序动下拉框期间都别当成用户操作。
		TGuardValue<bool> SuppressCallback(bSuppressSelectionChanged, true);

		// 没绑 WBP 时下拉框是上面建的，NativeConstruct 早于 Configure()，
		// 所以选项要在这里补一遍；绑了 WBP 的话这里也是第一次能填的时机。
		FillComboOptions();

		if (TurnTypeCombo->GetSelectedOption().IsEmpty())
		{
			TurnTypeCombo->SetSelectedOption(TurnTypeToDisplayName(TurnType));
		}
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("UZGVizLaneRowWidget: no combo box bound. Name it exactly 'TurnTypeCombo' in the widget blueprint, otherwise the turn type cannot be changed."));
	}
}

void UZGVizLaneRowWidget::FillComboOptions()
{
	if (bOptionsFilled || TurnTypeCombo == nullptr)
	{
		return;
	}

	const UEnum* EnumPtr = StaticEnum<FZoneLaneSlotType>();
	if (EnumPtr == nullptr)
	{
		return;
	}

	TurnTypeCombo->ClearOptions();
	OptionValues.Reset();

	// NumEnums() 会比实际枚举值多一项：引擎注册枚举时会**运行期**追加一个 `_MAX`
	//（值 = 原最大值 + 1，见 UObjectGlobals.cpp 里硬编码的 bAddMaxKeyIfMissing），
	// 它排在末尾、不带任何元数据。所以既不能用 HasMetaData("Hidden") 拦
	//（对运行期追加的项恒为 false），也不能用 GetMaxEnumValue() 比
	//（那个函数遍历的 Names 里已经含 _MAX，会把 10 当成最大值）。
	// 只有按索引跳过末尾这一项才靠谱 —— 引擎自己的 EnumEditorUtils.cpp:68 就这么写。
	// 放进去的后果是下拉框多一个 "MAX" 伪项，选中会把非法的 10 写进存储。
	const int32 SelectableCount = FMath::Max(EnumPtr->NumEnums() - 1, 0);
	for (int32 Index = 0; Index < SelectableCount; ++Index)
	{
		OptionValues.Add((FZoneLaneSlotType)EnumPtr->GetValueByIndex(Index));
		TurnTypeCombo->AddOption(EnumPtr->GetDisplayNameTextByIndex(Index).ToString());
	}

	bOptionsFilled = true;
}

void UZGVizLaneRowWidget::HandleComboSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType)
{
	// 这里刻意**不**按 ESelectInfo::Direct 过滤，虽然程序设置选中项时引擎会带上它。
	// 因为收起的下拉框拿到键盘焦点时按上/下方向键，SComboBox 走的也是
	// SetSelectedItem() 的单参重载（内部默认就是 Direct）—— 按 Direct 过滤会把
	// 键盘改值一起吞掉：界面显示变了、TurnType 和存储却没变，最糟的那种不一致。
	// 区分"谁改的"只能靠自己显式设的标志。
	//
	// SelectedItem / SelectionType 都不参与判断：反查靠 GetSelectedIndex() 取下标，
	// 比拿显示名查表可靠（显示名万一撞了不会静默丢值）。
	if (bSuppressSelectionChanged)
	{
		return;
	}

	const int32 SelectedIndex = TurnTypeCombo != nullptr ? TurnTypeCombo->GetSelectedIndex() : INDEX_NONE;
	if (!OptionValues.IsValidIndex(SelectedIndex))
	{
		return;
	}

	const FZoneLaneSlotType NewValue = OptionValues[SelectedIndex];
	if (NewValue == TurnType)
	{
		return;
	}

	TurnType = NewValue;
	OnTurnTypeChanged.Broadcast(SlotIndex, TurnType);
}
