#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "RoadEditorSessionSubsystem.generated.h"

class AZoneGraphDrawActor;

UCLASS()
class URoadEditorSessionSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	bool TryAcquire(AZoneGraphDrawActor* Candidate);
	void Release(const AZoneGraphDrawActor* Candidate);
	bool IsSessionActive() const;

private:
	TWeakObjectPtr<AZoneGraphDrawActor> Owner;
};
