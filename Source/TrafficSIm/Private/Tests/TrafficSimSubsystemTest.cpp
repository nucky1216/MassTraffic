#include "Misc/AutomationTest.h"
#include "TrafficSimSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimLaneVehiclesViewTest,
	"TrafficSim.Subsystem.LaneVehiclesViewUsesStoredArray",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimLaneVehiclesViewTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	TArray<FLaneVehicle>& StoredVehicles = Subsystem->LaneToEntitiesMap.Add(7);
	StoredVehicles.AddDefaulted();
	StoredVehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane = 125.0f;

	TConstArrayView<FLaneVehicle> Vehicles;
	Subsystem->GetLaneVehicles(7, Vehicles);
	TestEqual(TEXT("Existing lane returns its vehicle"), Vehicles.Num(), 1);
	TestTrue(TEXT("The view references the stored array"), Vehicles.GetData() == StoredVehicles.GetData());

	StoredVehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane = 250.0f;
	if (Vehicles.Num() == 1)
	{
		TestEqual(TEXT("The view observes the stored vehicle"), Vehicles[0].VehicleMovementFragment.LaneLocation.DistanceAlongLane, 250.0f);
	}

	AddExpectedError(TEXT("Failed to find the lane by index"), EAutomationExpectedErrorFlags::Contains, 1);
	Subsystem->GetLaneVehicles(-1, Vehicles);
	TestEqual(TEXT("A missing lane clears the previous view"), Vehicles.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimMissingCurrentVehicleTest,
	"TrafficSim.Subsystem.MissingCurrentVehicleDoesNotDereference",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimMissingCurrentVehicleTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	const FMassEntityHandle CurrentVehicle(1, 1);
	Subsystem->AdjMergeLanes.FindOrAdd(7).Add(8);
	Subsystem->LaneToEntitiesMap.FindOrAdd(8).AddDefaulted_GetRef().EntityHandle = FMassEntityHandle(2, 1);

	AddExpectedError(TEXT("FindFrontVehicle: Current vehicle not found in lane"), EAutomationExpectedErrorFlags::Contains, 2);
	const FMassVehicleMovementFragment* FrontVehicle = &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment;
	TestFalse(TEXT("A missing current lane is not considered first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A missing current lane clears the front vehicle"), FrontVehicle == nullptr);

	Subsystem->LaneToEntitiesMap.FindOrAdd(7).AddDefaulted_GetRef().EntityHandle = FMassEntityHandle(3, 1);
	FrontVehicle = &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment;
	TestFalse(TEXT("A missing current vehicle is not considered first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A missing current vehicle clears the front vehicle"), FrontVehicle == nullptr);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimFindFrontVehicleTest,
	"TrafficSim.Subsystem.FindFrontVehicleIncludesNearbyMerge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimFindFrontVehicleTest::RunTest(const FString& Parameters)
{
	UTrafficSimSubsystem* Subsystem = NewObject<UTrafficSimSubsystem>();
	const FMassEntityHandle CurrentVehicle(1, 1);
	const FMassEntityHandle SameLaneFrontVehicle(2, 1);
	Subsystem->AdjMergeLanes.FindOrAdd(7).Add(8);

	TArray<FLaneVehicle>& CurrentLane = Subsystem->LaneToEntitiesMap.FindOrAdd(7);
	FLaneVehicle& Current = CurrentLane.AddDefaulted_GetRef();
	Current.EntityHandle = CurrentVehicle;
	Current.VehicleMovementFragment.LeftDistance = 400.0f;
	Current.VehicleMovementFragment.LaneLocation.Position = FVector::ZeroVector;
	Current.VehicleMovementFragment.LaneLocation.Direction = FVector::ForwardVector;
	Current.VehicleMovementFragment.LaneLocation.Up = FVector::UpVector;

	FLaneVehicle& SameLaneFront = CurrentLane.AddDefaulted_GetRef();
	SameLaneFront.EntityHandle = SameLaneFrontVehicle;
	SameLaneFront.VehicleMovementFragment.LeftDistance = 200.0f;
	SameLaneFront.VehicleMovementFragment.LaneLocation.Position = FVector(200.0, 0.0, 0.0);
	SameLaneFront.VehicleMovementFragment.LaneLocation.Direction = FVector::ForwardVector;
	SameLaneFront.VehicleMovementFragment.LaneLocation.Up = FVector::UpVector;

	FLaneVehicle& Adjacent = Subsystem->LaneToEntitiesMap.FindOrAdd(8).AddDefaulted_GetRef();
	Adjacent.EntityHandle = FMassEntityHandle(3, 1);
	Adjacent.VehicleMovementFragment.LeftDistance = 300.0f;
	Adjacent.VehicleMovementFragment.LaneLocation.Position = FVector(100.0, 100.0, 0.0);

	FLaneVehicle& NextLaneFront = Subsystem->LaneToEntitiesMap.FindOrAdd(9).AddDefaulted_GetRef();
	NextLaneFront.EntityHandle = FMassEntityHandle(4, 1);
	NextLaneFront.VehicleMovementFragment.LeftDistance = 500.0f;

	const FMassVehicleMovementFragment* FrontVehicle = nullptr;
	TestFalse(TEXT("A current vehicle with a nearby merging front vehicle is not first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("The closest merging vehicle is selected"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment);

	Subsystem->LaneToEntitiesMap.FindChecked(8)[0].VehicleMovementFragment.LaneLocation.Position.Y = 181.0;
	TestFalse(TEXT("A vehicle with a same-lane front vehicle is not first"), Subsystem->FindFrontVehicle(7, 9, CurrentVehicle, FrontVehicle));
	TestTrue(TEXT("A merging vehicle outside the lateral threshold is ignored"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(7)[1].VehicleMovementFragment);

	TestTrue(TEXT("The leading current-lane vehicle is first"), Subsystem->FindFrontVehicle(7, 9, SameLaneFrontVehicle, FrontVehicle));
	TestTrue(TEXT("The next-lane vehicle is returned for the leader"), FrontVehicle == &Subsystem->LaneToEntitiesMap.FindChecked(9)[0].VehicleMovementFragment);
	return true;
}

#endif
