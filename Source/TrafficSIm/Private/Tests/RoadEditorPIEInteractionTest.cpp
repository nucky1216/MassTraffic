#include "Misc/AutomationTest.h"
#include "UnrealClient.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Camera/PlayerCameraManager.h"
#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/LineBatchComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/WidgetComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Input/Events.h"
#include "Input/HittestGrid.h"
#include "InputCoreTypes.h"
#include "Layout/WidgetPath.h"
#include "RoadNetworkRebuilder.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/UnrealType.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Views/SListView.h"
#include "ZGVizTurnMaskTestHelpers.h"
#include "ZGVisualize/ZGVizClickableWidget.h"
#include "ZGVisualize/ZGVizEdgeListWidget.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"
#include "ZoneGraphSettings.h"
#include "ZoneShapeActor.h"
#include "ZoneShapeComponent.h"

namespace
{
	struct FPIERoadEditorState
	{
		FAutomationTestBase* Test = nullptr;
		FSlotInfor AuthoredSlot;
		TArray<FZoneLaneSlotTypesArray> AuthoredSlots;
		TWeakObjectPtr<AZoneGraphDrawActor> Actor;
		TWeakObjectPtr<AZoneGraphData> Data;
		TWeakObjectPtr<UZGVizEdgeListWidget> Panel;
		TWeakObjectPtr<UZGVizLaneRowWidget> Row;
		TWeakObjectPtr<UCheckBox> CheckBox;
		TWeakObjectPtr<APlayerController> PlayerController;
		TWeakObjectPtr<APawn> OriginalPawn;
		TWeakObjectPtr<AActor> OriginalViewTarget;
		TWeakObjectPtr<AActor> FocusViewTarget;
		FVector Entrance = FVector::ZeroVector;
		FVector Inward = FVector::ZeroVector;
		FVector JunctionCenter = FVector::ZeroVector;
		FMinimalViewInfo FocusView;
		int32 ExpectedTurnMask = 0;
		FZoneGraphStorage Original;
		FZoneShapeSnapshot OriginalJunction;
		TWeakPtr<SListView<TSharedPtr<FString>>> ProfileList;
		TSharedPtr<FString> ProfileOption;
		FZoneGraphStorage Expected;
		double Deadline = 0.0;
		int32 Stage = 0;
	};

	bool ClickSlateWidget(FAutomationTestBase& Test, const TSharedRef<SWidget>& Widget)
	{
		const FGeometry& Geometry = Widget->GetCachedGeometry();
		const FVector2D Position = Geometry.LocalToAbsolute(Geometry.GetLocalSize() * 0.5f);
		FSlateApplication& Slate = FSlateApplication::Get();
		const uint32 UserIndex = static_cast<uint32>(Slate.GetUserIndexForMouse());
		FWidgetPath HitPath = Slate.LocateWindowUnderMouse(Position, Slate.GetInteractiveTopLevelWindows(), false, UserIndex);
		const bool bDesktopHit = HitPath.IsValid() && HitPath.ContainsWidget(&Widget.Get());
		if (!bDesktopHit && (!FApp::CanEverRender() || FParse::Param(FCommandLine::Get(), TEXT("RenderOffscreen"))))
		{
			const TSharedPtr<SWindow> Window = Slate.FindWidgetWindow(Widget);
			if (Window.IsValid())
			{
				HitPath = FWidgetPath(Window->GetHittestGrid().GetBubblePath(Position, Slate.GetCursorRadius(), false, UserIndex));
			}
		}
		UE_LOG(LogTemp, Display, TEXT("RoadEdit PIE mouse: widget=%s desktop=%d position=%s path=%s"),
			*Widget->GetTypeAsString(), bDesktopHit, *Position.ToString(), *HitPath.ToString());
		if (!Test.TestTrue(TEXT("Slate hit testing reaches the requested widget"), HitPath.IsValid() && HitPath.ContainsWidget(&Widget.Get()))) return false;
		const TSet<FKey> Pressed = { EKeys::LeftMouseButton };
		const TSet<FKey> Released;
		const FPointerEvent Down(UserIndex, 0, Position, Position, Pressed, EKeys::LeftMouseButton, 0.0f, FModifierKeysState());
		const FPointerEvent Up(UserIndex, 0, Position, Position, Released, EKeys::LeftMouseButton, 0.0f, FModifierKeysState());
		const bool bDown = bDesktopHit ? Slate.ProcessMouseButtonDownEvent(nullptr, Down) : Slate.RoutePointerDownEvent(HitPath, Down).IsEventHandled();
		const bool bUp = bDesktopHit ? Slate.ProcessMouseButtonUpEvent(Up) : Slate.RoutePointerUpEvent(HitPath, Up).IsEventHandled();
		return Test.TestTrue(TEXT("Slate handled the click"), bDown || bUp);
	}

	bool CheckProfileSelection(FPIERoadEditorState& State)
	{
		FAutomationTestBase& Test = *State.Test;
		AZoneGraphDrawActor* Actor = State.Actor.Get();
		UZGVizEdgeListWidget* Panel = State.Panel.Get();
		UComboBoxString* Combo = Panel ? Cast<UComboBoxString>(Panel->GetWidgetFromName(TEXT("ProfileCombo"))) : nullptr;
		UVerticalBox* Content = Panel ? Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox"))) : nullptr;
		if (!Test.TestNotNull(TEXT("The PIE profile selector exists"), Combo) || !Test.TestNotNull(TEXT("The PIE lane rows exist"), Content)) return true;
		const FString OriginalLabel = TEXT("3↑+3↓ (22.00 m)");
		const FString WiderLabel = TEXT("4↑+2↓ 22m (22.00 m)");
		if (State.Stage == 3)
		{
			if (!Test.TestEqual(TEXT("The selector starts at the three-lane profile"), Combo->GetSelectedOption(), OriginalLabel)
				|| !ClickSlateWidget(Test, Combo->TakeWidget()) || !Test.TestTrue(TEXT("The profile popup is open"), Combo->IsOpen())) return true;
			if (!Test.TestTrue(TEXT("Refreshing a candidate leaves the profile menu open"), Actor->ValidateZoneGraphEditDraft() && Combo->IsOpen())) return true;
			FSlateApplication& Slate = FSlateApplication::Get();
			const TSharedPtr<SWidget> Focus = Slate.GetUserFocusedWidget(Slate.GetUserIndexForMouse());
			if (!Test.TestTrue(TEXT("The actual profile list has focus"), Focus.IsValid()
				&& (Focus->GetType() == TEXT("SComboListType") || Focus->GetType() == TEXT("SListView")))) return true;
			const auto List = StaticCastSharedPtr<SListView<TSharedPtr<FString>>>(Focus);
			for (const TSharedPtr<FString>& Item : List->GetItems())
			{
				if (Item.IsValid() && *Item == WiderLabel) { State.ProfileOption = Item; break; }
			}
			if (!Test.TestTrue(TEXT("The popup offers the 28 m profile"), State.ProfileOption.IsValid())) return true;
			State.ProfileList = List;
			List->RequestScrollIntoView(State.ProfileOption);
			State.Stage = 4;
			return false;
		}
		if (State.Stage == 4)
		{
			const auto List = State.ProfileList.Pin();
			if (!Test.TestTrue(TEXT("The profile menu survives scrolling"), List.IsValid() && Combo->IsOpen())) return true;
			const TSharedPtr<ITableRow> OptionRow = List->WidgetFromItem(State.ProfileOption);
			if (!OptionRow.IsValid() || OptionRow->AsWidget()->GetCachedGeometry().GetLocalSize().IsNearlyZero()) return false;
			if (!ClickSlateWidget(Test, OptionRow->AsWidget()) || !Test.TestFalse(TEXT("Clicking the option closes the list"), Combo->IsOpen())) return true;
			State.Stage = 5;
			return false;
		}
		if (State.Stage == 5)
		{
			if (!Actor->LastDraftValidation.bHasResult) return false;
			if (!Test.TestTrue(TEXT("The profile click automatically rebuilds and draws the draft"), Actor->LastDraftValidation.bSucceeded && Actor->LastDraftValidation.bPreviewDrawn)
				|| !Test.TestEqual(TEXT("The chosen profile survives the refresh"), Combo->GetSelectedOption(), WiderLabel)
				|| !Test.TestEqual(TEXT("The actual panel grows from three to four lanes"), Content->GetChildrenCount(), 4)) return true;
			const auto* Profile = GetDefault<UZoneGraphSettings>()->GetLaneProfiles().FindByPredicate(
				[](const FZoneLaneProfile& Entry) { return Entry.Name == TEXT("4↑+2↓ 22m"); });
			TArray<FZGVisualizeEdgeEntry> Edges;
			if (!Test.TestNotNull(TEXT("The four-lane profile is configured"), Profile)
				|| !Test.TestTrue(TEXT("The draft junction is readable after selection"), Actor->GetEditingZoneEdges(0, Edges))) return true;
			const auto* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Entry) { return Entry.EdgeIndex == 2; });
			const FZGVisualizeSlotEntry* EditedSlot = Edge ? Edge->Slots.FindByPredicate([](const FZGVisualizeSlotEntry& Slot) { return Slot.SlotIndex == 2; }) : nullptr;
			Test.TestTrue(TEXT("The clicked option stages the intended GUID and preserves the edited slot"), Edge && Edge->CurrentProfileID == Profile->ID
				&& EditedSlot != nullptr && EditedSlot->bConfigured && EditedSlot->AllowedTurns == State.ExpectedTurnMask && EditedSlot->bCandidateLaneCount);
			TSet<int32> MarkerNumbers;
			for (UWidgetComponent* Component : TInlineComponentArray<UWidgetComponent*>(Actor))
			{
				if (!Component->ComponentHasTag(TEXT("ZGVizLaneNumber"))) continue;
				UUserWidget* Marker = Component->GetUserWidgetObject();
				if (!Test.TestNotNull(TEXT("The replacement lane marker exists"), Marker)) continue;
				Marker->TakeWidget();
				const auto* Label = Cast<UTextBlock>(Marker->GetWidgetFromName(TEXT("LabelText")));
				if (!Test.TestNotNull(TEXT("The replacement marker has a label"), Label)) continue;
				const int32 Number = FCString::Atoi(*Label->GetText().ToString());
				Test.TestTrue(TEXT("Replacement markers have unique lane numbers 1 through 4"), Number >= 1 && Number <= 4 && !MarkerNumbers.Contains(Number));
				MarkerNumbers.Add(Number);
			}
			Test.TestEqual(TEXT("All four replacement lane markers are visible in the scene"), MarkerNumbers.Num(), 4);
			const auto* Property = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
			const auto* Preview = Property ? Cast<ULineBatchComponent>(Property->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
			if (!Test.TestNotNull(TEXT("The new profile has a candidate line component"), Preview)) return true;
			const FZoneShapeSnapshot& Original = State.OriginalJunction;
			FZoneShapePoint Point = Original.AdjustedPoints.IsValidIndex(2) ? Original.AdjustedPoints[2] : Original.Points[2];
			Point.TangentLength = Profile->GetLanesTotalWidth() * 0.5f;
			const FVector Offset(0.0, 0.0, Actor->DrawSettings.WorldZOffset + (Actor->bOverlayActiveNetworkInPreview ? Actor->CandidatePreviewHeight : 0.0f));
			for (const FVector& LocalEnd : {Point.GetLaneProfileRight(), Point.GetLaneProfileLeft()})
			{
				const FVector WorldEnd = Original.Transform.TransformPosition(LocalEnd) + Offset;
				Test.TestTrue(TEXT("The drawn junction boundary reaches the selected 28 m profile endpoint"), Preview->BatchedLines.ContainsByPredicate([&](const FBatchedLine& Line)
				{
					return Line.BatchID == FZGVisualizeBatchID::ForZone(0) && Line.Start.Equals(WorldEnd, 0.1);
				}));
			}
			const AZoneGraphData* Data = State.Data.Get();
			const auto* Active = Data->GetShapeSnapshots().FindByPredicate([](const FZoneShapeSnapshot& Entry) { return Entry.ZoneIndex == 0; });
			Test.TestTrue(TEXT("Profile preview leaves the active junction and storage untouched"), Active
				&& FZoneShapeSnapshot::StaticStruct()->CompareScriptStruct(&Original, Active, 0)
				&& FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&State.Original, &Data->GetStorage(), 0));
			UE_LOG(LogTemp, Display, TEXT("RoadEdit PIE profile combo: %s -> %s, GUID=%s rows=%d markers=%d"),
				*OriginalLabel, *Combo->GetSelectedOption(), *Profile->ID.ToString(), Content->GetChildrenCount(), MarkerNumbers.Num());
			if (!Test.TestTrue(TEXT("The mixed PIE draft can be discarded"), Actor->DiscardZoneGraphEditDraft())) return true;
			State.Stage = 6;
			return false;
		}
		if (Content->GetChildrenCount() != 3) return false;
		Test.TestEqual(TEXT("Discard restores the original profile selector and rows"), Combo->GetSelectedOption(), OriginalLabel);
		const auto* Title = Cast<UTextBlock>(Panel->GetWidgetFromName(TEXT("TitleText")));
		Test.TestTrue(TEXT("Discard clears the candidate status"), Title && !Title->GetText().ToString().Contains(TEXT("草稿")));
		Actor->HideEdgePanel();
		if (APlayerController* Controller = State.PlayerController.Get())
		{
			Test.TestEqual(TEXT("Closing the lane panel restores the previous camera"), Controller->GetViewTarget(), State.OriginalViewTarget.Get());
		}
		Actor->SetVisualizationEnabled(false);
		return true;
	}

	UWorld* FindPIEWorld()
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if (Context.WorldType == EWorldType::PIE && Context.World() != nullptr && Context.World()->HasBegunPlay())
			{
				return Context.World();
			}
		}
		return nullptr;
	}
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FCheckPIERoadEditorInteraction, TSharedRef<FPIERoadEditorState>, State);

bool FCheckPIERoadEditorInteraction::Update()
{
	FAutomationTestBase& Test = *State->Test;
	if (FPlatformTime::Seconds() > State->Deadline)
	{
		Test.AddError(TEXT("Timed out waiting for the PIE road editor or its preview."));
		return true;
	}
	if (State->Stage == 0)
	{
		UWorld* World = FindPIEWorld();
		if (World == nullptr || World->GetFirstPlayerController() == nullptr) return false;
		AZoneGraphData* Data = nullptr;
		AZoneGraphDrawActor* Actor = nullptr;
		int32 DataCount = 0;
		int32 ActorCount = 0;
		for (TActorIterator<AZoneGraphData> It(World); It; ++It) { Data = *It; ++DataCount; }
		for (TActorIterator<AZoneGraphDrawActor> It(World); It; ++It) { Actor = *It; ++ActorCount; }
		if (!Test.TestEqual(TEXT("PIE has one graph data set"), DataCount, 1)
			|| !Test.TestEqual(TEXT("PIE has one road visualizer"), ActorCount, 1)
			|| !Test.TestNotNull(TEXT("PIE graph data exists"), Data)
			|| !Test.TestNotNull(TEXT("PIE road visualizer exists"), Actor)) return true;
		const FZoneShapeSnapshot* Snapshot = Data->GetShapeSnapshots().FindByPredicate(
			[](const FZoneShapeSnapshot& Entry) { return Entry.ZoneIndex == 0; });
		if (!Test.TestNotNull(TEXT("PIE contains the junction snapshot"), Snapshot)
			|| !Test.TestTrue(TEXT("PIE contains the authored slot"), Snapshot->SlotTypes.IsValidIndex(2)
				&& Snapshot->SlotTypes[2].LaneSlots.IsValidIndex(0))) return true;
		Test.TestTrue(TEXT("PIE snapshot matches the unsaved editor slot"), FSlotInfor::StaticStruct()->CompareScriptStruct(
			&State->AuthoredSlot, &Snapshot->SlotTypes[2].LaneSlots[0], 0));
		Test.TestEqual(TEXT("PIE retains every authored entry"), Snapshot->SlotTypes.Num(), State->AuthoredSlots.Num());
		for (int32 EntryIndex = 0; EntryIndex < FMath::Min(Snapshot->SlotTypes.Num(), State->AuthoredSlots.Num()); ++EntryIndex)
		{
			const TArray<FSlotInfor>& Actual = Snapshot->SlotTypes[EntryIndex].LaneSlots;
			const TArray<FSlotInfor>& Authored = State->AuthoredSlots[EntryIndex].LaneSlots;
			Test.TestEqual(FString::Printf(TEXT("PIE entry %d retains the authored slot count"), EntryIndex), Actual.Num(), Authored.Num());
			for (int32 SlotIndex = 0; SlotIndex < FMath::Min(Actual.Num(), Authored.Num()); ++SlotIndex)
			{
				Test.TestTrue(FString::Printf(TEXT("PIE entry %d slot %d matches editor authoring"), EntryIndex, SlotIndex),
					FSlotInfor::StaticStruct()->CompareScriptStruct(&Authored[SlotIndex], &Actual[SlotIndex], 0));
			}
		}
		UE_LOG(LogTemp, Display, TEXT("RoadEdit PIE source: authored-mask=%d pie-mask=%d"),
			State->AuthoredSlot.AllowedTurns, Snapshot->SlotTypes[2].LaneSlots[0].AllowedTurns);
		State->Actor = Actor;
		State->Data = Data;
		State->Original = Data->GetStorage();
		State->OriginalJunction = *Snapshot;
		if (Actor->IsVisualizationEnabled()) Actor->SetVisualizationEnabled(false);
		Actor->ScanIntersectionsInView();
		APlayerController* PlayerController = World->GetFirstPlayerController();
		State->PlayerController = PlayerController;
		State->OriginalPawn = PlayerController->GetPawn();
		State->OriginalViewTarget = PlayerController->GetViewTarget();
		if (!Test.TestFalse(TEXT("The original scan path remains usable without the toolbar"), Actor->IsVisualizationEnabled())
			|| !Test.TestTrue(TEXT("The junction has edge buttons"), Actor->ShowEdgeMarkers(0))) return true;
		Test.TestEqual(TEXT("Showing edge buttons does not move the camera"), PlayerController->GetViewTarget(), State->OriginalViewTarget.Get());
		UZGVizClickableWidget* EdgeMarker = nullptr;
		for (UWidgetComponent* Component : TInlineComponentArray<UWidgetComponent*>(Actor))
		{
			UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject());
			if (Marker != nullptr && Marker->GetPick().Kind == EZGVisualizePickKind::Edge && Marker->GetPick().EdgeIndex == 2)
			{
				EdgeMarker = Marker;
				break;
			}
		}
		if (!Test.TestNotNull(TEXT("The requested edge button exists"), EdgeMarker)) return true;
		const TSharedRef<SWidget> EdgeSlate = EdgeMarker->TakeWidget();
		UButton* EdgeButton = Cast<UButton>(EdgeMarker->GetWidgetFromName(TEXT("ClickButton")));
		if (!Test.TestNotNull(TEXT("The edge marker has a clickable button"), EdgeButton)) return true;
		EdgeButton->OnClicked.Broadcast();
		State->FocusViewTarget = PlayerController->GetViewTarget();
		Test.TestTrue(TEXT("The edge button takes the entrance view"), State->FocusViewTarget.IsValid()
			&& State->FocusViewTarget != State->OriginalViewTarget);
		Test.TestEqual(TEXT("Focusing does not change player possession"), PlayerController->GetPawn(), State->OriginalPawn.Get());
		Test.TestFalse(TEXT("Opening the panel does not create a draft"), Actor->HasPendingZoneGraphEdits());
		const FObjectPropertyBase* PanelProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("EdgeListWidget"));
		UZGVizEdgeListWidget* Panel = PanelProperty != nullptr ? Cast<UZGVizEdgeListWidget>(PanelProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
		if (!Test.TestNotNull(TEXT("The PIE lane panel exists"), Panel)) return true;
		State->Panel = Panel;
		UVerticalBox* Content = Cast<UVerticalBox>(Panel->GetWidgetFromName(TEXT("ContentBox")));
		if (!Test.TestNotNull(TEXT("The first click builds the lane panel"), Content)) return true;
		UZGVizLaneRowWidget* Row = nullptr;
		UZGVizLaneRowWidget* AuthoredRow = nullptr;
		if (Content != nullptr)
		{
			for (int32 Index = 0; Index < Content->GetChildrenCount(); ++Index)
			{
				UZGVizLaneRowWidget* Candidate = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(Index));
				if (Candidate != nullptr && Candidate->GetSlotIndex() == 2) Row = Candidate;
				if (Candidate != nullptr && Candidate->GetSlotIndex() == 0) AuthoredRow = Candidate;
			}
		}
		if (!Test.TestNotNull(TEXT("The authored lane row exists"), AuthoredRow)) return true;
		const int32 AuthoredMask = State->AuthoredSlot.bIsConfigured && !State->AuthoredSlot.bUseCustomDestination
			? State->AuthoredSlot.AllowedTurns : 0;
		Test.TestEqual(TEXT("The PIE row displays the editor's authored turn mask"),
			UE::TrafficSim::Tests::GetDisplayedTurnMask(AuthoredRow), AuthoredMask);
		const UCheckBox* Custom = Cast<UCheckBox>(AuthoredRow->GetWidgetFromName(TEXT("CustomCheckBox")));
		if (Test.TestNotNull(TEXT("The authored row exposes custom destination"), Custom))
		{
			Test.TestEqual(TEXT("The PIE row displays the editor's custom mode"), Custom->IsChecked(),
				State->AuthoredSlot.bIsConfigured && State->AuthoredSlot.bUseCustomDestination);
		}
		const TArray<FZoneShapePoint>& Points = Snapshot->AdjustedPoints.Num() == Snapshot->Points.Num()
			? Snapshot->AdjustedPoints : Snapshot->Points;
		if (!Test.TestTrue(TEXT("The selected entry has an authoring point"), Points.IsValidIndex(2))) return true;
		State->Entrance = Snapshot->Transform.TransformPosition(Points[2].Position);
		State->Inward = Snapshot->Transform.TransformVector(Points[2].Rotation.Vector()).GetSafeNormal2D();
		const FZoneData& Junction = State->Original.Zones[0];
		for (int32 PointIndex = Junction.BoundaryPointsBegin; PointIndex < Junction.BoundaryPointsEnd; ++PointIndex)
		{
			State->JunctionCenter += State->Original.BoundaryPoints[PointIndex];
		}
		State->JunctionCenter /= Junction.BoundaryPointsEnd - Junction.BoundaryPointsBegin;
		const FZoneLaneProfile Profile = Snapshot->GetEffectiveLaneProfile(2);
		const float TotalWidth = Profile.GetLanesTotalWidth();
		if (!Test.TestTrue(TEXT("The selected entry has a positive profile width"), TotalWidth > KINDA_SMALL_NUMBER)) return true;
		TArray<FVector> ExpectedPositions;
		float Width = 0.0f;
		for (const FZoneLaneDesc& Lane : Profile.Lanes)
		{
			if (Lane.Direction == EZoneLaneDirection::Forward)
			{
				const float Fraction = (Width + Lane.Width * 0.5f) / TotalWidth;
				ExpectedPositions.Add(Snapshot->Transform.TransformPosition(FMath::Lerp(
					Points[2].GetLaneProfileRight(), Points[2].GetLaneProfileLeft(), Fraction))
					+ FVector(0.0, 0.0, Actor->DrawSettings.WorldZOffset));
			}
			Width += Lane.Width;
		}
		Test.TestTrue(TEXT("The selected entry exercises multiple physical lanes"), ExpectedPositions.Num() > 1);
		Test.TestEqual(TEXT("The first click populates every row"), Content->GetChildrenCount(), ExpectedPositions.Num());
		Test.TestTrue(TEXT("The last row is the rightmost physical slot"), Content->GetChildAt(ExpectedPositions.Num() - 1) == AuthoredRow);
		TSet<int32> SeenNumbers;
		TInlineComponentArray<UWidgetComponent*> Components(Actor);
		for (UWidgetComponent* Component : Components)
		{
			if (!Component->ComponentHasTag(TEXT("ZGVizLaneNumber"))) continue;
			UZGVizClickableWidget* Marker = Cast<UZGVizClickableWidget>(Component->GetUserWidgetObject());
			if (!Test.TestNotNull(TEXT("A lane marker has a label widget"), Marker)) continue;
			Marker->TakeWidget();
			const UTextBlock* MarkerText = Cast<UTextBlock>(Marker->GetWidgetFromName(TEXT("LabelText")));
			if (!Test.TestNotNull(TEXT("A lane marker has readable text"), MarkerText)) continue;
			const int32 Number = FCString::Atoi(*MarkerText->GetText().ToString());
			const int32 SlotIndex = ExpectedPositions.Num() - Number;
			if (!Test.TestTrue(TEXT("Each lane marker has a unique valid number"),
				ExpectedPositions.IsValidIndex(SlotIndex) && !SeenNumbers.Contains(Number))) continue;
			SeenNumbers.Add(Number);
			Test.TestTrue(FString::Printf(TEXT("Lane %d is positioned at editor slot %d"), Number, SlotIndex),
				Component->GetComponentLocation().Equals(ExpectedPositions[SlotIndex], 0.1));
			UZGVizLaneRowWidget* MatchingRow = nullptr;
			for (int32 Index = 0; Index < Content->GetChildrenCount(); ++Index)
			{
				UZGVizLaneRowWidget* Candidate = Cast<UZGVizLaneRowWidget>(Content->GetChildAt(Index));
				if (Candidate != nullptr && Candidate->GetSlotIndex() == SlotIndex) { MatchingRow = Candidate; break; }
			}
			const UTextBlock* RowLabel = MatchingRow != nullptr ? Cast<UTextBlock>(MatchingRow->GetWidgetFromName(TEXT("LaneLabel"))) : nullptr;
			const FString RowLabelText = RowLabel != nullptr ? RowLabel->GetText().ToString() : FString();
			const FString RowLabelTip = RowLabel != nullptr ? RowLabel->GetToolTipText().ToString() : FString();
			const bool bMatchesLegacyLabel = RowLabelText.Contains(FString::Printf(TEXT("车道 %d / 槽位 %d"), Number, SlotIndex));
			const bool bMatchesCompactBadge = RowLabelText == FString::FromInt(Number) && RowLabelTip.Contains(FString::Printf(TEXT("槽位 %d"), SlotIndex));
			Test.TestTrue(FString::Printf(TEXT("Lane %d and its panel row agree"), Number), RowLabel != nullptr
				&& (bMatchesLegacyLabel || bMatchesCompactBadge));
		}
		Test.TestEqual(TEXT("Every physical lane has a numbered marker"), SeenNumbers.Num(), ExpectedPositions.Num());
		UE_LOG(LogTemp, Display, TEXT("RoadEdit PIE lane markers: authored-mask=%d panel-mask=%d physical-lanes=%d markers=%d"),
			AuthoredMask, UE::TrafficSim::Tests::GetDisplayedTurnMask(AuthoredRow), ExpectedPositions.Num(), SeenNumbers.Num());
		if (!Test.TestNotNull(TEXT("The requested physical lane row exists"), Row)) return true;
		TArray<FZGVisualizeEdgeEntry> Edges;
		if (!Test.TestTrue(TEXT("The active edge data is available"), Actor->GetZoneEdges(0, Edges))) return true;
		const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Entry) { return Entry.EdgeIndex == 2; });
		const FZGVisualizeSlotEntry* AutomaticSlot = Edge != nullptr
			? Edge->Slots.FindByPredicate([](const FZGVisualizeSlotEntry& Slot) { return Slot.SlotIndex == 2; })
			: nullptr;
		if (!Test.TestTrue(TEXT("The entry has an automatic slot"), AutomaticSlot != nullptr
			&& !AutomaticSlot->bConfigured && AutomaticSlot->LaneCount > 0)) return true;
		const int32 ConnectedTurns = AutomaticSlot->ConnectedTurns;
		Test.TestEqual(TEXT("The automatic row shows its live connections on the first click"),
			UE::TrafficSim::Tests::GetDisplayedTurnMask(Row), ConnectedTurns);
		UCheckBox* CheckBox = nullptr;
		for (const EZoneLaneTurnFlags Flag : { EZoneLaneTurnFlags::LeftTurn, EZoneLaneTurnFlags::RightTurn, EZoneLaneTurnFlags::TurnAround })
		{
			if (ConnectedTurns & static_cast<int32>(Flag))
			{
				CheckBox = UE::TrafficSim::Tests::FindTurnCheckBox(Row, Flag);
				State->ExpectedTurnMask = ConnectedTurns & ~static_cast<int32>(Flag);
				break;
			}
		}
		if (!Test.TestNotNull(TEXT("The automatic row has a real non-straight connection, not the legacy default"), CheckBox)
			|| !Test.TestTrue(TEXT("Its live connection is already checked"), CheckBox->IsChecked())) return true;
		TArray<FZoneShapeSnapshot> ExpectedSnapshots = Data->GetShapeSnapshots();
		FZoneShapeSnapshot* ExpectedSnapshot = ExpectedSnapshots.FindByPredicate([](const FZoneShapeSnapshot& Entry) { return Entry.ZoneIndex == 0; });
		FString Error;
		State->Expected.DataHandle = State->Original.DataHandle;
		if (!Test.TestTrue(TEXT("The expected slot edit is valid"), ExpectedSnapshot->SetSlotTurnMaskForEntry(2, 2, State->ExpectedTurnMask))
			|| !Test.TestTrue(TEXT("The expected candidate builds"), FRoadNetworkRebuilder::TryRebuild(ExpectedSnapshots, State->Expected, Error))) return true;
		State->Row = Row;
		State->CheckBox = CheckBox;
		State->Stage = 1;
		return false;
	}
	if (State->Stage == 1)
	{
		UCheckBox* CheckBox = State->CheckBox.Get();
		AZoneGraphDrawActor* Actor = State->Actor.Get();
		if (CheckBox == nullptr || Actor == nullptr) { Test.AddError(TEXT("The PIE panel was destroyed.")); return true; }
		const TSharedPtr<SWidget> SlateWidget = CheckBox->GetCachedWidget();
		if (!SlateWidget.IsValid() || SlateWidget->GetCachedGeometry().GetLocalSize().IsNearlyZero()) return false;
		APlayerController* PlayerController = State->PlayerController.Get();
		if (!Test.TestTrue(TEXT("PIE has the focused player camera"), PlayerController != nullptr && PlayerController->PlayerCameraManager != nullptr
			&& PlayerController->GetViewTarget() == State->FocusViewTarget.Get())) return true;
		State->FocusView = PlayerController->PlayerCameraManager->GetCameraCacheView();
		const FVector CameraOffset = State->FocusView.Location - State->Entrance;
		Test.TestTrue(TEXT("Player POV is behind the entrance at the configured height"),
			FVector::DotProduct(CameraOffset, State->Inward) < 0.0 && FMath::IsNearlyEqual(CameraOffset.Size2D(), double(Actor->EdgeFocusDistance), 1.0)
			&& FMath::IsNearlyEqual(CameraOffset.Z, double(Actor->EdgeFocusHeight), 1.0));
		Test.TestTrue(TEXT("Player POV looks directly at the junction center"),
			FVector::DotProduct(State->FocusView.Rotation.Vector(), (State->JunctionCenter - State->FocusView.Location).GetSafeNormal()) > 0.9999);
		if (!ClickSlateWidget(Test, SlateWidget.ToSharedRef())) return true;
		if (!Test.TestFalse(TEXT("The mouse click unchecks the existing turn"), CheckBox->IsChecked())
			|| !Test.TestEqual(TEXT("The first edit preserves the other live turns"),
				UE::TrafficSim::Tests::GetDisplayedTurnMask(State->Row.Get()), State->ExpectedTurnMask)
			|| !Test.TestTrue(TEXT("The mouse click stages a draft"), Actor->HasPendingZoneGraphEdits())) return true;
		State->Stage = 2;
		return false;
	}
	AZoneGraphDrawActor* Actor = State->Actor.Get();
	AZoneGraphData* Data = State->Data.Get();
	if (Actor == nullptr || Data == nullptr) { Test.AddError(TEXT("The PIE graph was destroyed.")); return true; }
	if (State->Stage >= 3)
	{
		return CheckProfileSelection(*State);
	}
	if (!Actor->LastDraftValidation.bHasResult) return false;
	Test.TestTrue(TEXT("The real click validates the candidate"), Actor->LastDraftValidation.bSucceeded);
	Test.TestTrue(TEXT("The real click displays the candidate"), Actor->LastDraftValidation.bPreviewDrawn);
	Test.TestEqual(TEXT("The preview uses the independently rebuilt lane count"), Actor->LastDraftValidation.LaneCount, State->Expected.Lanes.Num());
	Test.TestTrue(TEXT("The active PIE graph was not published"), FZoneGraphStorage::StaticStruct()->CompareScriptStruct(&State->Original, &Data->GetStorage(), 0));
	APlayerController* PlayerController = State->PlayerController.Get();
	if (Test.TestTrue(TEXT("Preview keeps the entrance view target"), PlayerController != nullptr && PlayerController->PlayerCameraManager != nullptr
		&& PlayerController->GetViewTarget() == State->FocusViewTarget.Get()))
	{
		const FMinimalViewInfo& View = PlayerController->PlayerCameraManager->GetCameraCacheView();
		Test.TestTrue(TEXT("Preview keeps the entrance camera pose"), View.Location.Equals(State->FocusView.Location, 0.1)
			&& View.Rotation.Equals(State->FocusView.Rotation, 0.1));
	}
	const FObjectPropertyBase* PreviewProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("CandidatePreviewLineBatch"));
	const FObjectPropertyBase* NetworkProperty = FindFProperty<FObjectPropertyBase>(AZoneGraphDrawActor::StaticClass(), TEXT("NetworkLineBatch"));
	const ULineBatchComponent* Preview = PreviewProperty != nullptr ? Cast<ULineBatchComponent>(PreviewProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	const ULineBatchComponent* Network = NetworkProperty != nullptr ? Cast<ULineBatchComponent>(NetworkProperty->GetObjectPropertyValue_InContainer(Actor)) : nullptr;
	Test.TestTrue(TEXT("The candidate component is visible"), Preview != nullptr && Preview->IsRegistered() && Preview->IsVisible());
	Test.TestTrue(TEXT("The old visualizer lines are hidden"), Network != nullptr && !Network->IsVisible());
	if (Preview != nullptr)
	{
		const FVector Offset(0.0, 0.0, Actor->DrawSettings.WorldZOffset
			+ (Actor->bOverlayActiveNetworkInPreview ? Actor->CandidatePreviewHeight : 0.0f));
		int32 OldSegments = 0;
		int32 RemovedSegments = 0;
		for (const FZoneLaneData& Lane : State->Original.Lanes)
		{
			if (Lane.ZoneIndex != 0 || Lane.StartEntryId != 2 || Lane.SourceSlotIndex != 2) continue;
			for (int32 PointIndex = Lane.PointsBegin + 1; PointIndex < Lane.PointsEnd; ++PointIndex)
			{
				const FVector Start = State->Original.LanePoints[PointIndex - 1] + Offset;
				const FVector End = State->Original.LanePoints[PointIndex] + Offset;
				++OldSegments;
				if (!Preview->BatchedLines.ContainsByPredicate([&Start, &End](const FBatchedLine& Line)
				{
					return Line.Start.Equals(Start, 0.1) && Line.End.Equals(End, 0.1);
				})) ++RemovedSegments;
			}
		}
		Test.TestTrue(TEXT("The real click changes the visible lane geometry"), OldSegments > 0 && RemovedSegments > 0);
		UE_LOG(LogTemp, Display, TEXT("RoadEdit PIE preview geometry: old-segments=%d removed=%d"), OldSegments, RemovedSegments);
	}
	const UTextBlock* Label = State->Row.IsValid() ? Cast<UTextBlock>(State->Row->GetWidgetFromName(TEXT("LaneLabel"))) : nullptr;
	const FString CombinedLabelInfo = Label != nullptr
		? (Label->GetText().ToString() + TEXT("\n") + Label->GetToolTipText().ToString())
		: FString();
	Test.TestTrue(TEXT("The row identifies the editor slot and candidate count"), Label != nullptr
		&& CombinedLabelInfo.Contains(TEXT("槽位 2")) && CombinedLabelInfo.Contains(TEXT("候选")));
	const UTextBlock* Title = State->Panel.IsValid() ? Cast<UTextBlock>(State->Panel->GetWidgetFromName(TEXT("TitleText"))) : nullptr;
	if (Test.TestNotNull(TEXT("The panel has a status title"), Title))
	{
		Test.TestTrue(TEXT("The title identifies the unpublished candidate"), Title->GetText().ToString().Contains(TEXT("草稿预览")));
		Actor->SetLayerEnabled(EZGVisualizeLayer::LaneCenterlines, Actor->DrawSettings.HasLayer(EZGVisualizeLayer::LaneCenterlines));
		Test.TestFalse(TEXT("Changing a layer removes the candidate"), Actor->LastDraftValidation.bPreviewDrawn);
		Test.TestTrue(TEXT("The title reports that the preview is no longer visible"), Title->GetText().ToString().Contains(TEXT("未显示预览")));
		Test.TestTrue(TEXT("The candidate can be previewed again"), Actor->ValidateZoneGraphEditDraft());
		Test.TestTrue(TEXT("Manual validation restores the candidate status"), Title->GetText().ToString().Contains(TEXT("草稿预览")));
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("RoadEditorScreenshot")))
	{
		FScreenshotRequest::RequestScreenshot(TEXT("RoadEditorLanePanel.png"), true, false);
	}
	State->Stage = 3;
	return false;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPIERoadEditorInteractionTest,
	"TrafficSim.RoadEdit.EditorPIEAuthoringAndMousePreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPIERoadEditorInteractionTest::RunTest(const FString& Parameters)
{
	FString ExpectedMap;
	if (!FParse::Value(FCommandLine::Get(), TEXT("RoadEditExpectedMap="), ExpectedMap))
	{
		AddInfo(TEXT("Pass -RoadEditExpectedMap to test the open editor map in PIE."));
		return true;
	}
	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Editor && Context.World() != nullptr
			&& Context.World()->GetMapName().Contains(ExpectedMap)) { World = Context.World(); break; }
	}
	if (!TestNotNull(TEXT("The requested editor map is open"), World)) return false;
	const UZoneShapeComponent* Junction = nullptr;
	for (TActorIterator<AZoneShape> It(World); It; ++It)
	{
		const UZoneShapeComponent* Shape = It->GetShape();
		if (Shape != nullptr && Shape->GetShapeType() == FZoneShapeType::Polygon && Shape->SlotTypes.IsValidIndex(2)
			&& Shape->SlotTypes[2].LaneSlots.IsValidIndex(0)) { Junction = Shape; break; }
	}
	if (!TestNotNull(TEXT("The authored junction exists"), Junction)) return false;
	TSharedRef<FPIERoadEditorState> State = MakeShared<FPIERoadEditorState>();
	State->Test = this;
	State->AuthoredSlot = Junction->SlotTypes[2].LaneSlots[0];
	State->AuthoredSlots = Junction->SlotTypes;
	State->Deadline = FPlatformTime::Seconds() + 60.0;
	AddExpectedError(TEXT("sqlite error"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("ZoneGraphStorage is not initialized"), EAutomationExpectedErrorFlags::Contains, 0);
	ADD_LATENT_AUTOMATION_COMMAND(FStartPIECommand(false));
	ADD_LATENT_AUTOMATION_COMMAND(FCheckPIERoadEditorInteraction(State));
	ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
	return true;
}

#endif
