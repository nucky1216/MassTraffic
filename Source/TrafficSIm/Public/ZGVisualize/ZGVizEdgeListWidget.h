#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVizEdgeListWidget.generated.h"

class UButton;
class UComboBoxString;
class UTextBlock;
class UVerticalBox;
class UZGVizLaneRowWidget;

/** 面板上的关闭按钮被按下了。 */
DECLARE_MULTICAST_DELEGATE(FOnZGVizEdgePanelClosed);

/**
 * 车道面板：显示**一条边**的车道列表，每行独立编辑转向掩码。
 *
 * 它只服务"边视图" —— 用户点了某个边图标之后，这里列出那条边的车道。
 * 面板自己不读 ZoneGraph 存储、也不决定选中语义，那些都在 AZoneGraphDrawActor 里。
 *
 * 挂在 viewport 上（CreateWidget + AddToViewport），不随相机走，所以不涉及
 * 一级标记那套世界投影 / Pivot 对齐的讲究。
 *
 * 没有 WBP 子类时自建一棵兜底树：
 *   CanvasPanel（根，铺满屏幕但空白处穿透）
 *     SizeBox（钉住面板宽度，锚在屏幕右侧、垂直居中）
 *       Border（半透明背景）
 *         VerticalBox
 *           HorizontalBox（标题行：TitleText + CloseButton）
 *           VerticalBox（ContentBox：车道行加在这里）
 */
UCLASS()
class TRAFFICSIM_API UZGVizEdgeListWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 用一条边的车道填充面板；入口结构不变时复用现有行。 */
	void SetEdge(int32 InZoneIndex, const FZGVisualizeEdgeEntry& InEdge);
	void SetPreviewStatus(const FText& Status);

	/** 关闭按钮出口。 */
	FOnZGVizEdgePanelClosed OnCloseRequested;

	/** 某条物理入口车道的转向被用户改了，绘制 Actor 订阅它。 */
	FOnZGVizSlotTurnTypeChanged OnSlotTurnTypeChanged;
	FOnZGVizSlotTurnMaskChanged OnSlotTurnMaskChanged;

	/** 用户想换这条边所在整段路的 lane profile，绘制 Actor 订阅它。 */
	FOnZGVizEdgeProfileChanged OnProfileChanged;

	/** 车道行用哪个控件类；留空表示用 UZGVizLaneRowWidget 基类。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	TSubclassOf<UZGVizLaneRowWidget> LaneRowWidgetClass;

	/** 兜底树里面板的宽度（像素），钉住避免文字长短让面板忽宽忽窄。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize")
	float PanelWidth = 240.0f;

	/** 编辑边车道配比时是否仅显示与当前路段总宽一致的机动车道预设。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize", meta = (DisplayName = "仅显示同总宽车道预设"))
	bool bFilterProfilesByCurrentWidth = true;

	/** 固定总宽预设匹配容差（cm）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ZGVisualize", meta = (DisplayName = "总宽匹配容差(cm)"))
	float WidthMatchToleranceCm = 25.0f;

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;

	UFUNCTION()
	void HandleCloseClicked();

	void HandleSlotTurnTypeChanged(int32 SlotIndex, FZoneLaneSlotType NewType);
	void HandleSlotTurnMaskChanged(int32 SlotIndex, int32 TurnMask);

	UFUNCTION()
	void HandleProfileSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType);

	/** 标题文字（"Zone 12 - Edge 3 - 2 lane(s)"）。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TitleText = nullptr;

	/** 车道行挂在这个竖排里。WBP 子类里放一个叫 ContentBox 的 VerticalBox 即可，只放行、别塞别的东西。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UVerticalBox> ContentBox = nullptr;

	/** 关闭按钮。WBP 子类里放一个叫 CloseButton 的按钮即可。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> CloseButton = nullptr;

	/** lane profile 下拉框。WBP 子类里放一个叫 ProfileCombo 的 ComboBox 即可。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UComboBoxString> ProfileCombo = nullptr;

private:
	void RefreshTitle();
	FText PreviewStatus;
	int32 CurrentSlotCount = 0;
	/** 搭纯 C++ 兜底树。只有 WidgetTree 里还没有根控件时才会被调用。 */
	void BuildFallbackTree();

	/**
	 * 当前挂着的车道行。控件本身由 ContentBox 持有（是它的子控件），
	 * 这里记一份只是为了刷新时能整批撤掉。
	 */
	TArray<TObjectPtr<UZGVizLaneRowWidget>> LaneRows;

	/** 当前面板显示的是哪个 zone / 哪条边。行控件只知道自己对应哪个 Slot，
	 *  向上转发时要靠这两个补全。 */
	int32 CurrentZoneIndex = INDEX_NONE;
	int32 CurrentEdgeIndex = INDEX_NONE;
	FGuid CurrentProfileID;

	/** 与 ProfileCombo 的选项一一对应（按 AddOption 的顺序）。 */
	TArray<FGuid> ProfileIDs;

	/** 程序设置下拉框期间为 true，用来挡掉那次自身的回调。 */
	bool bSuppressProfileChanged = false;
};
