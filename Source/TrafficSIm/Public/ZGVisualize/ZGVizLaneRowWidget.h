#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Types/SlateEnums.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVizLaneRowWidget.generated.h"

class UButton;
class UCheckBox;
class UComboBoxString;
class UTextBlock;

/**
 * 面板里的一行物理入口车道：允许转向使用独立的掩码复选框。
 *
 * 它自己不写任何东西，只把"哪条车道被改成了什么"抛给面板、再转给
 * AZoneGraphDrawActor —— 和边行、一级标记是同一个模式。
 *
 * Custom 目标模式与转向掩码互斥；显式禁止全部与未配置不同。
 *
 * 旧 WBP 的 TurnTypeCombo 仍可使用；新 WBP 应绑定四个方向、Custom 和清空控件。
 */
UCLASS()
class TRAFFICSIM_API UZGVizLaneRowWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 设这一行代表哪条**物理入口车道**（Slot）。重复调用会刷新控件。 */
	void Configure(const FZGVisualizeSlotEntry& InSlot);

	int32 GetSlotIndex() const { return SlotIndex; }

	/** 用户改了自定义目标模式或转向掩码。 */
	FOnZGVizLaneTurnTypeChanged OnTurnTypeChanged;
	FOnZGVizLaneTurnMaskChanged OnTurnMaskChanged;

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;

	UFUNCTION()
	void HandleComboSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType);

	UFUNCTION()
	void HandleStraightChanged(bool bChecked);

	UFUNCTION()
	void HandleLeftTurnChanged(bool bChecked);

	UFUNCTION()
	void HandleRightTurnChanged(bool bChecked);

	UFUNCTION()
	void HandleTurnAroundChanged(bool bChecked);

	UFUNCTION()
	void HandleCustomChanged(bool bChecked);

	UFUNCTION()
	void HandleClearTurnsClicked();

	/** 车道名（"Lane 12"）。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> LaneLabel = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCheckBox> StraightCheckBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCheckBox> LeftTurnCheckBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCheckBox> RightTurnCheckBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCheckBox> TurnAroundCheckBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCheckBox> CustomCheckBox = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> ClearTurnsButton = nullptr;

	/** 兼容仅提供旧版组合下拉框的 WBP。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UComboBoxString> TurnTypeCombo = nullptr;

private:
	void RefreshSelection();
	int32 GetTurnMaskForControls() const;
	void HandleTurnFlagChanged(EZoneLaneTurnFlags Flag, bool bChecked);
	void SetTurnMaskFromUser(int32 TurnMask);

	/** 把转向组合灌进旧版下拉框。只做一次。 */
	void FillComboOptions();

	/** 程序刷新控件期间为 true，用来挡掉自身的回调。 */
	bool bSuppressSelectionChanged = false;

	/**
	 * 与下拉框的 Option 列表一一对应（按 AddOption 的顺序）。
	 * 反查用 GetSelectedIndex() 取下标，而不是拿显示名去查表 ——
	 * 万一有两个枚举值显示名撞了，查表会静默丢掉前一个。
	 */
	TArray<int32> OptionValues;

	int32 SlotIndex = INDEX_NONE;
	int32 DisplayIndex = INDEX_NONE;
	int32 LaneCount = 0;
	bool bCandidateLaneCount = false;
	bool bConfigured = true;
	int32 AllowedTurns = static_cast<int32>(EZoneLaneTurnFlags::Straight);
	int32 ConnectedTurns = 0;
	bool bUseCustomDestination = false;
	bool bOptionsFilled = false;
};
