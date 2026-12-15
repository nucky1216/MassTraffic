#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/Button.h"
#include "Components/LineBatchComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "MassEntitySubsystem.h"
#include "MassVehicleMovementFragment.h"
#include "Misc/ScopeExit.h"
#include "RoadNetworkRebuilder.h"
#include "RoadTrafficEditSubsystem.h"
#include "TrafficCommonFragments.h"
#include "UObject/UnrealType.h"
#include "ZGVizTurnMaskTestHelpers.h"
#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZGVisualize/ZGVizOverlayWidget.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphSettings.h"

namespace
{
	struct FActiveRoadEditorTestState
	{
		FAutomationTestBase* Test = nullptr;
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<AZoneGraphData> Data;
		TWeakObjectPtr<AZoneGraphDrawActor> Actor;
		TWeakObjectPtr<URoadTrafficEditSubsystem> Control;
		TWeakObjectPtr<UZGVizOverlayWidget> Editor;
		FMassEntityHandle Vehicle;
		FMassEntityHandle SpawnPoint;
		FZoneGraphStorage OriginalStorage;
		FZoneGraphStorage ExpectedCandidate;
		FZoneGraphStorage CombinedCandidate;
		TArray<FZoneShapeSnapshot> OriginalSnapshots;
		int32 Stage = 0;
		int32 ZoneIndex = INDEX_NONE;
		int32 EntryIndex = INDEX_NONE;
		int32 SlotIndex = INDEX_NONE;
		double Deadline = 0.0;
	};

	struct FActivePanelPreviewState
	{
		FAutomationTestBase* Test = nullptr;
		TWeakObjectPtr<AZoneGraphData> Data;
		TWeakObjectPtr<AZoneGraphDrawActor> Actor;
		TWeakObjectPtr<UZGVizEdgeListWidget> Panel;
		FZoneGraphStorage OriginalStorage;
		FZoneGraphStorage ExpectedCandidate;
		bool bWasVisualizationEnabled = false;
		double Deadline = 0.0;
	};
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FWaitForActiveRoadEditorCleanup, TSharedRef<FActiveRoadEditorTestState>, State);

bool FWaitForActiveRoadEditorCleanup::Update()
{
	UWorld* World = State->World.Get();
	AZoneGraphData* Data = State->Data.Get();
	AZoneGraphDrawActor* Actor = State->Actor.Get();
	URoadTrafficEditSubsystem* Control = State->Control.Get();
	UZGVizOverlayWidget* Editor = State->Editor.Get();
	if (World == nullptr || Data == nullptr || Actor == nullptr || Control == nullptr || Editor == nullptr)
	{
		State->Test->AddError(TEXT("The active world or road editor was destroyed during the smoke test."));
		return true;
	}
	if ((Control->Phase == ERoadTrafficEditPhase::Preparing || !Actor->LastDraftValidation.bHasResult)
		&& FPlatformTime::Seconds() < State->Deadline)
	{
		return false;
	}
	State->Test->TestTrue(TEXT("The UI edit is automatically validated on a real world frame"),
		Actor->LastDraftValidation.bHasResult && Actor->LastDraftValidation.bSucceeded);
	State->Test->TestTrue(TEXT("The automatically rebuilt candidate is drawn"), Actor->LastDraftValidation.bPreviewDrawn);
	State->Test->TestEqual(TEXT("The automatic candidate has the independently rebuilt lane count"),
		Actor->LastDraftValidation.LaneCount, State->ExpectedCandidate.Lanes.Num());
	const FObjectPropertyBase* PreviewProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
	const ULineBatchComponent* Preview = PreviewProperty != nullptr
		? Cast<ULineBatchComponent>(PreviewProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (State->Test->TestNotNull(TEXT("The automatic candidate has a line component"), Preview))
	{
		State->Test->TestTrue(TEXT("The automatic candidate lines are registered and visible"), Preview->IsRegistered() && Preview->IsVisible());
		const FVector Offset(0.0, 0.0, Actor->DrawSettings.WorldZOffset
			+ (Actor->bOverlayActiveNetworkInPreview ? Actor->CandidatePreviewHeight : 0.0f));
		int32 MatchingLanes = 0;
		int32 ExpectedSegments = 0;
		int32 DrawnSegments = 0;
		const FZoneGraphStorage& Comparison = State->Stage == 0 ? State->ExpectedCandidate : State->CombinedCandidate;
		for (const FZoneLaneData& Lane : Comparison.Lanes)
		{
			if (Lane.ZoneIndex != State->ZoneIndex || Lane.StartEntryId != State->EntryIndex || Lane.SourceSlotIndex != State->SlotIndex)
			{
				continue;
			}
			++MatchingLanes;
			for (int32 PointIndex = Lane.PointsBegin + 1; PointIndex < Lane.PointsEnd; ++PointIndex)
			{
				const FVector Start = Comparison.LanePoints[PointIndex - 1] + Offset;
				const FVector End = Comparison.LanePoints[PointIndex] + Offset;
				++ExpectedSegments;
				if (Preview->BatchedLines.ContainsByPredicate([&Start, &End](const FBatchedLine& Line)
				{
					return Line.Start.Equals(Start, 0.1) && Line.End.Equals(End, 0.1);
				}))
				{
					++DrawnSegments;
				}
			}
		}
		if (State->Stage == 0)
		{
			State->Test->TestTrue(TEXT("The edited live lane has candidate geometry"), ExpectedSegments > 0);
			State->Test->TestEqual(TEXT("Every edited lane segment is drawn from the candidate"), DrawnSegments, ExpectedSegments);
		}
		else
		{
			const bool bHasDisabledLane = State->ExpectedCandidate.Lanes.ContainsByPredicate([this](const FZoneLaneData& Lane)
			{
				return Lane.ZoneIndex == State->ZoneIndex && Lane.StartEntryId == State->EntryIndex && Lane.SourceSlotIndex == State->SlotIndex;
			});
			State->Test->TestFalse(TEXT("The disabled slot has no candidate paths"), bHasDisabledLane);
			State->Test->TestTrue(TEXT("Disabling the slot removes previously drawn lane segments"), MatchingLanes > 0 && DrawnSegments < ExpectedSegments);
		}
		UE_LOG(LogTemp, Display, TEXT("RoadEdit automatic preview: stage=%d zone=%d entry=%d slot=%d candidate-lanes=%d lane-segments=%d/%d"),
			State->Stage, State->ZoneIndex, State->EntryIndex, State->SlotIndex, State->ExpectedCandidate.Lanes.Num(), DrawnSegments, ExpectedSegments);
	}
	if (State->Stage == 0 && Actor->LastDraftValidation.bSucceeded && Actor->LastDraftValidation.bPreviewDrawn)
	{
		const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
		UZGVizEdgeListWidget* Panel = PanelProperty != nullptr ? Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
		UVerticalBox* Content = Panel != nullptr ? Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox"))) : nullptr;
		UZGVizLaneRowWidget* Row = nullptr;
		if (Content != nullptr)
		{
			for (int32 Index = 0; Index < Content->GetChildrenCount(); ++Index)
			{
				UZGVizLaneRowWidget* Candidate = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(Index));
				if (Candidate != nullptr && Candidate->GetSlotIndex() == State->SlotIndex)
				{
					Row = Candidate;
					break;
				}
			}
		}
		TArray<FZoneShapeSnapshot> DisabledSnapshots = State->OriginalSnapshots;
		FZoneShapeSnapshot* Snapshot = DisabledSnapshots.FindByPredicate([this](const FZoneShapeSnapshot& Entry)
		{
			return Entry.ZoneIndex == State->ZoneIndex;
		});
		FZoneGraphStorage DisabledCandidate;
		DisabledCandidate.DataHandle = State->OriginalStorage.DataHandle;
		FString Error;
		if (State->Test->TestNotNull(TEXT("The live lane row survives the first preview"), Row)
			&& State->Test->TestNotNull(TEXT("The disabled lane has a source snapshot"), Snapshot)
			&& State->Test->TestTrue(TEXT("The disabled lane can be built independently"), Snapshot->SetSlotTurnMaskForEntry(State->EntryIndex, State->SlotIndex, 0))
			&& State->Test->TestTrue(TEXT("The disabled candidate rebuild succeeds"), FRoadNetworkRebuilder::TryRebuild(DisabledSnapshots, DisabledCandidate, Error))
			&& State->Test->TestTrue(TEXT("The UI can disable all turns"), UE::TrafficSim::Tests::SetTurnMaskAsUser(Row, 0)))
		{
			State->CombinedCandidate = MoveTemp(State->ExpectedCandidate);
			State->ExpectedCandidate = MoveTemp(DisabledCandidate);
			State->Stage = 1;
			State->Deadline = FPlatformTime::Seconds() + 10.0;
			return false;
		}
	}
	State->Test->TestTrue(FString::Printf(TEXT("The live world reaches draft editing: %s"), *Control->LastError),
		Control->Phase == ERoadTrafficEditPhase::DraftEditing);
	UMassEntitySubsystem* Entities = World->GetSubsystem<UMassEntitySubsystem>();
	if (State->Test->TestNotNull(TEXT("Live Mass entities remain available"), Entities))
	{
		FMassEntityManager& EntityManager = Entities->GetMutableEntityManager();
		State->Test->TestFalse(TEXT("The live frame clears the test vehicle"), EntityManager.IsEntityValid(State->Vehicle));
		State->Test->TestFalse(TEXT("The live frame clears the test spawn point"), EntityManager.IsEntityValid(State->SpawnPoint));
	}
	UTextBlock* TrafficStatus = Cast<UTextBlock>(Editor->GetWidgetFromName(TEXT("TrafficStatusText")));
	if (State->Test->TestNotNull(TEXT("The live toolbar exposes traffic status"), TrafficStatus))
	{
		State->Test->TestTrue(TEXT("The live toolbar reports cleanup"), TrafficStatus->GetText().ToString().Contains(TEXT("已清理")));
	}
	State->Test->TestTrue(TEXT("The active graph remains unchanged"),
		FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&State->OriginalStorage, &Data->GetStorage(), 0));
	const TArray<FZoneShapeSnapshot>& CurrentSnapshots = Data->GetShapeSnapshots();
	bool bSameSnapshots = State->OriginalSnapshots.Num() == CurrentSnapshots.Num();
	for (int32 Index = 0; bSameSnapshots && Index < CurrentSnapshots.Num(); ++Index)
	{
		bSameSnapshots = FZoneShapeSnapshot::StaticStruct()->CompareScriptStruct(&State->OriginalSnapshots[Index], &CurrentSnapshots[Index], 0);
	}
	State->Test->TestTrue(TEXT("The live edits do not change the active snapshots"), bSameSnapshots);
	UButton* Apply = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PublishButton")));
	if (State->Test->TestNotNull(TEXT("Live editor exposes Apply"), Apply))
	{
		State->Test->TestTrue(TEXT("Apply is available after cleanup"), Apply->GetIsEnabled());
		Apply->OnClicked.Broadcast();
		State->Test->TestFalse(FString::Printf(TEXT("Live draft applied: %s"), *Actor->LastRebuildError), Actor->HasPendingZoneGraphEdits());
		State->Test->TestTrue(TEXT("Published graph invalidates old lane handles"),
			State->OriginalStorage.DataHandle != Data->GetStorage().DataHandle);
		State->ExpectedCandidate.DataHandle = Data->GetStorage().DataHandle;
		State->Test->TestTrue(TEXT("Published graph matches the independently rebuilt candidate"),
			FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&State->ExpectedCandidate, &Data->GetStorage(), 0));
	}
	State->Test->TestTrue(TEXT("The live editor can close"), Actor->CloseRoadEditor());
	State->Test->TestFalse(TEXT("Closing does not bypass the traffic publication guard"), Actor->RebuildAndApplyZoneGraph());
	UE_LOG(LogTemp, Display, TEXT("RoadEdit active-world smoke: map=%s phase=%d error=%s"),
		*World->GetMapName(), static_cast<int32>(Control->Phase), *Control->LastError);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveRoadEditorSmokeTest,
	"TrafficSim.RoadEdit.ActiveWorldRoadEditorSmoke",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FActiveRoadEditorSmokeTest::RunTest(const FString& Parameters)
{
	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Game && Context.World() != nullptr)
		{
			World = Context.World();
			break;
		}
	}
	if (!TestNotNull(TEXT("An active standalone game world exists"), World)) return false;
	FString ExpectedMap;
	if (FParse::Value(FCommandLine::Get(), TEXT("RoadEditExpectedMap="), ExpectedMap))
	{
		if (!TestTrue(TEXT("The requested test map is active"), World->GetMapName().Contains(ExpectedMap))) return false;
	}
	AZoneGraphData* Data = nullptr;
	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (Data != nullptr)
		{
			AddError(TEXT("The active world has more than one ZoneGraph data set."));
			return false;
		}
		Data = *It;
	}
	AZoneGraphDrawActor* Actor = nullptr;
	for (TActorIterator<AZoneGraphDrawActor> It(World); It; ++It)
	{
		Actor = *It;
		break;
	}
	URoadTrafficEditSubsystem* Control = World->GetSubsystem<URoadTrafficEditSubsystem>();
	UMassEntitySubsystem* Entities = World->GetSubsystem<UMassEntitySubsystem>();
	if (!TestNotNull(TEXT("The active level has ZoneGraph data"), Data)
		|| !TestNotNull(TEXT("The active level has a drawing actor"), Actor)
		|| !TestNotNull(TEXT("The active level has traffic control"), Control)
		|| !TestNotNull(TEXT("The active level has Mass entities"), Entities)
		|| !TestTrue(TEXT("The active graph contains shape snapshots"), !Data->GetShapeSnapshots().IsEmpty())
		|| !TestTrue(TEXT("The active level opens the road editor"), Actor->OpenRoadEditor())) return false;
	const FObjectPropertyBase* WidgetProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("RoadEditorWidget"));
	UZGVizOverlayWidget* Editor = WidgetProperty != nullptr ? Cast<UZGVizOverlayWidget>(WidgetProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (!TestNotNull(TEXT("The active level creates its editor widget"), Editor)) return false;
	const TSharedRef<SWidget> SlateWidget = Editor->TakeWidget();
	UButton* Prepare = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PrepareTrafficButton")));
	UButton* Publish = Cast<UButton>(Editor->GetWidgetFromName(TEXT("PublishButton")));
	UButton* Start = Cast<UButton>(Editor->GetWidgetFromName(TEXT("StartButton")));
	if (!TestNotNull(TEXT("The active toolbar has a traffic preparation button"), Prepare)
		|| !TestNotNull(TEXT("The active toolbar has a publish button"), Publish)
		|| !TestNotNull(TEXT("The active toolbar has a start button"), Start)) return false;
	TestFalse(TEXT("Publication remains disabled in the active level"), Publish->GetIsEnabled());
	TestFalse(TEXT("Starting traffic remains disabled in the active level"), Start->GetIsEnabled());

	TSharedRef<FActiveRoadEditorTestState> State = MakeShared<FActiveRoadEditorTestState>();
	State->Test = this;
	State->World = World;
	State->Data = Data;
	State->Actor = Actor;
	State->Control = Control;
	State->Editor = Editor;
	State->OriginalStorage = Data->GetStorage();
	State->OriginalSnapshots = Data->GetShapeSnapshots();
	const bool bBaselineValid = Actor->ValidateZoneGraphEditDraft();
	UE_LOG(LogTemp, Display, TEXT("RoadEdit active-world baseline: valid=%d error=%s"), bBaselineValid, *Actor->LastDraftValidation.Error);
	if (!TestTrue(TEXT("The active level's baseline candidate validates"), bBaselineValid))
	{
		AddError(Actor->LastDraftValidation.Error);
		return false;
	}

	int32 SelectedZone = INDEX_NONE;
	FZGVisualizeEdgeEntry SelectedEdge;
	FZGVisualizeSlotEntry SelectedSlot;
	bool bFoundSparseSlot = false;
	for (const FZoneShapeSnapshot& Snapshot : State->OriginalSnapshots)
	{
		if (Snapshot.ShapeType != FZoneShapeType::Polygon)
		{
			continue;
		}
		TArray<FZGVisualizeEdgeEntry> Edges;
		if (!Actor->GetEditingZoneEdges(Snapshot.ZoneIndex, Edges))
		{
			continue;
		}
		for (const FZGVisualizeEdgeEntry& Edge : Edges)
		{
			for (const FZGVisualizeSlotEntry& Slot : Edge.Slots)
			{
				if (SelectedZone == INDEX_NONE || (!Slot.bConfigured && (!bFoundSparseSlot || Slot.SlotIndex > SelectedSlot.SlotIndex)))
				{
					SelectedZone = Snapshot.ZoneIndex;
					SelectedEdge = Edge;
					SelectedSlot = Slot;
					bFoundSparseSlot = !Slot.bConfigured;
				}
			}
		}
	}
	if (!TestTrue(TEXT("The active level has an editable incoming lane"), SelectedZone != INDEX_NONE)) return false;
	if (ExpectedMap.Contains(TEXT("L_House_2F")))
	{
		TestTrue(TEXT("The legacy test map exposes its unconfigured incoming lanes"), bFoundSparseSlot);
	}
	if (!TestTrue(TEXT("The active entry opens its lane panel"), Actor->SelectEdge(SelectedZone, SelectedEdge.EdgeIndex))) return false;
	const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
	UZGVizEdgeListWidget* Panel = PanelProperty != nullptr ? Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (!TestNotNull(TEXT("The active lane panel exists"), Panel)) return false;
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	if (!TestNotNull(TEXT("The active panel contains lane rows"), Content)) return false;
	UZGVizLaneRowWidget* Row = nullptr;
	for (int32 ChildIndex = 0; ChildIndex < Content->GetChildrenCount(); ++ChildIndex)
	{
		UZGVizLaneRowWidget* Candidate = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(ChildIndex));
		if (Candidate != nullptr && Candidate->GetSlotIndex() == SelectedSlot.SlotIndex)
		{
			Row = Candidate;
			break;
		}
	}
	if (!TestNotNull(TEXT("The active lane row has turn controls"), Row)) return false;
	const int32 DisplayedMask = UE::TrafficSim::Tests::GetDisplayedTurnMask(Row);
	if (!SelectedSlot.bConfigured)
	{
		TestEqual(TEXT("An automatic live lane shows the connected directions"), DisplayedMask, SelectedSlot.ConnectedTurns);
	}
	const int32 NewMask = DisplayedMask == 3 ? 13 : 3;
	if (!TestTrue(TEXT("The live row can select a combined mask"), UE::TrafficSim::Tests::SetTurnMaskAsUser(Row, NewMask))) return false;
	if (!TestTrue(TEXT("The live lane selector stages a draft"), Actor->HasPendingZoneGraphEdits())) return false;
	TArray<FZGVisualizeEdgeEntry> DraftEdges;
	if (!TestTrue(TEXT("The live draft exposes its lane rows"), Actor->GetEditingZoneEdges(SelectedZone, DraftEdges))) return false;
	const FZGVisualizeEdgeEntry* DraftEdge = DraftEdges.FindByPredicate([&SelectedEdge](const FZGVisualizeEdgeEntry& Edge)
	{
		return Edge.EdgeIndex == SelectedEdge.EdgeIndex;
	});
	if (!TestNotNull(TEXT("The edited live entry remains available"), DraftEdge)) return false;
	for (const FZGVisualizeSlotEntry& OriginalSlot : SelectedEdge.Slots)
	{
		const FZGVisualizeSlotEntry* DraftSlot = DraftEdge->Slots.FindByPredicate([&OriginalSlot](const FZGVisualizeSlotEntry& Slot)
		{
			return Slot.SlotIndex == OriginalSlot.SlotIndex;
		});
		if (!TestNotNull(TEXT("Every live physical slot remains visible"), DraftSlot)) return false;
		if (OriginalSlot.SlotIndex == SelectedSlot.SlotIndex)
		{
			TestTrue(TEXT("The selected live lane is configured"), DraftSlot->bConfigured);
			TestEqual(TEXT("The selected live lane stores the requested mask"), DraftSlot->AllowedTurns, NewMask);
		}
		else
		{
			TestEqual(TEXT("Other live lanes retain their configured state"), DraftSlot->bConfigured, OriginalSlot.bConfigured);
		}
	}
	UE_LOG(LogTemp, Display, TEXT("RoadEdit active-world UI draft: zone=%d entry=%d slot=%d mask=%d"),
		SelectedZone, SelectedEdge.EdgeIndex, SelectedSlot.SlotIndex, NewMask);
	State->ZoneIndex = SelectedZone;
	State->EntryIndex = SelectedEdge.EdgeIndex;
	State->SlotIndex = SelectedSlot.SlotIndex;
	TArray<FZoneShapeSnapshot> ExpectedSnapshots = State->OriginalSnapshots;
	FZoneShapeSnapshot* ExpectedSnapshot = ExpectedSnapshots.FindByPredicate([SelectedZone](const FZoneShapeSnapshot& Snapshot)
	{
		return Snapshot.ZoneIndex == SelectedZone;
	});
	if (!TestNotNull(TEXT("The edited live zone has a source snapshot"), ExpectedSnapshot)
		|| !TestTrue(TEXT("The expected source slot can be changed"), ExpectedSnapshot->SetSlotTurnMaskForEntry(SelectedEdge.EdgeIndex, SelectedSlot.SlotIndex, NewMask)))
	{
		return false;
	}
	State->ExpectedCandidate.DataHandle = State->OriginalStorage.DataHandle;
	FString ExpectedError;
	if (!TestTrue(TEXT("The independently constructed candidate rebuild succeeds"),
		FRoadNetworkRebuilder::TryRebuild(ExpectedSnapshots, State->ExpectedCandidate, ExpectedError)))
	{
		AddError(ExpectedError);
		return false;
	}
	TestFalse(TEXT("The UI preview is deferred until the next real frame"), Actor->LastDraftValidation.bHasResult);

	FMassEntityManager& EntityManager = Entities->GetMutableEntityManager();
	TArray<const UScriptStruct*> VehicleFragments{ FMassVehicleMovementFragment::StaticStruct() };
	State->Vehicle = EntityManager.CreateEntity(EntityManager.CreateArchetype(VehicleFragments));
	FMassVehicleMovementFragment& Movement = EntityManager.GetFragmentDataChecked<FMassVehicleMovementFragment>(State->Vehicle);
	Movement.VehID = TEXT("RoadEditSmokeVehicle");
	UE::ZoneGraph::Query::CalculateLocationAlongLane(Data->GetStorage(), 0, 100.0f, Movement.LaneLocation);
	TArray<const UScriptStruct*> SpawnFragments{ FMassSpawnPointFragment::StaticStruct() };
	State->SpawnPoint = EntityManager.CreateEntity(EntityManager.CreateArchetype(SpawnFragments));
	Prepare->OnClicked.Broadcast();
	if (!TestTrue(FString::Printf(TEXT("The live UI accepts traffic preparation: %s"), *Control->LastError),
		Control->Phase == ERoadTrafficEditPhase::Preparing || Control->Phase == ERoadTrafficEditPhase::DraftEditing)) return false;
	State->Deadline = FPlatformTime::Seconds() + 10.0;
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForActiveRoadEditorCleanup(State));
	return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FWaitForActivePanelPreview, TSharedRef<FActivePanelPreviewState>, State);

bool FWaitForActivePanelPreview::Update()
{
	AZoneGraphData* Data = State->Data.Get();
	AZoneGraphDrawActor* Actor = State->Actor.Get();
	UZGVizEdgeListWidget* Panel = State->Panel.Get();
	if (Data == nullptr || Actor == nullptr || Panel == nullptr)
	{
		State->Test->AddError(TEXT("The active graph or lane panel was destroyed while waiting for the preview."));
		return true;
	}
	if (!Actor->LastDraftValidation.bHasResult && FPlatformTime::Seconds() < State->Deadline)
	{
		return false;
	}
	State->Test->TestFalse(TEXT("The standalone lane panel does not require the road-editor toolbar"), Actor->IsRoadEditorOpen());
	State->Test->TestTrue(TEXT("The standalone panel automatically validates the edit"),
		Actor->LastDraftValidation.bHasResult && Actor->LastDraftValidation.bSucceeded);
	State->Test->TestTrue(TEXT("The standalone panel automatically draws the candidate"), Actor->LastDraftValidation.bPreviewDrawn);
	State->Test->TestEqual(TEXT("The preview has the independently rebuilt lane count"),
		Actor->LastDraftValidation.LaneCount, State->ExpectedCandidate.Lanes.Num());
	const UTextBlock* Title = Cast<UTextBlock>(Panel->GetWidgetFromName(TEXT("TitleText")));
	if (State->Test->TestNotNull(TEXT("The standalone panel has a title"), Title))
	{
		State->Test->TestTrue(TEXT("The title identifies the unpublished preview"), Title->GetText().ToString().Contains(TEXT("草稿预览")));
	}
	const FObjectPropertyBase* PreviewProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
	const ULineBatchComponent* Preview = PreviewProperty != nullptr
		? Cast<ULineBatchComponent>(PreviewProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (State->Test->TestNotNull(TEXT("The standalone candidate has a line component"), Preview))
	{
		const FVector Offset(0.0, 0.0, Actor->DrawSettings.WorldZOffset
			+ (Actor->bOverlayActiveNetworkInPreview ? Actor->CandidatePreviewHeight : 0.0f));
		int32 OldSegments = 0;
		int32 RemovedSegments = 0;
		for (const FZoneLaneData& Lane : State->OriginalStorage.Lanes)
		{
			if (Lane.ZoneIndex != 0 || Lane.StartEntryId != 2 || Lane.SourceSlotIndex != 2) continue;
			for (int32 PointIndex = Lane.PointsBegin + 1; PointIndex < Lane.PointsEnd; ++PointIndex)
			{
				const FVector Start = State->OriginalStorage.LanePoints[PointIndex - 1] + Offset;
				const FVector End = State->OriginalStorage.LanePoints[PointIndex] + Offset;
				++OldSegments;
				if (!Preview->BatchedLines.ContainsByPredicate([&Start, &End](const FBatchedLine& Line)
				{
					return Line.Start.Equals(Start, 0.1) && Line.End.Equals(End, 0.1);
				})) ++RemovedSegments;
			}
		}
		State->Test->TestTrue(TEXT("The disabled slot removes its old visible connection segments"), OldSegments > 0 && RemovedSegments > 0);
		UE_LOG(LogTemp, Display, TEXT("RoadEdit standalone panel preview: old-segments=%d removed=%d candidate-lanes=%d"),
			OldSegments, RemovedSegments, State->ExpectedCandidate.Lanes.Num());
	}
	State->Test->TestTrue(TEXT("The preview does not publish to the active graph"),
		FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&State->OriginalStorage, &Data->GetStorage(), 0));
	State->Test->TestTrue(TEXT("The standalone draft can be discarded"), Actor->DiscardZoneGraphEditDraft());
	Actor->ClearSelection();
	Actor->SetVisualizationEnabled(State->bWasVisualizationEnabled);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActivePanelPreviewTest,
	"TrafficSim.RoadEdit.ActiveWorldStandalonePanelPreview",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FActivePanelPreviewTest::RunTest(const FString& Parameters)
{
	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Game && Context.World() != nullptr)
		{
			World = Context.World();
			break;
		}
	}
	if (!TestNotNull(TEXT("A standalone game world exists"), World)
		|| !TestTrue(TEXT("The screenshot test map is active"), World->GetMapName().Contains(TEXT("L_House_2F")))) return false;
	AZoneGraphData* Data = nullptr;
	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (Data != nullptr)
		{
			AddError(TEXT("The test map has more than one ZoneGraph data set."));
			return false;
		}
		Data = *It;
	}
	AZoneGraphDrawActor* Actor = nullptr;
	for (TActorIterator<AZoneGraphDrawActor> It(World); It; ++It) { Actor = *It; break; }
	if (!TestNotNull(TEXT("The map has graph data"), Data) || !TestNotNull(TEXT("The map has a visualization actor"), Actor)) return false;
	TSharedRef<FActivePanelPreviewState> State = MakeShared<FActivePanelPreviewState>();
	State->Test = this;
	State->Data = Data;
	State->Actor = Actor;
	State->OriginalStorage = Data->GetStorage();
	State->bWasVisualizationEnabled = Actor->IsVisualizationEnabled();
	if (State->bWasVisualizationEnabled && !TestTrue(TEXT("Visualization can be stopped"), Actor->SetVisualizationEnabled(false))) return false;
	UE_LOG(LogTemp, Display, TEXT("RoadEdit legacy panel: actor=%s auto-preview=%d show-preview=%d overlay=%d"),
		*Actor->GetName(), Actor->bAutoPreviewPanelEdits, Actor->bShowCandidatePreviewOnValidation, Actor->bOverlayActiveNetworkInPreview);
	Actor->ScanIntersectionsInView();
	if (!TestFalse(TEXT("The legacy scan did not explicitly enable visualization"), Actor->IsVisualizationEnabled())
		|| !TestTrue(TEXT("Automatic panel preview is enabled"), Actor->bAutoPreviewPanelEdits)
		|| !TestTrue(TEXT("Candidate drawing is enabled"), Actor->bShowCandidatePreviewOnValidation)
		|| !TestFalse(TEXT("The toolbar is not open"), Actor->IsRoadEditorOpen())
		|| !TestTrue(TEXT("The screenshot's edge can be selected"), Actor->SelectEdge(0, 2))) return false;
	const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
	UZGVizEdgeListWidget* Panel = PanelProperty != nullptr ? Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (!TestNotNull(TEXT("The lane panel exists"), Panel)) return false;
	State->Panel = Panel;
	UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
	UZGVizLaneRowWidget* Row = nullptr;
	if (Content != nullptr)
	{
		for (int32 Index = 0; Index < Content->GetChildrenCount(); ++Index)
		{
			UZGVizLaneRowWidget* Candidate = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(Index));
			if (Candidate != nullptr && Candidate->GetSlotIndex() == 2) { Row = Candidate; break; }
		}
	}
	TArray<FZoneShapeSnapshot> ExpectedSnapshots = Data->GetShapeSnapshots();
	FZoneShapeSnapshot* Snapshot = ExpectedSnapshots.FindByPredicate([](const FZoneShapeSnapshot& Entry) { return Entry.ZoneIndex == 0; });
	State->ExpectedCandidate.DataHandle = State->OriginalStorage.DataHandle;
	FString Error;
	if (!TestNotNull(TEXT("The screenshot's lane row exists"), Row)
		|| !TestNotNull(TEXT("The screenshot's source snapshot exists"), Snapshot)
		|| !TestTrue(TEXT("The expected slot can be disabled"), Snapshot->SetSlotTurnMaskForEntry(2, 2, 0))
		|| !TestTrue(TEXT("The expected candidate rebuild succeeds"), FRoadNetworkRebuilder::TryRebuild(ExpectedSnapshots, State->ExpectedCandidate, Error))
		|| !TestTrue(TEXT("The UI can disable all turns"), UE::TrafficSim::Tests::SetTurnMaskAsUser(Row, 0))) return false;
	TestFalse(TEXT("The automatic preview waits for the next frame"), Actor->LastDraftValidation.bHasResult);
	State->Deadline = FPlatformTime::Seconds() + 10.0;
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForActivePanelPreview(State));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveRoadEditorProfileGeometryTest,
	"TrafficSim.RoadEdit.ActiveWorldProfileGeometry",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FActiveRoadEditorProfileGeometryTest::RunTest(const FString& Parameters)
{
	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Game && Context.World() != nullptr)
		{
			World = Context.World();
			break;
		}
	}
	if (!TestNotNull(TEXT("An active standalone game world exists"), World)) return false;
	FString ExpectedMap;
	if (FParse::Value(FCommandLine::Get(), TEXT("RoadEditExpectedMap="), ExpectedMap)
		&& !TestTrue(TEXT("The requested test map is active"), World->GetMapName().Contains(ExpectedMap))) return false;
	AZoneGraphData* Data = nullptr;
	for (TActorIterator<AZoneGraphData> It(World); It; ++It)
	{
		if (Data != nullptr)
		{
			AddError(TEXT("The active world has more than one ZoneGraph data set."));
			return false;
		}
		Data = *It;
	}
	AZoneGraphDrawActor* Actor = nullptr;
	for (TActorIterator<AZoneGraphDrawActor> It(World); It; ++It)
	{
		Actor = *It;
		break;
	}
	if (!TestNotNull(TEXT("The active level has ZoneGraph data"), Data)
		|| !TestNotNull(TEXT("The active level has a drawing actor"), Actor)
		|| !TestTrue(TEXT("The road editor opens"), Actor->OpenRoadEditor())) return false;
	ON_SCOPE_EXIT
	{
		Actor->DiscardZoneGraphEditDraft();
		Actor->CloseRoadEditor();
	};

	const FZoneGraphStorage OriginalStorage = Data->GetStorage();
	const TArray<FZoneShapeSnapshot> OriginalSnapshots = Data->GetShapeSnapshots();
	int32 SelectedSnapshot = INDEX_NONE;
	int32 SelectedEntry = INDEX_NONE;
	int32 ConnectedRoad = INDEX_NONE;
	for (int32 SnapshotIndex = 0; SnapshotIndex < OriginalSnapshots.Num(); ++SnapshotIndex)
	{
		const FZoneShapeSnapshot& Snapshot = OriginalSnapshots[SnapshotIndex];
		UE_LOG(LogTemp, Display, TEXT("RoadEdit profile geometry: snapshot=%d zone=%d shape=%d points=%d"),
			SnapshotIndex, Snapshot.ZoneIndex, static_cast<int32>(Snapshot.ShapeType), Snapshot.Points.Num());
		for (int32 PointIndex = 0; PointIndex < Snapshot.Points.Num(); ++PointIndex)
		{
			if (Snapshot.LaneProfiles.IsValidIndex(PointIndex) && Snapshot.Points[PointIndex].Type == FZoneShapePointType::LaneProfile)
			{
				const FZoneLaneProfile& Profile = Snapshot.LaneProfiles[PointIndex];
				UE_LOG(LogTemp, Display, TEXT("RoadEdit profile geometry: entry=%d profile=%s width=%.2f tangent=%.2f reverse=%d"),
					PointIndex, *Profile.Name.ToString(), Profile.GetLanesTotalWidth(), Snapshot.Points[PointIndex].TangentLength,
					Snapshot.Points[PointIndex].bReverseLaneProfile);
				int32 MatchingRoad = INDEX_NONE;
				if (Snapshot.ShapeType == FZoneShapeType::Polygon && Snapshot.AdjustedPoints.IsValidIndex(PointIndex))
				{
					const FVector EntryPosition = Snapshot.Transform.TransformPosition(Snapshot.AdjustedPoints[PointIndex].Position);
					for (int32 RoadIndex = 0; RoadIndex < OriginalSnapshots.Num(); ++RoadIndex)
					{
						const FZoneShapeSnapshot& Road = OriginalSnapshots[RoadIndex];
						if (Road.ShapeType != FZoneShapeType::Spline || Road.AdjustedPoints.Num() < 2) continue;
						for (const int32 EndIndex : { 0, Road.AdjustedPoints.Num() - 1 })
						{
							if (FVector::DistSquared(EntryPosition, Road.Transform.TransformPosition(Road.AdjustedPoints[EndIndex].Position)) <= FMath::Square(5.0))
							{
								MatchingRoad = RoadIndex;
								break;
							}
						}
						if (MatchingRoad != INDEX_NONE) break;
					}
				}
				if (Snapshot.ShapeType == FZoneShapeType::Polygon && Snapshot.ZoneIndex != INDEX_NONE
					&& (SelectedSnapshot == INDEX_NONE || (ConnectedRoad == INDEX_NONE && MatchingRoad != INDEX_NONE)))
				{
					SelectedSnapshot = SnapshotIndex;
					SelectedEntry = PointIndex;
					ConnectedRoad = MatchingRoad;
				}
			}
		}
	}
	if (!TestTrue(TEXT("The active level has an editable profile entry"), SelectedSnapshot != INDEX_NONE)) return false;
	const FZoneShapeSnapshot& Original = OriginalSnapshots[SelectedSnapshot];
	const FZoneLaneProfile& OriginalProfile = Original.LaneProfiles[SelectedEntry];
	const TArray<FZoneLaneProfile>& Profiles = GetDefault<UZoneGraphSettings>()->GetLaneProfiles();
	const FZoneLaneProfile* Replacement = nullptr;
	float BestWidthDifference = TNumericLimits<float>::Max();
	for (const FZoneLaneProfile& Profile : Profiles)
	{
		const float Difference = Profile.GetLanesTotalWidth() - OriginalProfile.GetLanesTotalWidth();
		FZoneLaneProfile ReversedProfile = Profile;
		ReversedProfile.ReverseLanes();
		if (Profile.ID != OriginalProfile.ID && Profile.Lanes == ReversedProfile.Lanes && Profile.Lanes.Num() >= 2
			&& Difference > 100.0f && Difference < BestWidthDifference)
		{
			Replacement = &Profile;
			BestWidthDifference = Difference;
		}
	}
	if (!TestNotNull(TEXT("A wider symmetric profile is available"), Replacement)) return false;
	if (!TestTrue(TEXT("The profile change is staged"), Actor->SetEdgeLaneProfile(Original.ZoneIndex, SelectedEntry, Replacement->ID))) return false;
	if (!TestTrue(TEXT("The edited profile candidate validates"), Actor->ValidateZoneGraphEditDraft()))
	{
		AddError(Actor->LastDraftValidation.Error);
		return false;
	}
	const FArrayProperty* DraftProperty = FindFProperty<FArrayProperty>(AZoneGraphDrawActor::StaticClass(), TEXT("EditDraftSnapshots"));
	const TArray<FZoneShapeSnapshot>* Draft = DraftProperty != nullptr
		? DraftProperty->ContainerPtrToValuePtr<TArray<FZoneShapeSnapshot>>(Actor) : nullptr;
	if (!TestNotNull(TEXT("The profile draft is available"), Draft) || !Draft->IsValidIndex(SelectedSnapshot)) return false;
	const FZoneShapeSnapshot& Edited = (*Draft)[SelectedSnapshot];
	const FZoneShapePoint& Point = Edited.AdjustedPoints[SelectedEntry];
	TestTrue(TEXT("The selected entry uses the chosen profile"), Edited.LaneProfiles[SelectedEntry].ID == Replacement->ID);
	if (ConnectedRoad != INDEX_NONE)
	{
		TestTrue(TEXT("The connected road receives the chosen profile"), (*Draft)[ConnectedRoad].LaneProfiles[0].ID == Replacement->ID);
	}
	TestEqual(TEXT("The profile controls the adjusted half-width"), Point.TangentLength, Replacement->GetLanesTotalWidth() * 0.5f);
	FZoneGraphStorage Candidate;
	Candidate.DataHandle = OriginalStorage.DataHandle;
	FString Error;
	if (!TestTrue(TEXT("The edited candidate can be rebuilt for geometry inspection"), FRoadNetworkRebuilder::TryRebuild(*Draft, Candidate, Error)))
	{
		AddError(Error);
		return false;
	}
	if (!TestTrue(TEXT("The edited intersection exists"), Candidate.Zones.IsValidIndex(Original.ZoneIndex))) return false;
	const FZoneData& Zone = Candidate.Zones[Original.ZoneIndex];
	const FObjectPropertyBase* PreviewProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
	ULineBatchComponent* Preview = PreviewProperty != nullptr
		? Cast<ULineBatchComponent>(PreviewProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (!TestTrue(TEXT("The live profile candidate is drawn"), Actor->LastDraftValidation.bPreviewDrawn)
		|| !TestNotNull(TEXT("The live candidate line component exists"), Preview)) return false;
	TestTrue(TEXT("The live candidate line component is registered and visible"), Preview->IsRegistered() && Preview->IsVisible());
	const FObjectPropertyBase* ActiveProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("NetworkLineBatch"));
	ULineBatchComponent* ActiveLines = ActiveProperty != nullptr
		? Cast<ULineBatchComponent>(ActiveProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	if (!TestNotNull(TEXT("The live active line component exists"), ActiveLines)) return false;
	TestEqual(TEXT("The live active line visibility follows comparison mode"), ActiveLines->IsVisible(), Actor->bOverlayActiveNetworkInPreview);
	const FVector PreviewOffset(0.0, 0.0, Actor->DrawSettings.WorldZOffset
		+ (Actor->bOverlayActiveNetworkInPreview ? Actor->CandidatePreviewHeight : 0.0f));
	const int32 BoundaryCount = Zone.BoundaryPointsEnd - Zone.BoundaryPointsBegin;
	TArray<const FBatchedLine*> RenderedBoundary;
	for (const FBatchedLine& Line : Preview->BatchedLines)
	{
		if (Line.BatchID == FZGVisualizeBatchID::ForZone(Original.ZoneIndex))
		{
			RenderedBoundary.Add(&Line);
		}
	}
	UE_LOG(LogTemp, Display, TEXT("RoadEdit profile preview: zone=%d stored-segments=%d rendered-segments=%d offset=%.2fcm active-visible=%d comparison=%d"),
		Original.ZoneIndex, BoundaryCount, RenderedBoundary.Num(), PreviewOffset.Z, ActiveLines->IsVisible(), Actor->bOverlayActiveNetworkInPreview);
	TestEqual(TEXT("The live candidate draws exactly its stored intersection boundary"), RenderedBoundary.Num(), BoundaryCount);
	for (int32 Index = 0; Index < FMath::Min(BoundaryCount, RenderedBoundary.Num()); ++Index)
	{
		const FVector Start = Candidate.BoundaryPoints[Zone.BoundaryPointsBegin + Index] + PreviewOffset;
		const FVector End = Candidate.BoundaryPoints[Zone.BoundaryPointsBegin + (Index + 1) % BoundaryCount] + PreviewOffset;
		TestTrue(FString::Printf(TEXT("The live candidate boundary segment %d preserves its stored endpoints"), Index),
			RenderedBoundary[Index]->Start.Equals(Start) && RenderedBoundary[Index]->End.Equals(End));
	}
	const FVector Left = Edited.Transform.TransformPosition(Point.GetLaneProfileLeft());
	const FVector Right = Edited.Transform.TransformPosition(Point.GetLaneProfileRight());
	double LeftDistance = TNumericLimits<double>::Max();
	double RightDistance = TNumericLimits<double>::Max();
	for (int32 Index = Zone.BoundaryPointsBegin; Index < Zone.BoundaryPointsEnd; ++Index)
	{
		LeftDistance = FMath::Min(LeftDistance, FVector::Dist(Left, Candidate.BoundaryPoints[Index]));
		RightDistance = FMath::Min(RightDistance, FVector::Dist(Right, Candidate.BoundaryPoints[Index]));
	}
	UE_LOG(LogTemp, Display, TEXT("RoadEdit profile geometry: map=%s zone=%d entry=%d before=%s %.2fcm after=%s %.2fcm boundary=%.2fcm endpoint-errors=%.4f/%.4fcm"),
		*World->GetMapName(), Original.ZoneIndex, SelectedEntry, *OriginalProfile.Name.ToString(), OriginalProfile.GetLanesTotalWidth(),
		*Replacement->Name.ToString(), Replacement->GetLanesTotalWidth(), FVector::Dist(Left, Right), LeftDistance, RightDistance);
	if (ConnectedRoad != INDEX_NONE)
	{
		const int32 RoadZone = OriginalSnapshots[ConnectedRoad].ZoneIndex;
		const auto CountLinks = [RoadZone, &Original](const FZoneGraphStorage& Storage)
		{
			int32 Count = 0;
			for (const FZoneLaneData& Lane : Storage.Lanes)
			{
				if (Lane.ZoneIndex != Original.ZoneIndex) continue;
				for (int32 LinkIndex = Lane.LinksBegin; LinkIndex < Lane.LinksEnd; ++LinkIndex)
				{
					const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIndex];
					if (Storage.Lanes.IsValidIndex(Link.DestLaneIndex) && Storage.Lanes[Link.DestLaneIndex].ZoneIndex == RoadZone) ++Count;
				}
			}
			return Count;
		};
		const int32 OriginalLinkCount = CountLinks(OriginalStorage);
		const int32 CandidateLinkCount = CountLinks(Candidate);
		UE_LOG(LogTemp, Display, TEXT("RoadEdit profile geometry: connected road=%d zone=%d cross-zone links before=%d after=%d"),
			ConnectedRoad, RoadZone, OriginalLinkCount, CandidateLinkCount);
		if (OriginalLinkCount > 0)
		{
			TestTrue(TEXT("The edited connected road retains cross-zone links"), CandidateLinkCount > 0);
		}
		if (TestTrue(TEXT("The connected road zone exists"), Candidate.Zones.IsValidIndex(RoadZone)))
		{
			const FZoneData& RoadData = Candidate.Zones[RoadZone];
			double LeftRoadDistance = TNumericLimits<double>::Max();
			double RightRoadDistance = TNumericLimits<double>::Max();
			for (int32 Index = RoadData.BoundaryPointsBegin; Index < RoadData.BoundaryPointsEnd; ++Index)
			{
				LeftRoadDistance = FMath::Min(LeftRoadDistance, FVector::Dist(Left, Candidate.BoundaryPoints[Index]));
				RightRoadDistance = FMath::Min(RightRoadDistance, FVector::Dist(Right, Candidate.BoundaryPoints[Index]));
			}
			UE_LOG(LogTemp, Display, TEXT("RoadEdit profile geometry: connected boundary endpoint-errors=%.4f/%.4fcm"), LeftRoadDistance, RightRoadDistance);
			TestTrue(TEXT("The junction and road left edges align"), LeftRoadDistance < 2.0);
			TestTrue(TEXT("The junction and road right edges align"), RightRoadDistance < 2.0);
			const int32 RoadBoundaryCount = RoadData.BoundaryPointsEnd - RoadData.BoundaryPointsBegin;
			int32 RenderedRoadSegments = 0;
			for (int32 Index = 0; Index < RoadBoundaryCount; ++Index)
			{
				const FVector Start = Candidate.BoundaryPoints[RoadData.BoundaryPointsBegin + Index] + PreviewOffset;
				const FVector End = Candidate.BoundaryPoints[RoadData.BoundaryPointsBegin + (Index + 1) % RoadBoundaryCount] + PreviewOffset;
				if (Preview->BatchedLines.ContainsByPredicate([&Start, &End](const FBatchedLine& Line)
				{
					return Line.Start.Equals(Start) && Line.End.Equals(End);
				}))
				{
					++RenderedRoadSegments;
				}
			}
			UE_LOG(LogTemp, Display, TEXT("RoadEdit profile preview: road zone=%d stored-segments=%d rendered-segments=%d"),
				RoadZone, RoadBoundaryCount, RenderedRoadSegments);
			TestEqual(TEXT("The live candidate draws every connected road boundary segment"), RenderedRoadSegments, RoadBoundaryCount);
		}
	}
	TestTrue(TEXT("The rebuilt boundary contains the profile's left edge"), LeftDistance < 0.1);
	TestTrue(TEXT("The rebuilt boundary contains the profile's right edge"), RightDistance < 0.1);
	TestTrue(TEXT("The active graph is unchanged"), FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&OriginalStorage, &Data->GetStorage(), 0));
	return true;
}

#endif
