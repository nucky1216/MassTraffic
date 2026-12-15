// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "RoadTrafficEditSubsystem.h"
#include "ZGVisualize/ZGVisualizeTypes.h"
#include "ZGVizOverlayWidget.generated.h"

class UCanvasPanel;
class UButton;
class UTextBlock;
class AZoneGraphDrawActor;

UCLASS()
class TRAFFICSIM_API UZGVizOverlayWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	void SetDrawActor(AZoneGraphDrawActor* InDrawActor);
	void SetFeedback(const FText& InFeedback);
	bool SupportsCollapsedToolbar() const { return bSupportsCollapsedToolbar; }

	UFUNCTION(BlueprintImplementableEvent, Category = "TrafficSim|RoadEdit")
	void OnRoadEditorStatusChanged(const FText& Status, const FText& FeedbackTextValue);

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;

	UFUNCTION()
	void HandleDraftChanged();

	UFUNCTION()
	void HandleSelectionChanged(int32 ZoneIndex, int32 EdgeIndex);

	UFUNCTION()
	void HandleEditModeChanged(ERoadEditorToolMode NewMode);

	UFUNCTION()
	void HandleRoadModeClicked();

	UFUNCTION()
	void HandleSignalModeClicked();

	UFUNCTION()
	void HandleScanClicked();

	UFUNCTION()
	void HandleValidateClicked();

	UFUNCTION()
	void HandlePublishClicked();

	UFUNCTION()
	void HandlePrepareTrafficClicked();

	UFUNCTION()
	void HandleTrafficPhaseChanged(ERoadTrafficEditPhase Phase, const FString& Error);

	UFUNCTION()
	void HandleDiscardClicked();

	UFUNCTION()
	void HandleCloseClicked();

	UFUNCTION()
	void HandleStartClicked();

	UFUNCTION()
	void HandlePauseClicked();

	UFUNCTION()
	void HandleSpeedScaleClicked();

	UFUNCTION()
	void HandleManagedSimulationStateChanged(bool bIsRunning);

	UFUNCTION()
	void HandleSimulationSpeedChanged(float EffectiveTimeScale, bool bIsPaused);

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UCanvasPanel> ContentCanvas = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> StatusText = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> FeedbackText = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TrafficStatusText = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> ScanButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> ValidateButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> PrepareTrafficButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> DiscardButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> CloseButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> PublishButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> StartButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> PauseButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> SpeedScaleButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> RoadModeButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UButton> SignalModeButton = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UWidget> StatusChipsRow = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "ZGVisualize", meta = (BindWidgetOptional))
	TObjectPtr<UWidget> FeedbackBanner = nullptr;

private:
	void BuildFallbackTree();
	void EnsureRuntimeSpeedButtons();
	void RefreshStatus();

	TWeakObjectPtr<AZoneGraphDrawActor> DrawActor;
	FText FeedbackMessage;
	bool bSupportsCollapsedToolbar = false;
	bool bEditToolsExpanded = false;
	bool bPendingAutoPublish = false;
};
