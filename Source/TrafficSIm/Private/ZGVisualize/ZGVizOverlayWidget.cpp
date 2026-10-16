// Fill out your copyright notice in the Description page of Project Settings.

#include "ZGVisualize/ZGVizOverlayWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"

TSharedRef<SWidget> UZGVizOverlayWidget::RebuildWidget()
{
	// 没有 WBP 子类时自己建一块画布当作根；有的话用 WBP 里那个叫 ContentCanvas 的。
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		ContentCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("ContentCanvas"));

		if (ContentCanvas != nullptr)
		{
			WidgetTree->RootWidget = ContentCanvas;
		}
	}

	if (ContentCanvas != nullptr)
	{
		// 画布本身不吃点击，空白处让给游戏。
		ContentCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}

	return Super::RebuildWidget();
}
