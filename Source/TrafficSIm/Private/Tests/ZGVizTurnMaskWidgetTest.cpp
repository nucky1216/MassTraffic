#include "Misc/AutomationTest.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/HorizontalBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Engine/World.h"
#include "Misc/ScopeExit.h"
#include "RoadNetworkRebuilder.h"
#include "UObject/UnrealType.h"
#include "ZGVizTurnMaskTestHelpers.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZGVizTurnMaskWidgetTest,
	"TrafficSim.ZGVisualize.TurnMaskWidgetShowsAndEmitsCombinations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZGVizTurnMaskWidgetTest::RunTest(const FString& Parameters)
{
	using namespace UE::TrafficSim::Tests;
	UZGVizLaneRowWidget* Row = NewObject<UZGVizLaneRowWidget>();
	Row->Initialize();
	const TSharedRef<SWidget> SlateWidget = Row->TakeWidget();
	UCheckBox* Straight = FindTurnCheckBox(Row, EZoneLaneTurnFlags::Straight);
	UCheckBox* Left = FindTurnCheckBox(Row, EZoneLaneTurnFlags::LeftTurn);
	UCheckBox* Right = FindTurnCheckBox(Row, EZoneLaneTurnFlags::RightTurn);
	UCheckBox* Round = FindTurnCheckBox(Row, EZoneLaneTurnFlags::TurnAround);
	UCheckBox* Custom = Cast<UCheckBox>(Row->GetWidgetFromName(TEXT("CustomCheckBox")));
	UButton* Clear = Cast<UButton>(Row->GetWidgetFromName(TEXT("ClearTurnsButton")));
	UTextBlock* Label = Cast<UTextBlock>(Row->GetWidgetFromName(TEXT("LaneLabel")));
	if (!TestNotNull(TEXT("The row has a straight checkbox"), Straight)
		|| !TestNotNull(TEXT("The row has a left checkbox"), Left)
		|| !TestNotNull(TEXT("The row has a right checkbox"), Right)
		|| !TestNotNull(TEXT("The row has a U-turn checkbox"), Round)
		|| !TestNotNull(TEXT("The row has a custom-mode checkbox"), Custom)
		|| !TestNotNull(TEXT("The row can explicitly prohibit all turns"), Clear)
		|| !TestNotNull(TEXT("The row describes the configuration state"), Label))
	{
		return false;
	}

	int32 MaskEvents = 0;
	int32 TypeEvents = 0;
	int32 LastSlot = INDEX_NONE;
	int32 LastMask = INDEX_NONE;
	FZoneLaneSlotType LastType = FZoneLaneSlotType::Straight;
	Row->OnTurnMaskChanged.AddLambda([&](const int32 SlotIndex, const int32 TurnMask)
	{
		++MaskEvents;
		LastSlot = SlotIndex;
		LastMask = TurnMask;
	});
	Row->OnTurnTypeChanged.AddLambda([&](const int32 SlotIndex, const FZoneLaneSlotType Type)
	{
		++TypeEvents;
		LastSlot = SlotIndex;
		LastType = Type;
	});

	FZGVisualizeSlotEntry Slot;
	Slot.SlotIndex = 4;
	Slot.DisplayIndex = 1;
	for (int32 Mask = 0; Mask <= FSlotInfor::AllTurnMask; ++Mask)
	{
		Slot.AllowedTurns = Mask;
		for (const EZoneLaneTurnFlags Flag : { EZoneLaneTurnFlags::Straight, EZoneLaneTurnFlags::LeftTurn,
			EZoneLaneTurnFlags::RightTurn, EZoneLaneTurnFlags::TurnAround })
		{
			const int32 BeforeEvents = MaskEvents + TypeEvents;
			Row->Configure(Slot);
			TestEqual(TEXT("Configuration shows every mask accurately"), GetDisplayedTurnMask(Row), Mask);
			TestEqual(TEXT("Programmatic configuration emits no event"), MaskEvents + TypeEvents, BeforeEvents);
			UCheckBox* CheckBox = FindTurnCheckBox(Row, Flag);
			SetCheckBoxAsUser(CheckBox, !CheckBox->IsChecked());
			const int32 ExpectedMask = Mask ^ static_cast<int32>(Flag);
			TestEqual(TEXT("A click emits exactly one mask event"), MaskEvents + TypeEvents, BeforeEvents + 1);
			TestEqual(TEXT("A click changes only its own bit"), LastMask, ExpectedMask);
			TestEqual(TEXT("All checkboxes show the new mask"), GetDisplayedTurnMask(Row), ExpectedMask);
			TestEqual(TEXT("The event identifies the physical slot"), LastSlot, 4);
		}
	}

	Slot.AllowedTurns = 0;
	Row->Configure(Slot);
	const int32 BeforeCombination = MaskEvents;
	TestTrue(TEXT("Four turns can be selected in one frame"), SetTurnMaskAsUser(Row, 15));
	TestEqual(TEXT("Each checkbox emits its own change"), MaskEvents, BeforeCombination + 4);
	TestEqual(TEXT("The same-frame edits compose"), LastMask, 15);
	SetCheckBoxAsUser(Straight, true);
	TestEqual(TEXT("Repeating the same state emits no event"), MaskEvents, BeforeCombination + 4);
	SetCheckBoxAsUser(Left, false);
	TestEqual(TEXT("Unchecking left preserves the other directions"), LastMask, 13);

	SetCheckBoxAsUser(Custom, true);
	TestEqual(TEXT("Custom emits a separate preset event"), TypeEvents, 1);
	TestTrue(TEXT("The preset event retains Custom"), LastType == FZoneLaneSlotType::Custom);
	TestTrue(TEXT("Custom is visibly selected"), Custom->IsChecked());
	TestEqual(TEXT("Custom does not show stale turn bits"), GetDisplayedTurnMask(Row), 0);
	TestTrue(TEXT("The row labels the custom mode"), Label->GetText().ToString().Contains(TEXT("自定义目标")));
	SetCheckBoxAsUser(Custom, true);
	TestEqual(TEXT("Reselecting Custom emits no extra event"), TypeEvents, 1);
	SetCheckBoxAsUser(Left, true);
	SetCheckBoxAsUser(Round, true);
	TestFalse(TEXT("Selecting a direction exits Custom"), Custom->IsChecked());
	TestEqual(TEXT("Directions selected from Custom start a fresh mask"), LastMask, 10);
	SetCheckBoxAsUser(Custom, true);
	SetCheckBoxAsUser(Custom, false);
	TestEqual(TEXT("Clearing Custom produces an explicit empty mask"), LastMask, 0);
	TestTrue(TEXT("An empty mask is labeled as prohibited"), Label->GetText().ToString().Contains(TEXT("禁止全部转向")));

	Slot.bConfigured = false;
	Slot.AllowedTurns = static_cast<int32>(EZoneLaneTurnFlags::Straight);
	Slot.ConnectedTurns = static_cast<int32>(EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::TurnAround);
	const int32 BeforeUnconfigured = MaskEvents + TypeEvents;
	Row->Configure(Slot);
	TestEqual(TEXT("An unconfigured lane shows its existing connections"), GetDisplayedTurnMask(Row), Slot.ConnectedTurns);
	TestTrue(TEXT("An unconfigured lane has a distinct label"), Label->GetText().ToString().Contains(TEXT("未配置约束")));
	TestEqual(TEXT("Refreshing an unconfigured lane emits no event"), MaskEvents + TypeEvents, BeforeUnconfigured);
	SetCheckBoxAsUser(Left, false);
	TestEqual(TEXT("A first selection changes only the chosen connection"), LastMask, static_cast<int32>(EZoneLaneTurnFlags::TurnAround));
	TestFalse(TEXT("The selected lane is no longer labeled unconfigured"), Label->GetText().ToString().Contains(TEXT("未配置约束")));
	Row->Configure(Slot);
	const int32 BeforeClear = MaskEvents;
	Clear->OnClicked.Broadcast();
	TestEqual(TEXT("An unconfigured lane can explicitly prohibit all turns"), MaskEvents, BeforeClear + 1);
	TestEqual(TEXT("The clear action emits a zero mask"), LastMask, 0);
	TestTrue(TEXT("Explicit zero is labeled differently from unconfigured"), Label->GetText().ToString().Contains(TEXT("禁止全部转向")));
	Clear->OnClicked.Broadcast();
	TestEqual(TEXT("Clearing an existing zero mask is a no-op"), MaskEvents, BeforeClear + 1);
	Row->Configure(Slot);
	SetCheckBoxAsUser(Custom, true);
	TestEqual(TEXT("Custom can configure a missing slot"), TypeEvents, 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZGVizTurnMaskLegacyWidgetTest,
	"TrafficSim.ZGVisualize.TurnMaskLegacyWidgetCompatibility",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZGVizTurnMaskLegacyWidgetTest::RunTest(const FString& Parameters)
{
	UZGVizLaneRowWidget* Row = NewObject<UZGVizLaneRowWidget>();
	Row->Initialize();
	if (!TestNotNull(TEXT("The legacy row has a widget tree"), Row->WidgetTree.Get())) return false;
	UHorizontalBox* Root = Row->WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("LegacyRoot"));
	UComboBoxString* Combo = Row->WidgetTree->ConstructWidget<UComboBoxString>(UComboBoxString::StaticClass(), TEXT("TurnTypeCombo"));
	const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(UZGVizLaneRowWidget::StaticClass(), TEXT("TurnTypeCombo"));
	if (!TestNotNull(TEXT("The legacy root exists"), Root) || !TestNotNull(TEXT("The legacy combo exists"), Combo)
		|| !TestNotNull(TEXT("The legacy combo property exists"), Property)) return false;
	Root->AddChildToHorizontalBox(Combo);
	Row->WidgetTree->RootWidget = Root;
	Property->SetObjectPropertyValue_InContainer(Row, Combo);
	const TSharedRef<SWidget> SlateWidget = Row->TakeWidget();

	int32 MaskEvents = 0;
	int32 TypeEvents = 0;
	int32 LastMask = INDEX_NONE;
	Row->OnTurnMaskChanged.AddLambda([&](int32 SlotIndex, int32 Mask) { ++MaskEvents; LastMask = Mask; });
	Row->OnTurnTypeChanged.AddLambda([&](int32 SlotIndex, FZoneLaneSlotType Type) { if (Type == FZoneLaneSlotType::Custom) ++TypeEvents; });
	FZGVisualizeSlotEntry Slot;
	Slot.SlotIndex = 4;
	Slot.AllowedTurns = 7;
	Row->Configure(Slot);
	TestEqual(TEXT("The legacy selector retains all options"), Combo->GetOptionCount(), 17);
	TestEqual(TEXT("The legacy selector shows the configured mask"), Combo->GetSelectedIndex(), 7);
	TestEqual(TEXT("Legacy configuration emits no event"), MaskEvents + TypeEvents, 0);
	Combo->SetSelectedIndex(13);
	TestEqual(TEXT("Legacy selection still emits a mask"), LastMask, 13);
	Combo->SetSelectedIndex(16);
	TestEqual(TEXT("Legacy Custom still emits its preset"), TypeEvents, 1);
	Slot.bConfigured = false;
	Slot.ConnectedTurns = 10;
	Row->Configure(Slot);
	TestEqual(TEXT("The legacy selector shows existing connections for automatic slots"), Combo->GetSelectedIndex(), 10);
	Slot.ConnectedTurns = 0;
	Row->Configure(Slot);
	TestEqual(TEXT("An automatic slot with no paths is not shown as explicitly prohibited"), Combo->GetSelectedIndex(), INDEX_NONE);
	TestEqual(TEXT("Legacy refresh does not emit an event"), MaskEvents + TypeEvents, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZGVizTurnMaskMixedWidgetTest,
	"TrafficSim.ZGVisualize.TurnMaskMixedWidgetCompatibility",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZGVizTurnMaskMixedWidgetTest::RunTest(const FString& Parameters)
{
	using namespace UE::TrafficSim::Tests;
	UZGVizLaneRowWidget* Row = NewObject<UZGVizLaneRowWidget>();
	Row->Initialize();
	if (!TestNotNull(TEXT("The mixed row has a widget tree"), Row->WidgetTree.Get())) return false;
	UVerticalBox* Root = Row->WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("MixedRoot"));
	if (!TestNotNull(TEXT("The mixed row has a root"), Root)) return false;
	Row->WidgetTree->RootWidget = Root;
	const auto Bind = [this, Row, Root](const TCHAR* Name, UWidget* Widget)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(UZGVizLaneRowWidget::StaticClass(), Name);
		if (!TestNotNull(TEXT("The mixed widget property exists"), Property) || !TestNotNull(TEXT("The mixed widget exists"), Widget)) return false;
		Property->SetObjectPropertyValue_InContainer(Row, Widget);
		Root->AddChildToVerticalBox(Widget);
		return true;
	};
	for (const TCHAR* Name : { TEXT("StraightCheckBox"), TEXT("LeftTurnCheckBox"), TEXT("RightTurnCheckBox"), TEXT("TurnAroundCheckBox"), TEXT("CustomCheckBox") })
	{
		if (!Bind(Name, Row->WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), Name))) return false;
	}
	if (!Bind(TEXT("ClearTurnsButton"), Row->WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("ClearTurnsButton")))) return false;
	UComboBoxString* Combo = Row->WidgetTree->ConstructWidget<UComboBoxString>(UComboBoxString::StaticClass(), TEXT("TurnTypeCombo"));
	if (!Bind(TEXT("TurnTypeCombo"), Combo)) return false;
	const TSharedRef<SWidget> SlateWidget = Row->TakeWidget();
	TestTrue(TEXT("A complete multi-select layout hides the legacy combo"), Combo->GetVisibility() == ESlateVisibility::Collapsed);
	int32 MaskEvents = 0;
	Row->OnTurnMaskChanged.AddLambda([&](int32 SlotIndex, int32 Mask) { ++MaskEvents; });
	FZGVisualizeSlotEntry Slot;
	Slot.AllowedTurns = 13;
	Row->Configure(Slot);
	TestEqual(TEXT("The legacy combo mirrors the multi-select mask"), Combo->GetSelectedIndex(), 13);
	SetCheckBoxAsUser(FindTurnCheckBox(Row, EZoneLaneTurnFlags::LeftTurn), true);
	TestEqual(TEXT("Checkbox changes synchronize the legacy combo"), Combo->GetSelectedIndex(), 15);
	TestEqual(TEXT("Synchronizing the combo does not duplicate the event"), MaskEvents, 1);
	Combo->SetSelectedIndex(2);
	TestEqual(TEXT("Legacy changes synchronize the checkboxes"), GetDisplayedTurnMask(Row), 2);
	TestEqual(TEXT("The legacy change emits only one event"), MaskEvents, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZGVizTurnMaskEmptyEntryTest,
	"TrafficSim.ZGVisualize.EmptyEntryRemainsEditable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FZGVizTurnMaskEmptyEntryTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("A transient world is created"), World))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};

	AZoneGraphData* Data = World->SpawnActor<AZoneGraphData>();
	AZoneGraphDrawActor* Actor = World->SpawnActor<AZoneGraphDrawActor>();
	if (!TestNotNull(TEXT("The test world has ZoneGraph data"), Data)
		|| !TestNotNull(TEXT("The test world has a visualizer"), Actor))
	{
		return false;
	}

	FZoneLaneProfile Profile;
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
		FZoneLaneSlotTypesArray& Slots = Snapshot.SlotTypes.AddDefaulted_GetRef();
		FSlotInfor& Slot = Slots.LaneSlots.AddDefaulted_GetRef();
		Slot.SetPresetType(FZoneLaneSlotType::StrLeftRightRound);
	}
	Snapshot.AdjustedPoints = Snapshot.Points;
	Snapshot.SetSlotTurnMaskForEntry(0, 0, 0);
	Data->GetShapeSnapshotsMutable().Add(Snapshot);
	FZoneGraphStorage Storage;
	Storage.DataHandle = Data->GetStorage().DataHandle;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("The initial graph builds: %s"), *Error),
		FRoadNetworkRebuilder::TryRebuild(Data->GetShapeSnapshots(), Storage, Error)))
	{
		return false;
	}
	Data->GetStorageMutable() = MoveTemp(Storage);
	Actor->IntersectionTag = FZoneGraphTag(0);
	if (!TestTrue(TEXT("The visualizer initializes"), Actor->SetVisualizationEnabled(true)))
	{
		return false;
	}

	auto CheckEntry = [this, Actor](const int32 ExpectedMask, const bool bExpectLanes)
	{
		TArray<FZGVisualizeEdgeEntry> Edges;
		if (!TestTrue(TEXT("The zone has readable edges"), Actor->GetZoneEdges(0, Edges)))
		{
			return;
		}
		const FZGVisualizeEdgeEntry* Edge = Edges.FindByPredicate([](const FZGVisualizeEdgeEntry& Candidate)
		{
			return Candidate.EdgeIndex == 0;
		});
		if (!TestNotNull(TEXT("The entry remains present even without connections"), Edge))
		{
			return;
		}
		TestEqual(TEXT("Connection presence matches the mask"), !Edge->Lanes.IsEmpty(), bExpectLanes);
		if (TestEqual(TEXT("The entry exposes its incoming slot"), Edge->Slots.Num(), 1))
		{
			TestEqual(TEXT("The panel reads the authored mask"), Edge->Slots[0].AllowedTurns, ExpectedMask);
		}
	};

	CheckEntry(0, false);
	TestTrue(TEXT("An arbitrary mask can be set on the empty entry"), Actor->SetSlotTurnMask(0, 0, 0, 13));
	TestFalse(TEXT("Unknown mask bits are rejected"), Actor->SetSlotTurnMask(0, 0, 0, 16));
	TestTrue(TEXT("The new mask rebuilds"), Actor->RebuildAndApplyZoneGraph());
	CheckEntry(13, true);
	TestTrue(TEXT("The entry can be disabled again"), Actor->SetSlotTurnMask(0, 0, 0, 0));
	TestTrue(TEXT("A graph with other lanes still rebuilds"), Actor->RebuildAndApplyZoneGraph());
	CheckEntry(0, false);
	Actor->SetVisualizationEnabled(false);
	return true;
}

#endif
