// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVizClickableWidget.generated.h"

class UButton;
class UTextBlock;

/**
 * 一个可点击的"芯片"：就是一个按钮。按钮负责点击和显示内容。
 *
 * 两种用法：
 *  - 直接用这个类：C++ 会建一棵最小默认树（USizeBox + UButton + UTextBlock，按钮是引擎默认外观）；
 *  - 写 WBP 子类：放一个名为 ClickButton 的按钮当根即可（BindWidgetOptional），
 *    图片、尺寸、悬停效果都在 WBP 里调。
 *
 * 它同时服务两种角色，本类不区分，只把 Configure 进来的 Pick 原样回传：
 *  - 一级标记（Kind=Intersection）：方形图标芯片，不设文字；
 *  - 二级面板的行（Kind=Edge）：横向条，用 SetLabel 显示 "Edge i - n lanes"。
 *
 * 根控件必须有确定的尺寸：组件按 Pivot(0.5, 0.5) 把控件中心对齐到路口的投影点，
 * 尺寸为 0 时（比如拿 CanvasPanel 当根，它的 desired size 恒为 0）这个对齐会退化，标记就会偏。
 *
 * 它只回传"我代表什么"，选中状态怎么处理由 AZoneGraphDrawActor 决定。
 */
UCLASS()
class TRAFFICSIM_API UZGVizClickableWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 设置这个控件代表什么。InToolTip 为空时不设提示。 */
	void Configure(const FZGVisualizePick& InPick, const FText& InToolTip);

	const FZGVisualizePick& GetPick() const { return Pick; }

	/** 设置显示文字。没绑 LabelText 时是空操作（纯图标芯片就是这样）。 */
	void SetLabel(const FText& InLabel);

	/**
	 * 设置纯 C++ 兜底树的按钮尺寸，只在没有 WBP 子类时生效。
	 * 任一维为 0 表示该方向不钉死、按内容自撑（面板的行就是这样，文字宽度不定）。
	 */
	void SetFallbackSize(const FVector2D& InSize);

	void SetLaneTurnMask(int32 Mask) { LaneTurnMask = Mask; }

	/** 更新选中状态。外观由 OnSelectedChanged 处理（WBP 可覆盖，否则走 C++ 默认）。 */
	void SetSelected(bool bInSelected);

	/** 启用/关闭控件外围流动绿青色光边特效（信号相位编辑聚焦入口边时激活）。 */
	void SetFlowingGlow(bool bInActive);
	bool IsFlowingGlowActive() const { return bFlowingGlowActive; }

	/** 在任意控件几何外围绘制一圈双相流光呼吸圆角边框（供 3D 入口边标签与面板流向行共用）。 */
	static void DrawFlowingGlowBorder(
		const FGeometry& Geometry,
		FSlateWindowElementList& Elements,
		int32 Layer,
		float CornerRadius,
		float Inset = 1.5f);

	/** 点击出口，绘制 Actor 订阅它。 */
	FOnZGVizPick OnPicked;

protected:
	virtual void NativeConstruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
	virtual int32 NativePaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& CullingRect,
		FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle& Style, bool bParentEnabled) const override;
	virtual TSharedRef<SWidget> RebuildWidget() override;

	UFUNCTION()
	void HandleButtonClicked();

	/**
	 * 选中状态变化时换外观。WBP 子类实现这个事件就能完全接管选中外观；
	 * 不实现的话走 C++ 默认实现 —— 只改文字颜色，这是给纯 C++ 兜底行用的，
	 * 否则点一行除了 3D 变黄之外，行本身看不出任何选中痕迹。
	 */
	UFUNCTION(BlueprintNativeEvent, Category = "ZGVisualize")
	void OnSelectedChanged(bool bInSelected);

	virtual void OnSelectedChanged_Implementation(bool bInSelected);

	/**
	 * 蓝图可重载：把**边标识**格式化成右上角显示的序号文本。
	 *
	 * 默认返回十进制数字；蓝图子类可改成 "E3"、补零 "03"、带前缀等任意格式。
	 * 只有 Kind == Edge 的芯片会调用它 —— 一级路口标记没有边序号的概念。
	 */
	UFUNCTION(BlueprintNativeEvent, Category = "ZGVisualize")
	FText FormatEdgeIndexLabel(int32 EdgeIndex) const;

	virtual FText FormatEdgeIndexLabel_Implementation(int32 EdgeIndex) const;

	/** WBP 子类里放一个叫 ClickButton 的按钮即可；没有的话由 C++ 建一个默认的。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> ClickButton = nullptr;

	/** 显示文字用。可选：图标型芯片（一级标记）不绑它，纯 C++ 兜底时由 RebuildWidget 建一个。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> LabelText = nullptr;

	/** 右上角的边序号文本。WBP 子类里放一个叫 EdgeIndexText 的 TextBlock，
	 *  在蓝图里摆到右上角即可 —— 位置与样式都由 WBP 决定，C++ 只负责填内容。
	 *  内容由 FormatEdgeIndexLabel() 生成，蓝图可重载它改格式。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> EdgeIndexText = nullptr;

	/** 纯 C++ 兜底时用的按钮尺寸（像素）。用 WBP 时尺寸由 WBP 决定，可忽略。 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "ZGVisualize")
	FVector2D DefaultButtonSize = FVector2D(40.0f, 40.0f);

	/** 默认选中外观里未选中时的文字颜色。WBP 接管了选中外观就看不上这个了。 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "ZGVisualize")
	FLinearColor NormalLabelColor = FLinearColor::White;

	/** 默认选中外观里文字的颜色，选中时用。与 DrawSettings.HighlightColor 是同一族的黄。 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "ZGVisualize")
	FLinearColor SelectedLabelColor = FLinearColor(1.0f, 0.85f, 0.1f, 1.0f);

private:
	FZGVisualizePick Pick;
	int32 LaneTurnMask = INDEX_NONE;
	UPROPERTY(Transient)
	FText CachedLabel;
	bool bHasCachedLabel = false;
	bool bSelected = false;
	bool bFlowingGlowActive = false;
};
