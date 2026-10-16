// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ZGVizOverlayWidget.generated.h"

class UCanvasPanel;

/**
 * 静态信息展示层：一块全屏画布，自身不吃点击，空白处的输入让给游戏。
 *
 * 路口标记不走这里 —— 它们是 UWidgetComponent，由 AZoneGraphDrawActor 直接锚在路口上，
 * 位置由 Slate 的世界部件层每帧投影，不经过本控件。
 *
 * 这里留给图例、标题、二级面板这类不随相机每帧变化的内容。
 * 目前还没有东西要展示，绘制 Actor 不会创建它。
 */
UCLASS()
class TRAFFICSIM_API UZGVizOverlayWidget : public UUserWidget
{
	GENERATED_BODY()

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

	/** WBP 子类里放一个叫 ContentCanvas 的画布即可；没有的话由 C++ 建一块全屏的。 */
	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCanvasPanel> ContentCanvas = nullptr;
};
