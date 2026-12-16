#include "Misc/AutomationTest.h"
#include "Components/ComboBoxString.h"
#include "Components/Button.h"
#include "Components/LineBatchComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/WidgetComponent.h"
#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "MassSimulationSubsystem.h"
#include "Misc/ScopeExit.h"
#include "RoadChannelizationSplitter.h"
#include "RoadNetworkRebuilder.h"
#include "TrafficSimSubsystem.h"
#include "TrafficLightSubsystem.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UnrealType.h"
#include "ZGVizTurnMaskTestHelpers.h"
#include "ZGVisualize/ZGVizClickableWidget.h"
#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZGVisualize/ZGVizOverlayWidget.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"
#include "ZoneGraphSettings.h"

#if WITH_DEV_AUTOMATION_TESTS

using namespace UE::TrafficSim::Tests;

namespace
{
	struct FZoneGraphEditFixture
	{
		UWorld* World = nullptr;
		AZoneGraphData* Data = nullptr;
		AZoneGraphDrawActor* Actor = nullptr;
		FZoneLaneProfile Profile;

		~FZoneGraphEditFixture()
		{
			if (World != nullptr)
			{
				World->DestroyWorld(false);
			}
		}

		bool Initialize(FAutomationTestBase& Test)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (!Test.TestNotNull(TEXT("A transient world is created"), World))
			{
				return false;
			}
			Data = World->SpawnActor<AZoneGraphData>();
			Actor = World->SpawnActor<AZoneGraphDrawActor>();
			if (!Test.TestNotNull(TEXT("The world contains graph data"), Data)
				|| !Test.TestNotNull(TEXT("The world contains a visualizer"), Actor))
			{
				return false;
			}

			FZoneLaneDesc IncomingLane;
			IncomingLane.Width = 350.0f;
			IncomingLane.Direction = EZoneLaneDirection::Forward;
			Profile.Lanes.Add(IncomingLane);
			FZoneLaneDesc OutgoingLane;
			OutgoingLane.Width = 350.0f;
			OutgoingLane.Direction = EZoneLaneDirection::Backward;
			Profile.Lanes.Add(OutgoingLane);

			FZoneShapeSnapshot Snapshot;
			Snapshot.ShapeType = FZoneShapeType::Polygon;
			Snapshot.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
			Snapshot.ZoneIndex = 0;
			Snapshot.Tags = FZoneGraphTagMask(FZoneGraphTag(0));
			for (int32 PointIndex = 0; PointIndex < 4; ++PointIndex)
			{
				const float Angle = 2.0f * PI * static_cast<float>(PointIndex) / 4.0f;
				const FVector Position(FMath::Cos(Angle) * 10000.0f, FMath::Sin(Angle) * 10000.0f, 0.0f);
				FZoneShapePoint Point(Position);
				Point.Type = FZoneShapePointType::LaneProfile;
				Point.TangentLength = Profile.GetLanesTotalWidth() * 0.5f;
				Point.SetRotationFromForwardAndUp(-Position.GetSafeNormal(), FVector::UpVector);
				Snapshot.Points.Add(Point);
				Snapshot.LaneProfiles.Add(Profile);
				FSlotInfor& Slot = Snapshot.SlotTypes.AddDefaulted_GetRef().LaneSlots.AddDefaulted_GetRef();
				Slot.SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
			}
			Snapshot.AdjustedPoints = Snapshot.Points;
			Data->GetShapeSnapshotsMutable().Add(Snapshot);

			FZoneGraphStorage Storage;
			Storage.DataHandle = Data->GetStorage().DataHandle;
			FString Error;
			if (!Test.TestTrue(TEXT("The initial graph builds"), FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), Storage, Error)))
			{
				Test.AddError(Error);
				return false;
			}
			Data->GetStorageMutable() = MoveTemp(Storage);
			Actor->IntersectionTag = FZoneGraphTag(0);
			return Test.TestTrue(TEXT("The visualizer initializes"), Actor->SetVisualizationEnabled(true));
		}
	};

	bool SameStorage(const FZoneGraphStorage& Left, const FZoneGraphStorage& Right)
	{
		return Left.DataHandle == Right.DataHandle
			&& FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&Left, &Right, 0);
	}

	bool SameSnapshot(const FZoneShapeSnapshot& Left, const FZoneShapeSnapshot& Right)
	{
		return FZoneShapeSnapshot::StaticStruct()->CompareScriptStruct(&Left, &Right, 0);
	}

	struct FLocalRoadEditorPlayer
	{
		APlayerController* Controller = nullptr;
		ULocalPlayer* LocalPlayer = nullptr;

		~FLocalRoadEditorPlayer()
		{
			if (Controller != nullptr) Controller->Player = nullptr;
			if (LocalPlayer != nullptr) LocalPlayer->PlayerController = nullptr;
		}

		bool Initialize(FAutomationTestBase& Test, UWorld* World)
		{
			Controller = World->SpawnActor<APlayerController>();
			LocalPlayer = NewObject<ULocalPlayer>(GEngine);
			if (!Test.TestNotNull(TEXT("A local controller is created"), Controller)
				|| !Test.TestNotNull(TEXT("A local player is created"), LocalPlayer))
			{
				return false;
			}
			Controller->Player = LocalPlayer;
			LocalPlayer->PlayerController = Controller;
			World->AddController(Controller);
			return true;
		}
	};

	UZGVizOverlayWidget* FindRoadEditor(AZoneGraphDrawActor* Actor)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("RoadEditorWidget"));
		return Property != nullptr ? Cast<UZGVizOverlayWidget>(Property->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	}

	UZGVizEdgeListWidget* FindEdgePanel(AZoneGraphDrawActor* Actor)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
		return Property != nullptr ? Cast<UZGVizEdgeListWidget>(Property->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	}

	ULineBatchComponent* FindCandidatePreview(AZoneGraphDrawActor* Actor)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
		return Property != nullptr ? Cast<ULineBatchComponent>(Property->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	}

	ULineBatchComponent* FindNetworkLines(AZoneGraphDrawActor* Actor)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("NetworkLineBatch"));
		return Property != nullptr ? Cast<ULineBatchComponent>(Property->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	}

	AZoneGraphData* CreateReplacementData(FAutomationTestBase& Test, UWorld* World, const FZoneShapeSnapshot& Snapshot)
	{
		AZoneGraphData* Data = World->SpawnActor<AZoneGraphData>();
		if (!Test.TestNotNull(TEXT("A replacement data set is created"), Data))
		{
			return nullptr;
		}
		Data->GetShapeSnapshotsMutable().Add(Snapshot);
		FZoneGraphStorage Storage;
		Storage.DataHandle = Data->GetStorage().DataHandle;
		FString Error;
		if (!Test.TestTrue(TEXT("The replacement graph builds"), FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), Storage, Error)))
		{
			Test.AddError(Error);
			return nullptr;
		}
		Data->GetStorageMutable() = MoveTemp(Storage);
		return Data;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditDraftCommitTest,
	"TrafficSim.ZGVisualize.EditTransaction.DraftAndCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditDraftCommitTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	TestTrue(TEXT("A mask edit is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13));
	TestTrue(TEXT("A preset edit is staged"), Fixture.Actor->SetSlotTurnType(0, 1, 0, FZoneLaneSlotType::LeftTurn));
	const int32 LaneIndex = OriginalStorage.Lanes.IndexOfByPredicate([](const FZoneLaneData& Lane)
	{
		return Lane.StartEntryId == 2 && Lane.SourceSlotIndex == 0;
	});
	if (TestTrue(TEXT("An existing lane can be edited"), LaneIndex != INDEX_NONE))
	{
		TestTrue(TEXT("A lane-index edit is staged"), Fixture.Actor->SetLaneTurnType(LaneIndex, FZoneLaneSlotType::Straight));
	}
	TestTrue(TEXT("The actor reports a pending draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The active snapshot does not change while editing"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The active storage does not change while editing"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));

	TArray<FZGVisualizeEdgeEntry> Edges;
	if (TestTrue(TEXT("Committed edges remain readable"), Fixture.Actor->GetZoneEdges(0, Edges)))
	{
		const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Entry) { return Entry.EdgeIndex == 0; });
		if (TestNotNull(TEXT("Entry zero is visible"), Edge) && TestEqual(TEXT("Entry zero has one slot"), Edge->Slots.Num(), 1))
		{
			TestEqual(TEXT("The panel reads the committed mask before publication"), Edge->Slots[0].AllowedTurns, 15);
		}
	}

	TestTrue(TEXT("The combined draft rebuilds"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestFalse(TEXT("The draft is cleared after publication"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The registered handle is preserved"), OriginalStorage.DataHandle == Fixture.Data->GetStorage().DataHandle);
	TestTrue(TEXT("A successful rebuild clears the error"), Fixture.Actor->LastRebuildError.IsEmpty());
	const FZoneShapeSnapshot& Committed = Fixture.Data->GetShapeSnapshots()[0];
	TestEqual(TEXT("The mask is committed"), Committed.SlotTypes[0].LaneSlots[0].AllowedTurns, 13);
	TestEqual(TEXT("The preset is committed"), Committed.SlotTypes[1].LaneSlots[0].AllowedTurns, 2);
	if (LaneIndex != INDEX_NONE)
	{
		TestEqual(TEXT("The lane-index edit is committed"), Committed.SlotTypes[2].LaneSlots[0].AllowedTurns, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditRejectedDraftTest,
	"TrafficSim.ZGVisualize.EditTransaction.RejectedDraftPreservesActiveGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditRejectedDraftTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	for (int32 EntryIndex = 0; EntryIndex < 4; ++EntryIndex)
	{
		TestTrue(TEXT("A disabled entry is staged"), Fixture.Actor->SetSlotTurnMask(0, EntryIndex, 0, 0));
	}
	TestTrue(TEXT("Staging does not mutate the active snapshot"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestFalse(TEXT("A zero-lane graph is rejected"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestFalse(TEXT("A rejected draft is discarded"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The failure exposes a reason"), Fixture.Actor->LastRebuildError.Contains(TEXT("no lanes")));
	TestTrue(TEXT("The committed snapshot survives rejection"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The committed graph survives rejection"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));

	TArray<FZGVisualizeEdgeEntry> Edges;
	if (TestTrue(TEXT("Edges remain readable after rejection"), Fixture.Actor->GetZoneEdges(0, Edges)))
	{
		const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Entry) { return Entry.EdgeIndex == 0; });
		if (TestNotNull(TEXT("The entry remains visible"), Edge) && TestEqual(TEXT("The entry still has one slot"), Edge->Slots.Num(), 1))
		{
			TestEqual(TEXT("The panel reads the last valid mask"), Edge->Slots[0].AllowedTurns, 15);
		}
	}
	TestTrue(TEXT("A new edit can be attempted"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 1));
	TestTrue(TEXT("A valid retry succeeds"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("A successful retry clears the previous error"), Fixture.Actor->LastRebuildError.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditStaleDraftTest,
	"TrafficSim.ZGVisualize.EditTransaction.StaleDraftIsRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditStaleDraftTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	AZoneGraphDrawActor* OtherActor = Fixture.World->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("A second visualizer is created"), OtherActor))
	{
		return false;
	}
	OtherActor->IntersectionTag = FZoneGraphTag(0);
	if (!TestTrue(TEXT("The second visualizer initializes"), OtherActor->SetVisualizationEnabled(true)))
	{
		return false;
	}

	TestTrue(TEXT("The first actor stages an edit"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 1));
	TestTrue(TEXT("The second actor stages a different edit"), OtherActor->SetSlotTurnMask(0, 0, 0, 3));
	TestTrue(TEXT("The second actor publishes first"), OtherActor->RebuildAndApplyZoneGraph());
	const FZoneShapeSnapshot PublishedSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage PublishedStorage = Fixture.Data->GetStorage();
	TestFalse(TEXT("The stale first draft cannot overwrite the second actor"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("The conflict is exposed"), Fixture.Actor->LastRebuildError.Contains(TEXT("changed")));
	TestTrue(TEXT("The newer snapshot is retained"), SameSnapshot(PublishedSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The newer storage is retained"), SameStorage(PublishedStorage, Fixture.Data->GetStorage()));
	TestEqual(TEXT("The newer mask is retained"), Fixture.Data->GetShapeSnapshots()[0].SlotTypes[0].LaneSlots[0].AllowedTurns, 3);

	TestTrue(TEXT("A fresh edit can be staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 5));
	if (TestTrue(TEXT("The graph has a lane to change"), !Fixture.Data->GetStorage().Lanes.IsEmpty()))
	{
		Fixture.Data->GetStorageMutable().Lanes[0].Width += 10.0f;
		const FZoneGraphStorage ChangedStorage = Fixture.Data->GetStorage();
		TestFalse(TEXT("A storage-only change also invalidates the draft"), Fixture.Actor->RebuildAndApplyZoneGraph());
		TestTrue(TEXT("The externally changed storage is not overwritten"), SameStorage(ChangedStorage, Fixture.Data->GetStorage()));
		TestTrue(TEXT("The snapshot is not overwritten on conflict"), SameSnapshot(PublishedSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	}
	{
		FZoneGraphBuildSettings& Settings = const_cast<FZoneGraphBuildSettings&>(GetMutableDefault<UZoneGraphSettings>()->GetBuildSettings());
		const FZoneGraphBuildSettings OriginalSettings = Settings;
		ON_SCOPE_EXIT
		{
			Settings = OriginalSettings;
		};
		TestTrue(TEXT("A fresh edit is staged before the settings change"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 9));
		const FZoneGraphStorage BeforeSettingsChange = Fixture.Data->GetStorage();
		Settings.CommonTessellationTolerance += 0.25f;
		TestFalse(TEXT("Changed build settings invalidate the draft"), Fixture.Actor->RebuildAndApplyZoneGraph());
		TestTrue(TEXT("A settings conflict preserves storage"), SameStorage(BeforeSettingsChange, Fixture.Data->GetStorage()));
		TestTrue(TEXT("A settings conflict preserves snapshots"), SameSnapshot(PublishedSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	}
	TestFalse(TEXT("An invalid mask does not create a draft"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 16));
	TestFalse(TEXT("No stale draft remains"), Fixture.Actor->HasPendingZoneGraphEdits());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditProfileDraftTest,
	"TrafficSim.ZGVisualize.EditTransaction.ProfileIsStaged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditProfileDraftTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UZoneGraphSettings* Settings = GetMutableDefault<UZoneGraphSettings>();
	if (!TestNotNull(TEXT("ZoneGraph settings are available"), Settings))
	{
		return false;
	}
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(Settings->GetLaneProfiles());
	FZoneLaneProfile Replacement = Fixture.Profile;
	Replacement.ID = FGuid::NewGuid();
	Replacement.Name = TEXT("RuntimeEditAutomationProfile");
	Replacement.Lanes[0].Width = 425.0f;
	Profiles.Add(Replacement);
	FZoneLaneProfile Wider = Replacement;
	Wider.ID = FGuid::NewGuid();
	Wider.Lanes.Add(Replacement.Lanes[0]);
	Profiles.Add(Wider);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&](const FZoneLaneProfile& Profile) { return Profile.ID == Replacement.ID || Profile.ID == Wider.ID; });
	};

	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	TestTrue(TEXT("A profile replacement is staged"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID));
	TestTrue(TEXT("The profile edit has a pending draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("Active lane indices cannot be used after a profile edit"), Fixture.Actor->SetLaneTurnType(0, FZoneLaneSlotType::LeftTurn));
	TestTrue(TEXT("A slot on the draft profile can be edited"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 1));
	TestTrue(TEXT("Widening the same entry preserves its edited first lane"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Wider.ID));
	TestTrue(TEXT("Narrowing only unedited lanes is allowed"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID));
	TestTrue(TEXT("An unrelated profile can still be changed"), Fixture.Actor->SetEdgeLaneProfile(0, 1, Replacement.ID));
	TestTrue(TEXT("Reselecting a profile preserves an explicitly edited slot"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID));
	TestTrue(TEXT("The active profile and geometry remain unchanged before commit"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The active storage remains unchanged before commit"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("The combined draft rebuilds"), Fixture.Actor->RebuildAndApplyZoneGraph());
	const FZoneShapeSnapshot& Committed = Fixture.Data->GetShapeSnapshots()[0];
	TestTrue(TEXT("The new profile is committed"), Committed.LaneProfiles[0].ID == Replacement.ID);
	TestTrue(TEXT("The unrelated profile is committed"), Committed.LaneProfiles[1].ID == Replacement.ID);
	TestEqual(TEXT("The draft turn is committed with the profile"), Committed.SlotTypes[0].LaneSlots[0].AllowedTurns, 1);
	TestEqual(TEXT("The authored half-width is updated"), Committed.Points[0].TangentLength, Replacement.GetLanesTotalWidth() * 0.5f);
	TestEqual(TEXT("The adjusted half-width is updated"), Committed.AdjustedPoints[0].TangentLength, Replacement.GetLanesTotalWidth() * 0.5f);
	TestTrue(TEXT("A lane edit can be staged after the profile is published"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 5));
	TestTrue(TEXT("The same incoming slot survives profile selection after a lane edit"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID));
	TestTrue(TEXT("The pending lane edit remains committable"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestEqual(TEXT("Profile selection retains the new mask"), Fixture.Data->GetShapeSnapshots()[0].SlotTypes[0].LaneSlots[0].AllowedTurns, 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditConnectedProfileConflictTest,
	"TrafficSim.ZGVisualize.EditTransaction.ConnectedProfilePreservesEditedSlots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditConnectedProfileConflictTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UZoneGraphSettings* Settings = GetMutableDefault<UZoneGraphSettings>();
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(Settings->GetLaneProfiles());
	FZoneLaneProfile Replacement = Fixture.Profile;
	Replacement.ID = FGuid::NewGuid();
	Replacement.Name = TEXT("ConnectedProfileConflictTest");
	Replacement.Lanes[0].Width = 425.0f;
	Profiles.Add(Replacement);
	FZoneLaneProfile OneWay = Replacement;
	OneWay.ID = FGuid::NewGuid();
	OneWay.Lanes.RemoveAll([](const FZoneLaneDesc& Lane) { return Lane.Direction == EZoneLaneDirection::Backward; });
	Profiles.Add(OneWay);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&](const FZoneLaneProfile& Profile) { return Profile.ID == Replacement.ID || Profile.ID == OneWay.ID; });
	};

	const FZoneShapeSnapshot FirstIntersection = Fixture.Data->GetShapeSnapshots()[0];
	const FVector RoadStart = FirstIntersection.AdjustedPoints[0].Position;
	const FVector RoadEnd = RoadStart + FVector(30000.0f, 0.0f, 0.0f);
	FZoneShapeSnapshot Road;
	Road.ShapeType = FZoneShapeType::Spline;
	Road.ZoneIndex = 1;
	Road.Points.Add(FZoneShapePoint(RoadStart));
	Road.Points.Add(FZoneShapePoint(RoadEnd));
	Road.AdjustedPoints = Road.Points;
	Road.LaneProfiles.Add(Fixture.Profile);
	FZoneShapeSnapshot FarIntersection = FirstIntersection;
	FarIntersection.ZoneIndex = 2;
	FarIntersection.Points[2].bReverseLaneProfile = true;
	FarIntersection.AdjustedPoints[2].bReverseLaneProfile = true;
	FarIntersection.Transform.SetTranslation(RoadEnd - FarIntersection.AdjustedPoints[2].Position);
	Fixture.Data->GetShapeSnapshotsMutable().Add(Road);
	Fixture.Data->GetShapeSnapshotsMutable().Add(FarIntersection);
	FZoneGraphStorage Storage;
	Storage.DataHandle = Fixture.Data->GetStorage().DataHandle;
	FString Error;
	if (!TestTrue(TEXT("The connected test graph builds"), FRoadNetworkRebuilder::TryRebuild(Fixture.Data->GetShapeSnapshots(), Storage, Error)))
	{
		AddError(Error);
		return false;
	}
	Fixture.Data->GetStorageMutable() = MoveTemp(Storage);
	Fixture.Actor->RebuildNetwork();
	TestTrue(TEXT("A distant connected entry can explicitly disable all turns"), Fixture.Actor->SetSlotTurnMask(2, 2, 0, 0));
	TestTrue(TEXT("A compatible profile propagates over the distant edit"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID));
	TestFalse(TEXT("A reverse entry losing its edited incoming slot rejects the whole propagation"), Fixture.Actor->SetEdgeLaneProfile(0, 0, OneWay.ID));
	TestTrue(TEXT("An unrelated profile remains editable"), Fixture.Actor->SetEdgeLaneProfile(0, 1, Replacement.ID));
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (TestTrue(TEXT("The near draft remains readable"), Fixture.Actor->GetEditingZoneEdges(0, Edges)))
	{
		const FZGVisualizeEdgeEntry* Near = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		TestTrue(TEXT("The rejected propagation did not partially update the selected endpoint"), Near && Near->CurrentProfileID == Replacement.ID);
	}
	if (TestTrue(TEXT("The distant draft remains readable"), Fixture.Actor->GetEditingZoneEdges(2, Edges)))
	{
		const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Candidate) { return Candidate.EdgeIndex == 2; });
		if (TestNotNull(TEXT("The distant entry is present"), Edge) && TestEqual(TEXT("The distant entry has one slot"), Edge->Slots.Num(), 1))
		{
			TestTrue(TEXT("The distant explicit zero mask survives"), Edge->Slots[0].bConfigured && Edge->Slots[0].AllowedTurns == 0);
			TestTrue(TEXT("The distant profile retains the compatible replacement"), Edge->CurrentProfileID == Replacement.ID);
		}
	}
	TestTrue(TEXT("The combined candidate validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	{
		TConstArrayView<FZoneShapeSnapshot> DraftSnaps = Fixture.Actor->GetActiveOrDraftSnapshots(true);
		TestEqual(TEXT("Draft keeps 3 shapes"), DraftSnaps.Num(), 3);
		if (DraftSnaps.Num() == 3)
		{
			TestFalse(TEXT("Start intersection entry aligns to forward (false)"), DraftSnaps[0].Points[0].bReverseLaneProfile);
			TestTrue(TEXT("Connected road spline starting at origin aligns to reverse (true)"), DraftSnaps[1].bReverseLaneProfile);
			TestTrue(TEXT("Far intersection entry aligns to complementary reverse (true)"), DraftSnaps[2].Points[2].bReverseLaneProfile);
		}
	}
	TestTrue(TEXT("The first active intersection is unchanged"), SameSnapshot(FirstIntersection, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The far active intersection is unchanged"), SameSnapshot(FarIntersection, Fixture.Data->GetShapeSnapshots()[2]));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditPanelRollbackTest,
	"TrafficSim.ZGVisualize.EditTransaction.PanelStagesValidatesAndDiscards",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditPanelRollbackTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	APlayerController* Controller = Fixture.World->SpawnActor<APlayerController>();
	ULocalPlayer* LocalPlayer = NewObject<ULocalPlayer>(GEngine);
	if (!TestNotNull(TEXT("A local controller is created"), Controller)
		|| !TestNotNull(TEXT("A local player is created"), LocalPlayer))
	{
		return false;
	}
	Controller->Player = LocalPlayer;
	LocalPlayer->PlayerController = Controller;
	Fixture.World->AddController(Controller);
	ON_SCOPE_EXIT
	{
		Controller->Player = nullptr;
		LocalPlayer->PlayerController = nullptr;
	};

	TestTrue(TEXT("The first entry can be selected"), Fixture.Actor->SelectEdge(0, 0));
	const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
	if (!TestNotNull(TEXT("The panel property exists"), PanelProperty))
	{
		return false;
	}
	UZGVizEdgeListWidget* Panel = Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Fixture.Actor));
	if (!TestNotNull(TEXT("The panel is created"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> SlateWidget = Panel->TakeWidget();
	TestTrue(TEXT("The panel can be populated"), Fixture.Actor->SelectEdge(0, 0));
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	if (!TestNotNull(TEXT("The panel contains its rows"), Content)
		|| !TestEqual(TEXT("The panel has one row"), Content->GetChildrenCount(), 1))
	{
		return false;
	}
	UZGVizLaneRowWidget* Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (!TestNotNull(TEXT("The row has turn controls"), Row)
		|| !TestEqual(TEXT("The row shows the active mask"), GetDisplayedTurnMask(Row), 15))
	{
		return false;
	}
	UZGVizLaneRowWidget* OriginalRow = Row;
	int32 RequestCount = 0;
	int32 RequestedZone = INDEX_NONE;
	int32 RequestedEdge = INDEX_NONE;
	int32 RequestedSlot = INDEX_NONE;
	int32 RequestedMask = INDEX_NONE;
	const FDelegateHandle RequestHandle = Panel->OnSlotTurnMaskChanged.AddLambda(
		[&](const int32 ZoneIndex, const int32 EdgeIndex, const int32 SlotIndex, const int32 Mask)
		{
			++RequestCount;
			RequestedZone = ZoneIndex;
			RequestedEdge = EdgeIndex;
			RequestedSlot = SlotIndex;
			RequestedMask = Mask;
		});
	ON_SCOPE_EXIT
	{
		Panel->OnSlotTurnMaskChanged.Remove(RequestHandle);
	};
	for (int32 EntryIndex = 1; EntryIndex < 4; ++EntryIndex)
	{
		TestTrue(TEXT("Other entries are staged as disabled"), Fixture.Actor->SetSlotTurnMask(0, EntryIndex, 0, 0));
	}
	TestTrue(TEXT("A first checkbox edit is staged"), SetTurnMaskAsUser(Row, 7));
	TestTrue(TEXT("The same-frame clear action is staged"), SetTurnMaskAsUser(Row, 0));
	TestEqual(TEXT("The panel forwards both edits"), RequestCount, 2);
	TestEqual(TEXT("The request identifies the zone"), RequestedZone, 0);
	TestEqual(TEXT("The request identifies the edge"), RequestedEdge, 0);
	TestEqual(TEXT("The request identifies the slot"), RequestedSlot, 0);
	TestEqual(TEXT("The last request carries the empty mask"), RequestedMask, 0);
	TestEqual(TEXT("The active snapshot is unchanged before the timer"), Fixture.Data->GetShapeSnapshots()[0].SlotTypes[0].LaneSlots[0].AllowedTurns, 15);
	Fixture.World->GetTimerManager().Tick(0.1f);
	TestTrue(TEXT("The panel does not publish on the next tick"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The failed automatic preview reports a result"), Fixture.Actor->LastDraftValidation.bHasResult);
	TestFalse(TEXT("The zero-lane automatic preview fails safely"), Fixture.Actor->LastDraftValidation.bSucceeded);
	TestNull(TEXT("A failed automatic preview is not shown"), FindCandidatePreview(Fixture.Actor));
	TestFalse(TEXT("The coalesced zero-lane draft fails validation"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("The validation exposes the reason"), Fixture.Actor->LastDraftValidation.Error.Contains(TEXT("no lanes")));
	TestTrue(TEXT("Validation preserves the draft for correction"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestEqual(TEXT("The active mask is preserved"), Fixture.Data->GetShapeSnapshots()[0].SlotTypes[0].LaneSlots[0].AllowedTurns, 15);

	Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (TestNotNull(TEXT("The panel shows the staged row"), Row))
	{
		TestTrue(TEXT("An unchanged entry keeps its existing row"), Row == OriginalRow);
		TestEqual(TEXT("The controls display the staged mask"), GetDisplayedTurnMask(Row), 0);
		TestEqual(TEXT("Refreshing the row does not emit another request"), RequestCount, 2);
	}
	TestTrue(TEXT("The draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	Fixture.Actor->SelectEdge(0, 0);
	Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (TestNotNull(TEXT("The panel restores the row"), Row))
	{
		TestEqual(TEXT("The controls return to the committed mask"), GetDisplayedTurnMask(Row), 15);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditPanelMixedEditTest,
	"TrafficSim.ZGVisualize.EditTransaction.PanelPreservesSlotOnCompatibleProfileChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditPanelMixedEditTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UZoneGraphSettings* Settings = GetMutableDefault<UZoneGraphSettings>();
	if (!TestNotNull(TEXT("ZoneGraph settings are available"), Settings))
	{
		return false;
	}
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(Settings->GetLaneProfiles());
	FZoneLaneProfile OriginalProfile = Fixture.Profile;
	OriginalProfile.Name = TEXT("RuntimeEditOriginalProfile");
	const int32 OriginalProfileIndex = Profiles.Add(OriginalProfile);
	FZoneLaneProfile Replacement = Fixture.Profile;
	Replacement.ID = FGuid::NewGuid();
	Replacement.Name = TEXT("RuntimeEditReplacementProfile");
	Replacement.Lanes[0].Width = 425.0f;
	const int32 ReplacementProfileIndex = Profiles.Add(Replacement);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&OriginalProfile, &Replacement](const FZoneLaneProfile& Profile)
		{
			return Profile.ID == OriginalProfile.ID || Profile.ID == Replacement.ID;
		});
	};

	APlayerController* Controller = Fixture.World->SpawnActor<APlayerController>();
	ULocalPlayer* LocalPlayer = NewObject<ULocalPlayer>(GEngine);
	if (!TestNotNull(TEXT("A local controller is created"), Controller)
		|| !TestNotNull(TEXT("A local player is created"), LocalPlayer))
	{
		return false;
	}
	Controller->Player = LocalPlayer;
	LocalPlayer->PlayerController = Controller;
	Fixture.World->AddController(Controller);
	ON_SCOPE_EXIT
	{
		Controller->Player = nullptr;
		LocalPlayer->PlayerController = nullptr;
	};

	if (!TestTrue(TEXT("The first entry can be selected"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
	if (!TestNotNull(TEXT("The panel property exists"), PanelProperty))
	{
		return false;
	}
	UZGVizEdgeListWidget* Panel = Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Fixture.Actor));
	if (!TestNotNull(TEXT("The panel is created"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> SlateWidget = Panel->TakeWidget();
	Panel->bFilterProfilesByCurrentWidth = false;
	if (!TestTrue(TEXT("The panel can be populated"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	UComboBoxString* ProfileCombo = Cast<UComboBoxString>(Panel->GetWidgetFromName(TEXT("ProfileCombo")));
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	if (!TestNotNull(TEXT("The profile selector exists"), ProfileCombo)
		|| !TestNotNull(TEXT("The panel contains its rows"), Content)
		|| !TestEqual(TEXT("The panel has one row"), Content->GetChildrenCount(), 1)
		|| !TestEqual(TEXT("The original profile is selected"), ProfileCombo->GetSelectedIndex(), OriginalProfileIndex))
	{
		return false;
	}
	TestTrue(TEXT("The original profile option shows its width"), ProfileCombo->GetOptionAtIndex(OriginalProfileIndex).Contains(TEXT("7.00 m")));
	TestTrue(TEXT("The replacement profile option shows its width"), ProfileCombo->GetOptionAtIndex(ReplacementProfileIndex).Contains(TEXT("7.75 m")));
	UZGVizLaneRowWidget* Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (!TestNotNull(TEXT("The row has turn controls"), Row)
		|| !TestEqual(TEXT("The controls show the active mask"), GetDisplayedTurnMask(Row), 15))
	{
		return false;
	}

	int32 ProfileRequestCount = 0;
	FGuid RequestedProfileID;
	const FDelegateHandle ProfileRequestHandle = Panel->OnProfileChanged.AddLambda(
		[&ProfileRequestCount, &RequestedProfileID](const int32 ZoneIndex, const int32 EdgeIndex, const FGuid ProfileID)
		{
			++ProfileRequestCount;
			RequestedProfileID = ProfileID;
		});
	ON_SCOPE_EXIT
	{
		Panel->OnProfileChanged.Remove(ProfileRequestHandle);
	};

	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	TestTrue(TEXT("The individual direction changes can be sent"), SetTurnMaskAsUser(Row, 1));
	TestTrue(TEXT("The lane change is staged"), Fixture.Actor->HasPendingZoneGraphEdits());
	ProfileCombo->SetSelectedIndex(ReplacementProfileIndex);
	TestEqual(TEXT("The panel emits the profile request"), ProfileRequestCount, 1);
	TestTrue(TEXT("The request contains the replacement profile"), RequestedProfileID == Replacement.ID);
	TestEqual(TEXT("The selector initially reflects the user's choice"), ProfileCombo->GetSelectedIndex(), ReplacementProfileIndex);
	TestTrue(TEXT("The active snapshot remains unchanged until the timer"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	Fixture.World->GetTimerManager().Tick(0.1f);
	TestTrue(TEXT("The pending lane edit remains staged"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestEqual(TEXT("The active lane change is not published"), Fixture.Data->GetShapeSnapshots()[0].SlotTypes[0].LaneSlots[0].AllowedTurns, 15);
	TestTrue(TEXT("The new profile is not published"), Fixture.Data->GetShapeSnapshots()[0].LaneProfiles[0].ID == OriginalProfile.ID);
	TestEqual(TEXT("The profile selector retains the compatible choice"), ProfileCombo->GetSelectedIndex(), ReplacementProfileIndex);
	TestEqual(TEXT("Refreshing the selector emits no additional request"), ProfileRequestCount, 1);
	Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (TestNotNull(TEXT("The turn controls are refreshed"), Row))
	{
		TestEqual(TEXT("The staged turn is still shown"), GetDisplayedTurnMask(Row), 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphPanelAutomaticPreviewTest,
	"TrafficSim.ZGVisualize.EditTransaction.PanelAutomaticPreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphPanelAutomaticPreviewTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)
		|| !TestTrue(TEXT("An edge is selected without the toolbar"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	UZGVizEdgeListWidget* Panel = FindEdgePanel(Fixture.Actor);
	if (!TestNotNull(TEXT("The edge panel exists"), Panel)) return false;
	const TSharedRef<SWidget> PanelSlate = Panel->TakeWidget();
	Fixture.Actor->SelectEdge(0, 0);
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	UZGVizLaneRowWidget* Row = Content != nullptr ? Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0)) : nullptr;
	if (!TestNotNull(TEXT("The lane row exists"), Row)) return false;
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	ULineBatchComponent* ActiveLines = FindNetworkLines(Fixture.Actor);
	if (!TestNotNull(TEXT("The active network has a line component"), ActiveLines)) return false;
	TestTrue(TEXT("Two directions can be changed in the same frame"), SetTurnMaskAsUser(Row, 12));
	TestFalse(TEXT("Preview is deferred until the next tick"), Fixture.Actor->LastDraftValidation.bHasResult);
	Fixture.World->GetTimerManager().Tick(0.1f);
	TestTrue(TEXT("The candidate is rebuilt automatically"), Fixture.Actor->LastDraftValidation.bSucceeded);
	TestTrue(TEXT("The candidate is drawn"), Fixture.Actor->LastDraftValidation.bPreviewDrawn);
	TestNotNull(TEXT("The candidate has separate lines"), FindCandidatePreview(Fixture.Actor));
	TestFalse(TEXT("The active lines are hidden"), ActiveLines->IsVisible());
	TestTrue(TEXT("The candidate differs in lane count"), Fixture.Actor->LastDraftValidation.LaneCount != OriginalStorage.Lanes.Num());
	TestTrue(TEXT("Automatic preview preserves active storage"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("Automatic preview preserves active snapshots"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("Discard succeeds"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestNull(TEXT("Discard removes the preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("Discard restores active lines"), ActiveLines->IsVisible());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorUITest,
	"TrafficSim.ZGVisualize.RoadEditor.DraftControlsAndPublicationGuard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorUITest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World))
	{
		return false;
	}
	const bool bOriginalCursor = Player.Controller->bShowMouseCursor;
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	if (!TestTrue(TEXT("The road editor opens"), Fixture.Actor->OpenRoadEditor()))
	{
		return false;
	}
	UZGVizOverlayWidget* Editor = FindRoadEditor(Fixture.Actor);
	if (!TestNotNull(TEXT("The editor widget is created"), Editor))
	{
		return false;
	}
	const TSharedRef<SWidget> EditorSlate = Editor->TakeWidget();
	UButton* ValidateButton = Cast<UButton>(Editor->GetWidgetFromName(TEXT("ValidateButton")));
	UButton* DiscardButton = Cast<UButton>(Editor->GetWidgetFromName(TEXT("DiscardButton")));
	UButton* PublishButton = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PublishButton")));
	UButton* StartButton = Cast<UButton>(Editor->GetWidgetFromName(TEXT("StartButton")));
	UTextBlock* Status = Cast<UTextBlock>(Editor->GetWidgetFromName(TEXT("StatusText")));
	if (!TestNotNull(TEXT("The editor has a validate button"), ValidateButton)
		|| !TestNotNull(TEXT("The editor has a discard button"), DiscardButton)
		|| !TestNotNull(TEXT("The editor has a publish placeholder"), PublishButton)
		|| !TestNotNull(TEXT("The editor has a start placeholder"), StartButton)
		|| !TestNotNull(TEXT("The editor has status text"), Status))
	{
		return false;
	}
	TestFalse(TEXT("Publication is not enabled"), PublishButton->GetIsEnabled());
	TestFalse(TEXT("Simulation is not enabled"), StartButton->GetIsEnabled());
	TestFalse(TEXT("Discard is disabled before editing"), DiscardButton->GetIsEnabled());
	TestTrue(TEXT("The editor exposes the cursor"), Player.Controller->bShowMouseCursor);

	if (!TestTrue(TEXT("An edge can be selected"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	UZGVizEdgeListWidget* Panel = FindEdgePanel(Fixture.Actor);
	if (!TestNotNull(TEXT("The edge panel exists"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> PanelSlate = Panel->TakeWidget();
	Fixture.Actor->SelectEdge(0, 0);
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	UZGVizLaneRowWidget* Row = Content != nullptr ? Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0)) : nullptr;
	if (!TestNotNull(TEXT("The lane row exists"), Row)
		|| !TestEqual(TEXT("The lane controls show the active mask"), GetDisplayedTurnMask(Row), 15))
	{
		return false;
	}
	TInlineComponentArray<UWidgetComponent*> WidgetComponents(Fixture.Actor);
	UWidgetComponent* LaneNumber = nullptr;
	for (UWidgetComponent* Component : WidgetComponents)
	{
		if (Component->ComponentHasTag(TEXT("ZGVizLaneNumber")))
		{
			LaneNumber = Component;
			break;
		}
	}
	if (TestNotNull(TEXT("Selecting the edge displays a lane number"), LaneNumber))
	{
		UZGVizClickableWidget* Label = Cast<UZGVizClickableWidget>(LaneNumber->GetUserWidgetObject());
		if (TestNotNull(TEXT("The lane number has a widget"), Label))
		{
			const TSharedRef<SWidget> LabelSlate = Label->TakeWidget();
			const UTextBlock* Text = Cast<UTextBlock>(Label->GetWidgetFromName(TEXT("LabelText")));
			if (TestNotNull(TEXT("The lane number has text"), Text))
			{
				TestEqual(TEXT("The displayed number matches the panel"), Text->GetText().ToString(), FString(TEXT("1")));
			}
			TestEqual(TEXT("The lane number does not intercept clicks"), Label->GetVisibility(), ESlateVisibility::HitTestInvisible);
		}
		const FZoneShapePoint& Point = OriginalSnapshot.AdjustedPoints.Num() == OriginalSnapshot.Points.Num()
			? OriginalSnapshot.AdjustedPoints[0] : OriginalSnapshot.Points[0];
		const FVector ExpectedPosition = OriginalSnapshot.Transform.TransformPosition(FMath::Lerp(
			Point.GetLaneProfileRight(), Point.GetLaneProfileLeft(), 0.25f)) + FVector(0.0, 0.0, Fixture.Actor->DrawSettings.WorldZOffset);
		TestTrue(TEXT("The lane number is at the physical lane center"), LaneNumber->GetComponentLocation().Equals(ExpectedPosition, 0.1f));
	}
	UZGVizLaneRowWidget* OriginalRow = Row;
	TestTrue(TEXT("The UI can uncheck one direction"), SetTurnMaskAsUser(Row, 13));
	TestTrue(TEXT("A UI edit enables discard"), DiscardButton->GetIsEnabled());
	TestTrue(TEXT("The UI edit remains staged"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The active snapshot remains unchanged"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The active storage remains unchanged"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	Fixture.Actor->SelectEdge(0, 0);
	Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (TestNotNull(TEXT("The row survives refresh"), Row))
	{
		TestTrue(TEXT("A same-entry refresh keeps the controls and focus target"), Row == OriginalRow);
		TestEqual(TEXT("The controls show the draft mask"), GetDisplayedTurnMask(Row), 13);
		TestTrue(TEXT("Another direction can be changed after refresh"), SetTurnMaskAsUser(Row, 9));
		Fixture.Actor->SelectEdge(0, 0);
		Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
		TestTrue(TEXT("The row still survives the second refresh"), Row == OriginalRow);
		TestEqual(TEXT("The second edit preserves the other directions"), GetDisplayedTurnMask(Row), 9);
		TestTrue(TEXT("The direction can be restored"), SetTurnMaskAsUser(Row, 13));
		Fixture.Actor->SelectEdge(0, 0);
	}
	TArray<FZGVisualizeEdgeEntry> ActiveEdges;
	TArray<FZGVisualizeEdgeEntry> DraftEdges;
	if (TestTrue(TEXT("The active edges are readable"), Fixture.Actor->GetZoneEdges(0, ActiveEdges))
		&& TestTrue(TEXT("The draft edges are readable"), Fixture.Actor->GetEditingZoneEdges(0, DraftEdges)))
	{
		const FZGVisualizeEdgeEntry* ActiveEdge = ActiveEdges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		const FZGVisualizeEdgeEntry* DraftEdge = DraftEdges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		if (TestNotNull(TEXT("The active edge exists"), ActiveEdge) && TestNotNull(TEXT("The draft edge exists"), DraftEdge)
			&& TestEqual(TEXT("The active edge has one slot"), ActiveEdge->Slots.Num(), 1)
			&& TestEqual(TEXT("The draft edge has one slot"), DraftEdge->Slots.Num(), 1))
		{
			TestEqual(TEXT("The public active view remains committed"), ActiveEdge->Slots[0].AllowedTurns, 15);
			TestEqual(TEXT("The editor view includes the draft"), DraftEdge->Slots[0].AllowedTurns, 13);
		}
	}
	ValidateButton->OnClicked.Broadcast();
	TestTrue(TEXT("Validation records a result"), Fixture.Actor->LastDraftValidation.bHasResult);
	TestTrue(TEXT("The candidate passes structural validation"), Fixture.Actor->LastDraftValidation.bSucceeded);
	TestTrue(TEXT("Validation draws a separate candidate preview"), Fixture.Actor->LastDraftValidation.bPreviewDrawn);
	TestTrue(TEXT("Validation displays the unpublished status"), Status->GetText().ToString().Contains(TEXT("尚未发布")));
	TestTrue(TEXT("Validation does not modify storage"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestFalse(TEXT("The low-level publisher is blocked while the editor is open"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("The blocked publication preserves the draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The blocked publication preserves storage"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("Visualization can close without discarding the draft"), Fixture.Actor->SetVisualizationEnabled(false));
	TestFalse(TEXT("The editor is closed"), Fixture.Actor->IsRoadEditorOpen());
	TestNull(TEXT("Closing removes the candidate preview"), FindCandidatePreview(Fixture.Actor));
	TestEqual(TEXT("Closing restores the original cursor visibility"), Player.Controller->bShowMouseCursor, bOriginalCursor);
	TestTrue(TEXT("The draft survives closing the editor"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("The draft remains protected after the editor closes"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("Closing and the blocked publication preserve storage"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	if (!TestTrue(TEXT("The editor can reopen the draft"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("The draft edge can be selected again"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	Editor = FindRoadEditor(Fixture.Actor);
	Panel = FindEdgePanel(Fixture.Actor);
	if (!TestNotNull(TEXT("The reopened editor exists"), Editor) || !TestNotNull(TEXT("The reopened panel exists"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> ReopenedEditorSlate = Editor->TakeWidget();
	const TSharedRef<SWidget> ReopenedPanelSlate = Panel->TakeWidget();
	Fixture.Actor->SelectEdge(0, 0);
	DiscardButton = Cast<UButton>(Editor->GetWidgetFromName(TEXT("DiscardButton")));
	Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	Row = Content != nullptr ? Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0)) : nullptr;
	if (!TestNotNull(TEXT("The reopened discard button exists"), DiscardButton)
		|| !TestNotNull(TEXT("The reopened draft row exists"), Row))
	{
		return false;
	}
	TestEqual(TEXT("The reopened controls still display the draft"), GetDisplayedTurnMask(Row), 13);

	DiscardButton->OnClicked.Broadcast();
	TestFalse(TEXT("Discard clears the draft immediately"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("Discard clears the validation result"), Fixture.Actor->LastDraftValidation.bHasResult);
	Fixture.World->GetTimerManager().Tick(0.1f);
	Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (TestNotNull(TEXT("The row is restored after discard"), Row))
	{
		TestEqual(TEXT("The controls show the active mask again"), GetDisplayedTurnMask(Row), 15);
	}
	Fixture.Actor->HideIntersectionMarkers();
	TInlineComponentArray<UWidgetComponent*> RemainingComponents(Fixture.Actor);
	for (UWidgetComponent* Component : RemainingComponents)
	{
		TestFalse(TEXT("Closing the panel removes lane number markers"), Component->ComponentHasTag(TEXT("ZGVizLaneNumber")));
	}
	TestTrue(TEXT("Hiding markers keeps the editor cursor visible"), Player.Controller->bShowMouseCursor);
	TestTrue(TEXT("A clean editor closes"), Fixture.Actor->CloseRoadEditor());
	TestEqual(TEXT("Closing restores the original cursor visibility"), Player.Controller->bShowMouseCursor, bOriginalCursor);
	TestTrue(TEXT("Discard leaves the active snapshot unchanged"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorTrafficControlsTest,
	"TrafficSim.ZGVisualize.RoadEditor.TrafficControlsAndPublicationGuard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorTrafficControlsTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)) return false;
	UTrafficSimSubsystem* Traffic = Fixture.World->GetSubsystem<UTrafficSimSubsystem>();
	URoadTrafficEditSubsystem* Control = Fixture.World->GetSubsystem<URoadTrafficEditSubsystem>();
	UMassSimulationSubsystem* Simulation = Fixture.World->GetSubsystem<UMassSimulationSubsystem>();
	if (!TestNotNull(TEXT("TrafficSim is available"), Traffic)
		|| !TestNotNull(TEXT("The traffic coordinator is available"), Control)
		|| !TestNotNull(TEXT("Mass simulation is available"), Simulation)) return false;
	Traffic->InitOnPostLoadMap(UWorld::FActorsInitializedParams(Fixture.World, false));
	if (!TestTrue(TEXT("The editor opens"), Fixture.Actor->OpenRoadEditor())) return false;
	UZGVizOverlayWidget* Editor = FindRoadEditor(Fixture.Actor);
	if (!TestNotNull(TEXT("The editor widget exists"), Editor)) return false;
	const TSharedRef<SWidget> EditorSlate = Editor->TakeWidget();
	UButton* Prepare = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PrepareTrafficButton")));
	UButton* Publish = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PublishButton")));
	UButton* Start = Cast<UButton>(Editor->GetWidgetFromName(TEXT("StartButton")));
	UTextBlock* TrafficStatus = Cast<UTextBlock>(Editor->GetWidgetFromName(TEXT("TrafficStatusText")));
	UTextBlock* Feedback = Cast<UTextBlock>(Editor->GetWidgetFromName(TEXT("FeedbackText")));
	if (!TestNotNull(TEXT("The prepare button exists"), Prepare)
		|| !TestNotNull(TEXT("The publish button exists"), Publish)
		|| !TestNotNull(TEXT("The start button exists"), Start)
		|| !TestNotNull(TEXT("The traffic status exists"), TrafficStatus)
		|| !TestNotNull(TEXT("The feedback text exists"), Feedback)) return false;
	TestTrue(TEXT("Traffic preparation starts enabled"), Prepare->GetIsEnabled());
	Prepare->OnClicked.Broadcast();
	TestTrue(TEXT("The button requests traffic preparation"), Control->Phase == ERoadTrafficEditPhase::Preparing);
	TestFalse(TEXT("The button is disabled while preparing"), Prepare->GetIsEnabled());
	TestTrue(TEXT("The toolbar reports that cleanup is pending"), TrafficStatus->GetText().ToString().Contains(TEXT("等待")));
	Simulation->GetOnProcessingPhaseFinished(EMassProcessingPhase::FrameEnd).Broadcast(0.016f);
	TestTrue(TEXT("Frame-end cleanup updates the phase"), Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	TestTrue(TEXT("The toolbar reports the completed cleanup"), TrafficStatus->GetText().ToString().Contains(TEXT("已清理")));
	TestTrue(TEXT("The feedback no longer says cleanup is pending"), Feedback->GetText().ToString().Contains(TEXT("已清理")));
	TestFalse(TEXT("Publication requires a draft"), Publish->GetIsEnabled());
	TestTrue(TEXT("Stage a closure at the first entrance"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 0));
	TestTrue(TEXT("Publish enables after cleanup and edit"), Publish->GetIsEnabled());
	UTrafficLightSubsystem* Lights = Fixture.World->GetSubsystem<UTrafficLightSubsystem>();
	if (!TestNotNull(TEXT("Signal bindings can be checked"), Lights)) return false;
	const FZoneGraphStorage BeforeApply = Fixture.Data->GetStorage();
	Lights->CrossPhaseLaneInfor.Add(TEXT("BoundPhase"), FPhaseLanes());
	Publish->OnClicked.Broadcast();
	TestTrue(TEXT("A signal-bound graph retains its draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("Rejected apply leaves the graph intact"), SameStorage(BeforeApply, Fixture.Data->GetStorage()));
	Lights->CrossPhaseLaneInfor.Remove(TEXT("BoundPhase"));
	Publish->OnClicked.Broadcast();
	TestFalse(TEXT("The applied draft is consumed"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("The active graph removes the closed connection"), Fixture.Data->GetStorage().Lanes.ContainsByPredicate(
		[](const FZoneLaneData& Lane) { return Lane.ZoneIndex == 0 && Lane.StartEntryId == 0 && Lane.SourceSlotIndex == 0; }));
	TestEqual(TEXT("Traffic occupancy uses the new graph"), Traffic->LaneToEntitiesMap.Num(), Fixture.Data->GetStorage().Lanes.Num());
	TestFalse(TEXT("Starting traffic remains disabled"), Start->GetIsEnabled());
	TestTrue(TEXT("The editor can close"), Fixture.Actor->CloseRoadEditor());
	TestFalse(TEXT("The old publisher is still blocked after closing"), Fixture.Actor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("The remaining guard reports active traffic control"), Fixture.Actor->LastRebuildError.Contains(TEXT("Traffic control")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorProfileTest,
	"TrafficSim.ZGVisualize.RoadEditor.ProfileDraftAndMixedEdits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorProfileTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World))
	{
		return false;
	}
	UZoneGraphSettings* Settings = GetMutableDefault<UZoneGraphSettings>();
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(Settings->GetLaneProfiles());
	FZoneLaneProfile Original = Fixture.Profile;
	Original.Name = TEXT("RoadEditorOriginalProfile");
	const int32 OriginalIndex = Profiles.Add(Original);
	FZoneLaneProfile Replacement = Original;
	Replacement.ID = FGuid::NewGuid();
	Replacement.Name = TEXT("RoadEditorTwoIncomingLanes");
	const FZoneLaneDesc AdditionalLane = Replacement.Lanes[0];
	Replacement.Lanes.Add(AdditionalLane);
	const int32 ReplacementIndex = Profiles.Add(Replacement);
	FZoneLaneProfile Alternate = Replacement;
	Alternate.ID = FGuid::NewGuid();
	Alternate.Name = TEXT("RoadEditorTwoWiderIncomingLanes");
	Alternate.Lanes[0].Width += 50.0f;
	const int32 AlternateIndex = Profiles.Add(Alternate);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&](const FZoneLaneProfile& Profile)
		{
			return Profile.ID == Original.ID || Profile.ID == Replacement.ID || Profile.ID == Alternate.ID;
		});
	};
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	if (!TestTrue(TEXT("The editor opens"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("An edge can be selected"), Fixture.Actor->SelectEdge(0, 0)))
	{
		return false;
	}
	UZGVizOverlayWidget* Editor = FindRoadEditor(Fixture.Actor);
	UZGVizEdgeListWidget* Panel = FindEdgePanel(Fixture.Actor);
	if (!TestNotNull(TEXT("The editor exists"), Editor) || !TestNotNull(TEXT("The edge panel exists"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> EditorSlate = Editor->TakeWidget();
	const TSharedRef<SWidget> PanelSlate = Panel->TakeWidget();
	Panel->bFilterProfilesByCurrentWidth = false;
	Fixture.Actor->SelectEdge(0, 0);
	UComboBoxString* ProfileCombo = Cast<UComboBoxString>(Panel->GetWidgetFromName(TEXT("ProfileCombo")));
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	UTextBlock* Feedback = Cast<UTextBlock>(Editor->GetWidgetFromName(TEXT("FeedbackText")));
	if (!TestNotNull(TEXT("The profile selector exists"), ProfileCombo)
		|| !TestNotNull(TEXT("The lane rows exist"), Content)
		|| !TestNotNull(TEXT("The feedback text exists"), Feedback)
		|| !TestEqual(TEXT("The original panel has one lane"), Content->GetChildrenCount(), 1))
	{
		return false;
	}
	UZGVizLaneRowWidget* PreviousRow = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (!TestNotNull(TEXT("The original lane row exists"), PreviousRow)
		|| !TestEqual(TEXT("The original lane controls show the mask"), GetDisplayedTurnMask(PreviousRow), 15))
	{
		return false;
	}
	const auto GetDraftMask = [&Fixture](const int32 SlotIndex) -> int32
	{
		TArray<FZGVisualizeEdgeEntry> Edges;
		if (Fixture.Actor->GetEditingZoneEdges(0, Edges))
		{
			const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Candidate) { return Candidate.EdgeIndex == 0; });
			if (Edge != nullptr)
			{
				const FZGVisualizeSlotEntry* Slot = Edge->Slots.FindByPredicate([SlotIndex](const FZGVisualizeSlotEntry& Candidate) { return Candidate.SlotIndex == SlotIndex; });
				if (Slot != nullptr)
				{
					return Slot->AllowedTurns;
				}
			}
		}
		return INDEX_NONE;
	};
	ProfileCombo->SetSelectedIndex(ReplacementIndex);
	TestTrue(TEXT("A stale same-frame row can receive input"), SetTurnMaskAsUser(PreviousRow, 2));
	TestTrue(TEXT("A stale same-frame row reports that the panel is refreshing"), Feedback->GetText().ToString().Contains(TEXT("刷新")));
	TestEqual(TEXT("The stale same-frame row cannot change a draft slot"), GetDraftMask(0), 15);
	TArray<FZGVisualizeEdgeEntry> PendingEdges;
	if (TestTrue(TEXT("The pending profile exposes its draft edges"), Fixture.Actor->GetEditingZoneEdges(0, PendingEdges)))
	{
		const FZGVisualizeEdgeEntry* PendingEdge = PendingEdges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		if (TestNotNull(TEXT("The pending profile retains its edge"), PendingEdge))
		{
			for (const FZGVisualizeSlotEntry& Slot : PendingEdge->Slots)
			{
				TestEqual(TEXT("Unvalidated profile slots do not reuse old counts"), Slot.LaneCount, INDEX_NONE);
				TestEqual(TEXT("Unvalidated profile slots do not reuse old connections"), Slot.ConnectedTurns, 0);
				TestFalse(TEXT("Unvalidated profile slots are not marked as candidate counts"), Slot.bCandidateLaneCount);
			}
		}
	}
	Fixture.World->GetTimerManager().Tick(0.1f);
	TestTrue(TEXT("The removed row can still receive a simulated input"), SetTurnMaskAsUser(PreviousRow, 3));
	TestEqual(TEXT("A removed row cannot change a draft slot"), GetDraftMask(0), 15);
	TestTrue(TEXT("The profile remains a draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The active snapshot is untouched"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TArray<FZoneShapeSnapshot> ExpectedSnapshots{OriginalSnapshot};
	FZoneGraphStorage ExpectedCandidate;
	ExpectedCandidate.DataHandle = Fixture.Data->GetStorage().DataHandle;
	FString ExpectedError;
	if (!TestTrue(TEXT("The expected profile is staged independently"), ExpectedSnapshots[0].SetLaneProfileForEntry(0, Replacement))
		|| !TestTrue(TEXT("The expected profile candidate builds"), FRoadNetworkRebuilder::TryRebuild(ExpectedSnapshots, ExpectedCandidate, ExpectedError)))
	{
		AddError(ExpectedError);
		return false;
	}
	TMap<int32, int32> ExpectedCounts;
	for (const FZoneLaneData& Lane : ExpectedCandidate.Lanes)
	{
		if (Lane.ZoneIndex == 0 && Lane.StartEntryId == 0) ++ExpectedCounts.FindOrAdd(Lane.SourceSlotIndex);
	}
	TArray<FZGVisualizeEdgeEntry> ActiveEdges;
	TArray<FZGVisualizeEdgeEntry> DraftEdges;
	int32 AutomaticTurns = INDEX_NONE;
	if (TestTrue(TEXT("The active edges are readable"), Fixture.Actor->GetZoneEdges(0, ActiveEdges))
		&& TestTrue(TEXT("The draft edges are readable"), Fixture.Actor->GetEditingZoneEdges(0, DraftEdges)))
	{
		const FZGVisualizeEdgeEntry* ActiveEdge = ActiveEdges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		const FZGVisualizeEdgeEntry* DraftEdge = DraftEdges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		if (TestNotNull(TEXT("The active edge exists"), ActiveEdge) && TestNotNull(TEXT("The draft edge exists"), DraftEdge))
		{
			TestEqual(TEXT("The active profile retains one incoming lane"), ActiveEdge->Slots.Num(), 1);
			if (TestEqual(TEXT("The draft profile shows two incoming lanes"), DraftEdge->Slots.Num(), 2))
			{
				for (const FZGVisualizeSlotEntry& Slot : DraftEdge->Slots)
				{
					TestTrue(TEXT("Validated profile slots show candidate counts"), Slot.bCandidateLaneCount);
					TestEqual(TEXT("Each profile slot uses its rebuilt candidate count"), Slot.LaneCount, ExpectedCounts.FindRef(Slot.SlotIndex));
					if (Slot.SlotIndex == 1)
					{
						TestFalse(TEXT("The new slot has not been configured by opening the panel"), Slot.bConfigured);
						TestTrue(TEXT("The new slot has candidate paths to show"), Slot.LaneCount > 0);
						TestTrue(TEXT("The new slot has candidate directions to show"), Slot.ConnectedTurns != 0);
						AutomaticTurns = Slot.ConnectedTurns;
					}
				}
			}
		}
	}
	if (!TestEqual(TEXT("The panel reflects the draft lane count"), Content->GetChildrenCount(), 2))
	{
		return false;
	}
	UZGVizLaneRowWidget* Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	UTextBlock* Label = Row != nullptr ? Cast<UTextBlock>(Row->GetWidgetFromName(TEXT("LaneLabel"))) : nullptr;
	if (!TestNotNull(TEXT("The draft lane has a label"), Label)
		|| !TestNotNull(TEXT("The draft lane has turn controls"), Row)
		|| !TestEqual(TEXT("The new leftmost lane is shown first"), Row->GetSlotIndex(), 1)
		|| !TestEqual(TEXT("The new automatic lane shows the candidate connections"), GetDisplayedTurnMask(Row), AutomaticTurns))
	{
		return false;
	}
	TestTrue(TEXT("The draft label reports its rebuilt candidate paths"), Label->GetText().ToString().Contains(
		FString::Printf(TEXT("候选 %d 条路径"), ExpectedCounts.FindRef(Row->GetSlotIndex()))));
	TestTrue(TEXT("The new draft lane also reports its missing constraint"), Label->GetText().ToString().Contains(TEXT("未配置约束")));
	const int32 NewMask = AutomaticTurns == 2 ? 6 : 2;
	TestTrue(TEXT("The new lane can select a turn mask"), SetTurnMaskAsUser(Row, NewMask));
	TestEqual(TEXT("The new draft lane accepts its turn mask"), GetDraftMask(1), NewMask);
	TestTrue(TEXT("A later edit to a lower slot does not unprotect the higher slot"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 0));
	ProfileCombo->SetSelectedIndex(OriginalIndex);
	TestTrue(TEXT("A conflicting profile change identifies the removed lane"), Feedback->GetText().ToString().Contains(TEXT("路口 0 边 0 的 1 号车道")));
	Fixture.Actor->SelectEdge(0, 0);
	TestEqual(TEXT("An explicit panel refresh restores the draft profile"), ProfileCombo->GetSelectedIndex(), ReplacementIndex);
	TestEqual(TEXT("The edited lane survives the rejected profile change"), GetDraftMask(1), NewMask);
	TestTrue(TEXT("The combined candidate builds"), Fixture.Actor->ValidateZoneGraphEditDraft());
	const auto* Title = Cast<UTextBlock>(Panel->GetWidgetFromName(TEXT("TitleText")));
	TestTrue(TEXT("Refreshing the valid draft does not hide the rejection reason"), Title && Title->GetText().ToString().Contains(TEXT("2 号车道已编辑")));
	ProfileCombo->SetSelectedIndex(AlternateIndex);
	Fixture.Actor->SelectEdge(0, 0);
	TestEqual(TEXT("A compatible retry succeeds without discarding the draft"), ProfileCombo->GetSelectedIndex(), AlternateIndex);
	TestTrue(TEXT("The toolbar replaces the obsolete rejection on success"), Feedback->GetText().ToString().Contains(TEXT("车道预设已暂存")));
	TestEqual(TEXT("The retry retains the surviving explicit zero"), GetDraftMask(0), 0);
	TestEqual(TEXT("The retry retains the second lane edit"), GetDraftMask(1), NewMask);
	TestTrue(TEXT("Validation leaves the active snapshot unchanged"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	Fixture.Actor->DiscardZoneGraphEditDraft();
	Fixture.Actor->CloseRoadEditor();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorDataSetTest,
	"TrafficSim.ZGVisualize.RoadEditor.DataSetChangesAreRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorDataSetTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)
		|| !TestTrue(TEXT("The editor opens for one data set"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("A draft is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13)))
	{
		return false;
	}
	AZoneGraphData* OtherData = Fixture.World->SpawnActor<AZoneGraphData>();
	if (!TestNotNull(TEXT("A second data set can be created"), OtherData))
	{
		return false;
	}
	TestFalse(TEXT("A data set change prevents further edits"), Fixture.Actor->SetSlotTurnMask(0, 1, 0, 1));
	TestFalse(TEXT("A data set change prevents validation"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("Validation explains the data set conflict"), Fixture.Actor->LastDraftValidation.Error.Contains(TEXT("data set")));
	TestTrue(TEXT("The draft survives the data set conflict"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The conflicted draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestTrue(TEXT("The editor can then close"), Fixture.Actor->CloseRoadEditor());
	TestFalse(TEXT("The editor refuses to reopen with two data sets"), Fixture.Actor->OpenRoadEditor());
	TestTrue(TEXT("The open failure explains the restriction"), Fixture.Actor->LastRoadEditorError.Contains(TEXT("一个")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorDestroyedDataTest,
	"TrafficSim.ZGVisualize.RoadEditor.DestroyedDataRetainsDraftSafely",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorDestroyedDataTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)
		|| !TestTrue(TEXT("The editor opens"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("A draft is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13))
		|| !TestTrue(TEXT("The draft validates"), Fixture.Actor->ValidateZoneGraphEditDraft()))
	{
		return false;
	}
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	TWeakObjectPtr<AZoneGraphData> OldData = Fixture.Data;
	TestNotNull(TEXT("The candidate preview exists before destruction"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("The original data can be destroyed"), Fixture.Data->Destroy());
	Fixture.Data = nullptr;
	TestFalse(TEXT("The destroyed data is no longer valid"), OldData.IsValid());
	TestFalse(TEXT("The original editor binding is no longer current"), Fixture.Actor->IsRoadEditorDataSetCurrent());
	TestFalse(TEXT("Visualization is stopped for the destroyed data"), Fixture.Actor->IsVisualizationEnabled());
	TestTrue(TEXT("The editor stays open for recovery"), Fixture.Actor->IsRoadEditorOpen());
	TestTrue(TEXT("The draft is retained"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("The old validation result is invalidated"), Fixture.Actor->LastDraftValidation.bHasResult);
	TestNull(TEXT("The candidate preview is removed"), FindCandidatePreview(Fixture.Actor));
	int32 ZoneCount = -1;
	int32 IntersectionCount = -1;
	Fixture.Actor->GetCachedZoneCounts(ZoneCount, IntersectionCount);
	TestEqual(TEXT("Cached zones are cleared"), ZoneCount, 0);
	TArray<FZGVisualizeEdgeEntry> Edges;
	TestFalse(TEXT("Stale edge data cannot be read"), Fixture.Actor->GetEditingZoneEdges(0, Edges));
	TestFalse(TEXT("A destroyed source rejects new edits"), Fixture.Actor->SetSlotTurnMask(0, 1, 0, 1));
	TestFalse(TEXT("A destroyed source rejects validation"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("Validation reports the missing data"), Fixture.Actor->LastDraftValidation.Error.Contains(TEXT("ZoneGraphData")));
	TestTrue(TEXT("The editor can close with a retained draft"), Fixture.Actor->CloseRoadEditor());
	CollectGarbage(RF_NoFlags, true);
	TestFalse(TEXT("The destroyed source was collected"), OldData.IsValid(true, true));
	TestFalse(TEXT("The retained draft is safe to query after GC"), Fixture.Actor->HasZoneGraphShapeSnapshots());
	TestFalse(TEXT("The retained draft cannot rebind implicitly"), Fixture.Actor->SetVisualizationEnabled(true));

	Fixture.Data = CreateReplacementData(*this, Fixture.World, OriginalSnapshot);
	if (Fixture.Data == nullptr)
	{
		return false;
	}
	TestFalse(TEXT("A retained draft cannot open on another data set"), Fixture.Actor->OpenRoadEditor());
	TestTrue(TEXT("The conflict explains the retained draft"), Fixture.Actor->LastRoadEditorError.Contains(TEXT("草稿")));
	TestTrue(TEXT("The retained draft can be discarded after GC"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestTrue(TEXT("Explicit reopen binds the replacement"), Fixture.Actor->OpenRoadEditor());
	TestTrue(TEXT("The replacement is the current editor data"), Fixture.Actor->IsRoadEditorDataSetCurrent());
	TestTrue(TEXT("The replacement can be edited"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 1));
	TestTrue(TEXT("The replacement active snapshot remains unchanged"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	Fixture.Actor->DiscardZoneGraphEditDraft();
	Fixture.Actor->CloseRoadEditor();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorReplacementTest,
	"TrafficSim.ZGVisualize.RoadEditor.ReplacementRequiresExplicitReopen",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorReplacementTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)
		|| !TestTrue(TEXT("The editor opens without a draft"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("The base graph validates"), Fixture.Actor->ValidateZoneGraphEditDraft()))
	{
		return false;
	}
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	TestTrue(TEXT("The original data can be destroyed"), Fixture.Data->Destroy());
	Fixture.Data = CreateReplacementData(*this, Fixture.World, OriginalSnapshot);
	if (Fixture.Data == nullptr)
	{
		return false;
	}
	Fixture.Actor->ScanIntersectionsInView();
	TestFalse(TEXT("Scanning cannot silently bind the replacement"), Fixture.Actor->IsRoadEditorDataSetCurrent());
	TestFalse(TEXT("The open editor cannot rebind the replacement"), Fixture.Actor->OpenRoadEditor());
	TestFalse(TEXT("Visualization cannot rebind during the editor session"), Fixture.Actor->SetVisualizationEnabled(true));
	TestFalse(TEXT("Edits cannot target the replacement implicitly"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 1));
	TestFalse(TEXT("Validation cannot target the replacement implicitly"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("The editor can close"), Fixture.Actor->CloseRoadEditor());
	TestTrue(TEXT("Explicit reopen binds the replacement"), Fixture.Actor->OpenRoadEditor());
	TestTrue(TEXT("The replacement is current after reopen"), Fixture.Actor->IsRoadEditorDataSetCurrent());
	TestTrue(TEXT("The replacement baseline validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	Fixture.Actor->CloseRoadEditor();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorSessionGuardTest,
	"TrafficSim.ZGVisualize.RoadEditor.SessionGuardsOtherActors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorSessionGuardTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World))
	{
		return false;
	}
	AZoneGraphDrawActor* OtherActor = Fixture.World->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("A second visualizer is created"), OtherActor))
	{
		return false;
	}
	OtherActor->IntersectionTag = Fixture.Actor->IntersectionTag;
	if (!TestTrue(TEXT("The second visualizer initializes"), OtherActor->SetVisualizationEnabled(true))
		|| !TestTrue(TEXT("The first editor opens"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("The second actor can stage its separate draft"), OtherActor->SetSlotTurnMask(0, 0, 0, 3)))
	{
		return false;
	}
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	TestFalse(TEXT("Another actor cannot publish while the editor is open"), OtherActor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("The second draft is retained when publication is blocked"), OtherActor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("The publication guard reports the active session"), OtherActor->LastRebuildError.Contains(TEXT("session")));
	TestFalse(TEXT("A second editor cannot open in the same world"), OtherActor->OpenRoadEditor());
	TestTrue(TEXT("The competing editor gets a useful error"), OtherActor->LastRoadEditorError.Contains(TEXT("其他")));
	TestTrue(TEXT("Blocked publication leaves the active graph untouched"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));

	FZoneGraphEditFixture OtherWorld;
	FLocalRoadEditorPlayer OtherPlayer;
	if (!OtherWorld.Initialize(*this) || !OtherPlayer.Initialize(*this, OtherWorld.World))
	{
		return false;
	}
	TestTrue(TEXT("Another world can have its own session"), OtherWorld.Actor->OpenRoadEditor());
	OtherWorld.Actor->CloseRoadEditor();

	TestTrue(TEXT("Closing a clean editor releases the session"), Fixture.Actor->CloseRoadEditor());
	TestTrue(TEXT("The separate draft can publish after release"), OtherActor->RebuildAndApplyZoneGraph());
	TestTrue(TEXT("The first editor can reopen"), Fixture.Actor->OpenRoadEditor());
	TestTrue(TEXT("The first editor stages a protected draft"), Fixture.Actor->SetSlotTurnMask(0, 1, 0, 13));
	TestTrue(TEXT("Closing retains the protected draft"), Fixture.Actor->CloseRoadEditor());
	TestTrue(TEXT("The second actor stages another draft"), OtherActor->SetSlotTurnMask(0, 2, 0, 5));
	TestFalse(TEXT("A closed editor with a protected draft still blocks publication"), OtherActor->RebuildAndApplyZoneGraph());
	TestFalse(TEXT("A protected draft still blocks another editor"), OtherActor->OpenRoadEditor());
	TestTrue(TEXT("The protected draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestTrue(TEXT("Discard releases the session after close"), OtherActor->RebuildAndApplyZoneGraph());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorOwnerDestroyedTest,
	"TrafficSim.ZGVisualize.RoadEditor.DestroyedSessionOwnerIsReleased",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorOwnerDestroyedTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World))
	{
		return false;
	}
	AZoneGraphDrawActor* OtherActor = Fixture.World->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("A second visualizer is created"), OtherActor))
	{
		return false;
	}
	OtherActor->IntersectionTag = Fixture.Actor->IntersectionTag;
	if (!TestTrue(TEXT("The second visualizer initializes"), OtherActor->SetVisualizationEnabled(true))
		|| !TestTrue(TEXT("The first editor opens"), Fixture.Actor->OpenRoadEditor())
		|| !TestTrue(TEXT("A protected draft is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13))
		|| !TestTrue(TEXT("The editor closes with its draft"), Fixture.Actor->CloseRoadEditor()))
	{
		return false;
	}
	TestTrue(TEXT("The session owner can be destroyed"), Fixture.Actor->Destroy());
	TestTrue(TEXT("The other visualizer can stage a new draft"), OtherActor->SetSlotTurnMask(0, 0, 0, 3));
	TestTrue(TEXT("A destroyed owner does not permanently block publication"), OtherActor->RebuildAndApplyZoneGraph());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorValidationTest,
	"TrafficSim.ZGVisualize.RoadEditor.ValidationIsNonMutatingAndDetectsStaleDraft",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorValidationTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	TestTrue(TEXT("The baseline can be validated without a draft"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestFalse(TEXT("Baseline validation does not create a draft"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestTrue(TEXT("Baseline validation does not publish"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("A draft is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13));
	TestFalse(TEXT("A new edit invalidates the previous result"), Fixture.Actor->LastDraftValidation.bHasResult);
	Fixture.Data->GetShapeSnapshotsMutable()[0].SlotTypes[1].LaneSlots[0].SetAllowedTurns(2);
	TestFalse(TEXT("A changed base rejects candidate validation"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("The conflict is reported"), Fixture.Actor->LastDraftValidation.Error.Contains(TEXT("changed")));
	TestTrue(TEXT("A stale draft is retained for explicit discard"), Fixture.Actor->HasPendingZoneGraphEdits());
	TestFalse(TEXT("A stale draft cannot accept another edit"), Fixture.Actor->SetSlotTurnMask(0, 2, 0, 1));
	TestTrue(TEXT("The active graph is still untouched"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("The stale draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	Fixture.Data->GetShapeSnapshotsMutable().Reset();
	TestFalse(TEXT("Missing snapshots fail validation"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("Missing snapshots report a reason"), !Fixture.Actor->LastDraftValidation.Error.IsEmpty());
	TestTrue(TEXT("Failed validation still does not publish"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphRoadEditorPreviewTest,
	"TrafficSim.ZGVisualize.RoadEditor.CandidatePreviewIsIsolatedAndInvalidated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphRoadEditorPreviewTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World)
		|| !TestTrue(TEXT("The editor opens"), Fixture.Actor->OpenRoadEditor()))
	{
		return false;
	}
	const FZoneShapeSnapshot OriginalSnapshot = Fixture.Data->GetShapeSnapshots()[0];
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	ULineBatchComponent* ActiveLines = FindNetworkLines(Fixture.Actor);
	ULineBatchComponent* WorldLines = Fixture.World->PersistentLineBatcher;
	if (!TestNotNull(TEXT("The active renderer has its own line batch"), ActiveLines)
		|| !TestNotNull(TEXT("The world debug line batch remains available"), WorldLines))
	{
		return false;
	}
	TestTrue(TEXT("The active line component is registered"), ActiveLines->IsRegistered());
	TestTrue(TEXT("The active lines are initially visible"), ActiveLines->IsVisible());
	const int32 OriginalLineCount = ActiveLines->BatchedLines.Num();
	TestTrue(TEXT("The active line batch contains geometry"), OriginalLineCount > 0);
	if (OriginalLineCount > 0)
	{
		TestTrue(TEXT("The active component bounds contain its geometry"),
			ActiveLines->Bounds.GetBox().IsInsideOrOn(ActiveLines->BatchedLines[0].Start));
	}
	WorldLines->DrawLine(FVector::ZeroVector, FVector(100.0, 0.0, 0.0), FLinearColor::Red, 0, 1.0f, 0.0f, MAX_uint32);
	const int32 WorldLineCount = WorldLines->BatchedLines.Num();
	const auto HasExpectedBoundary = [&Fixture, &OriginalStorage](const ULineBatchComponent* Lines, const float AdditionalHeight)
	{
		if (Lines == nullptr || OriginalStorage.Zones.IsEmpty())
		{
			return false;
		}
		const FZoneData& Zone = OriginalStorage.Zones[0];
		if (Zone.BoundaryPointsEnd - Zone.BoundaryPointsBegin < 2)
		{
			return false;
		}
		const FVector Offset(0.0, 0.0, Fixture.Actor->DrawSettings.WorldZOffset + AdditionalHeight);
		const FVector ExpectedStart = OriginalStorage.BoundaryPoints[Zone.BoundaryPointsBegin] + Offset;
		const FVector ExpectedEnd = OriginalStorage.BoundaryPoints[Zone.BoundaryPointsBegin + 1] + Offset;
		return Lines->BatchedLines.ContainsByPredicate([&ExpectedStart, &ExpectedEnd](const FBatchedLine& Line)
		{
			return Line.BatchID == FZGVisualizeBatchID::ForZone(0)
				&& Line.Start.Equals(ExpectedStart, 0.01) && Line.End.Equals(ExpectedEnd, 0.01);
		});
	};
	TestTrue(TEXT("A turn change is staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 13));
	TestTrue(TEXT("The staged candidate validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	ULineBatchComponent* Preview = FindCandidatePreview(Fixture.Actor);
	if (TestNotNull(TEXT("The candidate has a separate line component"), Preview))
	{
		TestTrue(TEXT("The preview component is registered"), Preview->IsRegistered());
		TestTrue(TEXT("Candidate lines are generated"), !Preview->BatchedLines.IsEmpty());
		TestTrue(TEXT("Candidate lines use the preview color"), Preview->BatchedLines.ContainsByPredicate([&Fixture](const FBatchedLine& Line)
		{
			return Line.Color == Fixture.Actor->CandidatePreviewColor;
		}));
		TestTrue(TEXT("Candidate-only mode draws the stored boundary at the active network height"), HasExpectedBoundary(Preview, 0.0f));
	}
	TestTrue(TEXT("The preview result is reported"), Fixture.Actor->LastDraftValidation.bPreviewDrawn);
	TestFalse(TEXT("The default candidate preview hides the active lines"), ActiveLines->IsVisible());
	TestEqual(TEXT("Preview drawing preserves the active line geometry"), ActiveLines->BatchedLines.Num(), OriginalLineCount);
	TestEqual(TEXT("Preview drawing does not change unrelated world debug lines"), WorldLines->BatchedLines.Num(), WorldLineCount);
	TestTrue(TEXT("Preview drawing preserves the active snapshot"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("Preview drawing preserves the active graph"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	TestTrue(TEXT("Another edit can be staged"), Fixture.Actor->SetSlotTurnMask(0, 0, 0, 7));
	TestNull(TEXT("A new edit removes the old candidate preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("A new edit restores the active lines"), ActiveLines->IsVisible());
	TestFalse(TEXT("A new edit invalidates the validation result"), Fixture.Actor->LastDraftValidation.bHasResult);
	TestTrue(TEXT("The modified candidate can be validated again"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestNotNull(TEXT("Validation recreates the preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("The draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestNull(TEXT("Discard removes the preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("Discard restores the active lines"), ActiveLines->IsVisible());
	TestEqual(TEXT("Discard leaves active lines alone"), ActiveLines->BatchedLines.Num(), OriginalLineCount);
	Fixture.Actor->bOverlayActiveNetworkInPreview = true;
	TestTrue(TEXT("The baseline can be validated in comparison mode"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("Comparison mode retains the active lines"), ActiveLines->IsVisible());
	ULineBatchComponent* ComparisonPreview = FindCandidatePreview(Fixture.Actor);
	TestNotNull(TEXT("Comparison mode draws the candidate"), ComparisonPreview);
	TestTrue(TEXT("Comparison mode applies the configured height offset"), HasExpectedBoundary(ComparisonPreview, Fixture.Actor->CandidatePreviewHeight));
	Fixture.Actor->bOverlayActiveNetworkInPreview = false;
	TestTrue(TEXT("Candidate-only mode can be restored"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestFalse(TEXT("Candidate-only mode hides the active lines again"), ActiveLines->IsVisible());
	Fixture.Actor->SetColorMode(EZGVisualizeColorMode::Uniform);
	TestNull(TEXT("Changing the draw style invalidates an old preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("Changing the draw style restores active lines"), ActiveLines->IsVisible());
	TestFalse(TEXT("An invalidated preview is no longer reported"), Fixture.Actor->LastDraftValidation.bPreviewDrawn);
	TestTrue(TEXT("The candidate can be redrawn after changing style"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestFalse(TEXT("A refreshed candidate hides the active lines"), ActiveLines->IsVisible());
	Fixture.Actor->RebuildNetwork();
	TestNull(TEXT("Rebuilding the active network clears the old preview"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("Rebuilding restores the active lines"), ActiveLines->IsVisible());
	TestFalse(TEXT("Rebuilding invalidates the old validation result"), Fixture.Actor->LastDraftValidation.bHasResult);
	TestTrue(TEXT("The candidate can be validated after an active redraw"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestFalse(TEXT("The refreshed candidate hides the active lines"), ActiveLines->IsVisible());
	Fixture.Actor->bShowCandidatePreviewOnValidation = false;
	TestTrue(TEXT("The baseline can be validated with preview disabled"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestFalse(TEXT("Disabled preview is reported"), Fixture.Actor->LastDraftValidation.bPreviewDrawn);
	TestNull(TEXT("No preview component is created when disabled"), FindCandidatePreview(Fixture.Actor));
	TestTrue(TEXT("Disabling preview restores the active lines"), ActiveLines->IsVisible());
	TestTrue(TEXT("The editor closes"), Fixture.Actor->CloseRoadEditor());
	TestTrue(TEXT("Visualization can be disabled"), Fixture.Actor->SetVisualizationEnabled(false));
	TestNull(TEXT("Disabling visualization releases its line component"), FindNetworkLines(Fixture.Actor));
	TestEqual(TEXT("Disabling visualization preserves unrelated world debug lines"), WorldLines->BatchedLines.Num(), WorldLineCount);
	TestTrue(TEXT("Visualization can be enabled again"), Fixture.Actor->SetVisualizationEnabled(true));
	TestNotNull(TEXT("Re-enabling creates a new line component"), FindNetworkLines(Fixture.Actor));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphProfileConnectorPointsTest,
	"TrafficSim.ZGVisualize.EditTransaction.ProfilePropagationUsesOnlyConnectorPoints",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphProfileConnectorPointsTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(GetMutableDefault<UZoneGraphSettings>()->GetLaneProfiles());
	FZoneLaneProfile Replacement = Fixture.Profile;
	Replacement.ID = FGuid::NewGuid();
	Replacement.Name = TEXT("ConnectorPointProfile");
	Replacement.Lanes[0].Width = 425.0f;
	Profiles.Add(Replacement);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&Replacement](const FZoneLaneProfile& Profile) { return Profile.ID == Replacement.ID; });
	};

	const FZoneShapeSnapshot FirstIntersection = Fixture.Data->GetShapeSnapshots()[0];
	const FVector RoadStart = FirstIntersection.AdjustedPoints[0].Position;
	const FVector RoadEnd = RoadStart + FVector(30000.0f, 0.0f, 0.0f);
	FZoneShapeSnapshot Road;
	Road.ShapeType = FZoneShapeType::Spline;
	Road.ZoneIndex = 1;
	Road.Points.Add(FZoneShapePoint(RoadStart));
	Road.Points.Add(FZoneShapePoint(RoadEnd));
	Road.AdjustedPoints = Road.Points;
	Road.LaneProfiles.Add(Fixture.Profile);
	FZoneShapeSnapshot FarIntersection = FirstIntersection;
	FarIntersection.ZoneIndex = 2;
	FarIntersection.Transform.SetTranslation(RoadEnd - FarIntersection.AdjustedPoints[2].Position);
	FZoneShapeSnapshot CrossingRoad;
	CrossingRoad.ShapeType = FZoneShapeType::Spline;
	CrossingRoad.ZoneIndex = 3;
	CrossingRoad.Points.Add(FZoneShapePoint(RoadStart + FVector(0.0f, 20000.0f, 0.0f)));
	CrossingRoad.Points.Add(FZoneShapePoint(RoadStart));
	CrossingRoad.Points.Add(FZoneShapePoint(RoadEnd));
	CrossingRoad.Points.Add(FZoneShapePoint(RoadEnd + FVector(0.0f, 20000.0f, 0.0f)));
	CrossingRoad.AdjustedPoints = CrossingRoad.Points;
	CrossingRoad.LaneProfiles.Add(Fixture.Profile);
	TArray<FZoneShapeSnapshot>& Snapshots = Fixture.Data->GetShapeSnapshotsMutable();
	Snapshots.Add(Road);
	Snapshots.Add(FarIntersection);
	Snapshots.Add(CrossingRoad);

	const auto RebuildFixture = [this, &Fixture]()
	{
		FZoneGraphStorage Storage;
		Storage.DataHandle = Fixture.Data->GetStorage().DataHandle;
		FString Error;
		if (!TestTrue(TEXT("The test graph builds"), FRoadNetworkRebuilder::TryRebuild(Fixture.Data->GetShapeSnapshots(), Storage, Error)))
		{
			AddError(Error);
			return false;
		}
		Fixture.Data->GetStorageMutable() = MoveTemp(Storage);
		Fixture.Actor->RebuildNetwork();
		return true;
	};
	if (!RebuildFixture())
	{
		return false;
	}
	const FArrayProperty* DraftProperty = FindFProperty<FArrayProperty>(AZoneGraphDrawActor::StaticClass(), TEXT("EditDraftSnapshots"));
	if (!TestNotNull(TEXT("The draft snapshot property exists"), DraftProperty))
	{
		return false;
	}
	const auto CheckConnectedDraft = [this, &Fixture, &Replacement, &CrossingRoad, DraftProperty]()
	{
		const TArray<FZoneShapeSnapshot>* Draft = DraftProperty->ContainerPtrToValuePtr<TArray<FZoneShapeSnapshot>>(Fixture.Actor);
		if (!TestNotNull(TEXT("The draft snapshots are accessible"), Draft)
			|| !TestTrue(TEXT("The draft contains the connected graph"), Draft->Num() >= 4))
		{
			return;
		}
		TestTrue(TEXT("The selected intersection is updated"), (*Draft)[0].LaneProfiles[0].ID == Replacement.ID);
		TestTrue(TEXT("The connected road is updated"), (*Draft)[1].LaneProfiles[0].ID == Replacement.ID);
		TestTrue(TEXT("The far connected intersection is updated"), (*Draft)[2].LaneProfiles[2].ID == Replacement.ID);
		TestTrue(TEXT("A spline crossing at interior points is unchanged"), SameSnapshot((*Draft)[3], CrossingRoad));
	};
	if (TestTrue(TEXT("A profile can be staged near spline interior points"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID)))
	{
		CheckConnectedDraft();
		TestTrue(TEXT("The candidate with the crossing road validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	}
	TestTrue(TEXT("The first draft can be discarded"), Fixture.Actor->DiscardZoneGraphEditDraft());
	TestTrue(TEXT("The active crossing road remains unchanged"), SameSnapshot(Snapshots[3], CrossingRoad));

	FZoneShapeSnapshot StartCorner = FirstIntersection;
	StartCorner.ZoneIndex = 4;
	StartCorner.Points[0].Type = FZoneShapePointType::Sharp;
	StartCorner.AdjustedPoints[0].Type = FZoneShapePointType::Sharp;
	FZoneShapeSnapshot FarCorner = StartCorner;
	FarCorner.ZoneIndex = 5;
	FarCorner.Transform.SetTranslation(RoadEnd - FarCorner.AdjustedPoints[0].Position);
	Snapshots.Add(StartCorner);
	Snapshots.Add(FarCorner);
	if (!RebuildFixture())
	{
		return false;
	}
	if (TestTrue(TEXT("Polygon corners do not reject a valid profile change"), Fixture.Actor->SetEdgeLaneProfile(0, 0, Replacement.ID)))
	{
		CheckConnectedDraft();
		const TArray<FZoneShapeSnapshot>* Draft = DraftProperty->ContainerPtrToValuePtr<TArray<FZoneShapeSnapshot>>(Fixture.Actor);
		if (TestNotNull(TEXT("The second draft snapshots are accessible"), Draft)
			&& TestEqual(TEXT("The second draft contains every snapshot"), Draft->Num(), 6))
		{
			TestTrue(TEXT("A non-connector corner at the start is unchanged"), SameSnapshot((*Draft)[4], StartCorner));
			TestTrue(TEXT("A non-connector corner at the far end is unchanged"), SameSnapshot((*Draft)[5], FarCorner));
		}
		TestTrue(TEXT("The candidate with polygon corners validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	}
	TestTrue(TEXT("The active connected road remains unchanged"), SameSnapshot(Snapshots[1], Road));
	TestTrue(TEXT("The active first intersection remains unchanged"), SameSnapshot(Snapshots[0], FirstIntersection));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphOutgoingOnlyProfileEditorTest,
	"TrafficSim.ZGVisualize.RoadEditor.OutgoingOnlyEntryRemainsEditable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphOutgoingOnlyProfileEditorTest::RunTest(const FString& Parameters)
{
	FZoneGraphEditFixture Fixture;
	FLocalRoadEditorPlayer Player;
	if (!Fixture.Initialize(*this) || !Player.Initialize(*this, Fixture.World))
	{
		return false;
	}
	TArray<FZoneLaneProfile>& Profiles = const_cast<TArray<FZoneLaneProfile>&>(GetMutableDefault<UZoneGraphSettings>()->GetLaneProfiles());
	FZoneLaneProfile OutgoingOnly = Fixture.Profile;
	OutgoingOnly.ID = FGuid::NewGuid();
	OutgoingOnly.Name = TEXT("OutgoingOnlyEditorProfile");
	OutgoingOnly.Lanes.RemoveAt(0);
	FZoneLaneProfile Bidirectional = Fixture.Profile;
	Bidirectional.ID = FGuid::NewGuid();
	Bidirectional.Name = TEXT("BidirectionalEditorProfile");
	Profiles.Add(OutgoingOnly);
	const int32 BidirectionalIndex = Profiles.Add(Bidirectional);
	ON_SCOPE_EXIT
	{
		Profiles.RemoveAll([&OutgoingOnly, &Bidirectional](const FZoneLaneProfile& Profile)
		{
			return Profile.ID == OutgoingOnly.ID || Profile.ID == Bidirectional.ID;
		});
	};
	FZoneShapeSnapshot& ActiveSnapshot = Fixture.Data->GetShapeSnapshotsMutable()[0];
	if (!TestTrue(TEXT("The entry can start with an outgoing-only profile"), ActiveSnapshot.SetLaneProfileForEntry(0, OutgoingOnly)))
	{
		return false;
	}
	FZoneGraphStorage Storage;
	Storage.DataHandle = Fixture.Data->GetStorage().DataHandle;
	FString Error;
	if (!TestTrue(TEXT("The outgoing-only graph builds"), FRoadNetworkRebuilder::TryRebuild(Fixture.Data->GetShapeSnapshots(), Storage, Error)))
	{
		AddError(Error);
		return false;
	}
	Fixture.Data->GetStorageMutable() = MoveTemp(Storage);
	Fixture.Actor->RebuildNetwork();
	const FZoneShapeSnapshot OriginalSnapshot = ActiveSnapshot;
	const FZoneGraphStorage OriginalStorage = Fixture.Data->GetStorage();
	if (!TestTrue(TEXT("The road editor opens"), Fixture.Actor->OpenRoadEditor()))
	{
		return false;
	}
	TArray<FZGVisualizeEdgeEntry> Edges;
	if (!TestTrue(TEXT("The intersection edges are readable"), Fixture.Actor->GetEditingZoneEdges(0, Edges)))
	{
		return false;
	}
	const FZGVisualizeEdgeEntry* OutgoingEdge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
	if (!TestNotNull(TEXT("An outgoing-only entry is available for profile editing"), OutgoingEdge))
	{
		return false;
	}
	TestTrue(TEXT("The outgoing-only entry has no incoming slots"), OutgoingEdge->Slots.IsEmpty());
	TestTrue(TEXT("The outgoing-only entry has no originating paths"), OutgoingEdge->Lanes.IsEmpty());
	if (!TestTrue(TEXT("The edge markers can be shown"), Fixture.Actor->ShowEdgeMarkers(0)))
	{
		return false;
	}
	const FMapProperty* MarkerProperty = FindFProperty<FMapProperty>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeMarkerComponents"));
	if (!TestNotNull(TEXT("The edge marker property exists"), MarkerProperty))
	{
		return false;
	}
	const TMap<int32, TObjectPtr<UWidgetComponent>>* Markers = MarkerProperty->ContainerPtrToValuePtr<TMap<int32, TObjectPtr<UWidgetComponent>>>(Fixture.Actor);
	const TObjectPtr<UWidgetComponent>* Marker = Markers != nullptr ? Markers->Find(0) : nullptr;
	if (!TestNotNull(TEXT("The outgoing-only edge has a marker"), Marker != nullptr ? Marker->Get() : nullptr))
	{
		return false;
	}
	TestTrue(TEXT("The marker belongs to the local player"), (*Marker)->GetOwnerPlayer() == Player.LocalPlayer);
	UZGVizClickableWidget* EdgeMarker = Cast<UZGVizClickableWidget>((*Marker)->GetUserWidgetObject());
	if (!TestNotNull(TEXT("The outgoing-only marker has a clickable widget"), EdgeMarker))
	{
		return false;
	}
	const TSharedRef<SWidget> MarkerSlate = EdgeMarker->TakeWidget();
	UTextBlock* MarkerLabel = Cast<UTextBlock>(EdgeMarker->GetWidgetFromName(TEXT("LabelText")));
	if (TestNotNull(TEXT("The outgoing-only marker has a label"), MarkerLabel))
	{
		TestEqual(TEXT("The marker reports active paths even when constructed later"), MarkerLabel->GetText().ToString(), FString(TEXT("Edge 0 - 0 path(s)")));
	}
	UButton* MarkerButton = Cast<UButton>(EdgeMarker->GetWidgetFromName(TEXT("ClickButton")));
	if (!TestNotNull(TEXT("The outgoing-only marker has a button"), MarkerButton))
	{
		return false;
	}
	MarkerButton->OnClicked.Broadcast();
	if (!TestTrue(TEXT("Clicking the outgoing-only marker opens its panel"), Fixture.Actor->IsEdgePanelVisible()))
	{
		return false;
	}
	UZGVizEdgeListWidget* Panel = FindEdgePanel(Fixture.Actor);
	if (!TestNotNull(TEXT("The edge panel exists"), Panel))
	{
		return false;
	}
	const TSharedRef<SWidget> PanelSlate = Panel->TakeWidget();
	Panel->bFilterProfilesByCurrentWidth = false;
	Fixture.Actor->SelectEdge(0, 0);
	UComboBoxString* ProfileCombo = Cast<UComboBoxString>(Panel->GetWidgetFromName(TEXT("ProfileCombo")));
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	if (!TestNotNull(TEXT("The profile selector exists"), ProfileCombo)
		|| !TestNotNull(TEXT("The lane rows exist"), Content))
	{
		return false;
	}
	TestEqual(TEXT("An outgoing-only entry initially has no lane rows"), Content->GetChildrenCount(), 0);
	ProfileCombo->SetSelectedIndex(BidirectionalIndex);
	Fixture.World->GetTimerManager().Tick(0.1f);
	if (!TestEqual(TEXT("The draft adds an incoming lane row"), Content->GetChildrenCount(), 1))
	{
		return false;
	}
	UZGVizLaneRowWidget* Row = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(0));
	if (!TestNotNull(TEXT("The new incoming lane has turn controls"), Row))
	{
		return false;
	}
	TestTrue(TEXT("The new incoming lane can select left"), SetTurnMaskAsUser(Row, 2));
	Edges.Reset();
	if (TestTrue(TEXT("The edited edge can be read"), Fixture.Actor->GetEditingZoneEdges(0, Edges)))
	{
		const FZGVisualizeEdgeEntry* DraftEdge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Edge) { return Edge.EdgeIndex == 0; });
		if (TestNotNull(TEXT("The draft edge exists"), DraftEdge) && TestEqual(TEXT("The draft has one incoming slot"), DraftEdge->Slots.Num(), 1))
		{
			TestTrue(TEXT("The new profile is staged"), DraftEdge->CurrentProfileID == Bidirectional.ID);
			TestEqual(TEXT("The new slot accepts a turn mask"), DraftEdge->Slots[0].AllowedTurns, 2);
		}
	}
	TestTrue(TEXT("The edited candidate validates"), Fixture.Actor->ValidateZoneGraphEditDraft());
	TestTrue(TEXT("The active snapshot remains unchanged"), SameSnapshot(OriginalSnapshot, Fixture.Data->GetShapeSnapshots()[0]));
	TestTrue(TEXT("The active graph remains unchanged"), SameStorage(OriginalStorage, Fixture.Data->GetStorage()));
	Fixture.Actor->DiscardZoneGraphEditDraft();
	Fixture.Actor->CloseRoadEditor();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZoneGraphEditChannelizationDraftAndIsolationTest,
	"TrafficSim.RoadEdit.ChannelizationDraftAndSignalIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZoneGraphEditChannelizationDraftAndIsolationTest::RunTest(const FString& Parameters)
{
	auto MakeLocalProfile = [](const TCHAR* Name, const FGuid& Id, const int32 Fwd, const int32 Bwd)
	{
		FZoneLaneProfile Prof;
		Prof.Name = FName(Name);
		Prof.ID = Id;
		for (int32 i = 0; i < Fwd; ++i)
		{
			FZoneLaneDesc& D = Prof.Lanes.AddDefaulted_GetRef();
			D.Width = 350.0f;
			D.Direction = EZoneLaneDirection::Forward;
			D.Tags = FZoneGraphTagMask(FZoneGraphTag(0));
		}
		for (int32 i = 0; i < Bwd; ++i)
		{
			FZoneLaneDesc& D = Prof.Lanes.AddDefaulted_GetRef();
			D.Width = 350.0f;
			D.Direction = EZoneLaneDirection::Backward;
			D.Tags = FZoneGraphTagMask(FZoneGraphTag(0));
		}
		return Prof;
	};

	const FZoneLaneProfile Prof2In2Out = MakeLocalProfile(TEXT("ChanTest_2In2Out"), FGuid::NewGuid(), 2, 2);
	const FZoneLaneProfile Prof3In1Out = MakeLocalProfile(TEXT("ChanTest_3In1Out"), FGuid::NewGuid(), 3, 1);
	const FZoneLaneProfile Prof1In3Out = MakeLocalProfile(TEXT("ChanTest_1In3Out"), FGuid::NewGuid(), 1, 3);
	const FZoneLaneProfile Prof4In0Out = MakeLocalProfile(TEXT("ChanTest_4In0Out"), FGuid::NewGuid(), 4, 0);

	UZoneGraphSettings* MutableSettings = GetMutableDefault<UZoneGraphSettings>();
	if (!TestNotNull(TEXT("ZoneGraphSettings exists"), MutableSettings))
	{
		return false;
	}
	FArrayProperty* ProfilesProp = FindFProperty<FArrayProperty>(UZoneGraphSettings::StaticClass(), TEXT("LaneProfiles"));
	TArray<FZoneLaneProfile>* SettingsProfiles = ProfilesProp
		? ProfilesProp->ContainerPtrToValuePtr<TArray<FZoneLaneProfile>>(MutableSettings)
		: nullptr;
	if (!TestNotNull(TEXT("Settings LaneProfiles array is accessible"), SettingsProfiles))
	{
		return false;
	}
	const TArray<FZoneLaneProfile> SavedProfiles = *SettingsProfiles;
	ON_SCOPE_EXIT
	{
		*SettingsProfiles = SavedProfiles;
	};
	SettingsProfiles->Add(Prof2In2Out);
	SettingsProfiles->Add(Prof3In1Out);
	SettingsProfiles->Add(Prof1In3Out);
	SettingsProfiles->Add(Prof4In0Out);

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("A transient game world is created"), World))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};

	AZoneGraphData* Data = World->SpawnActor<AZoneGraphData>();
	AZoneGraphDrawActor* Actor = World->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("Graph data exists"), Data) || !TestNotNull(TEXT("Draw actor exists"), Actor))
	{
		return false;
	}

	// 构造 4 点路口（ZoneIndex=0）+ 东侧 45m 直路段（ZoneIndex=1）
	FZoneShapeSnapshot Intersection;
	Intersection.ShapeType = FZoneShapeType::Polygon;
	Intersection.PolygonRoutingType = EZoneShapePolygonRoutingType::Arcs;
	Intersection.ZoneIndex = 0;
	Intersection.Tags = FZoneGraphTagMask(FZoneGraphTag(1));
	const FVector ArmOffsets[4] = {
		FVector(1000.0f, 0.0f, 0.0f),
		FVector(0.0f, 1000.0f, 0.0f),
		FVector(-1000.0f, 0.0f, 0.0f),
		FVector(0.0f, -1000.0f, 0.0f)
	};
	for (int32 i = 0; i < 4; ++i)
	{
		FZoneShapePoint Pt(ArmOffsets[i]);
		Pt.Type = FZoneShapePointType::LaneProfile;
		Pt.TangentLength = Prof2In2Out.GetLanesTotalWidth() * 0.5f;
		Pt.SetRotationFromForwardAndUp(-ArmOffsets[i].GetSafeNormal(), FVector::UpVector);
		Intersection.Points.Add(Pt);
		Intersection.LaneProfiles.Add(Prof2In2Out);
		FZoneLaneSlotTypesArray Slots;
		for (int32 s = 0; s < 2; ++s)
		{
			FSlotInfor& Slot = Slots.LaneSlots.AddDefaulted_GetRef();
			Slot.SetPresetType(FZoneLaneSlotType::StrLeftRight);
		}
		Intersection.SlotTypes.Add(MoveTemp(Slots));
	}
	Intersection.AdjustedPoints = Intersection.Points;

	FZoneShapeSnapshot EastRoad;
	EastRoad.ShapeType = FZoneShapeType::Spline;
	EastRoad.ZoneIndex = 1;
	EastRoad.Tags = FZoneGraphTagMask(FZoneGraphTag(0));
	EastRoad.LaneProfiles.Add(Prof2In2Out);
	FZoneShapePoint R0(FVector(5500.0f, 0.0f, 0.0f));
	FZoneShapePoint R1(FVector(1000.0f, 0.0f, 0.0f));
	R0.Type = FZoneShapePointType::Sharp;
	R1.Type = FZoneShapePointType::Sharp;
	R0.SetRotationFromForwardAndUp(FVector(-1.0f, 0.0f, 0.0f), FVector::UpVector);
	R1.SetRotationFromForwardAndUp(FVector(-1.0f, 0.0f, 0.0f), FVector::UpVector);
	EastRoad.Points = { R0, R1 };
	EastRoad.AdjustedPoints = EastRoad.Points;

	Data->GetShapeSnapshotsMutable() = { Intersection, EastRoad };
	FZoneGraphStorage InitialStorage;
	InitialStorage.DataHandle = Data->GetStorage().DataHandle;
	FString Error;
	if (!TestTrue(TEXT("Initial 2-zone graph builds"), FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), InitialStorage, Error)))
	{
		AddError(Error);
		return false;
	}
	Data->GetStorageMutable() = MoveTemp(InitialStorage);

	Actor->IntersectionTag = FZoneGraphTag(1);
	Actor->bEnableApproachChannelization = true;
	TestTrue(TEXT("Visualizer initializes"), Actor->SetVisualizationEnabled(true));

	// 1. 下拉选项必须在红框可连接限制内过滤（排除 4In0Out 纯单行道）
	TArray<FGuid> AvailIDs;
	TArray<FString> AvailNames;
	TestTrue(TEXT("Query available channelization profiles succeeds"),
		Actor->GetAvailableChannelizationProfilesForEdge(0, 0, AvailIDs, AvailNames));
	TestTrue(TEXT("2In2Out is allowed"), AvailIDs.Contains(Prof2In2Out.ID));
	TestTrue(TEXT("3In1Out is allowed"), AvailIDs.Contains(Prof3In1Out.ID));
	TestTrue(TEXT("1In3Out is allowed"), AvailIDs.Contains(Prof1In3Out.ID));
	TestFalse(TEXT("4In0Out one-way profile is filtered out by fixed red road"), AvailIDs.Contains(Prof4In0Out.ID));

	TArray<FZGVisualizeEdgeEntry> Edges;
	TestTrue(TEXT("GetZoneEdges populates AllowedProfileIDs"), Actor->GetZoneEdges(0, Edges));
	const FZGVisualizeEdgeEntry* EastEdge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& E) { return E.EdgeIndex == 0; });
	if (TestNotNull(TEXT("East edge entry exists"), EastEdge))
	{
		TestTrue(TEXT("Edge AllowedProfileIDs contains 3In1Out"), EastEdge->AllowedProfileIDs.Contains(Prof3In1Out.ID));
		TestFalse(TEXT("Edge AllowedProfileIDs excludes 4In0Out"), EastEdge->AllowedProfileIDs.Contains(Prof4In0Out.ID));
	}

	// 2. 先编辑 1 号槽位（SlotIndex=1）转向，再切蓝框为 3进1出：转向编辑必须保留；再尝试降为 1进3出 时被草稿保护拒绝
	TestTrue(TEXT("Set slot 1 turn mask to LeftTurn"), Actor->SetSlotTurnMask(0, 0, 1, 2));
	TestTrue(TEXT("Channelize east edge to 3In1Out succeeds"), Actor->SetEdgeChannelizationProfile(0, 0, Prof3In1Out.ID));
	TestEqual(TEXT("Channelized draft contains 4 snapshots"), Actor->GetActiveOrDraftSnapshots(true).Num(), 4);

	Edges.Reset();
	TestTrue(TEXT("GetEditingZoneEdges returns 3 incoming slots"), Actor->GetEditingZoneEdges(0, Edges));
	EastEdge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& E) { return E.EdgeIndex == 0; });
	if (TestNotNull(TEXT("Draft east edge exists"), EastEdge))
	{
		TestEqual(TEXT("East edge now has 3 incoming lanes"), EastEdge->Slots.Num(), 3);
		const FZGVisualizeSlotEntry* Slot1 = EastEdge->Slots.FindByPredicate([](const FZGVisualizeSlotEntry& S) { return S.SlotIndex == 1; });
		TestTrue(TEXT("Edited slot 1 turn mask (LeftTurn=2) survives channelization"), Slot1 != nullptr && Slot1->AllowedTurns == 2);
	}

	TestFalse(TEXT("Narrowing to 1In3Out rejects because slot 1 is edited"), Actor->SetEdgeChannelizationProfile(0, 0, Prof1In3Out.ID));
	TestTrue(TEXT("Draft validation succeeds with 3In1Out surviving"), Actor->ValidateZoneGraphEditDraft());

	// 3. 发布后验证跨提交往返切换（3In1Out -> 2In2Out -> 3In1Out）及信号子系统过渡段隔离
	TestTrue(TEXT("RebuildAndApplyZoneGraph publishes channelized draft"), Actor->RebuildAndApplyZoneGraph());
	TestEqual(TEXT("Active snapshots now have 4 entries"), Data->GetShapeSnapshots().Num(), 4);

	TestTrue(TEXT("Post-publish revert back to 2In2Out succeeds without hitting short-approach failure"),
		Actor->SetEdgeChannelizationProfile(0, 0, Prof2In2Out.ID));
	TestEqual(TEXT("Reverted draft collapses back to 2 snapshots"), Actor->GetActiveOrDraftSnapshots(true).Num(), 2);

	TestTrue(TEXT("Switch back to 3In1Out and publish"), Actor->SetEdgeChannelizationProfile(0, 0, Prof3In1Out.ID));
	TestTrue(TEXT("Publish 3In1Out succeeds"), Actor->RebuildAndApplyZoneGraph());

	UTrafficLightSubsystem* LightSub = World->GetSubsystem<UTrafficLightSubsystem>();
	if (TestNotNull(TEXT("TrafficLightSubsystem exists"), LightSub))
	{
		// 即使传入空 TagFilter（触发兜底分支），也绝不能把 2 点过渡 Polygon（Zone 2）识别为信号路口
		const int32 Activated = LightSub->EnsureAllIntersectionsSignalPlansActive(FZoneGraphTagFilter());
		TestEqual(TEXT("Only the 1 real intersection gets a signal plan"), Activated, 1);
		TestTrue(TEXT("Real intersection Zone 0 has signal data"), LightSub->IntersectionDatas.Contains(0));
		TestFalse(TEXT("Transition Polygon Zone 2 is isolated from IntersectionDatas"), LightSub->IntersectionDatas.Contains(2));
	}

	return true;
}

#endif
