#include "Misc/AutomationTest.h"
#include "VehicleMovementProcessor.h"
#include "ZoneGraphQuery.h"
#include "ZoneGraphTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	void AddPolylineTestLane(
		FZoneGraphStorage& Storage,
		const int32 ZoneIndex,
		const TArray<FVector>& Points,
		const TArray<FVector>& Tangents)
	{
		check(Points.Num() >= 2 && Points.Num() == Tangents.Num());

		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.ZoneIndex = ZoneIndex;
		Lane.PointsBegin = Storage.LanePoints.Num();

		float RunningDist = 0.0f;
		for (int32 i = 0; i < Points.Num(); ++i)
		{
			if (i > 0)
			{
				RunningDist += static_cast<float>(FVector::Dist(Points[i - 1], Points[i]));
			}
			Storage.LanePoints.Add(Points[i]);
			Storage.LaneUpVectors.Add(FVector::UpVector);
			Storage.LaneTangentVectors.Add(Tangents[i].GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector));
			Storage.LanePointProgressions.Add(RunningDist);
		}
		Lane.PointsEnd = Storage.LanePoints.Num();
	}

	void BuildQuarterTurnPoints(const int32 NumSegments, const float Radius, TArray<FVector>& OutPoints, TArray<FVector>& OutTangents)
	{
		OutPoints.Reset(NumSegments + 1);
		OutTangents.Reset(NumSegments + 1);
		for (int32 i = 0; i <= NumSegments; ++i)
		{
			const float Alpha = static_cast<float>(i) / static_cast<float>(NumSegments);
			const float Theta = Alpha * HALF_PI;
			OutPoints.Add(FVector(Radius * FMath::Sin(Theta), Radius * (1.0f - FMath::Cos(Theta)), 0.0f));
			OutTangents.Add(FVector(FMath::Cos(Theta), FMath::Sin(Theta), 0.0f));
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimMovementCoarseTurnTest,
	"TrafficSim.Movement.DualAxleSmoothAcrossCoarseTurn",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimMovementCoarseTurnTest::RunTest(const FString& Parameters)
{
	FZoneGraphStorage Storage;
	FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
	Zone.LanesBegin = 0;
	Zone.LanesEnd = 1;

	TArray<FVector> Points;
	TArray<FVector> Tangents;
	BuildQuarterTurnPoints(/*NumSegments=*/4, /*Radius=*/1000.0f, Points, Tangents);
	AddPolylineTestLane(Storage, 0, Points, Tangents);

	float LaneLen = 0.0f;
	TestTrue(TEXT("GetLaneLength succeeds"), UE::ZoneGraph::Query::GetLaneLength(Storage, 0u, LaneLen));

	float MaxStepYawMode0 = 0.0f;
	float MaxStepYawMode1 = 0.0f;
	float MaxStepYawMode2 = 0.0f;
	bool bMode2Monotonic = true;

	bool bHasPrev = false;
	float PrevYawMode0 = 0.0f;
	float PrevYawMode1 = 0.0f;
	float PrevYawMode2 = 0.0f;

	for (float Dist = 20.0f; Dist <= LaneLen - 20.0f; Dist += 20.0f)
	{
		FZoneGraphLaneLocation Loc;
		TestTrue(TEXT("CalculateLocationAlongLane succeeds"), UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, 0u, Dist, Loc));

		FVehiclePoseSampleInput Input;
		Input.CurrentLaneIndex = 0;
		Input.DistanceAlongCurrentLane = Dist;
		Input.CurrentLaneLength = LaneLen;
		Input.VehicleLength = 500.0f;
		Input.FallbackCenterLocation = Loc;

		const float Yaw0 = UVehicleMovementProcessor::ComputeVehiclePose(Storage, Input, 0, 0.62f).Rotator().Yaw;
		const float Yaw1 = UVehicleMovementProcessor::ComputeVehiclePose(Storage, Input, 1, 0.62f).Rotator().Yaw;
		const float Yaw2 = UVehicleMovementProcessor::ComputeVehiclePose(Storage, Input, 2, 0.62f).Rotator().Yaw;

		if (bHasPrev)
		{
			MaxStepYawMode0 = FMath::Max(MaxStepYawMode0, FMath::Abs(FMath::FindDeltaAngleDegrees(PrevYawMode0, Yaw0)));
			MaxStepYawMode1 = FMath::Max(MaxStepYawMode1, FMath::Abs(FMath::FindDeltaAngleDegrees(PrevYawMode1, Yaw1)));
			const float DeltaYaw2 = FMath::FindDeltaAngleDegrees(PrevYawMode2, Yaw2);
			MaxStepYawMode2 = FMath::Max(MaxStepYawMode2, FMath::Abs(DeltaYaw2));
			if (DeltaYaw2 < -0.05f)
			{
				bMode2Monotonic = false;
			}
		}

		PrevYawMode0 = Yaw0;
		PrevYawMode1 = Yaw1;
		PrevYawMode2 = Yaw2;
		bHasPrev = true;
	}

	TestTrue(FString::Printf(TEXT("Legacy Mode 0 exhibits coarse vertex snap (%.2f deg > 18 deg)"), MaxStepYawMode0), MaxStepYawMode0 > 18.0f);
	TestTrue(FString::Printf(TEXT("Tangent Mode 1 eliminates coarse snap (%.2f deg < 5 deg)"), MaxStepYawMode1), MaxStepYawMode1 < 5.0f);
	TestTrue(FString::Printf(TEXT("Dual-axle Mode 2 eliminates coarse snap (%.2f deg < 5 deg)"), MaxStepYawMode2), MaxStepYawMode2 < 5.0f);
	TestTrue(TEXT("Dual-axle Mode 2 yaw turns monotonically without backward twitch"), bMode2Monotonic);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimMovementLaneTransitionTest,
	"TrafficSim.Movement.LaneTransitionContinuityAndFallbacks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimMovementLaneTransitionTest::RunTest(const FString& Parameters)
{
	FZoneGraphStorage Storage;
	for (int32 z = 0; z < 4; ++z)
	{
		FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
		Zone.LanesBegin = z;
		Zone.LanesEnd = z + 1;
	}

	// Lane 0: Straight A (-1000,0,0) -> (0,0,0)
	AddPolylineTestLane(Storage, 0,
		{ FVector(-1000.0, 0.0, 0.0), FVector(0.0, 0.0, 0.0) },
		{ FVector(1.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0) });

	// Lane 1: Smooth 90-degree Turn B (0,0,0) -> (1000,1000,0)
	TArray<FVector> TurnPts;
	TArray<FVector> TurnTans;
	BuildQuarterTurnPoints(/*NumSegments=*/16, /*Radius=*/1000.0f, TurnPts, TurnTans);
	AddPolylineTestLane(Storage, 1, TurnPts, TurnTans);

	// Lane 2: Straight C (1000,1000,0) -> (1000,2000,0)
	AddPolylineTestLane(Storage, 2,
		{ FVector(1000.0, 1000.0, 0.0), FVector(1000.0, 2000.0, 0.0) },
		{ FVector(0.0, 1.0, 0.0), FVector(0.0, 1.0, 0.0) });

	// Lane 3: Degenerate hairpin where front & rear extrapolation collapse onto the same point
	AddPolylineTestLane(Storage, 3,
		{ FVector(0.0, 0.0, 0.0), FVector(5.0, 0.0, 0.0), FVector(0.0, 0.0, 0.0) },
		{ FVector(1.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0), FVector(-1.0, 0.0, 0.0) });

	float LenA = 0.0f;
	float LenB = 0.0f;
	float LenC = 0.0f;
	float LenHairpin = 0.0f;
	UE::ZoneGraph::Query::GetLaneLength(Storage, 0u, LenA);
	UE::ZoneGraph::Query::GetLaneLength(Storage, 1u, LenB);
	UE::ZoneGraph::Query::GetLaneLength(Storage, 2u, LenC);
	UE::ZoneGraph::Query::GetLaneLength(Storage, 3u, LenHairpin);

	auto MakePose = [&Storage](int32 CurLane, float Dist, float CurLen, int32 PrevLane, float PrevLen, int32 NextLane, float VehLen) -> FTransform
	{
		FZoneGraphLaneLocation Loc;
		UE::ZoneGraph::Query::CalculateLocationAlongLane(Storage, static_cast<uint32>(CurLane), Dist, Loc);
		FVehiclePoseSampleInput In;
		In.CurrentLaneIndex = CurLane;
		In.DistanceAlongCurrentLane = Dist;
		In.CurrentLaneLength = CurLen;
		In.PrevLaneIndex = PrevLane;
		In.PrevLaneLength = PrevLen;
		In.NextLaneIndex = NextLane;
		In.VehicleLength = VehLen;
		In.FallbackCenterLocation = Loc;
		return UVehicleMovementProcessor::ComputeVehiclePose(Storage, In, 2, 0.62f);
	};

	const float BusLength = 1100.0f;

	// A -> B seam continuity
	const FTransform EndA = MakePose(0, LenA - 1.0f, LenA, INDEX_NONE, 0.0f, 1, BusLength);
	const FTransform StartB = MakePose(1, 1.0f, LenB, 0, LenA, 2, BusLength);
	const float SeamABPosDiff = static_cast<float>(FVector::Dist(EndA.GetLocation(), StartB.GetLocation()));
	const float SeamABAngDiff = FMath::RadiansToDegrees(EndA.GetRotation().AngularDistance(StartB.GetRotation()));
	TestTrue(FString::Printf(TEXT("A->B seam position delta (%.2f cm < 3 cm)"), SeamABPosDiff), SeamABPosDiff < 3.0f);
	TestTrue(FString::Printf(TEXT("A->B seam angle delta (%.2f deg < 1 deg)"), SeamABAngDiff), SeamABAngDiff < 1.0f);

	// B -> C seam continuity
	const FTransform EndB = MakePose(1, LenB - 1.0f, LenB, 0, LenA, 2, BusLength);
	const FTransform StartC = MakePose(2, 1.0f, LenC, 1, LenB, INDEX_NONE, BusLength);
	const float SeamBCPosDiff = static_cast<float>(FVector::Dist(EndB.GetLocation(), StartC.GetLocation()));
	const float SeamBCAngDiff = FMath::RadiansToDegrees(EndB.GetRotation().AngularDistance(StartC.GetRotation()));
	TestTrue(FString::Printf(TEXT("B->C seam position delta (%.2f cm < 3 cm)"), SeamBCPosDiff), SeamBCPosDiff < 3.0f);
	TestTrue(FString::Printf(TEXT("B->C seam angle delta (%.2f deg < 1 deg)"), SeamBCAngDiff), SeamBCAngDiff < 1.0f);

	// Missing PrevLane / NextLane extrapolation checks
	const FTransform AtStartA = MakePose(0, 0.0f, LenA, INDEX_NONE, 0.0f, 1, BusLength);
	TestFalse(TEXT("Start extrapolation contains no NaN"), AtStartA.ContainsNaN());
	TestTrue(TEXT("Start extrapolation faces +X"), AtStartA.GetUnitAxis(EAxis::X).Equals(FVector(1.0, 0.0, 0.0), 0.02f));

	const FTransform AtEndC = MakePose(2, LenC, LenC, 1, LenB, INDEX_NONE, BusLength);
	TestFalse(TEXT("End extrapolation contains no NaN"), AtEndC.ContainsNaN());
	TestTrue(TEXT("End extrapolation faces +Y"), AtEndC.GetUnitAxis(EAxis::X).Equals(FVector(0.0, 1.0, 0.0), 0.02f));

	// Hairpin degeneration fallback to interpolated Tangent
	const FTransform DegeneratePose = MakePose(3, LenHairpin * 0.5f, LenHairpin, INDEX_NONE, 0.0f, INDEX_NONE, 400.0f);
	TestFalse(TEXT("Degenerate hairpin fallback contains no NaN"), DegeneratePose.ContainsNaN());
	TestTrue(TEXT("Degenerate hairpin falls back cleanly to +Y vertex tangent"),
		DegeneratePose.GetUnitAxis(EAxis::X).Equals(FVector(0.0, 1.0, 0.0), 0.02f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTrafficSimMovementRotInterpTest,
	"TrafficSim.Movement.RotInterpFrameRateIndependent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTrafficSimMovementRotInterpTest::RunTest(const FString& Parameters)
{
	const FQuat StartRot = FQuat::Identity;
	const FQuat Target60 = FRotator(0.0f, 60.0f, 0.0f).Quaternion();
	const float InterpSpeed = 14.0f;

	const FQuat OneStep = UVehicleMovementProcessor::SmoothVehicleRotation(StartRot, Target60, 0.1f, InterpSpeed, false);
	FQuat TenSteps = StartRot;
	for (int32 Step = 0; Step < 10; ++Step)
	{
		TenSteps = UVehicleMovementProcessor::SmoothVehicleRotation(TenSteps, Target60, 0.01f, InterpSpeed, false);
	}

	const float DiffDeg = FMath::RadiansToDegrees(OneStep.AngularDistance(TenSteps));
	TestTrue(FString::Printf(TEXT("1-step 0.1s matches 10x0.01s rotation (%.5f deg < 0.01 deg)"), DiffDeg), DiffDeg < 0.01f);

	const FQuat Snapped = UVehicleMovementProcessor::SmoothVehicleRotation(StartRot, Target60, 0.01f, InterpSpeed, true);
	TestTrue(TEXT("bSnapImmediate snaps directly to target rotation"),
		FMath::RadiansToDegrees(Snapped.AngularDistance(Target60)) < 0.001f);

	const FQuat Target120 = FRotator(0.0f, 120.0f, 0.0f).Quaternion();
	const FQuat LargeAngleSnap = UVehicleMovementProcessor::SmoothVehicleRotation(StartRot, Target120, 0.01f, InterpSpeed, false);
	TestTrue(TEXT("Angles > 90 deg snap directly without half-turn artifact"),
		FMath::RadiansToDegrees(LargeAngleSnap.AngularDistance(Target120)) < 0.001f);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
