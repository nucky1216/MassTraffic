#include "ZGVisualize/RoadEditorSessionSubsystem.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"

bool URoadEditorSessionSubsystem::TryAcquire(AZoneGraphDrawActor* Candidate)
{
	if (!IsInGameThread() || !IsValid(Candidate) || Candidate->IsActorBeingDestroyed() || Candidate->GetWorld() != GetWorld())
	{
		return false;
	}
	AZoneGraphDrawActor* CurrentOwner = Owner.Get();
	if (CurrentOwner != nullptr && !CurrentOwner->IsActorBeingDestroyed() && CurrentOwner != Candidate)
	{
		return false;
	}
	Owner = Candidate;
	return true;
}

void URoadEditorSessionSubsystem::Release(const AZoneGraphDrawActor* Candidate)
{
	if (Owner.Get() == Candidate)
	{
		Owner.Reset();
	}
}

bool URoadEditorSessionSubsystem::IsSessionActive() const
{
	const AZoneGraphDrawActor* CurrentOwner = Owner.Get();
	return CurrentOwner != nullptr && !CurrentOwner->IsActorBeingDestroyed();
}
