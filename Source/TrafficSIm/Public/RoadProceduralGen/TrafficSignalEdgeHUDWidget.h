#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Styling/SlateBrush.h"
#include "TrafficTypes.h"
#include "TrafficSignalEdgeHUDWidget.generated.h"

class SWidget;

/**
 * 俯视角路口进口边极简相位与倒计时屏幕控件（Screen Space）：
 * - 零逐帧 Tick，仅在 1Hz 整数秒变化或相位切灯事件时刷新矢量图标与倒计时；
 * - 绿灯通行态：绘制单一绿色组合转向箭头（仅包含当前绿灯放行方向）+ 绿色倒计时；
 * - 全禁行红灯 / 黄灯清空态：绘制单一红/黄实心圆 + 同色倒计时。
 */
UCLASS()
class TRAFFICSIM_API UTrafficSignalEdgeHUDWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 配置该进口边允许通行的转向掩码（保留接口，用于初始静态态配置）。 */
	void ConfigureAllowedTurns(int32 InAllowedTurnsMask);

	/** 根据统一路口边信号快照刷新灯色、通行组合箭头与倒计时秒数。 */
	void UpdateSignalSnapshot(const FEdgeSignalCountdownSnapshot& Snapshot);

	/** 当前是否显示禁行/清空圆点（非绿灯放行组合箭头）。 */
	bool IsShowingBlockedCircle() const;

	ELaneSignalState GetCachedPrimaryState() const { return CachedPrimaryState; }
	int32 GetCachedOpenTurnMask() const { return CachedOpenTurnMask; }
	int32 GetCachedRemainingSeconds() const { return CachedRemainingSeconds; }

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void ReleaseSlateResources(bool bReleaseChildren) override;

private:
	void RefreshWidgetsFromCache();

	TSharedPtr<SWidget> RootSlateBorder;
	TSharedPtr<SWidget> DirectionGlyphSlate;
	TSharedPtr<SWidget> CountdownSlateText;
	FSlateBrush CapsuleBrush;

	int32 AllowedTurnsMask = 0;
	int32 CachedOpenTurnMask = 0;
	int32 CachedRemainingSeconds = -2;
	ELaneSignalState CachedPrimaryState = ELaneSignalState::Uncontrolled;
	bool bHasSnapshot = false;
};
