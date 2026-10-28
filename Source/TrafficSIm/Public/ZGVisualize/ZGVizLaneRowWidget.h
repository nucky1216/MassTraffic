#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Types/SlateEnums.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVizLaneRowWidget.generated.h"

class UComboBoxString;
class UTextBlock;

/**
 * 面板里的一行车道：左边是车道标签，右边是转向下拉框。
 *
 * 它自己不写任何东西，只把"哪条车道被改成了什么"抛给面板、再转给
 * AZoneGraphDrawActor —— 和边行、一级标记是同一个模式。
 *
 * 下拉框的选项是从 FZoneLaneSlotType 的反射里取的，所以枚举加了值这里自动跟上；
 * 注意不要用引擎自带的 SlotTypeToString()，它对 Custom 会返回 "Unknown"。
 *
 * 没有 WBP 子类时自建一棵最小树：HorizontalBox（LaneLabel 占满 + TurnTypeCombo 靠右）。
 */
UCLASS()
class TRAFFICSIM_API UZGVizLaneRowWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 设这一行代表哪条**物理入口车道**（Slot）。重复调用会把下拉框刷成新值。 */
	void Configure(const FZGVisualizeSlotEntry& InSlot);

	int32 GetSlotIndex() const { return SlotIndex; }

	/** 用户在下拉框里改了转向。 */
	FOnZGVizLaneTurnTypeChanged OnTurnTypeChanged;

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;

	UFUNCTION()
	void HandleComboSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType);

	/** 车道名（"Lane 12"）。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> LaneLabel = nullptr;

	/** 转向下拉框；WBP 子类里放一个叫 TurnTypeCombo 的 ComboBox 即可。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UComboBoxString> TurnTypeCombo = nullptr;

private:
	/** 把枚举的显示名灌进下拉框。只做一次。 */
	void FillComboOptions();

	/** 程序设置选中项期间为 true，用来把那次自身的回调挡掉。 */
	bool bSuppressSelectionChanged = false;

	/**
	 * 与下拉框的 Option 列表一一对应（按 AddOption 的顺序）。
	 * 反查用 GetSelectedIndex() 取下标，而不是拿显示名去查表 ——
	 * 万一有两个枚举值显示名撞了，查表会静默丢掉前一个。
	 */
	TArray<FZoneLaneSlotType> OptionValues;

	int32 SlotIndex = INDEX_NONE;
	int32 DisplayIndex = INDEX_NONE;
	int32 LaneCount = 0;
	bool bConfigured = true;
	FZoneLaneSlotType TurnType = FZoneLaneSlotType::Straight;
	bool bOptionsFilled = false;
};
