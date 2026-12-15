#pragma once
#include "MassEntityTypes.h"	
#include "TrafficTypes.h"
#include "TrafficLightFragment.generated.h"


UENUM()
enum class ETrafficLightState : uint8
{
	Red =0,    // 红灯
	Green=1,  // 绿灯
	Yellow=2  // 黄灯
};
/**
 * Fragment to represent traffic light state for vehicles.
 */
USTRUCT()
struct TRAFFICSIM_API FTrafficLightFragment : public FMassFragment
{
	GENERATED_BODY()
	/** 当前交通灯状态 */
	UPROPERTY(EditAnywhere, Category = "Traffic Light")
	ETrafficSignalType LightState = ETrafficSignalType::StraightAndRight; // 0: Red, 1: Green, 2: Yellow

	UPROPERTY(EditAnywhere, Category="Traffic Light",meta=(ToolTip="0绿灯时间，1黄灯时间"))
	TMap<ETrafficSignalType, float> LightDurations = {
		{ETrafficSignalType::StraightAndRight,10.f},
		{ETrafficSignalType::Left,5.f}
	};

	int32 CurrentSide = 0;
	UPROPERTY(EditAnywhere, Category = "Traffic Light")
	ETrafficSignalType CurrentLightState = ETrafficSignalType::StraightAndRight;

	double TimeInDuration = 0.f;
	int32 ZoneIndex;
	FName CrossID;

	bool bRemainToYellow = true;
	bool PhaseControll =false;
	TMap<FName,TArray<int32>> CrossPhaseLanes;
	TMap<FName,FPhaseLanes> PhaseControlledLanes;
	TMap<int32, FTransform> CtlLaneTransforms;
	TArray<FName> CtlRoadIDs;
	TArray<TTuple<FName, double, double>> PhaseList;
	FName CurrentPhase=TEXT("None");

	/** 是否使用基于预设合法相位库的确定性周期控制 */
	bool bUseSignalPlan = false;

	UPROPERTY(EditAnywhere, Category = "Traffic Light")
	FIntersectionSignalPlan ActiveSignalPlan;

	UPROPERTY(Transient)
	TArray<FResolvedSignalPhase> ResolvedPhases;

	int32 ActivePlanPhaseIndex = INDEX_NONE;
	bool bActivePlanInClearance = false;
	uint64 AppliedPlanRevision = 0;
};