#include "Misc/AutomationTest.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "ZoneGraphData.h"
#include "ZoneShapeActor.h"
#include "ZoneShapeComponent.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRoadEditorAuthoringConsistencyTest,
	"TrafficSim.RoadEdit.EditorAuthoringConsistency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRoadEditorAuthoringConsistencyTest::RunTest(const FString& Parameters)
{
	FString ExpectedMap;
	if (!FParse::Value(FCommandLine::Get(), TEXT("RoadEditExpectedMap="), ExpectedMap))
	{
		AddInfo(TEXT("Pass -RoadEditExpectedMap to compare an open editor map without changing it."));
		return true;
	}

	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Editor && Context.World() != nullptr
			&& Context.World()->GetMapName().Contains(ExpectedMap))
		{
			World = Context.World();
			break;
		}
	}
	if (!TestNotNull(TEXT("The requested editor map is open"), World)) return false;

	int32 ComparedShapes = 0;
	for (TActorIterator<AZoneShape> It(World); It; ++It)
	{
		const UZoneShapeComponent* Shape = It->GetShape();
		if (Shape == nullptr) continue;
		const AZoneGraphData* Data = nullptr;
		for (TActorIterator<AZoneGraphData> DataIt(World); DataIt; ++DataIt)
		{
			if (DataIt->GetLevel() == Shape->GetComponentLevel())
			{
				if (Data != nullptr)
				{
					AddError(TEXT("Multiple ZoneGraph data actors belong to the same level."));
					return false;
				}
				Data = *DataIt;
			}
		}
		if (!TestNotNull(TEXT("The authored shape has level-local ZoneGraph data"), Data)) continue;

		const TConstArrayView<FZoneShapePoint> Points = Shape->GetPoints();
		const FZoneShapeSnapshot* Snapshot = Data->GetShapeSnapshots().FindByPredicate(
			[Shape, Points](const FZoneShapeSnapshot& Candidate)
			{
				return Candidate.ShapeType == Shape->GetShapeType()
					&& Candidate.Transform.Equals(Shape->GetComponentTransform(), 0.1f)
					&& Candidate.Points.Num() == Points.Num()
					&& (Points.IsEmpty() || Candidate.Points[0].Position.Equals(Points[0].Position, 0.1f));
			});
		if (!TestNotNull(FString::Printf(TEXT("The authored shape %s has a matching snapshot"), *It->GetName()), Snapshot)) continue;
		++ComparedShapes;
		UE_LOG(LogTemp, Display, TEXT("RoadEdit author comparison: shape=%s zone=%d authored-entries=%d snapshot-entries=%d"),
			*It->GetName(), Snapshot->ZoneIndex, Shape->SlotTypes.Num(), Snapshot->SlotTypes.Num());
		TestEqual(TEXT("Authored and baked entry counts match"), Shape->SlotTypes.Num(), Snapshot->SlotTypes.Num());
		for (int32 EntryIndex = 0; EntryIndex < FMath::Max(Shape->SlotTypes.Num(), Snapshot->SlotTypes.Num()); ++EntryIndex)
		{
			const TArray<FSlotInfor>* Authored = Shape->SlotTypes.IsValidIndex(EntryIndex) ? &Shape->SlotTypes[EntryIndex].LaneSlots : nullptr;
			const TArray<FSlotInfor>* Baked = Snapshot->SlotTypes.IsValidIndex(EntryIndex) ? &Snapshot->SlotTypes[EntryIndex].LaneSlots : nullptr;
			const int32 AuthoredCount = Authored != nullptr ? Authored->Num() : 0;
			const int32 BakedCount = Baked != nullptr ? Baked->Num() : 0;
			UE_LOG(LogTemp, Display, TEXT("RoadEdit author comparison: zone=%d entry=%d authored-slots=%d snapshot-slots=%d"),
				Snapshot->ZoneIndex, EntryIndex, AuthoredCount, BakedCount);
			TestEqual(FString::Printf(TEXT("Entry %d authored and baked slot counts match"), EntryIndex), AuthoredCount, BakedCount);
			for (int32 SlotIndex = 0; SlotIndex < FMath::Max(AuthoredCount, BakedCount); ++SlotIndex)
			{
				const FSlotInfor* AuthorSlot = Authored != nullptr && Authored->IsValidIndex(SlotIndex) ? &(*Authored)[SlotIndex] : nullptr;
				const FSlotInfor* BakedSlot = Baked != nullptr && Baked->IsValidIndex(SlotIndex) ? &(*Baked)[SlotIndex] : nullptr;
				UE_LOG(LogTemp, Display, TEXT("RoadEdit author comparison: zone=%d entry=%d slot=%d author=%s snapshot=%s"),
					Snapshot->ZoneIndex, EntryIndex, SlotIndex,
					AuthorSlot != nullptr ? *FString::Printf(TEXT("configured:%d mask:%d custom:%d"), AuthorSlot->bIsConfigured, AuthorSlot->AllowedTurns, AuthorSlot->bUseCustomDestination) : TEXT("missing"),
					BakedSlot != nullptr ? *FString::Printf(TEXT("configured:%d mask:%d custom:%d"), BakedSlot->bIsConfigured, BakedSlot->AllowedTurns, BakedSlot->bUseCustomDestination) : TEXT("missing"));
				if (AuthorSlot != nullptr && BakedSlot != nullptr)
				{
					TestTrue(FString::Printf(TEXT("Entry %d slot %d authored and baked properties match"), EntryIndex, SlotIndex),
						FSlotInfor::StaticStruct()->CompareScriptStruct(AuthorSlot, BakedSlot, 0));
				}
			}
		}
	}
	TestTrue(TEXT("At least one authored shape was compared"), ComparedShapes > 0);
	return true;
}

#endif
