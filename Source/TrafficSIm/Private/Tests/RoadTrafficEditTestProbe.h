#pragma once

#include "CoreMinimal.h"
#include "RoadTrafficEditSubsystem.h"
#include "RoadTrafficEditTestProbe.generated.h"

UCLASS(Transient)
class URoadTrafficEditTestProbe : public UObject
{
	GENERATED_BODY()

public:
	TFunction<void(const TArray<FName>&)> OnVehiclesRemoved;
	TFunction<void(ERoadTrafficEditPhase, const FString&)> OnPhaseChanged;

	UFUNCTION()
	void HandleVehiclesRemoved(const TArray<FName>& VehicleIds)
	{
		if (OnVehiclesRemoved)
		{
			OnVehiclesRemoved(VehicleIds);
		}
	}

	UFUNCTION()
	void HandlePhaseChanged(ERoadTrafficEditPhase Phase, const FString& Error)
	{
		if (OnPhaseChanged)
		{
			OnPhaseChanged(Phase, Error);
		}
	}
};
