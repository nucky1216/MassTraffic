#pragma once

#include "CoreMinimal.h"
#include "RoadCameraRequest.generated.h"

UENUM(BlueprintType)
enum class ERoadCameraAction : uint8 { FocusIntersection, FocusEntrance, RestoreView, FocusWorldPoint };

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadCameraRequest
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly) ERoadCameraAction Action = ERoadCameraAction::RestoreView;
	UPROPERTY(BlueprintReadOnly) int32 ZoneIndex = INDEX_NONE;
	UPROPERTY(BlueprintReadOnly) int32 EdgeIndex = INDEX_NONE;
	UPROPERTY(BlueprintReadOnly) FVector Center = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly) FVector Entrance = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly) FVector Inward = FVector::ZeroVector;

	/** FocusWorldPoint 专用参数：目标聚焦世界坐标、可选朝向、缩放距离与俯仰角 */
	UPROPERTY(BlueprintReadOnly) FVector FocusWorldLocation = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly) FVector FocusLookDirection = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly) float FocusZoomLength = 2200.0f;
	UPROPERTY(BlueprintReadOnly) float FocusPitch = -48.0f;
	UPROPERTY(BlueprintReadOnly) bool bKeepCurrentYaw = true;
};

DECLARE_DELEGATE_OneParam(FRoadCameraHandler, const FRoadCameraRequest&);
