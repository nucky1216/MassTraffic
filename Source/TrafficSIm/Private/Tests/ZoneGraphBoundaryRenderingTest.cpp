#include "Misc/AutomationTest.h"
#include "Components/LineBatchComponent.h"
#include "ZGVisualize/ZoneGraphLineRenderer.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphStoredBoundaryRenderingTest,
	"TrafficSim.ZGVisualize.BoundaryUsesStoredGeometry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphStoredBoundaryRenderingTest::RunTest(const FString& Parameters)
{
	FZoneGraphStorage Storage;
	FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
	Zone.BoundaryPointsBegin = 0;
	Zone.BoundaryPointsEnd = 4;
	Zone.LanesBegin = 0;
	Zone.LanesEnd = 1;
	Storage.BoundaryPoints = {
		FVector(0.0, 0.0, 0.0),
		FVector(1000.0, 0.0, 0.0),
		FVector(1000.0, 1000.0, 0.0),
		FVector(0.0, 1000.0, 0.0)
	};
	FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
	Lane.StartEntryId = 0;
	Lane.Width = 350.0f;
	Lane.PointsBegin = 0;
	Lane.PointsEnd = 2;
	Storage.LanePoints = { FVector(0.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0) };

	ULineBatchComponent* Batch = NewObject<ULineBatchComponent>();
	FZGVisualizeLineRenderer Renderer;
	Renderer.Initialize(Batch);
	FZGVisualizeSettings Settings;
	Settings.Layers = static_cast<int32>(EZGVisualizeLayer::ZoneBoundary);
	Settings.ColorMode = EZGVisualizeColorMode::Uniform;
	FZGVisualizeZoneEntry Entry;
	Entry.ZoneIndex = 0;
	Entry.bIsIntersection = true;
	const TArray<FZGVisualizeZoneEntry> Entries{ Entry };
	const TArray<FZoneGraphTagInfo> Tags;

	const auto CheckBoundary = [this, &Batch, &Storage, &Settings](const TCHAR* Stage)
	{
		if (!TestEqual(FString::Printf(TEXT("%s has exactly the stored boundary segments"), Stage),
			Batch->BatchedLines.Num(), Storage.BoundaryPoints.Num()))
		{
			return;
		}
		const FVector Offset(0.0, 0.0, Settings.WorldZOffset);
		for (int32 Index = 0; Index < Storage.BoundaryPoints.Num(); ++Index)
		{
			const FBatchedLine& Line = Batch->BatchedLines[Index];
			TestTrue(FString::Printf(TEXT("%s preserves stored segment %d"), Stage, Index),
				Line.Start.Equals(Storage.BoundaryPoints[Index] + Offset)
				&& Line.End.Equals(Storage.BoundaryPoints[(Index + 1) % Storage.BoundaryPoints.Num()] + Offset));
		}
	};

	Renderer.RebuildNetwork(Storage, Settings, Entries, Tags);
	CheckBoundary(TEXT("Initial draw"));
	Renderer.SetZoneBoundaryHighlighted(Storage, 0, true, true, Settings, Tags);
	CheckBoundary(TEXT("Highlighted draw"));
	Renderer.SetZoneBoundaryHighlighted(Storage, 0, false, true, Settings, Tags);
	CheckBoundary(TEXT("Restored draw"));
	Renderer.Shutdown();
	return true;
}

#endif
