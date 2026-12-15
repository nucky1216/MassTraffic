#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "TrafficTypes.h"
#include "TrafficSignalEdgeHUDWidget.generated.h"

class UBorder;
class UHorizontalBox;
class UTextBlock;

/**
 * 俯视角路口进口边极简相位与倒计时屏幕控件（Screen Space）：
 * - 零逐帧 Tick，仅在 1Hz 整数秒变化或相位切灯事件时刷新文本与灯色；
 * - 按入口允许转向显示 1~3 个紧凑箭头符号（← / ↑ / → 或 ●），右侧附当前主倒计时。
 */
UCLASS()
class TRAFFICSIM_API UTrafficSignalEdgeHUDWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 配置该进口边允许通行的转向掩码（EZoneLaneTurnFlags 位掩码）。 */
	void ConfigureAllowedTurns(int32 InAllowedTurnsMask);

	/** 根据统一路口边信号快照刷新颜色、放行流向与倒计时秒数。 */
	void UpdateSignalSnapshot(const FEdgeSignalCountdownSnapshot& Snapshot);

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

private:
	void RefreshWidgetsFromCache();

	UPROPERTY(Transient)
	TObjectPtr<UBorder> RootCapsuleBorder = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UHorizontalBox> ContentRow = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> LeftTurnText = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> StraightTurnText = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> RightTurnText = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> DividerText = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CountdownText = nullptr;

	int32 AllowedTurnsMask = 0;
	int32 CachedOpenTurnMask = -1;
	int32 CachedRemainingSeconds = -2;
	ELaneSignalState CachedPrimaryState = ELaneSignalState::Uncontrolled;
	bool bHasSnapshot = false;
};
