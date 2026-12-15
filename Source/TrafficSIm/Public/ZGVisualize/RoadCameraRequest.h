#pragma once

#include "CoreMinimal.h"
#include "RoadCameraRequest.generated.h"

UENUM(BlueprintType)
enum class ERoadCameraAction : uint8 { FocusIntersection, FocusEntrance, RestoreView };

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
};

DECLARE_DELEGATE_OneParam(FRoadCameraHandler, const FRoadCameraRequest&);
